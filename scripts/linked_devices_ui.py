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
#include "remote_thumbnail_grid.hpp"
#include "linked_route_owner.hpp"
#include "retained_linked_pane.hpp"
#include "typed_linked_listing.hpp"
#include <QInputDialog>
#include <QMessageBox>''')
replace('int main(int argc,char**argv){', '''extern "C" Q_DECL_EXPORT int myfm_qt_main_v2(int argc,char**argv,LinkedDevices::CopyNamePlanner planner){
 LinkedDevices::setCopyNamePlanner(planner);
 if (auto status = DesktopCli::dispatch(argc, argv)) return *status;''')
after(' mutable QCache<QString,QPixmap> thumbnails{16384};', '\n RemoteThumbnailGrid *remoteThumbnails=nullptr;')
after(' void setDirectory(QString p){','\n  if(remoteThumbnails)remoteThumbnails->setDirectory(p);')
replace(' void setExposed(bool exposed){\n  if(!visual->setOpen(exposed))return;', ' void setExposed(bool exposed){\n  if(remoteThumbnails)remoteThumbnails->setExposed(exposed);\n  if(!visual->setOpen(exposed))return;')
replace(' void retire(){visual->setOpen(false);retired_=true;stopThumbnailObservation();',' void retire(){if(remoteThumbnails)remoteThumbnails->retire();visual->setOpen(false);retired_=true;stopThumbnailObservation();')
after(' explicit GridDelegate(QObject*p):QStyledItemDelegate(p){','if(auto*v=qobject_cast<QListView*>(p))remoteThumbnails=new RemoteThumbnailGrid(v,this);')
# Only a completed same-source preference resort may reuse the listing
# after a model reset. Source loads wait for their own accepted receipt.
after(' std::function<void()> mimeRefillRequested;', '\n std::function<void()> resortApplied;')
after('appliedSpec=spec;', 'if(!loading&&resortApplied)resortApplied();')
# Revision cancellation drops the normal load callback. Release the linked
# pane's serialized navigation slot even for usage and tab transitions.
replace(' void cancelPendingLoad(){if(sourceLoading){++revision;sourceLoading=false;}}',
        ''' std::function<void()> sourceCancelled;
 void cancelPendingLoad(){if(sourceLoading){++revision;sourceLoading=false;if(sourceCancelled)sourceCancelled();}}''')
after('gridDelegate=new GridDelegate(grid);', 'model.sourceCancelled=[this]{retirePendingTypedModel(false);};model.resortApplied=[this]{if(broadPage())gridDelegate->resumeRemoteResort();};')
# A remote render uses the same icon rectangle and falls back to ordinary glyphs.
replace('if(thumb&&!thumb->isNull()){auto scaled=thumb->size();', 'if(remoteThumbnails&&remoteThumbnails->paint(p,ir,name,i)){}else if(thumb&&!thumb->isNull()){auto scaled=thumb->size();')
# Public API in the GridDelegate before existing setDirectory.
replace(' void setDirectory(QString p){', """ void resumeRemoteResort(){if(remoteThumbnails)remoteThumbnails->resumeAfterResort();}
 void setRemoteListing(const QString&p,const QHash<QString,QString>&ids,const QHash<QString,QString>&versions){if(remoteThumbnails)remoteThumbnails->setListing(p,ids,versions);}
 void setDirectory(QString p){""")
after('menu->setObjectName("mainMenu");',"""
 auto*remotePreview=menu->addAction("Remote Thumbnails");liveActionIcon(remotePreview,"view-preview",QStyle::SP_FileIcon);remotePreview->setCheckable(true);
 RemoteThumbnailPreference::instance().observe(remotePreview,[remotePreview](bool yes){const QSignalBlocker blocked(remotePreview);remotePreview->setChecked(yes);});
 connect(remotePreview,&QAction::toggled,this,[remotePreview](bool yes){auto&preference=RemoteThumbnailPreference::instance();preference.setEnabled(yes);const QSignalBlocker blocked(remotePreview);remotePreview->setChecked(preference.isEnabled());});
 """)
replace(' void cancelScan(){retireReadWorker(std::exchange(scan,nullptr),this);}', ' void cancelScan(){cancelDeviceListing();retireReadWorker(std::exchange(scan,nullptr),this);}')
after('if(shuttingDown)return;setCloseAfterOperations(false);nativeDestinationGesture=false;clearDestinationDropFeedback();shuttingDown=true;', 'cancelDeviceListing();revokeTypedClipboardOnLastWindow();retireTypedPanes();')
after('class Window:public QMainWindow{', '''
#include "devices_ui.inc"
#include "broad_devices_ui.inc"
#include "typed_devices_ui.inc"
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
# Stable reviewed linked identity is separate from display-path history.
after('QHash<int,HistoryViewState> historyViews;QHash<int,QString> mtpHistoryTokens;HistorySelection selectedReceipt;', 'std::optional<LinkedRouteOwner::BoundRoute> linkedOwner;QHash<int,std::optional<LinkedRouteOwner::BoundRoute>> linkedHistory;')
replace('struct StoredTab{QString path;QStringList history;int pos,scroll;QString selected;friend bool operator==', 'struct StoredTab{QString path;QStringList history;int pos,scroll;QString selected;QByteArray linkedRoute,linkedHistory;friend bool operator==')
replace('settings.value("selected").toString()});}\n  settings.endArray();if(settings.status()', 'settings.value("selected").toString(),settings.value("linkedRoute").toByteArray(),settings.value("linkedHistory").toByteArray()});}\n  settings.endArray();if(settings.status()')
replace("value.tabs.append({sessionPath(t.path),std::move(history),t.pos,t.scroll,t.path.startsWith('/')?t.selected:QString()});", "value.tabs.append({sessionPath(t.path),std::move(history),t.pos,t.scroll,t.path.startsWith('/')?t.selected:QString(),t.linkedOwner&&t.linkedOwner->path==t.path?QJsonDocument(t.linkedOwner->persist()).toJson(QJsonDocument::Compact):QByteArray(),LinkedRouteOwner::persistHistory(t.linkedHistory,t.history)});")
replace('settings.setValue("selected",t.selected);}', 'settings.setValue("selected",t.selected);if(t.linkedRoute.isEmpty())settings.remove("linkedRoute");else settings.setValue("linkedRoute",t.linkedRoute);if(t.linkedHistory.isEmpty())settings.remove("linkedHistory");else settings.setValue("linkedHistory",t.linkedHistory);}')
replace('tabStates.append({p,h,cursor,settings.value("scroll",0).toInt(),settings.value("selected").toString()});', """const auto savedLinked=LinkedRouteOwner::BoundRoute::restore(QJsonDocument::fromJson(settings.value("linkedRoute").toByteArray()).object());
 if(LinkedDevices::sharedInside(p)||p==LinkedDevices::root){if(cursor>=0&&cursor<h.size()&&h[cursor]==p)h[cursor]=QDir::homePath();p=QDir::homePath();}
 if(LinkedDevices::reviewedInside(p)&&(!savedLinked||savedLinked->path!=p)){if(cursor>=0&&cursor<h.size()&&h[cursor]==p)h[cursor]=QDir::homePath();p=QDir::homePath();}
 tabStates.append({p,h,cursor,settings.value("scroll",0).toInt(),settings.value("selected").toString()});
 tabStates.last().linkedHistory=LinkedRouteOwner::restoreHistory(settings.value("linkedHistory").toByteArray(),h);
 if(savedLinked&&savedLinked->path==p){tabStates.last().linkedOwner=*savedLinked;if(cursor>=0)tabStates.last().linkedHistory.insert(cursor,*savedLinked);}""")
after('const auto closingNav=tabStates[index].mtpNav;', 'retireTypedPane(tabStates[index].identity);')
# Exact app-side stable linked identity checks in the shared uninstalled fixture.
after('closedPanes.last().mtpHistoryTokens.value(closedPanes.last().pos)!="old-owned-session")return 718;', '''
  const QString linkedRootPath="devices:/Owned/Share",nestedPath=linkedRootPath+"/Nested";
  const QJsonObject ownedDescriptor{{"version",1},{"export_id","owned-export"},{"export_revision",1},{"protocol","centeral.live-folder.v1"},{"host_account",QString(64,'a')},{"host_device",QString(64,'b')},{"resource_public_key",QString(64,'c')},{"root","root"},{"state","active"}};
  const auto ownedIdentity=LinkedRouteOwner::Identity::parse({{"resource",QJsonObject{{"app_id","centeral.shared-folders"},{"resource_id","owned-folder"}}},{"public_key",QString(64,'c')},{"descriptor",ownedDescriptor}});
  if(!ownedIdentity)return 730;
  TabState linked;linked.path=nestedPath;linked.history={linkedRootPath,nestedPath};linked.pos=1;
  linked.linkedOwner=LinkedRouteOwner::BoundRoute::bind(*ownedIdentity,linkedRootPath,nestedPath);
  linked.linkedHistory.insert(0,LinkedRouteOwner::BoundRoute::bind(*ownedIdentity,linkedRootPath,linkedRootPath));linked.linkedHistory.insert(1,linked.linkedOwner);
  rememberClosedPane(linked);
  if(closedPanes.last().linkedOwner!=linked.linkedOwner||closedPanes.last().linkedHistory!=linked.linkedHistory)return 731;
  key(Qt::Key_T,Qt::ControlModifier|Qt::ShiftModifier);
  if(!wait([&]{return path==nestedPath&&unavailableDirectory==nestedPath&&model.rowCount()==0&&status->text().contains("previous directory session ended");})||activeTabIdentity()==linked.identity||typedPanes.contains(activeTabIdentity()))return 732;
  refresh(true);if(!wait([&]{return path==nestedPath&&unavailableDirectory==nestedPath&&model.rowCount()==0;})||typedPanes.contains(activeTabIdentity()))return 733;
  TabState denied;denied.path=linkedRootPath;denied.history={linkedRootPath};denied.pos=0;denied.linkedOwner=linked.linkedHistory.value(0);denied.linkedHistory.insert(0,denied.linkedOwner);rememberClosedPane(denied);
  key(Qt::Key_T,Qt::ControlModifier|Qt::ShiftModifier);
  // No provider in this isolated fixture: the root may not be replaced by a
  // same-name export or local folder, and the stable identity remains intact.
  if(!wait([&]{return path==linkedRootPath&&unavailableDirectory==linkedRootPath&&model.rowCount()==0;})||tabStates[activeTab].linkedOwner!=denied.linkedOwner||!reopeningRoute(linkedRootPath))return 734;
  TabState unreviewed;unreviewed.path="devices:/Unreviewed";unreviewed.history={unreviewed.path};unreviewed.pos=0;rememberClosedPane(unreviewed);
  key(Qt::Key_T,Qt::ControlModifier|Qt::ShiftModifier);
  if(!wait([&]{return path==unreviewed.path&&unavailableDirectory==unreviewed.path&&model.rowCount()==0&&status->text().contains("reviewed device identity is no longer known");})||typedPanes.contains(activeTabIdentity()))return 735;
  fprintf(stderr,"MYFM_CLOSED_LINKED_PASS reviewed-root identity denied nested-expired inert unreviewed refused\\n");
''')

# Closed panes preserve reviewed route identity, not a device session, lease,
# directory handle or operation receipt. A fresh nested root cannot safely
# reconstruct an opaque descendant from display names.
after('QHash<int,QString> mtpHistoryTokens;bool usage=false,partitionOnly=false;',
      'std::optional<LinkedRouteOwner::BoundRoute> linkedOwner;QHash<int,std::optional<LinkedRouteOwner::BoundRoute>> linkedHistory;QHash<int,std::pair<QString,QString>> peerHistory;QString peerAlias,peerId;QHash<QString,LinkedDevices::Folder> broadFolders;')
after('if(state.mtpHistoryTokens.contains(n+first))closed.mtpHistoryTokens.insert(n,state.mtpHistoryTokens.value(n+first));',
      'if(state.linkedHistory.contains(n+first))closed.linkedHistory.insert(n,state.linkedHistory.value(n+first));if(const auto typed=typedPanes.value(state.identity);typed&&typed->peerHistory.contains(n+first))closed.peerHistory.insert(n,typed->peerHistory.value(n+first));')
after('closed.scroll=state.scroll;closed.selected=state.selected;closed.selectedReceipt=state.selectedReceipt;',
      'if(state.linkedOwner&&state.linkedOwner->path==closed.path)closed.linkedOwner=state.linkedOwner;if(const auto typed=typedPanes.value(state.identity);typed&&typed->peerAlias==closed.path){closed.peerAlias=typed->peerAlias;closed.peerId=typed->peerId;}if(LinkedDevices::sharedInside(closed.path)){auto found=broadPanes.constFind(state.identity);if(found!=broadPanes.cend())closed.broadFolders=found->folders;}')
after('if(closedPanes.size()>=20)closedPanes.removeFirst();', 'if(!closed.linkedOwner){if(const auto typed=typedPanes.value(state.identity);typed&&typed->pendingRoot&&typed->pendingRoot->first==closed.path)closed.linkedOwner=LinkedRouteOwner::BoundRoute::bind(typed->pendingRoot->second,closed.path,closed.path);}')
after('state.historyViews=std::move(closed.historyViews);state.mtpHistoryTokens=std::move(closed.mtpHistoryTokens);',
      'state.linkedOwner=std::move(closed.linkedOwner);state.linkedHistory=std::move(closed.linkedHistory);if(!closed.peerId.isEmpty()||!closed.peerHistory.isEmpty()){auto typed=typedPane(state.identity);typed->peerAlias=std::move(closed.peerAlias);typed->peerId=std::move(closed.peerId);typed->peerHistory=std::move(closed.peerHistory);}if(!closed.broadFolders.isEmpty())broadPanes[state.identity].folders=std::move(closed.broadFolders);')

# A new pane cannot borrow an opaque child handle from the active session.
after('void addTab(QString p){', 'bool inheritedLinked=false;if(!typedExplicitRoot&&activeTab>=0&&activeTab<tabStates.size()){const auto owner=tabStates[activeTab].linkedOwner;if(owner&&owner->path==p){p=owner->root;typedExplicitRoot=std::make_pair(p,owner->owner);inheritedLinked=true;}}')
replace('navigate(p,true,true,-1,inheritedMtpToken);}', 'if(pendingBroadTab&&LinkedDevices::sharedInside(p))broadPanes[activeTabIdentity()].folders=*pendingBroadTab;navigate(p,true,true,-1,inheritedMtpToken);if(inheritedLinked)typedExplicitRoot.reset();}')
after('if(activeTab>=0&&activeTab<tabStates.size()){auto&tokens=tabStates[activeTab].mtpHistoryTokens;for(auto i=tokens.begin();i!=tokens.end();)if(i.key()>pos)i=tokens.erase(i);else ++i;}', 'if(activeTab>=0&&activeTab<tabStates.size()){auto&owners=tabStates[activeTab].linkedHistory;for(auto i=owners.begin();i!=owners.end();)if(i.key()>pos)i=owners.erase(i);else ++i;}')
after('Window w;themeWindow=&w;', '''
 DesktopCli::listen(&w, [&w](const QString &op, const QString &location) { w.receiveCli(op,location); });

#ifdef MYFM_NATIVE_QA
 if(app.arguments().contains("--linked-typed-observe"))w.linkedBrowseObservationFixture();
#endif''')
after('deviceRoot->setExpanded(true);', '''
 deviceRoot->setText(0,"Local storage");
 auto *linked = new QTreeWidgetItem;
 side->insertTopLevelItem(2,linked);
 linked->setFont(0,font);
 linked->setFlags(Qt::ItemIsEnabled);
 linked->setText(0,"Linked devices");
 linkedRoot=linked;

 typedPeerSidebar();
 linked->setExpanded(true);
 QTimer::singleShot(0,this,[this]{ refreshTypedCatalog(); });''')
after('const auto place=item->data(0,Qt::UserRole).toString(),device=item->data(0,Qt::UserRole+1).toString();', '''
  if(LinkedDevices::inside(place)){const auto peer=item->data(0,typedPeerIdentityRole).toString();if(peer.isEmpty())navigate(place);else typedNavigatePeer(place,peer);return;}''')
after('const auto target=item->data(0,Qt::UserRole).toString();', '''
  if(item==linkedRoot){add("Refresh","view-refresh",[this]{showLinkedSidebar();});execPlacesMenu();return;}
  if (LinkedDevices::inside(target)) {
   const auto peer=item->data(0,typedPeerIdentityRole).toString();
   add("Open", "folder-remote", [this,target,peer] { if(peer.isEmpty())navigate(target);else typedNavigatePeer(target,peer); });
   add("Open in New Tab", "tab-new", [this,target,peer] { if(peer.isEmpty())addTab(target);else typedNavigatePeer(target,peer,true); });
   execPlacesMenu();
   return;
  }''')
after('void refresh(bool explicitRetry=false){', 'if(explicitRetry&&visualExposed&&typedRefreshPeer())return;')
after('void openLocation(const QString&text){','if(LinkedDevices::inside(text)){navigate(text);return;}')
after('void navigate(QString p,bool record=true,bool force=false,int cursor=-1,QString inheritedMtpToken={}){', '''if(p==LinkedDevices::root||p==LinkedDevices::sharedRoot){if(cursor<0&&!path.isEmpty()&&!LinkedDevices::routeTop(path)&&stableRows()){if(LinkedDevices::inside(path))linkedUpToLocal();else updateLocation(path);showLinkedSidebar();return;}p=QDir::homePath();if(cursor>=0&&cursor<history.size())history[cursor]=p;showLinkedSidebar();}''')
replace('else if(!archivePath(p)&&!trashBrowsePath(p))p=QDir::cleanPath(p);',
        'else if(LinkedDevices::inside(p)){if(!LinkedDevices::valid(p)){showOperationError("Invalid device path");return;}}else if(!archivePath(p)&&!trashBrowsePath(p))p=QDir::cleanPath(p);')
replace('&&p!=trashPath)p=QDir(path).absoluteFilePath(p);','&&p!=trashPath&&!LinkedDevices::inside(p))p=QDir(path).absoluteFilePath(p);')
after('status->setText(p==path?"Refreshing…":"Loading…");','if(LinkedDevices::inside(p)){listDevices(p,id,record,cursor,force);return;}')
replace('auto label=p==trashPath?', 'auto label=p==LinkedDevices::sharedRoot?QStringLiteral("Device files"):p==LinkedDevices::root?QStringLiteral("Devices"):p==trashPath?')
replace('}else if(p.startsWith("mtp:/")){bool first=true;', '''}else if(LinkedDevices::inside(p)){
  auto route=LinkedDevices::routeRoot(p);
  bool first=true;
  for(const auto &part:p.mid(route.size()).split('/',Qt::SkipEmptyParts)){
   route=LinkedDevices::child(route,part);if(!first)separator();first=false;add(part,route);
  }
 }else if(p.startsWith("mtp:/")){bool first=true;''')
after('if(activeUsage()&&path.isEmpty())return;if(path==trashPath)navigate(QDir::homePath());',
      "else if(LinkedDevices::sharedInside(path))broadUp();else if(LinkedDevices::inside(path)){const auto parent=LinkedDevices::up(path);if(parent==LinkedDevices::root)linkedUpToLocal();else navigate(parent);}")
replace('void openLocalFiles(QStringList targets,bool allowChooser=true,bool textOnly=false){',
        'void openLocalFiles(QStringList targets,bool allowChooser=true,bool textOnly=false,std::shared_ptr<QTemporaryDir> previewLease={},std::shared_ptr<LinkedDevices::ListingRead> previewRead={},std::function<void(QString,bool)> previewDone={}){')
replace('auto lease=allowChooser?std::shared_ptr<QTemporaryDir>{}:archiveFiles;',
        'auto lease=previewLease?previewLease:(allowChooser?std::shared_ptr<QTemporaryDir>{}:archiveFiles);')
after('auto*worker=new QFutureWatcher<DesktopApps::OpenResult>(this);', 'auto previewStarted=previewRead?std::make_shared<std::atomic_bool>(false):std::shared_ptr<std::atomic_bool>{};')
replace('worker->setFuture(QtConcurrent::run([targets=std::move(targets),lease=std::move(lease),textOnly,allowChooser]{','worker->setFuture(QtConcurrent::run(DeviceMutationTask::previewWorkers(bool(previewRead)),[targets=std::move(targets),lease=std::move(lease),textOnly,allowChooser]{')
replace('textOnly,allowChooser]{\n   // Never activate a private extracted/downloaded desktop entry or script;',
        'textOnly,allowChooser,previewRead,previewStarted]{\n   if(previewRead&&!previewRead->admitted())return DesktopApps::OpenResult{};\n   // Never activate a private extracted/downloaded desktop entry or script;')
replace('this,[this,worker,allowChooser,textOnly]{\n   const auto result=worker->result();worker->deleteLater();if(shuttingDown)return;',
        '''this,[this,worker,allowChooser,textOnly,previewRead,previewStarted,previewLease,previewDone]{
   const auto result=worker->result();worker->deleteLater();
   if(previewDone){
    const bool started=previewStarted&&previewStarted->load();
    const bool cancelled=!started&&previewRead&&!previewRead->admitted();
    QString error=result.error;
    if(error.isEmpty()&&!result.missing.isEmpty())error="No default application for this preview; copy the file locally and choose Open With.";
    if(cancelled)error="Linked file open cancelled";
    if(previewLease&&(!started||!error.isEmpty()))remotePreviewLeases.removeAll(previewLease);
    if(!shuttingDown)previewDone(std::move(error),cancelled);return;
   }
   if(shuttingDown)return;''')
replace('return DesktopApps::openDefaults(targets,asText);','if(previewRead&&!previewRead->beginTerminalLaunch())return previewRead->admitted()?DesktopApps::OpenResult{{},QStringLiteral("Linked file launch admission unavailable")}:DesktopApps::OpenResult{};if(previewStarted)previewStarted->store(true);return DesktopApps::openDefaults(targets,asText);')
after('void activate(QModelIndex i){if(!stableRows()||!i.isValid())return;',
      'if(LinkedDevices::inside(path)){activateDevice(i);return;}')
after('void operation(QString op){if(!stableRows())return;if(!operationAvailableDuringMtp(op)){showOperationError("Finish the device transfer before changing files");return;}', '''
 if(LinkedDevices::inside(path)){
  deviceOperation(op);return;
 }''')
# A linked clipboard is a live original same-process object, not a local URI.
replace('void pasteClipboard(){if(!stableRows()||trashBrowsePath(path))return;auto*m=QApplication::clipboard()->mimeData();if(!compatiblePaste(path,m))return;',
        'void pasteClipboard(){if(!stableRows()||trashBrowsePath(path))return;auto*m=QApplication::clipboard()->mimeData();if(m&&(m->hasFormat(broadClipboardMime)||LinkedDevices::sharedInside(path))){broadPaste(m);return;}if(m&&m->hasFormat(typedClipboardMime)){typedPaste(m);return;}if(!compatiblePaste(path,m))return;')
# Both normal context menu occurrences can offer a linked clipboard only for
# its exact current local target. No payload reads or external fake URI.
anchor='if(contextPasteAvailable(path,QApplication::clipboard()->mimeData()))'
if text.count(anchor)!=2:sys.exit('Review linked Copy context paste hooks')
text=text.replace(anchor,'if(broadPasteAvailable(path,QApplication::clipboard()->mimeData())||typedPasteAvailable(path,QApplication::clipboard()->mimeData())||contextPasteAvailable(path,QApplication::clipboard()->mimeData()))')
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
 if(LinkedDevices::sharedInside(path)){
  if(const auto *state=broadPage()){
   const auto &page=state->visible;const auto selected=broadSelection();
   const auto originalTab=activeTabIdentity(),originalGen=generation;const auto originalPath=path;
   auto action=[&](QString label,QString icon,QString key,QString op){add(&menu,label,icon,key,[this,op,originalTab,originalGen,originalPath,selected]{if(activeTabIdentity()==originalTab&&generation==originalGen&&path==originalPath&&(op=="paste"||op=="mkdir"||broadSelection()==selected))broadOperation(op);},MenuTransferAccess::Idle);};
   if(item&&model.safe(index.row())){
    const auto label=model.file(index.row());const auto route=LinkedDevices::child(path,label);
    if(page.folders.contains(route)){add(&menu,"Open","folder-remote","",[this,label,originalTab,originalGen,originalPath]{if(activeTabIdentity()==originalTab&&generation==originalGen&&path==originalPath)activateBroadDevice(label);},MenuTransferAccess::Idle);add(&menu,"Open in New Tab","tab-new","",[this,label,originalTab,originalGen,originalPath]{if(activeTabIdentity()==originalTab&&generation==originalGen&&path==originalPath)activateBroadDevice(label,true);});}
    if(!page.trash&&!page.folders.contains(route)&&page.ids.contains(route))add(&menu,"Open","document-open","",[this,label,originalTab,originalGen,originalPath]{if(activeTabIdentity()==originalTab&&generation==originalGen&&path==originalPath)activateBroadDevice(label);},MenuTransferAccess::Idle);
    if(page.mountable.contains(route))action("Mount","media-mount","","mount");
    if(page.unmountable.contains(route))action("Unmount","media-eject","","unmount");
    if(!selected.isEmpty()){
     const auto all=[&](const QSet<QString>&allowed){return std::all_of(selected.begin(),selected.end(),[&](const QString&p){return allowed.contains(p);});};
     if(!page.trash)action("Copy","edit-copy","Ctrl+C","copy");
     if(!page.trash&&all(page.removable))action("Cut","edit-cut","Ctrl+X","cut");
     if(!page.trash&&page.writable&&selected.size()==1&&all(page.removable))action("Rename","edit-rename","F2","rename");
     if(page.trash&&all(page.removable))action("Restore","edit-undo","","restore");
     if(!page.trash&&all(page.trashable))action("Move to Trash","user-trash","Del","trash");
     if(all(page.removable))action("Delete permanently","edit-delete","Shift+Del","delete");
    }
   }
   if(page.writable&&!page.trash){action("New Folder","folder-new","Ctrl+Shift+N","mkdir");if(broadPasteAvailable(path,QApplication::clipboard()->mimeData()))action("Paste","edit-paste","Ctrl+V","paste");}
  }
  add(&menu,"Refresh","view-refresh","F5",[this]{refresh(true);});execFileMenu();return;
 }
 if(LinkedDevices::reviewedInside(path)){
  if(item&&model.safe(index.row())){
   const auto label=model.file(index.row());const auto at=typedVisible.byName.constFind(label);
   if(at!=typedVisible.byName.cend()){
    const auto row=typedVisible.rows.value(*at);using K=TypedLinkedListing::Row::Kind;
    if(row.kind==K::Peer||row.kind==K::Setup||row.kind==K::Export||row.kind==K::DeviceFiles||row.kind==K::Directory){
     add(&menu,"Open","folder-remote","",[this,label]{typedActivateRow(label);},MenuTransferAccess::Idle);
     if(row.kind!=K::Directory)add(&menu,"Open in New Tab","tab-new","",[this,label]{typedActivateRow(label,true);});
    }
    const auto linkedTab=activeTabIdentity(),linkedGeneration=generation;
    if(row.kind==K::File)add(&menu,"Open","document-open","",[this,label,linkedTab,linkedGeneration]{if(activeTabIdentity()==linkedTab&&generation==linkedGeneration&&stableRows())typedActivateRow(label);},MenuTransferAccess::Idle);
    if(row.kind==K::File&&!typedCopyRows().isEmpty())add(&menu,"Copy","edit-copy","Ctrl+C",[this,linkedTab,linkedGeneration]{if(activeTabIdentity()==linkedTab&&generation==linkedGeneration&&stableRows())typedCopySelection();},MenuTransferAccess::Idle);
    if(row.parent)add(&menu,"Properties","document-properties","",[this,label]{typedStatRow(label);},MenuTransferAccess::Idle);
   }
  }
  add(&menu,"Refresh","view-refresh","F5",[this]{refresh(true);});
  execFileMenu();return;
 }
 if(trashBrowsePath(path)){if(item&&model.safe(index.row())){''')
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
# Keep the settings namespace and foreground bus lease stable.
after('app.setApplicationName("myfm");', 'app.setApplicationDisplayName("MyFm");app.setDesktopFileName("itsmesamey.myfm");')
replace('setWindowTitle("myfm");', 'setWindowTitle(QGuiApplication::applicationDisplayName());')
replace('setWindowTitle(p.startsWith("mtp:/")?label+QStringLiteral(" — myfm"):QStringLiteral("myfm"))',
        'setWindowTitle((p.startsWith("mtp:/")?label+QStringLiteral(" — "):QString())+QGuiApplication::applicationDisplayName())')
replace('#include "operation_task_panel.hpp"', '#include "myfm-operation-task-panel.hpp"')
main = text
text = source.with_name("operation_task_panel.hpp").read_text()
replace('QStringLiteral("MyFM"),uint(0)', 'QGuiApplication::applicationDisplayName(),uint(0)')
replace('tr("Open MyFM Tasks for details.")', 'tr("Open %1 Tasks for details.").arg(QGuiApplication::applicationDisplayName())')
tasks = output.with_name("myfm-operation-task-panel.hpp")
if not tasks.exists() or tasks.read_text() != text:
    tasks.write_text(text)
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
replace('message=o.value("message").toString();flush();model->setDiagnostics(o.value("diagnostics").toArray());if(projectionExposed', 'message=o.value("message").toString();flush();model->setDiagnostics(o.value("diagnostics").toArray());snapshotState();if(projectionExposed')
panel = output.with_name("myfm-usage-panel.hpp")
if not panel.exists() or panel.read_text() != text:
    panel.write_text(text)
text = main
if not output.exists() or output.read_text() != text:
    output.write_text(text)
