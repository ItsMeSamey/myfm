#include "../ui/linked_devices.hpp"
#include "../ui/device_mutation_task.hpp"
#include "../ui/open_with.hpp"
#include <cassert>
#include <thread>
#include <unistd.h>
extern "C" std::size_t owned_copy_name_candidate(const uint8_t*,std::size_t,uint8_t,uint32_t,uint8_t*,std::size_t);
static int count(const QString&op){QFile f("/fixture/peer.jsonl");if(!f.open(QIODevice::ReadOnly))return 0;int n=0;while(!f.atEnd())n+=QJsonDocument::fromJson(f.readLine()).object()["op"]==op;return n;}
static void writeExact(const QString&path,const QByteArray&bytes){
 QFile f(path);assert(f.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&f.write(bytes)==bytes.size());f.close();
}
static bool until(const std::function<bool()>&ready,int limit=8000){
 QElapsedTimer t;t.start();while(!ready()&&t.elapsed()<limit){QCoreApplication::processEvents();QThread::msleep(1);}return ready();
}
static int actualHandler(const QStringList&args){
 assert(args.size()==3&&args[1]=="--preview-handler");const QFileInfo path(args[2]);
 assert(path.isFile()&&!path.isSymLink()&&path.fileName()=="seed.bin"&&path.absolutePath().startsWith("/fixture/paired-preview-"));
 QFile f(path.absoluteFilePath());assert(f.open(QIODevice::ReadOnly));
 const auto bytes=f.readAll();assert(bytes==QByteArray("owned\0seed\xff",11));
 const auto receipt="/fixture/receipts/"+path.dir().dirName();
 QSaveFile out(receipt);assert(out.open(QIODevice::WriteOnly)&&out.write(bytes)==bytes.size()&&out.commit());
 return 0;
}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);using namespace LinkedDevices;
 if(app.arguments().size()>1)return actualHandler(app.arguments());
 // Exactly one terminal admission wins, including when the actual cancel and
 // launch owner contend concurrently. Existing per-call cancellation remains.
 {ListingRead cancelFirst;assert(cancelFirst.cancel()&&!cancelFirst.beginTerminalLaunch());
  ListingRead launchFirst;assert(launchFirst.beginTerminalLaunch()&&!launchFirst.cancel()&&!launchFirst.beginTerminalLaunch());
  for(int trial=0;trial<8;++trial){
   ListingRead read;QSemaphore ready,go;bool cancelled=false,launched=false;
   std::thread cancel([&]{ready.release();go.acquire();cancelled=read.cancel();});
   std::thread launch([&]{ready.release();go.acquire();launched=read.beginTerminalLaunch();});
   ready.acquire(2);go.release(2);cancel.join();launch.join();
   assert(cancelled!=launched&&read.admitted()==launched);
  }
  puts("NATIVE_REMOTE_PREVIEW_CANCEL_LAUNCH_LINEARIZATION_PASS");}
 setCopyNamePlanner(owned_copy_name_candidate);
 qputenv("MYFM_FIXTURE_REVIEW_MODE","gui-broad");
 auto route=sharedRoot+"Fixture/Shared";
 auto id=QString(64,'a')+"_"+QString(64,'b')+".shared";
 auto folder=list(route,Folder{id,true},std::make_shared<ListingRead>(),true);
 assert(folder.error.isEmpty()&&folder.names.contains("seed.bin"));
 auto seed=child(route,"seed.bin");
 auto sourceId=folder.ids.value(seed); assert(!sourceId.isEmpty());
 // Genuine native private open bytes, no remote mutation, stale/cancelled
 // selections do not make a local destination file.
 QTemporaryDir preview("/fixture/preview-XXXXXX");assert(preview.isValid());
 const auto reads=count("read");
 auto stopped=std::make_shared<ListingRead>();assert(stopped->cancel());
 assert(!previewFile(seed,sourceId,preview.path(),stopped).isEmpty()&&count("read")==reads);
 assert(!previewFile(seed,sourceId+"-changed",preview.path(),std::make_shared<ListingRead>()).isEmpty()&&count("read")==reads);
 assert(QDir(preview.path()).entryList(QDir::AllEntries|QDir::NoDotAndDotDot).isEmpty());
 assert(previewFile(seed,sourceId,preview.path(),std::make_shared<ListingRead>()).isEmpty());
 QFile previewed(preview.filePath("seed.bin"));assert(previewed.open(QIODevice::ReadOnly)&&previewed.readAll()==QByteArray("owned\0seed\xff",11));
 assert(count("read")==reads+1&&count("create")==0&&count("write")==0&&count("delete")==0);
 assert(!previewFile(seed,sourceId,preview.path(),std::make_shared<ListingRead>()).isEmpty()&&count("read")==reads+1);
 puts("NATIVE_BROAD_PRIVATE_PREVIEW_EXACT_READ_STALE_CANCEL_NO_MUTATION");
 // Two genuine private native reads and two real GIO launches use the
 // exact product executor while the one-slot global pool is blocked.
 const QString dataDir="/fixture/preview-data",configDir="/fixture/preview-config";
 assert(QDir().mkpath(dataDir+"/applications")&&QDir().mkpath(configDir)&&QDir().mkdir("/fixture/receipts"));
 qputenv("XDG_DATA_HOME",dataDir.toUtf8());qputenv("XDG_CONFIG_HOME",configDir.toUtf8());
 qputenv("XDG_DATA_DIRS","/fixture/no-system-data");qputenv("XDG_CONFIG_DIRS","/fixture/no-system-config");
 assert(::symlink("/usr/share/mime",QFile::encodeName(dataDir+"/mime").constData())==0);
 writeExact(dataDir+"/applications/preview.desktop","[Desktop Entry]\nType=Application\nName=Owned preview fixture\nExec=/inputs/fixture --preview-handler %F\nMimeType=application/octet-stream;\n");
 writeExact(dataDir+"/applications/mimeinfo.cache","[MIME Cache]\napplication/octet-stream=preview.desktop;\n");
 writeExact(configDir+"/mimeapps.list","[Default Applications]\napplication/octet-stream=preview.desktop;\n");
 auto *global=QThreadPool::globalInstance();const int oldThreads=global->maxThreadCount();
 assert(DeviceMutationTask::previewWorkers(false)==global&&DeviceMutationTask::previewWorkers(true)==DeviceMutationTask::workers());
 global->setMaxThreadCount(1);QSemaphore globalEntered,globalRelease,readEntered,readRelease;
 auto blocker=QtConcurrent::run(global,[&]{globalEntered.release();globalRelease.acquire();});
 assert(globalEntered.tryAcquire(1,3000));
 QTemporaryDir first("/fixture/paired-preview-XXXXXX"),second("/fixture/paired-preview-XXXXXX");
 assert(first.isValid()&&second.isValid()&&first.path()!=second.path());
 const auto pairedReads=count("read");
 QList<QString> launched;int errors=0;QObject callbacks;
 for(const auto &directory:{first.path(),second.path()}){
  auto read=std::make_shared<ListingRead>();auto *transfer=new QFutureWatcher<QString>(&callbacks);
  QObject::connect(transfer,&QFutureWatcherBase::finished,&callbacks,[&,transfer,read,directory]{
   const auto e=transfer->result();transfer->deleteLater();if(!e.isEmpty()){++errors;return;}
   auto *launch=new QFutureWatcher<DesktopApps::OpenResult>(&callbacks);
   QObject::connect(launch,&QFutureWatcherBase::finished,&callbacks,[&,launch,directory]{
    const auto r=launch->result();launch->deleteLater();if(!r.error.isEmpty()||!r.missing.isEmpty()){++errors;return;}
    launched.append(directory);
   });
   // The completed transfer already returned; never wait within its worker.
   launch->setFuture(QtConcurrent::run(DeviceMutationTask::previewWorkers(true),[read,directory]{
    assert(read->beginTerminalLaunch());return DesktopApps::openDefaults({directory+"/seed.bin"});
   }));
  });
  transfer->setFuture(QtConcurrent::run(DeviceMutationTask::workers(),[&,read,directory]{
   readEntered.release();readRelease.acquire();return previewFile(seed,sourceId,directory,read);
  }));
 }
 assert(readEntered.tryAcquire(2,3000));readRelease.release(2);
 const auto receipt=[&](const QTemporaryDir&dir){
  QFile f("/fixture/receipts/"+QFileInfo(dir.path()).fileName());return f.open(QIODevice::ReadOnly)&&f.readAll()==QByteArray("owned\0seed\xff",11);
 };
 assert(until([&]{return errors|| (launched.size()==2&&receipt(first)&&receipt(second));}));
 assert(!errors&&launched.size()==2&&receipt(first)&&receipt(second)&&!blocker.isFinished());
 assert(count("read")==pairedReads+2&&count("create")==0&&count("write")==0&&count("delete")==0);
 globalRelease.release();blocker.waitForFinished();global->setMaxThreadCount(oldThreads);
 puts("NATIVE_REMOTE_TWO_REAL_TRANSFERS_TWO_DEFAULT_LAUNCHES_GLOBAL_ONE_BLOCKED_PASS");
 auto result=transfer({seed},route,false,{{route,id},{seed,sourceId}});
 if(!result.isEmpty())qCritical()<<result;
 assert(result.isEmpty()&&count("create")==1&&count("delete")==0);
 folder=list(route,Folder{id,true},std::make_shared<ListingRead>(),true);
 assert(folder.error.isEmpty()&&folder.names.contains("seed.bin")&&folder.names.contains("seed (copy).bin"));
 result=transfer({seed},route,false,{{route,id},{seed,sourceId}});
 assert(result.isEmpty()&&count("create")==2&&count("delete")==0);
 folder=list(route,Folder{id,true},std::make_shared<ListingRead>(),true);
 assert(folder.names.contains("seed (copy 2).bin"));
 QTemporaryDir own("/fixture/exact-XXXXXX");assert(own.isValid());
 auto duplicate=child(route,"seed (copy).bin");
 auto duplicateId=folder.ids.value(duplicate);assert(!duplicateId.isEmpty()&&duplicateId!=sourceId);
 result=transfer({duplicate},own.path(),false,{{duplicate,duplicateId}});
 if(!result.isEmpty())qCritical()<<result;
 assert(result.isEmpty());
 QFile copy(own.filePath("seed (copy).bin"));assert(copy.open(QIODevice::ReadOnly));assert(copy.readAll()==QByteArray("owned\0seed\xff",11));
 // Same name from a different origin still conflicts, never renamed.
 const auto conflicting=own.filePath("seed.bin");QFile input(conflicting);assert(input.open(QIODevice::WriteOnly)&&input.write("other")==5);input.close();
 result=transfer({conflicting},route,false,{{route,id}});
 assert(result.contains("Name already exists")&&count("create")==2&&count("delete")==0);
 // A move in the same directory must not cause source deletion.
 result=transfer({seed},route,true,{{route,id},{seed,sourceId}});
 assert(result.contains("already in the destination")&&count("create")==2&&count("delete")==0);
 puts("EXACT_RUST_SHARED_COPY_NAMING_DIRECT_QT_SAME_FOLDER_NUMBERING_AND_OTHER_ORIGIN_REFUSAL");
}
