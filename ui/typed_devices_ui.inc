// Build-local Window members for the existing linked route. The standard
// reviewed retained helper is the only typed browser transport; no fallback
// to the legacy per-operation / generic volume protocol.
// Peer fields/history/sidebar store the full in-memory account+local+peer authority, not a raw peer ID.
struct TypedNavigation{QString path;quint64 tab,generation;bool record,force;int cursor;std::optional<LinkedRouteOwner::Identity> explicitRoot;QString peer;bool wake=false;RetainedLinkedBrowse::PeerReadiness readiness=RetainedLinkedBrowse::PeerReadiness::Unknown;QString readinessReason;};
struct TypedPaneState{
 std::shared_ptr<RetainedLinkedBrowse::Pane> pane;
 std::optional<RetainedLinkedBrowse::Identity> owner;
 QString rootAlias;
 QHash<QString,RetainedLinkedBrowse::DirectoryReceipt> directories;
 QHash<int,RetainedLinkedBrowse::DirectoryReceipt> history;
 QHash<int,std::pair<QString,QString>> peerHistory;QString peerAlias,peerId;
 std::optional<TypedNavigation> queued;
 QPointer<QTimer> wakeDelay;
 std::optional<std::pair<QString,LinkedRouteOwner::Identity>> pendingRoot;
 bool busy=false,attached=true;quint64 openedSerial=0;
 QHash<const RetainedLinkedBrowse::Pane*,int> retainedClipboard;
};
// A native QMimeData object owns actual same-process source authority. The
// offered MIME marker has no exported URI or serialized remote capability.
static constexpr const char* typedClipboardMime="application/x-myfm-linked-copy";
struct TypedClipboardData{
 QPointer<Window> origin;std::shared_ptr<TypedPaneState> state;std::shared_ptr<RetainedLinkedBrowse::Pane> pane;
 QList<RetainedLinkedBrowse::LocalCopyItem> files;bool busy=false,valid=true;
 TypedClipboardData(Window*window,std::shared_ptr<TypedPaneState> source,QList<RetainedLinkedBrowse::LocalCopyItem> selected):origin(window),state(std::move(source)),pane(state->pane),files(std::move(selected)){++state->retainedClipboard[pane.get()];}
 ~TypedClipboardData(){auto at=state->retainedClipboard.find(pane.get());Q_ASSERT(at!=state->retainedClipboard.end()&&at.value()>0);if(!--at.value())state->retainedClipboard.erase(at);}
};
struct TypedClipboard final:QMimeData{
 std::shared_ptr<TypedClipboardData> owner;
 explicit TypedClipboard(std::shared_ptr<TypedClipboardData> data):owner(std::move(data)){setData(typedClipboardMime,"1");}
};
std::shared_ptr<TypedClipboardData> typedClipboardOwner(const QMimeData*m)const{
 auto*actual=dynamic_cast<const TypedClipboard*>(m);if(!actual||!actual->owner)return {};auto source=actual->owner;
 return source->valid&&source->pane->available()&&!source->files.isEmpty()?source:std::shared_ptr<TypedClipboardData>{};
}
void revokeTypedClipboardOnLastWindow(){
 const auto *mime=QApplication::clipboard()->mimeData();auto*typed=dynamic_cast<const TypedClipboard*>(mime);if(!typed||!typed->owner)return;
 for(auto*w:QApplication::topLevelWidgets())if(auto*other=dynamic_cast<Window*>(w);other&&other!=this&&!other->shuttingDown&&other->isVisible())return;
 // The application is leaving: the private marker cannot be served by
 // another process. Stop only its original lease and clear only this object.
 typed->owner->valid=false;typed->owner->pane->retire();QApplication::clipboard()->clear();
}
bool typedPasteAvailable(const QString&dest,const QMimeData*m)const{
 if(!dest.startsWith('/')||activeUsage()||mtpBusy||archivePath(dest)||trashBrowsePath(dest))return false;auto source=typedClipboardOwner(m);return source&&!source->busy&&(source->state->pane!=source->pane||!source->state->busy);
}
QHash<quint64,std::shared_ptr<TypedPaneState>> typedPanes;
std::optional<TypedLinkedListing::CatalogRoutes> typedCatalog;
TypedLinkedListing::Listing typedVisible;
std::shared_ptr<LinkedDevices::ListingRead> typedProjection;
std::optional<std::pair<QString,LinkedRouteOwner::Identity>> typedExplicitRoot;
std::optional<std::pair<QString,QString>> typedExplicitPeer;
using TypedCatalogOwner=std::pair<QString,QString>;
struct TypedPendingPeerModel{
 TypedNavigation navigation;std::shared_ptr<TypedPaneState> state;std::shared_ptr<RetainedLinkedBrowse::Pane> pane;
 std::optional<TypedCatalogOwner> rootOwner;bool uncommitted;
};
std::optional<TypedPendingPeerModel> typedPendingPeerModel;

static constexpr int typedPeerIdentityRole=Qt::UserRole+31;
bool typedCatalogStale=false;
struct TypedWakeSettlement{QDeadlineTimer deadline;RetainedLinkedBrowse::WakeReceipt receipt;};
QHash<QString,TypedWakeSettlement> typedWakeSettling;
std::shared_ptr<RetainedLinkedBrowse::Pane> catalogPane;
quint64 typedCatalogEpoch=0,typedCatalogAccepted=0,typedOpenSerial=0;
bool typedCatalogBusy=false;QList<std::function<void(QString)>> typedCatalogWaiters;

bool typedCurrent(const TypedNavigation&r)const{return !shuttingDown&&activeTabIdentity()==r.tab&&generation==r.generation;}
QString typedOperationState()const{auto location=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);return location.isEmpty()?QString():location+"/linked-browse-operation.json";}
std::shared_ptr<TypedPaneState> typedPane(quint64 tab){auto &entry=typedPanes[tab];if(!entry)entry=std::make_shared<TypedPaneState>();return entry;}
static void detachTypedState(const std::shared_ptr<TypedPaneState>&state){
 if(!state)return;
 if(state->wakeDelay){state->wakeDelay->stop();state->wakeDelay->deleteLater();state->wakeDelay=nullptr;}
 state->attached=false;state->queued.reset();if(state->pane&&!state->retainedClipboard.contains(state->pane.get()))state->pane->retire();
}
void retireTypedPane(quint64 tab){broadRetireTab(tab);detachTypedState(typedPanes.take(tab));}
void retireTypedPanes(){typedPendingPeerModel.reset();cancelBroadListing();broadPanes.clear();for(auto state:typedPanes)detachTypedState(state);typedPanes.clear();if(catalogPane)catalogPane->retire();catalogPane.reset();typedCatalogWaiters.clear();typedCatalogBusy=false;++typedCatalogEpoch;}
static QString typedPeerEmptyStatus(RetainedLinkedBrowse::PeerReadiness state,const QString&reason={}){
 using R=RetainedLinkedBrowse::PeerReadiness;
 if(reason=="root_unavailable")return "Connected · original reviewed root unavailable.";
 if(reason=="cold_retirement_pending")return "Connected · previous shared-folder session still retiring.";
 if(reason=="grant_changed")return "Connected · shared-folder access changed. Review access again.";
 if(reason=="owner_changed"||reason=="registration_changed")return "Connected · original shared-folder owner changed.";
 if(reason=="route_unavailable")return "Connected · original peer route unavailable.";
 if(reason=="busy")return "Connected · shared-folder host busy.";
 if(reason=="original_unobserved"||reason=="duplicate_original")return "Connected · original wake result unobserved.";

 switch(state){case R::SetupRequired:return "Connected · review shared folders in Centeral.";case R::Starting:return "Connected · shared folders starting. Refresh shortly.";
 case R::Unavailable:return "Connected · shared folders unavailable. Refresh to retry.";case R::Unsupported:return "Connected · shared folders not available. Peer wake unsupported.";
 default:return "Connected · no reviewed shared folders available yet. Refresh or review sharing in Centeral.";}
}
void typedPeerSidebar(){
 if(!linkedRoot)return;
 QHash<QString,QTreeWidgetItem*> existing;
 for(int i=0;i<linkedRoot->childCount();++i){auto*item=linkedRoot->child(i);const auto id=item->data(0,typedPeerIdentityRole).toString();if(!id.isEmpty())existing.insert(id,item);}
 // Preserve actual item/selection identity on mere readiness refresh. Never
 // collapse distinct connected identities just because their display names match.
 if(typedCatalog)for(const auto &row:typedCatalog->peers.rows){
  
  auto*peer=existing.take(row.peerAuthority);const bool fresh=!peer;if(fresh){peer=new QTreeWidgetItem(linkedRoot);peer->setData(0,typedPeerIdentityRole,row.peerAuthority);}
  if(fresh||peer->text(0)!=row.name){peer->setText(0,row.name);setSidebarIcon(peer,row.name.contains("android",Qt::CaseInsensitive)||row.name.startsWith("CM")?"smartphone":"computer",style()->standardIcon(QStyle::SP_ComputerIcon));}
  if(peer->data(0,Qt::UserRole)!=row.route)peer->setData(0,Qt::UserRole,row.route);
  const auto tip=typedCatalogStale?QStringLiteral("Last seen connected · refresh to check availability."):row.kind==TypedLinkedListing::Row::Kind::Setup?typedPeerEmptyStatus(row.readiness):QString();
  if(peer->toolTip(0)!=tip)peer->setToolTip(0,tip);
 }
 for(auto it=existing.cbegin();it!=existing.cend();++it)typedWakeSettling.remove(it.key());qDeleteAll(existing);linkedRoot->setExpanded(true);
}
bool typedPeerAdmitted(const QString&authority)const{return typedCatalog&&typedCatalog->connectedPeerAuthority(authority);}
static QString typedPeerOwnerChanged(){return QStringLiteral("Original linked device owner changed. Select it again from Linked devices.");}
QString typedPeerUnavailable(const QString&authority)const{
 if(typedCatalog&&authority.startsWith(typedCatalog->catalog.account+typedCatalog->catalog.localDevice))
  return QStringLiteral("Device is no longer connected. Refresh Devices and try again.");
 return typedPeerOwnerChanged();
}
bool typedRootOwnerAdmitted(const std::optional<TypedCatalogOwner>&owner)const{
 return !owner||(typedCatalog&&*owner==std::make_pair(typedCatalog->catalog.account,typedCatalog->catalog.localDevice));
}
void retireChangedPeerModel(){
 if(!typedPendingPeerModel)return;
 const auto &original=*typedPendingPeerModel;
 if((original.navigation.peer.isEmpty()||typedPeerAdmitted(original.navigation.peer))&&typedRootOwnerAdmitted(original.rootOwner))return;
 retirePendingTypedModel(true);
}
void retirePendingTypedModel(bool ownerChanged){
 if(!typedPendingPeerModel)return;
 auto retired=std::exchange(typedPendingPeerModel,std::nullopt).value();
 // Before Model::scheduleWork can apply: cancel exactly the current source
 // load by its existing revision gate. A superseded navigation must not
 // cancel a newer unrelated model. Model cancellation drops its completion.
 if(ownerChanged&&typedCurrent(retired.navigation))model.cancelPendingLoad();
 // Finish on the next GUI turn, after the current catalog callback has
 // drained its original waiters; never reenter their shared queue here.
 QMetaObject::invokeMethod(this,[this,ownerChanged,retired=std::move(retired)]{
  if(shuttingDown||!retired.state->attached)return;
  if(ownerChanged&&typedCurrent(retired.navigation))typedFailure(retired.navigation,retired.navigation.peer.isEmpty()
   ?QStringLiteral("Linked catalog owner changed. Refresh Devices."):typedPeerUnavailable(retired.navigation.peer));
  if(retired.uncommitted&&retired.pane)retireUncommittedTypedRoot(retired.state,retired.pane);else typedComplete(retired.state);
 },Qt::QueuedConnection);
}
void acceptTypedCatalog(quint64 epoch,TypedLinkedListing::CatalogRoutes catalog){
 if(epoch<typedCatalogAccepted)return;
 if(typedCatalog&&!TypedLinkedListing::sameCatalogOwner(typedCatalog->catalog,catalog.catalog))typedWakeSettling.clear();
 typedCatalogAccepted=epoch;typedCatalog=std::move(catalog);typedCatalogStale=false;retireChangedPeerModel();typedPeerSidebar();
}
template<class Done>void typedCatalogRequest(const std::shared_ptr<RetainedLinkedBrowse::Pane>&pane,Done done){pane->catalog(std::move(done));}
void refreshTypedCatalog(std::function<void(QString)> done={}){
 if(done)typedCatalogWaiters.append(std::move(done));if(typedCatalogBusy)return;typedCatalogBusy=true;
 const auto epoch=++typedCatalogEpoch;if(!catalogPane)catalogPane=std::make_shared<RetainedLinkedBrowse::Pane>();
 QPointer<Window> self(this);typedCatalogRequest(catalogPane,[self,epoch](auto result){
  if(!self||self->shuttingDown)return;self->typedCatalogBusy=false;QString failure;
  if(auto error=std::get_if<QString>(&result)){failure=*error;self->catalogPane.reset();if(epoch>=self->typedCatalogAccepted){self->typedCatalogStale=true;self->typedPeerSidebar();}}
  else try{auto catalog=TypedLinkedListing::CatalogRoutes::project(std::get<RetainedLinkedBrowse::Catalog>(std::move(result)));self->acceptTypedCatalog(epoch,std::move(catalog));}
  catch(const RetainedLinkedBrowse::Error&e){failure=e.message;self->catalogPane.reset();if(epoch>=self->typedCatalogAccepted){self->typedCatalogStale=true;self->typedPeerSidebar();}}
  auto waiters=std::exchange(self->typedCatalogWaiters,{});for(auto &done:waiters)if(done)done(failure);
 });
}
QString typedBrowseError(const QString&error)const{
 if(error=="permission_lost")return "Shared folder access changed. Select a reviewed folder again.";
 if(error=="changed")return "Shared folder changed. Refresh or select it again.";
 if(error=="unavailable")return "Linked folder unavailable.";
 if(error=="cancelled")return "Linked folder request cancelled.";
 if(error=="unsupported")return "This shared folder does not support the request.";
 if(error=="io")return "Could not read the shared folder.";
 return error;
}
void typedFailure(const TypedNavigation&r,const QString&error){if(typedCurrent(r))navigationFailed(r.generation,typedBrowseError(error));}
void typedComplete(const std::shared_ptr<TypedPaneState>&state){
 state->busy=false;if(!state->queued)return;auto queued=std::exchange(state->queued,std::nullopt);
 if(typedCurrent(*queued))startTypedNavigation(state,*queued);
}
static bool typedReadOwner(const QPointer<Window>&self,const std::shared_ptr<TypedPaneState>&state,const std::shared_ptr<RetainedLinkedBrowse::Pane>&pane){
 return state->pane==pane&&((self&&!self->shuttingDown&&state->attached)||state->retainedClipboard.contains(pane.get()));
}
static void finishTypedRead(const QPointer<Window>&self,const std::shared_ptr<TypedPaneState>&state){
 if(self&&!self->shuttingDown&&state->attached)self->typedComplete(state);else{state->busy=false;state->queued.reset();}
}
void typedCommit(const TypedNavigation&r,QString canonical,TypedLinkedListing::Listing listing,const std::shared_ptr<TypedPaneState>&state,
                 std::optional<RetainedLinkedBrowse::DirectoryReceipt> directory={},bool uncommitted=false){
 if(!typedCurrent(r)){if(uncommitted&&state->pane)retireUncommittedTypedRoot(state,state->pane);else typedComplete(state);return;}
 if(!r.peer.isEmpty()&&!typedPeerAdmitted(r.peer)){
  typedFailure(r,typedPeerUnavailable(r.peer));if(uncommitted&&state->pane)retireUncommittedTypedRoot(state,state->pane);else typedComplete(state);return;
 }
 // The generic Devices root also has a catalog owner, even when it has
 // no peer rows. Retain that provenance across the off-thread parse.
 const auto rootOwner=r.path==LinkedDevices::root&&typedCatalog
  ? std::make_optional(std::make_pair(typedCatalog->catalog.account,typedCatalog->catalog.localDevice))
  : std::optional<TypedCatalogOwner>{};
 QPointer<Window> self(this);auto pane=state->pane;auto receipt=std::make_shared<TypedLinkedListing::Listing>(std::move(listing));
 // Reviewed directories also hold the pane's busy slot until parsing ends.
 typedPendingPeerModel=TypedPendingPeerModel{r,state,pane,rootOwner,uncommitted};
 model.load(receipt->packet,[self,r,canonical=std::move(canonical),receipt,state,pane,directory,uncommitted,rootOwner](bool ok){
  if(!self)return;
  if(self->typedPendingPeerModel&&self->typedPendingPeerModel->navigation.generation==r.generation)self->typedPendingPeerModel.reset();if(!self->typedCurrent(r)){if(uncommitted&&pane)self->retireUncommittedTypedRoot(state,pane);else self->typedComplete(state);return;}
  const bool peerChanged=!r.peer.isEmpty()&&!self->typedPeerAdmitted(r.peer);
  const bool rootChanged=!self->typedRootOwnerAdmitted(rootOwner);
  if(peerChanged||rootChanged){
   // Model::load applies the snapshot immediately before this callback
   // on the GUI thread. Retire that packet before returning to the event
   // loop; navigationFailed alone only clears local/MTP rows.
   if(ok){self->typedVisible={};self->model.setMutationAllowed(false);self->model.clear();self->grid->selectionModel()->clear();self->gridDelegate->setRemoteListing(self->path,{},{});}
   self->typedFailure(r,peerChanged?self->typedPeerUnavailable(r.peer):QStringLiteral("Linked catalog owner changed. Refresh Devices."));
   if(uncommitted&&pane)self->retireUncommittedTypedRoot(state,pane);else self->typedComplete(state);return;
  }
  if(!ok){self->typedFailure(r,"Invalid linked directory model");if(uncommitted&&pane)self->retireUncommittedTypedRoot(state,pane);else self->typedComplete(state);return;}
  // Only an accepted current navigation may rewrite that same historical
  // slot's presentation alias. Unknown legacy history never binds by name.
  auto&window=*self;auto &tab=window.tabStates[window.activeTab];
  if(directory&&state->owner){
   auto route=LinkedRouteOwner::BoundRoute::bind(*state->owner,state->rootAlias,canonical);
   if(route){tab.linkedOwner=*route;const int old=r.cursor>=0?r.cursor:window.pos;
    if(old>=0&&old<window.history.size()&&window.history[old]==r.path&&canonical!=r.path){const auto previous=tab.linkedHistory.value(old);if(previous&&previous->owner.sameStableRoot(route->owner))window.history[old]=canonical;}}
  }else tab.linkedOwner.reset();
  if(!r.peer.isEmpty()&&canonical!=r.path){const int old=r.cursor>=0?r.cursor:window.pos;
   if(old>=0&&old<window.history.size()&&window.history[old]==r.path&&state->peerHistory.value(old)==std::make_pair(r.path,r.peer))window.history[old]=canonical;}
  window.typedVisible=*receipt;window.commitDirectory(canonical,r.record,r.cursor);window.gridDelegate->setRemoteListing(canonical,{},{});
  if(!r.peer.isEmpty()&&window.pos>=0){state->peerAlias=canonical;state->peerId=r.peer;state->peerHistory.insert(window.pos,{canonical,r.peer});
  }else if(window.pos>=0)state->peerHistory.remove(window.pos);
  if(directory&&tab.linkedOwner&&window.pos>=0){tab.linkedHistory.insert(window.pos,tab.linkedOwner);state->history.insert(window.pos,*directory);if(state->pendingRoot&&state->pendingRoot->first==r.path&&state->pendingRoot->second.sameStableRoot(tab.linkedOwner->owner))state->pendingRoot.reset();}
  if(directory&&canonical!=r.path&&canonical==state->rootAlias)window.status->setText("Opened shared folder root");
  else if(!r.peer.isEmpty()&&std::any_of(receipt->rows.begin(),receipt->rows.end(),[](const auto&row){return row.kind==TypedLinkedListing::Row::Kind::Export;})){using R=RetainedLinkedBrowse::PeerReadiness;
   if(r.readiness==R::Starting)window.status->setText("Connected · reviewed folders found; host starting.");
   else if(r.readiness==R::Unavailable||r.readiness==R::SetupRequired)window.status->setText(typedPeerEmptyStatus(r.readiness,r.readinessReason));
   else if(r.readiness==R::Unknown)window.status->setText("Connected · reviewed folders found; host readiness unconfirmed.");
  }
  else if(!r.peer.isEmpty())window.status->setText(typedPeerEmptyStatus(r.readiness,r.readinessReason));
  else if(window.model.rowCount()==0)window.status->setText(canonical==LinkedDevices::root?"No connected devices":"No files available");
  window.typedComplete(state);
 });
}
void typedListPage(const std::shared_ptr<TypedPaneState>&state,const TypedNavigation&r,const QString&canonical,
                   const std::shared_ptr<TypedLinkedListing::PageAccumulator>&pages,QString cursor={},bool uncommitted=false){
 QPointer<Window> self(this);auto pane=state->pane;
 pane->list(pages->directory,cursor,[self,state,r,canonical,pages,pane,uncommitted](auto result){
  if(!typedReadOwner(self,state,pane))return;
  if(auto error=std::get_if<QString>(&result)){if(self&&!self->shuttingDown&&state->attached)self->typedFailure(r,*error);pane->retire();state->pane.reset();state->directories.clear();state->history.clear();finishTypedRead(self,state);return;}
  auto page=std::get<RetainedLinkedBrowse::Page>(std::move(result));
  // The pane-owned accumulator consumes the exact page even if the visible
  // navigation was superseded; never commit stale rows to another view.
  const bool failed=!page.failure.isEmpty();if(!failed&&!pages->consume(page)){if(self&&!self->shuttingDown&&state->attached)self->typedFailure(r,"Invalid linked page ownership");pane->retire();state->pane.reset();state->directories.clear();state->history.clear();finishTypedRead(self,state);return;}
  pane->consumePage(page.request,[self,state,r,canonical,pages,pane,failed,error=page.failure,uncommitted](auto ack){
   if(!typedReadOwner(self,state,pane))return;
   if(auto failure=std::get_if<QString>(&ack)){if(self&&!self->shuttingDown&&state->attached)self->typedFailure(r,*failure);pane->retire();state->pane.reset();state->directories.clear();state->history.clear();finishTypedRead(self,state);return;}
   if(uncommitted&&self&&!self->typedCurrent(r)){self->retireUncommittedTypedRoot(state,pane);return;}
   if(failed){if(self&&!self->shuttingDown&&state->attached)self->typedFailure(r,error);if(error=="permission_lost"||error=="changed"||error=="unavailable"){pane->retire();state->pane.reset();state->directories.clear();state->history.clear();}finishTypedRead(self,state);return;}
   if(!self||self->shuttingDown||!state->attached||!self->typedCurrent(r)){finishTypedRead(self,state);return;}
   if(!pages->nextCursor.isEmpty()){
    self->status->setText(tr("Loading… %1 items").arg(pages->entries.size()));
    self->typedListPage(state,r,canonical,pages,pages->nextCursor,uncommitted);return;
   }
   auto read=self->typedProjection=std::make_shared<LinkedDevices::ListingRead>();
   pane->projectDirectory(canonical,pages,read,[self,state,r,canonical,pane,read,directory=pages->directory,uncommitted](auto projected){
    if(self&&self->typedProjection==read)self->typedProjection.reset();
    if(!typedReadOwner(self,state,pane))return;
    if(!self||self->shuttingDown||!state->attached){finishTypedRead(self,state);return;}
    if(auto error=std::get_if<QString>(&projected)){
     self->typedFailure(r,*error);
     if(uncommitted)self->retireUncommittedTypedRoot(state,pane);else finishTypedRead(self,state);
     return;
    }
    // typedCommit rechecks tab and generation before admitting the packet.
    self->typedCommit(r,canonical,std::get<TypedLinkedListing::Listing>(std::move(projected)),state,directory,uncommitted);
   });
  });
 });
}
// An unopened/recently opened root belongs to the original navigation until
// its first page is accepted. Supersession must not dispatch the next stage.
void retireUncommittedTypedRoot(const std::shared_ptr<TypedPaneState>&state,std::shared_ptr<RetainedLinkedBrowse::Pane> pane){
 if(state->pane!=pane)return;pane->retire();state->pane.reset();state->owner.reset();state->rootAlias.clear();state->directories.clear();state->history.clear();typedComplete(state);
}
void typedOpenRoot(const std::shared_ptr<TypedPaneState>&state,const TypedNavigation&r,const RetainedLinkedBrowse::Identity&owner){
 if(state->pane&&!state->retainedClipboard.contains(state->pane.get()))state->pane->retire();state->pane=std::make_shared<RetainedLinkedBrowse::Pane>();state->directories.clear();state->history.clear();state->owner.reset();state->rootAlias.clear();
 auto pane=state->pane;QPointer<Window> self(this);const auto epoch=++typedCatalogEpoch;
 typedCatalogRequest(pane,[self,state,r,owner,pane,epoch](auto result){
  if(!self||self->shuttingDown||self->typedPanes.value(r.tab)!=state||state->pane!=pane)return;
  if(!self->typedCurrent(r)){self->retireUncommittedTypedRoot(state,pane);return;}
  if(auto error=std::get_if<QString>(&result)){self->typedFailure(r,*error);self->typedComplete(state);return;}
  try{auto catalog=TypedLinkedListing::CatalogRoutes::project(std::get<RetainedLinkedBrowse::Catalog>(std::move(result)));auto alias=catalog.currentAlias(owner);
   if(!alias){self->typedFailure(r,"Reviewed linked folder changed. Select it again.");self->typedComplete(state);return;}
   self->acceptTypedCatalog(epoch,catalog);
   const auto current=catalog.roots.value(*alias).identity;
   pane->open(current,self->typedOperationState(),[self,state,r,pane,alias=*alias](auto opened){
    if(!self||self->shuttingDown||self->typedPanes.value(r.tab)!=state||state->pane!=pane)return;
    if(!self->typedCurrent(r)){self->retireUncommittedTypedRoot(state,pane);return;}
    if(auto error=std::get_if<QString>(&opened)){self->typedFailure(r,*error);self->typedComplete(state);return;}
    auto root=std::get<RetainedLinkedBrowse::DirectoryReceipt>(std::move(opened));state->owner=root.selection;state->rootAlias=alias;state->openedSerial=++self->typedOpenSerial;state->directories.insert(alias,root);
    // New session handles belong only to this export root. Never reconstruct
    // a saved nested route by its historical display names.
    self->typedListPage(state,r,alias,std::make_shared<TypedLinkedListing::PageAccumulator>(TypedLinkedListing::PageAccumulator{root}),{},true);
   });
  }catch(const RetainedLinkedBrowse::Error&e){self->typedFailure(r,e.message);self->typedComplete(state);}
 });
}
void typedResolvePeerAfterWake(const std::shared_ptr<TypedPaneState>&state,TypedNavigation r,int polls=0,QDeadlineTimer deadline=QDeadlineTimer(4500)){
 QPointer<Window> self(this);refreshTypedCatalog([self,state,r,polls,deadline](QString error){
  if(!self||self->shuttingDown)return;if(!self->typedCurrent(r)){self->typedComplete(state);return;}
  if(!error.isEmpty()||!self->typedCatalog){self->typedFailure(r,error.isEmpty()?"Linked catalog unavailable":error);self->typedComplete(state);return;}
  const auto*peer=self->typedCatalog->connectedPeerAuthority(r.peer);if(!peer){self->typedFailure(r,self->typedPeerUnavailable(r.peer));self->typedComplete(state);return;}
  const auto route=peer->route;auto ready=self->typedCatalog->exports.value(route);auto resolved=r;
  if(std::any_of(ready.rows.begin(),ready.rows.end(),[](const auto&row){return row.kind==TypedLinkedListing::Row::Kind::Export;})){
   // Advertisements can outlive host leases. Preserve the actual wake
   // receipt rather than upgrading an Unknown/Starting to false Ready.
   self->typedCommit(resolved,route,std::move(ready),state);return;
  }
  // Readiness can settle asynchronously. Refresh the read-only catalog at
  // most three further times; do not issue another wake or block the GUI.
  if((r.readiness==RetainedLinkedBrowse::PeerReadiness::Starting||r.readiness==RetainedLinkedBrowse::PeerReadiness::Ready)&&polls<3&&!deadline.hasExpired()){
   auto *timer=new QTimer(self);timer->setSingleShot(true);state->wakeDelay=timer;
   QObject::connect(timer,&QTimer::timeout,self,[self,state,r,polls,deadline,timer]{
    timer->deleteLater();state->wakeDelay=nullptr;
    if(!self||self->shuttingDown)return;
    if(!self->typedCurrent(r)){self->typedComplete(state);return;}
    self->typedResolvePeerAfterWake(state,r,polls+1,deadline);
   });
   timer->start(750);return;
  }
  if(peer->readiness!=RetainedLinkedBrowse::PeerReadiness::Unknown)resolved.readiness=peer->readiness;
  else if(resolved.readiness==RetainedLinkedBrowse::PeerReadiness::Ready)resolved.readiness=RetainedLinkedBrowse::PeerReadiness::Starting;
  self->typedCommit(resolved,route,std::move(ready),state);
 });
}
void typedWakeSelectedPeer(const std::shared_ptr<TypedPaneState>&state,TypedNavigation r){
 if(!typedCurrent(r)){typedComplete(state);return;}auto pane=catalogPane;if(!pane){typedFailure(r,"Linked catalog unavailable");typedComplete(state);return;}
 const auto *peer=typedCatalog?typedCatalog->connectedPeerAuthority(r.peer):nullptr;
 if(!peer){typedFailure(r,typedPeerUnavailable(r.peer));typedComplete(state);return;}
 status->setText("Connected · starting shared folders…");QPointer<Window> self(this);const auto epoch=typedCatalogAccepted;
 pane->wakePeer(peer->peer,[self,state,r,pane,epoch](auto result)mutable{
  if(!self||self->shuttingDown)return;
  if(self->catalogPane==pane&&self->typedPeerAdmitted(r.peer)){
   if(auto receipt=std::get_if<RetainedLinkedBrowse::WakeReceipt>(&result);receipt&&(receipt->state==RetainedLinkedBrowse::PeerReadiness::Starting||receipt->state==RetainedLinkedBrowse::PeerReadiness::Ready))self->typedWakeSettling.insert(r.peer,{QDeadlineTimer(4500),*receipt});
   else self->typedWakeSettling.remove(r.peer);
  }
  // Transport retirement belongs to the original worker even if the user
  // switched tabs before its wake receipt. Don't leave a retired helper in
  // the shared catalog slot, or the next explicit navigation fails again.
  const auto error=std::get_if<QString>(&result);
  if(error&&self->catalogPane==pane){self->catalogPane.reset();if(self->typedCatalogAccepted<=epoch){self->typedCatalogStale=true;self->typedPeerSidebar();}}
  if(!self->typedCurrent(r)){self->typedComplete(state);return;}
  if(error){self->typedFailure(r,*error);self->typedComplete(state);return;}
  if(!self->typedPeerAdmitted(r.peer)){self->typedFailure(r,self->typedPeerOwnerChanged());self->typedComplete(state);return;}
  const auto receipt=std::get<RetainedLinkedBrowse::WakeReceipt>(result);r.readiness=receipt.state;r.readinessReason=receipt.reason;self->typedResolvePeerAfterWake(state,r);
 });
}
void startTypedNavigation(const std::shared_ptr<TypedPaneState>&state,const TypedNavigation&r){
 if(!typedCurrent(r))return;state->busy=true;
 auto &tab=tabStates[activeTab];
 // The previously established active session owns exact directory handles.
 // Back/forward uses the original history receipt, never another root label.
 std::optional<RetainedLinkedBrowse::DirectoryReceipt> dir;
 if(r.cursor>=0){auto historyOwner=tab.linkedHistory.value(r.cursor);if(state->history.contains(r.cursor)&&historyOwner&&historyOwner->path==r.path&&state->owner&&historyOwner->owner.sameStableRoot(*state->owner))dir=state->history.value(r.cursor);}
 else if(state->directories.contains(r.path)&&state->owner&&(!r.explicitRoot||r.explicitRoot->sameStableRoot(*state->owner)))dir=state->directories.value(r.path);
 if(dir&&state->pane){typedListPage(state,r,r.path,std::make_shared<TypedLinkedListing::PageAccumulator>(TypedLinkedListing::PageAccumulator{*dir}));return;}
 std::optional<LinkedRouteOwner::Identity> owner=r.explicitRoot;
 if(!owner&&r.cursor>=0){auto previous=tab.linkedHistory.value(r.cursor);if(previous&&previous->path==r.path)owner=previous->owner;}
 if(!owner&&tab.linkedOwner&&tab.linkedOwner->path==r.path)owner=tab.linkedOwner->owner;
 if(owner){typedOpenRoot(state,r,*owner);return;}
 auto browseCatalog=[this,state,r](QString error){
  if(!typedCurrent(r)){typedComplete(state);return;}
  if(!error.isEmpty()||!typedCatalog){typedFailure(r,error.isEmpty()?"Linked catalog unavailable":error);typedComplete(state);return;}
  if(r.path==LinkedDevices::root){typedCommit(r,r.path,typedCatalog->peers,state);return;}
  if(!r.peer.isEmpty()){
   const auto *selected=typedCatalog->connectedPeerAuthority(r.peer);
   if(!selected){typedFailure(r,typedPeerUnavailable(r.peer));typedComplete(state);return;}
   const auto route=selected->route;auto resolved=r;resolved.readiness=selected->readiness;
   if(r.wake&&typedCatalog->catalog.version==2){
    const auto settling=typedWakeSettling.constFind(r.peer);if(settling!=typedWakeSettling.cend()&&!settling->deadline.hasExpired()){resolved.readiness=settling->receipt.state;resolved.readinessReason=settling->receipt.reason;typedResolvePeerAfterWake(state,resolved,0,settling->deadline);return;}
    typedWakeSettling.remove(r.peer);typedWakeSelectedPeer(state,resolved);return;
   }
   typedCommit(resolved,route,typedCatalog->exports.value(route),state);return;
  }
  // A display-only saved/typed export path never chooses a same-name peer.
  typedFailure(r,"Select a reviewed folder from Linked devices.");typedComplete(state);
 };
 // A peer action refreshes readiness instead of trusting an old empty
 // directory. The operation stays in the catalog worker, not a file session.
 if(!typedCatalog||typedCatalogStale||r.force||!r.peer.isEmpty())refreshTypedCatalog(std::move(browseCatalog));else browseCatalog({});
}
void typedListDevices(QString path,quint64 id,bool record,int cursor,bool force){
 // A closed pane deliberately retired its scoped descendant handles. A
 // stable reviewed root can be re-admitted but cannot stand in for a nested
 // original location. Report that exact failure without listing another folder.
 if(reopeningRoute(path)&&activeTab>=0&&activeTab<tabStates.size()){
  const auto&saved=tabStates[activeTab].linkedOwner;
  if(saved&&saved->path==path&&saved->root!=path){navigationFailed(id,"Original linked folder unavailable — the previous directory session ended. Open the reviewed root again to navigate there.");return;}
  const auto typed=typedPanes.value(activeTabIdentity());
  if(path!=LinkedDevices::root&&(!saved||saved->path!=path)&&(!typed||typed->peerAlias!=path||typed->peerId.isEmpty())){navigationFailed(id,"Original linked location unavailable — its reviewed device identity is no longer known. Select it again from Linked devices.");return;}
 }
 const auto tab=activeTabIdentity();auto state=typedPane(tab);std::optional<LinkedRouteOwner::Identity> explicitRoot;
 if(typedExplicitRoot&&typedExplicitRoot->first==path){explicitRoot=typedExplicitRoot->second;state->pendingRoot=typedExplicitRoot;}
 else if(cursor<0&&state->pendingRoot&&state->pendingRoot->first==path)explicitRoot=state->pendingRoot->second;
 QString peer;
 if(typedExplicitPeer&&typedExplicitPeer->first==path)peer=typedExplicitPeer->second;
 else if(cursor>=0&&state->peerHistory.contains(cursor)&&state->peerHistory.value(cursor).first==path)peer=state->peerHistory.value(cursor).second;
 else if(path==state->peerAlias)peer=state->peerId;
 else if(cursor<0&&typedCatalog){if(const auto *selected=typedCatalog->peerAt(path))peer=selected->peerAuthority;}
 const bool wake=typedExplicitPeer&&typedExplicitPeer->first==path;
 TypedNavigation r{std::move(path),tab,id,record,force,cursor,explicitRoot,peer,wake};
 // During the read-only delay no worker owns the pane. A new navigation
 // can take it immediately without waiting up to 750 ms for an obsolete poll.
 if(state->wakeDelay){
  state->wakeDelay->stop();state->wakeDelay->deleteLater();state->wakeDelay=nullptr;
  state->busy=false;state->queued.reset();
 }
 if(state->busy){state->queued=r;return;}startTypedNavigation(state,r);
}
bool typedRefreshPeer(){const auto state=typedPanes.value(activeTabIdentity());if(!state||state->peerAlias!=path||state->peerId.isEmpty())return false;
 typedExplicitPeer=std::make_pair(path,state->peerId);navigate(path,false,true);typedExplicitPeer.reset();return true;
}
void typedNavigateExport(const QString&route,const RetainedLinkedBrowse::Identity&owner,bool newTab=false){
 typedExplicitRoot=std::make_pair(route,owner);if(newTab)addTab(route);else navigate(route,true,true);typedExplicitRoot.reset();
}
void typedNavigatePeer(const QString&route,const QString&peer,bool newTab=false){
 if(!typedPeerAdmitted(peer)){status->setText(typedPeerUnavailable(peer));return;}
 typedExplicitPeer=std::make_pair(route,peer);if(newTab)addTab(route);else navigate(route,true,true);typedExplicitPeer.reset();
}
void openTypedFile(const TypedLinkedListing::Row&row){
 auto state=typedPanes.value(activeTabIdentity());const auto name=row.actualName;
 if(remotePreviewRead||!state||!state->pane||!state->pane->available()||state->busy||!state->owner||!row.parent||!remotePreviewName(name)){
  showOperationError("Original linked file unavailable or busy");return;
 }
 auto lease=std::make_shared<QTemporaryDir>();if(!lease->isValid()){showOperationError("Cannot create private linked file preview");return;}
 auto destination=VirtualDropPin::capture(lease->path());if(!destination){showOperationError("Private preview destination unavailable");return;}
 const auto task=operationTasks.begin("Open linked file",name,1,"items");if(!task)return;
 auto read=std::make_shared<LinkedDevices::ListingRead>();remotePreviewRead=read;state->busy=true;
 operationTasks.setCancelHandler(task,[read]{return read->cancel();},"Cancel open");
 const auto pane=state->pane;const auto tab=activeTabIdentity(),gen=generation;const auto original=path;QPointer<Window> self(this);
 pane->copyLocal({{*row.parent,{row.handle,name,false,row.size}}},destination->receipt(),core,read,
 [self,task](qsizetype done,quint64 bytes,quint64 total){if(self&&!self->shuttingDown){if(total)self->operationTasks.progress(task,bytes,total,"bytes");else self->operationTasks.progress(task,done,1,"items");}},
 [self,state,pane,row,name,destination,lease,read,task,tab,gen,original](auto result){
  QString error;bool usable=true,cancelledKnown=false;
  if(auto message=std::get_if<QString>(&result)){error=*message;usable=false;}
  else{
   const auto &out=std::get<RetainedLinkedBrowse::LocalCopyBatchResult>(result);error=out.error;usable=out.sourceUsable;cancelledKnown=out.cancelledKnown;
   if(error.isEmpty()){
    if(!out.selectionUsable||out.committed.size()!=1)error="Linked file open outcome unconfirmed";
    else{
     const auto &r=out.committed.first();
     if(r.identity.selection!=row.parent->selection||r.identity.session!=row.parent->session||r.identity.guard!=row.parent->guard||r.identity.item!=row.handle||
        !r.sourceCleanupConfirmed||!r.localJournalSettled||r.bytes!=r.identity.size||(row.size&&r.bytes!=*row.size))
       error="Original linked file copy receipt changed";
    }
   }
  }
  if(!usable)pane->retire();
  const bool exactOwner=state->pane==pane&&state->attached;
  if(state->pane==pane){if(!usable){state->pane.reset();state->owner.reset();state->directories.clear();state->history.clear();}finishTypedRead(self,state);}
  if(!self||self->shuttingDown)return;
  if(!exactOwner&&error.isEmpty())error="Original linked file owner changed";
  self->finishRemotePreview(read,task,tab,gen,original,lease,name,error,cancelledKnown);
 });
}
void typedActivateRow(const QString &label,bool newTab=false){
 const auto rowIndex=typedVisible.byName.constFind(label);if(rowIndex==typedVisible.byName.cend())return;const auto row=typedVisible.rows.value(*rowIndex);
 using K=TypedLinkedListing::Row::Kind;
 if(row.kind==K::Peer||row.kind==K::Setup){typedNavigatePeer(row.route,row.peerAuthority,newTab);return;}
 if(row.kind==K::Export&&row.selection){typedNavigateExport(row.route,*row.selection,newTab);return;}
 if(row.kind==K::DeviceFiles){openBroadPeer(row,newTab);return;}
 if(row.kind==K::File){if(!newTab)openTypedFile(row);return;}
 if(row.kind!=K::Directory||!row.parent){showOperationError("Original linked item unavailable");return;}
 auto state=typedPanes.value(activeTabIdentity());if(!state||!state->pane||state->busy)return;const auto tab=activeTabIdentity(),gen=generation;auto pane=state->pane;QPointer<Window> self(this);
 pane->child(*row.parent,row.handle,[self,state,pane,row,tab,gen,newTab](auto result){
  if(!self||self->shuttingDown||self->activeTabIdentity()!=tab||self->generation!=gen||state->pane!=pane)return;
  if(auto error=std::get_if<QString>(&result)){self->showOperationError(*error);return;}
  auto directory=std::get<RetainedLinkedBrowse::DirectoryReceipt>(std::move(result));state->directories.insert(row.route,directory);
  // A new pane must open its own export/session; it cannot borrow this
  // pane's opaque nested item handle. Open the approved root instead.
  if(newTab)self->typedNavigateExport(state->rootAlias,directory.selection,true);else self->navigate(row.route);
 });
}
QList<RetainedLinkedBrowse::LocalCopyItem> typedCopyRows()const{
 QList<RetainedLinkedBrowse::LocalCopyItem> result;auto state=typedPanes.value(activeTabIdentity());
 if(!stableRows()||!view||!state||!state->pane||!state->pane->available()||state->busy||!state->owner)return result;
 QSet<QString> names;const auto selected=view->selectionModel()->selectedIndexes();
 for(const auto &index:selected){
  if(index.column()!=0)continue;
  if(!model.safe(index.row()))return {};const auto at=typedVisible.byName.constFind(model.file(index.row()));if(at==typedVisible.byName.cend())return {};
  const auto &row=typedVisible.rows[*at];const auto &name=row.actualName;
  if(row.kind!=TypedLinkedListing::Row::Kind::File||!row.parent||!LinkedRouteOwner::opaque(name,255)||name=="."||name==".."||name.contains('/')||name.contains('\\')||names.contains(name))return {};
  names.insert(name);result.append({*row.parent,{row.handle,name,false,row.size}});
 }
 return result;
}
void typedCopySelection(){
 auto selected=typedCopyRows();auto state=typedPanes.value(activeTabIdentity());if(selected.isEmpty()||!state){showOperationError("Select regular files with distinct valid names from the reviewed folder");return;}
 auto payload=std::make_shared<TypedClipboardData>(this,state,std::move(selected));
 clipboardPaths.clear();copied.clear();cut=false;QApplication::clipboard()->setMimeData(new TypedClipboard(payload));
 status->setText(QString("Copied %1 linked file(s)").arg(payload->files.size()));
}
void typedPaste(const QMimeData*m){
 auto source=typedClipboardOwner(m);if(!source||!typedPasteAvailable(path,m)){showOperationError("Original linked clipboard source unavailable or busy");return;}
 auto destination=VirtualDropPin::capture(path);if(!destination){showOperationError("Choose a writable local destination");return;}
 const auto count=source->files.size();const auto task=operationTasks.begin("Copy files",destination->path,count,"items");if(!task)return;
 source->busy=true;const bool current=source->state->pane==source->pane;if(current)source->state->busy=true;
 auto cancelled=std::make_shared<LinkedDevices::ListingRead>();operationTasks.setCancelHandler(task,[cancelled]{return cancelled->cancel();},"Cancel copy");
 QPointer<Window> target(this);
 source->pane->copyLocal(source->files,destination->receipt(),core,cancelled,[target,task,count](qsizetype completed,quint64 bytes,quint64 total){
  if(!target||target->shuttingDown)return;if(count==1&&total)target->operationTasks.progress(task,bytes,total,"bytes");else target->operationTasks.progress(task,completed,count,"items");
 },[target,source,destination,task,count](auto result){
  source->busy=false;
  QString error;qsizetype committed=0;bool usable=true,selectionUsable=true,cancelledKnown=false;
  if(auto message=std::get_if<QString>(&result)){error=*message;usable=false;}
  else{const auto &receipt=std::get<RetainedLinkedBrowse::LocalCopyBatchResult>(result);committed=receipt.committed.size();error=receipt.error;usable=receipt.sourceUsable;selectionUsable=receipt.selectionUsable;cancelledKnown=receipt.cancelledKnown;}
  if(!selectionUsable||!usable)source->valid=false;if(!usable)source->pane->retire();
  if(source->state->pane==source->pane){if(!usable){source->state->pane.reset();source->state->owner.reset();source->state->directories.clear();source->state->history.clear();}finishTypedRead(source->origin,source->state);}
  if(!target||target->shuttingDown)return;
  if(error.isEmpty()&&committed!=count)error="Linked copy outcome unconfirmed";
  if(committed)target->operationTasks.progress(task,committed,count,"items");
  const auto detail=error.isEmpty()?QString():QString("%1 of %2 files committed. %3").arg(committed).arg(count).arg(error);
  if(cancelledKnown)target->operationTasks.acknowledgeCancellation(task);
  target->operationTasks.finish(task,error.isEmpty(),detail);
  if(target->path==destination->path&&target->stableRows())target->refresh(true);
  if(!error.isEmpty()&&!cancelledKnown)target->showOperationError(detail);
 });
}
void typedStatRow(const QString &label){
 const auto at=typedVisible.byName.constFind(label);if(at==typedVisible.byName.cend())return;const auto row=typedVisible.rows.value(*at);if(!row.parent)return;
 auto state=typedPanes.value(activeTabIdentity());if(!state||!state->pane||state->busy)return;state->busy=true;auto pane=state->pane;const auto tab=activeTabIdentity(),gen=generation;QPointer<Window> self(this);
 pane->stat(*row.parent,row.handle,[self,state,pane,tab,gen](auto result){
  if(!typedReadOwner(self,state,pane))return;
  if(auto error=std::get_if<QString>(&result)){if(self&&!self->shuttingDown&&state->attached&&self->activeTabIdentity()==tab&&self->generation==gen)self->showOperationError(*error);pane->retire();state->pane.reset();state->owner.reset();state->directories.clear();state->history.clear();finishTypedRead(self,state);return;}
  auto receipt=std::get<RetainedLinkedBrowse::StatReceipt>(std::move(result));pane->consumeStat(receipt.request,[self,state,pane,tab,gen,receipt](auto ack){
   if(!typedReadOwner(self,state,pane))return;
   if(self&&!self->shuttingDown&&state->attached&&self->activeTabIdentity()==tab&&self->generation==gen){if(auto error=std::get_if<QString>(&ack))self->showOperationError(*error);else if(!receipt.entry)self->showOperationError(receipt.failure);else{const auto &entry=*receipt.entry;self->status->setText(entry.name+(entry.size?QStringLiteral(" · %1 bytes").arg(*entry.size):QString()));}}
   if(std::holds_alternative<QString>(ack)||(!receipt.entry&&(receipt.failure=="permission_lost"||receipt.failure=="changed"||receipt.failure=="unavailable"))){pane->retire();state->pane.reset();state->owner.reset();state->directories.clear();state->history.clear();}
   finishTypedRead(self,state);
  });
 });
}


#ifdef MYFM_NATIVE_QA
// Read-only private compositor observation, like the existing native DnD
// geometry hook. It neither selects rows nor navigates, overrides the helper,
// reports source handles/guards/accounts, or runs during normal usage.
public:
 // Deterministic QA-only delayed native model parse; no provider request
 // is synthesized by production, and the real DSO UI regression is separate.
 void linkedPeerOwnerModelFixture(){
  auto *ready=new QTimer(this);ready->setInterval(15);auto ticks=std::make_shared<int>(0);
  connect(ready,&QTimer::timeout,this,[this,ready,ticks]{
   if(++*ticks>500){ready->stop();qApp->exit(94);return;}
   if(typedCatalogBusy||!stableRows()||model.rowCount()!=1||model.file(0)!="owner-origin.bin")return;
   ready->stop();ready->deleteLater();
   // Both peer exports and even an unselected catalog root have an owner.
   auto phase=std::make_shared<int>(0);auto invalid=std::make_shared<bool>(false);
   auto inspect=[this,invalid]{for(int i=0;i<model.rowCount();++i)if(model.file(i)!="owner-origin.bin")*invalid=true;};
   connect(&model,&QAbstractItemModel::modelReset,this,inspect);
   connect(&model,&QAbstractItemModel::rowsInserted,this,inspect);
   connect(&model,&QAbstractItemModel::dataChanged,this,inspect);
   auto step=std::make_shared<std::function<void()>>();std::weak_ptr<std::function<void()>> weak=step;
   *step=[this,phase,invalid,weak]{
    if(*phase==3){fprintf(stderr,"LINKED_OWNER_MODEL_PREAPPLY_RETIRED_BOTH_PASS\n");qApp->exit(*invalid?95:0);return;}
    const bool rootPhase=*phase==1,cancelPhase=*phase==2;
    RetainedLinkedBrowse::Catalog old;old.version=2;old.account=QString(64,'a');old.localDevice=QString(64,'0');old.peers={{QString(64,'b'),"Old Fixture",false}};
    auto successor=old;successor.account=QString(64,'e');successor.localDevice=QString(64,'1');successor.peers[0].name="Successor Fixture";
    acceptTypedCatalog(++typedCatalogEpoch,TypedLinkedListing::CatalogRoutes::project(old));
    const auto peer=typedCatalog->peers.rows.first();const auto target=rootPhase?LinkedDevices::root:peer.route;
    auto listing=rootPhase?typedCatalog->peers:typedCatalog->exports.value(peer.route);
    auto *pool=QThreadPool::globalInstance();if(!pool->waitForDone(5000)){qApp->exit(96);return;}
    const auto threads=pool->maxThreadCount();pool->setMaxThreadCount(1);
    auto started=std::make_shared<QSemaphore>(),gate=std::make_shared<QSemaphore>();
    auto blocker=QtConcurrent::run([started,gate]{started->release();gate->acquire();});
    if(!started->tryAcquire(1,5000)){gate->release();pool->setMaxThreadCount(threads);qApp->exit(97);return;}
    auto state=typedPane(activeTabIdentity());state->busy=true;
    TypedNavigation r{target,activeTabIdentity(),++generation,false,true,-1,std::nullopt,rootPhase||cancelPhase?QString():peer.peerAuthority};
    pending=target;model.setMutationAllowed(false);
    typedCommit(r,target,std::move(listing),state);
    const bool wasPending=typedPendingPeerModel.has_value();
    if(cancelPhase){model.cancelPendingLoad();++generation;}else acceptTypedCatalog(++typedCatalogEpoch,TypedLinkedListing::CatalogRoutes::project(successor));
    const bool retiredBeforeRelease=!typedPendingPeerModel&&model.rowCount()==1&&model.file(0)=="owner-origin.bin";
    gate->release();const bool parsed=pool->waitForDone(5000);pool->setMaxThreadCount(threads);
    if(!wasPending||!retiredBeforeRelease||!parsed){qApp->exit(98);return;}
    auto next=weak.lock();if(!next){qApp->exit(99);return;}
    QTimer::singleShot(100,this,[this,phase,invalid,next,state,rootPhase,cancelPhase]{
     if(*invalid||state->busy||typedPendingPeerModel||model.rowCount()!=1||model.file(0)!="owner-origin.bin"||
        (!cancelPhase&&!status->text().contains(rootPhase?"Linked catalog owner changed":"Original linked device owner changed"))){qApp->exit(99);return;}
     fprintf(stderr,"LINKED_OWNER_MODEL_PREAPPLY_%s_PASS\n",cancelPhase?"CANCEL":rootPhase?"ROOT":"PEER");++*phase;(*next)();
    });
   };(*step)();
  });ready->start();
 }
 void linkedBrowseObservationFixture(){
  const auto args=QCoreApplication::arguments();if(!args.contains("--linked-typed-observe"))return;
  const auto root=QDir(qEnvironmentVariable("MYFM_PRIVATE_DND_ROOT")).canonicalPath();
  const auto runtime=QDir(qEnvironmentVariable("XDG_RUNTIME_DIR")).canonicalPath();
  const auto proof=qEnvironmentVariable("MYFM_LINKED_OBSERVE_PATH");const QFileInfo target(proof),owned(root);
  struct stat st{};const auto native=QFile::encodeName(root);
  if(root.isEmpty()||runtime.isEmpty()||!runtime.startsWith(root+"/")||!owned.isDir()||::lstat(native.constData(),&st)!=0||st.st_uid!=::geteuid()||(st.st_mode&077)!=0||!target.isAbsolute()||target.isSymLink()||!target.absolutePath().startsWith(root+"/")||QDir(target.absolutePath()).canonicalPath()!=target.absolutePath()){qApp->exit(93);return;}
  if(qEnvironmentVariable("MYFM_LINKED_OWNER_MODEL_TEST")=="1"){linkedPeerOwnerModelFixture();return;}
  const bool observeTasks=qEnvironmentVariable("MYFM_LINKED_OBSERVE_TASKS")=="1";
  auto *timer=new QTimer(this);timer->setInterval(50);auto ticks=std::make_shared<int>(0);
  connect(timer,&QTimer::timeout,this,[this,timer,ticks,proof,observeTasks]{
   if(shuttingDown||++*ticks>2400){timer->stop();return;}
   const bool linked=LinkedDevices::inside(path)&&stableRows()&&view&&view->isVisible();
   if(!linked&&!observeTasks&&(!side||!side->isVisible()||!linkedRoot))return;
   QJsonArray rows;const auto *broad=linked?broadPage():nullptr;
   if(linked)for(int i=0;i<model.rowCount();++i){
    const auto name=model.file(i);const auto rect=view->visualRect(model.index(i,0));QJsonArray point;
    if(rect.isValid()&&view->viewport()->rect().contains(rect.center())){const auto p=view->viewport()->mapTo(this,rect.center());point={p.x(),p.y()};}
    if(broad){
     const auto route=LinkedDevices::child(path,name);const auto &page=broad->visible;
     if(!page.ids.contains(route))continue;
     rows.append(QJsonObject{{"name",name},{"kindName",page.folders.contains(route)?"directory":"file"},{"point",point},
      {"removable",page.removable.contains(route)},{"trashable",page.trashable.contains(route)},
      {"mountable",page.mountable.contains(route)},{"unmountable",page.unmountable.contains(route)}});
    }else{
     const auto at=typedVisible.byName.constFind(name);if(at==typedVisible.byName.cend())continue;
     const auto &row=typedVisible.rows[*at];using K=TypedLinkedListing::Row::Kind;
     QString kind=row.kind==K::Peer?"peer":row.kind==K::Setup?"setup":row.kind==K::Export?"reviewed-export":row.kind==K::DeviceFiles?"device-files":row.kind==K::Directory?"directory":"file";
     rows.append(QJsonObject{{"name",name},{"kind",int(row.kind)},{"kindName",kind},{"point",point}});
    }
   }
   QJsonArray sidebar;if(linkedRoot&&side&&side->isVisible())for(int i=0;i<linkedRoot->childCount();++i){auto*item=linkedRoot->child(i);const auto rect=side->visualItemRect(item);QJsonArray point;
    if(rect.isValid()&&side->viewport()->rect().contains(rect.center())){const auto p=side->viewport()->mapTo(this,rect.center());point={p.x(),p.y()};}
    sidebar.append(QJsonObject{{"name",item->text(0)},{"route",item->data(0,Qt::UserRole).toString()},{"kind",typedCatalog&&typedCatalog->peerAt(item->data(0,Qt::UserRole).toString())?int(typedCatalog->peerAt(item->data(0,Qt::UserRole).toString())->kind):-1},{"tip",item->toolTip(0)},{"selectable",bool(item->flags()&Qt::ItemIsSelectable)},{"point",point}});
   }
   const auto state=typedPanes.value(activeTabIdentity());const auto serial=state?state->openedSerial:0;
   QJsonObject snapshot{{"width",width()},{"height",height()},{"path",path},{"rows",rows},{"sidebar",sidebar},{"status",status->text()},{"pane",qint64(serial)},{"catalog",qint64(typedCatalogAccepted)},{"back",backAction->isEnabled()},{"broad",broad!=nullptr},{"broadWritable",broad&&broad->visible.writable}};
   if(observeTasks){
    const auto point=[this](QWidget*w){QJsonArray result;if(w&&w->isVisible()&&w->isEnabled()){const auto p=mapFromGlobal(w->mapToGlobal(w->rect().center()));result={p.x(),p.y()};}return result;};
    auto*button=findChild<QToolButton*>("operationTasksButton");QJsonArray cancel;
    if(button&&button->menu()&&QApplication::activePopupWidget()==button->menu())
      for(auto*control:button->menu()->findChildren<QToolButton*>("taskCancel")){auto p=point(control);if(!p.isEmpty()){if(!cancel.isEmpty()){cancel={};break;}cancel=p;}}
    const auto*t=operationTasks.row(operationTasks.admissionSerial());QJsonObject task{{"active",operationTasks.activeCount()},{"button",point(button)},{"cancel",cancel}};
    if(t){task.insert("state",int(t->state));task.insert("done",qint64(t->done));task.insert("total",qint64(t->total));}
    snapshot.insert("task",task);
   }
   const auto data=QJsonDocument(snapshot).toJson(QJsonDocument::Compact);
   QFile before(proof);if(before.open(QIODevice::ReadOnly)&&before.readAll()==data)return;before.close();QSaveFile out(proof);if(!out.open(QIODevice::WriteOnly)||out.write(data)!=data.size()||!out.commit()){timer->stop();qApp->exit(93);}
  });timer->start();
 }
private:

#endif // MYFM_NATIVE_QA
