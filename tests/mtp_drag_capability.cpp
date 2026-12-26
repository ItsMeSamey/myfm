// Synthetic process-bound Linux abstract AF_UNIX handshake. No MyFM
// Window, USB worker, file copy, user session or filesystem socket.
#include "../ui/mtp_drag_capability.hpp"
#include <QCoreApplication>
#include <QJsonArray>
#include <QSocketNotifier>
#include <cstdio>
#include <cstdlib>
using namespace MtpDragCapability;

static void line(const QByteArray& text){
 std::fwrite(text.constData(),1,size_t(text.size()),stdout);
 std::fputc('\n',stdout);std::fflush(stdout);
}
static int pure(){
 const auto offer=Offer::create(2);
 if(!offer.valid()||!Offer::decode(offer.wire())||Offer::create(0).valid()||Offer::create(129).valid())return 1;
 auto extra=QJsonDocument::fromJson(offer.wire()).object();extra["rows"]=QJsonArray{};
 if(Offer::decode(encode(extra))||Offer::decode(offer.wire()+"\n")||Offer::decode(QByteArray(maxFrame+1,'a')))return 2;
 const Request request{offer.nonce,"/synthetic/target","0:12",::getpid()};
 if(!request.valid()||!Request::decode(request.wire()))return 3;
 for(const auto& identity:{"01:2","1:0","1:02","1:2:3","-1:2","1:18446744073709551616"})
  if(directoryReceipt(QString::fromLatin1(identity)))return 4;
 for(const auto& dest:{"relative","/x/../target","/x//target"})
  if(destinationPath(QString::fromLatin1(dest)))return 5;
 const Peer owner{::getpid(),::geteuid()};
 auto wrong=request;wrong.nonce[0]=offer.nonce[0]==QChar('0')?QChar('1'):QChar('0');
 auto other=request;other.receiver=owner.pid+1;
 CopyGate gate(offer);
 if(gate.stage(wrong,owner)||gate.stage(other,owner)||gate.stage(request,Peer{owner.pid,uid_t(owner.uid+1)})||
    !gate.stage(request,owner)||gate.take()||gate.stage(request,owner))return 6;
 if(!gate.nativeFinished(Qt::CopyAction)||!gate.take()||gate.take()||gate.stage(request,owner))return 7;
 CopyGate denied(offer);if(!denied.stage(request,owner)||denied.nativeFinished(Qt::IgnoreAction)||denied.take())return 8;
 CopyGate moved(offer);if(moved.nativeFinished(Qt::MoveAction)||moved.stage(request,owner)||moved.take())return 9;
 CopyGate early(offer);if(!early.nativeFinished(Qt::CopyAction)||early.take()||!early.stage(request,owner)||!early.take())return 10;
 CopyGate abandon(offer);if(!abandon.stage(request,owner))return 11;abandon.abort();if(abandon.nativeFinished(Qt::CopyAction)||abandon.take())return 12;
 SingleFrame split;const auto raw=request.wire();
 if(!split.append(raw.left(7))||split.ready()||!split.append(raw.mid(7)+"\n")||!split.ready()||split.value()!=raw||split.append("again\n"))return 13;
 SingleFrame duplicate;if(duplicate.append(raw+"\n"+raw+"\n")||duplicate.ready())return 14;
 SingleFrame longFrame;if(longFrame.append(QByteArray(maxFrame+2,'x')))return 15;
 line("MTP_DRAG_POLICY_PASS exact syntax bounded frame same UID PID nonce native Copy one-use");
 return 0;
}
static int source(QCoreApplication& app){
 Source* sourcePtr=nullptr;
 Source server(2,[&](Request request,QLocalSocket* socket){
  if(request.destination!="/synthetic/target"||request.identity!="0:12"){app.exit(21);return;}
  line("ADMITTED "+QByteArray::number(request.receiver));
  if(socket->write("DONE\n")!=5){app.exit(22);return;}socket->flush();
  QTimer::singleShot(100,&app,[&]{app.exit(0);});
 },[&](QString why){line("REJECTED "+why.toUtf8());app.exit(0);});
 sourcePtr=&server;
 const auto offer=server.listen();
 if(offer.isEmpty())return 23;
 line("OFFER "+offer.toBase64());
 // Test-only observation of a valid staged request, without inventing a
 // transfer receipt or depending on a race with a disconnect.
 QTimer stagedProbe;stagedProbe.setInterval(10);
 QObject::connect(&stagedProbe,&QTimer::timeout,&app,[&]{if(server.requestStaged()){stagedProbe.stop();line("STAGED");}});
 stagedProbe.start();
 QSocketNotifier stdinReady(0,QSocketNotifier::Read);
 QByteArray input;
 QObject::connect(&stdinReady,&QSocketNotifier::activated,&app,[&]{
  char bytes[32];const auto n=::read(0,bytes,sizeof(bytes));
  if(n<=0){stdinReady.setEnabled(false);return;}
  input.append(bytes,qsizetype(n));if(input.size()>32){app.exit(24);return;}
  if(!input.endsWith('\n'))return;
  stdinReady.setEnabled(false);
  if(input=="COPY\n")sourcePtr->nativeFinished(Qt::CopyAction);
  else if(input=="IGNORE\n")sourcePtr->nativeFinished(Qt::IgnoreAction);
  else app.exit(24);
 });
 QTimer::singleShot(10000,&app,[&]{app.exit(25);});return app.exec();
}
static int target(QCoreApplication& app,const QByteArray& encoded,const QString& mode){
 auto offered=Offer::decode(QByteArray::fromBase64(encoded));
 if(!offered)return 30;
 if(mode=="badnonce"){offered->nonce[0]=offered->nonce[0]==QChar('0')?QChar('1'):QChar('0');} // synthetic nonce; never a real offer outside this fixture
 if(mode=="badsource"){++offered->source;}
 // A silent/partial request must be retired even if the native drag
 // never returns yet. Use the actual abstract transport, not a mock.
 if(mode=="silent"||mode=="partial"){
  QLocalSocket socket;socket.setSocketOptions(QLocalSocket::AbstractNamespaceOption);
  QObject::connect(&socket,&QLocalSocket::connected,&app,[&]{
   const auto credentials=peer(&socket);
   if(!credentials||credentials->pid!=offered->source){app.exit(35);return;}
   if(mode=="partial"){
    const Request request{offered->nonce,"/synthetic/target","0:12",::getpid()};
    const auto prefix=request.wire().left(12);
    if(prefix.size()!=12||socket.write(prefix)!=prefix.size()){app.exit(36);return;}
    socket.flush();
   }
   line("CONNECTED");
  });
  QObject::connect(&socket,&QLocalSocket::disconnected,&app,[&]{line("DISCONNECTED");app.exit(0);});
  QTimer::singleShot(0,&app,[&]{socket.connectToServer(offered->address);});
  QTimer::singleShot(10000,&app,[&]{app.exit(37);});return app.exec();
 }
 QByteArray response;
 QSocketNotifier stdinReady(0,QSocketNotifier::Read);stdinReady.setEnabled(false);
 Target target(*offered,"/synthetic/target","0:12",[&](QLocalSocket* socket){
  line("CONNECTED");
  if(mode=="disconnect"){
   // Wait for the parent to observe STAGED at the actual source. Only
   // then disconnect, so the source has a definite pending receipt.
   QObject::connect(&stdinReady,&QSocketNotifier::activated,&app,[&,socket]{
    char bytes[32];const auto n=::read(0,bytes,sizeof(bytes));
    if(n!=11||QByteArray(bytes,n)!="DISCONNECT\n"){app.exit(38);return;}
    stdinReady.setEnabled(false);socket->abort();app.exit(0);
   });
   stdinReady.setEnabled(true);return;
  }
  auto read=[&,socket]{
   response+=socket->readAll();
   if(response=="DONE\n"){line("DONE");app.exit(0);}
   else if(response.size()>5||!QByteArray("DONE\n").startsWith(response))app.exit(31);
  };
  QObject::connect(socket,&QLocalSocket::readyRead,&app,read);
  QObject::connect(socket,&QLocalSocket::disconnected,&app,[&,read]{
   read();if(response!="DONE\n"){line("DISCONNECTED");app.exit(mode=="valid"?32:0);}
  });
  read();
 },[&](QString why){line("TARGET_REJECTED "+why.toUtf8());app.exit(mode=="valid"?33:0);});
 QTimer::singleShot(0,&app,[&]{target.start();});
 QTimer::singleShot(10000,&app,[&]{app.exit(34);});return app.exec();
}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);
 if(argc==2&&QByteArray(argv[1])=="--pure")return pure();
 if(argc==2&&QByteArray(argv[1])=="--source")return source(app);
 if(argc==4&&QByteArray(argv[1])=="--target")return target(app,argv[2],QString::fromLatin1(argv[3]));
 return 99;
}
