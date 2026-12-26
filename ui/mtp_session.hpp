#pragma once
#include <QtWidgets>
#include "operation_tasks.hpp"
#include "mtp_stage_cleanup.hpp"
#include <QtEndian>
#include <functional>
#include <optional>
#include <memory>
#include <limits>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

// One native Rust worker per active endpoint. Qt only owns process IO,
// presentation callbacks and transfer cancellation; Rust validates handle scope.
class MtpSession final: public QObject {
public:
 using Done=std::function<void(QByteArray)>;
 using Failed=std::function<void(QString)>;
 std::function<void(QString)> sessionLost;
 std::function<void()> sessionClosed;
 std::function<void()> metadataIdle;
 static bool metadataOp(const QString&op){return op==QStringLiteral("properties-begin")||op==QStringLiteral("properties-step")||op==QStringLiteral("properties-drop");}
 OperationTasks* operationTasks=nullptr;
 quint64 groupedTask=0; // Window owns the complete user-operation lifecycle.
 // A directory receipt is captured for a destination, not inferred
 // from a later same-name path. The native worker rechecks the opened
 // directory before writing; this also fences each future transfer item.
 static QString directoryIdentity(const QString&path){struct stat st{};if(!path.startsWith('/')||path.contains(QChar(0))||QFile::decodeName(QFile::encodeName(path))!=path||::stat(QFile::encodeName(path).constData(),&st)!=0||!S_ISDIR(st.st_mode))return {};return QString("%1:%2").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino));}
 class DirectoryPin{
  int fd=-1;QString receipt;
 public:
  explicit DirectoryPin(const QString&path){
   if(!path.startsWith('/')||path.contains(QChar(0))||QFile::decodeName(QFile::encodeName(path))!=path)return;fd=::open(QFile::encodeName(path).constData(),O_PATH|O_DIRECTORY|O_CLOEXEC);
   struct stat st{};if(fd>=0&&::fstat(fd,&st)==0&&S_ISDIR(st.st_mode))receipt=QString("%1:%2").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino));
  }
  ~DirectoryPin(){if(fd>=0)::close(fd);}
  DirectoryPin(const DirectoryPin&)=delete;DirectoryPin&operator=(const DirectoryPin&)=delete;
  const QString& identity()const{return receipt;}
  bool matches(const QString&path)const{return !receipt.isEmpty()&&directoryIdentity(path)==receipt;}
 };
 static QString endpoint(const QString&uri){if(!uri.startsWith("mtp:/"))return {};const auto p=uri.split('/');if(p.size()<3)return {};bool busOk=false,devOk=false;const auto bus=p[1].toUInt(&busOk),dev=p[2].toUInt(&devOk);return busOk&&devOk&&bus&&dev?QStringLiteral("mtp:/%1/%2").arg(bus).arg(dev):QString();}
 explicit MtpSession(QString binary,QWidget*parent):QObject(parent),core(std::move(binary)),window(parent){
  idle.setSingleShot(true);idle.setInterval(30000);connect(&idle,&QTimer::timeout,this,[this]{if(!wanted&&!clipboardHeld&&!dragHeld&&!active&&!queued&&unpins.isEmpty())closeGracefully();});
  connect(&watch,&QFileSystemWatcher::fileChanged,this,[this](const QString&p){if(!QFileInfo::exists(p))abort(QStringLiteral("MTP device disconnected"));});
 }
 ~MtpSession()override{
  // A killed/disconnected worker may not have returned its terminal
  // frame. Never recursively clean a tree while that worker can still
  // write; leave the private directory recoverable if shutdown timed out.
  if(queued)discard(*queued);
  if(active&&(!process||process->state()==QProcess::NotRunning))discard(*active);
  // Regular and tree stages disable automatic removal at creation.
  // A nonterminal process retains its private staging directory.
 }
 bool isOpen()const{return process!=nullptr;}
 bool matches(const QString&mount)const{return process&&!closing&&currentMount==mount;}
 QString token()const{return ready&&!closing?sessionToken:QString();}
 // One metadata step is read-only and does not retire foreground
 // listing receipts. A real selection/operation can be admitted behind
 // it, instead of waiting for the entire folder contents calculation.
 bool busy()const{return (active&&active->op!="unpin"&&!metadataOp(active->op))||queued.has_value();}
 bool metadataAvailable()const{return process&&ready&&!closing&&!retired&&!active&&!queued&&unpins.isEmpty()&&!groupedTask;}
 quint64 listingReceipt(const QString&uri)const{return ready&&!closing&&latestListingUri==uri?latestListing:0;}
 void preferListing(quint64 owner){
  wanted=true;idle.stop();
  if(active&&active->op=="scan"&&active->listingBatch&&active->listingOwner==owner&&queued&&queued->op=="scan"&&queued->listingBatch&&queued->listingOwner!=owner){
   auto old=std::move(*queued);queued.reset();fail(old,"MTP folder request superseded");
  }
 }
 enum class ListingCancel { NoMatch, Stopping, Protected };
 bool stoppingReadListing()const{return readListingStopping;}
 QString stoppingReadMount()const{return readListingStopping?currentMount:QString();}
 ListingCancel cancelReadListing(quint64 owner){
  if(readListingStopping)return ListingCancel::Stopping;
  const auto readOnly=[](const Request&r){return r.op=="scan"&&bool(r.listingBatch)&&!r.grouped&&!r.cancellable;};
  const bool exact=(active&&active->listingOwner==owner&&readOnly(*active))||
                   (queued&&queued->listingOwner==owner&&readOnly(*queued));
  if(!exact)return ListingCancel::NoMatch;
  // Restarting a transport discards its session tickets. Never do that to
  // a clipboard, active drag, grouped transfer, or queued write.
  if(retired||closing||!process||!active||!readOnly(*active)||(queued&&!readOnly(*queued))||
     clipboardHeld||dragHeld||!unpins.isEmpty()||groupedTask)return ListingCancel::Protected;
  readListingStopping=true;
  if(queued){auto old=std::move(*queued);queued.reset();fail(old,"Device folder listing cancelled by Refresh");}
  // Only a proven read-only worker can be terminated. The existing abort
  // retires exactly this QProcess, bounded by its own terminal receipt.
  abort("Device folder listing cancelled by Refresh");
  return ListingCancel::Stopping;
 }
 void retainClipboard(const QString&token){clipboardHeld=!token.isEmpty()&&token==this->token();if(clipboardHeld)idle.stop();else armIdle();}
 // A native drag can remain active across tab/Places hover navigation.
 // Keep its exact worker/session independent of any clipboard ownership.
 void retainDrag(const QString&token){dragHeld=!token.isEmpty()&&token==this->token();if(dragHeld)idle.stop();else{dispatch();armIdle();}}
 void releaseTickets(const QString&token,const QJsonArray&rows){
  if(retired||token.isEmpty()||token!=this->token())return;
  for(const auto&value:rows){auto row=value.toObject();const auto uri=row["uri"].toString(),ticket=row["ticket"].toString();
   if(endpoint(uri)==currentMount&&!ticket.isEmpty()&&unpins.size()<1024)unpins.append({uri,ticket});}
  dispatch();
 }
 void leave(){wanted=false;armIdle();}
 void retire(){retired=true;idle.stop();unpins.clear();clipboardHeld=false;dragHeld=false;watch.blockSignals(true);if(queued)discard(*queued);queued.reset();if(active){hideProgress(*active);if(process)process->terminate();}else if(process)process->closeWriteChannel();}
 void request(QString op,QString uri,QString path,Done done,Failed failed,QString ticket={},bool confirm=false,bool cancellable=false,Done listingBatch={},quint64 listingOwner=0,QString routeToken={},QString expectedParent={}){
  if(retired)return;const auto mount=endpoint(uri);if(mount.isEmpty()){if(failed)failed("Invalid MTP endpoint");return;}
  const bool metadata=metadataOp(op),transfer=op!="scan"&&!metadata;
  if(metadata&&(!metadataAvailable()||!matches(mount))){if(failed)failed("Device is busy; contents calculation cannot start");return;}
  if(transfer&&((active&&active->op!="unpin"&&!metadataOp(active->op))||queued)){if(failed)failed("An MTP operation is already in progress");return;}
  Request r{++serial,std::move(op),std::move(uri),std::move(path),{},std::move(ticket),{},{},std::move(done),std::move(failed),{},false,confirm,cancellable,std::move(listingBatch),listingOwner};
  r.routeToken=std::move(routeToken);
  if(r.listingBatch&&r.uri!=mount&&(r.routeToken.isEmpty()||r.routeToken!=token())){fail(r,"MTP folder belongs to a previous session — open the device root");return;}
  if(transfer&&!matches(mount)){fail(r,"MTP session expired; open the device again");return;}
  if(r.op=="get"||r.op=="get-tree"){const QFileInfo dest(r.path);if(!dest.isAbsolute()||dest.fileName().isEmpty()){fail(r,"Invalid local destination");return;}
   r.parentPin=std::make_unique<DirectoryPin>(dest.absolutePath());
   if(!r.parentPin->matches(dest.absolutePath())||(!expectedParent.isEmpty()&&expectedParent!=r.parentPin->identity())){fail(r,"Download destination directory changed");return;}
   if(r.op=="get-tree"){
    r.treeStage=std::make_unique<TreeStage>(dest.absolutePath()+"/.myfm-mtp-XXXXXX");
    if(!r.treeStage->valid()||r.treeStage->identity().isEmpty()){fail(r,"Cannot pin private tree staging directory");return;}
    r.stage=r.treeStage->dir.filePath("tree.part");
   }else{r.stageDir=std::make_unique<TreeStage>(dest.absolutePath()+"/.myfm-mtp-XXXXXX");if(!r.stageDir->valid()||r.stageDir->identity().isEmpty()){fail(r,"Cannot pin private download staging directory");return;}r.stage=r.stageDir->dir.filePath("payload.part");}
   if(!r.parentPin->matches(dest.absolutePath())){fail(r,"Download destination directory changed");return;}
  }
  if(!metadata)wanted=true;idle.stop();
  if(queued){if(queued->op!="scan"){fail(r,"Finish or cancel the current MTP transfer");return;}auto old=std::move(*queued);queued.reset();fail(old,"MTP folder request superseded");}
  if(process&&currentMount!=mount&&active&&active->op!="unpin"&&!metadataOp(active->op)&&(active->op!="scan"||!active->listingBatch)){fail(r,"Finish or cancel the current MTP operation before switching devices");return;}
  if(!metadata&&operationTasks&&groupedTask&&((r.op!="scan"&&r.op!="unpin")||r.cancellable)){
   r.task=groupedTask;r.grouped=true;
  }else if(!metadata&&operationTasks&&r.op!="scan"&&r.op!="pin"&&r.op!="unpin"&&r.op!="cancel-tree-plan"&&r.op!="plan-delete-tree"){
   const auto title=r.op=="get"||r.op=="get-tree"?QStringLiteral("Copy from device"):r.op=="put"||r.op=="put-tree"?QStringLiteral("Copy to device"):r.op=="delete"||r.op=="delete-tree"?QStringLiteral("Delete from device"):QStringLiteral("Update device");
   r.task=operationTasks->begin(title,r.uri);
  }
  queued.emplace(std::move(r));
  if(process&&currentMount!=mount){if(!active&&!dragHeld)closeGracefully();return;}
  if(!process)start(mount);else dispatch();
 }
private:
 struct TreeStage{
  QTemporaryDir dir;int root=-1;
  explicit TreeStage(const QString&path):dir(path){dir.setAutoRemove(false);if(dir.isValid())root=::open(QFile::encodeName(dir.path()).constData(),O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);}
  bool valid()const{return dir.isValid()&&root>=0;}
  QString identity()const{struct stat st{};if(root<0||::fstat(root,&st)!=0||!S_ISDIR(st.st_mode)||st.st_uid!=::geteuid()||(st.st_mode&077))return {};return QString("%1:%2").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino));}
  // Regular stage cleanup may remove only an empty exact directory.
  // If a killed worker left data, or a replacement appeared, retain it.
  bool cleanupEmpty(){return MtpStageCleanup::removeEmptyExact(root,dir.path());}
  // The existing native delete worker verifies root identity and refuses
  // symlink/mount crossing. Qt recursive auto-removal cannot do that.
  void cleanup(const QString&core){
   // A successful tree publication atomically moves its only child out
   // of the private stage. Retire that exact empty root now, before
   // notifying completion, instead of launching a recursive delete
   // process for an empty directory. Partial trees still use the existing
   // independently identity-checked native cleanup worker.
   if(cleanupEmpty())return;
   struct stat old{},now{};const auto path=QFile::encodeName(dir.path());
   if(root<0||::fstat(root,&old)!=0||::lstat(path.constData(),&now)!=0||!S_ISDIR(now.st_mode)||old.st_dev!=now.st_dev||old.st_ino!=now.st_ino||now.st_uid!=::geteuid()||(now.st_mode&077))return;
   const auto id=QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(now.st_dev)).arg(qulonglong(now.st_ino)).arg(qlonglong(now.st_ctim.tv_sec)).arg(qlonglong(now.st_ctim.tv_nsec)).arg(qlonglong(now.st_size)).arg(qlonglong(now.st_mode));
   QProcess cleanup;cleanup.setProgram(core);cleanup.setArguments({"batch","delete",QString::fromUtf8(QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact)),dir.path()});
   cleanup.setStandardOutputFile(QProcess::nullDevice());cleanup.setStandardErrorFile(QProcess::nullDevice());cleanup.startDetached();
  }
  ~TreeStage(){if(root>=0)::close(root);}
 };
 struct Request{quint64 id;QString op,uri,path,stage,ticket;std::unique_ptr<TreeStage> stageDir;std::unique_ptr<TreeStage> treeStage;Done done;Failed failed;QPointer<QProgressDialog> progress;bool cancelled,confirm,cancellable;Done listingBatch;quint64 listingOwner=0;quint64 task=0;bool grouped=false;QString routeToken;std::unique_ptr<DirectoryPin> parentPin;};
 QString core,currentMount,sessionToken,latestListingUri;quint64 latestListing=0;QWidget*window;QProcess*process=nullptr;QFileSystemWatcher watch;QTimer idle;QByteArray buffer,diagnostics;quint64 serial=0;bool ready=false,closing=false,broken=false,lostNotified=false,wanted=false,retired=false,clipboardHeld=false,dragHeld=false,readListingStopping=false;
 std::optional<Request> active,queued;QList<QPair<QString,QString>> unpins;
 static constexpr quint32 maxFrame=64u*1024u*1024u;
 void hideProgress(Request&r){if(r.progress){r.progress->hide();r.progress->deleteLater();r.progress.clear();}}
 void discard(Request&r){hideProgress(r);if(r.stageDir){r.stageDir->cleanupEmpty();r.stageDir.reset();}if(r.treeStage){r.treeStage->cleanup(core);r.treeStage.reset();}}
 void fail(Request&r,const QString&message){discard(r);if(!retired&&operationTasks&&r.task&&!r.grouped)operationTasks->finish(r.task,false,message);if(!retired&&r.failed)r.failed(r.cancelled?QStringLiteral("MTP operation canceled; refresh before trying again. ")+message:message);}
 void armIdle(){if(!wanted&&!clipboardHeld&&!dragHeld&&!active&&!queued&&unpins.isEmpty()&&process&&!closing)idle.start();}
 void clearWatch(){const auto files=watch.files();if(!files.isEmpty())watch.removePaths(files);}
 void start(const QString&mount){
  if(retired)return;latestListing=0;latestListingUri.clear();currentMount=mount;sessionToken=QUuid::createUuid().toString(QUuid::WithoutBraces);clipboardHeld=false;dragHeld=false;unpins.clear();ready=false;closing=false;broken=false;lostNotified=false;buffer.clear();diagnostics.clear();auto*p=new QProcess(this);process=p;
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
  latestListing=0;latestListingUri.clear();const auto old=currentMount;const bool intentional=closing&&!broken&&!active;process=nullptr;readListingStopping=false;currentMount.clear();sessionToken.clear();clipboardHeld=false;dragHeld=false;unpins.clear();ready=false;closing=false;buffer.clear();diagnostics.clear();clearWatch();p->disconnect(this);p->deleteLater();idle.stop();
  if(active){auto r=std::move(*active);active.reset();fail(r,why);}
  if(queued&&endpoint(queued->uri)==old&&!intentional){auto r=std::move(*queued);queued.reset();fail(r,why);}
  if(!retired){if(!intentional&&!lostNotified&&sessionLost)sessionLost(old);if(queued)start(endpoint(queued->uri));else if(sessionClosed)sessionClosed();}
 }
 void dispatch(){
  if(retired||!process||!ready||closing||active)return;
  if(!queued&&!unpins.isEmpty()){
   const auto item=unpins.takeFirst();queued.emplace(Request{++serial,"unpin",item.first,{},{},item.second,{},{},{},{},{},false,false,false});
  }
  if(!queued){if(metadataAvailable()&&metadataIdle)metadataIdle();return;}
  if(queued->listingBatch&&queued->uri!=endpoint(queued->uri)&&(queued->routeToken.isEmpty()||queued->routeToken!=token())){
   auto old=std::move(*queued);queued.reset();fail(old,"MTP folder belongs to a previous session — open the device root");dispatch();armIdle();return;
  }
  if(endpoint(queued->uri)!=currentMount){if(!dragHeld)closeGracefully();return;}
  active.emplace(std::move(*queued));queued.reset();auto&r=*active;
  if(r.op=="scan"||r.op=="put"||r.op=="put-tree"||r.op=="mkdir"||r.op=="rename"||r.op=="delete"||r.op=="delete-tree"){latestListing=0;latestListingUri.clear();}
  if(r.grouped&&operationTasks){
   operationTasks->activity(r.task,r.op=="put"||r.op=="get"?QStringLiteral("Transferring file"):r.op=="put-tree"||r.op=="get-tree"?QStringLiteral("Transferring folder"):r.op=="delete-tree"?QStringLiteral("Deleting device tree"):r.op=="plan-delete-tree"?QStringLiteral("Checking device folder"):r.op=="scan"?QStringLiteral("Checking destination"):QStringLiteral("Checking or updating device"));
  }
  if(!metadataOp(r.op)&&!r.task&&(r.cancellable||(r.op!="scan"&&r.op!="pin"&&r.op!="unpin"&&r.op!="cancel-tree-plan"))){
   const auto label=r.op=="put"||r.op=="get"?QStringLiteral("Transferring file…"):r.op=="put-tree"||r.op=="get-tree"?QStringLiteral("Transferring folder…"):r.op=="delete-tree"?QStringLiteral("Deleting device tree…"):r.op=="plan-delete-tree"?QStringLiteral("Checking device folder…"):r.op=="scan"?QStringLiteral("Checking destination…"):QStringLiteral("Updating device…");
   auto*d=new QProgressDialog(label,"Cancel",0,0,window);d->setWindowModality(Qt::NonModal);d->setMinimumDuration(250);d->setAutoClose(false);d->setAutoReset(false);d->setValue(0);r.progress=d;auto id=r.id;connect(d,&QProgressDialog::canceled,this,[this,id]{if(active&&active->id==id){active->cancelled=true;abort("MTP transfer cancelled");}});}
  QJsonObject request{{"id",qint64(r.id)},{"op",r.op},{"uri",r.uri},{"path",r.path},{"stage",r.stage}};if(r.stageDir)request.insert("stageIdentity",r.stageDir->identity());else if(r.treeStage)request.insert("stageIdentity",r.treeStage->identity());if(r.parentPin)request.insert("parentIdentity",r.parentPin->identity());if(r.listingBatch)request.insert("listing",true);if(!r.ticket.isEmpty())request.insert("ticket",r.ticket);if(r.op=="get"||r.op=="put"||r.op=="get-tree"||r.op=="put-tree"||r.op=="delete-tree")request.insert("progress",true);if(r.op=="delete-tree"&&r.confirm)request.insert("confirm",true);auto line=QJsonDocument(request).toJson(QJsonDocument::Compact)+'\n';if(process->write(line)!=line.size())abort("MTP session input failed");
 }
 void receive(){
  while(process&&buffer.size()>=16){const auto*p=reinterpret_cast<const uchar*>(buffer.constData());auto id=qFromLittleEndian<quint64>(p);auto status=qFromLittleEndian<quint32>(p+8);auto size=qFromLittleEndian<quint32>(p+12);if(size>maxFrame||status>4||(status==3&&size!=16)||(status==4&&size<4)){abort("Invalid MTP worker response");return;}if(buffer.size()<qsizetype(16)+size)return;auto payload=buffer.mid(16,size);buffer.remove(0,16+qsizetype(size));
   if(id==0){if(ready||active||status){if(status)diagnostics=payload;abort(status?QString::fromUtf8(payload):QStringLiteral("Invalid MTP session handshake"));return;}ready=true;dispatch();continue;}
   if(!active||active->id!=id){abort("MTP session response out of order");return;}
   if(status==4){
    if(active->op!="scan"||!active->listingBatch){abort("Unexpected MTP listing batch");return;}
    if(!retired&&!active->cancelled)active->listingBatch(std::move(payload));continue;
   }
   if(status==3){
    if(active->op!="get"&&active->op!="put"&&active->op!="get-tree"&&active->op!="put-tree"&&active->op!="delete-tree"){abort("Unexpected MTP progress");return;}
    const auto*p=reinterpret_cast<const uchar*>(payload.constData());const auto sent=qFromLittleEndian<quint64>(p),total=qFromLittleEndian<quint64>(p+8);
    if(operationTasks&&active->task){
     if(active->grouped){const auto amount=[&](quint64 n){return active->op.endsWith("-tree")||n>quint64(std::numeric_limits<qint64>::max())?QLocale().toString(n):QLocale().formattedDataSize(qint64(n));};
      operationTasks->activity(active->task,total?QStringLiteral("Current selection: %1 / %2%3").arg(amount(qMin(sent,total)),amount(total),active->op.endsWith("-tree")?QStringLiteral(" items"):QString()):QStringLiteral("Current selection: %1").arg(amount(sent)));
     }else operationTasks->progress(active->task,sent,total,active->op.endsWith("-tree")?"items":"bytes");
    }
    if(active->progress&&!active->cancelled){auto*d=active->progress.data();if(total){if(d->maximum()!=1000)d->setRange(0,1000);d->setValue(int(1000.0*double(qMin(sent,total))/double(total)));if(active->op.endsWith("-tree"))d->setLabelText(QString("%1 of %2 device items").arg(qMin(sent,total)).arg(total));}else if(d->maximum()!=0)d->setRange(0,0);}continue;
   }
   auto r=std::move(*active);active.reset();const bool lost=status==2;if(lost){
    // The worker reported a terminal transport loss, but native teardown
    // can still stall. Reuse the exact process retirement deadlines; no
    // operation is replayed or acknowledged as successful.
    broken=true;closeGracefully();
   }
   if(status||r.cancelled)fail(r,status?QString::fromUtf8(payload):QStringLiteral("The device response arrived after cancellation; the operation may have completed."));else{if(r.op=="scan"){latestListing=r.id;latestListingUri=r.uri;}discard(r);if(!retired&&operationTasks&&r.task&&!r.grouped)operationTasks->finish(r.task,true);if(!retired&&r.done)r.done(std::move(payload));}
   if(retired)return;if(lost){lostNotified=true;if(sessionLost)sessionLost(currentMount);return;}dispatch();armIdle();
  }
 }
};
