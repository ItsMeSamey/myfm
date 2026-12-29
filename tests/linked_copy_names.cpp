#include "../ui/linked_devices.hpp"
#include <cassert>
extern "C" std::size_t owned_copy_name_candidate(const uint8_t*,std::size_t,uint8_t,uint32_t,uint8_t*,std::size_t);
static int count(const QString&op){QFile f("/fixture/peer.jsonl");if(!f.open(QIODevice::ReadOnly))return 0;int n=0;while(!f.atEnd())n+=QJsonDocument::fromJson(f.readLine()).object()["op"]==op;return n;}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);using namespace LinkedDevices;
 setCopyNamePlanner(owned_copy_name_candidate);
 qputenv("MYFM_FIXTURE_REVIEW_MODE","gui-broad");
 auto route=sharedRoot+"Fixture/Shared";
 auto id=QString(64,'a')+"_"+QString(64,'b')+".shared";
 auto folder=list(route,Folder{id,true},std::make_shared<ListingRead>(),true);
 assert(folder.error.isEmpty()&&folder.names.contains("seed.bin"));
 auto seed=child(route,"seed.bin");
 auto sourceId=folder.ids.value(seed); assert(!sourceId.isEmpty());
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
