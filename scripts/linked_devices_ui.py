"""Integrate native device routes into a build-local copy of the pinned frontend."""
from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
text = source.read_text()

def replace(anchor, value):
    global text
    if text.count(anchor) != 1:
        sys.exit(f"Review Devices hook after UI revision: {anchor}")
    text = text.replace(anchor, value)

def after(anchor, extra):
    replace(anchor, anchor + extra)

after('#include "directory_self_watch.hpp"', '''
#include "desktop_cli.hpp"
#include "admin_review.hpp"
#include "trash_details.hpp"
#include "linked_devices.hpp"
#include "device_mutation_task.hpp"
#include "remote_thumbnail_grid.hpp"''')
after('int main(int argc,char**argv){', '''
 if (auto status = DesktopCli::dispatch(argc, argv)) return *status;''')
after(' mutable QCache<QString,QPixmap> thumbnails{16384};', '\n RemoteThumbnailGrid *remoteThumbnails=nullptr;')
after(' void setDirectory(QString p){','\n  if(remoteThumbnails)remoteThumbnails->setDirectory(p);')
replace(' void setExposed(bool exposed){\n  if(!visual->setOpen(exposed))return;', ' void setExposed(bool exposed){\n  if(remoteThumbnails)remoteThumbnails->setExposed(exposed);\n  if(!visual->setOpen(exposed))return;')
replace(' void retire(){visual->setOpen(false);retired_=true;stopThumbnailObservation();',' void retire(){if(remoteThumbnails)remoteThumbnails->retire();visual->setOpen(false);retired_=true;stopThumbnailObservation();')
after(' explicit GridDelegate(QObject*p):QStyledItemDelegate(p){','if(auto*v=qobject_cast<QListView*>(p))remoteThumbnails=new RemoteThumbnailGrid(v,this);')
# A remote render uses the same icon rectangle and falls back to ordinary glyphs.
replace('if(thumb&&!thumb->isNull()){auto scaled=thumb->size();', 'if(remoteThumbnails&&remoteThumbnails->paint(p,ir,name,i)){}else if(thumb&&!thumb->isNull()){auto scaled=thumb->size();')
# Public API in the GridDelegate before existing setDirectory.
replace(' void setDirectory(QString p){', """ void setRemoteListing(const QString&p,const QHash<QString,QString>&ids,const QHash<QString,QString>&versions){if(remoteThumbnails)remoteThumbnails->setListing(p,ids,versions);}
 void setDirectory(QString p){""")
after('menu->setObjectName("mainMenu");',"""
 auto*remotePreview=menu->addAction("Remote Thumbnails");liveActionIcon(remotePreview,"view-preview",QStyle::SP_FileIcon);remotePreview->setCheckable(true);
 RemoteThumbnailPreference::instance().observe(remotePreview,[remotePreview](bool yes){const QSignalBlocker blocked(remotePreview);remotePreview->setChecked(yes);});
 connect(remotePreview,&QAction::toggled,this,[remotePreview](bool yes){auto&preference=RemoteThumbnailPreference::instance();preference.setEnabled(yes);const QSignalBlocker blocked(remotePreview);remotePreview->setChecked(preference.isEnabled());});
 """)
replace(' void cancelScan(){retireReadWorker(std::exchange(scan,nullptr),this);}', ' void cancelScan(){cancelDeviceListing();retireReadWorker(std::exchange(scan,nullptr),this);}')
after('if(shuttingDown)return;setCloseAfterOperations(false);nativeDestinationGesture=false;clearDestinationDropFeedback();shuttingDown=true;', 'cancelDeviceListing();')
after('class Window:public QMainWindow{', '''
#include "devices_ui.inc"
 QPointer<TrashDetails> trashReport;
 void showTrashDetails(){
  if (!trashReport) trashReport=new TrashDetails(this,core);
  trashReport->showNormal();trashReport->raise();trashReport->activateWindow();
 }
public:
 void receiveCli(const QString &operation, const QString &location) {
  if (shuttingDown) return;
  if (operation == "usage") openUsage(location);
  else if (!location.isEmpty()) addTab(location);
  if (isMinimized()) showNormal();
  raise(); activateWindow();
 }
private:''')
after('Window w;themeWindow=&w;', '''
 DesktopCli::listen(&w, [&w](const QString &op, const QString &location) { w.receiveCli(op,location); });''')
after('deviceRoot->setExpanded(true);', '''
 deviceRoot->setText(0,"Local storage");
 auto *linked = new QTreeWidgetItem;
 side->insertTopLevelItem(2,linked);
 linked->setFont(0,font);
 linked->setFlags(Qt::ItemIsEnabled);
 linked->setText(0,"Linked devices");
 linkedRoot=linked;

 updatePeers({});
 linked->setExpanded(true);
 QTimer::singleShot(0,this,[this]{
  deviceWorker([]{
    if(QFileInfo::exists("/usr/bin/myfm-devices") && QFileInfo::exists("/usr/bin/centeral-folders"))
     accessCommand({"start"});
    return LinkedDevices::list(LinkedDevices::root);
   },
   [this](const LinkedDevices::Listing &page){ if(page.error.isEmpty()) updatePeers(page); });
 });''')
after('const auto target=item->data(0,Qt::UserRole).toString();', '''
  if (LinkedDevices::inside(target)) {
   add("Open", "folder-remote", [this,target] { navigate(target); });
   add("Open in New Tab", "tab-new", [this,target] { addTab(target); });
   menu.addSeparator();
   add("Device access…","preferences-system",[this] { deviceAccess(); });
   execPlacesMenu();
   return;
  }''')
after('void openLocation(const QString&text){','if(LinkedDevices::inside(text)){navigate(text);return;}')
replace('else if(!archivePath(p)&&!trashBrowsePath(p))p=QDir::cleanPath(p);',
        'else if(LinkedDevices::inside(p)){if(!LinkedDevices::valid(p)){showOperationError("Invalid device path");return;}}else if(!archivePath(p)&&!trashBrowsePath(p))p=QDir::cleanPath(p);')
replace('&&p!=trashPath)p=QDir(path).absoluteFilePath(p);','&&p!=trashPath&&!LinkedDevices::inside(p))p=QDir(path).absoluteFilePath(p);')
after('status->setText(p==path?"Refreshing…":"Loading…");','if(LinkedDevices::inside(p)){listDevices(p,id,record,cursor);return;}')
replace('auto label=p==trashPath?', 'auto label=p==LinkedDevices::root?QStringLiteral("Devices"):p==trashPath?')
replace('}else if(p.startsWith("mtp:/")){bool first=true;', '''}else if(LinkedDevices::inside(p)){
  auto route=LinkedDevices::root;
  add("Devices",route);
  for(const auto &part:p.mid(route.size()).split('/',Qt::SkipEmptyParts)){
   route=LinkedDevices::child(route,part);separator();add(part,route);
  }
 }else if(p.startsWith("mtp:/")){bool first=true;''')
after('if(activeUsage()&&path.isEmpty())return;if(path==trashPath)navigate(QDir::homePath());',
      'else if(LinkedDevices::inside(path))navigate(LinkedDevices::up(path));')
after('void activate(QModelIndex i){if(!stableRows()||!i.isValid())return;',
      'if(LinkedDevices::inside(path)){activateDevice(i);return;}')
after('void operation(QString op){if(!stableRows())return;if(!operationAvailableDuringMtp(op)){showOperationError("Finish the device transfer before changing files");return;}', '''
 if(LinkedDevices::inside(path)||(op=="paste"&&path.startsWith('/')&&!activeUsage()&&ownsDeviceClipboard())){
  deviceOperation(op);return;
 }''')
# Let the installed UI run its existing identity probe and explicit permanent
# deletion confirmation. Never turn a batch or a failed Trash job into a retry.
replace('if(op=="trash")batch("trash","",paths);else confirmPermanentDelete(paths);', """
 if(paths.size()==1 && privilegedAvailable() && needsAdminReview(paths.first())){
  privilegedDelete(paths.first());return;
 }
 if(op=="trash")batch("trash","",paths);else confirmPermanentDelete(paths);""")
replace('if(path.startsWith(\'/\')||path.startsWith("mtp:/"))operation("mkdir");',
        'if(path.startsWith(\'/\')||path.startsWith("mtp:/")||LinkedDevices::inside(path))operation("mkdir");')
replace('path.startsWith("mtp:/")))operation("delete");',
        'path.startsWith("mtp:/")||LinkedDevices::inside(path)))operation("delete");')
replace('if(trashBrowsePath(path)){if(item&&model.safe(index.row())){','''
 if(LinkedDevices::inside(path)){
  if(item&&model.safe(index.row())){
   const auto child=LinkedDevices::child(path,model.file(index.row()));
   if(devicePage.trash) {
    add(&menu,"Restore","edit-undo","",[this]{deviceOperation("restore");},MenuTransferAccess::Idle);
   } else {
    if(model.dir(index.row()))add(&menu,"Open in New Tab","tab-new","",[this,child]{addTab(child);});
    else add(&menu,"Open Local Copy","document-open","",[this,index]{activateDevice(index);},MenuTransferAccess::Idle);
    if(path!=LinkedDevices::root && !devicePage.ids.value(child).endsWith(".trash")){
     add(&menu,"Copy","edit-copy","Ctrl+C",[this]{deviceOperation("copy");});
     if(devicePage.writable){
      add(&menu,"Cut","edit-cut","Ctrl+X",[this]{deviceOperation("cut");});
      add(&menu,"Rename","edit-rename","F2",[this]{deviceOperation("rename");},MenuTransferAccess::Idle);
      if(devicePage.trashable.contains(child))
       add(&menu,"Move to Trash","user-trash","Delete",[this]{deviceOperation("trash");},MenuTransferAccess::Idle);
     }
    }
   }
   if(devicePage.removable.contains(child))
    add(&menu,"Delete permanently…","edit-delete",devicePage.trash?"Delete":"Shift+Delete",[this]{deviceOperation("delete");},MenuTransferAccess::Idle);
  }
  if(devicePage.writable){
   add(&menu,"New Folder","folder-new","Ctrl+Shift+N",[this]{deviceOperation("mkdir");},MenuTransferAccess::Idle);
   add(&menu,"Paste","edit-paste","Ctrl+V",[this]{deviceOperation("paste");},MenuTransferAccess::Idle);
  }
  if(path==LinkedDevices::root) add(&menu,"Device access…","preferences-system","",[this]{deviceAccess();});
  add(&menu,"Refresh","view-refresh","F5",[this]{refresh(true);});
  execFileMenu();return;
 }
 if(trashBrowsePath(path)){if(item&&model.safe(index.row())){''')
replace('}if(contextPasteAvailable(path,QApplication::clipboard()->mimeData()))add(&menu,"Paste"',
        '}if((local&&ownsDeviceClipboard())||contextPasteAvailable(path,QApplication::clipboard()->mimeData()))add(&menu,"Paste"')
replace('QProcess::startDetached(QCoreApplication::applicationFilePath(),{target});',
        'QProcess::startDetached(QCoreApplication::applicationFilePath(),{target,"--new-window"});')
replace('menu.addSeparator();auto*a=add("Empty Trash",trashIconName(trashFull)', '''
    menu.addSeparator();
    add("Trash Details","document-properties",[this]{showTrashDetails();});
    add("Refresh","view-refresh",[this]{if(path==trashPath)refresh(true);else updateTrashIcon();});
    menu.addSeparator();auto*a=add("Empty Trash",trashIconName(trashFull)''')
replace('add(&menu,"Restore","edit-undo","",[this]{operation("restore");},MenuTransferAccess::Idle);', '''
 add(&menu,"Restore","edit-undo","",[this]{operation("restore");},MenuTransferAccess::Idle);
 const auto original=trashModel.index(index.row(),0).data(TrashOriginalRole).toString();
 if(original.startsWith('/')){
  add(&menu,"Open Original Folder","document-open-folder","",[this,original]{addTab(QFileInfo(original).absolutePath());});
  add(&menu,"Copy Original Location","edit-copy","",[original]{QApplication::clipboard()->setText(original);});
 }''')
replace('add(&menu,"Empty Trash",trashIconName(trashFull)', '''
 add(&menu,"Trash Details","document-properties","",[this]{showTrashDetails();});
 add(&menu,"Refresh","view-refresh","F5",[this]{refresh(true);});
 menu.addSeparator();add(&menu,"Empty Trash",trashIconName(trashFull)''')
# The extra top-level section precedes Trash and the local disk group.
replace('devicesGroup->text(0)!="Devices"', 'devicesGroup->text(0)!="Local storage"')
replace('// The native toolbar action is only exposed at the Trash root and is', '''
 side->scrollToItem(trashItem);
 if(!inspect("placesContextMenu","myfm-trash-native-menu.png",[&](QMenu*m){
  const auto n=names(m);
  return n.contains("Trash Details")&&n.contains("Refresh")&&n.contains("Empty Trash");
 },[&]{QMetaObject::invokeMethod(side,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,side->visualItemRect(trashItem).center()));})){app.exit(115);return;}
 // The native toolbar action is only exposed at the Trash root and is''')
text = text.replace('side->topLevelItem(3)', 'side->topLevelItem(4)').replace('side->topLevelItem(2)', 'side->topLevelItem(3)')
# Project completed scans into a separate read-only model until fresh rows finish.
replace('#include "usage_panel.hpp"', '#include "myfm-usage-panel.hpp"')
# Exercise the linked-device task owner in the existing real Window close
# fixture. The bounded worker only returns a synthetic error, never performs I/O.
replace('auto next=operationTasks.begin("Synthetic delete");QApplication::processEvents();', """
  auto deviceGate=std::make_shared<QSemaphore>();
  struct DeviceReceipt{QString error;int done=0;};auto deviceReceipt=std::make_shared<DeviceReceipt>();
  deviceMutationWorker("delete","Fixture device",
    [deviceGate]{deviceGate->tryAcquire(1,3000);return QStringLiteral("Synthetic linked-device failure");},
    [deviceReceipt](QString error){++deviceReceipt->done;deviceReceipt->error=std::move(error);});
  QApplication::processEvents();""")
replace('operationTasks.finish(next,false,"Synthetic terminal failure");\n  QApplication::processEvents();', """
  deviceGate->release();QElapsedTimer deviceDeadline;deviceDeadline.start();
  while(isVisible()&&deviceDeadline.elapsed()<3000){QApplication::processEvents();QThread::msleep(1);}
  if(deviceReceipt->done!=1||deviceReceipt->error!=QStringLiteral("Synthetic linked-device failure"))return 16;
  QApplication::processEvents();""")
main = text
text = source.with_name("usage_panel.hpp").read_text()
replace("struct Row{quint64 node=0,allocated=0,apparent=0,items=0,errors=0;QString name;bool dir=false,done=false,safe=false,excluded=false;};",
        "using Row=UsageSnapshotRow;")
replace(" void syncProjection(){", '#include "usage_preview.inc"\n void syncProjection(){')
replace("QStringList selection()const{", "QStringList selection()const{if(previous)return {};")
after("void context(QPoint point){", "if(previous)return;")
after("model->setApparent(checked);", "if(previous)previous->setApparent(checked);")
replace("this](QModelIndex i){const auto*r=model->at", "this](QModelIndex i){if(previous)return;const auto*r=model->at")
replace("session->subscribe(id,++request,path,", "++request;requestPrevious();session->subscribe(id,request,path,")
replace("summary->setText(title);", 'if(previous)title="↻ "+QLocale().formattedDataSize(previous->total());summary->setText(title);')
after('if(type=="worker_error"){', 'hidePrevious();')
after('if(resolved.startsWith(\'/\')&&resolved!=path){', 'hidePrevious();')
replace('message=o.value("message").toString();flush();if(projectionExposed', 'message=o.value("message").toString();flush();snapshotState();if(projectionExposed')
panel = output.with_name("myfm-usage-panel.hpp")
if not panel.exists() or panel.read_text() != text:
    panel.write_text(text)
text = main
if not output.exists() or output.read_text() != text:
    output.write_text(text)
