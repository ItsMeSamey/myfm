// Synthetic clipboard capability transport, no actual clipboard/device
// access. Real Window ownership and source worker integration are later.
#include "../ui/mtp_clipboard_capability.hpp"
#include <QCoreApplication>
#include <QSocketNotifier>
#include <cstdio>
#include <memory>
namespace C=MtpClipboardCapability;
namespace D=MtpDragCapability;
static void line(const QByteArray&text){std::fwrite(text.constData(),1,size_t(text.size()),stdout);std::fputc('\n',stdout);std::fflush(stdout);}
static int pure(){
 const auto offer=C::Offer::create(2);
 if(!offer.valid()||!C::Offer::decode(offer.wire())||C::Offer::create(0).valid()||C::Offer::create(129).valid())return 1;
 if(QByteArrayView(C::mime)==QByteArrayView(D::mime)||D::Offer::decode(offer.wire())||C::Offer::decode(D::Offer::create(2).wire())||C::Offer::decode(offer.wire()+" "))return 2;
 const QString a(64,'a'),b(64,'b'),c(64,'c');const D::Peer own{::getpid(),::geteuid()};
 const D::Request base{offer.nonce,"/synthetic/destination","1:2",::getpid()};
 const C::ChallengedRequest first{base,a},second{base,b};
 if(!C::ChallengedRequest::decode(first.wire())||C::ChallengedRequest::decode(first.wire()+" ")||
    C::ChallengedRequest::decode(base.wire())||D::Request::decode(first.wire()))return 3;
 C::Gate gate(offer);
 if(gate.begin(a,true)||gate.activate(false)||!gate.activate(true)||gate.activate(true))return 4;
 if(gate.begin(a,false)||!gate.begin(a,true)||gate.begin(b,true)||
    gate.admit(first,{::getpid()+1,::geteuid()},true)||
    gate.admit(first,{::getpid(),uid_t(::geteuid()^1u)},true)||gate.admit(first,own,false)||!gate.admit(first,own,true))return 5;
 if(!gate.active()||gate.begin(b,true)||!gate.release()||gate.release()||!gate.begin(b,true)||gate.admit(first,own,true)||!gate.admit(second,own,true))return 6;
 gate.revoke();
 if(gate.accepting()||!gate.retired()||!gate.active()||!gate.release()||gate.begin(c,true)||gate.activate(true))return 7;
 C::Gate pending(offer);if(!pending.activate(true)||!pending.begin(a,true))return 8;
 pending.revoke();
 if(pending.pending()||pending.admit(first,own,true)||pending.active()||pending.begin(c,true))return 9;
 line("MTP_CLIPBOARD_POLICY_PASS fresh challenge repeated copy exact peer irreversible revoke active lease");return 0;
}
static int source(QCoreApplication&app,bool hold,bool inert){
 bool owned=!inert;
 struct Work{quint64 lease=0;QPointer<D::SourceTask> channel;bool done=false,closed=false;};
 std::shared_ptr<Work> active;QPointer<C::Source> listener;
 const auto cleanup=[&](std::shared_ptr<Work> work){
  if(!work||active!=work||!work->done||!work->closed)return;
  if(!listener||!listener->finish(work->lease)){app.exit(31);return;}
  if(work->channel)work->channel->deleteLater();active.reset();
  line("RELEASED "+QByteArray::number(work->lease));
 };
 const auto finish=[&](std::shared_ptr<Work> work){
  if(!work||active!=work||work->done||!work->channel){app.exit(32);return;}
  work->done=true;
  line("SOURCE_COMPLETED "+QByteArray::number(work->lease));
  if(!work->channel->progress(1)||!work->channel->progress(2)||!work->channel->finished(true,false,2,{}))app.exit(33);
  cleanup(work);
 };
 listener=new C::Source(2,[&]{return owned;},[&](D::Request req,QLocalSocket*socket,quint64 lease){
  if(active||!lease){app.exit(34);return;}
  auto work=std::make_shared<Work>();work->lease=lease;active=work;
  line("ADMITTED "+QByteArray::number(lease)+" "+req.destination.toUtf8());
  work->channel=new D::SourceTask(socket,2,[&]{app.exit(35);},[&,work]{
   work->closed=true;line("RECEIVER_CLOSED "+QByteArray::number(work->lease));cleanup(work);
  },&app);
  work->channel->start();
  if(!work->channel->accepted()){app.exit(36);return;}
  if(!hold)QTimer::singleShot(0,&app,[&,work]{finish(work);});
 },&app);
 const auto offer=listener->listen();
 if(offer.isEmpty()||(!inert&&!listener->activate())){delete listener.data();return 30;}
 line("OFFER "+offer);
 QByteArray commands;
 QSocketNotifier input(STDIN_FILENO,QSocketNotifier::Read);
 QObject::connect(&input,&QSocketNotifier::activated,&app,[&]{
  char bytes[256];const auto n=::read(STDIN_FILENO,bytes,sizeof(bytes));
  if(n<=0){input.setEnabled(false);app.exit(37);return;}
  commands.append(bytes,n);if(commands.size()>256){app.exit(38);return;}
  for(qsizetype end=commands.indexOf('\n');end>=0;end=commands.indexOf('\n')){
   const auto command=commands.left(end);commands.remove(0,end+1);
   if(command=="ACTIVATE"){if(!inert||owned){app.exit(43);return;}owned=true;if(!listener->activate()){app.exit(44);return;}line("ACTIVATED");}
   else if(command=="REVOKE"){owned=false;listener->revoke();line("REVOKED");}
   else if(command=="FINISH"){if(!hold||!active){app.exit(39);return;}finish(active);}
   else if(command=="QUIT"){if(active){app.exit(40);return;}app.exit(0);}
   else{app.exit(41);return;}
  }
 });
 QTimer::singleShot(40000,&app,[&]{app.exit(42);});
 const int result=app.exec();input.setEnabled(false);
 if(active&&active->channel)delete active->channel.data();
 if(listener)delete listener.data();
 return result;
}
static int target(QCoreApplication&app,const QByteArray&raw,const QString&dest,const QString&identity){
 const auto offer=C::Offer::decode(raw);if(!offer)return 50;
 QPointer<C::Target> connection;QPointer<D::TargetTask> task;
 connection=new C::Target(*offer,dest,identity,[&](QLocalSocket*socket){
  task=new D::TargetTask(socket,offer->items,[&](D::Reply reply){
   if(reply.kind==D::ReplyKind::Accepted){line("TARGET_ACCEPTED");return;}
   if(reply.kind==D::ReplyKind::Progress){line("TARGET_PROGRESS "+QByteArray::number(reply.done));return;}
   if(!reply.success||reply.cancelled||reply.done!=2||!reply.error.isEmpty()){app.exit(51);return;}
   line("TARGET_FINISHED 2");app.exit(0);
  },[&](QString error,int done){line("TARGET_LOST "+QByteArray::number(done)+" "+error.toUtf8());app.exit(0);},&app);
  task->start();
 },[&](QString error){line("TARGET_REJECTED "+error.toUtf8());app.exit(0);},&app);
 QTimer::singleShot(0,&app,[&]{if(connection)connection->start();});
 QTimer::singleShot(12000,&app,[&]{app.exit(52);});
 const int result=app.exec();if(task)delete task.data();if(connection)delete connection.data();return result;
}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);
 if(argc==2&&QByteArray(argv[1])=="--pure")return pure();
 if(argc==3&&QByteArray(argv[1])=="--source"){
  const QByteArray mode(argv[2]);if(mode!="repeat"&&mode!="hold"&&mode!="inert")return 99;
  return source(app,mode=="hold",mode=="inert");
 }
 if(argc==5&&QByteArray(argv[1])=="--target")return target(app,argv[2],QString::fromUtf8(argv[3]),QString::fromUtf8(argv[4]));
 // Canonical raw request emitter for adversarial replay tests. No socket
 // or device is touched by this helper; the test supplies the kernel PID.
 if(argc==6&&QByteArray(argv[1])=="--request"){
  const auto offer=C::Offer::decode(argv[2]);const auto receiver=D::pid(QJsonValue(QString::fromLatin1(argv[4])));
  if(!offer||!receiver)return 60;
  const auto wire=C::ChallengedRequest{{offer->nonce,QString::fromUtf8(argv[5]),"1:2",*receiver},QString::fromLatin1(argv[3])}.wire();
  if(wire.isEmpty())return 61;line(wire);return 0;
 }
 return 99;
}
