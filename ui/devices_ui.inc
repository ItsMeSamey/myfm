// Included inside Window alongside the other virtual directory handlers.
LinkedDevices::Listing devicePage;
// GUI-thread only. Workers receive one copied handle, never a shared cache.
QHash<QString,LinkedDevices::Folder> deviceFolders;
QPointer<QMimeData> deviceClipboard;
QHash<QString,QString> deviceSources;
bool deviceCut = false;

template<class Work, class Done>
void deviceWorker(Work work, Done done) {
 auto *watch = new QFutureWatcher<decltype(work())>(this);
 connect(watch,&QFutureWatcherBase::finished,this,[this,watch,done] {
  watch->deleteLater();
  if (!shuttingDown) done(watch->result());
 });
 watch->setFuture(QtConcurrent::run(std::move(work)));
}

template<class Work,class Done>
void deviceMutationWorker(QString op, QString detail, Work work, Done done) {
 if (shuttingDown) return;
 DeviceMutationTask::start(this,operationTasks,operationTitle(op),std::move(detail),std::move(work),
  [this,done=std::move(done)](QString error){if(!shuttingDown)done(std::move(error));});
}

QTreeWidgetItem *linkedRoot = nullptr;
void updatePeers(const LinkedDevices::Listing &page) {
 deviceFolders=page.folders;
 if (!linkedRoot) return;
 qDeleteAll(linkedRoot->takeChildren());
 if(page.names.isEmpty()) {
  auto *all = new QTreeWidgetItem(linkedRoot,{"Devices"});
  all->setData(0,Qt::UserRole,LinkedDevices::root);
  setSidebarIcon(all,"folder-remote",style()->standardIcon(QStyle::SP_DriveNetIcon));
 }
 for (const auto &name : page.names) {
  auto *peer = new QTreeWidgetItem(linkedRoot,{name});
  peer->setData(0,Qt::UserRole,LinkedDevices::child(LinkedDevices::root,name));
  setSidebarIcon(peer,name.contains("android",Qt::CaseInsensitive)||name.startsWith("CM")?"smartphone":"computer",style()->standardIcon(QStyle::SP_ComputerIcon));
 }
 linkedRoot->setExpanded(true);
}

static QByteArray accessCommand(const QStringList &args) {
 QProcess process;
 process.start("/usr/bin/myfm-devices",args);
 if (!process.waitForFinished(15000) || process.exitStatus()!=QProcess::NormalExit || process.exitCode()) return {};
 return process.readAllStandardOutput();
}

void deviceAccess() {
 deviceWorker([]{ return accessCommand({"volumes"}); },[this](QByteArray raw){
  const auto volumes=QJsonDocument::fromJson(raw).array();
  if(volumes.isEmpty()){showOperationError("No local storage available. Check Centeral.");return;}
  QMenu menu(this);
  menu.addSection("This PC · linked devices");
  for(auto value:volumes) {
   const auto volume=value.toObject();
   const auto target=volume["path"].toString();
   auto *options=menu.addMenu(volume["name"].toString());
   options->setToolTip(target);
   for(const auto &mode:QStringList{"off","read","write"}) {
    auto *a=options->addAction(mode=="off"?"Off":mode=="read"?"Read only":"Read and write");
    a->setCheckable(true);
    a->setChecked(volume["mode"].toString()==mode);
    connect(a,&QAction::triggered,this,[this,mode,target]{
     if(mode!="off" && QMessageBox::question(this,"Device access",
        QString("Allow linked Centeral devices to %1 files in %2?")
          .arg(mode=="read"?"read":"read, change and delete",target),
        QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
     deviceWorker([mode,target]{return accessCommand({"access",mode,target});},
       [this](QByteArray result){
        if(result.trimmed()!="ok") showOperationError("Could not update device access. Check Centeral.");
        else status->setText("Device access updated");
       });
    });
   }
  }
  menu.exec(QCursor::pos());
 });
}

struct DeviceListingRequest{QString path;quint64 generation;bool record;int cursor;std::shared_ptr<LinkedDevices::ListingRead> read;};
std::optional<DeviceListingRequest> pendingDeviceListing;
std::shared_ptr<LinkedDevices::ListingRead> activeDeviceListing;
QFutureWatcher<LinkedDevices::Listing>*deviceListingWatcher=nullptr;
void cancelDeviceListing(){
 pendingDeviceListing.reset();
 if(activeDeviceListing)activeDeviceListing->cancel();
}
void startDeviceListing(){
 if(shuttingDown||deviceListingWatcher||!pendingDeviceListing)return;
 auto request=std::move(*pendingDeviceListing);pendingDeviceListing.reset();
 if(request.generation!=generation)return;
 const auto hint=deviceFolders.value(request.path);
 activeDeviceListing=request.read;
 auto*watch=new QFutureWatcher<LinkedDevices::Listing>(this);deviceListingWatcher=watch;
 connect(watch,&QFutureWatcherBase::finished,this,[this,watch,request]{
  if(deviceListingWatcher!=watch)return;
  watch->deleteLater();deviceListingWatcher=nullptr;activeDeviceListing.reset();
  const auto p=request.path;const auto id=request.generation;const auto record=request.record;const auto cursor=request.cursor;
  if(!shuttingDown&&request.read->admitted()&&generation==id){
   LinkedDevices::Listing result;try{result=watch->result();}catch(...){result.error="Linked-device listing failed unexpectedly.";}
   if(!result.error.isEmpty())navigationFailed(id,result.error);
   else model.load(result.packet,[=,this](bool ok){
    if(generation!=id)return;
    if(!ok){navigationFailed(id,"Invalid device listing");return;}
    if(p==LinkedDevices::root)updatePeers(result);
    else{if(deviceFolders.size()+result.folders.size()>4096)deviceFolders.clear();deviceFolders.insert(result.folders);}
    devicePage=result;commitDirectory(p,record,cursor);gridDelegate->setRemoteListing(p,result.ids,result.thumbnailVersions);
    if(!model.rowCount())status->setText(p==LinkedDevices::root?"No linked devices":"No files available");
   });
  }
  startDeviceListing();
 });
 watch->setFuture(QtConcurrent::run([request,hint]{return LinkedDevices::list(request.path,hint,request.read);}));
}
void listDevices(QString p,quint64 id,bool record,int cursor){
 cancelDeviceListing();pendingDeviceListing=DeviceListingRequest{std::move(p),id,record,cursor,std::make_shared<LinkedDevices::ListingRead>()};
 startDeviceListing();
}

void activateDevice(QModelIndex i) {
 if (!model.safe(i.row())) return;
 if (devicePage.trash) {status->setText("Restore the item to open it.");return;}
 const auto name=model.file(i.row()), source=LinkedDevices::child(path,name);
 if (model.dir(i.row())) {navigate(source);return;}
 const auto file=temporaryArchiveFile(name);
 if (file.isEmpty()) return;
 const auto expected=devicePage.ids.value(source);
 status->setText("Fetching file…");
 deviceWorker([=,keep=archiveFiles]{return LinkedDevices::transfer({source},QFileInfo(file).path(),false,{{source,expected}});},
  [this,file](QString error){
   if (!error.isEmpty()) {showOperationError(error);return;}
   status->setText("Opened a local copy");
   openLocalFiles({file},false);
  });
}

bool ownsDeviceClipboard() const {
 return deviceClipboard && deviceClipboard==QApplication::clipboard()->mimeData();
}
void deviceOperation(QString op) {
 auto *clipboard=QApplication::clipboard();
 if (op=="paste") {
  const bool owned=ownsDeviceClipboard();
  const auto *data=clipboard->mimeData();
  const auto sources=owned ? deviceSources.keys() : localClipboardFiles(data,true);
  if (sources.isEmpty() || (LinkedDevices::inside(path) && !devicePage.writable)) {
   showOperationError("Choose a writable folder and copy a file first.");return;
  }
  const bool moving=owned ? deviceCut : clipboardMoving(data);
  auto expected=owned ? deviceSources : QHash<QString,QString>{};
  if (LinkedDevices::inside(path)) expected.insert(path,devicePage.folder);
  const auto dest=path;
  const QPointer<QMimeData> original=const_cast<QMimeData*>(data);
  status->setText(moving ? "Moving…" : "Copying…");
  QSet<QString> affected{dest};
  if(moving)for(const auto&source:sources)affected.insert(LinkedDevices::inside(source)?LinkedDevices::up(source):QFileInfo(source).absolutePath());
  deviceMutationWorker(moving?"move":"copy",dest,[=]{return LinkedDevices::transfer(sources,dest,moving,expected);},[=,this](QString error){
   const bool visible=affected.contains(path)&&pending==path;
   if (!error.isEmpty()&&visible) showOperationError(error);
   else if (error.isEmpty()&&moving && original && original==clipboard->mimeData()) clipboard->clear();
   deviceFolders.clear();
   for(const auto&folder:affected)invalidate(folder);
   if (visible) refresh();
  });
  return;
 }
 const auto indexes=grid->selectionModel()->selectedIndexes();
 if (op=="trash" || op=="restore" || op=="delete") {
  const auto folder=path;
  if (devicePage.trash && op=="trash") op="delete";
  QHash<QString,QString> expected;
  for (const auto &i:indexes) if (!i.column()) {
   if (!model.safe(i.row())) return;
   const auto item=LinkedDevices::child(folder,model.file(i.row()));
   if (!devicePage.removable.contains(item) || (op=="trash" && !devicePage.trashable.contains(item))) {
    showOperationError("This action is unavailable for the selection.");return;
   }
   expected.insert(item,devicePage.ids.value(item));
  }
  if (expected.isEmpty()) return;
  const auto items=expected.keys();
  const auto target=items.size()==1?items.first():QString("%1 items in %2").arg(items.size()).arg(folder);
  if (op=="delete" && !confirmDestruction(this,"Delete permanently",
      "Permanently delete "+target+"? This cannot be undone.","Delete Permanently")) return;
  deviceMutationWorker(op,folder,[=]{return LinkedDevices::changeItems(items,op,expected);},[this,folder](QString error){
   const bool visible=path==folder&&pending==path;
   if (!error.isEmpty()&&visible) showOperationError(error);
   deviceFolders.clear();
   if (visible) refresh();
  });
  return;
 }
 if (devicePage.trash) return;
 if (op=="copy" || op=="cut") {
  QHash<QString,QString> expected;
  for (const auto &i:indexes) if (!i.column() && model.safe(i.row())) {
   const auto source=LinkedDevices::child(path,model.file(i.row()));
   expected.insert(source,devicePage.ids.value(source));
  }
  if (expected.isEmpty()) return;
  deviceSources=expected; deviceCut=op=="cut";
  auto *data=new QMimeData;
  data->setData("application/x-myfm-devices","1");
  deviceClipboard=data;
  clipboard->setMimeData(data);
  status->setText(QString("%1 selected for transfer").arg(expected.size()));
  return;
 }
 if (!devicePage.writable) return;
 const bool create=op=="mkdir";
 if (!create && (indexes.size()!=1 || op!="rename")) return;
 const auto folder=path;
 const auto old=create ? QString{} : model.file(indexes.first().row());
 const auto id=create ? devicePage.folder : devicePage.ids.value(LinkedDevices::child(folder,old));
 const auto name=QInputDialog::getText(this,create?"New folder":"Rename","Name",QLineEdit::Normal,old);
 if (name.isEmpty() || name==old) return;
 deviceMutationWorker(op,folder,[=]{return LinkedDevices::change(folder,id,op,name);},[=,this](QString error){
  const bool visible=path==folder&&pending==path;
  if (!error.isEmpty()&&visible) showOperationError(error);
  deviceFolders.clear();
  if (visible) refresh();
 });
}
