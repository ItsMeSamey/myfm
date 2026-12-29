#include "../ui/linked_devices.hpp"
#include <cassert>
static int count(const QString&op){QFile f("/fixture/peer.jsonl");if(!f.open(QIODevice::ReadOnly))return 0;int n=0;while(!f.atEnd())n+=QJsonDocument::fromJson(f.readLine()).object()["op"]==op;return n;}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);using namespace LinkedDevices;
 const auto route=sharedRoot+"Phone/Fast";
 auto original=std::make_shared<ListingRead>();
 auto page=list(route,Folder{"fast",false},original,true);
 assert(page.error.isEmpty()&&page.writable&&page.folder=="fast"&&page.names==QStringList{"current.png"});
 const auto before=count("list"),roots=count("roots");
 auto stale=list(route,Folder{"stale",true},std::make_shared<ListingRead>(),true);
 assert(!stale.error.isEmpty()&&count("list")==before&&count("roots")==roots);
 QTemporaryDir own("/fixture/broad-XXXXXX");assert(own.isValid());
 // A different origin with an existing destination name must not
 // silently turn into a duplicate or overwrite the original.
 const auto conflict=own.filePath("current.png");QFile originalFile(conflict);assert(originalFile.open(QIODevice::WriteOnly)&&originalFile.write("conflict")==8);originalFile.close();
 const auto failedConflict=transfer({conflict},route,false,{{route,"fast"}});
 assert(failedConflict.contains("Name already exists")&&count("create")==0&&count("write")==0&&count("delete")==0);
 assert(QFileInfo(conflict).size()==8);
 const auto source=own.filePath("unknown.txt");QFile data(source);assert(data.open(QIODevice::WriteOnly)&&data.write("fixture")==7);data.close();
 qputenv("MYFM_FIXTURE_REVIEW_MODE","broad-unknown");
 const auto failure=transfer({source},route,false,{{route,"fast"}});
 assert(failure.contains("fixture lost mutation receipt")&&failure.contains("Partial destination retained"));
 assert(count("create")==1&&count("write")==1&&count("delete")==0);
 puts("NATIVE_BROAD_EXACT_OWNER_CURRENT_CAPABILITY_AND_UNKNOWN_NO_ROLLBACK");
}
