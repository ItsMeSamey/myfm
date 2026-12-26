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
#include <QLocale>
#include <functional>
#include <limits>

// GUI-thread registry. File mutations remain in the existing worker; the
// registry stores bounded presentation state, never owns another worker.
class OperationTasks final : public QObject {
public:
 enum class State {Running,Pausing,Paused,Cancelling,Completed,Failed,Cancelled};
 struct Task {
  quint64 id=0; QString title,detail,error,unit; State state=State::Running;
  quint64 done=0,total=0; bool canPause=false,canCancel=false; QString activity,cancelText;quint64 controlEpoch=0;bool notifyCompletion=true,currentCopyControl=false,unexpectedControlStop=false;QByteArray transferPhase;
 };
 // Zero means membership/order changed; otherwise only that row changed.
 std::function<void(quint64)> changed;
 std::function<void(const Task&)> terminal;
 // Membership only, separate from task-panel row/progress notifications.
 std::function<void(bool started)> membershipChanged;
 explicit OperationTasks(QObject* parent=nullptr):QObject(parent){}
 const QList<Task>& rows()const{return tasks;}
 static bool finished(State state){return state==State::Completed||state==State::Failed||state==State::Cancelled;}
 bool active()const{return activeCount_!=0;}
 int activeCount()const{return activeCount_;}
 quint64 admissionSerial()const{return serial;}
 const Task* row(quint64 id)const{for(const auto&t:tasks)if(t.id==id)return &t;return nullptr;}
 quint64 begin(QString title,QString detail={},quint64 total=0,QString unit={},QProcess*worker=nullptr,bool controlled=false,bool notifyCompletion=true){
  if(stopped)return 0;
  auto id=++serial;
  tasks.append({id,std::move(title),std::move(detail),{},std::move(unit),State::Running,0,total,controlled,controlled});
  tasks.last().notifyCompletion=notifyCompletion;
  if(controlled) controls.insert(id,worker);
  ++activeCount_;emitChanged();if(!stopped&&membershipChanged)membershipChanged(true);return id;
 }
 void progress(quint64 id,quint64 done,quint64 total,QString unit){
  auto*t=find(id);if(!t||finished(t->state))return;
  done=total?qMin(done,total):done;
  if(t->done==done&&t->total==total&&t->unit==unit)return;
  t->done=done;t->total=total;t->unit=std::move(unit);emitChanged(id);
 }
 void activity(quint64 id,QString text){auto*t=find(id);if(t&&!finished(t->state)&&t->activity!=text){t->activity=std::move(text);emitChanged(id);}}
 // Fixed worker phase protocol, never a guessed file-byte percentage.
 // A single unknown item gets an indeterminate bar; multi-item counts
 // continue to describe completed items, not the current directory.
 void transferPhase(quint64 id,const QByteArray&phase,bool single,bool moving){
  auto*t=find(id);if(!t||finished(t->state)||!controls.contains(id))return;
  QString text;
  if(phase=="preparing")text=moving?tr("Preparing move"):tr("Preparing copy");
  else if(phase==(moving?"move-known":"copy-known"))text=moving?tr("Moving"):tr("Copying");
  else if(phase==(moving?"move-unknown":"copy-unknown"))text=moving?tr("Moving (total unknown)"):tr("Copying (total unknown)");
  else if(phase=="retiring-copy"&&single&&!moving&&t->currentCopyControl)text=tr("Cleaning up private copy");
  else if(phase=="finalizing")text=tr("Finalizing result");
  else return;
  const bool retiring=phase=="retiring-copy";
  const bool unknown=single&&(phase=="preparing"||phase.endsWith("-unknown")||retiring);
  if(t->transferPhase==phase&&t->activity==text&&(!unknown||(!t->done&&!t->total)))return;
  t->transferPhase=phase;t->activity=std::move(text);
  if(retiring){t->canPause=false;t->canCancel=false;}
  if(unknown){t->done=0;t->total=0;t->unit=QStringLiteral("items");}
  emitChanged(id);
 }
 void transferIo(quint64 id,const QByteArray&wire){
  auto*t=find(id);if(!t||finished(t->state)||!controls.contains(id)||
      (t->transferPhase!="copy-unknown"&&t->transferPhase!="move-unknown"))return;
  const auto values=wire.split(' ');if(values.size()!=2)return;
  bool a=false,b=false;const auto read=values[0].toULongLong(&a),written=values[1].toULongLong(&b);
  if(!a||!b||QByteArray::number(read)!=values[0]||QByteArray::number(written)!=values[1])return;
  const auto amount=[](quint64 n){return n<=quint64(std::numeric_limits<qint64>::max())?
    QLocale().formattedDataSize(qint64(n)):QString::number(n)+QStringLiteral(" B");};
  const auto prefix=t->transferPhase=="copy-unknown"?tr("Copying (total unknown)"):tr("Moving (total unknown)");
  activity(id,tr("%1 · process I/O read %2, wrote %3").arg(prefix,amount(read),amount(written)));
 }
 // A native QObject owner disappearing without a terminal receipt is
 // not a successful or cleanly cancelled task. Let the owning operation
 // release its admission and preserve any already received results.
 void watchOwner(quint64 id,QObject*owner,std::function<void()> lost){
  auto*t=find(id);if(!t||finished(t->state)||!owner||!lost)return;
  connect(owner,&QObject::destroyed,this,[this,id,lost=std::move(lost)]{
   const auto*t=find(id);if(t&&!finished(t->state))lost();
  });
 }
 void setCancelHandler(quint64 id,std::function<bool()> handler,QString text){
  auto*t=find(id);if(!t||finished(t->state)||!handler)return;
  customCancels.insert(id,std::move(handler));t->canCancel=true;t->cancelText=std::move(text);emitChanged(id);
 }
 void currentCopyScope(quint64 id){auto*t=find(id);if(t&&!finished(t->state)&&controls.contains(id)&&!t->currentCopyControl){t->currentCopyControl=true;emitChanged(id);}}
 void pause(quint64 id){auto*t=find(id);if(t&&t->canPause&&t->state==State::Running&&send(id,"pause")){t=find(id);if(t&&!finished(t->state)){t->state=State::Pausing;emitChanged(id);}}}
 void resume(quint64 id){auto*t=find(id);if(t&&t->canPause&&(t->state==State::Pausing||t->state==State::Paused)&&send(id,"resume")){t=find(id);if(t&&!finished(t->state)){t->state=State::Running;emitChanged(id);}}}
 void cancel(quint64 id){
  auto*t=find(id);if(!t||!t->canCancel||finished(t->state)||t->state==State::Cancelling)return;
  auto handler=customCancels.value(id);const bool accepted=handler?handler():send(id,"cancel");
  t=find(id);if(accepted&&t&&!finished(t->state)){t->state=State::Cancelling;emitChanged(id);}
 }
 void acknowledge(quint64 id,const QByteArray&state){
  auto*t=find(id);if(!t||finished(t->state))return;
  if(!controls.contains(id))return;
  const auto separator=state.indexOf(' ');if(separator<0)return;
  const auto command=state.left(separator),rawEpoch=state.mid(separator+1);bool ok=false;
  const auto epoch=rawEpoch.toULongLong(&ok);
  if(!ok||rawEpoch!=QByteArray::number(epoch)||epoch>t->controlEpoch)return;
  if(command=="cancelled"){
   // Unlike Pause/Resume, the worker's stop receipt is terminal and
   // irreversible. Owner EOF can retain an older admitted epoch while
   // the GUI has already queued another command. Neither that stale stop
   // nor an unsolicited matching stop proves the current user Cancel.
   if(epoch&&epoch==t->controlEpoch&&t->state==State::Cancelling)cancelled.insert(id);
   else t->unexpectedControlStop=true;
   return;
  }
  if(epoch!=t->controlEpoch)return;
  if(command=="paused"&&epoch&&t->state==State::Pausing){t->state=State::Paused;emitChanged(id);}
  // Running is already the GUI's intent after a successful Resume write.
  // Never apply an acknowledgement from a superseded Pause or Resume.
 }
 // Virtual archive/device operations own their cancellation locally and
 // have no stdin pause protocol. Do not accept bare states from workers.
 void acknowledgeCancellation(quint64 id){
  auto*t=find(id);if(t&&!finished(t->state)&&!controls.contains(id))cancelled.insert(id);
 }
 bool finish(quint64 id,bool success,QString error={}){
  auto*t=find(id);if(!t||finished(t->state))return false;
  const bool acknowledged=cancelled.remove(id)>0;
  const bool controlled=controls.contains(id);
  // Native batch-task/trash-delete-task exits successfully for a clean
  // safe-boundary Cancel. A nonzero exit means a prior item failed, or
  // cancellation itself failed. Do not hide those errors. Virtual archive
  // and MTP have their own explicitly confirmed nonzero cancellation.
  const bool wasCancelled=acknowledged&&(!controlled||success)&&!t->unexpectedControlStop;
  if(t->unexpectedControlStop&&error.isEmpty())error=tr("File operation stopped after losing its control connection");
  if(controlled&&acknowledged&&!success&&error.isEmpty())error=tr("File operation failed while cancelling");
  t->state=wasCancelled?State::Cancelled:success&&!t->unexpectedControlStop?State::Completed:State::Failed;
  t->error=std::move(error);if(t->state==State::Completed&&t->total)t->done=t->total;
  t->canPause=t->canCancel=false;t->activity.clear();t->transferPhase.clear();controls.remove(id);customCancels.remove(id);
  // Recent history is ordered by actual completion, not admission. A
  // long-running old task must not disappear the moment it finishes.
  auto result=*t;const auto index=t-tasks.data();tasks.removeAt(index);tasks.append(result);--activeCount_;
  trim();emitChanged();if(!stopped&&terminal)terminal(result);if(!stopped&&membershipChanged)membershipChanged(false);return wasCancelled;
 }
 void clearFinished(){if(tasks.removeIf([](const Task&t){return finished(t.state);}))emitChanged();}
 void shutdown(){stopped=true;changed={};terminal={};membershipChanged={};controls.clear();customCancels.clear();cancelled.clear();}
private:
 QList<Task> tasks; QHash<quint64,QPointer<QProcess>> controls; QHash<quint64,std::function<bool()>> customCancels; QSet<quint64> cancelled;
 quint64 serial=0;int activeCount_=0;bool stopped=false;
 Task*find(quint64 id){if(!id||stopped)return nullptr;for(auto&t:tasks)if(t.id==id)return &t;return nullptr;}
 bool send(quint64 id,const QByteArray&command){
  auto*t=find(id);auto p=controls.value(id);
  if(!t||!p||p->state()==QProcess::NotRunning||t->controlEpoch==std::numeric_limits<quint64>::max())return false;
  const auto epoch=t->controlEpoch+1;
  const auto wire=command+' '+QByteArray::number(epoch)+'\n';
  if(p->write(wire)!=wire.size())return false;
  t=find(id);if(!t||finished(t->state))return false;
  t->controlEpoch=epoch;return true;
 }
 void emitChanged(quint64 row=0){if(!stopped&&changed)changed(row);}
 void trim(){int count=0;for(auto it=tasks.rbegin();it!=tasks.rend();++it)if(finished(it->state))++count;
  for(auto it=tasks.begin();it!=tasks.end()&&count>32;){if(finished(it->state)){it=tasks.erase(it);--count;}else ++it;}}
};
