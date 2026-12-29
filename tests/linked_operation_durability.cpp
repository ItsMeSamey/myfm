#define MYFM_LINKED_WIRE_FIXTURE
// Actual checked file-sync evidence and owned directory barrier faults.
// This interposition is test-only; every ordinary observed sync calls the
// real kernel syscall, not a fake successful persistence operation.
#define MYFM_LINKED_OPERATION_TEST
#include "../ui/retained_linked_browse.hpp"
#include <cassert>
#include <atomic>
#include <array>
#include <cstdio>
#include <limits.h>
#include <barrier>
#include <thread>
#include <sys/syscall.h>
using namespace RetainedLinkedBrowse;
static std::atomic_int regularSyncs{0};static std::atomic_bool observe{false},failFileSync{false};
static QByteArray watchedDirectory;
extern "C" int fdatasync(int fd){
    struct stat m{};
    if(observe.load()&&::fstat(fd,&m)==0&&S_ISREG(m.st_mode)){
        char proc[64],name[PATH_MAX+1];std::snprintf(proc,sizeof(proc),"/proc/self/fd/%d",fd);
        const auto count=::readlink(proc,name,sizeof(name)-1);
        if(count>0){const QByteArray path(name,int(count));
            // Count and optionally fail only the actual state temporary file.
            // Never touch unrelated lock or directory syncs.
            if(path.startsWith(watchedDirectory+"/.myfm-linked-op-")){
                ++regularSyncs;if(failFileSync.exchange(false)){errno=EIO;return -1;}
            }}
    }
    return int(::syscall(SYS_fdatasync,fd));
}
static QJsonObject saved(const QString&path){QFile file(path);assert(file.open(QIODevice::ReadOnly));return QJsonDocument::fromJson(file.readAll()).object();}
int main(int argc,char**argv){
    QCoreApplication app(argc,argv);assert(argc==2||argc==3||argc==4);
    if(argc==4){
        assert(QByteArray(argv[2])=="--owned-allocate-child");QDir root(QString::fromLocal8Bit(argv[1]));const auto path=QString::fromLocal8Bit(argv[3]);
        struct stat m{};const auto native=QFile::encodeName(root.absolutePath());assert(::lstat(native.constData(),&m)==0&&S_ISDIR(m.st_mode)&&m.st_uid==::geteuid()&&(m.st_mode&077)==0);
        assert(QFileInfo(path).absolutePath().startsWith(root.absolutePath()+"/")&&QFileInfo(root.filePath("owned-allocation-marker")).isFile());
        const auto result=allocateOperation(path);const auto bytes=QJsonDocument(result).toJson(QJsonDocument::Compact);assert(std::fwrite(bytes.constData(),1,size_t(bytes.size()),stdout)==size_t(bytes.size()));return 0;
    }
    QTemporaryDir own(QString::fromLocal8Bit(argv[1])+"/linked-operation-owned-XXXXXX");assert(own.isValid());
    const auto path=own.filePath("a/b/operation.json");watchedDirectory=QFile::encodeName(QFileInfo(path).absolutePath());int directories=0;
    auto actual=[&](int fd){struct stat m{};assert(::fstat(fd,&m)==0&&S_ISDIR(m.st_mode));++directories;return OperationDurability::sync(fd);};
    if(argc==3){
        // Actual EIO from the temporary state file must refuse admission,
        // for both the initial state and a previously admitted sequence.
        assert(QByteArray(argv[2])=="--owned-file-sync-fault");observe=true;failFileSync=true;bool failed=false;
        try{allocateOperationForOwnedTest(path,actual);}catch(const Error&){failed=true;}observe=false;
        assert(failed&&regularSyncs==1&&!failFileSync&&!QFileInfo::exists(path)&&directories==2);
        assert(QDir(QFileInfo(path).absolutePath()).entryList({".myfm-linked-op-*"},QDir::Files|QDir::Hidden).isEmpty());
        const auto first=allocateOperation(path);assert(first.value("sequence")==1);const auto old=saved(path);
        regularSyncs=0;directories=0;observe=true;failFileSync=true;failed=false;
        try{allocateOperationForOwnedTest(path,actual);}catch(const Error&){failed=true;}observe=false;
        assert(failed&&regularSyncs==1&&!failFileSync&&directories==0&&saved(path)==old);
        assert(QDir(QFileInfo(path).absolutePath()).entryList({".myfm-linked-op-*"},QDir::Files|QDir::Hidden).isEmpty());
        const auto second=allocateOperation(path);assert(second.value("namespace")==first.value("namespace")&&second.value("sequence")==2);
        fprintf(stderr,"OWNED_CHECKED_FILE_SYNC_FAULT operation_returned=0 two actual EIO denials; original state preserved; next explicit allocation sequence2\n");return 0;
    }
    observe=true;auto first=allocateOperationForOwnedTest(path,actual);observe=false;
    assert(first.value("sequence")==1&&directories==3&&regularSyncs==1); // a, b creation parents + final state entry.
    const auto ns=first.value("namespace");assert(saved(path).value("namespace")==ns&&saved(path).value("sequence")=="1");
    directories=0;regularSyncs=0;observe=true;auto second=allocateOperationForOwnedTest(path,actual);observe=false;
    assert(second.value("namespace")==ns&&second.value("sequence")==2&&directories==1&&regularSyncs==1);
    // Real checked atomic replacement completed before the injected final
    // parent barrier failure. No operation receipt is returned or rolled back.
    bool refused=false;int faultCalls=0;
    try{allocateOperationForOwnedTest(path,[&](int fd){struct stat m{};assert(::fstat(fd,&m)==0&&S_ISDIR(m.st_mode));++faultCalls;return false;});}
    catch(const Error&){refused=true;}
    assert(refused&&faultCalls==1&&saved(path).value("sequence")=="3");
    directories=0;auto next=allocateOperationForOwnedTest(path,actual);assert(next.value("namespace")==ns&&next.value("sequence")==4&&directories==1);
    // GUI/CLI independent owners share one actual lock and observation after
    // acquiring it; neither creates a replacement namespace.
    std::barrier together(2);std::array<QJsonObject,2> results;std::array<bool,2> failures{};
    std::thread a([&]{together.arrive_and_wait();try{results[0]=allocateOperation(path);}catch(...){failures[0]=true;}}),
                b([&]{together.arrive_and_wait();try{results[1]=allocateOperation(path);}catch(...){failures[1]=true;}});
    a.join();b.join();assert(!failures[0]&&!failures[1]);
    std::array<qint64,2> seq{results[0].value("sequence").toInteger(),results[1].value("sequence").toInteger()};std::sort(seq.begin(),seq.end());
    assert((seq==std::array<qint64,2>{5,6})&&results[0].value("namespace")==ns&&results[1].value("namespace")==ns&&saved(path).value("sequence")=="6");
    QFile marker(own.filePath("owned-allocation-marker"));assert(marker.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&marker.write("owned")==5);marker.close();
    QProcess one,two;for(auto*child:{&one,&two}){child->setProgram(QCoreApplication::applicationFilePath());child->setArguments({own.path(),"--owned-allocate-child",path});child->start();}
    std::array<qint64,2> children{};int i=0;for(auto*child:{&one,&two}){assert(child->waitForFinished(5000)&&child->exitStatus()==QProcess::NormalExit&&child->exitCode()==0);auto receipt=QJsonDocument::fromJson(child->readAllStandardOutput()).object();assert(receipt.value("namespace")==ns);children[i++]=receipt.value("sequence").toInteger();}
    std::sort(children.begin(),children.end());assert((children==std::array<qint64,2>{7,8})&&saved(path).value("sequence")=="8");
    const auto foreign=own.filePath("foreign");QFile original(foreign);assert(original.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&original.write("preserve")==8);original.close();
    const auto alias=own.filePath("alias.json");assert(::symlink(QFile::encodeName(foreign).constData(),QFile::encodeName(alias).constData())==0);refused=false;
    try{allocateOperation(alias);}catch(const Error&){refused=true;}assert(refused&&QFileInfo(alias).isSymLink());assert(original.open(QIODevice::ReadOnly)&&original.readAll()=="preserve");original.close();
    const auto namedDirectory=own.filePath("replaceable"),moved=own.filePath("original-dir");assert(QDir().mkdir(namedDirectory));const auto movedState=namedDirectory+"/state.json";refused=false;
    try{allocateOperationForOwnedTest(movedState,[&](int directory){assert(QDir().rename(namedDirectory,moved)&&QDir().mkdir(namedDirectory));return OperationDurability::sync(directory);});}catch(const Error&){refused=true;}
    assert(refused&&!QFileInfo::exists(movedState)&&saved(moved+"/state.json").value("sequence")=="1");
    fprintf(stderr,"LINKED_OPERATION_DURABILITY_PASS one checked file sync; initial ancestor barriers; one parent barrier per operation; fault no receipt/no sequence reuse; shared thread/process lock; symlink and directory replacement denied\n");
}
