#pragma once
#include "retained_linked_browse.hpp"
#include "typed_linked_listing.hpp"
#include "local_linked_copy_stage.hpp"
#include <atomic>
#include <QElapsedTimer>
#include <memory>
#include <variant>

namespace RetainedLinkedBrowse {
struct LocalCopyItem{DirectoryReceipt parent;Entry expected;};
struct LocalCopyBatchResult{QList<CopyReceipt> committed;QString error;bool sourceUsable=true,selectionUsable=true,cancelledKnown=false;};
using LocalCopyProgress=std::function<void(qsizetype,quint64,quint64)>;

// GUI-owned facade for one retained catalog/export in one pane. The worker
// owns its native session for the entire lifetime; retirement never waits on GUI.
// A list/Stat completion must be accepted into the original matching pane's
// model or staging cache before the caller queues the exact consumption ACK.
// Navigation generation is presentation scope, not source handle authority.
class Pane final {
    struct Shared {
        std::shared_ptr<LinkedDevices::ListingRead> alive=std::make_shared<LinkedDevices::ListingRead>();
        std::unique_ptr<Client> client; // worker thread only
    };
    std::shared_ptr<Shared> state=std::make_shared<Shared>();
    QThread *thread=new QThread;
    QObject *worker=new QObject,*relay=new QObject;
    QThread *gui=QThread::currentThread();
public:
    template<class T> using Result=std::variant<T,QString>;
    template<class T> using Done=std::function<void(Result<T>)>;
    Pane(){worker->moveToThread(thread);
        QObject::connect(thread,&QThread::finished,worker,&QObject::deleteLater);
        QObject::connect(thread,&QThread::finished,relay,&QObject::deleteLater);
        QObject::connect(thread,&QThread::finished,thread,&QObject::deleteLater);
        thread->start();
    }
    Pane(const Pane&)=delete;Pane&operator=(const Pane&)=delete;
    ~Pane(){retire();}
    bool available()const{return state->alive->admitted();}
    void retire(){
        Q_ASSERT(gui==QThread::currentThread());if(!state->alive->cancel())return;
        auto shared=state;auto *ownedThread=thread;
        QMetaObject::invokeMethod(worker,[shared,ownedThread]{
            // Client::close reports local closure only; destruction/EOF after
            // an uncertain in-flight request never claims remote worker join.
            if(shared->client){shared->client->close();shared->client.reset();}ownedThread->quit();
        },Qt::QueuedConnection);
    }
private:
    template<class T,class Work>void submit(Work work,Done<T> done,bool terminal=false){
        Q_ASSERT(gui==QThread::currentThread());if(!state->alive->admitted()){if(terminal&&done)done(QStringLiteral("Original linked source unavailable"));return;}
        auto shared=state;auto *delivery=relay;
        QMetaObject::invokeMethod(worker,[shared,delivery,work=std::move(work),done=std::move(done),terminal]()mutable{
            Admission admitted;admitted.owners.append(shared->alive);
            if(!admitted()&&!terminal)return;
            Result<T> result=QStringLiteral("Original linked source unavailable");
            try{if(admitted()){if(!shared->client)shared->client=std::make_unique<Client>();result=work(*shared->client,admitted);}}
            catch(const Error&e){result=e.message;}catch(...){result=QStringLiteral("Linked browse failed unexpectedly");}
            // The delivery QObject lives until this worker retires. User UI
            // receiver checks its own QPointer/tab/generation on the GUI thread.
            QMetaObject::invokeMethod(delivery,[shared,result=std::move(result),done=std::move(done),terminal]()mutable{
                if((terminal||shared->alive->admitted())&&done)done(std::move(result));
            },Qt::QueuedConnection);
        },Qt::QueuedConnection);
    }
public:
    void wakePeer(QString device,Done<WakeReceipt> done){submit<WakeReceipt>([device=std::move(device)](Client&c,const Admission&a){return c.wakePeer(device,a);},std::move(done));}
    void catalog(Done<Catalog> done){submit<Catalog>([](Client&c,const Admission&a){return c.catalog(a);},std::move(done));}
#ifdef MYFM_LINKED_PANE_TEST
    void ownedCatalog(QString program,QStringList args,Done<Catalog> done){submit<Catalog>([program=std::move(program),args=std::move(args)](Client&c,const Admission&a){return c.catalog(a,program,args);},std::move(done));}
#endif

    void open(Identity identity,QString operationState,Done<DirectoryReceipt> done){submit<DirectoryReceipt>([identity=std::move(identity),operationState=std::move(operationState)](Client&c,const Admission&a){return c.open(identity,[&]{return allocateOperation(operationState);},a);},std::move(done));}
    void list(DirectoryReceipt directory,QString cursor,Done<Page> done){submit<Page>([directory=std::move(directory),cursor=std::move(cursor)](Client&c,const Admission&a){return c.list(directory,cursor,a);},std::move(done));}
    void consumePage(quint64 request,Done<bool> done){submit<bool>([request](Client&c,const Admission&a){c.acknowledge(request,a);return true;},std::move(done));}
    // Project the complete, acknowledged snapshot on this pane's existing
    // worker. Alias collisions can span pages, so never authorize partial rows.
    void projectDirectory(QString route,std::shared_ptr<const TypedLinkedListing::PageAccumulator> pages,
                          std::shared_ptr<LinkedDevices::ListingRead> read,Done<TypedLinkedListing::Listing> done){
        submit<TypedLinkedListing::Listing>([route=std::move(route),pages=std::move(pages),read=std::move(read)](Client&,const Admission& alive){
            Admission admitted=alive;admitted.owners.append(read);
            return TypedLinkedListing::page(route,pages->snapshot(),admitted);
        },std::move(done));
    }
    void stat(DirectoryReceipt parent,QString handle,Done<StatReceipt> done){submit<StatReceipt>([parent=std::move(parent),handle=std::move(handle)](Client&c,const Admission&a){return c.stat(parent,handle,a);},std::move(done));}
    void consumeStat(quint64 request,Done<bool> done){submit<bool>([request](Client&c,const Admission&a){c.acknowledgeStat(request,a);return true;},std::move(done));}
    // The entire explicit group is one worker turn. No list/Stat or another
    // clipboard transfer interleaves the original OpenCopy/Read/Finish/Close.
    void copyLocal(QList<LocalCopyItem> items,QJsonObject destination,QString core,
                   std::shared_ptr<LinkedDevices::ListingRead> cancelled,LocalCopyProgress progress,Done<LocalCopyBatchResult> done){
        auto *delivery=relay;
        submit<LocalCopyBatchResult>([items=std::move(items),destination=std::move(destination),core=std::move(core),cancelled,progress=std::move(progress),delivery](Client&client,const Admission&alive){
            LocalCopyBatchResult out;
            Admission admit=alive;admit.owners.append(cancelled);
            for(const auto&item:items)if(!client.matchesAdmittedFile(item.parent,item.expected)){out.selectionUsable=false;out.error="Original linked selection changed";return out;}
            for(qsizetype i=0;i<items.size();++i){
                if(!admit()){out.cancelledKnown=alive()&&!cancelled->admitted();out.error=out.cancelledKnown?"Linked copy cancelled":"Original linked source unavailable";return out;}
                const auto &item=items[i];bool sourceEntered=false;
                try{
                    QElapsedTimer progressClock;progressClock.start();
                    auto report=[delivery,progress,i,&progressClock](quint64 n,quint64 total){if(progress&&(n==total||progressClock.elapsed()>=100)){progressClock.restart();QMetaObject::invokeMethod(delivery,[progress,i,n,total]{progress(i,n,total);},Qt::QueuedConnection);}};
                    // Exact destination admission happens before any source Open.
                    LocalCopyStage stage(core,destination,item.expected.name,report,admit);
                    if(!admit()){out.error="Linked copy cancelled";return out;}
                    sourceEntered=true;auto receipt=client.copyFile(item.parent,item.expected.handle,stage.sink(admit),admit);
                    out.committed.append(receipt);
                    if(!receipt.sourceCleanupConfirmed||!receipt.localJournalSettled){out.sourceUsable=false;out.error="Local file committed; original linked cleanup unconfirmed. Inspect the destination before retrying.";return out;}
                    if(progress)QMetaObject::invokeMethod(delivery,[progress,i]{progress(i+1,0,0);},Qt::QueuedConnection);
                }catch(const Error&e){out.sourceUsable=!sourceEntered;out.error=e.message;return out;}
                catch(...){out.sourceUsable=!sourceEntered;out.error="Linked copy outcome unconfirmed";return out;}
            }
            return out;
        },std::move(done),true);
    }
    void child(DirectoryReceipt parent,QString handle,Done<DirectoryReceipt> done){submit<DirectoryReceipt>([parent=std::move(parent),handle=std::move(handle)](Client&c,const Admission&){return c.child(parent,handle);},std::move(done));}
};
}
