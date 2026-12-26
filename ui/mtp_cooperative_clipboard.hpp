// Window-owned exact clipboard publication and bounded per-Paste leases.
// The source retains its existing MTP tickets and native worker; a
// recipient sees only a copy capability, not an externally openable URI.
 struct CooperativeClipboardOffer{
  QString token;QByteArray payload,capability;int total=0;quint64 publication=0;
  QPointer<MtpSession> worker;QPointer<QMimeData> object;
  QPointer<MtpClipboardCapability::Source> transport;
 };
 struct CooperativeClipboardTransfer{
  std::shared_ptr<CooperativeClipboardOffer> offer;
  quint64 lease=0,task=0;bool transferDone=false,transportClosed=false,started=false;
  QPointer<QLocalSocket> socket;QPointer<MtpDragCapability::SourceTask> channel;
 };
 quint64 mtpClipboardPublication=0;
 std::shared_ptr<CooperativeClipboardOffer> cooperativeMtpClipboard;
 QHash<quint64,std::shared_ptr<CooperativeClipboardTransfer>> cooperativeClipboardTransfers;

 bool ownsCooperativeMtpClipboard(const std::shared_ptr<CooperativeClipboardOffer>& offer)const{
  if(!offer||shuttingDown||mtpClipboardPublishing||cooperativeMtpClipboard!=offer||
     offer->publication!=mtpClipboardPublication||!offer->worker||offer->worker.data()!=mtp||
     mtp->token()!=offer->token||offer->payload!=ownedMtpClipboard||!offer->object)return false;
  auto*clipboard=QApplication::clipboard();
  return clipboard->ownsClipboard()&&ownsMtpClipboardObject(clipboard->mimeData())&&
         offer->object.data()==ownedMtpClipboardObject.data()&&
         offer->object->data(mtpClipboardMime)==offer->payload&&
         offer->object->data(MtpClipboardCapability::mime)==offer->capability;
 }
 bool currentCooperativeMtpClipboard(const QByteArray&data)const{
  return cooperativeMtpClipboard&&cooperativeMtpClipboard->payload==data&&
         ownsCooperativeMtpClipboard(cooperativeMtpClipboard);
 }
 void revokeCooperativeMtpClipboard(){
  auto offer=std::exchange(cooperativeMtpClipboard,{});
  if(!offer||!offer->transport)return;
  offer->transport->revoke();
  // A revoked offer can no longer accept new work. Its already admitted
  // native copy remains owned by the source, including receipt drainage.
  if(!cooperativeClipboardTransfers.contains(offer->publication))offer->transport->deleteLater();
 }
 void cleanupCooperativeMtpClipboard(const std::shared_ptr<CooperativeClipboardTransfer>&work){
  const auto offer=work->offer;
  if(shuttingDown||cooperativeClipboardTransfers.value(offer->publication)!=work||
     !work->transferDone||!work->transportClosed)return;
  cooperativeClipboardTransfers.remove(offer->publication);
  if(work->channel)work->channel->deleteLater();
  if(!offer->transport)return;
  if(!offer->transport->finish(work->lease)){
   // An internal lease mismatch must never permit another transfer.
   if(cooperativeMtpClipboard==offer)revokeCooperativeMtpClipboard();
   else{offer->transport->revoke();offer->transport->deleteLater();}
   return;
  }
  if(cooperativeMtpClipboard!=offer||!offer->transport->accepting()){
   if(cooperativeMtpClipboard==offer)revokeCooperativeMtpClipboard();
   else offer->transport->deleteLater();
  }
 }
 void finishCooperativeMtpClipboard(const std::shared_ptr<CooperativeClipboardTransfer>&work,bool ok,bool cancelled,int done,QString error){
  if(shuttingDown||cooperativeClipboardTransfers.value(work->offer->publication)!=work||work->transferDone)return;
  work->transferDone=true;QPointer<Window> owner(this);
  if(!work->channel||!work->channel->finished(ok,cancelled,done,std::move(error))){
   if(work->socket)work->socket->abort(); // unreportable receipt, not retry authority
   work->transportClosed=true;
  }
  if(owner)cleanupCooperativeMtpClipboard(work);
 }
 void admitCooperativeMtpClipboard(const std::shared_ptr<CooperativeClipboardOffer>&offer,
   MtpDragCapability::Request request,QLocalSocket*socket,quint64 lease){
  if(!offer||!offer->transport||!socket||!lease)return;
  if(shuttingDown||cooperativeClipboardTransfers.size()>=8||cooperativeClipboardTransfers.contains(offer->publication)){
   socket->abort();offer->transport->finish(lease);return;
  }
  auto work=std::make_shared<CooperativeClipboardTransfer>();work->offer=offer;work->lease=lease;work->socket=socket;
  cooperativeClipboardTransfers.insert(offer->publication,work);QPointer<Window> owner(this);
  work->channel=new MtpDragCapability::SourceTask(socket,offer->total,[owner,work]{
   if(owner&&!owner->shuttingDown&&owner->cooperativeClipboardTransfers.value(work->offer->publication)==work&&
      work->started&&owner->mtpBusy&&work->task&&owner->mtpTaskId==work->task)
    owner->operationTasks.cancel(work->task);
  },[owner,work]{
   if(!owner||owner->shuttingDown)return;
   work->transportClosed=true;owner->cleanupCooperativeMtpClipboard(work);
  },this);
  work->channel->start();if(!owner||shuttingDown)return;
  const auto refuse=[&](QString why){finishCooperativeMtpClipboard(work,false,false,0,std::move(why));};
  if(!work->channel||!work->channel->connected()){refuse("MTP recipient disconnected before copy admission");return;}
  if(!ownsCooperativeMtpClipboard(offer)||mtpBusy||batchActive||mtp->busy()||
     admittedMtpPayload(offer->payload)["rows"].toArray().size()!=offer->total){
   refuse("Device clipboard selection changed or source is busy");return;
  }
  if(!MtpDragCapability::destinationPath(request.destination)||
     ::faccessat(AT_FDCWD,QFile::encodeName(request.destination).constData(),W_OK|X_OK,AT_EACCESS)!=0){
   refuse("Paste destination is unavailable or read-only");return;
  }
  auto receipts=std::make_shared<MtpGetReceipts>();
  receipts->started=[owner,work]{
   if(!owner||owner->shuttingDown||owner->cooperativeClipboardTransfers.value(work->offer->publication)!=work||
      !work->channel||!work->channel->connected()||!owner->ownsCooperativeMtpClipboard(work->offer))return false;
   work->task=owner->mtpTaskId;
   work->started=work->task&&work->channel->accepted()&&work->channel->connected();return work->started;
  };
  receipts->progress=[owner,work](int done){if(owner&&!owner->shuttingDown&&work->channel)work->channel->progress(done);};
  receipts->finished=[owner,work](bool ok,bool cancelled,int done,QString error){
   if(owner&&!owner->shuttingDown)owner->finishCooperativeMtpClipboard(work,ok,cancelled,done,std::move(error));
  };
  downloadMtpPayload(offer->payload,request.destination,true,request.identity,std::move(receipts),MtpCooperativeOrigin::Clipboard);
 }
 void prepareCooperativeMtpClipboard(QMimeData*m,const QString&token,int total){
  if(shuttingDown||cooperativeMtpClipboard||!m||!mtp||mtp->token()!=token||
     cooperativeClipboardTransfers.size()>=8)return;
  auto offer=std::make_shared<CooperativeClipboardOffer>();
  offer->token=token;offer->payload=ownedMtpClipboard;offer->total=total;offer->worker=mtp;offer->object=m;
  // A new publication is never authorized by byte equality alone.
  if(++mtpClipboardPublication==0)++mtpClipboardPublication;offer->publication=mtpClipboardPublication;
  cooperativeMtpClipboard=offer;QPointer<Window> owner(this);
  std::weak_ptr<CooperativeClipboardOffer> weak=offer;
  offer->transport=new MtpClipboardCapability::Source(total,[owner,weak]{
   auto current=weak.lock();return owner&&current&&owner->ownsCooperativeMtpClipboard(current);
  },[owner,weak](MtpDragCapability::Request request,QLocalSocket*socket,quint64 lease){
   auto current=weak.lock();
   if(owner&&current&&!owner->shuttingDown)owner->admitCooperativeMtpClipboard(current,std::move(request),socket,lease);
   else if(socket)socket->abort();
  },this);
  const auto capability=offer->transport->listen();
  if(capability.isEmpty()){revokeCooperativeMtpClipboard();return;}
  offer->capability=capability;m->setData(MtpClipboardCapability::mime,capability);
 }
 void activateCooperativeMtpClipboard(){
  auto offer=cooperativeMtpClipboard;
  if(offer&&(!offer->transport||!ownsCooperativeMtpClipboard(offer)||!offer->transport->activate()))
   revokeCooperativeMtpClipboard();
 }
 void retireCooperativeMtpClipboard(){
  auto current=std::exchange(cooperativeMtpClipboard,{});
  auto active=std::exchange(cooperativeClipboardTransfers,{});
  for(auto&work:active){
   if(work->channel)delete work->channel.data();
   if(work->offer->transport)delete work->offer->transport.data();
  }
  if(current&&current->transport)delete current->transport.data();
  // Source teardown invalidates only our own exact MTP publication.
  // An ordinary file/text clipboard or another owner's restored data
  // must never be cleared by closing this Window.
  auto*clipboard=QApplication::clipboard();
  const bool clear=clipboard->ownsClipboard()&&ownsMtpClipboardObject(clipboard->mimeData());
  ownedMtpClipboard.clear();ownedMtpClipboardObject.clear();
  if(clear)clipboard->clear();
 }
