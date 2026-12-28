// SPDX-License-Identifier: MIT
// Centeral owns account checks, device discovery and opaque document handles.
#include "linked_devices.hpp"
#include <fcntl.h>
#include <QtEndian>
#include <sys/stat.h>
#include <unistd.h>

namespace LinkedDevices {
static bool thumbnailVersion(const QString &value) {
    return QRegularExpression("^[0-9a-f]{64}$").match(value).hasMatch();
}
static const QString directory = "vnd.android.document/directory";
static constexpr int block = 256 * 1024;
static constexpr qint64 digestMax = 256LL * 1024 * 1024;

static void require(bool ok, const QString &why) {
    if (!ok) throw why;
}
static bool component(const QString &name) {
    if (name.isEmpty() || name=="." || name==".." || name.toUtf8().size()>255) return false;
    for (auto c : name) if (c=='/' || c=='\\' || c.category()==QChar::Other_Control) return false;
    return true;
}
bool valid(const QString &path) {
    if (path==root) return true;
    if (!inside(path)) return false;
    for (const auto &part : path.mid(root.size()).split('/')) if (!component(part)) return false;
    return true;
}

#ifdef MYFM_DEVICE_TEST
static std::function<QByteArray(QJsonObject)> request;
#else
static QByteArray request(QJsonObject query) {
    QProcess helper;
    helper.start("/usr/bin/centeral-folders",QStringList{});
    require(helper.waitForStarted(3000),"Install Centeral with its folder helper to browse devices.");
    const auto bytes=QJsonDocument(query).toJson(QJsonDocument::Compact);
    require(helper.write(bytes)==bytes.size(),"Could not send device request.");
    helper.closeWriteChannel();
    if (!helper.waitForFinished(20000)) {
        helper.kill(); helper.waitForFinished();
        throw QStringLiteral("Device timed out. Check the destination before retrying.");
    }
    require(helper.exitStatus()==QProcess::NormalExit && !helper.exitCode(),
            "Device unavailable or access denied. Check Centeral on both devices.");
    return helper.readAllStandardOutput();
}
#endif

// Only reviewed read-only roots/list use the cancellable process. Mutations,
// transfer reads and writes keep their existing acknowledged request boundary.
static QByteArray listingRequest(QJsonObject query,const std::shared_ptr<ListingRead>&read){
    if(!read)return request(std::move(query));
    const auto admitted=[&]{require(read->admitted(),"Linked device listing cancelled");};admitted();
#ifdef MYFM_DEVICE_TEST
    auto result=request(std::move(query));admitted();return result;
#else
    require(query["op"]=="roots"||query["op"]=="list","Invalid linked listing request");
    const auto bytes=QJsonDocument(query).toJson(QJsonDocument::Compact);
    QProcess helper;QEventLoop loop;QTimer timeout;timeout.setSingleShot(true);
    bool timedOut=false,written=false;
    QObject::connect(&helper,&QProcess::started,&loop,[&]{
        if(timedOut||!read->admitted()){helper.kill();return;}
        timeout.start(20000);written=helper.write(bytes)==bytes.size();
        if(written)helper.closeWriteChannel();else helper.kill();
    },Qt::QueuedConnection);
    QObject::connect(&helper,qOverload<int,QProcess::ExitStatus>(&QProcess::finished),&loop,&QEventLoop::quit);
    QObject::connect(&helper,&QProcess::errorOccurred,&loop,[&](QProcess::ProcessError error){if(error==QProcess::FailedToStart)loop.quit();});
    QObject::connect(&timeout,&QTimer::timeout,&loop,[&]{timedOut=true;helper.kill();if(helper.state()==QProcess::NotRunning)loop.quit();});
    // Keep the exact QObject alive until retirement can no longer enqueue a
    // kill. A queued cancellation targets this object's worker event loop.
    struct Detach {ListingRead &read;QProcess *helper;~Detach(){read.detach(helper);}} detach{*read,&helper};
    timeout.start(3000);require(read->start(&helper,QStringLiteral("/usr/bin/centeral-folders"),{}),"Linked device listing cancelled");
    if(helper.state()!=QProcess::NotRunning)loop.exec();
    timeout.stop();admitted();
    require(!timedOut,"Device timed out. Check Centeral on both devices.");
    require(written&&helper.exitStatus()==QProcess::NormalExit&&!helper.exitCode(),"Device unavailable or access denied. Check Centeral on both devices.");
    return helper.readAllStandardOutput();
#endif
}

static QJsonObject call(QJsonObject query) {
    const auto result=QJsonDocument::fromJson(request(query)).object();
    const auto error=result.value("error").toString().left(512);
    require(!result.isEmpty() && !result.contains("error"),error.isEmpty()?QStringLiteral("Invalid device response."):error);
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
            obj["digestVersion"].toString(),obj["mime"].toString()};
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
    const auto query=parent.path==root ? QJsonObject{{"op","roots"}} : QJsonObject{{"op","list"},{"id",parent.id}};
    const auto doc=QJsonDocument::fromJson(listingRequest(query,read));
    require(doc.isArray(),"Invalid device listing.");
    QHash<QString,int> counts;
    for (auto row:doc.array()) {
        if(read&&!read->admitted())throw QStringLiteral("Linked device listing cancelled");
        auto item=parse(row.toObject(),parent.path);
        require(item.trashed==parent.trash(),"Unexpected Trash entry.");
        ++counts[item.name];
        result << item;
    }
    QSet<QString> names;
    for (auto &item : result) {
        if(read&&!read->admitted())throw QStringLiteral("Linked device listing cancelled");
        if (counts.value(item.name)>1) {
            require(parent.path.count('/')<=1 || parent.trash(),"Ambiguous device filename.");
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
    Node result{root,{}, {},0,true,false,false};
    for (const auto &name:path.mid(root.size()).split('/',Qt::SkipEmptyParts)) {
        const auto items=children(result,read);
        const auto at=std::find_if(items.begin(),items.end(),[&](const Node &x){return x.name==name;});
        require(at!=items.end(),"Device path not found: "+path);
        if (result.path==root && !peer.isEmpty())
            require(at->id==peer,"Linked device changed. Refresh Devices and try again.");
        result=*at;
        if (page && result.dir) page->folders.insert(result.path,Folder{result.id,result.writable});
    }
    return result;
}

Listing list(const QString &path, const Folder &hint,const std::shared_ptr<ListingRead>&read) {
    Listing out;
    try {
        // Only navigation may use a hint. Centeral rechecks the account and device
        // for each list. Mutations and transfers always resolve the path afresh.
        const bool cached=path!=root && valid(path) && !hint.id.isEmpty();
        auto folder=cached ? Node{path,hint.id,path.section('/',-1),0,true,hint.writable,false}
                           : lookup(path,&out,{},read);
        QList<Node> rows;
        try { rows=children(folder,read); }
        catch (const QString &) {
            if (!cached||(read&&!read->admitted())) throw;
            folder=lookup(path,&out,hint.id.section('.',0,0),read);
            if (folder.id==hint.id) throw;
            rows=children(folder,read);
        }
        out.folder=folder.id;
        out.trash=folder.trash();
        out.writable=folder.writable;
        if (path!=root) out.folders.insert(path,Folder{folder.id,folder.writable});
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
            if (entry.dir && !entry.trashed) out.folders.insert(entry.path,Folder{entry.id,entry.writable});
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

QByteArray thumbnail(const QString &id,const QString &version,const std::function<bool()> &admitted) {
    if(!admitted() || !thumbnailVersion(version) ||
        !QRegularExpression("^[a-f0-9]{64}_[a-f0-9]{64}\\.[a-zA-Z0-9_-]{1,128}$").match(id).hasMatch())return {};
    const QJsonObject q{{"op","thumbnail"},{"id",id},{"edge",128},{"version",version}};
    QByteArray data;
#ifdef MYFM_DEVICE_TEST
    try{data=request(q);}catch(...){return {};}
#else
    QProcess helper; helper.setStandardErrorFile(QProcess::nullDevice());
    helper.start("/usr/bin/centeral-folders",QStringList{});
    if(!helper.waitForStarted(1000))return {};
    auto bytes=QJsonDocument(q).toJson(QJsonDocument::Compact);
    if(helper.write(bytes)!=bytes.size()){helper.kill();helper.waitForFinished();return {};}
    helper.closeWriteChannel();
    QElapsedTimer timer;timer.start();
    while(helper.state()!=QProcess::NotRunning && admitted() && timer.elapsed()<16000){
        helper.waitForReadyRead(80);data+=helper.readAllStandardOutput();
        if(data.size()>96*1024)break;
    }
    if(helper.state()!=QProcess::NotRunning){helper.kill();helper.waitForFinished(1000);return {};}
    if(helper.exitStatus()!=QProcess::NormalExit||helper.exitCode())return {};
    data+=helper.readAllStandardOutput();
#endif
    if(!admitted()||data.size()<33||data.size()>96*1024||
       !data.startsWith(QByteArray::fromHex("89504e470d0a1a0a0000000d49484452")))return {};
    auto u32=[&](int off){return qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(data.constData()+off));};
    if(!u32(16)||!u32(20)||u32(16)>128||u32(20)>128)return {};
    return data;
}
static Node fresh(const Node &node) {
    auto now=node.remote() ? parse(call({{"op","stat"},{"id",node.id}}),up(node.path)) : local(node.path);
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

static QByteArray stream(const Node &source,const Node *target=nullptr,qint64 *streamed=nullptr) {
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
        const auto count=source.size<0?qint64(block):qMin<qint64>(block,source.size-offset);
        const auto bytes=source.remote() ? request({{"op","read"},{"id",source.id},{"offset",offset},{"length",count}})
                                         : input.read(count);
        if (bytes.isEmpty() && source.size<0) break;
        require(!bytes.isEmpty() && bytes.size()<=count,"Incomplete read: "+source.path);
        if (target) {
            if (target->remote()) {
                const auto reply=call({{"op","write"},{"id",target->id},{"offset",offset},
                                       {"hex",QString::fromLatin1(bytes.toHex())}});
                require(reply["written"].toInteger()==bytes.size(),"Incomplete device write.");
            } else require(output.write(bytes)==bytes.size(),"Incomplete local write.");
        }
        hash.addData(bytes);
        offset+=bytes.size();
    }
    if (output.isOpen()) require(output.flush() && !::fsync(output.handle()),"Failed to save file.");
    require(fresh(source).size==source.size,"Source size changed.");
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
    require(component(source.name) && source.path!=root && (!source.remote()||source.path.count('/')>1),
            "Choose files or folders on a device.");
    if (target.remote()) {
        for (const auto &entry:children(target)) require(entry.name!=source.name,"Name already exists: "+source.name);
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
            auto dest=create(task.parent<0?target:made.at(task.parent),entry.name,entry.dir);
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
    } catch (const QString &error) {throw QStringLiteral("Copy verified, move incomplete. ")+error;}
}

QString transfer(const QStringList &sources,const QString &destination,bool move,
                 const QHash<QString,QString> &expected) {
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
    } catch (const QString &e) {return e;}
}

QString changeItems(const QStringList &paths,const QString &operation,const QHash<QString,QString> &expected) {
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
    } catch (const QString &e) {return e;}
}

QString change(const QString &folder,const QString &id,const QString &operation,const QString &name) {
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
    } catch (const QString &e) {return e;}
}
}
