#pragma once
#include <QFile>
#include <QHash>
#include <QSet>
#include <QSocketNotifier>
#include <QTimer>
#include <QStringList>
#include <functional>
#include <memory>
#include <optional>
#include <cerrno>
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

// Qt's Linux directory watch mask omits IN_MOVE_SELF. Supplement only
// retained local routes, not ordinary child-content watches. One sleeping
// notifier/FD per Window, with no polling or worker.
class DirectorySelfWatch {
 struct Identity { dev_t dev; ino_t ino; bool operator==(const Identity&) const = default; };
 struct Route { Identity identity; int wd; quint64 receipt; };
 int fd=-1;
 std::unique_ptr<QSocketNotifier> notifier;
 QHash<QString,Route> routes;
 QHash<int,QSet<QString>> aliases;
 // rm_watch queues IN_IGNORED. An old queued event must not revoke a
 // replacement descriptor, even if the kernel eventually recycles its wd.
 QHash<int,int> retired;
 int retiredCount=0;quint64 nextReceipt=0;
 QObject callbackContext;
 std::function<void(const QString&)> changed;
 static std::optional<Identity> identity(const QString&path){
  struct stat st{};
  if(::stat(QFile::encodeName(path).constData(),&st)||!S_ISDIR(st.st_mode))return {};
  return Identity{st.st_dev,st.st_ino};
 }
 void retire(int wd){
  if(::inotify_rm_watch(fd,wd)==0||errno==EINVAL){++retired[wd];++retiredCount;}
 }
 QStringList reset(){
  auto lost=routes.keys();routes.clear();aliases.clear();retired.clear();retiredCount=0;
  // Do not destroy a notifier while it emits activated.
  if(notifier){notifier->setEnabled(false);notifier->disconnect();notifier.release()->deleteLater();}
  if(fd>=0)::close(fd);
  fd=-1;return lost;
 }
 // Admission can reset the descriptor's entire generation, but must not
 // re-enter Window navigation while it is reconciling a pending receipt.
 void resetDeferred(){
  const auto lost=reset();
  if(!lost.isEmpty())QTimer::singleShot(0,&callbackContext,[this,lost]{for(const auto&p:lost)changed(p);});
 }
 bool start(){
  if(fd>=0)return true;
  fd=::inotify_init1(IN_NONBLOCK|IN_CLOEXEC);if(fd<0)return false;
  notifier=std::make_unique<QSocketNotifier>(fd,QSocketNotifier::Read);
  QObject::connect(notifier.get(),&QSocketNotifier::activated,notifier.get(),[this]{drain();});
  return true;
 }
 void drain(){
  QSet<QString> lost;
  alignas(inotify_event) char bytes[4096];bool overflow=false;
  // Self-only events are bounded by retained routes, but cap read batches
  // so pathological mount/rename churn never monopolizes the event loop.
  for(int batch=0;batch<4&&!overflow;++batch){
   const auto n=::read(fd,bytes,sizeof(bytes));
   if(n<0&&errno==EINTR)continue;
   if(n<0&&errno==EAGAIN)break;
   if(n<=0){overflow=true;break;}
   for(ssize_t offset=0;offset<n;){
    const auto*e=reinterpret_cast<const inotify_event*>(bytes+offset);
    offset+=sizeof(inotify_event)+e->len;
    if(e->mask&IN_Q_OVERFLOW){overflow=true;break;}
    if(auto i=retired.find(e->wd);i!=retired.end()){
     if(e->mask&IN_IGNORED){--retiredCount;if(--i.value()==0)retired.erase(i);}
     continue;
    }
    if(!aliases.contains(e->wd))continue;
    const auto paths=aliases.value(e->wd);
    if(e->mask&IN_IGNORED){
     aliases.remove(e->wd);
     for(const auto&p:paths){routes.remove(p);lost.insert(p);}
    }else if(e->mask&(IN_MOVE_SELF|IN_DELETE_SELF|IN_UNMOUNT)){
     for(const auto&p:paths){
      // Aliases can remain valid when the named directory itself moves.
      // A moved-away/replaced route cannot keep the old Qt watch.
      if((e->mask&(IN_DELETE_SELF|IN_UNMOUNT))||!matches(p)){
       forget(p);lost.insert(p);
      }
     }
    }
   }
  }
  if(overflow)for(const auto&p:reset())lost.insert(p);
  // Remove all stale state before callbacks can reconcile or re-admit.
  for(const auto&p:lost)changed(p);
 }
public:
 explicit DirectorySelfWatch(std::function<void(const QString&)> callback):changed(std::move(callback)){}
 ~DirectorySelfWatch(){notifier.reset();if(fd>=0)::close(fd);}
 DirectorySelfWatch(const DirectorySelfWatch&)=delete;
 DirectorySelfWatch& operator=(const DirectorySelfWatch&)=delete;
 QStringList paths()const{return routes.keys();}
 bool contains(const QString&p)const{return routes.contains(p);}
 quint64 receipt(const QString&p)const{
  const auto i=routes.constFind(p);
  return i!=routes.cend()&&matches(p)?i->receipt:0;
 }
 bool matches(const QString&p)const{
  auto i=routes.constFind(p);if(i==routes.cend())return false;
  const auto current=identity(p);return current&&*current==i->identity;
 }
 void forget(const QString&p){
  auto i=routes.find(p);if(i==routes.end())return;
  const auto wd=i->wd;routes.erase(i);
  auto a=aliases.find(wd);if(a==aliases.end())return;
  a->remove(p);if(a->isEmpty()){aliases.erase(a);retire(wd);}
 }
 bool ensure(const QString&p){
  if(matches(p))return true;
  forget(p);
  // At most the retained routes can retire between admissions. Bound
  // undrained tombstones even if a kernel error loses an IGNORE event.
  if(retiredCount>=128)resetDeferred();
  if(!start())return false;
  // Open the exact inode, then add via its proc fd so a concurrent rename
  // cannot bind the new route to an unrelated inode between stat and watch.
  const int dir=::open(QFile::encodeName(p).constData(),O_PATH|O_DIRECTORY|O_CLOEXEC);
  if(dir<0)return false;
  struct stat st{};
  if(::fstat(dir,&st)){::close(dir);return false;}
  const Identity expected{st.st_dev,st.st_ino};
  int wd=-1;
  for(auto i=routes.cbegin();i!=routes.cend();++i)if(i->identity==expected){wd=i->wd;break;}
  if(wd<0){const auto anchor=QByteArray("/proc/self/fd/")+QByteArray::number(dir);
   wd=::inotify_add_watch(fd,anchor.constData(),IN_MOVE_SELF|IN_DELETE_SELF|IN_ONLYDIR);
  }
  ::close(dir);
  if(wd<0)return false;
  // A descriptor can wrap while old automatic-removal events remain
  // queued. Never alias an unrelated inode to an existing wd or admit
  // a live route behind a tombstone whose event may have been lost.
  if(retired.contains(wd)||(aliases.contains(wd)&&
      routes.value(*aliases.value(wd).cbegin()).identity!=expected)){
   resetDeferred();return false;
  }
  const auto current=identity(p);
  if(!current||*current!=expected){if(!aliases.contains(wd))retire(wd);return false;}
  if(++nextReceipt==0)++nextReceipt;
  routes.insert(p,{expected,wd,nextReceipt});aliases[wd].insert(p);return true;
 }
};
