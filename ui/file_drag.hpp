#pragma once
#include <QtWidgets>
#include <QtConcurrent>
#include <QLocalServer>
#include <QLocalSocket>
#include <functional>
#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <unistd.h>

// QListView's static icon layout must still support a real native drag.
// Qt retains selection/autoscroll; paint the rubber-band from the press
// rather than Qt's selection state, which may stay idle over empty space.
class FileGrid final : public QListView {
    QPersistentModelIndex anchor, clickIndex, renameCandidate, previousClick;
    QItemSelection previous;
    QPoint origin, clickOrigin;
    QElapsedTimer clickAge;
    bool tracking=false, consumed=false, directArchiveDrop=false, leftPress=false, revoked=false;
    quint64 dragGesture_=1;
    QPoint bandAnchor,bandCursor;
    QRect band;
    bool bandTracking=false,bandMoved=false;
    bool dropPane=false;
    QPoint bandOffset()const{return {horizontalOffset(),verticalOffset()};}
    void updateBand(){
        const auto old=band;
        band=bandTracking&&bandMoved?QRect(bandAnchor-bandOffset(),bandCursor).normalized().intersected(viewport()->rect()):QRect();
        if(old!=band)viewport()->update(old.united(band));
    }
    void clearBand(){
        bandTracking=bandMoved=false;
        if(!band.isEmpty()){const auto old=band;band={};viewport()->update(old);}
    }
    void advanceDragGesture(){if(++dragGesture_==0)++dragGesture_;}
    bool soleSelected(const QModelIndex&i)const{
        if(!i.isValid()||!selectionModel()->isSelected(i))return false;
        const auto selection=selectionModel()->selection();
        return selection.size()==1&&selection.first().top()==selection.first().bottom();
    }
    void forgetClick(){previousClick=QPersistentModelIndex();renameCandidate=QPersistentModelIndex();clickIndex=QPersistentModelIndex();clickAge.invalidate();}
public:
    std::function<void()> beginFileDrag, cancelPreparation, beginInlineRename;
    std::function<bool(const QModelIndex&,QPoint)> renameLabelHit;
    static constexpr auto localMarker="application/x-myfm-local-drag";
    static constexpr auto archiveMarker="application/x-myfm-archive-copy";
    explicit FileGrid(QWidget *parent=nullptr):QListView(parent){}
    quint64 dragGesture() const{return dragGesture_;}
    bool heldDrag() const { return leftPress && consumed && !revoked && (QApplication::mouseButtons() & Qt::LeftButton); }
    bool heldDrag(quint64 expected)const{return expected==dragGesture_&&heldDrag();}
    // Invalidate only this view's old press. Never let a delayed mouse move
    // or release act on a different folder/model after route replacement.
    // An already-running native QDrag owns its MIME data independently;
    // revocation only prevents a not-yet-admitted asynchronous export.
    void cancelRouteGesture() {
        advanceDragGesture();clearBand();
        if(!leftPress&&!tracking&&!consumed&&state()!=QAbstractItemView::DragSelectingState){forgetClick();return;}
        tracking=false;anchor=QPersistentModelIndex();previous.clear();forgetClick();
        revoked=true;consumed=leftPress||consumed;stopAutoScroll();setState(QAbstractItemView::NoState);
        viewport()->update();
    }
    void archiveCopiedDirectly(){directArchiveDrop=true;}
    bool archiveWasCopiedDirectly()const{return directArchiveDrop;}
    void setDestinationDropPane(bool active){if(dropPane!=active){dropPane=active;viewport()->update();}}
    bool destinationDropPane()const{return dropPane;}

    Qt::DropAction exportUrls(const QList<QUrl>&urls,bool archive,const QByteArray&archiveItems={}) {
        if(urls.isEmpty()||!heldDrag()) return Qt::IgnoreAction;
        directArchiveDrop=false;
        auto*drag=new QDrag(this);
        auto*mime=new QMimeData;
        mime->setUrls(urls);
        mime->setData(archive?archiveMarker:localMarker,"1");
        if(archive&&!archiveItems.isEmpty())
            mime->setData("application/x-myfm-archive-items+json",archiveItems);
        drag->setMimeData(mime);
        // No deletion based on an external application's reported action.
        // Internal explicit Shift-drop can move an original local file.
        setState(QAbstractItemView::NoState);
        return drag->exec(Qt::CopyAction,Qt::CopyAction);
    }
    Qt::DropAction exportVirtualItems(const char*type,const QByteArray&payload,const QList<QUrl>&urls={},
                                     const char*extraType=nullptr,const QByteArray&extraPayload={}) {
        if(payload.isEmpty()||!heldDrag())return Qt::IgnoreAction;
        auto*drag=new QDrag(this);auto*mime=new QMimeData;
        // A session receipt is not itself a local file URL. Only callers
        // with verified physical paths may also supply URLs; never infer
        // source deletion from an external drop.
        mime->setData(type,payload);if(extraType&&!extraPayload.isEmpty())mime->setData(extraType,extraPayload);
        if(!urls.isEmpty())mime->setUrls(urls);drag->setMimeData(mime);
        setState(QAbstractItemView::NoState);
        return drag->exec(Qt::CopyAction,Qt::CopyAction);
    }
protected:
    void mousePressEvent(QMouseEvent *event) override {
        if(event->button()==Qt::LeftButton){
            advanceDragGesture();clearBand();
            if(cancelPreparation)cancelPreparation();
            consumed=false;tracking=false;revoked=false;leftPress=true;previous.clear();anchor=QPersistentModelIndex();
            const auto hit=indexAt(event->position().toPoint());
            clickIndex=QPersistentModelIndex();renameCandidate=QPersistentModelIndex();clickOrigin=event->position().toPoint();
            if(event->modifiers()==Qt::NoModifier&&hit.isValid()){
                clickIndex=hit;
                const int interval=QApplication::doubleClickInterval();
                const qint64 elapsed=clickAge.isValid()?clickAge.elapsed():-1;
                // A second deliberate click, never the selection click or
                // a fast double-click. Selected icon clicks establish the
                // first click but only an actual filename label may rename.
                if(previousClick==hit&&elapsed>=interval&&elapsed<=qMax<qint64>(1500,qint64(interval)*4)&&
                   soleSelected(hit)&&
                   renameLabelHit&&renameLabelHit(hit,clickOrigin))renameCandidate=hit;
            }else forgetClick();
            // Shift/Ctrl at press belongs to native range/toggle selection,
            // not an outbound drag. Modifiers pressed during an ordinary
            // admitted drag still reach the internal drop receiver.
            if(event->modifiers()==Qt::NoModifier&&hit.isValid() && (model()->flags(hit)&Qt::ItemIsDragEnabled)){
                anchor=hit;origin=event->position().toPoint();tracking=true;
                if(selectionModel()->isSelected(hit)&&event->modifiers()==Qt::NoModifier)
                    previous=selectionModel()->selection();
            }else if(selectionMode()==ExtendedSelection||selectionMode()==MultiSelection||selectionMode()==ContiguousSelection){
                bandTracking=true;bandCursor=event->position().toPoint();bandAnchor=bandCursor+bandOffset();
            }
        }else forgetClick();
        QListView::mousePressEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent*event)override{
        clearBand();forgetClick();QListView::mouseDoubleClickEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if((event->buttons()&Qt::LeftButton)&&clickIndex.isValid()&&
           (event->position().toPoint()-clickOrigin).manhattanLength()>=QApplication::startDragDistance())forgetClick();
        if(consumed){
            if(event->buttons()&Qt::LeftButton){event->accept();return;}
            // Native QDrag may consume the physical release itself. Resume
            // hover immediately on the next unpressed move.
            advanceDragGesture();consumed=false;revoked=false;leftPress=false;
            if(cancelPreparation)cancelPreparation();
        }
        if(!(event->buttons()&Qt::LeftButton)){if(leftPress)advanceDragGesture();leftPress=false;tracking=false;previous.clear();anchor=QPersistentModelIndex();}
        if(tracking && (event->buttons()&Qt::LeftButton)){
            if(!anchor.isValid()){cancelRouteGesture();event->accept();return;}
            if((event->position().toPoint()-origin).manhattanLength()<QApplication::startDragDistance()){
                event->accept();return;
            }
            tracking=false;consumed=true;forgetClick();
            if(!previous.isEmpty())selectionModel()->select(previous,QItemSelectionModel::ClearAndSelect);
            previous.clear();
            if(!selectionModel()->isSelected(anchor))
                selectionModel()->select(anchor,QItemSelectionModel::Select);
            setState(QAbstractItemView::NoState);
            event->accept();
            if(beginFileDrag)beginFileDrag();
            return;
        }
        if(bandTracking){
            if(!(event->buttons()&Qt::LeftButton)){stopAutoScroll();clearBand();}
            else{bandCursor=event->position().toPoint();bandMoved|=(bandCursor-(bandAnchor-bandOffset())).manhattanLength()>=QApplication::startDragDistance();}
        }
        QListView::mouseMoveEvent(event);updateBand();
    }
    void paintEvent(QPaintEvent*event)override{
        QListView::paintEvent(event);
        if(dropPane||!band.isEmpty()){
            QPainter painter(viewport());auto fill=palette().color(QPalette::Highlight);
            if(dropPane){fill.setAlpha(32);painter.fillRect(event->rect(),fill);}
            if(!band.isEmpty()){fill.setAlpha(48);painter.fillRect(band,fill);}
        }
    }
    void scrollContentsBy(int dx,int dy)override{
        const bool painting=!band.isEmpty();QListView::scrollContentsBy(dx,dy);
        if(bandTracking)updateBand();if(painting)viewport()->update();
    }
    void reset()override{setDestinationDropPane(false);clearBand();QListView::reset();}
    void mouseReleaseEvent(QMouseEvent *event) override {
        if(event->button()==Qt::LeftButton){
            advanceDragGesture();clearBand();leftPress=false;tracking=false;anchor=QPersistentModelIndex();previous.clear();revoked=false;
            if(std::exchange(consumed,false)){
                forgetClick();
                if(cancelPreparation)cancelPreparation();
                stopAutoScroll();setState(QAbstractItemView::NoState);
                event->accept();return;
            }
            const auto point=event->position().toPoint();const QPersistentModelIndex hit(indexAt(point));
            const bool ordinary=event->modifiers()==Qt::NoModifier&&clickIndex.isValid()&&clickIndex==hit&&
                (point-clickOrigin).manhattanLength()<QApplication::startDragDistance();
            const bool rename=ordinary&&renameCandidate==hit&&soleSelected(hit)&&renameLabelHit&&renameLabelHit(hit,point);
            clickIndex=QPersistentModelIndex();renameCandidate=QPersistentModelIndex();
            QListView::mouseReleaseEvent(event);
            if(rename&&hit.isValid()&&soleSelected(hit)&&beginInlineRename){forgetClick();beginInlineRename();return;}
            if(ordinary&&hit.isValid()&&soleSelected(hit)){previousClick=hit;clickAge.start();}else forgetClick();
            return;
        }
        forgetClick();QListView::mouseReleaseEvent(event);
    }
    void focusOutEvent(QFocusEvent*event)override{
        // Native drag-out may legitimately transfer focus; do not revoke an
        // admitted drag or its async preparation merely on focus change.
        if(!consumed)cancelRouteGesture();else forgetClick();
        QListView::focusOutEvent(event);
    }
    bool viewportEvent(QEvent*event)override{
        if(event->type()==QEvent::Hide)setDestinationDropPane(false);
        if(event->type()==QEvent::Hide||((event->type()==QEvent::UngrabMouse||event->type()==QEvent::WindowDeactivate)&&!consumed))cancelRouteGesture();
        return QListView::viewportEvent(event);
    }
    void wheelEvent(QWheelEvent*event)override{forgetClick();QListView::wheelEvent(event);}
    void keyPressEvent(QKeyEvent *event) override {
        forgetClick();
        if(event->key()==Qt::Key_Escape&&bandTracking){cancelRouteGesture();event->accept();return;}
        if(event->key()==Qt::Key_Escape&&consumed){
            advanceDragGesture();revoked=true;
            if(cancelPreparation)cancelPreparation();
            event->accept();return;
        }
        QListView::keyPressEvent(event);
    }
};

// Archive URLs are real temporary exports, never imaginary file://archive
// paths. Keep accepted exports for asynchronous consumers without eviction
// while in use. No periodic timer, permanent cache, or unbounded extraction.
struct DragLease {
    // A private runtime tmpfs avoids SSD staging for the bounded formats
    // which cannot stream. Fall back to the system temp directory only
    // when a suitable runtime filesystem is unavailable.
    static QString runtimeRam(){
        const auto path=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if(path.isEmpty()||!QDir::isAbsolutePath(path))return {};
        const auto native=QFile::encodeName(path);
        const int fd=::open(native.constData(),O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        if(fd<0)return {};
        struct stat st{};struct statfs fs{};
        const bool safe=::fstat(fd,&st)==0&&S_ISDIR(st.st_mode)&&st.st_uid==::geteuid()&&!(st.st_mode&077)&&
                        ::fstatfs(fd,&fs)==0&&fs.f_type==TMPFS_MAGIC;
        ::close(fd);return safe?path:QString();
    }
    QString ramRoot=runtimeRam();
    QTemporaryDir dir{QDir(ramRoot.isEmpty()?QDir::tempPath():ramRoot).filePath("myfm-drag-XXXXXX")};
    QString core;
    int root=-1;
    bool cleanupAttempted=false;
    quint64 budget=0, used=0;
    int nodeBudget=0, nodes=0;
    explicit DragLease(QString program):core(std::move(program)){
        // Qt's recursive auto-removal can cross a receiver-created bind
        // mount. Hold the original inode and delegate all removal to core.
        dir.setAutoRemove(false);
        if(dir.isValid())root=::open(QFile::encodeName(dir.path()).constData(),O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
    }
    QString exportIdentity()const{
        struct stat held{},named{};struct statfs fs{};
        if(root<0||::fstat(root,&held)!=0||::lstat(QFile::encodeName(dir.path()).constData(),&named)!=0||
           !S_ISDIR(named.st_mode)||named.st_uid!=::geteuid()||(named.st_mode&077)||
           held.st_dev!=named.st_dev||held.st_ino!=named.st_ino||
           (!ramRoot.isEmpty()&&(::fstatfs(root,&fs)!=0||fs.f_type!=TMPFS_MAGIC)))return {};
        return QString("%1:%2").arg(qulonglong(held.st_dev)).arg(qulonglong(held.st_ino));
    }
    QStringList cleanupArgs() const {
        struct stat old{},now{};
        if(root<0||::fstat(root,&old)!=0||::lstat(QFile::encodeName(dir.path()).constData(),&now)!=0
           ||!S_ISDIR(now.st_mode)||old.st_dev!=now.st_dev||old.st_ino!=now.st_ino)return {};
        const auto id=QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(now.st_dev)).arg(qulonglong(now.st_ino))
            .arg(qlonglong(now.st_ctim.tv_sec)).arg(qlonglong(now.st_ctim.tv_nsec)).arg(qulonglong(now.st_size)).arg(qulonglong(now.st_mode));
        return {"batch","delete",QString::fromUtf8(QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact)),dir.path()};
    }
    bool cleanup(){
        cleanupAttempted=true;
        const auto args=cleanupArgs();if(args.isEmpty())return false;
        QProcess process;process.setStandardOutputFile(QProcess::nullDevice());process.setStandardErrorFile(QProcess::nullDevice());
        process.start(core,args);
        if(!process.waitForFinished(30000)){process.kill();process.waitForFinished(2000);return false;}
        return process.exitStatus()==QProcess::NormalExit&&process.exitCode()==0;
    }
    ~DragLease(){
        // On app shutdown only, let the same unprivileged identity-checked
        // cleanup finish asynchronously. Never retry a failed cleanup which
        // may have encountered a mount; its directory is recoverable.
        if(!cleanupAttempted){const auto args=cleanupArgs();if(!args.isEmpty()){
            QProcess process;process.setProgram(core);process.setArguments(args);
            process.setStandardOutputFile(QProcess::nullDevice());process.setStandardErrorFile(QProcess::nullDevice());
            process.startDetached();
        }}
        if(root>=0)::close(root);
    }
};
class DragLeases final : public QObject {
    QList<std::shared_ptr<DragLease>> retained;
    bool preparing=false;
    quint64 cleaningBytes=0;
    int cleaningNodes=0, cleaningCount=0;
    void clean(std::shared_ptr<DragLease> lease,quint64 bytes,int nodes){
        // After a cancel the backend may have written part of its remaining
        // reservation. Charge it until removal really finishes. Recursive
        // cleanup runs off the GUI thread.
        cleaningBytes+=bytes;cleaningNodes+=nodes;++cleaningCount;
        auto* watcher=new QFutureWatcher<bool>(this);
        connect(watcher,&QFutureWatcherBase::finished,this,[this,watcher,bytes,nodes]{
            const bool removed=watcher->result();watcher->deleteLater();
            // A failed removal must not free quota for more temp files.
            if(removed){cleaningBytes-=bytes;cleaningNodes-=nodes;--cleaningCount;}
        });
        watcher->setFuture(QtConcurrent::run([lease=std::move(lease)]()mutable{
            const bool removed=lease->cleanup();lease.reset();return removed;
        }));
    }
public:
    static constexpr quint64 quota=512ull*1024*1024;
    static constexpr int nodeQuota=10000;
    static DragLeases* instance(){
        static QPointer<DragLeases> manager;
        if(!manager)manager=new DragLeases(qApp);
        return manager;
    }
    explicit DragLeases(QObject*parent):QObject(parent){}
    std::shared_ptr<DragLease> begin(const QString&core){
        if(preparing||retained.size()+cleaningCount>=8)return {};
        quint64 used=cleaningBytes;int nodes=cleaningNodes;
        for(const auto&lease:retained){used+=lease->used;nodes+=lease->nodes;}
        if(used>=quota||nodes>=nodeQuota)return {};
        auto lease=std::make_shared<DragLease>(core);
        if(!lease->dir.isValid()||lease->exportIdentity().isEmpty())return {};
        lease->budget=quota-used;lease->nodeBudget=nodeQuota-nodes;
        preparing=true;return lease;
    }
    void finish(std::shared_ptr<DragLease> lease,bool accepted){
        preparing=false;
        if(!accepted){const auto bytes=lease->budget;const auto nodes=lease->nodeBudget;clean(std::move(lease),bytes,nodes);return;}
        retained.append(lease);
        // Temporary directories stay private and reachable beyond QDrag::exec.
        // Do not evict a successful export just to admit the next drag.
        QTimer::singleShot(std::chrono::minutes(30),this,[this,lease]()mutable{const auto bytes=lease->used;const auto nodes=lease->nodes;retained.removeOne(lease);clean(std::move(lease),bytes,nodes);});
    }
};
struct ArchiveDragItem { QString uri,name; bool directory=false; QString identity; };
// A private FUSE helper advertises ordinary file paths only after its mount
// is ready. It owns the mounted directory until the last consumer is done.
// No disk staging, global mount, persistent daemon, or GUI-thread waiting.
class ArchiveStreamLease final : public QObject {
    inline static int live=0;
    QTemporaryDir root;
    QLocalServer server;
    QPointer<QLocalSocket> peer;
    qint64 helperPid=0;
    QByteArray incoming;
    bool ready=false, decided=false, disconnected=false, counted=false;
    struct stat rootIdentity{},mountIdentity{};
    bool rootPinned=false,mountPinned=false;
    std::function<void(QString)> mounted;
    std::function<void()> unavailable;
    QString mountPath()const{return root.filePath("files");}
    QString controlPath()const{return root.filePath("control");}
    void removeEmpty() {
        // Only the helper removes a connected lease. While connected, this
        // pathname may be a live mount and must never be recursively removed.
        if((peer&&!disconnected)||ready||!root.isValid())return;
        server.close();
        auto cleanup=[mount=mountPath(),parent=root.path(),mountExpected=mountIdentity,
                      parentExpected=rootIdentity,hasMount=mountPinned,hasParent=rootPinned]{
            auto remove=[](const QString&path,const struct stat&expected){
                const auto bytes=QFile::encodeName(path);struct stat current{};
                if(::lstat(bytes.constData(),&current)==0&&S_ISDIR(current.st_mode)&&
                   current.st_dev==expected.st_dev&&current.st_ino==expected.st_ino)::rmdir(bytes.constData());
            };
            if(hasMount)remove(mount,mountExpected);
            if(hasParent)remove(parent,parentExpected);
        };
        // A helper may have died during FUSE initialization, so even a
        // pathname stat can transiently enter the kernel's disconnected
        // mount path. Keep that cleanup off the GUI thread.
        if(peer&&disconnected) (void)QtConcurrent::run(std::move(cleanup));
        else cleanup();
    }
    void fail(){
        if(decided)return;
        decided=true;
        auto cb=std::move(unavailable);mounted={};
        if(peer){peer->write("C",1);peer->flush();}
        else{removeEmpty();deleteLater();}
        if(cb)cb();
    }
    void readReady(){
        if(!peer)return;
        if(decided||ready){peer->readAll();return;}
        incoming+=peer->readAll();
        if(incoming.size()>6||!QByteArray("READY\n").startsWith(incoming)){fail();return;}
        if(incoming=="READY\n"){
            ready=true;
            auto cb=std::move(mounted);unavailable={};
            if(cb)cb(mountPath());
        }
    }
public:
    explicit ArchiveStreamLease(const QString&runtime):QObject(qApp),
        root(QDir(runtime).filePath("myfm-stream-XXXXXX")){
        root.setAutoRemove(false);
        rootPinned=root.isValid()&&::lstat(QFile::encodeName(root.path()).constData(),&rootIdentity)==0;
    }
    ~ArchiveStreamLease() override {
        // QLocalSocket destruction may emit disconnected. Teardown has
        // already handed accepted mounts to their own expiry watchdog.
        if(peer)peer->disconnect(this);
        server.disconnect(this);
        if(counted)--live;
        if(!ready&&(!peer||disconnected))removeEmpty();
    }
    static ArchiveStreamLease* begin(const QString&core,const QByteArray&payload,
            std::function<void(QString)> mounted,std::function<void()> unavailable){
        // Linux file receivers need real local paths, not imaginary archive
        // URLs. Unsupported installations keep the bounded export fallback.
        const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if(qEnvironmentVariableIsSet("MYFM_PRIVATE_DRAG_TEST")&&
           qEnvironmentVariableIsSet("MYFM_TEST_DISABLE_STREAM_DRAG"))return nullptr;
        if(live>=4||runtime.isEmpty()||!QFileInfo("/dev/fuse").exists()||
           QStandardPaths::findExecutable("fusermount3").isEmpty())return nullptr;
        auto*lease=new ArchiveStreamLease(runtime);
        if(!lease->rootPinned||::mkdir(QFile::encodeName(lease->mountPath()).constData(),0700)!=0){lease->deleteLater();return nullptr;}
        lease->mountPinned=::lstat(QFile::encodeName(lease->mountPath()).constData(),&lease->mountIdentity)==0;
        if(!lease->mountPinned||QFile::encodeName(lease->controlPath()).size()>=100){lease->deleteLater();return nullptr;}
        lease->mounted=std::move(mounted);lease->unavailable=std::move(unavailable);
        lease->server.setSocketOptions(QLocalServer::UserAccessOption);
        if(!lease->server.listen(lease->controlPath())){lease->deleteLater();return nullptr;}
        connect(&lease->server,&QLocalServer::newConnection,lease,[lease]{
            while(auto*socket=lease->server.nextPendingConnection()){
                struct ucred credential{};socklen_t size=sizeof(credential);
                if(lease->peer||::getsockopt(socket->socketDescriptor(),SOL_SOCKET,SO_PEERCRED,&credential,&size)!=0||
                   credential.uid!=::geteuid()||credential.pid!=lease->helperPid){socket->abort();socket->deleteLater();continue;}
                lease->peer=socket;socket->setParent(lease);
                lease->server.close();
                connect(socket,&QLocalSocket::readyRead,lease,[lease]{lease->readReady();});
                connect(socket,&QLocalSocket::disconnected,lease,[lease]{
                    lease->disconnected=true;
                    // A ready callback may currently be inside QDrag::exec.
                    // That callback will decide/delete the lease on return.
                    if(!lease->ready&&!lease->decided){lease->fail();}
                    if(lease->decided)lease->deleteLater();
                });
                lease->readReady();
                if(socket->state()==QLocalSocket::UnconnectedState&&!lease->disconnected){
                    lease->disconnected=true;
                    if(!lease->ready&&!lease->decided)lease->fail();
                    if(lease->decided)lease->deleteLater();
                }
            }
        });
        QProcess process;
        process.setProgram(core);
        process.setArguments({"archive-vfs",lease->mountPath(),QString::fromUtf8(payload),lease->controlPath()});
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
        if(!process.startDetached(&lease->helperPid)){lease->deleteLater();return nullptr;}
        ++live;lease->counted=true;
        // Missing optional build support or a helper that cannot connect
        // should not leave the drag spinning. Once connected, cancellation
        // is cooperative and the index can finish without a timeout race.
        QTimer::singleShot(2000,lease,[lease]{if(!lease->peer&&!lease->ready)lease->fail();});
        return lease;
    }
    void finish(bool accepted){
        if(decided)return;
        decided=true;mounted={};unavailable={};
        if(peer&&!disconnected){
            peer->write(accepted?"A":"C",1);peer->flush();
            // The helper's own watchdog handles accepted leases even after
            // MyFM exits; keep the control channel only to track quota.
        }else{
            if(!peer)removeEmpty();
            deleteLater();
        }
    }
};
class ArchiveDragJob final : public QObject {
    QString core;
    QList<ArchiveDragItem> items;
    QList<QUrl> urls;
    std::shared_ptr<DragLease> lease;
    QPointer<ArchiveStreamLease> stream;
    QByteArray payload;
    QProcess worker;
    bool cancelled=false,done=false;
    QString destinationIdentity;
    std::function<bool()> stillHeld;
    std::function<Qt::DropAction(const QList<QUrl>&)> deliver;
    std::function<void(QString)> failed;
    void finish(QString error={}){
        if(std::exchange(done,true))return;
        if(!error.isEmpty()&&!cancelled&&failed)failed(error);
        const bool accepted=!cancelled&&error.isEmpty()&&stillHeld&&stillHeld()
            &&deliver&&deliver(urls)!=Qt::IgnoreAction;
        if(stream){stream->finish(accepted);stream.clear();}
        if(lease)DragLeases::instance()->finish(std::move(lease),accepted);
        deleteLater();
    }
    void runGroup(){
        if(cancelled||!stillHeld||!stillHeld()){cancelled=true;finish();return;}
        destinationIdentity=lease->exportIdentity();
        const auto rows=QJsonDocument::fromJson(payload).array();
        if(destinationIdentity.isEmpty()||rows.size()!=items.size()){finish("Archive export selection or directory changed");return;}
        QStringList args{"archive-export-group",lease->dir.path(),QString::number(lease->budget),
            QString::number(lease->nodeBudget),destinationIdentity};
        for(const auto&row:rows)args<<QString::fromUtf8(QJsonDocument(row.toObject()).toJson(QJsonDocument::Compact));
        worker.start(core,args);
    }
    void fallback(){
        stream.clear();
        if(cancelled||!stillHeld||!stillHeld()){cancelled=true;finish();return;}
        lease=DragLeases::instance()->begin(core);
        if(!lease){finish("Archive drag storage is busy or full; use Extract for large transfers");return;}
        runGroup();
    }
public:
    ArchiveDragJob(QString program,QList<ArchiveDragItem> exports,QByteArray metadata,
        std::function<bool()> held,std::function<Qt::DropAction(const QList<QUrl>&)> drop,
        std::function<void(QString)> error)
        :QObject(qApp),core(std::move(program)),items(std::move(exports)),payload(std::move(metadata)),
         stillHeld(std::move(held)),deliver(std::move(drop)),failed(std::move(error)){
        connect(&worker,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
            auto output=worker.readAllStandardOutput().simplified().split(' ');
            auto error=QString::fromUtf8(worker.readAllStandardError()).trimmed();
            if(cancelled){finish();return;}
            if(code||status!=QProcess::NormalExit){finish(error.isEmpty()?QStringLiteral("Archive drag export failed"):error);return;}
            bool bytesOk=false,nodesOk=false;
            const auto bytes=output.value(0).toULongLong(&bytesOk);
            const auto nodes=output.value(1).toInt(&nodesOk);
            if(!lease||output.size()!=2||!bytesOk||!nodesOk||nodes<=0||bytes>lease->budget||nodes>lease->nodeBudget||
               lease->exportIdentity()!=destinationIdentity){
                finish("Invalid archive export result");return;
            }
            // All paths must be real, exact-type exports below the pinned
            // root. No partial selection is ever supplied to native DnD.
            QSet<QString> expectedNames;
            for(const auto&item:items){
                const auto native=QFile::encodeName(item.name);struct stat st{};
                if(item.name.isEmpty()||item.name=="."||item.name==".."||item.name.contains('/')||
                   item.name.contains(QChar(0))||QFile::decodeName(native)!=item.name||
                   ::fstatat(lease->root,native.constData(),&st,AT_SYMLINK_NOFOLLOW)!=0||st.st_uid!=::geteuid()||
                   (item.directory?!S_ISDIR(st.st_mode):!S_ISREG(st.st_mode))){
                    finish("Archive export changed before drag");return;
                }
                expectedNames.insert(item.name);urls.append(QUrl::fromLocalFile(lease->dir.filePath(item.name)));
            }
            const auto entries=QDir(lease->dir.path()).entryList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System);
            const QSet<QString> actualNames(entries.cbegin(),entries.cend());
            if(actualNames!=expectedNames||lease->exportIdentity()!=destinationIdentity){finish("Archive export directory changed before drag");return;}
            lease->used=bytes;lease->nodes=nodes;finish();
        });
        connect(&worker,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if(error==QProcess::FailedToStart)finish(worker.errorString());
        });
    }
    ~ArchiveDragJob() override {
        // QProcess destruction may synchronously finish a still-running
        // child. Its captured callbacks are members destroyed before the
        // worker, so disconnect while every member is still alive. The
        // worker destructor still retires the process before lease cleanup.
        worker.disconnect(this);
        if(stream)stream->finish(false);
    }
    void start(){
        const auto owner=QPointer<ArchiveDragJob>(this);
        // The optional native index explicitly rejects nested archives.
        // Do not spawn a streaming helper or create an empty mount for a
        // format already known to require bounded export.
        if(std::any_of(items.cbegin(),items.cend(),[](const ArchiveDragItem&item){return item.uri.count(QStringLiteral("!/"))>1;})){
            fallback();return;
        }
        stream=ArchiveStreamLease::begin(core,payload,
            [owner](QString mount){if(!owner)return;for(const auto&item:owner->items)
                owner->urls.append(QUrl::fromLocalFile(QDir(mount).filePath(item.name)));
                owner->finish();},
            [owner]{if(owner)owner->fallback();});
        if(!stream)fallback();
    }
    void cancel(){
        if(done)return;
        cancelled=true;
        if(worker.state()!=QProcess::NotRunning){
            // Let libarchive unwind its staged tree on cooperative
            // SIGTERM; a stuck private child is still bounded.
            worker.terminate();
            QTimer::singleShot(5000,this,[this]{if(cancelled&&worker.state()!=QProcess::NotRunning)worker.kill();});
        }else finish();
    }
};
