#pragma once
#include <QtWidgets>
#include <QJsonObject>
#include <QJsonDocument>
#include <functional>

// One on-demand Rust scanner process for all analysis tabs. UI projections do
// not start filesystem walks; request/epoch IDs prevent stale path publication.
class UsageSession final:public QObject{
public:
 using Receiver=std::function<void(QJsonObject)>;
 explicit UsageSession(QString binary,QObject*parent):QObject(parent),core(std::move(binary)){
  idle.setSingleShot(true);idle.setInterval(30000);connect(&idle,&QTimer::timeout,this,[this]{if(receivers.isEmpty()&&worker){closing=true;worker->closeWriteChannel();}});
 }
 quint64 attach(Receiver receive){idle.stop();const auto id=++serial;receivers.insert(id,std::move(receive));return id;}
 void detach(quint64 id){receivers.remove(id);const auto request=requests.take(id);if(worker)command({{"op","unsubscribe"},{"id",QJsonValue(qint64(id))},{"request",QJsonValue(qint64(request))}});if(receivers.isEmpty()&&worker)idle.start();}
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
 void invalidate(const QString&path,bool recursive){if(worker&&path.startsWith('/'))command({{"op","invalidate"},{"path",path},{"recursive",recursive}});}
 void retire(){retired=true;idle.stop();receivers.clear();requests.clear();if(worker)worker->closeWriteChannel();}
private:
 QString core;QProcess*worker=nullptr;QHash<quint64,Receiver> receivers;QHash<quint64,quint64> requests;QVector<QJsonObject> queued;QTimer idle;quint64 serial=0;bool retired=false,closing=false,drainQueued=false;
 void ensure(){if(worker||retired)return;auto*p=new QProcess(this);worker=p;closing=false;drainQueued=false;
  connect(p,&QProcess::readyReadStandardOutput,this,[this,p]{if(p==worker&&!drainQueued)drain(p);});
  connect(p,&QProcess::readyReadStandardError,this,[p]{p->readAllStandardError();});
  connect(p,&QProcess::finished,this,[this,p](int,QProcess::ExitStatus){finish(p,"Disk usage worker ended; restart the scan");});
  connect(p,&QProcess::errorOccurred,this,[this,p](QProcess::ProcessError e){if(e==QProcess::FailedToStart)finish(p,p->errorString());});p->start(core,{"usage-session"});
 }
 void drain(QProcess*p){drainQueued=false;if(retired||p!=worker)return;QElapsedTimer elapsed;elapsed.start();int batches=0;while(p->canReadLine()&&batches++<32&&elapsed.elapsed()<5){auto doc=QJsonDocument::fromJson(p->readLine());if(!doc.isObject())continue;auto msg=doc.object();auto id=quint64(msg.value("id").toInteger());auto fn=receivers.value(id);if(fn)fn(std::move(msg));if(retired||p!=worker)return;}if(p->canReadLine()&&!drainQueued){drainQueued=true;auto guard=QPointer<QProcess>(p);QTimer::singleShot(0,this,[this,guard]{if(guard&&guard==worker)drain(guard);else drainQueued=false;});}}
 void command(const QJsonObject&object){if(retired)return;if(closing){if(queued.size()<256)queued.append(object);return;}if(worker)worker->write(QJsonDocument(object).toJson(QJsonDocument::Compact)+'\n');}
 void finish(QProcess*p,const QString&message){if(p!=worker){p->deleteLater();return;}worker=nullptr;drainQueued=false;const bool graceful=closing;closing=false;p->disconnect(this);p->deleteLater();if(retired)return;if(graceful){if(!receivers.isEmpty()&&!queued.isEmpty()){auto commands=std::move(queued);queued.clear();ensure();for(const auto&cmd:commands)command(cmd);}else queued.clear();return;}queued.clear();const auto callbacks=receivers;for(auto it=callbacks.cbegin();it!=callbacks.cend();++it)if(receivers.contains(it.key())&&it.value())it.value()({{"type","worker_error"},{"message",message}});}
};
