#include "linked_devices.hpp"
#include <QtConcurrentRun>
#include <cassert>
using namespace LinkedDevices;
static QList<QJsonObject> records(){QFile f("/fixture/peer.jsonl");QList<QJsonObject> out;if(f.open(QIODevice::ReadOnly)){while(!f.atEnd())out<<QJsonDocument::fromJson(f.readLine()).object();}return out;}
static int waitSlow(int previous){QElapsedTimer t;t.start();while(t.elapsed()<4000){int seen=0;for(const auto&r:records())if(r["op"]=="list"&&r["id"]=="slow"&&++seen>previous)return r["token"].toInt();QThread::msleep(5);}return 0;}
int main(int argc,char**argv){QCoreApplication app(argc,argv);assert(QFileInfo("/fixture").isDir()&&records().isEmpty());
 auto before=std::make_shared<ListingRead>();before->cancel();int never=0;assert(!before->attach(&never,[](void*){assert(false);}));
 auto skipped=list("devices:/Phone/Slow",{},before);assert(!skipped.error.isEmpty()&&skipped.packet.isEmpty()&&records().isEmpty());
 for(int round=0;round<2;++round){auto owner=std::make_shared<ListingRead>();auto f=QtConcurrent::run([owner,round]{return list("devices:/Phone/Slow",round?Folder{}:Folder{"slow",false},owner);});int token=waitSlow(round);assert(token>0);QElapsedTimer t;t.start();owner->cancel();f.waitForFinished();auto result=f.result();assert(t.elapsed()<1500);assert(!result.error.isEmpty()&&result.packet.isEmpty()&&result.folders.isEmpty());const auto observed=records();assert(std::any_of(observed.begin(),observed.end(),[&](const auto&r){return r["op"]=="retired"&&r["token"]==token;}));printf("cancelled original native token=%d in %lldms\n",token,(long long)t.elapsed());}
 auto fresh=std::make_shared<ListingRead>();const auto page=list("devices:/Phone/Fast",Folder{"fast",false},fresh);assert(page.error.isEmpty()&&page.names==QStringList{"current.png"}&&!page.packet.isEmpty());
 const auto audit=records();int roots=0,phone=0,slow=0,fast=0;for(const auto&r:audit){roots+=r["op"]=="roots";phone+=r["id"]=="phone";slow+=r["op"]=="list"&&r["id"]=="slow";fast+=r["id"]=="fast";}
 assert(roots==1&&phone==1&&slow==2&&fast==1);
 printf("LISTING_READ_PASS exact before-launch no peer, direct+cold multi-component cancel, no fallback requests, fresh current list\n");
}
