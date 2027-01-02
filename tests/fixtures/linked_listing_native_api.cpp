// SPDX-License-Identifier: MIT
// Owned ABI regression fixture, never packaged. Exact public symbols drive
// real MyFM listing/scheduler cancellation, no helper processes.
#include <mysync.h>
#include <QtCore>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <cassert>
#include <chrono>
struct mysync_client{};
struct mysync_cancel{std::mutex mutex;std::condition_variable changed;bool cancelled=false;};
struct mysync_folder_frame{QByteArray header,raw;};
static std::mutex logMutex;static std::atomic<int> sequence{0};
static void record(const char*op,QByteArrayView id,int token){
    std::lock_guard lock(logMutex);QFile f(qEnvironmentVariable("MYFM_FIXTURE_LOG_ROOT","/fixture")+"/peer.jsonl");assert(f.open(QIODevice::Append));
    const auto bytes=QJsonDocument(QJsonObject{{"op",op},{"id",QString::fromUtf8(id)},{"token",token}}).toJson(QJsonDocument::Compact)+'\n';assert(f.write(bytes)==bytes.size());assert(f.flush());
}
struct GuiItem {QString name,parent,mime;QByteArray contents;bool dir=false;QString originalParent;};
static std::mutex guiMutex;static QHash<QString,GuiItem> guiItems;static quint32 guiNext=0;
static const QString guiPeer=QString(64,'a')+"_"+QString(64,'b');
static QByteArray guiBytes(mysync_slice value){return value.len?QByteArray::fromRawData(reinterpret_cast<const char*>(value.data),qsizetype(value.len)):QByteArray();}
static void guiInit(){
 if(!guiItems.isEmpty())return;
 const QString folder="vnd.android.document/directory";
 guiItems.insert(guiPeer,{"Fixture",{},folder,{},true,{}});
 guiItems.insert(guiPeer+".shared",{"Shared",guiPeer,folder,{},true,{}});
 guiItems.insert(guiPeer+".trash",{"Trash",guiPeer,folder,{},true,{}});
 guiItems.insert(guiPeer+".seed",{"seed.bin",guiPeer+".shared","application/octet-stream",QByteArray("owned\0seed\xff",11),false,{}});
 guiItems.insert(guiPeer+".slow",{"Slow",guiPeer+".shared",folder,{},true,{}});
}
static QString guiHash(const QByteArray&data){return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());}
static QJsonObject guiRow(const QString&id,const GuiItem&i){
 const bool root=id==guiPeer||id==guiPeer+".shared"||id==guiPeer+".trash";
 QJsonObject row{{"id",id},{"name",i.name},{"mime",i.mime},{"writable",id!=guiPeer&&id!=guiPeer+".trash"},{"delete",!root},{"trash",!root},{"trashed",!i.originalParent.isEmpty()},{"size",i.dir?0:i.contents.size()}};
 if(!i.dir)row["digestVersion"]=guiHash(i.contents);return row;
}
static mysync_folder_frame *guiFrame(const QJsonObject&row,QByteArray raw={}){return new mysync_folder_frame{QJsonDocument(row).toJson(QJsonDocument::Compact),std::move(raw)};}
static mysync_status guiRequest(mysync_cancel*c,const mysync_folder_query*q,mysync_slice raw,mysync_folder_frame**out){
 const auto id=QString::fromUtf8(guiBytes(q->id));const int token=++sequence;
 if(q->kind==MYSYNC_FOLDER_LIST&&id==guiPeer+".slow"){
  record("list",id.toUtf8(),token);std::unique_lock lock(c->mutex);c->changed.wait(lock,[&]{return c->cancelled;});record("retired",id.toUtf8(),token);return MYSYNC_CANCELLED;
 }
 std::lock_guard lock(guiMutex);guiInit();
 if(q->kind==MYSYNC_FOLDER_ROOTS){QJsonArray rows{guiRow(guiPeer,guiItems.value(guiPeer))};*out=new mysync_folder_frame{QJsonDocument(rows).toJson(QJsonDocument::Compact),{}};return MYSYNC_OK;}
 if(!guiItems.contains(id))return MYSYNC_REJECTED;
 auto &item=guiItems[id];
 switch(q->kind){
 case MYSYNC_FOLDER_STAT:record("stat",id.toUtf8(),token);*out=guiFrame(guiRow(id,item));break;
 case MYSYNC_FOLDER_LIST:{if(!item.dir)return MYSYNC_REJECTED;record("list",id.toUtf8(),token);QJsonArray rows;for(auto it=guiItems.cbegin();it!=guiItems.cend();++it)if(it->parent==id)rows.append(guiRow(it.key(),it.value()));*out=new mysync_folder_frame{QJsonDocument(rows).toJson(QJsonDocument::Compact),{}};break;}
 case MYSYNC_FOLDER_CREATE:{
  if(!item.dir||id==guiPeer||id==guiPeer+".trash")return MYSYNC_REJECTED;
  const auto name=QString::fromUtf8(guiBytes(q->name)),mime=QString::fromUtf8(guiBytes(q->mime));
  for(auto it=guiItems.cbegin();it!=guiItems.cend();++it)if(it->parent==id&&it->name==name)return MYSYNC_REJECTED;
  const auto made=guiPeer+".made"+QString::number(++guiNext);
  auto madeItem=GuiItem{name,id,mime,{},mime=="vnd.android.document/directory",{}};guiItems.insert(made,madeItem);record("create",made.toUtf8(),token);*out=guiFrame(guiRow(made,madeItem));break;
 }
 case MYSYNC_FOLDER_WRITE:{
  if(item.dir||q->offset!=quint64(item.contents.size())||raw.len>262144)return MYSYNC_REJECTED;
  item.contents.append(guiBytes(raw));record("write",id.toUtf8(),token);*out=guiFrame({{"written",qint64(raw.len)}});break;
 }
 case MYSYNC_FOLDER_READ:{
  if(item.dir||q->offset>quint64(item.contents.size())||q->length>262144)return MYSYNC_REJECTED;
  auto data=item.contents.mid(qsizetype(q->offset),qsizetype(q->length));record("read",id.toUtf8(),token);*out=guiFrame({{"length",data.size()}},data);break;
 }
 case MYSYNC_FOLDER_DIGEST:{
  const auto digest=guiHash(item.contents);if(item.dir||q->size!=quint64(item.contents.size())||guiBytes(q->version)!=digest.toLatin1())return MYSYNC_REJECTED;
  record("digest",id.toUtf8(),token);*out=guiFrame({{"id",id},{"version",digest},{"size",item.contents.size()},{"sha256",digest}});break;
 }
 case MYSYNC_FOLDER_RENAME:{
  const auto name=QString::fromUtf8(guiBytes(q->name));for(auto it=guiItems.cbegin();it!=guiItems.cend();++it)if(it.key()!=id&&it->parent==item.parent&&it->name==name)return MYSYNC_REJECTED;
  item.name=name;record("rename",id.toUtf8(),token);*out=guiFrame(guiRow(id,item));break;
 }
 case MYSYNC_FOLDER_DELETE:{
  for(auto it=guiItems.cbegin();it!=guiItems.cend();++it)if(it->parent==id)return MYSYNC_REJECTED;
  if(id==guiPeer||id==guiPeer+".shared"||id==guiPeer+".trash")return MYSYNC_REJECTED;
  guiItems.remove(id);record("delete",id.toUtf8(),token);*out=guiFrame({{"ok",true}});break;
 }
 default:return MYSYNC_REJECTED;
 }
 return MYSYNC_OK;
}
extern "C" {
uint32_t mysync_v1_abi_version(){return 1;}
mysync_cancel *mysync_v1_cancel_new(){return new mysync_cancel;}
void mysync_v1_cancel_request(mysync_cancel*c){std::lock_guard lock(c->mutex);c->cancelled=true;c->changed.notify_all();}
void mysync_v1_cancel_free(mysync_cancel*c){delete c;}
mysync_status mysync_v1_client_open(mysync_cancel*c,mysync_client**out,mysync_identity*identity){
    if(c){std::lock_guard lock(c->mutex);if(c->cancelled)return MYSYNC_CANCELLED;}
    *out=new mysync_client;memset(identity->account,'a',64);memset(identity->device,'0',64);return MYSYNC_OK;
}
void mysync_v1_client_free(mysync_client*c){delete c;}
mysync_status mysync_v1_folder_host_open(const mysync_client*,mysync_cancel*,mysync_folder_host**out,mysync_folder_frame**error){*out=nullptr;*error=nullptr;return MYSYNC_UNAVAILABLE;}
mysync_status mysync_v1_folder_host_next(const mysync_folder_host*,mysync_cancel*,mysync_folder_frame**out){*out=nullptr;return MYSYNC_UNAVAILABLE;}
mysync_status mysync_v1_folder_host_reply(const mysync_folder_host*,mysync_cancel*,uint64_t,mysync_slice,mysync_slice,mysync_folder_frame**out){*out=nullptr;return MYSYNC_UNAVAILABLE;}
void mysync_v1_folder_host_free(mysync_folder_host*){}
mysync_slice mysync_v1_folder_frame_header(const mysync_folder_frame*f){return {reinterpret_cast<const uint8_t*>(f->header.constData()),size_t(f->header.size())};}
mysync_slice mysync_v1_folder_frame_raw(const mysync_folder_frame*f){return {reinterpret_cast<const uint8_t*>(f->raw.constData()),size_t(f->raw.size())};}
void mysync_v1_folder_frame_free(mysync_folder_frame*f){delete f;}
mysync_status mysync_v1_folder_request(const mysync_client*,mysync_cancel*c,const mysync_folder_query*q,mysync_slice raw,mysync_folder_frame**out){
    assert(c&&q);*out=nullptr;if(qEnvironmentVariable("MYFM_FIXTURE_REVIEW_MODE")=="gui-broad")return guiRequest(c,q,raw,out);const auto id=QByteArrayView(reinterpret_cast<const char*>(q->id.data),qsizetype(q->id.len));
    const int token=++sequence;
    if(q->kind==MYSYNC_FOLDER_ROOTS){assert(!raw.len);record("roots",id,token);*out=new mysync_folder_frame{R"([{"id":"phone","name":"Phone","mime":"vnd.android.document/directory","writable":false}])",{}};return MYSYNC_OK;}
    if(q->kind==MYSYNC_FOLDER_STAT){
        assert(!raw.len);record("stat",id,token);
        if(id=="fast")*out=new mysync_folder_frame{R"({"id":"fast","name":"Fast","mime":"vnd.android.document/directory","writable":true})",{}};
        else return MYSYNC_REJECTED;
        return MYSYNC_OK;
    }
    if(q->kind==MYSYNC_FOLDER_CREATE){
        assert(!raw.len&&id=="fast"&&qEnvironmentVariable("MYFM_FIXTURE_REVIEW_MODE")=="broad-unknown");
        record("create",id,token);*out=new mysync_folder_frame{R"({"id":"created","name":"unknown.txt","mime":"text/plain","size":0,"writable":true})",{}};return MYSYNC_OK;
    }
    if(q->kind==MYSYNC_FOLDER_WRITE){
        assert(id=="created"&&q->offset==0&&QByteArrayView(reinterpret_cast<const char*>(raw.data),qsizetype(raw.len))=="fixture");
        record("write",id,token);*out=new mysync_folder_frame{R"({"error":"fixture lost mutation receipt"})",{}};return MYSYNC_UNKNOWN;
    }
    if(q->kind==MYSYNC_FOLDER_DELETE){record("delete",id,token);return MYSYNC_REJECTED;}
    assert(q->kind==MYSYNC_FOLDER_LIST&&!raw.len);record("list",id,token);
    if(id=="slow"){
        std::unique_lock lock(c->mutex);
        c->changed.wait(lock,[&]{return c->cancelled;});
        record("retired",id,token);return MYSYNC_CANCELLED;
    }
    if(id=="phone")*out=new mysync_folder_frame{R"([{"id":"slow","name":"Slow","mime":"vnd.android.document/directory","writable":false},{"id":"fast","name":"Fast","mime":"vnd.android.document/directory","writable":true}])",{}};
    else if(id=="fast")*out=new mysync_folder_frame{R"([{"id":"current","name":"current.png","mime":"image/png","size":1,"writable":false}])",{}};
    else return MYSYNC_REJECTED;
    return MYSYNC_OK;
}
}

struct mysync_folder_browse {
    int page=0,version=1;quint64 next=1,pending=0;bool selected=false;QString mode;QSet<QByteArray> wakes;
    QJsonObject selection,operation;
    int serial=0,copyOpens=0;QString activeItem;bool ready=false,advertised=false;
};
static const QString account(64,'a'), peer(64,'b'), local(64,'0'), pubkey(64,'c');
static const QByteArray sample("owned linked fixture bytes\0\xff",28);
static QJsonObject selection(){
    return {{"resource",QJsonObject{{"app_id","centeral.shared-folders"},{"resource_id","folder-a"}}},{"public_key",pubkey},
        {"descriptor",QJsonObject{{"version",1},{"export_id","export"},{"export_revision",2},{"protocol","centeral.live-folder.v1"},{"host_account",account},{"host_device",peer},{"resource_public_key",pubkey},{"root","root"},{"state","active"}}}};
}
static mysync_folder_frame* frame(QJsonObject h,QByteArray raw={}){return new mysync_folder_frame{QJsonDocument(h).toJson(QJsonDocument::Compact),std::move(raw)};}
static bool stopped(mysync_cancel*c){if(!c)return false;std::lock_guard lock(c->mutex);return c->cancelled;}
static mysync_folder_frame *begin(int version){return frame({{"kind","catalog_begin"},{"version",version},{"account",account},{"local_device",local}});}
static QByteArray bytes(mysync_slice s){return s.len?QByteArray::fromRawData(reinterpret_cast<const char*>(s.data),qsizetype(s.len)):QByteArray();}
// Mounted typed tests use the same actual native ABI as normal MyFM, not
// the retired subprocess wire fixture. Session serials are native actors.
static bool typedMode(const QString&mode){return mode=="gui-typed-copy"||mode=="gui-typed-stale"||mode=="gui-typed-readiness";}
static QString typedRoot(){return qEnvironmentVariable("MYFM_FIXTURE_LOG_ROOT");}
static bool typedMarker(const char*name){return QFileInfo::exists(typedRoot()+"/"+name);}
static void typedRecord(const char*kind,int serial,QString item={}){
    std::lock_guard lock(logMutex);QFile f(typedRoot()+"/native-peer.jsonl");assert(f.open(QIODevice::Append));
    const auto now=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto data=QJsonDocument(QJsonObject{{"kind",kind},{"session",serial},{"item",item},{"time",now}}).toJson(QJsonDocument::Compact)+'\n';assert(f.write(data)==data.size()&&f.flush());
}
static bool typedDelay(const char*kind,int serial,mysync_cancel*c){
    if(!typedMarker("armed")||qEnvironmentVariable("MYFM_DELAY_STAGE")!=QString::fromLatin1(kind))return !stopped(c);
    const auto held=QByteArray("held_")+kind,released=QByteArray("released_")+kind,cancelled=QByteArray("cancelled_")+kind;
    typedRecord(held.constData(),serial);assert(c);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(QByteArrayView(kind)=="copy_read"?10000:2500);
    std::unique_lock lock(c->mutex);
    while(!c->cancelled&&std::chrono::steady_clock::now()<deadline){
        if(QByteArrayView(kind)=="copy_read"&&typedMarker("release-copy-read"))break;
        c->changed.wait_for(lock,std::chrono::milliseconds(25));
    }
    if(c->cancelled){typedRecord(cancelled.constData(),serial);return false;}
    if(QByteArrayView(kind)=="copy_read")assert(typedMarker("release-copy-read"));
    typedRecord(released.constData(),serial);return true;
}
static const QString other(64,'d'),setup(64,'e'),otherKey(64,'f');
static QJsonObject typedSelection(const QString&device,const QString&key,const QString&resource,int revision){
    return {{"resource",QJsonObject{{"app_id","centeral.shared-folders"},{"resource_id",resource}}},{"public_key",key},
        {"descriptor",QJsonObject{{"version",1},{"export_id","export"},{"export_revision",revision},{"protocol","centeral.live-folder.v1"},{"host_account",account},{"host_device",device},{"resource_public_key",key},{"root","root"},{"state","active"}}}};
}
static QJsonObject typedPeer(const QString&device,const QString&name,bool roots,const QString&readiness){return {{"device_id",device},{"device_name",name},{"has_reviewed_roots",roots},{"readiness",readiness}};}
static QJsonObject typedExport(const QString&device,const QString&name,const QJsonObject&selected){return {{"device_id",device},{"device_name",name},{"display_name","Shared"},{"selection",selected},{"read",true},{"new_file_upload_hint",false}};}
static void typedCatalogSnapshot(mysync_folder_browse*b){b->ready=typedMarker("ready");b->advertised=b->ready||qEnvironmentVariable("MYFM_PEER_FIXTURE_STALE_AD")=="1";}
static QByteArray typedPayload(const mysync_folder_browse*b,const QString&item){
    if(b->mode=="gui-typed-stale")return item=="file1"?sample:QByteArray();
    if(item=="file1")return QByteArray("owned-alpha\0\xff",13);
    if(item=="file2")return QByteArray("owned-beta\0\x80",12);
    return {};
}
static QJsonObject typedFile(const mysync_folder_browse*b,const QString&item){return {{"handle",item},{"name",b->mode=="gui-typed-stale"?QStringLiteral("File"):item=="file1"?QStringLiteral("alpha.bin"):QStringLiteral("beta.bin")},{"directory",false},{"size",typedPayload(b,item).size()}};}
static QJsonObject typedDir(const QString&handle,const QString&name){return {{"handle",handle},{"name",name},{"directory",true},{"size",QJsonValue::Null}};}
extern "C" {
static mysync_status browse_open(int version,mysync_cancel*c,mysync_folder_browse**out,mysync_folder_frame**beginOut){
    *out=nullptr;*beginOut=nullptr;
    if(stopped(c))return MYSYNC_CANCELLED;
    const auto mode=qEnvironmentVariable("MYFM_FIXTURE_REVIEW_MODE");const int token=++sequence;
    if(typedMode(mode)){
        assert(version==2&&!typedRoot().isEmpty());typedRecord("catalog",token);
        if(!typedDelay("catalog",token,c)){typedRecord("open_cancelled",token);return MYSYNC_CANCELLED;}
        auto*b=new mysync_folder_browse;b->mode=mode;b->version=version;b->serial=token;typedCatalogSnapshot(b);*out=b;*beginOut=begin(version);return MYSYNC_OK;
    }
    if(mode=="slow-catalog"){
        assert(c);record("browse_wait","catalog",token);
        std::unique_lock lock(c->mutex);c->changed.wait(lock,[&]{return c->cancelled;});
        record("retired","catalog",token);return MYSYNC_CANCELLED;
    }
    record("browse_open","catalog",token);
    auto *b=new mysync_folder_browse;b->mode=mode;b->version=version;*out=b;*beginOut=begin(version);return MYSYNC_OK;
}
mysync_status mysync_v1_folder_browse_open(const mysync_client*,mysync_cancel*c,mysync_folder_browse**out,mysync_folder_frame**beginOut){return browse_open(1,c,out,beginOut);}
mysync_status mysync_v1_folder_browse_open_v2(const mysync_client*,mysync_cancel*c,mysync_folder_browse**out,mysync_folder_frame**beginOut){return browse_open(2,c,out,beginOut);}
mysync_status mysync_v1_folder_browse_wake(const mysync_folder_browse*ptr,mysync_cancel*c,mysync_slice device,mysync_slice request,mysync_folder_frame**out){
    if(stopped(c))return MYSYNC_CANCELLED;auto*b=const_cast<mysync_folder_browse*>(ptr);assert(b->version==2&&b->page==3&&!b->selected);
    const auto id=bytes(request);
    if(typedMode(b->mode)){
        assert(id.size()==32);const auto target=QString::fromUtf8(bytes(device));
        assert(target==peer||target==other||target==setup);typedRecord("wake_device",b->serial,target);
        if(target!=setup){assert(target==peer||(b->mode!="gui-typed-readiness"&&target==other));*out=frame({{"kind","wake_result"},{"request_id",QString::fromLatin1(id)},{"device_id",target},{"state","ready"},{"reason","verified_root"}});return MYSYNC_OK;}
        if(b->mode!="gui-typed-readiness"||qEnvironmentVariable("MYFM_PEER_FIXTURE_STAGE")=="readiness"){
            *out=frame({{"kind","wake_result"},{"request_id",QString::fromLatin1(id)},{"device_id",setup},{"state","unsupported"},{"reason","peer_unsupported"}});return MYSYNC_OK;
        }
        if(qEnvironmentVariable("MYFM_PEER_FIXTURE_STAGE")=="wake"||qEnvironmentVariable("MYFM_PEER_FIXTURE_STALE_AD")=="1"){
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
            std::unique_lock lock(c->mutex);while(!c->cancelled&&!typedMarker("ready")&&std::chrono::steady_clock::now()<deadline)c->changed.wait_for(lock,std::chrono::milliseconds(20));
            if(c->cancelled)return MYSYNC_CANCELLED;
        }
        const bool ready=typedMarker("ready");*out=frame({{"kind","wake_result"},{"request_id",QString::fromLatin1(id)},{"device_id",setup},{"state",ready?"ready":"starting"},{"reason",ready?"verified_root":"host_starting"}});return MYSYNC_OK;
    }
    assert(id.size()==32&&bytes(device)==peer.toLatin1());
    const bool duplicate=b->wakes.contains(id);b->wakes.insert(id);
    const auto received=b->mode=="wake-wrong-receipt"?QString(32,'f'):QString::fromLatin1(id);
    *out=frame({{"kind","wake_result"},{"request_id",received},{"device_id",peer},{"state",duplicate?"unknown":"starting"},{"reason",duplicate?"duplicate_original":"host_starting"}});return MYSYNC_OK;
}
mysync_status mysync_v1_folder_browse_catalog_next(const mysync_folder_browse*ptr,mysync_cancel*c,mysync_folder_frame**out){
    if(stopped(c))return MYSYNC_CANCELLED;auto*b=const_cast<mysync_folder_browse*>(ptr);
    if(typedMode(b->mode)){
        const bool readiness=b->mode=="gui-typed-readiness";
        const QString setupName=b->ready?"Renamed":"Setup";
        const auto first=typedSelection(peer,pubkey,readiness?"fixture-b":"folder-a",readiness?1:2);
        const auto second=typedSelection(other,otherKey,"folder-b",1);
        switch(b->page++){
        case 0:{QJsonArray rows{typedPeer(peer,"Same",true,"ready")};if(!readiness)rows.append(typedPeer(other,"Same",true,"ready"));rows.append(typedPeer(setup,setupName,readiness&&b->advertised,readiness&&b->advertised?"ready":"unknown"));*out=frame({{"kind","catalog_connections"},{"peers",rows}});return MYSYNC_OK;}
        case 1:{QJsonArray roots{typedExport(peer,"Same",first)};if(!readiness)roots.append(typedExport(other,"Same",second));else if(b->advertised)roots.append(typedExport(setup,setupName,typedSelection(setup,pubkey,"fixture-e",1)));*out=frame({{"kind","catalog_page"},{"roots",roots}});return MYSYNC_OK;}
        case 2:*out=frame({{"kind","catalog_end"}});return MYSYNC_OK;
        default:return MYSYNC_INVALID;
        }
    }
    switch(b->page++){
    case 0:{QJsonObject row{{"device_id",peer},{"device_name","Fixture"},{"has_reviewed_roots",true}};if(b->version==2)row["readiness"]="unknown";*out=frame({{"kind","catalog_connections"},{"peers",QJsonArray{row}}});break;}
    case 1:*out=frame({{"kind","catalog_page"},{"roots",QJsonArray{QJsonObject{{"device_id",peer},{"device_name","Fixture"},{"display_name","Shared"},{"selection",selection()},{"read",true},{"new_file_upload_hint",false}}}}});break;
    case 2:*out=frame({{"kind","catalog_end"}});break;
    default:return MYSYNC_INVALID;
    }return MYSYNC_OK;
}
mysync_status mysync_v1_folder_browse_refresh(const mysync_folder_browse*ptr,mysync_cancel*c,mysync_folder_frame**out){
    if(stopped(c))return MYSYNC_CANCELLED;auto*b=const_cast<mysync_folder_browse*>(ptr);assert(!b->selected&&b->page==3);
    if(typedMode(b->mode)){typedRecord("catalog",b->serial);if(typedMarker("stale")){assert(QFile::remove(typedRoot()+"/stale"));return MYSYNC_UNAVAILABLE;}if(!typedDelay("catalog",b->serial,c))return MYSYNC_CANCELLED;typedCatalogSnapshot(b);}
    b->page=0;*out=begin(b->version);return MYSYNC_OK;
}
mysync_status mysync_v1_folder_browse_select(const mysync_folder_browse*ptr,mysync_cancel*c,mysync_slice selected,mysync_slice ns,uint64_t seq,mysync_folder_frame**out){
    if(stopped(c))return MYSYNC_CANCELLED;auto*b=const_cast<mysync_folder_browse*>(ptr);
    assert(b->page==3&&!b->selected&&ns.len==32&&seq>0);b->selection=QJsonDocument::fromJson(bytes(selected)).object();
    if(typedMode(b->mode)){assert(b->mode!="gui-typed-readiness"&&b->selection==typedSelection(peer,pubkey,"folder-a",2));typedRecord("open",b->serial);if(!typedDelay("open",b->serial,c))return MYSYNC_CANCELLED;}
    else assert(b->selection==selection());b->selected=true;
    b->operation={{"namespace",QString::fromLatin1(bytes(ns))},{"sequence",qint64(seq)}};
    const QJsonObject write{{"provider_generation",QString(32,'1')},{"local_policy_revision",QJsonValue::Null},{"expected_account",account},{"expected_local_device",local},{"session_id","fixture-session"},{"session_created_at",1},{"expected_peer_device",b->mode=="bad-guard"?QString(64,'d'):peer},{"expected_protocol","centeral.live-folder.v1"},{"expected_initiated_by_local",true},{"peer_transport_generation",1}};
    const QJsonObject registration{{"account_public_key",account},{"provider_instance",QString(32,'2')},{"app",QJsonObject{{"id","centeral.shared-folders"},{"display_name","Shared folders"},{"protocols",QJsonArray{"centeral.live-folder.v1"}}}},{"registration_revision","owned-revision"}};
    const QJsonObject guard{{"write",write},{"registration",registration},{"operation",b->operation}};
    *out=frame({{"kind","opened"},{"selection",b->selection},{"operation",b->operation},{"session","fixture-session"},{"guard",guard}});return MYSYNC_OK;
}
mysync_status mysync_v1_folder_browse_request(const mysync_folder_browse*ptr,mysync_cancel*c,uint64_t request,const mysync_folder_browse_query*q,mysync_folder_frame**out){
    if(stopped(c))return MYSYNC_CANCELLED;auto*b=const_cast<mysync_folder_browse*>(ptr);
    assert(b->selected&&!b->pending&&b->next==request);b->pending=b->next++;
    const auto handle=bytes(q->handle);QJsonObject result;QByteArray raw;
    if(typedMode(b->mode)){
        typedRecord("request",b->serial);
        const auto item=QString::fromUtf8(handle);
        const auto current=typedPayload(b,b->activeItem);const auto copyToken="token_"+b->activeItem;
        QJsonArray results;
        switch(q->kind){
        case MYSYNC_BROWSE_LIST:{assert(!q->cursor.len);if(!typedDelay("list",b->serial,c))return MYSYNC_CANCELLED;QJsonArray entries;
            if(handle=="root"){entries={typedDir("dir1","Contains/slash"),typedFile(b,"file1")};if(b->mode=="gui-typed-copy")entries.append(typedFile(b,"file2"));}
            else {assert(handle=="dir1");entries={typedDir("dir2","Other")};}
            results.append(QJsonObject{{"kind","entries"},{"entries",entries},{"next_cursor",QJsonValue::Null}});break;}
        case MYSYNC_BROWSE_STAT:assert(!typedPayload(b,item).isEmpty());results.append(QJsonObject{{"kind","stat"},{"entry",typedFile(b,item)}});break;
        case MYSYNC_BROWSE_OPEN_COPY:{assert(b->activeItem.isEmpty()&&!typedPayload(b,item).isEmpty());++b->copyOpens;typedRecord("open_copy",b->serial,item);
            if(typedMarker("revoke")||(qEnvironmentVariable("MYFM_DELAY_STAGE")=="partial"&&b->copyOpens==2)){results.append(QJsonObject{{"kind","failed"},{"code","permission_lost"}});break;}
            b->activeItem=item;results.append(QJsonObject{{"kind","copy_opened"},{"descriptor",QJsonObject{{"token","token_"+item},{"item",item},{"version","v1"},{"size",typedPayload(b,item).size()}}}});break;}
        case MYSYNC_BROWSE_READ_COPY:assert(!b->activeItem.isEmpty()&&item==copyToken&&q->offset==0&&q->length==uint32_t(current.size())&&current.size()>5);
            typedRecord("read_copy",b->serial,b->activeItem);if(!typedDelay("copy_read",b->serial,c))return MYSYNC_CANCELLED;raw=current;
            results={QJsonObject{{"kind","chunk"},{"offset",0},{"length",5},{"raw_offset",0},{"eof",false}},QJsonObject{{"kind","chunk"},{"offset",5},{"length",current.size()-5},{"raw_offset",5},{"eof",true}}};break;
        case MYSYNC_BROWSE_FINISH_COPY:assert(!b->activeItem.isEmpty()&&item==copyToken);typedRecord("finish_copy",b->serial,b->activeItem);results.append(QJsonObject{{"kind","copy_complete"},{"completion",QJsonObject{{"token",copyToken},{"version","v1"},{"size",current.size()},{"sha256",QString::fromLatin1(QCryptographicHash::hash(current,QCryptographicHash::Sha256).toHex())},{"eof",true}}}});break;
        case MYSYNC_BROWSE_CLOSE_COPY:assert(!b->activeItem.isEmpty()&&item==copyToken);typedRecord("close_copy",b->serial,b->activeItem);results.append(QJsonObject{{"kind","copy_closed"},{"token",copyToken}});b->activeItem.clear();break;
        default:return MYSYNC_INVALID;
        }
        *out=frame({{"kind","reply"},{"request_id",qint64(request)},{"results",results}},raw);return MYSYNC_OK;
    }
    const QJsonObject file{{"handle","file1"},{"name","File"},{"directory",false},{"size",sample.size()}};
    switch(q->kind){
    case MYSYNC_BROWSE_LIST:assert(handle=="root"&&!q->cursor.len);result={{"kind","entries"},{"entries",QJsonArray{file}},{"next_cursor",QJsonValue::Null}};break;
    case MYSYNC_BROWSE_STAT:assert(handle=="file1");result={{"kind","stat"},{"entry",file}};break;
    case MYSYNC_BROWSE_OPEN_COPY:assert(handle=="file1");result={{"kind","copy_opened"},{"descriptor",QJsonObject{{"token","token"},{"item","file1"},{"version","v1"},{"size",sample.size()}}}};break;
    case MYSYNC_BROWSE_READ_COPY:assert(handle=="token"&&q->offset==0&&q->length==uint32_t(sample.size()));raw=sample;
        result={{"kind","chunk"},{"offset",0},{"length",sample.size()},{"raw_offset",0},{"eof",true}};break;
    case MYSYNC_BROWSE_FINISH_COPY:assert(handle=="token");result={{"kind","copy_complete"},{"completion",QJsonObject{{"token","token"},{"version","v1"},{"size",sample.size()},{"sha256",QString::fromLatin1(QCryptographicHash::hash(sample,QCryptographicHash::Sha256).toHex())},{"eof",true}}}};break;
    case MYSYNC_BROWSE_CLOSE_COPY:assert(handle=="token");result={{"kind","copy_closed"},{"token","token"}};break;
    default:return MYSYNC_INVALID;
    }
    const qint64 receipt=b->mode=="bad-id"?qint64(request+1):qint64(request);
    *out=frame({{"kind","reply"},{"request_id",receipt},{"results",QJsonArray{result}}},raw);return MYSYNC_OK;
}
mysync_status mysync_v1_folder_browse_ack(const mysync_folder_browse*ptr,mysync_cancel*c,uint64_t request,mysync_folder_frame**out){
    if(stopped(c))return MYSYNC_CANCELLED;auto*b=const_cast<mysync_folder_browse*>(ptr);assert(b->pending==request);if(typedMode(b->mode))typedRecord("ack",b->serial);b->pending=0;*out=frame({{"kind","acknowledged"},{"request_id",qint64(request)}});return MYSYNC_OK;
}
mysync_status mysync_v1_folder_browse_close(const mysync_folder_browse*ptr,mysync_cancel*c,mysync_folder_frame**out){
    if(stopped(c))return MYSYNC_CANCELLED;auto*b=const_cast<mysync_folder_browse*>(ptr);assert(b->selected&&!b->pending);if(typedMode(b->mode))typedRecord("close",b->serial);*out=frame({{"kind","closed"},{"local_closed",true},{"remote_settlement","unobserved"}});return MYSYNC_OK;
}
void mysync_v1_folder_browse_free(mysync_folder_browse*b){if(typedMode(b->mode))typedRecord("free",b->serial);delete b;}
}
