#include "../ui/typed_linked_listing.hpp"
#include <cassert>
using namespace LinkedRouteOwner;
using namespace TypedLinkedListing;
static Identity make(QChar peer,QChar key,int revision=1,QString resource="folder-a"){
 QJsonObject d{{"version",1},{"export_id","export"},{"export_revision",revision},{"protocol","centeral.live-folder.v1"},{"host_account",QString(64,'a')},{"host_device",QString(64,peer)},{"resource_public_key",QString(64,key)},{"root","root"},{"state","active"}};
 auto o=Identity::parse({{"resource",QJsonObject{{"app_id","centeral.shared-folders"},{"resource_id",resource}}},{"public_key",QString(64,key)},{"descriptor",d}});assert(o);return *o;
}
int main(){const auto original=make('b','c'),other=make('d','e'),fresh=make('b','c',2);auto old=*BoundRoute::bind(original,"devices:/Same (old)/Shared","devices:/Same (old)/Shared/Docs");auto next=old.rebase(fresh,"devices:/Same/Shared");assert(next&&next->owner==fresh&&next->path=="devices:/Same/Shared/Docs"&&!old.rebase(other,"devices:/Same/Shared"));
 QStringList paths{"/local",old.path,next->path};History history;history.insert(1,old);history.insert(2,next);auto persisted=persistHistory(history,paths);auto restored=restoreHistory(persisted,paths);assert(restored==history&&restoreHistory({},paths).isEmpty());auto wrong=paths;wrong[1]="devices:/Same replacement";assert(restoreHistory(persisted,wrong).isEmpty());assert(!persisted.contains("session")&&!persisted.contains("handle"));
 Catalog catalog;catalog.account=original.account();catalog.localDevice=QString(64,'f');catalog.peers={{original.peer(),"Same",true},{other.peer(),"Same",true},{QString(64,'0'),"Setup",false}};catalog.roots={{"Same","Shared",fresh,false},{"Same","Shared",other,false}};
 auto projected=CatalogRoutes::project(catalog);assert(projected.peers.rows.size()==3&&projected.roots.size()==2&&projected.peers.rows.last().kind==Row::Kind::Setup);auto alias=projected.currentAlias(original);assert(alias&&projected.roots.value(*alias).identity==fresh);
 const auto peerKey=projected.connectedPeer(original.peer())->peerAuthority;
 assert(projected.connectedPeerAuthority(peerKey)&&projected.exports.value(projected.connectedPeer(original.peer())->route).rows.first().peerAuthority==peerKey);
 auto renamed=catalog;renamed.peers.first().name="Renamed";auto same=CatalogRoutes::project(renamed);
 assert(sameCatalogOwner(same.catalog,catalog)&&same.connectedPeerAuthority(peerKey)&&same.connectedPeerAuthority(peerKey)->route!=projected.connectedPeerAuthority(peerKey)->route);
 auto successor=catalog;successor.localDevice=QString(64,'1');auto changedLocal=CatalogRoutes::project(successor);
 assert(!sameCatalogOwner(changedLocal.catalog,catalog)&&!changedLocal.connectedPeerAuthority(peerKey)&&changedLocal.connectedPeer(original.peer()));
 successor=catalog;successor.account=QString(64,'1');successor.roots.clear();for(auto&peer:successor.peers)peer.hasRoots=false;
 auto changedAccount=CatalogRoutes::project(successor);assert(!sameCatalogOwner(changedAccount.catalog,catalog)&&!changedAccount.connectedPeerAuthority(peerKey)&&changedAccount.connectedPeer(original.peer()));
 assert(changedAccount.connectedPeerAuthority(changedAccount.connectedPeer(original.peer())->peerAuthority));
 DirectoryReceipt dir{fresh,"session","root",QJsonObject{{"guard","owned"}}};PageAccumulator accumulator{dir};Page first{1,dir,{{"dir1","Contains/slash",true,std::nullopt}},"next",{}};assert(accumulator.consume(first));Page repeated{2,dir,{},"next",{}};assert(!accumulator.consume(repeated));Page duplicate{2,dir,{{"dir1","Other",false,1}},"last",{}};assert(!accumulator.consume(duplicate));auto different=dir;different.guard={{"guard","wrong"}};assert(!accumulator.consume(Page{2,different,{},"last",{}}));Page final{2,dir,{{"file1","Normal",false,5}},{},{}};assert(accumulator.consume(final));auto view=page(*alias,accumulator.snapshot());assert(view.rows.size()==2&&view.rows.first().name=="Contains/slash"&&view.rows.first().handle=="dir1"&&view.rows.first().parent->guard==dir.guard);
 const auto modelName=view.rows.first().route.section('/',-1);assert(!modelName.contains('/')&&view.byName.value(modelName)==0&&!view.byName.contains("Contains/slash")&&view.byName.value("Normal")==1&&view.packet.contains(modelName.toUtf8()));
 fprintf(stderr,"LINKED_PERSISTENCE_ALIAS_CURSOR_PASS stable-revision history exact-owner safe-model-alias repeated-cursor duplicate-handle foreign-guard\n");}
