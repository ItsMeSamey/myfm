#pragma once
#include "typed_linked_listing.hpp"
#include "local_linked_copy_stage.hpp"
#include "local_drop_choice.hpp" // Existing pinned shared UI VirtualDropPin.

namespace TypedLinkedCli {
using namespace RetainedLinkedBrowse;
inline const QString rootPath=QStringLiteral("devices:/");

// A CLI has no retained tab identity between invocations. Return readable
// canonical components carrying the full stable peer/export identity tag.
// The label is decorative, including after relabeling; it cannot select a
// different peer/root. These are identity selectors, never access grants.
inline QString rootTag(const Identity &identity){
    return QString::fromLatin1(QCryptographicHash::hash(TypedLinkedListing::identityKey(identity),QCryptographicHash::Sha256).toHex());
}
inline QString component(const QString &label,const QString &tag){
    require(LinkedRouteOwner::hex64(tag),"Invalid linked route identity");
    return TypedLinkedListing::fit(TypedLinkedListing::alias(label),QStringLiteral(" [")+tag+"]");
}
inline QString tag(const QString &part){
    require(part.size()>67&&part.at(part.size()-67)==' '&&part.at(part.size()-66)=='['&&part.endsWith(']'),
        "Choose a current linked route from 'myfm list devices:/'");
    const auto value=part.mid(part.size()-65,64);
    require(LinkedRouteOwner::hex64(value),"Invalid linked route identity");return value;
}
struct Path {QString peer,exportRoot;QStringList descendants;};
inline Path parse(const QString &path){
    if(path==rootPath)return {};
    require(LinkedRouteOwner::route(path),"Invalid linked device path");
    const auto parts=path.mid(rootPath.size()).split('/');Path result;
    result.peer=tag(parts.at(0));if(parts.size()>1)result.exportRoot=tag(parts.at(1));
    result.descendants=parts.mid(2);return result;
}
inline QString sharedOperationState(){
    const auto location=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    require(!location.isEmpty(),"Cannot retain original linked operation identity");
    return location+"/linked-browse-operation.json"; // Same path as GUI pane owner.
}
inline bool sameDirectory(const DirectoryReceipt&a,const DirectoryReceipt&b){
    return a.selection==b.selection&&a.session==b.session&&a.guard==b.guard&&a.handle==b.handle;
}
inline QStringList sorted(QStringList names){names.sort();return names;}

class Session final {
    struct Cached {DirectoryReceipt directory;TypedLinkedListing::Listing listing;QList<Entry> actual;};
    Client client;
    TypedLinkedListing::CatalogRoutes routes;
    bool closed=false;
    std::optional<DirectoryReceipt> originalRoot;
    QString canonical;
    QHash<QString,Cached> directories;
public:
    struct Selected {DirectoryReceipt parent;Entry actual;QString route;};
    Session():routes(TypedLinkedListing::CatalogRoutes::project(client.catalog())){}
    Session(const Session&)=delete;Session&operator=(const Session&)=delete;
    ~Session(){if(!closed)client.close();}
    void finish(){if(closed)return;closed=true;require(client.close(),"Original linked session close unconfirmed");}
    const Peer& peer(const QString &identity)const{
        const auto at=std::find_if(routes.catalog.peers.cbegin(),routes.catalog.peers.cend(),[&](const Peer&p){return p.id==identity;});
        require(at!=routes.catalog.peers.cend(),"Original linked peer is not currently connected");return *at;
    }
    const Root& reviewedRoot(const Path&p)const{
        require(!p.peer.isEmpty()&&!p.exportRoot.isEmpty(),"Choose a reviewed linked folder from the catalog");
        const auto &selectedPeer=peer(p.peer);
        require(selectedPeer.hasRoots,"Connected device has no reviewed folder. Select a share in Centeral on that device.");
        const Root *result=nullptr;
        for(const auto&r:routes.catalog.roots)if(r.identity.peer()==p.peer&&rootTag(r.identity)==p.exportRoot){
            require(!result,"Ambiguous original linked export identity");result=&r;
        }
        require(result,"Original reviewed linked folder changed or is unavailable");return *result;
    }
    QStringList peerNames()const{
        QStringList result;for(const auto&p:routes.catalog.peers)result<<component(p.name,p.id);return sorted(result);
    }
    QStringList exportNames(const QString &identity)const{
        const auto &selected=peer(identity);
        require(selected.hasRoots,"Connected device has no reviewed folder. Select a share in Centeral on that device.");
        QStringList result;for(const auto&r:routes.catalog.roots)if(r.identity.peer()==identity)result<<component(r.displayName,rootTag(r.identity));
        return sorted(result);
    }
    void open(const Path&p,const QString &operationState){
        require(!originalRoot,"Original linked requester already opened");const auto &selected=reviewedRoot(p);
        canonical=rootPath+component(peer(p.peer).name,p.peer)+"/"+component(selected.displayName,p.exportRoot);
        originalRoot=client.open(selected.identity,[&]{return allocateOperation(operationState);});
    }
private:
    const Cached& directory(const DirectoryReceipt &selected,const QString &path){
        const auto prior=directories.constFind(path);
        if(prior!=directories.cend()){
            require(sameDirectory(prior->directory,selected),"Original linked directory changed");return prior.value();
        }
        TypedLinkedListing::PageAccumulator pages{selected};
        do{
            auto reply=client.list(selected,pages.nextCursor);
            if(!reply.failure.isEmpty()){
                // An exact terminal failure was consumed; ACK only that actual result.
                client.acknowledge(reply.request);throw Error{"Linked folder is unavailable: "+reply.failure};
            }
            require(pages.consume(reply),"Linked directory pagination changed");
            client.acknowledge(reply.request);
        }while(!pages.nextCursor.isEmpty());
        // Reuse the GUI's canonical item alias rules and exact admitted handles.
        auto listing=TypedLinkedListing::page(path,pages.snapshot());
        return directories.insert(path,Cached{selected,std::move(listing),std::move(pages.entries)}).value();
    }
    Selected item(const DirectoryReceipt &parent,const QString &route,const QString &name){
        const auto &page=directory(parent,route);const auto found=page.listing.byName.constFind(name);
        require(found!=page.listing.byName.cend(),"Linked item is unavailable in the current folder");
        const auto &row=page.listing.rows.at(*found);
        const auto actual=std::find_if(page.actual.cbegin(),page.actual.cend(),[&](const Entry&e){return e.handle==row.handle;});
        require(row.parent&&sameDirectory(*row.parent,parent)&&actual!=page.actual.cend(),"Original linked item receipt changed");
        return {parent,*actual,row.route};
    }
    std::pair<DirectoryReceipt,QString> traverse(const QStringList &names){
        require(originalRoot.has_value(),"Original linked root absent");auto selected=*originalRoot;auto route=canonical;
        for(const auto&name:names){auto entry=item(selected,route,name);
            require(entry.actual.directory,"Linked path component is not a directory");
            selected=client.child(entry.parent,entry.actual.handle);route=entry.route;
        }return {selected,route};
    }
public:
    QStringList list(const QStringList &names){
        auto [selected,route]=traverse(names);const auto &page=directory(selected,route);QStringList result;
        for(const auto&row:page.listing.rows)result<<row.route.section('/',-1);return sorted(result);
    }
    Selected select(const QStringList &names){
        require(!names.isEmpty(),"Choose a file or directory inside the reviewed linked folder");
        auto [parent,route]=traverse(names.mid(0,names.size()-1));return item(parent,route,names.last());
    }
    QJsonObject stat(const QStringList &names){
        require(originalRoot.has_value(),"Original linked root absent");
        const auto target=names.isEmpty()?Selected{*originalRoot,Entry{originalRoot->handle,{},true,{}},canonical}:select(names);
        const auto receipt=client.stat(target.parent,target.actual.handle);
        if(!receipt.entry){client.acknowledgeStat(receipt.request);throw Error{"Linked item is unavailable: "+receipt.failure};}
        const auto &entry=*receipt.entry;
        QJsonObject result{{"name",entry.name},{"directory",entry.directory},{"size",entry.size?QJsonValue(qint64(*entry.size)):QJsonValue(QJsonValue::Null)}};
        client.acknowledgeStat(receipt.request);return result;
    }
    CopyReceipt copyFile(const Selected &selected,const std::shared_ptr<VirtualDropPin>&destination,const QString&core){
        require(!selected.actual.directory,"Recursive linked folder copy is not available yet");
        const auto &name=selected.actual.name;
        // Preserve the actual filename. A presentation alias isn't a local pathname.
        require(LinkedRouteOwner::opaque(name,255)&&name!="."&&name!=".."&&!name.contains('/')&&!name.contains('\\'),
            "Selected linked filename cannot be represented locally");
        require(destination&&destination->current(),"Original local destination changed");
        LocalCopyStage stage(core,destination->receipt(),name,{},{});
        return client.copyFile(selected.parent,selected.actual.handle,stage.sink({}));
    }
};

inline QStringList list(const QString &path){
    const auto route=parse(path);Session session;QStringList result;
    if(route.peer.isEmpty())result=session.peerNames();
    else if(route.exportRoot.isEmpty())result=session.exportNames(route.peer);
    else{session.open(route,sharedOperationState());result=session.list(route.descendants);}
    session.finish();return result;
}
inline QJsonObject stat(const QString &path){
    const auto route=parse(path);require(!route.exportRoot.isEmpty(),"Choose a reviewed linked folder or item");
    Session session;session.open(route,sharedOperationState());auto result=session.stat(route.descendants);session.finish();return result;
}
inline void copyToLocal(const QStringList &sources,const QString &destination,const QString &core){
    require(!sources.isEmpty(),"Choose a linked file to copy");
    // Capture the exact existing local directory before any remote catalog or Open.
    const auto pinned=VirtualDropPin::capture(destination);require(bool(pinned),"Choose an existing writable local destination");
    require(QFileInfo(core).isExecutable(),"Linked local copy worker unavailable");
    struct Group {Path root;QList<Path> sources;};QList<Group> groups;QHash<QString,int> groupIndex;
    for(const auto&source:sources){
        const auto path=parse(source);require(!path.exportRoot.isEmpty()&&!path.descendants.isEmpty(),"Choose a linked file inside a reviewed folder");
        const auto key=path.peer+path.exportRoot;
        if(!groupIndex.contains(key)){groupIndex.insert(key,int(groups.size()));groups.append(Group{path,{}});}
        groups[groupIndex.value(key)].sources.append(path);
    }
    const auto operationState=sharedOperationState();qsizetype committed=0;
    try{
        // One retained helper/catalog/Open per distinct original reviewed root,
        // never per file or per row. Within a root each directory is listed once.
        for(const auto&group:groups){
            Session session;session.open(group.root,operationState);
            for(const auto&source:group.sources){
                const auto selected=session.select(source.descendants);const auto receipt=session.copyFile(selected,pinned,core);++committed;
                require(receipt.sourceCleanupConfirmed,"Local file committed; original source copy cleanup unconfirmed. Do not retry.");
                require(receipt.localJournalSettled,"Local file committed; destination journal retirement unconfirmed. Do not retry.");
            }
            session.finish();
        }
    }catch(const Error&e){
        if(committed)throw Error{QString::number(committed)+" file(s) already committed. "+e.message};
        throw;
    }
}
}
