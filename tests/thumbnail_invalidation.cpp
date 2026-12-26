// Exact primitive regressions: no production UI, filesystem polling or
// real files. The native thumbnail visual fixture separately exercises
// failed decode recovery and both actual in-place image updates.
#include "../ui/thumbnail_invalidation.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>

static bool waitFor(const std::function<bool()>&predicate){
 QElapsedTimer elapsed;elapsed.start();
 while(!predicate()&&elapsed.elapsed()<3000){QEventLoop loop;QTimer::singleShot(10,&loop,&QEventLoop::quit);loop.exec();}
 return predicate();
}
static bool writeFile(const QString&path,const QByteArray&contents){
 QFile file(path);return file.open(QIODevice::WriteOnly|QIODevice::Truncate)&&file.write(contents)==contents.size();
}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);
 ThumbnailPending pending;
 const QString key="same-name";
 const auto first=pending.begin(key,{});
 if(!ThumbnailPending::admits(first)||!pending.erase(key)||ThumbnailPending::admits(first))return 1;
 const auto second=pending.begin(key,{});
 // A superseded decode cannot consume the newer request, even if both
 // share the same path and the old worker returns after invalidation.
 if(pending.complete(key,first)||!ThumbnailPending::admits(second)||!pending.update(key,{}))return 2;
 if(!pending.complete(key,second)||pending.complete(key,second))return 3;
 const auto third=pending.begin(key,{}),other=pending.begin("other",{});
 pending.clear();
 const auto fourth=pending.begin(key,{});
 if(ThumbnailPending::admits(third)||ThumbnailPending::admits(other)||pending.complete(key,third)||!pending.complete(key,fourth))return 4;
 std::puts("THUMBNAIL_RECEIPT_FENCE_PASS");

 QTemporaryDir temp;if(!temp.isValid())return 5;
 const QString one=temp.filePath("one"),two=temp.filePath("two"),held=temp.filePath("held");
 if(!QDir().mkdir(one)||!QDir().mkdir(two))return 6;
 if(!writeFile(one+"/same.png","red")||!writeFile(two+"/same.png","red")||!writeFile(two+"/second.png","red"))return 7;
 QHash<QString,QSet<QString>> seen;QStringList lost;
 ThumbnailContentWatch watch([&](const QString&p,const QSet<QString>&names){seen[p].unite(names);},
                             [&](const QString&p){lost.append(p);});
 if(!watch.start(one)||!watch.matches(one)||!writeFile(one+"/same.png","blue"))return 8;
 if(!waitFor([&]{return seen.value(one).contains("same.png");})||seen.contains(two)||!lost.isEmpty())return 9;
 seen.clear();
 // Queue an event on the previous route, then retire it before processing.
 // Only the new current route can receive later content events.
 if(!writeFile(one+"/same.png","old-queued"))return 10;
 watch.stop();if(!watch.path().isEmpty()||!watch.start(two)||!watch.matches(two))return 11;
 if(!writeFile(one+"/same.png","hidden")||!writeFile(two+"/same.png","blue")||!writeFile(two+"/second.png","green"))return 12;
 if(!waitFor([&]{return seen.value(two).contains("same.png")&&seen.value(two).contains("second.png");})||seen.contains(one)||!lost.isEmpty())return 13;
 if(!QDir().rename(two,held)||!waitFor([&]{return lost.contains(two);})||!watch.path().isEmpty())return 14;
 std::puts("THUMBNAIL_CURRENT_DIRECTORY_WRITE_WATCH_PASS");
 return 0;
}
