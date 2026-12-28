#include "../ui/mtp_deferred_drop.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QSocketNotifier>
#include <cstdio>
#include <memory>
namespace D=MtpDeferredDrop;
using namespace MtpDragCapability;
static void line(const QByteArray& text){std::fwrite(text.constData(),1,size_t(text.size()),stdout);std::fputc('\n',stdout);std::fflush(stdout);}
static int pure(){
 auto offer=D::Offer::create(2);if(!D::Offer::decode(offer.wire())||D::Offer::decode(MtpDragCapability::Offer::create(2).wire()))return 1;
 Request request{offer.nonce,"/synthetic/target","0:12",::getpid()};
 const Peer peer{::getpid(),::geteuid()};const QString secret(32,'a');
 if(!D::reserveDecode(D::reserveWire(request))||D::reserveDecode(request.wire()))return 2;
 D::Gate gate(offer);auto wrong=request;wrong.receiver++;
 if(gate.reserve(wrong,peer,secret)||gate.reserve(request,Peer{peer.pid,uid_t(peer.uid+1)},secret))return 3;
 auto ack=gate.reserve(request,peer,secret);
 if(!ack||!D::Decision::decode(ack->wire())||gate.take()||gate.reserve(request,peer,secret))return 4;
 if(!gate.nativeFinished(Qt::CopyAction)||gate.take())return 5;
 if(gate.decide({D::Kind::Copy,offer.nonce,QString(32,'b')})||!gate.decide({D::Kind::Copy,offer.nonce,secret})||gate.decide({D::Kind::Copy,offer.nonce,secret})||!gate.take()||gate.take())return 6;
 D::Gate early(offer);if(early.nativeFinished(Qt::CopyAction)||early.reserve(request,peer,secret))return 7;
 D::Gate late(offer);if(!late.reserve(request,peer,secret)||!late.decide({D::Kind::Copy,offer.nonce,secret})||late.take()||!late.nativeFinished(Qt::CopyAction)||!late.take())return 8;
 D::Gate denied(offer);if(!denied.reserve(request,peer,secret)||denied.nativeFinished(Qt::IgnoreAction)||denied.take())return 9;
 D::Gate cancel(offer);if(!cancel.reserve(request,peer,secret)||!cancel.nativeFinished(Qt::CopyAction)||!cancel.decide({D::Kind::Reject,offer.nonce,secret})||cancel.take())return 10;
 D::Gate eof(offer);if(!eof.reserve(request,peer,secret))return 11;eof.abort();if(eof.take()||eof.decide({D::Kind::Copy,offer.nonce,secret}))return 12;
 line("DEFERRED_POLICY_PASS version separation, original native Copy, reserve challenge, explicit decision, one-use and denial");return 0;
}
static bool spin(std::function<bool()> predicate,int timeout=5000){
 QElapsedTimer elapsed;elapsed.start();
 while(!predicate()&&elapsed.elapsed()<timeout){QEventLoop loop;QTimer::singleShot(5,&loop,&QEventLoop::quit);loop.exec();}
 return predicate();
}
static int sameProcess(){
 int reserves=0,admits=0,refusals=0;bool valid=true;
 auto verify=[&](const Request& r){++reserves;return valid&&r.destination=="/synthetic/target"&&r.identity=="0:12";};
 auto accept=[&](Request r,QLocalSocket*){if(r.destination!="/synthetic/target")std::abort();++admits;};
 auto refuse=[&](QString){++refusals;};
 {
  D::Source source(1,verify,accept,refuse);
  const auto wire=source.listen();auto offered=D::Offer::decode(wire);if(!offered||!source.offerMatches(wire)||source.offerMatches(wire+"x")||source.offerMatches({})||!source.listen().isEmpty())return 21;
  D::Target target(*offered,"/synthetic/target","0:12",[](QString){std::abort();});
  if(!target.reserve()||!source.held()||reserves!=1||admits||refusals)return 22;
  source.nativeFinished(Qt::CopyAction);if(admits)return 23;
  // A real reservation survives longer than the initial transport timeout.
  QEventLoop loop;QTimer::singleShot(handshakeMs+100,&loop,&QEventLoop::quit);loop.exec();
  if(!source.held()||!target.held()||admits||refusals)return 24;
  if(!target.commit()||target.commit()||!spin([&]{return admits==1;})||source.offerMatches(wire))return 25;
 }
 {
  D::Source source(1,verify,accept,refuse);auto offered=D::Offer::decode(source.listen());
  D::Target target(*offered,"/synthetic/target","0:12",{});
  if(!target.reserve())return 26;source.nativeFinished(Qt::CopyAction);target.cancel();
  if(!spin([&]{return refusals==1;})||admits!=1||source.held())return 27;
 }
 {
  bool revoked=false;D::Source source(1,verify,accept,refuse);auto offered=D::Offer::decode(source.listen());
  D::Target target(*offered,"/synthetic/target","0:12",[&](QString){revoked=true;});
  if(!target.reserve())return 28;source.nativeFinished(Qt::CopyAction);source.cancel();
  if(!spin([&]{return revoked;})||target.commit()||refusals!=2||admits!=1)return 29;
 }
 {
  D::Source source(1,verify,accept,refuse);auto offered=D::Offer::decode(source.listen());
  auto target=std::make_unique<D::Target>(*offered,"/synthetic/target","0:12",std::function<void(QString)>{});
  if(!target->reserve())return 30;source.nativeFinished(Qt::CopyAction);target.reset();
  if(!spin([&]{return refusals==3;})||admits!=1)return 31;
 }
 {
  D::Source source(1,verify,accept,refuse);auto offered=D::Offer::decode(source.listen());
  D::Target target(*offered,"/synthetic/target","0:12",{});
  if(!target.reserve()||!target.commit()||!spin([&]{return source.held();},200)||admits!=1)return 32;
  source.nativeFinished(Qt::CopyAction);if(!spin([&]{return admits==2;}))return 33;
 }
 {
  valid=false;D::Source source(1,verify,accept,refuse);auto offered=D::Offer::decode(source.listen());
  D::Target target(*offered,"/synthetic/target","0:12",{});
  if(target.reserve()||refusals!=4||admits!=2)return 34;
 }
 line("DEFERRED_SAME_PROCESS_PASS real abstract socket reserve, no user deadline, commit order, decline, revoke, EOF and failed pin");return 0;
}
static int source(QCoreApplication& app){
 D::Source server(1,[](const Request& r){if(r.destination!="/synthetic/target"||r.identity!="0:12")return false;line("RESERVED");return true;},
  [&](Request,QLocalSocket* socket){line("ADMITTED");socket->write("DONE\n");socket->flush();QTimer::singleShot(30,&app,[&]{app.exit(0);});},
  [&](QString why){line("REJECTED "+why.toUtf8());app.exit(0);});
 const auto offer=server.listen();if(offer.isEmpty())return 40;line("OFFER "+offer.toBase64());
 QSocketNotifier input(0,QSocketNotifier::Read);QByteArray buffer;
 QObject::connect(&input,&QSocketNotifier::activated,&app,[&]{
  char b[32];auto n=::read(0,b,sizeof b);if(n<=0){input.setEnabled(false);return;}buffer.append(b,qsizetype(n));
  if(buffer.endsWith('\n')){input.setEnabled(false);if(buffer=="COPY\n")server.nativeFinished(Qt::CopyAction);else if(buffer=="IGNORE\n")server.nativeFinished(Qt::IgnoreAction);else app.exit(41);}
 });
 QTimer::singleShot(15000,&app,[&]{app.exit(42);});return app.exec();
}
static int target(QCoreApplication& app,const QByteArray& encoded,const QString& mode){
 auto offer=D::Offer::decode(QByteArray::fromBase64(encoded));if(!offer)return 50;
 if(mode=="bad-source")++offer->source;
 if(mode=="bad-nonce")offer->nonce=QString(64,'b');
 bool revoked=false;
 D::Target target(*offer,"/synthetic/target","0:12",[&](QString){revoked=true;line("REVOKED");app.exit(0);});
 if(!target.reserve()){line("RESERVATION_FAILED");return mode.startsWith("bad-")?0:51;}
 line("HELD");
 if(mode=="cancel"){target.cancel();return 0;}
 if(mode=="eof")return 0;
 if(mode!="copy"&&mode!="wait")return 52;
 QSocketNotifier input(0,QSocketNotifier::Read);QByteArray buffer;
 QObject::connect(&input,&QSocketNotifier::activated,&app,[&]{
  char b[32];auto n=::read(0,b,sizeof b);if(n<=0){input.setEnabled(false);return;}buffer.append(b,qsizetype(n));
  if(buffer.endsWith('\n')){
   input.setEnabled(false);if(buffer!="COPY\n"){app.exit(53);return;}
   auto* socket=target.commit();if(!socket){app.exit(54);return;}
   QObject::connect(socket,&QLocalSocket::readyRead,&app,[socket,&app]{if(socket->readAll()=="DONE\n"){line("DONE");app.exit(0);}else app.exit(55);});
  }
 });
 QTimer::singleShot(15000,&app,[&]{app.exit(revoked?0:56);});return app.exec();
}
int main(int argc,char** argv){
 QCoreApplication app(argc,argv);const auto args=app.arguments();
 if(args.value(1)=="--pure")return pure();if(args.value(1)=="--same-process")return sameProcess();
 if(args.value(1)=="--source")return source(app);
 if(args.value(1)=="--target")return target(app,args.value(2).toLatin1(),args.value(3));
 return 90;
}
