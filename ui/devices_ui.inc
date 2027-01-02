// Included inside Window alongside the other virtual directory handlers.
// Local/MTP/Trash continue through their existing native paths. The current
// reviewed linked browser has no generic legacy folder/volume fallback.
QTreeWidgetItem *linkedRoot=nullptr;
std::shared_ptr<LinkedDevices::ListingRead> remotePreviewRead,remotePreviewLaunchRead;
QList<std::shared_ptr<QTemporaryDir>> remotePreviewLeases;
static bool remotePreviewName(const QString&name){
 return LinkedRouteOwner::opaque(name,255)&&name!="."&&name!=".."&&!name.contains('/')&&!name.contains(QChar(92));
}
bool remotePreviewCurrent(const std::shared_ptr<LinkedDevices::ListingRead>&read,quint64 tab,quint64 gen,const QString&route)const{
 return !shuttingDown&&remotePreviewRead==read&&read->admitted()&&activeTabIdentity()==tab&&generation==gen&&path==route&&stableRows();
}
void cancelRemotePreview(){if(auto read=std::exchange(remotePreviewRead,nullptr))read->cancel();if(auto read=std::exchange(remotePreviewLaunchRead,nullptr))read->cancel();}
void finishRemotePreview(const std::shared_ptr<LinkedDevices::ListingRead>&read,quint64 task,quint64 tab,quint64 gen,const QString&route,const std::shared_ptr<QTemporaryDir>&lease,const QString&name,QString error,bool cancelledKnown){
 const bool current=remotePreviewCurrent(read,tab,gen,route);
 if(remotePreviewRead==read)remotePreviewRead.reset();
 const bool obsoleteCompleted=!current&&error.isEmpty();
 if(obsoleteCompleted)error="Linked file open cancelled";
 if(error.isEmpty()){
  const auto target=lease->filePath(name);const QFileInfo file(target);
  if(!remotePreviewName(name)||!file.isFile()||file.isSymLink()||file.canonicalFilePath()!=target)error="Verified local preview unavailable";
  else{
   remotePreviewLeases.append(lease);
   if(auto old=std::exchange(remotePreviewLaunchRead,read))old->cancel();
   openLocalFiles({target},false,false,lease,read,[this,read,task,tab,gen,route](QString launchError,bool cancelled){
    const bool shown=remotePreviewLaunchRead==read&&activeTabIdentity()==tab&&generation==gen&&path==route;
    if(remotePreviewLaunchRead==read)remotePreviewLaunchRead.reset();
    if(cancelled)operationTasks.acknowledgeCancellation(task);
    operationTasks.finish(task,launchError.isEmpty(),launchError);
    if(shown&&!cancelled&&!launchError.isEmpty())showOperationError(launchError);
   });
   return;
  }
 }
 if(obsoleteCompleted||cancelledKnown)operationTasks.acknowledgeCancellation(task);
 operationTasks.finish(task,error.isEmpty(),error);
 if(current&&!cancelledKnown&&!error.isEmpty())showOperationError(error);
}

template<class Work,class Done>
void deviceMutationWorker(QString op, QString detail, Work work, Done done) {
 if (shuttingDown) return;
 DeviceMutationTask::start(this,operationTasks,operationTitle(op),std::move(detail),std::move(work),
  [this,done=std::move(done)](QString error){if(!shuttingDown)done(std::move(error));});
}
void cancelDeviceListing(){
 cancelRemotePreview();
 if(auto read=std::exchange(typedProjection,nullptr))read->cancel();
 cancelBroadListing();
 // The retained pane owns its source session, not this presentation scan.
 // Exact generation guards suppress stale UI commits; closing a tab retires
 // the original worker. No generic process or new request per visible row.
}
void showLinkedSidebar(bool explicitRequest=true){
 if(linkedRoot&&side){linkedRoot->setExpanded(true);side->scrollToItem(linkedRoot);side->setFocus(Qt::OtherFocusReason);
  if(linkedRoot->childCount()>0){QSignalBlocker block(side);side->setCurrentItem(linkedRoot->child(0));}}
 if(!explicitRequest)return;
 QPointer<Window> self(this);refreshTypedCatalog([self](QString error){
  if(!self||self->shuttingDown)return;
  if(!error.isEmpty())self->showOperationError(error);
  else if(!self->linkedRoot||!self->linkedRoot->childCount())self->showOperationError("No connected linked devices");
 });
}
void linkedUpToLocal(){
 for(int i=pos-1;i>=0;--i){if(!LinkedDevices::inside(history.value(i))){navigate(history.value(i),false,false,i);return;}}
 navigate(QDir::homePath());
}
void listDevices(QString p,quint64 id,bool record,int cursor,bool force=false){
 if(LinkedDevices::sharedInside(p)){listBroadDevices(std::move(p),id,record,cursor);return;}
 typedListDevices(std::move(p),id,record,cursor,force);
}
void activateDevice(QModelIndex i){if(model.safe(i.row())){if(LinkedDevices::sharedInside(path))activateBroadDevice(model.file(i.row()));else typedActivateRow(model.file(i.row()));}}
void deviceOperation(QString op){if(LinkedDevices::sharedInside(path)){broadOperation(op);return;}if(op=="copy"){typedCopySelection();return;}status->setText("This reviewed shared folder supports reading and Copy to a local folder.");}
