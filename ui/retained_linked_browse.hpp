#pragma once
#include "linked_route_owner.hpp"
#include "linked_devices.hpp"
#ifndef MYFM_LINKED_WIRE_FIXTURE
#include "mysync_folder_api.hpp"
#endif
#include <QtEndian>
#include <functional>
#include <concepts>
#include <type_traits>
#include <algorithm>
#include <limits>
#include <cerrno>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <unistd.h>

namespace RetainedLinkedBrowse {
using LinkedRouteOwner::Identity;
struct Admission {
    std::function<bool()> predicate;
    QList<std::shared_ptr<LinkedDevices::ListingRead>> owners;
    Admission()=default;
    template<class F> requires (!std::same_as<std::remove_cvref_t<F>,Admission>)
    Admission(F &&f):predicate(std::forward<F>(f)){}
    explicit operator bool()const{return bool(predicate)||!owners.isEmpty();}
    bool operator()()const{
        if(predicate&&!predicate())return false;
        return std::all_of(owners.begin(),owners.end(),[](const auto&o){return o->admitted();});
    }
};
inline bool id(const QString&s){return LinkedRouteOwner::exportId(s);}
inline bool visibleLabel(const QString&s){return LinkedRouteOwner::opaque(s,512);}
struct Error{QString message;};
inline void require(bool good,const QString &why){if(!good)throw Error{why};}
struct Frame {QJsonObject header;QByteArray raw;
#ifndef MYFM_LINKED_WIRE_FIXTURE
 NativeFolder::Frame original;
#endif
};
enum class PeerReadiness{Ready,SetupRequired,Starting,Unavailable,Unknown,Unsupported};
struct WakeReceipt{PeerReadiness state=PeerReadiness::Unknown;QString reason;};
inline PeerReadiness peerReadiness(const QJsonValue&value,bool wake=false){
    const auto text=value.toString();if(text=="ready")return PeerReadiness::Ready;if(text=="setup_required")return PeerReadiness::SetupRequired;
    if(text=="starting")return PeerReadiness::Starting;if(text=="unavailable")return PeerReadiness::Unavailable;if(text=="unknown")return PeerReadiness::Unknown;
    if(wake&&text=="unsupported")return PeerReadiness::Unsupported;throw Error{"Invalid linked peer readiness"};
}
struct Peer{QString id,name;bool hasRoots=false;PeerReadiness readiness=PeerReadiness::Unknown;};
struct Root{QString peerName,displayName;Identity identity;bool uploadHint=false;};
struct Catalog{QString account,localDevice;QList<Peer> peers;QList<Root> roots;int version=1;};
struct DirectoryReceipt{Identity selection;QString session,handle;QJsonObject guard;};
struct Entry{QString handle,name;bool directory=false;std::optional<quint64> size;};
struct Page{quint64 request=0;DirectoryReceipt directory;QList<Entry> entries;QString nextCursor;QString failure;};
struct StatReceipt{quint64 request=0;DirectoryReceipt parent;std::optional<Entry> entry;QString failure;};
struct CopyIdentity{Identity selection;QString session;QJsonObject originalOperation,guard;QString item,token,version;quint64 size=0;friend bool operator==(const CopyIdentity&,const CopyIdentity&)=default;};
struct CopyReceipt{CopyIdentity identity;QString sha256;quint64 bytes=0;bool sourceCleanupConfirmed=false,localJournalSettled=false;};
enum class CommitDisposition{Refused,Committed,Uncertain};
// Production consumer must bind an existing durable destination journal to
// the exact source identity. These callbacks return only after durable stage
// progress/commit. The wire adapter never treats buffered writes as durable.
struct CopySink{
    std::function<bool(const CopyIdentity&)> begin;
    std::function<std::optional<quint64>(const CopyIdentity&,quint64,const QByteArray&)> appendBlock;
    std::function<CommitDisposition(const CopyReceipt&)> commit;
    std::function<bool(const CopyReceipt&)> settle;
};

// Allocate and durably retain the original namespace/sequence before Open.
// This is an application-owned state file, not a permission or session token.
// Never reset or retry the same operation on a lost response.
namespace OperationDurability {
// The installed Qt QSaveFile commit may ignore file-sync errors. This
// app-owned state uses one checked file barrier before atomic publication,
// then the separate containing-directory barrier before issuing Open.
class Directory {
    QString path;int fd=-1;struct stat original{};
    struct OwnedFd {int fd;explicit OwnedFd(int value):fd(value){}~OwnedFd(){if(fd>=0)::close(fd);}OwnedFd(const OwnedFd&)=delete;};
    static bool node(const struct stat&a,const struct stat&b){return a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&(a.st_mode&S_IFMT)==(b.st_mode&S_IFMT)&&a.st_uid==b.st_uid;}
    static bool stamp(const struct stat&a,const struct stat&b){return node(a,b)&&a.st_mode==b.st_mode&&a.st_size==b.st_size&&a.st_mtim.tv_sec==b.st_mtim.tv_sec&&a.st_mtim.tv_nsec==b.st_mtim.tv_nsec&&a.st_ctim.tv_sec==b.st_ctim.tv_sec&&a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;}
    std::optional<struct stat> named(const QByteArray&name)const{
        struct stat observed{};if(::fstatat(fd,name.constData(),&observed,AT_SYMLINK_NOFOLLOW)==0){
            require(S_ISREG(observed.st_mode)&&observed.st_uid==::geteuid()&&(observed.st_mode&077)==0,"Invalid retained linked operation state");return observed;}
        require(errno==ENOENT,"Cannot inspect linked operation state");return {};
    }
    bool matches(const QByteArray&name,const std::optional<struct stat>&expected)const{
        const auto actual=named(name);return actual.has_value()==expected.has_value()&&(!actual||stamp(*actual,*expected));
    }
public:
    struct State {std::optional<struct stat> identity;QByteArray data;};
    explicit Directory(QString selected):path(std::move(selected)){
        fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
        if(fd<0||::fstat(fd,&original)!=0||!S_ISDIR(original.st_mode)){if(fd>=0)::close(fd);fd=-1;throw Error{"Cannot retain linked operation directory"};}
    }
    Directory(const Directory&)=delete;Directory&operator=(const Directory&)=delete;
    ~Directory(){if(fd>=0)::close(fd);}
    bool current()const{struct stat named{};return ::stat(QFile::encodeName(path).constData(),&named)==0&&S_ISDIR(named.st_mode)&&named.st_dev==original.st_dev&&named.st_ino==original.st_ino;}
    State read(const QByteArray&name)const{
        require(current(),"Original linked operation directory changed");State result;result.identity=named(name);if(!result.identity)return result;
        OwnedFd input(::openat(fd,name.constData(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));struct stat before{};
        require(input.fd>=0&&::fstat(input.fd,&before)==0&&stamp(before,*result.identity)&&before.st_size>0&&before.st_size<=256,"Cannot read linked operation state");
        char bytes[257];ssize_t total=0;
        while(total<ssize_t(sizeof(bytes))){ssize_t n=::read(input.fd,bytes+total,sizeof(bytes)-size_t(total));if(n<0&&errno==EINTR)continue;require(n>=0,"Cannot read linked operation state");if(!n)break;total+=n;}
        struct stat after{};require(total==before.st_size&&::fstat(input.fd,&after)==0&&stamp(before,after)&&matches(name,result.identity)&&current(),"Original linked operation state changed");
        result.data=QByteArray(bytes,qsizetype(total));return result;
    }
    void replace(const QByteArray&name,const QByteArray&data,const State&previous)const{
        require(!data.isEmpty()&&data.size()<=256&&current()&&matches(name,previous.identity),"Original linked operation state changed");
        const QByteArray temporary=".myfm-linked-op-"+QUuid::createUuid().toString(QUuid::Id128).toLatin1();
        OwnedFd output(::openat(fd,temporary.constData(),O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW|O_CLOEXEC,0600));
        require(output.fd>=0,"Cannot create linked operation state");struct stat created{};bool haveIdentity=::fstat(output.fd,&created)==0,enteredRename=false;
        auto cleanup=[&]{struct stat actual{};if(haveIdentity&&::fstatat(fd,temporary.constData(),&actual,AT_SYMLINK_NOFOLLOW)==0&&node(created,actual))::unlinkat(fd,temporary.constData(),0);};
        try{
            require(haveIdentity&&S_ISREG(created.st_mode)&&created.st_uid==::geteuid()&&::fchmod(output.fd,0600)==0,"Cannot protect linked operation state");
            qsizetype offset=0;while(offset<data.size()){const auto n=::write(output.fd,data.constData()+offset,size_t(data.size()-offset));if(n<0&&errno==EINTR)continue;require(n>0,"Cannot write linked operation identity");offset+=n;}
            int forced;do{forced=::fdatasync(output.fd);}while(forced<0&&errno==EINTR);require(forced==0,"Cannot make linked operation file durable");
            struct stat complete{};require(::fstat(output.fd,&complete)==0&&node(created,complete)&&complete.st_size==data.size()&&(complete.st_mode&0777)==0600&&matches(temporary,complete)&&current()&&matches(name,previous.identity),"Original linked operation state changed");
            // Exchange retains the prior state if a non-cooperating name
            // replacement races the lock. Never remove an unexpected inode.
            enteredRename=true;
            require(::renameat2(fd,temporary.constData(),fd,name.constData(),previous.identity?RENAME_EXCHANGE:RENAME_NOREPLACE)==0,"Linked operation state publication uncertain");
            const auto published=named(name);require(published&&node(*published,complete)&&current(),"Linked operation state publication uncertain");
            if(previous.identity){const auto replaced=named(temporary);require(replaced&&node(*replaced,*previous.identity),"Previous linked operation state retained; publication uncertain");
                require(::unlinkat(fd,temporary.constData(),0)==0,"Previous linked operation state cleanup uncertain");}
        }catch(...){if(!enteredRename)cleanup();throw;}
    }
    template<class Barrier>void force(Barrier &barrier)const{
        require(current()&&barrier(fd)&&current(),"Cannot make linked operation state durable");
    }
};
inline bool sync(int fd){int result;do{result=::fsync(fd);}while(result<0&&errno==EINTR);return result==0;}
// Only newly created directory entries need the additional ancestor barriers.
// A normal subsequent operation needs one final directory fsync, not an
// ancestor scan/sync per row or per block.
inline QStringList missingParents(QString directory){
    QStringList result;
    while(!QFileInfo::exists(directory)){
        const auto parent=QFileInfo(directory).absolutePath();require(!parent.isEmpty()&&parent!=directory,"Invalid linked operation directory");
        result.prepend(parent);directory=parent;
    }return result;
}
template<class Barrier>QJsonObject allocate(const QString &statePath,Barrier barrier){
    const QFileInfo target(statePath);require(target.isAbsolute()&&!target.isSymLink(),"Invalid linked operation state");
    const auto directory=target.absolutePath();const auto parents=missingParents(directory);
    require(QDir().mkpath(directory),"Cannot create linked operation state");
    for(const auto&parent:parents){Directory createdParent(parent);createdParent.force(barrier);}
    Directory held(directory);
    QLockFile lock(statePath+".lock");lock.setStaleLockTime(0);require(lock.tryLock(1000),"Linked operation state is busy");
    require(held.current(),"Original linked operation directory changed");
    // Read and publish relative to the exact held directory after acquiring
    // the shared GUI/CLI lock, not an earlier cached QFileInfo.
    const auto name=QFile::encodeName(target.fileName());require(!name.isEmpty()&&name!="."&&name!="..","Invalid linked operation state");
    const auto savedState=held.read(name);QString ns;quint64 previous=0;
    if(savedState.identity){
        QJsonParseError err;auto saved=QJsonDocument::fromJson(savedState.data,&err).object();
        ns=saved.value("namespace").toString();bool ok=false;const auto sequence=saved.value("sequence").toString();previous=sequence.toULongLong(&ok);
        require(err.error==QJsonParseError::NoError&&saved.size()==2&&ok&&previous>0&&QString::number(previous)==sequence,"Invalid retained linked operation state");
    }else ns=QUuid::createUuid().toString(QUuid::Id128);
    require(ns.size()==32&&std::all_of(ns.cbegin(),ns.cend(),[](QChar c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');})&&previous<quint64(std::numeric_limits<qint64>::max()),"Invalid retained linked operation identity");
    const auto next=previous+1;
    const auto data=QJsonDocument(QJsonObject{{"namespace",ns},{"sequence",QString::number(next)}}).toJson(QJsonDocument::Compact);
    held.replace(name,data,savedState);
    // The new sequence may already be visible if this fails. Do not roll it
    // back, return it, or dispatch Open. A later explicit command allocates
    // the next observed sequence under the same lock.
    held.force(barrier);
    return {{"namespace",ns},{"sequence",qint64(next)}};
}
}
inline QJsonObject allocateOperation(const QString&statePath){return OperationDurability::allocate(statePath,OperationDurability::sync);}
#ifdef MYFM_LINKED_OPERATION_TEST
template<class Barrier>QJsonObject allocateOperationForOwnedTest(const QString&statePath,Barrier barrier){return OperationDurability::allocate(statePath,std::move(barrier));}
#endif

// Single owner-thread retained native session. Construct, use and retire on one
// dedicated pane worker thread; never share a session across QtConcurrent jobs.
// One in-flight result at a time; model or file staging ACKs only after actual
// consumption. On cancellation/uncertainty retire, never replay on another
// session. A retained successful listing does not re-open or query catalog.
class Client final {
    enum class State{Fresh,Catalog,Open,Retired};
    State state=State::Fresh;
#ifdef MYFM_LINKED_WIRE_FIXTURE
    QProcess process;
#else
    std::unique_ptr<NativeFolder::Client> nativeClient;
    mysync_folder_browse *nativeBrowse=nullptr;
    std::optional<Frame> received;
#endif
    QThread *owner=QThread::currentThread();
    Catalog current;int protocolVersion=1;std::optional<Identity> selected;QString session;QJsonObject originalOperation,guard;
    quint64 next=1,pending=0;QSet<QString> admittedDirectories;QHash<QString,QSet<QString>> admittedCursors,admittedChildren;QHash<QString,QHash<QString,Entry>> admittedEntries;
    std::optional<Page> pendingPage;std::optional<StatReceipt> pendingStat;
    static constexpr int HEADER_MAX=65536,RAW_MAX=262144;
    void ownerOnly()const{require(owner==QThread::currentThread(),"Wrong linked browse worker");}
    static bool live(const Admission&a){return !a||a();}
    static void active(const Admission&a){require(live(a),"Linked browse cancelled");}
#ifdef MYFM_LINKED_WIRE_FIXTURE
    static int remaining(const QDeadlineTimer &timer){return int(qBound(qint64(0),timer.remainingTime(),qint64(100)));}
#endif
    void stopTransport(){
#ifdef MYFM_LINKED_WIRE_FIXTURE
        process.closeWriteChannel();if(process.state()!=QProcess::NotRunning&&!process.waitForFinished(1000)){process.terminate();if(!process.waitForFinished(1000)){process.kill();process.waitForFinished(1000);}}
#else
        received.reset();if(nativeBrowse){NativeFolder::api().folder_browse_free(nativeBrowse);nativeBrowse=nullptr;}nativeClient.reset();
#endif
        state=State::Retired;selected.reset();session.clear();originalOperation={};guard={};pending=0;pendingPage.reset();pendingStat.reset();admittedDirectories.clear();admittedCursors.clear();admittedChildren.clear();admittedEntries.clear();
    }
#ifdef MYFM_LINKED_WIRE_FIXTURE
    QByteArray exact(int size,QDeadlineTimer &timer,const Admission&a){
        QByteArray result;result.reserve(size);
        while(result.size()<size){active(a);require(!timer.hasExpired(),"Linked browse reply timed out");
            if(process.bytesAvailable()){auto bytes=process.read(size-result.size());require(!bytes.isEmpty(),"Linked browse reply truncated");result+=bytes;continue;}
            if(process.state()==QProcess::NotRunning)throw Error{"Linked browse reply truncated"};
            process.waitForReadyRead(remaining(timer));
        }return result;
    }
    Frame receive(QDeadlineTimer &timer,const Admission&a){
        const auto prefix=exact(4,timer,a);const auto n=qFromBigEndian<quint32>(prefix.constData());require(n>0&&n<=HEADER_MAX,"Invalid linked browse header length");
        QJsonParseError error;const auto json=QJsonDocument::fromJson(exact(int(n),timer,a),&error);
        require(error.error==QJsonParseError::NoError&&json.isObject(),"Invalid linked browse frame");
        const auto rawLength=exact(4,timer,a);const auto raw=qFromBigEndian<quint32>(rawLength.constData());require(raw<=RAW_MAX,"Invalid linked browse payload length");
        auto frame=Frame{json.object(),exact(int(raw),timer,a)};
        if(frame.header.value("kind")=="error")throw Error{"Linked browse helper refused or lost the request"};
        return frame;
    }
    void send(const QJsonObject &header,QDeadlineTimer &timer,const Admission&a){
        active(a);const auto data=QJsonDocument(header).toJson(QJsonDocument::Compact);require(!data.isEmpty()&&data.size()<=HEADER_MAX,"Invalid linked browse request");
        QByteArray frame(4,Qt::Uninitialized);qToBigEndian<quint32>(quint32(data.size()),frame.data());frame+=data;frame+=QByteArray(4,'\0');
        require(process.write(frame)==frame.size(),"Linked browse write uncertain");
        while(process.bytesToWrite()){active(a);require(!timer.hasExpired()&&process.state()!=QProcess::NotRunning,"Linked browse write uncertain");process.waitForBytesWritten(remaining(timer));}
    }
#else
    // Each command/identity call attaches its one-use token to the original
    // pane and optional task owner. Both can cancel immediately, no polling.
    struct NativeCall {
        NativeFolder::Cancel cancel;
        QList<std::shared_ptr<LinkedDevices::ListingRead>> attached;
        explicit NativeCall(const Admission&a){
            active(a);attached.reserve(a.owners.size());
            try{for(const auto&o:a.owners){
                if(attached.contains(o))continue;
                require(o->attach(cancel.token,[](void*p){NativeFolder::api().cancel_request(static_cast<mysync_cancel*>(p));}),"Linked browse cancelled");
                attached.append(o);
            }}catch(...){detach();throw;}
        }
        void detach(){for(const auto&o:attached)o->detach(cancel.token);attached.clear();}
        ~NativeCall(){detach();}
    };
    static Frame nativeFrame(mysync_status status,mysync_folder_frame *raw){
        NativeFolder::Frame original(raw);if(status!=MYSYNC_OK)throw Error{NativeFolder::failure(status,original)};
        const auto doc=QJsonDocument::fromJson(original.header());require(doc.isObject(),"Invalid native linked browse receipt");
        return {doc.object(),original.raw(),std::move(original)};
    }
    Frame receive(QDeadlineTimer&,const Admission&a){
        active(a);if(received)return std::exchange(received,std::nullopt).value();
        require(nativeBrowse,"Original linked catalog retired");NativeCall call(a);mysync_folder_frame *out=nullptr;
        const auto status=NativeFolder::api().folder_browse_catalog_next(nativeBrowse,call.cancel.token,&out);
        return nativeFrame(status,out);
    }
    void send(const QJsonObject&header,QDeadlineTimer&,const Admission&a){
        active(a);require(!received,"Unconsumed native linked receipt");auto &api=NativeFolder::api();
        const auto k=header.value("kind").toString();
        if(k=="catalog"&&!nativeClient){NativeCall call(a);nativeClient=std::make_unique<NativeFolder::Client>(call.cancel.token);}
        NativeCall call(a);mysync_folder_frame *out=nullptr;mysync_status status=MYSYNC_INVALID;
        if(k=="catalog"){
            if(!nativeBrowse)status=api.folder_browse_open_v2(nativeClient->client,call.cancel.token,&nativeBrowse,&out);
            else status=api.folder_browse_refresh(nativeBrowse,call.cancel.token,&out);
        }else{
            require(nativeBrowse,"Original linked browse retired");
            if(k=="wake_device"){
                const auto device=header.value("device_id").toString().toLatin1(),request=header.value("request_id").toString().toLatin1();
                status=api.folder_browse_wake(nativeBrowse,call.cancel.token,NativeFolder::slice(device),NativeFolder::slice(request),&out);
            }else if(k=="open"){
                const auto operation=header.value("operation").toObject();
                const auto selection=QJsonDocument(header.value("selection").toObject()).toJson(QJsonDocument::Compact);
                const auto ns=operation.value("namespace").toString().toLatin1();
                status=api.folder_browse_select(nativeBrowse,call.cancel.token,NativeFolder::slice(selection),NativeFolder::slice(ns),quint64(operation.value("sequence").toInteger()),&out);
            }else if(k=="request"){
                const auto outer=header.value("operation").toObject();const bool browse=outer.value("kind")=="browse";
                const auto op=browse?outer.value("operation").toObject():outer;const auto type=op.value("kind").toString();
                const auto h=op.value(type=="list"?"directory":type=="stat"||type=="open_copy"?"item":"token").toString().toUtf8(),cursor=op.value("cursor").toString().toUtf8();
                const uint32_t which=type=="list"?MYSYNC_BROWSE_LIST:type=="stat"?MYSYNC_BROWSE_STAT:type=="open_copy"?MYSYNC_BROWSE_OPEN_COPY:
                    type=="read_copy"?MYSYNC_BROWSE_READ_COPY:type=="finish_copy"?MYSYNC_BROWSE_FINISH_COPY:type=="close_copy"?MYSYNC_BROWSE_CLOSE_COPY:0;
                require(which!=0,"Invalid native linked browse operation");
                const mysync_folder_browse_query q{which,NativeFolder::slice(h),NativeFolder::slice(cursor),quint64(op.value("offset").toInteger()),uint32_t(op.value("length").toInteger())};
                status=api.folder_browse_request(nativeBrowse,call.cancel.token,quint64(header.value("request_id").toInteger()),&q,&out);
            }else if(k=="ack")status=api.folder_browse_ack(nativeBrowse,call.cancel.token,quint64(header.value("request_id").toInteger()),&out);
            else if(k=="close"){
                // Catalog-only native actor is retired by free, no network close.
                if(state!=State::Open)return;
                status=api.folder_browse_close(nativeBrowse,call.cancel.token,&out);
            }else throw Error{"Native linked operation unavailable"};
        }
        received=nativeFrame(status,out);
    }
#endif
    static void empty(const Frame &f){require(f.raw.isEmpty(),"Unexpected linked browse payload");}
    std::pair<quint64,Frame> copyRequest(const QJsonObject &operation,const Admission&a){
        require(state==State::Open&&!pending&&next<=quint64(std::numeric_limits<qint64>::max()),"Linked copy requester busy or retired");
        QDeadlineTimer timer(20000);const auto request=next++;pending=request;
        send({{"kind","request"},{"request_id",qint64(request)},{"operation",operation}},timer,a);
        auto f=receive(timer,a);require(f.header.size()==3&&f.header.value("kind")=="reply"&&f.header.value("request_id").toInteger(-1)==qint64(request)&&f.header.value("results").isArray(),"Linked copy receipt changed");
        return {request,std::move(f)};
    }
    void consumedCopy(quint64 request,const Admission&a){
        require(state==State::Open&&pending==request&&!pendingPage&&request!=0,"Linked copy ACK owner changed");
        QDeadlineTimer timer(20000);send({{"kind","ack"},{"request_id",qint64(request)}},timer,a);auto f=receive(timer,a);empty(f);
        require(f.header.size()==2&&f.header.value("kind")=="acknowledged"&&f.header.value("request_id").toInteger(-1)==qint64(request),"Linked copy ACK uncertain");pending=0;
    }
    static QJsonObject one(const Frame &f,const QString&kind){empty(f);const auto rows=f.header.value("results").toArray();require(rows.size()==1&&rows.first().toObject().value("kind")==kind,"Linked copy result changed");return rows.first().toObject();}
    static bool boolean(const QJsonObject&o,const QString&k){require(o.value(k).isBool(),"Invalid linked browse boolean");return o.value(k).toBool();}
    static bool hex32(const QString &value){return value.size()==32&&std::all_of(value.cbegin(),value.cend(),[](QChar c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');});}
    static bool exactGuard(const QJsonObject&g,const Identity&owner,const Catalog&catalog,const QString&session,const QJsonObject&operation){
        if(g.size()!=3||g.value("operation").toObject()!=operation||!g.value("write").isObject()||!g.value("registration").isObject())return false;
        const auto w=g.value("write").toObject(),r=g.value("registration").toObject(),app=r.value("app").toObject();
        if(w.size()!=10||!hex32(w.value("provider_generation").toString())||!w.value("local_policy_revision").isNull()||w.value("expected_account")!=catalog.account||w.value("expected_local_device")!=catalog.localDevice||w.value("session_id")!=session||w.value("session_created_at").toInteger(0)<=0||w.value("expected_peer_device")!=owner.peer()||w.value("expected_protocol")!="centeral.live-folder.v1"||w.value("expected_initiated_by_local")!=true||w.value("peer_transport_generation").toInteger(0)<=0)return false;
        if(r.size()!=4||r.value("account_public_key")!=catalog.account||!hex32(r.value("provider_instance").toString())||!LinkedRouteOwner::opaque(r.value("registration_revision").toString(),256)||app.size()!=3||app.value("id")!="centeral.shared-folders"||!LinkedRouteOwner::opaque(app.value("display_name").toString(),256)||!app.value("protocols").isArray())return false;
        const auto protocols=app.value("protocols").toArray();if(protocols.size()>64||!protocols.contains(QJsonValue("centeral.live-folder.v1")))return false;
        for(const auto p:protocols)if(!LinkedRouteOwner::opaque(p.toString(),255))return false;
        return true;
    }
    static Entry entryValue(const QJsonObject &entry){Entry e;e.handle=entry.value("handle").toString();e.name=entry.value("name").toString();e.directory=boolean(entry,"directory");
        require(entry.size()==4&&id(e.handle)&&LinkedRouteOwner::opaque(e.name,255),"Invalid linked entry");
        if(!entry.value("size").isNull()){const auto n=entry.value("size").toInteger(-1);require(!e.directory&&n>=0,"Invalid linked entry size");e.size=quint64(n);}return e;
    }
    // Cache the capability of the installed executable, not the state of a
    // remote service. Only an exact positive probe admits the new wire; a
    // missing/legacy probe can still use the old read-only catalog protocol.
#ifdef MYFM_LINKED_WIRE_FIXTURE
    static int installedCatalogVersion(const QString&program,const Admission&a){
        struct Stamp{dev_t dev;ino_t ino;off_t size;time_t sec;long ns;bool operator==(const Stamp&)const=default;};
        // Static process-local cache; all panes share it, no disk writes. The
        // helper package identity changes on normal replacement.
        static QMutex mutex;static std::optional<Stamp> cached;static int version=1;
        struct stat st{};const auto path=QFile::encodeName(program);if(::stat(path.constData(),&st)!=0||!S_ISREG(st.st_mode))return 1;
        const Stamp now{st.st_dev,st.st_ino,st.st_size,st.st_mtim.tv_sec,st.st_mtim.tv_nsec};QMutexLocker lock(&mutex);
        if(cached&&*cached==now)return version;active(a);QProcess probe;probe.setProgram(program);probe.setArguments({"--linked-browse-capabilities"});probe.setStandardErrorFile(QProcess::nullDevice());probe.start();
        if(!probe.waitForStarted(1000))return 1;
        QDeadlineTimer timer(2000);while(probe.state()!=QProcess::NotRunning&&!timer.hasExpired()&&live(a))probe.waitForFinished(remaining(timer));
        if(probe.state()!=QProcess::NotRunning){probe.kill();probe.waitForFinished(1000);return 1;}
        active(a);version=probe.exitStatus()==QProcess::NormalExit&&probe.exitCode()==0&&probe.readAllStandardOutput()=="linked-browse-v2\n"?2:1;cached=now;return version;
    }
#endif
    Catalog readCatalog(QDeadlineTimer &timer,const Admission&a){
        auto frame=receive(timer,a);empty(frame);auto h=frame.header;
        require(h.value("kind")=="catalog_begin"&&h.size()==4&&h.value("version").toInteger(-1)==protocolVersion,"Invalid linked catalog start");
        Catalog result;result.version=protocolVersion;result.account=h.value("account").toString();result.localDevice=h.value("local_device").toString();
        require(LinkedRouteOwner::hex64(result.account)&&LinkedRouteOwner::hex64(result.localDevice),"Invalid linked catalog owner");
        if(!current.account.isEmpty())require(result.account==current.account&&result.localDevice==current.localDevice,"Linked catalog owner changed");
        QHash<QString,int> peers;QSet<QByteArray> rootKeys;QSet<QString> rootPeers;bool rootPages=false;
        for(;;){frame=receive(timer,a);empty(frame);h=frame.header;const auto kind=h.value("kind").toString();
            if(kind=="catalog_end"){require(h.size()==1,"Invalid linked catalog end");break;}
            if(kind=="catalog_connections"){
                require(!rootPages&&h.size()==2&&h.value("peers").isArray(),"Invalid linked connections");const auto rows=h.value("peers").toArray();
                require(rows.size()>0&&rows.size()<=16&&result.peers.size()+rows.size()<=2048,"Linked connection bound");
                for(const auto row:rows){const auto r=row.toObject();const auto device=r.value("device_id").toString(),name=r.value("device_name").toString();
                    require(r.size()==(protocolVersion==2?4:3)&&LinkedRouteOwner::hex64(device)&&device!=result.localDevice&&visibleLabel(name)&&!peers.contains(device),"Invalid linked connection");
                    const bool roots=boolean(r,"has_reviewed_roots");const auto readiness=protocolVersion==2?peerReadiness(r.value("readiness")):PeerReadiness::Unknown;
                    require(readiness!=PeerReadiness::Ready||roots,"Invalid linked peer readiness/root agreement");
                    peers.insert(device,result.peers.size());result.peers.append({device,name,roots,readiness});}
            }else if(kind=="catalog_page"){
                rootPages=true;require(h.size()==2&&h.value("roots").isArray(),"Invalid linked roots");const auto rows=h.value("roots").toArray();
                require(rows.size()>0&&rows.size()<=16&&result.roots.size()+rows.size()<=2048,"Linked root bound");
                for(const auto row:rows){const auto r=row.toObject();const auto device=r.value("device_id").toString(),name=r.value("device_name").toString(),label=r.value("display_name").toString();
                    auto identity=Identity::fromCatalog(r,result.account);require(r.size()==6&&identity&&peers.contains(device)&&result.peers[peers.value(device)].name==name&&visibleLabel(label),"Invalid reviewed linked root");
                    auto stable=identity->selection;auto d=stable.value("descriptor").toObject();d.remove("export_revision");stable["descriptor"]=d;
                    const auto key=QJsonDocument(stable).toJson(QJsonDocument::Compact);require(!rootKeys.contains(key),"Ambiguous linked export");rootKeys.insert(key);rootPeers.insert(device);
                    result.roots.append({name,label,*identity,boolean(r,"new_file_upload_hint")});}
            }else throw Error{"Unexpected linked catalog frame"};
        }
        for(const auto &peer:result.peers)require(peer.hasRoots==rootPeers.contains(peer.id),"Linked root readiness changed");
        return result;
    }
public:
    Client()=default;Client(const Client&)=delete;Client&operator=(const Client&)=delete;
    ~Client(){if(owner==QThread::currentThread()&&state!=State::Retired)stopTransport();}
#ifdef MYFM_LINKED_WIRE_FIXTURE
    Catalog catalog(const Admission&a={},const QString &program=QStringLiteral("/usr/bin/centeral-folders"),const QStringList &arguments={},int requestedVersion=0){
        ownerOnly();require(state==State::Fresh||state==State::Catalog,"Linked catalog requires unopened requester");
        try{if(state==State::Fresh){protocolVersion=requestedVersion?requestedVersion:arguments.isEmpty()&&program==QStringLiteral("/usr/bin/centeral-folders")?installedCatalogVersion(program,a):1;
            require(protocolVersion==1||protocolVersion==2,"Invalid linked catalog protocol");process.setProgram(program);process.setArguments(arguments.isEmpty()?QStringList{protocolVersion==2?QStringLiteral("--linked-browse-v2"):QStringLiteral("--linked-browse-v1")}:arguments);process.setStandardErrorFile(QProcess::nullDevice());process.start();require(process.waitForStarted(3000),"Linked browse helper unavailable");}
            QDeadlineTimer timer(20000);send({{"kind","catalog"},{"version",protocolVersion}},timer,a);current=readCatalog(timer,a);state=State::Catalog;return current;
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
#else
    Catalog catalog(const Admission&a={}){
        ownerOnly();require(state==State::Fresh||state==State::Catalog,"Linked catalog requires unopened requester");
        try{protocolVersion=2;QDeadlineTimer timer(20000);send({{"kind","catalog"},{"version",protocolVersion}},timer,a);
            current=readCatalog(timer,a);state=State::Catalog;return current;
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
#endif
    WakeReceipt wakePeer(const QString&device,const Admission&a={}){
        ownerOnly();require(state==State::Catalog,"Wake requires current linked catalog");
        const auto peer=std::find_if(current.peers.cbegin(),current.peers.cend(),[&](const Peer&p){return p.id==device;});
        require(peer!=current.peers.cend(),"Original linked peer is not currently connected");if(protocolVersion!=2)return {PeerReadiness::Unsupported,QStringLiteral("peer_unsupported")};
        // A persisted reviewed descriptor is not a live host lease. V2
        // selected-peer readiness must check even if roots are advertised.
        // Caller correlation only. Never reuse this request on uncertainty or
        // fall back to any other API. Root access still requires fresh catalog.
        const auto request=QUuid::createUuid().toString(QUuid::Id128);
        try{QDeadlineTimer timer(20000);send({{"kind","wake_device"},{"device_id",device},{"request_id",request}},timer,a);auto f=receive(timer,a);empty(f);
#ifdef MYFM_LINKED_WIRE_FIXTURE
            require(f.header.size()==4&&f.header.value("kind")=="wake_result"&&f.header.value("device_id")==device&&f.header.value("request_id")==request,"Unexpected linked wake receipt");
#else
            require(f.header.size()==5&&f.header.value("kind")=="wake_result"&&f.header.value("device_id")==device&&f.header.value("request_id")==request&&visibleLabel(f.header.value("reason").toString()),"Unexpected linked wake receipt");
#endif
            // The shared API already validated exact state/reason agreement
            // against the original selected peer/request and retained owner.
            return {peerReadiness(f.header.value("state"),true),f.header.value("reason").toString()};
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
    DirectoryReceipt open(const Identity &previous,const std::function<QJsonObject()> &allocate,const Admission&a={}){
        ownerOnly();require(state==State::Catalog&&Identity::parse(previous.selection),"Linked root must be selected from a catalog");
        try{const auto at=std::find_if(current.roots.cbegin(),current.roots.cend(),[&](const Root&r){return r.identity.sameStableRoot(previous)&&r.identity.revision()>=previous.revision();});
            require(at!=current.roots.cend(),"Reviewed linked root changed");active(a);const auto operation=allocate();
            const auto ns=operation.value("namespace").toString();require(operation.size()==2&&ns.size()==32&&std::all_of(ns.cbegin(),ns.cend(),[](QChar c){return(c>='0'&&c<='9')||(c>='a'&&c<='f');})&&operation.value("sequence").toInteger(0)>0,"Invalid retained linked operation identity");
            QDeadlineTimer timer(20000);send({{"kind","open"},{"selection",at->identity.selection},{"operation",operation}},timer,a);
            auto f=receive(timer,a);empty(f);require(f.header.size()==5&&f.header.value("kind")=="opened"&&f.header.value("selection").toObject()==at->identity.selection&&f.header.value("operation").toObject()==operation,"Linked open receipt changed");
            session=f.header.value("session").toString();guard=f.header.value("guard").toObject();require(id(session)&&exactGuard(guard,at->identity,current,session,operation),"Invalid original linked session guard");selected=at->identity;originalOperation=operation;admittedDirectories.insert("root");state=State::Open;
            return {*selected,session,"root",guard};
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
    Page list(const DirectoryReceipt &directory,const QString &cursor={},const Admission&a={}){
        ownerOnly();require(state==State::Open&&selected&&directory.selection==*selected&&directory.session==session&&directory.guard==guard&&admittedDirectories.contains(directory.handle)&&!pending&&next<=quint64(std::numeric_limits<qint64>::max()),"Linked listing owner changed");
        require(cursor.isEmpty()||admittedCursors.value(directory.handle).contains(cursor),"Linked page cursor changed");
        try{QDeadlineTimer timer(20000);const auto request=next++;pending=request;
            if(cursor.isEmpty()){admittedCursors.remove(directory.handle);admittedChildren.remove(directory.handle);admittedEntries.remove(directory.handle);}else admittedCursors[directory.handle].remove(cursor);
            QJsonValue c=cursor.isEmpty()?QJsonValue(QJsonValue::Null):QJsonValue(cursor);
            send({{"kind","request"},{"request_id",qint64(request)},{"operation",QJsonObject{{"kind","browse"},{"operation",QJsonObject{{"kind","list"},{"directory",directory.handle},{"cursor",c}}}}}},timer,a);
            auto f=receive(timer,a);empty(f);require(f.header.size()==3&&f.header.value("kind")=="reply"&&f.header.value("request_id").toInteger(-1)==qint64(request)&&f.header.value("results").isArray(),"Linked list receipt changed");
            const auto results=f.header.value("results").toArray();require(results.size()==1,"Invalid linked list result");const auto r=results.first().toObject();
            Page page;page.request=request;page.directory=directory;
            if(r.value("kind")=="failed"){require(r.size()==2&&visibleLabel(r.value("code").toString()),"Invalid linked list failure");page.failure=r.value("code").toString();}
            else{require(r.size()==3&&r.value("kind")=="entries"&&r.value("entries").isArray(),"Invalid linked entries");const auto entries=r.value("entries").toArray();require(entries.size()<=32,"Linked entries bound");QSet<QString> handles;
                for(const auto value:entries){const auto e=entryValue(value.toObject());require(!handles.contains(e.handle),"Duplicate linked entry");handles.insert(e.handle);page.entries.append(e);}
                if(!r.value("next_cursor").isNull()){page.nextCursor=r.value("next_cursor").toString();require(id(page.nextCursor),"Invalid linked page cursor");}}
            pendingPage=page;return page;
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
    // Call only after exact accepted model/page consumption in matching tab
    // generation. A stale UI result retires the requester without ACK.
    void acknowledge(quint64 request,const Admission&a={}){
        ownerOnly();require(state==State::Open&&pending==request&&pendingPage&&request!=0,"Linked ACK owner changed");
        try{QDeadlineTimer timer(20000);send({{"kind","ack"},{"request_id",qint64(request)}},timer,a);auto f=receive(timer,a);empty(f);require(f.header.size()==2&&f.header.value("kind")=="acknowledged"&&f.header.value("request_id").toInteger(-1)==qint64(request),"Linked ACK uncertain");
            for(const auto &entry:pendingPage->entries){admittedEntries[pendingPage->directory.handle].insert(entry.handle,entry);if(entry.directory){admittedDirectories.insert(entry.handle);admittedChildren[pendingPage->directory.handle].insert(entry.handle);}}
            if(!pendingPage->nextCursor.isEmpty())admittedCursors[pendingPage->directory.handle].insert(pendingPage->nextCursor);
            pending=0;pendingPage.reset();
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
    StatReceipt stat(const DirectoryReceipt &parent,const QString &handle,const Admission&a={}){
        ownerOnly();require(state==State::Open&&selected&&parent.selection==*selected&&parent.session==session&&parent.guard==guard&&admittedDirectories.contains(parent.handle)&&!pending&&(handle==parent.handle||admittedEntries.value(parent.handle).contains(handle)),"Linked stat owner changed");
        try{auto [request,f]=copyRequest({{"kind","browse"},{"operation",QJsonObject{{"kind","stat"},{"item",handle}}}},a);empty(f);
            const auto rows=f.header.value("results").toArray();require(rows.size()==1,"Invalid linked stat result");const auto r=rows.first().toObject();StatReceipt result;result.request=request;result.parent=parent;
            if(r.value("kind")=="failed"){require(r.size()==2&&visibleLabel(r.value("code").toString()),"Invalid linked stat failure");result.failure=r.value("code").toString();}
            else{require(r.size()==2&&r.value("kind")=="stat","Linked stat result changed");auto e=entryValue(r.value("entry").toObject());require(e.handle==handle,"Linked stat item changed");result.entry=e;}
            pendingStat=result;return result;
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
    void acknowledgeStat(quint64 request,const Admission&a={}){
        ownerOnly();require(state==State::Open&&pending==request&&pendingStat&&request==pendingStat->request,"Linked stat ACK owner changed");
        try{auto observed=std::exchange(pendingStat,std::nullopt);consumedCopy(request,a);
            if(observed->entry&&observed->entry->handle!=observed->parent.handle)admittedEntries[observed->parent.handle].insert(observed->entry->handle,*observed->entry);
        }catch(const QString&e){stopTransport();throw Error{e};}catch(...){stopTransport();throw;}
    }
    DirectoryReceipt child(const DirectoryReceipt &parent,const QString &handle)const{ownerOnly();require(state==State::Open&&selected&&parent.selection==*selected&&parent.session==session&&parent.guard==guard&&admittedDirectories.contains(parent.handle)&&admittedChildren.value(parent.handle).contains(handle),"Linked child owner changed");return {*selected,session,handle,guard};}
    // Cheap comparison against the original displayed clipboard receipt,
    // not an extra remote Stat or re-selection by display name.
    bool matchesAdmittedFile(const DirectoryReceipt &parent,const Entry &expected)const{
        ownerOnly();if(state!=State::Open||!selected||parent.selection!=*selected||parent.session!=session||parent.guard!=guard||!admittedDirectories.contains(parent.handle)||pending||expected.directory)return false;
        const auto folder=admittedEntries.constFind(parent.handle);if(folder==admittedEntries.cend())return false;
        const auto item=folder->constFind(expected.handle);return item!=folder->cend()&&!item->directory&&item->name==expected.name&&item->size==expected.size;
    }
    // Source-side retained copy. Only a selected file handle from an ACKed
    // parent listing may enter this route. CopySink is the durable destination
    // worker contract; no ordinary QIODevice buffer is treated as committed.
    // If any request, stage write, ACK or cleanup is uncertain, close/retire
    // without re-opening or replaying the source operation.
    CopyReceipt copyFile(const DirectoryReceipt &parent,const QString &handle,const CopySink &sink,const Admission&a={}){
        ownerOnly();require(state==State::Open&&selected&&parent.selection==*selected&&parent.session==session&&parent.guard==guard&&admittedDirectories.contains(parent.handle)&&!pending&&sink.begin&&sink.appendBlock&&sink.commit&&sink.settle,"Linked copy owner changed");
        const auto files=admittedEntries.value(parent.handle);const auto at=files.constFind(handle);require(at!=files.cend()&&!at->directory,"Select a file from the current linked listing");
        std::optional<CopyReceipt> committed;bool settlementEntered=false;
        auto settleOnce=[&]{if(settlementEntered||!committed)return;settlementEntered=true;
            try{committed->localJournalSettled=sink.settle(*committed);}catch(...){committed->localJournalSettled=false;}};
        try{
            auto [openId,opened]=copyRequest({{"kind","open_copy"},{"item",handle}},a);const auto result=one(opened,"copy_opened"),d=result.value("descriptor").toObject();
            const auto token=d.value("token").toString(),version=d.value("version").toString();const auto size=d.value("size").toInteger(-1);
            require(result.size()==2&&d.size()==4&&d.value("item")==handle&&id(token)&&id(version)&&size>=0&&(!at->size||*at->size==quint64(size)),"Linked copy descriptor changed");
            CopyIdentity identity{*selected,session,originalOperation,guard,handle,token,version,quint64(size)};
            active(a);require(sink.begin(identity),"Linked destination journal uncertain");consumedCopy(openId,a);
            QCryptographicHash digest(QCryptographicHash::Sha256);quint64 offset=0;
            while(offset<identity.size){active(a);const auto length=qMin<quint64>(identity.size-offset,RAW_MAX);const auto before=offset;
                auto [readId,read]=copyRequest({{"kind","read_copy"},{"token",token},{"offset",qint64(offset)},{"length",qint64(length)}},a);
                auto rows=read.header.value("results").toArray();require(rows.size()>0&&rows.size()<=33,"Invalid linked copy chunk count");qsizetype rawAt=0;quint64 expected=offset;
                for(const auto value:rows){const auto r=value.toObject();const auto count=r.value("length").toInteger(-1),source=r.value("offset").toInteger(-1),raw=r.value("raw_offset").toInteger(-1);
                    require(r.size()==5&&r.value("kind")=="chunk"&&r.value("eof").isBool()&&count>0&&count<=8192&&source>=0&&quint64(source)==expected&&raw==rawAt&&count<=read.raw.size()-rawAt&&quint64(count)<=identity.size-expected&&(!r.value("eof").toBool()||expected+quint64(count)==identity.size),"Linked copy range changed");
                    expected+=quint64(count);rawAt+=count;
                }
                require(rawAt==read.raw.size()&&expected-before==length,"Linked copy range incomplete");
                // One verified contiguous raw block, one durable stage sync
                // and journal update, then ACK. Never fsync each 8KiB chunk.
                active(a);auto stored=sink.appendBlock(identity,before,read.raw);require(stored&&*stored==expected,"Linked destination durable progress changed");digest.addData(read.raw);offset=*stored;consumedCopy(readId,a);
            }
            auto [finishId,finished]=copyRequest({{"kind","finish_copy"},{"token",token}},a);const auto resultFinish=one(finished,"copy_complete"),completion=resultFinish.value("completion").toObject();
            const auto sha=QString::fromLatin1(digest.result().toHex());require(resultFinish.size()==2&&completion.size()==5&&completion.value("token")==token&&completion.value("version")==version&&completion.value("size").toInteger(-1)==size&&completion.value("sha256")==sha&&completion.value("eof")==true,"Linked source completion changed");
            CopyReceipt receipt{identity,sha,offset};active(a);CommitDisposition disposition=CommitDisposition::Uncertain;
            try{disposition=sink.commit(receipt);}catch(...){throw Error{"Destination publication uncertain; check destination and recovery before retrying"};}
            require(disposition==CommitDisposition::Committed,disposition==CommitDisposition::Uncertain?"Destination publication uncertain; check destination and recovery before retrying":"Linked destination commit refused");
            committed=receipt;consumedCopy(finishId,a);
            auto [closeId,closed]=copyRequest({{"kind","close_copy"},{"token",token}},a);const auto close=one(closed,"copy_closed");require(close.size()==2&&close.value("token")==token,"Linked original source cleanup uncertain");consumedCopy(closeId,a);
            committed->sourceCleanupConfirmed=true;settleOnce();return *committed;
        }catch(...){stopTransport();if(committed){settleOnce();return *committed;}throw;}
    }
    bool close(const Admission&a={}){
        ownerOnly();if(state==State::Retired)return false;if(state==State::Fresh){state=State::Retired;return true;}
        try{QDeadlineTimer timer(20000);send({{"kind","close"}},timer,a);bool settled=false;
            if(state==State::Open){auto f=receive(timer,a);empty(f);require(f.header.size()==3&&f.header.value("kind")=="closed"&&f.header.value("remote_settlement")=="unobserved","Linked close uncertain");settled=boolean(f.header,"local_closed");}
            else settled=true;
#ifdef MYFM_LINKED_WIRE_FIXTURE
            process.closeWriteChannel();const bool exited=process.waitForFinished(1000)||process.state()==QProcess::NotRunning;
            const bool ok=settled&&exited&&process.exitStatus()==QProcess::NormalExit&&process.exitCode()==0;stopTransport();return ok;
#else
            stopTransport();return settled;
#endif
        }catch(...){stopTransport();return false;}
    }
};
}
