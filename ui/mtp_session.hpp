#pragma once
#include <QtWidgets>
#include <QtEndian>
#include <functional>
#include <optional>
#include <memory>

// One native Rust worker per active endpoint. Qt only owns process IO,
// presentation callbacks and transfer cancellation; Rust validates handle scope.
class MtpSession final: public QObject {
public:
 using Done=std::function<void(QByteArray)>;
 using Failed=std::function<void(QString)>;
 std::function<void(QString)> sessionLost;
 std::function<void()> sessionClosed;
 static QString endpoint(const QString&uri){if(!uri.startsWith("mtp:/"))return {};const auto p=uri.split('/');if(p.size()<3)return {};bool busOk=false,devOk=false;const auto bus=p[1].toUInt(&busOk),dev=p[2].toUInt(&devOk);return busOk&&devOk&&bus&&dev?QStringLiteral("mtp:/%1/%2").arg(bus).arg(dev):QString();}
 explicit MtpSession(QString binary,QWidget*parent):QObject(parent),core(std::move(binary)),window(parent){
  idle.setSingleShot(true);idle.setInterval(30000);connect(&idle,&QTimer::timeout,this,[this]{if(!wanted&&!clipboardHeld&&!active&&!queued&&unpins.isEmpty())closeGracefully();});
  connect(&watch,&QFileSystemWatcher::fileChanged,this,[this](const QString&p){if(!QFileInfo::exists(p))abort(QStringLiteral("MTP device disconnected"));});
 }
 bool isOpen()const{return process!=nullptr;}
 bool matches(const QString&mount)const{return process&&!closing&&currentMount==mount;}
 QString token()const{return ready&&!closing?sessionToken:QString();}
 bool busy()const{return (active&&active->op!="unpin")||queued.has_value();}
 void retainClipboard(const QString&token){clipboardHeld=!token.isEmpty()&&token==this->token();if(clipboardHeld)idle.stop();else armIdle();}
 void releaseTickets(const QString&token,const QJsonArray&rows){
  if(retired||token.isEmpty()||token!=this->token())return;
  for(const auto&value:rows){auto row=value.toObject();const auto uri=row["uri"].toString(),ticket=row["ticket"].toString();
   if(endpoint(uri)==currentMount&&!ticket.isEmpty()&&unpins.size()<1024)unpins.append({uri,ticket});}
  dispatch();
 }
 void leave(){wanted=false;armIdle();}
 void retire(){retired=true;idle.stop();unpins.clear();clipboardHeld=false;watch.blockSignals(true);if(queued)discard(*queued);queued.reset();if(active){discard(*active);if(process)process->terminate();}else if(process)process->closeWriteChannel();}
 void request(QString op,QString uri,QString path,Done done,Failed failed,QString ticket={}){
  if(retired)return;const auto mount=endpoint(uri);if(mount.isEmpty()){if(failed)failed("Invalid MTP endpoint");return;}
  const bool transfer=op!="scan";if(transfer&&((active&&active->op!="unpin")||queued)){if(failed)failed("An MTP operation is already in progress");return;}
  Request r{++serial,std::move(op),std::move(uri),std::move(path),{},std::move(ticket),{},std::move(done),std::move(failed),{},false};
  if(r.op=="get"){const QFileInfo dest(r.path);if(!dest.isAbsolute()||dest.fileName().isEmpty()){fail(r,"Invalid local destination");return;}r.stageDir=std::make_unique<QTemporaryDir>(dest.absolutePath()+"/.myfm-mtp-XXXXXX");if(!r.stageDir->isValid()){fail(r,"Cannot create private download staging directory");return;}r.stage=r.stageDir->filePath("payload.part");}
  if(transfer&&!matches(mount)){fail(r,"MTP session expired; open the device again");return;}
  wanted=true;idle.stop();
  if(queued){if(queued->op!="scan"){fail(r,"Finish or cancel the current MTP transfer");return;}discard(*queued);queued.reset();}
  if(process&&currentMount!=mount&&active&&active->op!="unpin"){fail(r,"Finish or cancel the current MTP operation before switching devices");return;}
  queued.emplace(std::move(r));
  if(process&&currentMount!=mount){if(!active)closeGracefully();return;}
  if(!process)start(mount);else dispatch();
 }
private:
 struct Request{quint64 id;QString op,uri,path,stage,ticket;std::unique_ptr<QTemporaryDir> stageDir;Done done;Failed failed;QPointer<QProgressDialog> progress;bool cancelled;};
 QString core,currentMount,sessionToken;QWidget*window;QProcess*process=nullptr;QFileSystemWatcher watch;QTimer idle;QByteArray buffer,diagnostics;quint64 serial=0;bool ready=false,closing=false,broken=false,lostNotified=false,wanted=false,retired=false,clipboardHeld=false;
 std::optional<Request> active,queued;QList<QPair<QString,QString>> unpins;
 static constexpr quint32 maxFrame=64u*1024u*1024u;
 void discard(Request&r){if(r.progress){r.progress->hide();r.progress->deleteLater();}r.stageDir.reset();}
 void fail(Request&r,const QString&message){discard(r);if(!retired&&r.failed)r.failed(r.cancelled?QStringLiteral("MTP operation canceled; refresh before trying again"):message);}
 void armIdle(){if(!wanted&&!clipboardHeld&&!active&&!queued&&unpins.isEmpty()&&process&&!closing)idle.start();}
 void clearWatch(){const auto files=watch.files();if(!files.isEmpty())watch.removePaths(files);}
 void start(const QString&mount){
  if(retired)return;currentMount=mount;sessionToken=QUuid::createUuid().toString(QUuid::WithoutBraces);clipboardHeld=false;unpins.clear();ready=false;closing=false;broken=false;lostNotified=false;buffer.clear();diagnostics.clear();auto*p=new QProcess(this);process=p;
  connect(p,&QProcess::readyReadStandardOutput,this,[this,p]{if(p==process){buffer+=p->readAllStandardOutput();receive();}});
  connect(p,&QProcess::readyReadStandardError,this,[this,p]{if(p==process){diagnostics+=p->readAllStandardError();if(diagnostics.size()>8192)diagnostics=diagnostics.right(8192);}});
  connect(p,&QProcess::finished,this,[this,p](int,QProcess::ExitStatus){if(p!=process){p->deleteLater();return;}auto why=QString::fromUtf8(diagnostics+p->readAllStandardError()).trimmed();finish(p,why.isEmpty()?QStringLiteral("MTP device session ended"):why);});
  connect(p,&QProcess::errorOccurred,this,[this,p](QProcess::ProcessError e){if(p==process&&e==QProcess::FailedToStart)finish(p,p->errorString());});
  const auto parts=mount.split('/');const auto node=QStringLiteral("/dev/bus/usb/%1/%2").arg(parts.value(1).toUInt(),3,10,QChar('0')).arg(parts.value(2).toUInt(),3,10,QChar('0'));clearWatch();if(QFileInfo::exists(node))watch.addPath(node);
  p->start(core,{"mtp-session",mount});
 }
 void closeGracefully(){if(!process||closing)return;closing=true;ready=false;idle.stop();process->closeWriteChannel();auto p=QPointer<QProcess>(process);QTimer::singleShot(2000,this,[this,p]{if(p&&p==process&&closing&&p->state()!=QProcess::NotRunning)p->terminate();});QTimer::singleShot(4000,this,[this,p]{if(p&&p==process&&closing&&p->state()!=QProcess::NotRunning)p->kill();});}
 void abort(const QString&reason){if(!process)return;diagnostics=reason.toUtf8();closing=true;broken=true;ready=false;process->terminate();auto p=QPointer<QProcess>(process);QTimer::singleShot(2000,this,[this,p]{if(p&&p==process&&p->state()!=QProcess::NotRunning)p->kill();});}
 void finish(QProcess*p,const QString&why){
  const auto old=currentMount;const bool intentional=closing&&!broken&&!active;process=nullptr;currentMount.clear();sessionToken.clear();clipboardHeld=false;unpins.clear();ready=false;closing=false;buffer.clear();diagnostics.clear();clearWatch();p->disconnect(this);p->deleteLater();idle.stop();
  if(active){auto r=std::move(*active);active.reset();fail(r,why);}
  if(queued&&endpoint(queued->uri)==old&&!intentional){auto r=std::move(*queued);queued.reset();fail(r,why);}
  if(!retired){if(!intentional&&!lostNotified&&sessionLost)sessionLost(old);if(queued)start(endpoint(queued->uri));else if(sessionClosed)sessionClosed();}
 }
 void dispatch(){
  if(retired||!process||!ready||closing||active)return;
  if(!queued&&!unpins.isEmpty()){
   const auto item=unpins.takeFirst();queued.emplace(Request{++serial,"unpin",item.first,{},{},item.second,{},{},{},{},false});
  }
  if(!queued)return;
  if(endpoint(queued->uri)!=currentMount){closeGracefully();return;}
  active.emplace(std::move(*queued));queued.reset();auto&r=*active;
  if(r.op!="scan"&&r.op!="pin"&&r.op!="unpin"){auto*d=new QProgressDialog(r.op=="put"||r.op=="get"?QStringLiteral("Transferring file…"):QStringLiteral("Updating device…"),"Cancel",0,0,window);d->setWindowModality(Qt::NonModal);d->setMinimumDuration(250);d->setAutoClose(false);d->setAutoReset(false);d->setValue(0);r.progress=d;auto id=r.id;connect(d,&QProgressDialog::canceled,this,[this,id]{if(active&&active->id==id){active->cancelled=true;abort("MTP transfer cancelled");}});}
  QJsonObject request{{"id",qint64(r.id)},{"op",r.op},{"uri",r.uri},{"path",r.path},{"stage",r.stage}};if(!r.ticket.isEmpty())request.insert("ticket",r.ticket);if(r.op=="get"||r.op=="put")request.insert("progress",true);auto line=QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n';if(process->write(line)!=line.size())abort("MTP session input failed");
 }
 void receive(){
  while(process&&buffer.size()>=16){const auto*p=reinterpret_cast<const uchar*>(buffer.constData());auto id=qFromLittleEndian<quint64>(p);auto status=qFromLittleEndian<quint32>(p+8);auto size=qFromLittleEndian<quint32>(p+12);if(size>maxFrame||status>3||(status==3&&size!=16)){abort("Invalid MTP worker response");return;}if(buffer.size()<qsizetype(16)+size)return;auto payload=buffer.mid(16,size);buffer.remove(0,16+qsizetype(size));
   if(id==0){if(ready||active||status){if(status)diagnostics=payload;abort(status?QString::fromUtf8(payload):QStringLiteral("Invalid MTP session handshake"));return;}ready=true;dispatch();continue;}
   if(!active||active->id!=id){abort("MTP session response out of order");return;}
   if(status==3){
    if(active->op!="get"&&active->op!="put"){abort("Unexpected MTP progress");return;}
    const auto*p=reinterpret_cast<const uchar*>(payload.constData());const auto sent=qFromLittleEndian<quint64>(p),total=qFromLittleEndian<quint64>(p+8);
    if(active->progress&&!active->cancelled){auto*d=active->progress.data();if(total){if(d->maximum()!=1000)d->setRange(0,1000);d->setValue(int(1000.0*double(qMin(sent,total))/double(total)));}else if(d->maximum()!=0)d->setRange(0,0);}continue;
   }
   auto r=std::move(*active);active.reset();const bool lost=status==2;if(lost){closing=true;broken=true;ready=false;process->closeWriteChannel();}
   if(status||r.cancelled)fail(r,QString::fromUtf8(payload));else{discard(r);if(!retired&&r.done)r.done(std::move(payload));}
   if(retired)return;if(lost){lostNotified=true;if(sessionLost)sessionLost(currentMount);return;}dispatch();armIdle();
  }
 }
};
