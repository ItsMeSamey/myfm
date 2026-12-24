// Window-owned MTP presentation and serialized operations. Device I/O and
// object receipt validation remain in the one native worker. This fragment
// is included inside Window to keep location/clipboard state in one owner.
 static constexpr const char* mtpClipboardMime="application/x-myfm-mtp-items+json";
 static constexpr int maxMtpItems=128;
 bool mtpBusy=false;
 QString mtpListingPath,mtpListingToken,mtpFlagsToken,mtpReleaseToken;
 QHash<QString,quint32> mtpStorageFlags;
 QByteArray ownedMtpClipboard,ownedMtpDrag;
 QJsonArray mtpDeferredRelease;
 struct MtpRowsWork{QString token,origin;quint64 generation=0;QJsonArray rows;int next=0;};
 struct MtpGetWork{QString token,dest;QJsonArray rows;int next=0;bool moving=false;QByteArray payload;};
 struct MtpPutWork{QString token,dest;QStringList paths;int next=0;};
 static bool mtpName(const QString&n){return !n.isEmpty()&&n!="."&&n!=".."&&!n.contains('/')&&!n.contains(QChar(0));}
 static QString mtpStorage(const QString&uri){const auto p=uri.split('/');return p.size()>=4?p.mid(0,4).join('/'):QString();}
 bool mtpListed()const{return !mtpBusy&&stableRows()&&mtp&&!mtp->busy()&&!mtp->token().isEmpty()&&mtpListingToken==mtp->token()&&mtpListingPath==path&&path.startsWith("mtp:/");}
 bool mtpValidDestination(const QString&dest)const{return mtpListed()&&!mtpStorage(dest).isEmpty()&&MtpSession::endpoint(dest)==MtpSession::endpoint(path)&&!(mtpStorageFlags.value(mtpStorage(dest))&128);}
 void recordMtpListing(const QString&uri){
  if(!mtp||!uri.startsWith("mtp:/")){mtpListingPath.clear();mtpListingToken.clear();return;}
  const auto token=mtp->token();if(token!=mtpFlagsToken){mtpStorageFlags.clear();mtpFlagsToken=token;invalidateMtpClipboard();}
  mtpListingPath=uri;mtpListingToken=token;
  if(uri==MtpSession::endpoint(uri)){mtpStorageFlags.clear();for(int row=0;row<model.rowCount();++row)if(model.object(row))mtpStorageFlags.insert(uri+"/"+QString::number(model.object(row)),model.accessFlags(row));}
 }
 QString mtpObjectUri(int row)const{const auto storage=mtpStorage(path);const auto id=model.object(row);return storage.isEmpty()||!id?QString():storage+"/"+QString::number(id);}
 QString mtpChildFolder(int row)const{return model.dir(row)&&model.safe(row)&&model.object(row)?path+"/"+QString::number(model.object(row)):QString();}
 static bool mtpKnownSize(quint64 size){return size>0&&size<=quint64(std::numeric_limits<qint64>::max())&&size!=quint64(std::numeric_limits<quint32>::max());}
 QJsonArray mtpSelectionRows(bool folders,bool removing)const{
  QJsonArray rows;if(!mtpListed()||mtpStorage(path).isEmpty()||!view)return rows;
  auto indexes=view->selectionModel()->selectedIndexes();if(indexes.isEmpty()&&view->currentIndex().isValid())indexes<<view->currentIndex();QSet<int> seen;
  for(const auto&i:indexes){if(i.column()||seen.contains(i.row()))continue;seen.insert(i.row());const auto uri=mtpObjectUri(i.row()),name=model.file(i.row());const auto folder=model.dir(i.row());const auto size=model.fileSize(i.row());
   if(!model.safe(i.row())||uri.isEmpty()||!mtpName(name)||(!folders&&folder)||(removing&&(model.accessFlags(i.row())&4))||rows.size()>=maxMtpItems)return {};
   rows.append(QJsonObject{{"uri",uri},{"name",name},{"size",QString::number(size)},{"folder",folder},{"deleteDenied",bool(model.accessFlags(i.row())&4)}});
  }return rows;
 }
 static bool mtpMoveRows(const QJsonArray&rows){if(rows.isEmpty())return false;for(const auto&v:rows){const auto r=v.toObject();bool ok=false;const auto size=r["size"].toString().toULongLong(&ok);if(!ok||!mtpKnownSize(size)||r["folder"].toBool()||r["deleteDenied"].toBool())return false;}return true;}
 static QByteArray mtpPayload(const QString&token,const QJsonArray&rows,bool moving){return QJsonDocument(QJsonObject{{"session",token},{"rows",rows},{"moving",moving}}).toJson(QJsonDocument::Compact);}
 QJsonObject admittedMtpPayload(const QByteArray&data)const{
  if(!mtp||data.isEmpty()||data.size()>128*1024||(data!=ownedMtpClipboard&&data!=ownedMtpDrag))return {};
  auto value=QJsonDocument::fromJson(data).object();const auto token=mtp->token();if(token.isEmpty()||value["session"].toString()!=token||value["rows"].toArray().isEmpty())return {};return value;
 }
 void releaseMtpRows(const QString&token,const QJsonArray&rows){
  if(!mtp||token.isEmpty()||token!=mtp->token()||rows.isEmpty())return;
  if(!mtpBusy){mtp->releaseTickets(token,rows);return;}
  if(mtpReleaseToken!=token){mtpDeferredRelease={};mtpReleaseToken=token;}for(const auto&v:rows)mtpDeferredRelease.append(v);
 }
 void syncMtpClipboard(){
  if(!mtp)return;const auto*m=QApplication::clipboard()->mimeData();const auto data=m?m->data(mtpClipboardMime):QByteArray();
  if(!ownedMtpClipboard.isEmpty()&&data!=ownedMtpClipboard){const auto old=QJsonDocument::fromJson(ownedMtpClipboard).object();ownedMtpClipboard.clear();releaseMtpRows(old["session"].toString(),old["rows"].toArray());}
  const auto current=admittedMtpPayload(data);mtp->retainClipboard(current["session"].toString());
 }
 void invalidateMtpClipboard(){
  if(!mtp||ownedMtpClipboard.isEmpty()||!admittedMtpPayload(ownedMtpClipboard).isEmpty())return;
  const auto*m=QApplication::clipboard()->mimeData();const bool own=m&&m->data(mtpClipboardMime)==ownedMtpClipboard;ownedMtpClipboard.clear();if(own)QApplication::clipboard()->clear();
 }
 bool beginMtpWork(){
  if(mtpBusy||batchActive||!mtp||mtp->token().isEmpty()||mtp->busy()||!stableRows()){showOperationError("Finish the current operation or reopen the MTP device");return false;}
  cancelInlineRename();mtpBusy=true;return true;
 }
 void endMtpWork(bool deviceChanged=false,QString error={},QString notice={}){
  mtpBusy=false;if(!mtpDeferredRelease.isEmpty()){auto rows=std::exchange(mtpDeferredRelease,QJsonArray{});auto token=std::exchange(mtpReleaseToken,QString{});releaseMtpRows(token,rows);}
  if(!path.startsWith("mtp:/")&&mtp)mtp->leave();
  if(deviceChanged&&path.startsWith("mtp:/"))mtpListingToken.clear();
  if(!notice.isEmpty())status->setText(notice);
  if(!error.isEmpty())showOperationError(error);
  if(shuttingDown)return;const auto origin=path;const auto requestGeneration=generation;
  if(deviceChanged&&origin.startsWith("mtp:/")&&mtp&&!mtp->token().isEmpty())QTimer::singleShot(0,this,[this,origin,requestGeneration]{if(!shuttingDown&&!mtpBusy&&path==origin&&generation==requestGeneration)refresh();});
  else refreshDeferredDirectory();
 }
 using MtpPinned=std::function<void(QString,QJsonArray)>;
 void pinMtpNext(const std::shared_ptr<MtpRowsWork>&work,const MtpPinned&done){
  if(shuttingDown)return;
  if(!mtp||mtp->token()!=work->token||generation!=work->generation||path!=work->origin){releaseMtpRows(work->token,work->rows);endMtpWork(false,"MTP selection changed");return;}
  if(work->next>=work->rows.size()){done(work->token,work->rows);return;}
  const auto index=work->next;const auto row=work->rows[index].toObject();
  mtp->request("pin",row["uri"].toString(),{},[this,work,done,index,row](QByteArray reply){
   bool ok=false;auto ticket=QString::fromLatin1(reply).trimmed();const auto number=ticket.toULongLong(&ok);if(!ok||!number){releaseMtpRows(work->token,work->rows);endMtpWork(false,"Invalid MTP selection receipt");return;}
   auto pinned=row;pinned.insert("ticket",QString::number(number));work->rows.replace(index,pinned);++work->next;pinMtpNext(work,done);
  },[this,work](QString error){releaseMtpRows(work->token,work->rows);endMtpWork(false,error);});
 }
 void pinMtpRows(QJsonArray rows,const MtpPinned&done){
  if(rows.isEmpty()||!beginMtpWork())return;auto work=std::make_shared<MtpRowsWork>();work->token=mtp->token();work->origin=path;work->generation=generation;work->rows=std::move(rows);pinMtpNext(work,done);
 }
 void copyMtpSelection(bool moving){
  auto rows=mtpSelectionRows(false,moving);if(rows.isEmpty()||(moving&&!mtpMoveRows(rows))){showOperationError("Select supported device files; moving requires known sizes and delete access");return;}
  const auto request=clipboardGeneration;
  pinMtpRows(rows,[this,moving,request](QString token,QJsonArray rows){
   if(request!=clipboardGeneration){releaseMtpRows(token,rows);endMtpWork();return;}
   const auto old=QJsonDocument::fromJson(ownedMtpClipboard).object();releaseMtpRows(old["session"].toString(),old["rows"].toArray());
   ownedMtpClipboard=mtpPayload(token,rows,moving);auto*m=new QMimeData;m->setData(mtpClipboardMime,ownedMtpClipboard);m->setData("application/x-kde-cutselection",moving?"1":"0");clipboardPaths.clear();copied.clear();cut=moving;QApplication::clipboard()->setMimeData(m);
   endMtpWork(false,{},QString("%1 %2 device file(s)").arg(moving?"Cut":"Copied").arg(rows.size()));
  });
 }
 static QStringList localClipboardFiles(const QMimeData*m,bool regular=false){
  if(!m||!m->hasUrls())return {};QStringList result;QSet<QString> seen;for(const auto&url:m->urls()){const auto file=url.toLocalFile();if(!url.isLocalFile()||!file.startsWith('/')||file.contains(QChar(0)) )return {};if(regular){QFileInfo info(file);if(!info.isFile()||info.isSymLink())return {};}if(!seen.contains(file)){seen.insert(file);result<<file;}if(regular&&result.size()>maxMtpItems)return {};}
  return result;
 }
 static bool clipboardMoving(const QMimeData*m){return m&&(m->data("application/x-kde-cutselection")=="1"||m->data("x-special/gnome-copied-files").startsWith("cut\n"));}
 bool compatiblePaste(const QString&dest,const QMimeData*m)const{
  if(!m||mtpBusy||activeUsage())return false;
  if(dest.startsWith("mtp:/"))return mtpValidDestination(dest)&&!clipboardMoving(m)&&!m->hasFormat(mtpClipboardMime)&&!m->hasFormat(archiveClipboardMime)&&!m->hasFormat(trashClipboardMime)&&!localClipboardFiles(m,true).isEmpty();
  if(!dest.startsWith('/')||::faccessat(AT_FDCWD,QFile::encodeName(dest).constData(),W_OK|X_OK,AT_EACCESS)!=0)return false;
  if(m->hasFormat(mtpClipboardMime))return !admittedMtpPayload(m->data(mtpClipboardMime)).isEmpty();
  for(const auto*type:{archiveClipboardMime,trashClipboardMime})if(m->hasFormat(type)){auto rows=QJsonDocument::fromJson(m->data(type)).array();if(rows.isEmpty())return false;for(const auto&v:rows)if(!v.isObject()||v.toObject().isEmpty())return false;return true;}
  return !localClipboardFiles(m).isEmpty();
 }
 void finishMtpGet(const std::shared_ptr<MtpGetWork>&work,QString error={}){
  if(work->moving&&ownedMtpClipboard==work->payload){const auto*m=QApplication::clipboard()->mimeData();if(m&&m->data(mtpClipboardMime)==work->payload)QApplication::clipboard()->clear();}
  invalidate(work->dest);if(usageSession)usageSession->invalidate(work->dest,true);
  if(path==work->dest)markDirectoryDirty();
  if(!error.isEmpty())error=QString("%1 — %2 of %3 complete; remaining sources were not removed").arg(error).arg(work->next).arg(work->rows.size());
  const bool refreshDevice=work->moving;endMtpWork(refreshDevice,error,error.isEmpty()?QString("%1 %2 device file(s)").arg(work->moving?"Moved":"Downloaded").arg(work->next):QString());
 }
 static QString mtpLocalIdentity(const QString&file){
  struct stat st{};if(::lstat(QFile::encodeName(file).constData(),&st)!=0||!S_ISREG(st.st_mode))return {};
  return QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino)).arg(qlonglong(st.st_ctim.tv_sec)).arg(qlonglong(st.st_ctim.tv_nsec)).arg(qlonglong(st.st_size)).arg(qulonglong(st.st_mode));
 }
 void mtpGetNext(const std::shared_ptr<MtpGetWork>&work){
  if(shuttingDown)return;if(!mtp||mtp->token()!=work->token){finishMtpGet(work,"Device session expired");return;}
  if(work->next>=work->rows.size()){finishMtpGet(work);return;}
  const auto row=work->rows[work->next].toObject();const auto name=row["name"].toString(),uri=row["uri"].toString(),ticket=row["ticket"].toString();
  if(!mtpName(name)||ticket.isEmpty()){finishMtpGet(work,"Invalid selected device file");return;}
  const auto dest=QDir(work->dest).filePath(name);
  mtp->request("get",uri,dest,[this,work,row,uri,ticket,dest](QByteArray reply){
   if(!work->moving){++work->next;mtpGetNext(work);return;}
   // Source removal is a separate checked operation, and only follows a
   // successful no-clobber copy whose published inode still matches its
   // native receipt. Unknown-size transfers can be copied, never moved.
   bool ok=false;const auto size=row["size"].toString().toULongLong(&ok);const auto receipt=QString::fromUtf8(reply).trimmed();
   if(!ok||!mtpKnownSize(size)||receipt.isEmpty()||mtpLocalIdentity(dest)!=receipt||receipt.split(':').value(4)!=QString::number(size)||mtp->token()!=work->token){finishMtpGet(work,"Copy retained; could not verify destination for source removal");return;}
   mtp->request("delete",uri,{},[this,work](QByteArray){++work->next;mtpGetNext(work);},[this,work](QString error){finishMtpGet(work,"Copy retained; device source removal failed: "+error);},ticket);
  },[this,work](QString error){finishMtpGet(work,error);},ticket);
 }
 void downloadMtpPayload(const QByteArray&data,const QString&dest,bool forceCopy=false){
  const auto admitted=admittedMtpPayload(data);if(admitted.isEmpty()||!dest.startsWith('/')||!QFileInfo(dest).isDir()){showOperationError("Device clipboard selection expired or incompatible destination");return;}
  const auto rows=admitted["rows"].toArray();const bool moving=!forceCopy&&admitted["moving"].toBool();
  const auto requestGeneration=generation;const auto origin=path;
  if(moving){if(!mtpMoveRows(rows)){showOperationError("Cannot safely move this selection");return;}QMessageBox confirm(QMessageBox::Warning,"Move from device",QString("Copy %1 file(s) here and permanently remove their device originals only after verified downloads? Device deletion cannot be undone.").arg(rows.size()),QMessageBox::Yes|QMessageBox::Cancel,this);confirm.setDefaultButton(QMessageBox::Cancel);confirm.setTextFormat(Qt::PlainText);if(confirm.exec()!=QMessageBox::Yes||generation!=requestGeneration||path!=origin||admittedMtpPayload(data).isEmpty())return;}
  if(!beginMtpWork())return;auto work=std::make_shared<MtpGetWork>();work->token=admitted["session"].toString();work->dest=dest;work->rows=rows;work->moving=moving;work->payload=data;mtpGetNext(work);
 }
 void finishMtpPut(const std::shared_ptr<MtpPutWork>&work,QString error={}){
  if(!error.isEmpty())error=QString("%1 — %2 of %3 uploaded; unprocessed files were left unchanged").arg(error).arg(work->next).arg(work->paths.size());
  endMtpWork(true,error,error.isEmpty()?QString("Uploaded %1 file(s)").arg(work->next):QString());
 }
 void mtpPutNext(const std::shared_ptr<MtpPutWork>&work){
  if(shuttingDown)return;if(!mtp||mtp->token()!=work->token){finishMtpPut(work,"Device session expired");return;}if(work->next>=work->paths.size()){finishMtpPut(work);return;}
  // A mutation invalidates the latest admitted folder. Re-scan before
  // every next upload; the backend rejects collisions and stale parents.
  mtp->request("scan",work->dest,{},[this,work](QByteArray){
   mtp->request("put",work->dest,work->paths[work->next],[this,work](QByteArray){++work->next;mtpPutNext(work);},[this,work](QString error){finishMtpPut(work,error);});
  },[this,work](QString error){finishMtpPut(work,error);});
 }
 void uploadMtpFiles(const QString&dest,const QStringList&files){
  if(!mtpValidDestination(dest)||files.isEmpty()||files.size()>maxMtpItems){showOperationError("Choose a writable device folder and regular files");return;}
  for(const auto&file:files){QFileInfo info(file);if(!info.isAbsolute()||!info.isFile()||info.isSymLink()){showOperationError("Only local regular files can be uploaded; folders are not yet supported");return;}}
  if(!beginMtpWork())return;mtpListingToken.clear();auto work=std::make_shared<MtpPutWork>();work->token=mtp->token();work->dest=dest;work->paths=files;mtpPutNext(work);
 }
 void mtpDeleteNext(const std::shared_ptr<MtpRowsWork>&work){
  if(shuttingDown)return;if(work->next>=work->rows.size()){releaseMtpRows(work->token,work->rows);endMtpWork(true,{},QString("Deleted %1 device item(s)").arg(work->next));return;}
  if(!mtp||mtp->token()!=work->token){releaseMtpRows(work->token,work->rows);endMtpWork(true,"Device session expired; remaining items were not removed");return;}
  const auto row=work->rows[work->next].toObject();mtp->request("delete",row["uri"].toString(),{},[this,work](QByteArray){++work->next;mtpDeleteNext(work);},[this,work](QString error){releaseMtpRows(work->token,work->rows);endMtpWork(true,QString("%1 — %2 of %3 removed").arg(error).arg(work->next).arg(work->rows.size()));},row["ticket"].toString());
 }
 void deleteMtpSelection(){
  auto rows=mtpSelectionRows(true,true);if(rows.isEmpty()){showOperationError("No safely deletable device items selected");return;}
  pinMtpRows(rows,[this](QString token,QJsonArray rows){QMessageBox confirm(QMessageBox::Warning,"Delete permanently",QString("Permanently delete %1 selected device item(s)? Only empty folders can be removed. This does not use Trash and cannot be undone.").arg(rows.size()),QMessageBox::Yes|QMessageBox::Cancel,this);confirm.setDefaultButton(QMessageBox::Cancel);confirm.setTextFormat(Qt::PlainText);
   if(confirm.exec()!=QMessageBox::Yes||mtp->token()!=token){releaseMtpRows(token,rows);endMtpWork();return;}mtpListingToken.clear();auto work=std::make_shared<MtpRowsWork>();work->token=token;work->rows=rows;mtpDeleteNext(work);
  });
 }
 void mtpNamedMutation(const QString&op){
  if(!mtpValidDestination(path))return;const auto source=path,token=mtp->token();const auto requestGeneration=generation;QString uri=source,initial;
  if(op=="rename"){const auto rows=mtpSelectionRows(true,false);if(rows.size()!=1)return;const auto row=rows.first().toObject();uri=row["uri"].toString();initial=row["name"].toString();}
  bool ok=false;const auto name=QInputDialog::getText(this,op=="rename"?"Rename device item":"New device folder","Name",QLineEdit::Normal,op=="rename"?initial:QStringLiteral("New Folder"),&ok);
  if(!ok||name==initial)return;if(!mtpName(name)){showOperationError("Invalid device filename");return;}
  if(path!=source||generation!=requestGeneration||mtp->token()!=token||!mtpValidDestination(source)||!beginMtpWork())return;mtpListingToken.clear();
  mtp->request(op,uri,name,[this](QByteArray){endMtpWork(true,{},"Device updated");},[this](QString error){endMtpWork(true,error);});
 }
 void mtpOperation(const QString&op){
  if(!mtpListed()){showOperationError("Wait for the device folder to finish loading");return;}
  if(op=="copy"||op=="cut"){copyMtpSelection(op=="cut");return;}
  if(op=="delete"||op=="trash"){deleteMtpSelection();return;}
  if(op=="mkdir"||op=="rename"){mtpNamedMutation(op);return;}
  if(op=="paste"){const auto*m=QApplication::clipboard()->mimeData();if(!compatiblePaste(path,m)){showOperationError("Copy local regular files first; device-to-device and moving local files to MTP are not supported");return;}uploadMtpFiles(path,localClipboardFiles(m,true));}
 }
 void startMtpDrag(){
  if(!mtpListed())return;const auto rows=mtpSelectionRows(false,false);if(rows.isEmpty()){showOperationError("Only regular device files can be dragged");return;}
  pinMtpRows(rows,[this](QString token,QJsonArray rows){
   endMtpWork();if(!grid||!grid->heldDrag()||mtp->token()!=token){releaseMtpRows(token,rows);return;}
   ownedMtpDrag=mtpPayload(token,rows,false);grid->exportVirtualItems(mtpClipboardMime,ownedMtpDrag);ownedMtpDrag.clear();releaseMtpRows(token,rows);
  });
 }
