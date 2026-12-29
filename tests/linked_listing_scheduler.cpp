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
 current.retire();
 puts("CURRENT_NATIVE_PANE_PASS 50 retired queued requests never enter API, original cancel exact, fresh current catalog");
}
