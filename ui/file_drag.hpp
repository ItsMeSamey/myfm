#pragma once
#include <QtWidgets>
#include <QtConcurrent>
#include <functional>
#include <chrono>
#include <memory>
#include <utility>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

// QListView's static icon layout must still support a real native drag.
// Blank-space presses remain entirely with QListView's native rubber-band.
class FileGrid final : public QListView {
    QPersistentModelIndex anchor;
    QItemSelection previous;
    QPoint origin;
    bool tracking=false, consumed=false;
public:
    std::function<void()> beginFileDrag, cancelPreparation;
    static constexpr auto localMarker="application/x-myfm-local-drag";
    static constexpr auto archiveMarker="application/x-myfm-archive-copy";
    explicit FileGrid(QWidget *parent=nullptr):QListView(parent){}
    bool heldDrag() const { return consumed && (QApplication::mouseButtons() & Qt::LeftButton); }
    Qt::DropAction exportUrls(const QList<QUrl>&urls,bool archive,const QByteArray&archiveItems={}) {
        if(urls.isEmpty()||!heldDrag()) return Qt::IgnoreAction;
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
protected:
    void mousePressEvent(QMouseEvent *event) override {
        if(event->button()==Qt::LeftButton){
            if(cancelPreparation)cancelPreparation();
            consumed=false;tracking=false;previous.clear();anchor=QPersistentModelIndex();
            const auto hit=indexAt(event->position().toPoint());
            if(hit.isValid() && (model()->flags(hit)&Qt::ItemIsDragEnabled)){
                anchor=hit;origin=event->position().toPoint();tracking=true;
                if(selectionModel()->isSelected(hit)&&event->modifiers()==Qt::NoModifier)
                    previous=selectionModel()->selection();
            }
        }
        QListView::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if(consumed){
            if(event->buttons()&Qt::LeftButton){event->accept();return;}
            // Native QDrag may consume the physical release itself. Resume
            // hover immediately on the next unpressed move.
            consumed=false;
            if(cancelPreparation)cancelPreparation();
        }
        if(tracking && (event->buttons()&Qt::LeftButton)){
            if(!anchor.isValid()){tracking=false;return;}
            if((event->position().toPoint()-origin).manhattanLength()<QApplication::startDragDistance()){
                event->accept();return;
            }
            tracking=false;consumed=true;
            if(!previous.isEmpty())selectionModel()->select(previous,QItemSelectionModel::ClearAndSelect);
            previous.clear();
            if(!selectionModel()->isSelected(anchor))
                selectionModel()->select(anchor,QItemSelectionModel::Select);
            setState(QAbstractItemView::NoState);
            event->accept();
            if(beginFileDrag)beginFileDrag();
            return;
        }
        QListView::mouseMoveEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        if(event->button()==Qt::LeftButton){
            tracking=false;anchor=QPersistentModelIndex();previous.clear();
            if(std::exchange(consumed,false)){
                if(cancelPreparation)cancelPreparation();
                setState(QAbstractItemView::NoState);
                event->accept();return;
            }
        }
        QListView::mouseReleaseEvent(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        if(event->key()==Qt::Key_Escape&&consumed){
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
    QTemporaryDir dir{QDir(QDir::tempPath()).filePath("myfm-drag-XXXXXX")};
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
        if(!lease->dir.isValid()||lease->root<0)return {};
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
class ArchiveDragJob final : public QObject {
    QString core;
    QList<ArchiveDragItem> items;
    QList<QUrl> urls;
    std::shared_ptr<DragLease> lease;
    QProcess worker;
    int next=0;
    bool cancelled=false,done=false;
    std::function<bool()> stillHeld;
    std::function<Qt::DropAction(const QList<QUrl>&)> deliver;
    std::function<void(QString)> failed;
    void finish(QString error={}){
        if(std::exchange(done,true))return;
        if(!error.isEmpty()&&!cancelled&&failed)failed(error);
        const bool accepted=!cancelled&&error.isEmpty()&&stillHeld&&stillHeld()
            &&deliver&&deliver(urls)!=Qt::IgnoreAction;
        DragLeases::instance()->finish(std::move(lease),accepted);
        deleteLater();
    }
    void runNext(){
        if(cancelled||!stillHeld||!stillHeld()){cancelled=true;finish();return;}
        if(next==items.size()){finish();return;}
        const auto&item=items.at(next);
        const auto dest=lease->dir.filePath(item.name);
        worker.start(core,{"archive-export",item.uri,dest,item.directory?"directory":"file",
            QString::number(lease->budget-lease->used),QString::number(lease->nodeBudget-lease->nodes),item.identity});
    }
public:
    ArchiveDragJob(QString program,QList<ArchiveDragItem> exports,std::shared_ptr<DragLease> storage,
        std::function<bool()> held,std::function<Qt::DropAction(const QList<QUrl>&)> drop,
        std::function<void(QString)> error)
        :QObject(qApp),core(std::move(program)),items(std::move(exports)),lease(std::move(storage)),
         stillHeld(std::move(held)),deliver(std::move(drop)),failed(std::move(error)){
        connect(&worker,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
            auto output=worker.readAllStandardOutput().simplified().split(' ');
            auto error=QString::fromUtf8(worker.readAllStandardError()).trimmed();
            if(cancelled){finish();return;}
            if(code||status!=QProcess::NormalExit){finish(error.isEmpty()?QStringLiteral("Archive drag export failed"):error);return;}
            bool bytesOk=false,nodesOk=false;
            const auto bytes=output.value(0).toULongLong(&bytesOk);
            const auto nodes=output.value(1).toInt(&nodesOk);
            if(output.size()!=2||!bytesOk||!nodesOk||nodes<=0||bytes>lease->budget-lease->used||nodes>lease->nodeBudget-lease->nodes){
                finish("Invalid archive export result");return;
            }
            lease->used+=bytes;lease->nodes+=nodes;
            urls.append(QUrl::fromLocalFile(lease->dir.filePath(items.at(next++).name)));
            runNext();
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
    }
    void start(){runNext();}
    void cancel(){
        if(done)return;
        cancelled=true;
        if(worker.state()!=QProcess::NotRunning)worker.kill();
        else finish();
    }
};
