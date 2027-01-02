// SPDX-License-Identifier: MIT
// Centeral owns account checks, device discovery and opaque document handles.
#include "linked_devices.hpp"
#include "linked_route_owner.hpp"
#ifndef MYFM_DEVICE_TEST
#include "mysync_folder_api.hpp"
#endif
#include <fcntl.h>
#include <array>
#include <QtEndian>
#include <sys/stat.h>
#include <unistd.h>

namespace LinkedDevices {
// The single native core's exact local CopyName planner. Received once
// through the product entry ABI before any GUI or worker is started.
static CopyNamePlanner copyNamePlanner=nullptr;
void setCopyNamePlanner(CopyNamePlanner planner){copyNamePlanner=planner;}
static bool thumbnailVersion(const QString &value) {
    return LinkedRouteOwner::hex64(value);
}
static const QString directory = "vnd.android.document/directory";
static constexpr int block = 256 * 1024;
static constexpr qint64 digestMax = 256LL * 1024 * 1024;
struct UnknownMutation {QString reason;};

static void require(bool ok, const QString &why) {
    if (!ok) throw why;
}
static bool component(const QString &name) {
    if (name.isEmpty() || name=="." || name==".." || name.toUtf8().size()>255) return false;
    for (auto c : name) if (c=='/' || c=='\\' || c.category()==QChar::Other_Control) return false;
    return true;
}
bool valid(const QString &path) {
    if (routeTop(path)&&inside(path)) return true;
    if (!inside(path)) return false;
    for (const auto &part : path.mid(routeRoot(path).size()).split('/')) if (!component(part)) return false;
    return true;
}

#ifdef MYFM_DEVICE_TEST
static std::function<QByteArray(QJsonObject)> request;
static QJsonObject call(QJsonObject query,QByteArrayView raw={}){
    if(!raw.empty())query["hex"]=QString::fromLatin1(raw.toByteArray().toHex()); // fixture only
    const auto result=QJsonDocument::fromJson(request(query)).object();
    const auto e=result.value("error").toString().left(512);
    require(!result.isEmpty()&&!result.contains("error"),e.isEmpty()?QStringLiteral("Invalid device response."):e);
    return result;
}
#else
struct Attached {
    NativeFolder::Cancel cancel;
    std::shared_ptr<ListingRead> original;
    explicit Attached(std::shared_ptr<ListingRead> r):original(std::move(r)){
        if(original)require(original->attach(cancel.token,[](void*p){NativeFolder::api().cancel_request(static_cast<mysync_cancel*>(p));}),"Linked device request cancelled");
    }
    ~Attached(){if(original)original->detach(cancel.token);}
};
// Keep the original identity lease for the explicit operation, including
// every transfer block/path component. Local-only tasks never open it.
struct NativeScope {
    static thread_local NativeScope *current;
    NativeScope *previous=current;
    std::unique_ptr<NativeFolder::Client> client;
    NativeScope(){current=this;}
    ~NativeScope(){current=previous;}
    NativeScope(const NativeScope&)=delete;
};
thread_local NativeScope* NativeScope::current=nullptr;
static NativeFolder::Frame nativeRequest(const QJsonObject &q,QByteArrayView raw={},const std::shared_ptr<ListingRead>&read={}){
    using namespace NativeFolder;
    static const QHash<QString,uint32_t> kinds{
        {"roots",MYSYNC_FOLDER_ROOTS},{"list",MYSYNC_FOLDER_LIST},{"stat",MYSYNC_FOLDER_STAT},{"read",MYSYNC_FOLDER_READ},
        {"create",MYSYNC_FOLDER_CREATE},{"rename",MYSYNC_FOLDER_RENAME},{"truncate",MYSYNC_FOLDER_TRUNCATE},{"write",MYSYNC_FOLDER_WRITE},
        {"delete",MYSYNC_FOLDER_DELETE},{"trash",MYSYNC_FOLDER_TRASH},{"restore",MYSYNC_FOLDER_RESTORE},{"mount",MYSYNC_FOLDER_MOUNT},
        {"unmount",MYSYNC_FOLDER_UNMOUNT},{"thumbnail",MYSYNC_FOLDER_THUMBNAIL},{"digest",MYSYNC_FOLDER_DIGEST}};
    const auto id=q["id"].toString().toUtf8(),name=q["name"].toString().toUtf8(),mime=q["mime"].toString().toUtf8(),
        parent=q["parent"].toString().toUtf8(),version=q["version"].toString().toUtf8();
    mysync_folder_query query{kinds.value(q["op"].toString()),slice(id),slice(name),slice(mime),slice(parent),slice(version),
        quint64(q["offset"].toInteger()),quint64(q["length"].toInteger()),quint64(q["size"].toInteger())};
    require(query.kind!=0,"Unknown linked folder operation");
    // Identity and request have distinct one-use tokens, both bound to
    // the same original GUI admission. Never reopen on uncertainty.
    std::unique_ptr<Client> standalone;
    auto &client=NativeScope::current?NativeScope::current->client:standalone;
    if(!client){Attached c(read);client=std::make_unique<Client>(c.cancel.token);}
    Attached c(read);mysync_folder_frame *frame=nullptr;
    const auto status=api().folder_request(client->client,c.cancel.token,&query,slice(raw),&frame);
    Frame result(frame);
    if(status==MYSYNC_UNKNOWN&&query.kind!=MYSYNC_FOLDER_ROOTS&&query.kind!=MYSYNC_FOLDER_LIST&&query.kind!=MYSYNC_FOLDER_STAT&&query.kind!=MYSYNC_FOLDER_READ&&query.kind!=MYSYNC_FOLDER_THUMBNAIL&&query.kind!=MYSYNC_FOLDER_DIGEST)
        throw UnknownMutation{failure(status,result)};
    check(status,result);
    if(read)require(read->admitted(),"Linked device request cancelled");
    return result;
}
static QJsonObject call(QJsonObject query,QByteArrayView raw={}){
    const auto frame=nativeRequest(query,raw);const auto result=QJsonDocument::fromJson(frame.header()).object();
    require(!result.isEmpty()&&!result.contains("error"),QStringLiteral("Invalid device response."));
    return result;
}
#endif
static QJsonDocument listingRequest(QJsonObject query,const std::shared_ptr<ListingRead>&read){
    if(read)require(read->admitted(),"Linked device listing cancelled");
#ifdef MYFM_DEVICE_TEST
    const auto result=QJsonDocument::fromJson(request(std::move(query)));
#else
    require(query["op"]=="roots"||query["op"]=="list"||query["op"]=="stat","Invalid linked listing request");
    const auto frame=nativeRequest(query,{},read);const auto result=QJsonDocument::fromJson(frame.header());
#endif
    if(read)require(read->admitted(),"Linked device listing cancelled");
    return result;
}
struct Node {
    QString path, id, name;
    qint64 size;
    bool dir, writable, removable;
    bool trashable=false, trashed=false;
    qint64 trashedAt=0;
    QString thumbnailVersion,digestVersion;
    QString mime;
    QJsonObject partition;
    bool trash() const { return path.count('/')==2 && id.endsWith(".trash"); }
    bool remote() const {return inside(path);}
};
static Node parse(const QJsonObject &obj, const QString &parent) {
    auto name=obj["name"].toString(), id=obj["id"].toString();
    const bool dir=obj["mime"].toString()==directory, write=obj["writable"].toBool();
    require(component(name) && !id.isEmpty() && !obj["mime"].toString().isEmpty(),"Invalid device entry.");
    if (obj.contains("digestVersion"))
        require(!dir && !obj["trashed"].toBool() &&
            thumbnailVersion(obj["digestVersion"].toString()) &&
            obj["size"].toInteger(-1)>=0 && obj["size"].toInteger(-1)<=digestMax,
            "Invalid device digest capability.");
    return {child(parent,name),id,name,dir?0:obj["size"].toInteger(-1),dir,write,
            write&&obj["delete"].toBool(true),obj["trash"].toBool(true),obj["trashed"].toBool(),
            obj["trashedAt"].toInteger()/1000,
            !dir&&!obj["trashed"].toBool()&&thumbnailVersion(obj["thumbnailVersion"].toString())
                ?obj["thumbnailVersion"].toString():QString(),
            obj["digestVersion"].toString(),obj["mime"].toString(),obj["partition"].toObject()};
}
static Node local(const QString &path) {
    struct stat s{};
    const QFileInfo info(path);
    require(path.startsWith('/') && path==info.canonicalFilePath() &&
            !lstat(QFile::encodeName(path).constData(),&s) && (S_ISREG(s.st_mode)||S_ISDIR(s.st_mode)),
            "Select a regular file or folder without links: "+path);
    return {path,QString("local:%1:%2").arg(s.st_dev).arg(s.st_ino),info.fileName(),
            S_ISDIR(s.st_mode)?0:s.st_size,bool(S_ISDIR(s.st_mode)),true,path!="/"};
}
static QList<Node> children(const Node &parent,const std::shared_ptr<ListingRead>&read={}) {
    require(parent.dir,"Not a directory: "+parent.path);
    QList<Node> result;
    if (!parent.remote()) {
        require(local(parent.path).id==parent.id && QFileInfo(parent.path).isReadable(),"Folder unavailable.");
        for (const auto &entry : QDir(parent.path).entryInfoList(QDir::NoDotAndDotDot|QDir::AllEntries|QDir::Hidden|QDir::System))
            result << local(entry.filePath());
        return result;
    }
    const auto query=routeTop(parent.path) ? QJsonObject{{"op","roots"}} : QJsonObject{{"op","list"},{"id",parent.id}};
    const auto doc=listingRequest(query,read);
    require(doc.isArray(),"Invalid device listing.");
    const auto rows=doc.array();
    const bool trash=parent.trash();
    QSet<QString> names,duplicates;
    // Bound speculative capacity until the response rows are validated.
    const auto initial=qMin(rows.size(),qsizetype(16384));
    names.reserve(initial);
    result.reserve(initial);
    for (const auto row:rows) {
        if(read&&!read->admitted())throw QStringLiteral("Linked device listing cancelled");
        auto item=parse(row.toObject(),parent.path);
        require(item.trashed==trash,"Unexpected Trash entry.");
        const auto before=names.size();
        names.insert(item.name);
        if(names.size()==before)duplicates.insert(item.name);
        result.append(std::move(item));
    }
    // parse() already validated each component. Only colliding display
    // names require a second pass to validate the disambiguated labels.
    if(duplicates.isEmpty())return result;
    require(parent.path.count('/')<=1 || trash,"Ambiguous device filename.");
    names.clear();
    for (auto &item : result) {
        if(read&&!read->admitted())throw QStringLiteral("Linked device listing cancelled");
        if (duplicates.contains(item.name)) {
            item.name+=" ("+QString::fromLatin1(QCryptographicHash::hash(item.id.toUtf8(),QCryptographicHash::Sha256).toHex().left(8))+")";
            item.path=child(parent.path,item.name);
        }
        require(component(item.name) && !names.contains(item.name),"Duplicate device name.");
        names.insert(item.name);
    }
    return result;
}
static Node lookup(const QString &path, Listing *page=nullptr, const QString &peer={},const std::shared_ptr<ListingRead>&read={}) {
    if (!inside(path)) return local(path);
    require(valid(path),"Invalid device path.");
    Node result{routeRoot(path),{}, {},0,true,false,false};
    for (const auto &name:path.mid(routeRoot(path).size()).split('/',Qt::SkipEmptyParts)) {
        const auto items=children(result,read);
        const auto at=std::find_if(items.begin(),items.end(),[&](const Node &x){return x.name==name;});
        require(at!=items.end(),"Device path not found: "+path);
        if (routeTop(result.path) && !peer.isEmpty())
            require(at->id==peer,"Linked device changed. Refresh Devices and try again.");
        result=*at;
        if (page && result.dir) page->folders.insert(result.path,Folder{result.id,result.writable});
    }
    return result;
}

Listing list(const QString &path, const Folder &hint,const std::shared_ptr<ListingRead>&read,bool exactOwner) {
#ifndef MYFM_DEVICE_TEST
    NativeScope original;
#endif
    Listing out;
    try {
        // Only navigation may use a hint. Centeral rechecks the account and device
        // for each list. Mutations and transfers always resolve the path afresh.
        const bool cached=!routeTop(path) && valid(path) && !hint.id.isEmpty();
        require(!exactOwner||routeTop(path)||cached,"Original device folder selection is no longer available");
        auto folder=cached ? Node{path,hint.id,path.section('/',-1),0,true,hint.writable,false}
                           : lookup(path,&out,{},read);
        if(exactOwner&&cached){
            const auto statQuery=QJsonObject{{"op","stat"},{"id",hint.id}};
            // The selected opaque handle, not a displayed path, is authority.
            const auto statFrame=listingRequest(statQuery,read);
            auto current=parse(statFrame.object(),up(path));
            require(current.id==hint.id&&current.dir,"Original device folder changed");
            current.path=path;folder=std::move(current);
        }
        QList<Node> rows;
        try { rows=children(folder,read); }
        catch (const QString &) {
            if (exactOwner||!cached||(read&&!read->admitted())) throw;
            folder=lookup(path,&out,hint.id.section('.',0,0),read);
            if (folder.id==hint.id) throw;
            rows=children(folder,read);
        }
        out.folder=folder.id;
        out.trash=folder.trash();
        out.writable=folder.writable;
        if (!routeTop(path)) out.folders.insert(path,Folder{folder.id,folder.writable});
        out.names.reserve(rows.size());
        out.ids.reserve(rows.size());
        out.packet.reserve(4+32*rows.size());
        QByteArray names;
        // The same little-endian directory packet consumed by myfm_snapshot_parse.
        QDataStream data(&out.packet,QIODevice::WriteOnly);
        data.setByteOrder(QDataStream::LittleEndian);
        data<<quint32(rows.size());
        for (const auto &entry:rows) {
            if(read&&!read->admitted())throw QStringLiteral("Linked device listing cancelled");
            const auto raw=entry.name.toUtf8();
            out.names<<entry.name;
            out.ids.insert(entry.path,entry.id);
            if(!entry.thumbnailVersion.isEmpty())out.thumbnailVersions.insert(entry.path,entry.thumbnailVersion);
            if (entry.removable) {
                out.removable.insert(entry.path);
                if (entry.trashable && !entry.trashed) out.trashable.insert(entry.path);
            }
            if(entry.partition.contains("mounted")&&!entry.partition["mounted"].toBool())out.mountable.insert(entry.path);
            if(entry.partition["canUnmount"].toBool())out.unmountable.insert(entry.path);
            if (entry.dir && !entry.trashed && (!entry.partition.contains("mounted")||entry.partition["mounted"].toBool())) out.folders.insert(entry.path,Folder{entry.id,entry.writable});
            // The existing variable icon arena carries a remote MIME hint.
            // No fixed per-row cost, no arbitrary path or command. Generic,
            // oversized, or malformed MIME strings do not aid classification.
            QByteArray hint;
            if(!entry.dir&&entry.mime!="application/octet-stream"&&entry.mime.size()<=255&&
               entry.mime.count('/')==1&&!entry.mime.startsWith('/')&&!entry.mime.endsWith('/')&&
               std::all_of(entry.mime.cbegin(),entry.mime.cend(),[](QChar c){return c.unicode()>32&&c.unicode()<127;}))
                hint=entry.mime.toLatin1();
            data<<quint64(qMax<qint64>(entry.size,0))<<entry.trashedAt<<quint32(names.size())<<quint32(raw.size())
                <<quint32(quint32(entry.dir)|(quint32(hint.size())<<8))<<quint32(0);
            names+=raw;names+=hint;
        }
        out.packet+=names;
    } catch (const QString &e) {out.error=e;}
    if(read&&!read->admitted())return Listing{.error=QStringLiteral("Linked device listing cancelled")};
    return out;
}

ThumbnailData thumbnail(const QString &id,const QString &version,const std::shared_ptr<ListingRead>&read) {
    static const QRegularExpression documentId(QRegularExpression::anchoredPattern(
        QStringLiteral("[a-f0-9]{64}_[a-f0-9]{64}\\.[a-zA-Z0-9_-]{1,128}")));
    if((read&&!read->admitted()) || !thumbnailVersion(version) || !documentId.match(id).hasMatch())return {};
    const QJsonObject q{{"op","thumbnail"},{"id",id},{"edge",128},{"version",version}};
    ThumbnailData receipt;auto &data=receipt.bytes;
#ifdef MYFM_DEVICE_TEST
    try{data=request(q);}catch(...){return {};}
#else
    try{auto f=nativeRequest(q,{},read);data=f.raw();receipt.original=std::move(f.owner);}catch(...){return {};}
#endif
    if((read&&!read->admitted())||data.size()<33||data.size()>96*1024||
       !data.startsWith(QByteArray::fromHex("89504e470d0a1a0a0000000d49484452")))return {};
    auto u32=[&](int off){return qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(data.constData()+off));};
    if(!u32(16)||!u32(20)||u32(16)>128||u32(20)>128)return {};
    return receipt;
}
static Node fresh(const Node &node,const std::shared_ptr<ListingRead>&read={}) {
    auto now=node.remote() ? parse(read?listingRequest({{"op","stat"},{"id",node.id}},read).object():call({{"op","stat"},{"id",node.id}}),up(node.path)) : local(node.path);
    require(now.id==node.id && now.dir==node.dir && now.name==node.name,"Item replaced: "+node.path);
    return now;
}
static Node create(const Node &parent,const QString &name,bool dir) {
    require(component(name) && parent.dir && parent.writable,"Invalid name or read-only folder.");
    if (parent.remote()) {
        auto made=parse(call({{"op","create"},{"id",parent.id},{"name",name},
                              {"mime",dir?directory:QStringLiteral("application/octet-stream")}}),parent.path);
        require(made.dir==dir && made.name==name && made.size<=0,"Unexpected device create result.");
        return made;
    }
    fresh(parent);
    const auto target=QDir(parent.path).filePath(name);
    auto bytes=QFile::encodeName(target);
    if (dir) require(!::mkdir(bytes.constData(),0700),"Cannot create folder: "+target);
    else {
        auto fd=::open(bytes.constData(),O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC,0600);
        require(fd>=0,"Cannot create file: "+target);
        ::close(fd);
    }
    return local(target);
}
static void erase(const Node &node) {
    require(node.removable && fresh(node).removable,"Deletion denied: "+node.path);
    if (node.remote()) {
        if (node.dir) require(children(node).isEmpty(),"Folder is not empty.");
        require(call({{"op","delete"},{"id",node.id}})["ok"].toBool(),"Could not remove device item.");
    } else require(node.dir?QDir().rmdir(node.path):QFile::remove(node.path),"Cannot remove "+node.path);
}

static QByteArray stream(const Node &source,const Node *target=nullptr,qint64 *streamed=nullptr,const std::shared_ptr<ListingRead>&read={}) {
    QFile input(source.path),output;
    if (!source.remote()) {
        require(fresh(source).size==source.size && input.open(QIODevice::ReadOnly),"Cannot read "+source.path);
    }
    if (target && !target->remote()) {
        output.setFileName(target->path);
        require(fresh(*target).size==0 && output.open(QIODevice::ReadWrite),"Cannot write "+target->path);
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 offset=0;
    while (source.size<0 || offset<source.size) {
        require(!read||read->admitted(),"Linked file open cancelled");
        const auto count=source.size<0?qint64(block):qMin<qint64>(block,source.size-offset);
#ifdef MYFM_DEVICE_TEST
        const auto bytes=source.remote() ? request({{"op","read"},{"id",source.id},{"offset",offset},{"length",count}}):input.read(count);
#else
        const auto frame=source.remote()?nativeRequest({{"op","read"},{"id",source.id},{"offset",offset},{"length",count}},{},read):NativeFolder::Frame{};
        // Raw slice remains borrowed from the original receipt through
        // hash/write; no intermediate hex or block copy.
        const auto bytes=source.remote()?frame.raw():input.read(count);
#endif
        if (bytes.isEmpty() && source.size<0) break;
        require(!bytes.isEmpty() && bytes.size()<=count,"Incomplete read: "+source.path);
        if (target) {
            if (target->remote()) {
                const auto reply=call({{"op","write"},{"id",target->id},{"offset",offset}},bytes);
                require(reply["written"].toInteger()==bytes.size(),"Incomplete device write.");
            } else require(output.write(bytes)==bytes.size(),"Incomplete local write.");
        }
        hash.addData(bytes);
        offset+=bytes.size();
    }
    if (output.isOpen()) require(output.flush() && !::fsync(output.handle()),"Failed to save file.");
    require(!read||read->admitted(),"Linked file open cancelled");
    require(fresh(source,read).size==source.size,"Source size changed.");
    if (streamed) *streamed=offset;
    return hash.result();
}

static QByteArray copyDestinationHash(const Node &node, qint64 expectedSize) {
    if (!node.remote() || node.digestVersion.isEmpty()) return stream(node);
    require(node.size==expectedSize,"Destination size changed.");
    // The helper validates the authenticated request route and local object
    // identity. Failure of an advertised digest is a verification error;
    // only old/unsupported peers use the legacy full-byte readback.
    const auto reply=call({{"op","digest"},{"id",node.id},{"size",node.size},{"version",node.digestVersion}});
    const auto hash=reply["sha256"].toString();
    require(reply.size()==4 && reply["id"].toString()==node.id &&
        reply["size"].toInteger(-1)==node.size && reply["version"].toString()==node.digestVersion &&
        thumbnailVersion(hash),"Device verification receipt changed.");
    const auto now=fresh(node);
    require(now.size==node.size && now.digestVersion==node.digestVersion,
            "Destination changed after verification.");
    return QByteArray::fromHex(hash.toLatin1());
}

static void copyOne(const Node &source,const Node &target,bool move) {
    require(!source.trashed && !source.trash(),"Restore this item before copying it.");
    require(component(source.name) && !routeTop(source.path) && (!source.remote()||source.path.count('/')>1),
            "Choose files or folders on a device.");
    QString destinationName=source.name;
    if (target.remote()) {
        QSet<QString> occupied;for(const auto &entry:children(target))occupied.insert(entry.name);
        if(occupied.contains(source.name)){
            const bool same=source.remote()&&up(source.path)==target.path&&lookup(target.path).id==target.id;
            require(same,"Name already exists: "+source.name);
            require(!move,"Item is already in the destination folder.");
            require(copyNamePlanner,"Native copy naming planner unavailable.");
            const auto encoded=source.name.toUtf8();std::array<uint8_t,255> candidate{};
            for(uint32_t ordinal=0;;++ordinal){
                const auto length=copyNamePlanner(reinterpret_cast<const uint8_t*>(encoded.constData()),std::size_t(encoded.size()),source.dir?1:0,ordinal,candidate.data(),candidate.size());
                require(length>0&&length<=candidate.size(),"No available duplicate name within filename limit.");
                const auto next=QString::fromUtf8(reinterpret_cast<const char*>(candidate.data()),qsizetype(length));
                require(component(next),"Native duplicate name invalid.");
                if(!occupied.contains(next)){destinationName=next;break;}
            }
            // Only known existing names are skipped. The actual provider
            // creates without replacement; a late Unknown is never retried.
        }
    }
    struct Task {Node from; qsizetype parent;};
    QList<Task> queue{{source,-1}};
    QSet<QString> seen;
    for (qsizetype i=0;i<queue.size();++i) {
        const auto entry=queue.at(i).from;
        require(entry.id!=target.id && !seen.contains(entry.id),"Repeated item or nested destination.");
        require(!move || entry.removable,"Move needs delete access: "+entry.path);
        seen.insert(entry.id);
        if (entry.dir) for (const auto &item:children(entry)) queue.append({item,i});
    }
    QList<Node> made;
    QList<QByteArray> hashes;
    QList<qint64> sizes;
    try {
        for (const auto &task:queue) {
            const auto &entry=task.from;
            auto dest=create(task.parent<0?target:made.at(task.parent),task.parent<0?destinationName:entry.name,entry.dir);
            made.append(dest);
            qint64 streamed=0;
            hashes.append(entry.dir?QByteArray{}:stream(entry,&dest,&streamed));
            sizes.append(streamed);
        }
        for (qsizetype i=0;i<made.size();++i) {
            made[i]=fresh(made.at(i));
            // Moves retain the existing full-byte verification and source
            // deletion flow. This optimization is copy-only.
            require(made[i].dir || (move?stream(made[i]):copyDestinationHash(made[i],sizes[i]))==hashes[i],
                    "Copy verification failed.");
        }
    } catch (const UnknownMutation&uncertain) {
        // The destination may already have changed; preserve it for inspection.
        throw UnknownMutation{uncertain.reason+QStringLiteral(" Partial destination retained.")};
    } catch (const QString &error) {
        bool partial=false;
        while (!made.isEmpty()) {
            try {erase(made.takeLast());} catch (const QString &) {partial=true;}
        }
        if (partial) throw error+QStringLiteral(" Check the destination for partial files.");
        throw;
    }
    if (!move) return;
    // A failed removal must never roll back an already verified destination.
    try {
        for (qsizetype i=queue.size();i-->0;) {
            const auto &item=queue.at(i).from;
            require(item.dir || stream(item)==hashes[i],"Source changed.");
            require(fresh(made[i]).size==made[i].size,"Destination changed.");
            erase(item);
        }
    } catch (const UnknownMutation&uncertain) {throw UnknownMutation{QStringLiteral("Copy verified, original move outcome unknown. ")+uncertain.reason};}
    catch (const QString &error) {throw QStringLiteral("Copy verified, move incomplete. ")+error;}
}

QString transfer(const QStringList &sources,const QString &destination,bool move,
                 const QHash<QString,QString> &expected) {
#ifndef MYFM_DEVICE_TEST
    NativeScope original;
#endif
    try {
        const auto resolve=[&](const QString &path){
            auto item=lookup(path);
            require(!expected.contains(path)||expected.value(path)==item.id,"Device selection changed. Refresh and retry.");
            return item;
        };
        auto target=resolve(destination);
        require(target.dir && target.writable,"Choose a writable destination folder.");
        for (const auto &path:sources) copyOne(resolve(path),target,move);
        return {};
    } catch (const UnknownMutation&e) {return e.reason;} catch (const QString &e) {return e;}
}

// One expressly selected regular broad-grant file, in an empty private
// temporary directory owned by the caller. Obsolete reads never launch.
QString previewFile(const QString &source,const QString &expectedId,const QString &destination,const std::shared_ptr<ListingRead>&read) {
#ifndef MYFM_DEVICE_TEST
    NativeScope original;
#endif
    try {
        require(read&&read->admitted()&&sharedInside(source)&&!expectedId.isEmpty(),"Original linked file unavailable.");
        const auto item=lookup(source,nullptr,{},read);
        require(item.id==expectedId&&!item.dir&&!item.trashed&&!item.trash()&&component(item.name),
                "Original linked file changed or unavailable.");
        const auto target=local(destination);
        require(target.dir&&children(target).isEmpty(),"Private preview directory unavailable.");
        require(read->admitted(),"Linked file open cancelled");
        const auto file=create(target,item.name,false);
        qint64 bytes=0;
        const auto hash=stream(item,&file,&bytes,read);
        const auto verified=fresh(file);
        require((item.size<0||bytes==item.size)&&verified.size==bytes&&stream(verified,nullptr,nullptr,read)==hash,
                "Linked file preview verification failed.");
        require(read->admitted(),"Linked file open cancelled");
        return {};
    } catch(const UnknownMutation&e){return e.reason;}catch(const QString&e){return e;}
}
QString changeItems(const QStringList &paths,const QString &operation,const QHash<QString,QString> &expected) {
#ifndef MYFM_DEVICE_TEST
    NativeScope original;
#endif
    try {
        require(operation=="trash" || operation=="restore" || operation=="delete","Invalid device operation.");
        QHash<QString,QHash<QString,Node>> listings;
        QList<Node> selection;
        QSet<QString> seen;
        for (const auto &path:paths) {
            require(valid(path) && path.count('/')>2,"Choose an item inside a shared folder or Trash.");
            const auto folder=up(path);
            if (!listings.contains(folder)) {
                const auto parent=lookup(folder);
                require(parent.trash() || parent.writable,"Read-only folder.");
                auto &items=listings[folder];
                for (const auto &item:children(parent)) items.insert(item.path,item);
            }
            const auto &items=listings.constFind(folder).value();
            const auto at=items.constFind(path);
            require(at!=items.cend() && at->removable && !seen.contains(at->id) &&
                    (expected.isEmpty() || expected.value(path)==at->id),"Device selection changed or unavailable.");
            if (operation=="restore") require(at->trashed,"Choose an item in Trash.");
            if (operation=="trash") require(!at->trashed && at->trashable,"Trash is not available for this item.");
            seen.insert(at->id);
            selection.append(*at);
        }
        for (const auto &item:selection) {
            if (operation=="delete" && !item.trashed) erase(item);
            else require(call({{"op",operation},{"id",item.id}})["ok"].toBool(),"Device operation failed: "+item.path);
        }
        return {};
    } catch (const UnknownMutation&e) {return e.reason;} catch (const QString &e) {return e;}
}

QString change(const QString &folder,const QString &id,const QString &operation,const QString &name) {
#ifndef MYFM_DEVICE_TEST
    NativeScope original;
#endif
    try {
        const auto parent=lookup(folder);
        require(parent.remote() && parent.writable,"Read-only folder.");
        const auto rows=children(parent);
        require(component(name),"Invalid name.");
        for (const auto &item:rows) require(item.name!=name,"Name already exists.");
        if (operation=="mkdir" && id==parent.id) {create(parent,name,true);return {};}
        for (const auto &entry:rows) if (entry.id==id) {
            if (operation=="rename") {
                auto reply=call({{"op","rename"},{"id",id},{"name",name}});
                require(reply["name"].toString()==name,"Device changed the requested name.");
                return {};
            }
        }
        return "Device selection changed. Refresh and retry.";
    } catch (const UnknownMutation&e) {return e.reason;} catch (const QString &e) {return e;}
}
QString changePartition(const QString &path,const QString &id,const QString &operation){
#ifndef MYFM_DEVICE_TEST
    NativeScope original;
#endif
    try{
        require(operation=="mount"||operation=="unmount","Invalid device partition operation");
        const auto node=lookup(path);
        require(node.remote()&&node.id==id&&(operation=="mount"?node.partition.contains("mounted")&&!node.partition["mounted"].toBool():node.partition["canUnmount"].toBool()),"Original device partition changed or operation unavailable");
        require(call({{"op",operation},{"id",id}})["ok"].toBool(),"Device partition operation failed");
        return {};
    }catch(const UnknownMutation&e){return e.reason;}catch(const QString&e){return e;}
}

}
