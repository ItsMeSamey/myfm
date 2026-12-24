#pragma once
#include <QObject>
#include <QList>
#include <QHash>
#include <QSet>
#include <utility>
#include <QString>
#include <QByteArray>
#include <QPointer>
#include <QProcess>
#include <functional>

// GUI-thread registry. File mutations remain in the existing worker; the
// registry stores bounded presentation state, never owns another worker.
class OperationTasks final : public QObject {
public:
 enum class State {Running,Pausing,Paused,Cancelling,Completed,Failed,Cancelled};
 struct Task {
  quint64 id=0; QString title,detail,error,unit; State state=State::Running;
  quint64 done=0,total=0; bool canPause=false,canCancel=false; QString activity,cancelText;
 };
 std::function<void()> changed;
 std::function<void(const Task&)> terminal;
 explicit OperationTasks(QObject* parent=nullptr):QObject(parent){}
 const QList<Task>& rows()const{return tasks;}
 static bool finished(State state){return state==State::Completed||state==State::Failed||state==State::Cancelled;}
 bool active()const{for(const auto&t:tasks)if(!finished(t.state))return true;return false;}
 quint64 begin(QString title,QString detail={},quint64 total=0,QString unit={},QProcess*worker=nullptr,bool controlled=false){
  if(stopped)return 0;
  auto id=++serial;
  tasks.append({id,std::move(title),std::move(detail),{},std::move(unit),State::Running,0,total,controlled,controlled});
  if(controlled) controls.insert(id,worker);
  emitChanged();return id;
 }
 void progress(quint64 id,quint64 done,quint64 total,QString unit){
  auto*t=find(id);if(!t||finished(t->state))return;
  if(t->done==done&&t->total==total&&t->unit==unit)return;
  t->done=total?qMin(done,total):done;t->total=total;t->unit=std::move(unit);emitChanged();
 }
 void activity(quint64 id,QString text){auto*t=find(id);if(t&&!finished(t->state)&&t->activity!=text){t->activity=std::move(text);emitChanged();}}
 void setCancelHandler(quint64 id,std::function<bool()> handler,QString text){
  auto*t=find(id);if(!t||finished(t->state)||!handler)return;
  customCancels.insert(id,std::move(handler));t->canCancel=true;t->cancelText=std::move(text);emitChanged();
 }
 void pause(quint64 id){auto*t=find(id);if(t&&t->canPause&&t->state==State::Running&&send(id,"pause\n")){t->state=State::Pausing;emitChanged();}}
 void resume(quint64 id){auto*t=find(id);if(t&&t->canPause&&(t->state==State::Pausing||t->state==State::Paused)&&send(id,"resume\n")){t->state=State::Running;emitChanged();}}
 void cancel(quint64 id){
  auto*t=find(id);if(!t||!t->canCancel||finished(t->state)||t->state==State::Cancelling)return;
  auto handler=customCancels.value(id);const bool accepted=handler?handler():send(id,"cancel\n");
  t=find(id);if(accepted&&t&&!finished(t->state)){t->state=State::Cancelling;emitChanged();}
 }
 void acknowledge(quint64 id,const QByteArray&state){
  auto*t=find(id);if(!t||finished(t->state))return;
  if(state=="paused"&&t->state==State::Pausing){t->state=State::Paused;emitChanged();}
  else if(state=="cancelled")cancelled.insert(id);
  // Ignore stale running/paused responses; GUI commands are ordered on
  // stdin and a resume may have already superseded a pause.
 }
 bool finish(quint64 id,bool success,QString error={}){
  auto*t=find(id);if(!t||finished(t->state))return false;
  const bool wasCancelled=cancelled.remove(id)>0;
  t->state=wasCancelled?State::Cancelled:success?State::Completed:State::Failed;
  t->error=std::move(error);if(t->state==State::Completed&&t->total)t->done=t->total;
  t->canPause=t->canCancel=false;t->activity.clear();controls.remove(id);customCancels.remove(id);
  auto result=*t;trim();emitChanged();if(!stopped&&terminal)terminal(result);return wasCancelled;
 }
 void clearFinished(){tasks.removeIf([](const Task&t){return finished(t.state);});emitChanged();}
 void shutdown(){stopped=true;changed={};terminal={};controls.clear();customCancels.clear();cancelled.clear();}
private:
 QList<Task> tasks; QHash<quint64,QPointer<QProcess>> controls; QHash<quint64,std::function<bool()>> customCancels; QSet<quint64> cancelled;
 quint64 serial=0;bool stopped=false;
 Task*find(quint64 id){if(!id||stopped)return nullptr;for(auto&t:tasks)if(t.id==id)return &t;return nullptr;}
 bool send(quint64 id,const QByteArray&command){auto p=controls.value(id);return p&&p->state()!=QProcess::NotRunning&&p->write(command)==command.size();}
 void emitChanged(){if(!stopped&&changed)changed();}
 void trim(){int count=0;for(auto it=tasks.rbegin();it!=tasks.rend();++it)if(finished(it->state))++count;
  for(auto it=tasks.begin();it!=tasks.end()&&count>32;){if(finished(it->state)){it=tasks.erase(it);--count;}else ++it;}}
};
