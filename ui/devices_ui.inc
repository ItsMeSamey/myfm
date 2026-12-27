// Included inside Window alongside the other virtual directory handlers.
LinkedDevices::Listing devicePage;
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

void listDevices(QString p, quint64 id, bool record, int cursor) {
 deviceWorker([p]{return LinkedDevices::list(p);},[=,this](LinkedDevices::Listing result){
  if (generation!=id) return;
  if (!result.error.isEmpty()) {navigationFailed(id,result.error);return;}
  model.load(result.packet,[=,this](bool ok){
   if (generation!=id) return;
   if (!ok) {navigationFailed(id,"Invalid device listing");return;}
   devicePage = result;
   commitDirectory(p,record,cursor);
   if (!model.rowCount()) status->setText(p==LinkedDevices::root ? "No linked devices" : "No files available");
  });
 });
}

void activateDevice(QModelIndex i) {
 if (!model.safe(i.row())) return;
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
  deviceWorker([=]{return LinkedDevices::transfer(sources,dest,moving,expected);},[=,this](QString error){
   if (!error.isEmpty()) showOperationError(error);
   else if (moving && original && original==clipboard->mimeData()) clipboard->clear();
   invalidate(dest);
   if (path==dest || LinkedDevices::inside(path)) refresh();
  });
  return;
 }
 const auto indexes=grid->selectionModel()->selectedIndexes();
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
 if (!create && (indexes.size()!=1 || (op!="rename" && op!="delete" && op!="trash"))) return;
 const auto folder=path;
 const auto old=create ? QString{} : model.file(indexes.first().row());
 const auto id=create ? devicePage.folder : devicePage.ids.value(LinkedDevices::child(folder,old));
 QString name;
 if (op=="delete" || op=="trash") {
  if (QMessageBox::warning(this,"Delete on device","Permanently delete the selected file or empty folder?",
      QMessageBox::Cancel|QMessageBox::Yes,QMessageBox::Cancel)!=QMessageBox::Yes) return;
  op="delete";
 } else {
  name=QInputDialog::getText(this,create?"New folder":"Rename","Name",QLineEdit::Normal,old);
  if (name.isEmpty() || name==old) return;
 }
 deviceWorker([=]{return LinkedDevices::change(folder,id,op,name);},[=,this](QString error){
  if (!error.isEmpty()) showOperationError(error);
  if (path==folder) refresh();
 });
}
