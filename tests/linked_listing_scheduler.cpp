#include "linked_devices.hpp"
#include <QtConcurrentRun>
#include <optional>
#include <cassert>
static QList<QJsonObject> records(){QFile f("/fixture/peer.jsonl");QList<QJsonObject> out;if(f.open(QIODevice::ReadOnly)){while(!f.atEnd())out<<QJsonDocument::fromJson(f.readLine()).object();}return out;}
static int count(const QString& name){int out=0;for(const auto&r:records())if(r["op"]=="list"&&r["id"]==name)++out;return out;}
static bool until(std::function<bool()> test){QElapsedTimer t;t.start();while(t.elapsed()<3000){QCoreApplication::processEvents();if(test())return true;QThread::msleep(5);}return false;}
// Exact generated Window production scheduler block; only the model and UI
// callback surfaces are observed through minimal synthetic stand-ins.
struct ModelStub{int rows=1;void load(QByteArray bytes,std::function<void(bool)> done){assert(!bytes.isEmpty());done(true);}int rowCount(){return rows;}};
struct GridStub{QString committed;void setRemoteListing(QString p,const QHash<QString,QString>&,const QHash<QString,QString>&){committed=p;}};
struct StatusStub{void setText(QString){}};
struct WindowStub:QObject{
 bool shuttingDown=false;quint64 generation=0;ModelStub model;GridStub grid, *gridDelegate=&grid;StatusStub statusStub,*status=&statusStub;
 QHash<QString,LinkedDevices::Folder> deviceFolders{{"devices:/Phone/Slow",{"slow",false}},{"devices:/Phone/Fast",{"fast",false}}};
 LinkedDevices::Listing devicePage;QStringList committed,errors;
 void navigationFailed(quint64,QString e){errors<<e;}
 void updatePeers(const LinkedDevices::Listing&){}
 void commitDirectory(QString p,bool,int){committed<<p;}
 #include "generated-scheduler.inc"
 ~WindowStub(){shuttingDown=true;cancelDeviceListing();}
 void route(QString p){++generation;cancelDeviceListing();listDevices(p,generation,true,0);}
 void local(){++generation;cancelDeviceListing();}
};
int main(int argc,char**argv){QCoreApplication app(argc,argv);WindowStub w;
 w.route("devices:/Phone/Slow");assert(until([]{return count("slow")==1;}));
 // A burst of obsolete queued/new routes while the original worker owns
 // the sole active slot must never launch their helper or publish stale rows.
 for(int i=0;i<50;++i)w.route("devices:/Phone/Slow");w.local();w.route("devices:/Phone/Fast");
 assert(until([&]{return w.grid.committed=="devices:/Phone/Fast";}));assert(count("slow")==1&&count("fast")==1&&w.committed==QStringList{"devices:/Phone/Fast"}&&w.errors.isEmpty());
 w.route("devices:/Phone/Slow");assert(until([]{return count("slow")==2;}));auto pid=records().last()["pid"].toInt();assert(pid>0);w.local();assert(until([&]{return !w.deviceListingWatcher;}));assert(!QFileInfo(QString("/proc/%1").arg(pid)).exists());
 auto*closing=new WindowStub;closing->route("devices:/Phone/Slow");assert(until([]{return count("slow")==3;}));pid=records().last()["pid"].toInt();delete closing;
 assert(until([&]{return !QFileInfo(QString("/proc/%1").arg(pid)).exists();}));assert(w.errors.isEmpty());
 printf("SCHEDULER_PASS actual generated block: 50 obsolete queued requests never launch, current fast commits once, local and owner destruction retire exact workers\n");
}
