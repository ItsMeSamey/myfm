// Current production retained Pane worker, not the retired legacy scheduler.
#include "../ui/retained_linked_pane.hpp"
#include <cassert>
using namespace RetainedLinkedBrowse;
static QList<QJsonObject> records(){QFile f("/fixture/peer.jsonl");QList<QJsonObject> out;if(f.open(QIODevice::ReadOnly)){while(!f.atEnd())out<<QJsonDocument::fromJson(f.readLine()).object();}return out;}
static int count(const QString &event){int n=0;for(const auto&r:records())n+=r["op"]==event;return n;}
static bool until(const std::function<bool()> &done){QElapsedTimer t;t.start();while(t.elapsed()<3000){QCoreApplication::processEvents();if(done())return true;QThread::msleep(5);}return false;}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);qputenv("MYFM_FIXTURE_REVIEW_MODE","slow-catalog");int stale=0;
 auto retired=std::make_unique<Pane>();retired->catalog([&](auto){++stale;});
 assert(until([]{return count("browse_wait")==1;}));
 for(int i=0;i<50;i++)retired->catalog([&](auto){++stale;});
 QElapsedTimer timer;timer.start();retired->retire();retired.reset();
 assert(until([]{return count("retired")==1;})&&timer.elapsed()<1500);
 // No queued operation can enter an original actor after pane retirement.
 qputenv("MYFM_FIXTURE_REVIEW_MODE","normal");Pane current;
 std::optional<Pane::Result<Catalog>> roster;current.catalog([&](auto result){roster=std::move(result);});
 assert(until([&]{return roster.has_value();}));
 assert(std::holds_alternative<Catalog>(*roster)&&std::get<Catalog>(*roster).roots.size()==1);
 assert(count("browse_wait")==1&&count("browse_open")==1&&stale==0);
 // Complete pages can contain the same label under different handles.
 // Projection must remain byte-identical and never publish a retired result.
 const auto route=QStringLiteral("devices:/Owned");
 auto pages=std::make_shared<TypedLinkedListing::PageAccumulator>();
 for(int i=0;i<4096;++i)pages->entries.append({QString::number(i),QStringLiteral("file-%1").arg(i%2048),false,quint64(i)});
 const auto expected=TypedLinkedListing::page(route,pages->snapshot());
 // Exercise retirement within the count, alias and packet passes.
 for(int stop:{3,19,35}){
  int checks=0;
  try{
   (void)TypedLinkedListing::page(route,pages->snapshot(),[&]{return ++checks<stop;});
   assert(false);
  }catch(const Error &failure){assert(failure.message=="cancelled"&&checks==stop);}
 }
 const auto stopped=std::make_shared<LinkedDevices::ListingRead>();
 stopped->cancel();
 int replies=0;
 current.projectDirectory(route,pages,stopped,[&](auto result){
  assert(QThread::currentThread()==app.thread());
  assert(std::get<QString>(result)=="cancelled");++replies;
 });
 current.projectDirectory(route,pages,std::make_shared<LinkedDevices::ListingRead>(),[&](auto result){
  assert(QThread::currentThread()==app.thread());
  const auto &actual=std::get<TypedLinkedListing::Listing>(result);
  assert(actual.packet==expected.packet&&actual.byName==expected.byName&&actual.rows.size()==4096);
  for(int i=0;i<actual.rows.size();++i)assert(actual.rows.at(i).handle==QString::number(i));
  ++replies;
 });
 assert(replies==0&&until([&]{return replies==2;}));
 assert(count("browse_open")==1&&count("list")==0);
 current.retire();
 puts("LINKED_PROJECTION_PASS cancelled and fresh projection, 4096 exact handles, duplicate labels, no provider reads");
 puts("CURRENT_NATIVE_PANE_PASS 50 retired queued requests never enter API, original cancel exact, fresh current catalog");
}
