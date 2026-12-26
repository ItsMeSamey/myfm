// Included inside Window. The native source still owns the only MTP
// worker and all pinned tickets. The receiver can request only a local
// pinned destination after actual Drop; no generic URI, Move or replay.
 struct CooperativeMtpOutgoing{
  QString token,origin;QByteArray payload;QJsonArray rows;quint64 tab=0,generation=0,task=0;
  QPointer<MtpSession> worker;QPointer<MtpDragCapability::Source> transport;
  QPointer<MtpDragCapability::SourceTask> channel;
  bool nativeDone=false,direct=false,handshakeClosed=false,admitted=false,transferDone=false,
       transportClosed=false,started=false,released=false;
 };
 std::shared_ptr<CooperativeMtpOutgoing> cooperativeMtpOutgoing;
 struct CooperativeMtpIncoming{
  QString dest;quint64 task=0;int total=0;bool finished=false;
  std::unique_ptr<MtpSession::DirectoryPin> parent;
  QPointer<QObject> transport;QPointer<MtpDragCapability::TargetTask> channel;
 };
 QHash<quint64,std::shared_ptr<CooperativeMtpIncoming>> cooperativeMtpIncoming;

 void releaseCooperativeMtp(const std::shared_ptr<CooperativeMtpOutgoing>& work){
  if(work->released)return;work->released=true;
  if(ownedMtpDrag==work->payload)ownedMtpDrag.clear();
  releaseMtpRows(work->token,work->rows);
  if(work->worker&&work->worker->token()==work->token)work->worker->retainDrag({});
 }
 void cleanupCooperativeMtp(const std::shared_ptr<CooperativeMtpOutgoing>& work){
  if(shuttingDown||cooperativeMtpOutgoing!=work||!work->nativeDone)return;
  if(work->admitted?!work->transferDone:!work->handshakeClosed)return;
  releaseCooperativeMtp(work);
  // Keep the authenticated peer alive while the bounded terminal receipt
  // drains, but no longer retain any device tickets or worker admission.
  if(work->admitted&&!work->transportClosed)return;
  cooperativeMtpOutgoing.reset();
  if(work->channel)work->channel->deleteLater();
  if(work->transport)work->transport->deleteLater();
 }
 void finishCooperativeMtp(const std::shared_ptr<CooperativeMtpOutgoing>& work,bool success,bool cancelled,int done,QString error){
  if(shuttingDown||cooperativeMtpOutgoing!=work||work->transferDone)return;
  work->transferDone=true;QPointer<Window> owner(this);
  if(work->channel&&!work->channel->finished(success,cancelled,done,std::move(error))){
   // Invalid internal receipt is a transport failure, never fake success.
   if(work->transport)work->transport->deleteLater();
   work->transportClosed=true;
  }
  if(owner)cleanupCooperativeMtp(work);
 }
 void admitCooperativeMtp(const std::shared_ptr<CooperativeMtpOutgoing>& work,
                          MtpDragCapability::Request request,QLocalSocket* socket){
  if(shuttingDown||cooperativeMtpOutgoing!=work||work->admitted||!work->nativeDone||work->direct)return;
  work->admitted=true;QPointer<Window> owner(this);
  work->channel=new MtpDragCapability::SourceTask(socket,work->rows.size(),[owner,work]{
   if(owner&&!owner->shuttingDown&&owner->cooperativeMtpOutgoing==work&&work->started&&
      owner->mtpBusy&&work->task&&owner->mtpTaskId==work->task)owner->operationTasks.cancel(work->task);
  },[owner,work]{
   if(!owner||owner->shuttingDown)return;work->transportClosed=true;owner->cleanupCooperativeMtp(work);
  },this);
  work->channel->start();
  if(!owner||shuttingDown)return;
  const auto refuse=[&](QString why){showOperationError(why);finishCooperativeMtp(work,false,false,0,std::move(why));};
  if(!work->channel||!work->channel->connected()){refuse("MTP recipient disconnected before copy admission");return;}
  if(!work->worker||mtp!=work->worker.data()||mtp->token()!=work->token||ownedMtpDrag!=work->payload||
     generation!=work->generation||path!=work->origin||activeTabIdentity()!=work->tab||!stableRows()||mtpBusy||batchActive){
   refuse("Device selection or session changed before copy admission");return;
  }
  if(!MtpDragCapability::destinationPath(request.destination)||
     ::faccessat(AT_FDCWD,QFile::encodeName(request.destination).constData(),W_OK|X_OK,AT_EACCESS)!=0){
   refuse("Drop destination is unavailable or read-only");return;
  }
  auto receipts=std::make_shared<MtpGetReceipts>();
  receipts->started=[owner,work]{
   if(!owner||owner->shuttingDown||owner->cooperativeMtpOutgoing!=work||!work->channel||!work->channel->connected())return false;
   work->task=owner->mtpTaskId;
   // This is the source's real worker admission, not a promise by the
   // receiver merely accepting the native drop action.
   work->started=work->task&&work->channel->accepted()&&work->channel->connected();return work->started;
  };
  receipts->progress=[owner,work](int done){if(owner&&!owner->shuttingDown&&work->channel)work->channel->progress(done);};
  receipts->finished=[owner,work](bool ok,bool cancelled,int done,QString error){
   if(owner&&!owner->shuttingDown)owner->finishCooperativeMtp(work,ok,cancelled,done,std::move(error));
  };
  // The source independently opens and retains the exact receiver parent
  // receipt. It only consumes its own pinned data, always forceCopy.
  downloadMtpPayload(work->payload,request.destination,true,request.identity,std::move(receipts));
 }
 void markDirectMtpDrop(const QByteArray& data){
  if(cooperativeMtpOutgoing&&cooperativeMtpOutgoing->payload==data)cooperativeMtpOutgoing->direct=true;
 }
 void runCooperativeMtpDrag(QPointer<FileGrid> source,QString token,QJsonArray rows,quint64 tab,quint64 id,QString origin){
  if(!source||!mtp||cooperativeMtpOutgoing){releaseMtpRows(token,rows);return;}
  auto work=std::make_shared<CooperativeMtpOutgoing>();
  work->token=std::move(token);work->rows=std::move(rows);work->origin=std::move(origin);
  work->tab=tab;work->generation=id;work->worker=mtp;work->payload=mtpPayload(work->token,work->rows,false);
  cooperativeMtpOutgoing=work;ownedMtpDrag=work->payload;work->worker->retainDrag(work->token);
  QPointer<Window> owner(this);
  work->transport=new MtpDragCapability::Source(work->rows.size(),[owner,work](MtpDragCapability::Request request,QLocalSocket* socket){
   if(owner&&!owner->shuttingDown)owner->admitCooperativeMtp(work,std::move(request),socket);
  },[owner,work](QString){
   if(!owner||owner->shuttingDown)return;work->handshakeClosed=true;owner->cleanupCooperativeMtp(work);
  },this);
  const auto offer=work->transport->listen();
  // Failed abstract listener admission leaves the ordinary same-window
  // private MIME available, without pretending a remote file URI exists.
  const auto action=source->exportVirtualItems(mtpClipboardMime,work->payload,{},MtpDragCapability::mime,offer);
  if(!owner||owner->shuttingDown)return;
  work->nativeDone=true;
  if(work->direct||offer.isEmpty()||work->handshakeClosed){
   work->handshakeClosed=true;if(work->transport)work->transport->cancel();
  }else if(work->transport)work->transport->nativeFinished(action);
  else work->handshakeClosed=true;
  if(owner)owner->cleanupCooperativeMtp(work);
 }

 void completeCooperativeMtpIncoming(const std::shared_ptr<CooperativeMtpIncoming>& work,bool ok,bool cancelled,int done,QString error){
  if(shuttingDown||work->finished||cooperativeMtpIncoming.value(work->task)!=work)return;
  work->finished=true;
  operationTasks.progress(work->task,done,work->total,QStringLiteral("items"));
  if(cancelled)operationTasks.acknowledgeCancellation(work->task);
  operationTasks.finish(work->task,ok,error);
  invalidate(work->dest);if(usageSession)usageSession->invalidate(work->dest,true);
  if(path==work->dest)markDirectoryDirty();
  if(!error.isEmpty())showOperationError(error);
  cooperativeMtpIncoming.remove(work->task);
  if(work->channel)work->channel->deleteLater();
  if(work->transport)work->transport->deleteLater();
 }
 template<class Target,class Offer>
 bool receiveCooperativeMtp(const Offer& offer,const QString& dest){
  if(cooperativeMtpIncoming.size()>=8||!MtpDragCapability::destinationPath(dest))return false;
  auto work=std::make_shared<CooperativeMtpIncoming>();work->dest=dest;work->total=offer.items;
  work->parent=std::make_unique<MtpSession::DirectoryPin>(dest);
  if(!work->parent->matches(dest)||::faccessat(AT_FDCWD,QFile::encodeName(dest).constData(),W_OK|X_OK,AT_EACCESS)!=0)return false;
  // Actual Drop or explicit Paste. This mirror never opens a USB
  // device itself; the old source's exact pinned worker is authoritative.
  work->task=operationTasks.begin(QStringLiteral("Copy from device"),dest,work->total,QStringLiteral("items"),nullptr,false,false);
  if(!work->task)return false;
  cooperativeMtpIncoming.insert(work->task,work);operationTasks.activity(work->task,"Waiting for source");
  QPointer<Window> owner(this);
  auto*transport=new Target(offer,dest,work->parent->identity(),[owner,work](QLocalSocket* socket){
   if(!owner||owner->shuttingDown||work->finished)return;
   if(!work->parent->matches(work->dest)){
    socket->abort();owner->completeCooperativeMtpIncoming(work,false,false,0,"Copy destination directory changed");return;
   }
   work->channel=new MtpDragCapability::TargetTask(socket,work->total,[owner,work](MtpDragCapability::Reply reply){
    if(!owner||owner->shuttingDown||work->finished)return;
    if(reply.kind==MtpDragCapability::ReplyKind::Accepted){
     owner->operationTasks.activity(work->task,{});
     owner->operationTasks.setCancelHandler(work->task,[work]{return work->channel&&work->channel->cancel();},
       QStringLiteral("Cancelling after current selected item"));
    }else if(reply.kind==MtpDragCapability::ReplyKind::Progress)
     owner->operationTasks.progress(work->task,reply.done,reply.total,QStringLiteral("items"));
    else owner->completeCooperativeMtpIncoming(work,reply.success,reply.cancelled,reply.done,std::move(reply.error));
   },[owner,work](QString error,int done){
    if(owner&&!owner->shuttingDown)owner->completeCooperativeMtpIncoming(work,false,false,done,std::move(error));
   },owner);
   work->channel->start();
  },[owner,work](QString error){
   if(owner&&!owner->shuttingDown)owner->completeCooperativeMtpIncoming(work,false,false,0,std::move(error));
  },this);
  work->transport=transport;transport->start();
  return !work->finished;
 }
 bool receiveCooperativeMtpDrop(const QByteArray& data,const QString& dest){
  const auto offer=MtpDragCapability::Offer::decode(data);
  return offer&&receiveCooperativeMtp<MtpDragCapability::Target>(*offer,dest);
 }
 bool receiveCooperativeMtpClipboard(const QByteArray& data,const QString&dest){
  const auto offer=MtpClipboardCapability::Offer::decode(data);
  return offer&&receiveCooperativeMtp<MtpClipboardCapability::Target>(*offer,dest);
 }
 void retireCooperativeMtp(){
  // Logical Window retirement precedes destruction of its C++ members.
  // Tear down channels while all captured callback owners are still valid.
  auto outgoing=std::exchange(cooperativeMtpOutgoing,{});
  if(outgoing){if(outgoing->channel)delete outgoing->channel.data();if(outgoing->transport)delete outgoing->transport.data();}
  auto incoming=std::exchange(cooperativeMtpIncoming,{});
  for(auto&work:incoming){if(work->channel)delete work->channel.data();if(work->transport)delete work->transport.data();}
 }
