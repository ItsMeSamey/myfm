#pragma once
// Copy-only, same-user cooperative MTP drag handshake. The ordinary
// drag/drop owner must separately admit an actual Drop and native Copy
// completion, then revalidate its existing MTP session and destination.
// No generic file URI, device access, filesystem cache or second worker.
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QRandomGenerator>
#include <QTimer>
#include <functional>
#include <initializer_list>
#include <utility>
#include <limits>
#include <optional>
#include <sys/socket.h>
#include <unistd.h>

namespace MtpDragCapability {
inline constexpr char mime[]="application/x-myfm-mtp-copy-v1";
inline constexpr qsizetype maxFrame=32768;
inline constexpr int maxItems=128;
inline constexpr int handshakeMs=4000;

inline bool hex(const QString& value,qsizetype size){
 if(value.size()!=size)return false;
 for(auto c:value)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;
 return true;
}
inline QString randomHex(int words){
 QString text;text.reserve(words*16);
 for(int i=0;i<words;++i)text+=QString::number(QRandomGenerator::system()->generate64(),16).rightJustified(16,QChar('0'));
 return text;
}
inline bool exactKeys(const QJsonObject& object,std::initializer_list<const char*> keys){
 if(object.size()!=qsizetype(keys.size()))return false;
 for(auto k:keys)if(!object.contains(QLatin1StringView(k)))return false;
 return true;
}
inline std::optional<QJsonObject> parse(const QByteArray& raw){
 if(raw.isEmpty()||raw.size()>maxFrame||raw.contains('\n')||raw.contains('\0'))return {};
 QJsonParseError error;
 const auto doc=QJsonDocument::fromJson(raw,&error);
 if(error.error!=QJsonParseError::NoError||!doc.isObject())return {};
 return doc.object();
}
inline QByteArray encode(const QJsonObject& object){
 auto data=QJsonDocument(object).toJson(QJsonDocument::Compact);
 return data.size()<=maxFrame?data:QByteArray{};
}
inline std::optional<quint64> decimal(const QJsonValue& value,bool positive=false){
 if(!value.isString())return {};
 const auto text=value.toString();bool ok=false;
 const auto n=text.toULongLong(&ok);
 if(!ok||(positive&&!n)||QString::number(n)!=text)return {};
 return n;
}
inline std::optional<pid_t> pid(const QJsonValue& value){
 const auto n=decimal(value,true);
 if(!n||*n>quint64(std::numeric_limits<pid_t>::max()))return {};
 return pid_t(*n);
}
inline bool directoryReceipt(const QString& value){
 const auto parts=value.split(':');
 if(parts.size()!=2)return false;
 return decimal(QJsonValue(parts[0])).has_value()&&decimal(QJsonValue(parts[1]),true).has_value();
}
inline bool destinationPath(const QString& path){
 if(!path.startsWith('/')||path.contains(QChar(0))||QDir::cleanPath(path)!=path)return false;
 const auto native=QFile::encodeName(path);
 return !native.isEmpty()&&native.size()<4096&&QFile::decodeName(native)==path;
}
struct Peer {pid_t pid=0;uid_t uid=uid_t(-1);};
inline std::optional<Peer> peer(const QLocalSocket* socket){
 if(!socket||socket->socketDescriptor()<0)return {};
 struct ucred credentials{};socklen_t len=sizeof(credentials);
 if(::getsockopt(int(socket->socketDescriptor()),SOL_SOCKET,SO_PEERCRED,&credentials,&len)!=0||
    len!=sizeof(credentials)||credentials.pid<=0||credentials.uid!=::geteuid())return {};
 return Peer{credentials.pid,credentials.uid};
}
struct Offer {
 QString address,nonce;pid_t source=0;int items=0;
 static Offer create(int count){
  if(count<1||count>maxItems)return {};
  return {"myfm-mtp-copy-v1-"+randomHex(2),randomHex(4),::getpid(),count};
 }
 bool valid()const{
  constexpr auto prefix="myfm-mtp-copy-v1-";
  return address.startsWith(QLatin1StringView(prefix))&&hex(address.mid(qstrlen(prefix)),32)&&
    hex(nonce,64)&&source>0&&items>0&&items<=maxItems;
 }
 QByteArray wire()const{
  if(!valid())return {};
  return encode({{"v",1},{"address",address},{"nonce",nonce},{"source",QString::number(source)},{"items",items}});
 }
 static std::optional<Offer> decode(const QByteArray& raw){
  const auto value=parse(raw);
  if(!value||!exactKeys(*value,{"v","address","nonce","source","items"})||value->value("v").toInteger(-1)!=1)return {};
  const auto source=pid(value->value("source"));
  const auto items=value->value("items").toInteger(-1);
  if(!source||items<1||items>maxItems)return {};
  Offer offer{value->value("address").toString(),value->value("nonce").toString(),*source,int(items)};
  if(!offer.valid()||offer.wire()!=raw)return {};
  return offer;
 }
};
struct Request {
 QString nonce,destination,identity;pid_t receiver=0;
 bool valid()const{return hex(nonce,64)&&destinationPath(destination)&&directoryReceipt(identity)&&receiver>0;}
 QByteArray wire()const{
  if(!valid())return {};
  return encode({{"v",1},{"nonce",nonce},{"receiver",QString::number(receiver)},{"destination",destination},{"identity",identity}});
 }
 static std::optional<Request> decode(const QByteArray& raw){
  const auto value=parse(raw);
  if(!value||!exactKeys(*value,{"v","nonce","receiver","destination","identity"})||value->value("v").toInteger(-1)!=1)return {};
  const auto receiver=pid(value->value("receiver"));
  if(!receiver)return {};
  Request request{value->value("nonce").toString(),value->value("destination").toString(),value->value("identity").toString(),*receiver};
  if(!request.valid()||request.wire()!=raw)return {};
  return request;
 }
};
// Exactly one bounded newline-terminated JSON request; malformed or extra
// data cannot become a new request after the original capability is used.
class SingleFrame {
 QByteArray buffer;bool complete=false,invalid=false;
public:
 bool append(const QByteArray& bytes){
  if(invalid||complete||bytes.isEmpty()||bytes.size()>maxFrame+1-buffer.size()){invalid=true;return false;}
  buffer+=bytes;
  const auto at=buffer.indexOf('\n');
  if(at>=0){if(at!=buffer.size()-1||at<1||at>maxFrame){invalid=true;return false;}buffer.chop(1);complete=true;}
  else if(buffer.size()>maxFrame){invalid=true;return false;}
  return true;
 }
 bool ready()const{return complete&&!invalid;}
 const QByteArray& value()const{return buffer;}
};
// Pure one-use policy. The socket never conveys native drag authority;
// the source has to supply Copy from the *original* QDrag::exec.
class CopyGate {
 Offer offer;
 std::optional<Request> pending;
 enum class Native{Waiting,Copy,Denied};Native native=Native::Waiting;
 bool consumed=false;
public:
 explicit CopyGate(Offer value):offer(std::move(value)){}
 bool stage(Request request,Peer credentials){
  if(consumed||native==Native::Denied||pending||!offer.valid()||!request.valid()||
     credentials.uid!=::geteuid()||credentials.pid!=request.receiver||request.nonce!=offer.nonce)return false;
  pending=std::move(request);return true;
 }
 bool nativeFinished(Qt::DropAction action){
  if(consumed||native!=Native::Waiting)return false;
  native=action==Qt::CopyAction?Native::Copy:Native::Denied;
  if(native==Native::Denied)pending.reset();
  return native==Native::Copy;
 }
 std::optional<Request> take(){
  if(consumed||native!=Native::Copy||!pending)return {};
  consumed=true;return std::exchange(pending,std::nullopt);
 }
 bool staged()const{return !consumed&&native!=Native::Denied&&pending.has_value();}
 void abort(){consumed=true;pending.reset();native=Native::Denied;}
};
// No filesystem socket name: Linux abstract AF_UNIX, random address and
// separate nonce, same UID + source/receiver pid checked by the kernel.
// This is ownership fencing, not an isolation boundary against a hostile
// same-user process with access to the offered native drag capability.
// The pending request is not a transfer. On admission the caller must pin
// and verify the target itself and start its already-owned native worker.
class Source final:public QObject {
 QLocalServer listener;
 QPointer<QLocalSocket> connection;
 QTimer timeout;
 Offer offered;
 CopyGate gate;
 SingleFrame frame;
 bool terminal=false,admitted=false;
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
  auto request=gate.take();
  if(!request)return;
  if(!connection||connection->state()!=QLocalSocket::ConnectedState||connection->bytesAvailable()!=0){reject("MTP drag receiver disconnected or sent extra data");return;}
  admitted=true;listener.close();timeout.stop();
  // The admitted socket remains parent-owned, available to the actual
  // operation receipt channel. Rejected callbacks can no longer start work.
  connection->disconnect(this);
  auto callback=std::move(admit);if(callback)callback(std::move(*request),connection.data());
 }
 void consume(){
  if(!connection||terminal||admitted)return;
  const auto bytes=connection->read(maxFrame+1);
  if(bytes.isEmpty())return;
  if(!frame.append(bytes)||connection->bytesAvailable()!=0){reject("Malformed or repeated MTP drag request");return;}
  if(!frame.ready())return;
  auto request=Request::decode(frame.value());const auto credentials=peer(connection);
  if(!request||!credentials||!gate.stage(std::move(*request),*credentials)){reject("MTP drag capability refused");return;}
  if(!timeout.isActive())timeout.start(handshakeMs);
  tryAdmit();
 }
 void incoming(){
  while(listener.hasPendingConnections()){
   auto* candidate=listener.nextPendingConnection();
   if(!candidate)break;
   if(terminal||admitted||connection||!peer(candidate)){candidate->abort();candidate->deleteLater();continue;}
   connection=candidate;candidate->setParent(this);candidate->setReadBufferSize(maxFrame+1);
   // A connected but silent/partial peer must not retain a capability
   // indefinitely. No-peer native drags still have no handshake timer.
   if(!timeout.isActive())timeout.start(handshakeMs);
   connect(candidate,&QLocalSocket::readyRead,this,[this]{consume();});
   connect(candidate,&QLocalSocket::disconnected,this,[this]{reject("MTP drag receiver disconnected");});
   connect(candidate,&QLocalSocket::errorOccurred,this,[this](auto){reject("MTP drag receiver failed");});
   consume();
   // A callback may destroy the source owner; handle only the one admitted
   // candidate per event, without dereferencing this after callback.
   return;
  }
 }
public:
 Source(int items,std::function<void(Request,QLocalSocket*)> accepted,std::function<void(QString)> rejected,QObject* parent=nullptr)
  :QObject(parent),offered(Offer::create(items)),gate(offered),admit(std::move(accepted)),refuse(std::move(rejected)){
  timeout.setSingleShot(true);connect(&timeout,&QTimer::timeout,this,[this]{reject("MTP drag handshake expired");});
  listener.setSocketOptions(QLocalServer::AbstractNamespaceOption);
  listener.setMaxPendingConnections(1);
  connect(&listener,&QLocalServer::newConnection,this,[this]{incoming();});
 }
 QByteArray listen(){
  if(terminal||admitted||!offered.valid()||listener.isListening())return {};
  if(!listener.listen(offered.address))return {};
  return offered.wire();
 }
 void nativeFinished(Qt::DropAction action){
  if(terminal||admitted)return;
  if(!gate.nativeFinished(action)){reject("Native MTP drag did not finish as Copy");return;}
  if(!timeout.isActive())timeout.start(handshakeMs);
  tryAdmit();
 }
 bool requestStaged()const{return !terminal&&!admitted&&gate.staged();}
 void cancel(){reject("MTP drag cancelled");}
};
// A target starts this only from the actual Drop callback after pinning
// its local directory. This is an authenticated transport connection,
// not a receipt of transfer completion.
class Target final:public QObject {
 QLocalSocket socket;
 QTimer timeout;
 Offer offer;
 Request request;
 bool terminal=false,connected=false;
 std::function<void(QLocalSocket*)> ready;
 std::function<void(QString)> failed;
 void reject(QString error){
  if(terminal||connected)return;
  terminal=true;timeout.stop();socket.disconnect(this);socket.abort();
  auto callback=std::move(failed);if(callback)callback(std::move(error));
 }
public:
 Target(Offer value,QString destination,QString identity,
        std::function<void(QLocalSocket*)> authenticated,std::function<void(QString)> rejected,QObject* parent=nullptr)
  :QObject(parent),offer(std::move(value)),request{offer.nonce,std::move(destination),std::move(identity),::getpid()},
   ready(std::move(authenticated)),failed(std::move(rejected)){
  timeout.setSingleShot(true);
  connect(&timeout,&QTimer::timeout,this,[this]{reject("MTP source connection expired");});
  socket.setSocketOptions(QLocalSocket::AbstractNamespaceOption);socket.setReadBufferSize(maxFrame+1);
  connect(&socket,&QLocalSocket::errorOccurred,this,[this](auto){reject("MTP source unavailable");});
  connect(&socket,&QLocalSocket::disconnected,this,[this]{reject("MTP source disconnected");});
  connect(&socket,&QLocalSocket::connected,this,[this]{
   const auto credentials=peer(&socket);
   if(!credentials||credentials->pid!=offer.source){reject("MTP source identity changed");return;}
   auto raw=request.wire();
   if(raw.isEmpty()){reject("Invalid MTP destination");return;}raw+='\n';
   if(socket.write(raw)!=raw.size()){reject("MTP source handshake failed");return;}
   connected=true;timeout.stop();socket.disconnect(this);
   auto callback=std::move(ready);if(callback)callback(&socket);
  });
 }
 void start(){
  if(terminal||connected||socket.state()!=QLocalSocket::UnconnectedState)return;
  if(!offer.valid()||!request.valid()){reject("Invalid MTP drag capability");return;}
  timeout.start(handshakeMs);socket.connectToServer(offer.address);
 }
 void cancel(){if(connected)socket.abort();else reject("MTP copy cancelled");}
};
}
