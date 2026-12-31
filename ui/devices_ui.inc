// Included inside Window alongside the other virtual directory handlers.
// Local/MTP/Trash continue through their existing native paths. The current
// reviewed linked browser has no generic legacy folder/volume fallback.
QTreeWidgetItem *linkedRoot=nullptr;

template<class Work,class Done>
void deviceMutationWorker(QString op, QString detail, Work work, Done done) {
 if (shuttingDown) return;
 DeviceMutationTask::start(this,operationTasks,operationTitle(op),std::move(detail),std::move(work),
  [this,done=std::move(done)](QString error){if(!shuttingDown)done(std::move(error));});
}
void cancelDeviceListing(){
 if(auto read=std::exchange(typedProjection,nullptr))read->cancel();
 cancelBroadListing();
 // The retained pane owns its source session, not this presentation scan.
 // Exact generation guards suppress stale UI commits; closing a tab retires
 // the original worker. No generic process or new request per visible row.
}
void listDevices(QString p,quint64 id,bool record,int cursor,bool force=false){
 if(LinkedDevices::sharedInside(p)){listBroadDevices(std::move(p),id,record,cursor);return;}
 typedListDevices(std::move(p),id,record,cursor,force);
}
void activateDevice(QModelIndex i){if(model.safe(i.row())){if(LinkedDevices::sharedInside(path))activateBroadDevice(model.file(i.row()));else typedActivateRow(model.file(i.row()));}}
void deviceOperation(QString op){if(LinkedDevices::sharedInside(path)){broadOperation(op);return;}if(op=="copy"){typedCopySelection();return;}status->setText("This reviewed shared folder supports reading and Copy to a local folder.");}
