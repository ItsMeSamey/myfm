// Explicit account/device-grant file route. Distinct from reviewed
// read/copy exports; never opened as a fallback when reviewed access fails.
struct BroadPane {
 QHash<QString,LinkedDevices::Folder> folders;
 QString shown;
 LinkedDevices::Listing visible;
};
struct BroadNavigation{QString route;quint64 tab,generation;bool record;int cursor;LinkedDevices::Folder owner;};
QHash<quint64,BroadPane> broadPanes;
std::optional<QHash<QString,LinkedDevices::Folder>> pendingBroadTab;
QPointer<QFutureWatcher<LinkedDevices::Listing>> broadWatcher;
std::shared_ptr<LinkedDevices::ListingRead> broadRead;
std::optional<BroadNavigation> broadQueued;
void cancelBroadListing(){broadQueued.reset();if(broadRead)broadRead->cancel();}
bool broadCurrent(const BroadNavigation&r)const{return !shuttingDown&&activeTabIdentity()==r.tab&&generation==r.generation;}
const BroadPane* broadPage()const{
 if(!LinkedDevices::sharedInside(path)||!stableRows())return nullptr;
 const auto at=broadPanes.constFind(activeTabIdentity());return at!=broadPanes.cend()&&at->shown==path?&*at:nullptr;
}
void broadRetireTab(quint64 tab){broadPanes.remove(tab);if(tab==activeTabIdentity())cancelBroadListing();}
void startBroadNavigation(BroadNavigation r){
 if(!broadCurrent(r))return;
 auto original=std::make_shared<LinkedDevices::ListingRead>();broadRead=original;
 auto *watch=new QFutureWatcher<LinkedDevices::Listing>(this);broadWatcher=watch;
 QPointer<Window> self(this);
 connect(watch,&QFutureWatcherBase::finished,this,[self,r,watch,original]{
  auto listing=watch->future().takeResult();watch->deleteLater();
  if(!self||self->broadWatcher!=watch||self->broadRead!=original)return;
  self->broadWatcher=nullptr;self->broadRead.reset();
  if(self->broadCurrent(r)&&original->admitted()){
   if(!listing.error.isEmpty())self->navigationFailed(r.generation,listing.error);
   else{
    auto payload=std::make_shared<LinkedDevices::Listing>(std::move(listing));
    // The model owns the parse input. Keep only the operation receipts
    // on the tab after accepting it, without pinning the packet as well.
    self->model.load(std::move(payload->packet),[self,r,payload](bool accepted){
     if(!self||!self->broadCurrent(r))return;
     if(!accepted){self->navigationFailed(r.generation,"Invalid device folder listing");return;}
     auto &state=self->broadPanes[r.tab];
     // Only the exact accepted listing may update this tab's receipts.
     for(auto it=payload->folders.cbegin();it!=payload->folders.cend();++it)state.folders.insert(it.key(),it.value());
     state.visible=*payload;state.shown=r.route;self->typedVisible={};
     self->tabStates[self->activeTab].linkedOwner.reset();
     self->commitDirectory(r.route,r.record,r.cursor);
     self->gridDelegate->setRemoteListing(r.route,payload->ids,payload->thumbnailVersions);self->broadHighlightPeer();
    });
   }
  }
  if(self->broadQueued){auto queued=std::exchange(self->broadQueued,std::nullopt);if(self->broadCurrent(*queued))self->startBroadNavigation(*queued);}
 });
 watch->setFuture(QtConcurrent::run([r,original]{return LinkedDevices::list(r.route,r.owner,original,true);}));
}
void listBroadDevices(QString route,quint64 gen,bool record,int cursor){
 if(route==LinkedDevices::sharedRoot){navigate(LinkedDevices::root);return;}
 const auto tab=activeTabIdentity();auto &state=broadPanes[tab];
 const auto owner=state.folders.value(route);
 if(route!=LinkedDevices::sharedRoot&&owner.id.isEmpty()){
  navigationFailed(gen,"Original device folder selection is unavailable. Open it from Device files.");return;
 }
 BroadNavigation request{std::move(route),tab,gen,record,cursor,owner};
 if(broadWatcher){if(broadRead)broadRead->cancel();broadQueued=request;return;}
 startBroadNavigation(request);
}
// The reviewed catalog row names a peer, not a filesystem capability.
// Construct an explicit broad selection query from that exact authenticated
// peer identity; the service independently validates current roster/host.
void openBroadPeer(const TypedLinkedListing::Row&row,bool newTab){
 if(!typedCatalog||row.kind!=TypedLinkedListing::Row::Kind::DeviceFiles)return;
 const auto *peer=typedCatalog->connectedPeerAuthority(row.peerAuthority);
 if(!peer||row.handle!=typedCatalog->catalog.account+"_"+peer->peer)return;
 const auto route=LinkedDevices::child(LinkedDevices::sharedRoot,peer->route.section('/',-1));
 if(newTab){pendingBroadTab=QHash<QString,LinkedDevices::Folder>{{route,{row.handle,false}}};addTab(route);pendingBroadTab.reset();return;}
 auto &state=broadPanes[activeTabIdentity()];state.folders.insert(route,{row.handle,false});
 navigate(route,true,true);
}
const TypedLinkedListing::Row* broadCurrentPeer()const{
 if(!typedCatalog||!LinkedDevices::sharedInside(path))return nullptr;
 const auto state=broadPanes.constFind(activeTabIdentity());if(state==broadPanes.cend())return nullptr;
 const auto first=path.mid(LinkedDevices::sharedRoot.size()).section('/',0,0);
 const auto id=state->folders.value(LinkedDevices::child(LinkedDevices::sharedRoot,first)).id;
 const auto prefix=typedCatalog->catalog.account+"_";
 if(!id.startsWith(prefix))return nullptr;
 return typedCatalog->connectedPeer(id.mid(prefix.size()));
}
void broadHighlightPeer(){
 const auto *peer=broadCurrentPeer();if(!peer||!linkedRoot||!side)return;
 QSignalBlocker block(side);
 for(int i=0;i<linkedRoot->childCount();++i){auto *item=linkedRoot->child(i);
  if(item->data(0,typedPeerIdentityRole).toString()==peer->peerAuthority){side->setCurrentItem(item);return;}}
}
void broadUp(){
 if(path.count('/')>1){navigate(LinkedDevices::up(path));return;}
 const auto *peer=broadCurrentPeer();if(peer)typedNavigatePeer(peer->route,peer->peerAuthority);else linkedUpToLocal();
}
void openBroadFile(const QString&label,const QString&route,const QString&id){
 if(id.isEmpty()||!remotePreviewName(label)){showOperationError("Original linked file unavailable");return;}
 if(remotePreviewRead){showOperationError("A linked file is already opening");return;}
 auto lease=std::make_shared<QTemporaryDir>();if(!lease->isValid()){showOperationError("Cannot create private linked file preview");return;}
 const auto task=operationTasks.begin("Open linked file",label);if(!task)return;
 auto read=std::make_shared<LinkedDevices::ListingRead>();remotePreviewRead=read;
 operationTasks.setCancelHandler(task,[read]{return read->cancel();},"Cancel open");
 const auto tab=activeTabIdentity(),gen=generation;const auto original=path;QPointer<Window> self(this);
 auto *watch=new QFutureWatcher<QString>(this);
 connect(watch,&QFutureWatcherBase::finished,this,[self,watch,read,lease,label,task,tab,gen,original]{
  QString error;try{error=watch->result();}catch(...){error="Linked file open failed unexpectedly";}
  watch->deleteLater();if(!self||self->shuttingDown)return;
  self->finishRemotePreview(read,task,tab,gen,original,lease,label,error,!read->admitted());
 });
 watch->setFuture(QtConcurrent::run(DeviceMutationTask::workers(),[read,lease,route,id]{return LinkedDevices::previewFile(route,id,lease->path(),read);}));
}
void activateBroadDevice(const QString&label,bool newTab=false){
 const auto *state=broadPage();if(!state)return;const auto route=LinkedDevices::child(path,label);
 const auto folder=state->visible.folders.value(route);
 if(folder.id.isEmpty()){if(state->visible.trash){showOperationError("Restore this item before opening it");return;}if(!newTab)openBroadFile(label,route,state->visible.ids.value(route));return;}
 if(newTab){pendingBroadTab=state->folders;addTab(route);pendingBroadTab.reset();}
 else navigate(route);
}
struct BroadClipboardData{QStringList paths;QHash<QString,QString> ids;bool moving=false;};
static constexpr const char *broadClipboardMime="application/x-myfm-native-device-files";
struct BroadClipboard final:QMimeData{
 std::shared_ptr<BroadClipboardData> data;
 explicit BroadClipboard(std::shared_ptr<BroadClipboardData>d):data(std::move(d)){setData(broadClipboardMime,"1");}
};
std::shared_ptr<BroadClipboardData> broadClipboardOwner(const QMimeData*m)const{
 const auto *owned=dynamic_cast<const BroadClipboard*>(m);return owned?owned->data:nullptr;
}
QStringList broadSelection()const{
 QStringList paths;const auto *state=broadPage();if(!state||!view)return paths;
 QSet<QString> seen;
 for(const auto &i:view->selectionModel()->selectedIndexes()){
  if(i.column()!=0||!model.safe(i.row()))continue;
  const auto item=LinkedDevices::child(path,model.file(i.row()));
  if(!state->visible.ids.contains(item)||seen.contains(item))continue;seen.insert(item);paths<<item;
 }
 return paths;
}
bool broadPasteAvailable(const QString&dest,const QMimeData*m)const{
 if(!m||activeUsage()||mtpBusy||archivePath(dest)||trashBrowsePath(dest))return false;
 const auto original=broadClipboardOwner(m);
 if(LinkedDevices::sharedInside(dest)){
  const auto *state=broadPage();if(!state||state->shown!=dest||!state->visible.writable||state->visible.trash||state->visible.folder.isEmpty())return false;
  if(original)return !original->paths.isEmpty();
  const auto urls=m->urls();return !urls.isEmpty()&&std::all_of(urls.begin(),urls.end(),[](const QUrl&u){return u.isLocalFile()&&u.toLocalFile().startsWith('/');});
 }
 return dest.startsWith('/')&&original&&!original->paths.isEmpty();
}
void broadPaste(const QMimeData*m){
 if(!broadPasteAvailable(path,m))return;
 const auto original=broadClipboardOwner(m);QStringList sources;QHash<QString,QString> expected;bool move=false;
 if(original){sources=original->paths;expected=original->ids;move=original->moving;}
 else{for(const auto&url:m->urls())sources<<url.toLocalFile();move=m->data("application/x-kde-cutselection")=="1"||m->data("x-special/gnome-copied-files").startsWith("cut\n");}
 const auto destination=path;if(LinkedDevices::sharedInside(destination)){const auto *state=broadPage();if(!state)return;expected.insert(destination,state->visible.folder);}
 const auto tab=activeTabIdentity(),gen=generation;QPointer<QMimeData> clipboard(const_cast<QMimeData*>(m));
 deviceMutationWorker(move?"move":"copy",destination,[sources,destination,move,expected]{return LinkedDevices::transfer(sources,destination,move,expected);},
 [this,tab,gen,destination,move,clipboard](QString error){
  if(!error.isEmpty())showOperationError(error);
  else if(move&&clipboard&&QApplication::clipboard()->mimeData()==clipboard.data())QApplication::clipboard()->clear();
  if(activeTabIdentity()==tab&&generation==gen&&path==destination)refresh(true);
 });
}
void broadOperation(QString op){
 const auto *state=broadPage();if(!state)return;
 const auto page=state->visible;const auto route=path;const auto tab=activeTabIdentity(),gen=generation;auto paths=broadSelection();
 QHash<QString,QString> expected;for(const auto&item:paths)expected.insert(item,page.ids.value(item));
 auto finish=[this,tab,gen,route](QString error){if(!error.isEmpty())showOperationError(error);if(activeTabIdentity()==tab&&generation==gen&&path==route)refresh(true);};
 if(op=="copy"||op=="cut"){
  if(paths.isEmpty()||page.trash)return;
  if(op=="cut"&&std::any_of(paths.begin(),paths.end(),[&](const QString&p){return !page.removable.contains(p);}))return;
  auto data=std::make_shared<BroadClipboardData>();data->paths=paths;data->ids=expected;data->moving=op=="cut";
  clipboardPaths.clear();copied.clear();cut=false;QApplication::clipboard()->setMimeData(new BroadClipboard(std::move(data)));return;
 }
 if(op=="paste"){broadPaste(QApplication::clipboard()->mimeData());return;}
 if(op=="mkdir"||op=="rename"){
  if(!page.writable||page.trash||page.folder.isEmpty()||(op=="rename"&&(paths.size()!=1||!page.removable.contains(paths.first()))))return;
  const auto id=op=="mkdir"?page.folder:expected.value(paths.first());bool accepted=false;
  const auto name=QInputDialog::getText(this,op=="mkdir"?"New folder":"Rename","Name",QLineEdit::Normal,op=="rename"?paths.first().section('/',-1):QString(),&accepted);
  if(!accepted||name.isEmpty()||activeTabIdentity()!=tab||generation!=gen||path!=route)return;
  deviceMutationWorker(op,name,[route,id,op,name]{return LinkedDevices::change(route,id,op,name);},finish);return;
 }
 if(op=="mount"||op=="unmount"){
  if(paths.size()!=1||!(op=="mount"?page.mountable:page.unmountable).contains(paths.first()))return;
  const auto item=paths.first(),id=expected.value(item);deviceMutationWorker(op,item,[item,id,op]{return LinkedDevices::changePartition(item,id,op);},finish);return;
 }
 if(op=="trash"||op=="delete"||op=="restore"){
  if(paths.isEmpty()||(op=="restore"&&!page.trash))return;
  const auto &allowed=op=="trash"?page.trashable:page.removable;
  if(std::any_of(paths.begin(),paths.end(),[&](const QString&p){return !allowed.contains(p);}))return;
  if(op=="delete"&&QMessageBox::question(this,"Delete permanently",QString("Permanently delete %1 selected item(s)?").arg(paths.size()),QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes)return;
  if(activeTabIdentity()!=tab||generation!=gen||path!=route)return;
  deviceMutationWorker(op,route,[paths,expected,op]{return LinkedDevices::changeItems(paths,op,expected);},finish);
 }
}
