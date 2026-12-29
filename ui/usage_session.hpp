#pragma once
#include "core_worker.hpp"
#include <QtWidgets>
#include <QJsonObject>
#include <QJsonDocument>
#include <functional>
#include <utility>
#include "usage_snapshots.hpp"

// The retiring worker has no observers when its input is closed. A fresh
// worker starts with an empty arena, so retain only the latest request and
// requested mode for each newly attached observer. Never replay an obsolete
// route, a detached observer, or invalidation of the retiring worker's cache.
class UsageClosingReplay final{
 struct Pending{quint64 id=0,request=0;QJsonObject subscribe,mode;};
 QVector<Pending> pending;
public:
 static constexpr int limit=64; // usage-core MAX_SUBS
 bool add(const QJsonObject&object){
  const auto op=object.value("op").toString();
  if(op=="invalidate")return true; // fresh worker resolves current metadata
  const auto id=quint64(object.value("id").toInteger()),request=quint64(object.value("request").toInteger());
  int i=0;while(i<pending.size()&&pending[i].id!=id)++i;
  if(op=="unsubscribe"){
   if(i<pending.size()&&pending[i].request==request)pending.removeAt(i);
   return true;
  }
  if(op=="subscribe"){
   if(i==pending.size()){if(pending.size()>=limit)return false;pending.append(Pending{id,request,object,{}});}
   else pending[i]=Pending{id,request,object,{}};
   return true;
  }
  // A new subscription is active. Preserve the last explicit mode for
  // this exact request only; a later subscribe supersedes it.
  if(op=="pause"||op=="resume"||op=="stop"){
   if(i<pending.size()&&pending[i].request==request)pending[i].mode=object;
   return true;
  }
  return false;
 }
 void clear(){pending.clear();}
 bool isEmpty()const{return pending.isEmpty();}
 template<class Current,class Send> void replay(Current current,Send send){
  auto entries=std::exchange(pending,QVector<Pending>{});
  for(const auto&entry:entries){
   if(!current(entry.id,entry.request))continue;
   send(entry.subscribe);
   if(!entry.mode.isEmpty()&&current(entry.id,entry.request))send(entry.mode);
  }
 }
};

// One on-demand Rust scanner process for all analysis tabs. UI projections do
// not start filesystem walks; request/epoch IDs prevent stale path publication.
class UsageSession final:public QObject{
public:
 UsageSnapshots snapshots;
 using Receiver=std::function<void(QJsonObject)>;
 explicit UsageSession(QString binary,QObject*parent):QObject(parent),core(std::move(binary)){
  idle.setSingleShot(true);idle.setInterval(30000);connect(&idle,&QTimer::timeout,this,[this]{if(receivers.isEmpty()&&worker){closing=true;worker->closeWriteChannel();}});
 }
 quint64 attach(Receiver receive){idle.stop();const auto id=++serial;receivers.insert(id,std::move(receive));return id;}
 void detach(quint64 id){snapshots.detach(id);receivers.remove(id);const auto request=requests.take(id);if(worker)command({{"op","unsubscribe"},{"id",QJsonValue(qint64(id))},{"request",QJsonValue(qint64(request))}});if(receivers.isEmpty()&&worker)idle.start();}
 void subscribe(quint64 id,quint64 request,const QString&path,bool cross,bool force){if(retired||!receivers.contains(id))return;requests.insert(id,request);ensure();command({{"op","subscribe"},{"version",1},{"id",QJsonValue(qint64(id))},{"request",QJsonValue(qint64(request))},{"path",path},{"cross_mounts",cross},{"force",force}});}
 // Summary-only views still demand the same shared scan and can re-use
 // an in-flight covering scan, but receive no child row batches.
 void subscribeSummary(quint64 id,quint64 request,const QString&path,const QString&dev,const QString&ino){
  if(retired||!receivers.contains(id))return;requests.insert(id,request);ensure();
  command({{"op","subscribe"},{"version",1},{"id",QJsonValue(qint64(id))},{"request",QJsonValue(qint64(request))},
           {"path",path},{"cross_mounts",true},{"force",true},{"summary_only",true},
           {"expected_dev",dev},{"expected_ino",ino}});
 }
 void action(quint64 id,const QString&op){if(worker&&receivers.contains(id))command({{"op",op},{"id",QJsonValue(qint64(id))},{"request",QJsonValue(qint64(requests.value(id)))}});}
 void invalidate(const QString&path,bool recursive){snapshots.invalidate(path,recursive);if(worker&&path.startsWith('/'))command({{"op","invalidate"},{"path",path},{"recursive",recursive}});}
 void retire(){retired=true;idle.stop();receivers.clear();requests.clear();queued.clear();if(worker)worker->closeWriteChannel();}
private:
 QString core;QProcess*worker=nullptr;QHash<quint64,Receiver> receivers;QHash<quint64,quint64> requests;UsageClosingReplay queued;QTimer idle;quint64 serial=0,workerGeneration=0;bool retired=false,closing=false,drainQueued=false;
 void ensure(){if(worker||retired)return;auto*p=new QProcess(this);worker=p;if(++workerGeneration==0)++workerGeneration;closing=false;drainQueued=false;
  connect(p,&QProcess::readyReadStandardOutput,this,[this,p]{if(p==worker&&!drainQueued)drain(p);});
  connect(p,&QProcess::readyReadStandardError,this,[p]{p->readAllStandardError();});
  connect(p,&QProcess::finished,this,[this,p](int,QProcess::ExitStatus){finish(p,"Disk usage worker ended; restart the scan");});
  connect(p,&QProcess::errorOccurred,this,[this,p](QProcess::ProcessError e){if(e==QProcess::FailedToStart)finish(p,p->errorString());});p->start(core,CoreWorker::args({"usage-session"}));
 }
 void drain(QProcess*p){drainQueued=false;if(retired||p!=worker)return;QElapsedTimer elapsed;elapsed.start();int batches=0;while(p->canReadLine()&&batches++<32&&elapsed.elapsed()<5){auto doc=QJsonDocument::fromJson(p->readLine());if(!doc.isObject())continue;auto msg=doc.object();msg.insert("worker_generation",QString::number(workerGeneration));auto id=quint64(msg.value("id").toInteger());auto fn=receivers.value(id);if(fn)fn(std::move(msg));if(retired||p!=worker)return;}if(p->canReadLine()&&!drainQueued){drainQueued=true;auto guard=QPointer<QProcess>(p);QTimer::singleShot(0,this,[this,guard]{if(guard&&guard==worker)drain(guard);else drainQueued=false;});}}
 void command(const QJsonObject&object){if(retired)return;if(closing){if(!queued.add(object)){
   const auto id=quint64(object.value("id").toInteger()),request=quint64(object.value("request").toInteger());
   // Same bound as the new core, but reject explicitly instead of losing
   // an update and leaving its live panel indefinitely in Scanning.
   auto callback=receivers.value(id);if(callback&&requests.value(id)==request)callback({{"type","worker_error"},{"message",QStringLiteral("Too many pending disk usage views; close another view and refresh")}});
  }return;}if(worker)worker->write(QJsonDocument(object).toJson(QJsonDocument::Compact)+'\n');}
 void finish(QProcess*p,const QString&message){if(p!=worker){p->deleteLater();return;}worker=nullptr;drainQueued=false;const bool graceful=closing;closing=false;p->disconnect(this);p->deleteLater();if(retired)return;if(graceful){if(!receivers.isEmpty()&&!queued.isEmpty()){ensure();queued.replay([this](quint64 id,quint64 request){return !retired&&receivers.contains(id)&&requests.value(id)==request;},[this](const QJsonObject&cmd){command(cmd);});}else queued.clear();return;}queued.clear();const auto callbacks=receivers;for(auto it=callbacks.cbegin();it!=callbacks.cend();++it)if(receivers.contains(it.key())&&it.value())it.value()({{"type","worker_error"},{"message",message}});}
};
