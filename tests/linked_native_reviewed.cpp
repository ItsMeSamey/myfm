// Exact production Qt adapter against an owned ABI fixture. Provider wire
// authorization/real network are independently qualified by MySync C probe.
#include "../ui/retained_linked_browse.hpp"
#include "../ui/typed_linked_listing.hpp"
#include <cassert>
using namespace RetainedLinkedBrowse;
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);QTemporaryDir own("/fixture/reviewed-XXXXXX");assert(own.isValid());
 const auto state=own.filePath("operation.json");
 for(const auto mode:{"bad-guard","bad-id","normal"}){
    qputenv("MYFM_FIXTURE_REVIEW_MODE",mode);
    Client client;
    auto roster=client.catalog();assert(roster.version==2&&roster.roots.size()==1&&roster.peers.size()==1&&roster.peers.first().readiness==PeerReadiness::Unknown);
    roster=client.catalog();assert(roster.version==2&&roster.roots.size()==1&&roster.peers.size()==1&&roster.peers.first().readiness==PeerReadiness::Unknown);
    const auto projected=TypedLinkedListing::CatalogRoutes::project(roster);assert(projected.peers.rows.size()==1);
    const auto actions=projected.exports.value(projected.peers.rows.first().route);
    assert(actions.rows.size()==2&&actions.rows.first().kind==TypedLinkedListing::Row::Kind::DeviceFiles&&actions.rows.first().handle==roster.account+"_"+roster.peers.first().id);
    const auto wake=client.wakePeer(roster.peers.first().id);assert(wake.state==PeerReadiness::Starting&&wake.reason=="host_starting");
    bool refused=false;
    try{
       auto root=client.open(roster.roots.first().identity,[&]{return allocateOperation(state);});
       auto page=client.list(root);assert(page.entries.size()==1);
       client.acknowledge(page.request);
       auto info=client.stat(root,page.entries.first().handle);assert(info.entry&&info.entry->size==page.entries.first().size);client.acknowledgeStat(info.request);
       QByteArray observed;std::optional<CopyIdentity> original;int blocks=0,commits=0,settled=0;
       CopySink sink{
        [&](const CopyIdentity&i){original=i;return true;},
        [&](const CopyIdentity&i,quint64 offset,const QByteArray&bytes)->std::optional<quint64>{assert(original&&*original==i&&offset==quint64(observed.size()));++blocks;observed+=bytes;return quint64(observed.size());},
        [&](const CopyReceipt&r){assert(original&&*original==r.identity&&r.sha256==QString::fromLatin1(QCryptographicHash::hash(observed,QCryptographicHash::Sha256).toHex()));++commits;return CommitDisposition::Committed;},
        [&](const CopyReceipt&r){assert(r.sourceCleanupConfirmed);++settled;return true;}
       };
       auto receipt=client.copyFile(root,page.entries.first().handle,sink);
       assert(blocks==1&&commits==1&&settled==1&&receipt.sourceCleanupConfirmed&&receipt.localJournalSettled&&client.close());
    }catch(const Error&){refused=true;assert(!client.close());}
    assert(refused==(QByteArrayView(mode)!="normal"));
 }
 puts("NATIVE_QT_REVIEWED_EXACT_CATALOG_RAW_ACK_COPY_GUARD_RECEIPT_REFUSAL");
}
