#pragma once
// Bounded receipt channel for the already authenticated cooperative drag
// socket. This cannot initiate an MTP operation. Only the source Window
// holds the real worker/session, and a receiver disappearance is never a
// replay request or a reason to cancel an already admitted native copy.
#include "mtp_drag_capability.hpp"
#include <QList>

namespace MtpDragCapability {
enum class ReplyKind {Accepted,Progress,Finished};
inline constexpr qsizetype maxErrorBytes=4096;
static_assert(maxErrorBytes*6+1024<maxFrame);
struct Reply {
 ReplyKind kind=ReplyKind::Finished;
 int done=0,total=0;
 bool success=false,cancelled=false;
 QString error;
 bool valid()const{
  if(total<1||total>maxItems||done<0||done>total||error.toUtf8().size()>maxErrorBytes||error.contains(QChar(0)))return false;
  switch(kind){
  case ReplyKind::Accepted:return done==0&&!success&&!cancelled&&error.isEmpty();
  case ReplyKind::Progress:return done>0&&!success&&!cancelled&&error.isEmpty();
  case ReplyKind::Finished:
   return success?done==total&&!cancelled&&error.isEmpty():!error.isEmpty()&&(!cancelled||done<total);
  }
  return false;
 }
 QByteArray wire()const{
  if(!valid())return {};
  const auto name=kind==ReplyKind::Accepted?"accepted":kind==ReplyKind::Progress?"progress":"finished";
  return encode({{"v",1},{"kind",QString::fromLatin1(name)},{"done",done},{"total",total},
                 {"success",success},{"cancelled",cancelled},{"error",error}});
 }
 static std::optional<Reply> decode(const QByteArray& raw){
  const auto o=parse(raw);
  if(!o||!exactKeys(*o,{"v","kind","done","total","success","cancelled","error"})||
     o->value("v").toInteger(-1)!=1||!o->value("success").isBool()||!o->value("cancelled").isBool()||!o->value("error").isString())return {};
  const auto kind=o->value("kind").toString();
  const auto done=o->value("done").toInteger(-1),total=o->value("total").toInteger(-1);
  if(done<0||done>maxItems||total<1||total>maxItems)return {};
  Reply reply{kind=="accepted"?ReplyKind::Accepted:kind=="progress"?ReplyKind::Progress:ReplyKind::Finished,
    int(done),int(total),o->value("success").toBool(),o->value("cancelled").toBool(),o->value("error").toString()};
  if((kind!="accepted"&&kind!="progress"&&kind!="finished")||!reply.valid()||reply.wire()!=raw)return {};
  return reply;
 }
};
// Progress is bounded by the original offered item count. A source may
// explicitly refuse after authenticated handshake, before work admission.
class ReplyState {
 int expected=0,done_=0;
 bool accepted_=false,finished_=false;
public:
 explicit ReplyState(int count):expected(count){}
 bool admit(const Reply& reply){
  if(finished_||!reply.valid()||reply.total!=expected||reply.done<done_)return false;
  if(reply.kind==ReplyKind::Accepted){
   if(accepted_)return false;accepted_=true;return true;
  }
  if(reply.kind==ReplyKind::Progress){
   if(!accepted_||reply.done<=done_)return false;done_=reply.done;return true;
  }
  if(!accepted_&&(reply.success||reply.cancelled||reply.done!=0))return false;
  done_=reply.done;finished_=true;return true;
 }
 bool accepted()const{return accepted_;}
 bool finished()const{return finished_;}
 int done()const{return done_;}
 int total()const{return expected;}
};
// Bounded stream parser. Multiple small progress receipts may arrive in
// one socket read; no unbounded frame or extra receipt after terminal.
class ReplyFrames {
 QByteArray partial;
public:
 template<class F>bool append(const QByteArray& bytes,F&& receive){
  if(bytes.isEmpty()||bytes.size()>maxFrame+1||partial.size()>maxFrame)return false;
  qsizetype start=0;
  while(start<bytes.size()){
   const auto at=bytes.indexOf('\n',start);
   const auto count=at<0?bytes.size()-start:at-start;
   if(count>maxFrame-partial.size())return false;
   partial.append(bytes.constData()+start,count);
   if(at<0)return true;
   auto reply=Reply::decode(partial);partial.clear();
   if(!reply||!receive(*reply))return false;
   start=at+1;
  }
  return true;
 }
 bool empty()const{return partial.isEmpty();}
};
inline bool sendFrame(QLocalSocket* socket,const QByteArray& payload){
 if(!socket||socket->state()!=QLocalSocket::ConnectedState||payload.isEmpty()||
    payload.size()>maxFrame||socket->bytesToWrite()>maxFrame)return false;
 const auto data=payload+'\n';
 return socket->write(data)==data.size();
}
// Source-side receipt writer for one already authenticated recipient.
// Never owns, starts, cancels or retries a worker implicitly.
class SourceTask final:public QObject {
 QPointer<QLocalSocket> socket;
 ReplyState state;
 QByteArray cancelRead;
 QTimer drain;
 bool started=false,cancelSeen=false,transportClosed=false;
 std::function<void()> cancelWork,closed;
 void closeTransport(){
  if(transportClosed)return;
  transportClosed=true;drain.stop();
  QPointer<SourceTask> guard(this);auto callback=std::move(closed);
  if(socket){socket->disconnect(this);socket->abort();}
  // The actual operation remains under source ownership; this callback
  // must not restart it or imply that the receiver received final bytes.
  if(guard&&callback)callback();
 }
 void consumeCancel(){
  if(transportClosed||!socket)return;
  const auto bytes=socket->read(8);
  if(bytes.isEmpty())return;
  static const QByteArray command="CANCEL\n";
  if(cancelSeen||bytes.size()>command.size()-cancelRead.size()||socket->bytesAvailable()!=0){closeTransport();return;}
  cancelRead+=bytes;
  if(!command.startsWith(cancelRead)){closeTransport();return;}
  if(cancelRead!=command)return;
  if(!state.accepted()||state.finished()){closeTransport();return;}
  cancelSeen=true;auto callback=cancelWork;if(callback)callback();
 }
 bool send(Reply reply){
  if(!started||!state.admit(reply))return false;
  if(transportClosed)return true; // durable task remains source-owned
  QPointer<SourceTask> guard(this);
  const auto sent=sendFrame(socket,reply.wire());
  if(!guard)return true;
  if(!sent){closeTransport();return true;}
  if(reply.kind==ReplyKind::Finished&&socket&&!transportClosed){
   // At most a bounded final frame is queued. A missing receiver never
   // holds the real device operation or creates retry authority.
   drain.start(handshakeMs);QPointer<QLocalSocket> peer=socket;peer->flush();
   if(guard&&peer&&!transportClosed)peer->disconnectFromServer();
  }
  return true;
 }
public:
 SourceTask(QLocalSocket* peer,int count,std::function<void()> cancel,std::function<void()> retired,QObject* parent=nullptr)
  :QObject(parent),socket(peer),state(count),cancelWork(std::move(cancel)),closed(std::move(retired)){
  drain.setSingleShot(true);connect(&drain,&QTimer::timeout,this,[this]{closeTransport();});
 }
 void start(){
  if(started||transportClosed)return;started=true;
  if(!socket||socket->state()!=QLocalSocket::ConnectedState){closeTransport();return;}
  if(socket){
   socket->setReadBufferSize(8);
   connect(socket,&QLocalSocket::readyRead,this,[this]{consumeCancel();});
   connect(socket,&QLocalSocket::disconnected,this,[this]{closeTransport();});
   connect(socket,&QLocalSocket::errorOccurred,this,[this](auto){closeTransport();});
   connect(socket,&QObject::destroyed,this,[this]{socket.clear();closeTransport();});
  }
  consumeCancel();
 }
 bool accepted(){return send({ReplyKind::Accepted,0,state.total(),false,false,{}});}
 bool progress(int done){return send({ReplyKind::Progress,done,state.total(),false,false,{}});}
 bool finished(bool success,bool cancelled,int done,QString error){
  // The native task's failure text may include a large path. Bound the
  // receipt rather than allowing a failed notification to prevent finish.
  error.remove(QChar(0));if(error.size()>maxErrorBytes)error.truncate(maxErrorBytes);
  while(error.toUtf8().size()>maxErrorBytes)error.truncate(error.size()/2);
  if(!error.isEmpty()&&error.back().isHighSurrogate())error.chop(1);
  if(!success&&error.isEmpty())error="MTP copy failed";
  return send({ReplyKind::Finished,done,state.total(),success,cancelled,std::move(error)});
 }
 bool connected()const{return !transportClosed&&socket&&socket->state()==QLocalSocket::ConnectedState;}
};
class TargetTask final:public QObject {
 QPointer<QLocalSocket> socket;
 ReplyState state;
 ReplyFrames incoming;
 QTimer admissionDeadline;
 bool started=false,terminal=false,cancelSent=false,failedTransport=false;
 bool processing=false,readAgain=false;
 int reportedDone=0;
 QString pendingFailure;
 std::function<void(Reply)> report;
 std::function<void(QString,int)> failed;
 void fail(QString error){
  if(terminal)return;
  if(processing){if(pendingFailure.isEmpty())pendingFailure=std::move(error);return;}
  terminal=true;failedTransport=true;admissionDeadline.stop();
  QPointer<TargetTask> guard(this);auto callback=std::move(failed);
  if(socket){socket->disconnect(this);socket->abort();}
  // A lost result is not permission to repeat an already admitted copy.
  if(guard&&callback)callback(std::move(error),reportedDone);
 }
 void transportLost(){
  if(terminal)return;
  if(pendingFailure.isEmpty())pendingFailure="MTP copy result unavailable; verify destination before retrying";
  consume(); // drain a complete buffered terminal receipt before failure
 }
 void consume(){
  if(terminal)return;
  if(processing){readAgain=true;return;}
  processing=true;QPointer<TargetTask> guard(this);
  do{
   readAgain=false;QList<Reply> messages;
   while(socket&&socket->bytesAvailable()){
    const auto bytes=socket->read(maxFrame+1);
    if(!guard)return;
    if(bytes.isEmpty()||!incoming.append(bytes,[&](const Reply& reply){
       if(!state.admit(reply))return false;
       messages.append(reply);return messages.size()<=maxItems+2;
    })){processing=false;fail("Invalid MTP copy receipt; verify destination before retrying");return;}
    if(state.finished()&&!incoming.empty()){processing=false;fail("Unexpected data after MTP copy completion");return;}
   }
   if(state.accepted()||state.finished())admissionDeadline.stop();
   const bool finalInBatch=state.finished();
   // A complete, validated terminal result wins over subsequent transport
   // loss. Stop socket notifications before delivering this final batch.
   if(finalInBatch&&socket)socket->disconnect(this);
   const auto callback=report;
   for(auto& reply:messages){
    if(terminal||(!finalInBatch&&!pendingFailure.isEmpty()))break;
    reportedDone=reply.done;
    if(reply.kind==ReplyKind::Finished)terminal=true;
    if(callback)callback(std::move(reply));
    if(!guard)return;
   }
   if(finalInBatch){
    processing=false;terminal=true;pendingFailure.clear();
    if(socket)socket->disconnectFromServer();
    return;
   }
   // No nested callback can deliver after failure. If it received more
   // data, inspect that data first for a complete terminal receipt.
  }while(!terminal&&(readAgain||(socket&&socket->bytesAvailable())));
  processing=false;
  if(!terminal&&!pendingFailure.isEmpty())fail(std::exchange(pendingFailure,QString{}));
 }
public:
 TargetTask(QLocalSocket* peer,int count,std::function<void(Reply)> update,
          std::function<void(QString,int)> error,QObject* parent=nullptr)
  :QObject(parent),socket(peer),state(count),report(std::move(update)),failed(std::move(error)){
  admissionDeadline.setSingleShot(true);connect(&admissionDeadline,&QTimer::timeout,this,[this]{fail("MTP source did not acknowledge the drop; verify destination before retrying");});
 }
 // Separate start permits the Window to install ownership before any
 // synchronous buffered reply or failure reaches its callback.
 void start(){
  if(started||terminal)return;started=true;
  if(!socket||socket->state()!=QLocalSocket::ConnectedState){fail("MTP source disconnected");return;}
  connect(socket,&QLocalSocket::readyRead,this,[this]{consume();});
  connect(socket,&QLocalSocket::disconnected,this,[this]{transportLost();});
  connect(socket,&QLocalSocket::errorOccurred,this,[this](auto){transportLost();});
  connect(socket,&QObject::destroyed,this,[this]{socket.clear();transportLost();});
  admissionDeadline.start(handshakeMs);consume();
 }
 bool cancel(){
  if(terminal||state.finished()||cancelSent||!state.accepted()||!pendingFailure.isEmpty())return false;
  // Socket writes may synchronously signal loss/reenter an owner callback.
  // Consume this single cancellation intent before sending it.
  cancelSent=true;
  QPointer<TargetTask> guard(this);const auto sent=sendFrame(socket,"CANCEL");
  if(!guard||terminal||!pendingFailure.isEmpty())return false;
  if(!sent){fail("MTP copy cancellation could not be delivered; verify destination");return false;}
  return true;
 }
 bool admitted()const{return state.accepted();}
 bool lost()const{return failedTransport;}
};
}
