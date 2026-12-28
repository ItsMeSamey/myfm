#pragma once
// Version 2 of the private native drag transport. Reserve an actual
// receiver before native Drop returns; Copy authority additionally needs
// the original native Copy result AND an explicit, one-use decision.
// No worker, task, object IDs, filesystem write or generic URI here.
#include "mtp_drag_capability.hpp"
#include <QEventLoop>

namespace MtpDeferredDrop {
using namespace MtpDragCapability;
inline constexpr char mime[]="application/x-myfm-mtp-reserve-v2";
struct Offer {
 QString address,nonce;pid_t source=0;int items=0;
 static Offer create(int count){
  if(count<1||count>maxItems)return {};
  return {"myfm-mtp-reserve-v2-"+randomHex(2),randomHex(4),::getpid(),count};
 }
 bool valid()const{
  constexpr auto prefix="myfm-mtp-reserve-v2-";
  return address.startsWith(QLatin1StringView(prefix))&&hex(address.mid(qstrlen(prefix)),32)&&
    hex(nonce,64)&&source>0&&items>0&&items<=maxItems;
 }
 QByteArray wire()const{
  return valid()?encode({{"v",2},{"address",address},{"nonce",nonce},{"source",QString::number(source)},{"items",items}}):QByteArray{};
 }
 static std::optional<Offer> decode(const QByteArray& raw){
  const auto o=parse(raw);
  if(!o||!exactKeys(*o,{"v","address","nonce","source","items"})||o->value("v").toInteger(-1)!=2)return {};
  const auto source=pid(o->value("source"));const auto count=o->value("items").toInteger(-1);
  if(!source||count<1||count>maxItems)return {};
  Offer result{o->value("address").toString(),o->value("nonce").toString(),*source,int(count)};
  return result.valid()&&result.wire()==raw?std::optional<Offer>(result):std::nullopt;
 }
};
inline QByteArray reserveWire(const Request& r){
 return r.valid()?encode({{"v",2},{"kind","reserve"},{"nonce",r.nonce},{"receiver",QString::number(r.receiver)},
                         {"destination",r.destination},{"identity",r.identity}}):QByteArray{};
}
inline std::optional<Request> reserveDecode(const QByteArray& raw){
 const auto o=parse(raw);
 if(!o||!exactKeys(*o,{"v","kind","nonce","receiver","destination","identity"})||
    o->value("v").toInteger(-1)!=2||o->value("kind").toString()!="reserve")return {};
 const auto receiver=pid(o->value("receiver"));if(!receiver)return {};
 Request r{o->value("nonce").toString(),o->value("destination").toString(),o->value("identity").toString(),*receiver};
 return r.valid()&&reserveWire(r)==raw?std::optional<Request>(r):std::nullopt;
}
enum class Kind{Reserved,Copy,Reject};
struct Decision {
 Kind kind;QString nonce,challenge;
 QByteArray wire()const{
  if(!hex(nonce,64)||!hex(challenge,32))return {};
  return encode({{"v",2},{"kind",kind==Kind::Reserved?"reserved":kind==Kind::Copy?"copy":"reject"},
                 {"nonce",nonce},{"challenge",challenge}});
 }
 static std::optional<Decision> decode(const QByteArray& raw){
  const auto o=parse(raw);
  if(!o||!exactKeys(*o,{"v","kind","nonce","challenge"})||o->value("v").toInteger(-1)!=2)return {};
  const auto kind=o->value("kind").toString();
  if(kind!="reserved"&&kind!="copy"&&kind!="reject")return {};
  Decision d{kind=="reserved"?Kind::Reserved:kind=="copy"?Kind::Copy:Kind::Reject,o->value("nonce").toString(),o->value("challenge").toString()};
  return d.wire()==raw?std::optional<Decision>(d):std::nullopt;
 }
};
// Pure state machine. A new reservation is possible only during the
// original native drag. No later connection can reserve a completed drag.
class Gate {
 Offer offer;
 std::optional<Request> request;
 QString challenge;
 enum class State{Waiting,Reserved,Consented,Denied,Consumed};State state=State::Waiting;
 bool copied=false;
public:
 explicit Gate(Offer value):offer(std::move(value)){}
 std::optional<Decision> reserve(Request r,const Peer& p,QString secret){
  if(state!=State::Waiting||copied||!offer.valid()||!r.valid()||!hex(secret,32)||r.nonce!=offer.nonce||
     p.uid!=::geteuid()||p.pid!=r.receiver)return {};
  challenge=std::move(secret);request=std::move(r);state=State::Reserved;
  return Decision{Kind::Reserved,offer.nonce,challenge};
 }
 bool nativeFinished(Qt::DropAction action){
  if(copied||action!=Qt::CopyAction||(state!=State::Reserved&&state!=State::Consented)){abort();return false;}
  copied=true;return true;
 }
 bool decide(const Decision& d){
  if(state!=State::Reserved||d.nonce!=offer.nonce||d.challenge!=challenge||d.kind==Kind::Reserved)return false;
  if(d.kind==Kind::Reject){abort();return true;}
  state=State::Consented;return true;
 }
 std::optional<Request> take(){
  if(state!=State::Consented||!copied||!request)return {};
  state=State::Consumed;challenge.clear();return std::exchange(request,std::nullopt);
 }
 bool held()const{return state==State::Reserved||state==State::Consented;}
 bool denied()const{return state==State::Denied;}
 void abort(){state=State::Denied;request.reset();challenge.clear();}
};
inline bool send(QLocalSocket* socket,const QByteArray& payload){
 if(!socket||socket->state()!=QLocalSocket::ConnectedState||payload.isEmpty()||payload.size()>maxFrame||
    socket->bytesToWrite()>maxFrame)return false;
 const auto line=payload+'\n';return socket->write(line)==line.size();
}
class Source final:public QObject {
 QLocalServer listener;
 QPointer<QLocalSocket> connection;
 QTimer timeout;
 Offer offered;Gate gate;SingleFrame frame;
 bool terminal=false,admitted=false,listened=false;
 std::function<bool(const Request&)> reserveCheck;
 std::function<void(Request,QLocalSocket*)> admit;
 std::function<void(QString)> refuse;
 void reject(QString why){
  if(terminal||admitted)return;
  terminal=true;gate.abort();listener.close();timeout.stop();
  if(connection){connection->disconnect(this);connection->abort();connection->deleteLater();connection.clear();}
  const auto callback=std::move(refuse);if(callback)callback(std::move(why));
 }
 void tryAdmit(){
  if(terminal||admitted)return;
  auto request=gate.take();if(!request)return;
  if(!connection||connection->state()!=QLocalSocket::ConnectedState||connection->bytesAvailable()!=0){
   reject("MTP drop receiver disconnected or sent extra data");return;
  }
  admitted=true;listener.close();timeout.stop();connection->disconnect(this);
  auto callback=std::move(admit);if(callback)callback(std::move(*request),connection.data());
 }
 void consume(){
  if(!connection||terminal||admitted)return;
  const auto bytes=connection->read(maxFrame+1);if(bytes.isEmpty())return;
  if(!frame.append(bytes)||connection->bytesAvailable()!=0){reject("Malformed or extra MTP drop frame");return;}
  if(!frame.ready())return;
  if(!gate.held()){
   auto request=reserveDecode(frame.value());const auto credentials=peer(connection);
   if(!request||!credentials){reject("Invalid MTP drop reservation");return;}
   const auto receipt=gate.reserve(*request,*credentials,randomHex(2));
   QPointer<Source> guard(this);
   if(!receipt||!reserveCheck||!reserveCheck(*request)){
    if(guard)reject("MTP drop reservation refused");return;
   }
   if(!guard||terminal)return;
   // Close the public listener forever once one authenticated receiver
   // holds the offer. The socket itself is the one-use reservation.
   listener.close();timeout.stop();frame=SingleFrame{};
   if(!send(connection,receipt->wire())){reject("MTP drop reservation acknowledgement failed");return;}
   return;
  }
  const auto decision=Decision::decode(frame.value());
  if(!decision||!gate.decide(*decision)){reject("Invalid or repeated MTP drop decision");return;}
  if(gate.denied()){reject("MTP drop declined");return;}
  frame=SingleFrame{};tryAdmit();
 }
 void incoming(){
  while(listener.hasPendingConnections()){
   auto* candidate=listener.nextPendingConnection();if(!candidate)break;
   if(terminal||admitted||connection||!peer(candidate)){candidate->abort();candidate->deleteLater();continue;}
   connection=candidate;candidate->setParent(this);candidate->setReadBufferSize(maxFrame+1);
   // Timeout applies to a silent/partial initial handshake only.
   // After acknowledgement, the user can keep the choice open indefinitely.
   timeout.start(handshakeMs);
   connect(candidate,&QLocalSocket::readyRead,this,[this]{consume();});
   connect(candidate,&QLocalSocket::disconnected,this,[this]{reject("MTP drop receiver disconnected");});
   connect(candidate,&QLocalSocket::errorOccurred,this,[this](auto){reject("MTP drop receiver failed");});
   consume();return;
  }
 }
public:
 Source(int items,std::function<bool(const Request&)> verify,std::function<void(Request,QLocalSocket*)> accepted,
        std::function<void(QString)> rejected,QObject* parent=nullptr)
  :QObject(parent),offered(Offer::create(items)),gate(offered),reserveCheck(std::move(verify)),
   admit(std::move(accepted)),refuse(std::move(rejected)){
  timeout.setSingleShot(true);connect(&timeout,&QTimer::timeout,this,[this]{reject("MTP drop reservation expired");});
  listener.setSocketOptions(QLocalServer::AbstractNamespaceOption);listener.setMaxPendingConnections(1);
  connect(&listener,&QLocalServer::newConnection,this,[this]{incoming();});
 }
 QByteArray listen(){
  if(terminal||admitted||listened||!offered.valid()||listener.isListening())return {};
  if(!listener.listen(offered.address))return {};listened=true;return offered.wire();
 }
 void nativeFinished(Qt::DropAction action){
  if(terminal||admitted)return;
  if(!gate.nativeFinished(action)){reject("Native MTP drag ended without reserved Copy");return;}
  tryAdmit();
 }
 bool held()const{return !terminal&&!admitted&&gate.held();}
 bool offerMatches(const QByteArray& data)const{return !terminal&&!admitted&&listened&&!data.isEmpty()&&offered.wire()==data;}
 void cancel(){reject("MTP drop revoked");}
};
class Target final:public QObject {
 QLocalSocket socket;QTimer timeout;
 Offer offer;Request request;SingleFrame frame;QString challenge;
 enum class Phase{Idle,Waiting,Held,Committed,Closed};Phase phase=Phase::Idle;
 std::function<void(QString)> lost;
 std::function<void()> settled;
 void fail(QString why){
  if(phase==Phase::Closed||phase==Phase::Committed)return;
  const bool wasHeld=phase==Phase::Held;phase=Phase::Closed;timeout.stop();
  socket.disconnect(this);socket.abort();
  auto finished=std::move(settled);auto callback=std::move(lost);
  if(finished)finished();if(wasHeld&&callback)callback(std::move(why));
 }
 void consume(){
  if(phase!=Phase::Waiting){if(phase==Phase::Held)fail("Unexpected MTP reservation data");return;}
  const auto bytes=socket.read(maxFrame+1);if(bytes.isEmpty())return;
  if(!frame.append(bytes)||socket.bytesAvailable()!=0){fail("Malformed MTP reservation acknowledgement");return;}
  if(!frame.ready())return;
  const auto ack=Decision::decode(frame.value());
  if(!ack||ack->kind!=Kind::Reserved||ack->nonce!=offer.nonce){fail("Invalid MTP reservation acknowledgement");return;}
  challenge=ack->challenge;phase=Phase::Held;timeout.stop();
  const auto callback=std::move(settled);if(callback)callback();
 }
public:
 Target(Offer value,QString destination,QString identity,std::function<void(QString)> revoked,QObject* parent=nullptr)
  :QObject(parent),offer(std::move(value)),request{offer.nonce,std::move(destination),std::move(identity),::getpid()},lost(std::move(revoked)){
  timeout.setSingleShot(true);connect(&timeout,&QTimer::timeout,this,[this]{fail("MTP reservation timed out");});
  socket.setSocketOptions(QLocalSocket::AbstractNamespaceOption);socket.setReadBufferSize(maxFrame+1);
  connect(&socket,&QLocalSocket::errorOccurred,this,[this](auto){fail("MTP source unavailable");});
  connect(&socket,&QLocalSocket::disconnected,this,[this]{fail("MTP source disconnected");});
  connect(&socket,&QLocalSocket::readyRead,this,[this]{consume();});
  connect(&socket,&QLocalSocket::connected,this,[this]{
   const auto p=peer(&socket);
   if(phase!=Phase::Waiting||!p||p->pid!=offer.source||!send(&socket,reserveWire(request))){fail("MTP source identity or reservation failed");return;}
  });
 }
 // The Drop handler must obtain this authenticated acknowledgement
 // *before* returning native Copy. A nested event-loop pumps sockets and
 // timers (not user input) for a bounded initial handshake, including the
 // same-process source's nested QDrag event loop. There is no user timeout.
 bool reserve(){
  if(phase!=Phase::Idle||!offer.valid()||!request.valid())return false;
  QPointer<Target> guard(this);QEventLoop loop;
  QObject::connect(this,&QObject::destroyed,&loop,&QEventLoop::quit);
  settled=[&loop]{loop.quit();};
  phase=Phase::Waiting;timeout.start(handshakeMs);socket.connectToServer(offer.address);
  if(guard&&phase==Phase::Waiting)loop.exec(QEventLoop::ExcludeUserInputEvents);
  if(!guard)return false;
  settled={};return phase==Phase::Held&&socket.state()==QLocalSocket::ConnectedState;
 }
 bool held()const{return phase==Phase::Held&&socket.state()==QLocalSocket::ConnectedState;}
 // Commit once, then hand off the same authenticated socket to the
 // existing receipt channel. No authority is replaced/reconnected.
 QLocalSocket* commit(){
  if(!held())return nullptr;
  if(socket.bytesAvailable()!=0){fail("Unexpected MTP reservation data");return nullptr;}
  phase=Phase::Committed;timeout.stop();socket.disconnect(this);
  if(!send(&socket,Decision{Kind::Copy,offer.nonce,challenge}.wire())){socket.abort();return nullptr;}
  challenge.clear();return &socket;
 }
 void cancel(){
  if(phase==Phase::Committed||phase==Phase::Closed)return;
  const bool heldNow=held();phase=Phase::Closed;timeout.stop();socket.disconnect(this);
  if(heldNow&&send(&socket,Decision{Kind::Reject,offer.nonce,challenge}.wire()))socket.disconnectFromServer();
  else socket.abort();
  challenge.clear();const auto callback=std::move(settled);if(callback)callback();
 }
};
}
