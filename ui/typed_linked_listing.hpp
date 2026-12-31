#pragma once
#include "retained_linked_browse.hpp"
#include <QtEndian>

namespace TypedLinkedListing {
using namespace RetainedLinkedBrowse;
// The visible model name and breadcrumb alias are presentation. The exact
// selected catalog identity or session-owned item receipt is retained next to
// the row; no path/name is sent to the Provider as a lookup authority.
struct Row {
    enum class Kind{Peer,Setup,Export,DeviceFiles,Directory,File};
    Kind kind;QString name,route,peer;std::optional<Identity> selection;
    std::optional<DirectoryReceipt> parent;QString handle;
    std::optional<quint64> size;bool uploadHint=false;QString actualName;PeerReadiness readiness=PeerReadiness::Unknown;QString peerAuthority;
};
struct Listing {QList<Row> rows;QHash<QString,int> byName;QByteArray packet;};
inline QString shortHash(const QByteArray &id,int count=8){return QString::fromLatin1(QCryptographicHash::hash(id,QCryptographicHash::Sha256).toHex().left(count));}
inline QString fit(QString base,const QString&suffix){while((base+suffix).toUtf8().size()>255&&!base.isEmpty())base.chop(base.at(base.size()-1).isLowSurrogate()&&base.size()>1?2:1);return base+suffix;}
inline QString alias(QString name){name.replace('/' ,QChar(0x2215));name.replace('\\',QChar(0x2216));if(name=="."||name=="..")name.prepend(QChar(0x2024));return fit(name,{});}
inline QString uniqueLabel(const QString &label,const QByteArray &id,QSet<QString>&used,const QHash<QString,int>&counts){
    auto candidate=fit(label,{});if(counts.value(label)==1&&!used.contains(candidate)){used.insert(candidate);return candidate;}
    for(int count=8;count<=64;count+=8){candidate=fit(label," ("+shortHash(id,count)+")");if(!used.contains(candidate)){used.insert(candidate);return candidate;}}
    throw Error{"Ambiguous linked display labels"};
}
inline QString child(const QString &root,const QString &part){return root+(root=="devices:/"?QString():QStringLiteral("/"))+part;}
inline QByteArray identityKey(const Identity &id){auto selection=id.selection;auto d=selection.value("descriptor").toObject();d.remove("export_revision");selection["descriptor"]=d;return QJsonDocument(selection).toJson(QJsonDocument::Compact);}
inline Listing model(QList<Row> rows,const Admission &admitted={}){
    Listing out;out.rows=std::move(rows);require(quint64(out.rows.size())<=std::numeric_limits<quint32>::max(),"Linked model row bound");QByteArray arena;QDataStream data(&out.packet,QIODevice::WriteOnly);data.setByteOrder(QDataStream::LittleEndian);data<<quint32(out.rows.size());
    out.byName.reserve(out.rows.size());
    for(int i=0;i<out.rows.size();++i){
        if((i&255)==0&&!admitted())throw Error{"cancelled"};
        const auto &row=out.rows.at(i);
        // The shared native model treats slash/dot names as unsafe local
        // paths. Use the already unique, human presentation route component
        // for its label; keep the original provider display name on Row.
        const auto modelName=row.route.section('/',-1);require(!out.byName.contains(modelName),"Duplicate linked model alias");out.byName.insert(modelName,i);
        const auto label=modelName.toUtf8();require(!label.isEmpty()&&label.size()<=255&&quint64(arena.size())+quint64(label.size())<=std::numeric_limits<quint32>::max(),"Invalid linked model label");
        const bool directory=row.kind==Row::Kind::Peer||row.kind==Row::Kind::Setup||row.kind==Row::Kind::Export||row.kind==Row::Kind::DeviceFiles||row.kind==Row::Kind::Directory;
        data<<quint64(row.size.value_or(0))<<qint64(0)<<quint32(arena.size())<<quint32(label.size())<<quint32(directory)<<quint32(0);arena+=label;
    }out.packet+=arena;return out;
}
// Fixed-width authenticated context, retained only in memory. A peer ID
// is independently generated and can recur under another account/local device.
inline QString peerAuthority(const Catalog&catalog,const QString&peer){
    return catalog.account+catalog.localDevice+peer;
}
inline bool sameCatalogOwner(const Catalog&a,const Catalog&b){
    return a.account==b.account&&a.localDevice==b.localDevice;
}
struct CatalogRoutes {
    Catalog catalog;Listing peers;QHash<QString,Listing> exports;QHash<QString,Root> roots;
    static CatalogRoutes project(Catalog catalog){
        CatalogRoutes out;out.catalog=std::move(catalog);QHash<QString,int> counts;for(const auto &p:out.catalog.peers)++counts[p.name];
        QSet<QString> labels,aliases;QList<Row> peers;
        QHash<QString,QList<Root>> byPeer;for(const auto &r:out.catalog.roots)byPeer[r.identity.peer()].append(r);
        for(const auto &p:out.catalog.peers){const auto label=uniqueLabel(p.name,p.id.toUtf8(),labels,counts);auto pathAlias=alias(label);if(aliases.contains(pathAlias))pathAlias=fit(pathAlias," ("+shortHash(p.id.toUtf8())+")");require(!aliases.contains(pathAlias),"Ambiguous linked route alias");aliases.insert(pathAlias);
            const auto route=child("devices:/",pathAlias);peers.append({p.hasRoots?Row::Kind::Peer:Row::Kind::Setup,label,route,p.id});peers.last().readiness=p.readiness;peers.last().peerAuthority=TypedLinkedListing::peerAuthority(out.catalog,p.id);
            // Every catalog connection is an authenticated connected peer.
            // No reviewed root is not an offline peer and must not prevent
            // browsing/refreshing that device; the empty list grants no access.
            const auto roots=byPeer.value(p.id);QHash<QString,int> rootCounts;for(const auto&r:roots)++rootCounts[r.displayName];
            QSet<QString> rootLabels,rootAliases{QStringLiteral("Device files")};
            // A distinct explicit native mode8 request inside this one exact
            // peer. This is not a reviewed-export grant or a readiness claim:
            // mode8 independently checks current account/roster/host before list.
            QList<Row> exports{{Row::Kind::DeviceFiles,"Device files",child(route,"Device files"),p.id,std::nullopt,std::nullopt,out.catalog.account+"_"+p.id}};exports.last().peerAuthority=peers.last().peerAuthority;
            for(const auto&r:roots){const auto key=identityKey(r.identity);const auto name=uniqueLabel(r.displayName,key,rootLabels,rootCounts);auto part=alias(name);if(rootAliases.contains(part))part=fit(part," ("+shortHash(key)+")");require(!rootAliases.contains(part),"Ambiguous linked export route");rootAliases.insert(part);
                const auto exportRoute=child(route,part);out.roots.insert(exportRoute,r);exports.append({Row::Kind::Export,name,exportRoute,p.id,r.identity,std::nullopt,{},std::nullopt,r.uploadHint});}
            out.exports.insert(route,model(std::move(exports)));
        }out.peers=model(std::move(peers));return out;
    }
    const Row* connectedPeer(const QString&id)const{
        const auto row=std::find_if(peers.rows.cbegin(),peers.rows.cend(),[&](const Row&r){return r.peer==id;});
        return row==peers.rows.cend()?nullptr:&*row;
    }
    const Row* connectedPeerAuthority(const QString&authority)const{
        if(authority.size()!=192||!authority.startsWith(catalog.account+catalog.localDevice))return nullptr;
        const auto *row=connectedPeer(authority.right(64));return row&&row->peerAuthority==authority?row:nullptr;
    }
    const Row* peerAt(const QString&route)const{
        const auto row=std::find_if(peers.rows.cbegin(),peers.rows.cend(),[&](const Row&r){return r.route==route;});
        return row==peers.rows.cend()?nullptr:&*row;
    }
    std::optional<QString> currentAlias(const Identity &owner)const{
        std::optional<QString> result;for(auto i=roots.cbegin();i!=roots.cend();++i)if(i->identity.sameStableRoot(owner)&&i->identity.revision()>=owner.revision()){if(result)return {};result=i.key();}return result;
    }
};
struct PageAccumulator {
    DirectoryReceipt directory;QList<Entry> entries;QSet<QString> seen,seenCursors;QString nextCursor;quint64 last=0;
    bool consume(const Page &page){
        if(!page.failure.isEmpty()||!page.request||page.request<=last||page.directory.selection!=directory.selection||page.directory.session!=directory.session||page.directory.guard!=directory.guard||page.directory.handle!=directory.handle)return false;
        if(!page.nextCursor.isEmpty()&&seenCursors.contains(page.nextCursor))return false;
        QSet<QString> fresh;for(const auto&e:page.entries)if(seen.contains(e.handle)||fresh.contains(e.handle))return false;else fresh.insert(e.handle);
        seen.unite(fresh);if(!page.nextCursor.isEmpty())seenCursors.insert(page.nextCursor);entries.append(page.entries);nextCursor=page.nextCursor;last=page.request;return true;
    }
    Page snapshot()const{return {last,directory,entries,nextCursor,{}};}
};
inline Listing page(const QString &route,const Page &page,const Admission &admitted={}){
    require(LinkedRouteOwner::route(route)&&page.failure.isEmpty(),"Unavailable linked directory");
    if(!admitted())throw Error{"cancelled"};
    QHash<QString,int> counts;counts.reserve(page.entries.size());
    for(qsizetype i=0;i<page.entries.size();++i){
        if((i&255)==0&&!admitted())throw Error{"cancelled"};
        ++counts[page.entries.at(i).name];
    }
    QSet<QString> labels,aliases;QList<Row> rows;
    labels.reserve(page.entries.size());aliases.reserve(page.entries.size());rows.reserve(page.entries.size());
    for(const auto&e:page.entries){
        if((rows.size()&255)==0&&!admitted())throw Error{"cancelled"};
        const auto key=e.handle.toUtf8();const auto name=uniqueLabel(e.name,key,labels,counts);auto part=alias(name);if(aliases.contains(part))part=fit(part," ("+shortHash(key)+")");require(!aliases.contains(part),"Ambiguous linked item route");aliases.insert(part);
        rows.append({e.directory?Row::Kind::Directory:Row::Kind::File,name,child(route,part),page.directory.selection.peer(),page.directory.selection,page.directory,e.handle,e.size,false,e.name});}
    return model(std::move(rows),admitted);
}
}
