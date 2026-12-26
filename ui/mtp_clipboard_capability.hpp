#pragma once
// Source-owned cooperating clipboard COPY capability. Unlike native drag,
// an explicitly copied clipboard selection can be pasted repeatedly while
// its exact ownership remains current. Each connection receives a fresh
// challenge, admits one request, and owns one bounded task channel.
// This is a same-user clipboard capability, not an isolation boundary
// against a hostile same-UID process that can read the offered MIME.
// No Window integration, clipboard advertisement, file URI or device I/O
// is performed by this transport.
#include "mtp_drag_task.hpp"

namespace MtpClipboardCapability {
using MtpDragCapability::Peer;
using MtpDragCapability::Request;
using MtpDragCapability::SingleFrame;
using MtpDragCapability::hex;
using MtpDragCapability::randomHex;
using MtpDragCapability::encode;
using MtpDragCapability::parse;
using MtpDragCapability::exactKeys;
using MtpDragCapability::pid;
using MtpDragCapability::peer;
using MtpDragCapability::sendFrame;
inline constexpr auto maxFrame=MtpDragCapability::maxFrame;
inline constexpr int maxItems=MtpDragCapability::maxItems;
inline constexpr int handshakeMs=MtpDragCapability::handshakeMs;
inline constexpr char mime[]="application/x-myfm-mtp-clipboard-copy-v1";
inline constexpr char addressPrefix[]="myfm-mtp-clipboard-v1-";

struct Offer{
 QString address,nonce;pid_t source=0;int items=0;
 static Offer create(int count){
  if(count<1||count>maxItems)return {};
  return {QString::fromLatin1(addressPrefix)+randomHex(2),randomHex(4),::getpid(),count};
 }
 bool valid()const{return address.startsWith(QLatin1StringView(addressPrefix))&&
   hex(address.mid(qstrlen(addressPrefix)),32)&&hex(nonce,64)&&source>0&&items>=1&&items<=maxItems;}
 QByteArray wire()const{
  if(!valid())return {};
  return encode({{"v",1},{"kind","clipboard-copy"},{"address",address},{"nonce",nonce},{"source",QString::number(source)},{"items",items}});
 }
 static std::optional<Offer> decode(const QByteArray&raw){
  const auto value=parse(raw);
  if(!value||!exactKeys(*value,{"v","kind","address","nonce","source","items"})||
     value->value("v").toInteger(-1)!=1||value->value("kind").toString()!=QStringLiteral("clipboard-copy"))return {};
  const auto source=pid(value->value("source"));const auto items=value->value("items").toInteger(-1);
  if(!source||items<1||items>maxItems)return {};
  Offer result{value->value("address").toString(),value->value("nonce").toString(),*source,int(items)};
  if(!result.valid()||result.wire()!=raw)return {};return result;
 }
};
struct ChallengedRequest{
 Request request;QString challenge;
 bool valid()const{return request.valid()&&hex(challenge,64);}
 QByteArray wire()const{
  if(!valid())return {};
  return encode({{"v",1},{"kind","clipboard-copy"},{"nonce",request.nonce},{"challenge",challenge},
    {"receiver",QString::number(request.receiver)},{"destination",request.destination},{"identity",request.identity}});
 }
 static std::optional<ChallengedRequest> decode(const QByteArray&raw){
  const auto value=parse(raw);
  if(!value||!exactKeys(*value,{"v","kind","nonce","challenge","receiver","destination","identity"})||
     value->value("v").toInteger(-1)!=1||value->value("kind").toString()!=QStringLiteral("clipboard-copy"))return {};
  const auto receiver=pid(value->value("receiver"));if(!receiver)return {};
  ChallengedRequest result{{value->value("nonce").toString(),value->value("destination").toString(),
     value->value("identity").toString(),*receiver},value->value("challenge").toString()};
  if(!result.valid()||result.wire()!=raw)return {};return result;
 }
};

// The owner must separately activate the exact published clipboard and
// supply the current-ownership predicate before both challenge and admit.
// Revocation is irreversible for that offer but never revokes a transfer
// already admitted to the real source worker.
class Gate{
 Offer offered;QString challenge;
 bool armed=false,revoked=false,waiting=false,active_=false;
public:
 explicit Gate(Offer offer):offered(std::move(offer)){}
 bool activate(bool owned){
  if(armed||revoked||!owned||!offered.valid())return false;
  armed=true;return true;
 }
 bool accepting()const{return armed&&!revoked;}
 bool retired()const{return revoked;}
 bool pending()const{return waiting;}
 bool active()const{return active_;}
 bool begin(const QString&fresh,bool owned){
  if(!accepting()||waiting||active_||!owned||!hex(fresh,64))return false;
  challenge=fresh;waiting=true;return true;
 }
 std::optional<Request> admit(ChallengedRequest input,Peer credentials,bool owned){
  if(!accepting()||!owned||!waiting||active_||!input.valid()||
     credentials.uid!=::geteuid()||credentials.pid!=input.request.receiver||
     input.request.nonce!=offered.nonce||input.challenge!=challenge)return {};
  challenge.clear();waiting=false;active_=true;return std::move(input.request);
 }
 void abandon(){if(waiting){waiting=false;challenge.clear();}}
 bool release(){if(!active_)return false;active_=false;return true;}
 void revoke(){revoked=true;armed=false;abandon();}
};

class Source final:public QObject{
 QLocalServer listener;
 QPointer<QLocalSocket> connection;
 QTimer timeout;
 Offer offered;
 Gate gate;
 SingleFrame frame;
 quint64 serial=0,activeLease=0;bool issued=false;
 std::function<bool()> owns;
 std::function<void(Request,QLocalSocket*,quint64)> admitted;
 void resetConnection(){
  timeout.stop();frame=SingleFrame{};
  const auto socket=connection;connection.clear();
  if(socket){socket->disconnect(this);socket->abort();socket->deleteLater();}
 }
 void rejectHandshake(){
  if(gate.active())return;
  gate.abandon();resetConnection();
 }
 void consume(){
  if(!connection||!gate.pending()||gate.active())return;
  const auto bytes=connection->read(maxFrame+1);
  if(bytes.isEmpty())return;
  if(!frame.append(bytes)||connection->bytesAvailable()!=0){rejectHandshake();return;}
  if(!frame.ready())return;
  auto request=ChallengedRequest::decode(frame.value());const auto credentials=peer(connection);
  if(!request||!credentials){rejectHandshake();return;}
  QPointer<Source> guard(this);const bool current=owns&&owns();
  if(!guard)return;
  if(!current){revoke();return;}
  auto receipt=gate.admit(std::move(*request),*credentials,current);
  if(!receipt){rejectHandshake();return;}
  timeout.stop();frame=SingleFrame{};
  if(++serial==0)++serial;activeLease=serial;
  // Task owns all subsequent socket frames. Only its exact lease owner
  // may release admission, after both native work and receipt transport.
  connection->disconnect(this);
  auto callback=admitted;const auto socket=connection;
  if(callback&&socket)callback(std::move(*receipt),socket.data(),activeLease);
 }
 void incoming(){
  while(listener.hasPendingConnections()){
   QPointer<QLocalSocket> candidate=listener.nextPendingConnection();
   if(!candidate)break;
   if(!gate.accepting()||gate.active()||connection||!peer(candidate)){
    candidate->abort();candidate->deleteLater();continue;
   }
   QPointer<Source> guard(this);const bool current=owns&&owns();
   if(!guard)return;
   if(!current){if(candidate){candidate->abort();candidate->deleteLater();}revoke();return;}
   if(!candidate)return;
   const auto challenge=randomHex(4);
   if(!gate.begin(challenge,current)){candidate->abort();candidate->deleteLater();continue;}
   connection=candidate;candidate->setParent(this);candidate->setReadBufferSize(maxFrame+1);
   timeout.start(handshakeMs);
   connect(candidate,&QLocalSocket::readyRead,this,[this]{consume();});
   connect(candidate,&QLocalSocket::disconnected,this,[this]{rejectHandshake();});
   connect(candidate,&QLocalSocket::errorOccurred,this,[this](auto){rejectHandshake();});
   connect(candidate,&QObject::destroyed,this,[this]{connection.clear();rejectHandshake();});
   if(!sendFrame(candidate,challenge.toLatin1())){if(guard)rejectHandshake();return;}
   if(guard)consume();return;
  }
 }
public:
 Source(int items,std::function<bool()> ownership,std::function<void(Request,QLocalSocket*,quint64)> accepted,QObject*parent=nullptr)
  :QObject(parent),offered(Offer::create(items)),gate(offered),owns(std::move(ownership)),admitted(std::move(accepted)){
  timeout.setSingleShot(true);connect(&timeout,&QTimer::timeout,this,[this]{rejectHandshake();});
  listener.setSocketOptions(QLocalServer::AbstractNamespaceOption);listener.setMaxPendingConnections(1);
  connect(&listener,&QLocalServer::newConnection,this,[this]{incoming();});
 }
 QByteArray listen(){
  // Listener is initially inert; clipboard publication must activate
  // the exact source-owned offer after setMimeData ownership is proven.
  if(issued||!offered.valid()||!owns||!admitted||listener.isListening()||gate.retired())return {};
  issued=true;if(!listener.listen(offered.address))return {};return offered.wire();
 }
 bool activate(){
  if(!listener.isListening())return false;
  QPointer<Source> guard(this);const bool current=owns&&owns();
  if(!guard)return false;
  if(!current){revoke();return false;}
  return gate.activate(current);
 }
 void revoke(){
  gate.revoke();listener.close();
  if(!gate.active())resetConnection();
  while(listener.hasPendingConnections()){
   if(auto*socket=listener.nextPendingConnection()){socket->abort();socket->deleteLater();}
   else break;
  }
 }
 bool finish(quint64 lease){
  if(!lease||activeLease!=lease||!gate.release())return false;
  activeLease=0;resetConnection();
  // The active native task can finish after clipboard ownership loss.
  // Do not reactivate a revoked offer, even if old MIME is restored.
  if(gate.accepting()){
   QPointer<Source> guard(this);const bool current=owns&&owns();
   if(guard&&!current)revoke();
  }
  return true;
 }
 bool accepting()const{return gate.accepting();}
 bool active()const{return gate.active();}
};

// Start only for an actual Paste with a receiver-pinned destination.
// A remote challenge is required before the one request is sent.
class Target final:public QObject{
 QLocalSocket socket;
 QTimer timeout;
 Offer offered;
 Request request;
 SingleFrame frame;
 bool authenticated=false,terminal=false,delivered=false;
 std::function<void(QLocalSocket*)> ready;
 std::function<void(QString)> failed;
 void reject(QString message){
  if(terminal||delivered)return;
  terminal=true;timeout.stop();socket.disconnect(this);QPointer<Target> guard(this);
  auto callback=std::move(failed);socket.abort();if(guard&&callback)callback(std::move(message));
 }
 void consume(){
  if(terminal||delivered||!authenticated)return;
  const auto bytes=socket.read(66);
  if(bytes.isEmpty())return;
  if(bytes.size()>65-frame.value().size()||!frame.append(bytes)||socket.bytesAvailable()!=0){reject("Invalid MTP clipboard challenge");return;}
  if(!frame.ready()){if(frame.value().size()==65)reject("Invalid MTP clipboard challenge");return;}
  const auto challenge=QString::fromLatin1(frame.value());
  if(!hex(challenge,64)){reject("Invalid MTP clipboard challenge");return;}
  const auto raw=ChallengedRequest{request,challenge}.wire();
  QPointer<Target> guard(this);
  if(!sendFrame(&socket,raw)){if(guard)reject("MTP clipboard request failed");return;}
  if(!guard||terminal)return;
  delivered=true;timeout.stop();socket.disconnect(this);socket.setReadBufferSize(maxFrame+1);
  auto callback=std::move(ready);if(callback)callback(&socket);
 }
public:
 Target(Offer offer,QString destination,QString identity,std::function<void(QLocalSocket*)> authenticatedSource,
        std::function<void(QString)> rejected,QObject*parent=nullptr)
  :QObject(parent),offered(std::move(offer)),request{offered.nonce,std::move(destination),std::move(identity),::getpid()},
   ready(std::move(authenticatedSource)),failed(std::move(rejected)){
  timeout.setSingleShot(true);connect(&timeout,&QTimer::timeout,this,[this]{reject("MTP clipboard source handshake expired");});
  socket.setSocketOptions(QLocalSocket::AbstractNamespaceOption);socket.setReadBufferSize(65);
  connect(&socket,&QLocalSocket::errorOccurred,this,[this](auto){reject("MTP clipboard source unavailable or busy");});
  connect(&socket,&QLocalSocket::disconnected,this,[this]{reject("MTP clipboard source disconnected");});
  connect(&socket,&QLocalSocket::readyRead,this,[this]{consume();});
  connect(&socket,&QLocalSocket::connected,this,[this]{
   const auto credentials=peer(&socket);
   if(!credentials||credentials->pid!=offered.source){reject("MTP clipboard source identity changed");return;}
   authenticated=true;consume();
  });
 }
 void start(){
  if(terminal||delivered||socket.state()!=QLocalSocket::UnconnectedState)return;
  if(!offered.valid()||!request.valid()||!ready){reject("Invalid MTP clipboard capability");return;}
  timeout.start(handshakeMs);socket.connectToServer(offered.address);
 }
 void cancel(){if(delivered)socket.abort();else reject("MTP clipboard copy cancelled");}
};
}
