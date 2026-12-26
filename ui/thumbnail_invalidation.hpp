#pragma once
#include <QByteArray>
#include <QFile>
#include <QHash>
#include <QObject>
#include <QPersistentModelIndex>
#include <QSet>
#include <QSocketNotifier>
#include <QString>
#include <atomic>
#include <cerrno>
#include <memory>
#include <functional>
#include <optional>
#include <utility>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

// One receipt per queued decode, not one per path lifetime. Invalidating
// a path while its old decoder is running must never let that old
// completion repopulate the cache or consume the replacement request.
class ThumbnailPending {
public:
 using Receipt=std::shared_ptr<std::atomic_bool>;
 static bool admits(const Receipt&receipt){return receipt&&!receipt->load(std::memory_order_relaxed);}
private:
 struct Entry{QPersistentModelIndex index;Receipt receipt;};
 QHash<QString,Entry> entries;
 static void cancel(const Receipt&receipt){if(receipt)receipt->store(true,std::memory_order_relaxed);}
public:
 bool update(const QString&key,const QModelIndex&index){
  auto i=entries.find(key);if(i==entries.end())return false;
  if(i->index!=index)i->index=QPersistentModelIndex(index);
  return true;
 }
 Receipt begin(const QString&key,const QModelIndex&index){
  erase(key);auto receipt=std::make_shared<std::atomic_bool>(false);
  entries.insert(key,{QPersistentModelIndex(index),receipt});return receipt;
 }
 std::optional<QPersistentModelIndex> complete(const QString&key,const Receipt&receipt){
  auto i=entries.find(key);if(i==entries.end()||i->receipt!=receipt||!admits(receipt))return {};
  auto index=i->index;entries.erase(i);return index;
 }
 bool erase(const QString&key){
  auto i=entries.find(key);if(i==entries.end())return false;
  cancel(i->receipt);entries.erase(i);return true;
 }
 void clear(){for(const auto&i:entries)cancel(i.receipt);entries.clear();}
};

// An independent single, event-driven child-content watch for the
// currently displayed local directory only. The existing directory
// watcher still owns structural/navigation notifications. No per-file
// watches, periodic stat, full-directory scan or hidden-window watcher.
class ThumbnailContentWatch {
 struct Identity{dev_t dev;ino_t ino;bool operator==(const Identity&)const=default;};
 int fd=-1,wd=-1;
 quint64 generation=0;
 QString route;
 std::optional<Identity> watched;
 QObject context;
 QSocketNotifier*notifier=nullptr;
 std::function<void(const QString&,const QSet<QString>&)> changed;
 std::function<void(const QString&)> invalidated;
 static std::optional<Identity> identity(const QString&p){
  struct stat st{};if(::stat(QFile::encodeName(p).constData(),&st)!=0||!S_ISDIR(st.st_mode))return {};
  return Identity{st.st_dev,st.st_ino};
 }
 void drain(){
  if(fd<0)return;
  const auto expected=generation;const auto path=route;
  QSet<QString> names;bool lost=false,overflow=false;
  alignas(inotify_event) char data[4096];
  // Bound each activation even under a busy writer. The level-triggered
  // notifier handles any residual events on the next event-loop turn.
  for(int batch=0;batch<4&&!lost;++batch){
   const auto n=::read(fd,data,sizeof(data));
   if(n<0&&errno==EINTR)continue;
   if(n<0&&errno==EAGAIN)break;
   if(n<=0){lost=true;break;}
   for(ssize_t off=0;off<n;){
    if(n-off<ssize_t(sizeof(inotify_event))){lost=true;break;}
    const auto*e=reinterpret_cast<const inotify_event*>(data+off);
    if(e->len>quint64(n-off-sizeof(inotify_event))){lost=true;break;}
    off+=sizeof(inotify_event)+e->len;
    if(e->mask&IN_Q_OVERFLOW){overflow=true;continue;}
    if(e->wd!=wd)continue;
    if(e->mask&(IN_IGNORED|IN_MOVE_SELF|IN_DELETE_SELF|IN_UNMOUNT)){lost=true;break;}
    if(!(e->mask&(IN_CLOSE_WRITE|IN_ATTRIB))||(e->mask&IN_ISDIR)||!e->len)continue;
    qsizetype length=0;while(length<qsizetype(e->len)&&e->name[length])++length;
    if(!length||length==qsizetype(e->len))continue;
    const QByteArray raw(e->name,length);const auto name=QFile::decodeName(raw);
    if(name=="."||name==".."||name.contains('/')||QFile::encodeName(name)!=raw)continue;
    names.insert(name);
   }
  }
  if(expected!=generation)return;
  if(lost||overflow){
   // Overflow invalidates the current cache once, never a listing. If
   // identity is still exact, keep the existing watch for future writes.
   if(lost||!matches(path))stop();
   if(invalidated)invalidated(path);return;
  }
  if(!names.isEmpty()&&changed)changed(path,names);
 }
public:
 ThumbnailContentWatch(std::function<void(const QString&,const QSet<QString>&)> onChanged,
                       std::function<void(const QString&)> onInvalidated)
  :changed(std::move(onChanged)),invalidated(std::move(onInvalidated)){}
 ~ThumbnailContentWatch(){stop();}
 ThumbnailContentWatch(const ThumbnailContentWatch&)=delete;
 ThumbnailContentWatch&operator=(const ThumbnailContentWatch&)=delete;
 QString path()const{return route;}
 bool matches(const QString&p)const{
  if(fd<0||route!=p||!watched)return false;
  const auto now=identity(p);return now&&*now==*watched;
 }
 void stop(){
  ++generation;
  if(notifier){notifier->setEnabled(false);notifier->disconnect();notifier->deleteLater();notifier=nullptr;}
  if(fd>=0)::close(fd);
  fd=wd=-1;route.clear();watched.reset();
 }
 bool start(const QString&p){
  if(matches(p))return true;
  stop();if(!p.startsWith('/'))return false;
  // Bind the kernel watch to the exact opened directory, not a pathname
  // that could be replaced during admission.
  const int anchor=::open(QFile::encodeName(p).constData(),O_PATH|O_DIRECTORY|O_CLOEXEC);
  if(anchor<0)return false;
  struct stat st{};if(::fstat(anchor,&st)!=0||!S_ISDIR(st.st_mode)){::close(anchor);return false;}
  const Identity expected{st.st_dev,st.st_ino};
  const int fresh=::inotify_init1(IN_NONBLOCK|IN_CLOEXEC);
  if(fresh<0){::close(anchor);return false;}
  const auto pinned=QByteArray("/proc/self/fd/")+QByteArray::number(anchor);
  const int freshWd=::inotify_add_watch(fresh,pinned.constData(),IN_CLOSE_WRITE|IN_ATTRIB|IN_MOVE_SELF|IN_DELETE_SELF|IN_ONLYDIR);
  ::close(anchor);
  const auto now=identity(p);
  if(freshWd<0||!now||*now!=expected){::close(fresh);return false;}
  fd=fresh;wd=freshWd;route=p;watched=expected;
  notifier=new QSocketNotifier(fd,QSocketNotifier::Read,&context);
  const auto receipt=generation;
  QObject::connect(notifier,&QSocketNotifier::activated,&context,[this,receipt]{if(receipt==generation)drain();});
  return true;
 }
};
