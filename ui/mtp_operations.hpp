// Window-owned MTP presentation and serialized operations. Device I/O and
// object receipt validation remain in the one native worker. This fragment
// is included inside Window to keep location/clipboard state in one owner.
 static constexpr const char* mtpClipboardMime="application/x-myfm-mtp-items+json";
 static constexpr int maxMtpItems=128;
 bool mtpBusy=false;
 quint64 mtpTaskId=0;bool mtpCancelPending=false,mtpCancelledClean=false;
 QString mtpListingPath,mtpListingToken,mtpFlagsToken,mtpReleaseToken;
 QHash<QString,quint32> mtpStorageFlags;
 QByteArray ownedMtpClipboard,ownedMtpDrag;
 QPointer<QMimeData> ownedMtpClipboardObject;
 bool mtpClipboardPublishing=false,mtpClipboardOwnershipProven=false;
 enum class MtpCooperativeOrigin { Drag, Clipboard };
 QJsonArray mtpDeferredRelease;
 struct MtpRowsWork{QString token,origin;quint64 generation=0;QJsonArray rows;int next=0;bool clipboardIntent=false;};
 // Optional copy-only receipts. The native worker and source Window
 // remain the sole owners of the operation; a recipient never submits
 // remote object IDs or a filesystem mutation directly.
 struct MtpGetReceipts{
  std::function<bool()> started;
  std::function<void(int)> progress;
  std::function<void(bool,bool,int,QString)> finished;
 };
 struct MtpGetWork{QString token,dest;std::unique_ptr<MtpSession::DirectoryPin> parent;QJsonArray rows;int next=0;quint64 files=0,folders=0,clipboardReceipt=0;bool moving=false,ownedCut=false,deletePending=false;QByteArray payload;std::shared_ptr<MtpGetReceipts> receipts;};
 struct MtpPutWork{QString token,dest;QStringList paths;QList<bool> directories;int next=0;quint64 files=0,folders=0;};
 struct MtpTreeCounts{quint64 files=0,folders=0,bytes=0,unknown=0;};
 struct MtpDeleteWork{QString token;QJsonArray rows;QList<int> order;int preflight=0,next=0,planRow=-1;QString planToken;MtpTreeCounts planCounts,total;bool attempted=false;};
 static std::optional<MtpTreeCounts> mtpTreeCounts(const QJsonObject&o){
  const auto f=o["files"].toInteger(-1),d=o["folders"].toInteger(-1),b=o["bytes"].toInteger(-1),u=o["unknownSizes"].toInteger(-1);
  if(f<0||d<1||b<0||u<0||u>f||f>100000||d>100000||f+d>100000)return {};
  return MtpTreeCounts{quint64(f),quint64(d),quint64(b),quint64(u)};
 }
 static bool addMtpCounts(MtpTreeCounts&to,const MtpTreeCounts&from){
  constexpr auto max=quint64(std::numeric_limits<qint64>::max());
  if(from.files>max-to.files||from.folders>max-to.folders||from.bytes>max-to.bytes||from.unknown>max-to.unknown)return false;
  to.files+=from.files;to.folders+=from.folders;to.bytes+=from.bytes;to.unknown+=from.unknown;return true;
 }
 static QString mtpCountText(const MtpTreeCounts&counts){
  return QString("%1 file(s), %2 folder(s), %3 known bytes (%4 unknown file sizes)").arg(counts.files).arg(counts.folders).arg(counts.bytes).arg(counts.unknown);
 }
 static QString mtpPlanToken(const QJsonObject&o){bool ok=false;const auto n=o["token"].toString().toULongLong(&ok);return ok&&n?QString::number(n):QString();}

 static bool mtpName(const QString&n){return !n.isEmpty()&&n!="."&&n!=".."&&!n.contains('/')&&!n.contains(QChar(0));}
 static QString mtpStorage(const QString&uri){const auto p=uri.split('/');return p.size()>=4?p.mid(0,4).join('/'):QString();}
 bool mtpListed()const{return !mtpBusy&&stableRows()&&mtp&&!mtp->busy()&&!mtp->token().isEmpty()&&mtpListingToken==mtp->token()&&mtpListingPath==path&&mtp->listingReceipt(path)&&path.startsWith("mtp:/");}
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
 bool ownsMtpClipboardObject(const QMimeData*m)const{
  return m&&ownedMtpClipboardObject&&m==ownedMtpClipboardObject.data()&&!ownedMtpClipboard.isEmpty()&&
         (!mtpClipboardOwnershipProven||QApplication::clipboard()->ownsClipboard());
 }
 void syncMtpClipboard(){
  if(!mtp||mtpClipboardPublishing||ownedMtpClipboard.isEmpty())return;
  auto*clipboard=QApplication::clipboard();
  // Never fetch remote MTP data during clipboard-change notifications.
  // Exact in-process MIME object identity is stronger than equal bytes,
  // which can be restored later by another application/history manager.
  if(!ownsMtpClipboardObject(clipboard->mimeData())){
   revokeCooperativeMtpClipboard();
   const auto old=QJsonDocument::fromJson(ownedMtpClipboard).object();
   ownedMtpClipboard.clear();ownedMtpClipboardObject.clear();
   releaseMtpRows(old["session"].toString(),old["rows"].toArray());mtp->retainClipboard({});return;
  }
  if(clipboard->ownsClipboard())mtpClipboardOwnershipProven=true;else revokeCooperativeMtpClipboard();
  mtp->retainClipboard(admittedMtpPayload(ownedMtpClipboard)["session"].toString());
 }
 void invalidateMtpClipboard(){
  if(!mtp||ownedMtpClipboard.isEmpty()||!admittedMtpPayload(ownedMtpClipboard).isEmpty())return;
  auto*clipboard=QApplication::clipboard();
  const bool own=ownsMtpClipboardObject(clipboard->mimeData());
  revokeCooperativeMtpClipboard();ownedMtpClipboard.clear();ownedMtpClipboardObject.clear();
  mtp->retainClipboard({});if(own)clipboard->clear();
 }
 void publishMtpClipboardObject(QMimeData*m){
  QPointer<Window> owner(this);ownedMtpClipboardObject=m;
  mtpClipboardPublishing=true;mtpClipboardOwnershipProven=false;QApplication::clipboard()->setMimeData(m);
  if(!owner)return;
  // Some in-process-only Qt platforms do not expose native clipboard
  // ownership. Preserve legacy local paste there, but a publication
  // once proven natively owned cannot fall back after losing ownership.
  mtpClipboardOwnershipProven=QApplication::clipboard()->ownsClipboard();
  mtpClipboardPublishing=false;syncMtpClipboard();
 }
 bool beginMtpWork(bool detachedClipboard=false){
  if(mtpBusy||batchActive||!mtp||mtp->token().isEmpty()||mtp->busy()||(!detachedClipboard&&!stableRows())){showOperationError("Finish the current operation or reopen the MTP device");return false;}
  // A verified remote Paste uses already pinned source objects. It
  // does not depend on (or cancel an editor in) the source's current tab.
  if(!detachedClipboard)cancelInlineRename();mtpBusy=true;return true;
 }
 void beginMtpTask(QString title,QString detail,quint64 total,bool stoppable=true){
  mtpCancelPending=mtpCancelledClean=false;
  mtpTaskId=operationTasks.begin(std::move(title),std::move(detail),total,QStringLiteral("items"));
  if(mtp)mtp->groupedTask=mtpTaskId;
  if(stoppable){
   const auto task=mtpTaskId;
   operationTasks.setCancelHandler(task,[this,task]{if(!mtpBusy||mtpTaskId!=task)return false;mtpCancelPending=true;return true;},
    QStringLiteral("Cancelling after current selected item"));
  }
 }
 void mtpTaskProgress(quint64 done,quint64 total){if(mtpTaskId)operationTasks.progress(mtpTaskId,done,total,QStringLiteral("items"));}
 void endMtpWork(bool deviceChanged=false,QString error={},QString notice={}){
  const auto task=std::exchange(mtpTaskId,quint64(0));
  const bool cancelled=std::exchange(mtpCancelledClean,false);mtpCancelPending=false;
  if(mtp)mtp->groupedTask=0;
  mtpBusy=false;
  if(task){if(cancelled)operationTasks.acknowledgeCancellation(task);operationTasks.finish(task,error.isEmpty()&&!cancelled,error);}
  if(!mtpDeferredRelease.isEmpty()){auto rows=std::exchange(mtpDeferredRelease,QJsonArray{});auto token=std::exchange(mtpReleaseToken,QString{});releaseMtpRows(token,rows);}
  if(!path.startsWith("mtp:/")&&mtp)mtp->leave();
  if(deviceChanged&&path.startsWith("mtp:/"))mtpListingToken.clear();
  if(!notice.isEmpty())status->setText(notice);
  if(!error.isEmpty())showOperationError(error);
  if(shuttingDown)return;QTimer::singleShot(0,this,[this]{resumeMtpNavigation();scheduleMtpSummary();});const auto origin=path;const auto requestGeneration=generation;
  if(deviceChanged&&origin.startsWith("mtp:/")&&mtp&&!mtp->token().isEmpty()&&stableRows())QTimer::singleShot(0,this,[this,origin,requestGeneration]{if(!shuttingDown&&!mtpBusy&&path==origin&&generation==requestGeneration)refresh();});
  else refreshDeferredDirectory();
 }
 using MtpPinned=std::function<void(QString,QJsonArray)>;
 void pinMtpNext(const std::shared_ptr<MtpRowsWork>&work,const MtpPinned&done){
  if(shuttingDown)return;
  if(!mtp||mtp->token()!=work->token||(!work->clipboardIntent&&(generation!=work->generation||path!=work->origin))){releaseMtpRows(work->token,work->rows);endMtpWork(false,"MTP selection changed");return;}
  if(work->next>=work->rows.size()){done(work->token,work->rows);return;}
  const auto index=work->next;const auto row=work->rows[index].toObject();
  mtp->request("pin",row["uri"].toString(),{},[this,work,done,index,row](QByteArray reply){
   bool ok=false;auto ticket=QString::fromLatin1(reply).trimmed();const auto number=ticket.toULongLong(&ok);if(!ok||!number){releaseMtpRows(work->token,work->rows);endMtpWork(false,"Invalid MTP selection receipt");return;}
   auto pinned=row;pinned.insert("ticket",QString::number(number));work->rows.replace(index,pinned);++work->next;pinMtpNext(work,done);
  },[this,work](QString error){releaseMtpRows(work->token,work->rows);endMtpWork(false,error);});
 }
 void pinMtpRows(QJsonArray rows,const MtpPinned&done,bool clipboardIntent=false){
  if(rows.isEmpty()||!beginMtpWork())return;auto work=std::make_shared<MtpRowsWork>();work->token=mtp->token();work->origin=path;work->generation=generation;work->rows=std::move(rows);work->clipboardIntent=clipboardIntent;pinMtpNext(work,done);
 }
 void copyMtpSelection(bool moving){
  auto rows=mtpSelectionRows(!moving,moving);if(rows.isEmpty()||(moving&&!mtpMoveRows(rows))){showOperationError("Select device files or folders to copy; moving requires regular files with known sizes and delete access");return;}
  const auto request=++clipboardGeneration;
  pinMtpRows(rows,[this,moving,request](QString token,QJsonArray rows){
   if(request!=clipboardGeneration){releaseMtpRows(token,rows);endMtpWork();return;}
   revokeCooperativeMtpClipboard();
   const auto old=QJsonDocument::fromJson(ownedMtpClipboard).object();releaseMtpRows(old["session"].toString(),old["rows"].toArray());
   ownedMtpClipboard=mtpPayload(token,rows,moving);auto*m=new QMimeData;m->setData(mtpClipboardMime,ownedMtpClipboard);m->setData("application/x-kde-cutselection",moving?"1":"0");
   if(!moving)prepareCooperativeMtpClipboard(m,token,rows.size());
   clipboardPaths.clear();copied.clear();cut=moving;
   QPointer<Window> owner(this);publishMtpClipboardObject(m);
   if(!owner||shuttingDown)return;
   if(!moving)activateCooperativeMtpClipboard();
   endMtpWork(false,{},QString("%1 %2 device item(s)").arg(moving?"Cut":"Copied").arg(rows.size()));
  },true);
 }
 static QStringList localClipboardFiles(const QMimeData*m,bool device=false){
  if(!m||!m->hasUrls())return {};QStringList result;QSet<QString> seen;for(const auto&url:m->urls()){auto file=url.toLocalFile();if(!url.isLocalFile()||!file.startsWith('/')||file.contains(QChar(0)))return {};if(device){while(file.size()>1&&file.endsWith('/'))file.chop(1);QFileInfo info(file);if((!info.isFile()&&!info.isDir())||info.isSymLink()||!mtpName(info.fileName()))return {};}if(!seen.contains(file)){seen.insert(file);result<<file;}if(device&&result.size()>maxMtpItems)return {};}
  return result;
 }
 static bool clipboardMoving(const QMimeData*m){return m&&(m->data("application/x-kde-cutselection")=="1"||m->data("x-special/gnome-copied-files").startsWith("cut\n"));}
 bool compatiblePaste(const QString&dest,const QMimeData*m)const{
  if(!m||mtpBusy||activeUsage())return false;
  if(dest.startsWith("mtp:/"))return mtpValidDestination(dest)&&!clipboardMoving(m)&&!m->hasFormat(mtpClipboardMime)&&!m->hasFormat(MtpClipboardCapability::mime)&&!m->hasFormat(archiveClipboardMime)&&!m->hasFormat(trashClipboardMime)&&!localClipboardFiles(m,true).isEmpty();
  if(!dest.startsWith('/')||::faccessat(AT_FDCWD,QFile::encodeName(dest).constData(),W_OK|X_OK,AT_EACCESS)!=0)return false;
  if(m->hasFormat(mtpClipboardMime)||m->hasFormat(MtpClipboardCapability::mime)){
   if(ownsMtpClipboardObject(m))return !admittedMtpPayload(ownedMtpClipboard).isEmpty();
   // Menus inspect format availability only. A real Paste authenticates
   // the current source and pins its exact local destination.
   return m->hasFormat(MtpClipboardCapability::mime);
  }
  for(const auto*type:{archiveClipboardMime,trashClipboardMime})if(m->hasFormat(type)){auto rows=QJsonDocument::fromJson(m->data(type)).array();if(rows.isEmpty())return false;for(const auto&v:rows)if(!v.isObject()||v.toObject().isEmpty())return false;return true;}
  return !localClipboardFiles(m).isEmpty();
 }
 void reconcileMtpCutClipboard(const std::shared_ptr<MtpGetWork>&work){
  if(!work->moving||!work->ownedCut||!mtp||mtp->token()!=work->token||clipboardGeneration!=work->clipboardReceipt||
     ownedMtpClipboard!=work->payload)return;
  const auto*m=QApplication::clipboard()->mimeData();
  if(!ownsMtpClipboardObject(m)||!clipboardMoving(m))return;
  // Confirmed moved items, and a current deletion without a success
  // receipt, must never be automatically offered for another move.
  // All later untouched sources still own their original live tickets.
  const auto retire=qMin(qsizetype(work->next)+(work->deletePending?1:0),work->rows.size());
  if(!retire)return; // no change; don't churn clipboard ownership
  QJsonArray completed,remaining;
  for(qsizetype i=0;i<work->rows.size();++i)(i<retire?completed:remaining).append(work->rows.at(i));
  releaseMtpRows(work->token,completed);
  // Update ownership before the clipboard dataChanged callback. Otherwise
  // syncMtpClipboard would release ALL old tickets, including this suffix.
  clipboardPaths.clear();copied.clear();cut=!remaining.isEmpty();
  if(remaining.isEmpty()){ownedMtpClipboard.clear();ownedMtpClipboardObject.clear();mtp->retainClipboard({});QApplication::clipboard()->clear();return;}
  ownedMtpClipboard=mtpPayload(work->token,remaining,true);
  auto*next=new QMimeData;next->setData(mtpClipboardMime,ownedMtpClipboard);next->setData("application/x-kde-cutselection","1");
  publishMtpClipboardObject(next);
 }
 void finishMtpGet(const std::shared_ptr<MtpGetWork>&work,QString error={}){
  reconcileMtpCutClipboard(work);
  invalidate(work->dest);if(usageSession)usageSession->invalidate(work->dest,true);
  if(path==work->dest)markDirectoryDirty();
  if(!error.isEmpty()){
   const auto remaining=work->moving?(work->deletePending?QStringLiteral("current source removal unconfirmed; later sources were not removed"):QStringLiteral("remaining sources were not removed")):QStringLiteral("source files were not removed");
   error=QString("%1 — %2 of %3 complete; %4").arg(error).arg(work->next).arg(work->rows.size()).arg(remaining);
  }
  const bool refreshDevice=work->moving;
  // Send the exact terminal receipt before the source task is retired.
  // The active source task/close guard still owns the worker and tickets.
  if(work->receipts&&work->receipts->finished){
   const bool cancelled=mtpCancelledClean;QPointer<Window> owner(this);
   work->receipts->finished(error.isEmpty()&&!cancelled,cancelled,work->next,error);
   if(!owner||shuttingDown)return;
  }
  endMtpWork(refreshDevice,error,error.isEmpty()?QString("%1 %2 files and %3 folders (%4 selected items)").arg(work->moving?"Moved":"Downloaded").arg(work->files).arg(work->folders).arg(work->next):QString());
 }
 static QString mtpLocalIdentity(const QString&file){
  struct stat st{};if(::lstat(QFile::encodeName(file).constData(),&st)!=0||!S_ISREG(st.st_mode))return {};
  return QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino)).arg(qlonglong(st.st_ctim.tv_sec)).arg(qlonglong(st.st_ctim.tv_nsec)).arg(qlonglong(st.st_size)).arg(qulonglong(st.st_mode));
 }
 void mtpGetNext(const std::shared_ptr<MtpGetWork>&work){
  if(shuttingDown)return;if(!mtp||mtp->token()!=work->token){finishMtpGet(work,"Device session expired");return;}
  if(work->next>=work->rows.size()){finishMtpGet(work);return;}
  if(mtpCancelPending){mtpCancelledClean=true;finishMtpGet(work,"Stopped before the next device item");return;}
  if(!work->parent||!work->parent->matches(work->dest)){finishMtpGet(work,"Download destination directory changed; device originals retained");return;}
  const auto row=work->rows[work->next].toObject();const auto name=row["name"].toString(),uri=row["uri"].toString(),ticket=row["ticket"].toString();
  if(!mtpName(name)||ticket.isEmpty()){finishMtpGet(work,"Invalid selected device file");return;}
  const auto dest=QDir(work->dest).filePath(name);
  const bool folder=row["folder"].toBool();
  if(folder&&work->moving){finishMtpGet(work,"Folder moves are not supported");return;}
  mtp->request(folder?"get-tree":"get",uri,dest,[this,work,row,uri,ticket,dest,folder](QByteArray reply){
   if(!work->parent->matches(work->dest)){finishMtpGet(work,"Download publication unconfirmed; destination directory changed, device originals retained");return;}
   if(!work->moving){
    if(folder){auto counts=mtpTreeCounts(QJsonDocument::fromJson(reply).object());if(!counts){finishMtpGet(work,"Device returned an invalid folder completion report; verify the destination before retrying");return;}work->files+=counts->files;work->folders+=counts->folders;}
    else ++work->files;
    ++work->next;mtpTaskProgress(work->next,work->rows.size());
    if(work->receipts&&work->receipts->progress){QPointer<Window> owner(this);work->receipts->progress(work->next);if(!owner||shuttingDown)return;}
    mtpGetNext(work);return;
   }
   // Source removal is a separate checked operation, and only follows a
   // successful no-clobber copy whose published inode still matches its
   // native receipt. Unknown-size transfers can be copied, never moved.
   bool ok=false;const auto size=row["size"].toString().toULongLong(&ok);const auto receipt=QString::fromUtf8(reply).trimmed();
   if(!ok||!mtpKnownSize(size)||receipt.isEmpty()||mtpLocalIdentity(dest)!=receipt||receipt.split(':').value(4)!=QString::number(size)||mtp->token()!=work->token||!work->parent->matches(work->dest)){finishMtpGet(work,"Copy retained; could not verify destination for source removal");return;}
   if(mtpCancelPending){mtpCancelledClean=true;finishMtpGet(work,"Download retained; device original was not removed");return;}
   work->deletePending=true;
   mtp->request("delete",uri,{},[this,work](QByteArray){work->deletePending=false;++work->files;++work->next;mtpTaskProgress(work->next,work->rows.size());mtpGetNext(work);},[this,work](QString error){finishMtpGet(work,"Copy retained; device source removal could not be confirmed: "+error);},ticket);
  },[this,work](QString error){finishMtpGet(work,error);},ticket,false,false,{},0,{},work->parent->identity());
 }
 bool downloadMtpPayload(const QByteArray&data,const QString&dest,bool forceCopy=false,
                         const QString&expectedParent={},std::shared_ptr<MtpGetReceipts> receipts={},
                         MtpCooperativeOrigin cooperativeOrigin=MtpCooperativeOrigin::Drag){
  const auto reject=[&](QString error,bool show=true){
   if(show)showOperationError(error);
   if(receipts&&receipts->finished)receipts->finished(false,false,0,std::move(error));
   return false;
  };
  const auto admitted=admittedMtpPayload(data);
  if(admitted.isEmpty())return reject("Device clipboard selection expired or incompatible destination");
  // Only a source-owned authenticated Copy can supply this parent
  // receipt. Clipboard admission additionally requires exact current
  // clipboard ownership; a drag receipt can never authorize Cut.
  if((receipts||!expectedParent.isEmpty())&&(!receipts||expectedParent.isEmpty()||!forceCopy||
      admitted["moving"].toBool()||
      (cooperativeOrigin==MtpCooperativeOrigin::Drag?data!=ownedMtpDrag:!currentCooperativeMtpClipboard(data))))
   return reject("Invalid cooperative MTP copy admission");
  auto parent=std::make_unique<MtpSession::DirectoryPin>(dest);
  if(!parent->matches(dest)||(!expectedParent.isEmpty()&&parent->identity()!=expectedParent))
   return reject("Download destination directory changed");
  const auto rows=admitted["rows"].toArray();const bool moving=!forceCopy&&admitted["moving"].toBool();
  // Validate every top-level name and local collision before the first
  // write. Individual tree requests then preflight all descendants and
  // atomically publish complete roots; earlier completed roots are retained.
  QSet<QString> names;for(const auto&v:rows){const auto row=v.toObject();const auto name=row["name"].toString();const auto key=name.toCaseFolded();
   if(!mtpName(name)||row["ticket"].toString().isEmpty()||names.contains(key))return reject("Device selection contains invalid or colliding destination names");names.insert(key);
   struct stat st{};const auto target=QFile::encodeName(QDir(dest).filePath(name));
   if(::lstat(target.constData(),&st)==0||errno!=ENOENT)return reject("A download destination already exists or cannot be checked; choose another folder");
  }
  const auto requestGeneration=generation;const auto origin=path;
  const auto clipboardReceipt=clipboardGeneration;
  const auto*clipboard=moving?QApplication::clipboard()->mimeData():nullptr;
  const bool ownedCut=moving&&ownedMtpClipboard==data&&ownsMtpClipboardObject(clipboard)&&clipboardMoving(clipboard);
  if(moving){if(!mtpMoveRows(rows)){showOperationError("Cannot safely move this selection");return false;}QMessageBox confirm(QMessageBox::Warning,"Move from device",QString("Copy %1 file(s) here and permanently remove their device originals only after verified downloads? Device deletion cannot be undone.").arg(rows.size()),QMessageBox::Yes|QMessageBox::Cancel,this);confirm.setDefaultButton(QMessageBox::Cancel);confirm.setTextFormat(Qt::PlainText);if(confirm.exec()!=QMessageBox::Yes||generation!=requestGeneration||path!=origin||admittedMtpPayload(data).isEmpty()||
    (ownedCut&&clipboardGeneration!=clipboardReceipt))return false;}
  if(!parent->matches(dest))return reject("Download destination directory changed");
  if(!beginMtpWork(receipts&&cooperativeOrigin==MtpCooperativeOrigin::Clipboard))return reject("Finish the current operation or reopen the MTP device",false);
  auto work=std::make_shared<MtpGetWork>();work->token=admitted["session"].toString();work->dest=dest;work->parent=std::move(parent);work->rows=rows;work->moving=moving;work->ownedCut=ownedCut;work->clipboardReceipt=clipboardReceipt;work->payload=data;work->receipts=std::move(receipts);
  beginMtpTask(moving?QStringLiteral("Move from device"):QStringLiteral("Copy from device"),dest,rows.size());
  if(work->receipts){
   QPointer<Window> owner(this);
   const bool admitted=work->receipts->started&&work->receipts->started();
   if(!owner||shuttingDown)return false;
   if(!admitted){finishMtpGet(work,"MTP recipient disconnected before copy admission");return false;}
  }
  mtpGetNext(work);return true;
 }
 void finishMtpPut(const std::shared_ptr<MtpPutWork>&work,QString error={}){
  if(!error.isEmpty())error=QString("%1 — %2 of %3 uploaded; unprocessed files were left unchanged").arg(error).arg(work->next).arg(work->paths.size());
  endMtpWork(true,error,error.isEmpty()?QString("Uploaded %1 files and %2 folders (%3 selected items)").arg(work->files).arg(work->folders).arg(work->next):QString());
 }
 static QString mtpUploadCollision(const QByteArray&raw,const QStringList&paths){
  if(raw.size()<4)return "Invalid MTP destination listing";
  const auto*p=reinterpret_cast<const uchar*>(raw.constData());const quint64 count=qFromLittleEndian<quint32>(p),base=4+32*count;
  if(count>1000000||base>quint64(raw.size()))return "Invalid MTP destination listing";
  QSet<QString> names;for(const auto&path:paths)names.insert(QFileInfo(path).fileName().toCaseFolded());
  for(quint64 i=0;i<count;++i){const auto*entry=p+4+32*i;const quint64 offset=qFromLittleEndian<quint32>(entry+16),length=qFromLittleEndian<quint32>(entry+20);
   if(offset>quint64(raw.size())-base||length>quint64(raw.size())-base-offset)return "Invalid MTP destination name";
   if(names.contains(QString::fromUtf8(reinterpret_cast<const char*>(p+base+offset),qsizetype(length)).toCaseFolded()))return "A selected upload name already exists on the device";
  }return {};
 }
 void mtpPutOne(const std::shared_ptr<MtpPutWork>&work){
  if(shuttingDown)return;if(!mtp||mtp->token()!=work->token){finishMtpPut(work,"Device session expired");return;}
  if(mtpCancelPending){mtpCancelledClean=true;finishMtpPut(work,"Stopped before the next upload");return;}
  const bool folder=work->directories[work->next];mtp->request(folder?"put-tree":"put",work->dest,work->paths[work->next],[this,work,folder](QByteArray reply){
   if(folder){auto counts=mtpTreeCounts(QJsonDocument::fromJson(reply).object());if(!counts){finishMtpPut(work,"Device returned an invalid folder completion report; refresh before retrying");return;}work->files+=counts->files;work->folders+=counts->folders;}
   else ++work->files;
   ++work->next;mtpTaskProgress(work->next,work->paths.size());mtpPutNext(work);
  },[this,work](QString error){finishMtpPut(work,error);});
 }
 void mtpPutNext(const std::shared_ptr<MtpPutWork>&work){
  if(shuttingDown)return;if(!mtp||mtp->token()!=work->token){finishMtpPut(work,"Device session expired");return;}if(work->next>=work->paths.size()){finishMtpPut(work);return;}
  if(mtpCancelPending){mtpCancelledClean=true;finishMtpPut(work,"Stopped before the next upload");return;}
  // First listing preflights collisions for the entire set, off the GUI
  // thread. Re-scan before each later root because mutation invalidates
  // destination admission; the native worker preflights each subtree.
  mtp->request("scan",work->dest,{},[this,work](QByteArray listing){
   if(work->next){mtpPutOne(work);return;}
   auto*w=new QFutureWatcher<QString>(this);connect(w,&QFutureWatcherBase::finished,this,[this,w,work]{auto error=w->result();w->deleteLater();if(shuttingDown)return;if(!error.isEmpty())finishMtpPut(work,error);else mtpPutOne(work);});
   w->setFuture(QtConcurrent::run([listing=std::move(listing),paths=work->paths]{return mtpUploadCollision(listing,paths);}));
  },[this,work](QString error){finishMtpPut(work,error);},{},false,true);
 }
 bool uploadMtpFiles(const QString&dest,const QStringList&files){
  if(!mtpValidDestination(dest)||files.isEmpty()||files.size()>maxMtpItems){showOperationError("Choose a writable device folder and local files or folders");return false;}
  QSet<QString> names;QList<bool> directories;
  for(const auto&file:files){QFileInfo info(file);const auto name=info.fileName(),key=name.toCaseFolded();if(!info.isAbsolute()||(!info.isFile()&&!info.isDir())||info.isSymLink()||!mtpName(name)||names.contains(key)){showOperationError("Upload selection contains a symlink, unsupported item or colliding name");return false;}names.insert(key);directories.append(info.isDir());}
  if(!beginMtpWork())return false;mtpListingToken.clear();auto work=std::make_shared<MtpPutWork>();work->token=mtp->token();work->dest=dest;work->paths=files;work->directories=directories;beginMtpTask(QStringLiteral("Copy to device"),dest,files.size());mtpPutNext(work);return true;
 }
 void finishMtpDelete(const std::shared_ptr<MtpDeleteWork>&work,QString error={}){
  releaseMtpRows(work->token,work->rows);
  if(!error.isEmpty())error=work->attempted?QString(mtpCancelledClean?"%1 — %2 of %3 selected items completely removed; no further items were started":"%1 — %2 of %3 selected items completely removed; remaining items were not started and the last requested item may have changed").arg(error).arg(work->next).arg(work->rows.size()):error+QStringLiteral(" — no items were removed");
  endMtpWork(work->attempted,error,error.isEmpty()?QString("Deleted %1 selected device item(s)").arg(work->next):QString());
 }
 void cancelMtpDelete(const std::shared_ptr<MtpDeleteWork>&work,QString message,bool userCancelled=false){
  mtpCancelledClean=userCancelled;
  if(work->planRow>=0&&!work->planToken.isEmpty()&&mtp&&mtp->token()==work->token){
   const auto row=work->rows[work->planRow].toObject();const auto plan=std::exchange(work->planToken,QString{});work->planRow=-1;
   mtp->request("cancel-tree-plan",row["uri"].toString(),{},[this,work,message](QByteArray){finishMtpDelete(work,message);},[this,work,message](QString error){mtpCancelledClean=false;finishMtpDelete(work,message+". "+error);},plan);return;
  }
  finishMtpDelete(work,message);
 }
 bool readMtpDeletePlan(const std::shared_ptr<MtpDeleteWork>&work,int index,const QByteArray&reply){
  const auto object=QJsonDocument::fromJson(reply).object();const auto token=mtpPlanToken(object);const auto counts=mtpTreeCounts(object);
  if(token.isEmpty())return false;
  work->planRow=index;work->planToken=token;if(!counts)return false;work->planCounts=*counts;return true;
 }
 void confirmMtpTree(const std::shared_ptr<MtpDeleteWork>&work,int index){
  if(mtpCancelPending){cancelMtpDelete(work,"Stopped before folder deletion",true);return;}
  if(!mtp||mtp->token()!=work->token||work->planRow!=index||work->planToken.isEmpty()){cancelMtpDelete(work,"Device folder plan expired");return;}
  const auto row=work->rows[index].toObject();const auto summary=mtpCountText(work->planCounts);
  QMessageBox confirm(QMessageBox::Warning,"Delete device folder permanently",QString("Permanently delete the device folder “%1” and all its contents?\n\n%2 (including the selected folder).\n\nThe device cannot undo this deletion.").arg(row["name"].toString(),summary),QMessageBox::Yes|QMessageBox::Cancel,this);
  confirm.setDefaultButton(QMessageBox::Cancel);confirm.setTextFormat(Qt::PlainText);
  if(confirm.exec()!=QMessageBox::Yes||mtpCancelPending){cancelMtpDelete(work,"Stopped at folder confirmation",true);return;}
  if(mtp->token()!=work->token){cancelMtpDelete(work,"Device session expired");return;}
  const auto plan=std::exchange(work->planToken,QString{});work->planRow=-1;work->attempted=true;mtpListingToken.clear();
  mtp->request("delete-tree",row["uri"].toString(),{},[this,work](QByteArray reply){
   if(!mtpTreeCounts(QJsonDocument::fromJson(reply).object())){finishMtpDelete(work,"Invalid device deletion completion report; refresh before retrying");return;}
   ++work->next;mtpTaskProgress(work->next,work->rows.size());mtpDeleteNext(work);
  },[this,work](QString error){finishMtpDelete(work,error);},plan,true);
 }
 void mtpDeleteNext(const std::shared_ptr<MtpDeleteWork>&work){
  if(shuttingDown)return;if(work->next>=work->order.size()){finishMtpDelete(work);return;}
  if(mtpCancelPending){cancelMtpDelete(work,"Stopped before the next device deletion",true);return;}
  if(!mtp||mtp->token()!=work->token){cancelMtpDelete(work,"Device session expired");return;}
  const int index=work->order[work->next];const auto row=work->rows[index].toObject();
  if(row["folder"].toBool()){
   if(work->planRow==index&&!work->planToken.isEmpty()){confirmMtpTree(work,index);return;}
   // There is only one live native plan. Other selected folder previews
   // were checked before mutation; each gets a fresh exact plan and
   // explicit confirmation immediately before its own deletion.
   work->planRow=-1;work->planToken.clear();
   mtp->request("plan-delete-tree",row["uri"].toString(),{},[this,work,index](QByteArray reply){if(!readMtpDeletePlan(work,index,reply)){cancelMtpDelete(work,"Invalid device folder deletion plan");return;}confirmMtpTree(work,index);},[this,work](QString error){finishMtpDelete(work,error);},row["ticket"].toString());return;
  }
  work->attempted=true;mtpListingToken.clear();
  mtp->request("delete",row["uri"].toString(),{},[this,work](QByteArray){++work->next;mtpTaskProgress(work->next,work->rows.size());mtpDeleteNext(work);},[this,work](QString error){finishMtpDelete(work,error);},row["ticket"].toString());
 }
 void preflightMtpDelete(const std::shared_ptr<MtpDeleteWork>&work){
  if(shuttingDown)return;
  if(mtpCancelPending){cancelMtpDelete(work,"Stopped before deletion",true);return;}if(!mtp||mtp->token()!=work->token){cancelMtpDelete(work,"Device session expired");return;}
  while(work->preflight<work->rows.size()){
   const int index=work->preflight++;const auto row=work->rows[index].toObject();
   if(!row["folder"].toBool()){
    bool ok=false;const auto size=row["size"].toString().toULongLong(&ok);const bool known=ok&&mtpKnownSize(size);
    if(!addMtpCounts(work->total,MtpTreeCounts{1,0,known?size:0,known?0ull:1ull})){cancelMtpDelete(work,"Selected device sizes exceed the confirmation limit");return;}
    continue;
   }
   // Preflight every folder before the first destructive request. The
   // latest native plan replaces the prior one, so retain only its token.
   work->planRow=-1;work->planToken.clear();
   mtp->request("plan-delete-tree",row["uri"].toString(),{},[this,work,index](QByteArray reply){
    if(!readMtpDeletePlan(work,index,reply)||!addMtpCounts(work->total,work->planCounts)){cancelMtpDelete(work,"Invalid or oversized device folder deletion plan");return;}
    preflightMtpDelete(work);
   },[this,work](QString error){finishMtpDelete(work,error);},row["ticket"].toString());return;
  }
  // Reuse the last complete plan to avoid re-enumerating that tree. All
  // other folders are freshly planned before their individual approval.
  if(work->planRow>=0)work->order.append(work->planRow);
  for(int i=0;i<work->rows.size();++i)if(i!=work->planRow&&work->rows[i].toObject()["folder"].toBool())work->order.append(i);
  for(int i=0;i<work->rows.size();++i)if(!work->rows[i].toObject()["folder"].toBool())work->order.append(i);
  // A single folder already has its exact plan. One precise approval
  // suffices; the aggregate step is reserved for multiple selected roots.
  if(work->rows.size()==1&&work->planRow>=0){mtpDeleteNext(work);return;}
  const auto detail=work->total.folders?QStringLiteral("Each selected folder will require confirmation of its exact current tree plan. "):QString();
  QMessageBox confirm(QMessageBox::Warning,"Delete permanently",QString("Permanently delete %1 selected device item(s)?\n\n%2.\n\n%3This does not use Trash and cannot be undone.").arg(work->rows.size()).arg(mtpCountText(work->total),detail),QMessageBox::Yes|QMessageBox::Cancel,this);
  confirm.setDefaultButton(QMessageBox::Cancel);confirm.setTextFormat(Qt::PlainText);
  if(confirm.exec()!=QMessageBox::Yes||mtpCancelPending){cancelMtpDelete(work,"Deletion canceled",true);return;}if(mtp->token()!=work->token){cancelMtpDelete(work,"Device session expired");return;}
  mtpDeleteNext(work);
 }
 void deleteMtpSelection(){
  auto rows=mtpSelectionRows(true,true);if(rows.isEmpty()){showOperationError("No safely deletable device items selected");return;}
  pinMtpRows(rows,[this](QString token,QJsonArray rows){auto work=std::make_shared<MtpDeleteWork>();work->token=token;work->rows=rows;beginMtpTask(QStringLiteral("Delete from device"),path,rows.size());preflightMtpDelete(work);});
 }
 void mtpNamedMutation(const QString&op){
  if(!mtpValidDestination(path))return;const auto source=path,token=mtp->token();const auto requestGeneration=generation;QString uri=source,initial;
  if(op=="rename"){const auto rows=mtpSelectionRows(true,false);if(rows.size()!=1)return;const auto row=rows.first().toObject();uri=row["uri"].toString();initial=row["name"].toString();}
  bool ok=false;const auto name=askFileName(this,op=="rename"?"Rename device item":"New device folder",op=="rename"?"New name":"Folder name",op=="rename"?initial:QStringLiteral("New Folder"),op=="rename"?"Rename":"Create",&ok);
  if(!ok||name==initial)return;if(!mtpName(name)){showOperationError("Invalid device filename");return;}
  if(path!=source||generation!=requestGeneration||mtp->token()!=token||!mtpValidDestination(source)||!beginMtpWork())return;mtpListingToken.clear();beginMtpTask(op=="rename"?QStringLiteral("Rename device item"):QStringLiteral("Create device folder"),source,1,false);
  mtp->request(op,uri,name,[this](QByteArray){endMtpWork(true,{},"Device updated");},[this](QString error){endMtpWork(true,error);});
 }
 void mtpOperation(const QString&op){
  if(!mtpListed()){showOperationError("Wait for the device folder to finish loading");return;}
  if(op=="copy"||op=="cut"){copyMtpSelection(op=="cut");return;}
  if(op=="delete"||op=="trash"){deleteMtpSelection();return;}
  if(op=="mkdir"||op=="rename"){mtpNamedMutation(op);return;}
  if(op=="paste"){const auto*m=QApplication::clipboard()->mimeData();if(!compatiblePaste(path,m)){showOperationError("Copy local files or folders first; device-to-device and moving local originals to MTP are not supported");return;}uploadMtpFiles(path,localClipboardFiles(m,true));}
 }
 void startMtpDrag(){
  if(!mtpListed()||cooperativeMtpOutgoing)return;const auto rows=mtpSelectionRows(true,false);if(rows.isEmpty()){showOperationError("Select device files or folders to copy");return;}
  if(!grid)return;const auto gesture=grid->dragGesture(),tab=activeTabIdentity(),requestGeneration=generation;const auto origin=path;
  const QPointer<Window> owner(this);const QPointer<FileGrid> source(grid);
  pinMtpRows(rows,[owner,source,gesture,tab,requestGeneration,origin](QString token,QJsonArray rows){
   if(!owner)return;owner->endMtpWork();
   if(!source||!owner->mtp||!source->heldDrag(gesture)||owner->mtp->token()!=token||owner->generation!=requestGeneration||owner->path!=origin||owner->activeTabIdentity()!=tab||owner->view!=source.data()){
    owner->releaseMtpRows(token,rows);return;
   }
   owner->runCooperativeMtpDrag(source,token,rows,tab,requestGeneration,origin);
  });
 }
