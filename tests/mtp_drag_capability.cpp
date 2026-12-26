// Synthetic process-bound Linux abstract AF_UNIX handshake. No MyFM
// Window, USB worker, file copy, user session or filesystem socket.
#include "../ui/mtp_drag_task.hpp"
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
static int taskPolicy(){
 const Reply accepted{ReplyKind::Accepted,0,2,false,false,{}};
 const Reply one{ReplyKind::Progress,1,2,false,false,{}};
 const Reply two{ReplyKind::Progress,2,2,false,false,{}};
 const Reply finished{ReplyKind::Finished,2,2,true,false,{}};
 const Reply refused{ReplyKind::Finished,0,2,false,false,"Unavailable"};
 const Reply cancelled{ReplyKind::Finished,1,2,false,true,"Stopped"};
 ReplyState state(2);
 if(state.admit(one)||state.admit(finished)||!state.admit(accepted)||state.admit(accepted)||
    !state.admit(one)||state.admit(one)||!state.admit(two)||state.admit(one)||
    !state.admit(finished)||state.admit(finished)||state.done()!=2)return 40;
 ReplyState deny(2);if(!deny.admit(refused)||deny.accepted()||!deny.finished())return 41;
 ReplyState stop(2);if(stop.admit(cancelled)||!stop.admit(accepted)||!stop.admit(one)||!stop.admit(cancelled)||!stop.finished())return 42;
 if(Reply{ReplyKind::Finished,2,2,false,true,"Stopped"}.valid()||
    Reply{ReplyKind::Finished,1,2,true,false,{}}.valid()||
    Reply::decode(accepted.wire()+" ")||Reply::decode(QByteArray(maxFrame+1,'x')))return 43;
 ReplyFrames frames;ReplyState stream(2);
 auto apply=[&](const Reply& reply){return stream.admit(reply);};
 auto wire=accepted.wire()+'\n'+one.wire()+'\n'+two.wire()+'\n'+finished.wire()+'\n';
 if(!frames.append(wire.left(9),apply)||frames.empty()||!frames.append(wire.mid(9),apply)||
    !frames.empty()||!stream.finished()||frames.append(finished.wire()+'\n',apply))return 44;
 ReplyFrames huge;if(huge.append(QByteArray(maxFrame+2,'x'),apply))return 45;
 const Reply escaped{ReplyKind::Finished,0,2,false,false,QString(maxErrorBytes,QChar(1))};
 const auto escapedWire=escaped.wire();const auto decoded=Reply::decode(escapedWire);
 if(escapedWire.size()>maxFrame||!decoded||decoded->error!=escaped.error)return 46;
 line("MTP_TASK_POLICY_PASS admission monotonic progress refusal cancellation exact terminal bounded frames escaped error");return 0;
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
static int taskSource(QCoreApplication& app,const QString& mode){
 QPointer<SourceTask> task;bool completed=false;
 QSocketNotifier retirement(0,QSocketNotifier::Read);retirement.setEnabled(false);
 Source server(2,[&](Request request,QLocalSocket* socket){
  if(request.destination!="/synthetic/target"||request.identity!="0:12"){app.exit(50);return;}
  if(mode=="badreceipt"||mode=="noack"){
   QObject::connect(socket,&QLocalSocket::disconnected,&app,[&]{app.exit(0);});
   if(mode=="badreceipt"){
    const Reply ok{ReplyKind::Accepted,0,2,false,false,{}};
    const Reply impossible{ReplyKind::Progress,1,3,false,false,{}};
    if(!sendFrame(socket,ok.wire())||!sendFrame(socket,impossible.wire())){app.exit(51);return;}
    socket->flush();
   }
   return;
  }
  task=new SourceTask(socket,2,[&]{
   if(mode!="cancel"||completed){app.exit(52);return;}
   completed=true;line("TASK_SOURCE_CANCELLED 1");
   if(!task->finished(false,true,1,"Stopped"))app.exit(53);
  },[&]{
   if((mode=="lost"||mode=="badcancel"||mode=="reenter-loss"||mode=="source-retire"||mode=="target-retire")&&!completed){
    completed=true;
    if(!task||(mode!="reenter-loss"&&!task->progress(2))||!task->finished(true,false,2,{})){app.exit(54);return;}
    line("TASK_SOURCE_COMPLETED_AFTER_LOSS 2");app.exit(0);
   }else app.exit(completed?0:55);
  },&app);
  task->start();
  if(mode=="refuse"||mode=="error-cap"){
   completed=true;line("TASK_SOURCE_REFUSED 0");
   if(!task->finished(false,false,0,mode=="error-cap"?QString(10000,QChar(1)):QStringLiteral("Target changed")))app.exit(56);
   return;
  }
  if(!task->accepted()||!task->progress(1)){app.exit(57);return;}
  if(mode=="source-retire"){
   // The parent waits for the target's first progress receipt before
   // requesting source socket destruction; no timing guess.
   QObject::connect(&retirement,&QSocketNotifier::activated,&app,[&,peer=QPointer<QLocalSocket>(socket)]{
    char bytes[16];const auto n=::read(0,bytes,sizeof(bytes));
    retirement.setEnabled(false);
    if(n!=7||QByteArray(bytes,n)!="RETIRE\n"||!peer){app.exit(72);return;}
    peer->deleteLater();
   });
   retirement.setEnabled(true);
  }
  if(mode=="reenter-loss"&&!task->progress(2)){app.exit(58);return;}
  if(mode=="success"){
   if(!task->progress(2)){app.exit(58);return;}
   completed=true;line("TASK_SOURCE_COMPLETED 2");
   if(!task->finished(true,false,2,{}))app.exit(59);
  }
 },[&](QString why){line("UNEXPECTED "+why.toUtf8());app.exit(60);});
 const auto offer=server.listen();if(offer.isEmpty())return 61;line("OFFER "+offer.toBase64());
 server.nativeFinished(Qt::CopyAction);
 QTimer::singleShot(12000,&app,[&]{app.exit(62);});
 const auto result=app.exec();if(task)delete task.data();return result;
}
static int taskTarget(QCoreApplication& app,const QByteArray& encoded,const QString& mode){
 auto offer=Offer::decode(QByteArray::fromBase64(encoded));if(!offer)return 63;
 QPointer<TargetTask> task;QPointer<Target> connection;
 int progressCallbacks=0;
 connection=new Target(*offer,"/synthetic/target","0:12",[&](QLocalSocket* socket){
  task=new TargetTask(socket,2,[&,socket](Reply reply){
   if(reply.kind==ReplyKind::Accepted){line("TASK_ACCEPTED");return;}
   if(reply.kind==ReplyKind::Progress){
    ++progressCallbacks;line("TASK_PROGRESS "+QByteArray::number(reply.done));
    if(mode=="cancel"&&reply.done==1){if(!task->cancel()||task->cancel())app.exit(64);}
    if(mode=="lost"&&reply.done==1)socket->abort();
    if(mode=="reenter-loss"&&reply.done==1){socket->abort();QCoreApplication::processEvents();}
    if(mode=="target-retire"&&reply.done==1){connection->deleteLater();}
    if(mode=="badcancel"&&reply.done==1){if(socket->write("CANCELX\n")!=8)app.exit(69);socket->flush();}
    return;
   }
   if(mode=="success"&&reply.success&&reply.done==2)line("TASK_FINISHED_SUCCESS 2");
   else if(mode=="cancel"&&reply.cancelled&&reply.done==1)line("TASK_FINISHED_CANCELLED 1");
   else if((mode=="refuse"||mode=="error-cap")&&!reply.success&&!reply.cancelled&&reply.done==0&&!task->admitted()){
    if(mode=="error-cap"&&(reply.error.isEmpty()||reply.error.toUtf8().size()>maxErrorBytes||reply.error.front()!=QChar(1))){app.exit(70);return;}
    line("TASK_FINISHED_REFUSED 0");
   }
   else {app.exit(65);return;}
   app.exit(0);
  },[&](QString error,int done){
   if(mode!="lost"&&mode!="badcancel"&&mode!="badreceipt"&&mode!="noack"&&mode!="reenter-loss"&&mode!="source-retire"&&mode!="target-retire"){app.exit(66);return;}
   if(mode=="reenter-loss"&&progressCallbacks!=1){app.exit(71);return;}
   line("TASK_LOST "+QByteArray::number(done)+" "+error.toUtf8());app.exit(0);
  },&app);
  task->start();
 },[&](QString why){line("UNEXPECTED "+why.toUtf8());app.exit(67);},&app);
 QTimer::singleShot(0,&app,[&]{if(connection)connection->start();});
 QTimer::singleShot(12000,&app,[&]{app.exit(68);});
 const auto result=app.exec();if(task)delete task.data();if(connection)delete connection.data();return result;
}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);
 if(argc==2&&QByteArray(argv[1])=="--pure"){const auto ret=pure();return ret?ret:taskPolicy();}
 if(argc==3&&QByteArray(argv[1])=="--task-source")return taskSource(app,QString::fromLatin1(argv[2]));
 if(argc==4&&QByteArray(argv[1])=="--task-target")return taskTarget(app,argv[2],QString::fromLatin1(argv[3]));
 if(argc==2&&QByteArray(argv[1])=="--source")return source(app);
 if(argc==4&&QByteArray(argv[1])=="--target")return target(app,argv[2],QString::fromLatin1(argv[3]));
 return 99;
}
