#include <limits>
#include <cerrno>
#include <QtWidgets>
#include <QtConcurrent>
#include <QtEndian>
#include "directory_model_abi.hpp"
#include "directory_self_watch.hpp"
#include "thumbnail_invalidation.hpp"
#include "mtp_session.hpp"
#include "mtp_drag_task.hpp"
#include "mtp_clipboard_capability.hpp"
#include "sharp_style.hpp"
#include "thin_scroll.hpp"
#include "visual_admission.hpp"
#include "chrome_metrics.hpp"
#include "system_palette.hpp"
#include "open_with.hpp"
#include "local_launch.hpp"
#include "local_launch_fixture.hpp"
#include "properties_dialog.hpp"
#include "file_drag.hpp"
#include "selection_band.hpp"
#include "inline_rename.hpp"
#include "operation_tasks.hpp"
#include "operation_task_panel.hpp"
#include <QAbstractEventDispatcher>
#include <QImageReader>
#include <QFileSystemModel>
#include <QCryptographicHash>
#include <QBuffer>
#include <QVarLengthArray>
#include <functional>
#include <optional>
#include <atomic>
#include <memory>
#include <utility>
#include <tuple>
#include <cmath>
#include <vector>
#include <algorithm>
#include <array>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
static quint64 themeRevision=0;
static bool archivePath(const QString&p){return p.startsWith("archive:/");}
static const QString trashBrowsePrefix=QStringLiteral("trash:/item/");
static bool trashBrowsePath(const QString&p){return p.startsWith(trashBrowsePrefix);}
static QString trashBrowseParent(const QString&p){return p.indexOf('/',trashBrowsePrefix.size())<0?QStringLiteral("trash:/"):p.left(p.lastIndexOf('/'));}
static QString trashBrowseChild(const QString&p,const QString&name){return p+"/"+QString::fromLatin1(QUrl::toPercentEncoding(name));}
static QString archiveEncode(const QString&p){return QString::fromLatin1(QUrl::toPercentEncoding(p));}
static QString archiveDecode(const QString&p){return QUrl::fromPercentEncoding(p.toLatin1());}
static bool archiveFile(const QString&p){const auto n=p.toLower();for(const auto*ext:{".zip",".tar",".tgz",".tbz2",".txz",".tar.gz",".tar.xz",".tar.bz2",".tar.zst",".7z",".rar",".gz",".xz",".bz2",".zst",".cpio",".ar",".iso"})if(n.endsWith(QLatin1StringView(ext)))return true;return false;}
static QString archiveRoot(const QString&p){return QStringLiteral("archive:/")+archiveEncode(p)+QStringLiteral("!/");}
static QString archiveOuter(const QString&p){const auto idx=p.indexOf("!/",9);return idx<0?QString():archiveDecode(p.mid(9,idx-9));}
static QString archiveChild(const QString&p,const QString&name){const auto idx=p.lastIndexOf("!/");if(idx<0)return {};const auto current=archiveDecode(p.mid(idx+2));return p.left(idx+2)+archiveEncode(current.isEmpty()?name:current+"/"+name);}
static QString archiveParent(const QString&p){const auto idx=p.lastIndexOf("!/");if(idx<0)return {};const auto tail=archiveDecode(p.mid(idx+2));if(!tail.isEmpty()){const auto slash=tail.lastIndexOf('/');return p.left(idx+2)+(slash<0?QString():archiveEncode(tail.left(slash)));}const auto prior=p.left(idx);if(prior.contains("!/"))return archiveParent(prior);return QFileInfo(archiveOuter(p)).absolutePath();}
static QString archiveLabel(const QString&p){const auto idx=p.lastIndexOf("!/");if(idx<0)return p;const auto tail=archiveDecode(p.mid(idx+2));if(!tail.isEmpty())return tail.section('/',-1);auto base=p.left(idx);if(base.contains("!/"))return archiveDecode(base.mid(base.lastIndexOf("!/")+2)).section('/',-1);return QFileInfo(archiveOuter(p)).fileName();}
// Ordinary slash display; boundaries remain solely in the private archive URI.
static QString archiveLocationDisplay(const QString&p,const QString&outerDisplay){auto parts=p.mid(9).split("!/");parts[0]=outerDisplay;for(int i=1;i<parts.size();++i)parts[i]=archiveDecode(parts[i]);return parts.join("/");}



static QIcon themed(const QString&name,const QIcon&fallback={}){
 static QHash<QString,QIcon> cached;static quint64 epoch=~quint64{};if(epoch!=themeRevision){epoch=themeRevision;cached.clear();}
 if(auto it=cached.constFind(name);it!=cached.cend())return it->isNull()?fallback:*it;
 QIcon icon;QStringList roots=QIcon::themeSearchPaths();if(!roots.contains("/usr/share/icons"))roots<<"/usr/share/icons";
 const bool folder=name.startsWith("folder")||name.startsWith("user-")||name.startsWith("drive-");
 // Prefer an exact named KDE/Freedesktop SVG in the selected theme. Qt's
 // generic dash-name fallback can otherwise hide a configured folder color.
 const QStringList categories=folder?QStringList{"places","devices","status","apps","actions","mimetypes"}:QStringList{"actions","mimetypes","apps","devices","places","status"};
 const QStringList sizes=folder?QStringList{"64","48","32","22","16","scalable"}:QStringList{"22","24","32","48","64","16","scalable"};
 const auto theme=QIcon::themeName();if(!name.isEmpty()&&!name.contains('/')&&!theme.isEmpty())for(const auto&root:roots){for(const auto&cat:categories){for(const auto&size:sizes){const auto path=root+"/"+theme+"/"+cat+"/"+size+"/"+name+".svg";if(QFileInfo::exists(path)){icon=QIcon(path);break;}}if(!icon.isNull())break;}if(!icon.isNull())break;}
 if(icon.isNull())icon=QIcon::fromTheme(name);if(cached.size()<1024)cached.insert(name,icon);return icon.isNull()?fallback:icon;
}
// Places, devices and menu actions use the theme's *small* symbolic
// artwork. Keep the large coloured folder resolver exclusively for the grid.
static QString compactIconSource(const QString&name,int size){
 if(name.isEmpty()||name.contains('/')||QIcon::themeName().isEmpty())return {};
 const auto symbolic=name.endsWith("-symbolic")?name:name+QStringLiteral("-symbolic");
 QStringList roots=QIcon::themeSearchPaths();if(!roots.contains("/usr/share/icons"))roots<<"/usr/share/icons";
 const QStringList categories{"places","devices","actions","status","apps","mimetypes"};
 for(const auto&key:QStringList{symbolic,name})for(const auto&root:roots)for(const auto&cat:categories){
  const auto path=root+"/"+QIcon::themeName()+"/"+cat+"/"+QString::number(size)+"/"+key+".svg";
  if(QFileInfo::exists(path))return path;
 }
 return {};
}
static QIcon compactIcon(const QString&name,const QIcon&fallback={}){
 static QHash<QString,QIcon> cache;static quint64 epoch=~quint64{};
 if(epoch!=themeRevision){epoch=themeRevision;cache.clear();}
 if(auto it=cache.constFind(name);it!=cache.cend())return it->isNull()?fallback:*it;
 QIcon icon;for(int size:{16,22,24}){auto source=compactIconSource(name,size);if(!source.isEmpty())icon.addFile(source,QSize(size,size));}
 if(icon.isNull())icon=QIcon::fromTheme(name.endsWith("-symbolic")?name:name+"-symbolic",QIcon::fromTheme(name));
 if(cache.size()<512)cache.insert(name,icon);return icon.isNull()?fallback:icon;
}
static QIcon menuIcon(const QString&name,QStyle::StandardPixmap fallback=QStyle::SP_FileIcon){
 return compactIcon(name,QApplication::style()->standardIcon(fallback));
}
static QString trashIconName(bool full){return full?QStringLiteral("user-trash-full"):QStringLiteral("user-trash");}
// The 64px Breeze MIME family is the filled white-document artwork; the
// same theme's 16/22px symbolic text glyph is not a document silhouette.
static QIcon mimeIcon(const QMimeType&type){
 static QHash<QString,QIcon> cache;static quint64 epoch=~quint64{};if(epoch!=themeRevision){epoch=themeRevision;cache.clear();}const auto key=type.name();if(auto it=cache.constFind(key);it!=cache.cend())return *it;
 auto name=type.iconName();if(key=="text/plain"||key=="application/octet-stream"||name=="text-x-generic"||name.isEmpty())name="text-plain";
 QIcon icon;for(auto root:QIcon::themeSearchPaths()){auto candidate=root+"/"+QIcon::themeName()+"/mimetypes/64/"+name+".svg";if(QFileInfo::exists(candidate)){icon=QIcon(candidate);break;}}
 if(icon.isNull())icon=themed(name,themed(type.genericIconName(),themed("text-plain",QApplication::style()->standardIcon(QStyle::SP_FileIcon))));if(cache.size()<1024)cache.insert(key,icon);return icon;
}
static QString kdeIconConfigPath(){
 return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)).filePath("kdeglobals");
}
static QString configuredIconTheme(const QStringList&roots){
 // GTK-backed Qt platforms may return a perfectly valid, but different,
 // system icon theme. An explicit KDE Icons.Theme is the user's Qt/KDE
 // choice. Prefer it locally only if its theme index actually exists.
 const auto locations=QStandardPaths::standardLocations(QStandardPaths::GenericConfigLocation);
 for(const auto&location:locations){
  QSettings kde(QDir(location).filePath("kdeglobals"),QSettings::IniFormat);
  const auto name=kde.value("Icons/Theme").toString().trimmed();
  if(name.isEmpty())continue;
  if(name=="."||name==".."||name.contains('/')||name.contains('\\'))return {};
  for(const auto&root:roots)if(QFileInfo(QDir(root).filePath(name+"/index.theme")).isFile())return name;
  return {}; // Invalid explicit choice: use Qt's native fallback.
 }
 return {};
}
// Qt's tooltip class can retain its platform fallback (often light
// yellow) independently of QApplication's live Window/Text roles. Scope
// the correction to tooltips, including native widget help events and
// explicit QToolTip::showText; never replace the application's palette.
static void refreshTooltipPalette(){
 const auto current=qApp->palette();
 const auto bg=menuSurface(current,QPalette::Active),ink=current.color(QPalette::Active,QPalette::WindowText);
 const auto edge=surfaceMix(bg,ink,0.16);
 auto tip=current;
 for(auto group:{QPalette::Active,QPalette::Inactive,QPalette::Disabled}){
  for(auto role:{QPalette::Window,QPalette::ToolTipBase})tip.setColor(group,role,bg);
  for(auto role:{QPalette::WindowText,QPalette::ToolTipText})tip.setColor(group,role,ink);
  tip.setColor(group,QPalette::Mid,edge);
 }
 if(QToolTip::palette()!=tip)QToolTip::setPalette(tip);
}
static void applySystemTheme(){
 const bool systemPalette=SystemPalette::apply();
 ++themeRevision;
 // With a native platform theme, its palette is authoritative. The
 // generic MyWM fallback reads actual configured KDE colors first.
 QStringList roots=QIcon::themeSearchPaths();
 for(auto root:QStandardPaths::locateAll(QStandardPaths::GenericDataLocation,"icons",QStandardPaths::LocateDirectory))if(!roots.contains(root))roots<<root;
 if(!roots.contains("/usr/share/icons"))roots<<"/usr/share/icons";
 if(roots!=QIcon::themeSearchPaths())QIcon::setThemeSearchPaths(roots);
 static bool configuredOverride=false;
 auto configured=configuredIconTheme(roots);
 // A stale Breeze variant after a configured palette transition would
 // otherwise render white symbolic icons on a light surface (or reverse).
 // Preserve other explicit custom icon themes.
 if(systemPalette&&(configured=="breeze"||configured=="breeze-dark")){
  const auto p=qApp->palette();
  const auto contrasting=p.color(QPalette::Window).lightness()<p.color(QPalette::WindowText).lightness()?QStringLiteral("breeze-dark"):QStringLiteral("breeze");
  for(const auto&root:roots)if(QFileInfo(QDir(root).filePath(contrasting+"/index.theme")).isFile()){configured=contrasting;break;}
 }
 if(!configured.isEmpty()){
  if(QIcon::themeName()!=configured)QIcon::setThemeName(configured);
  configuredOverride=true;
 }else if(configuredOverride){
  QIcon::setThemeName(QString());
  configuredOverride=false;
 }
 // Clearing a Qt theme override may also restore a default search path.
 if(roots!=QIcon::themeSearchPaths())QIcon::setThemeSearchPaths(roots);
}
static void liveActionIcon(QAction*action,const QString&name,int fallback=-1){
 action->setProperty("myfmIconName",name);action->setProperty("myfmIconFallback",fallback);
 action->setIcon(compactIcon(name,fallback<0?QIcon():qApp->style()->standardIcon(QStyle::StandardPixmap(fallback))));
}
class Model:public QAbstractTableModel {
 friend int modelMimeFixture(QApplication&);
 struct Snapshot { std::shared_ptr<MyfmSnapshot> handle{myfm_snapshot_empty(),myfm_snapshot_drop};QHash<QByteArray,QImage> customImages; };
 struct MimeKey{QString filename;quint64 size;qint64 time;friend bool operator==(const MimeKey&,const MimeKey&)=default;friend size_t qHash(const MimeKey&k,size_t seed=0){return qHashMulti(seed,k.filename,k.size,k.time);}};
 mutable QCache<MimeKey,QString> detectedMime{4096};mutable QSet<MimeKey> mimePending;mutable int mimeInFlight=0;mutable QThreadPool mimePool;mutable QTimer mimeRefill;mutable bool mimeSaturated=false;quint64 mimeEpoch=0;bool retired_=false;std::shared_ptr<VisualAdmission> visual=std::make_shared<VisualAdmission>();
 void refillMime()const{if(mimeSaturated&&mimeInFlight<64&&!mimeRefill.isActive()&&!retired_&&visual->open())mimeRefill.start();}

 void requestMime(int oldRow,QString filename,MimeKey key,QString extensionMime)const{if(retired_||!visual->open()||!mutationAllowed||!basePath.startsWith('/')||mimePending.contains(key))return;if(mimeInFlight>=64){mimeSaturated=true;return;}mimePending.insert(key);++mimeInFlight;auto*self=const_cast<Model*>(this);auto*w=new QFutureWatcher<QString>(self);auto epoch=mimeEpoch;const auto ticket=visual->ticket();auto full=QDir(basePath).filePath(filename);auto raw=QFile::encodeName(filename);connect(w,&QFutureWatcherBase::finished,self,[self,w,key,raw,epoch,oldRow,ticket,extensionMime=std::move(extensionMime)]{auto type=w->result();w->deleteLater();--self->mimeInFlight;if(epoch!=self->mimeEpoch||!self->visual->admits(ticket)){self->refillMime();return;}self->mimePending.remove(key);self->detectedMime.insert(key,new QString(type));
 // The normal extension icon was already painted. Caching a confirming
 // sniff requires no model notification, layout or repaint. Only publish
 // an actual semantic MIME change to the still-current row identity.
 if(type!=extensionMime){MyfmRow row{};int r=oldRow;if(!self->row(r,row)||rawName(row)!=raw){auto ptr=reinterpret_cast<const uint8_t*>(raw.constData());r=self->transition?myfm_transition_find_name(self->transition,ptr,raw.size()):myfm_snapshot_find_name(self->dataSet.handle.get(),ptr,raw.size());}
  if(self->row(r,row)&&rawName(row)==raw&&row.size==key.size&&row.time==key.time)emit self->dataChanged(self->index(r,0),self->index(r,0),{Qt::DecorationRole});}
 self->refillMime();});w->setFuture(QtConcurrent::run(&mimePool,[full,filename,gate=visual,ticket]{if(!gate->admits(ticket))return QString();QMimeDatabase db;auto ext=db.mimeTypeForFile(filename,QMimeDatabase::MatchExtension);QByteArray bytes(16384,Qt::Uninitialized);const auto path=QFile::encodeName(full);bytes.resize(myfm_read_prefix(reinterpret_cast<const uint8_t*>(path.constData()),path.size(),reinterpret_cast<uint8_t*>(bytes.data()),bytes.size()));if(bytes.isEmpty())return ext.name();auto content=db.mimeTypeForData(bytes);bool text=content.inherits("text/plain")||content.name()=="application/x-zerosize";if(text&&(ext.inherits("text/plain")||ext.name().startsWith("text/")||QStringList{"application/json","application/xml","application/javascript","application/x-shellscript","application/toml"}.contains(ext.name())))return ext.name();if(content.name()=="application/octet-stream"){if(bytes.contains('\0')&&ext.inherits("text/plain"))return content.name();return ext.name();}return content.name();}));}
 Snapshot dataSet;bool hidden=false;int col=0;Qt::SortOrder order=Qt::AscendingOrder;quint64 revision=0,editEpoch_=0;
 MyfmTransition*transition=nullptr;const Snapshot*pending=nullptr;bool applying=false,sourceLoading=false,mutationAllowed=true;
 struct SortSpec{bool hidden;int column;bool descending;friend bool operator==(const SortSpec&,const SortSpec&)=default;};
 SortSpec appliedSpec{false,0,false};
 SortSpec preferences()const{return {hidden,col,order==Qt::DescendingOrder};}
 struct PreviewChunk{int first;std::shared_ptr<MyfmSnapshot> handle;};QVector<PreviewChunk> previewChunks;int previewRows=0;bool previewing=false;
 bool row(int r,MyfmRow&v)const{
  if(r<0)return false;
  if(previewing){
   if(r>=previewRows)return false;
   auto it=std::upper_bound(previewChunks.cbegin(),previewChunks.cend(),r,[](int i,const PreviewChunk&chunk){return i<chunk.first;});
   if(it==previewChunks.cbegin())return false;--it;return myfm_snapshot_row(it->handle.get(),uint32_t(r-it->first),false,&v);
  }
  return transition?myfm_transition_row(transition,uint32_t(r),&v):myfm_snapshot_row(dataSet.handle.get(),uint32_t(r),false,&v);
 }
 static QByteArray rawName(const MyfmRow&e){return QByteArray::fromRawData(reinterpret_cast<const char*>(e.name),e.name_len);}
 static QString name(const MyfmRow&e){return QFile::decodeName(rawName(e));}
 static QString iconName(const MyfmRow&e){return QString::fromUtf8(reinterpret_cast<const char*>(e.icon),e.icon_len);}
 void apply(Snapshot s,std::function<void()> finished={}){
  if(retired_)return;
  if(previewing){beginResetModel();previewChunks.clear();previewRows=0;previewing=false;dataSet=std::move(s);endResetModel();if(finished)finished();return;}
  if(applying){auto id=revision;QMetaObject::invokeMethod(this,[this,id,s=std::move(s),finished=std::move(finished)]()mutable{if(id==revision)apply(std::move(s),std::move(finished));},Qt::QueuedConnection);return;}
  {
   QScopedValueRollback<bool> guard(applying,true);
   std::unique_ptr<MyfmTransition,decltype(&myfm_transition_drop)> t(myfm_transition_new(dataSet.handle.get(),s.handle.get()),myfm_transition_drop);auto mode=myfm_transition_mode(t.get());
   if(mode==1){const bool imagesChanged=dataSet.customImages!=s.customImages;dataSet=std::move(s);MyfmOp op;while(myfm_transition_next(t.get(),&op)){emit dataChanged(index(op.first,0),index(op.last,2));myfm_transition_step(t.get());}if(imagesChanged&&rowCount())emit dataChanged(index(0,0),index(rowCount()-1,0),{Qt::DecorationRole});}
   else if(mode==2){transition=t.get();pending=&s;MyfmOp op;while(myfm_transition_next(t.get(),&op)){if(op.kind==1)beginRemoveRows({},op.first,op.last);else beginInsertRows({},op.first,op.last);const bool advanced=myfm_transition_step(t.get());Q_ASSERT(advanced);Q_UNUSED(advanced);if(op.kind==1)endRemoveRows();else endInsertRows();}transition=nullptr;pending=nullptr;dataSet=std::move(s);if(rowCount())emit dataChanged(index(0,0),index(rowCount()-1,2));}
   else{beginResetModel();dataSet=std::move(s);endResetModel();}
  }
  if(finished)finished();
 }
 // A pending source load owns its completion. A sort/hidden preference
 // change must re-sort the NEW parsed arena, never invalidate navigation by
 // starting a resort of the previous directory while parsing is in flight.
 void scheduleWork(QByteArray raw,Snapshot base,bool parse,bool loading,quint64 id,SortSpec spec,std::function<void(bool)> done){
  if(retired_||id!=revision)return;auto*w=new QFutureWatcher<std::optional<Snapshot>>(this);
  connect(w,&QFutureWatcherBase::finished,this,[=,this]{auto result=w->result();w->deleteLater();if(id!=revision||retired_)return;if(!result){if(loading)sourceLoading=false;if(done)done(false);return;}const auto latest=preferences();if(spec!=latest){scheduleWork({},std::move(*result),false,loading,id,latest,done);return;}
   apply(std::move(*result),[this,id,loading,spec,done]{if(id!=revision||retired_)return;if(loading)sourceLoading=false;appliedSpec=spec;if(done)done(true);if(id==revision&&!sourceLoading&&spec!=preferences()&&myfm_snapshot_count(dataSet.handle.get(),true))schedule({},false);});
  });
  w->setFuture(QtConcurrent::run([raw=std::move(raw),base=std::move(base),parse,spec]()mutable->std::optional<Snapshot>{
    MyfmSnapshot*handle=parse?myfm_snapshot_parse(reinterpret_cast<const uint8_t*>(raw.constData()),raw.size(),spec.hidden,spec.column,spec.descending):myfm_snapshot_resort(base.handle.get(),spec.hidden,spec.column,spec.descending);if(!handle)return {};base.handle=std::shared_ptr<MyfmSnapshot>(handle,myfm_snapshot_drop);
    if(parse){base.customImages.clear();const auto count=myfm_snapshot_count(handle,true);for(uint32_t i=0;i<count;++i){MyfmRow e{};if(!myfm_snapshot_row(handle,i,true,&e)||!e.icon_len)continue;auto icon=iconName(e);if(!icon.contains('/'))continue;QFileInfo info(icon);if(!info.isFile()||info.isSymLink()||info.size()>32*1024*1024)continue;QImageReader reader(icon);auto sz=reader.size();if(!sz.isValid()||sz.width()>8192||sz.height()>8192)continue;sz.scale(64,64,Qt::KeepAspectRatio);reader.setScaledSize(sz);auto im=reader.read();if(!im.isNull())base.customImages.insert(QByteArray(reinterpret_cast<const char*>(e.name),e.name_len),im);if(base.customImages.size()>=256)break;}}
    return base;
  }));
 }
 void schedule(QByteArray raw,bool parse,std::function<void(bool)> done={}){if(retired_)return;if(!parse&&(sourceLoading||applying))return;auto id=++revision;if(parse)sourceLoading=true;scheduleWork(std::move(raw),dataSet,parse,parse,id,preferences(),std::move(done));}

public:
 explicit Model(QObject*p=nullptr):QAbstractTableModel(p){mimePool.setMaxThreadCount(2);mimeRefill.setSingleShot(true);mimeRefill.setInterval(16);connect(&mimeRefill,&QTimer::timeout,this,[this]{if(retired_||!visual->open()||mimeInFlight>=64)return;mimeSaturated=false;if(rowCount()&&mimeRefillRequested)mimeRefillRequested();});}
 // Slot admission is not a change to every file's decoration. The sole
 // directory view can retry its currently visible placeholders directly.
 std::function<void()> mimeRefillRequested;
 void setExposed(bool exposed){if(!visual->setOpen(exposed))return;if(!exposed){++mimeEpoch;mimePending.clear();mimeRefill.stop();mimeSaturated=false;}}
 void retire(){visual->setOpen(false);retired_=true;sourceLoading=false;++revision;++mimeEpoch;mimeRefill.stop();mimePool.clear();for(auto*w:findChildren<QFutureWatcherBase*>())w->disconnect(this);}
 bool isPreviewing()const{return previewing;}
 void beginPreview(){++revision;++editEpoch_;sourceLoading=false;beginResetModel();previewChunks.clear();previewRows=0;previewing=true;dataSet={};endResetModel();setMutationAllowed(false);}
 bool appendPreview(const QByteArray&bytes){
  if(!previewing)return false;
  const auto spec=preferences();auto*raw=myfm_snapshot_parse(reinterpret_cast<const uint8_t*>(bytes.constData()),bytes.size(),spec.hidden,spec.column,spec.descending);
  if(!raw)return false;
  auto handle=std::shared_ptr<MyfmSnapshot>(raw,myfm_snapshot_drop);const int count=int(myfm_snapshot_count(raw,false));if(!count)return true;
  beginInsertRows({},previewRows,previewRows+count-1);previewChunks.append({previewRows,std::move(handle)});previewRows+=count;endInsertRows();return true;
 }
 void clear(){++revision;++editEpoch_;sourceLoading=false;apply({});}
 quint64 editEpoch()const{return editEpoch_;}
 void cancelPendingLoad(){if(sourceLoading){++revision;sourceLoading=false;}}
 void reconcilePreferences(){if(!sourceLoading&&myfm_snapshot_count(dataSet.handle.get(),true)&&appliedSpec!=preferences())schedule({},false);}
 void setMutationAllowed(bool allowed){if(mutationAllowed==allowed){if(allowed)reconcilePreferences();return;}mutationAllowed=allowed;if(!allowed)++editEpoch_;if(allowed&&rowCount())emit dataChanged(index(0,0),index(rowCount()-1,0),{Qt::DecorationRole});if(allowed)reconcilePreferences();}
 void invalidateMime(){++mimeEpoch;mimeSaturated=false;mimeRefill.stop();mimePending.clear();detectedMime.clear();}
 void load(QByteArray data,std::function<void(bool)> done){schedule(std::move(data),true,std::move(done));}
 std::function<void(QString,QString)> renameRequested; bool setData(const QModelIndex&i,const QVariant&v,int role)override{if(!mutationAllowed||role!=Qt::EditRole||!safe(i.row())||!basePath.startsWith('/'))return false;auto n=v.toString();if(n.isEmpty()||n=="."||n==".."||n.contains('/')||n==file(i.row()))return false;if(renameRequested)renameRequested(QDir(basePath).filePath(file(i.row())),QDir(basePath).filePath(n));return true;}
 QString basePath;void setBase(QString p){if(basePath!=p){++editEpoch_;invalidateMime();}basePath=p;}
 Qt::ItemFlags flags(const QModelIndex&i)const override{
  auto flags=QAbstractTableModel::flags(i);
  if(i.isValid()&&mutationAllowed){
   if(!trashBrowsePath(basePath))flags|=Qt::ItemIsEditable;
   if(safe(i.row())&&(basePath.startsWith('/')||archivePath(basePath)||trashBrowsePath(basePath)||(basePath.startsWith("mtp:/")&&basePath.count('/')>=3)))flags|=Qt::ItemIsDragEnabled;
  }
  return flags;
 }
 QStringList mimeTypes()const override{return {"text/uri-list"};}
 QMimeData*mimeData(const QModelIndexList&indices)const override{auto*m=new QMimeData;QList<QUrl> urls;if(mutationAllowed&&basePath.startsWith('/'))for(auto i:indices)if(i.column()==0&&safe(i.row()))urls<<QUrl::fromLocalFile(QDir(basePath).filePath(file(i.row())));m->setUrls(urls);return m;}
 int rowCount(const QModelIndex&p={})const override{return p.isValid()?0:previewing?previewRows:int(transition?myfm_transition_count(transition):myfm_snapshot_count(dataSet.handle.get(),false));}
 int columnCount(const QModelIndex&p={})const override{return p.isValid()?0:3;}
 QVariant headerData(int s,Qt::Orientation o,int r)const override{if(o==Qt::Horizontal&&r==Qt::DisplayRole)return QStringList{"Name","Size","Modified"}.value(s);return {};}
 QString file(int r)const{MyfmRow e{};return row(r,e)?name(e):QString();}
 int findVisibleName(const QString&name)const{if(previewing||name.isEmpty())return -1;const auto raw=QFile::encodeName(name);const auto*bytes=reinterpret_cast<const uint8_t*>(raw.constData());return transition?myfm_transition_find_name(transition,bytes,raw.size()):myfm_snapshot_find_name(dataSet.handle.get(),bytes,raw.size());}
 bool safe(int r)const{MyfmRow e{};if(!row(r,e))return false;auto raw=rawName(e);return !raw.contains('/')&&raw!="."&&raw!=".."&&QFile::encodeName(QFile::decodeName(raw))==raw;}
 quint64 fileSize(int r)const{MyfmRow e{};return row(r,e)?e.size:0;}
 qint64 fileTime(int r)const{MyfmRow e{};return row(r,e)?e.time:0;}
 quint32 object(int r)const{MyfmRow e{};return row(r,e)?e.id:0;}
 bool dir(int r)const{MyfmRow e{};return row(r,e)&&(e.flags&1);}
 quint32 accessFlags(int r)const{MyfmRow e{};return row(r,e)?e.flags&0xfc:0;}
 bool deletionRestricted(int r)const{return accessFlags(r)&4;}
 bool symlink(int r)const{MyfmRow e{};return row(r,e)&&(e.flags&2);}
 QString deletionHint(int r)const{const auto f=accessFlags(r);if(!(f&4))return {};if(f&128)return QStringLiteral("Deletion restricted: read-only filesystem");if(f&64)return QStringLiteral("Deletion restricted: immutable or append-only item/parent");if(f&32)return QStringLiteral("Deletion restricted: sticky directory ownership");return QStringLiteral("Deletion restricted: effective parent write/search permissions");}
 QVariant data(const QModelIndex&i,int r)const override{MyfmRow e{};if(!i.isValid()||!row(i.row(),e))return {};if(r==Qt::DecorationRole&&i.column()==0){static QIcon folder,file;static quint64 rev=0;if(rev!=themeRevision){rev=themeRevision;folder=themed("folder",QApplication::style()->standardIcon(QStyle::SP_DirIcon));file=themed("text-plain",QApplication::style()->standardIcon(QStyle::SP_FileIcon));}const auto&images=e.source&&pending?pending->customImages:dataSet.customImages;auto im=images.constFind(rawName(e));if(im!=images.cend())return QIcon(QPixmap::fromImage(*im));if(e.flags&1){auto n=e.flags>>8;if(n){auto icon=iconName(e);static QHash<QString,QIcon> custom;static quint64 customRev=0;if(customRev!=themeRevision){custom.clear();customRev=themeRevision;}auto key=icon;auto it=custom.constFind(key);if(it!=custom.cend())return *it;auto result=icon.contains('/')?folder:themed(icon,folder);if(custom.size()<256)custom.insert(key,result);return result;}return folder;}static QHash<QString,QIcon> icons;static quint64 iconRev=0;if(iconRev!=themeRevision){icons.clear();iconRev=themeRevision;}auto filename=name(e);
 if((e.flags>>8)&&filename.endsWith(".desktop",Qt::CaseInsensitive)){
  auto iconName=Model::iconName(e);
  auto desktopIcon=iconName.contains('/')?file:themed(iconName,file);
  if(!desktopIcon.isNull())return desktopIcon;
 }
 const MimeKey contentKey{filename,e.size,e.time};static QMimeDatabase mime;auto type=mime.mimeTypeForFile(filename,QMimeDatabase::MatchExtension);if(auto*detected=detectedMime.object(contentKey))type=mime.mimeTypeForName(*detected);else if(safe(i.row()))requestMime(i.row(),filename,contentKey,type.name());auto key=type.name();auto found=icons.constFind(key);if(found!=icons.cend())return *found;auto icon=mimeIcon(type);if(icons.size()<1024)icons.insert(key,icon);return icon;}if(r==Qt::ToolTipRole){auto hint=deletionHint(i.row());return hint.isEmpty()?name(e):name(e)+QStringLiteral("\n")+hint;}if(r==Qt::TextAlignmentRole&&i.column()==1)return int(Qt::AlignRight|Qt::AlignVCenter);if(r!=Qt::DisplayRole&&r!=Qt::EditRole)return {};switch(i.column()){case 0:return name(e);case 1:return e.flags&1?QString():QLocale().formattedDataSize(e.size);case 2:return QDateTime::fromSecsSinceEpoch(e.time).toString("yyyy-MM-dd HH:mm");}return {};}
 // Applying model preferences (including startup) is not a user edit.
 void sort(int c,Qt::SortOrder o)override{if(col==c&&order==o)return;col=c;order=o;if(myfm_snapshot_count(dataSet.handle.get(),true))schedule({},false);}
 void changeSortPreference(int c,Qt::SortOrder o){
  if(col==c&&order==o)return;sort(c,o);QSettings settings("ItsMeSamey","myfm");
  if(settings.value("sortColumn",0).toInt()!=c)settings.setValue("sortColumn",c);
  if(settings.value("sortOrder",0).toInt()!=int(o))settings.setValue("sortOrder",int(o));
 }
 void showHidden(bool h){if(hidden==h)return;hidden=h;if(myfm_snapshot_count(dataSet.handle.get(),true))schedule({},false);}
};
int modelMimeFixture(QApplication&app){
 const QString scratch=qEnvironmentVariable("MYFM_MIME_TEST_DIR");if(scratch.isEmpty()||!QFileInfo(scratch).isDir())return 232;
 auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<4000){app.processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}return predicate();};
 auto packet=[](const QList<QPair<QByteArray,quint64>>& entries){QByteArray raw,names;auto put=[&](auto value){auto little=qToLittleEndian(value);raw.append(reinterpret_cast<const char*>(&little),sizeof(little));};put(quint32(entries.size()));for(const auto&e:entries){put(e.second);put(qint64(0));put(quint32(names.size()));put(quint32(e.first.size()));put(quint32(0));put(quint32(0));names+=e.first;}return raw+names;};
 QList<QPair<QByteArray,quint64>> entries;for(int i=0;i<80;++i){auto name=QByteArray("same-")+QByteArray::number(i)+".txt";QFile file(QDir(scratch).filePath(QString::fromUtf8(name)));if(!file.open(QIODevice::WriteOnly)||file.write("plain text\n")!=11)return 233;entries.append({name,11});}
 const QString disguised=QDir(scratch).filePath("changed.txt");QImage png(2,2,QImage::Format_RGB32);png.fill(Qt::red);if(!png.save(disguised,"PNG"))return 234;entries.append({"changed.txt",quint64(QFileInfo(disguised).size())});
 Model model;model.setBase(scratch);bool loaded=false;model.load(packet(entries),[&](bool ok){loaded=ok;});if(!until([&]{return loaded;}))return 235;
 int refill=0,changed=0;QString published;bool global=false;
 QObject::connect(&model,&QAbstractItemModel::dataChanged,&app,[&](const QModelIndex&a,const QModelIndex&b,const QList<int>&roles){if(roles==QList<int>{Qt::DecorationRole}){++changed;global|=a!=b;published=model.file(a.row());}});
 auto requestAll=[&]{for(int i=0;i<model.rowCount();++i)model.data(model.index(i,0),Qt::DecorationRole);};model.mimeRefillRequested=[&]{++refill;requestAll();};
 requestAll();if(model.mimeInFlight!=64||!model.mimeSaturated)return 236;
 // Real Qt workers, real text sniff versus a real PNG with a misleading
 // extension. Saturation retries must finish without global model signals.
 if(!until([&]{return model.mimeInFlight==0&&model.detectedMime.size()==entries.size();}))return 237;
 if(!refill||changed!=1||global||published!="changed.txt")return 238;
 // All resolved rows are cached. Reading them again must not queue work.
 requestAll();if(model.mimeInFlight!=0)return 239;
 // A same-directory replacement can keep the MIME epoch while updating
 // metadata. An old receipt may cache its old key, but must not repaint
 // a different revision of the same filename (or the wrong sorted row).
 model.invalidateMime();int changedRow=-1;for(int i=0;i<model.rowCount();++i)if(model.file(i)=="changed.txt")changedRow=i;
 if(changedRow<0)return 241;model.data(model.index(changedRow,0),Qt::DecorationRole);
 auto replacementEntries=entries;replacementEntries.last().second++;
 const auto replacementPacket=packet(replacementEntries);Model::Snapshot replacement;
 auto*handle=myfm_snapshot_parse(reinterpret_cast<const uint8_t*>(replacementPacket.constData()),replacementPacket.size(),false,0,true);if(!handle)return 242;
 replacement.handle=std::shared_ptr<MyfmSnapshot>(handle,myfm_snapshot_drop);model.apply(std::move(replacement));
 if(!until([&]{return model.mimeInFlight==0;})||changed!=1)return 243;
 changedRow=-1;for(int i=0;i<model.rowCount();++i)if(model.file(i)=="changed.txt")changedRow=i;
 if(changedRow<0)return 244;model.data(model.index(changedRow,0),Qt::DecorationRole);
 if(!until([&]{return model.mimeInFlight==0;})||changed!=2||published!="changed.txt")return 245;
 // Changing directory invalidates outstanding work synchronously before
 // any callback can publish against its old model. No old result survives.
 model.invalidateMime();requestAll();model.setBase(QDir(scratch).filePath("missing"));
 if(!until([&]{return model.mimeInFlight==0;})||changed!=2||model.detectedMime.size()!=0)return 240;
 model.retire();fprintf(stderr,"MIME_CADENCE PASS unchanged=80 changed=1 saturation-refill=%d stale row/epoch rejected\n",refill);return 0;
}
static int modelPreferenceRaceFixture(QApplication&app){
 struct Input{QByteArray name;quint64 size;};auto packet=[](std::initializer_list<Input> entries){QByteArray raw,names;auto put=[&](auto value){auto little=qToLittleEndian(value);raw.append(reinterpret_cast<const char*>(&little),sizeof(little));};put(quint32(entries.size()));for(const auto&e:entries){put(e.size);put(qint64(0));put(quint32(names.size()));put(quint32(e.name.size()));put(quint32(0));put(quint32(0));names+=e.name;}return raw+names;};
 Model model;int completed=0;model.load(packet({{"old.txt",1}}),[&](bool ok){if(!ok||model.file(0)!="old.txt"){app.exit(40);return;}model.load(packet({{"new.txt",2},{".hidden",10}}),[&](bool loaded){++completed;if(!loaded||model.rowCount()!=2||model.file(0)!=".hidden"||model.file(1)!="new.txt"){fprintf(stderr,"MODEL_PREF wrong source or preferences\n");app.exit(41);return;}fprintf(stderr,"MODEL_PREF PASS new source and latest preferences, one completion\n");if(completed!=1){app.exit(43);return;}model.setMutationAllowed(false);model.load(packet({{"wrong-source.txt",99}}),[&](bool){fprintf(stderr,"MODEL_CANCEL stale completion admitted\n");app.exit(44);});model.showHidden(false);model.sort(0,Qt::AscendingOrder);model.cancelPendingLoad();model.setMutationAllowed(true);QTimer::singleShot(250,&app,[&]{if(model.rowCount()!=1||model.file(0)!="new.txt"){fprintf(stderr,"MODEL_CANCEL wrong source after canceled parse and failed navigation\n");app.exit(45);return;}fprintf(stderr,"MODEL_CANCEL PASS canceled pending source, reconciled committed preferences\n");app.exit(0);});});model.showHidden(true);model.sort(1,Qt::DescendingOrder);});
 QTimer::singleShot(2500,&app,[&]{fprintf(stderr,"MODEL_PREF completion lost, rows=%d first=%s\n",model.rowCount(),qPrintable(model.file(0)));app.exit(42);});auto result=app.exec();model.retire();return result;
}
class GridDelegate:public QStyledItemDelegate{
public:
 void setModelData(QWidget*editor,QAbstractItemModel*m,const QModelIndex&i)const override{
  auto*model=dynamic_cast<Model*>(m);if(!model||!editor||!editor->property("myfmEditEpoch").isValid()||editor->property("myfmEditEpoch").toULongLong()!=model->editEpoch())return;
  if(auto*wrapped=dynamic_cast<WrappedRenameEditor*>(editor)){const auto name=wrapped->name();if(WrappedRenameEditor::canWrap(name))m->setData(i,name,Qt::EditRole);return;}
  QStyledItemDelegate::setModelData(editor,m,i);
 }
 void cancelRename(QWidget*editor){if(editor)emit closeEditor(editor,QAbstractItemDelegate::RevertModelCache);}
 bool eventFilter(QObject*watched,QEvent*event)override{
  if(watched==parent()){
   if(event->type()==QEvent::Hide)stopThumbnailObservation();
   else if(event->type()==QEvent::Show)QTimer::singleShot(0,this,[this]{syncThumbnailObservation();});
   return false;
  }
  if(auto*wrapped=dynamic_cast<WrappedRenameEditor*>(watched);wrapped&&event->type()==QEvent::KeyPress){
   auto*key=static_cast<QKeyEvent*>(event);
   if(key->key()==Qt::Key_Escape){if(wrapped->composing())wrapped->cancelComposition();else cancelRename(wrapped);return true;}
   if(key->key()==Qt::Key_Return||key->key()==Qt::Key_Enter){
    if(!wrapped->composing()){emit commitData(wrapped);emit closeEditor(wrapped,QAbstractItemDelegate::NoHint);}
    return true;
   }
  }
  return QStyledItemDelegate::eventFilter(watched,event);
 }
private:
 mutable QCache<QString,QPixmap> thumbnails{16384};
 mutable ThumbnailPending pending;mutable int inFlight=0;
 ThumbnailContentWatch thumbnailContent{
  [this](const QString&path,const QSet<QString>&names){invalidateThumbnailFiles(path,names);},
  [this](const QString&path){if(retired_||directory!=path)return;invalidate();repaintThumbnailViewport();}
 };
 mutable bool refillNeeded=false;QTimer refillTimer;std::shared_ptr<VisualAdmission> visual=std::make_shared<VisualAdmission>();
 mutable QThreadPool pool;
 QString directory;
 quint64 epoch=0;QPersistentModelIndex dropTarget;bool retired_=false;
 mutable int layoutWidth=-1,layoutColumns=1,layoutIcon=-1,layoutIconWidth=-1,layoutCount=-1,layoutViewportWidth=-1;
 mutable bool layoutScrollbarVisible=false;
 mutable QFont layoutFont;mutable QFontMetrics layoutMetrics{QFont()};mutable int layoutLineSpacing=0;
 mutable QVector<quint8> rowLines;
 struct LayoutKey{int width,columns,count,icon,iconWidth;QFont font;friend bool operator==(const LayoutKey&,const LayoutKey&)=default;};
 std::optional<LayoutKey> submittedLayout;
 bool interactiveResize=false,geometryPending=false;
 // Only the current model owns these measurements. Two bytes per name,
 // plus bounded exact wrapping results for two recently admitted widths.
 static constexpr int maxLabelAdvances=262144, maxWrappedLabels=131072;
 mutable QVector<quint16> labelAdvances;
 struct WrapCache{int width=-1;QVector<quint8> lines;};
 mutable std::array<WrapCache,2> wraps;
 mutable int activeWrap=0;
 struct PaintedLabel{
  int width,maxLines;QTextLayout layout;QVarLengthArray<QTextLine,3> lines;QString abbreviated;
  PaintedLabel(const QString&name,const QFont&font,int width,int maxLines,const QFontMetrics&metrics):width(width),maxLines(maxLines),layout(name,font){
   QTextOption opt;opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);opt.setAlignment(Qt::AlignHCenter);layout.setTextOption(opt);layout.setCacheEnabled(true);
   layout.beginLayout();qreal y=0;while(lines.size()<maxLines){auto line=layout.createLine();if(!line.isValid())break;line.setLineWidth(width);line.setPosition(QPointF(0,y));y+=line.height();lines.append(line);}layout.endLayout();
   if(!lines.isEmpty()&&lines.last().textStart()+lines.last().textLength()<name.size())abbreviated=metrics.elidedText(name.mid(lines.last().textStart()),Qt::ElideMiddle,width);
  }
 };
 mutable QCache<int,PaintedLabel> paintedLabels{192};
 mutable quint64 submissions=0,wrapShapes=0,paintShapes=0;bool collectResizeStats=false;
 int labelLines(QListView*v,int row,int width)const{
  QString name;
  const quint16 known=row<labelAdvances.size()?labelAdvances[row]:0;
  if(known&&known<65535&&int(known)-1<=width)return 1;
  if(!known||(known==65535&&width>=65534)){
   name=v->model()->index(row,0).data().toString();
   const int advance=layoutMetrics.horizontalAdvance(name);
   if(row<labelAdvances.size())labelAdvances[row]=quint16(qBound<qint64>(qint64(1),qint64(advance)+1,qint64(65535)));
   if(advance<=width)return 1;
  }
  auto&cache=wraps[activeWrap].lines;
  if(row<cache.size()&&cache[row])return cache[row];
  if(name.isNull())name=v->model()->index(row,0).data().toString();
  if(collectResizeStats)++wrapShapes;
  QTextLayout layout(name,layoutFont);QTextOption opt;opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);layout.setTextOption(opt);layout.beginLayout();
  int count=0;while(count<3){auto line=layout.createLine();if(!line.isValid())break;line.setLineWidth(width);++count;}layout.endLayout();
  const int result=qMax(1,count);if(row<cache.size())cache[row]=quint8(result);return result;
 }
 LayoutKey targetLayout(QListView*v,bool coarse)const{
  const int count=v->model()?v->model()->rowCount():0,icon=v->iconSize().height(),iconWidth=v->iconSize().width();
  const int available=availableWidth(v),base=cellSize(iconWidth).width(),cols=qMax(1,available/base);
  // QListView::doItemsLayout restarts its entire batched IconMode geometry,
  // even for a width-only change that preserves the normal column count.
  // Keep the normal base cell width through a large-directory opaque drag:
  // every retained column still fits, the wrapping width stays cacheable,
  // and only an actual column boundary needs a full layout. Release restores
  // exact remainder distribution; small directories remain exact live.
  const bool stableDragWidth=coarse&&count>=4096;
  const int width=count>cols&&!stableDragWidth?qMax(base,available/cols):base;
  return {width,cols,count,icon,iconWidth,v->font()};
 }
 void applyLayout(QListView*v,const LayoutKey&key)const{
  const bool metricsChanged=layoutLineSpacing==0||layoutFont!=key.font;
  const bool namesChanged=metricsChanged||layoutCount!=key.count;
  if(metricsChanged){layoutFont=key.font;layoutMetrics=QFontMetrics(layoutFont);layoutLineSpacing=layoutMetrics.lineSpacing();}
  if(namesChanged||labelAdvances.size()!=qMin(key.count,maxLabelAdvances)){
   labelAdvances.fill(0,qMin(key.count,maxLabelAdvances));for(auto&cache:wraps){cache.width=-1;cache.lines.clear();}paintedLabels.clear();
  }
  if(namesChanged||layoutWidth!=key.width||layoutColumns!=key.columns||layoutIcon!=key.icon)rowLines.fill(0,key.count/key.columns+(key.count%key.columns!=0));
  const int wrapWidth=qMax(1,key.width-14);
  if(wraps[activeWrap].width!=wrapWidth){
   activeWrap=1-activeWrap;
   auto&cache=wraps[activeWrap];if(cache.width!=wrapWidth){cache.width=wrapWidth;cache.lines.fill(0,qMin(key.count,maxWrappedLabels));}
  }
  layoutWidth=key.width;layoutColumns=key.columns;layoutIcon=key.icon;layoutIconWidth=key.iconWidth;layoutCount=key.count;layoutViewportWidth=v->viewport()->width();layoutScrollbarVisible=v->verticalScrollBar()->isVisible();
 }
 void ensureLayout(QListView*v)const{
  const int count=v->model()?v->model()->rowCount():0,icon=v->iconSize().height(),iconWidth=v->iconSize().width(),viewportWidth=v->viewport()->width();
  const bool sameModel=layoutLineSpacing!=0&&layoutFont==v->font()&&layoutWidth>0&&layoutIcon==icon&&layoutIconWidth==iconWidth&&layoutCount==count;
  // During live or queued resize, painting/thumbnail/sizeHint queries
  // must see the admitted grid geometry, not replace row heights before
  // the matching native layout submission.
  if(sameModel&&(interactiveResize||geometryPending||(layoutViewportWidth==viewportWidth&&layoutScrollbarVisible==v->verticalScrollBar()->isVisible())))return;
  applyLayout(v,targetLayout(v,interactiveResize));
 }
public:
 void beginResizeStats(){submissions=wrapShapes=paintShapes=0;collectResizeStats=true;}
 void printResizeStats()const{fprintf(stderr,"SIDEBAR_LAYOUT submissions=%llu wrap_shapes=%llu paint_shapes=%llu\n",qulonglong(submissions),qulonglong(wrapShapes),qulonglong(paintShapes));}
 bool resizing()const{return interactiveResize;}
 void setInteractiveResize(bool value){interactiveResize=value;}
 int resizeInterval(QListView*v)const{return interactiveResize&&v->model()&&v->model()->rowCount()>=4096?33:16;}
 void setGeometryPending(){geometryPending=true;}
 bool admitLayout(QListView*v,bool force){
  const auto key=targetLayout(v,interactiveResize);geometryPending=false;
  if(!force&&submittedLayout&&*submittedLayout==key&&layoutWidth==key.width&&layoutColumns==key.columns&&layoutCount==key.count&&layoutIcon==key.icon&&layoutIconWidth==key.iconWidth&&layoutFont==key.font){
   // Geometry really stayed the same; record the latest cheap viewport
   // metadata so an ensuing paint does not unnecessarily reapply this key.
   layoutViewportWidth=v->viewport()->width();layoutScrollbarVisible=v->verticalScrollBar()->isVisible();return false;
  }
  applyLayout(v,key);submittedLayout=key;if(collectResizeStats)++submissions;return true;
 }
 void invalidateLayout(){layoutWidth=layoutViewportWidth=-1;layoutCount=-1;rowLines.clear();QVector<quint16>().swap(labelAdvances);for(auto&cache:wraps){cache.width=-1;QVector<quint8>().swap(cache.lines);}paintedLabels.clear();layoutLineSpacing=0;submittedLayout.reset();}
 void invalidateLabels(int first,int last){
  if(first<0||last<first||layoutWidth<=0){invalidateLayout();return;}
  const auto end=qMin<int>(last+1,labelAdvances.size());
  for(int row=first;row<end;++row)labelAdvances[row]=0;
  for(auto&cache:wraps){const int n=qMin<int>(last+1,cache.lines.size());for(int row=first;row<n;++row)cache.lines[row]=0;}
  // Renames/model reorder must not retain an old shaped name.
  paintedLabels.clear();
  const auto rowEnd=qMin<int>(last/layoutColumns+1,rowLines.size());
  for(int row=first/layoutColumns;row<rowEnd;++row)rowLines[row]=0;
 }
 void setDropTarget(QModelIndex i){if(dropTarget==i)return;auto old=dropTarget;dropTarget=i;if(auto*v=qobject_cast<QListView*>(parent());v&&visual->open()){if(old.isValid())v->viewport()->update(v->visualRect(old));if(i.isValid())v->viewport()->update(v->visualRect(i));}}
 void setDirectory(QString p){
  if(directory!=p){thumbnailContent.stop();directory=std::move(p);invalidate();}
  syncThumbnailObservation();
 }
 void invalidate(){++epoch;pending.clear();refillNeeded=false;thumbnails.clear();}
 void setExposed(bool exposed){
  if(!visual->setOpen(exposed))return;
  if(!exposed){stopThumbnailObservation();refillTimer.stop();dropTarget=QPersistentModelIndex();}
  else syncThumbnailObservation();
 }
 void retire(){visual->setOpen(false);retired_=true;stopThumbnailObservation();refillTimer.stop();pool.clear();for(auto*w:findChildren<QFutureWatcherBase*>())w->disconnect(this);}
private:
 void repaintThumbnailViewport(){
  if(!retired_&&visual->open())if(auto*v=qobject_cast<QListView*>(parent());v&&v->isVisible())v->viewport()->update();
 }
 void invalidateThumbnailFiles(const QString&path,const QSet<QString>&names){
  if(retired_||path!=directory)return;
  bool changed=false;
  for(const auto&name:names){
   const auto key=path+"/"+name;
   const bool cached=thumbnails.remove(key);const bool queued=pending.erase(key);
   changed|=cached||queued; // null (failed) pixmaps are entries too
  }
  if(changed)repaintThumbnailViewport(); // once per bounded native batch
 }
 void stopThumbnailObservation(){
  thumbnailContent.stop();invalidate();
 }
 void syncThumbnailObservation(){
  auto*v=qobject_cast<QListView*>(parent());
  if(retired_||!visual->open()||!v||!v->isVisible()||!directory.startsWith('/')){
   if(!thumbnailContent.path().isEmpty())stopThumbnailObservation();return;
  }
  if(thumbnailContent.matches(directory))return;
  // There is no trustworthy cross-directory/hidden thumbnail cache
  // without an active content watch. Invalidate only on this observation
  // boundary and decode visible cells normally; no background polling.
  thumbnailContent.stop();invalidate();thumbnailContent.start(directory);repaintThumbnailViewport();
 }
 void scheduleRefill(){
  if(retired_||!visual->open()||!refillNeeded||refillTimer.isActive()||inFlight>=32)return;
  refillTimer.start();
 }
 void request(QString key,QString path,const QModelIndex&index)const{
 if(retired_||!visual->open())return;
 if(auto*v=qobject_cast<QListView*>(parent());!v||!v->isVisible())return;
 // A same-directory model reset (e.g. a sort) can invalidate the first
 // painted persistent index without changing the thumbnail directory epoch.
 // Keep the newest placeholder's identity so completion still repaints it.
 if(pending.update(key,index))return;
 if(inFlight>=32){refillNeeded=true;return;}
 const auto receipt=pending.begin(key,index);++inFlight;auto id=epoch;const auto ticket=visual->ticket();
 auto*self=const_cast<GridDelegate*>(this);auto*w=new QFutureWatcher<QImage>(self);
 connect(w,&QFutureWatcherBase::finished,self,[self,w,key,id,ticket,receipt]{
  auto im=w->result();w->deleteLater();--self->inFlight;
  if(id==self->epoch&&!self->retired_&&self->visual->admits(ticket)){
   const auto accepted=self->pending.complete(key,receipt);
   if(!accepted){self->scheduleRefill();return;}
   const auto index=*accepted;
   auto pix=new QPixmap(im.isNull()?QPixmap():QPixmap::fromImage(im));
   self->thumbnails.insert(key,pix,qMax(1,int(im.sizeInBytes()/1024)));
   auto*v=qobject_cast<QListView*>(self->parent());
   // Same epoch alone is insufficient for reorders/model resets; the
   // persistent identity must still resolve to the original path.
   if(v&&index.isValid()&&index.model()==v->model()&&self->directory+"/"+index.data().toString()==key){
    if(self->interactiveResize||self->geometryPending)v->viewport()->update();
    else{const auto rect=v->visualRect(index).intersected(v->viewport()->rect());if(!rect.isEmpty())v->viewport()->update(rect);}
   }
  }
  // An old decode may free the slot a newly visible directory needed;
  // don't repaint stale cells, but do permit the bounded refill.
  self->scheduleRefill();
 });
 w->setFuture(QtConcurrent::run(&pool,[path,gate=visual,ticket,receipt]{const auto admitted=[&]{return gate->admits(ticket)&&ThumbnailPending::admits(receipt);};if(!admitted())return QImage();QFileInfo f(path);if(!f.isFile()||f.isSymLink())return QImage();auto ext=f.suffix().toLower();if(ext=="pdf"||QStringList{"mp4","mkv","webm","mov","avi"}.contains(ext)){QProcess proc;if(ext=="pdf")proc.start("pdftoppm",{"-f","1","-l","1","-scale-to","128","-singlefile","-png",path});else proc.start("ffmpeg",{"-v","error","-nostdin","-threads","1","-i",path,"-frames:v","1","-vf","scale=128:128:force_original_aspect_ratio=decrease","-f","image2pipe","-vcodec","png","-"});QElapsedTimer limit;limit.start();while(proc.state()!=QProcess::NotRunning&&admitted()&&limit.elapsed()<3500)proc.waitForFinished(100);if(proc.state()!=QProcess::NotRunning){proc.kill();proc.waitForFinished(100);return QImage();}if(!admitted())return QImage();return QImage::fromData(proc.readAllStandardOutput());}QImageReader reader(path);reader.setAutoTransform(true);auto sz=reader.size();if(!sz.isValid()||sz.width()>30000||sz.height()>30000)return QImage();sz.scale(128,128,Qt::KeepAspectRatio);reader.setScaledSize(sz);return admitted()?reader.read():QImage();}));
 }

public:
 explicit GridDelegate(QObject*p):QStyledItemDelegate(p){if(p)p->installEventFilter(this);pool.setMaxThreadCount(2);refillTimer.setSingleShot(true);refillTimer.setInterval(16);connect(&refillTimer,&QTimer::timeout,this,[this]{if(retired_||!visual->open()||!refillNeeded||inFlight>=32)return;refillNeeded=false;if(auto*v=qobject_cast<QListView*>(parent()))v->viewport()->update();});}
 static QSize cellSize(int size){return {qMax(116,size+44),size+36};}
 static int availableWidth(QListView*v){
  // Qt IconMode reserves the potential vertical scrollbar extent when the
  // scrollbar is hidden. Use that same normal-layout width, not the raw
  // viewport, otherwise exactly-filled columns wrap on native Wayland.
  const int reserved=v->verticalScrollBar()->isVisible()?0:v->verticalScrollBar()->sizeHint().width();
  return qMax(1,v->viewport()->width()-reserved-2);
 }
 static QSize fittedCell(QListView*v){
  auto sz=cellSize(v->iconSize().width());const int available=availableWidth(v);
  // Keep the normal grid's columns. Only multi-row directories absorb the
  // remainder; the last row uses exactly the same cell width as the first.
  const int columns=qMax(1,available/sz.width());if(v->model()->rowCount()>columns)sz.setWidth(qMax(sz.width(),available/columns));
  sz.setHeight(v->iconSize().height()+QFontMetrics(v->font()).lineSpacing()+22);return sz;
 }
 static QRect labelRect(const QRect&cell,int iconSize){return cell.adjusted(2,2,-2,-2).adjusted(5,iconSize+13,-5,-3);}
 bool filenameHit(QListView*v,const QModelIndex&i,QPoint point)const{
  if(!v||!i.isValid())return false;auto r=labelRect(v->visualRect(i),v->iconSize().width());
  if(!r.contains(point))return false;
  // A short name in a taller visual row must not make the blank area a
  // rename target. Measure this one deliberate click at its actual cell
  // width, not a possibly pending resize's shared row-height cache.
  QTextLayout layout(i.data().toString(),v->font());QTextOption opt;opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);layout.setTextOption(opt);
  layout.beginLayout();int lines=0;while(lines<3){auto line=layout.createLine();if(!line.isValid())break;line.setLineWidth(qMax(1,r.width()));++lines;}layout.endLayout();
  r.setHeight(qMin(r.height(),qMax(1,lines)*QFontMetrics(v->font()).lineSpacing()+2));return r.contains(point);
 }
 QWidget*createEditor(QWidget*parent,const QStyleOptionViewItem&o,const QModelIndex&i)const override{
  const auto name=i.data(Qt::EditRole).toString();QWidget*editor;
  if(WrappedRenameEditor::canWrap(name))editor=new WrappedRenameEditor(parent);
  else{auto*e=new QLineEdit(parent);e->setAlignment(Qt::AlignCenter);editor=e;}
  editor->setFont(o.font);editor->setObjectName("myfmInlineRenameEditor");
  if(auto*m=dynamic_cast<const Model*>(i.model()))editor->setProperty("myfmEditEpoch",QVariant::fromValue(m->editEpoch()));
  return editor;
 }
 void setEditorData(QWidget*w,const QModelIndex&i)const override{
  auto name=i.data(Qt::EditRole).toString();
  if(auto*wrapped=dynamic_cast<WrappedRenameEditor*>(w)){wrapped->setName(name);return;}
  auto*e=qobject_cast<QLineEdit*>(w);e->setText(name);int dot=name.lastIndexOf('.');e->setSelection(0,dot>0?dot:name.size());
 }
 void updateEditorGeometry(QWidget*w,const QStyleOptionViewItem&o,const QModelIndex&)const override{
  auto*v=qobject_cast<QListView*>(parent());int size=v?v->iconSize().width():56;auto rect=labelRect(o.rect,size);
  // One-pixel frame around, rather than consuming, the text cell. The
  // text viewport width stays the same while editing and wrapping.
  w->setGeometry(rect.adjusted(-1,-1,1,1));
 }
 QSize sizeHint(const QStyleOptionViewItem&,const QModelIndex&i)const override{
  auto*v=qobject_cast<QListView*>(parent());if(!v||!i.isValid())return cellSize(56);
  ensureLayout(v);const int visualRow=i.row()/layoutColumns;
  if(visualRow<0||visualRow>=rowLines.size())return fittedCell(v);
  auto&lines=rowLines[visualRow];if(!lines){
   const int first=visualRow*layoutColumns,last=qMin(layoutCount,first+layoutColumns);lines=1;
   for(int row=first;row<last&&lines<3;++row)lines=qMax(lines,quint8(labelLines(v,row,qMax(1,layoutWidth-14))));
  }
  return {layoutWidth,layoutIcon+layoutLineSpacing*lines+22};
 }
 bool helpEvent(QHelpEvent*e,QAbstractItemView*v,const QStyleOptionViewItem&,const QModelIndex&i)override{if(!i.isValid())return false;QToolTip::showText(e->globalPos(),i.data(Qt::ToolTipRole).toString(),v);return true;}
 void paint(QPainter*p,const QStyleOptionViewItem&o,const QModelIndex&i)const override{
 p->save();auto r=o.rect.adjusted(2,2,-2,-2);bool selected=o.state&QStyle::State_Selected;
 if(i==dropTarget){p->fillRect(o.rect,o.palette.highlight());selected=true;}else if(selected||o.state&QStyle::State_MouseOver){auto shade=o.palette.color(QPalette::Highlight);shade.setAlpha(selected?92:33);p->fillRect(o.rect,shade);}
 if(i.data().toString().startsWith('.'))p->setOpacity(0.55);auto icon=qvariant_cast<QIcon>(i.data(Qt::DecorationRole));auto*v=qobject_cast<QListView*>(parent());int size=v?v->iconSize().width():64;auto name=i.data().toString();bool specialIcon=v&&(static_cast<Model*>(v->model())->dir(i.row())||name.endsWith(".desktop",Qt::CaseInsensitive));int drawSize=size+(specialIcon?8:0);QRect ir(r.center().x()-drawSize/2,r.top()+2,drawSize,drawSize);auto ext=name.section('.',-1).toLower();bool eligible=directory.startsWith('/')&&QStringList{"png","jpg","jpeg","webp","gif","bmp","avif","tiff","svg","pdf","mp4","mkv","webm","mov","avi"}.contains(ext);QString key=directory+"/"+name;auto*thumb=eligible?thumbnails.object(key):nullptr;if(thumb&&!thumb->isNull()){auto scaled=thumb->size();scaled.scale(ir.size(),Qt::KeepAspectRatio);QRect dest(QPoint(),scaled);dest.moveCenter(ir.center());p->drawPixmap(dest,*thumb);}else{icon.paint(p,ir,Qt::AlignCenter,QIcon::Normal);if(eligible&&!thumb&&o.widget)request(key,key,i);}
 if(v&&static_cast<Model*>(v->model())->deletionRestricted(i.row())){
  p->setOpacity(1);const int badge=qBound(13,size/4,23);
  themed("emblem-readonly",themed("object-locked",themed("dialog-error",QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning)))).paint(p,QRect(ir.right()-badge+1,ir.bottom()-badge+1,badge,badge));
 }
 p->setPen(o.palette.color(i==dropTarget?QPalette::HighlightedText:QPalette::Text));
 auto textRect=labelRect(o.rect,size);
 const int maxLines=qBound(1,textRect.height()/qMax(1,o.fontMetrics.lineSpacing()),3);
 if(textRect.width()>0){
  const int width=textRect.width();
  auto*label=paintedLabels.object(i.row());std::unique_ptr<PaintedLabel> temporary;
  if(!label||label->width!=width||label->maxLines!=maxLines||label->layout.font()!=o.font||label->layout.text()!=name){
   if(collectResizeStats)++paintShapes;
   temporary=std::make_unique<PaintedLabel>(name,o.font,width,maxLines,o.fontMetrics);label=temporary.get();
   const int cost=qMax(1,int(name.size()/64)+1);
   if(cost<=paintedLabels.maxCost()){paintedLabels.insert(i.row(),temporary.release(),cost);label=paintedLabels.object(i.row());}
  }
  p->save();p->setClipRect(textRect);
  if(label)for(int n=0;n<label->lines.size();++n){
   auto line=label->lines[n];
   if(n==label->lines.size()-1&&!label->abbreviated.isNull()){
    QRectF textLine(textRect.left(),textRect.top()+line.y(),textRect.width(),line.height());p->drawText(textLine,Qt::AlignCenter|Qt::TextSingleLine,label->abbreviated);
   }else line.draw(p,textRect.topLeft());
  }
  p->restore();
 }
 p->restore();}

};
// In-memory exact-model layout fixture. No directory enumeration, file
// creation, thumbnails, device polling or worker processes are involved.
static int largeGridLayoutFixture(QApplication&app,int count){
 if((count!=10000&&count!=100000)||qEnvironmentVariable("MYFM_PRIVATE_GRID_LAYOUT")!="1"||app.platformName()!="offscreen")return 1;
 QByteArray packet,names;
 packet.reserve(4+count*32);names.reserve(count*72);
 auto put=[&](auto value){auto little=qToLittleEndian(value);packet.append(reinterpret_cast<const char*>(&little),sizeof(little));};
 put(quint32(count));
 for(int i=0;i<count;++i){
  QByteArray name=QByteArray::number(i).rightJustified(6,'0')+"-";
  if(i%17==0)name+=QByteArray(200,'W');
  else if(i%4==1)name+="moderately long filename with varied word boundaries";
  else name+="short";
  name+=".txt";
  put(quint64(i));put(qint64(0));put(quint32(names.size()));put(quint32(name.size()));put(quint32(0));put(quint32(0));names+=name;
 }
 packet+=names;names.clear();names.squeeze();
 Model model;model.setBase(QStringLiteral("archive:/synthetic!/"));
 bool complete=false,loaded=false;
 model.load(std::move(packet),[&](bool ok){loaded=ok;complete=true;});
 QElapsedTimer elapsed;elapsed.start();
 while(!complete&&elapsed.elapsed()<15000){app.processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}
 if(!loaded||model.rowCount()!=count)return 2;

 QListView view;view.setViewMode(QListView::IconMode);view.setMovement(QListView::Static);
 view.setFlow(QListView::LeftToRight);view.setWrapping(true);view.setResizeMode(QListView::Fixed);
 view.setLayoutMode(QListView::Batched);view.setBatchSize(256);view.setUniformItemSizes(false);
 view.setSpacing(0);view.setGridSize(QSize());view.setIconSize({64,64});
 view.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
 auto*delegate=new GridDelegate(&view);view.setItemDelegate(delegate);view.setModel(&model);
 view.resize(950,600);view.show();app.processEvents(QEventLoop::AllEvents,10);
 const int base=GridDelegate::cellSize(view.iconSize().width()).width();
 auto widthFor=[&](int available){
  view.resize(view.width()+available-GridDelegate::availableWidth(&view),view.height());
  app.processEvents(QEventLoop::AllEvents,10);
  return GridDelegate::availableWidth(&view)==available;
 };
 auto hint=[&](int row){return delegate->sizeHint(QStyleOptionViewItem(),model.index(row,0));};
 auto exactWidth=[&]{return GridDelegate::fittedCell(&view).width();};
 auto apply=[&](bool force=false){const bool changed=delegate->admitLayout(&view,force);if(changed)view.doItemsLayout();return changed;};
 auto consistentRows=[&](int columns,int width){
  for(int row=0;row<columns*4;++row){
   const auto size=hint(row),first=hint(row/columns*columns);
   if(size.width()!=width||size.height()!=first.height())return false;
  }
  // Also test the final incomplete row's shared height without scanning
  // or creating any file data for the other hundred thousand entries.
  const int last=(count-1)/columns*columns;
  for(int row=last;row<count;++row){const auto size=hint(row);if(size.width()!=width||size.height()!=hint(last).height())return false;}
  return true;
 };
 // Use native geometry and hit testing, not just the sizeHint oracle.
 // During each stable-column leg scroll to a noninitial row and prove
 // that the complete row fits the viewport and that selection resolves
 // to the same identities. The final leg checks the incomplete last row.
 auto visibleRow=[&](int columns,int width,int index){
  const int start=index/columns*columns,end=qMin(count,start+columns);
  const auto firstIndex=model.index(start,0),lastIndex=model.index(end-1,0);
  // Batched QListView retains valid rectangles from the preceding layout
  // until its queued batch runs. A column-count change can even retain
  // the same cell width while the endpoints still span two old rows.
  // Wait for their new native row topology before scrolling, then check
  // every cell and hit identity below as before.
  auto laidOut=[&]{
   const auto first=view.visualRect(firstIndex),last=view.visualRect(lastIndex);
   return first.isValid()&&last.isValid()&&first.width()==width&&last.width()==width&&
    first.y()==last.y()&&first.height()==last.height()&&last.x()-first.x()==(end-start-1)*width;
  };
  elapsed.restart();
  while(!laidOut()&&elapsed.elapsed()<20000){app.processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);}
  if(!laidOut()){
   const auto first=view.visualRect(firstIndex),last=view.visualRect(lastIndex);
   fprintf(stderr,"LARGE_GRID_LAYOUT native readiness timeout row=%d expected=%d first=(%d,%d,%d,%d) last=(%d,%d,%d,%d)\n",
    start,width,first.x(),first.y(),first.width(),first.height(),last.x(),last.y(),last.width(),last.height());
   return false;
  }
  view.scrollTo(firstIndex,QAbstractItemView::PositionAtCenter);
  elapsed.restart();
  while(!view.viewport()->rect().contains(view.visualRect(firstIndex).center())&&elapsed.elapsed()<2000){
   app.processEvents(QEventLoop::AllEvents,10);QThread::msleep(1);
  }
  const auto first=view.visualRect(firstIndex);const auto bounds=view.viewport()->rect();
  if(!first.isValid()||!bounds.contains(first.center()))return false;
  for(int row=start;row<end;++row){
   const auto i=model.index(row,0);const auto rect=view.visualRect(i);
   if(!rect.isValid()||rect.width()!=width||rect.height()!=first.height()||rect.y()!=first.y()||
      rect.left()<bounds.left()||rect.right()>bounds.right()||!bounds.contains(rect.center())||
      view.indexAt(rect.center())!=i)return false;
  }
  return true;
 };
 constexpr int firstColumns=6,secondColumns=7;
 if(!widthFor(firstColumns*base+36)||!apply(true)||hint(0).width()!=exactWidth())return 3;
 delegate->beginResizeStats();delegate->setInteractiveResize(true);delegate->setGeometryPending();
 if(!widthFor(firstColumns*base+39)||!apply()||hint(0).width()!=base||!consistentRows(firstColumns,base)||!visibleRow(firstColumns,base,firstColumns*10))return 4;
 int admissions=1;
 // All of these widths preserve the normal column count. The old
 // quantized-width implementation submits entire geometry repeatedly.
 for(int remainder=3;remainder<=base-3;remainder+=3){
  delegate->setGeometryPending();
  if(!widthFor(firstColumns*base+remainder)||hint(0).width()!=base||apply())return 5;
 }
 if(!visibleRow(firstColumns,base,firstColumns*10))return 13;
 delegate->setGeometryPending();
 if(!widthFor(secondColumns*base+28)||!apply()||!consistentRows(secondColumns,base)||!visibleRow(secondColumns,base,secondColumns*10))return 6;
 ++admissions;
 for(int remainder=base-4;remainder>=4;remainder-=4){
  delegate->setGeometryPending();
  if(!widthFor(secondColumns*base+remainder)||hint(0).width()!=base||apply())return 7;
 }
 if(!visibleRow(secondColumns,base,secondColumns*10))return 14;
 // Release must keep the old row geometry until the one exact native
 // layout, then fill the remainder in every row including the last.
 delegate->setInteractiveResize(false);delegate->setGeometryPending();
 if(!widthFor(secondColumns*base+49)||hint(0).width()!=base)return 8;
 if(!apply()||exactWidth()<=base||!consistentRows(secondColumns,exactWidth()))return 9;
 ++admissions;
 const int admittedWidth=hint(0).width();
 // A non-splitter resize also queues an exact future layout. Before that
 // admission, sizeHint must not substitute new geometry behind its back.
 delegate->setGeometryPending();
 if(!widthFor(secondColumns*base+84)||hint(0).width()!=admittedWidth)return 10;
 if(!apply()||hint(0).width()!=exactWidth()||hint(0).width()==admittedWidth)return 11;
 ++admissions;
 elapsed.restart();
 while((!view.visualRect(model.index(0,0)).isValid()||view.visualRect(model.index(0,0)).width()!=exactWidth())&&elapsed.elapsed()<12000)
  app.processEvents(QEventLoop::AllEvents,10);
 const auto first=view.visualRect(model.index(0,0)),next=view.visualRect(model.index(secondColumns,0));
 if(!first.isValid()||!next.isValid()||first.width()!=exactWidth()||next.x()!=first.x()||next.y()<=first.y()||admissions!=4||
    !visibleRow(secondColumns,exactWidth(),count-1))return 12;
 delegate->printResizeStats();
 fprintf(stderr,"LARGE_GRID_LAYOUT PASS count=%d admissions=%d exact_width=%d\n",count,admissions,exactWidth());
 return 0;
}
// Keep native QSplitter drag behavior. Only the small grip is custom
// painting; no full-height hover highlight or extra layout widget.
// Pure horizontal split admission: a drag is meaningful only when both
// panes and the handle fit, and Qt's reported range is positive and legal.
static constexpr bool placesDragLegal(int width,int sidebar,int files,int handle,int lo,int hi){
 return width>=0&&sidebar>=0&&files>=0&&handle>=0&&
  qint64(sidebar)+files+handle<=width&&lo>=sidebar&&hi>lo&&qint64(hi)+files+handle<=width;
}
static_assert(!placesDragLegal(240,110,160,6,74,110)); // forced undersize, inverted range
static_assert(!placesDragLegal(276,110,160,6,110,110)); // exactly minimum, no travel
static_assert(placesDragLegal(277,110,160,6,110,111));  // one legal pixel
static_assert(placesDragLegal(320,110,160,6,110,154));
static_assert(!placesDragLegal(320,110,160,6,0,154));   // collapsed pane not a valid range
static_assert(!placesDragLegal(320,110,160,6,110,155)); // would clip files
class PlacesSplitterHandle final:public QSplitterHandle {
 bool dragAdmitted=false;
 bool canTravel()const{
  auto*s=splitter();if(!s||s->count()!=2)return false;
  // A compositor can forcibly configure a surface below its advertised
  // minimum. Qt's splitter range may then invert; a rightward drag can
  // move the handle left. With no physical room, leave the existing
  // geometry untouched rather than allowing a clipped sidebar to shrink.
  int lo=0,hi=0;s->getRange(1,&lo,&hi);
  return placesDragLegal(s->contentsRect().width(),s->widget(0)->minimumWidth(),s->widget(1)->minimumWidth(),s->handleWidth(),lo,hi);
 }
public:
 PlacesSplitterHandle(Qt::Orientation orientation,QSplitter*parent):QSplitterHandle(orientation,parent){setObjectName("placesResizeHandle");}
protected:
 void mousePressEvent(QMouseEvent*e)override{
  if(e->button()==Qt::LeftButton){dragAdmitted=canTravel();if(!dragAdmitted){e->accept();return;}}
  QSplitterHandle::mousePressEvent(e);
 }
 void mouseMoveEvent(QMouseEvent*e)override{
  if(e->buttons().testFlag(Qt::LeftButton)&&(!dragAdmitted||!canTravel())){e->accept();return;}
  QSplitterHandle::mouseMoveEvent(e);
 }
 void mouseReleaseEvent(QMouseEvent*e)override{
  if(e->button()==Qt::LeftButton){const bool admitted=std::exchange(dragAdmitted,false);if(!admitted){e->accept();return;}}
  QSplitterHandle::mouseReleaseEvent(e);
 }
 void paintEvent(QPaintEvent*)override{
  QPainter p(this);p.fillRect(rect(),palette().color(QPalette::Window));
  const int x=width()/2,y=height()/2;auto line=palette().color(QPalette::Mid);line.setAlpha(100);p.setPen(line);
  p.drawLine(x,0,x,qMax(0,y-10));p.drawLine(x,qMin(height(),y+10),x,height());
  auto dots=palette().color(QPalette::WindowText);dots.setAlpha(underMouse()?200:135);
  p.setPen(Qt::NoPen);p.setBrush(dots);p.setRenderHint(QPainter::Antialiasing);
  for(int offset:{-4,0,4})p.drawEllipse(QPointF(x+0.5,y+offset),1.2,1.2);
 }
};
class PlacesSplitter final:public QSplitter {
 int preferred=185,observed=-1;
 int available()const{return qMax(0,contentsRect().width()-handleWidth());}
 int maximumSide()const{return qMax(sideMinimum,available()-fileMinimum);}
 void alignPreferred(){
  if(count()!=2)return;
  const int side=qBound(sideMinimum,preferred,maximumSide());
  if(sizes().value(0)!=side){
   // For narrow compositor sizes, preserve the sidebar first, rather
   // than letting a stacked page's size hint invert the splitter range.
   QSignalBlocker block(this);
   setSizes({side,qMax(fileMinimum,available()-side)});
  }
  observed=sizes().value(0);
 }
public:
 static constexpr int sideMinimum=110,fileMinimum=160;
 explicit PlacesSplitter(QWidget*parent=nullptr):QSplitter(Qt::Horizontal,parent){
  setObjectName("placesSplitter");setHandleWidth(6);setChildrenCollapsible(false);setOpaqueResize(true);
 }
 int setPreferredWidth(int width){
  preferred=width<sideMinimum?185:qMin(width,QWIDGETSIZE_MAX-fileMinimum);
  alignPreferred();return preferred;
 }
 // Automatic size constraints (and no-op drags against a boundary) do
 // not overwrite the user's preferred width for a later wider window.
 int movedWidth(){
  const int actual=sizes().value(0);
  if(actual<sideMinimum||actual>maximumSide()){alignPreferred();return -1;}
  if(actual==observed)return -1;
  observed=preferred=actual;return actual;
 }
protected:
 QSplitterHandle*createHandle()override{return new PlacesSplitterHandle(orientation(),this);}
 void resizeEvent(QResizeEvent*event)override{QSplitter::resizeEvent(event);alignPreferred();}
};
enum { TrashPathRole=Qt::UserRole,TrashFolderRole=Qt::UserRole+1,TrashOriginalRole=Qt::UserRole+2,TrashSortRole=Qt::UserRole+3,TrashThumbKeyRole=Qt::UserRole+4,TrashIdentityRole=Qt::UserRole+5,TrashSymlinkRole=Qt::UserRole+6,TrashInfoIdentityRole=Qt::UserRole+7 };
class TrashItem final:public QStandardItem{
public:
 using QStandardItem::QStandardItem;
 bool operator<(const QStandardItem&other)const override{
  const bool a=data(TrashFolderRole).toBool(),b=other.data(TrashFolderRole).toBool();
  if(a!=b){const bool descending=model()&&model()->property("trashDescending").toBool();return descending?!a:a;}
  return QStandardItem::operator<(other);
 }
};
class TrashModel final:public QStandardItemModel{
public:
 explicit TrashModel(QObject*p=nullptr):QStandardItemModel(p){setSortRole(TrashSortRole);}
 void sort(int column,Qt::SortOrder order)override{setProperty("trashDescending",order==Qt::DescendingOrder);QStandardItemModel::sort(column,order);}
};
static QString trashDateLabel(const QDateTime&dt){
 if(!dt.isValid())return QString();const auto date=dt.date(),today=QDate::currentDate();const auto time=dt.time().toString("HH:mm");
 if(date==today)return QStringLiteral("Today ")+time;
 if(date==today.addDays(-1))return QStringLiteral("Yesterday ")+time;
 return QLocale().toString(date,date.year()==today.year()?QStringLiteral("dd MMM"):QStringLiteral("dd MMM yy"))+" "+time;
}
class TrashDelegate final:public QStyledItemDelegate{
 mutable QCache<QString,QPixmap> images{4096};mutable QSet<QString> pending;mutable QThreadPool pool;
 mutable int inflight=0;mutable bool refillNeeded=false;QTimer refillTimer;std::shared_ptr<VisualAdmission> visual=std::make_shared<VisualAdmission>();
 void scheduleRefill(){if(visual->open()&&refillNeeded&&inflight<24&&!refillTimer.isActive())refillTimer.start();}
 void request(const QString&key,const QString&path,QPersistentModelIndex index)const{
  if(!visual->open()||key.isEmpty()||pending.contains(key))return;if(inflight>=24){refillNeeded=true;return;}
  pending.insert(key);++inflight;const auto ticket=visual->ticket();auto*self=const_cast<TrashDelegate*>(this);auto*w=new QFutureWatcher<QImage>(self);
  connect(w,&QFutureWatcherBase::finished,self,[self,w,key,index,ticket]{
   const auto im=w->result();w->deleteLater();--self->inflight;if(!self->visual->admits(ticket)){self->scheduleRefill();return;}self->pending.remove(key);
   self->images.insert(key,new QPixmap(im.isNull()?QPixmap():QPixmap::fromImage(im)),qMax(1,int(im.sizeInBytes()/1024)));
   if(auto*v=qobject_cast<QTreeView*>(self->parent());v&&index.isValid()&&index.data(TrashThumbKeyRole).toString()==key)v->viewport()->update(v->visualRect(index));self->scheduleRefill();
  });
  w->setFuture(QtConcurrent::run(&pool,[path,gate=visual,ticket]{if(!gate->admits(ticket))return QImage();
   int fd=::open(QFile::encodeName(path).constData(),O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return QImage();
   struct stat st{};QFile file;if(::fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size>32*1024*1024||!file.open(fd,QIODevice::ReadOnly,QFileDevice::AutoCloseHandle)){::close(fd);return QImage();}
   QImageReader reader(&file);reader.setAutoTransform(true);auto size=reader.size();if(!size.isValid()||size.width()>8192||size.height()>8192)return QImage();
   size.scale(48,48,Qt::KeepAspectRatio);reader.setScaledSize(size);return reader.read();
  }));
 }
public:
 explicit TrashDelegate(QObject*p):QStyledItemDelegate(p){pool.setMaxThreadCount(2);refillTimer.setSingleShot(true);refillTimer.setInterval(16);connect(&refillTimer,&QTimer::timeout,this,[this]{if(!visual->open()||!refillNeeded||inflight>=24)return;refillNeeded=false;if(auto*v=qobject_cast<QTreeView*>(parent()))v->viewport()->update();});}
 bool thumbnailReady(const QModelIndex&i)const{const auto*pix=images.object(i.data(TrashThumbKeyRole).toString());return pix&&!pix->isNull();}
 void setExposed(bool exposed){if(!visual->setOpen(exposed))return;if(!exposed){pending.clear();refillNeeded=false;refillTimer.stop();}}
 void retire(){visual->setOpen(false);refillTimer.stop();pool.clear();for(auto*w:findChildren<QFutureWatcherBase*>())w->disconnect(this);}

 void paint(QPainter*p,const QStyleOptionViewItem&o,const QModelIndex&i)const override{
  QStyleOptionViewItem opt(o);initStyleOption(&opt,i);
  if(i.column()==0&&!i.data(TrashFolderRole).toBool()){
   const auto key=i.data(TrashThumbKeyRole).toString();
   if(!key.isEmpty()){
    if(auto*pix=images.object(key)){if(!pix->isNull())opt.icon=QIcon(*pix);}
    else request(key,i.data(TrashPathRole).toString(),QPersistentModelIndex(i));
   }
  }
  drawSharpItem(p,opt,o.widget?o.widget->style():QApplication::style(),o.widget);
 }
};
class GridStyle final:public QProxyStyle{
public:
 using QProxyStyle::QProxyStyle;
 // QListView computes its own potential scrollbar reserve from its
 // style, not the scrollbar widget. Both must advertise the same width.
 int pixelMetric(PixelMetric m,const QStyleOption*o=nullptr,const QWidget*w=nullptr)const override{if(m==PM_ScrollBarExtent)return ThinScrollStyle::extent;return QProxyStyle::pixelMetric(m,o,w);}
 void drawControl(ControlElement element,const QStyleOption*option,QPainter*p,const QWidget*w=nullptr)const override{
  if(element==CE_RubberBand&&option){auto fill=option->palette.color(QPalette::Highlight);fill.setAlpha(48);p->fillRect(option->rect,fill);return;}
  QProxyStyle::drawControl(element,option,p,w);
 }
};
// Keep native selected-mode icons when readable; only adjust a monochrome
// glyph whose native selected *and* normal variants fail against this fill.
static double iconLuminance(QColor c){
 const auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
 return .2126*linear(c.redF())+.7152*linear(c.greenF())+.0722*linear(c.blueF());
}
static double iconContrast(QColor a,QColor b){const double x=iconLuminance(a),y=iconLuminance(b);return (qMax(x,y)+.05)/(qMin(x,y)+.05);}
static double iconPixmapContrast(const QPixmap&pix,QColor background,bool*monochrome=nullptr){
 const auto image=pix.toImage().convertToFormat(QImage::Format_ARGB32);
 std::vector<double> ratios;ratios.reserve(size_t(image.width())*size_t(image.height()));
 QColor first;bool mono=true;
 for(int y=0;y<image.height();++y){const auto*row=reinterpret_cast<const QRgb*>(image.constScanLine(y));for(int x=0;x<image.width();++x){
  const QColor c=QColor::fromRgba(row[x]);if(c.alpha()<180)continue;
  if(!first.isValid())first=c;else if(qMax(qAbs(c.red()-first.red()),qMax(qAbs(c.green()-first.green()),qAbs(c.blue()-first.blue())))>12)mono=false;
  double a=c.alphaF();ratios.push_back(iconContrast(QColor::fromRgbF(c.redF()*a+background.redF()*(1-a),c.greenF()*a+background.greenF()*(1-a),c.blueF()*a+background.blueF()*(1-a)),background));
 }}
 if(monochrome)*monochrome=mono&&first.isValid();
 if(ratios.empty())return 0.;auto middle=ratios.begin()+ratios.size()/2;std::nth_element(ratios.begin(),middle,ratios.end());return *middle;
}
class DeviceDelegate:public QStyledItemDelegate {
 ChromeMetrics metrics=chromeNormal;
 QPersistentModelIndex dropTarget;
 struct SelectedKey{qint64 icon,palette;int size,group; qreal dpr;quint64 theme;friend bool operator==(const SelectedKey&,const SelectedKey&)=default;friend size_t qHash(const SelectedKey&k,size_t seed=0){return qHashMulti(seed,k.icon,k.palette,k.size,k.group,k.dpr,k.theme);}};
 mutable QCache<SelectedKey,QPixmap> selectedCache{128}; // KiB; selected rows only.
public:
 QPixmap selectedIcon(const QIcon&icon,int size,qreal dpr,const QPalette&palette)const{
  const SelectedKey key{icon.cacheKey(),palette.cacheKey(),size,int(palette.currentColorGroup()),dpr,themeRevision};
  if(auto*cached=selectedCache.object(key))return *cached;
  const auto bg=palette.color(QPalette::Highlight);
  auto pix=icon.pixmap(QSize(size,size),dpr,QIcon::Selected);
  bool selectedMono=false;const auto selectedRatio=iconPixmapContrast(pix,bg,&selectedMono);
  if(selectedRatio<3.){
   auto normal=icon.pixmap(QSize(size,size),dpr,QIcon::Normal);bool mono=false;
   const auto normalRatio=iconPixmapContrast(normal,bg,&mono);
   if(normalRatio>=3.)pix=normal;
   else if(mono&&(selectedMono||pix.isNull())){
    auto fg=palette.color(QPalette::HighlightedText);double best=iconContrast(fg,bg);
    if(best<3.)for(auto role:{QPalette::Text,QPalette::WindowText,QPalette::Base,QPalette::Window,QPalette::ButtonText}){
     auto alternative=palette.color(role);auto ratio=iconContrast(alternative,bg);if(ratio>best){fg=alternative;best=ratio;}
    }
    if(best>qMax(selectedRatio,normalRatio)){
     auto colored=normal;QPainter painter(&colored);painter.setCompositionMode(QPainter::CompositionMode_SourceIn);painter.fillRect(QRectF(QPointF(),colored.deviceIndependentSize()),fg);painter.end();
     if(iconPixmapContrast(colored,bg)>qMax(selectedRatio,normalRatio))pix=colored;
    }
   }
   // Multicolored application/device art is never flattened.
  }
  if(!pix.isNull())selectedCache.insert(key,new QPixmap(pix),qMax(1,(pix.width()*pix.height()*4+1023)/1024));
  return pix;
 }
 static void drawSelected(QPainter*p,QRect r,const QPixmap&pix){if(!pix.isNull())p->drawPixmap(QStyle::alignedRect(Qt::LeftToRight,Qt::AlignCenter,pix.deviceIndependentSize().toSize(),r).topLeft(),pix);}

 using QStyledItemDelegate::QStyledItemDelegate;
 void setDropTarget(const QModelIndex&i){if(dropTarget==i)return;const auto old=dropTarget;dropTarget=i;if(auto*v=qobject_cast<QTreeView*>(parent())){if(old.isValid())v->viewport()->update(v->visualRect(old));if(i.isValid())v->viewport()->update(v->visualRect(i));}}
 bool setMetrics(const ChromeMetrics&value){if(metrics==value)return false;metrics=value;return true;}
 QSize sizeHint(const QStyleOptionViewItem&o,const QModelIndex&i)const override{
  auto sz=QStyledItemDelegate::sizeHint(o,i);const int font=o.fontMetrics.height(),pad=metrics.sidePad;
  const bool usage=i.data(Qt::UserRole+3).toDouble()>0,top=!i.parent().isValid();
  const bool heading=top&&i.data(Qt::UserRole).toString().isEmpty();
  sz.setHeight(heading?qMax(font+2*pad,i.row()==0?metrics.headingFirst:metrics.headingOther):
   qMax(usage?metrics.usageRow:metrics.sideRow,font+2*pad+(usage?metrics.barHeight+metrics.barGap:0))+(top?pad+2:0));
  return sz;
 }
 QRect ejectRect(QRect r,Qt::LayoutDirection direction=Qt::LeftToRight)const{
  return QStyle::visualRect(direction,r,QRect(r.right()-metrics.sidePad-metrics.ejectHit+1,r.top(),metrics.ejectHit,r.height()));
 }
 static bool ejectable(const QModelIndex&i){return !i.data(Qt::UserRole+1).toString().isEmpty()&&!i.data(Qt::UserRole).toString().isEmpty()&&!i.data(Qt::UserRole+2).toBool();}
 void paint(QPainter*p,const QStyleOptionViewItem&o,const QModelIndex&i)const override{
  const int pad=metrics.sidePad,iconSize=metrics.sideIcon;
  const bool top=!i.parent().isValid();
  if(top&&i.data(Qt::UserRole).toString().isEmpty()){p->save();auto f=o.font;f.setWeight(QFont::DemiBold);p->setFont(f);p->setPen(o.palette.color(QPalette::PlaceholderText));const auto area=QStyle::visualRect(o.direction,o.rect,o.rect.adjusted(pad+1,i.row()==0?0:pad+1,-2,0));p->drawText(area,QStyle::visualAlignment(o.direction,Qt::AlignLeft|Qt::AlignVCenter),QFontMetrics(f).elidedText(i.data().toString(),Qt::ElideRight,area.width()));p->restore();return;}
  p->save();const auto r=top?o.rect.adjusted(0,pad+2,0,0):o.rect;const bool selected=(o.state&QStyle::State_Selected)||i==dropTarget,hover=o.state&QStyle::State_MouseOver,focus=o.state&QStyle::State_HasFocus;
  if(selected||hover||focus){auto bg=o.palette.color(QPalette::Highlight);if(!selected)bg.setAlpha(focus?65:38);p->fillRect(r,bg);}
  const auto fg=o.palette.color(selected?QPalette::HighlightedText:QPalette::Text);
  if(i.data().toString().startsWith('.'))p->setOpacity(0.55);
  auto icon=qvariant_cast<QIcon>(i.data(Qt::DecorationRole));
  const auto ir=QStyle::visualRect(o.direction,r,QRect(r.left()+pad,r.center().y()-iconSize/2,iconSize,iconSize));if(selected)drawSelected(p,ir,selectedIcon(icon,iconSize,p->device()->devicePixelRatioF(),o.palette));else icon.paint(p,ir,Qt::AlignCenter,QIcon::Normal);
  const bool physical=!i.data(Qt::UserRole+1).toString().isEmpty(),mounted=!i.data(Qt::UserRole).toString().isEmpty();
  if(physical&&!mounted){const int size=qMax(9,iconSize*5/12);const auto badge=QStyle::visualRect(o.direction,ir,QRect(ir.left(),ir.bottom()-size+1,size,size));p->fillRect(badge,o.palette.color(selected?QPalette::HighlightedText:QPalette::Highlight));p->setPen(o.palette.color(selected?QPalette::Highlight:QPalette::HighlightedText));p->drawLine(badge.topLeft()+QPoint(2,2),badge.bottomRight()-QPoint(2,2));p->drawLine(badge.topRight()+QPoint(-2,2),badge.bottomLeft()+QPoint(2,-2));}
  const auto total=i.data(Qt::UserRole+3).toDouble();
  const bool hasUsage=physical&&mounted&&total>0,canEject=ejectable(i);
  QRect text=QStyle::visualRect(o.direction,r,QRect(r.left()+metrics.labelStart(),r.top(),metrics.labelWidth(r.width(),canEject),r.height()));
  if(hasUsage){const int font=o.fontMetrics.height();text.setTop(r.top()+qMax(0,(r.height()-font-metrics.barGap-metrics.barHeight)/2));text.setHeight(font);}
  p->setPen(fg);if(text.width()>0)p->drawText(text,QStyle::visualAlignment(o.direction,Qt::AlignVCenter|Qt::AlignLeft),o.fontMetrics.elidedText(i.data().toString(),Qt::ElideRight,text.width()));
  if(hasUsage&&text.width()>0){QRect bar(text.left(),text.bottom()+metrics.barGap+1,text.width(),metrics.barHeight);p->fillRect(bar,o.palette.mid());const auto whole=bar;bar.setWidth(qRound(bar.width()*qBound(0.0,i.data(Qt::UserRole+4).toDouble()/total,1.0)));p->fillRect(QStyle::visualRect(o.direction,whole,bar),selected?o.palette.highlightedText():o.palette.highlight());}
  if(canEject){auto er=ejectRect(r,o.direction);QRect glyph(0,0,metrics.ejectIcon,metrics.ejectIcon);glyph.moveCenter(er.center());compactIcon("media-eject").paint(p,glyph);}
  p->restore();
 }
};
#include "dialog_size.hpp"
#include "secondary_dialogs.hpp"
#include "usage_panel.hpp"
#include "usage_ipc.hpp"
class SearchResultDelegate final:public QStyledItemDelegate{
public:using QStyledItemDelegate::QStyledItemDelegate;
 QSize sizeHint(const QStyleOptionViewItem&o,const QModelIndex&)const override{return QSize(100,o.fontMetrics.height()*2+8);}
 void paint(QPainter*p,const QStyleOptionViewItem&o,const QModelIndex&i)const override{
  p->save();const auto r=o.rect;const bool selected=o.state&QStyle::State_Selected,hover=o.state&QStyle::State_MouseOver;if(selected||hover){auto c=o.palette.color(QPalette::Highlight);c.setAlpha(selected?115:35);p->fillRect(r,c);}
  auto icon=qvariant_cast<QIcon>(i.data(Qt::DecorationRole));icon.paint(p,QRect(r.left()+8,r.center().y()-13,26,26));auto area=r.adjusted(43,3,-8,-3);auto font=o.font;font.setWeight(QFont::DemiBold);p->setFont(font);p->setPen(o.palette.color(QPalette::Text));p->drawText(QRect(area.left(),area.top(),area.width(),o.fontMetrics.height()+2),Qt::AlignLeft|Qt::AlignVCenter,QFontMetrics(font).elidedText(i.data(Qt::UserRole+2).toString(),Qt::ElideMiddle,area.width()));p->setFont(o.font);p->setPen(o.palette.color(QPalette::PlaceholderText));p->drawText(QRect(area.left(),area.top()+o.fontMetrics.height()+2,area.width(),o.fontMetrics.height()),Qt::AlignLeft|Qt::AlignVCenter,o.fontMetrics.elidedText(i.data(Qt::UserRole+1).toString(),Qt::ElideMiddle,area.width()));p->restore();
 }
};
class CompactTabs final:public QTabBar{
 int closeHit=chromeNormal.tabClose,closeIcon=chromeNormal.tabIcon-4;
 int dropTarget=-1;
 void sizeClose(QToolButton*b){b->setFixedSize(closeHit,closeHit);b->setIconSize(QSize(closeIcon,closeIcon));}
public:
 void setDropTarget(int index){if(dropTarget==index)return;const int old=dropTarget;dropTarget=index;if(old>=0&&old<count())update(tabRect(old));if(index>=0&&index<count())update(tabRect(index));}
 void setMetrics(const ChromeMetrics&m){
  closeHit=m.tabClose;closeIcon=qMax(12,m.tabIcon-4);
  setFixedHeight(m.tabHeight);setIconSize(QSize(m.tabIcon,m.tabIcon));
  for(int i=0;i<count();++i)if(auto*b=qobject_cast<QToolButton*>(tabButton(i,QTabBar::RightSide)))sizeClose(b);
 }
protected:
 void paintEvent(QPaintEvent*e)override{QTabBar::paintEvent(e);if(dropTarget>=0&&dropTarget<count()){const auto r=tabRect(dropTarget);QPainter p(this);p.fillRect(QRect(r.x(),r.y(),r.width(),qMin(2,r.height())),palette().highlight());}}
 void tabInserted(int index)override{
  QTabBar::tabInserted(index);auto*button=new QToolButton(this);button->setAutoRaise(true);sizeClose(button);button->setToolTip("Close tab");button->setAccessibleName("Close tab");auto icon=themed("window-close");if(icon.isNull()){QPixmap pix(12,12);pix.fill(Qt::transparent);QPainter p(&pix);p.setRenderHint(QPainter::Antialiasing);p.setPen(QPen(palette().color(QPalette::WindowText),1.5,Qt::SolidLine,Qt::RoundCap));p.drawLine(3,3,9,9);p.drawLine(9,3,3,9);icon=QIcon(pix);}button->setIcon(icon);button->setStyleSheet("QToolButton{padding:0;border:0;border-radius:0;}");setTabButton(index,QTabBar::RightSide,button);connect(button,&QToolButton::clicked,this,[this,button]{for(int i=0;i<count();++i)if(tabButton(i,QTabBar::RightSide)==button){emit tabCloseRequested(i);break;}});
 }
};
// Cancel a superseded read-only worker without destroying a running
// QProcess on the GUI thread. Install terminal handlers before kill: a
// Starting child can still fail or report started after cancellation.
static void retireReadWorker(QProcess*p,QObject*receiver){
 if(!p)return;
 p->disconnect(receiver);
 if(p->state()==QProcess::NotRunning){p->deleteLater();return;}
 QObject::connect(p,&QProcess::finished,p,&QObject::deleteLater);
 QObject::connect(p,&QProcess::errorOccurred,p,[p](QProcess::ProcessError e){if(e==QProcess::FailedToStart)p->deleteLater();});
 QObject::connect(p,&QProcess::started,p,[p]{p->kill();});
 p->kill();
}
class Window:public QMainWindow{
 OperationTasks operationTasks{this};
 bool closePromptOpen=false,closeAfterOperations=false,closeOperationsPosted=false;QAction*keepWindowOpenAction=nullptr;
 Model model; TrashModel trashModel; QAbstractItemView *view=nullptr; FileGrid *grid=nullptr; QPointer<ArchiveDragJob> archiveDrag; GridDelegate *gridDelegate=nullptr; QTreeView *list=nullptr; QStackedWidget *views=nullptr; QString trashPath;
 struct TrashBrowseRoot{QString stored,identity,label,infoIdentity;};QHash<QString,TrashBrowseRoot> trashBrowseRoots;
 QByteArray trashListingReceipts;quint64 trashReceiptGeneration=0;QString trashReceiptPath;
 struct TrashBrowseTarget{TrashBrowseRoot root;QString token,relative;QStringList parts;};
 struct DeferredTrashPreview{TrashBrowseRoot root;QString relative,name,source;bool symlink=false;quint64 generation=0;};std::optional<DeferredTrashPreview> deferredTrashPreview;
 QTreeWidget *side=nullptr;QSet<QString> pendingSidebarMounts;DeviceDelegate*sidebarDelegate=nullptr;QTreeWidgetItem*devicesGroup=nullptr;QToolBar*navigationToolbar=nullptr;QWidget*tabStrip=nullptr;QToolButton*newTabButton=nullptr;QToolButton*navigationMenu=nullptr;OperationTaskPanel*operationTaskPanel=nullptr;QAction*emptyTrashAction=nullptr;QAction*diskUsageAction=nullptr;std::optional<ChromeMetrics> chromeMetrics;bool chromeUpdatePosted=false;QPalette polishedPalette=qApp->palette();QFont polishedFont=qApp->font();
 QLineEdit *address=nullptr; QStackedWidget *location; QWidget *crumbs=nullptr; QHBoxLayout *crumbLayout; QAction *backAction,*forwardAction,*hiddenAction=nullptr; QTabBar *tabs=nullptr; struct NavigationIntent{QString path;bool record=false;int cursor=-1;};
 struct MtpNavigation{QString uri,error,token,routeToken,departed,departedToken;int historyCursor=-1;QList<QByteArray>batches;QByteArray finalData;qsizetype previewBytes=0;quint32 previewCount=0;quint64 receipt=0,owner=0;bool loading=true,presented=false,started=false,issued=false;};
 struct HistorySelection{QString name,identity;quint32 object=0;bool directory=false,symlink=false;};
 struct HistoryViewState{int scroll=0;HistorySelection selected;QString legacyLabel;};
 struct TabState{QString path;QStringList history;int pos=-1;int scroll=0;QString selected;QPointer<UsagePanel> usage;NavigationIntent intent;std::shared_ptr<MtpNavigation> mtpNav;
  // GUI-thread identity remains stable across vector moves and copies.
  static quint64 nextIdentity(){static quint64 next=0;return ++next;}
  quint64 identity=nextIdentity();
  QHash<int,HistoryViewState> historyViews;QHash<int,QString> mtpHistoryTokens;HistorySelection selectedReceipt;
 };
 QHash<QString,QString> mtpLabels;QHash<QString,QString> mtpLabelTokens;
 struct StoredTab{QString path;QStringList history;int pos,scroll;QString selected;friend bool operator==(const StoredTab&,const StoredTab&)=default;};
 struct StoredSession{QVector<StoredTab> tabs;int active=0;QByteArray geometry;friend bool operator==(const StoredSession&,const StoredSession&)=default;};
 std::optional<StoredSession> storedSession; QVector<TabState> tabStates; int activeTab=0; bool restoringTab=false;QTimer sessionTimer;
 quint64 explicitStartupRequest=0;QString failedLaunchFallback;bool sessionFallbackFixtureWrites=false;
 quint64 activeTabIdentity()const{return activeTab>=0&&activeTab<tabStates.size()?tabStates[activeTab].identity:0;}
 struct ViewRestore{quint64 tab,generation,serial;QString path;};
 quint64 viewRestoreSerial=0;
 std::optional<ViewRestore> pendingViewRestore;
 struct GestureSettings{int sidebar=185,icon=64;friend bool operator==(const GestureSettings&,const GestureSettings&)=default;};
 GestureSettings gestureCurrent,gestureStored;QTimer gestureTimer,gridLayoutTimer; QLabel *status; QLabel *hoverInfo=nullptr; bool layoutDirty=false,gridLayoutForce=false,visualExposed=true,devicesDirty=false,detectDevicesDirty=false,mtpDetectPending=false,trashIconDirty=false,themeDirty=false;
 QPointer<QWindow> exposureWindow;bool nativeDestinationGesture=false;quint64 exposureEpoch=0,blockDeviceGeneration=0;QString deferredDirectory,deferredError;int deviceQueries=0,trashQueries=0; std::shared_ptr<QTemporaryDir> archiveFiles; QHash<QString,QString> archiveOrigins; QFileSystemWatcher watcher,themeWatcher,trashWatcher; DirectorySelfWatch selfWatch{[this](const QString&p){directorySelfChanged(p);}}; QTimer themeDelay; QTimer debounce,deviceDelay,usageDelay,trashIconDelay; bool trashFull=false;quint64 trashIconGeneration=0; QString path; QString pending;bool pendingRecord=false;int pendingCursor=-1; QHash<QString,QByteArray> directoryCache; QStringList cacheLru; qsizetype cacheBytes=0;QString pendingDirectoryWatch,unavailableDirectory,staleDirectoryIdentity;bool pendingDirectoryChanged=false,pendingDirectoryWatchAdmitted=false,pendingDirectoryIdentityLost=false;quint64 pendingDirectorySelfReceipt=0; QStringList history; int pos=-1; quint64 generation=0; QProcess *scan=nullptr; QProcess *deviceMonitor=nullptr; MtpSession*mtp=nullptr;QPointer<QProcess>mtpProbe;UsageSession*usageSession=nullptr;QString core;  QString copied; QStringList clipboardPaths; bool cut=false; bool batchActive=false;bool shuttingDown=false;
 using Callback=std::function<void(QByteArray)>;
 void cancelInlineRename(){if(!grid||!gridDelegate)return;if(auto*editor=grid->findChild<QWidget*>("myfmInlineRenameEditor"))gridDelegate->cancelRename(editor);}
 QString archiveOuterDisplay(const QString&outer)const{auto it=archiveOrigins.constFind(outer);return it==archiveOrigins.cend()?outer:*it+"/"+QFileInfo(outer).fileName();}
 QString mtpDisplayLabel(const QString&route)const{
  auto found=mtpLabels.constFind(route);const auto mount=MtpSession::endpoint(route);
  if(found!=mtpLabels.cend()&&(route==mount||(mtp&&!mtp->token().isEmpty()&&mtpLabelTokens.value(mount)==mtp->token())))return *found;
  if(route==MtpSession::endpoint(route))return QStringLiteral("MTP Device");
  return (route.count('/')==3?QStringLiteral("Storage "):QStringLiteral("Folder "))+route.section('/',-1);
 }
 QStringList mtpPrefixes(const QString&uri)const{QStringList result;auto parts=uri.split('/');if(parts.size()<3)return result;auto route=parts.mid(0,3).join('/');result<<route;for(int i=3;i<parts.size();++i){route+="/"+parts[i];result<<route;}return result;}
 QString locationDisplay(const QString&p)const{if(p.startsWith("mtp:/")){QStringList labels;for(const auto&route:mtpPrefixes(p))labels<<mtpDisplayLabel(route);return labels.join(" / ");}return p==trashPath?QStringLiteral("Trash"):archivePath(p)?archiveLocationDisplay(p,archiveOuterDisplay(archiveOuter(p))):p;}
 struct MtpReadRetry{QString route,mount;quint64 tab,location,exposure;bool record=true;int cursor=-1;};
 std::optional<MtpReadRetry> mtpReadRetry;
 quint64 locationRequest=0;QPointer<QProcess> archiveLocationResolver;
 void cancelArchiveLocation(){if(archiveLocationResolver){auto*p=archiveLocationResolver.data();archiveLocationResolver.clear();retireReadWorker(p,this);}}
 void cancelScan(){retireReadWorker(std::exchange(scan,nullptr),this);}
 void openLocation(const QString&text){
  cancelArchiveLocation();const auto request=++locationRequest;
  if(text==locationDisplay(path)){navigate(path);return;}
  if(text.startsWith("mtp:/")){navigate(text);return;}
  if(path.startsWith("mtp:/")){QString matched;for(const auto&route:mtpPrefixes(path))if(locationDisplay(route)==text){if(!matched.isEmpty())return;matched=route;}if(!matched.isEmpty()){navigate(matched);return;}}
  if(text=="Trash"||archivePath(text)||activeUsage()||QFileInfo(text).isDir()){navigate(text=="Trash"?trashPath:text);return;}
  QString base,prefix;auto inspect=[&](const QString&uri){if(!archivePath(uri))return;auto parts=uri.mid(9).split("!/");QString root=QStringLiteral("archive:/")+parts.value(0)+"!/";for(int i=0;i<parts.size()-1;++i){if(i)root+=parts[i]+"!/";auto shown=locationDisplay(root);if(text==shown||text==shown.chopped(1)||text.startsWith(shown)){if(shown.size()>prefix.size()){prefix=shown;base=root;}}}};
  inspect(path);for(const auto&entry:history){if(archivePath(entry)&&locationDisplay(entry)==text){navigate(entry);return;}inspect(entry);}for(const auto&tab:tabStates)for(const auto&entry:tab.history)inspect(entry);
  if(base.isEmpty()&&text.startsWith('/')){QString probe=text;while(probe.size()>1){auto info=QFileInfo(probe);if(info.isFile()&&archiveFile(probe)){base=archiveRoot(probe);prefix=probe+"/";break;}auto next=info.path();if(next==probe)break;probe=next;}}
  if(base.isEmpty()){navigate(text);return;}if(text==prefix||text==prefix.chopped(1)){navigate(base);return;}
  const auto owner=activeTabIdentity();const auto origin=path;const auto epoch=generation;status->setText("Resolving archive location…");
  auto*worker=new QProcess(this);worker->setObjectName("archiveLocationWorker");archiveLocationResolver=worker;auto current=[this,worker,request,owner,origin,epoch]{return !shuttingDown&&archiveLocationResolver==worker&&locationRequest==request&&activeTabIdentity()==owner&&path==origin&&generation==epoch;};
  connect(worker,&QProcess::finished,this,[this,worker,current](int code,QProcess::ExitStatus exit){const bool valid=current();if(archiveLocationResolver==worker)archiveLocationResolver.clear();auto uri=QString::fromUtf8(worker->readAllStandardOutput());auto error=QString::fromUtf8(worker->readAllStandardError());worker->deleteLater();if(!valid)return;if(code==0&&exit==QProcess::NormalExit&&archivePath(uri))navigate(uri);else showOperationError(error.isEmpty()?QStringLiteral("Archive directory not found or invalid"):error);});
  connect(worker,&QProcess::errorOccurred,this,[this,worker,current](QProcess::ProcessError e){if(e!=QProcess::FailedToStart)return;const bool valid=current();if(archiveLocationResolver==worker)archiveLocationResolver.clear();if(valid)showOperationError(worker->errorString());worker->deleteLater();});worker->start(core,{"archive-locate",base,text.mid(prefix.size())});
 }

 void editLocation(){cancelInlineRename();address->setText(locationDisplay(path));location->setCurrentWidget(address);address->setFocus();address->selectAll();}
 void queueGridLayout(bool resize=false){
  if(shuttingDown||!grid||!gridDelegate)return;layoutDirty=true;gridLayoutForce|=!resize;gridDelegate->setGeometryPending();
  if(!visualExposed||!grid->isVisible())return;
  // QListView::Fixed removes Qt's duplicate automatic resize layout.
  // Keep the opaque splitter fully live, but admit only one explicit
  // geometry layout per ~60Hz frame, using the most recent viewport size.
  // Model and font changes take priority and need no resize debounce.
  if(gridLayoutTimer.isActive()){if(!resize&&gridLayoutTimer.remainingTime()>0)gridLayoutTimer.start(0);return;}
  gridLayoutTimer.start(resize?gridDelegate->resizeInterval(grid):0);
 }
 void queueTrashIcon(){if(visualExposed)trashIconDelay.start();else trashIconDirty=true;}
 void queueUsageDeviceRefresh(){if(visualExposed)usageDelay.start();else devicesDirty=true;}
 void markDirectoryDirty(){if(!path.isEmpty()&&!activeUsage())deferredDirectory=path;}
 void refreshDeferredDirectory(){
  if(!visualExposed||deferredDirectory.isEmpty())return;if(deferredDirectory!=path){deferredDirectory.clear();return;}
  if(activeUsage()||(!pending.isEmpty()&&pending!=path))return;
  deferredDirectory.clear();debounce.start();
 }
 void queueChromeMetrics(){
  if(shuttingDown||!visualExposed||chromeUpdatePosted)return;chromeUpdatePosted=true;
  QTimer::singleShot(0,this,[this]{chromeUpdatePosted=false;updateChromeMetrics();});
 }
 void updateChromeMetrics(){
  if(shuttingDown||!visualExposed||!navigationToolbar||!side||!sidebarDelegate||!navigationMenu)return;
  const auto next=ChromeMetrics::from(side->style()->pixelMetric(QStyle::PM_SmallIconSize,nullptr,side),
   navigationToolbar->style()->pixelMetric(QStyle::PM_ToolBarIconSize,nullptr,navigationToolbar),
   QFontMetrics(side->font()).height(),QFontMetrics(navigationToolbar->font()).height());
  if(chromeMetrics&&*chromeMetrics==next)return;
  chromeMetrics=next;
  navigationToolbar->setIconSize(QSize(next.toolbarIcon,next.toolbarIcon));
  navigationToolbar->setMinimumHeight(next.toolbarHeight);
  navigationMenu->setIconSize(QSize(next.toolbarIcon,next.toolbarIcon));
  if(auto*bar=dynamic_cast<CompactTabs*>(tabs))bar->setMetrics(next);
  if(tabStrip)tabStrip->setFixedHeight(next.tabHeight+1);
  if(newTabButton){newTabButton->setFixedSize(next.tabHeight-2,next.tabHeight-2);newTabButton->setIconSize(QSize(next.tabIcon,next.tabIcon));}
  if(operationTaskPanel)operationTaskPanel->refreshTheme(navigationToolbar->iconSize());
  if(sidebarDelegate->setMetrics(next)){
   side->setIconSize(QSize(next.sideIcon,next.sideIcon));side->doItemsLayout();
  }else if(side->iconSize()!=QSize(next.sideIcon,next.sideIcon))side->setIconSize(QSize(next.sideIcon,next.sideIcon));
 }
 struct ThemeFileStamp{
  dev_t dev;ino_t ino;off_t size;time_t mtime,ctime;long mtimeNs,ctimeNs;
  bool operator==(const ThemeFileStamp&)const=default;
 };
 std::optional<ThemeFileStamp> themeFileStamp;
 static std::optional<ThemeFileStamp> currentThemeFileStamp(){
  struct stat st{};
  if(::stat(QFile::encodeName(kdeIconConfigPath()).constData(),&st)!=0||!S_ISREG(st.st_mode))return {};
  return ThemeFileStamp{st.st_dev,st.st_ino,st.st_size,st.st_mtim.tv_sec,st.st_ctim.tv_sec,st.st_mtim.tv_nsec,st.st_ctim.tv_nsec};
 }
 void watchThemeConfig(){
  const auto config=kdeIconConfigPath(),folder=QFileInfo(config).absolutePath();
  const auto current=currentThemeFileStamp();
  // QFileSystemWatcher reports path strings, not the inode it watches.
  // Atomic QSaveFile replacement can leave an old path listed while the
  // directory notification arrives. Rebind that path to the new inode.
  const bool replaced=themeFileStamp.has_value()!=current.has_value()||
   (themeFileStamp&&current&&(themeFileStamp->dev!=current->dev||themeFileStamp->ino!=current->ino));
  if(replaced&&themeWatcher.files().contains(config))themeWatcher.removePath(config);
  if(current&&!themeWatcher.files().contains(config))themeWatcher.addPath(config);
  if(QFileInfo(folder).isDir()&&!themeWatcher.directories().contains(folder))themeWatcher.addPath(folder);
  themeFileStamp=current;
 }
 void themeDirectoryChanged(){
  // Ignore unrelated configuration writes. Observe replacement by stat
  // identity even while QFileSystemWatcher still lists the former inode.
  if(currentThemeFileStamp()!=themeFileStamp)queueThemeRefresh();
 }
 void queueThemeRefresh(){if(shuttingDown)return;if(visualExposed)themeDelay.start();else themeDirty=true;}
 void refreshNavigationChrome(){
  const auto native=qApp->palette();QPalette chrome,places;
  for(auto group:{QPalette::Active,QPalette::Inactive,QPalette::Disabled}){
   const auto nav=navigationSurface(native,group),panel=placesSurface(native,group);
   chrome.setColor(group,QPalette::Window,nav);chrome.setColor(group,QPalette::Button,nav);
   const auto ink=native.color(group,QPalette::WindowText);
   chrome.setColor(group,QPalette::Midlight,surfaceMix(nav,ink,.09));
   chrome.setColor(group,QPalette::AlternateBase,surfaceMix(nav,ink,.09));
   chrome.setColor(group,QPalette::Mid,surfaceMix(nav,ink,.16));
   places.setColor(group,QPalette::Window,panel);places.setColor(group,QPalette::Base,panel);
   places.setColor(group,QPalette::Text,native.color(group,QPalette::WindowText));
   places.setColor(group,QPalette::WindowText,native.color(group,QPalette::WindowText));
  }
  auto apply=[&](QWidget*w,const QPalette&local,QString selector,QPalette::ColorRole surface){
   if(!w)return;
   const auto resolved=local.resolve(native);
   if(w!=side&&w->palette()!=resolved)w->setPalette(local);
   // QApplication's QSS palette() brushes are resolved before an individual
   // widget receives its role overrides. Publish only this live derived
   // background locally so the viewport and chrome actually paint those roles.
   // Compare first: ordinary focus/paint/layout never repolishes unchanged CSS.
   const auto color=local.color(w->palette().currentColorGroup(),surface);
   auto sheet=selector+"{background-color:"+color.name(QColor::HexRgb)+";}";
   if(w==side){
    // The stylesheet polish also caches foreground brushes. Refresh the
    // concrete system-derived sidebar ink along with its surface so old
    // dark/light text cannot survive a full application repolish.
    const auto group=w->palette().currentColorGroup();
    const auto ink=local.color(group,QPalette::Text).name(QColor::HexRgb);
    const auto disabled=local.color(QPalette::Disabled,QPalette::Text).name(QColor::HexRgb);
    sheet+=selector+"{color:"+ink+";}"+selector+":disabled{color:"+disabled+";}";
   }
   if(w==navigationToolbar||w==tabStrip){
    const auto group=w->palette().currentColorGroup();const auto ink=native.color(group,QPalette::WindowText);
    const auto hover=surfaceMix(color,ink,.09).name(QColor::HexRgb),pressed=surfaceMix(color,ink,.17).name(QColor::HexRgb);
    const auto edge=surfaceMix(color,ink,.16).name(QColor::HexRgb),accent=native.color(group,QPalette::Highlight).name(QColor::HexRgb);
    const auto buttons=selector+(w==navigationToolbar?" > QToolButton":" QToolButton");
    sheet+=selector+"{border-bottom:1px solid "+edge+";}"+buttons+"{background:transparent;border:1px solid transparent;border-radius:0;}"+
      buttons+":hover{background:"+hover+";}"+buttons+":pressed{background:"+pressed+";}"+buttons+":focus{border-color:"+accent+";}";
    if(w==tabStrip)sheet+=selector+" QTabBar::tab:hover:!selected{background:"+hover+";}";
   }
   if(w->styleSheet()!=sheet)w->setStyleSheet(sheet);
   // A stylesheet repolish restores its saved pre-polish palette. Publish
   // the newly resolved roles afterwards, including inactive/disabled ink.
   if(w==side&&w->palette()!=resolved)w->setPalette(resolved);
  };
  apply(navigationToolbar,chrome,"QToolBar#navigationToolbar",QPalette::Button);
  apply(tabStrip,chrome,"QWidget#tabStrip",QPalette::Window);
  apply(side,places,"QTreeWidget#placesSidebar",QPalette::Window);
  if(side){
   const auto resolved=places.resolve(native);
   if(side->viewport()->palette()!=resolved)side->viewport()->setPalette(resolved);
   side->viewport()->setAutoFillBackground(true);
  }
 }

 void refreshTrashTool(){
  if(!emptyTrashAction)return;
  const bool inTrash=!activeUsage()&&path==trashPath;
  emptyTrashAction->setVisible(inTrash);
  emptyTrashAction->setEnabled(inTrash&&trashFull&&stableRows());
 }
 void refreshUsageTool(){
  if(!diskUsageAction)return;
  const bool browsing=activeUsage()!=nullptr;
  const auto iconName=browsing?QStringLiteral("folder-open"):QStringLiteral("view-statistics");
  if(diskUsageAction->property("myfmIconName").toString()!=iconName)
   liveActionIcon(diskUsageAction,iconName,browsing?QStyle::SP_DirOpenIcon:QStyle::SP_DriveHDIcon);
  const auto label=browsing?QStringLiteral("Open Folder in New Tab"):QStringLiteral("Live Disk Usage");
  const auto tooltip=browsing&&path.isEmpty()?QStringLiteral("Open Home in new file manager tab (Ctrl+Shift+U)"):
      browsing?QStringLiteral("Open current folder in new file manager tab (Ctrl+Shift+U)"):QStringLiteral("Live Disk Usage (Ctrl+Shift+U)");
  if(diskUsageAction->text()!=label)diskUsageAction->setText(label);
  if(diskUsageAction->toolTip()!=tooltip)diskUsageAction->setToolTip(tooltip);
 }
 void refreshTheme(){
  if(!visualExposed){themeDirty=true;return;}themeDirty=false;watchThemeConfig();applySystemTheme();
  // Qt's stylesheet engine retains resolved palette() brushes until repolish.
  // Reapply unchanged rules only for an actual application palette transition,
  // or font transition, not each theme notification; the platform owns both.
  if(polishedPalette!=qApp->palette()||polishedFont!=qApp->font()){polishedPalette=qApp->palette();polishedFont=qApp->font();qApp->setStyleSheet(qApp->styleSheet());}
  // Native QTipLabel receives its class palette after the app's remaining
  // stylesheet has been repolished, never a conflicting QToolTip selector.
  refreshTooltipPalette();
  refreshNavigationChrome();refreshSidebarIcons();updateChromeMetrics();
  // Persistent toolbar/menu actions and existing tab icons must follow
  // the new icon theme too; transient menus already resolve on opening.
  for(auto*action:findChildren<QAction*>()){
   const auto name=action->property("myfmIconName").toString();
   if(!name.isEmpty())liveActionIcon(action,name,action->property("myfmIconFallback").toInt());
  }
  if(navigationMenu)navigationMenu->setIcon(compactIcon("view-more",compactIcon("overflow-menu",compactIcon("application-menu"))));
  if(newTabButton)newTabButton->setIcon(themed("list-add"));
  if(operationTaskPanel)operationTaskPanel->refreshTheme(navigationToolbar->iconSize());
  if(tabs)for(int i=0;i<tabs->count()&&i<tabStates.size();++i){
   const auto&t=tabStates[i];
   tabs->setTabIcon(i,t.usage?themed("view-statistics"):t.path==trashPath?trashIcon():themed(QFileInfo(t.path).fileName()=="Downloads"?"folder-download":"folder"));
   if(auto*button=qobject_cast<QToolButton*>(tabs->tabButton(i,QTabBar::RightSide)))button->setIcon(compactIcon("window-close",style()->standardIcon(QStyle::SP_TitleBarCloseButton)));
  }
  if(grid)grid->viewport()->update();if(list)list->viewport()->update();
 }
 void syncExposure(){
  if(shuttingDown)return;auto*handle=windowHandle();
  if(handle!=exposureWindow.data()){if(exposureWindow)exposureWindow->removeEventFilter(this);nativeDestinationGesture=false;clearDestinationDropFeedback();exposureWindow=handle;if(handle)handle->installEventFilter(this);}
  const bool exposed=isVisible()&&!isMinimized()&&(!handle||handle->isExposed());
  if(exposed==visualExposed)return;visualExposed=exposed;++exposureEpoch;
  model.setExposed(exposed);if(gridDelegate)gridDelegate->setExposed(exposed);if(list)static_cast<TrashDelegate*>(list->itemDelegate())->setExposed(exposed);
  for(auto&t:tabStates)if(t.usage)t.usage->setWindowExposed(exposed);
  if(!exposed){
   nativeDestinationGesture=false;clearDestinationDropFeedback();cancelArchiveDrag();hideHover();gridLayoutTimer.stop();if(debounce.isActive())markDirectoryDirty();debounce.stop();
   if(deviceDelay.isActive()||deviceQueries){devicesDirty=true;detectDevicesDirty=true;}if(usageDelay.isActive())devicesDirty=true;
   if(trashIconDelay.isActive()||trashQueries)trashIconDirty=true;if(themeDelay.isActive())themeDirty=true;
   deviceDelay.stop();usageDelay.stop();trashIconDelay.stop();themeDelay.stop();return;
  }
  updateChromeMetrics();refreshDeferredDirectory();if(layoutDirty)queueGridLayout();
  bool device=std::exchange(devicesDirty,false);const bool detect=std::exchange(detectDevicesDirty,false);
  if(themeDirty)refreshTheme();if(device)devices(detect);
  if(trashIconDirty){trashIconDirty=false;updateTrashIcon();}
  if(view)view->viewport()->update();
  if(!deferredError.isEmpty()){const auto error=std::exchange(deferredError,QString());showOperationError(error);}
  if(deferredTrashPreview){auto request=std::move(*deferredTrashPreview);deferredTrashPreview.reset();if(stableRows()&&path==request.source&&generation==request.generation)requestTrashPreview(request.root,request.relative,request.name,request.symlink);}
 }
 void openWindow(const QString&target){if(!target.isEmpty()&&!target.startsWith("mtp:/"))QProcess::startDetached(QCoreApplication::applicationFilePath(),{target});}
 void loadPropertiesAssociation(const QString&target,QPointer<FilePropertiesDialog> guard){
  if(shuttingDown||!guard||!guard->acceptsUpdates()||!guard->regularFile())return;
  guard->associationLoading();
  auto*w=new QFutureWatcher<DesktopApps::Association>(this);
  connect(w,&QFutureWatcher<DesktopApps::Association>::finished,this,[this,guard,w]{
   const auto result=w->result();w->deleteLater();
   if(!shuttingDown&&guard&&guard->acceptsUpdates())guard->setAssociation(result.type,result.name,result.error);
  });
  // MIME detection and the desktop application registry can perform I/O.
  // Keep the widget and its lifetime separate from that background work.
  w->setFuture(QtConcurrent::run([target]{return DesktopApps::association(target);}));
 }
 void showProperties(const QString&target){
  if(!target.startsWith('/'))return;
  job({"properties",target},[this,target](QByteArray bytes){
   if(shuttingDown)return;
   auto snapshot=QJsonDocument::fromJson(bytes).object();if(snapshot.isEmpty()){showOperationError("Could not read file properties");return;}
   auto*d=new FilePropertiesDialog(target,snapshot,this);QPointer<FilePropertiesDialog> guard(d);
   d->changeDefault=[this,target,guard](QString type){
    if(shuttingDown||!guard||!guard->acceptsUpdates()||type.isEmpty())return;
    openWith(QStringList{target},type,[this,target,guard]{loadPropertiesAssociation(target,guard);});
   };
   d->change=[this,target,guard](QString field,QString value,QJsonObject expected){
    if(!guard||shuttingDown)return;
    QStringList args{"properties-change",target};for(auto key:{"dev","ino","mode","uid","gid","ctime_ns","links","birth_ns"})args<<expected[key].toString();args<<field<<value;
    auto*p=new QProcess(this);const auto task=operationTasks.begin(operationTitle("properties-change"),target,1,tr("items"));
    connect(p,&QProcess::finished,this,[this,target,guard,p,task](int code,QProcess::ExitStatus exit){
     auto out=p->readAllStandardOutput();auto error=QString::fromUtf8(p->readAllStandardError()).trimmed();p->deleteLater();
     if(shuttingDown)return;
     const bool completed=!code&&exit==QProcess::NormalExit;
     const auto result=completed?QJsonDocument::fromJson(out).object():QJsonObject{};
     const bool success=completed&&!result.isEmpty();
     if(completed&&!success)error=tr("Properties response was invalid; reopen the dialog");
     operationTasks.finish(task,success,error);
     auto parent=QFileInfo(target).absolutePath();invalidate(parent);if(path==parent)refresh();
     if(!guard||!guard->acceptsUpdates())return;
     if(!success){guard->fail(error);return;}
     guard->setSnapshot(result);
     if(result["kind"].toString()=="Folder")guard->startContents(usageSession);
    });
    connect(p,&QProcess::errorOccurred,this,[this,guard,p,task](QProcess::ProcessError e){if(e==QProcess::FailedToStart){if(!shuttingDown){const auto error=p->errorString();operationTasks.finish(task,false,error);if(guard)guard->fail(error);}p->deleteLater();}});
    p->start(core,args);
   };
   fitNaturalDialog(d,this,72,22);d->show();
   if(snapshot["kind"].toString()=="Folder")d->startContents(usageSession);
   else if(d->regularFile())loadPropertiesAssociation(target,guard);
  });
 }
 struct VirtualSummaryRequest{
  QStringList args;
  QList<QPointer<FilePropertiesDialog>> observers;
  QByteArray pending;
  QJsonObject progress,result;
  bool invalid=false;
 };
 QHash<QProcess*,VirtualSummaryRequest> virtualSummaries;
 static bool virtualSummaryRecord(const QJsonObject&o,const QJsonObject&previous,bool trash,bool final){
  if(o["version"].toInt()!=1||!o["complete"].isBool()||(!final&&o["complete"].toBool()))return false;
  auto size=[&](const char*key){bool ok=false,oldOk=false;const auto text=o[key].toString();const auto n=text.toULongLong(&ok),old=previous[key].toString().toULongLong(&oldOk);return ok&&QString::number(n)==text&&(!oldOk||n>=old);};
  auto count=[&](const char*key){const auto n=o[key].toInteger(-1),old=previous[key].toInteger(-1);return n>=0&&n>=old;};
  if(!size("apparent")||!count("items"))return false;
  if(trash)return size("allocated")&&count("errors")&&o["limited"].isBool()&&
    (!previous["limited"].toBool()||o["limited"].toBool())&&
    (!final||o["complete"].toBool()==(o["errors"].toInteger()==0&&!o["limited"].toBool()));
  return count("unknown")&&count("skipped")&&o["unknown"].toInteger()<=o["items"].toInteger()&&
    (!final||o["complete"].toBool()==(o["unknown"].toInteger()==0&&o["skipped"].toInteger()==0));
 }
 void notifyVirtualProgress(QList<QPointer<FilePropertiesDialog>> observers,bool trash,QJsonObject progress){
  if(shuttingDown||progress.isEmpty())return;
  for(const auto&observer:observers)if(observer&&observer->acceptsUpdates()){
   if(trash)observer->trashContentsResult(progress,{},true);
   else observer->archiveContentsResult(progress,{},true);
  }
 }
 void readVirtualSummary(QProcess*p){
  auto it=virtualSummaries.find(p);if(it==virtualSummaries.end())return;
  const bool trash=it->args.value(0)=="trash-folder-summary";
  const auto bytes=p->readAllStandardOutput();
  if(it->invalid)return;
  bool changed=false;
  // Keep only the incomplete line and last validated snapshot. Never retain
  // a history of progress or allocate one per observer.
  for(qsizetype offset=0;offset<bytes.size();){
   const auto newline=bytes.indexOf('\n',offset),end=newline<0?bytes.size():newline;
   if(end-offset>4096-it->pending.size()){it->invalid=true;break;}
   it->pending.append(bytes.constData()+offset,end-offset);
   if(newline<0)break;
   QJsonParseError parseError;const auto object=QJsonDocument::fromJson(it->pending,&parseError).object();
   it->pending.clear();offset=end+1;
   const auto kind=object["type"].toString();const bool final=kind=="result";
   if(parseError.error!=QJsonParseError::NoError||!it->result.isEmpty()||
      (!final&&kind!="progress")||!virtualSummaryRecord(object,it->progress,trash,final)){it->invalid=true;break;}
   if(final)it->result=object;else{it->progress=object;changed=true;}
  }
  if(it->invalid){if(p->state()!=QProcess::NotRunning)p->kill();return;}
  if(changed)notifyVirtualProgress(it->observers,trash,it->progress);
 }
 void finishVirtualSummary(QProcess*p,QString error){
  readVirtualSummary(p);
  auto it=virtualSummaries.find(p);if(it==virtualSummaries.end())return;
  const bool trash=it->args.value(0)=="trash-folder-summary";
  if(it->invalid||(!it->pending.isEmpty()&&error.isEmpty())||(error.isEmpty()&&it->result.isEmpty()))
   error=QStringLiteral("Invalid contents response");
  const auto result=error.isEmpty()?it->result:QJsonObject();
  const auto observers=std::move(it->observers);virtualSummaries.erase(it);
  p->disconnect(this);p->deleteLater();
  if(shuttingDown)return;
  for(const auto&observer:observers)if(observer&&observer->acceptsUpdates()){
   if(trash)observer->trashContentsResult(result,error);
   else observer->archiveContentsResult(result,error);
  }
 }
 void detachVirtualSummary(QProcess*p,FilePropertiesDialog*d){
  auto it=virtualSummaries.find(p);if(it==virtualSummaries.end())return;
  it->observers.removeIf([d](const auto&observer){return !observer||observer.data()==d;});
  // A cancelled read-only worker stays counted until its terminal event.
  if(it->observers.isEmpty())p->kill();
 }
 void startVirtualSummary(FilePropertiesDialog*d,const QStringList&args){
  if(shuttingDown||!d||!d->acceptsUpdates())return;
  const bool trash=args.value(0)=="trash-folder-summary";
  if(trash)d->trashContentsLoading();else d->archiveContentsLoading();
  auto error=[d,trash](const QString&message){
   if(trash)d->trashContentsResult({},message);else d->archiveContentsResult({},message);
  };
  const bool valid=trash?(args.size()==6&&args[1].startsWith('/')&&!args[2].isEmpty()&&!args[4].isEmpty()&&!args[5].isEmpty()):
                         (args.size()==3&&args[0]=="archive-folder-summary"&&!args[1].isEmpty()&&!args[2].isEmpty());
  if(!valid){error(trash?QStringLiteral("Trash listing changed; reopen it"):QStringLiteral("Archive listing changed; reopen it"));return;}
  QProcess*p=nullptr;
  for(auto it=virtualSummaries.begin();it!=virtualSummaries.end();++it)
   if(it->args==args&&!it->invalid&&!it->observers.isEmpty()){p=it.key();break;}
  if(p&&virtualSummaries.constFind(p)->observers.size()>=32){error(QStringLiteral("Too many open Properties dialogs"));return;}
  const bool fresh=!p;
  if(fresh){
   if(virtualSummaries.size()>=4){error(QStringLiteral("Too many contents scans; close another Properties dialog"));return;}
   p=new QProcess(this);p->setObjectName(trash?"trashContentsWorker":"archiveContentsWorker");
   virtualSummaries.insert(p,{args,{}});
   connect(p,&QProcess::readyReadStandardOutput,this,[this,p]{readVirtualSummary(p);});
   connect(p,&QProcess::started,this,[this,p]{auto it=virtualSummaries.constFind(p);if(it==virtualSummaries.cend()||it->observers.isEmpty())p->kill();});
   connect(p,&QProcess::finished,this,[this,p](int code,QProcess::ExitStatus exit){
    const auto error=(code||exit!=QProcess::NormalExit)?QString::fromUtf8(p->readAllStandardError()).trimmed():QString();
    finishVirtualSummary(p,code||exit!=QProcess::NormalExit?(error.isEmpty()?QStringLiteral("Contents scan ended"):error):QString());
   });
   connect(p,&QProcess::errorOccurred,this,[this,p](QProcess::ProcessError e){if(e==QProcess::FailedToStart)finishVirtualSummary(p,p->errorString());});
  }
  virtualSummaries[p].observers.append(QPointer<FilePropertiesDialog>(d));
  QPointer<QProcess> worker(p);
  connect(d,&QDialog::finished,this,[this,worker,d]{if(!shuttingDown&&worker)detachVirtualSummary(worker,d);});
  connect(d,&QObject::destroyed,this,[this,worker,d]{if(!shuttingDown&&worker)detachVirtualSummary(worker,d);});
  if(fresh){auto execution=args;execution[0]+="-progress";p->start(core,execution);}
  else notifyVirtualProgress({QPointer<FilePropertiesDialog>(d)},trash,virtualSummaries[p].progress);
 }
 QString selectedTrashLeafReceipt(int row)const{
  if(trashReceiptGeneration!=generation||trashReceiptPath!=path||!trashBrowsePath(path)||!model.safe(row)||!model.dir(row)||model.symlink(row))return {};
  const auto id=model.object(row);if(!id)return {};
  const auto offset=qsizetype(id-1);if(offset>trashListingReceipts.size()-2)return {};
  const auto n=qFromLittleEndian<quint16>(trashListingReceipts.constData()+offset);
  if(!n||n>256||n>trashListingReceipts.size()-offset-2)return {};
  const auto value=trashListingReceipts.mid(offset+2,n);
  for(const auto ch:value)if(ch!=':'&&ch!='-'&&(ch<'0'||ch>'9'))return {};
  if(value.count(':')!=5)return {};
  return QString::fromLatin1(value);
 }
 // Read-only Properties uses the current persistent MTP session, not
 // another USB worker. A single native walk yields between directories;
 // same-receipt observers share progress, pending selections are bounded.
 struct MtpFolderSummary{
  QString uri,route,session,token;
  quint64 listing=0;
  QList<QPointer<FilePropertiesDialog>> observers;
  QJsonObject last;
  bool inFlight=false;
 };
 QList<std::shared_ptr<MtpFolderSummary>> mtpSummaries;
 bool mtpSummaryScheduled=false;
 void scheduleMtpSummary(){
  if(shuttingDown||mtpSummaryScheduled||mtpSummaries.isEmpty())return;
  mtpSummaryScheduled=true;
  QTimer::singleShot(0,this,[this]{mtpSummaryScheduled=false;driveMtpSummary();});
 }
 static QString mtpSummaryToken(const QJsonObject&o){
  const auto token=o["token"].toString();bool ok=false;const auto n=token.toULongLong(&ok);
  return ok&&n&&QString::number(n)==token?token:QString();
 }
 static bool mtpSummaryRecord(const QJsonObject&o,const MtpFolderSummary&work){
  const auto token=mtpSummaryToken(o);
  if(o["version"].toInt()!=1||token.isEmpty()||(!work.token.isEmpty()&&token!=work.token))return false;
  const auto bytes=o["apparent"].toString();bool ok=false,oldOk=false;
  const auto n=bytes.toULongLong(&ok),old=work.last["apparent"].toString().toULongLong(&oldOk);
  if(!ok||QString::number(n)!=bytes||(oldOk&&n<old))return false;
  const auto items=o["items"].toInteger(-1),unknown=o["unknown"].toInteger(-1),skipped=o["skipped"].toInteger(-1);
  if(items<0||items>100000||unknown<0||unknown>items||skipped<0||skipped>200000||
     items<work.last["items"].toInteger(-1)||unknown<work.last["unknown"].toInteger(-1)||skipped<work.last["skipped"].toInteger(-1)||
     !o["done"].isBool()||!o["complete"].isBool()||!o["limited"].isBool()||
     (work.last["limited"].toBool()&&!o["limited"].toBool()))return false;
  const bool done=o["done"].toBool(),limited=o["limited"].toBool();
  if(o["complete"].toBool()!=(done&&!unknown&&!skipped&&!limited))return false;
  return !work.token.isEmpty()||(!done&&!limited&&!items&&!unknown&&!skipped&&!n);
 }
 void failMtpSummary(const std::shared_ptr<MtpFolderSummary>&work,QString error){
  for(const auto&dialog:work->observers)if(dialog&&dialog->acceptsUpdates())dialog->virtualContentsUnavailable(error);
  work->observers.clear();scheduleMtpSummary();
 }
 void retireMtpSummary(const std::shared_ptr<MtpFolderSummary>&work){
  if(!mtpSummaries.isEmpty()&&mtpSummaries.first()==work)mtpSummaries.removeFirst();
  scheduleMtpSummary();
 }
 void driveMtpSummary(){
  if(shuttingDown)return;
  while(!mtpSummaries.isEmpty()){
   const auto work=mtpSummaries.first();
   if(work->inFlight)return;
   work->observers.removeIf([](const auto&d){return !d||!d->acceptsUpdates();});
   if(!mtp||work->session!=mtp->token()){
    failMtpSummary(work,QStringLiteral("Device session changed; reopen Properties for the current folder"));
    mtpSummaries.removeFirst();continue;
   }
   if(work->observers.isEmpty()&&work->token.isEmpty()){mtpSummaries.removeFirst();continue;}
   // Never displace a foreground scan/transfer or deferred ticket release.
   // MtpSession wakes this event-driven scheduler again when truly idle.
   if(mtpBusy||!mtp->metadataAvailable())return;
   if(work->observers.isEmpty()){
    // Popup closure only cancels future read-only requests. Retire the
    // native metadata state normally, never terminate the shared worker.
    work->inFlight=true;
    auto done=[this,work]{work->inFlight=false;retireMtpSummary(work);};
    mtp->request("properties-drop",work->uri,{},[done](QByteArray){done();},[done](QString){done();},work->token);
    return;
   }
   if(work->token.isEmpty()&&(!work->listing||mtp->listingReceipt(work->route)!=work->listing)){
    failMtpSummary(work,QStringLiteral("Device folder selection changed before calculation started; reopen Properties"));
    mtpSummaries.removeFirst();continue;
   }
   if(work->token.isEmpty())for(const auto&dialog:work->observers)if(dialog&&dialog->acceptsUpdates())dialog->mtpContentsLoading();
   work->inFlight=true;
   const auto op=work->token.isEmpty()?QStringLiteral("properties-begin"):QStringLiteral("properties-step");
   mtp->request(op,work->uri,{},[this,work](QByteArray data){
    work->inFlight=false;
    if(shuttingDown||mtpSummaries.isEmpty()||mtpSummaries.first()!=work)return;
    const auto value=QJsonDocument::fromJson(data).object();
    if(!mtpSummaryRecord(value,*work)){
     // A canonical token from Begin permits cleanup even if its accounting
     // record was malformed. An arbitrary token cannot drop another walk.
     if(work->token.isEmpty())work->token=mtpSummaryToken(value);
     failMtpSummary(work,QStringLiteral("Invalid device contents response"));return;
    }
    work->token=mtpSummaryToken(value);work->last=value;
    for(const auto&dialog:work->observers)if(dialog&&dialog->acceptsUpdates())dialog->mtpContentsResult(value);
    if(value["done"].toBool())retireMtpSummary(work);else scheduleMtpSummary();
   },[this,work](QString error){
    work->inFlight=false;
    if(shuttingDown||mtpSummaries.isEmpty()||mtpSummaries.first()!=work)return;
    failMtpSummary(work,error.isEmpty()?QStringLiteral("Device contents calculation failed"):error);
   },work->token);
   return;
  }
 }
 void startMtpSummary(FilePropertiesDialog*d,QString uri,QString route,QString session,quint64 listing){
  if(!d)return;
  if(uri.isEmpty()||session.isEmpty()||!listing){
   d->virtualContentsUnavailable(QStringLiteral("Select a folder inside device storage to calculate its contents"));return;
  }
  std::shared_ptr<MtpFolderSummary> work;
  for(const auto&other:mtpSummaries)if(other->uri==uri&&other->route==route&&other->session==session&&other->listing==listing&&!other->observers.isEmpty()){work=other;break;}
  if(!work){
   if(mtpSummaries.size()>=8){d->virtualContentsUnavailable(QStringLiteral("Too many device contents calculations are open"));return;}
   work=std::make_shared<MtpFolderSummary>();work->uri=std::move(uri);work->route=std::move(route);work->session=std::move(session);work->listing=listing;
   mtpSummaries.append(work);
  }
  d->mtpContentsLoading(mtpSummaries.first()!=work);work->observers<<QPointer<FilePropertiesDialog>(d);
  if(!work->last.isEmpty())d->mtpContentsResult(work->last);
  const std::weak_ptr<MtpFolderSummary> weak=work;
  connect(d,&QDialog::finished,this,[this,weak,d](int){
   if(auto current=weak.lock())current->observers.removeIf([d](const auto&observer){return !observer||observer.data()==d;});
   scheduleMtpSummary();
  });
  connect(d,&QObject::destroyed,this,[this]{scheduleMtpSummary();});
  scheduleMtpSummary();
 }
 void showVirtualProperties(QModelIndex index){
  if(!stableRows()||activeUsage()||!view||!index.isValid()||index.model()!=view->model()||path.startsWith('/'))return;
  QJsonObject snapshot{{"virtual",true},{"editable",false}};QString name,location,reason,mtpSummaryUri,mtpSummaryRoute,mtpSummarySession;quint64 mtpSummaryListing=0;QStringList summaryArgs;bool folder=false,link=false;
  if(path==trashPath){
   const auto row=trashModel.index(index.row(),0);name=row.data().toString();location=row.data(TrashOriginalRole).toString();
   folder=row.data(TrashFolderRole).toBool();link=row.data(TrashSymlinkRole).toBool();
   if(folder&&!link){
    const auto stored=row.data(TrashPathRole).toString(),identity=row.data(TrashIdentityRole).toString(),info=row.data(TrashInfoIdentityRole).toString();
    // At the Trash root the selected leaf and admitted root are one inode.
    // Use exactly the receipt from this displayed row, never a fresh path.
    summaryArgs={"trash-folder-summary",stored,identity,QString(),identity,info};
   }
   if(!folder){bool ok=false;const auto bytes=trashModel.index(index.row(),3).data(TrashSortRole).toULongLong(&ok);if(ok)snapshot.insert("size",QString::number(bytes));}
   snapshot.insert("deletedDisplay",trashModel.index(index.row(),2).data(Qt::DisplayRole).toString());
   reason=QStringLiteral("Trash metadata is read-only here. Restore the entry before changing its access permissions.");
  }else{
   if(view!=grid||!model.safe(index.row()))return;const auto r=index.row();name=model.file(r);location=locationDisplay(path);folder=model.dir(r);link=model.symlink(r);
   if(path.startsWith("mtp:/")){if(!mtpListed()||!model.object(r))return;reason=QStringLiteral("The device exposes file metadata, not POSIX ownership or mode bits. Permissions cannot be edited through MTP.");if(!folder&&mtpKnownSize(model.fileSize(r)))snapshot.insert("size",QString::number(model.fileSize(r)));
    if(folder){mtpSummaryUri=mtpObjectUri(r);mtpSummaryRoute=path;mtpSummarySession=mtp->token();mtpSummaryListing=mtp->listingReceipt(path);}}
   else if(archivePath(path)){reason=QStringLiteral("Archive contents are read-only here. Extract a file before changing its local permissions.");if(!folder)snapshot.insert("size",QString::number(model.fileSize(r)));}
   else if(trashBrowsePath(path)){reason=QStringLiteral("Trash contents are read-only here. Restore or copy the entry to a local folder before changing permissions.");if(!folder)snapshot.insert("size",QString::number(model.fileSize(r)));
    else if(!link){const auto leaf=selectedTrashLeafReceipt(r);auto target=trashTarget(trashBrowseChild(path,name));
     if(target&&!leaf.isEmpty()&&!target->root.infoIdentity.isEmpty())summaryArgs={"trash-folder-summary",target->root.stored,target->root.identity,target->relative,leaf,target->root.infoIdentity};}
   }
   else return;
   if(model.fileTime(r)>0)snapshot.insert("modifiedDisplay",model.index(r,2).data(Qt::DisplayRole).toString());
  }
  if(name.isEmpty())return;snapshot.insert("name",name);snapshot.insert("location",location);snapshot.insert("kind",link?"Symbolic link":folder?"Folder":"File");snapshot.insert("readonlyReason",reason);
  auto*d=new FilePropertiesDialog(name,snapshot,this);fitNaturalDialog(d,this,72,22);d->show();
  if(folder&&!link){
   if(!mtpSummaryRoute.isEmpty())startMtpSummary(d,mtpSummaryUri,mtpSummaryRoute,mtpSummarySession,mtpSummaryListing);
   else if(archivePath(path))startVirtualSummary(d,{"archive-folder-summary",archiveChild(path,name),archiveListingPath==path?archiveListingIdentity:QString()});
   else if(path==trashPath)startVirtualSummary(d,summaryArgs);
   else if(trashBrowsePath(path)){if(summaryArgs.isEmpty())d->virtualContentsUnavailable(QStringLiteral("Nested Trash folder contents unavailable: no exact selected listing receipt"));else startVirtualSummary(d,summaryArgs);}

  }
 }
 void activateSidebarEntry(QTreeWidgetItem*item){
  if(shuttingDown||!item||item->isDisabled()||!(item->flags()&Qt::ItemIsSelectable))return;
  const auto place=item->data(0,Qt::UserRole).toString(),device=item->data(0,Qt::UserRole+1).toString();
  if(!place.isEmpty()){navigate(place);return;}
  if(device.isEmpty()||pendingSidebarMounts.contains(device))return;
  const auto owner=activeTabIdentity(),requestGeneration=generation;const auto origin=path;pendingSidebarMounts.insert(device);
  job({"mount",device},[this,device,owner,requestGeneration,origin](QByteArray bytes){
   pendingSidebarMounts.remove(device);devices();if(shuttingDown||activeTabIdentity()!=owner||generation!=requestGeneration||path!=origin)return;
   const auto line=QString::fromUtf8(bytes).trimmed();const auto at=line.indexOf(" at ");if(at<0)return;auto destination=line.mid(at+4);if(destination.endsWith('.'))destination.chop(1);if(destination.startsWith('/'))navigate(destination);
  },false,[this,device]{pendingSidebarMounts.remove(device);});
 }
 void showSidebarMenu(QPoint point){
  auto*item=side->itemAt(point);if(!item)return;
  QMenu menu(this);menu.setObjectName("placesContextMenu");
  auto add=[&](QString label,QString icon,auto fn){auto*a=menu.addAction(compactIcon(icon,style()->standardIcon(QStyle::SP_FileIcon)),label);a->setIconVisibleInMenu(true);connect(a,&QAction::triggered,this,fn);return a;};
  const auto target=item->data(0,Qt::UserRole).toString();
  const auto device=item->data(0,Qt::UserRole+1).toString();
  const bool custom=item->data(0,Qt::UserRole+10).toBool();
  if(!item->parent()&&target.isEmpty()&&device.isEmpty()){
   if(item==side->topLevelItem(0)||(item==side->topLevelItem(1))){
    auto*a=add("Add Current Folder to Places","bookmark-new",[this]{bookmark(path);});
    bool already=false;for(QTreeWidgetItemIterator it(side);*it;++it)if((*it)->data(0,Qt::UserRole).toString()==path){already=true;break;}
    a->setEnabled(path.startsWith('/')&&!already);
   }else return;
  }else{
   const bool physical=!device.isEmpty(),mounted=!target.isEmpty(),protectedDevice=item->data(0,Qt::UserRole+2).toBool();
   add("Open in Current Tab","document-open-folder",[this,target]{navigate(target);})->setEnabled(mounted);
   add("Open in New Tab","tab-new",[this,target]{addTab(target);})->setEnabled(mounted);
   if(!target.startsWith("mtp:/"))add("Open in New Window","window-new",[this,target]{openWindow(target);})->setEnabled(mounted);
   if(physical||target.startsWith('/')){
    menu.addSeparator();
    add("Live Disk Usage","view-statistics",[this,target,physical]{openUsage(target,physical);})->setEnabled(mounted);
    if(physical){
     const auto label=item->text(0),size=item->data(0,Qt::UserRole+16).toString(),fs=item->data(0,Qt::UserRole+17).toString();
     const auto total=item->data(0,Qt::UserRole+3).toULongLong(),available=item->data(0,Qt::UserRole+5).toULongLong();
     add("Properties","document-properties",[this,label,device,target,size,fs,total,available]{
      deviceDetails(this,label,device,fs,size,target,total,available);
     });
    }else add("Properties","document-properties",[this,target]{showProperties(target);});
    if(mounted)add("Copy Location","edit-copy",[target]{QApplication::clipboard()->setText(target);});
   }
   if(physical){
    menu.addSeparator();
    const QString op=mounted?QStringLiteral("unmount"):QStringLiteral("mount");
    auto*a=add(mounted?"Unmount":"Mount",mounted?"media-eject":"media-mount",[this,op,device]{job({op,device},[this](auto){devices();});});
    a->setEnabled(!protectedDevice);
    const auto kind=item->data(0,Qt::UserRole+14).toString();
    if(!kind.isEmpty()){auto*remove=add("Eject","media-eject",[this,device]{job({"eject",device},[this](auto){devices();});});remove->setEnabled(!protectedDevice&&!mounted&&item->data(0,Qt::UserRole+15).toBool());}
   }
   if(target==trashPath){
    menu.addSeparator();auto*a=add("Empty Trash",trashIconName(trashFull),[this]{emptyTrashConfirmed();});a->setEnabled(trashFull);
   }
   if(custom){menu.addSeparator();add("Remove from Places","edit-delete",[this,target]{QSettings settings("ItsMeSamey","myfm");auto paths=settings.value("bookmarks").toStringList();paths.removeAll(target);settings.setValue("bookmarks",paths);auto*group=side->topLevelItem(1);for(int i=0;i<group->childCount();++i)if(group->child(i)->data(0,Qt::UserRole).toString()==target){delete group->takeChild(i);break;}if(group->childCount()==0)group->setHidden(true);});}
  }
  if(!menu.actions().isEmpty())menu.exec(side->viewport()->mapToGlobal(point));
 }
 void cancelLocationEdit(bool focusView=false){if(!location||location->currentWidget()!=address)return;address->setText(locationDisplay(path));location->setCurrentWidget(crumbs);if(focusView&&view)view->setFocus();}
 void hideHover(){if(hoverInfo)hoverInfo->hide();}
 void showHover(const QModelIndex&i){if(!hoverInfo||!i.isValid()||view!=grid){hideHover();return;}auto name=i.data().toString();QString text;if(model.dir(i.row()))text=QStringLiteral("Folder");else{QMimeDatabase mime;text=mime.mimeTypeForFile(name,QMimeDatabase::MatchExtension).comment();auto bytes=model.index(i.row(),1).data().toString();if(!bytes.isEmpty())text+=QStringLiteral(", ")+bytes;}if(!text.isEmpty())name+=QStringLiteral(" (")+text+")";const int width=grid->viewport()->width();if(width<=0){hideHover();return;}hoverInfo->setText(name);hoverInfo->setAccessibleName(name);hoverInfo->setMaximumWidth(width);hoverInfo->adjustSize();hoverInfo->move(0,qMax(0,grid->viewport()->height()-hoverInfo->height()));hoverInfo->raise();hoverInfo->show();}

 static constexpr int SidebarIconRole=Qt::UserRole+12;
 void setSidebarIcon(QTreeWidgetItem*item,const QString&name,const QIcon&fallback={}){
  item->setData(0,SidebarIconRole,name);item->setIcon(0,compactIcon(name,fallback));
 }
 void refreshSidebarIcons(){for(QTreeWidgetItemIterator it(side);*it;++it){auto*item=*it;const auto name=item->data(0,SidebarIconRole).toString();if(!name.isEmpty()){const auto fallback=name.startsWith("user-trash")?QStyle::SP_TrashIcon:name.startsWith("drive-")||name=="smartphone"?QStyle::SP_DriveHDIcon:name=="go-home"?QStyle::SP_DirHomeIcon:QStyle::SP_DirIcon;item->setIcon(0,compactIcon(name,style()->standardIcon(fallback)));}}}
 QIcon trashIcon()const{return compactIcon(trashIconName(trashFull),style()->standardIcon(QStyle::SP_TrashIcon));}
 void updateTrashIcon(){if(!visualExposed){trashIconDirty=true;return;}const auto id=++trashIconGeneration,epoch=exposureEpoch;++trashQueries;job({"trash-state"},[this,id,epoch](QByteArray b){--trashQueries;if(!visualExposed){trashIconDirty=true;return;}if(id!=trashIconGeneration||epoch!=exposureEpoch)return;auto state=QJsonDocument::fromJson(b).object();if(state.isEmpty())return;trashFull=state["full"].toBool();refreshTrashTool();const auto icon=trashIcon();for(QTreeWidgetItemIterator it(side);*it;++it)if((*it)->data(0,Qt::UserRole).toString()==trashPath)setSidebarIcon(*it,trashIconName(trashFull),icon);for(int i=0;i<tabs->count();++i)if(tabs->tabToolTip(i)==trashPath||i<tabStates.size()&&tabStates[i].path==trashPath)tabs->setTabIcon(i,icon);QStringList paths;for(auto v:state["watch"].toArray())paths<<v.toString();const auto old=trashWatcher.directories();for(const auto&dir:old)if(!paths.contains(dir))trashWatcher.removePath(dir);for(const auto&dir:paths)if(!old.contains(dir))trashWatcher.addPath(dir);},true,[this]{--trashQueries;});}
 static QString operationTitle(const QString&op){
  if(op=="copy"||op=="archive-clipboard-copy"||op=="trash-clipboard-copy")return "Copy files";
  if(op=="move"||op=="trash-clipboard-move")return "Move files";
  if(op=="trash")return "Move to Trash";
  if(op=="trash-delete-checked")return "Delete from Trash";
  if(op=="delete"||op=="trash-delete"||op=="trash-empty")return "Delete files";
  if(op=="restore")return "Restore from Trash";
  if(op=="archive")return "Compress archive";
  if(op=="archive-extract"||op=="archive-extract-here")return "Extract archive";
  if(op=="archive-member")return "Extract archive member";
  if(op=="rename"||op=="rename-record")return "Rename";
  if(op=="mkdir")return "Create folder";
  if(op=="new-file")return "Create file";
  if(op=="properties-change")return "Change file properties";
  if(op=="folder-color")return "Change folder colour";
  if(op=="mount")return "Mount device";
  if(op=="unmount")return "Unmount device";
  if(op=="eject")return "Eject device";
  return {};
 }
 void showOperationError(QString error){
  if(shuttingDown)return;error=error.trimmed();
  if(error.isEmpty())error="Operation failed";
  status->setText(error);
  if(visualExposed)QToolTip::showText(mapToGlobal(QPoint(width()/2,32)),error.left(300),this);else deferredError=error.left(300);
 }
 void finishMtpProbe(QProcess*p){
  if(mtpProbe!=p)return;
  mtpProbe.clear();
  if(!mtpDetectPending)return;
  // Let other exact terminal callbacks first launch the foreground MTP
  // session. Discovery may not open a second worker behind that session.
  QTimer::singleShot(0,this,[this]{
   if(shuttingDown||!mtpDetectPending||mtpProbe||(mtp&&mtp->isOpen()))return;
   if(!visualExposed){devicesDirty=true;detectDevicesDirty=true;return;}
   requestMtpDiscovery(); // consume pending only when a later probe really starts
  });
 }
 void job(QStringList args,Callback done={},bool quiet=false,std::function<void()> failed={}){
  if(shuttingDown)return;const auto op=args.value(0);if((op=="mtp-get"||op=="mtp-put")&&mtp){mtp->request(op=="mtp-get"?"get":"put",args.value(1),args.value(2),std::move(done),[this,quiet,failed](QString error){if(!quiet)showOperationError(error);if(failed)failed();});return;}auto*p=new QProcess(this);if(op=="mtp-detect"){mtpProbe=p;mtpDetectPending=false;}const bool archiveWork=op=="archive-member"||op=="archive-extract"||op=="archive-extract-here"||op=="archive";
  const auto title=operationTitle(op);const auto task=title.isEmpty()?quint64(0):operationTasks.begin(title,args.value(1));
  auto cancelled=archiveWork?std::make_shared<bool>(false):std::shared_ptr<bool>{};
  // The native archive command installs a cooperative SIGTERM handler
  // before mutation, checks cancellation before publication, and reaps its
  // compression helper. Never forcibly kill an active archive operation.
  if(archiveWork&&task)operationTasks.setCancelHandler(task,[p=QPointer<QProcess>(p),cancelled]{
   if(!p||p->state()!=QProcess::Running)return false;*cancelled=true;p->terminate();return true;
  },QStringLiteral("Cancelling archive safely"));
  connect(p,&QProcess::finished,this,[=,this](int code,QProcess::ExitStatus st){
   if(shuttingDown)return;finishMtpProbe(p);
   const auto out=p->readAllStandardOutput(),err=p->readAllStandardError();
   const bool success=!code&&st==QProcess::NormalExit;
   const auto error=QString::fromUtf8(err);
   // An exact native cancellation report is acknowledged, not guessed from
   // a signal or a local click. A late commit is success; partial/uncertain
   // publication (including Extract and Trash) remains Failed with details.
   const bool cleanCancel=cancelled&&*cancelled&&code&&st==QProcess::NormalExit&&error.trimmed()==QStringLiteral("Archive operation cancelled");
   if(task){if(cleanCancel)operationTasks.acknowledgeCancellation(task);operationTasks.finish(task,success,error);}
   p->deleteLater();
   if(!success){if(!quiet&&!cleanCancel)showOperationError(error);if(failed)failed();return;}
   if(usageSession){if(op=="rename"||op=="rename-record"){usageSession->invalidate(args.value(1),true);usageSession->invalidate(args.value(2),true);}else if(op=="mkdir")usageSession->invalidate(args.value(1),true);else if(op=="copy"||op=="move"){if(op=="move")usageSession->invalidate(args.value(1),true);usageSession->invalidate(args.value(2),true);}}
   // If cancellation raced a successful temporary extraction for Open,
   // don't launch an application the user no longer wants. Other successful
   // archive publications still refresh the destination normally.
   if(done&&(!(cancelled&&*cancelled)||op!="archive-member"))done(out);
  });
  connect(p,&QProcess::errorOccurred,this,[=,this](QProcess::ProcessError e){
   if(shuttingDown)return;if(e==QProcess::FailedToStart){if(task)operationTasks.finish(task,false,p->errorString());finishMtpProbe(p);if(!quiet)showOperationError(p->errorString());if(failed)failed();p->deleteLater();}
  });p->start(core,args);
 }
 void cancelArchiveDrag(){if(archiveDrag){auto job=archiveDrag;archiveDrag.clear();job->cancel();}}
 void startFileDrag(){
  if(!stableRows()||!grid||view!=grid||!grid->heldDrag())return;
  hideHover();
  if(path.startsWith('/')){
   // Original files only: advertise Copy externally. The internal drop
   // receiver handles explicit Shift-move itself, never the drag result.
   std::unique_ptr<QMimeData> data(model.mimeData(grid->selectionModel()->selectedIndexes()));
   auto urls=data->urls();if(urls.size()!=grid->selectionModel()->selectedIndexes().size()){showOperationError("One or more filenames cannot be represented safely");return;}if(!urls.isEmpty()){
    const QPointer<Window> owner(this);grid->exportUrls(urls,false);
    // A local QDrag can consume its own terminal native event; the
    // owned gesture's return is also an exact end of destination feedback.
    if(owner)owner->clearDestinationDropFeedback();
   }
   return;
  }
  if(path.startsWith("mtp:/")){startMtpDrag();return;}
  if(trashBrowsePath(path)){startTrashDrag();return;}
  if(!archivePath(path))return;
  QList<ArchiveDragItem> items;
  QSet<QString> names;
  for(const auto&i:grid->selectionModel()->selectedIndexes()){
   if(i.column()!=0)continue;
   if(!model.safe(i.row())){showOperationError("One or more filenames cannot be represented safely");return;}
   auto name=model.file(i.row());if(name.isEmpty()||names.contains(name))continue;
   names.insert(name);items.append({archiveChild(path,name),name,model.dir(i.row())});
   if(items.size()>64){showOperationError("Select at most 64 archive items per drag");return;}
  }
  if(items.isEmpty())return;
  const auto archiveRows=archiveSelectionPayload();if(archiveRows.isEmpty())return;
  QHash<QString,QString> identities;
  for(const auto&row:archiveRows){const auto object=row.toObject();identities.insert(object["uri"].toString(),object["identity"].toString());}
  for(auto&item:items){item.identity=identities.value(item.uri);if(item.identity.isEmpty()){showOperationError("Archive selection changed");return;}}
  const auto archivePayload=QJsonDocument(archiveRows).toJson(QJsonDocument::Compact);
  auto owner=QPointer<Window>(this);auto source=QPointer<FileGrid>(grid);
  const auto original=path;const auto tab=activeTabIdentity(),admittedGeneration=generation;const auto gesture=grid->dragGesture();
  status->setText("Preparing archive items… keep holding to drag");
  archiveDrag=new ArchiveDragJob(core,std::move(items),archivePayload,
   [owner,source,original,tab,gesture,admittedGeneration]{return owner&&source&&owner->stableRows()&&owner->path==original&&owner->activeTabIdentity()==tab&&owner->generation==admittedGeneration&&owner->view==source.data()&&source->isVisible()&&owner->visualExposed&&source->heldDrag(gesture);},
   [owner,source,archivePayload,gesture](const QList<QUrl>&urls){if(!owner||!source||!source->heldDrag(gesture))return Qt::IgnoreAction;owner->archiveDrag.clear();owner->status->setText("Archive items ready to copy");const auto action=source->exportUrls(urls,true,archivePayload);return source&&source->archiveWasCopiedDirectly()?Qt::IgnoreAction:action;},
   [owner](QString error){if(owner){owner->archiveDrag.clear();owner->showOperationError(error);}});
  archiveDrag->start();
 }
 bool stableRows()const{
  if(shuttingDown)return false;if(activeUsage())return true;
  if((!unavailableDirectory.isEmpty()&&path==unavailableDirectory)||(!staleDirectoryIdentity.isEmpty()&&path==staleDirectoryIdentity))return false;
  const auto nav=activeTab>=0&&activeTab<tabStates.size()?tabStates[activeTab].mtpNav:nullptr;
  if(path.startsWith("mtp:/")&&nav&&nav->uri==path&&!nav->presented)return false;
  return !path.isEmpty()&&(pending.isEmpty()||pending==path);
 }
 UsagePanel*activeUsage()const{return activeTab>=0&&activeTab<tabStates.size()?tabStates[activeTab].usage.data():nullptr;}
 void saveTab(){
  if(activeTab<0||activeTab>=tabStates.size())return;auto&t=tabStates[activeTab];
  if(t.usage||!path.isEmpty()){const bool sameRoute=t.path==path;t.path=path;t.history=history;t.pos=pos;
   // A switch before the queued scroll/selection restore must not replace
   // this tab's saved view with the transient previous-tab geometry.
   const bool restoringView=pendingViewRestore&&pendingViewRestore->tab==t.identity&&pendingViewRestore->generation==generation&&pendingViewRestore->path==path;
   if(!restoringView&&!(restoringTab&&sameRoute&&!stableRows())){
    t.scroll=view?view->verticalScrollBar()->value():0;
    const bool picked=view&&view->currentIndex().isValid()&&view->selectionModel()->isSelected(view->currentIndex());
    t.selectedReceipt=picked&&!activeUsage()?historySelection(view->currentIndex()):HistorySelection{};
    // Legacy labels are only useful for local/session-restored views (and
    // ordinary disk usage). Virtual routes must retain exact receipts.
    t.selected=picked&&(path.startsWith('/')||activeUsage())?view->currentIndex().data().toString():QString();
   }
  }
  if(!t.usage){if(!pending.isEmpty()&&pending!=t.path)t.intent={pending,pendingRecord,pendingCursor};else t.intent={};}
 }
 void restoreTab(const TabState&state){
  history=state.history;pos=state.pos;restoringTab=true;path.clear();pending.clear();pendingRecord=false;pendingCursor=-1;
  if(state.usage&&state.path.isEmpty()){showEmptyUsage(state.usage);restoringTab=false;}
  else if(!state.intent.path.isEmpty())navigate(state.intent.path,state.intent.record,false,state.intent.cursor);
  else if(!state.path.isEmpty())navigate(state.path,false);
  else navigate(QDir::homePath(),true);
 }
 void switchTab(int index){if(index<0||index>=tabStates.size()||index==activeTab)return;clearDestinationDropFeedback();if(grid)grid->cancelRouteGesture();cancelArchiveDrag();const bool fromUsage=activeUsage()!=nullptr;saveTab();activeTab=index;auto state=tabStates[index];if(fromUsage&&!state.usage){view=grid;views->setCurrentWidget(grid);model.clear();}restoreTab(state);}
 void addTab(QString p){clearDestinationDropFeedback();if(grid)grid->cancelRouteGesture();if(p.isEmpty())p=QDir::homePath();const bool fromUsage=activeUsage()!=nullptr;const auto inheritedMtpToken=mtpRouteToken(p);saveTab();if(fromUsage){view=grid;views->setCurrentWidget(grid);model.clear();}tabStates.append(TabState{});QSignalBlocker block(tabs);auto index=tabs->addTab(themed(p==trashPath?"user-trash":"folder"),p==trashPath?"Trash":QFileInfo(p).fileName());tabs->setCurrentIndex(index);activeTab=index;history.clear();pos=-1;restoringTab=false;path.clear();pending.clear();navigate(p,true,true,-1,inheritedMtpToken);}
 void closeTab(int index){if(index<0||index>=tabStates.size())return;if(tabStates.size()==1){close();return;}clearDestinationDropFeedback();if(grid&&index==activeTab)grid->cancelRouteGesture();cancelArchiveDrag();sessionTimer.start();saveTab();QSignalBlocker block(tabs);bool current=index==activeTab;auto panel=tabStates[index].usage;if(panel){panel->retire();if(current){view=grid;views->setCurrentWidget(grid);model.clear();}views->removeWidget(panel);panel->deleteLater();}tabStates.removeAt(index);tabs->removeTab(index);if(index<activeTab)--activeTab;if(current){activeTab=qMin(index,int(tabStates.size()-1));auto state=tabStates[activeTab];tabs->setCurrentIndex(activeTab);restoreTab(state);}}
 void commitHistory(const QString&p,bool record,int cursor){if(cursor>=0&&cursor<history.size()&&history.at(cursor)==p)pos=cursor;else if(record&&(pos<0||history.value(pos)!=p)){while(history.size()>pos+1)history.removeLast();
  if(activeTab>=0&&activeTab<tabStates.size()){auto&saved=tabStates[activeTab].historyViews;for(auto i=saved.begin();i!=saved.end();)if(i.key()>pos)i=saved.erase(i);else ++i;}
  if(activeTab>=0&&activeTab<tabStates.size()){auto&tokens=tabStates[activeTab].mtpHistoryTokens;for(auto i=tokens.begin();i!=tokens.end();)if(i.key()>pos)i=tokens.erase(i);else ++i;}
  history.append(p);pos=history.size()-1;}
  if(activeTab>=0&&activeTab<tabStates.size()&&pos>=0&&history.value(pos)==p){
   auto&t=tabStates[activeTab];const auto mount=MtpSession::endpoint(p);
   if(!mount.isEmpty()&&p!=mount&&t.mtpNav&&t.mtpNav->uri==p&&!t.mtpNav->routeToken.isEmpty())t.mtpHistoryTokens.insert(pos,t.mtpNav->routeToken);
   else t.mtpHistoryTokens.remove(pos);
  }
 }
 HistorySelection historySelection(const QModelIndex&index)const{
  if(!index.isValid()||!view)return {};
  const auto row=index.row();
  if(path==trashPath){auto i=trashModel.index(row,0);const auto identity=i.data(TrashIdentityRole).toString();const auto stored=i.data(TrashPathRole).toString();if(identity.isEmpty()||stored.isEmpty())return {};
   return {i.data().toString(),stored+QChar(0)+identity,0,i.data(TrashFolderRole).toBool(),i.data(TrashSymlinkRole).toBool()};
  }
  if(view!=grid||!model.safe(row))return {};
  HistorySelection selected{model.file(row),{},0,model.dir(row),model.symlink(row)};
  if(path.startsWith("mtp:/")){if(!mtpListed())return {};selected.identity=mtp->token();selected.object=model.object(row);if(selected.identity.isEmpty()||!selected.object)return {};}
  else if(archivePath(path)){if(archiveListingPath!=path||archiveListingIdentity.isEmpty())return {};selected.identity=archiveListingIdentity;}
  else if(trashBrowsePath(path)){auto target=trashTarget(path);if(!target)return {};selected.identity=target->root.identity;}
  return selected;
 }
 QString historyChildName(const QString&parent,const QString&child)const{
  if(parent.startsWith('/')){
   if(child.startsWith('/')&&QFileInfo(child).absolutePath()==parent)return QFileInfo(child).fileName();
   if(archivePath(child)&&QFileInfo(archiveOuter(child)).absolutePath()==parent)return QFileInfo(archiveOuter(child)).fileName();
  }
  if(archivePath(parent)&&archivePath(child)&&archiveParent(child)==parent)return archiveLabel(child);
  if(trashBrowsePath(parent)&&trashBrowsePath(child)&&trashBrowseParent(child)==parent)return trashLabel(child);
  return {};
 }
 static QItemSelectionModel::SelectionFlags historySelectionFlags(const QAbstractItemView*target){
  QItemSelectionModel::SelectionFlags flags=QItemSelectionModel::ClearAndSelect;
  if(target&&target->selectionBehavior()==QAbstractItemView::SelectRows)flags|=QItemSelectionModel::Rows;
  return flags;
 }
 HistorySelection historyChildSelection(const QString&child)const{
  if(child.isEmpty()||child==path||!view)return {};
  if(path==trashPath&&view==list&&trashBrowsePath(child)&&trashBrowseParent(child)==path){
   // The displayed Trash name need not be unique. Only the retained root
   // receipt identifies a folder which was actually browsed.
   const auto target=trashTarget(child);if(!target||!target->parts.isEmpty())return {};
   const auto matches=trashModel.match(trashModel.index(0,0),TrashPathRole,target->root.stored,-1,Qt::MatchExactly);
   for(const auto&i:matches)if(i.data(TrashIdentityRole).toString()==target->root.identity&&i.data(TrashFolderRole).toBool())return historySelection(i);
   return {};
  }
  if(view!=grid)return {};
  if(path.startsWith("mtp:/")&&child.startsWith(path+"/")){
   // A typed immediate child is only resolvable from an already-admitted
   // listing owned by this session, never from a previously cached label.
   if(!mtpListed())return {};
   const auto suffix=child.mid(path.size()+1);bool ok=false;const auto object=suffix.toUInt(&ok);
   if(!ok||!object||QString::number(object)!=suffix)return {};
   for(int row=0;row<model.rowCount();++row)if(model.object(row)==object&&mtpChildFolder(row)==child)return historySelection(model.index(row,0));
   return {};
  }
  const auto name=historyChildName(path,child);if(name.isEmpty())return {};
  const auto row=model.findVisibleName(name);
  if(row<0||(!model.dir(row)&&!archivePath(child)))return {};
  return historySelection(model.index(row,0));
 }
 void rememberHistoryView(const QString&destination){
  if(destination==path||!stableRows()||activeUsage()||!view||activeTab<0||activeTab>=tabStates.size()||pos<0||pos>=history.size()||history[pos]!=path)return;
  auto&t=tabStates[activeTab];if(pendingViewRestore&&pendingViewRestore->tab==t.identity&&pendingViewRestore->generation==generation&&pendingViewRestore->path==path)return;
  HistoryViewState saved;saved.scroll=view->verticalScrollBar()->value();
  if(view->currentIndex().isValid()&&view->selectionModel()->isSelected(view->currentIndex()))saved.selected=historySelection(view->currentIndex());
  // Opening an immediate child using a breadcrumb or typed location may
  // not have selected it first. Remember that exact departing entry too.
  const auto child=historyChildSelection(destination);if(!child.name.isEmpty())saved.selected=child;
  t.historyViews.insert(pos,std::move(saved));
 }
 QModelIndex historySelectionIndex(const HistorySelection&saved)const{
  if(saved.name.isEmpty()||!view)return {};
  if(path==trashPath){
   const auto matches=trashModel.match(trashModel.index(0,0),Qt::DisplayRole,saved.name,-1,Qt::MatchExactly);
   for(const auto&i:matches){const auto current=historySelection(i);if(!current.name.isEmpty()&&current.identity==saved.identity&&current.directory==saved.directory&&current.symlink==saved.symlink)return i;}return {};
  }
  if(view!=grid)return {};
  if(path.startsWith("mtp:/")){
   // Different MTP objects can have equal names. Restore only the exact
   // object in the same currently admitted session.
   if(!mtpListed()||saved.identity!=mtp->token()||!saved.object)return {};
   int row=model.findVisibleName(saved.name);
   if(row<0||model.object(row)!=saved.object){
    row=-1;
    for(int n=0;n<model.rowCount();++n)if(model.object(n)==saved.object){row=n;break;}
   }
   if(row<0)return {};
   const auto i=model.index(row,0);const auto current=historySelection(i);
   if(current.name==saved.name&&current.identity==saved.identity&&current.object==saved.object&&current.directory==saved.directory&&current.symlink==saved.symlink)return i;
   return {};
  }
  const auto row=model.findVisibleName(saved.name);if(row<0)return {};auto i=model.index(row,0);const auto current=historySelection(i);
  if(current.name!=saved.name||current.identity!=saved.identity||current.object!=saved.object||current.directory!=saved.directory||current.symlink!=saved.symlink)return {};
  return i;
 }
 void restoreHistoryView(int cursor,const QString&departed){
  if((cursor>=0&&cursor!=pos)||activeUsage()||!view||activeTab<0||activeTab>=tabStates.size()||!stableRows())return;
  auto&t=tabStates[activeTab];HistoryViewState saved;
  if(cursor>=0){
   const auto found=t.historyViews.constFind(cursor);
   if(found!=t.historyViews.cend())saved=*found;
   else saved.selected=historyChildSelection(departed);
  }else{
   // Up and a direct parent breadcrumb are ordinary new history entries.
   // Highlight the exact departed child without applying any scroll state
   // from unrelated forward/back entries or a different route.
   saved.selected=historyChildSelection(departed);
   if(saved.selected.name.isEmpty())return;
  }
  const auto route=path;
  // Retain a correct saved view even if the user switches tabs before the
  // item-view layout has admitted the new model geometry.
  t.scroll=saved.scroll;t.selectedReceipt=saved.selected;t.selected=route.startsWith('/')?saved.selected.name:QString();
  queueViewRestore(saved);
 }
 void queueViewRestore(const HistoryViewState&saved){
  const auto id=generation,tab=activeTabIdentity(),serial=++viewRestoreSerial;const auto route=path;auto target=QPointer<QAbstractItemView>(view);
  pendingViewRestore=ViewRestore{tab,id,serial,route};
  QTimer::singleShot(0,this,[this,target,saved,id,tab,serial,route]{applyHistoryView(target,saved,id,tab,serial,route,0);});
 }
 void applyHistoryView(QPointer<QAbstractItemView> target,const HistoryViewState&saved,quint64 id,quint64 tab,quint64 serial,const QString&route,int attempt){
  if(!pendingViewRestore||pendingViewRestore->tab!=tab||pendingViewRestore->generation!=id||pendingViewRestore->serial!=serial||pendingViewRestore->path!=route)return;
  if(!target||target!=view||generation!=id||activeTabIdentity()!=tab||path!=route||!stableRows()){pendingViewRestore.reset();return;}
  if(target->selectionModel()->hasSelection()){pendingViewRestore.reset();saveTab();return;} // user already selected something
  // IconMode lays out in batches. Wait only for the scrollbar to admit
  // the former offset, never drive a second full layout or idle timer.
  if(attempt<24&&saved.scroll>target->verticalScrollBar()->maximum()){
   QTimer::singleShot(16,this,[this,target,saved,id,tab,serial,route,attempt]{applyHistoryView(target,saved,id,tab,serial,route,attempt+1);});return;
  }
  auto index=historySelectionIndex(saved.selected);
  if(saved.selected.name.isEmpty()&&!saved.legacyLabel.isEmpty()&&(path.startsWith('/')||activeUsage())){
   const auto matches=target->model()->match(target->model()->index(0,0),Qt::DisplayRole,saved.legacyLabel,2,Qt::MatchExactly);
   if(matches.size()==1)index=matches.first();
  }
  pendingViewRestore.reset();target->verticalScrollBar()->setValue(saved.scroll);
  if(index.isValid()){
   target->selectionModel()->setCurrentIndex(index,historySelectionFlags(target));
   if(!target->viewport()->rect().intersects(target->visualRect(index)))target->scrollTo(index,QAbstractItemView::EnsureVisible);
  }
  saveTab();
 }
 void clearNavigationIntent(){pendingRecord=false;pendingCursor=-1;if(activeTab>=0&&activeTab<tabStates.size())tabStates[activeTab].intent={};}
 void navigationFailed(quint64 id,const QString&error={}){
  if(id!=generation)return;const auto failed=pending;
  const bool failedCurrentLocal=failed==path&&path.startsWith('/');
  const bool dirtyRetry=failedCurrentLocal&&pendingDirectoryWatch==failed&&pendingDirectoryChanged;
  pending=path;
  // A failed local scan may indicate that the watched inode was removed
  // or moved; never trust a stale path in QFileSystemWatcher's listing.
  if(failedCurrentLocal){
   if(watcher.directories().contains(path))watcher.removePath(path);
   selfWatch.forget(path);
  }
  endDirectoryWatch();clearNavigationIntent();if(!error.isEmpty())showOperationError(error);
  if(failedCurrentLocal){
   // A failed refresh must not leave old filesystem rows actionable.
   // Preserve a known new event once if the path can still be watched;
   // no periodic retry for a deleted/unwatchable directory. Keep the
   // breadcrumb so an explicit reopen after recreation remains possible.
   invalidate(path);unavailableDirectory=path;cancelInlineRename();hideHover();
   model.setMutationAllowed(false);model.clear();grid->selectionModel()->clear();
   if(error.isEmpty())status->setText("Directory unavailable — reopen to retry");
   if(dirtyRetry&&watcher.directories().contains(path))markDirectoryDirty();
   else if(deferredDirectory==path&&!watcher.directories().contains(path))deferredDirectory.clear();
   refreshDeferredDirectory();return;
  }
  if(path.startsWith("mtp:/")&&unavailableDirectory==path){
   // A different pending route failed after the old device worker retired.
   // Never re-enable the stale device rows while returning to its breadcrumb.
   model.clear();model.setMutationAllowed(false);grid->selectionModel()->clear();
   if(deferredDirectory==path)deferredDirectory.clear();debounce.stop();
   const auto fallback=QStringLiteral("MTP session ended — refresh to reconnect");
   status->setText(error.isEmpty()?fallback:error.trimmed()+QStringLiteral(" · ")+fallback);return;
  }
  // A resumed request belongs to this tab, not to the previously displayed
  // tab's model. Recover its last committed directory if the request failed.
  if(restoringTab&&path.isEmpty()&&activeTab>=0&&activeTab<tabStates.size()){
   const auto fallback=tabStates[activeTab].path;if(!fallback.isEmpty()&&fallback!=failed){navigate(fallback,false,true);return;}
  }
  restoringTab=false;if(path.isEmpty()){
   const auto home=QDir::homePath();
   if((failed.startsWith('/')||archivePath(failed))&&!home.isEmpty()&&failed!=home){
    // An unavailable explicit command-line location is not consent to
    // replace an existing saved session with the automatic Home fallback.
    if(explicitStartupRequest==locationRequest&&explicitStartupRequest&&storedSession&&!storedSession->tabs.isEmpty())failedLaunchFallback=home;
    explicitStartupRequest=0;navigate(home,true,true);return;
   }
   pendingViewRestore.reset();model.clear();model.setMutationAllowed(false);model.setBase(QString());gridDelegate->setDirectory(QString());grid->selectionModel()->clear();view=grid;views->setCurrentWidget(grid);
   if(!failed.startsWith("mtp:/")){side->clearSelection();address->clear();while(auto*i=crumbLayout->takeAt(0)){if(i->widget())i->widget()->deleteLater();delete i;}crumbLayout->addWidget(new QLabel("Location unavailable",crumbs));crumbLayout->addStretch();location->setCurrentWidget(crumbs);tabs->setTabText(activeTab,"Unavailable");tabs->setTabToolTip(activeTab,failed);backAction->setEnabled(pos>0);forwardAction->setEnabled(pos+1<history.size());}
  }else model.setMutationAllowed(path!=unavailableDirectory&&path!=staleDirectoryIdentity);refreshDeferredDirectory();
 }
 void showEmptyUsage(UsagePanel*panel){trashListingReceipts.clear();trashReceiptGeneration=0;trashReceiptPath.clear();if(model.isPreviewing())model.clear();refreshTrashTool();model.cancelPendingLoad();cancelInlineRename();if(hiddenAction){hiddenAction->setVisible(false);hiddenAction->setEnabled(false);}if(mtp&&!mtpBusy)mtp->leave();++generation;pending.clear();clearNavigationIntent();path.clear();endDirectoryWatch();refreshUsageTool();hideHover();debounce.stop();cancelScan();view=panel->view();views->setCurrentWidget(panel);if(side)side->clearSelection();address->clear();while(auto*i=crumbLayout->takeAt(0)){if(i->widget())i->widget()->deleteLater();delete i;}auto*label=new QLabel("Disk usage",crumbs);crumbLayout->addWidget(label);crumbLayout->addStretch();location->setCurrentWidget(crumbs);backAction->setEnabled(false);forwardAction->setEnabled(false);tabs->setTabText(activeTab,"Disk Usage");tabs->setTabIcon(activeTab,themed("view-statistics"));tabs->setTabToolTip(activeTab,"Choose a folder or drive");status->setText("Choose a folder or drive");}
 void updateUsageTab(){auto label=path=="/"?QStringLiteral("/"):QFileInfo(path).fileName();tabs->setTabText(activeTab,label.isEmpty()?QStringLiteral("Disk Usage"):QStringLiteral("Usage · ")+label);tabs->setTabIcon(activeTab,themed("view-statistics"));tabs->setTabToolTip(activeTab,path);}
 void navigateUsage(QString p,bool record,bool force,int cursor=-1){trashListingReceipts.clear();trashReceiptGeneration=0;trashReceiptPath.clear();if(model.isPreviewing())model.clear();model.cancelPendingLoad();cancelInlineRename();if(mtp&&!mtpBusy)mtp->leave();auto*panel=activeUsage();if(!panel)return;if(p.isEmpty()){showEmptyUsage(panel);return;}if(!p.startsWith('/')){showOperationError("Disk usage requires a local filesystem folder");return;}p=QDir::cleanPath(p);++generation;debounce.stop();cancelScan();hideHover();path=p;pending=p;endDirectoryWatch();view=panel->view();views->setCurrentWidget(panel);clearNavigationIntent();commitHistory(p,record,cursor);panel->showPath(p,force);updateLocation(p);updateUsageTab();}
 void confirmPermanentDelete(const QStringList&paths){if(paths.isEmpty())return;QJsonArray identities;for(const auto&item:paths){struct stat st{};if(::lstat(QFile::encodeName(item).constData(),&st)!=0){showOperationError("Selected item no longer exists");return;}identities.append(QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino)).arg(qlonglong(st.st_ctim.tv_sec)).arg(qlonglong(st.st_ctim.tv_nsec)).arg(qulonglong(st.st_size)).arg(qulonglong(st.st_mode)));}const auto requestGeneration=generation;const auto requestPath=path;const auto text=paths.size()==1?QStringLiteral("Permanently delete the selected item? This does not use Trash and cannot be undone."):QString("Permanently delete %1 selected items? This does not use Trash and cannot be undone.").arg(paths.size());if(confirmDestruction(this,"Delete permanently",text,"Delete Permanently")&&stableRows()&&generation==requestGeneration&&path==requestPath)batch("delete",QString::fromUtf8(QJsonDocument(identities).toJson(QJsonDocument::Compact)),paths);}
 struct TrashDeleteSnapshot{QStringList paths;QJsonArray receipts;bool valid=true;};
 static void appendTrashDelete(TrashDeleteSnapshot&snapshot,const QString&stored,const QString&identity,const QString&info){
  if(stored.isEmpty()||identity.isEmpty()||info.isEmpty()){snapshot.valid=false;return;}
  snapshot.paths<<stored;snapshot.receipts.append(QJsonObject{{"stored",stored},{"file",identity},{"info",info}});
 }
 TrashDeleteSnapshot selectedTrashDelete()const{
  TrashDeleteSnapshot snapshot;if(!stableRows()||path!=trashPath||view!=list)return snapshot;
  const auto rows=list->selectionModel()->selectedRows(0);
  for(const auto&row:rows)appendTrashDelete(snapshot,row.data(TrashPathRole).toString(),row.data(TrashIdentityRole).toString(),row.data(TrashInfoIdentityRole).toString());
  return snapshot;
 }
 bool trashPlanPending=false;
 void emptyTrashConfirmed(){if(mtpBusy||batchActive||trashPlanPending||!trashFull||!stableRows())return;
  const auto origin=path;const auto tab=activeTabIdentity(),requestGeneration=generation;
  trashPlanPending=true;job({"trash-list"},[this,origin,tab,requestGeneration](QByteArray bytes){
   if(shuttingDown||mtpBusy||batchActive||!stableRows()||path!=origin||activeTabIdentity()!=tab||generation!=requestGeneration){trashPlanPending=false;return;}
   const auto document=QJsonDocument::fromJson(bytes);TrashDeleteSnapshot snapshot;
   if(!document.isArray()){trashPlanPending=false;showOperationError("Invalid Trash confirmation listing");return;}
   for(const auto&value:document.array()){const auto row=value.toObject();appendTrashDelete(snapshot,row["file"].toString(),row["identity"].toString(),row["info_identity"].toString());}
   if(!snapshot.valid){trashPlanPending=false;showOperationError("Trash contains an unverified entry; nothing deleted");return;}
   if(snapshot.paths.isEmpty()){trashPlanPending=false;queueTrashIcon();return;}
   const auto count=snapshot.paths.size();const auto text=count==1?QStringLiteral("Permanently remove the 1 item currently in Trash? New items added after this confirmation will be retained. This cannot be undone."):QString("Permanently remove these %1 Trash items? New items added after this confirmation will be retained. This cannot be undone.").arg(count);
   const bool approved=confirmDestruction(this,"Empty Trash",text,"Empty Trash");trashPlanPending=false;
   if(!approved||shuttingDown)return;if(mtpBusy||batchActive){showOperationError("Another operation is running; reopen Empty Trash to confirm");return;}
   batch("trash-delete-checked",QString::fromUtf8(QJsonDocument(snapshot.receipts).toJson(QJsonDocument::Compact)),snapshot.paths);
  },false,[this]{trashPlanPending=false;});
 }
 void deleteTrashConfirmed(){if(trashPlanPending||batchActive)return;const auto approved=selectedTrashDelete();if(approved.paths.isEmpty()||!approved.valid){if(!approved.valid)showOperationError("Trash selection contains an unverified entry; nothing deleted");return;}
  const auto origin=path;const auto tab=activeTabIdentity(),requestGeneration=generation;
  const auto text=approved.paths.size()==1?QStringLiteral("Permanently delete this Trash item? This cannot be undone."):QString("Permanently delete %1 Trash items? This cannot be undone.").arg(approved.paths.size());
  trashPlanPending=true;const bool yes=confirmDestruction(this,"Delete permanently",text,"Delete Permanently");trashPlanPending=false;if(!yes)return;
  const auto current=selectedTrashDelete();if(shuttingDown||mtpBusy||batchActive||!stableRows()||path!=origin||activeTabIdentity()!=tab||generation!=requestGeneration||!current.valid||current.receipts!=approved.receipts){showOperationError("Trash selection changed; no items were deleted. Reopen the confirmation.");return;}
  batch("trash-delete-checked",QString::fromUtf8(QJsonDocument(approved.receipts).toJson(QJsonDocument::Compact)),approved.paths);
 }
 void deleteUsage(QStringList paths,bool permanent){if(paths.isEmpty())return;if(permanent)confirmPermanentDelete(paths);else batch("trash","",paths);}

 std::optional<TrashBrowseTarget> trashTarget(const QString&uri)const{
  if(!trashBrowsePath(uri))return {};const auto encoded=uri.mid(trashBrowsePrefix.size()).split('/');if(encoded.isEmpty())return {};
  const auto token=encoded.first();auto found=trashBrowseRoots.constFind(token);if(found==trashBrowseRoots.cend())return {};
  QStringList parts;for(int i=1;i<encoded.size();++i){const auto name=QUrl::fromPercentEncoding(encoded[i].toLatin1());if(name.isEmpty()||name=="."||name==".."||name.contains('/')||name.contains(QChar(0))||QString::fromLatin1(QUrl::toPercentEncoding(name))!=encoded[i])return {};parts.append(name);}
  return TrashBrowseTarget{*found,token,parts.join('/'),parts};
 }
 QString trashLabel(const QString&uri)const{auto target=trashTarget(uri);return target?(target->parts.isEmpty()?target->root.label:target->parts.last()):QStringLiteral("Trash");}
 QString trashRootRoute(const TrashBrowseRoot&root){
  if(root.stored.isEmpty()||root.identity.isEmpty())return {};auto token=QString::fromLatin1(QCryptographicHash::hash(root.stored.toUtf8()+QByteArray(1,'\0')+root.identity.toUtf8()+QByteArray(1,'\0')+root.infoIdentity.toUtf8(),QCryptographicHash::Sha256).toHex().left(32));trashBrowseRoots.insert(token,root);return trashBrowsePrefix+token;
 }
 void failTrashNavigation(quint64 id,const QString&uri,const QString&error){
  if(id!=generation)return;const bool lost=error.contains(QStringLiteral("Trash item no longer exists or changed"));auto target=trashTarget(uri);if(lost&&target)trashBrowseRoots.remove(target->token);
  if(path.isEmpty()||path==uri||(lost&&trashBrowsePath(path)&&target&&path.startsWith(trashBrowsePrefix+target->token))){showOperationError(error);navigate(trashPath,true,true);return;}
  navigationFailed(id,error);
 }
 void updateLocation(QString p,bool rebuildBreadcrumbs=true){
  if(explicitStartupRequest==locationRequest)explicitStartupRequest=0;
  // Only a successfully committed different route or newly opened tab
  // adopts the fallback session. Selection, layout and watcher refreshes
  // in the automatic Home view cannot silently replace the saved tabs.
  if(!failedLaunchFallback.isEmpty()&&stableRows()&&(p!=failedLaunchFallback||tabStates.size()>1))failedLaunchFallback.clear();
  address->setProperty("myfmRoute",p);refreshTrashTool();refreshUsageTool();if(hiddenAction){const bool fileMode=!activeUsage();hiddenAction->setVisible(fileMode);hiddenAction->setEnabled(fileMode);}sessionTimer.start();if(side){const auto placePath=trashBrowsePath(p)?trashPath:archivePath(p)?archiveOrigins.value(archiveOuter(p),archiveOuter(p)):p;QSignalBlocker block(side);side->clearSelection();QTreeWidgetItem*best=nullptr;int length=-1;for(QTreeWidgetItemIterator it(side);*it;++it){auto*i=*it;auto target=i->data(0,Qt::UserRole).toString();if(target.isEmpty())continue;if(placePath==target||((target.startsWith('/')||target.startsWith("mtp:/"))&&placePath.startsWith(target=="/"?target:target+"/"))){if(target.size()>length){best=i;length=target.size();}}}if(best)side->setCurrentItem(best);}if(tabs&&activeTab<tabs->count()){auto label=p==trashPath?QStringLiteral("Trash"):trashBrowsePath(p)?trashLabel(p):archivePath(p)?archiveLabel(p):p.startsWith("mtp:/")?mtpDisplayLabel(p):p=="/"?QStringLiteral("/"):QFileInfo(p).fileName();setWindowTitle(p.startsWith("mtp:/")?label+QStringLiteral(" — myfm"):QStringLiteral("myfm"));tabs->setTabText(activeTab,label);tabs->setTabToolTip(activeTab,locationDisplay(p));tabs->setTabIcon(activeTab,p==trashPath?trashIcon():themed(label=="Downloads"?"folder-download":"folder"));if(restoringTab&&stableRows()){
  restoringTab=false;const auto&state=tabStates[activeTab];
  if(path==state.path)queueViewRestore({state.scroll,state.selectedReceipt,state.selected});
  else saveTab();
 }else saveTab();}if(!rebuildBreadcrumbs){backAction->setEnabled(pos>0);forwardAction->setEnabled(pos+1<history.size());return;}address->setText(locationDisplay(p));while(auto*i=crumbLayout->takeAt(0)){if(i->widget())i->widget()->deleteLater();delete i;}auto add=[this,p](QString label,QString target){auto*b=new QToolButton(crumbs);b->setText(label);b->setToolButtonStyle(Qt::ToolButtonTextOnly);b->setAutoRaise(true);if(target==p){auto f=b->font();f.setBold(true);b->setFont(f);}connect(b,&QToolButton::clicked,this,[this,target]{navigate(target);});crumbLayout->addWidget(b);};auto separator=[this]{auto*sep=new QLabel("›",crumbs);sep->setAlignment(Qt::AlignCenter);sep->setFixedWidth(14);sep->setStyleSheet("color:palette(placeholder-text);");sep->setAttribute(Qt::WA_TransparentForMouseEvents);crumbLayout->addWidget(sep);};if(trashBrowsePath(p)){
  add(QStringLiteral("Trash"),trashPath);if(auto target=trashTarget(p)){auto uri=trashBrowsePrefix+target->token;separator();add(target->root.label,uri);for(const auto&part:target->parts){uri=trashBrowseChild(uri,part);separator();add(part,uri);}}
 }else if(archivePath(p)){
  auto outer=archiveOuter(p);auto parent=archiveOrigins.value(outer,QFileInfo(outer).absolutePath());
  if(parent.startsWith('/')){QString current="/";add(QStringLiteral("Root"),current);for(const auto&part:parent.split('/',Qt::SkipEmptyParts)){current=QDir(current).filePath(part);separator();add(part,current);}}else add(parent,parent);
  const auto parts=p.mid(9).split("!/");QString prefix=QStringLiteral("archive:/")+parts.value(0)+QStringLiteral("!/");separator();add(QFileInfo(outer).fileName(),prefix);
  for(int level=1;level<parts.size();++level){auto decoded=archiveDecode(parts[level]);QString current;auto names=decoded.split('/',Qt::SkipEmptyParts);for(int n=0;n<names.size();++n){current=current.isEmpty()?names[n]:current+"/"+names[n];auto target=prefix+archiveEncode(current);if(n==names.size()-1&&level+1<parts.size())target+="!/";separator();add(names[n],target);}if(level+1<parts.size())prefix+=parts[level]+"!/";}
 }else if(p.startsWith("mtp:/")){bool first=true;for(const auto&route:mtpPrefixes(p)){if(!first)separator();first=false;add(mtpDisplayLabel(route),route);}}else if(p==trashPath)add("Trash",p);else{const auto home=QDir::homePath();const bool inHome=p==home||p.startsWith(home+"/");QString current=inHome?home:QStringLiteral("/");add(inHome?QStringLiteral("Home"):QStringLiteral("Root"),current);auto parts=(inHome?p.mid(home.size()):p).split('/',Qt::SkipEmptyParts);for(const auto&part:parts){separator();current=QDir(current).filePath(part);add(part,current);}}crumbLayout->addStretch();location->setCurrentWidget(crumbs);backAction->setEnabled(pos>0);forwardAction->setEnabled(pos+1<history.size());}
 void invalidate(QString p){if(directoryCache.contains(p)){cacheBytes-=directoryCache.take(p).size();cacheLru.removeAll(p);}}
 bool ensureDirectoryWatch(const QString&p){
  if(!p.startsWith('/'))return false;
  // A stale lexical path can still be present in Qt after MOVE_SELF.
  if(!selfWatch.matches(p)){
   // A manual refresh can race the queued MOVE_SELF. Retiring the old
   // native wd must not silently re-enable the still-displayed old rows.
   if(selfWatch.contains(p)&&!activeUsage()&&p==path){
    staleDirectoryIdentity=p;model.setMutationAllowed(false);cancelInlineRename();
   }
   invalidate(p);if(watcher.directories().contains(p))watcher.removePath(p);
  }
  const bool self=selfWatch.ensure(p);
  const bool direct=watcher.directories().contains(p)||watcher.addPath(p);
  if(self&&!selfWatch.matches(p)){
   if(direct)watcher.removePath(p);selfWatch.forget(p);return false;
  }
  return self&&direct; // cache requires both identity and content watches
 }
 void directorySelfChanged(const QString&p){
  if(shuttingDown)return;
  if(watcher.directories().contains(p))watcher.removePath(p);
  if(p==pendingDirectoryWatch)pendingDirectoryIdentityLost=true;
  if(!activeUsage()&&p==path){
   // A stale row must not become a mutation target while the usual
   // debounced refresh is still waiting or rendering is hidden.
   staleDirectoryIdentity=p;model.setMutationAllowed(false);cancelInlineRename();
  }
  directoryChanged(p);
 }
 void reconcileDirectoryWatches(){
  // At most the 12 cached directories plus the committed and pending local
  // routes. An uncached oversized directory still gets a live watch.
  const auto retained=[this](const QString&p){return directoryCache.contains(p)||p==pendingDirectoryWatch||(!activeUsage()&&p==path);};
  for(const auto&p:watcher.directories())if(!retained(p))watcher.removePath(p);
  for(const auto&p:selfWatch.paths())if(!retained(p))selfWatch.forget(p);
 }
 void beginDirectoryWatch(const QString&p){
  if(p!=path&&debounce.isActive())markDirectoryDirty(); // preserve a cancelled refresh if navigation fails
  pendingDirectoryWatch=p.startsWith('/')?p:QString();pendingDirectoryChanged=false;pendingDirectoryWatchAdmitted=false;pendingDirectoryIdentityLost=false;pendingDirectorySelfReceipt=0;
  if(!pendingDirectoryWatch.isEmpty()){
   // A watch removed by Qt because its inode vanished cannot validate the
   // old cached listing even when a replacement path now accepts a watch.
   if(!watcher.directories().contains(p)||!selfWatch.matches(p))invalidate(p);
   pendingDirectoryWatchAdmitted=ensureDirectoryWatch(p);
   pendingDirectorySelfReceipt=selfWatch.receipt(p);
  }
  reconcileDirectoryWatches();
 }
 void endDirectoryWatch(){
  pendingDirectoryWatch.clear();pendingDirectoryChanged=false;pendingDirectoryWatchAdmitted=false;pendingDirectoryIdentityLost=false;pendingDirectorySelfReceipt=0;
  if(!activeUsage()&&path.startsWith('/'))ensureDirectoryWatch(path);
  reconcileDirectoryWatches();
 }
 void directoryChanged(const QString&p){
  invalidate(p);
  // A snapshot may already have been read by the worker, but not yet
  // delivered or parsed. Do not retire the pending route's watch or start
  // a competing scan: commit it once, then debounce a fresh snapshot.
  if(!pendingDirectoryWatch.isEmpty()&&p==pendingDirectoryWatch){pendingDirectoryChanged=true;return;}
  if(!activeUsage()&&p==path){
   if(visualExposed&&(pending.isEmpty()||pending==path))debounce.start();else markDirectoryDirty();
  }else reconcileDirectoryWatches();
 }
 void rememberDirectory(QString p,QByteArray data){
  if(!p.startsWith('/'))return;invalidate(p);
  if(data.size()>8*1024*1024||pendingDirectoryChanged||!pendingDirectoryWatchAdmitted||!watcher.directories().contains(p)||!pendingDirectorySelfReceipt||selfWatch.receipt(p)!=pendingDirectorySelfReceipt)return;
  cacheBytes+=data.size();directoryCache.insert(p,std::move(data));cacheLru.append(p);
  while(cacheBytes>32*1024*1024||cacheLru.size()>12)invalidate(cacheLru.first());
  reconcileDirectoryWatches();
 }
 void commitDirectory(QString p,bool record,int cursor,QString departedOverride={}){auto departed=departedOverride.isEmpty()?path:departedOverride;
  // A resumed pending parent request has no Window path until it commits.
  // Recover only the previous committed local child of this exact intent;
  // never infer departed identity from another tab or a virtual route.
  if(departed.isEmpty()&&restoringTab&&record&&cursor<0&&p.startsWith('/')&&activeTab>=0&&activeTab<tabStates.size()){
   const auto&t=tabStates[activeTab];
   if(t.intent.path==p&&t.intent.record==record&&t.intent.cursor==cursor&&t.path.startsWith('/')&&QFileInfo(t.path).absolutePath()==p&&t.path!=p)departed=t.path;
  }
  const bool sourceChanged=path!=p||restoringTab;const int oldPos=pos;const auto oldCount=history.size();hideHover();gridDelegate->setDirectory(p);if(path!=p)grid->selectionModel()->clear();path=p;pending=p;unavailableDirectory.clear();const auto scanReceipt=pendingDirectoryWatch==p?pendingDirectorySelfReceipt:0;
  bool identityLost=pendingDirectoryWatch==p&&(pendingDirectoryIdentityLost||(scanReceipt&&selfWatch.receipt(p)!=scanReceipt));
  const bool changed=pendingDirectoryWatch==p&&(identityLost||pendingDirectoryChanged||
   ((!pendingDirectoryWatchAdmitted||!watcher.directories().contains(p))&&ensureDirectoryWatch(p)));
  endDirectoryWatch();
  // Reconciliation can itself detect a replacement and rebind after the
  // first receipt comparison. Never clear that newly established fence.
  identityLost|=scanReceipt&&selfWatch.receipt(p)!=scanReceipt;
  if(changed||identityLost)markDirectoryDirty();clearNavigationIntent();model.setBase(p);recordMtpListing(p);staleDirectoryIdentity=identityLost?p:QString();model.setMutationAllowed(!identityLost);view=grid;views->setCurrentWidget(grid);commitHistory(p,record,cursor);updateLocation(p,sourceChanged||pos!=oldPos||history.size()!=oldCount);restoreHistoryView(cursor,departed);status->setText(QString("%1 items").arg(model.rowCount()));refreshDeferredDirectory();}
 bool displayingMtp(const std::shared_ptr<MtpNavigation>&nav)const{return nav&&!shuttingDown&&activeTab>=0&&activeTab<tabStates.size()&&tabStates[activeTab].mtpNav==nav&&path==nav->uri&&!activeUsage();}
 void rememberMtpLabel(const QString&route,const QString&label,bool essential=false){
  if(route.isEmpty()||label.isEmpty())return;
  if(mtpLabels.contains(route)){mtpLabels.insert(route,label);return;}
  if(mtpLabels.size()>=8192){
   if(!essential)return;
   // A selected folder always has a useful name. Retain every open tab's
   // current route and ancestors; evict an unrelated cached label instead.
   QSet<QString> keep;
   for(const auto&t:tabStates)if(t.path.startsWith("mtp:/"))for(const auto&part:mtpPrefixes(t.path))keep.insert(part);
   for(const auto&part:mtpPrefixes(route))keep.insert(part);
   for(auto i=mtpLabels.begin();i!=mtpLabels.end();++i)if(!keep.contains(i.key())){mtpLabels.erase(i);break;}
   if(mtpLabels.size()>=8192)return;
  }
  mtpLabels.insert(route,label);
 }
 QString namedMtpChild(int row){
  const auto route=mtpChildFolder(row);if(!route.isEmpty())rememberMtpLabel(route,model.file(row),true);
  return route;
 }
 void rememberMtpLabels(const QString&uri,const QString&token){
  const auto mount=MtpSession::endpoint(uri);
  if(mtpLabelTokens.value(mount)!=token){
   for(auto i=mtpLabels.begin();i!=mtpLabels.end();){if(i.key().startsWith(mount+"/"))i=mtpLabels.erase(i);else ++i;}
   mtpLabelTokens.insert(mount,token);
  }
  for(int row=0,limit=qMin(8192,model.rowCount());row<limit;++row)if(model.dir(row)&&model.safe(row)&&model.object(row)){
   rememberMtpLabel(uri+"/"+QString::number(model.object(row)),model.file(row));
  }
 }
 void finishMtpView(const std::shared_ptr<MtpNavigation>&nav){
  if(!displayingMtp(nav)||nav->loading)return;
  if(!nav->error.isEmpty()){
   model.clear();model.setMutationAllowed(false);nav->presented=false;status->setText(nav->error);return;
  }
  const auto id=generation;
  model.load(nav->finalData,[this,nav,id](bool ok){
   if(!displayingMtp(nav)||id!=generation)return;
   if(!ok){nav->error="Invalid MTP listing — refresh to retry";model.clear();model.setMutationAllowed(false);status->setText(nav->error);return;}
   // Cached/background replies are only usable while this exact session
   // still owns the receipt. Otherwise never enable old object mutations.
   if(!mtp||nav->token!=mtp->token()||nav->receipt!=mtp->listingReceipt(nav->uri)){
    nav->error="Device listing changed — refresh to continue";nav->finalData.clear();model.clear();model.setMutationAllowed(false);status->setText(nav->error);return;
   }
   nav->presented=true;nav->finalData.clear();nav->batches.clear();nav->previewBytes=0;nav->previewCount=0;
   rememberMtpLabels(nav->uri,nav->token);
   const auto departed=nav->departedToken==nav->token?std::exchange(nav->departed,QString()):QString();
   nav->departed.clear();nav->departedToken.clear();
   commitDirectory(nav->uri,false,std::exchange(nav->historyCursor,-1),departed);
  });
 }
 // Numeric storage/object handles are owned by the issuing transport,
 // not the USB bus/device endpoint. Keep that authority across tab copies.
 QString mtpRouteToken(const QString&p)const{
  const auto mount=MtpSession::endpoint(p);if(!mtp||mount.isEmpty()||p==mount)return {};
  if(activeTab>=0&&activeTab<tabStates.size()){
   const auto nav=tabStates[activeTab].mtpNav;
   if(nav&&MtpSession::endpoint(nav->uri)==mount&&nav->uri!=mount)return nav->routeToken;
  }
  return mtp->matches(mount)?mtp->token():QString();
 }
 void enterMtp(QString p,bool record,bool force,int cursor,const QString&departedToken,const QString&routeToken){
  auto&state=tabStates[activeTab];auto nav=state.mtpNav;
  const bool reuse=!force&&nav&&nav->uri==p&&nav->routeToken==routeToken&&(nav->loading||(!nav->finalData.isEmpty()&&nav->error.isEmpty()&&mtp->token()==nav->token&&mtp->listingReceipt(p)==nav->receipt));
  if(!reuse){auto previous=nav;nav=std::make_shared<MtpNavigation>();nav->uri=p;nav->owner=generation;nav->routeToken=routeToken;
   if(!departedToken.isEmpty()&&path.startsWith(p+"/")){nav->departed=path;nav->departedToken=departedToken;}
   else if(restoringTab&&!force&&previous&&previous->uri==p&&!previous->departedToken.isEmpty()&&previous->departedToken==mtp->token()){
    // A background listing may have lost its receipt while another tab
    // scanned. Re-admit its original intent, never the cleared path of
    // restoreTab or a route belonging to a reconnected device.
    nav->departed=previous->departed;nav->departedToken=previous->departedToken;
    nav->historyCursor=previous->historyCursor;
   }
   state.mtpNav=nav;}
  else if(!mtpBusy)mtp->preferListing(nav->owner);
  if(cursor>=0)nav->historyCursor=cursor;nav->presented=false;model.beginPreview();model.setBase(p);gridDelegate->setDirectory(p);grid->selectionModel()->clear();
  path=p;pending=p;endDirectoryWatch();clearNavigationIntent();view=grid;views->setCurrentWidget(grid);commitHistory(p,record,cursor);updateLocation(p,true);
  status->setText("Loading device folder…");
  for(const auto&batch:nav->batches)model.appendPreview(batch);
  if(reuse){if(!nav->loading)finishMtpView(nav);else if(!mtpBusy&&!nav->started)startMtpNavigation(nav);return;}
  if(!mtpBusy)startMtpNavigation(nav);else status->setText("Waiting for current device transfer…");
 }
 void resumeMtpNavigation(){
  if(shuttingDown||mtpBusy||activeTab<0||activeTab>=tabStates.size())return;
  const auto nav=tabStates[activeTab].mtpNav;if(displayingMtp(nav)&&nav->loading&&!nav->started)startMtpNavigation(nav);
 }
 void startMtpNavigation(const std::shared_ptr<MtpNavigation>&nav){
  if(!nav||nav->started||shuttingDown||mtpBusy)return;nav->started=true;
  const auto p=nav->uri;const auto owner=nav->owner;std::weak_ptr<MtpNavigation> weak=nav;
  auto launch=[this,weak,p,owner]{
   auto current=weak.lock();if(shuttingDown||!current||current->issued)return;
   // A discovery worker can delay several tabs' launch callbacks. Only
   // the tab actually visible when discovery exits may request a listing;
   // otherwise a later background callback can supersede its foreground
   // queue or invalidate its receipt while the async model is loading.
   if(mtpBusy||!displayingMtp(current)){current->started=false;return;}
   if(p!=MtpSession::endpoint(p)&&(current->routeToken.isEmpty()||current->routeToken!=mtp->token())){
    current->loading=false;current->error="MTP folder belongs to a previous session — open the device root";finishMtpView(current);return;
   }
   current->issued=true;
   mtp->request("scan",p,{},[this,weak,p](QByteArray data){
    auto nav=weak.lock();if(!nav||shuttingDown)return;nav->loading=false;for(auto&t:tabStates)if(t.mtpNav&&t.mtpNav!=nav&&!t.mtpNav->loading)t.mtpNav->finalData.clear();nav->finalData=std::move(data);nav->token=mtp->token();nav->receipt=mtp->listingReceipt(p);nav->batches.clear();nav->previewBytes=0;
    if(displayingMtp(nav))finishMtpView(nav);
   },[this,weak](QString error){
    auto nav=weak.lock();if(!nav||shuttingDown)return;nav->loading=false;nav->error=error;nav->finalData.clear();nav->batches.clear();nav->previewBytes=0;
    if(displayingMtp(nav))finishMtpView(nav);
   },{},false,false,[this,weak](QByteArray batch){
    auto nav=weak.lock();if(!nav||shuttingDown||!nav->loading||batch.size()<4||batch.size()>512*1024||nav->previewBytes+batch.size()>4*1024*1024)return;
    const auto count=qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(batch.constData()));if(count>128||count>16384-nav->previewCount)return;
    nav->previewCount+=count;nav->previewBytes+=batch.size();nav->batches.append(batch);
    if(displayingMtp(nav)&&model.appendPreview(batch))status->setText(QString("Loading device folder… %1 items").arg(model.rowCount()));
   },owner,current->routeToken);
  };
  if(mtpProbe&&mtpProbe->state()!=QProcess::NotRunning){auto probe=mtpProbe;connect(probe,&QProcess::finished,this,[launch](int,QProcess::ExitStatus){launch();},Qt::SingleShotConnection);connect(probe,&QProcess::errorOccurred,this,[launch](QProcess::ProcessError e){if(e==QProcess::FailedToStart)launch();},Qt::SingleShotConnection);probe->terminate();QTimer::singleShot(500,probe,[probe]{if(probe&&probe->state()!=QProcess::NotRunning)probe->kill();});}else launch();
 }
 void navigate(QString p,bool record=true,bool force=false,int cursor=-1,QString inheritedMtpToken={}){mtpReadRetry.reset();clearDestinationDropFeedback();cancelArchiveDrag();++locationRequest;cancelArchiveLocation();if(activeUsage()){navigateUsage(p,record,force,cursor);return;}refreshUsageTool();if(grid)if(auto*old=grid->viewport()->findChild<QWidget*>("inlineFolderCreator")){old->hide();old->deleteLater();}if(p=="trash:"||p=="trash:/"||p=="trash:///")p=trashPath;else if(!archivePath(p)&&!trashBrowsePath(p))p=QDir::cleanPath(p);if(!p.startsWith('/')&&!p.startsWith("mtp:/")&&!archivePath(p)&&!trashBrowsePath(p)&&p!=trashPath)p=QDir(path).absoluteFilePath(p);rememberHistoryView(p);QString admittedMtpRouteToken;if(p.startsWith("mtp:/")&&mtp){const auto mount=MtpSession::endpoint(p);if(mount.isEmpty()){showOperationError("Invalid MTP location");return;}if(mtp->stoppingReadMount()==mount){
  // Tab restoration/new-tab admission starts with an empty path. The
  // previous tab may still own a local scan, model load or visible rows.
  // Install an inert route before returning: the cancellation is scoped
  // to the MTP worker, not permission to retain another tab's generation.
  if(path.isEmpty()){
   ++generation;cancelScan();model.cancelPendingLoad();debounce.stop();hideHover();cancelInlineRename();
   if(grid)grid->cancelRouteGesture();pendingViewRestore.reset();
   mtpListingToken.clear();mtpListingPath.clear();trashListingReceipts.clear();trashReceiptGeneration=0;trashReceiptPath.clear();
   path=p;pending=p;unavailableDirectory=p;endDirectoryWatch();clearNavigationIntent();
   tabStates[activeTab].mtpNav.reset();model.setMutationAllowed(false);model.clear();model.setBase(p);gridDelegate->setDirectory(p);
   grid->selectionModel()->clear();view=grid;views->setCurrentWidget(grid);commitHistory(p,record,cursor);updateLocation(p,true);
  }
  // Admit only a newly requested device root. Keep it at the Window
  // until the old worker is proven terminal; never queue numeric IDs.
  if(p==mount){mtpReadRetry=MtpReadRetry{path,mount,activeTabIdentity(),locationRequest,exposureEpoch,record,cursor};status->setText("Finishing cancelled device listing — reconnecting at device root…");}
  else status->setText("Device listing is stopping — refresh or open the device root after it ends.");
  return;
 }if(p!=mount){
  // History slots retain their own token even if another tab later sees
  // the same numeric route in a replacement transport.
  const auto&t=tabStates[activeTab];
  if(cursor>=0)admittedMtpRouteToken=t.mtpHistoryTokens.value(cursor);
  else if(restoringTab)admittedMtpRouteToken=t.mtpNav&&t.mtpNav->uri==p?t.mtpNav->routeToken:t.mtpHistoryTokens.value(pos);
  else admittedMtpRouteToken=inheritedMtpToken.isEmpty()?mtpRouteToken(p):inheritedMtpToken;
  if(!mtp->matches(mount)||admittedMtpRouteToken.isEmpty()||mtp->token()!=admittedMtpRouteToken){
   // Replace only the stale slot being visited; unrelated history and
   // fresh routes in other tabs must remain intact.
   auto&state=tabStates[activeTab];const int stale=cursor>=0?cursor:restoringTab?pos:-1;
   if(stale>=0&&stale<history.size()&&history.at(stale)==p){history[stale]=mount;state.mtpHistoryTokens.remove(stale);state.historyViews.remove(stale);cursor=stale;record=false;}
   else{record=true;cursor=-1;}
   p=mount;force=true;admittedMtpRouteToken.clear();
  }
 }}else{if(mtp&&!mtpBusy)mtp->leave();if(model.isPreviewing())model.clear();if(activeTab>=0&&activeTab<tabStates.size())tabStates[activeTab].mtpNav.reset();}if(!force&&p==path&&pending==path&&p!=unavailableDirectory&&p!=staleDirectoryIdentity){if(cursor>=0){commitHistory(p,record,cursor);updateLocation(p);}return;}const auto departedMtpToken=mtpListed()?mtp->token():QString();mtpListingToken.clear();mtpListingPath.clear();cancelScan();model.cancelPendingLoad();pendingRecord=record;pendingCursor=cursor;beginDirectoryWatch(p);if(p!=path){if(grid)grid->cancelRouteGesture();model.setMutationAllowed(false);cancelInlineRename();}
 if(p==trashPath){auto id=++generation;trashListingReceipts.clear();trashReceiptGeneration=0;trashReceiptPath.clear();pending=p;model.setMutationAllowed(p==path&&p!=unavailableDirectory&&p!=staleDirectoryIdentity);debounce.stop();cancelScan();job({"trash-list"},[=,this](QByteArray b){if(id!=generation)return;const int sortColumn=list->header()->sortIndicatorSection();const auto sortOrder=list->header()->sortIndicatorOrder();list->setSortingEnabled(false);
 trashModel.removeRows(0,trashModel.rowCount());static QMimeDatabase mime;
 for(auto v:QJsonDocument::fromJson(b).array()){
  auto o=v.toObject();const bool folder=o["dir"].toBool();const auto name=o["name"].toString(),stored=o["file"].toString(),original=o["original"].toString();
  const auto type=mime.mimeTypeForFile(name,QMimeDatabase::MatchExtension);
  const auto date=QDateTime::fromString(o["date"].toString(),Qt::ISODate);const auto bytes=quint64(o["size"].toInteger());
  auto*n=new TrashItem(folder?themed("folder"):mimeIcon(type),name);
  n->setData(stored,TrashPathRole);n->setData(o["identity"].toString(),TrashIdentityRole);n->setData(o["info_identity"].toString(),TrashInfoIdentityRole);n->setData(o["symlink"].toBool(),TrashSymlinkRole);n->setData(original,TrashOriginalRole);n->setData(name,TrashSortRole);n->setToolTip(original);
  if(!folder&&type.name().startsWith("image/"))n->setData(stored+":"+o["date"].toString()+":"+QString::number(bytes),TrashThumbKeyRole);
  auto*location=new TrashItem(QFileInfo(original).absolutePath());location->setData(location->text(),TrashSortRole);location->setToolTip(original);
  auto*deleted=new TrashItem(trashDateLabel(date));deleted->setData(date,TrashSortRole);deleted->setToolTip(o["date"].toString());
  auto*size=new TrashItem(folder?QString():QLocale().formattedDataSize(bytes));size->setData(QVariant::fromValue(bytes),TrashSortRole);size->setTextAlignment(Qt::AlignRight|Qt::AlignVCenter);
  QList<QStandardItem*> row{n,location,deleted,size};for(int col=0;col<row.size();++col){auto*i=row[col];i->setEditable(false);i->setDragEnabled(!stored.isEmpty()&&!o["identity"].toString().isEmpty());i->setData(folder,TrashFolderRole);if(col)i->setForeground(palette().brush(QPalette::PlaceholderText));}trashModel.appendRow(row);
 }
 list->setSortingEnabled(true);list->sortByColumn(qMax(0,sortColumn),sortOrder);const auto departed=path;const bool sourceChanged=path!=p||restoringTab;const int oldPos=pos;const auto oldCount=history.size();if(path!=p)list->selectionModel()->clear();path=p;pending=p;endDirectoryWatch();clearNavigationIntent();view=list;views->setCurrentWidget(list);commitHistory(p,record,cursor);queueTrashIcon();updateLocation(p,sourceChanged||pos!=oldPos||history.size()!=oldCount);restoreHistoryView(cursor,departed);status->setText(QString("%1 items in Trash").arg(trashModel.rowCount()));refreshDeferredDirectory();},false,[=,this]{navigationFailed(id);});return;}auto id=++generation;trashListingReceipts.clear();trashReceiptGeneration=0;trashReceiptPath.clear();pending=p;model.setMutationAllowed(p==path&&p!=unavailableDirectory&&p!=staleDirectoryIdentity);debounce.stop();cancelScan();status->setText(p==path?"Refreshing…":"Loading…");if(p.startsWith("mtp:/")&&mtp){enterMtp(p,record,force,cursor,departedMtpToken,admittedMtpRouteToken);return;}if(!force&&directoryCache.contains(p)){auto data=directoryCache.value(p);cacheLru.removeAll(p);cacheLru.append(p);model.load(data,[=,this](bool ok){if(id==generation){if(ok)commitDirectory(p,record,cursor);else{invalidate(p);navigationFailed(id,"Invalid cached directory data");}}});return;}const auto listingStamp=archivePath(p)?archiveStamp(archiveOuter(p)):QString();
 if(archivePath(p)&&listingStamp.isEmpty()){navigationFailed(id,"Archive no longer exists");return;}
 QStringList scanArgs{"scan",p};if(archivePath(p))scanArgs<<listingStamp;if(trashBrowsePath(p)){auto target=trashTarget(p);if(!target){failTrashNavigation(id,p,"Trash item no longer exists or changed");return;}scanArgs={"trash-browse",target->root.stored,target->root.identity,target->relative};if(!target->root.infoIdentity.isEmpty()){scanArgs[0]="trash-browse-receipts";scanArgs<<target->root.infoIdentity;}}
 auto*proc=new QProcess(this);proc->setObjectName("directoryScanWorker");scan=proc;connect(proc,&QProcess::finished,this,[=,this](int code,QProcess::ExitStatus st){auto data=proc->readAllStandardOutput();auto err=proc->readAllStandardError();if(scan==proc)scan=nullptr;proc->deleteLater();if(id!=generation)return;if(code||st!=QProcess::NormalExit){if(trashBrowsePath(p))failTrashNavigation(id,p,QString::fromUtf8(err).trimmed());else navigationFailed(id,QString::fromUtf8(err));return;}QByteArray receiptSidecar;
 if(scanArgs.value(0)=="trash-browse-receipts"){
  if(data.size()<12||!data.startsWith("MTR1")){failTrashNavigation(id,p,"Invalid Trash receipt listing");return;}
  const auto length=qFromLittleEndian<quint32>(data.constData()+4);
  if(length>8u*1024u*1024u||quint64(length)>quint64(data.size()-12)){failTrashNavigation(id,p,"Invalid Trash receipt listing");return;}
  receiptSidecar=data.mid(8,length);data.remove(0,8+qsizetype(length));
 }
 rememberDirectory(p,data);model.load(std::move(data),[=,this](bool ok){if(id!=generation)return;if(!ok){invalidate(p);if(trashBrowsePath(p))failTrashNavigation(id,p,"Invalid Trash directory data");else navigationFailed(id,"Invalid directory data");return;}if(archivePath(p)){archiveListingPath=p;archiveListingIdentity=listingStamp;}if(scanArgs.value(0)=="trash-browse-receipts"){trashListingReceipts=receiptSidecar;trashReceiptGeneration=id;trashReceiptPath=p;}else{trashListingReceipts.clear();trashReceiptGeneration=0;trashReceiptPath.clear();}commitDirectory(p,record,cursor);});});connect(proc,&QProcess::errorOccurred,this,[=,this](QProcess::ProcessError e){if(e==QProcess::FailedToStart){if(scan==proc)scan=nullptr;proc->deleteLater();if(id!=generation)return;if(trashBrowsePath(p))failTrashNavigation(id,p,proc->errorString());else navigationFailed(id,proc->errorString());}});proc->start(core,scanArgs);}
 QString selected()const{if(!stableRows())return {};if(auto*u=activeUsage())return u->selection().value(0);auto i=view->currentIndex();if(path==trashPath)return i.isValid()?trashModel.index(i.row(),0).data(Qt::UserRole).toString():QString();return i.isValid()&&model.safe(i.row())?(trashBrowsePath(path)?trashBrowseChild(path,model.file(i.row())):archivePath(path)?archiveChild(path,model.file(i.row())):QDir(path).filePath(model.file(i.row()))):QString();}
 void completeMtpReadRetry(){
  invalidateMtpClipboard();
  const auto retry=std::exchange(mtpReadRetry,std::nullopt);
  if(!retry){devices();return;}
  QTimer::singleShot(0,this,[this,retry]{
   if(shuttingDown)return;
   if(visualExposed&&mtp&&!mtp->isOpen()&&!mtpBusy&&path==retry->route&&
      activeTabIdentity()==retry->tab&&locationRequest==retry->location&&exposureEpoch==retry->exposure&&
      ownedMtpClipboard.isEmpty()&&ownedMtpDrag.isEmpty()&&mtpDeferredRelease.isEmpty()){
    // The old session's numeric storage/object IDs are no longer
    // authoritative. Reconnect at the known device root, never replay them.
    navigate(retry->mount,retry->record,true,retry->cursor);devices(false);
   }else devices();
  });
 }
 bool recoverLoadingMtp(){
  if(!mtp||!path.startsWith("mtp:/")||activeTab<0||activeTab>=tabStates.size())return false;
  if(mtp->stoppingReadListing()){
   status->setText(mtp->stoppingReadMount()==MtpSession::endpoint(path)?
    QStringLiteral("Cancelling device folder listing — reconnecting at device root…"):
    QStringLiteral("Waiting for the previous device listing to stop…"));
   return true;
  }
  const auto nav=tabStates[activeTab].mtpNav;
  if(!displayingMtp(nav)||!nav->loading||!nav->issued)return false;
  if(!ownedMtpClipboard.isEmpty()||!ownedMtpDrag.isEmpty()||!mtpDeferredRelease.isEmpty()){
   showOperationError("Device folder is still loading; restarting would invalidate copied or dragged items. Keep waiting or copy something else first.");
   return true;
  }
  const auto retry=MtpReadRetry{path,MtpSession::endpoint(path),activeTabIdentity(),locationRequest,exposureEpoch};
  const auto result=mtp->cancelReadListing(nav->owner);
  if(result==MtpSession::ListingCancel::NoMatch)return false;
  if(result==MtpSession::ListingCancel::Protected){
   showOperationError("Device folder is still loading; cannot restart while another device operation owns the session.");
   return true;
  }
  mtpReadRetry=retry;status->setText("Cancelling device folder listing — reconnecting at device root…");return true;
 }
 void refresh(bool explicitRetry=false){if(mtpBusy){markDirectoryDirty();return;}if(activeUsage()){if(!path.isEmpty())navigateUsage(path,false,true);return;}if(!visualExposed){markDirectoryDirty();return;}if(explicitRetry&&recoverLoadingMtp())return;if(mtp&&path.startsWith("mtp:/")&&mtp->stoppingReadListing())return;if(!pending.isEmpty()&&pending!=path)return;gridDelegate->invalidate();model.invalidateMime();invalidate(path);navigate(path,false,true);queueUsageDeviceRefresh();queueTrashIcon();}
 void requestMtpDiscovery(){
  if(shuttingDown)return;
  mtpDetectPending=true;
  if(!visualExposed){devicesDirty=true;detectDevicesDirty=true;return;}
  if(mtpProbe||(mtp&&mtp->isOpen()))return;
  const auto epoch=exposureEpoch;
  ++deviceQueries;
  job({"mtp-detect"},[this,epoch](QByteArray bytes){
   --deviceQueries;
   if(!visualExposed){devicesDirty=true;detectDevicesDirty=true;return;}
   if(epoch!=exposureEpoch)return;
   // Publish only an exact, complete discovery snapshot. A failed or
   // malformed reply is not an empty device list; preserve known rows.
   QJsonParseError error;const auto snapshot=QJsonDocument::fromJson(bytes,&error);
   if(error.error!=QJsonParseError::NoError||!snapshot.isArray())return;
   QHash<QString,QString> discovered;
   for(const auto&value:snapshot.array()){
    if(!value.isObject())return;
    const auto obj=value.toObject();const auto mount=obj.value("mount").toString(),label=obj.value("label").toString();
    if(!obj.value("mount").isString()||!obj.value("label").isString()||mount.isEmpty()||
       MtpSession::endpoint(mount)!=mount||label.isEmpty()||discovered.contains(mount))return;
    discovered.insert(mount,label);
   }
   auto*root=devicesGroup;QHash<QString,QTreeWidgetItem*> existing;QList<QTreeWidgetItem*> duplicate;
   for(int i=0;i<root->childCount();++i){
    auto*item=root->child(i);const auto mount=item->data(0,Qt::UserRole).toString();
    if(!mount.startsWith("mtp:/")||!item->data(0,Qt::UserRole+1).toString().isEmpty())continue;
    if(existing.contains(mount))duplicate.append(item);else existing.insert(mount,item);
   }
   // Preserve item identities for the still-attached devices and append
   // new ones in the native result order. Block rows are never touched.
   for(const auto&value:snapshot.array()){
    const auto obj=value.toObject();const auto mount=obj.value("mount").toString(),label=discovered.value(mount);
    auto*item=existing.take(mount);if(!item)item=new QTreeWidgetItem(root);
    item->setText(0,label);item->setData(0,Qt::UserRole,mount);rememberMtpLabel(mount,label,true);
    setSidebarIcon(item,"smartphone");
   }
   for(auto*item:existing)delete item;
   for(auto*item:duplicate)delete item;
   root->setExpanded(true);
  },true,[this]{--deviceQueries;});
 }
 void devices(bool detectMtp=true){
  if(!visualExposed){devicesDirty=true;detectDevicesDirty|=detectMtp;return;}
  const auto epoch=exposureEpoch,request=++blockDeviceGeneration;++deviceQueries;
  job({"devices"},[this,epoch,request](QByteArray b){
   --deviceQueries;if(!visualExposed){devicesDirty=true;return;}
   // A later refresh is authoritative even if it fails. Retain the last
   // good snapshot, never apply an older in-flight result afterwards.
   if(epoch!=exposureEpoch||request!=blockDeviceGeneration)return;
   QJsonParseError error;const auto snapshot=QJsonDocument::fromJson(b,&error);
   if(error.error!=QJsonParseError::NoError||!snapshot.isArray())return;
   // Validate every row before touching the sidebar. Missing identities
   // must not become permanent untracked rows, and duplicates must not
   // consume an existing item twice or replace the dedicated Root item.
   auto canonicalDevice=[](const QString&v){return v.startsWith("/dev/")&&!v.contains(QChar::Null)&&QDir::cleanPath(v)==v;};
   QHash<QString,qsizetype> positions;QList<QJsonObject> normalized;bool hasRoot=false;
   for(const auto&value:snapshot.array()){
    if(!value.isObject())return;
    auto o=value.toObject();
    const auto device=o.value("path"),mountValue=o.value("mount"),name=o.value("label");
    if(!device.isString()||!mountValue.isString()||!name.isString())return;
    const auto key=device.toString(),mount=mountValue.toString();
    if(!canonicalDevice(key)||
       (!mount.isEmpty()&&(!QDir::isAbsolutePath(mount)||mount.contains(QChar::Null)))||
       name.toString().isEmpty()||name.toString().contains(QChar::Null))return;
    for(const auto field:{"protected","removable","eject_ready"})
     if(o.contains(field)&&!o.value(field).isBool())return;
    for(const auto field:{"total","used","available"}){
     const auto n=o.value(field);
     if(o.contains(field)&&(!n.isDouble()||!std::isfinite(n.toDouble())||n.toDouble()<0))return;
    }
    // lsblk can return a null display size. No authority is derived from it.
    if(o.value("size").isNull())o.remove("size");
    for(const auto field:{"size","filesystem","icon","eject_kind","eject_target"})
     if(o.contains(field)&&!o.value(field).isString())return;
    // Never advertise destructive authorization from an invalid target
    // or an unknown removal mechanism, including a single-row snapshot.
    const auto ejectKind=o.value("eject_kind").toString(),ejectTarget=o.value("eject_target").toString();
    if((ejectKind!="usb"&&ejectKind!="optical")||!canonicalDevice(ejectTarget)){
     o.insert("eject_kind",QString());o.insert("eject_target",QString());o.insert("eject_ready",false);
    }
    const auto found=positions.constFind(key);
    if(found==positions.cend()){
     if(mount=="/"&&hasRoot)return;
     hasRoot|=mount=="/";positions.insert(key,normalized.size());normalized.append(std::move(o));continue;
    }
    // lsblk --tree may repeat a device beneath several parents. Its
    // identity must agree; inherited safety flags may legitimately differ.
    // Keep the first display/accounting sample (statvfs can change during
    // enumeration), OR protection, and never authorize an ambiguous eject.
    auto&prior=normalized[*found];
    for(const auto field:{"mount","label","filesystem"})
     if(prior.value(field)!=o.value(field))return;
    prior.insert("protected",prior.value("protected").toBool()||o.value("protected").toBool());
    prior.insert("removable",prior.value("removable").toBool()||o.value("removable").toBool());
    const auto kind=prior.value("eject_kind").toString(),target=prior.value("eject_target").toString();
    if(kind.isEmpty()||target.isEmpty()||kind!=o.value("eject_kind").toString()||
       target!=o.value("eject_target").toString()){
     prior.insert("eject_kind",QString());prior.insert("eject_target",QString());prior.insert("eject_ready",false);
    }else prior.insert("eject_ready",prior.value("eject_ready").toBool()&&o.value("eject_ready").toBool());
   }
   auto*root=devicesGroup;auto*rootPlace=root->child(0);bool rootFound=false;QHash<QString,QTreeWidgetItem*> existing;QList<QTreeWidgetItem*> duplicates;for(int j=0;j<root->childCount();++j){auto*i=root->child(j);if(i==rootPlace)continue;auto key=i->data(0,Qt::UserRole+1).toString();if(!key.isEmpty()){if(existing.contains(key))duplicates.append(i);else existing.insert(key,i);}}for(const auto&o:normalized){auto mount=o["mount"].toString();auto*i=mount=="/"?rootPlace:existing.take(o["path"].toString());if(!i)i=new QTreeWidgetItem(root);if(mount=="/"){rootFound=true;i->setText(0,"Root");}else i->setText(0,o["label"].toString());i->setData(0,Qt::UserRole,mount);i->setToolTip(0,mount.isEmpty()?o["size"].toString()+" · Not mounted":mount+"\n"+QLocale().formattedDataSize(o["available"].toDouble())+" free of "+QLocale().formattedDataSize(o["total"].toDouble()));i->setData(0,Qt::UserRole+1,o["path"].toString());i->setData(0,Qt::UserRole+2,o["protected"].toBool());i->setData(0,Qt::UserRole+3,o["total"].toDouble());i->setData(0,Qt::UserRole+4,o["used"].toDouble());i->setData(0,Qt::UserRole+5,o["available"].toDouble());i->setData(0,Qt::UserRole+14,o["eject_kind"].toString());i->setData(0,Qt::UserRole+15,o["eject_ready"].toBool());i->setData(0,Qt::UserRole+16,o["size"].toString());i->setData(0,Qt::UserRole+17,o["filesystem"].toString());setSidebarIcon(i,o["icon"].toString(mount=="/"?"drive-harddisk-root":o["removable"].toBool()?"drive-removable-media":"drive-harddisk"),style()->standardIcon(QStyle::SP_DriveHDIcon));}for(auto*i:existing)delete i;for(auto*i:duplicates)delete i;if(!rootFound){rootPlace->setData(0,Qt::UserRole,QStringLiteral("/"));rootPlace->setData(0,Qt::UserRole+2,true);for(int role:{1,3,4,5,14,15,16,17})rootPlace->setData(0,Qt::UserRole+role,QVariant());rootPlace->setToolTip(0,"/");setSidebarIcon(rootPlace,"drive-harddisk-root",style()->standardIcon(QStyle::SP_DriveHDIcon));}root->setExpanded(true);if(path.startsWith('/')){for(int j=0;j<root->childCount();++j){auto*i=root->child(j);if(i->data(0,Qt::UserRole).toString()==path){side->setCurrentItem(i);break;}}}
  },false,[this]{--deviceQueries;});
  // Block enumeration may fail or stall independently of USB/MTP.
  // Neither job owns the other's lifetime or sidebar rows.
  if(detectMtp)requestMtpDiscovery();
 }
 void renderTrashPreview(const QString&name,bool symlink,QByteArray bytes={},quint64 total=0){
  auto*d=new QDialog(this);d->setAttribute(Qt::WA_DeleteOnClose);d->setObjectName("trashReadOnlyPreview");d->setWindowTitle(name+QStringLiteral(" — Trash preview"));bool contentView=false;
  auto*l=new QVBoxLayout(d);auto*title=new QLabel(name,d);title->setTextFormat(Qt::PlainText);title->setWordWrap(true);l->addWidget(title);
  if(symlink){auto*note=new QLabel(QStringLiteral("Symbolic link. Restore explicitly before opening its target."),d);note->setWordWrap(true);l->addWidget(note);}
  else{
   const auto prefix=bytes.first(qMin<qsizetype>(bytes.size(),65536));QString mime=QMimeDatabase().mimeTypeForData(prefix).name();bool shown=false;
   // All content comes from the backend's verified no-follow descriptor.
   // Do not hand the deleted object's filesystem path to Qt or external apps.
   if(mime.startsWith("image/")&&mime!="image/svg+xml"&&total<=32*1024*1024&&quint64(bytes.size())==total){
    QBuffer buffer(&bytes);buffer.open(QIODevice::ReadOnly);QImageReader reader(&buffer);auto size=reader.size();
    if(size.isValid()&&size.width()<=8192&&size.height()<=8192){const QFontMetrics fm(d->font());auto cap=QSize(qMax(100,width()*3/5),qMax(80,height()*3/5)).boundedTo(QSize(fm.averageCharWidth()*64,fm.lineSpacing()*18));size.scale(cap,Qt::KeepAspectRatio);reader.setScaledSize(size);auto im=reader.read();if(!im.isNull()){auto*pic=new QLabel(d);pic->setPixmap(QPixmap::fromImage(im));pic->setAlignment(Qt::AlignCenter);l->addWidget(pic,1);shown=true;contentView=true;}}
   }
   if(!shown&&(mime.startsWith("text/")||mime=="application/x-zerosize"||mime=="application/json")){
    auto*text=new QPlainTextEdit(d);ThinScrollStyle::install(text);text->setObjectName("trashPreviewText");text->setReadOnly(true);text->setPlainText(QString::fromUtf8(prefix));l->addWidget(text,1);shown=true;contentView=true;if(total>quint64(prefix.size()))l->addWidget(new QLabel(QStringLiteral("First 64 KiB only"),d));
   }
   if(!shown)l->addWidget(new QLabel(QStringLiteral("No safe preview for this file type. Restore explicitly to open it."),d));
  }
  auto*buttons=new QDialogButtonBox(QDialogButtonBox::Close,d);connect(buttons,&QDialogButtonBox::rejected,d,&QDialog::close);l->addWidget(buttons);fitNaturalDialog(d,this,contentView?58:0,contentView?17:0);d->show();
 }
 void requestTrashPreview(const TrashBrowseRoot&root,const QString&relative,const QString&name,bool symlink){
  if(!visualExposed){deferredTrashPreview=DeferredTrashPreview{root,relative,name,path,symlink,generation};return;}
  if(symlink){renderTrashPreview(name,true);return;}if(root.stored.isEmpty()||root.identity.isEmpty())return;
  const auto source=path;const auto id=generation;auto valid=[this,source,id]{return stableRows()&&path==source&&generation==id;};
  job({"trash-browse-preview",root.stored,root.identity,relative,"prefix"},[=,this](QByteArray raw){
   if(!valid()||raw.size()<8)return;if(!visualExposed){deferredTrashPreview=DeferredTrashPreview{root,relative,name,source,symlink,id};return;}const auto total=qFromLittleEndian<quint64>(raw.constData());auto bytes=raw.mid(8);if(quint64(bytes.size())>total)return;
   const auto mime=QMimeDatabase().mimeTypeForData(bytes).name();
   if(mime.startsWith("image/")&&mime!="image/svg+xml"&&total<=32*1024*1024&&quint64(bytes.size())<total){
    job({"trash-browse-preview",root.stored,root.identity,relative,"full"},[=,this](QByteArray full){if(!valid()||full.size()<8)return;if(!visualExposed){deferredTrashPreview=DeferredTrashPreview{root,relative,name,source,symlink,id};return;}const auto size=qFromLittleEndian<quint64>(full.constData());auto data=full.mid(8);if(quint64(data.size())<=size)renderTrashPreview(name,false,std::move(data),size);});return;
   }
   renderTrashPreview(name,false,std::move(bytes),total);
  });
 }
 void previewTrash(const QModelIndex&i){
  if(!i.isValid()||i.model()!=&trashModel)return;const auto item=trashModel.index(i.row(),0);TrashBrowseRoot root{item.data(TrashPathRole).toString(),item.data(TrashIdentityRole).toString(),item.data().toString(),item.data(TrashInfoIdentityRole).toString()};
  if(item.data(TrashFolderRole).toBool()){auto uri=trashRootRoute(root);if(!uri.isEmpty())navigate(uri);return;}
  requestTrashPreview(root,{},root.label,item.data(TrashSymlinkRole).toBool());
 }
 void activate(QModelIndex i){if(!stableRows()||!i.isValid())return;if(path==trashPath){previewTrash(i);return;}if(trashBrowsePath(path)){if(!model.safe(i.row()))return;const auto name=model.file(i.row()),child=trashBrowseChild(path,name);if(model.dir(i.row())&&!model.symlink(i.row()))navigate(child);else if(auto target=trashTarget(child))requestTrashPreview(target->root,target->relative,name,model.symlink(i.row()));return;}if(path.startsWith("mtp:/")){if(!mtpListed()||!model.safe(i.row())||!model.object(i.row()))return;if(model.dir(i.row())){navigate(namedMtpChild(i.row()));}else if(model.safe(i.row())){const auto bytes=model.fileSize(i.row());QStorageInfo storage(archiveFiles?archiveFiles->path():QDir::tempPath());if(bytes>8ull*1024*1024*1024||storage.isValid()&&storage.bytesAvailable()>=0&&bytes>quint64(storage.bytesAvailable())){showOperationError("File is too large for a private preview; use Copy to download it");return;}auto dest=temporaryArchiveFile(model.file(i.row()));if(dest.isEmpty())return;auto origin=path;auto uri=path.split('/').mid(0,4).join('/')+"/"+QString::number(model.object(i.row()));job({"mtp-get",uri,dest},[this,dest,origin](auto){if(archiveFile(dest)){archiveOrigins.insert(dest,origin);if(path==origin)navigate(archiveRoot(dest));else showOperationError("Archive downloaded; reopen it from the device to browse");}else openLocalFiles({dest},false);});}return;}
 if(archivePath(path)){if(!model.safe(i.row()))return;const auto name=model.file(i.row());const auto child=archiveChild(path,name);if(model.dir(i.row()))navigate(child);else if(archiveFile(name))navigate(child+"!/");else {const auto receipt=archiveActionReceipt();if(!receipt){showOperationError("Archive selection changed; refresh and try again");return;}if(!admitArchiveAction(*receipt))return;auto dest=temporaryArchiveFile(name);if(!dest.isEmpty())job({"archive-member",child,dest,receipt->identity},[this,dest](auto){openLocalFiles({dest},false);});}return;}if(!model.safe(i.row())){status->setText("Filename cannot be represented safely");return;}auto p=QDir(path).filePath(model.file(i.row()));if(model.dir(i.row()))navigate(p);else if(archiveFile(p))browseArchive(p);else activateLocalFile(p);}
 void bulkRename(QString previewProgram={}){
  auto paths=selection();if(paths.size()<2)return;
  if(previewProgram.isEmpty())previewProgram=core;
  auto*d=new QDialog(this);d->setAttribute(Qt::WA_DeleteOnClose);d->setWindowTitle("Bulk Rename");d->setObjectName("bulkRenameDialog");
  auto*l=new QVBoxLayout(d);auto*pattern=new QLineEdit("{name}-{n}");auto*help=new QLabel("Pattern: {name} = original name, {n} = sequence number",d);help->setWordWrap(true);help->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);help->setMinimumWidth(0);l->addWidget(help);l->addWidget(pattern);pattern->setAccessibleName("Rename pattern");
  auto*preview=new QPlainTextEdit;ThinScrollStyle::install(preview);preview->setReadOnly(true);l->addWidget(preview);
  auto*buttons=new QDialogButtonBox(QDialogButtonBox::Apply|QDialogButtonBox::Cancel);l->addWidget(buttons);auto*apply=buttons->button(QDialogButtonBox::Apply);apply->setEnabled(false);
  // Process lifetime is independent of the dialog. QProcess destruction can
  // block waiting for a still-running child, even when the dialog uses DeleteOnClose.
  auto*p=new QProcess(this);p->setObjectName("bulkRenameWorker");
  auto*timer=new QTimer(d);timer->setObjectName("bulkRenameDebounce");timer->setSingleShot(true);timer->setInterval(200);
  struct PreviewState{quint64 generation=1,running=0,approved=0;bool ready=false;};
  auto state=std::make_shared<PreviewState>();
  auto launch=[=]{
   if(!state->ready||state->running||p->state()!=QProcess::NotRunning)return;
   state->ready=false;state->running=state->generation;
   QStringList args{"bulk-rename-preview",pattern->text()};args+=paths;
   p->start(previewProgram,args);
  };
  auto settle=[=](bool success,QString text){
   const auto generation=std::exchange(state->running,quint64(0));
   if(generation&&generation==state->generation){
    preview->setPlainText(text);state->approved=success?generation:0;apply->setEnabled(success);
   }
   // A debounce that expired while busy leaves one pending generation, not
   // a timer polling the process. A newer edit can still revoke readiness.
   launch();
  };
  connect(pattern,&QLineEdit::textChanged,d,[=]{
   ++state->generation;state->approved=0;state->ready=false;apply->setEnabled(false);preview->setPlainText("Preparing preview…");timer->start();
  });
  connect(timer,&QTimer::timeout,d,[=]{state->ready=true;launch();});
  connect(p,&QProcess::finished,d,[=](int code,QProcess::ExitStatus exit){
   const auto output=p->readAllStandardOutput();const auto diagnostics=p->readAllStandardError();
   bool success=code==0&&exit==QProcess::NormalExit;QStringList rows;auto lines=output.split('\n');
   if(success)for(const auto&line:lines){if(line.isEmpty())continue;auto o=QJsonDocument::fromJson(line).object();
    if(!o["from"].isString()||!o["to"].isString()){success=false;break;}
    rows<<QFileInfo(o["from"].toString()).fileName()+" → "+QFileInfo(o["to"].toString()).fileName();
   }
   success=success&&rows.size()==paths.size();
   settle(success,success?rows.join('\n'):diagnostics.isEmpty()?QStringLiteral("Could not prepare a complete rename preview."):QString::fromUtf8(diagnostics));
  });
  connect(p,&QProcess::errorOccurred,d,[=](QProcess::ProcessError e){if(e==QProcess::FailedToStart)settle(false,p->errorString());});
  connect(apply,&QPushButton::clicked,d,[=,this]{
   if(state->approved!=state->generation||state->running||!apply->isEnabled())return;
   QStringList args{"bulk-rename",pattern->text()};args+=paths;job(args,[this](auto){refresh();});d->close();
  });
  connect(buttons,&QDialogButtonBox::rejected,d,&QDialog::close);
  connect(d,&QDialog::finished,d,[=]{
   timer->stop();retireReadWorker(p,d);
  });
  preview->setPlainText("Preparing preview…");timer->start();fitNaturalDialog(d,this,60,17);d->show();
 }

 QString temporaryArchiveFile(const QString&name){if(!archiveFiles)archiveFiles=std::make_shared<QTemporaryDir>();if(!archiveFiles->isValid()||name.isEmpty()||name=="."||name==".."||name.contains('/')){showOperationError("Cannot create private archive preview");return {};}QTemporaryDir folder(archiveFiles->filePath("member-XXXXXX"));if(!folder.isValid()){showOperationError("Cannot create private archive preview");return {};}folder.setAutoRemove(false);return folder.filePath(name);}
 void browseArchive(QString target){navigate(archivePath(target)?target+"!/":archiveRoot(target));}
 struct ArchiveActionReceipt{QString route,identity;quint64 generation,tab;};
 std::optional<ArchiveActionReceipt> archiveActionReceipt()const{
  if(!stableRows()||!archivePath(path)||archiveListingPath!=path||archiveListingIdentity.isEmpty())return {};
  return ArchiveActionReceipt{path,archiveListingIdentity,generation,activeTabIdentity()};
 }
 bool admitArchiveAction(const ArchiveActionReceipt&receipt){
  if(!shuttingDown&&stableRows()&&path==receipt.route&&generation==receipt.generation&&activeTabIdentity()==receipt.tab&&
     archiveListingPath==receipt.route&&archiveListingIdentity==receipt.identity&&archiveStamp(archiveOuter(path))==receipt.identity)return true;
  showOperationError("Archive selection changed; refresh and try again");return false;
 }
 void extractArchiveMember(QString source,const ArchiveActionReceipt&receipt){
  if(!admitArchiveAction(receipt))return;
  const auto dst=chooseLocalDestination(this,"Extract file",QDir::home().filePath(archiveLabel(source)));
  if(!dst.isEmpty()&&admitArchiveAction(receipt))job({"archive-member",source,dst,receipt.identity});
 }
 void extractArchive(QString source,bool trashSource=false,bool chooseDestination=false,QString expected={},std::optional<ArchiveActionReceipt> receipt={}){
  if(receipt&&!admitArchiveAction(*receipt))return;
  const auto outer=archiveOuter(source);if(outer.isEmpty()){showOperationError("Invalid archive location");return;}
  auto dest=archiveOrigins.value(outer,QFileInfo(outer).absolutePath());
  if(!dest.startsWith('/')){dest=QDir::homePath();chooseDestination=true;}
  if(chooseDestination){dest=chooseLocalDirectory(this,"Extract to Folder",dest);if(dest.isEmpty())return;}
  if(receipt&&!admitArchiveAction(*receipt))return;
  const auto original=QFileInfo(outer).absolutePath();
  if(trashSource&&(expected.isEmpty()||trashActionIdentity(outer)!=expected)){showOperationError("Archive changed since action was offered; source retained");return;}
  QStringList args{"archive-extract-here",source,dest,trashSource?"trash":"keep"};if(trashSource)args<<expected;else if(receipt)args<<receipt->identity;
  // Publication precedes optional checked Trash. A terminal failure or
  // cancellation may therefore have committed files or changed the source
  // directory. Reconcile conservatively without granting success to a
  // failed task or inferring publication from a diagnostic string.
  auto reconcile=[this,dest,original,trashSource]{
   invalidate(dest);if(trashSource&&original!=dest)invalidate(original);
   if(usageSession){usageSession->invalidate(dest,true);if(trashSource&&original!=dest)usageSession->invalidate(original,true);}
   if(path==dest||(trashSource&&path==original))refresh();else if(trashSource)queueTrashIcon();
  };
  job(args,[this,reconcile](auto bytes){
   reconcile();status->setText(QString("Extracted to %1").arg(QString::fromUtf8(bytes).trimmed()));
  },false,reconcile);
 }

 void launchLocalFile(LocalLaunch::File file,bool terminal=false){
  if(shuttingDown||!file.runnable())return;
  // Inspection and startup can involve a slow mounted filesystem. Keep the
  // explicit revalidation and actual process launch off the UI thread.
  auto*worker=new QFutureWatcher<QString>(this);
  connect(worker,&QFutureWatcherBase::finished,this,[this,worker]{auto error=worker->result();worker->deleteLater();if(!error.isEmpty())showOperationError(error);});
  worker->setFuture(QtConcurrent::run([file=std::move(file),terminal]{return LocalLaunch::launch(file,terminal);}));
 }
 void askRunLocalFile(const LocalLaunch::File& file){
  auto*d=new QMessageBox(QMessageBox::Question,file.kind==LocalLaunch::Kind::Desktop?"Launch application?":"Executable script",QStringLiteral("Open as text or run this file?"),QMessageBox::NoButton,this);
  d->setAttribute(Qt::WA_DeleteOnClose);d->setTextFormat(Qt::PlainText);
  d->setInformativeText(QFileInfo(file.path).fileName());
  auto*edit=d->addButton("Open as Text",QMessageBox::AcceptRole);
  auto*run=d->addButton("Run",QMessageBox::ActionRole);
  auto*terminal=file.terminalAvailable?d->addButton("Run in Terminal",QMessageBox::ActionRole):nullptr;
  auto*cancel=d->addButton(QMessageBox::Cancel);d->setDefaultButton(edit);d->setEscapeButton(cancel);
  connect(d,&QMessageBox::finished,this,[this,d,file,edit,run,terminal]{auto*button=d->clickedButton();if(button==edit)openLocalFiles({file.path},true,true);else if(button==run||(terminal&&button==terminal))launchLocalFile(file,button==terminal);});
  d->QDialog::open();
 }
 struct LocalProbe{QString path;quint64 generation,serial;QFuture<LocalLaunch::File> future;};
 std::optional<LocalProbe> localProbe;quint64 localProbeSerial=0;
 QFuture<LocalLaunch::File> probeLocalFile(const QString&file){
  if(localProbe&&localProbe->path==file&&localProbe->generation==generation&&localProbe->future.isRunning())return localProbe->future;
  const auto serial=++localProbeSerial;
  auto future=QtConcurrent::run([file]{return LocalLaunch::inspect(file);});
  localProbe=LocalProbe{file,generation,serial,future};
  auto*cleanup=new QFutureWatcher<LocalLaunch::File>(this);
  connect(cleanup,&QFutureWatcherBase::finished,this,[this,cleanup,serial]{if(localProbe&&localProbe->serial==serial)localProbe.reset();cleanup->deleteLater();});
  cleanup->setFuture(future);return future;
 }
 void openInspectedLocalContext(QFuture<LocalLaunch::File> future){
  if(shuttingDown)return;auto*worker=new QFutureWatcher<LocalLaunch::File>(this);
  connect(worker,&QFutureWatcherBase::finished,this,[this,worker]{
   const auto f=worker->result();worker->deleteLater();if(shuttingDown)return;
   if(f.kind==LocalLaunch::Kind::Script||f.kind==LocalLaunch::Kind::Desktop)openLocalFiles({f.path},true,true);
   else if(f.runnable())launchLocalFile(f);else openLocalFiles({f.path});
  });worker->setFuture(future);
 }
 void activateLocalFile(QString file){
  if(shuttingDown)return;
  auto*worker=new QFutureWatcher<LocalLaunch::File>(this);
  connect(worker,&QFutureWatcherBase::finished,this,[this,worker]{
   const auto file=worker->result();worker->deleteLater();if(shuttingDown)return;
   if(file.runnable()){
    if(file.kind==LocalLaunch::Kind::Binary)launchLocalFile(file);
    else askRunLocalFile(file);
   }else openLocalFiles({file.path},true,file.kind==LocalLaunch::Kind::Script||file.kind==LocalLaunch::Kind::Desktop);
  });
  worker->setFuture(probeLocalFile(file));
 }
 void openLocalFiles(QStringList targets,bool allowChooser=true,bool textOnly=false){
  targets.removeDuplicates();if(targets.isEmpty()||shuttingDown)return;
  auto*worker=new QFutureWatcher<DesktopApps::OpenResult>(this);
  connect(worker,&QFutureWatcherBase::finished,this,[this,worker,allowChooser,textOnly]{
   const auto result=worker->result();worker->deleteLater();if(shuttingDown)return;
   if(!result.error.isEmpty())showOperationError(result.error);
   if(!result.missing.isEmpty()){
    if(allowChooser)openWith(result.missing,{}, {},textOnly);
    else showOperationError("No default application for this preview; copy the file locally and choose Open With.");
   }
  });
  // Keep the private extracted/downloaded preview alive while asynchronous
  // default resolution and launch are in progress, even if Window closes.
  auto lease=allowChooser?std::shared_ptr<QTemporaryDir>{}:archiveFiles;
  worker->setFuture(QtConcurrent::run([targets=std::move(targets),lease=std::move(lease),textOnly,allowChooser]{
   // Never activate a private extracted/downloaded desktop entry or script;
   // show text safely even when the device/archiver preserved execute bits.
   bool asText=textOnly;
   if(!allowChooser&&targets.size()==1){auto f=LocalLaunch::inspect(targets.first(),false);if(f.kind==LocalLaunch::Kind::Binary)return DesktopApps::OpenResult{{},QStringLiteral("Executable preview disabled; copy the file locally before running it.")};asText|=f.kind==LocalLaunch::Kind::Desktop||f.kind==LocalLaunch::Kind::Script||targets.first().endsWith(".desktop",Qt::CaseInsensitive);}
   return DesktopApps::openDefaults(targets,asText);
  }));
 }
 void openWith(QStringList targets,QString associationType={},std::function<void()> changed={},bool textOnly=false){

  targets.removeDuplicates();if(targets.isEmpty()||(!associationType.isEmpty()&&targets.size()!=1))return;
  const bool settingDefault=!associationType.isEmpty();
  auto*d=new QDialog(this);d->setAttribute(Qt::WA_DeleteOnClose);d->setWindowTitle(settingDefault?"Change Default Application":"Open With");d->setObjectName("openWithDialog");
  auto*l=new QVBoxLayout(d);const auto scopeText=settingDefault?QString("Default application for all %1 files").arg(associationType):targets.size()==1?QFileInfo(targets.first()).fileName():QString("%1 files").arg(targets.size());auto*scope=new ElidedScope(scopeText,d);scope->setAccessibleName(scopeText);l->addWidget(scope);
  auto*search=new QLineEdit(d);search->setPlaceholderText("Find an application…");search->setClearButtonEnabled(true);search->addAction(themed("edit-find"),QLineEdit::LeadingPosition);l->addWidget(search);
  auto*apps=new QListWidget(d);apps->setObjectName("openWithApps");apps->setUniformItemSizes(true);ThinScrollStyle::install(apps);l->addWidget(apps,1);
  auto*status=new QLabel("Finding installed applications…",d);status->setTextFormat(Qt::PlainText);status->setWordWrap(true);l->addWidget(status);
  auto*buttons=new QDialogButtonBox(QDialogButtonBox::Open|QDialogButtonBox::Cancel,d);l->addWidget(buttons);auto*open=buttons->button(QDialogButtonBox::Open);if(settingDefault)open->setText("Set Default");open->setEnabled(false);
  auto choices=std::make_shared<DesktopApps::Choices>();
  auto filter=[=](const QString&q){
   QListWidgetItem*first=nullptr,*otherHeader=nullptr;bool otherVisible=false;
   for(int i=0;i<apps->count();++i){auto*item=apps->item(i);int index=item->data(Qt::UserRole).toInt();if(index<0){otherHeader=item;continue;}const auto&c=choices->apps.at(index);bool match=c.name.contains(q,Qt::CaseInsensitive)||c.id.contains(q,Qt::CaseInsensitive);item->setHidden(!match);if(match&&!first)first=item;if(match&&!c.associated)otherVisible=true;}
   if(otherHeader)otherHeader->setHidden(!otherVisible);
   if(!apps->currentItem()||apps->currentItem()->isHidden()||apps->currentItem()->data(Qt::UserRole).toInt()<0)apps->setCurrentItem(first);
   open->setEnabled(apps->currentItem()&&!apps->currentItem()->isHidden()&&apps->currentItem()->data(Qt::UserRole).toInt()>=0);
  };
  auto load=new QFutureWatcher<DesktopApps::Choices>(d);
  connect(load,&QFutureWatcher<DesktopApps::Choices>::finished,d,[=]{
   *choices=load->result();load->deleteLater();int i=0;bool otherHeader=false;
   for(const auto&choice:choices->apps){
    if(!choice.associated&&!otherHeader){otherHeader=true;auto*header=new QListWidgetItem("Other applications",apps);header->setData(Qt::UserRole,-1);header->setFlags(Qt::NoItemFlags);header->setForeground(apps->palette().brush(QPalette::PlaceholderText));}
    auto icon=choice.iconPath?QIcon(choice.icon):themed(choice.icon,themed("application-x-executable"));
    auto*item=new QListWidgetItem(icon,choice.preferred?choice.name+" (Default)":choice.name,apps);
    item->setData(Qt::UserRole,i++);item->setData(Qt::UserRole+1,choice.id);
    item->setToolTip(choice.description);
   }
   status->setText(!choices->error.isEmpty()?choices->error:choices->apps.isEmpty()?"No registered file applications found.":settingDefault?"Choose the application to use for this file type.":"Choose an installed application.");
   filter(search->text());
  });
  connect(apps,&QListWidget::currentItemChanged,d,[=](QListWidgetItem*item,QListWidgetItem*){open->setEnabled(item&&!item->isHidden()&&item->data(Qt::UserRole).toInt()>=0);});
  connect(search,&QLineEdit::textChanged,d,filter);
  auto launch=[=]{
   auto*item=apps->currentItem();if(!open->isEnabled()||!item||item->isHidden()||item->data(Qt::UserRole).toInt()<0)return;
   auto application=choices->apps.at(item->data(Qt::UserRole).toInt()).app;
   open->setEnabled(false);apps->setEnabled(false);search->setEnabled(false);status->setText(settingDefault?"Setting default…":"Opening…");
   auto*worker=new QFutureWatcher<QString>(d);
   connect(worker,&QFutureWatcher<QString>::finished,d,[=]{
    auto error=worker->result();worker->deleteLater();if(error.isEmpty()){if(settingDefault&&changed)changed();d->accept();return;}
    status->setText(error);apps->setEnabled(true);search->setEnabled(true);open->setEnabled(true);
   });
   worker->setFuture(QtConcurrent::run([application,targets,associationType]{
    if(associationType.isEmpty())return DesktopApps::launch(application,targets);
    if(DesktopApps::fileType(targets.first())!=associationType)return QStringLiteral("File type changed; reopen Properties.");
    return DesktopApps::setDefault(application,associationType);
   }));
  };
  connect(buttons,&QDialogButtonBox::accepted,d,launch);connect(buttons,&QDialogButtonBox::rejected,d,&QDialog::reject);
  connect(apps,&QListWidget::itemDoubleClicked,d,[=]{if(!settingDefault)launch();});
  load->setFuture(QtConcurrent::run([targets,associationType,textOnly]{
   if(associationType.isEmpty())return textOnly?DesktopApps::discoverTypes({"text/plain"}):DesktopApps::discover(targets);
   if(DesktopApps::fileType(targets.first())!=associationType)return DesktopApps::Choices{{},QStringLiteral("File type changed; reopen Properties.")};
   return DesktopApps::discoverTypes({associationType});
  }));
  fitNaturalDialog(d,this,48,20);d->show();search->setFocus();
 }
 void searchFiles(){
  if(!path.startsWith('/'))return;
  auto*d=new QDialog(this);
  d->setAttribute(Qt::WA_DeleteOnClose);
  d->setWindowTitle("Search files");d->setObjectName("searchDialog");
  auto*l=new QVBoxLayout(d);
  auto*q=new QLineEdit;
  q->setPlaceholderText("Search filenames or paths…");q->setMaxLength(128);q->setClearButtonEnabled(true);q->addAction(themed("edit-find"),QLineEdit::LeadingPosition);
  auto*scope=new ElidedScope(QStringLiteral("Search in ")+path,d);scope->setObjectName("searchScope");scope->setStyleSheet("color:palette(placeholder-text)");l->setSpacing(6);l->addWidget(scope);l->addWidget(q);
  auto*results=new QListWidget;ThinScrollStyle::install(results);
  results->setUniformItemSizes(true);results->setItemDelegate(new SearchResultDelegate(results));results->setMouseTracking(true);
  results->setLayoutMode(QListView::Batched);
  l->addWidget(results);
  auto*label=new QLabel("Enter a filename");label->setObjectName("searchStatus");
  l->addWidget(label);
  // The dialog retires the worker asynchronously. Keep the process owned by
  // the Window so closing this dialog cannot run QProcess's blocking destructor.
  auto*p=new QProcess(this);p->setObjectName("searchWorker");
  auto base=path;
  struct SearchRequests{quint64 next=0,active=0;};
  auto request=std::make_shared<SearchRequests>();
  auto*debounce=new QTimer(d);debounce->setObjectName("searchDebounce");
  debounce->setSingleShot(true);
  debounce->setInterval(120);
  auto launch=[=]{
   if(q->text().isEmpty())return;
   if(p->state()!=QProcess::Running)return;
   auto id=request->active=++request->next;
   QJsonObject message{{"id",double(id)},{"q",q->text()}};
   p->write(QJsonDocument(message).toJson(QJsonDocument::Compact)+"\n");
   label->setText("Searching…");
  };
  connect(debounce,&QTimer::timeout,d,launch);
  connect(q,&QLineEdit::textChanged,d,[=]{
   request->active=0;
   auto id=++request->next;
   if(p->state()==QProcess::Running)p->write(QJsonDocument(QJsonObject{{"id",double(id)},{"q",QString()}}).toJson(QJsonDocument::Compact)+"\n");
   results->clear();
   if(q->text().isEmpty()){debounce->stop();label->setText("Enter a filename");}
   else{label->setText("Searching…");debounce->start();}
  });
  connect(q,&QLineEdit::returnPressed,d,[=]{debounce->stop();launch();});
  connect(p,&QProcess::started,d,[=]{if(!q->text().isEmpty()){debounce->stop();launch();}});
  connect(p,&QProcess::readyReadStandardOutput,d,[=]{
   while(p->canReadLine()){
    auto o=QJsonDocument::fromJson(p->readLine()).object();
    if(o.isEmpty())continue;
    if(!o.contains("id")||q->text().isEmpty())continue;
    // Empty-query cancellation receipts are not results for the pending
    // nonempty text. Only a launched query may update this dialog.
    if(!request->active||o["id"].toVariant().toULongLong()!=request->active)continue;
    results->setUpdatesEnabled(false);
    results->clear();
    for(auto row:o["results"].toArray()){
     auto entry=row.toObject();
     const auto full=entry["path"].toString();const QFileInfo file(full);const bool dir=entry["dir"].toBool();static QMimeDatabase mime;auto type=mime.mimeTypeForFile(file.fileName(),QMimeDatabase::MatchExtension);auto icon=dir?themed("folder"):mimeIcon(type);auto*i=new QListWidgetItem(icon,full,results);i->setData(Qt::UserRole,dir);auto parent=QDir(base).relativeFilePath(file.absolutePath());i->setData(Qt::UserRole+1,parent=="."?QStringLiteral("Current folder"):parent);i->setData(Qt::UserRole+2,file.fileName());i->setToolTip(full);
    }
    results->setUpdatesEnabled(true);if(results->count())results->setCurrentRow(0);
    label->setText(QString("%1 results · %2 entries searched%3%4").arg(results->count()).arg(o["scanned"].toInteger()).arg(o["truncated"].toBool()?" (limit reached)":"").arg(o["errors"].toInt()?QString(" · %1 skipped").arg(o["errors"].toInt()):QString()));
   }
  });
  connect(p,&QProcess::errorOccurred,d,[=](QProcess::ProcessError e){
   if(e==QProcess::FailedToStart)label->setText("Could not start search");
  });
  connect(p,&QProcess::finished,d,[=](int,QProcess::ExitStatus){label->setText("Search stopped");});
  auto openResult=[this](QListWidgetItem*i,bool newTab){if(!i)return;if(i->data(Qt::UserRole).toBool()){if(newTab)addTab(i->text());else navigate(i->text());}else if(newTab)addTab(QFileInfo(i->text()).absolutePath());else activateLocalFile(i->text());};
  connect(results,&QListWidget::itemDoubleClicked,d,[openResult](QListWidgetItem*i){openResult(i,false);});
  auto*down=new QShortcut(QKeySequence(Qt::Key_Down),q);down->setContext(Qt::WidgetShortcut);connect(down,&QShortcut::activated,d,[results]{if(results->count()){results->setCurrentRow(qMax(0,results->currentRow()));results->setFocus();}});
  for(bool tab:{false,true}){auto*enter=new QShortcut(QKeySequence(tab?QStringLiteral("Ctrl+Return"):QStringLiteral("Return")),results);enter->setContext(Qt::WidgetShortcut);connect(enter,&QShortcut::activated,d,[results,openResult,tab]{openResult(results->currentItem(),tab);});}
  connect(d,&QDialog::finished,d,[p,d,debounce]{
   debounce->stop();retireReadWorker(p,d);
  });
  p->start(core,{"search-session",base});
  fitNaturalDialog(d,this,66,22);d->show();
  q->setFocus();
 }
 void bookmark(QString p){if(!p.startsWith('/')||!QFileInfo(p).isDir())return;for(QTreeWidgetItemIterator it(side);*it;++it)if((*it)->data(0,Qt::UserRole).toString()==p)return;QSettings settings("ItsMeSamey","myfm");auto paths=settings.value("bookmarks").toStringList();if(paths.contains(p))return;paths<<p;settings.setValue("bookmarks",paths);auto*group=side->topLevelItem(1);group->setHidden(false);auto*i=new QTreeWidgetItem(group,{QFileInfo(p).fileName()});i->setData(0,Qt::UserRole,p);setSidebarIcon(i,"folder-bookmark");i->setData(0,Qt::UserRole+10,true);}
 QString archiveListingIdentity,archiveListingPath;
 static QString archiveStamp(const QString&outer){
  const auto native=QFile::encodeName(outer);struct stat st{};
  if(::stat(native.constData(),&st)!=0||!S_ISREG(st.st_mode))return {};
  return QString("%1:%2:%3:%4:%5:%6:%7").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino)).arg(qlonglong(st.st_ctim.tv_sec)).arg(qlonglong(st.st_ctim.tv_nsec)).arg(qulonglong(st.st_size)).arg(qlonglong(st.st_mtim.tv_sec)).arg(qlonglong(st.st_mtim.tv_nsec));
 }
 static QString trashActionIdentity(const QString&file){
  struct stat st{};const auto name=QFile::encodeName(file);
  if(::lstat(name.constData(),&st)!=0||!S_ISREG(st.st_mode))return {};
  return QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino)).arg(qlonglong(st.st_ctim.tv_sec)).arg(qlonglong(st.st_ctim.tv_nsec)).arg(qulonglong(st.st_size)).arg(qulonglong(st.st_mode));
 }
 static constexpr const char* archiveClipboardMime="application/x-myfm-archive-items+json";
 QJsonArray archiveSelectionPayload(){
  if(!stableRows()||!archivePath(path)||!view)return {};
  const auto identity=archiveStamp(archiveOuter(path));
  if(identity.isEmpty()||archiveListingPath!=path||archiveListingIdentity!=identity){
   showOperationError("Archive changed since listing; refresh and copy again");refresh();return {};
  }
  QJsonArray rows;QSet<int> seen;
  auto indexes=view->selectionModel()->selectedIndexes();
  if(indexes.isEmpty()&&view->currentIndex().isValid())indexes<<view->currentIndex();
  for(const auto&i:indexes){if(i.column()!=0||seen.contains(i.row()))continue;seen.insert(i.row());
   if(!model.safe(i.row())){showOperationError("One or more archive filenames cannot be represented safely");return {};}
   rows.append(QJsonObject{{"uri",archiveChild(path,model.file(i.row()))},{"kind",model.dir(i.row())?"directory":"file"},{"identity",identity}});
  }
  return rows;
 }
 void copyArchiveSelection(){
  auto rows=archiveSelectionPayload();if(rows.isEmpty())return;
  auto*m=new QMimeData;m->setData(archiveClipboardMime,QJsonDocument(rows).toJson(QJsonDocument::Compact));
  // No fictitious file:// URL, no xdg-open or local temporary export.
  m->setData("application/x-kde-cutselection","0");
  clipboardPaths.clear();copied.clear();cut=false;QApplication::clipboard()->setMimeData(m);
  status->setText(QStringLiteral("Copied %1 archive items").arg(rows.size()));
 }
 void pasteArchiveSelection(const QByteArray&data,const QString&dest){
  if(!dest.startsWith('/')){showOperationError("Choose a local destination outside the archive");return;}
  const auto rows=QJsonDocument::fromJson(data).array();QStringList items;
  for(const auto&row:rows){if(!row.isObject()){showOperationError("Invalid archive selection");return;}items<<QString::fromUtf8(QJsonDocument(row.toObject()).toJson(QJsonDocument::Compact));}
  if(items.isEmpty()){showOperationError("Invalid archive selection");return;}
  batch("archive-clipboard-copy",dest,items);
 }
 static constexpr const char* trashClipboardMime="application/x-myfm-trash-items+json";
 #include "mtp_operations.hpp"
 #include "mtp_cooperative_drop.hpp"
 #include "mtp_cooperative_clipboard.hpp"
 quint64 clipboardGeneration=0;
 void setTrashClipboard(const QJsonArray&rows,bool moving){
  auto*m=new QMimeData;
  // Virtual Trash items are not external URLs. Advertise only the exact
  // private transfer payload, just like archive and MTP clipboard data;
  // external URL consumers must never attempt to open a made-up scheme.
  m->setData(trashClipboardMime,QJsonDocument(rows).toJson(QJsonDocument::Compact));m->setData("application/x-kde-cutselection",moving?"1":"0");
  clipboardPaths.clear();copied.clear();cut=moving;QApplication::clipboard()->setMimeData(m);
 }
 // Native Trash drag is a copy, not a restore or a cut. Private descriptors
 // remain the authoritative same-application transfer; real local URLs are
 // offered to external readers only when every selected path is still safe.
 static QString trashDragIdentity(const struct stat&st){return QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(st.st_dev)).arg(qulonglong(st.st_ino)).arg(qlonglong(st.st_ctim.tv_sec)).arg(qlonglong(st.st_ctim.tv_nsec)).arg(qulonglong(st.st_size)).arg(qulonglong(st.st_mode));}
 static QList<QUrl> trashDragUrls(const QJsonArray&rows){
  QList<QUrl> urls;
  for(const auto&value:rows){
   const auto row=value.toObject();const auto stored=row["stored"].toString(),relative=row["relative"].toString();
   if(!stored.startsWith('/')||stored.contains(QChar(0))||relative.startsWith('/')||relative.contains(QChar(0)))return {};
   for(const auto&part:relative.split('/',Qt::SkipEmptyParts))if(part==".."||part==".")return {};
   struct stat root{},leaf{};const auto path=relative.isEmpty()?stored:QDir(stored).filePath(relative);
   if(::lstat(QFile::encodeName(stored).constData(),&root)!=0||trashDragIdentity(root)!=row["root"].toString()||S_ISLNK(root.st_mode)||(!relative.isEmpty()&&!S_ISDIR(root.st_mode)))return {};
   if(::lstat(QFile::encodeName(path).constData(),&leaf)!=0||trashDragIdentity(leaf)!=row["leaf"].toString()||(!S_ISREG(leaf.st_mode)&&!S_ISDIR(leaf.st_mode)))return {};
   urls<<QUrl::fromLocalFile(path);
  }
  return urls;
 }
 void startTrashDrag(){
  if(!stableRows()||!view||(path!=trashPath&&!trashBrowsePath(path)))return;
  const QPointer<Window> owner(this);const QPointer<FileGrid> gridSource(view==grid?grid:nullptr);
  const QPointer<SelectionBandTree> listSource(view==list?static_cast<SelectionBandTree*>(list):nullptr);
  if(!gridSource&&!listSource)return;
  const auto gesture=gridSource?gridSource->dragGesture():listSource->dragGesture();
  if(!(gridSource?gridSource->heldDrag(gesture):listSource->heldDrag(gesture)))return;
  const auto tab=activeTabIdentity(),requestGeneration=generation;const auto origin=path;
  QStringList args{"trash-transfer-describe"};QSet<int> seen;
  for(const auto&i:view->selectionModel()->selectedIndexes()){
   if(i.column()!=0||seen.contains(i.row()))continue;seen.insert(i.row());
   if(path==trashPath){auto item=trashModel.index(i.row(),0);auto stored=item.data(TrashPathRole).toString(),identity=item.data(TrashIdentityRole).toString();if(stored.isEmpty()||identity.isEmpty()){showOperationError("Invalid Trash selection");return;}args<<stored<<identity<<QString();}
   else{if(!model.safe(i.row())){showOperationError("Invalid Trash filename");return;}auto target=trashTarget(trashBrowseChild(path,model.file(i.row())));if(!target){showOperationError("Trash item no longer exists or changed");return;}args<<target->root.stored<<target->root.identity<<target->relative;}
   if(seen.size()>64){showOperationError("Select at most 64 Trash items per drag");return;}
  }
  if(args.size()==1)return;const auto count=seen.size();
  job(args,[owner,gridSource,listSource,gesture,tab,requestGeneration,origin,count](QByteArray bytes){
   if(!owner||!owner->stableRows()||owner->generation!=requestGeneration||owner->path!=origin||owner->activeTabIdentity()!=tab)return;
   if(!(gridSource&&owner->view==gridSource.data()&&gridSource->heldDrag(gesture))&&!(listSource&&owner->view==listSource.data()&&listSource->heldDrag(gesture)))return;
   const auto rows=QJsonDocument::fromJson(bytes).array();if(rows.size()!=count){owner->showOperationError("Cannot prepare Trash drag");return;}
   const auto urls=trashDragUrls(rows);const auto payload=QJsonDocument(rows).toJson(QJsonDocument::Compact);
   if(gridSource)gridSource->exportVirtualItems(trashClipboardMime,payload,urls);else if(listSource)listSource->exportVirtualItems(trashClipboardMime,payload,urls);
  });
 }
 void copyTrashSelection(bool moving){
  if(!stableRows()||!view)return;QStringList args{"trash-transfer-describe"};
  auto indexes=view->selectionModel()->selectedIndexes();if(indexes.isEmpty()&&view->currentIndex().isValid())indexes<<view->currentIndex();
  QSet<int> seen;for(const auto&i:indexes){if(i.column()!=0||seen.contains(i.row()))continue;seen.insert(i.row());
   if(path==trashPath){auto item=trashModel.index(i.row(),0);auto stored=item.data(TrashPathRole).toString(),identity=item.data(TrashIdentityRole).toString();if(stored.isEmpty()||identity.isEmpty()){showOperationError("Invalid Trash selection");return;}args<<stored<<identity<<QString();}
   else if(trashBrowsePath(path)){if(!model.safe(i.row())){showOperationError("Invalid Trash filename");return;}auto target=trashTarget(trashBrowseChild(path,model.file(i.row())));if(!target){showOperationError("Trash item no longer exists or changed");return;}args<<target->root.stored<<target->root.identity<<target->relative;}
  }
  if(args.size()==1)return;
  const auto request=++clipboardGeneration;
  job(args,[this,moving,request](QByteArray b){if(shuttingDown||request!=clipboardGeneration)return;auto rows=QJsonDocument::fromJson(b).array();if(rows.isEmpty()){showOperationError("Cannot prepare Trash selection");return;}setTrashClipboard(rows,moving);});
 }
 void copyClipboard(bool moving){auto*m=new QMimeData;QList<QUrl> urls;for(auto p:clipboardPaths)urls<<QUrl::fromLocalFile(p);m->setUrls(urls);QByteArray data=moving?"cut":"copy";for(auto u:urls)data+="\n"+u.toEncoded();m->setData("x-special/gnome-copied-files",data);m->setData("application/x-kde-cutselection",moving?"1":"0");QApplication::clipboard()->setMimeData(m);}
 void pasteClipboard(){if(!stableRows()||trashBrowsePath(path))return;auto*m=QApplication::clipboard()->mimeData();if(!compatiblePaste(path,m))return;
  if(m->hasFormat(mtpClipboardMime)||m->hasFormat(MtpClipboardCapability::mime)){
   if(ownsMtpClipboardObject(m)){downloadMtpPayload(ownedMtpClipboard,path);return;}
   const auto dest=path;const auto nav=generation;
   const auto capability=m->data(MtpClipboardCapability::mime);
   if(shuttingDown||generation!=nav||path!=dest||!stableRows())return;
   if(!receiveCooperativeMtpClipboard(capability,dest))showOperationError("Device clipboard source unavailable or busy");
   return;
  }
  const bool moving=clipboardMoving(m);
  if(m->hasFormat(archiveClipboardMime)){pasteArchiveSelection(m->data(archiveClipboardMime),path);return;}
  if(m->hasFormat(trashClipboardMime)){if(!path.startsWith('/')){showOperationError("Choose a local destination outside Trash");return;}auto rows=QJsonDocument::fromJson(m->data(trashClipboardMime)).array();QStringList paths;for(const auto&value:rows)paths<<QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));if(paths.isEmpty()){showOperationError("Invalid Trash clipboard selection");return;}batch(moving?"trash-clipboard-move":"trash-clipboard-copy",path,paths);return;}
  auto paths=localClipboardFiles(m);if(!paths.isEmpty())batch(moving?"move":"copy",path,paths,moving);
 }
public:
 bool privilegedAvailable()const{
  // Never elevate a development binary or a user-writable executable.
  auto trusted=[](const char*p,bool directory){struct stat st{};return !::lstat(p,&st)&&(directory?S_ISDIR(st.st_mode):S_ISREG(st.st_mode))&&st.st_uid==0&&!(st.st_mode&022)&&::access(p,X_OK)==0;};
  return QFileInfo(core).canonicalFilePath()==QStringLiteral("/usr/lib/myfm/myfm-core")
    &&trusted("/usr",true)&&trusted("/usr/lib",true)&&trusted("/usr/lib/myfm",true)&&trusted("/usr/bin",true)
    &&trusted("/usr/lib/myfm/myfm-core",false)&&trusted("/usr/bin/pkexec",false);
 }
 void privilegedDelete(const QString&target){
  if(!privilegedAvailable()){showOperationError("No trusted installed administrator-deletion helper");return;}
  const auto parent=QFileInfo(target).absolutePath();const auto requestGeneration=generation;
  job({"privileged-probe",target},[this,target,parent,requestGeneration](QByteArray b){
   if(shuttingDown||path!=parent||generation!=requestGeneration)return;
   auto identity=QJsonDocument::fromJson(b).object();QStringList args{"/usr/lib/myfm/myfm-core","privileged-unlink",target};
   for(const auto*key:{"parent_dev","parent_ino","dev","ino"}){const auto value=identity[key].toString();if(value.isEmpty()){showOperationError("Cannot establish safe administrator deletion identity");return;}args<<value;}
   const auto prompt=identity["directory"].toBool()?QStringLiteral("Permanently remove this exact empty folder using administrator authorization? Non-empty folders are refused."):QStringLiteral("Permanently delete this exact file using administrator authorization?");
   QMessageBox confirm(QMessageBox::Warning,"Administrator deletion",prompt+QStringLiteral("\n\n")+target+QStringLiteral("\n\nThis is not Trash and cannot be undone."),QMessageBox::Yes|QMessageBox::Cancel,this);
   confirm.setTextFormat(Qt::PlainText);confirm.setDefaultButton(QMessageBox::Cancel);
   if(confirm.exec()!=QMessageBox::Yes||shuttingDown||!privilegedAvailable()||!stableRows()||path!=parent||generation!=requestGeneration)return;
   auto*p=new QProcess(this);const auto task=operationTasks.begin(tr("Administrator deletion"),target,1,tr("items"));
   connect(p,&QProcess::finished,this,[this,p,parent,target,task](int code,QProcess::ExitStatus status){auto err=QString::fromUtf8(p->readAllStandardError()).trimmed();p->deleteLater();if(shuttingDown)return;const bool success=!code&&status==QProcess::NormalExit;const auto error=success?QString():err.isEmpty()?QStringLiteral("Administrator deletion canceled or denied"):err;operationTasks.finish(task,success,error);if(!success){showOperationError(error);return;}invalidate(parent);if(usageSession)usageSession->invalidate(target,false);if(path==parent)refresh();});
   connect(p,&QProcess::errorOccurred,this,[this,p,task](QProcess::ProcessError e){if(e==QProcess::FailedToStart){if(!shuttingDown){const auto error=tr("Could not start native administrator authorization");operationTasks.finish(task,false,error);showOperationError(error);}p->deleteLater();}});
   p->start("/usr/bin/pkexec",args);
  });
 }
 void contextMenu(QAbstractItemView*v,QPoint point){
 if(mtpBusy||!stableRows()||v!=view)return;const auto contextGeneration=generation;const auto contextPath=path;
 auto index=v->indexAt(point);bool item=index.isValid();if(item&&!v->selectionModel()->isSelected(index))v->setCurrentIndex(index);
 QMenu menu(this);menu.setObjectName("fileContextMenu");menu.setSeparatorsCollapsible(true);if(QCoreApplication::arguments().contains("--menu-test"))QTimer::singleShot(350,&menu,[&menu]{menu.grab().save(QCoreApplication::applicationDirPath()+"/../.tmp/menu.png");menu.close();});auto add=[&](QMenu*m,QString label,QString icon,QString shortcut,auto fn){auto*a=m->addAction(icon.isEmpty()?QIcon():compactIcon(icon,style()->standardIcon(QStyle::SP_FileIcon)),label);a->setIconVisibleInMenu(true);if(!shortcut.isEmpty()){a->setShortcut(QKeySequence(shortcut));a->setShortcutContext(Qt::WidgetShortcut);}connect(a,&QAction::triggered,this,[this,contextGeneration,contextPath,fn=std::move(fn)]{if(stableRows()&&generation==contextGeneration&&path==contextPath)fn();});return a;};
 if(trashBrowsePath(path)){if(item&&model.safe(index.row())){const auto child=trashBrowseChild(path,model.file(index.row()));if(model.dir(index.row())&&!model.symlink(index.row()))add(&menu,"Open in New Tab","tab-new","",[this,child]{addTab(child);});else add(&menu,"Read-only Preview","document-open","",[this,index]{activate(index);});menu.addSeparator();add(&menu,"Cut","edit-cut","Ctrl+X",[this]{operation("cut");});add(&menu,"Copy","edit-copy","Ctrl+C",[this]{operation("copy");});menu.addSeparator();add(&menu,"Properties","document-properties","Alt+Return",[this,persistent=QPersistentModelIndex(index)]{if(persistent.isValid())showVirtualProperties(persistent);});}if(!menu.actions().isEmpty())menu.exec(v->viewport()->mapToGlobal(point));return;}
 if(v==list){if(item){if(trashModel.index(index.row(),0).data(TrashFolderRole).toBool()){auto entry=trashModel.index(index.row(),0);TrashBrowseRoot root{entry.data(TrashPathRole).toString(),entry.data(TrashIdentityRole).toString(),entry.data().toString(),entry.data(TrashInfoIdentityRole).toString()};add(&menu,"Open in New Tab","tab-new","",[this,root]{auto uri=trashRootRoute(root);if(!uri.isEmpty())addTab(uri);});}add(&menu,"Restore","edit-undo","",[this]{operation("restore");});menu.addSeparator();add(&menu,"Cut","edit-cut","Ctrl+X",[this]{operation("cut");});add(&menu,"Copy","edit-copy","Ctrl+C",[this]{operation("copy");});add(&menu,"Delete permanently","edit-delete","Delete",[this]{operation("trash");});menu.addSeparator();add(&menu,"Properties","document-properties","Alt+Return",[this,persistent=QPersistentModelIndex(index)]{if(persistent.isValid())showVirtualProperties(persistent);});menu.addSeparator();}add(&menu,"Empty Trash",trashIconName(trashFull),"",[this]{operation("empty");})->setEnabled(trashFull);menu.exec(v->viewport()->mapToGlobal(point));return;}
 if(path.startsWith("mtp:/")){
  if(!mtpListed())return;
  const bool writable=mtpValidDestination(path),safeItem=item&&model.safe(index.row())&&model.object(index.row());
  if(safeItem){if(model.dir(index.row())){const auto target=namedMtpChild(index.row());if(!target.isEmpty())add(&menu,"Open in New Tab","tab-new","",[this,target]{addTab(target);});}else add(&menu,"Open","document-open","",[this,index]{activate(index);});menu.addSeparator();}
  if(writable&&!item){auto*create=menu.addMenu(menuIcon("list-add",QStyle::SP_FileDialogNewFolder),"Create New");add(create,"Folder","folder-new","Ctrl+Shift+N",[this]{operation("mkdir");});}
  if(safeItem&&!mtpStorage(path).isEmpty()){
   const auto files=mtpSelectionRows(true,false),movable=mtpSelectionRows(false,true);
   auto*cutAction=add(&menu,"Cut","edit-cut","Ctrl+X",[this]{operation("cut");});cutAction->setEnabled(mtpMoveRows(movable));cutAction->setToolTip("Moving requires regular files with known sizes and delete access. Copy folders, then separately confirm deletion.");
   auto*copyAction=add(&menu,"Copy","edit-copy","Ctrl+C",[this]{operation("copy");});copyAction->setEnabled(!files.isEmpty());copyAction->setToolTip("Copy device files or complete folder trees");
  }
  if(compatiblePaste(path,QApplication::clipboard()->mimeData()))add(&menu,"Paste","edit-paste","Ctrl+V",[this]{operation("paste");});
  if(writable&&safeItem&&mtpSelectionRows(true,false).size()==1)add(&menu,"Rename","edit-rename","F2",[this]{operation("rename");});
  // Upload via ordinary file-manager Paste or drag/drop from a local tab.
  // Do not route the MTP context menu through external file selectors.
  if(safeItem&&!mtpSelectionRows(true,true).isEmpty()){menu.addSeparator();add(&menu,"Delete permanently…","edit-delete","Delete",[this]{operation("delete");});}
  if(safeItem){menu.addSeparator();add(&menu,"Properties","document-properties","Alt+Return",[this,persistent=QPersistentModelIndex(index)]{if(persistent.isValid())showVirtualProperties(persistent);});}
  if(!menu.actions().isEmpty())menu.exec(v->viewport()->mapToGlobal(point));return;
 }
 bool local=path.startsWith('/');bool folder=item&&model.dir(index.row());
 // A selected row need not be the current index in an extended selection.
 // Single-target actions belong to the actual context-clicked row; preserve
 // the full selection only for genuinely multi-item operations.
 if(local&&item&&!model.safe(index.row())){showOperationError("Filename cannot be represented safely");return;}
 const QString target=local&&item?QDir(path).filePath(model.file(index.row())):item?selected():path;
 if(local&&item&&model.deletionRestricted(index.row())){
  const bool leaf=!folder||model.symlink(index.row());
  const auto clicked=QDir(path).filePath(model.file(index.row()));const bool filesystemRestricted=model.accessFlags(index.row())&(64|128);
  auto*admin=add(&menu,leaf?"Delete permanently as administrator…":"Remove empty folder as administrator…","object-locked","",[this,clicked]{privilegedDelete(clicked);});
  const bool helper=privilegedAvailable();admin->setEnabled(!filesystemRestricted&&model.safe(index.row())&&helper);
  admin->setToolTip(filesystemRestricted?"Immutable, append-only or read-only filesystems require separate manual administration":!helper?"No trusted installed administrator helper is available":leaf?"Requires native authorization and a protected entry (including root-owned entries in sticky directories)":"Requires native authorization; only an empty, protected folder can be removed");menu.addSeparator();
 }
 if(archivePath(path)){if(item&&!model.safe(index.row()))return;const auto receipt=archiveActionReceipt();if(!receipt){showOperationError("Archive selection changed; refresh and try again");return;}const auto target=item?archiveChild(path,model.file(index.row())):path;if(item){if(folder){add(&menu,"Open in New Tab","tab-new","",[this,target]{addTab(target);});add(&menu,"Open in New Window","window-new","",[this,target]{openWindow(target);});add(&menu,"Extract Folder…","package-x-generic","",[this,target,receipt]{extractArchive(target,false,true,{},receipt);});}else{if(archiveFile(model.file(index.row())))add(&menu,"Extract Archive…","package-x-generic","",[this,target,receipt]{extractArchive(target+"!/",false,true,{},receipt);});add(&menu,"Extract File…","document-save-as","",[this,target,receipt]{extractArchiveMember(target,*receipt);});}}else add(&menu,"Extract Archive Here","package-x-generic","",[this,target,receipt]{extractArchive(target,false,false,{},receipt);});menu.addSeparator();if(item)add(&menu,"Copy","edit-copy","Ctrl+C",[this]{copyArchiveSelection();});add(&menu,"Copy Location","edit-copy","",[this,target]{QApplication::clipboard()->setText(locationDisplay(target));});if(item){menu.addSeparator();add(&menu,"Properties","document-properties","Alt+Return",[this,persistent=QPersistentModelIndex(index)]{if(persistent.isValid())showVirtualProperties(persistent);});}menu.exec(v->viewport()->mapToGlobal(point));return;}
 if(item){if(local&&!folder){
  QStringList selectedFiles,selectedFolders;bool complete=true;
  for(auto chosen:v->selectionModel()->selectedIndexes()){
   if(chosen.column()!=0)continue;if(!model.safe(chosen.row())){complete=false;break;}
   const auto file=QDir(path).filePath(model.file(chosen.row()));
   (model.dir(chosen.row())?selectedFolders:selectedFiles)<<file;
  }
  if(selectedFiles.isEmpty()&&selectedFolders.isEmpty()&&complete)selectedFiles<<target;
  const auto clicked=target;
  const bool single=complete&&selectedFolders.isEmpty()&&selectedFiles.size()==1&&selectedFiles.first()==clicked;
  const auto inspection=single?probeLocalFile(clicked):QFuture<LocalLaunch::File>{};
  add(&menu,"Open","document-open","",[this,selectedFiles,selectedFolders,complete,single,inspection]{
   if(!complete){showOperationError("One or more selected filenames cannot be represented safely");return;}
   // A single file may use its exact inspected executable behavior. Mixed
   // Open never runs a binary implicitly; folders use ordinary tabs.
   if(single)openInspectedLocalContext(inspection);
   else if(!selectedFiles.isEmpty())openLocalFiles(selectedFiles);
   for(const auto&dir:selectedFolders)addTab(dir);
  });
  if(single){
   // Keep the ordinary menu stable and immediately usable. Hidden actions
   // appear only once, for a real runnable type, after background admission.
   // Parent the watcher to this stack menu so dismissal invalidates delivery.
   auto admitted=std::make_shared<LocalLaunch::File>();
   auto*run=add(&menu,"Run","system-run","",[this,admitted]{if(admitted->kind==LocalLaunch::Kind::Desktop)askRunLocalFile(*admitted);else launchLocalFile(*admitted);});
   auto*terminal=add(&menu,"Run in Terminal","utilities-terminal","",[this,admitted]{launchLocalFile(*admitted,true);});
   run->setVisible(false);terminal->setVisible(false);
   auto*probe=new QFutureWatcher<LocalLaunch::File>(&menu);
   connect(probe,&QFutureWatcherBase::finished,&menu,[this,probe,admitted,run,terminal,contextGeneration,contextPath,clicked]{
    const auto file=probe->result();probe->deleteLater();
    if(shuttingDown||generation!=contextGeneration||path!=contextPath||file.path!=clicked||!file.runnable())return;
    *admitted=file;run->setVisible(true);terminal->setVisible(file.terminalAvailable);
   });probe->setFuture(inspection);
  }if(!clicked.isEmpty()&&archiveFile(clicked)){add(&menu,"Browse Archive","package-x-generic","",[this,clicked]{browseArchive(clicked);});add(&menu,"Extract Archive","package-x-generic","",[this,clicked]{extractArchive(archiveRoot(clicked));});const auto expected=trashActionIdentity(clicked);add(&menu,"Extract and Trash","user-trash","",[this,clicked,expected]{extractArchive(archiveRoot(clicked),true,false,expected);})->setEnabled(!expected.isEmpty());}}if(folder){add(&menu,"Open in New Tab","tab-new","",[this,target]{addTab(target);});if(local)add(&menu,"Open in New Window","window-new","",[this,target]{openWindow(target);});}menu.addSeparator();}
 if(local&&!item){auto*create=menu.addMenu(menuIcon("list-add",QStyle::SP_FileDialogNewFolder),"Create New");add(create,"Folder","folder-new","Ctrl+Shift+N",[this]{operation("mkdir");});add(create,"Text File","document-new","",[this]{const auto parent=path;const auto requestGeneration=generation,tab=activeTabIdentity();bool ok=false;auto n=askFileName(this,"New file","File name",QStringLiteral("New File.txt"),QStringLiteral("Create"),&ok);if(!ok)return;if(n.isEmpty()||n.contains('/')||n=="."||n==".."||n.contains(QChar(0))){showOperationError("Invalid filename");return;}if(!stableRows()||path!=parent||generation!=requestGeneration||activeTabIdentity()!=tab)return;job({"new-file",QDir(parent).filePath(n)},[this](auto){refresh();});});}
 if(item){if(local)add(&menu,"Cut","edit-cut","Ctrl+X",[this]{operation("cut");});add(&menu,"Copy","edit-copy","Ctrl+C",[this]{operation("copy");});}if(compatiblePaste(path,QApplication::clipboard()->mimeData()))add(&menu,"Paste","edit-paste","Ctrl+V",[this]{operation("paste");});if(local&&item)add(&menu,"Rename","edit-rename","F2",[this]{operation("rename");});
 if(!item){menu.addSeparator();auto*sort=menu.addMenu(menuIcon("view-sort-ascending"),"Sort By");const QStringList sortIcons{"sort-name","view-statistics","view-calendar-day"};for(auto pair:QList<QPair<QString,int>>{{"Name",0},{"Size",1},{"Modified",2}})add(sort,pair.first,sortIcons.at(pair.second),"",[this,pair]{model.changeSortPreference(pair.second,Qt::AscendingOrder);});}
 if(local&&(!item||folder)){
  menu.addSeparator();add(&menu,"Open Terminal Here","utilities-terminal","",[this,target]{job({"terminal",target});});
  add(&menu,"Live Disk Usage","drive-harddisk","",[this,target]{openUsage(target);});
  auto*colors=menu.addMenu(menuIcon("folder",QStyle::SP_DirIcon),"Folder Color");
  auto colorAction=[this,colors,target](QString label,QString icon){auto*a=colors->addAction(themed(icon,themed("folder",style()->standardIcon(QStyle::SP_DirIcon))),label);a->setIconVisibleInMenu(true);connect(a,&QAction::triggered,this,[this,target,icon]{job({"folder-color",target,icon},[this](auto){refresh();});});};
  colorAction("Default","folder");
  for(auto color:QStringList{"red","orange","yellow","green","cyan","blue","violet"}){auto label=color;label[0]=label.at(0).toUpper();colorAction(label,"folder-"+color);}
 }
 if(item&&local){menu.addSeparator();add(&menu,"Copy Location","edit-copy","",[target]{QApplication::clipboard()->setText(target);});add(&menu,"Compress…","package-x-generic","",[this]{auto paths=selection();if(paths.isEmpty())return;const auto base=path;const auto requestGeneration=generation,tab=activeTabIdentity();const QFileInfo file(paths.first());auto dest=chooseLocalDestination(this,"Create archive",QDir(base).filePath("archive.zip"),true,paths.size()==1&&file.isFile()&&!file.isSymLink());if(dest.isEmpty())return;if(shuttingDown||!stableRows()||path!=base||generation!=requestGeneration||activeTabIdentity()!=tab){showOperationError("Source folder changed; retry compression");return;}QStringList args{"archive",dest,base};for(auto p:paths)args<<QFileInfo(p).fileName();job(args,[this](auto){refresh();});});add(&menu,"Move to Trash","user-trash","Delete",[this]{operation("trash");});add(&menu,"Delete permanently…","edit-delete","Shift+Delete",[this]{operation("delete");});}
 if(local){menu.addSeparator();add(&menu,item&&selection().size()>1?QStringLiteral("Properties of Current Item"):QStringLiteral("Properties"),"document-properties","Alt+Return",[this,target]{showProperties(target);});}menu.exec(v->viewport()->mapToGlobal(point));}
 QStringList selection(bool allowCurrent=true)const{if(!stableRows()||!view)return {};if(auto*u=activeUsage())return u->selection();QStringList paths;for(auto i:view->selectionModel()->selectedIndexes()){if(i.column()!=0)continue;if(path==trashPath){const auto stored=trashModel.index(i.row(),0).data(Qt::UserRole).toString();if(stored.isEmpty()){if(!allowCurrent)return {};}else paths<<stored;}else if(model.safe(i.row()))paths<<(trashBrowsePath(path)?trashBrowseChild(path,model.file(i.row())):archivePath(path)?archiveChild(path,model.file(i.row())):QDir(path).filePath(model.file(i.row())));else if(!allowCurrent)return {};}if(allowCurrent&&paths.isEmpty()&&!selected().isEmpty())paths<<selected();return paths;}
 struct UndoMove{QString from,to,identity;bool copied=false,trashed=false;QString trashInfo;};QVector<UndoMove> undoMoves;
 void recordUndoIdentity(QString from,QString to,QByteArray b){auto identity=QString::fromUtf8(b).trimmed();if(!identity.isEmpty())undoMoves.append({from,to,identity});}
 bool undoBusy=false;void undoLast(){if(mtpBusy||batchActive||undoBusy||undoMoves.isEmpty())return;undoBusy=true;const auto undoIndex=undoMoves.size()-1;auto u=undoMoves.at(undoIndex);auto*p=new QProcess(this);const auto task=operationTasks.begin("Undo file operation",u.from);connect(p,&QProcess::finished,this,[this,p,u,undoIndex,task](int code,QProcess::ExitStatus st){undoBusy=false;auto error=QString::fromUtf8(p->readAllStandardError());operationTasks.finish(task,!code&&st==QProcess::NormalExit,error);if(!code&&st==QProcess::NormalExit){undoMoves.removeAt(undoIndex);if(usageSession){usageSession->invalidate(u.from,true);usageSession->invalidate(u.to,true);}if(!activeUsage())refresh();}else showOperationError(error);p->deleteLater();});connect(p,&QProcess::errorOccurred,this,[this,p,task](QProcess::ProcessError e){if(e==QProcess::FailedToStart){undoBusy=false;operationTasks.finish(task,false,p->errorString());showOperationError(p->errorString());p->deleteLater();}});p->start(core,u.trashed?QStringList{"undo-trash",u.from,u.identity,u.trashInfo,u.to}:u.copied?QStringList{"undo-copy",u.from,u.identity}:QStringList{"undo-move",u.from,u.to,u.identity});}
 bool batch(QString op,QString dest,QStringList paths,bool clipboardMove=false,bool destinationDrop=false){
  if(shuttingDown||mtpBusy||(op!="trash-delete-checked"&&(!stableRows()||(!destinationDrop&&trashBrowsePath(path))))||paths.isEmpty())return false;
  if(batchActive){showOperationError("Another file operation is still running. See Tasks.");return false;}
  batchActive=true;
  auto*p=new QProcess(this);
  const bool controlled=op!="archive-clipboard-copy"&&op!="trash-clipboard-copy"&&op!="trash-clipboard-move";
  const auto task=operationTasks.begin(operationTitle(op),dest.startsWith('/')?dest:QString(),paths.size(),"items",p,controlled);
  const bool archiveCopy=op=="archive-clipboard-copy";
  auto archiveCancelRequested=std::make_shared<bool>(false);
  if(archiveCopy)operationTasks.setCancelHandler(task,[worker=QPointer<QProcess>(p),archiveCancelRequested]{
   if(!worker||worker->state()!=QProcess::Running)return false;
   *archiveCancelRequested=true;worker->terminate();return true;
  },QStringLiteral("Cancelling archive copy safely"));
  auto byteMode=std::make_shared<bool>(false);
  auto recorded=std::make_shared<QVector<UndoMove>>();
  auto consumed=std::make_shared<QSet<int>>();
  const bool trashTransfer=op=="trash-clipboard-copy"||op=="trash-clipboard-move";
  const auto trashPayload=trashTransfer&&QApplication::clipboard()->mimeData()?QApplication::clipboard()->mimeData()->data(trashClipboardMime):QByteArray();
  const auto transferClipboardGeneration=clipboardGeneration;
  const auto clipboardUrls=clipboardMove&&QApplication::clipboard()->mimeData()?QApplication::clipboard()->mimeData()->urls():QList<QUrl>();
  const bool currentCopyEligible=op=="copy"&&paths.size()==1;
  const bool transferActivity=op=="copy"||op=="move";
  const bool singleTransfer=paths.size()==1,movingTransfer=op=="move";
  auto readProgress=[p,task,byteMode,recorded,consumed,currentCopyEligible,transferActivity,singleTransfer,movingTransfer,this]{

   while(p->canReadLine()){
    auto raw=p->readLine().trimmed();
    if(raw.startsWith("task-phase ")){if(transferActivity)operationTasks.transferPhase(task,raw.mid(11),singleTransfer,movingTransfer);continue;}
    if(raw.startsWith("task-io ")){if(transferActivity)operationTasks.transferIo(task,raw.mid(8));continue;}
    if(raw=="task-scope current-copy"){if(currentCopyEligible)operationTasks.currentCopyScope(task);continue;}
    if(raw.startsWith("task-state ")){operationTasks.acknowledge(task,raw.mid(11));continue;}
    if(raw.startsWith("move-consumed ")){bool ok=false;auto item=raw.mid(14).toInt(&ok);if(ok&&item>=0)consumed->insert(item);continue;}
    if(raw.startsWith("trash-consumed ")){bool ok=false;auto item=raw.mid(15).toInt(&ok);if(ok&&item>=0)consumed->insert(item);continue;}
    if(raw.startsWith("trash-root ")){const auto o=QJsonDocument::fromJson(raw.mid(11)).object();const auto stored=o["stored"].toString(),old=o["old"].toString().section(':',0,1),identity=o["identity"].toString();for(auto it=trashBrowseRoots.begin();it!=trashBrowseRoots.end();){if(it->stored==stored&&it->identity.section(':',0,1)==old){if(identity.isEmpty()){it=trashBrowseRoots.erase(it);continue;}it->identity=identity;}++it;}continue;}
    if(raw.startsWith("changed ")){
     const auto o=QJsonDocument::fromJson(raw.mid(8)).object();const auto changed=o["path"].toString();
     if(changed.startsWith('/')){
      const bool recursive=o["recursive"].toBool();
      invalidate(changed);invalidate(QFileInfo(changed).absolutePath());
      if(recursive)for(const auto&cached:directoryCache.keys())if(cached.startsWith(changed+"/"))invalidate(cached);
      if(usageSession)usageSession->invalidate(changed,recursive);
     }
     continue;
    }
    if(raw.startsWith("undo ")){
     auto o=QJsonDocument::fromJson(raw.mid(5)).object();
     if(!o.isEmpty())recorded->append({o["from"].toString(),o["to"].toString(),o["identity"].toString()});
     continue;
    }
    if(raw.startsWith("undo-copy ")){
     auto o=QJsonDocument::fromJson(raw.mid(10)).object();
     if(!o.isEmpty())recorded->append({o["from"].toString(),QString(),o["identity"].toString(),true});
     continue;
    }
    if(raw.startsWith("undo-trash ")){
     auto o=QJsonDocument::fromJson(raw.mid(11)).object();
     if(!o.isEmpty()&&!o["info"].toString().isEmpty())recorded->append({o["from"].toString(),o["to"].toString(),o["identity"].toString(),false,true,o["info"].toString()});
     continue;
    }
    auto parts=raw.split(' ');
    if(parts.size()>=3&&parts[0]=="bytes"){
     bool ok1=false,ok2=false;const auto done=parts[1].toULongLong(&ok1),total=parts[2].toULongLong(&ok2);
     if(ok1&&ok2&&total){*byteMode=true;operationTasks.progress(task,done,total,"bytes");}
    }else if(parts.size()==2&&!*byteMode){bool ok1=false,ok2=false;const auto done=parts[0].toULongLong(&ok1),total=parts[1].toULongLong(&ok2);if(ok1&&ok2)operationTasks.progress(task,done,total,"items");}
   }
  };
  connect(p,&QProcess::readyReadStandardOutput,this,readProgress);
  operationTasks.watchOwner(task,p,[=,this]{
   if(shuttingDown)return;
   // This runs only for a still-active registry row, never after the
   // normal finished/FailedToStart path. No worker/pid is touched here.
   batchActive=false;
   if(op=="move"||op=="copy"||op=="trash"||op=="trash-clipboard-copy"||op=="archive-clipboard-copy")undoMoves+=*recorded;
   if(dest.startsWith('/')){invalidate(dest);if(usageSession)usageSession->invalidate(dest,true);}
   if(op=="move"||op=="trash"||op=="delete")for(const auto&source:paths)if(source.startsWith('/')){
    invalidate(source);invalidate(QFileInfo(source).absolutePath());if(usageSession)usageSession->invalidate(source,true);
   }
   const auto error=tr("File operation worker ended without a terminal receipt; refresh before retrying");
   operationTasks.finish(task,false,error);
   if(!activeUsage())refresh();else queueUsageDeviceRefresh();
   if(op.startsWith("trash"))queueTrashIcon();
   showOperationError(error);
  });
  connect(p,&QProcess::finished,this,[=,this](int code,QProcess::ExitStatus exitStatus){
   readProgress();
   batchActive=false;
   auto error=QString::fromUtf8(p->readAllStandardError());
   // Only the worker's exact no-publication cancellation receipt is clean.
   // Partial commits are Failed with their progress and undo receipts intact.
   if(archiveCopy&&*archiveCancelRequested&&code!=0&&exitStatus==QProcess::NormalExit&&
      error.trimmed()==QStringLiteral("Archive operation cancelled"))operationTasks.acknowledgeCancellation(task);
   if(archiveCopy){invalidate(dest);if(usageSession)usageSession->invalidate(dest,true);}
   const bool cancelled=operationTasks.finish(task,!code&&exitStatus==QProcess::NormalExit,error);
   // A native worker may exit 0 after unexpected control-owner loss.
   // The terminal task receipt, not just its exit code, owns this outcome.
   const auto*terminalTask=operationTasks.row(task);
   const bool taskFailed=terminalTask&&terminalTask->state==OperationTasks::State::Failed;
   const auto taskError=taskFailed?terminalTask->error:error;
   p->deleteLater();
   if(op=="move"||op=="copy"||op=="trash"||op=="trash-clipboard-copy"||op=="archive-clipboard-copy"){
    undoMoves+=*recorded;
   }
   // A drag-move is not a clipboard operation. For a paste, retain any
   // failed items for retry, and never replace a newer clipboard.
   if(clipboardMove&&!consumed->isEmpty()&&clipboardGeneration==transferClipboardGeneration){
    auto*m=QApplication::clipboard()->mimeData();
    if(m&&m->urls()==clipboardUrls){
     QSet<QString> completed;for(auto i:*consumed)if(i>=0&&i<paths.size())completed.insert(paths.at(i));
     QList<QUrl> remaining;for(const auto&url:clipboardUrls)if(!url.isLocalFile()||!completed.contains(url.toLocalFile()))remaining<<url;
     clipboardPaths.clear();copied.clear();cut=!remaining.isEmpty();
     if(remaining.isEmpty())QApplication::clipboard()->clear();
     else {
      auto*next=new QMimeData;next->setUrls(remaining);QByteArray data="cut";
      for(const auto&url:remaining){data+="\n"+url.toEncoded();if(url.isLocalFile())clipboardPaths<<url.toLocalFile();}
      if(!clipboardPaths.isEmpty())copied=clipboardPaths.first();
      next->setData("x-special/gnome-copied-files",data);next->setData("application/x-kde-cutselection","1");QApplication::clipboard()->setMimeData(next);
     }
    }
   }
   if(op=="trash-clipboard-move"&&!consumed->isEmpty()&&clipboardGeneration==transferClipboardGeneration){
    auto*m=QApplication::clipboard()->mimeData();if(m&&m->data(trashClipboardMime)==trashPayload&&m->data("application/x-kde-cutselection")=="1"){
     auto rows=QJsonDocument::fromJson(trashPayload).array();QJsonArray remaining;
     for(int i=0;i<rows.size();++i)if(!consumed->contains(i))remaining.append(rows[i]);
     if(remaining.isEmpty())QApplication::clipboard()->clear();else setTrashClipboard(remaining,true);
    }
   }
   if(!activeUsage()){if(!archiveCopy||path==dest)refresh();}else queueUsageDeviceRefresh();
   if(op=="trash-delete-checked")queueTrashIcon();
   if((code||exitStatus!=QProcess::NormalExit||taskFailed)&&!cancelled)showOperationError(taskError);
  });
  connect(p,&QProcess::errorOccurred,this,[=,this](QProcess::ProcessError e){
   if(e==QProcess::FailedToStart){
    batchActive=false;
    operationTasks.finish(task,false,p->errorString());
    showOperationError(p->errorString());
    p->deleteLater();
   }
  });
  if(op=="trash-delete-checked"){
   // Receipt line precedes any task-control command. No ARG_MAX limit on a
   // large Empty Trash snapshot; the worker validates every row first.
   const auto payload=dest.toUtf8()+"\n";
   if(payload.size()>32*1024*1024){batchActive=false;operationTasks.finish(task,false,"Trash confirmation is too large");showOperationError("Trash confirmation is too large; select a smaller group");p->deleteLater();return false;}
   p->start(core,{"trash-delete-task"});if(p->write(payload)!=payload.size()){p->closeWriteChannel();}
  }else{
   QStringList args=op=="archive-clipboard-copy"?QStringList{"archive-transfer-paste",dest}:trashTransfer?QStringList{"trash-transfer-paste",op=="trash-clipboard-move"?"move":"copy",dest}:QStringList{"batch-task",op,dest};args+=paths;p->start(core,args);
  }
  return true;
 }
 void newFolderInline(){
  if(!stableRows()||!path.startsWith('/')||!grid->isVisible())return;
  if(auto*old=grid->viewport()->findChild<QWidget*>("inlineFolderCreator")){old->hide();old->deleteLater();}
  auto*holder=new QWidget(grid->viewport());
  holder->setObjectName("inlineFolderCreator");
  holder->setStyleSheet("QWidget#inlineFolderCreator{background:palette(window);border:1px solid palette(mid);border-radius:0;}");
  auto*layout=new QVBoxLayout(holder);
  layout->setContentsMargins(3,2,3,3);layout->setSpacing(2);
  auto*icon=new QLabel(holder);
  icon->setAlignment(Qt::AlignCenter);
  icon->setPixmap(themed("folder").pixmap(48,48));
  layout->addWidget(icon,1);
  auto*editor=new QLineEdit(holder);
  editor->setObjectName("newFolderEditor");
  editor->setText("New Folder");
  editor->setAlignment(Qt::AlignCenter);
  editor->installEventFilter(this);
  layout->addWidget(editor);
  auto cell=GridDelegate::fittedCell(grid),view=grid->viewport()->size();
  int columns=qMax(1,GridDelegate::availableWidth(grid)/qMax(1,GridDelegate::cellSize(grid->iconSize().width()).width()));
  int next=model.rowCount(),x=0,y=0;
  if(next>0){auto last=grid->visualRect(model.index(next-1,0));if(last.isValid()){if(next%columns){x=last.right()+1;y=last.top();}else y=last.bottom()+1;}}
  if(y<0||y>view.height()-cell.height()){x=qMax(0,view.width()-cell.width());y=0;}
  holder->setGeometry(x,y,qMin(view.width(),cell.width()),qMax(110,cell.height()));
  const auto creationPath=path;const auto creationGeneration=generation;connect(editor,&QLineEdit::returnPressed,this,[this,holder,editor,creationPath,creationGeneration]{
   if(path!=creationPath||generation!=creationGeneration){holder->hide();holder->deleteLater();return;}auto name=editor->text().trimmed();
   if(name.isEmpty()||name=="."||name==".."||name.contains('/')){showOperationError("Invalid folder name");return;}
   auto dst=QDir(path).filePath(name);
   holder->deleteLater();grid->setFocus();
   job({"mkdir",dst},[this](auto){refresh();});
  });
  holder->show();editor->setFocus();editor->selectAll();
 }
 void operation(QString op){if(mtpBusy||!stableRows())return;
  // Keyboard current-index focus can survive Ctrl-deselect. A destructive
  // selection operation requires explicit selection, never that old focus.
  if((op=="trash"||op=="delete"||op=="restore"||op=="cut"||op=="rename")&&(!view||!view->selectionModel()->hasSelection()))return;if(op=="paste"&&!path.startsWith('/')&&QApplication::clipboard()->mimeData()&&(QApplication::clipboard()->mimeData()->hasFormat(trashClipboardMime)||QApplication::clipboard()->mimeData()->hasFormat(archiveClipboardMime))){showOperationError("Choose a local destination outside Trash or archives");return;}if(trashBrowsePath(path)){if(op=="copy"||op=="cut")copyTrashSelection(op=="cut");return;}if(activeUsage()){if(op=="trash")deleteUsage(selection(false),false);else if(op=="delete")deleteUsage(selection(false),true);return;}if(archivePath(path)){if(op=="copy")copyArchiveSelection();else showOperationError("Archive browsing is read-only");return;}if(path==trashPath){if(op=="copy"||op=="cut"){copyTrashSelection(op=="cut");return;}if(op=="empty"){emptyTrashConfirmed();return;}if(op=="restore"){const auto paths=selection(false);if(!paths.isEmpty())batch("restore","",paths);}else if(op=="trash"||op=="delete")deleteTrashConfirmed();return;}if(path.startsWith("mtp:/")){mtpOperation(op);return;}if(op=="rename"){
  const auto paths=selection(false);if(paths.isEmpty())return;if(paths.size()>1){bulkRename();return;}
  // With one selected row, current may still be a different deselected row.
  const auto selectedRows=grid->selectionModel()->selectedIndexes();for(const auto&i:selectedRows)if(i.column()==0){grid->selectionModel()->setCurrentIndex(i,QItemSelectionModel::NoUpdate);grid->edit(i);break;}return;
 }if(op=="mkdir"){newFolderInline();}else if(op=="copy"||op=="cut"){const bool moving=op=="cut";const auto paths=selection(!moving);if(!paths.isEmpty()){copied=paths.first();clipboardPaths=paths;cut=moving;copyClipboard(cut);}}else if(op=="paste"){pasteClipboard();}else if(op=="trash"||op=="delete"){const auto paths=selection(false);if(paths.isEmpty())return;if(op=="trash")batch("trash","",paths);else confirmPermanentDelete(paths);}}
protected:
 static std::optional<StoredSession> readStoredSession(QSettings& settings){
  if(!settings.contains("tabs/size")||!settings.contains("geometry")||!settings.contains("activeTab"))return {};
  StoredSession value;value.active=settings.value("activeTab").toInt();value.geometry=settings.value("geometry").toByteArray();
  const int count=settings.beginReadArray("tabs");if(count<0||count>32){settings.endArray();return {};}
  value.tabs.reserve(count);
  for(int i=0;i<count;++i){settings.setArrayIndex(i);value.tabs.append({settings.value("path").toString(),settings.value("history").toStringList(),settings.value("pos").toInt(),settings.value("scroll").toInt(),settings.value("selected").toString()});}
  settings.endArray();if(settings.status()!=QSettings::NoError)return {};return value;
 }
 QString sessionPath(const QString&p)const{
  if(trashBrowsePath(p))return trashPath;QString result=p;if(archivePath(result)){auto it=archiveOrigins.constFind(archiveOuter(result));if(it!=archiveOrigins.cend())result=*it;}
  if(result.startsWith("mtp:/"))return QDir::homePath();return result;
 }
 void queueGestureSettings(){if(gestureCurrent==gestureStored)gestureTimer.stop();else gestureTimer.start();}
 void writeGestureSettings(QSettings&settings)const{if(gestureCurrent.sidebar!=gestureStored.sidebar)settings.setValue("sidebarWidth",gestureCurrent.sidebar);if(gestureCurrent.icon!=gestureStored.icon)settings.setValue("iconSize",gestureCurrent.icon);}
 void finishGestureSettings(){gestureStored=gestureCurrent;gestureTimer.stop();}
 void flushGestureSettings(){if(gestureCurrent==gestureStored)return;QSettings settings("ItsMeSamey","myfm");writeGestureSettings(settings);settings.sync();if(settings.status()==QSettings::NoError)finishGestureSettings();}
 void persistSession(bool flushGestures=false){
  if(!sessionFallbackFixtureWrites)for(const auto&arg:QCoreApplication::arguments())if(arg.startsWith("--")&&arg.endsWith("-test")){if(flushGestures)flushGestureSettings();return;}
  saveTab();
  if(!failedLaunchFallback.isEmpty()){if(flushGestures)flushGestureSettings();return;}
  StoredSession value;value.geometry=saveGeometry();value.tabs.reserve(tabStates.size());
  for(int i=0;i<tabStates.size();++i){const auto&t=tabStates.at(i);if(t.usage||t.path.isEmpty())continue;if(i==activeTab)value.active=value.tabs.size();
   auto history=t.history;for(int j=0;j<history.size();++j){const auto normalized=sessionPath(history.at(j));if(normalized!=history.at(j))history[j]=normalized;}
   value.tabs.append({sessionPath(t.path),std::move(history),t.pos,t.scroll,t.path.startsWith('/')?t.selected:QString()});
  }
  // A watcher refresh may update the visible directory without changing any
  // persistent session field. Do not touch QSettings or its atomic file then.
  const bool sessionDirty=(!value.tabs.isEmpty()||activeUsage())&&(!storedSession||*storedSession!=value);
  const bool gestureDirty=flushGestures&&gestureCurrent!=gestureStored;
  if(!sessionDirty&&!gestureDirty)return;
  QSettings settings("ItsMeSamey","myfm");if(sessionDirty){settings.beginWriteArray("tabs");
  for(int i=0;i<value.tabs.size();++i){settings.setArrayIndex(i);const auto&t=value.tabs.at(i);settings.setValue("path",t.path);settings.setValue("history",t.history);settings.setValue("pos",t.pos);settings.setValue("scroll",t.scroll);settings.setValue("selected",t.selected);}
  settings.endArray();settings.setValue("activeTab",value.active);settings.setValue("geometry",value.geometry);}if(gestureDirty)writeGestureSettings(settings);settings.sync();
  // Failed writes remain dirty and retry on the next normal persist/close,
  // without a permanent retry timer or idle filesystem activity.
  if(settings.status()==QSettings::NoError){if(sessionDirty)storedSession=std::move(value);if(gestureDirty)finishGestureSettings();}
 }
 void showEvent(QShowEvent*e)override{QMainWindow::showEvent(e);syncExposure();}
 void hideEvent(QHideEvent*e)override{QMainWindow::hideEvent(e);syncExposure();}
 bool event(QEvent*e)override{if(e->type()==QEvent::ApplicationPaletteChange)queueThemeRefresh();return QMainWindow::event(e);}
 void changeEvent(QEvent*e)override{QMainWindow::changeEvent(e);if(e->type()==QEvent::ActivationChange){refreshNavigationChrome();}else if(e->type()==QEvent::WindowStateChange)syncExposure();else if(e->type()==QEvent::StyleChange){queueChromeMetrics();queueThemeRefresh();}else if(e->type()==QEvent::FontChange||e->type()==QEvent::ApplicationFontChange){queueChromeMetrics();if(polishedFont!=qApp->font())queueThemeRefresh();}else if(e->type()==QEvent::PaletteChange||e->type()==QEvent::ApplicationPaletteChange||e->type()==QEvent::ThemeChange)queueThemeRefresh();}
 // A process-owned worker is not a background service: keep this window
 // alive and its task controls usable until real terminal receipts.
 void setCloseAfterOperations(bool pending){
  closeAfterOperations=pending;
  if(keepWindowOpenAction)keepWindowOpenAction->setVisible(pending);
 }
 void queueCloseAfterOperations(){
  if(shuttingDown||closePromptOpen||!closeAfterOperations||operationTasks.active()||closeOperationsPosted)return;
  closeOperationsPosted=true;
  QTimer::singleShot(0,this,[this]{
   closeOperationsPosted=false;
   if(shuttingDown||closePromptOpen||!closeAfterOperations||operationTasks.active())return;
   setCloseAfterOperations(false);close();
  });
 }
 void operationMembershipChanged(bool started){
  if(started){
   // A new operation is not covered by the earlier close consent.
   setCloseAfterOperations(false);
  }else queueCloseAfterOperations();
 }
 void closeEvent(QCloseEvent*e)override{
  if(!shuttingDown&&closePromptOpen){e->ignore();return;}
  if(!shuttingDown&&operationTasks.active()){
   e->ignore();setCloseAfterOperations(false);closePromptOpen=true;
   const auto admission=operationTasks.admissionSerial();
   const auto count=operationTasks.activeCount();
   QMessageBox confirm(QMessageBox::Question,tr("File operations in progress"),
    count==1?tr("1 file operation in this window has not finished."):tr("%1 file operations in this window have not finished.").arg(count),QMessageBox::NoButton,this);
   confirm.setObjectName("closePendingOperationsDialog");confirm.setTextFormat(Qt::PlainText);
   confirm.setInformativeText(tr("Closing now would interrupt these operations. You can keep the window open, or close it automatically when all operations finish. Resume or cancel paused operations in Tasks. No operation will be forcibly stopped."));
   auto*keep=confirm.addButton(tr("Keep open"),QMessageBox::RejectRole);
   auto*finish=confirm.addButton(tr("Close when finished"),QMessageBox::AcceptRole);
   keep->setObjectName("keepOperationsOpen");finish->setObjectName("closeAfterOperations");
   confirm.setDefaultButton(keep);confirm.setEscapeButton(keep);
   confirm.exec();closePromptOpen=false;
   if(shuttingDown||confirm.clickedButton()!=finish)return;
   if(operationTasks.admissionSerial()!=admission){showOperationError(tr("A new file operation started. Close again when ready."));return;}
   setCloseAfterOperations(true);queueCloseAfterOperations();return;
  }
  if(!shuttingDown)persistSession(true);QMainWindow::closeEvent(e);if(e->isAccepted())retire();
 }
 // All native drop targets share one admission and action contract. A
 // successful event means a task was admitted, not that an asynchronous
 // file transfer has completed. Never acknowledge Move to a foreign source.
 static bool trustedLocalDrag(const QDropEvent*e){
  const auto*m=e->mimeData();return m&&m->hasFormat(FileGrid::localMarker)&&dynamic_cast<FileGrid*>(e->source())!=nullptr;
 }
 static QStringList strictDropUrls(const QMimeData*m){
  QStringList files;QSet<QString> seen;qsizetype bytes=0;
  if(!m||!m->hasUrls())return {};
  for(const auto&url:m->urls()){
   if(!url.isLocalFile()||!url.host().isEmpty()||url.hasQuery()||url.hasFragment())return {};
   auto file=url.toLocalFile();if(!file.startsWith('/')||file.contains(QChar(0)))return {};
   const auto raw=QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toLatin1());
   if(raw!=QFile::encodeName(file))return {}; // no lossy filename alias
   while(file.size()>1&&file.endsWith('/'))file.chop(1);
   const auto name=QFileInfo(file).fileName();if(file=="/"||name.isEmpty()||name=="."||name=="..")return {};
   if(seen.contains(file))continue;
   struct stat st{};const auto native=QFile::encodeName(file);
   if(::lstat(native.constData(),&st)!=0||(!S_ISREG(st.st_mode)&&!S_ISDIR(st.st_mode)&&!S_ISLNK(st.st_mode)))return {};
   bytes+=native.size()+1;if(bytes>1024*1024||files.size()>=4096)return {}; // keep argv bounded
   seen.insert(file);files<<file;
  }
  return files;
 }
 static QStringList dropReceiptRows(const QByteArray&payload){
  if(payload.isEmpty()||payload.size()>1024*1024)return {};
  QJsonParseError error;const auto document=QJsonDocument::fromJson(payload,&error);
  if(error.error!=QJsonParseError::NoError||!document.isArray())return {};
  QStringList rows;for(const auto&v:document.array()){
   if(!v.isObject()||v.toObject().isEmpty()||rows.size()>=4096)return {};
   const auto encoded=QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact);
   if(encoded.size()>64*1024)return {};rows<<QString::fromUtf8(encoded);
  }
  return rows;
 }
 bool admitDestinationDrop(QDropEvent*e,const QString&dest,bool commit){
  const auto reject=[&](const QString&why=QString()){e->ignore();if(commit&&!why.isEmpty())showOperationError(why);return false;};
  const auto accept=[&]{e->setDropAction(Qt::CopyAction);e->accept();return true;};
  if(shuttingDown||batchActive||mtpBusy||!stableRows()||dest.isEmpty()||!(e->possibleActions()&Qt::CopyAction))return reject();
  const auto*m=e->mimeData();if(!m)return reject();
  const bool archive=m->hasFormat(archiveClipboardMime),trash=m->hasFormat(trashClipboardMime),device=m->hasFormat(mtpClipboardMime)||m->hasFormat(MtpDragCapability::mime);
  const int privateKinds=int(archive)+int(trash)+int(device);
  const bool local=trustedLocalDrag(e)&&!privateKinds&&!m->hasFormat(FileGrid::archiveMarker);
  const bool ctrl=e->modifiers().testFlag(Qt::ControlModifier),shift=e->modifiers().testFlag(Qt::ShiftModifier);
  if(privateKinds>1||(!privateKinds&&!m->hasUrls())||(local&&ctrl&&shift))return reject();
  if(dest==trashPath){
   // The named Trash target is an intentional recoverable move only for
   // verified in-process local originals. Foreign/private exports stay copy-only.
   if(!local||ctrl)return reject();
   if(!commit)return accept();
   const auto files=strictDropUrls(m);if(files.isEmpty())return reject("Invalid local Trash drag selection");
   return batch("trash",{},files,false,true)?accept():reject();
  }
  if(dest.startsWith("mtp:/")){
   if(privateKinds||!mtpValidDestination(dest)||clipboardMoving(m))return reject();
   if(!commit)return accept();
   const auto files=strictDropUrls(m);if(files.isEmpty())return reject("Select local files or folders for device upload");
   return uploadMtpFiles(dest,files)?accept():reject();
  }
  if(!dest.startsWith('/'))return reject();
  // Hover only provides route feedback. Filesystem/path checks are done once
  // on commit, not every mouse position; backend rechecks before mutation.
  if(!commit)return accept();
  if(!QFileInfo(dest).isDir()||::faccessat(AT_FDCWD,QFile::encodeName(dest).constData(),W_OK|X_OK,AT_EACCESS)!=0)return reject("Drop destination is unavailable or read-only");
  if(device){
   const auto data=m->data(mtpClipboardMime);
   if(!admittedMtpPayload(data).isEmpty()){
    const bool copied=downloadMtpPayload(data,dest,true);
    if(copied)markDirectMtpDrop(data);return copied?accept():reject();
   }
   if(!m->hasFormat(MtpDragCapability::mime))return reject("Device drag selection expired or belongs to another window");
   return receiveCooperativeMtpDrop(m->data(MtpDragCapability::mime),dest)?accept():reject();
  }
  if(archive||trash){
   const auto rows=dropReceiptRows(m->data(archive?archiveClipboardMime:trashClipboardMime));
   if(rows.isEmpty())return reject("Invalid or oversized virtual-file selection");
   if(!batch(archive?"archive-clipboard-copy":"trash-clipboard-copy",dest,rows,false,true))return reject();
   if(archive)if(auto*source=dynamic_cast<FileGrid*>(e->source()))source->archiveCopiedDirectly();
   return accept();
  }
  const auto files=strictDropUrls(m);if(files.isEmpty())return reject("Drop contains unsupported, missing or nonlocal files");
  const auto canonicalDest=QFileInfo(dest).canonicalFilePath();if(canonicalDest.isEmpty())return reject("Drop destination changed");
  const bool moving=local&&shift&&!ctrl;
  for(const auto&file:files){
   QFileInfo source(file);const auto parent=QFileInfo(source.absolutePath()).canonicalFilePath();
   if(parent.isEmpty())return reject("Drag source changed");
   if(local&&parent==canonicalDest&&(moving||!ctrl))return reject(); // ordinary same-folder drag is not duplicate
   if(source.isDir()&&!source.isSymLink()){
    const auto canonicalSource=source.canonicalFilePath();
    if(canonicalSource.isEmpty()||canonicalDest==canonicalSource||canonicalDest.startsWith(canonicalSource+"/"))return reject("Cannot drop a folder into itself or its descendants");
   }
  }
  return batch(moving?"move":"copy",dest,files,false,true)?accept():reject();
 }
 void clearDestinationDropFeedback(){
  if(gridDelegate)gridDelegate->setDropTarget({});
  if(sidebarDelegate)sidebarDelegate->setDropTarget({});
  if(tabs)static_cast<CompactTabs*>(tabs)->setDropTarget(-1);
 }
 static bool fileDestinationMime(const QMimeData*m){
  return m&&(m->hasUrls()||m->hasFormat(archiveClipboardMime)||
    m->hasFormat(trashClipboardMime)||m->hasFormat(mtpClipboardMime)||m->hasFormat(MtpDragCapability::mime)||
    m->hasFormat(FileGrid::archiveMarker)||m->hasFormat(FileGrid::localMarker));
 }
 static bool destinationDragEvent(QEvent::Type type){
  return type==QEvent::DragEnter||type==QEvent::DragMove||type==QEvent::Drop||type==QEvent::DragLeave;
 }
 QWidget* destinationWidgetAt(QPoint point)const{
  // The top-level native event coordinates are window-local. Resolve
  // the actual visible child so obscured/hidden targets cannot receive a drop.
  for(auto*w=childAt(point);w&&w!=this;w=w->parentWidget()){
   // An independent editor or control is not the containing file pane.
   if(qobject_cast<QLineEdit*>(w)||qobject_cast<QTextEdit*>(w)||
      qobject_cast<QPlainTextEdit*>(w)||qobject_cast<QAbstractSpinBox*>(w)||
      qobject_cast<QComboBox*>(w)||qobject_cast<QAbstractButton*>(w))return nullptr;
   if((grid&&w==grid->viewport())||(list&&w==list->viewport())||
      (side&&w==side->viewport())||(tabs&&w==tabs))
    return w->isVisible()&&w->isEnabled()&&w->acceptDrops()?w:nullptr;
   if(w->acceptDrops())return nullptr; // an independent drop target
  }
  return nullptr;
 }
 bool routeDestinationDrop(QWidget*target,QEvent*event,QPoint point){
  const auto type=event->type();
  if(type==QEvent::DragLeave){clearDestinationDropFeedback();return true;}
  if(!destinationDragEvent(type))return false;
  auto*e=static_cast<QDropEvent*>(event);const bool commit=type==QEvent::Drop;
  const bool filePane=grid&&target==grid->viewport(),sidePane=side&&target==side->viewport(),tabPane=tabs&&target==tabs;
  const bool trashPane=list&&target==list->viewport()&&view==list&&path==trashPath;
  QString dest;QModelIndex folder,sideTarget;int tabTarget=-1;
  if(filePane&&view==grid&&(path.startsWith('/')||path.startsWith("mtp:/"))){
   const auto i=grid->indexAt(point);dest=path;
   if(i.isValid()&&model.dir(i.row())){
    // An unsafe/unknown folder row is not a fallback drop into its parent.
    dest=model.safe(i.row())?(path.startsWith("mtp:/")?mtpChildFolder(i.row()):QDir(path).filePath(model.file(i.row()))):QString();
    if(!dest.isEmpty())folder=i;
   }
  }else if(trashPane){
   dest=trashPath;
  }else if(sidePane){
   sideTarget=side->indexAt(point);if(sideTarget.isValid())dest=sideTarget.data(Qt::UserRole).toString();
  }else if(tabPane){
   const int index=tabs->tabAt(point);
   if(index>=0&&index<tabStates.size()&&!tabStates[index].usage){dest=index==activeTab?path:tabStates[index].path;tabTarget=index;}
  }
  const bool accepted=admitDestinationDrop(e,dest,commit);
  // Clear the previous region on every target transition, including
  // invalid gaps. Delegates only repaint when the highlight actually changes.
  // Accepted blank/current-directory/Trash drops remain valid without
  // coloring the whole pane. Only an actual folder, Places entry or tab
  // has a target-specific indicator. The selection rectangle is separate.
  if(gridDelegate)gridDelegate->setDropTarget(accepted&&!commit&&filePane?folder:QModelIndex());
  if(sidebarDelegate)sidebarDelegate->setDropTarget(accepted&&!commit&&sidePane?sideTarget:QModelIndex());
  if(tabs)static_cast<CompactTabs*>(tabs)->setDropTarget(accepted&&!commit&&tabPane?tabTarget:-1);
  return true; // exclusively own this native drop, even when rejected
 }
 bool eventFilter(QObject*obj,QEvent*event)override{
  if(obj==exposureWindow.data()&&destinationDragEvent(event->type())){
   // QWidget's implicit drag target only receives further moves if
   // its first DragEnter was accepted. A Places header/blank/invalid row
   // may be entered before a valid row in that same viewport. Route the
   // native window event itself, without falsely acknowledging Copy for
   // transit and without redispatching the event or changing its MIME/source.
   const auto type=event->type();
   if(type==QEvent::DragLeave){
    const bool owned=std::exchange(nativeDestinationGesture,false);
    clearDestinationDropFeedback();return owned;
   }
   auto*e=static_cast<QDropEvent*>(event);const bool fileMime=fileDestinationMime(e->mimeData());
   // Pure text and other unrelated drops keep Qt's normal editor handling.
   // Once a file gesture is owned, never fall through to a stale child target.
   if(type==QEvent::DragEnter)nativeDestinationGesture=fileMime;
   if(!fileMime&&!nativeDestinationGesture)return false;
   nativeDestinationGesture=type!=QEvent::Drop;
   if(shuttingDown||!fileMime){event->ignore();clearDestinationDropFeedback();return true;}
   const auto point=e->position().toPoint();auto*target=destinationWidgetAt(point);
   return routeDestinationDrop(target,event,target?target->mapFrom(this,point):QPoint());
  }
  if(shuttingDown)return false;

 if(side&&(obj==side||obj==side->viewport())&&(event->type()==QEvent::ShortcutOverride||event->type()==QEvent::KeyPress)){
  auto*key=static_cast<QKeyEvent*>(event);const auto modifiers=key->modifiers();
  if((key->key()==Qt::Key_Return||key->key()==Qt::Key_Enter)&&(modifiers==Qt::NoModifier||modifiers==Qt::KeypadModifier)){
   key->accept();if(event->type()==QEvent::KeyPress&&!key->isAutoRepeat())activateSidebarEntry(side->currentItem());return true;
  }
  if((key->key()==Qt::Key_Delete&&(modifiers==Qt::NoModifier||modifiers==Qt::ShiftModifier))||
     (key->key()==Qt::Key_F2&&modifiers==Qt::NoModifier)){key->accept();return true;}
 }
 // Own file clipboard shortcuts at the actual focused item view before
 // QAction/default item-view handling. An inline rename/address editor
 // remains a normal text editor and keeps its own keyboard clipboard.
 if((event->type()==QEvent::ShortcutOverride||event->type()==QEvent::KeyPress)&&view&&
    (view==grid||view==list)&&(obj==view||obj==view->viewport())){
  auto*focus=QApplication::focusWidget();const bool childEditor=focus&&focus!=view&&focus!=view->viewport()&&view->isAncestorOf(focus);
  if(!childEditor){auto*key=static_cast<QKeyEvent*>(event);const char*op=key->matches(QKeySequence::Copy)?"copy":key->matches(QKeySequence::Cut)?"cut":key->matches(QKeySequence::Paste)?"paste":nullptr;
   if(op){key->accept();if(event->type()==QEvent::KeyPress&&stableRows()&&!key->isAutoRepeat()&&
      (QLatin1StringView(op)==QLatin1StringView("paste")||view->selectionModel()->hasSelection()))operation(QString::fromLatin1(op));return true;}
  }
 }if(obj==exposureWindow.data()&&event->type()==QEvent::Expose){syncExposure();return false;}if(obj==exposureWindow.data()&&event->type()==QEvent::DevicePixelRatioChange){queueChromeMetrics();if(gridDelegate){gridDelegate->invalidateLayout();queueGridLayout();}return false;}if(obj==exposureWindow.data()&&event->type()==QEvent::ThemeChange){queueThemeRefresh();return false;}if((obj==side||obj==navigationToolbar)&&(event->type()==QEvent::FontChange||event->type()==QEvent::StyleChange||event->type()==QEvent::ApplicationFontChange))queueChromeMetrics();if(event->type()==QEvent::MouseButtonPress&&((side&&obj==side->viewport())||(tabs&&obj==tabs)))cancelInlineRename();if(gridDelegate&&obj&&obj->objectName()=="placesResizeHandle"){
 if(event->type()==QEvent::MouseButtonPress&&static_cast<QMouseEvent*>(event)->button()==Qt::LeftButton)gridDelegate->setInteractiveResize(true);
 if((event->type()==QEvent::MouseButtonRelease&&static_cast<QMouseEvent*>(event)->button()==Qt::LeftButton)||event->type()==QEvent::UngrabMouse||event->type()==QEvent::Hide||event->type()==QEvent::WindowDeactivate){
  if(gridDelegate->resizing()){gridDelegate->setInteractiveResize(false);queueGridLayout(true);}
 }
}if(!stableRows()&&((grid&&obj==grid->viewport())||(list&&obj==list->viewport()))&&(event->type()==QEvent::MouseButtonPress||event->type()==QEvent::MouseButtonRelease||event->type()==QEvent::MouseButtonDblClick||event->type()==QEvent::DragEnter||event->type()==QEvent::DragMove||event->type()==QEvent::Drop||event->type()==QEvent::KeyPress)){event->ignore();return true;}if(obj==crumbs&&event->type()==QEvent::MouseButtonRelease&&static_cast<QMouseEvent*>(event)->button()==Qt::LeftButton){editLocation();return true;}if(grid&&obj==grid->viewport()&&event->type()==QEvent::Hide)cancelArchiveDrag();if(grid&&obj==grid->viewport()&&(event->type()==QEvent::Leave||event->type()==QEvent::Hide||event->type()==QEvent::Wheel))hideHover();if(obj&&obj->objectName()=="newFolderEditor"&&event->type()==QEvent::KeyPress&&static_cast<QKeyEvent*>(event)->key()==Qt::Key_Escape){auto*editor=static_cast<QWidget*>(obj);editor->parentWidget()->deleteLater();grid->setFocus();return true;}if(grid&&obj==grid->viewport()&&event->type()==QEvent::Resize){hideHover();queueGridLayout(true);}if(grid&&obj==grid->viewport()&&event->type()==QEvent::Show&&layoutDirty)queueGridLayout();if(grid&&obj==grid&&gridDelegate&&(event->type()==QEvent::FontChange||event->type()==QEvent::ApplicationFontChange||event->type()==QEvent::StyleChange)){gridDelegate->invalidateLayout();queueGridLayout();}if(grid&&obj==grid->viewport()&&event->type()==QEvent::ToolTip){QToolTip::hideText();return true;}if(address&&obj==address){if(event->type()==QEvent::KeyPress&&static_cast<QKeyEvent*>(event)->key()==Qt::Key_Escape){cancelLocationEdit(true);return true;}if(event->type()==QEvent::FocusOut&&static_cast<QFocusEvent*>(event)->reason()!=Qt::PopupFocusReason)cancelLocationEdit();}if(event->type()==QEvent::MouseButtonRelease){auto*e=static_cast<QMouseEvent*>(event);if(e->button()==Qt::MiddleButton){if(tabs&&obj==tabs){int index=tabs->tabAt(e->position().toPoint());if(index>=0){closeTab(index);return true;}}if(grid&&obj==grid->viewport()&&(path.startsWith('/')||archivePath(path)||trashBrowsePath(path)||path.startsWith("mtp:/"))){auto i=grid->indexAt(e->position().toPoint());if(i.isValid()&&model.safe(i.row())&&model.dir(i.row())){addTab(path.startsWith("mtp:/")?namedMtpChild(i.row()):trashBrowsePath(path)?trashBrowseChild(path,model.file(i.row())):archivePath(path)?archiveChild(path,model.file(i.row())):QDir(path).filePath(model.file(i.row())));return true;}}if(side&&obj==side->viewport()){auto*i=side->itemAt(e->position().toPoint());if(i){auto p=i->data(0,Qt::UserRole).toString();if(!p.isEmpty()){addTab(p);return true;}}}}}if(grid&&obj==grid->viewport()&&event->type()==QEvent::Wheel){auto*e=static_cast<QWheelEvent*>(event);if(e->modifiers()&Qt::ControlModifier){int delta=e->angleDelta().y();if(delta){int size=qBound(24,grid->iconSize().width()+(delta>0?8:-8),160);if(size!=grid->iconSize().width()){grid->setIconSize(QSize(size,size));gridDelegate->invalidateLayout();grid->doItemsLayout();gestureCurrent.icon=size;queueGestureSettings();grid->viewport()->update();}}e->accept();return true;}}if((grid&&obj==grid->viewport())||(list&&obj==list->viewport())||(side&&obj==side->viewport())||(tabs&&obj==tabs)){
  if(destinationDragEvent(event->type())){
   auto*target=static_cast<QWidget*>(obj);
   return routeDestinationDrop(target,event,event->type()==QEvent::DragLeave?QPoint():static_cast<QDropEvent*>(event)->position().toPoint());
  }
 }if(side&&obj==side->viewport()&&event->type()==QEvent::MouseButtonRelease){auto*m=static_cast<QMouseEvent*>(event);auto i=side->indexAt(m->position().toPoint());if(m->button()==Qt::LeftButton&&DeviceDelegate::ejectable(i)&&sidebarDelegate->ejectRect(side->visualRect(i),side->layoutDirection()).contains(m->position().toPoint())){auto d=i.data(Qt::UserRole+1).toString();job({"unmount",d},[this](auto){devices();});return true;}}return QMainWindow::eventFilter(obj,event);}
public:
 int sessionFallbackFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_SESSION_FALLBACK_FIXTURE")).canonicalPath();
  const auto mode=qEnvironmentVariable("MYFM_SESSION_FALLBACK_MODE"),home=QDir::homePath();
  QSettings settings("ItsMeSamey","myfm");const auto config=settings.fileName();
  if(qApp->platformName()!="offscreen"||root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||
     home!=scratch+"/home"||qEnvironmentVariable("XDG_CONFIG_HOME")!=scratch+"/config"||
     QFileInfo(config).canonicalFilePath()!=scratch+"/config/ItsMeSamey/myfm.conf"||
     QCoreApplication::arguments().value(1)!=scratch+"/missing"||QFileInfo::exists(scratch+"/missing")||
     QFileInfo::exists(scratch+"/missing-again")||!QFileInfo(home+"/selected.txt").isFile()||
     !QFileInfo(scratch+"/C").isDir()||(mode!="close"&&mode!="navigate"&&mode!="tab"))return 550;
  struct Snapshot{QByteArray bytes;qulonglong inode;qlonglong sec,nsec;bool operator==(const Snapshot&)const=default;};
  auto snapshot=[&]()->std::optional<Snapshot>{struct stat st{};QFile f(config);
   if(::stat(QFile::encodeName(config).constData(),&st)!=0||!f.open(QIODevice::ReadOnly))return {};
   return Snapshot{f.readAll(),qulonglong(st.st_ino),qlonglong(st.st_mtim.tv_sec),qlonglong(st.st_mtim.tv_nsec)};
  };
  const auto before=snapshot();const auto previous=storedSession;
  if(!before||!previous||previous->tabs.size()!=1||previous->tabs[0].path!=scratch+"/B")return 551;
  // Ordinary test flags suppress writes; allow actual timers and close
  // persistence only inside the verified disposable settings namespace.
  sessionFallbackFixtureWrites=true;
  auto settle=[](int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<7000)settle(10);return predicate();};
  if(!until([&]{return path==home&&failedLaunchFallback==home&&stableRows()&&model.rowCount()>0;}))return 552;
  const auto rows=model.match(model.index(0,0),Qt::DisplayRole,QStringLiteral("selected.txt"),1,Qt::MatchExactly);
  if(rows.size()!=1)return 553;
  grid->selectionModel()->setCurrentIndex(rows.first(),QItemSelectionModel::ClearAndSelect);settle(650);
  if(!grid->selectionModel()->isSelected(rows.first())||storedSession!=previous||snapshot()!=before)return 554;
  navigate(scratch+"/missing-again");
  if(!until([&]{return path==home&&pending==home&&stableRows()&&!scan;}))return 555;
  settle(650);
  if(storedSession!=previous||snapshot()!=before||failedLaunchFallback!=home)return 556;
  if(mode=="close"){
   if(!close()||snapshot()!=before)return 557;
  }else{
   if(mode=="navigate")navigate(scratch+"/C");else addTab(home);
   const auto adopted=mode=="navigate"?scratch+"/C":home;
   const int count=mode=="navigate"?1:2;
   if(!until([&]{return path==adopted&&stableRows()&&failedLaunchFallback.isEmpty()&&storedSession&&
    storedSession->tabs.size()==count&&storedSession->active==count-1&&storedSession->tabs.last().path==adopted;}))return 558;
   const auto after=snapshot();
   if(!after||after==before||storedSession==previous)return 559;
   settle(650);
   if(snapshot()!=after||!close()||snapshot()!=after)return 560;
  }
  fprintf(stderr,"SESSION_FALLBACK_PASS %s selection failed retry close/adoption no redundant writes\n",qPrintable(mode));return 0;
 }
 // Test-only synthetic worker: one captured listing is withheld while a
 // real create event arrives; a padded valid packet also crosses the cache
 // cap without creating tens of thousands of files. No production polling.
 void directoryWatchCacheFixture(){
  const auto root=QCoreApplication::arguments().value(2);
  const auto large=QDir(root).filePath("large"),slow=QDir(root).filePath("slow"),last=QDir(root).filePath("last");
  if(root.isEmpty()||root!=qEnvironmentVariable("MYFM_WATCH_CACHE_TEST_ROOT")||!QFileInfo(root).fileName().startsWith("watch-cache-")||QFileInfo(root).canonicalFilePath()!=root||path==root||!QFileInfo(large).isDir()||QFileInfo(large).isSymLink()||!QFileInfo(slow).isDir()||QFileInfo(slow).isSymLink()||!QFileInfo(last).isDir()||QFileInfo(last).isSymLink()){qApp->exit(201);return;}
  auto*timer=new QTimer(this);timer->setInterval(25);auto phase=std::make_shared<int>(0);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
  auto touch=[](const QString&p){QFile f(p);return f.open(QIODevice::WriteOnly)&&f.write("x",1)==1;};
  auto count=[root](const QString&name){QFile f(QDir(root).filePath(name+".count"));return f.open(QIODevice::ReadOnly)?f.readAll().count('\n'):0;};
  connect(timer,&QTimer::timeout,this,[=,this]{
   auto fail=[&](const char*reason){fprintf(stderr,"DIRECTORY_WATCH_CACHE FAIL phase=%d %s\n",*phase,reason);timer->stop();qApp->exit(202);};
   auto has=[this](const QString&name){return model.findVisibleName(name)>=0;};
   if(elapsed->elapsed()>16000){fail("timeout");return;}
   switch(*phase){
   case 0:if(path==large&&stableRows()&&has("before.txt")){
    if(directoryCache.contains(large)||!watcher.directories().contains(large)||!selfWatch.matches(large)){fail("oversized packet was cached or not watched");return;}
    if(!touch(large+"/outside.txt")){fail("fixture create");return;}++*phase;
   }break;
   case 1:if(path==large&&has("outside.txt")&&pendingDirectoryWatch.isEmpty()){
    if(count("large")!=2||directoryCache.contains(large)){fail("oversized refresh or cache count");return;}navigate(slow);++*phase;
   }break;
   case 2:if(QFileInfo::exists(root+"/slow.captured")){
    if(!watcher.directories().contains(slow)||!touch(slow+"/during.txt")){fail("pending route not watched");return;}++*phase;
   }break;
   case 3:if(pendingDirectoryChanged){
    if(count("slow")!=1||!touch(root+"/slow.release")){fail("competing scan or fixture release");return;}++*phase;
   }break;
   case 4:if(path==slow&&has("during.txt")&&pendingDirectoryWatch.isEmpty()){
    if(count("slow")!=2||watcher.directories().contains(large)||!directoryCache.contains(slow)){fail("pending refresh or stale oversized watch");return;}navigate(last);++*phase;
   }break;
   case 5:if(path==last&&has("before.txt")&&pendingDirectoryWatch.isEmpty()){
    if(!watcher.directories().contains(slow)||!touch(slow+"/inactive.txt")){fail("cached inactive route not watched");return;}++*phase;
   }break;
   case 6:if(!directoryCache.contains(slow)){
    if(watcher.directories().contains(slow)||selfWatch.paths().contains(slow)||count("slow")!=2||watcher.directories().size()>14||selfWatch.paths().size()>14){fail("inactive watch or unsolicited rescan");return;}navigate(slow);++*phase;
   }break;
   case 7:if(path==slow&&has("inactive.txt")&&pendingDirectoryWatch.isEmpty()){
    if(count("slow")!=3||!watcher.directories().contains(slow)||!directoryCache.contains(slow)){fail("inactive cache not refreshed on return");return;}
    if(!touch(slow+"/failure.txt")){fail("failed refresh fixture trigger");return;}++*phase;
   }break;
   case 8:if(QFileInfo::exists(root+"/failure.captured")){
    if(!touch(slow+"/retry.txt")){fail("failed refresh dirty trigger");return;}++*phase;
   }break;
   case 9:if(pendingDirectoryChanged){
    if(count("slow")!=4||!touch(root+"/failure.release")){fail("failed refresh release");return;}++*phase;
   }break;
   case 10:if(unavailableDirectory==slow){
    if(stableRows()||model.rowCount()!=0){fail("failed refresh retained actionable rows");return;}++*phase;
   }break;
   case 11:if(path==slow&&stableRows()&&has("retry.txt")&&pendingDirectoryWatch.isEmpty()){
    if(count("slow")!=5||!QDir().rename(slow,root+"/gone")){fail("dirty failure retry or directory removal");return;}++*phase;
   }break;
   case 12:if(unavailableDirectory==slow){
    if(stableRows()||model.rowCount()!=0||watcher.directories().contains(slow)||count("slow")!=6){fail("removed directory state");return;}
    if(!QDir().mkdir(slow)||!touch(slow+"/recreated.txt")){fail("fixture recreate");return;}
    ++*phase;QTimer::singleShot(350,this,[phase]{if(*phase==13)++*phase;});
   }break;
   case 13:if(count("slow")!=6){fail("unwatchable path polled");return;}break;
   case 14:
    if(count("slow")!=6||stableRows()){fail("unwatchable path polled or stale rows");return;}
    navigate(slow,false);++*phase;break;
   case 15:if(path==slow&&stableRows()&&has("recreated.txt")&&pendingDirectoryWatch.isEmpty()){
    if(count("slow")!=7||!watcher.directories().contains(slow)||!selfWatch.matches(slow)){fail("explicit reopen did not restore watch");return;}
    // Replace the lexical route before its queued MOVE_SELF arrives.
    // The old inode survives, so the new listing must not inherit its watch.
    if(!QDir().rename(slow,root+"/again")||!QDir().mkdir(slow)||!touch(slow+"/replacement.txt")){fail("fixture atomic replacement");return;}++*phase;
   }break;
   case 16:if(path==slow&&stableRows()&&has("replacement.txt")&&pendingDirectoryWatch.isEmpty()){
    if(count("slow")!=8||has("recreated.txt")||!selfWatch.matches(slow)||!watcher.directories().contains(slow)||!touch(root+"/again/old-inode.txt")){fail("replacement retained stale inode");return;}
    ++*phase;QTimer::singleShot(350,this,[phase]{if(*phase==17)++*phase;});
   }break;
   case 17:if(count("slow")!=8){fail("retired inode still triggers refresh");return;}break;
   case 18:
    if(count("slow")!=8||!touch(slow+"/new-inode.txt")){fail("replacement watch fixture");return;}++*phase;break;
   case 19:if(path==slow&&stableRows()&&has("new-inode.txt")&&pendingDirectoryWatch.isEmpty()){
    if(count("slow")!=9||!selfWatch.matches(slow)||!touch(slow+"/identity-hold.txt")){fail("replacement content watch did not rebind");return;}++*phase;
   }break;
   case 20:if(QFileInfo::exists(root+"/identity.captured")){
    const auto receipt=pendingDirectorySelfReceipt;
    if(!receipt||pendingDirectoryWatch!=slow||count("slow")!=10){fail("pending identity receipt");return;}
    // Model a missing Qt content-watch admission independently from the
    // actual native inode receipt. Rebind synchronously before queued
    // MOVE_SELF, while the previous worker packet is still held.
    watcher.removePath(slow);pendingDirectoryWatchAdmitted=false;
    if(!QDir().rename(slow,root+"/held-inode")||!QDir().mkdir(slow)||!touch(slow+"/after-hold.txt")||!ensureDirectoryWatch(slow)||
       selfWatch.receipt(slow)==receipt||stableRows()||!touch(root+"/identity.release")){fail("pending receipt lost or stale action enabled");return;}++*phase;
   }break;
   case 21:
    if(stableRows()&&has("identity-hold.txt")){fail("stale pending packet became actionable");return;}
    if(path==slow&&stableRows()&&has("after-hold.txt")&&pendingDirectoryWatch.isEmpty()){
     if(count("slow")!=11||!selfWatch.matches(slow)||has("identity-hold.txt")){fail("pending receipt recovery");return;}
     timer->stop();fprintf(stderr,"DIRECTORY_WATCH_CACHE PASS oversized active, pending mutation, inactive invalidation, bounded watches, failed refresh, deletion/reopen, immediate replacement/rebind, independent pending inode receipt\n");qApp->exit(0);
    }break;
   }
  });timer->start();
 }
 // Geometry-only setup for the isolated compositor fixture. All actual
 // drag admission, motion, MIME negotiation and drops use real input events.
 void privateNativeDragPointsFixture(){
  const auto plan=QJsonDocument::fromJson(qgetenv("MYFM_PRIVATE_DND_PLAN")).object();
  const auto ready=plan["ready"].toString(),kind=plan["kind"].toString(),destination=plan["destination"].toString(),label=plan["label"].toString();
  const auto names=plan["names"].toArray();const auto initial=QCoreApplication::arguments().value(1);
  const auto tag=plan["tag"].toString(),dropProof=plan["dropProof"].toString();
  if(!dropProof.isEmpty()){
   const auto fixture=QDir(qEnvironmentVariable("MYFM_PRIVATE_DND_ROOT")).canonicalPath();
   const QFileInfo proof(dropProof);
   if(fixture.isEmpty()||kind!="blank"||!proof.isAbsolute()||
      !QDir(proof.absolutePath()).canonicalPath().startsWith(fixture+"/")){qApp->exit(93);return;}
   for(const auto&phase:QStringList{"baseline","active","clear"})for(const auto&suffix:QStringList{".request",".json"}){
    const QFileInfo f(dropProof+"."+phase+suffix);
    if(f.exists()||f.isSymLink()){qApp->exit(93);return;}
   }
  }
  const auto taskReceipt=plan["taskReceipt"].toString(),clipboardReady=plan["clipboardReady"].toString();
  const auto ordinaryClipboard=plan["ordinaryClipboard"].toString(),ordinaryProof=plan["ordinaryClipboardProof"].toString();
  const bool clipboardRevokeTest=plan["clipboardRevokeTest"].toBool();
  if(!ordinaryClipboard.isEmpty()||!ordinaryProof.isEmpty()){
   const auto fixture=QDir(qEnvironmentVariable("MYFM_PRIVATE_DND_ROOT")).canonicalPath();
   const QFileInfo original(ordinaryClipboard),proof(ordinaryProof),request(ordinaryProof+".request");
   if(fixture.isEmpty()||!original.isFile()||original.isSymLink()||!original.canonicalFilePath().startsWith(fixture+"/")||
      ordinaryProof.isEmpty()||!proof.isAbsolute()||!QDir(proof.absolutePath()).canonicalPath().startsWith(fixture+"/")||
      proof.exists()||proof.isSymLink()||request.exists()||request.isSymLink()){qApp->exit(93);return;}
  }
  const int taskReceiptCount=plan["taskReceiptCount"].toInt(1);
  if(taskReceiptCount<1||taskReceiptCount>2){qApp->exit(93);return;}
  if(!clipboardReady.isEmpty()){
   const auto fixture=QDir(qEnvironmentVariable("MYFM_PRIVATE_DND_ROOT")).canonicalPath();
   const QFileInfo file(clipboardReady);
   if(fixture.isEmpty()||!QDir(file.absolutePath()).canonicalPath().startsWith(fixture+"/")||
      file.exists()||file.isSymLink()||!file.isAbsolute()){qApp->exit(93);return;}
  }
  auto taskReceiptsSeen=std::make_shared<int>(0);
  if(!taskReceipt.isEmpty()){
   const auto fixture=QDir(qEnvironmentVariable("MYFM_PRIVATE_DND_ROOT")).canonicalPath();
   const QFileInfo file(taskReceipt);
   if(fixture.isEmpty()||!QDir(file.absolutePath()).canonicalPath().startsWith(fixture+"/")||
      file.exists()||file.isSymLink()||!file.isAbsolute()){qApp->exit(93);return;}
   // Private native fixture only: record the actual operation registry's
   // terminal state, never synthesize a drop or operation callback.
   operationTasks.terminal=[taskReceipt,taskReceiptCount,taskReceiptsSeen](const OperationTasks::Task&t){
    if(t.title!="Copy from device")return;
    const auto record=QJsonDocument(QJsonObject{{"state",int(t.state)},{"done",qint64(t.done)},{"total",qint64(t.total)},
       {"notify",t.notifyCompletion},{"error",t.error}}).toJson(QJsonDocument::Compact);
    const auto seen=++*taskReceiptsSeen;if(seen>taskReceiptCount){qApp->exit(93);return;}
    QFile f(seen==1?taskReceipt:taskReceipt+"."+QString::number(seen));
    if(!f.open(QIODevice::WriteOnly|QIODevice::NewOnly)||f.write(record)!=record.size())qApp->exit(93);
   };
  }
  const auto originalTab=activeTab;auto phase=std::make_shared<int>(0);auto selected=std::make_shared<bool>(false);
  auto clipboardReported=std::make_shared<int>(-1);auto clipboardNavigated=std::make_shared<bool>(false);
  auto clipboardRevoked=std::make_shared<bool>(false),ordinaryReported=std::make_shared<bool>(false);
  auto*timer=new QTimer(this);timer->setInterval(50);auto ticks=std::make_shared<int>(0);
  connect(timer,&QTimer::timeout,this,[=,this]{
   if(++*ticks>(plan["clipboardTest"].toBool()?1800:600)){qApp->exit(89);return;}
   if(!clipboardReady.isEmpty()&&*clipboardReported<*taskReceiptsSeen&&!mtpBusy&&cooperativeMtpClipboard&&
      ownsCooperativeMtpClipboard(cooperativeMtpClipboard)&&cooperativeMtpClipboard->transport&&
      cooperativeMtpClipboard->transport->accepting()&&!cooperativeMtpClipboard->transport->active()){
    const auto count=*taskReceiptsSeen;
    QFile f(count?clipboardReady+"."+QString::number(count):clipboardReady);
    if(!f.open(QIODevice::WriteOnly|QIODevice::NewOnly)||f.write("owner-active\n")!=13){qApp->exit(93);return;}
    *clipboardReported=count;
   }
   // Observe actual source navigation via the Places click. No test
   // code changes the current route or clipboard ownership itself.
   if(!clipboardReady.isEmpty()&&kind=="sidebar"&&!*clipboardNavigated&&
      path==destination&&!path.startsWith("mtp:/")&&stableRows()&&!mtpBusy&&
      cooperativeMtpClipboard&&ownsCooperativeMtpClipboard(cooperativeMtpClipboard)&&
      cooperativeMtpClipboard->transport&&cooperativeMtpClipboard->transport->accepting()&&
      !cooperativeMtpClipboard->transport->active()){
    QFile f(clipboardReady+".navigated");
    if(!f.open(QIODevice::WriteOnly|QIODevice::NewOnly)||f.write("owner-navigated\n")!=16){qApp->exit(93);return;}
    *clipboardNavigated=true;
   }
   if(clipboardRevokeTest&&!clipboardReady.isEmpty()&&!*clipboardRevoked&&mtpBusy&&
      ownedMtpClipboard.isEmpty()&&!cooperativeMtpClipboard&&cooperativeClipboardTransfers.size()==1){
    const auto work=cooperativeClipboardTransfers.cbegin().value();
    const auto rows=QJsonDocument::fromJson(work->offer->payload).object()["rows"].toArray();
    if(work->started&&!work->transferDone&&work->offer->transport&&work->offer->transport->active()&&
       mtpReleaseToken==work->offer->token&&mtpDeferredRelease==rows&&rows.size()==work->offer->total){
     QFile f(clipboardReady+".revoked");
     if(!f.open(QIODevice::WriteOnly|QIODevice::NewOnly)||f.write("revoked-active\n")!=15){qApp->exit(93);return;}
     *clipboardRevoked=true;
    }
   }
   // The test requests this observation only after both terminal tasks
   // and old worker unpins. A real ordinary clipboard must still belong
   // to the exact replacement, not an old MTP publication.
   if(!ordinaryProof.isEmpty()&&!*ordinaryReported&&QFileInfo::exists(ordinaryProof+".request")){
    auto*clipboard=QApplication::clipboard();const auto*m=clipboard->mimeData();
    if(clipboard->ownsClipboard()&&m&&m->urls()==QList<QUrl>{QUrl::fromLocalFile(ordinaryClipboard)}&&
       !clipboardMoving(m)&&!m->hasFormat(mtpClipboardMime)&&!m->hasFormat(MtpClipboardCapability::mime)){
     QFile f(ordinaryProof);
     if(!f.open(QIODevice::WriteOnly|QIODevice::NewOnly)||f.write("ordinary-owned\n")!=15){qApp->exit(93);return;}
     *ordinaryReported=true;
    }
   }
   if(!stableRows()||!view||!view->isVisible()||(path.startsWith("mtp:/")&&!mtpListed()))return;
   if(view==grid&&(!grid->acceptDrops()||!grid->viewport()->acceptDrops()||grid->dragEnabled()||grid->movement()!=QListView::Static)){
    fprintf(stderr,"NATIVE_DND_BAD_GRID_TARGET_FLAGS\n");qApp->exit(91);return;
   }
   if(kind=="tab"&&*phase==0){*phase=1;addTab(destination);return;}
   if(kind=="tab"&&*phase==1){if(path!=destination)return;*phase=2;tabs->setCurrentIndex(originalTab);return;}
   if(!initial.startsWith("mtp:/")&&path!=initial)return;
   if(initial.startsWith("mtp:/")&&path!=initial){
    // MTP mount navigation only admits a connected endpoint; traverse
    // its real listing in order rather than skipping to an unverified ID.
    if(!initial.startsWith(path+"/"))return;
    const auto next=path+"/"+initial.mid(path.size()+1).section('/',0,0);
    bool found=false;for(int i=0;i<model.rowCount();++i){if(mtpChildFolder(i)==next){found=true;break;}}
    if(found)navigate(next);return;
   }
   if(windowTitle()!=tag)setWindowTitle(tag);
   QPoint source,target,transit;bool hasSource=false,hasTarget=false,hasTransit=false;
   if(!names.isEmpty()){
    QModelIndexList chosen;for(const auto&name:names){auto matches=view->model()->match(view->model()->index(0,0),Qt::DisplayRole,name.toString(),1,Qt::MatchExactly);if(matches.isEmpty())return;chosen<<matches.first();}
    const auto hit=chosen.first();if(!*selected){view->setFocus();view->selectionModel()->setCurrentIndex(hit,QItemSelectionModel::ClearAndSelect);for(auto i:chosen)view->selectionModel()->select(i,QItemSelectionModel::Select);view->scrollTo(hit);*selected=true;}
    const auto rect=view->visualRect(hit);if(!rect.isValid()||!view->viewport()->rect().contains(rect.center()))return;
    source=view->viewport()->mapTo(this,rect.center());hasSource=true;
   }
   if(kind=="folder"){
    auto matches=view->model()->match(view->model()->index(0,0),Qt::DisplayRole,label,1,Qt::MatchExactly);if(matches.isEmpty())return;
    const auto rect=view->visualRect(matches.first());if(!rect.isValid()||!view->viewport()->rect().contains(rect.center()))return;
    target=view->viewport()->mapTo(this,rect.center());hasTarget=true;
   }else if(kind=="blank"||kind=="blank-transit"){
    auto*vp=view->viewport();for(int y=vp->height()-12;y>10&&!hasTarget;y-=23)for(int x=vp->width()-12;x>10;x-=23){const QPoint p(x,y);if(!view->indexAt(p).isValid()){target=vp->mapTo(this,p);hasTarget=true;break;}}
    if(kind=="blank-transit"){
     // Guarded fixture only: use a visible non-route Places header as
     // the first native enter, followed by the actual blank file viewport.
     for(QTreeWidgetItemIterator it(side);*it;++it){auto*i=*it;
      const auto rect=side->visualItemRect(i);if(!rect.isValid()||!side->viewport()->rect().contains(rect.center()))continue;
      const auto hit=side->indexAt(rect.center());
      if(!i->parent()&&hit.isValid()&&hit.data(Qt::UserRole).toString().isEmpty()){
       transit=side->viewport()->mapTo(this,rect.center());hasTransit=true;break;
      }
     }
     if(!hasTransit)return;
    }
   }else if(kind=="sidebar"||kind=="sidebar-invalid"){
    QPoint valid,invalid;bool hasValid=false,hasInvalid=false;
    for(QTreeWidgetItemIterator it(side);*it;++it){auto*i=*it;
     const auto rect=side->visualItemRect(i);if(!rect.isValid()||!side->viewport()->rect().contains(rect.center()))continue;
     auto hit=side->indexAt(rect.center());if(!hit.isValid())continue;
     const auto route=hit.data(Qt::UserRole).toString();
     if(route==destination&&!hasValid){valid=side->viewport()->mapTo(this,rect.center());hasValid=true;}
     if(!i->parent()&&route.isEmpty()&&!hasInvalid){invalid=side->viewport()->mapTo(this,rect.center());hasInvalid=true;}
     if(hasValid&&hasInvalid)break;
    }
    if(!hasValid)return;
    if(kind=="sidebar-invalid"){if(!hasInvalid)return;target=invalid;transit=valid;hasTarget=hasTransit=true;}
    else{target=valid;hasTarget=true;if(hasInvalid){transit=invalid;hasTransit=true;}}
   }else if(kind=="tab"&&*phase==2){
    for(int i=0;i<tabStates.size();++i){if(i==activeTab||tabStates[i].path!=destination)continue;const auto rect=tabs->tabRect(i);if(!rect.isValid())return;target=tabs->mapTo(this,rect.center());hasTarget=true;break;}
   }
   if((!names.isEmpty()&&!hasSource)||(kind!="source"&&!hasTarget))return;
   if(!dropProof.isEmpty()&&view==grid&&hasTarget){
    // Opt-in, on-request pixel observation only. The fixture never sets
    // hover state or synthesizes an event. A blank accepted destination
    // retains its ordinary viewport paint through a real native drag.
    const auto local=grid->viewport()->mapFrom(this,target);
    if(grid->indexAt(local).isValid()){qApp->exit(93);return;}
    for(const auto&phase:QStringList{"baseline","active","clear"}){
     const QFileInfo request(dropProof+"."+phase+".request");
     const auto output=dropProof+"."+phase+".json";
     if(!request.exists()||QFileInfo::exists(output))continue;
     if(!request.isFile()||request.isSymLink()||QFileInfo(output).isSymLink()){qApp->exit(93);return;}
     const auto image=grid->viewport()->grab(QRect(local,QSize(1,1))).toImage();
     if(image.isNull()){qApp->exit(93);return;}
     const auto c=image.pixelColor(0,0),accent=grid->palette().color(QPalette::Highlight);
     const auto data=QJsonDocument(QJsonObject{{"point",QJsonArray{local.x(),local.y()}},{"pixel",c.name()},{"accent",accent.name()}}).toJson(QJsonDocument::Compact);
     QFile proof(output);if(!proof.open(QIODevice::WriteOnly|QIODevice::NewOnly)||proof.write(data)!=data.size()){qApp->exit(93);return;}
    }
   }
   QJsonObject result{{"width",width()},{"height",height()},{"title",tag},{"source",hasSource?QJsonArray{source.x(),source.y()}:QJsonArray{}},{"target",hasTarget?QJsonArray{target.x(),target.y()}:QJsonArray{}},{"transit",hasTransit?QJsonArray{transit.x(),transit.y()}:QJsonArray{}}};
   const auto data=QJsonDocument(result).toJson(QJsonDocument::Compact);
   QFile before(ready);if(before.open(QIODevice::ReadOnly)&&before.readAll()==data)return;
   QSaveFile out(ready);if(!out.open(QIODevice::WriteOnly)||out.write(data)!=data.size()||!out.commit()){qApp->exit(90);return;}
  });timer->start();
 }
 // This fixture is only admitted in a copied synthetic installation with
 // a mock worker alongside it. Never use a connected phone for these writes.
 int mtpFailedNavigationFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath(),scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  const auto mode=qEnvironmentVariable("MYFM_MTP_NAV_FAIL_TEST");
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||QCoreApplication::arguments().value(1)!="mtp:/99/1"||(mode!="same"&&mode!="other"))return 386;
  const auto local=QDir(scratch).filePath("download"),mount=QStringLiteral("mtp:/99/1"),storage=mount+"/3",owned=storage+"/4";
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&(!uri.startsWith("mtp:/")||mtpListed());};
  if(!until([&]{return at(mount);}))return 387;
  navigate(storage);if(!until([&]{return at(storage);}))return 388;
  // Simulate cache capacity without touching user devices or enumerating
  // a huge directory; a selected verified child's label must still survive.
  mtpLabels.remove(owned);for(int i=0;mtpLabels.size()<8192;++i)mtpLabels.insert(QString("mtp:/98/98/%1").arg(i+1),"Synthetic unrelated label");
  auto rows=model.match(model.index(0,0),Qt::DisplayRole,"Owned",1,Qt::MatchExactly);if(rows.isEmpty())return 389;
  activate(rows.first());if(path!=owned||!address->text().endsWith("Storage / Owned")||mtpLabels.size()>8192)return 390;
  if(!until([&]{return at(owned);}))return 391;
  rows=model.match(model.index(0,0),Qt::DisplayRole,"alpha.txt",1,Qt::MatchExactly);if(rows.isEmpty())return 392;
  grid->selectionModel()->setCurrentIndex(rows.first(),QItemSelectionModel::ClearAndSelect);operation("copy");
  if(!until([&]{return !mtpBusy&&!ownedMtpClipboard.isEmpty();}))return 393;
  const int deviceTab=activeTab;addTab(local);if(!until([&]{return at(local);}))return 394;
  operation("paste");if(!mtpBusy)return 395;
  if(mode=="other"){
   addTab("mtp:/99/2");if(path!="mtp:/99/2"||stableRows())return 396;
   if(!until([&]{return !mtpBusy&&at("mtp:/99/2");}))return 397;
  }else{
   tabs->setCurrentIndex(deviceTab);if(path!=owned||stableRows())return 398;
   if(!until([&]{return !mtpBusy&&status->text().contains("session ended",Qt::CaseInsensitive);}))return 399;
   if(stableRows()||mtpListed())return 400;
   refresh();if(path!=mount)return 401;
   if(!until([&]{return at(mount);}))return 402;
  }
  if(QFileInfo::exists(QDir(local).filePath("alpha.txt")))return 403;
  fprintf(stderr,"MTP_FAILED_NAV PASS transport loss, deferred %s mount, safe recovery and bounded labels\n",qPrintable(mode));return 0;
 }
 int mtpRouteSessionFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  const auto mount=QStringLiteral("mtp:/99/1"),other=QStringLiteral("mtp:/99/2"),storage=mount+"/3",owned=storage+"/4";
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||QCoreApplication::arguments().value(1)!=mount)return 556;
  auto until=[&](auto pred){QElapsedTimer e;e.start();while(!pred()&&e.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return pred();};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&mtpListed();};
  if(!until([&]{return at(mount);}))return 557;
  navigate(storage);if(!until([&]{return at(storage);}))return 558;
  navigate(owned);if(!until([&]{return at(owned);}))return 559;
  const auto a=mtp->token();const auto oldTab=activeTab;
  addTab(other);if(!until([&]{return at(other);}))return 560;
  navigate(mount);if(!until([&]{return at(mount)&&mtp->token()!=a;}))return 561;
  const auto b=mtp->token();const auto freshTab=activeTab;
  // Re-use the exact same numeric handles in B: a global per-path receipt
  // would now incorrectly authorize the stale tab A.
  navigate(storage);if(!until([&]{return at(storage);}))return 562;
  navigate(owned);if(!until([&]{return at(owned);}))return 563;
  if(tabStates[oldTab].mtpHistoryTokens.value(2)!=a||tabStates[freshTab].mtpHistoryTokens.value(3)!=b)return 564;
  switchTab(oldTab);if(!until([&]{return at(mount);})||mtp->token()!=b||pos!=2||history.value(2)!=mount||address->text().contains("Owned"))return 565;
  backAction->trigger();if(!until([&]{return at(mount);})||pos!=1||history.value(1)!=mount||address->text().contains("Storage"))return 566;
  forwardAction->trigger();if(!until([&]{return at(mount);})||pos!=2)return 567;
  switchTab(freshTab);if(!until([&]{return at(owned);})||mtp->token()!=b)return 568;
  backAction->trigger();if(!until([&]{return at(storage);})||mtp->token()!=b)return 569;
  forwardAction->trigger();if(!until([&]{return at(owned);})||mtp->token()!=b)return 570;
  fprintf(stderr,"MTP_ROUTE_SESSION PASS stale tab and Back/Forward root, fresh same handles usable\n");return 0;
 }
 int mtpNavigationFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||QCoreApplication::arguments().value(1)!="mtp:/99/1")return 360;
  const auto local=QDir(scratch).filePath("download"),mount=QStringLiteral("mtp:/99/1"),storage=mount+"/3",owned=storage+"/4";
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto find=[&](QString name){auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&(!uri.startsWith("mtp:/")||mtpListed());};
  if(!until([&]{return at(mount);})){return 361;}
  navigate(storage);if(path!=storage||stableRows()||!address->text().contains("Storage")||address->text().contains("mtp:/"))return 362;
  if(!until([&]{return at(storage);}))return 363;
  const int deviceTab=activeTab;
  // Discovery can take time to stop. Hold an exact synthetic probe while
  // scheduling A, then B, then returning to A before its finish signal.
  // A must become usable; B must remain parked until selected.
  if(mtpProbe)return 405;
  const auto probeReady=QDir(scratch).filePath("delayed-probe-ready");
  if(QFileInfo::exists(probeReady))return 406;
  auto*probe=new QProcess(this);mtpProbe=probe;auto env=QProcessEnvironment::systemEnvironment();
  env.insert("MYFM_MTP_NAV_DELAY_PROBE","1");probe->setProcessEnvironment(env);
  connect(probe,&QProcess::finished,this,[this,probe]{finishMtpProbe(probe);probe->deleteLater();});
  probe->start(core,{"mtp-detect"});
  if(!until([&]{return QFileInfo::exists(probeReady);}))return 407;
  devices(true); // preserve an explicit hotplug refresh, not a second probe
  navigate(owned);auto foreground=tabStates[deviceTab].mtpNav;
  addTab(storage);const int delayedTab=activeTab;auto background=tabStates[delayedTab].mtpNav;
  tabs->setCurrentIndex(deviceTab);
  if(!foreground||!background||!until([&]{return at(owned);})||background->started||background->issued||!background->loading||!mtpDetectPending)return 408;
  tabs->setCurrentIndex(delayedTab);
  if(!until([&]{return at(storage);})||!background->issued)return 409;
  closeTab(delayedTab);if(!until([&]{return at(owned);}))return 410;
  navigate(storage);if(!until([&]{return at(storage);}))return 411;
  addTab(local);const int localTab=activeTab;
  if(!until([&]{return at(local);}))return 364;
  tabs->setCurrentIndex(deviceTab);if(!until([&]{return at(storage);}))return 365;
  grid->selectionModel()->clearSelection();
  const auto typedChild=historyChildSelection(owned);
  if(typedChild.object!=4||typedChild.identity!=mtp->token())return 384;
  navigate(owned);
  if(path!=owned||stableRows()||!address->text().endsWith("Storage / Owned")||!windowTitle().startsWith("Owned"))return 366;
  if(!until([&]{return model.rowCount()>0&&!stableRows()&&status->text().startsWith("Loading");}))return 367;
  if(model.rowCount()==3||mtpListed())return 368;
  tabs->setCurrentIndex(localTab);if(activeTab!=localTab)return 369;
  tabs->setCurrentIndex(deviceTab);if(activeTab!=deviceTab||path!=owned)return 370;
  if(!until([&]{return at(owned)&&find("alpha.txt").isValid()&&find("move.txt").isValid();}))return 371;
  backAction->trigger();if(!until([&]{return at(storage);}))return 385;
  // A tab switch may have reconnected the device. Exercise the exact
  // typed-child history within the now-current session, not the old one.
  grid->selectionModel()->clearSelection();const auto currentTyped=historyChildSelection(owned);
  if(currentTyped.object!=4||currentTyped.identity!=mtp->token())return 386;
  navigate(owned);if(!until([&]{return at(owned);}))return 387;
  backAction->trigger();
  if(!until([&]{const auto index=grid->currentIndex();return at(storage)&&index.isValid()&&grid->selectionModel()->isSelected(index)&&model.object(index.row())==currentTyped.object&&mtp->token()==currentTyped.identity;}))return 388;
  forwardAction->trigger();if(!until([&]{return at(owned);}))return 389;
  auto selectedObject=[&](quint32 object){const auto index=grid->currentIndex();return at(storage)&&index.isValid()&&grid->selectionModel()->isSelected(index)&&model.object(index.row())==object;};
  auto upAction=[&]{for(auto*a:findChildren<QAction*>())if(a->shortcut()==QKeySequence("Alt+Up")){a->trigger();return true;}return false;};
  if(!upAction()||path!=storage||stableRows())return 390;
  auto parentNav=tabStates[deviceTab].mtpNav;
  if(!parentNav||parentNav->departed!=owned||parentNav->departedToken!=currentTyped.identity)return 391;
  tabs->setCurrentIndex(localTab);if(!until([&]{return at(local);}))return 392;
  tabs->setCurrentIndex(deviceTab);
  if(!until([&]{return selectedObject(4);}))return 393;
  // The fake listing has two equal display names. An exact receipt must
  // survive tab restoration without treating the first name as authority.
  if(model.match(model.index(0,0),Qt::DisplayRole,QStringLiteral("Owned"),-1,Qt::MatchExactly).size()!=2)return 394;
  const auto exact=historySelection(grid->currentIndex());
  if(exact.object!=4||exact.identity!=mtp->token())return 395;
  addTab(storage);const auto peerTab=activeTab;
  if(!until([&]{return at(storage);}))return 396;
  tabs->setCurrentIndex(deviceTab);
  if(!until([&]{return selectedObject(4);}))return 397;
  tabs->setCurrentIndex(peerTab);if(!until([&]{return at(storage);}))return 398;
  // Simulate an old receipt from a disconnected/reconnected session
  // while preserving the same name and object number in the new listing.
  auto&stored=tabStates[deviceTab];stored.selectedReceipt.identity="expired-fixture-session";
  stored.selected=exact.name; // Even an old label must not bypass the receipt.
  tabs->setCurrentIndex(deviceTab);
  if(!until([&]{return at(storage)&&!pendingViewRestore;}))return 399;
  auto expired=exact;expired.identity="expired-fixture-session";
  if(grid->selectionModel()->hasSelection()||historySelectionIndex(expired).isValid())return 400;
  closeTab(peerTab);
  navigate(owned);if(!until([&]{return at(owned);}))return 401;
  QToolButton*parentCrumb=nullptr;
  for(auto*b:crumbs->findChildren<QToolButton*>())if(b->text()=="Storage"){parentCrumb=b;break;}
  if(!parentCrumb)return 402;
  parentCrumb->click();
  if(!until([&]{return selectedObject(4);}))return 403;
  navigate(owned);if(!until([&]{return at(owned);}))return 404;
  // Supersede a slow listing with Back and Forward. Old partial rows may
  // never populate the newly selected directory.
  navigate(owned,false,true);if(!until([&]{return model.rowCount()>0&&!stableRows();}))return 372;
  backAction->trigger();if(path!=storage||find("alpha.txt").isValid())return 373;
  forwardAction->trigger();if(path!=owned||stableRows())return 374;
  if(!until([&]{return at(owned)&&find("alpha.txt").isValid();}))return 375;
  auto alpha=find("alpha.txt");grid->selectionModel()->setCurrentIndex(alpha,QItemSelectionModel::ClearAndSelect);
  operation("copy");if(!until([&]{return !mtpBusy&&!ownedMtpClipboard.isEmpty();}))return 376;
  tabs->setCurrentIndex(localTab);if(!until([&]{return at(local);}))return 377;
  operation("paste");if(!mtpBusy)return 378;
  tabs->setCurrentIndex(deviceTab);if(activeTab!=deviceTab||path!=owned)return 379;
  tabs->setCurrentIndex(localTab);if(activeTab!=localTab)return 380;
  if(!until([&]{return !mtpBusy&&QFileInfo(QDir(local).filePath("alpha.txt")).isFile();}))return 381;
  QFile copied(QDir(local).filePath("alpha.txt"));if(!copied.open(QIODevice::ReadOnly)||copied.readAll()!="alpha")return 382;
  tabs->setCurrentIndex(deviceTab);if(!until([&]{return at(owned);}))return 383;
  // No physical device: retire the copied synthetic session, then let an
  // actual discovery snapshot become stale while explicit refreshes arrive.
  // Completion must launch exactly one fresh probe, not lose the intent.
  tabs->setCurrentIndex(localTab);if(!until([&]{return at(local);}))return 412;
  mtp->retire();if(!until([&]{return !mtp->isOpen()&&!mtpProbe&&deviceQueries==0;}))return 413;
  const auto hotplugReady=QDir(scratch).filePath("hotplug-probe-ready"),hotplugRelease=QDir(scratch).filePath("hotplug-probe-release");
  if(QFileInfo::exists(hotplugReady)||QFileInfo::exists(hotplugRelease))return 414;
  qputenv("MYFM_MTP_NAV_HOTPLUG_PROBE","1");
  devices(true);
  if(!until([&]{return mtpProbe&&QFileInfo::exists(hotplugReady);}))return 415;
  auto firstProbe=mtpProbe;devices(true);devices(true);devices(false);
  if(mtpProbe!=firstProbe||!mtpDetectPending)return 416;
  QFile release(hotplugRelease);if(!release.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 417;release.close();
  auto fresh=[&]{int found=0;for(int i=0;i<devicesGroup->childCount();++i){const auto label=devicesGroup->child(i)->text(0);if(label=="Before synthetic hotplug")return false;if(label=="After synthetic hotplug")++found;}return found==1;};
  if(!until([&]{return fresh()&&!mtpProbe&&!mtpDetectPending&&deviceQueries==0;})||mtp->isOpen())return 418;
  qunsetenv("MYFM_MTP_NAV_HOTPLUG_PROBE");
  // Block enumeration failure must not prevent native synthetic MTP
  // discovery. Preserve previous block rows, update the exact existing MTP
  // item, and keep both snapshots on failed/malformed MTP replies.
  auto deviceItem=[&](const QString&label)->QTreeWidgetItem*{
   QTreeWidgetItem*found=nullptr;for(int i=0;i<devicesGroup->childCount();++i){
    auto*item=devicesGroup->child(i);if(item->text(0)==label){if(found)return nullptr;found=item;}
   }return found;
  };
  auto*block=deviceItem("Synthetic block sentinel");auto*priorMtp=deviceItem("After synthetic hotplug");
  if(!block||!priorMtp)return 419;
  auto settled=[&]{return !mtpProbe&&!mtpDetectPending&&deviceQueries==0&&!mtp->isOpen();};
  qputenv("MYFM_MTP_NAV_DISCOVERY_PHASE","block-fail");
  devices(true);
  if(!until([&]{return settled()&&deviceItem("Discovered despite block failure");}))return 420;
  auto*knownMtp=deviceItem("Discovered despite block failure");
  if(knownMtp!=priorMtp||deviceItem("Synthetic block sentinel")!=block)return 421;
  for(const auto phase:{"mtp-fail","mtp-malformed"}){
   qputenv("MYFM_MTP_NAV_DISCOVERY_PHASE",phase);
   devices(true);
   if(!until(settled)||deviceItem("Discovered despite block failure")!=knownMtp||
      deviceItem("Synthetic block sentinel")!=block||deviceItem("Never publish partial snapshot")||
      deviceItem("Duplicate mount"))return 422;
  }
  // A successful empty MTP snapshot alone removes the old MTP item;
  // an unrelated block item must survive.
  qputenv("MYFM_MTP_NAV_DISCOVERY_PHASE","mtp-empty");
  devices(true);
  if(!until(settled)||deviceItem("Discovered despite block failure")||
     deviceItem("Synthetic block sentinel")!=block)return 423;
  qunsetenv("MYFM_MTP_NAV_DISCOVERY_PHASE");
  // Malformed block snapshots cannot mutate the first otherwise-valid
  // item, append an identity-less item, or consume an item twice.
  for(const auto phase:{"missing","duplicate"}){
   qputenv("MYFM_MTP_NAV_BLOCK_PHASE",phase);devices(false);
   if(!until([&]{return deviceQueries==0;})||deviceItem("Synthetic block sentinel")!=block||
      deviceItem("Never publish partial block")||deviceItem("Invalid block"))return 424;
  }
  // Multiparent lsblk trees repeat identical devices (including Root).
  // Different inherited removal authorities must collapse conservatively.
  qputenv("MYFM_MTP_NAV_BLOCK_PHASE","multiparent");devices(false);
  if(!until([&]{return deviceQueries==0;})||deviceItem("Synthetic block sentinel")!=block||
     !block->data(0,Qt::UserRole+2).toBool()||
     !block->data(0,Qt::UserRole+14).toString().isEmpty()||block->data(0,Qt::UserRole+15).toBool()||
     deviceItem("Root")!=devicesGroup->child(0)||devicesGroup->child(0)->data(0,Qt::UserRole+1).toString()!="/dev/myfm-fixture-root")return 430;
  // Even a single otherwise-valid row must not expose an invalid
  // removal target or mechanism. Repeat the valid-looking parent after
  // an invalid contribution to ensure it cannot restore authorization.
  qputenv("MYFM_MTP_NAV_BLOCK_PHASE","invalid-target");devices(false);
  if(!until([&]{return deviceQueries==0;})||deviceItem("Synthetic block sentinel")!=block||
     !block->data(0,Qt::UserRole+14).toString().isEmpty()||block->data(0,Qt::UserRole+15).toBool())return 431;
  const auto badKind=deviceItem("Invalid removal mechanism");
  if(!badKind||!badKind->data(0,Qt::UserRole+14).toString().isEmpty()||badKind->data(0,Qt::UserRole+15).toBool())return 432;
  const auto olderReady=QDir(scratch).filePath("old-block-ready"),olderRelease=QDir(scratch).filePath("old-block-release");
  if(QFileInfo::exists(olderReady)||QFileInfo::exists(olderRelease))return 425;
  qputenv("MYFM_MTP_NAV_BLOCK_PHASE","older");devices(false);
  if(!until([&]{return deviceQueries==1&&QFileInfo::exists(olderReady);}))return 426;
  qputenv("MYFM_MTP_NAV_BLOCK_PHASE","newer");devices(false);
  if(!until([&]{return deviceQueries==1&&deviceItem("Newer block snapshot")==block;}))return 427;
  QFile oldRelease(olderRelease);if(!oldRelease.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 428;oldRelease.close();
  if(!until([&]{return deviceQueries==0;})||deviceItem("Newer block snapshot")!=block||
     deviceItem("Older block snapshot"))return 429;
  qunsetenv("MYFM_MTP_NAV_BLOCK_PHASE");
  fprintf(stderr,"BLOCK_DISCOVERY_SNAPSHOT PASS malformed retention, multiparent normalization and deterministic newer-before-older reply\n");
  fprintf(stderr,"MTP_DISCOVERY_INDEPENDENT PASS failed block, exact MTP identity, failed/malformed retention, valid empty removal\n");
  fprintf(stderr,"MTP_NAV PASS immediate human breadcrumbs, partial listing, tab switching/back-forward, in-flight transfer, exact bytes\n");return 0;
 }
 int mtpReadRetryFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core")return 487;
  const auto mode=qEnvironmentVariable("MYFM_MTP_READ_RETRY_MODE"),mount=QStringLiteral("mtp:/99/1"),storage=mount+"/3",owned=storage+"/4";
  if(mode!="retry"&&mode!="protected"&&mode!="navigate-away"&&mode!="navigate-away-failed"&&mode!="hide-reveal"&&mode!="local-refresh"&&mode!="fresh-root"&&mode!="other-device"&&mode!="lost-terminal"&&mode!="tab-reentry"&&mode!="root-new-tab")return 488;
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&(!uri.startsWith("mtp:/")||mtpListed());};
  auto find=[&](const QString&name){const auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  if(!until([&]{return at(mount);}))return 489;
  navigate(storage);if(!until([&]{return at(storage);}))return 490;
  navigate(owned);if(!until([&]{return at(owned)&&find("alpha.txt").isValid();}))return 491;
  const auto oldToken=mtp->token();QByteArray clipboard;
  if(mode=="protected"){
   grid->selectionModel()->setCurrentIndex(find("alpha.txt"),QItemSelectionModel::ClearAndSelect);
   operation("copy");if(!until([&]{return !mtpBusy&&!ownedMtpClipboard.isEmpty();}))return 492;
   clipboard=ownedMtpClipboard;
  }
  const auto arm=QDir(scratch).filePath("read-stall-arm"),ready=QDir(scratch).filePath("read-stall-ready"),release=QDir(scratch).filePath("read-stall-release");
  QFile armed(arm);if(!armed.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 493;armed.close();
  navigate(owned,false,true);
  if(!until([&]{return QFileInfo::exists(ready)&&!stableRows()&&path==owned;}))return 494;
  if(mode=="lost-terminal"){
   if(!until([&]{return !mtpListed()&&status->text().contains("session ended");})||!mtp->isOpen()||mtpReadRetry)return 511;
   // The fake worker retains its process even after the admitted LOST
   // frame; only the bounded retirement of that exact process may permit
   // a new open. Recovery is explicit and starts at the root.
   if(!until([&]{return !mtp->isOpen();})||stableRows()||mtpListed()||mtpReadRetry)return 512;
   navigate(mount,true,true);
   if(!until([&]{return at(mount)&&mtp->token()!=oldToken&&!mtp->token().isEmpty();}))return 513;
   fprintf(stderr,"MTP_READ_RETRY PASS %s\n",qPrintable(mode));return 0;
  }
  refresh(true);
  if(mode=="protected"){
   if(mtp->stoppingReadListing()||mtp->token()!=oldToken||ownedMtpClipboard!=clipboard||
      !status->text().contains("invalidate copied or dragged items"))return 495;
   QFile resumed(release);if(!resumed.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 496;resumed.close();
   if(!until([&]{return at(owned);})||mtp->token()!=oldToken||ownedMtpClipboard!=clipboard||
      QApplication::clipboard()->mimeData()->data(mtpClipboardMime)!=clipboard)return 497;
  }else{
   if(!mtp->stoppingReadListing()||!mtpReadRetry||path!=owned)return 498;
   if(mode=="navigate-away"||mode=="navigate-away-failed"||mode=="local-refresh"){
    const auto local=QDir(scratch).filePath("download");navigate(local);
    const auto localGeneration=generation;
    if(mode=="navigate-away-failed"){
     if(!until([&]{return !mtp->isOpen()&&!mtp->stoppingReadListing()&&!mtpReadRetry&&pending==path;})||
        path!=owned||generation!=localGeneration||stableRows()||model.rowCount()!=0||mtpListed()||!status->text().contains("Synthetic local scan failure")||!status->text().contains("MTP session ended"))return 514;
     fprintf(stderr,"MTP_READ_RETRY PASS %s\n",qPrintable(mode));return 0;
    }
    if(mode=="local-refresh"){
     if(!until([&]{return at(local);})||!mtp->stoppingReadListing())return 501;
     const auto before=generation;refresh(true);
     if(generation<=before||!until([&]{return at(local);}))return 502;
    }
    if(!until([&]{return at(local)&&!mtp->isOpen()&&!mtp->stoppingReadListing()&&!mtpReadRetry;})||path!=local)return 499;
    if(mode=="navigate-away"&&(generation!=localGeneration||!find("marker.txt").isValid()))return 515;
   }else if(mode=="hide-reveal"){
    const auto before=exposureEpoch;hide();if(!until([&]{return !visualExposed;})||!mtp->stoppingReadListing())return 503;
    show();if(!until([&]{return visualExposed;})||exposureEpoch<=before||!mtp->stoppingReadListing())return 504;
    if(!until([&]{return !mtp->isOpen()&&!mtpReadRetry;})||path!=owned||status->text().contains("reconnecting"))return 505;
    // Allow the already-posted completion callback to run.
    QCoreApplication::processEvents();if(mtp->isOpen()||path!=owned)return 506;
   }else if(mode=="root-new-tab"){
    const auto before=generation;const int previousTab=activeTab;addTab(mount);
    if(activeTab==previousTab||path!=mount||pending!=mount||generation<=before||stableRows()||mtpListed()||model.rowCount()!=0||!mtpReadRetry||mtpReadRetry->tab!=activeTabIdentity()||address->property("myfmRoute").toString()!=mount)return 522;
    if(!until([&]{return at(mount)&&mtp->token()!=oldToken&&!mtp->token().isEmpty();})||mtpReadRetry)return 523;
    fprintf(stderr,"MTP_READ_RETRY PASS %s\n",qPrintable(mode));return 0;
   }else if(mode=="tab-reentry"){
    const int deviceTab=activeTab;const auto local=QDir(scratch).filePath("download");
    addTab(local);const int localTab=activeTab;
    if(localTab==deviceTab||pending!=local||!scan||!mtp->stoppingReadListing())return 516;
    const auto localGeneration=generation;QPointer<QProcess> localWorker=scan;
    if(!until([&]{return QFileInfo::exists(QDir(scratch).filePath("reentry-local-ready"));})||!mtp->stoppingReadListing())return 517;
    tabs->setCurrentIndex(deviceTab);
    if(activeTab!=deviceTab||path!=owned||pending!=owned||generation<=localGeneration||scan||stableRows()||mtpListed()||model.rowCount()!=0||address->property("myfmRoute").toString()!=owned||mtpReadRetry)return 518;
    const auto inertGeneration=generation;
    if(!until([&]{return !localWorker&&!mtp->isOpen()&&!mtp->stoppingReadListing();})||path!=owned||generation<=inertGeneration||stableRows()||model.rowCount()!=0||mtpReadRetry)return 519;
    if(!status->text().contains("refresh to reconnect"))return 520;
    refresh(true);if(!until([&]{return at(mount)&&mtp->token()!=oldToken&&!mtp->token().isEmpty();}))return 521;
    fprintf(stderr,"MTP_READ_RETRY PASS %s\n",qPrintable(mode));return 0;
   }else if(mode=="other-device"){
    const auto other=QStringLiteral("mtp:/99/2");navigate(other,true,true);
    if(path!=other||!mtp->stoppingReadListing()||mtpReadRetry)return 508;
    refresh(true);if(!status->text().contains("previous device listing")||mtpReadRetry)return 509;
    if(!until([&]{return at(other)&&mtp->token()!=oldToken&&!mtp->token().isEmpty();}))return 510;
   }else{
    if(mode=="fresh-root"){
     const auto before=locationRequest;navigate(mount,true,true);
     if(!mtp->stoppingReadListing()||!mtpReadRetry||mtpReadRetry->location<=before||mtpReadRetry->mount!=mount)return 507;
    }
    if(!until([&]{return at(mount)&&mtp->token()!=oldToken&&!mtp->token().isEmpty();})||mtpReadRetry)return 500;
   }
  }
  fprintf(stderr,"MTP_READ_RETRY PASS %s\n",qPrintable(mode));return 0;
 }
 int archiveCopyCancelFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto fixture=QDir(qEnvironmentVariable("MYFM_ARCHIVE_CANCEL_FIXTURE")).canonicalPath();
  if(root.isEmpty()||fixture.isEmpty()||!fixture.startsWith(root+"/.tmp/")||
     QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core")return 440;
  const auto dest=QDir(fixture).filePath("dest"),other=QDir(fixture).filePath("other");
  const auto published=QDir(dest).filePath("copied.txt");
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  if(!until([&]{return path==dest&&stableRows()&&directoryCache.contains(dest);}))return 441;
  for(const auto mode:{"clean","partial","late"}){
   if(path!=dest){navigate(dest);if(!until([&]{return path==dest&&stableRows()&&directoryCache.contains(dest);}))return 442;}
   const auto ready=QDir(fixture).filePath(QString(mode)+"-ready"),release=QDir(fixture).filePath(QString(mode)+"-release");
   if(QFileInfo::exists(ready)||QFileInfo::exists(release))return 443;
   qputenv("MYFM_ARCHIVE_CANCEL_MODE",mode);
   const auto beforeUndo=undoMoves.size();watcher.blockSignals(true);
   if(!batch("archive-clipboard-copy",dest,{"fixture-item"}))return 444;
   if(!until([&]{return QFileInfo::exists(ready)&&operationTasks.active();}))return 445;
   const auto task=operationTasks.rows().last().id;const auto*admitted=operationTasks.row(task);
   if(!admitted||!admitted->canCancel||admitted->canPause)return 446;
   // Cache mutation is owned by actual receipts/terminal callback, not
   // the separate directory watcher. Switch out while worker is held.
   watcher.blockSignals(true);navigate(other);
   if(!until([&]{return path==other&&stableRows();}))return 447;
   operationTasks.cancel(task);
   if(!until([&]{return !operationTasks.active()&&!batchActive;}))return 448;
   const auto*done=operationTasks.row(task);if(!done||directoryCache.contains(dest)||path!=other)return 449;
   if(QString(mode)=="clean"){
    if(done->state!=OperationTasks::State::Cancelled||QFileInfo::exists(published)||undoMoves.size()!=beforeUndo)return 450;
   }else if(QString(mode)=="partial"){
    if(done->state!=OperationTasks::State::Failed||done->done!=1||!done->error.contains("confirmed item")||
       !QFileInfo(published).isFile()||undoMoves.size()!=beforeUndo+1)return 451;
   }else if(done->state!=OperationTasks::State::Completed||undoMoves.size()!=beforeUndo)return 452;
   watcher.blockSignals(false);
  }
  qunsetenv("MYFM_ARCHIVE_CANCEL_MODE");
  fprintf(stderr,"ARCHIVE_COPY_CANCEL PASS exact clean/partial/late task states, undo receipt, inactive destination invalidation, no Pause\n");return 0;
 }
 int archiveSelectedVersionFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto fixture=QDir(qEnvironmentVariable("MYFM_ARCHIVE_SELECTED_FIXTURE")).canonicalPath();
  if(root.isEmpty()||fixture.isEmpty()||!fixture.startsWith(root+"/.tmp/")||QCoreApplication::arguments().value(1)!=fixture||
     QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core")return 533;
  const auto source=QDir(fixture).filePath("selected.zip"),replacement=QDir(fixture).filePath("replacement.zip"),held=QDir(fixture).filePath("held.zip"),destination=QDir(fixture).filePath("destination");
  if(!QFileInfo(source).isFile()||!QFileInfo(replacement).isFile()||!QFileInfo(destination).isDir()||QFileInfo::exists(held))return 534;
  const auto route=archiveRoot(source);auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  navigate(route);if(!until([&]{return path==route&&stableRows()&&archiveListingPath==route&&!archiveListingIdentity.isEmpty();}))return 535;
  const auto receipt=archiveActionReceipt();if(!receipt||!admitArchiveAction(*receipt))return 536;
  const auto before=operationTasks.rows().size();struct ModalState{bool active=true,replaced=false,accepted=false;};auto modal=std::make_shared<ModalState>();
  QTimer::singleShot(0,this,[modal,source,held,replacement,destination]{if(!modal->active)return;if(auto*d=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())){
   if(d->windowTitle()!="Extract to Folder"){d->reject();return;}
   modal->replaced=QFile::rename(source,held)&&QFile::rename(replacement,source);if(!modal->replaced){d->reject();return;}
   d->setDirectory(destination);d->selectFile(destination);
   modal->accepted=QMetaObject::invokeMethod(d,"accept",Qt::DirectConnection);
  }});
  // Same production chooser and captured receipt; replace only the
  // disposable fixture while the chooser's nested event loop is active.
  extractArchive(route,false,true,{},receipt);modal->active=false;
  if(!modal->replaced||!modal->accepted||archiveStamp(source)==receipt->identity||operationTasks.rows().size()!=before||
     !status->text().contains("Archive selection changed")||!QDir(destination).entryList(QDir::AllEntries|QDir::NoDotAndDotDot).isEmpty())return 537;
  const auto rows=model.match(model.index(0,0),Qt::DisplayRole,QStringLiteral("member.txt"),1,Qt::MatchExactly);
  if(rows.isEmpty())return 538;
  activate(rows.first()); // stale double-click must not launch a preview or worker
  if(operationTasks.rows().size()!=before||!status->text().contains("Archive selection changed"))return 539;
  navigate(route,false,true);if(!until([&]{return path==route&&stableRows()&&archiveListingIdentity==archiveStamp(source);}))return 540;
  const auto current=archiveActionReceipt();if(!current||current->identity==receipt->identity)return 541;
  extractArchive(route,false,false,{},current);
  if(!operationTasks.active()||!until([&]{return !operationTasks.active();})||operationTasks.rows().size()!=before+1||operationTasks.rows().last().state!=OperationTasks::State::Completed)return 542;
  fprintf(stderr,"ARCHIVE_SELECTED_VERSION_UI PASS changed while destination chooser open, stale preview refused, refreshed exact extraction\n");return 0;
 }
 int archivePartialFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto fixture=QDir(qEnvironmentVariable("MYFM_ARCHIVE_PARTIAL_FIXTURE")).canonicalPath();
  if(root.isEmpty()||fixture.isEmpty()||!fixture.startsWith(root+"/.tmp/")||
     QCoreApplication::arguments().value(1)!=fixture)return 433;
  const auto source=QDir(fixture).filePath("partial.zip"),other=QDir(fixture).filePath("other");
  const auto published=QDir(fixture).filePath("published.txt");
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  if(!until([&]{return path==fixture&&stableRows()&&directoryCache.contains(fixture);})||
     !QFileInfo(source).isFile()||QFileInfo::exists(published))return 434;
  navigate(other);
  if(!until([&]{return path==other&&stableRows();})||!directoryCache.contains(fixture))return 435;
  // Isolate the operation's own reconciliation from independent filesystem
  // watcher invalidation. No directory is replaced; only contents change.
  watcher.blockSignals(true);
  const auto expected=trashActionIdentity(source);if(expected.isEmpty())return 436;
  extractArchive(archiveRoot(source),true,false,expected);
  if(!operationTasks.active()||!until([&]{return !operationTasks.active();}))return 437;
  const auto rows=operationTasks.rows();
  if(rows.isEmpty()||rows.last().title!="Extract archive"||
     rows.last().state!=OperationTasks::State::Failed||!rows.last().error.contains("could not trash source")||
     !QFileInfo(source).isFile()||!QFileInfo(published).isFile()||directoryCache.contains(fixture))return 438;
  watcher.blockSignals(false);
  navigate(fixture);
  if(!until([&]{return path==fixture&&stableRows()&&model.match(model.index(0,0),Qt::DisplayRole,QStringLiteral("published.txt"),1,Qt::MatchExactly).size()==1;}))return 439;
  fprintf(stderr,"ARCHIVE_PARTIAL_RECONCILE PASS committed destination, failed Trash, retained source, invalidated inactive directory, fresh listing\n");return 0;
 }
 int mtpCooperativeOwnerFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||
     QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||
     QCoreApplication::arguments().value(1)!="mtp:/99/1"||qApp->platformName()!="offscreen")return 561;
  const auto local=QDir(scratch).filePath("download"),stale=QDir(scratch).filePath("stale"),held=stale+".held";
  if(!QFileInfo(local).isDir()||!QFileInfo(stale).isDir()||QFileInfo::exists(held))return 562;
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto find=[&](const QString&name){auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  const QString mount="mtp:/99/1",storage=mount+"/3",folder=storage+"/4";
  auto at=[&](const QString&uri){return path==uri&&mtpListed();};
  if(!until([&]{return at(mount)&&find("Storage").isValid();}))return 563;
  activate(find("Storage"));if(!until([&]{return at(storage)&&find("Owned").isValid();}))return 564;
  activate(find("Owned"));if(!until([&]{return at(folder)&&find("alpha.txt").isValid()&&find("RemoteTree").isValid();}))return 565;
  auto*selection=grid->selectionModel();selection->clearSelection();
  for(const auto&name:{QStringLiteral("alpha.txt"),QStringLiteral("RemoteTree")}){
   const auto i=find(name);if(!i.isValid())return 566;
   selection->setCurrentIndex(i,QItemSelectionModel::NoUpdate);selection->select(i,QItemSelectionModel::Select);
  }
  const auto selected=mtpSelectionRows(true,false);if(selected.size()!=2)return 566;
  struct Pinned{QString token;QJsonArray rows;};auto pinned=std::make_shared<Pinned>();
  pinMtpRows(selected,[this,pinned](QString t,QJsonArray r){pinned->token=std::move(t);pinned->rows=std::move(r);endMtpWork();});
  if(!until([&]{return !mtpBusy&&!pinned->token.isEmpty()&&pinned->rows.size()==2;})||mtp->token()!=pinned->token)return 567;
  const auto token=pinned->token;const auto rows=pinned->rows;
  // The real caller will set this only after a verified native press and
  // Copy handshake. Here a synthetic pinned selection exercises the
  // production copy helper and callback boundaries, without any drag MIME.
  ownedMtpDrag=mtpPayload(token,rows,false);mtp->retainDrag(token);
  struct Observed{int starts=0,terminals=0,done=-1;bool success=false,cancelled=false;QList<int> progress;QString error;};
  auto observed=std::make_shared<Observed>();auto receipts=std::make_shared<MtpGetReceipts>();
  receipts->started=[observed]{++observed->starts;return false;};
  receipts->progress=[observed](int n){observed->progress.append(n);};
  receipts->finished=[observed](bool ok,bool stop,int n,QString why){++observed->terminals;observed->success=ok;observed->cancelled=stop;observed->done=n;observed->error=std::move(why);};
  MtpSession::DirectoryPin pin(stale);
  if(!pin.matches(stale)||!QDir().rename(stale,held)||!QDir().mkdir(stale))return 568;
  QFile sentinel(QDir(stale).filePath("sentinel"));if(!sentinel.open(QIODevice::WriteOnly)||sentinel.write("keep")!=4)return 568;sentinel.close();
  if(downloadMtpPayload(ownedMtpDrag,stale,true,pin.identity(),receipts)||observed->starts||observed->terminals!=1||observed->done||observed->success||observed->cancelled||!observed->progress.isEmpty()||
     !observed->error.contains("destination directory changed")||mtpBusy)return 569;
  MtpSession::DirectoryPin destination(local);if(!destination.matches(local))return 570;
  if(downloadMtpPayload(ownedMtpDrag,local,false,destination.identity(),receipts)||observed->starts||observed->terminals!=2||observed->done||observed->success||observed->cancelled||!observed->progress.isEmpty()||mtpBusy)return 571;
  if(downloadMtpPayload(ownedMtpDrag,local,true,destination.identity(),receipts)||observed->starts!=1||observed->terminals!=3||observed->done||observed->success||observed->cancelled||!observed->progress.isEmpty()||
     !observed->error.contains("recipient disconnected")||mtpBusy)return 572;
  receipts->started=[observed]{++observed->starts;return true;};
  if(!downloadMtpPayload(ownedMtpDrag,local,true,destination.identity(),receipts)||!until([&]{return observed->terminals==4&&!mtpBusy;}))return 573;
  if(observed->starts!=2||!observed->success||observed->cancelled||observed->done!=2||!observed->error.isEmpty()||observed->progress!=QList<int>({1,2})||mtp->token()!=token)return 574;
  ownedMtpDrag.clear();releaseMtpRows(token,rows);mtp->retainDrag({});
  const auto audit=QFileInfo(qEnvironmentVariable("MYFM_MTP_RW_AUDIT")).canonicalFilePath();
  if(audit.isEmpty()||!audit.startsWith(root+"/"))return 576;
  QSet<QString> expected;for(const auto&v:rows)expected.insert(v.toObject()["ticket"].toString());
  if(!until([&]{QFile f(audit);if(!f.open(QIODevice::ReadOnly)||f.size()>1048576)return false;
    QSet<QString> released;for(const auto&line:f.readAll().split('\n')){const auto o=QJsonDocument::fromJson(line).object();if(o["op"]=="unpin")released.insert(o["ticket"].toString());}
    return released==expected;
  }))return 576;
  const auto read=[](const QString&file){QFile f(file);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();};
  if(read(local+"/alpha.txt")!="alpha"||read(local+"/RemoteTree/nested/child.txt")!="tree-child"||
     read(stale+"/sentinel")!="keep"||!QDir(held).entryList(QDir::AllEntries|QDir::NoDotAndDotDot).isEmpty())return 575;
  fprintf(stderr,"MTP_COOPERATIVE_OWNER_PASS stale target force-copy refusal admission loss exact native regular/tree receipts\n");return 0;
 }

 int mtpRwFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||QCoreApplication::arguments().value(1)!="mtp:/99/1")return 320;
  const auto local=QDir(scratch).filePath("download");if(!QFileInfo(local).isDir())return 321;
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto find=[&](const QString&name){auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto select=[&](const QStringList&names){grid->selectionModel()->clearSelection();for(const auto&name:names){auto i=find(name);if(!i.isValid())return false;grid->selectionModel()->setCurrentIndex(i,QItemSelectionModel::NoUpdate);grid->selectionModel()->select(i,QItemSelectionModel::Select);}return !names.isEmpty();};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&!mtpBusy&&(!uri.startsWith("mtp:/")||mtpListed());};
  auto go=[&](const QString&uri){navigate(uri,true,true);return until([&]{return at(uri);});};
  auto bytes=[&](const QString&name){QFile file(QDir(local).filePath(name));return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();};
  auto approve=[&](QTimer&timer,const QString&title){timer.setInterval(10);connect(&timer,&QTimer::timeout,this,[title]{if(auto*d=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());d&&(d->windowTitle()==title||(title=="Delete permanently"&&d->windowTitle()=="Delete device folder permanently")))if(auto*b=d->button(QMessageBox::Yes))b->click();});timer.start();};
  auto nameDialog=[&](const QString&name){QTimer::singleShot(0,this,[name]{if(auto*d=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){d->setTextValue(name);d->accept();}});};
  const QString mount="mtp:/99/1",storage=mount+"/3",folder=storage+"/4";
  if(!until([&]{return at(mount)&&find("Storage").isValid();}))return 322;
  activate(find("Storage"));if(!until([&]{return at(storage)&&find("Owned").isValid();}))return 323;
  activate(find("Owned"));if(!until([&]{return at(folder)&&find("alpha.txt").isValid();}))return 324;
  const auto session=mtp->token();
  QApplication::clipboard()->clear();if(compatiblePaste(path,QApplication::clipboard()->mimeData()))return 325;
  if(!select({"alpha.txt"}))return 326;operation("copy");
  if(!until([&]{return !mtpBusy&&!ownedMtpClipboard.isEmpty();})||!go(local)||!compatiblePaste(path,QApplication::clipboard()->mimeData()))return 327;
  operation("paste");
  if(qEnvironmentVariableIsSet("MYFM_MTP_REGULAR_STAGE_CHANGE")){
   if(!until([&]{return !mtpBusy&&status->text().contains("staging changed");})||QFileInfo::exists(QDir(local).filePath("alpha.txt")))return 328;
   return 0; // exact terminal error; outer fixture verifies both preserved paths
  }
  if(!until([&]{return !mtpBusy&&bytes("alpha.txt")=="alpha";}))return 328;
  if(!go(folder)||mtp->token()!=session||!select({"move.txt"}))return 329;
  operation("cut");if(!until([&]{return !mtpBusy&&clipboardMoving(QApplication::clipboard()->mimeData());})||!go(local))return 330;
  {QTimer answer;approve(answer,"Move from device");operation("paste");if(!until([&]{return !mtpBusy&&bytes("move.txt")=="move";}))return 331;}
  if(!go(folder)||mtp->token()!=session)return 332;
  const bool bad=qEnvironmentVariableIntValue("MYFM_MTP_RW_TEST_BAD_RECEIPT")!=0;
  if(find("move.txt").isValid()!=bad)return 333;
  auto*m=new QMimeData;m->setUrls({QUrl::fromLocalFile(QDir(scratch).filePath("upload-a.txt")),QUrl::fromLocalFile(QDir(scratch).filePath("upload-b.txt"))});QApplication::clipboard()->setMimeData(m);
  if(!compatiblePaste(path,m))return 334;operation("paste");
  if(!until([&]{return at(folder)&&find("upload-a.txt").isValid()&&find("upload-b.txt").isValid();}))return 335;
  nameDialog("Created");operation("mkdir");if(!until([&]{return at(folder)&&find("Created").isValid();}))return 336;
  if(!select({"upload-a.txt"}))return 337;nameDialog("renamed.txt");operation("rename");if(!until([&]{return at(folder)&&find("renamed.txt").isValid()&&!find("upload-a.txt").isValid();}))return 338;
  if(!select({"Empty","renamed.txt"}))return 339;
  {QTimer answer;approve(answer,"Delete permanently");operation("delete");if(!until([&]{return at(folder)&&!find("Empty").isValid()&&!find("renamed.txt").isValid();}))return 340;}
  if(!go(mount)||!find("ReadOnly").isValid())return 341;activate(find("ReadOnly"));if(!until([&]{return at(mount+"/5")&&find("protected.txt").isValid();}))return 342;
  if(compatiblePaste(path,QApplication::clipboard()->mimeData())||mtpValidDestination(path)||!select({"protected.txt"})||!mtpSelectionRows(true,true).isEmpty())return 343;
  operation("mkdir");if(mtpBusy||mtp->token()!=session)return 344;
  fprintf(stderr,"MYFM_MTP_RW_UI_OK receipt=%s\n",bad?"refused":"verified");return 0;
 }

 int mtpCutRetentionFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  const auto mode=qEnvironmentVariable("MYFM_MTP_CUT_RETENTION_MODE");
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||
     QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||
     QCoreApplication::arguments().value(1)!="mtp:/99/1"||
     !QStringList{"clean","partial","uncertain","lost","replacement"}.contains(mode))return 465;
  const auto local=QDir(scratch).filePath("download");
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<7000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto find=[&](const QString&name){auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  const QString mount="mtp:/99/1",storage=mount+"/3",folder=storage+"/4";
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&!mtpBusy&&(!uri.startsWith("mtp:/")||mtpListed());};
  if(!until([&]{return at(mount)&&find("Storage").isValid();}))return 466;
  activate(find("Storage"));if(!until([&]{return at(storage)&&find("Owned").isValid();}))return 467;
  activate(find("Owned"));if(!until([&]{return at(folder)&&find("tail.txt").isValid();}))return 468;
  const auto token=mtp->token();QApplication::clipboard()->clear();grid->selectionModel()->clearSelection();
  for(const auto&name:QStringList{"alpha.txt","move.txt","tail.txt"}){
   const auto i=find(name);if(!i.isValid())return 469;grid->selectionModel()->select(i,QItemSelectionModel::Select);
  }
  operation("cut");
  if(!until([&]{return !mtpBusy&&!ownedMtpClipboard.isEmpty();}))return 470;
  const auto original=ownedMtpClipboard;
  const auto rows=admittedMtpPayload(original)["rows"].toArray();if(rows.size()!=3)return 471;
  navigate(local,true,true);if(!until([&]{return at(local)&&compatiblePaste(path,QApplication::clipboard()->mimeData());}))return 472;
  QTimer answer;answer.setInterval(10);connect(&answer,&QTimer::timeout,this,[]{if(auto*d=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());d&&d->windowTitle()=="Move from device")if(auto*b=d->button(QMessageBox::Yes))b->click();});
  answer.start();operation("paste");answer.stop();if(!mtpBusy||!mtpTaskId)return 473;
  const auto task=mtpTaskId;
  if(mode=="clean"||mode=="partial"||mode=="replacement"){
   const auto ready=QDir(scratch).filePath("cut-ready"),release=QDir(scratch).filePath("cut-release");
   if(!until([&]{return QFileInfo::exists(ready)&&mtpBusy;}))return 474;
   if(mode=="replacement")QApplication::clipboard()->setText(QStringLiteral("new independent clipboard"));
   operationTasks.cancel(task);QFile f(release);if(!f.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 475;f.close();
  }
  if(!until([&]{return !mtpBusy&&!operationTasks.active();}))return 476;
  const auto*done=operationTasks.row(task);if(!done)return 477;
  const auto*m=QApplication::clipboard()->mimeData();
  const bool unknown=mode=="uncertain"||mode=="lost";
  if(unknown){if(done->state!=OperationTasks::State::Failed||!done->error.contains("current source removal unconfirmed")||done->done!=0)return 478;}
  else if(done->state!=OperationTasks::State::Cancelled||done->done!=(mode=="partial"?1:0))return 479;
  if(mode=="lost"){
   if(!until([&]{return ownedMtpClipboard.isEmpty()&&mtp->token().isEmpty();}))return 480;
  }else if(mode=="replacement"){
   if(!m||m->text()!="new independent clipboard"||m->hasFormat(mtpClipboardMime)||!ownedMtpClipboard.isEmpty())return 481;
  }else {
   const auto suffix=admittedMtpPayload(ownedMtpClipboard)["rows"].toArray();
   QJsonArray expected;for(qsizetype i=mode=="clean"?0:1;i<rows.size();++i)expected.append(rows.at(i));
   if(mtp->token()!=token||suffix!=expected||!m||m->data(mtpClipboardMime)!=ownedMtpClipboard||!clipboardMoving(m))return 482;
   if(mode=="clean"&&ownedMtpClipboard!=original)return 483;
  }
  const auto retired=mode=="replacement"?rows.size():(mode=="partial"||mode=="uncertain"?1:0);
  if(retired&&!until([&]{for(qsizetype i=0;i<retired;++i)if(!QFileInfo::exists(QDir(scratch).filePath("cut-unpin-"+rows.at(i).toObject()["ticket"].toString())))return false;return true;}))return 486;
  const auto count=mode=="partial"?2:1;
  for(int i=0;i<count;++i){const auto name=rows.at(i).toObject()["name"].toString();if(!QFileInfo(QDir(local).filePath(name)).isFile())return 484;}
  for(int i=count;i<rows.size();++i){const auto name=rows.at(i).toObject()["name"].toString();if(QFileInfo::exists(QDir(local).filePath(name)))return 485;}
  fprintf(stderr,"MTP_CUT_RETENTION PASS %s\n",qPrintable(mode));return 0;
 }
 int mtpClipboardRoutingFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||QCoreApplication::arguments().value(1)!="mtp:/99/1")return 320;
  const auto local=QDir(scratch).filePath("download"),members=QDir(scratch).filePath("members");
  if(!QFileInfo(local).isDir()||!QFileInfo(members).isDir())return 321;
  bool picker=false;QTimer guard;guard.setInterval(5);connect(&guard,&QTimer::timeout,this,[&]{
   for(auto*widget:QApplication::topLevelWidgets())if(widget->isVisible()&&(qobject_cast<QFileDialog*>(widget)||widget->objectName()=="openWithDialog")){
    picker=true;if(auto*d=qobject_cast<QDialog*>(widget))d->reject();else widget->close();
   }
  });guard.start();
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&!picker&&elapsed.elapsed()<8000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return !picker&&predicate();};
  auto find=[&](const QString&name){auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto select=[&](const QString&name){auto i=find(name);if(!i.isValid())return false;grid->setFocus();grid->selectionModel()->setCurrentIndex(i,QItemSelectionModel::ClearAndSelect);return true;};
  auto key=[&](int k){grid->setFocus();QKeyEvent overrideEvent(QEvent::ShortcutOverride,k,Qt::ControlModifier);overrideEvent.setAccepted(false);QApplication::sendEvent(grid,&overrideEvent);if(!overrideEvent.isAccepted())return false;
   QKeyEvent press(QEvent::KeyPress,k,Qt::ControlModifier);press.setAccepted(false);QApplication::sendEvent(grid,&press);QKeyEvent release(QEvent::KeyRelease,k,Qt::ControlModifier);QApplication::sendEvent(grid,&release);return press.isAccepted();};
  auto copyMenu=[&](){struct State{bool active=true,invoked=false;};auto state=std::make_shared<State>();QTimer::singleShot(0,this,[this,state]{if(!state->active)return;auto*m=findChild<QMenu*>("fileContextMenu");if(!m)m=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!m)return;for(auto*a:m->actions())if(a->text()=="Copy"&&a->isEnabled()){a->trigger();state->invoked=true;break;}m->close();});contextMenu(grid,grid->visualRect(grid->currentIndex()).center());state->active=false;return state->invoked;};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&!mtpBusy&&(!uri.startsWith("mtp:/")||mtpListed());};
  auto go=[&](const QString&uri){navigate(uri,true,true);return until([&]{return at(uri);});};
  auto mime=[&](const char*format){const auto*m=QApplication::clipboard()->mimeData();return m&&m->hasFormat(format)&&!m->hasUrls()&&!m->hasFormat("x-special/gnome-copied-files");};
  auto bytes=[](const QString&name){QFile f(name);return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray();};
  const QString mount="mtp:/99/1",folder=mount+"/3/4";
  if(!until([&]{return at(mount);})||!go(mount+"/3")||!go(folder)||!select("alpha.txt"))return 366;
  QApplication::clipboard()->clear();if(!key(Qt::Key_C))return 367;
  // Switch while the asynchronous pin is pending. The pin belongs to the
  // clipboard intent, not the subsequently displayed local tab.
  addTab(local);if(tabs->count()!=2||!until([&]{return at(local)&&mime(mtpClipboardMime);}))return 368;
  if(!key(Qt::Key_V)||!until([&]{return !mtpBusy&&bytes(QDir(local).filePath("alpha.txt"))=="alpha";}))return 369;
  tabs->setCurrentIndex(0);if(!until([&]{return at(folder);})||!select("RemoteTree")||!copyMenu()||!until([&]{return !mtpBusy&&mime(mtpClipboardMime);}))return 370;
  tabs->setCurrentIndex(1);if(!until([&]{return at(local);})||!key(Qt::Key_V)||!until([&]{return !mtpBusy&&bytes(QDir(local).filePath("RemoteTree/nested/child.txt"))=="tree-child";}))return 371;
  tabs->setCurrentIndex(0);if(!until([&]{return at(folder);})||!select("remote.zip")||!key(Qt::Key_C)||!until([&]{return !mtpBusy&&mime(mtpClipboardMime);}))return 372;
  tabs->setCurrentIndex(1);const auto archive=QDir(local).filePath("remote.zip");
  if(!until([&]{return at(local);})||!key(Qt::Key_V)||!until([&]{return !mtpBusy&&QFileInfo::exists(archive);})||bytes(archive)!=bytes(QDir(scratch).filePath("remote.zip")))return 373;
  if(!go(archiveRoot(archive))||!select("member.txt")||!key(Qt::Key_C)||!mime(archiveClipboardMime))return 374;
  if(!go(members)||!key(Qt::Key_V)||!until([&]{return bytes(QDir(members).filePath("member.txt"))=="member-data";}))return 375;
  if(!go(archiveRoot(archive))||!select("second.txt")||!copyMenu()||!mime(archiveClipboardMime))return 376;
  if(!go(members)||!key(Qt::Key_V)||!until([&]{return bytes(QDir(members).filePath("second.txt"))=="second-data";})||picker)return 377;
  fprintf(stderr,"MTP_CLIPBOARD_ROUTING PASS actual Ctrl+C/Context Copy/Ctrl+V, switch during pin, device file/folder/archive/member bytes, no picker\n");return 0;
 }
 int mtpTreeUiFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||QCoreApplication::arguments().value(1)!="mtp:/99/1")return 345;
  const auto local=QDir(scratch).filePath("download");if(!QFileInfo(local).isDir())return 346;
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto find=[&](const QString&name){auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto select=[&](const QStringList&names){grid->selectionModel()->clearSelection();for(const auto&name:names){auto i=find(name);if(!i.isValid())return false;grid->selectionModel()->setCurrentIndex(i,QItemSelectionModel::NoUpdate);grid->selectionModel()->select(i,QItemSelectionModel::Select);}return !names.isEmpty();};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&!mtpBusy&&(!uri.startsWith("mtp:/")||mtpListed());};
  auto go=[&](const QString&uri){navigate(uri,true,true);return until([&]{return at(uri);});};
  auto bytes=[&](const QString&name){QFile file(QDir(local).filePath(name));return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();};
  auto noStage=[&]{return QDir(local).entryList({".myfm-mtp-*"},QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot).isEmpty();};
  const QString mount="mtp:/99/1",storage=mount+"/3",folder=storage+"/4";
  if(!until([&]{return at(mount)&&find("Storage").isValid();}))return 347;
  activate(find("Storage"));if(!until([&]{return at(storage)&&find("Owned").isValid();}))return 348;
  activate(find("Owned"));if(!until([&]{return at(folder)&&find("RemoteTree").isValid()&&find("alpha.txt").isValid();}))return 349;
  const auto session=mtp->token();
  // Only in this guarded mock fixture: count registry terminal events
  // directly, never contact a real desktop notification service.
  auto terminalTasks=std::make_shared<QList<OperationTasks::Task>>();
  operationTasks.terminal=[terminalTasks](const OperationTasks::Task&t){terminalTasks->append(t);};
  auto terminal=[&](qsizetype count,OperationTasks::State state,quint64 done,quint64 total){
   return terminalTasks->size()==count&&terminalTasks->last().state==state&&terminalTasks->last().done==done&&terminalTasks->last().total==total&&!operationTasks.active();
  };
  QApplication::clipboard()->clear();if(!select({"RemoteTree"}))return 350;operation("cut");
  if(mtpBusy||!ownedMtpClipboard.isEmpty())return 351;
  if(!select({"RemoteTree","alpha.txt"}))return 352;operation("copy");
  if(!until([&]{return !mtpBusy&&!ownedMtpClipboard.isEmpty();})||!go(local)||!compatiblePaste(path,QApplication::clipboard()->mimeData()))return 353;
  operation("paste");if(!until([&]{return !mtpBusy&&noStage();}))return 354;
  const bool failed=qEnvironmentVariableIntValue("MYFM_MTP_TREE_UI_FAIL")!=0;
  if(failed){if(terminalTasks->size()!=1||terminalTasks->last().state!=OperationTasks::State::Failed||operationTasks.active())return 392;if(QFileInfo::exists(QDir(local).filePath("RemoteTree"))||!go(folder)||!find("RemoteTree").isValid()||!find("alpha.txt").isValid())return 355;fprintf(stderr,"MYFM_MTP_TREE_UI_FAIL_OK\n");return 0;}
  if(bytes("RemoteTree/nested/child.txt")!="tree-child"||bytes("RemoteTree/top.txt")!="top"||bytes("alpha.txt")!="alpha"||!QFileInfo(QDir(local).filePath("RemoteTree/EmptyInside")).isDir())return 356;
  if(!terminal(1,OperationTasks::State::Completed,2,2))return 393;
  if(!go(folder)||mtp->token()!=session)return 357;
  auto*m=new QMimeData;m->setUrls({QUrl::fromLocalFile(QDir(scratch).filePath("upload-tree")),QUrl::fromLocalFile(QDir(scratch).filePath("upload-single.txt"))});QApplication::clipboard()->setMimeData(m);
  if(!compatiblePaste(path,m))return 358;
  // Request cancellation while the destination preflight is in flight.
  // No remote write may begin; the same live session remains usable.
  operation("paste");if(!mtpTaskId||!mtpBusy)return 394;
  operationTasks.cancel(mtpTaskId);
  if(!until([&]{return at(folder)&&!find("upload-tree").isValid()&&!find("upload-single.txt").isValid();})||
     !terminal(2,OperationTasks::State::Cancelled,0,2)||mtp->token()!=session)return 395;
  operation("paste");
  if(!until([&]{return at(folder)&&find("upload-tree").isValid()&&find("upload-single.txt").isValid();}))return 359;
  if(!terminal(3,OperationTasks::State::Completed,2,2))return 396;
  auto remove=[&](bool approveTree){if(!select({"RemoteTree","alpha.txt"}))return false;
   bool sawPlan=false,validPlan=false;QTimer answer;answer.setInterval(10);connect(&answer,&QTimer::timeout,this,[&]{
    auto*d=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());if(!d)return;
    if(d->windowTitle()=="Delete permanently"){if(auto*b=d->button(QMessageBox::Yes))b->click();return;}
    if(d->windowTitle()=="Delete device folder permanently"){
     sawPlan=true;const auto content=d->text();validPlan=content.contains("RemoteTree")&&content.contains("2 file(s)")&&content.contains("3 folder(s)")&&content.contains("13 known bytes");
     if(auto*b=d->button(approveTree&&validPlan?QMessageBox::Yes:QMessageBox::Cancel))b->click();
    }
   });answer.start();operation("delete");
   const bool finished=until([&]{return at(folder)&&sawPlan&&(approveTree?(!find("RemoteTree").isValid()&&!find("alpha.txt").isValid()):(find("RemoteTree").isValid()&&find("alpha.txt").isValid()));});
   return finished&&validPlan;
  };
  if(!remove(false))return 360;
  if(!terminal(4,OperationTasks::State::Cancelled,0,2))return 397;
  if(!remove(true))return 361;
  if(!terminal(5,OperationTasks::State::Completed,2,2))return 398;
  if(mtp->token()!=session||!find("upload-tree").isValid()||!find("upload-single.txt").isValid())return 362;
  fprintf(stderr,"MYFM_MTP_TREE_UI_OK\n");return 0;
 }
 int mtpPropertiesUiFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
  const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
  const auto mode=qEnvironmentVariable("MYFM_MTP_PROPERTIES_MODE");
  if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core"||
     QCoreApplication::arguments().value(1)!="mtp:/99/1"||(mode!="priority"&&mode!="close"))return 610;
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<8000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto find=[&](const QString&name){auto rows=model.match(model.index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto at=[&](const QString&uri){return path==uri&&stableRows()&&mtpListed();};
  const QString mount="mtp:/99/1",storage=mount+"/3",folder=storage+"/4";
  if(!until([&]{return at(mount)&&find("Storage").isValid();}))return 611;
  activate(find("Storage"));if(!until([&]{return at(storage)&&find("Owned").isValid();}))return 612;
  activate(find("Owned"));if(!until([&]{return at(folder)&&find("RemoteTree").isValid();}))return 613;
  const auto token=mtp->token();showVirtualProperties(find("RemoteTree"));
  const auto ready=QDir(scratch).filePath("properties-ready"),release=QDir(scratch).filePath("properties-release");
  if(!until([&]{return QFileInfo::exists(ready)&&mtpSummaries.size()==1&&mtpSummaries.first()->inFlight;})||
     !at(folder)||mtpBusy||operationTasks.active())return 614;
  showVirtualProperties(find("RemoteTree"));
  auto dialogs=findChildren<QDialog*>("filePropertiesDialog");
  if(dialogs.size()!=2||mtpSummaries.size()!=1||mtpSummaries.first()->observers.size()!=2)return 615;
  if(mode=="close")for(auto*d:dialogs)d->close();
  // The selected foreground folder is still admitted while an incidental
  // read-only properties step is held. Its queued navigation must win
  // over the next metadata step, even if the dialog stays open.
  navigate(storage,true,true);
  if(path!=storage||stableRows()||mtp->token()!=token)return 616;
  QFile unblock(release);if(!unblock.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 617;unblock.close();
  if(!until([&]{return at(storage)&&mtpSummaries.isEmpty();})||mtp->token()!=token||operationTasks.active())return 618;
  if(mode=="priority"){
   for(auto*d:dialogs){
    if(d->property("contentsState").toString()!="complete"||d->property("contentsApparent").toString()!="13"||
       d->property("contentsItems").toInt()!=4||d->findChild<QLabel*>("property_allocated")->text()!="Unavailable")return 619;
    d->close();
   }
  }
  fprintf(stderr,"MTP_PROPERTIES_UI_PASS %s single worker shared metadata, foreground navigation, exact dialog lifetime\n",qPrintable(mode));return 0;
 }
 void openWithFixture(const QStringList& files,QString type={}){openWith(files,type);}
 void openPropertiesFixture(const QString& file){showProperties(file);}
 int archiveContentsFixture(bool cancel){
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<8000){QEventLoop wait;QTimer::singleShot(15,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  if(!until([&]{return archivePath(path)&&stableRows()&&model.findVisibleName("folder")>=0;}))return 1;
  const auto row=model.index(model.findVisibleName("folder"),0);if(!model.dir(row.row()))return 2;
  showVirtualProperties(row);
  if(cancel){
   const auto marker=qEnvironmentVariable("MYFM_ARCHIVE_SUMMARY_MARKER");
   auto dialogs=findChildren<QDialog*>("filePropertiesDialog");
   if(dialogs.size()!=1||marker.isEmpty()||!until([&]{return QFileInfo::exists(marker)&&dialogs.first()->property("contentsApparent").toString()=="3";}))return 4;
   if(dialogs.first()->property("contentsState").toString()!="scanning"||
      !dialogs.first()->findChild<QLabel*>("property_size")->text().startsWith("Known so far:"))return 10;
  }
  showVirtualProperties(row);
  auto dialogs=findChildren<QDialog*>("filePropertiesDialog");
  if(dialogs.size()!=2||virtualSummaries.size()!=1||virtualSummaries.cbegin()->observers.size()!=2)return 3;
  if(cancel){
   // Late observer gets the same retained provisional snapshot, not a rescan.
   for(auto*d:dialogs)if(d->property("contentsApparent").toString()!="3"||d->property("contentsState").toString()!="scanning")return 11;
   dialogs.first()->close();
   if(virtualSummaries.size()!=1||virtualSummaries.cbegin()->observers.size()!=1||
      virtualSummaries.cbegin().key()->state()!=QProcess::Running)return 5;
   dialogs.last()->close();
   if(!until([&]{return virtualSummaries.isEmpty();}))return 6;
  }else{
   if(!until([&]{return std::all_of(dialogs.begin(),dialogs.end(),[](auto*d){return d->property("contentsState").toString()=="complete";});}))return 7;
   for(auto*d:dialogs){
    if(d->property("contentsApparent").toString()!="8"||d->property("contentsItems").toInt()!=3||
       d->findChild<QLabel*>("property_allocated")->text()!="Unavailable")return 8;
    d->close();
   }
   if(!virtualSummaries.isEmpty())return 9;
  }
  fprintf(stderr,"ARCHIVE_CONTENTS shared scalar metadata and %s PASS\n",cancel?"last observer cancellation":"declared size");
  return 0;
 }

 int trashContentsFixture(const QString&mode){
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<8000){QEventLoop wait;QTimer::singleShot(15,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto find=[&]{for(int i=0;i<trashModel.rowCount();++i)if(trashModel.index(i,0).data().toString()=="folder")return trashModel.index(i,0);return QModelIndex();};
  if(!until([&]{return path==trashPath&&stableRows()&&find().isValid();}))return 1;
  auto row=find();if(!row.data(TrashFolderRole).toBool())return 2;
  const bool nested=mode.startsWith("nested-");const QString testMode=nested?mode.mid(7):mode;
  if(nested){
   previewTrash(row);if(!until([&]{return trashBrowsePath(path)&&stableRows()&&model.findVisibleName("sub")>=0;}))return 15;
   const auto route=path;activate(model.index(model.findVisibleName("sub"),0));
   if(!until([&]{return path==trashBrowseChild(route,"sub")&&stableRows()&&model.findVisibleName("selected")>=0;}))return 16;
   row=model.index(model.findVisibleName("selected"),0);
   const auto receipt=selectedTrashLeafReceipt(row.row());if(receipt.isEmpty()||!model.dir(row.row()))return 17;
  }
  showVirtualProperties(row);
  if(testMode=="cancel"){
   const auto marker=qEnvironmentVariable("MYFM_TRASH_SUMMARY_MARKER");
   auto dialogs=findChildren<QDialog*>("filePropertiesDialog");
   if(dialogs.size()!=1||marker.isEmpty()||!until([&]{return QFileInfo::exists(marker)&&dialogs.first()->property("contentsApparent").toString()=="3";}))return 4;
   if(dialogs.first()->property("contentsState").toString()!="scanning"||
      !dialogs.first()->findChild<QLabel*>("property_size")->text().startsWith("Known so far:"))return 12;
  }
  showVirtualProperties(row);
  auto dialogs=findChildren<QDialog*>("filePropertiesDialog");
  if(dialogs.size()!=2||virtualSummaries.size()!=1||virtualSummaries.cbegin()->observers.size()!=2)return 3;
  if(testMode=="cancel"){
   for(auto*d:dialogs)if(d->property("contentsApparent").toString()!="3"||d->property("contentsState").toString()!="scanning")return 13;
   dialogs.first()->close();
   if(virtualSummaries.size()!=1||virtualSummaries.cbegin()->observers.size()!=1||virtualSummaries.cbegin().key()->state()!=QProcess::Running)return 5;
   dialogs.last()->close();if(!until([&]{return virtualSummaries.isEmpty();}))return 6;
  }else{
   const auto expected=(testMode.startsWith("stale")||testMode=="regress")?QStringLiteral("error"):(testMode=="partial"||testMode=="limited")?QStringLiteral("incomplete"):QStringLiteral("complete");
   if(!until([&]{return std::all_of(dialogs.begin(),dialogs.end(),[&](auto*d){return d->property("contentsState").toString()==expected;});}))return 7;
   for(auto*d:dialogs){
    if(testMode.startsWith("stale")||testMode=="regress"){
     if(d->findChild<QLabel*>("property_size")->text()!="Unavailable"||d->property("contentsApparent").isValid())return 8;
    }else if(d->property("contentsApparent").toString()!=qEnvironmentVariable("MYFM_TRASH_SUMMARY_APPARENT")||
       d->property("contentsAllocated").toString()!=qEnvironmentVariable("MYFM_TRASH_SUMMARY_ALLOCATED")||
       d->property("contentsItems").toInt()!=qEnvironmentVariableIntValue("MYFM_TRASH_SUMMARY_ITEMS"))return 9;
    if((testMode=="partial"||testMode=="limited")&&(!d->findChild<QLabel*>("property_size")->text().startsWith("Known:")||
       !d->findChild<QLabel*>("property_allocated")->text().startsWith("Known:")||
       !d->findChild<QLabel*>("property_contentsStatus")->text().contains("incomplete")))return 11;
    if(testMode=="limited"&&!d->findChild<QLabel*>("property_contentsStatus")->text().contains("scan limit reached"))return 14;
    d->close();
   }
   if(!virtualSummaries.isEmpty())return 10;
  }
  fprintf(stderr,"TRASH_CONTENTS %s PASS\n",qPrintable(mode));return 0;
 }

 int pendingParentSelectionFixture(){
  const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath(),fixture=QDir(qEnvironmentVariable("MYFM_PENDING_PARENT_FIXTURE")).canonicalPath();
  if(root.isEmpty()||fixture.isEmpty()||!fixture.startsWith(root+"/.tmp/")||QFileInfo(core).canonicalFilePath()!=root+"/target/release/myfm-core")return 543;
  const auto parent=QDir(fixture).filePath("parent"),child=QDir(parent).filePath("child"),other=QDir(fixture).filePath("other");
  if(QCoreApplication::arguments().value(1)!=child)return 544;
  auto until=[&](auto pred){QElapsedTimer e;e.start();while(!pred()&&e.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return pred();};
  auto at=[&](const QString&p){return path==p&&stableRows();};
  auto picked=[&](const QString&name){const auto i=grid->currentIndex();return i.isValid()&&grid->selectionModel()->isSelected(i)&&i.data().toString()==name;};
  if(!until([&]{return at(child);}))return 545;
  const auto source=activeTabIdentity();addTab(other);if(!until([&]{return at(other);})||activeTabIdentity()==source)return 546;
  switchTab(0);if(!until([&]{return at(child);})||activeTabIdentity()!=source)return 547;
  QAction*up=nullptr;for(auto*a:navigationToolbar->actions())if(a->shortcut()==QKeySequence("Alt+Up"))up=a;
  if(!up)return 548;
  // Hold a private fake worker after command admission, not merely a
  // slow event loop. The second scan is independently admitted on return.
  invalidate(parent);up->trigger();
  if(!until([&]{return pending==parent&&scan&&QFileInfo::exists(QDir(fixture).filePath("parent-started"));})||path!=child)return 549;
  switchTab(1);if(!until([&]{return at(other);})||tabStates[0].path!=child||tabStates[0].intent.path!=parent)return 550;
  switchTab(0);if(!until([&]{return path.isEmpty()&&pending==parent&&scan&&QFileInfo::exists(QDir(fixture).filePath("parent-resumed"));})||activeTabIdentity()!=source)return 551;
  QFile release(QDir(fixture).filePath("parent-release"));if(!release.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 552;release.close();
  if(!until([&]{return at(parent)&&picked("child");})||pos!=1||history!=QStringList{child,parent}||!backAction->isEnabled()||forwardAction->isEnabled())return 553;
  backAction->trigger();if(!until([&]{return at(child);})||pos!=0||!forwardAction->isEnabled())return 554;
  forwardAction->trigger();if(!until([&]{return at(parent)&&picked("child");})||pos!=1)return 555;
  fprintf(stderr,"PENDING_PARENT_SELECTION PASS delayed Up across tab switch restores exact previous child and Back/Forward\n");return 0;
 }
 void historySelectionFixture(const QString&directory){
  const QString targetName="folder-180",child=QDir(directory).filePath(targetName),leaf="leaf-095.txt";
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(15,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto at=[&](const QString&p){return path==p&&stableRows();};
  auto find=[&](const QString&name){const auto row=model.findVisibleName(name);return row<0?QModelIndex():model.index(row,0);};
  auto picked=[&](const QString&name){auto i=grid->currentIndex();return i.isValid()&&grid->selectionModel()->isSelected(i)&&i.data().toString()==name&&grid->viewport()->rect().intersects(grid->visualRect(i));};
  auto select=[&](const QString&name){const auto i=find(name);if(!i.isValid())return false;grid->setFocus();grid->selectionModel()->setCurrentIndex(i,QItemSelectionModel::ClearAndSelect);grid->scrollTo(i,QAbstractItemView::PositionAtCenter);return until([&]{return picked(name)&&grid->verticalScrollBar()->value()>0;});};
  auto toolbarClick=[&](QAction*action){for(auto*b:navigationToolbar->findChildren<QToolButton*>())if(b->defaultAction()==action&&b->isEnabled()){b->click();return true;}return false;};
  if(!at(directory)||!until([&]{return model.rowCount()>=240;})||!select(targetName)){qApp->exit(265);return;}
  const auto parentScroll=grid->verticalScrollBar()->value();const auto point=grid->visualRect(find(targetName)).center(),global=grid->viewport()->mapToGlobal(point);
  QMouseEvent press(QEvent::MouseButtonPress,point,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grid->viewport(),&press);
  QMouseEvent release(QEvent::MouseButtonRelease,point,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(grid->viewport(),&release);
  QMouseEvent dbl(QEvent::MouseButtonDblClick,point,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grid->viewport(),&dbl);QApplication::sendEvent(grid->viewport(),&release);
  if(!until([&]{return at(child);})||!select(leaf)){qApp->exit(266);return;}
  const auto childScroll=grid->verticalScrollBar()->value();
  // Route the actual keyboard shortcut through Qt, not a direct call to
  // navigate or QAction::trigger. The toolbar click below is independent.
  grid->setFocus();QKeyEvent back(QEvent::KeyPress,Qt::Key_Left,Qt::AltModifier);QApplication::sendEvent(grid,&back);
  QKeyEvent backUp(QEvent::KeyRelease,Qt::Key_Left,Qt::AltModifier);QApplication::sendEvent(grid,&backUp);
  if(!until([&]{return at(directory)&&picked(targetName);})||qAbs(grid->verticalScrollBar()->value()-parentScroll)>1){fprintf(stderr,"BACK_HISTORY parent expected=%d actual=%d\n",parentScroll,grid->verticalScrollBar()->value());qApp->exit(267);return;}
  if(!toolbarClick(forwardAction)||!until([&]{return at(child)&&picked(leaf);})||qAbs(grid->verticalScrollBar()->value()-childScroll)>1){qApp->exit(268);return;}
  if(!toolbarClick(backAction)||!until([&]{return at(directory)&&picked(targetName);})||qAbs(grid->verticalScrollBar()->value()-parentScroll)>1){qApp->exit(269);return;}
  if(!toolbarClick(forwardAction)||!until([&]{return at(child)&&picked(leaf);})){qApp->exit(270);return;}
  grid->setFocus();QKeyEvent up(QEvent::KeyPress,Qt::Key_Up,Qt::AltModifier);QApplication::sendEvent(grid,&up);
  QKeyEvent upRelease(QEvent::KeyRelease,Qt::Key_Up,Qt::AltModifier);QApplication::sendEvent(grid,&upRelease);
  if(!until([&]{return at(directory)&&picked(targetName);})||!toolbarClick(backAction)||!until([&]{return at(child)&&picked(leaf);})){qApp->exit(274);return;}
  QToolButton*parentCrumb=nullptr;for(auto*b:crumbs->findChildren<QToolButton*>())if(b->text()==QFileInfo(directory).fileName())parentCrumb=b;
  if(!parentCrumb){qApp->exit(275);return;}parentCrumb->click();
  if(!until([&]{return at(directory)&&picked(targetName);})||!toolbarClick(backAction)||!until([&]{return at(child)&&picked(leaf);})){qApp->exit(276);return;}
  // The owned fixture's old name no longer exists; Back must not highlight
  // whatever index now occupies the old row.
  if(!QDir(directory).rename(targetName,"renamed-departed")){qApp->exit(271);return;}
  invalidate(directory);if(!toolbarClick(backAction)||!until([&]{return at(directory)&&find("renamed-departed").isValid();})){qApp->exit(272);return;}
  QEventLoop settle;QTimer::singleShot(100,&settle,&QEventLoop::quit);settle.exec();
  if(grid->selectionModel()->hasSelection()||find(targetName).isValid()){qApp->exit(273);return;}
  fprintf(stderr,"BACK_HISTORY PASS keyboard and toolbar Back, Forward exact child selection and scroll, Up and breadcrumb parent selection, deleted/renamed target not selected\n");qApp->exit(0);
 }
 void tabIdentityFixture(const QString&directory){
  const auto archive=QDir(directory).filePath("outer.zip"),other=QDir(directory).filePath("other");
  auto until=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<6000){QEventLoop wait;QTimer::singleShot(10,&wait,&QEventLoop::quit);wait.exec();}return predicate();};
  auto at=[&](const QString&p){return path==p&&stableRows();};
  if(!at(directory)){qApp->exit(200);return;}
  const auto first=activeTabIdentity();addTab(other);if(!until([&]{return at(other);})||activeTabIdentity()==first){qApp->exit(201);return;}
  tabs->setCurrentIndex(0);if(!until([&]{return at(directory);})||activeTabIdentity()!=first){qApp->exit(202);return;}
  const auto target=archiveChild(archiveRoot(archive),"folder");
  openLocation(archive+"/folder");if(!archiveLocationResolver){qApp->exit(203);return;}
  tabs->moveTab(0,1);
  if(activeTabIdentity()!=first||activeTab!=1||!until([&]{return at(target);})){qApp->exit(204);return;}
  navigate(directory);if(!until([&]{return at(directory);})){qApp->exit(205);return;}
  // The first folder is now in history, so its display path is resolved
  // synchronously. Use an unvisited sibling to exercise the async close case.
  const auto secondTarget=archiveChild(archiveRoot(archive),"second");
  openLocation(archive+"/second");if(!archiveLocationResolver){qApp->exit(206);return;}
  closeTab(0);
  if(activeTabIdentity()!=first||activeTab!=0||!until([&]{return at(secondTarget);})){qApp->exit(207);return;}
  // No committed fallback for this deleted tab: recover to Home, with the
  // correct location and usable view, not the previous tab's breadcrumbs.
  addTab(other);if(!until([&]{return at(other);})){qApp->exit(208);return;}
  tabs->setCurrentIndex(0);if(!until([&]{return at(secondTarget);})||!QDir().rmdir(other)){qApp->exit(209);return;}
  invalidate(other);tabs->setCurrentIndex(1);
  if(!until([&]{return at(QDir::homePath());})||address->text()!=QDir::homePath()){qApp->exit(210);return;}
  fprintf(stderr,"TAB_IDENTITY PASS archive resolver survives move and earlier close; missing restored directory recovers Home\n");qApp->exit(0);
 }
 void readWorkerFixture(const QString&directory){
  if(!stableRows()){qApp->exit(221);return;}
  const auto archive=QDir(directory).filePath("outer.zip"),other=QDir(directory).filePath("other");
  openLocation(archive+"/folder");auto*resolver=archiveLocationResolver.data();
  if(!resolver||resolver->state()==QProcess::NotRunning){qApp->exit(222);return;}
  QTimer::singleShot(8000,this,[]{qApp->exit(223);});
  connect(resolver,&QProcess::started,this,[this,resolver,archive,other,directory]{
   auto afterResolver=[this,archive,other,directory]{
    navigate(archiveRoot(archive));auto*worker=scan;
    // This cancellation is inside the same event turn as start, before
    // a terminal callback for the new child can be delivered.
    if(!worker||worker->state()==QProcess::NotRunning){qApp->exit(224);return;}
    QPointer<QProcess> guard=worker;
    connect(worker,&QObject::destroyed,qApp,[this,directory]{
     auto*check=new QTimer(this);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
     connect(check,&QTimer::timeout,this,[this,check,elapsed,directory]{
      if(path==directory&&stableRows()){check->stop();fprintf(stderr,"READ_WORKER_RETIRE resolver running, scan starting, async reaped and latest location PASS\n");qApp->exit(0);}
      else if(elapsed->elapsed()>3000){check->stop();qApp->exit(225);}
     });check->start(20);
    });
    navigate(directory);
    if(!guard||guard->parent()!=this){qApp->exit(226);return;}
   };
   QPointer<QProcess> guard=resolver;
   connect(resolver,&QObject::destroyed,qApp,afterResolver);
   navigate(other);
   if(!guard||guard->parent()!=this){qApp->exit(227);return;}
  });
 }
 void bulkRenameFixture(const QString&program){
  if(!path.startsWith('/')||!stableRows())return;
  auto*selection=grid->selectionModel();selection->clearSelection();
  for(int i=0;i<model.rowCount();++i){auto index=model.index(i,0);if(index.data().toString()=="example.txt"||index.data().toString()=="second.txt")selection->select(index,QItemSelectionModel::Select|QItemSelectionModel::Rows);}
  bulkRename(program);
 }
 // Private fixture: real native close/dialog routes with synthetic registry
 // admissions only. Never launches a file mutation or administrator helper.
 int closePendingFixture(){
  if(!isVisible()||tabStates.size()!=1||operationTasks.active())return 1;
  resize(1100,720);QApplication::processEvents();
  auto*keepAction=findChild<QAction*>("keepWindowOpenAction");
  auto*keepButton=keepAction&&navigationToolbar?qobject_cast<QToolButton*>(navigationToolbar->widgetForAction(keepAction)):nullptr;
  if(!keepAction||!keepButton||keepAction->isVisible()||keepButton->isVisible())return 11;
  bool seen=false,correct=false;quint64 added=0;
  auto choose=[&](bool finish,int count,bool admitNew=false){
   seen=correct=false;
   QTimer::singleShot(0,this,[&,finish,count,admitNew]{
    auto*box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    if(!box||box->objectName()!=QStringLiteral("closePendingOperationsDialog")){return;}
    seen=true;
    auto*keep=box->findChild<QPushButton*>("keepOperationsOpen");
    auto*later=box->findChild<QPushButton*>("closeAfterOperations");
    correct=keep&&later&&box->defaultButton()==keep&&box->escapeButton()==keep&&box->text().startsWith(QString::number(count)+" ");
    if(!correct){box->reject();return;}
    if(admitNew)added=operationTasks.begin(operationTitle("folder-color"));
    (finish?later:keep)->click();
   });
  };
  if(operationTitle("properties-change").isEmpty()||operationTitle("folder-color").isEmpty())return 10;
  auto first=operationTasks.begin(operationTitle("properties-change"));
  choose(false,1);
  if(close()||!seen||!correct||!isVisible()||closeAfterOperations||operationTasks.activeCount()!=1)return 2;
  // Explicit menu/shortcut authority uses the same guarded close event.
  auto*quit=findChild<QAction*>("closeWindowAction");if(!quit)return 3;
  choose(true,1,true);quit->trigger();
  if(!seen||!correct||!added||!isVisible()||closeAfterOperations||operationTasks.activeCount()!=2)return 4;
  operationTasks.finish(first,true);operationTasks.finish(added,true);
  QApplication::processEvents();if(!isVisible()||shuttingDown)return 5;
  auto canStay=operationTasks.begin("Synthetic copy after consent");
  choose(true,1);if(close()||!seen||!correct||!closeAfterOperations||!isVisible())return 12;
  QApplication::processEvents();
  if(!keepAction->isVisible()||!keepButton->isVisible()||!keepButton->text().contains(tr("Keep open")))return 13;
  keepButton->click(); // actual discoverable toolbar action; no task cancellation
  if(closeAfterOperations||keepAction->isVisible()||operationTasks.activeCount()!=1)return 14;
  operationTasks.finish(canStay,true);QApplication::processEvents();
  if(!isVisible()||shuttingDown||keepButton->isVisible())return 15;
  auto before=operationTasks.begin("Synthetic move");
  choose(true,1);if(close()||!seen||!correct||!closeAfterOperations||!isVisible()||!keepAction->isVisible())return 6;
  operationTasks.finish(before,true);
  // A new admission before the deferred close executes cancels consent.
  auto next=operationTasks.begin("Synthetic delete");QApplication::processEvents();
  if(!isVisible()||shuttingDown||closeAfterOperations||keepAction->isVisible()||operationTasks.activeCount()!=1)return 7;
  choose(true,1);closeTab(activeTab);
  if(!seen||!correct||!closeAfterOperations||!isVisible())return 8;
  operationTasks.finish(next,false,"Synthetic terminal failure");
  QApplication::processEvents();
  if(isVisible()||!shuttingDown||operationTasks.active()||keepAction->isVisible())return 9;
  fprintf(stderr,"MYFM_CLOSE_PENDING_TASKS_PASS keep_open menu_new_admission visible_cancel deferred_race last_tab_terminal_close\n");
  return 0;
 }
 void openDialogSizeFixtures(){if(!path.startsWith('/')||model.rowCount()<2)return;searchFiles();auto*selection=grid->selectionModel();selection->clearSelection();selection->select(model.index(0,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);selection->select(model.index(1,0),QItemSelectionModel::Select|QItemSelectionModel::Rows);bulkRename();}
 void openUsage(QString p={},bool partitionOnly=false,bool replaceEmpty=false){if(shuttingDown)return;if(!replaceEmpty)saveTab();auto*panel=new UsagePanel(usageSession,views);panel->setWindowExposed(visualExposed);panel->setPartitionOnly(partitionOnly);panel->navigateRequested=[this,panel](QString target){if(activeUsage()==panel)navigate(target);};panel->locationResolved=[this,panel](QString previous,QString resolved){if(shuttingDown)return;if(activeUsage()==panel&&path==previous){path=resolved;pending=resolved;if(pos>=0&&pos<history.size()&&history[pos]==previous)history[pos]=resolved;updateLocation(resolved);updateUsageTab();}else for(auto&t:tabStates)if(t.usage==panel&&t.path==previous){t.path=resolved;if(t.pos>=0&&t.pos<t.history.size()&&t.history[t.pos]==previous)t.history[t.pos]=resolved;break;}};panel->chooseRequested=[this,panel]{if(activeUsage()!=panel)return;auto picked=chooseLocalDirectory(this,"Choose Folder for Disk Usage",path.isEmpty()?QDir::homePath():path);if(!picked.isEmpty()&&activeUsage()==panel)navigate(picked);};panel->deleteRequested=[this](QStringList paths,bool permanent){deleteUsage(std::move(paths),permanent);};panel->openFileTabRequested=[this](QString target){addTab(target);};views->addWidget(panel);QSignalBlocker block(tabs);if(replaceEmpty&&tabStates.size()==1&&path.isEmpty()){tabs->removeTab(0);tabStates.clear();}TabState state;state.usage=panel;state.path=p;if(!p.isEmpty()){state.history={p};state.pos=0;}tabStates.append(state);activeTab=tabs->addTab(themed("view-statistics"),"Disk Usage");tabs->setCurrentIndex(activeTab);history=state.history;pos=state.pos;restoringTab=false;path.clear();pending.clear();if(p.isEmpty())showEmptyUsage(panel);else navigateUsage(p,false,false);}
 // Logical retirement precedes QWidget/QObject child destruction. Qt's
 // QProcess destructor can synchronously emit finished while waiting for a
 // process, even after the sidebar and C++ member state have been destroyed.
 void retire(){
  cancelArchiveDrag();
  if(shuttingDown)return;setCloseAfterOperations(false);nativeDestinationGesture=false;clearDestinationDropFeedback();shuttingDown=true;retireCooperativeMtpClipboard();retireCooperativeMtp();operationTasks.shutdown();QApplication::clipboard()->disconnect(this);for(auto&t:tabStates)if(t.usage)t.usage->retire();if(usageSession)usageSession->retire();if(mtp)mtp->retire();++generation;++trashIconGeneration;model.retire();if(gridDelegate)gridDelegate->retire();if(list)static_cast<TrashDelegate*>(list->itemDelegate())->retire();
  for(auto*t:{&sessionTimer,&gestureTimer,&gridLayoutTimer,&themeDelay,&debounce,&deviceDelay,&usageDelay,&trashIconDelay})t->stop();
  for(auto*t:findChildren<QTimer*>())t->stop();watcher.blockSignals(true);trashWatcher.blockSignals(true);themeWatcher.blockSignals(true);
  const auto children=findChildren<QProcess*>();
  for(auto*p:children){p->blockSignals(true);p->disconnect();if(p->state()!=QProcess::NotRunning)p->terminate();}
  QDeadlineTimer graceful(750);for(auto*p:children)if(p->state()!=QProcess::NotRunning)p->waitForFinished(qMax(0,int(graceful.remainingTime())));
  for(auto*p:children)if(p->state()!=QProcess::NotRunning)p->kill();
  QDeadlineTimer forced(300);for(auto*p:children)if(p->state()!=QProcess::NotRunning)p->waitForFinished(qMax(0,int(forced.remainingTime())));
  scan=nullptr;deviceMonitor=nullptr;
 }
 ~Window()override{retire();}
 Window(){connect(QApplication::clipboard(),&QClipboard::dataChanged,this,[this]{++clipboardGeneration;syncMtpClipboard();});gridLayoutTimer.setSingleShot(true);gridLayoutTimer.setTimerType(Qt::PreciseTimer);connect(&gridLayoutTimer,&QTimer::timeout,this,[this]{if(shuttingDown||!grid||!visualExposed||!grid->isVisible())return;layoutDirty=false;const bool force=std::exchange(gridLayoutForce,false);if(gridDelegate->admitLayout(grid,force))grid->doItemsLayout();});trashPath="trash:/";core=QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("../lib/myfm/myfm-core");if(!QFileInfo::exists(core))core=QCoreApplication::applicationDirPath()+"/../target/release/myfm-core";usageSession=new UsageSession(core,this);mtp=new MtpSession(core,this);mtp->operationTasks=&operationTasks;mtp->metadataIdle=[this]{scheduleMtpSummary();};mtp->sessionLost=[this](QString mount){if(shuttingDown)return;scheduleMtpSummary();invalidateMtpClipboard();mtpListingToken.clear();mtpListingPath.clear();for(auto&t:tabStates)if(t.mtpNav&&MtpSession::endpoint(t.mtpNav->uri)==mount){t.mtpNav->loading=false;t.mtpNav->presented=false;t.mtpNav->error="MTP session ended — refresh to reconnect";t.mtpNav->finalData.clear();t.mtpNav->batches.clear();t.mtpNav->previewBytes=0;}if(MtpSession::endpoint(path)==mount){
   if(!pending.isEmpty()&&MtpSession::endpoint(pending)!=mount){
    // path is the last committed location while another route loads.
    // The old worker cannot invalidate that route's generation/model.
    // If the new route fails, its old MTP fallback is not actionable.
    unavailableDirectory=path;if(deferredDirectory==path)deferredDirectory.clear();
   }else{++generation;model.clear();model.setMutationAllowed(false);status->setText("MTP session ended — refresh to reconnect");}
  }};mtp->sessionClosed=[this]{if(!shuttingDown){completeMtpReadRetry();scheduleMtpSummary();}};setWindowTitle("myfm");resize(1150,700);{QSettings settings("ItsMeSamey","myfm");restoreGeometry(settings.value("geometry").toByteArray());storedSession=readStoredSession(settings);}sessionTimer.setSingleShot(true);sessionTimer.setInterval(400);connect(&sessionTimer,&QTimer::timeout,this,[this]{persistSession();});gestureTimer.setSingleShot(true);gestureTimer.setInterval(400);connect(&gestureTimer,&QTimer::timeout,this,[this]{flushGestureSettings();});auto*toolbar=addToolBar("Navigation");navigationToolbar=toolbar;toolbar->setObjectName("navigationToolbar");refreshNavigationChrome();toolbar->installEventFilter(this);toolbar->setMovable(false);auto action=[&](QString label,QKeySequence key,auto fn){auto*a=toolbar->addAction(label);a->setShortcut(key);connect(a,&QAction::triggered,this,fn);return a;};backAction=action("Back",QKeySequence("Alt+Left"),[this]{if(pos>0)navigate(history[pos-1],false,false,pos-1);});forwardAction=action("Forward",QKeySequence("Alt+Right"),[this]{if(pos+1<history.size())navigate(history[pos+1],false,false,pos+1);});liveActionIcon(backAction,"go-previous",QStyle::SP_ArrowLeft);liveActionIcon(forwardAction,"go-next",QStyle::SP_ArrowRight);auto*up=action("Up",QKeySequence("Alt+Up"),[this]{if(activeUsage()&&path.isEmpty())return;if(path==trashPath)navigate(QDir::homePath());else if(trashBrowsePath(path))navigate(trashBrowseParent(path));else if(archivePath(path)){auto parent=archiveParent(path);if(parent==QFileInfo(archiveOuter(path)).absolutePath())parent=archiveOrigins.value(archiveOuter(path),parent);navigate(parent);}else if(path.startsWith("mtp:/")){auto p=path.lastIndexOf('/');if(path.count('/')>2)navigate(path.left(p));else navigate(QDir::homePath());}else navigate(QDir(path).absoluteFilePath(".."));});liveActionIcon(up,"go-up",QStyle::SP_ArrowUp);auto*enter=new QAction(this);enter->setShortcuts({QKeySequence(Qt::Key_Return),QKeySequence(Qt::Key_Enter),QKeySequence(QKeyCombination(Qt::KeypadModifier,Qt::Key_Enter))});enter->setShortcutContext(Qt::WidgetShortcut);connect(enter,&QAction::triggered,this,[this]{if(view&&view->currentIndex().isValid())activate(view->currentIndex());});auto*reload=action("Refresh",QKeySequence::Refresh,[this]{refresh(true);if(!mtp||!mtp->stoppingReadListing())devices();});liveActionIcon(reload,"view-refresh",QStyle::SP_BrowserReload);toolbar->setToolButtonStyle(Qt::ToolButtonIconOnly);location=new QStackedWidget;location->setObjectName("locationStack");location->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);address=new QLineEdit;address->setObjectName("locationEditor");address->installEventFilter(this);crumbs=new QWidget;crumbs->setObjectName("breadcrumbs");crumbs->installEventFilter(this);crumbLayout=new QHBoxLayout(crumbs);crumbLayout->setContentsMargins(4,0,4,0);crumbLayout->setSpacing(0);location->addWidget(crumbs);location->addWidget(address);toolbar->addWidget(location);auto*editLocation=new QAction(this);editLocation->setShortcut(QKeySequence("Ctrl+L"));addAction(editLocation);connect(editLocation,&QAction::triggered,this,[this]{this->editLocation();});connect(address,&QLineEdit::returnPressed,this,[this]{auto p=address->text();if(p.isEmpty())return;address->setText(locationDisplay(path));location->setCurrentWidget(crumbs);if(view)view->setFocus();openLocation(p);});emptyTrashAction=action("Empty Trash",QKeySequence(),[this]{if(path==trashPath&&trashFull)operation("empty");});emptyTrashAction->setObjectName("emptyTrashAction");liveActionIcon(emptyTrashAction,"user-trash",QStyle::SP_TrashIcon);emptyTrashAction->setVisible(false);emptyTrashAction->setEnabled(false);
 auto*find=action("Search",QKeySequence("Ctrl+F"),[this]{searchFiles();});find->setObjectName("searchAction");liveActionIcon(find,"edit-find");addAction(find);
 diskUsageAction=action("Live Disk Usage",QKeySequence("Ctrl+Shift+U"),[this]{if(activeUsage())addTab(path);else openUsage(path.startsWith('/')?path:QString());});diskUsageAction->setObjectName("diskUsageAction");refreshUsageTool();addAction(diskUsageAction);auto*h=new QAction("Show Hidden Files",this);liveActionIcon(h,"view-hidden-files");hiddenAction=h;h->setObjectName("hiddenAction");h->setShortcut(QKeySequence("Ctrl+H"));addAction(h);connect(h,&QAction::toggled,this,[this,h](bool checked){if(activeUsage()){QSignalBlocker block(h);h->setChecked(!checked);return;}model.showHidden(checked);QSettings settings("ItsMeSamey","myfm");if(settings.value("showHidden",false).toBool()!=checked)settings.setValue("showHidden",checked);});h->setCheckable(true);{QSettings settings("ItsMeSamey","myfm");bool hidden=settings.value("showHidden",false).toBool();QSignalBlocker initializing(h);h->setChecked(hidden);model.showHidden(hidden);model.sort(qBound(0,settings.value("sortColumn",0).toInt(),2),settings.value("sortOrder",0).toInt()==1?Qt::DescendingOrder:Qt::AscendingOrder);}
 auto*central=new QWidget;auto*layout=new QVBoxLayout(central);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);auto*tabRow=new QWidget;tabStrip=tabRow;tabRow->setObjectName("tabStrip");auto*tabLayout=new QHBoxLayout(tabRow);tabLayout->setContentsMargins(0,0,0,0);tabLayout->setSpacing(2);tabs=new CompactTabs;tabs->setObjectName("documentTabs");tabs->setTabsClosable(false);tabs->setAcceptDrops(true);tabs->installEventFilter(this);static_cast<CompactTabs*>(tabs)->setMetrics(chromeNormal);tabs->setExpanding(false);tabs->setMovable(true);connect(tabs,&QTabBar::tabMoved,this,[this](int from,int to){tabStates.move(from,to);if(activeTab==from)activeTab=to;else if(from<activeTab&&to>=activeTab)--activeTab;else if(from>activeTab&&to<=activeTab)++activeTab;sessionTimer.start();});tabs->setDocumentMode(true);tabs->setUsesScrollButtons(true);tabs->setElideMode(Qt::ElideRight);tabs->addTab(themed("folder"),"Home");tabStates.append(TabState{});tabLayout->addWidget(tabs,1);auto*plus=new QToolButton;newTabButton=plus;plus->setObjectName("newTabButton");plus->setIcon(themed("list-add"));plus->setToolTip("New tab (Ctrl+T)");plus->setAccessibleName("New tab");plus->setStyleSheet("QToolButton{padding:0;}");plus->setFixedSize(chromeNormal.tabHeight-2,chromeNormal.tabHeight-2);plus->setIconSize(QSize(chromeNormal.tabIcon,chromeNormal.tabIcon));tabLayout->addWidget(plus);tabRow->setFixedHeight(chromeNormal.tabHeight+1);connect(plus,&QToolButton::clicked,this,[this]{addTab(path);});connect(tabs,&QTabBar::currentChanged,this,[this](int i){switchTab(i);});connect(tabs,&QTabBar::tabCloseRequested,this,[this](int i){closeTab(i);});auto*newTab=new QAction(this);newTab->setShortcut(QKeySequence("Ctrl+T"));addAction(newTab);connect(newTab,&QAction::triggered,this,[this]{addTab(path);});for(int direction:{-1,1}){auto*a=new QAction(this);a->setShortcut(QKeySequence(direction==1?"Ctrl+Tab":"Ctrl+Shift+Tab"));addAction(a);connect(a,&QAction::triggered,this,[this,direction]{tabs->setCurrentIndex((tabs->currentIndex()+direction+tabs->count())%tabs->count());});}auto*close=new QAction(this);close->setShortcut(QKeySequence("Ctrl+W"));addAction(close);connect(close,&QAction::triggered,this,[this]{closeTab(activeTab);});auto*split=new PlacesSplitter;layout->addWidget(split,1);setCentralWidget(central);side=new QTreeWidget;ThinScrollStyle::install(side,QPalette::Window);side->setHeaderHidden(true);side->setObjectName("placesSidebar");refreshNavigationChrome();side->setRootIsDecorated(false);side->setUniformRowHeights(false);side->setIndentation(0);side->setItemsExpandable(false);side->setExpandsOnDoubleClick(false);side->setMouseTracking(true);side->setAcceptDrops(true);side->viewport()->setAcceptDrops(true);side->viewport()->installEventFilter(this);side->installEventFilter(this);side->setMinimumWidth(PlacesSplitter::sideMinimum);sidebarDelegate=new DeviceDelegate(side);side->setItemDelegate(sidebarDelegate);side->setIconSize(QSize(chromeNormal.sideIcon,chromeNormal.sideIcon));split->addWidget(side);auto*places=new QTreeWidgetItem(side,{"Places"});places->setFlags(Qt::ItemIsEnabled);auto font=places->font(0);font.setBold(true);places->setFont(0,font);struct Place{QString label,path,icon;};QList<Place> standard{{"Home",QDir::homePath(),"go-home"},{"Desktop",QStandardPaths::writableLocation(QStandardPaths::DesktopLocation),"user-desktop"},{"Documents",QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),"folder-documents"},{"Downloads",QStandardPaths::writableLocation(QStandardPaths::DownloadLocation),"folder-download"},{"Music",QStandardPaths::writableLocation(QStandardPaths::MusicLocation),"folder-music"},{"Pictures",QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),"folder-pictures"},{"Videos",QStandardPaths::writableLocation(QStandardPaths::MoviesLocation),"folder-videos"}};auto*other=new QTreeWidgetItem(side,{"Bookmarks"});other->setFlags(Qt::ItemIsEnabled);other->setFont(0,font);QSet<QString> added;for(auto place:standard){if(place.path.isEmpty()||added.contains(place.path)||(place.path!=trashPath&&!QFileInfo(place.path).isDir()))continue;added.insert(place.path);auto*i=new QTreeWidgetItem(places,{place.label});i->setData(0,Qt::UserRole,place.path);setSidebarIcon(i,place.icon,style()->standardIcon(place.path==trashPath?QStyle::SP_TrashIcon:QStyle::SP_DirIcon));}{QSettings settings("ItsMeSamey","myfm");for(auto p:settings.value("bookmarks").toStringList()){auto*i=new QTreeWidgetItem(other,{QFileInfo(p).fileName()});i->setData(0,Qt::UserRole,p);setSidebarIcon(i,"folder-bookmark");i->setData(0,Qt::UserRole+10,true);}}places->setExpanded(true);other->setExpanded(true);other->setHidden(other->childCount()==0);auto*trashPlace=new QTreeWidgetItem(side,{"Trash"});trashPlace->setData(0,Qt::UserRole,trashPath);setSidebarIcon(trashPlace,"user-trash",style()->standardIcon(QStyle::SP_TrashIcon));auto*deviceRoot=new QTreeWidgetItem(side,{"Devices"});devicesGroup=deviceRoot;deviceRoot->setFlags(Qt::ItemIsEnabled);deviceRoot->setFont(0,font);auto*rootPlace=new QTreeWidgetItem(deviceRoot,{"Root"});rootPlace->setData(0,Qt::UserRole,QStringLiteral("/"));rootPlace->setData(0,Qt::UserRole+2,true);rootPlace->setData(0,Qt::UserRole+13,true);setSidebarIcon(rootPlace,"drive-harddisk-root",style()->standardIcon(QStyle::SP_DriveHDIcon));deviceRoot->setExpanded(true);
 views=new QStackedWidget;grid=new FileGrid;grid->beginFileDrag=[this]{startFileDrag();};grid->cancelPreparation=[this]{cancelArchiveDrag();};grid->setObjectName("fileGrid");grid->setModel(&model);model.mimeRefillRequested=[this]{if(!shuttingDown&&visualExposed&&grid&&grid->isVisible())grid->viewport()->update();};grid->addAction(enter);grid->setEditTriggers(QAbstractItemView::NoEditTriggers);model.renameRequested=[this](QString from,QString to){if(mtpBusy||!stableRows())return;job({"rename-record",from,to},[this,from,to](QByteArray b){recordUndoIdentity(to,from,b);refresh();});};grid->setSelectionMode(QAbstractItemView::ExtendedSelection);grid->setDragEnabled(false);grid->setDropIndicatorShown(false);grid->viewport()->installEventFilter(this);gridDelegate=new GridDelegate(grid);grid->setItemDelegate(gridDelegate);grid->renameLabelHit=[this](const QModelIndex&i,QPoint pt){return stableRows()&&path.startsWith('/')&&model.safe(i.row())&&gridDelegate->filenameHit(grid,i,pt);};grid->beginInlineRename=[this]{operation("rename");};grid->installEventFilter(this);grid->setMouseTracking(true);grid->setViewMode(QListView::IconMode);grid->setFlow(QListView::LeftToRight);grid->setWrapping(true);grid->setResizeMode(QListView::Fixed);grid->setMovement(QListView::Static);grid->setLayoutMode(QListView::Batched);grid->setBatchSize(256);grid->setUniformItemSizes(false);{QSettings settings("ItsMeSamey","myfm");int size=qBound(24,settings.value("iconSize",64).toInt(),160);gestureCurrent.icon=gestureStored.icon=size;grid->setIconSize(QSize(size,size));}grid->setGridSize(QSize());connect(&model,&QAbstractItemModel::modelAboutToBeReset,grid,[this]{grid->cancelRouteGesture();});connect(&model,&QAbstractItemModel::modelReset,grid,[this]{hideHover();gridDelegate->invalidateLayout();queueGridLayout();});connect(&model,&QAbstractItemModel::rowsInserted,grid,[this]{gridDelegate->invalidateLayout();queueGridLayout();});connect(&model,&QAbstractItemModel::rowsRemoved,grid,[this]{hideHover();gridDelegate->invalidateLayout();queueGridLayout();});connect(&model,&QAbstractItemModel::dataChanged,grid,[this](const QModelIndex&first,const QModelIndex&last,const QList<int>&roles){if(first.column()==0&&(roles.isEmpty()||roles.contains(Qt::DisplayRole)||roles.contains(Qt::EditRole))){gridDelegate->invalidateLabels(first.row(),last.row());queueGridLayout();}});grid->setWordWrap(true);grid->setSpacing(0);grid->setTextElideMode(Qt::ElideRight);grid->setSelectionRectVisible(false);{auto*style=new GridStyle;style->setParent(grid);grid->setStyle(style);ThinScrollStyle::install(grid);}grid->setStyleSheet("QListView#fileGrid::item{border:0;border-radius:0;outline:0;}");
 // QListView::setMovement(Static) clears its viewport's WA_AcceptDrops.
 // The native source is custom, but the viewport must still receive the
 // real target events handled by Window::eventFilter.
 grid->setAcceptDrops(true);grid->viewport()->setAcceptDrops(true);views->addWidget(grid);
 hoverInfo=new QLabel(grid->viewport());hoverInfo->setObjectName("hoverInfo");hoverInfo->setTextFormat(Qt::PlainText);hoverInfo->setAttribute(Qt::WA_TransparentForMouseEvents);hoverInfo->setWordWrap(true);hoverInfo->setContentsMargins(6,3,6,3);hoverInfo->setStyleSheet("QLabel#hoverInfo{background:palette(window);color:palette(window-text);border:0;}");hoverInfo->hide();connect(grid,&QAbstractItemView::entered,this,[this](const QModelIndex&i){showHover(i);});connect(grid,&QAbstractItemView::viewportEntered,this,[this]{hideHover();});connect(grid->verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{hideHover();});
 auto*trashList=new SelectionBandTree;list=trashList;trashList->beginFileDrag=[this]{startTrashDrag();};ThinScrollStyle::install(list);list->installEventFilter(this);list->viewport()->installEventFilter(this);list->setObjectName("trashList");list->setAcceptDrops(true);list->viewport()->setAcceptDrops(true);trashModel.setHorizontalHeaderLabels({"Name","Original location","Deleted","Size"});list->setModel(&trashModel);list->setItemDelegate(new TrashDelegate(list));list->addAction(enter);list->setSelectionMode(QAbstractItemView::ExtendedSelection);list->setSelectionBehavior(QAbstractItemView::SelectRows);list->setRootIsDecorated(false);list->setUniformRowHeights(true);list->setIconSize(QSize(20,20));list->setAllColumnsShowFocus(true);list->setAlternatingRowColors(true);list->setSortingEnabled(true);list->sortByColumn(0,Qt::AscendingOrder);list->header()->resizeSection(0,180);list->header()->setSectionResizeMode(1,QHeaderView::Stretch);list->header()->resizeSection(2,155);list->header()->resizeSection(3,90);{QSettings settings("ItsMeSamey","myfm");const int mask=settings.value("trashHiddenColumns",0).toInt()&14;for(int c=1;c<4;++c)list->setColumnHidden(c,mask&(1<<c));list->setColumnHidden(0,false);}
 list->header()->setContextMenuPolicy(Qt::CustomContextMenu);
 connect(list->header(),&QWidget::customContextMenuRequested,this,[this](QPoint p){QMenu menu(this);for(int c=0;c<4;++c){const QStringList icons{"text-plain","folder","view-calendar-day","drive-harddisk"};auto*a=menu.addAction(compactIcon(icons.at(c),style()->standardIcon(QStyle::SP_FileIcon)),trashModel.headerData(c,Qt::Horizontal).toString());a->setIconVisibleInMenu(true);a->setCheckable(true);a->setChecked(!list->isColumnHidden(c));a->setEnabled(c!=0);connect(a,&QAction::toggled,this,[this,c](bool show){if(!c)return;list->setColumnHidden(c,!show);int mask=0;for(int i=1;i<4;++i)if(list->isColumnHidden(i))mask|=1<<i;QSettings settings("ItsMeSamey","myfm");settings.setValue("trashHiddenColumns",mask);});}menu.exec(list->header()->mapToGlobal(p));});
 views->addWidget(list);view=grid;for(auto*v:{static_cast<QAbstractItemView*>(grid),static_cast<QAbstractItemView*>(list)}){connect(v->verticalScrollBar(),&QScrollBar::valueChanged,this,[this]{sessionTimer.start();});connect(v->selectionModel(),&QItemSelectionModel::currentChanged,this,[this]{sessionTimer.start();});}auto*filePane=new QWidget;filePane->setMinimumWidth(PlacesSplitter::fileMinimum);
 // The narrow file pane can clip/elide its contents; a hidden usage/table
 // page must never make the sidebar's legal drag range degenerate.
 filePane->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
 auto*fileLayout=new QVBoxLayout(filePane);fileLayout->setContentsMargins(0,0,0,0);fileLayout->setSpacing(0);fileLayout->addWidget(tabRow);fileLayout->addWidget(views,1);split->addWidget(filePane);split->setCollapsible(0,false);split->setCollapsible(1,false);split->setStretchFactor(0,0);split->setStretchFactor(1,1);split->handle(1)->setCursor(Qt::SplitHCursor);split->handle(1)->setToolTip("Drag to resize sidebar");split->handle(1)->installEventFilter(this);QSettings sidebarSettings("ItsMeSamey","myfm");gestureStored.sidebar=sidebarSettings.value("sidebarWidth",185).toInt();gestureCurrent.sidebar=split->setPreferredWidth(gestureStored.sidebar);
 connect(split,&QSplitter::splitterMoved,this,[this,split](int,int){const int width=split->movedWidth();if(width>=PlacesSplitter::sideMinimum&&width!=gestureCurrent.sidebar){gestureCurrent.sidebar=width;queueGestureSettings();}});status=new QLabel(this);status->hide();
 for(auto*v:{static_cast<QAbstractItemView*>(grid),static_cast<QAbstractItemView*>(list)})connect(v,&QAbstractItemView::doubleClicked,this,&Window::activate);connect(side,&QTreeWidget::itemClicked,this,[this](QTreeWidgetItem*i){activateSidebarEntry(i);});side->setContextMenuPolicy(Qt::CustomContextMenu);connect(side,&QWidget::customContextMenuRequested,this,[this](QPoint p){showSidebarMenu(p);});
 operationTaskPanel=new OperationTaskPanel(&operationTasks,toolbar,[](const QString&name,QStyle::StandardPixmap fallback){return menuIcon(name,fallback);},{},this);
 operationTasks.membershipChanged=[this](bool started){operationMembershipChanged(started);};
 // A deferred close must be discoverable and reversible without opening
 // another confirmation, while all normal task controls remain available.
 keepWindowOpenAction=toolbar->addAction(tr("Closing when tasks finish · Keep open"));
 keepWindowOpenAction->setObjectName("keepWindowOpenAction");
 keepWindowOpenAction->setToolTip(tr("Keep this window open. File operations continue normally."));
 if(auto*button=qobject_cast<QToolButton*>(toolbar->widgetForAction(keepWindowOpenAction)))button->setToolButtonStyle(Qt::ToolButtonTextOnly);
 keepWindowOpenAction->setVisible(false);
 connect(keepWindowOpenAction,&QAction::triggered,this,[this]{setCloseAfterOperations(false);});
 auto*menuButton=new QToolButton;navigationMenu=menuButton;menuButton->setObjectName("mainMenuButton");menuButton->setIcon(compactIcon("view-more",compactIcon("overflow-menu",compactIcon("application-menu"))));menuButton->setToolTip("Menu");menuButton->setPopupMode(QToolButton::InstantPopup);auto*menu=new QMenu(menuButton);menu->setObjectName("mainMenu");menuButton->setMenu(menu);toolbar->addWidget(menuButton);updateChromeMetrics();
 auto shortcut=[this](QString key,auto fn){auto*a=new QAction(this);a->setShortcut(QKeySequence(key));addAction(a);connect(a,&QAction::triggered,this,fn);};
 auto*newFolder=menu->addAction("New Folder…");liveActionIcon(newFolder,"folder-new",QStyle::SP_FileDialogNewFolder);newFolder->setShortcut(QKeySequence("Ctrl+Shift+N"));newFolder->setShortcutContext(Qt::WidgetShortcut);connect(newFolder,&QAction::triggered,this,[this]{operation("mkdir");});shortcut("Ctrl+Shift+N",[this]{if(path.startsWith('/')||path.startsWith("mtp:/"))operation("mkdir");});
 auto*undo=menu->addAction("Undo Last Operation");liveActionIcon(undo,"edit-undo",QStyle::SP_ArrowBack);undo->setShortcut(QKeySequence("Ctrl+Z"));undo->setShortcutContext(Qt::WidgetShortcut);connect(undo,&QAction::triggered,this,[this]{undoLast();});shortcut("Ctrl+Z",[this]{undoLast();});
 auto*renameMenu=menu->addAction("Rename…");liveActionIcon(renameMenu,"edit-rename",QStyle::SP_FileIcon);renameMenu->setShortcut(QKeySequence("F2"));renameMenu->setShortcutContext(Qt::WidgetShortcut);connect(renameMenu,&QAction::triggered,this,[this]{operation("rename");});menu->addSeparator();menu->addAction(h);menu->addSeparator();auto*quitWindow=menu->addAction(tr("Close Window"));quitWindow->setObjectName("closeWindowAction");liveActionIcon(quitWindow,"window-close",QStyle::SP_DialogCloseButton);quitWindow->setShortcut(QKeySequence("Ctrl+Q"));quitWindow->setShortcutContext(Qt::WidgetShortcut);connect(quitWindow,&QAction::triggered,this,[this]{this->close();});shortcut("Ctrl+Q",[this]{this->close();});for(auto*a:menu->actions())if(!a->isSeparator())a->setIconVisibleInMenu(true);
 connect(menu,&QMenu::aboutToShow,this,[this,newFolder,undo,renameMenu,h]{const bool fileMode=!activeUsage(),local=path.startsWith('/'),device=mtpValidDestination(path);const bool selected=view&&view->selectionModel()->hasSelection();const bool renameAllowed=selected&&(local||(device&&mtpSelectionRows(true,false).size()==1));newFolder->setVisible(fileMode);newFolder->setEnabled(fileMode&&(local||device)&&!batchActive&&!mtpBusy);undo->setEnabled(!undoMoves.isEmpty()&&!undoBusy&&!batchActive&&!mtpBusy);renameMenu->setVisible(fileMode&&renameAllowed);renameMenu->setEnabled(fileMode&&renameAllowed&&!batchActive&&!mtpBusy);h->setVisible(fileMode);h->setEnabled(fileMode);});
 for(auto x:QList<QPair<QString,QString>>{{"rename","F2"},{"copy","Ctrl+C"},{"cut","Ctrl+X"},{"paste","Ctrl+V"},{"trash","Delete"}})shortcut(x.second,[=,this]{if(x.first=="paste"||(view&&view->selectionModel()->hasSelection()))operation(x.first);});shortcut("Alt+Return",[this]{if(!stableRows()||activeUsage())return;if(path.startsWith('/')){const auto item=selected();showProperties(item.isEmpty()?path:item);}else if(view)showVirtualProperties(view->currentIndex());});shortcut("Shift+Delete",[this]{if(view&&view->selectionModel()->hasSelection()&&(activeUsage()||path==trashPath||path.startsWith('/')||path.startsWith("mtp:/")))operation("delete");});for(auto*v:{static_cast<QAbstractItemView*>(grid),static_cast<QAbstractItemView*>(list)}){v->setContextMenuPolicy(Qt::CustomContextMenu);connect(v,&QWidget::customContextMenuRequested,this,[this,v](QPoint p){contextMenu(v,p);});}debounce.setSingleShot(true);debounce.setInterval(150);connect(&watcher,&QFileSystemWatcher::directoryChanged,this,[this](const QString&p){directoryChanged(p);});trashIconDelay.setSingleShot(true);trashIconDelay.setInterval(200);connect(&trashIconDelay,&QTimer::timeout,this,[this]{updateTrashIcon();});connect(&trashWatcher,&QFileSystemWatcher::directoryChanged,this,[this](QString){queueTrashIcon();if(path==trashPath||trashBrowsePath(path)){if(visualExposed)debounce.start();else markDirectoryDirty();}});connect(&debounce,&QTimer::timeout,this,[this]{refresh();});usageDelay.setSingleShot(true);usageDelay.setInterval(800);connect(&usageDelay,&QTimer::timeout,this,[this]{devices(false);});deviceDelay.setSingleShot(true);deviceDelay.setInterval(350);connect(&deviceDelay,&QTimer::timeout,this,[this]{devices();queueTrashIcon();});auto*udev=new QProcess(this);deviceMonitor=udev;connect(udev,&QProcess::readyReadStandardOutput,this,[this,udev]{udev->readAllStandardOutput();if(visualExposed)deviceDelay.start();else{devicesDirty=true;detectDevicesDirty=true;trashIconDirty=true;}});udev->start("udevadm",{"monitor","--udev","--subsystem-match=block","--subsystem-match=usb"});themeDelay.setSingleShot(true);themeDelay.setInterval(200);watchThemeConfig();connect(&themeWatcher,&QFileSystemWatcher::fileChanged,this,[this]{queueThemeRefresh();});connect(&themeWatcher,&QFileSystemWatcher::directoryChanged,this,[this]{themeDirectoryChanged();});connect(&themeDelay,&QTimer::timeout,this,[this]{refreshTheme();});devices();queueTrashIcon();auto args=QCoreApplication::arguments();if(args.size()>1&&args[1]=="--usage")openUsage(args.value(2),true,true);else if(args.size()>1&&!args[1].startsWith("--")){explicitStartupRequest=locationRequest+1;navigate(args[1]);}else{QSettings settings("ItsMeSamey","myfm");int count=settings.beginReadArray("tabs");if(count>0){QSignalBlocker block(tabs);tabs->removeTab(0);tabStates.clear();for(int i=0;i<qMin(count,32);++i){settings.setArrayIndex(i);auto p=settings.value("path",QDir::homePath()).toString();if(trashBrowsePath(p))p=trashPath;if(p.startsWith("mtp:/")||(p.startsWith('/')&&!QFileInfo(p).isDir())||(archivePath(p)&&!QFileInfo(archiveOuter(p)).isFile()))p=QDir::homePath();auto h=settings.value("history",QStringList{p}).toStringList();int cursor=qBound(-1,settings.value("pos",0).toInt(),int(h.size())-1);if(h.value(cursor)!=p){const int found=h.lastIndexOf(p);if(found>=0)cursor=found;else{while(h.size()>cursor+1)h.removeLast();h.append(p);cursor=h.size()-1;}}tabStates.append({p,h,cursor,settings.value("scroll",0).toInt(),settings.value("selected").toString()});tabs->addTab(themed(p==trashPath?"user-trash":"folder"),p==trashPath?"Trash":QFileInfo(p).fileName());}settings.endArray();activeTab=qBound(0,settings.value("activeTab",0).toInt(),int(tabStates.size()-1));tabs->setCurrentIndex(activeTab);auto state=tabStates[activeTab];history=state.history;pos=state.pos;restoringTab=true;navigate(state.path,false);}else{settings.endArray();navigate(QDir::homePath());}}}
};
// Exercise the real native QScrollBar, including its drag mapping and
// page hit testing, with the exact app-owned scoped style.
static int thinScrollFixture(QApplication&app){
 QScrollArea area;area.resize(240,180);auto*content=new QWidget;content->resize(2600,2600);area.setWidget(content);ThinScrollStyle::install(&area);area.show();
 auto settle=[&]{QEventLoop loop;QTimer::singleShot(60,&loop,&QEventLoop::quit);loop.exec();};settle();
 auto option=[](QScrollBar*bar){QStyleOptionSlider o;o.initFrom(bar);o.orientation=bar->orientation();o.minimum=bar->minimum();o.maximum=bar->maximum();o.sliderPosition=bar->sliderPosition();o.sliderValue=bar->value();o.pageStep=bar->pageStep();o.singleStep=bar->singleStep();o.upsideDown=bar->invertedAppearance();o.subControls=QStyle::SC_All;return o;};
 auto rect=[&](QScrollBar*bar,QStyle::SubControl sc){auto o=option(bar);return bar->style()->subControlRect(QStyle::CC_ScrollBar,&o,sc,bar);};
 auto mouse=[](QScrollBar*bar,QEvent::Type type,QPoint pos,Qt::MouseButton button,Qt::MouseButtons buttons){QMouseEvent event(type,QPointF(pos),QPointF(bar->mapToGlobal(pos)),button,buttons,Qt::NoModifier);QApplication::sendEvent(bar,&event);};
 auto drag=[&](QScrollBar*bar,bool reverse){bar->setValue(bar->minimum());auto thumb=rect(bar,QStyle::SC_ScrollBarSlider),track=rect(bar,QStyle::SC_ScrollBarGroove);auto start=thumb.center();auto end=start;
  if(bar->orientation()==Qt::Vertical)end.setY((reverse?track.top():track.bottom()-thumb.height()+1)+(start.y()-thumb.top()));
  else end.setX((reverse?track.left():track.right()-thumb.width()+1)+(start.x()-thumb.left()));
  mouse(bar,QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);mouse(bar,QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);mouse(bar,QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton);return bar->value()>=bar->maximum()-bar->singleStep()&&!bar->isSliderDown();};
 auto*v=area.verticalScrollBar(),*h=area.horizontalScrollBar();
 if(!v->isVisible()||!h->isVisible()||v->width()!=ThinScrollStyle::extent||h->height()!=ThinScrollStyle::extent||!drag(v,false)||!drag(h,false))return 246;
 h->setLayoutDirection(Qt::RightToLeft);if(!drag(h,true))return 247;h->setInvertedAppearance(true);if(!drag(h,false))return 248;h->setInvertedAppearance(false);h->setLayoutDirection(Qt::LeftToRight);
 v->setValue(v->minimum());auto below=rect(v,QStyle::SC_ScrollBarAddPage).center();mouse(v,QEvent::MouseButtonPress,below,Qt::LeftButton,Qt::LeftButton);mouse(v,QEvent::MouseButtonRelease,below,Qt::LeftButton,Qt::NoButton);if(v->value()<=v->minimum())return 249;
 QKeyEvent key(QEvent::KeyPress,Qt::Key_End,Qt::NoModifier);QApplication::sendEvent(v,&key);if(v->value()!=v->maximum())return 250;
 v->setValue(v->minimum());QWheelEvent wheel(QPointF(3,30),QPointF(v->mapToGlobal(QPoint(3,30))),QPoint(),QPoint(0,-120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);QApplication::sendEvent(v,&wheel);if(v->value()<=v->minimum())return 251;
 const auto viewport=area.viewport()->size();const auto original=app.palette();
 for(int mode:{0,1,2}){const bool dark=mode==1;auto palette=original;if(mode){palette.setColor(QPalette::Base,dark?QColor(25,25,25):QColor(234,234,234));palette.setColor(QPalette::Mid,dark?QColor(85,85,85):QColor(145,145,145));palette.setColor(QPalette::Midlight,dark?QColor(120,120,120):QColor(180,180,180));palette.setColor(QPalette::Text,dark?QColor(235,235,235):QColor(25,25,25));palette.setColor(QPalette::WindowText,palette.color(QPalette::Text));palette.setColor(QPalette::HighlightedText,dark?QColor(25,25,25):QColor(235,235,235));app.setPalette(palette);}v->setValue(v->maximum()/2);settle();
  const auto thumb=rect(v,QStyle::SC_ScrollBarSlider);const auto pix=v->grab();const auto image=pix.toImage();const auto dpr=pix.devicePixelRatio();auto at=[&](int x,int y){return image.pixelColor(qBound(0,qRound((x+.25)*dpr),image.width()-1),qBound(0,qRound((y+.25)*dpr),image.height()-1));};
  auto left=at(thumb.left(),thumb.center().y()),right=at(thumb.right(),thumb.center().y()),track=at(3,0);
  const auto luminance=[](QColor c){const auto linear=[](double x){return x<=.04045?x/12.92:std::pow((x+.055)/1.055,2.4);};return .2126*linear(c.redF())+.7152*linear(c.greenF())+.0722*linear(c.blueF());};const auto contrast=[&](QColor a,QColor b){const auto x=luminance(a),y=luminance(b);return (qMax(x,y)+.05)/(qMin(x,y)+.05);};if(left==right||qMin(contrast(left,track),contrast(right,track))<2.95||track!=area.palette().color(QPalette::Base)||area.viewport()->size()!=viewport||v->width()!=6){fprintf(stderr,"THIN_SCROLL palette mismatch %s/%s track=%s expected=%s size=%dx%d\n",qPrintable(left.name()),qPrintable(right.name()),qPrintable(track.name()),qPrintable(area.palette().color(QPalette::Base).name()),area.viewport()->width(),area.viewport()->height());return 252;}
  fprintf(stderr,"THIN_SCROLL palette=%s dpr=%.2f vertical=%d horizontal=%d thumb=%d cross=%s/%s contrast=%.3f/%.3f\n",mode==0?"native":dark?"dark":"light",double(dpr),v->width(),h->height(),thumb.height(),qPrintable(left.name()),qPrintable(right.name()),contrast(left,track),contrast(right,track));}
 app.setPalette(original);area.resize(64,48);settle();if(v->width()!=6||h->height()!=6)return 253;
 fprintf(stderr,"THIN_SCROLL PASS actual native drag horizontal/vertical/RTL/inverted, page, keyboard, wheel, palette and constant extent\n");return 0;
}
// Standalone synthetic receiving process for the private X11 drag fixture.
// Read the local files after the drop returns to exercise export lease life.
class DragTestReceiver final : public QWidget {
    QString result;
protected:
    void dragEnterEvent(QDragEnterEvent*event) override {
        if(event->mimeData()->hasUrls()&&event->possibleActions().testFlag(Qt::CopyAction)){
            event->setDropAction(Qt::CopyAction);event->accept();
        }
    }
    void dropEvent(QDropEvent*event) override {
        const auto urls=event->mimeData()->urls();
        if(!event->possibleActions().testFlag(Qt::CopyAction)||urls.isEmpty())return;
        event->setDropAction(Qt::CopyAction);event->accept();
        QTimer::singleShot(250,this,[this,urls]{
            QJsonArray resultItems;
            for(auto url:urls){
                if(!url.isLocalFile()){qApp->exit(81);return;}
                auto path=url.toLocalFile();QFileInfo info(path);
                QJsonObject item{{"path",path},{"name",info.fileName()},{"directory",info.isDir()}};
                const auto content=info.isDir()?QDir(path).filePath("inside.txt"):path;
                QFile f(content);if(!f.open(QIODevice::ReadOnly)){qApp->exit(82);return;}
                item["content"]=QString::fromUtf8(f.read(4096));resultItems.append(item);
            }
            QSaveFile f(result);if(!f.open(QIODevice::WriteOnly)||f.write(QJsonDocument(resultItems).toJson())<0||!f.commit()){qApp->exit(83);return;}
            qApp->exit(0);
        });
    }
public:
    explicit DragTestReceiver(QString output):result(std::move(output)){setAcceptDrops(true);setWindowTitle("MyFM private drag receiver");}
};
static int dragReceiverFixture(QApplication&app){
    if(qEnvironmentVariable("MYFM_PRIVATE_DRAG_TEST")!="1"||app.platformName()!="xcb")return 84;
    DragTestReceiver receiver(app.arguments().value(2));receiver.setGeometry(1100,60,380,600);receiver.show();
    QTimer::singleShot(100,&receiver,[&]{
        QFile f(app.arguments().value(3));if(!f.open(QIODevice::WriteOnly)){app.exit(85);return;}
        const auto center=receiver.mapToGlobal(receiver.rect().center());
        f.write(QByteArray::number(center.x())+" "+QByteArray::number(center.y()));
    });
    QTimer::singleShot(20000,&app,[&]{app.exit(86);});
    return app.exec();
}
#include "menu_geometry_fixture.hpp"
static int gridGestureFixture(QApplication&app){
 FileGrid grid;QStandardItemModel model;
 for(int i=0;i<4;++i)model.appendRow(new QStandardItem(QString("Item %1").arg(i)));
 grid.setModel(&model);grid.setViewMode(QListView::IconMode);grid.setMovement(QListView::Static);grid.setGridSize(QSize(94,74));
 grid.setSelectionMode(QAbstractItemView::ExtendedSelection);grid.setDragEnabled(false);grid.setSelectionRectVisible(false);
 auto*style=new GridStyle;style->setParent(&grid);grid.setStyle(style);grid.resize(400,300);grid.show();app.processEvents();
 int drags=0;grid.beginFileDrag=[&]{++drags;};
 auto send=[&](QEvent::Type type,QPoint pt,Qt::MouseButton button,Qt::MouseButtons buttons,Qt::KeyboardModifiers mods=Qt::NoModifier){
  QMouseEvent ev(type,pt,grid.viewport()->mapToGlobal(pt),button,buttons,mods);QApplication::sendEvent(grid.viewport(),&ev);app.processEvents();
 };
 auto row=model.index(0,0);auto point=grid.visualRect(row).center();const QPoint far=point+QPoint(30,30);
 if(!row.isValid()||!grid.indexAt(point).isValid())return 80;
 grid.selectionModel()->setCurrentIndex(row,QItemSelectionModel::ClearAndSelect);
 send(QEvent::MouseButtonPress,point,Qt::LeftButton,Qt::LeftButton,Qt::ControlModifier);
 send(QEvent::MouseMove,far,Qt::NoButton,Qt::LeftButton,Qt::ControlModifier);
 send(QEvent::MouseButtonRelease,far,Qt::LeftButton,Qt::NoButton,Qt::ControlModifier);if(drags)return 81;
 send(QEvent::MouseButtonPress,point,Qt::LeftButton,Qt::LeftButton,Qt::ShiftModifier);
 send(QEvent::MouseMove,far,Qt::NoButton,Qt::LeftButton,Qt::ShiftModifier);
 send(QEvent::MouseButtonRelease,far,Qt::LeftButton,Qt::NoButton,Qt::ShiftModifier);if(drags)return 82;
 send(QEvent::MouseButtonPress,point,Qt::LeftButton,Qt::LeftButton);
 send(QEvent::MouseMove,far,Qt::NoButton,Qt::LeftButton);
 send(QEvent::MouseButtonRelease,far,Qt::LeftButton,Qt::NoButton);if(drags!=1)return 83;
 send(QEvent::MouseButtonPress,point,Qt::LeftButton,Qt::LeftButton);grid.cancelRouteGesture();
 send(QEvent::MouseMove,far,Qt::NoButton,Qt::LeftButton);send(QEvent::MouseButtonRelease,far,Qt::LeftButton,Qt::NoButton);if(drags!=1)return 84;
 // Paint a real blank-space rectangular selection, not an isolated style call.
 grid.selectionModel()->clearSelection();grid.setCurrentIndex(QModelIndex());app.processEvents();
 const QPoint blank(grid.viewport()->width()-8,grid.viewport()->height()-8),end(3,3),sample(50,grid.viewport()->height()-30);
 if(grid.indexAt(blank).isValid()||grid.indexAt(sample).isValid())return 85;
 auto palette=grid.palette();palette.setColor(QPalette::Highlight,QColor(210,30,155));grid.setPalette(palette);app.processEvents();
 auto before=grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF());
 const QPoint emptyEnd(3,grid.viewport()->height()-50);
 if(grid.indexAt(emptyEnd).isValid())return 87;
 send(QEvent::MouseButtonPress,blank,Qt::LeftButton,Qt::LeftButton);
 send(QEvent::MouseMove,blank-QPoint(1,1),Qt::NoButton,Qt::LeftButton);
 if(grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF())!=before)return 88;
 send(QEvent::MouseMove,emptyEnd,Qt::NoButton,Qt::LeftButton);
 if(grid.selectionModel()->hasSelection()||grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF())==before)return 89;
 send(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);
 if(!grid.selectionModel()->hasSelection())return 90;
 send(QEvent::MouseMove,emptyEnd,Qt::NoButton,Qt::LeftButton);
 if(grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF())==before)return 91;
 send(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);
 auto during=grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF());
 const bool selected=grid.selectionModel()->hasSelection();
 send(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton);
 auto after=grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF());
 if(!selected||during==before||after!=before||drags!=1)return 86;
 send(QEvent::MouseButtonPress,blank,Qt::LeftButton,Qt::LeftButton);send(QEvent::MouseMove,emptyEnd,Qt::NoButton,Qt::LeftButton);
 QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(&grid,&escape);app.processEvents();
 if(grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF())!=before)return 92;
 send(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);send(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton);
 if(grid.viewport()->grab().toImage().pixelColor(sample*grid.devicePixelRatioF())!=before||drags!=1)return 93;
 // The usage tree has no outbound-file callback. Cancellation must still
 // suppress the rest of the physical press, not just the rectangle paint.
 QStandardItemModel usageModel;for(int i=0;i<3;++i)usageModel.appendRow(new QStandardItem(QString("Usage %1").arg(i)));
 SelectionBandTree usage;usage.setModel(&usageModel);usage.setSelectionMode(QAbstractItemView::ExtendedSelection);usage.setSelectionBehavior(QAbstractItemView::SelectRows);usage.resize(400,300);usage.show();app.processEvents();
 auto*uv=usage.viewport();const auto ur=usage.visualRect(usageModel.index(0,0));
 const QPoint us(uv->width()-12,uv->height()-8),ue(12,uv->height()-50),ux(40,uv->height()-30),uh=ur.center();
 if(usage.indexAt(us).isValid()||usage.indexAt(ue).isValid()||!usage.indexAt(uh).isValid())return 94;
 auto sendUsage=[&](QEvent::Type type,QPoint pt,Qt::MouseButton button,Qt::MouseButtons buttons){QMouseEvent e(type,pt,uv->mapToGlobal(pt),button,buttons,Qt::NoModifier);QApplication::sendEvent(uv,&e);app.processEvents();};
 auto usagePixel=[&]{const auto pix=uv->grab();return pix.toImage().pixelColor(qRound(ux.x()*pix.devicePixelRatio()),qRound(ux.y()*pix.devicePixelRatio()));};
 const auto usageBefore=usagePixel();
 sendUsage(QEvent::MouseButtonPress,us,Qt::LeftButton,Qt::LeftButton);sendUsage(QEvent::MouseMove,ue,Qt::NoButton,Qt::LeftButton);
 if(usage.selectionModel()->hasSelection()||usagePixel()==usageBefore)return 95;
 QKeyEvent usageEscape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(&usage,&usageEscape);app.processEvents();
 if(usagePixel()!=usageBefore)return 96;
 sendUsage(QEvent::MouseMove,uh,Qt::NoButton,Qt::LeftButton);sendUsage(QEvent::MouseButtonRelease,uh,Qt::LeftButton,Qt::NoButton);
 if(usage.selectionModel()->hasSelection()||usagePixel()!=usageBefore)return 97;
 sendUsage(QEvent::MouseButtonPress,us,Qt::LeftButton,Qt::LeftButton);sendUsage(QEvent::MouseMove,uh,Qt::NoButton,Qt::LeftButton);sendUsage(QEvent::MouseButtonRelease,uh,Qt::LeftButton,Qt::NoButton);
 if(!usage.selectionModel()->hasSelection()||usagePixel()!=usageBefore)return 98;
 // Real native edge selection must register Qt's autoscroll timer. Inspect
 // the dispatcher synchronously rather than racing a 50 ms timer or sleeping.
 auto edgeCancellation=[&](QAbstractItemView&edgeView){
  auto*bar=edgeView.verticalScrollBar();bar->setValue(0);app.processEvents();
  if(bar->maximum()<=0)return false;
  auto*vp=edgeView.viewport();
  const QPoint first=edgeView.visualRect(edgeView.model()->index(0,0)).center();
  const QPoint edge(first.x(),vp->height()-1);
  if(!vp->rect().contains(first)||!edgeView.indexAt(first).isValid())return false;
  auto timers=[&]{QSet<int> ids;for(const auto&t:QAbstractEventDispatcher::instance()->registeredTimers(&edgeView))ids.insert(t.timerId);return ids;};
  auto mouse=[&](QEvent::Type type,QPoint pt,Qt::MouseButton button,Qt::MouseButtons buttons){
   QMouseEvent e(type,pt,vp->mapToGlobal(pt),button,buttons,Qt::ControlModifier);QApplication::sendEvent(vp,&e);
  };
  mouse(QEvent::MouseButtonPress,first,Qt::LeftButton,Qt::LeftButton);
  const auto prior=timers();
  mouse(QEvent::MouseMove,edge,Qt::NoButton,Qt::LeftButton);
  const auto active=timers()-prior;if(active.isEmpty())return false;
  const int beforeCancel=bar->value();
  QKeyEvent cancel(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(&edgeView,&cancel);
  if(!(timers()&active).isEmpty())return false;
  mouse(QEvent::MouseMove,edge,Qt::NoButton,Qt::LeftButton);
  mouse(QEvent::MouseButtonRelease,edge,Qt::LeftButton,Qt::NoButton);
  if(!(timers()&active).isEmpty()||bar->value()!=beforeCancel)return false;
  return true;
 };
 for(int i=4;i<100;++i)model.appendRow(new QStandardItem(QString("Edge %1").arg(i)));
 grid.show();app.processEvents();if(!edgeCancellation(grid))return 99;
 for(int i=3;i<100;++i)usageModel.appendRow(new QStandardItem(QString("Edge %1").arg(i)));
 usage.show();app.processEvents();if(!edgeCancellation(usage))return 100;
 fprintf(stderr,"GRID_GESTURE PASS native palette band, blank/intersect/leave, Escape, callback-free tree cancellation/recovery, native edge autoscroll timer cancellation, modifier selection not drag, admitted drag and stale route cancellation\n");return 0;
}
static int propertiesDraftFixture(QApplication&app){
 // No filesystem mutation/elevation: simulate backend receipts while testing
 // actual native controls, modal confirmation and draft ownership.
 QJsonObject data{{"kind","File"},{"size","9"},{"allocated","4096"},{"uid","1000"},{"gid","100"},{"owner","Fixture owner"},{"group","Fixture group"},{"groups",QJsonArray{QJsonObject{{"id","100"},{"name","Fixture group"}},QJsonObject{{"id","200"},{"name","Alternate group"}}}},{"mode","0640"},{"dev","1"},{"ino","2"},{"links","2"},{"editable",true},{"owner_editable",true}};
 FilePropertiesDialog d("/nonexistent/private-permission-fixture.txt",data,nullptr);d.setAttribute(Qt::WA_DeleteOnClose,false);d.show();app.processEvents();
 auto*tabs=d.findChild<QTabWidget*>("propertiesTabs");auto*mode=d.findChild<QLineEdit*>("permissionOctal");auto*group=d.findChild<QComboBox*>("propertyGroup");auto*uid=d.findChild<QLineEdit*>("ownerId");auto*apply=d.findChild<QPushButton*>("applyPermissions");auto*setGroup=d.findChild<QPushButton*>("changePropertyGroup");auto*setOwner=d.findChild<QPushButton*>("changePropertyOwner");auto*reset=d.findChild<QPushButton*>("resetOwnership");auto*advanced=d.findChild<QToolButton*>("advancedPermissions");auto*problem=d.findChild<QLabel*>("propertiesProblem");auto*scope=d.findChild<QLabel*>("permissionScope");
 if(!tabs||!mode||!group||!uid||!apply||!setGroup||!setOwner||!reset||!advanced||!problem||!scope)return 60;
 tabs->setCurrentIndex(1);advanced->setChecked(true);app.processEvents();if(!scope->text().contains("every name sharing this inode"))return 61;
 int changes=0;QString lastField,lastValue;d.change=[&](QString field,QString value,QJsonObject expected){++changes;lastField=field;lastValue=value;if(expected!=data){fprintf(stderr,"PROPERTIES_DRAFTS snapshot mismatch during %s, expected %lld vs actual %lld fields\n",qPrintable(field),static_cast<long long>(data.size()),static_cast<long long>(expected.size()));abort();}if(field=="mode")data.insert("mode","0640");else if(field=="group"){data.insert("gid",value);if(data["mode"].toString()=="2640")data.insert("mode","0640");}else if(field=="owner")data.insert("uid",value);d.setSnapshot(data);};
 group->setCurrentIndex(group->findData("200"));uid->setText("1001");mode->setText("2640");
 QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QApplication::sendEvent(mode,&enter);app.processEvents();if(changes||!d.isVisible())return 62;
 apply->click();if(changes!=1||lastField!="mode"||lastValue!="2640"||mode->text()!="0640"||!problem->text().contains("filesystem applied 0640")||group->currentData().toString()!="200"||uid->text()!="1001")return 63;
 mode->setText("0750");setGroup->click();if(changes!=2||lastField!="group"||lastValue!="200"||mode->text()!="0750"||uid->text()!="1001")return 64;
 reset->click();if(uid->text()!="1000"||group->currentData().toString()!="200"||mode->text()!="0750"||changes!=2)return 65;
 uid->setText("1001");setOwner->click();app.processEvents();auto*confirm=d.findChild<QMessageBox*>("confirmPropertyOwner");if(!confirm||uid->isEnabled()||!confirm->text().contains("UID 1001")||!confirm->text().contains("hard link"))return 66;
 uid->setText("1002");confirm->button(QMessageBox::Yes)->click();app.processEvents();if(changes!=2||!problem->text().contains("changed while confirming"))return 67;
 uid->setText("1001");setOwner->click();app.processEvents();confirm=nullptr;for(auto*box:d.findChildren<QMessageBox*>("confirmPropertyOwner"))if(box->isVisible())confirm=box;
 if(!confirm)return 68;confirm->button(QMessageBox::Yes)->click();app.processEvents();if(changes!=3||lastField!="owner"||lastValue!="1001"||mode->text()!="0750"||uid->text()!="1001")return 69;
 d.findChild<QPushButton*>("resetPermissions")->click();data.insert("mode","2640");d.setSnapshot(data);mode->setText("2750");group->setCurrentIndex(group->findData("100"));setGroup->click();
 auto*acl=d.findChild<QLabel*>("permissionAccessHelp");if(changes!=4||mode->text()!="0750"||!problem->text().contains("Unedited special mode bits")||!acl||!acl->text().contains("ACL mask"))return 70;
 fprintf(stderr,"PROPERTIES_DRAFTS PASS latest actual mode, independent drafts/reset, hard links, explicit Enter and captured owner confirmation\n");return 0;
}
// Pure planner regression: no worker, filesystem path access or process I/O.
static int usageClosingReplayFixture(){
 UsageClosingReplay replay;
 auto subscription=[](quint64 id,quint64 request,bool force){return QJsonObject{{"op","subscribe"},{"version",1},{"id",QJsonValue(qint64(id))},{"request",QJsonValue(qint64(request))},{"path",QString("/synthetic/%1/%2").arg(id).arg(request)},{"force",force},{"cross_mounts",false}};};
 auto action=[](quint64 id,quint64 request,const QString&op){return QJsonObject{{"op",op},{"id",QJsonValue(qint64(id))},{"request",QJsonValue(qint64(request))}};};
 // Beyond the old 256-command cap: only the last route/force and mode
 // survive. Old-request commands cannot mutate the new admission.
 for(quint64 request=1;request<=400;++request)if(!replay.add(subscription(1,request,request==400))||!replay.add(action(1,request,"pause")))return 524;
 if(!replay.add(action(1,399,"stop"))||!replay.add(action(1,400,"resume"))||!replay.add(action(1,400,"stop")))return 525;
 if(!replay.add(action(1,399,"unsubscribe"))||!replay.add(subscription(2,1,false))||!replay.add(action(2,1,"unsubscribe")))return 526;
 if(!replay.add(subscription(3,1,true))||!replay.add(action(3,1,"pause"))||!replay.add(subscription(3,2,false)))return 527;
 auto summary=subscription(7,2,true);summary.insert("summary_only",true);summary.insert("expected_dev",QStringLiteral("18446744073709551610"));summary.insert("expected_ino",QStringLiteral("9007199254740993"));summary.insert("cross_mounts",true);
 if(!replay.add(subscription(4,1,true))||!replay.add(QJsonObject{{"op","invalidate"},{"path","/synthetic"}})||!replay.add(subscription(5,1,true))||!replay.add(action(5,1,"pause"))||!replay.add(subscription(6,1,false))||!replay.add(action(6,1,"stop"))||!replay.add(action(6,1,"resume"))||!replay.add(subscription(7,1,false))||!replay.add(summary))return 528;
 QVector<QJsonObject> sent;replay.replay([](quint64 id,quint64 request){return (id==1&&request==400)||(id==3&&request==2)||((id==5||id==6)&&request==1)||(id==7&&request==2);},[&](const QJsonObject&o){sent.append(o);});
 if(!replay.isEmpty()||sent.size()!=8||sent[0]!=subscription(1,400,true)||sent[1]!=action(1,400,"stop")||sent[2]!=subscription(3,2,false)||sent[3]!=subscription(5,1,true)||sent[4]!=action(5,1,"pause")||sent[5]!=subscription(6,1,false)||sent[6]!=action(6,1,"resume")||sent[7]!=summary)return 529;
 for(int id=1;id<=UsageClosingReplay::limit;++id)if(!replay.add(subscription(id,1,false)))return 530;
 if(replay.add(subscription(65,1,false))||!replay.add(action(64,1,"unsubscribe"))||!replay.add(subscription(65,1,true)))return 531;
 sent.clear();replay.replay([](quint64,quint64){return true;},[&](const QJsonObject&o){sent.append(o);});
 if(sent.size()!=UsageClosingReplay::limit||sent.last()!=subscription(65,1,true)||!replay.isEmpty())return 532;
 fprintf(stderr,"USAGE_CLOSING_REPLAY PASS latest request and mode, detached/stale observer fencing, bounded overflow and capacity recovery\n");return 0;
}
int main(int argc,char**argv){if(argc==2&&QByteArray(argv[1])=="--version"){puts("myfm 0.1.0");return 0;}QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);QApplication app(argc,argv);if(app.arguments().contains("--usage-closing-replay-test"))return usageClosingReplayFixture();app.setStyle(new SharpMenuStyle(QStyleFactory::create(app.style()->objectName())));if(app.arguments().contains("--local-launch-test"))return localLaunchFixture(app.arguments().value(2));if(app.arguments().contains("--local-launch-ui-test")&&!localLaunchFixtureRoot(app.arguments().value(1)))return 209;if(app.arguments().contains("--menu-geometry-test"))return menuGeometryFixture(app);if(app.arguments().contains("--properties-drafts-test"))return propertiesDraftFixture(app);if(app.arguments().contains("--grid-gesture-test"))return gridGestureFixture(app);if(app.arguments().contains("--large-grid-layout-test"))return largeGridLayoutFixture(app,app.arguments().last().toInt());if(app.arguments().contains("--secondary-dialog-test"))return secondaryDialogFixture(app.arguments().value(2));QImageReader::setAllocationLimit(64);app.setApplicationName("myfm");if(app.arguments().contains("--drag-receiver-test"))return dragReceiverFixture(app);if(app.arguments().contains("--model-pref-race-test"))return modelPreferenceRaceFixture(app);if(app.arguments().contains("--model-mime-test"))return modelMimeFixture(app);const auto launchArgs=app.arguments();bool testLaunch=false;for(const auto&arg:launchArgs)if(arg.endsWith("-test")||arg=="--self-test")testLaunch=true;if(!testLaunch&&launchArgs.value(1)=="--usage"&&UsageIpc::forward(launchArgs.value(2)))return 0;const auto nativeIconTheme=QIcon::themeName();QImage nativeIconProbe;
if(app.arguments().contains("--icon-theme-test")&&qEnvironmentVariable("MYFM_PRIVATE_ICON_TEST")=="1")
 nativeIconProbe=compactIcon("go-home").pixmap(20,20).toImage();
applySystemTheme();app.setStyleSheet("QDialog,QMainWindow{background:palette(window);color:palette(window-text);} QPushButton{background:palette(button);color:palette(button-text);border:1px solid palette(mid);border-radius:0;padding:3px 8px;} QPushButton:hover{background:palette(midlight);} QPushButton:disabled{color:palette(placeholder-text);} QPlainTextEdit,QTextEdit,QListWidget{background:palette(base);color:palette(text);border:1px solid palette(mid);border-radius:0;} QProgressBar{border:1px solid palette(mid);border-radius:0;text-align:center;} QProgressBar::chunk{background:palette(highlight);border-radius:0;}  QTabBar::tab{background:transparent;border:0;border-bottom:2px solid transparent;padding:3px 8px;margin-right:2px;border-radius:0;} QTabBar::tab:selected{border-bottom-color:palette(highlight);} QTabBar::tab:hover:!selected{background:palette(alternate-base);} QTabBar::tab:disabled{color:palette(placeholder-text);} QToolBar{spacing:2px;padding:2px;border:0;border-bottom:1px solid palette(mid);} QWidget#breadcrumbs{background:palette(base);border-radius:0;} QWidget#breadcrumbs QToolButton{padding:2px 6px;border:0;background:transparent;} QWidget#breadcrumbs QToolButton:hover{background:transparent;} QToolButton{padding:2px 4px;border-radius:0;} QToolButton:hover{background:palette(midlight);} QLineEdit{padding:3px;border:1px solid palette(mid);border-radius:0;} QTreeView,QListView{border:0;outline:0;} QListView::item{border-radius:0;padding:0;} QListView::indicator{border:0;} QTreeView::item{padding:1px 2px;} QTreeView#trashList::item{padding:1px 2px;margin:0;border:0;} QTreeWidget#placesSidebar{padding:0;border:0;} QTreeWidget#placesSidebar::item{padding:0;margin:0;border:0;} QTreeWidget#placesSidebar::branch{background:transparent;image:none;border:0;} QHeaderView::section{padding:3px;border:0;border-bottom:1px solid palette(mid);background:palette(window);} QSplitter::handle{background:palette(window);} QSplitter::handle:horizontal{width:6px;} QSplitter::handle:hover{background:palette(midlight);} QScrollArea{border:0;} QStatusBar{border-top:1px solid palette(midlight);}");refreshTooltipPalette();QStringList filenameFixtures;
if(app.arguments().contains("--thin-scroll-test"))return thinScrollFixture(app);
if(app.arguments().contains("--filename-test")){
 auto dir=QDir(app.arguments().value(1)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 if(!dir.startsWith(scratch+"/"))return 19;
 for(auto name:QStringList{QString(240,'i')+".txt",QString(220,'W')+".txt"}){
  auto full=QDir(dir).filePath(name);
  QFile file(full);
  if(!file.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 20;
  file.write("label test");
  filenameFixtures.append(full);
 }
}
QString inlineSource,inlineTarget;
if(app.arguments().contains("--rename-ui-test")){
 auto dir=QDir(app.arguments().value(1)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 if(!dir.startsWith(scratch+"/"))return 12;
 auto id=QString::number(QCoreApplication::applicationPid());
 inlineSource=QDir(dir).filePath("myfm-inline-"+id+".txt");
 inlineTarget=QDir(dir).filePath("myfm-inline-"+id+"-done.txt");
 QFile file(inlineSource);
 if(!file.open(QIODevice::WriteOnly|QIODevice::NewOnly))return 13;
 file.write("inline rename acceptance");
}
if(app.arguments().contains("--mtp-rw-ui-test")||app.arguments().contains("--mtp-tree-ui-test")||app.arguments().contains("--mtp-nav-ui-test")||app.arguments().contains("--mtp-clipboard-routing-test")||app.arguments().contains("--mtp-fail-nav-ui-test")||app.arguments().contains("--mtp-cut-retention-ui-test")||app.arguments().contains("--mtp-read-retry-ui-test")||app.arguments().contains("--mtp-cooperative-owner-test")){
 const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
 const auto scratch=QDir(qEnvironmentVariable("MYFM_MTP_RW_TEST_DIR")).canonicalPath();
 QFile mock(root+"/target/release/myfm-core");
 // Reject a real installed worker before constructing the Window, which
 // immediately starts device enumeration. The fixture uses a script.
 if(root.isEmpty()||scratch.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(root+"/lib/myfm/myfm-core").exists()||QFileInfo(mock.fileName()).canonicalFilePath()!=mock.fileName()||!mock.open(QIODevice::ReadOnly)||mock.read(2)!="#!")return 320;
}
if(app.arguments().contains("--dnd-points-test")){
 const auto root=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
 const auto fixture=QDir(qEnvironmentVariable("MYFM_PRIVATE_DND_ROOT")).canonicalPath();
 const auto plan=QJsonDocument::fromJson(qgetenv("MYFM_PRIVATE_DND_PLAN")).object();
 QFile mock(root+"/target/release/myfm-core");
 if(qEnvironmentVariable("MYFM_PRIVATE_DRAG_TEST")!="1"||fixture.isEmpty()||root.isEmpty()||!root.startsWith(fixture+"/")||
    QFileInfo(root+"/lib/myfm/myfm-core").exists()||QFileInfo(mock.fileName()).canonicalFilePath()!=mock.fileName()||
    !mock.open(QIODevice::ReadOnly)||mock.read(2)!="#!"||!QFileInfo(plan["ready"].toString()).absolutePath().startsWith(fixture+"/"))return 91;
}
const bool closePendingTest=app.arguments().contains("--close-pending-operations-test");
if(closePendingTest&&(qEnvironmentVariable("MYFM_PRIVATE_CLOSE_PENDING_TEST")!="1"||app.platformName()!="offscreen"))return 210;
Window w;
if(closePendingTest){app.setQuitOnLastWindowClosed(false);w.show();return w.closePendingFixture();}
if(app.arguments().contains("--external-drag-ui-test")){
 if(qEnvironmentVariable("MYFM_PRIVATE_DRAG_TEST")!="1"||app.platformName()!="xcb")return 87;
 w.setGeometry(0,0,1000,750);
}
std::unique_ptr<UsageIpc> usageIpc;if(!testLaunch||app.arguments().contains("--usage-ipc-test"))usageIpc=std::make_unique<UsageIpc>([&w](QString p){w.openUsage(p,true);w.show();w.raise();w.activateWindow();},&w);w.show();
if(app.arguments().contains("--session-fallback-test"))return w.sessionFallbackFixture();
if(app.arguments().contains("--system-palette-test"))QTimer::singleShot(400,&w,[&]{
 const auto root=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath(),scratch=QDir(qEnvironmentVariable("MYFM_PRIVATE_SYSTEM_PALETTE")).canonicalPath();
 const auto config=kdeIconConfigPath();
 if(root.isEmpty()||!scratch.startsWith(root+"/")||QFileInfo(config).absolutePath()!=scratch+"/config"||!SystemPalette::needsKdeFallback()){app.exit(250);return;}
 auto*grid=w.findChild<QListView*>("fileGrid");auto*side=w.findChild<QTreeWidget*>("placesSidebar");
 if(!grid||!side){app.exit(251);return;}
 const auto verify=[&](bool dark){
  const auto p=qApp->palette();const auto window=dark?QColor(29,32,35):QColor(228,231,233),base=dark?QColor(18,20,22):QColor(246,248,250),ink=dark?QColor(243,241,239):QColor(26,29,31);
  const QString expected=dark?"breeze-dark":"breeze";bool icon=true;
  if(QFileInfo("/usr/share/icons/"+expected+"/index.theme").isFile())icon=QIcon::themeName()==expected;
  const bool ok=p.color(QPalette::Window)==window&&p.color(QPalette::WindowText)==ink&&p.color(QPalette::Base)==base&&grid->palette().color(QPalette::Base)==base&&side->palette().color(QPalette::Text)==ink&&side->viewport()->palette().color(QPalette::Text)==ink&&icon;
  if(!ok)fprintf(stderr,"SYSTEM_PALETTE mismatch dark=%d window=%s/%s text=%s/%s base=%s/%s grid=%s sidebar=%s viewport=%s icon=%s/%s expectedIconAvailable=%d\n",
   int(dark),qPrintable(p.color(QPalette::Window).name()),qPrintable(window.name()),qPrintable(p.color(QPalette::WindowText).name()),qPrintable(ink.name()),
   qPrintable(p.color(QPalette::Base).name()),qPrintable(base.name()),qPrintable(grid->palette().color(QPalette::Base).name()),qPrintable(side->palette().color(QPalette::Text).name()),
   qPrintable(side->viewport()->palette().color(QPalette::Text).name()),qPrintable(QIcon::themeName()),qPrintable(expected),int(QFileInfo("/usr/share/icons/"+expected+"/index.theme").isFile()));
  return ok;
 };
 const auto replace=[&](const char*name){
  QFile source(scratch+"/"+QString::fromLatin1(name));QSaveFile target(config);
  if(!source.open(QIODevice::ReadOnly)||!target.open(QIODevice::WriteOnly)){fprintf(stderr,"SYSTEM_PALETTE fixture replacement open failed: %s\n",name);return false;}
  const auto bytes=source.readAll();const bool ok=target.write(bytes)==bytes.size()&&target.commit();
  if(!ok)fprintf(stderr,"SYSTEM_PALETTE fixture replacement commit failed: %s\n",name);
  return ok;
 };
 auto settle=[](){QEventLoop loop;QTimer::singleShot(450,&loop,&QEventLoop::quit);loop.exec();};
 if(!verify(true)||!replace("light")){app.exit(252);return;}settle();
 if(!verify(false)||!replace("dark")){app.exit(253);return;}settle();
 if(!verify(true)){app.exit(254);return;}
 if(!QFile::remove(config)){app.exit(255);return;}settle();
 if(qApp->palette().color(QPalette::Window)==QColor(29,32,35)||!replace("dark")){app.exit(256);return;}settle();
 if(!verify(true)){app.exit(257);return;}
 fprintf(stderr,"SYSTEM_PALETTE PASS generic fallback dark/light, palette-matched Breeze icons, atomic replacement, removal/recreation\n");app.exit(0);
});
if(app.arguments().contains("--dnd-points-test"))w.privateNativeDragPointsFixture();
if(app.arguments().contains("--directory-watch-cache-test"))w.directoryWatchCacheFixture();
if(app.arguments().contains("--external-drag-ui-test")){
 auto*timer=new QTimer(&w);timer->setInterval(50);auto ticks=std::make_shared<int>(0);
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,ticks]{
  auto*g=w.findChild<QListView*>("fileGrid");if(!g||++*ticks>200){app.exit(88);return;}
  const auto names=app.arguments().mid(4);QModelIndexList chosen;
  for(const auto&name:names){auto matches=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);if(matches.isEmpty())return;chosen<<matches.first();}
  if(chosen.isEmpty())return;
  const auto hit=chosen.first();if(!g->visualRect(hit).isValid())return;
  timer->stop();g->setFocus();g->selectionModel()->setCurrentIndex(hit,QItemSelectionModel::ClearAndSelect);
  for(auto i:chosen)g->selectionModel()->select(i,QItemSelectionModel::Select);
  g->scrollTo(hit);QApplication::processEvents();
  const auto point=g->viewport()->mapToGlobal(g->visualRect(hit).center());
  QFile ready(app.arguments().value(3));if(!ready.open(QIODevice::WriteOnly)){app.exit(89);return;}
  ready.write(QByteArray::number(point.x())+" "+QByteArray::number(point.y()));
 });timer->start();QTimer::singleShot(30000,&w,[&]{app.exit(90);});
}
if(app.arguments().contains("--icon-theme-test"))QTimer::singleShot(500,&w,[&]{
 if(qEnvironmentVariable("MYFM_PRIVATE_ICON_TEST")!="1"||QFileInfo(kdeIconConfigPath()).absolutePath()!=qEnvironmentVariable("MYFM_TEST_ICON_CONFIG_DIR")){app.exit(220);return;}
 auto*side=w.findChild<QTreeWidget*>("placesSidebar");auto*places=side?side->topLevelItem(0):nullptr;
 if(!places||!places->childCount()){app.exit(221);return;}
 auto*home=places->child(0);
 const auto expectedRoots=QIcon::themeSearchPaths();
 // A genuinely multicolor image is not a symbolic mask, even when its
 // native selected-mode contrast is poor. Preserve its original art.
 {QPixmap art(20,20);art.fill(QColor(8,54,8));QPainter draw(&art);draw.fillRect(10,0,10,20,QColor(54,8,54));draw.end();QIcon icon;icon.addPixmap(art,QIcon::Normal);icon.addPixmap(art,QIcon::Selected);QPalette palette=side->palette();palette.setColor(QPalette::Highlight,QColor(32,32,32));palette.setColor(QPalette::HighlightedText,Qt::white);
  const auto*delegate=static_cast<const DeviceDelegate*>(side->itemDelegate());
  if(delegate->selectedIcon(icon,20,1.,palette).toImage()!=icon.pixmap(QSize(20,20),1.,QIcon::Selected).toImage()){app.exit(231);return;}}
 const auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};
 const auto luminance=[&](QColor c){return .2126*linear(c.redF())+.7152*linear(c.greenF())+.0722*linear(c.blueF());};
 auto contrastImage=[&](const QImage&image,QColor bg){
  const auto pix=image.convertToFormat(QImage::Format_ARGB32);
  std::vector<double> ratios;
  const auto back=luminance(bg);
  for(int y=0;y<pix.height();++y)for(int x=0;x<pix.width();++x){
   const auto c=pix.pixelColor(x,y);if(c.alpha()<180)continue;
   const auto a=c.alphaF();
   const auto blend=QColor::fromRgbF(c.redF()*a+bg.redF()*(1-a),c.greenF()*a+bg.greenF()*(1-a),c.blueF()*a+bg.blueF()*(1-a));
   const auto lum=luminance(blend);ratios.push_back((qMax(back,lum)+.05)/(qMin(back,lum)+.05));
  }
  if(ratios.empty())return 0.;
  std::nth_element(ratios.begin(),ratios.begin()+ratios.size()/2,ratios.end());return ratios[ratios.size()/2];
 };
 auto contrast=[&](QColor bg){return contrastImage(home->icon(0).pixmap(side->iconSize(),side->devicePixelRatioF()).toImage(),bg);};
 auto settle=[](int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
 const auto writeTheme=[](const QString &theme){
  QSaveFile file(kdeIconConfigPath());
  if(!file.open(QIODevice::WriteOnly))return false;
  const auto bytes=QByteArray("[Icons]\nTheme=")+theme.toUtf8()+"\n";
  return file.write(bytes)==bytes.size()&&file.commit();
 };
 const auto verify=[&](const QString &expected,const QColor &bg){
  const auto ratio=contrast(bg);
  fprintf(stderr,"ICON_THEME native=%s selected=%s palette=%s icon=%d sampleContrast=%.3f\n",qPrintable(nativeIconTheme),qPrintable(QIcon::themeName()),qPrintable(bg.name()),side->iconSize().width(),ratio);
  bool selectedReadable=true;const auto*delegate=static_cast<const DeviceDelegate*>(side->itemDelegate());
  for(QTreeWidgetItemIterator it(side);*it;++it){auto*item=*it;if(!item->parent()||item->icon(0).isNull())continue;
   const auto selected=delegate->selectedIcon(item->icon(0),side->iconSize().width(),side->devicePixelRatioF(),side->palette());
   const auto selectedRatio=contrastImage(selected.toImage(),side->palette().color(QPalette::Highlight));
   fprintf(stderr,"ICON_THEME selected %s contrast=%.3f\n",qPrintable(item->text(0)),selectedRatio);
   if(item->parent()==places||item->text(0)=="Root")selectedReadable &= selectedRatio>=3.;
  }
  return QIcon::themeName()==expected&&ratio>=3.&&selectedReadable&&QIcon::themeSearchPaths()==expectedRoots;
 };
 const auto initial=qEnvironmentVariable("MYFM_TEST_ICON_INITIAL_THEME","breeze-dark");
 const bool initialDark=initial=="breeze-dark",native=qEnvironmentVariableIntValue("MYFM_TEST_NATIVE_ICON_PALETTE")!=0;
 const QColor nativeBackground=side->palette().color(QPalette::Window);
 if(native&&((luminance(nativeBackground)<.35)!=initialDark)){app.exit(222);return;}
 const QColor dark=initialDark&&native?nativeBackground:QColor("#242629");
 const QColor light=!initialDark&&native?nativeBackground:QColor("#eff0f1");
 const auto initialBackground=initialDark?dark:light;
 fprintf(stderr,"ICON_THEME native pre-override Contrast=%.3f\n",contrastImage(nativeIconProbe,initialBackground));
 if(!verify(initial,initialBackground)){app.exit(223);return;}
 const auto alternate=initialDark?QStringLiteral("breeze"):QStringLiteral("breeze-dark");
 if(!writeTheme(alternate)){app.exit(224);return;}
 auto originalPalette=qApp->palette(),fixturePalette=originalPalette;
 fixturePalette.setColor(QPalette::Window,initialDark?light:dark);qApp->setPalette(fixturePalette);
 settle(450);
 if(side->palette().color(QPalette::Window)!=(initialDark?light:dark)||!verify(alternate,side->palette().color(QPalette::Window))){app.exit(225);return;}
 // Invalid configuration must not become a forced missing theme.
 if(!writeTheme("myfm-fixture-nonexistent-icon-theme")){app.exit(226);return;}settle(450);
 if(QIcon::themeName()=="myfm-fixture-nonexistent-icon-theme"||QIcon::themeName()!=nativeIconTheme||QIcon::themeSearchPaths()!=expectedRoots){app.exit(227);return;}
 if(!QFile::remove(kdeIconConfigPath())){app.exit(228);return;}settle(450);
 if(!writeTheme(initial)){app.exit(229);return;}qApp->setPalette(originalPalette);settle(450);
 if(!verify(initial,initialBackground)){app.exit(230);return;}
 fprintf(stderr,"ICON_THEME PASS actual sidebar pixmap dark/light, invalid fallback and atomic config recreation\n");app.exit(0);
});
if(app.arguments().contains("--vow-chrome-test"))QTimer::singleShot(600,&w,[&]{
 auto*tabs=w.findChild<QTabBar*>("documentTabs");auto*plus=w.findChild<QToolButton*>("newTabButton");
 if(!tabs||!plus||tabs->count()!=1){app.exit(241);return;}
 auto settle=[](int ms=60){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
 auto accentLine=[&](int index){
  const auto pix=tabs->grab();const auto image=pix.toImage();const auto ratio=pix.devicePixelRatio();const auto r=tabs->tabRect(index);
  const auto accent=qApp->palette().color(tabs->palette().currentColorGroup(),QPalette::Highlight);
  const int x=qBound(0,qRound(r.center().x()*ratio),image.width()-1);
  for(int y=qMax(0,qFloor((r.bottom()-3)*ratio));y<qMin(image.height(),qCeil((r.bottom()+1)*ratio));++y)
   if(surfaceDistance(image.pixelColor(x,y),accent)<=5)return true;
  return false;
 };
 plus->click();settle();if(tabs->count()!=2||tabs->currentIndex()!=1||!accentLine(1)||accentLine(0)){app.exit(242);return;}
 const int oldHeight=tabs->height(),oldClose=tabs->tabButton(1,QTabBar::RightSide)->width();auto font=qApp->font();
 if(font.pointSizeF()>0)font.setPointSizeF(font.pointSizeF()*1.45);else font.setPixelSize(qMax(1,qRound(font.pixelSize()*1.45)));
 app.setFont(font);settle(350);
 if(tabs->height()<=oldHeight||tabs->tabButton(1,QTabBar::RightSide)->width()<=oldClose||!accentLine(1)){app.exit(243);return;}
 auto*close=qobject_cast<QToolButton*>(tabs->tabButton(1,QTabBar::RightSide));if(!close){app.exit(244);return;}
 close->click();settle();if(tabs->count()!=1){app.exit(245);return;}
 // Real usage preference, not just a painted dummy: sparse file's apparent
 // bytes differ from allocated bytes; click the label then use Space.
 const auto directory=QFileInfo(app.arguments().value(1)).absoluteFilePath();
 w.setLayoutDirection(Qt::RightToLeft);w.openUsage(directory,false);
 auto until=[&](auto predicate){QElapsedTimer time;time.start();while(!predicate()&&time.elapsed()<7000)settle(30);return predicate();};
 CompactSwitch*control=nullptr;QTreeView*tree=nullptr;auto locate=[&]{
  for(auto*c:w.findChildren<QCheckBox*>("usageApparent"))if(c->isVisible())control=dynamic_cast<CompactSwitch*>(c);
  for(auto*t:w.findChildren<QTreeView*>("usageTree"))if(t->isVisible())tree=t;
  return control&&tree&&tree->model()->rowCount()>0;
 };
 if(!until(locate)||control->trackRect().center().x()>=control->width()/2){app.exit(246);return;}
 auto amount=[&]()->quint64{auto found=tree->model()->match(tree->model()->index(0,0),Qt::DisplayRole,QStringLiteral("sparse.bin"),1,Qt::MatchExactly);return found.isEmpty()?~quint64{}:tree->model()->index(found.first().row(),1).data(Qt::UserRole).toULongLong();};
 if(!until([&]{return amount()!=~quint64{};})){app.exit(247);return;}const auto allocated=amount();
 auto point=QPoint(control->width()-3,control->height()/2);
 QMouseEvent press(QEvent::MouseButtonPress,point,control->mapToGlobal(point),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
 QMouseEvent release(QEvent::MouseButtonRelease,point,control->mapToGlobal(point),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
 QApplication::sendEvent(control,&press);QApplication::sendEvent(control,&release);settle();
 if(!control->isChecked()||amount()!=1024*1024||amount()==allocated){app.exit(248);return;}
 QKeyEvent key(QEvent::KeyPress,Qt::Key_Space,Qt::NoModifier),up(QEvent::KeyRelease,Qt::Key_Space,Qt::NoModifier);
 QApplication::sendEvent(control,&key);QApplication::sendEvent(control,&up);settle();
 w.setLayoutDirection(Qt::LeftToRight);settle();
 if(control->isChecked()||amount()!=allocated||control->trackRect().center().x()<=control->width()/2){app.exit(249);return;}
 fprintf(stderr,"VOW_CHROME PASS flat accent tabs, font-scale close/new, native RTL switch click/Space and actual size mode\n");app.exit(0);
});
if(app.arguments().contains("--chrome-scale-test"))QTimer::singleShot(800,&w,[&]{
 auto*side=w.findChild<QTreeWidget*>("placesSidebar");auto*toolbar=w.findChild<QToolBar*>();auto*menu=w.findChild<QToolButton*>("mainMenuButton");auto*split=w.findChild<QSplitter*>("placesSplitter");
 if(!side||!toolbar||!menu||!split){app.exit(205);return;}
 auto*grid=w.findChild<QListView*>("fileGrid");auto*trash=w.findChild<QTreeView*>("trashList");if(!grid||!trash){app.exit(254);return;}for(auto*area:{static_cast<QAbstractScrollArea*>(side),static_cast<QAbstractScrollArea*>(grid),static_cast<QAbstractScrollArea*>(trash)})if(area->verticalScrollBar()->sizeHint().width()!=6||area->horizontalScrollBar()->sizeHint().height()!=6){app.exit(255);return;}
 auto*places=side->topLevelItem(0);
 if(!places||places->childCount()<1||places->child(0)->text(0)!="Home"||!side->topLevelItem(2)||side->topLevelItem(2)->text(0)!="Trash"){app.exit(206);return;}
 auto settle=[](int ms=50){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
 auto check=[&](int width,int height,const char*tag){
  w.resize(width,height);settle();
  const auto m=ChromeMetrics::from(side->style()->pixelMetric(QStyle::PM_SmallIconSize,nullptr,side),
   toolbar->style()->pixelMetric(QStyle::PM_ToolBarIconSize,nullptr,toolbar),QFontMetrics(side->font()).height(),QFontMetrics(toolbar->font()).height());
  auto*home=places->child(0);const auto r=side->visualItemRect(home);
  const auto dpr=side->devicePixelRatioF();
  const auto pix=home->icon(0).pixmap(QSize(m.sideIcon,m.sideIcon),dpr);
  const bool valid=side->iconSize()==QSize(m.sideIcon,m.sideIcon)&&toolbar->iconSize()==QSize(m.toolbarIcon,m.toolbarIcon)&&
   menu->iconSize()==toolbar->iconSize()&&toolbar->height()>=m.toolbarHeight&&toolbar->height()<=m.toolbarHeight+12&&
   r.height()>=m.sideRow&&r.height()>=m.sideIcon+2*m.sidePad&&!pix.isNull()&&
   qAbs(pix.width()-qRound(m.sideIcon*dpr))<=2&&qAbs(pix.devicePixelRatio()-dpr)<.15&&
   split->sizes().value(0)>=PlacesSplitter::sideMinimum&&split->sizes().value(1)>=PlacesSplitter::fileMinimum&&split->handle(1)->isVisible();
  fprintf(stderr,"CHROME_SCALE %s dpr=%.2f request=%dx%d actual=%dx%d font=%d sideIcon=%d physical=%d row=%d toolbarIcon=%d toolbar=%d side=%d label=%d valid=%d\n",
   tag,double(dpr),width,height,w.width(),w.height(),QFontMetrics(side->font()).height(),m.sideIcon,pix.width(),r.height(),m.toolbarIcon,toolbar->height(),split->sizes().value(0),m.labelWidth(split->sizes().value(0),true),int(valid));
  return valid;
 };
 if(!check(900,620,"normal")||!check(320,620,"narrow")||!check(1120,620,"wide")){app.exit(207);return;}
 if(QIcon::themeName().startsWith("breeze")&&QDir("/usr/share/icons/"+QIcon::themeName()).exists()){
  const auto home=compactIconSource("go-home",22),docs=compactIconSource("folder-documents",22);
  if(!home.contains("/22/")||!docs.contains("/22/")||home==docs){app.exit(208);return;}
 }
 const auto initialIcon=side->iconSize().width(),initialToolbar=toolbar->iconSize().width();
 auto palette=qApp->palette();const QColor windowProbe(31,48,66),highlightProbe(96,111,126);
 palette.setColor(QPalette::Window,windowProbe);palette.setColor(QPalette::Highlight,highlightProbe);
 qApp->setPalette(palette);settle(350);
 if(qApp->palette().color(QPalette::Window)!=windowProbe||side->palette().color(QPalette::Window)!=windowProbe||
    side->palette().color(QPalette::Highlight)!=highlightProbe||toolbar->palette().color(QPalette::Highlight)!=highlightProbe){
  fprintf(stderr,"PALETTE app=%s side=%s sideHighlight=%s toolbarHighlight=%s\n",qPrintable(qApp->palette().color(QPalette::Window).name()),qPrintable(side->palette().color(QPalette::Window).name()),qPrintable(side->palette().color(QPalette::Highlight).name()),qPrintable(toolbar->palette().color(QPalette::Highlight).name()));app.exit(210);return;}
 auto font=qApp->font();if(font.pointSizeF()>0)font.setPointSizeF(font.pointSizeF()*2);else font.setPixelSize(qMax(1,font.pixelSize()*2));
 qApp->setFont(font);settle(350);
 if(!check(900,620,"larger-font")||side->iconSize().width()<=initialIcon||toolbar->iconSize().width()<=initialToolbar){app.exit(209);return;}
 fprintf(stderr,"CHROME_SCALE PASS actual symbolic icon geometry, DPR, toolbar, narrow/wide, live palette/font change\n");app.exit(0);
});

if(app.arguments().contains("--sidebar-resize-cadence-test"))QTimer::singleShot(1000,&w,[&]{
 auto*split=w.findChild<QSplitter*>("placesSplitter");auto*g=w.findChild<QListView*>("fileGrid");
 auto*side=w.findChild<QTreeWidget*>("placesSidebar");
 if(!split||!g||!side||g->model()->rowCount()<10000){app.exit(245);return;}
 auto*grip=split->handle(1);auto settle=[](int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
 w.resize(1280,760);settle(800);
 auto selected=g->model()->index(5,0);g->selectionModel()->setCurrentIndex(selected,QItemSelectionModel::ClearAndSelect);
 const auto name=selected.data().toString();const auto beforeRows=g->model()->rowCount();
 auto*stats=static_cast<GridDelegate*>(g->itemDelegate());stats->beginResizeStats();
 int resets=0;QObject observer;QObject::connect(g->model(),&QAbstractItemModel::modelReset,&observer,[&]{++resets;});
 const auto pressAt=grip->rect().center(),pressGlobal=grip->mapToGlobal(pressAt);
 QMouseEvent press(QEvent::MouseButtonPress,pressAt,pressGlobal,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grip,&press);
 QVector<qint64> handler,frames;
 QElapsedTimer timer;
 int lastDelta=0;
 for(int step=1;step<=80;++step){
   // Real native splitter events with repeat and reversals, including widths
   // that retain the same fitted columns. Give normal layout/paint events a
   // chance every 16ms rather than calling doItemsLayout directly.
   const int delta=step<=40?step*6:(80-step)*6;lastDelta=delta;
   const auto target=pressGlobal+QPoint(delta,0),local=grip->mapFromGlobal(target);
   timer.start();QMouseEvent move(QEvent::MouseMove,local,target,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grip,&move);
   handler.append(timer.nsecsElapsed());settle(16);frames.append(timer.nsecsElapsed());
   if(!side->isVisible()||split->sizes().value(0)<PlacesSplitter::sideMinimum){app.exit(246);return;}
 }
 const auto target=pressGlobal+QPoint(lastDelta,0);QMouseEvent release(QEvent::MouseButtonRelease,grip->mapFromGlobal(target),target,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(grip,&release);
 settle(1600);
 const auto first=g->visualRect(g->model()->index(0,0));auto expected=GridDelegate::fittedCell(g);
 int cols=qMax(1,GridDelegate::availableWidth(g)/GridDelegate::cellSize(g->iconSize().width()).width());
 if(!first.isValid()||first.width()!=expected.width()||resets||g->model()->rowCount()!=beforeRows||
    g->currentIndex().data().toString()!=name||!g->selectionModel()->isSelected(g->currentIndex())){app.exit(247);return;}
 for(int i=0;i<qMin(beforeRows,cols*4);++i){
   const auto rect=g->visualRect(g->model()->index(i,0)),column=g->visualRect(g->model()->index(i%cols,0)),row=g->visualRect(g->model()->index(i/cols*cols,0));
   if(!rect.isValid()||rect.x()!=column.x()||rect.width()!=first.width()||rect.y()!=row.y()||rect.height()!=row.height()){app.exit(248);return;}
 }
 auto p95=[](QVector<qint64> v){std::sort(v.begin(),v.end());return double(v.at((v.size()-1)*95/100))/1000000.;};
 stats->printResizeStats();
 fprintf(stderr,"SIDEBAR_RESIZE PASS rows=%d columns=%d exact=%d handler_p95_ms=%.3f frame_p95_ms=%.3f model_resets=%d\n",beforeRows,cols,first.width(),p95(handler),p95(frames),resets);
 app.exit(0);
});
if(app.arguments().contains("--narrow-sidebar-test"))QTimer::singleShot(1000,&w,[&]{
 auto*split=w.findChild<QSplitter*>("placesSplitter");
 auto*g=w.findChild<QListView*>("fileGrid");
 auto*side=w.findChild<QTreeWidget*>("placesSidebar");
 if(!split||!g||!side||g->model()->rowCount()<3){app.exit(180);return;}
 auto*grip=split->handle(1);
 auto settle=[](int ms=50){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
 auto size=[&](int width,int height){
  w.resize(width,height);settle();
  const auto sizes=split->sizes();int lo=0,hi=0;split->getRange(1,&lo,&hi);
  auto*files=split->widget(1);const auto geometry=grip?grip->geometry():QRect();
  const bool hit=grip&&split->childAt(geometry.center())==grip&&!grip->testAttribute(Qt::WA_TransparentForMouseEvents);
  const bool valid=w.width()==width&&w.height()==height&&sizes.size()==2&&sizes[0]>=PlacesSplitter::sideMinimum&&sizes[1]>=PlacesSplitter::fileMinimum&&
   side->isVisible()&&grip&&grip->isVisible()&&hit&&lo<=hi&&lo>=PlacesSplitter::sideMinimum&&
   sizes[0]>=lo-2&&sizes[0]<=hi+2&&hi<=split->contentsRect().width()-PlacesSplitter::fileMinimum+2&&
   qAbs(sizes[0]+sizes[1]+grip->width()-split->contentsRect().width())<=2;
  fprintf(stderr,"SIDEBAR_GEOMETRY request=%dx%d actual=%dx%d side=%d files=%d handle=%d x=%d range=%d..%d minima=%d/%d hints=%d/%d wm_min=%d hit=%d valid=%d\n",
   width,height,w.width(),w.height(),sizes.value(0),sizes.value(1),grip?grip->width():0,geometry.x(),lo,hi,
   side->minimumWidth(),files->minimumWidth(),side->minimumSizeHint().width(),files->minimumSizeHint().width(),w.minimumWidth(),int(hit),int(valid));
  return valid;
 };
 auto drag=[&](int delta){
  const auto center=grip->rect().center(),global=grip->mapToGlobal(center),offset=QPoint(delta,0);
  QMouseEvent press(QEvent::MouseButtonPress,center,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grip,&press);
  QMouseEvent move(QEvent::MouseMove,center+offset,global+offset,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grip,&move);
  QMouseEvent release(QEvent::MouseButtonRelease,center+offset,global+offset,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(grip,&release);settle();
 };
 const auto config=QSettings("ItsMeSamey","myfm").fileName();
 auto fingerprint=[&]{
  struct stat st{};if(::stat(QFile::encodeName(config).constData(),&st))return std::tuple<quint64,qint64,qint64>{};
  return std::tuple<quint64,qint64,qint64>{quint64(st.st_ino),st.st_mtim.tv_sec,st.st_mtim.tv_nsec};
 };
 const auto initial=fingerprint();
 if(!size(900,620)||split->sizes().value(0)!=185){app.exit(181);return;}
 for(const auto&shape:{QSize(640,620),QSize(480,620),QSize(320,620),QSize(320,920),QSize(480,280),QSize(900,280),QSize(1120,620)})
  if(!size(shape.width(),shape.height())){app.exit(182);return;}
 if(split->sizes().value(0)!=185){app.exit(183);return;}
 // A forced size smaller than the physical pane minima has no legal
 // positive drag travel; test recovery separately from supported sizes.
 w.resize(240,400);settle();
 {int lo=0,hi=0;split->getRange(1,&lo,&hi);
  fprintf(stderr,"SIDEBAR_BELOW_MIN request=240x400 actual=%dx%d side=%d files=%d range=%d..%d\n",w.width(),w.height(),split->sizes().value(0),split->sizes().value(1),lo,hi);
  if(split->sizes().value(0)<=0||!side->isVisible()){app.exit(196);return;}
  const auto fixed=split->sizes().value(0);drag(2000);drag(-2000);
  if(lo>=hi&&split->sizes().value(0)!=fixed){app.exit(204);return;}
 }
 if(!size(320,620)){app.exit(184);return;}
 const auto narrow=split->sizes().value(0);
 drag(2000); // at the available right-hand limit, no effective width change
 if(split->sizes().value(0)!=narrow||!side->isVisible()){app.exit(185);return;}
 settle(500);
 if(!size(1120,620)||split->sizes().value(0)!=185||fingerprint()!=initial){app.exit(186);return;}
 if(!size(320,620)){app.exit(187);return;}
 const auto expanded=split->sizes().value(0);
 drag(-2000);
 if(split->sizes().value(0)!=PlacesSplitter::sideMinimum||!side->isVisible()){app.exit(188);return;}
 drag(qMin(24,expanded-PlacesSplitter::sideMinimum));
 if(expanded>PlacesSplitter::sideMinimum+8&&split->sizes().value(0)<=PlacesSplitter::sideMinimum){app.exit(189);return;}
 g->setFocus();g->selectionModel()->setCurrentIndex(g->model()->index(0,0),QItemSelectionModel::ClearAndSelect);
 QKeyEvent down(QEvent::KeyPress,Qt::Key_Down,Qt::NoModifier);QApplication::sendEvent(g,&down);
 if(!g->currentIndex().isValid()||!side->isVisible()){app.exit(190);return;}
 if(!size(1120,620)){app.exit(191);return;}
 drag(240-split->sizes().value(0));settle(550);
 const auto chosen=split->sizes().value(0);
 if(qAbs(chosen-240)>4||QSettings("ItsMeSamey","myfm").value("sidebarWidth").toInt()!=chosen){app.exit(192);return;}
 const auto committed=fingerprint();
 if(committed==initial){app.exit(193);return;}
 for(int cycle=0;cycle<3;++cycle){
  if(!size(320,920)||!size(480,280)||!size(1120,620)||split->sizes().value(0)!=chosen){app.exit(194);return;}
 }
 settle(550);
 if(fingerprint()!=committed){app.exit(195);return;}
 // A populated size-analysis table has a large minimumSizeHint even
 // when hidden. This is the actual old collapse trigger: the file pane
 // inherited that hint, making the splitter range impossible at 320px.
 auto*tabbar=w.findChild<QTabBar*>();
 if(!tabbar){app.exit(197);return;}
 w.openUsage(app.arguments().value(1),true);settle(450);
 if(tabbar->count()<2||!size(320,620)){app.exit(198);return;}
 tabbar->setCurrentIndex(0);settle(300);
 if(!g->isVisible()||!size(320,620)){app.exit(199);return;}
 const auto hiddenPageWidth=split->sizes().value(0);
 drag(2000);settle(500);
 if(split->sizes().value(0)!=hiddenPageWidth||fingerprint()!=committed||
    !size(900,620)||split->sizes().value(0)!=chosen){app.exit(200);return;}
 if(!size(320,620)){app.exit(201);return;}
 drag(-2000);
 if(split->sizes().value(0)!=PlacesSplitter::sideMinimum||!side->isVisible()){app.exit(202);return;}
 drag(24);
 if(split->sizes().value(0)<=PlacesSplitter::sideMinimum||!side->isVisible()){app.exit(203);return;}
 fprintf(stderr,"SIDEBAR_NARROW PASS both panes visible, constrained drag, restored preference, no redundant settings writes, keyboard selection, active/hidden usage page\n");
 app.exit(0);
});
if(app.arguments().contains("--places-ui-test"))QTimer::singleShot(1800,&w,[&]{
 auto*side=w.findChild<QTreeWidget*>("placesSidebar");auto*g=w.findChild<QListView*>("fileGrid");
 auto*toolbar=w.findChild<QToolBar*>();auto*menu=w.findChild<QMenu*>("mainMenu");
 auto*search=w.findChild<QAction*>("searchAction");auto*hidden=w.findChild<QAction*>("hiddenAction");auto*emptyTrash=w.findChild<QAction*>("emptyTrashAction");auto*usageAction=w.findChild<QAction*>("diskUsageAction");
 if(!side||!g||!toolbar||!menu||!search||!hidden||!emptyTrash||!usageAction||!g->model()->rowCount()){app.exit(91);return;}
 auto*places=side->topLevelItem(0);
 if(!places||places->text(0)!="Places"||places->childCount()<2||places->child(0)->text(0)!="Home"){app.exit(92);return;}
 auto*devicesGroup=side->topLevelItem(3);auto*rootItem=devicesGroup&&devicesGroup->childCount()?devicesGroup->child(0):nullptr;auto*trashItem=side->topLevelItem(2);
 if(!trashItem||trashItem->parent()||trashItem->text(0)!="Trash"||trashItem->data(0,Qt::UserRole).toString()!="trash:/"||!(trashItem->flags()&Qt::ItemIsSelectable)){app.exit(93);return;}
 for(int i=0;i<places->childCount();++i){auto*item=places->child(i);if(item->text(0)=="Root"||item->text(0)=="Trash"){app.exit(93);return;}}
 if(!rootItem||devicesGroup->text(0)!="Devices"||rootItem->text(0)!="Root"||rootItem->data(0,Qt::UserRole).toString()!="/"){app.exit(93);return;}
 if(!rootItem||!trashItem||places->child(0)->icon(0).isNull()||side->visualItemRect(places->child(0)).height()<25){app.exit(93);return;}
 auto*split=w.findChild<QSplitter*>("placesSplitter");auto*grip=split?split->handle(1):nullptr;
 if(!split||!grip||!grip->isVisible()||grip->width()>7||grip->height()<30){app.exit(108);return;}
 const auto gripImage=grip->grab().toImage();const int gx=gripImage.width()/2,gy=gripImage.height()/2;
 if(gripImage.isNull()||gripImage.pixelColor(gx,gy)==gripImage.pixelColor(0,gy)){app.exit(109);return;}
 const auto oldWidth=split->sizes().value(0);const auto center=grip->rect().center(),global=grip->mapToGlobal(center),delta=QPoint(24,0);
 QMouseEvent press(QEvent::MouseButtonPress,center,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grip,&press);
 QMouseEvent move(QEvent::MouseMove,center+delta,global+delta,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(grip,&move);
 QMouseEvent release(QEvent::MouseButtonRelease,center+delta,global+delta,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(grip,&release);
 if(split->sizes().value(0)<=oldWidth+8){app.exit(110);return;}
 const bool expectedFull=qEnvironmentVariableIntValue("MYFM_TEST_EXPECT_TRASH_FULL")!=0;
 if(trashItem->data(0,Qt::UserRole+12).toString()!=trashIconName(expectedFull)||trashItem->icon(0).isNull()){app.exit(107);return;}
 if(QIcon::themeName().startsWith("breeze")&&QDir("/usr/share/icons/"+QIcon::themeName()).exists()){
  const auto home=compactIconSource("go-home",16),empty=compactIconSource(trashIconName(false),16),full=compactIconSource(trashIconName(true),16);
  if(!home.contains("/16/")||empty.isEmpty()||full.isEmpty()||empty==full||
     compactIcon(trashIconName(false)).pixmap(16,16).toImage()==compactIcon(trashIconName(true)).pixmap(16,16).toImage()){app.exit(94);return;}
 }
 const auto tools=toolbar->actions();const int searchIndex=tools.indexOf(search);
 if(searchIndex<1||searchIndex+1>=tools.size()||tools[searchIndex-1]!=emptyTrash||tools[searchIndex+1]!=usageAction||emptyTrash->isVisible()||!usageAction->isVisible()||usageAction->icon().isNull()||toolbar->palette().color(QPalette::Button)!=navigationSurface(qApp->palette(),toolbar->palette().currentColorGroup())||tools.contains(hidden)||!menu->actions().contains(hidden)||qApp->styleSheet().contains("QMenu::item")){app.exit(95);return;}
 auto names=[](QMenu*m){QStringList result;for(auto*a:m->actions())if(!a->isSeparator()&&a->isVisible())result<<a->text();return result;};
 g->clearSelection();QMetaObject::invokeMethod(menu,"aboutToShow",Qt::DirectConnection);
 const auto globalActions=names(menu);
 if(globalActions.contains("Cut")||globalActions.contains("Copy")||globalActions.contains("Paste")||globalActions.contains("Trash")||globalActions.contains("Search")||globalActions.contains("Rename…")||!globalActions.contains("New Folder…")||globalActions.contains("Live Disk Usage")||!globalActions.contains("Undo Last Operation")){app.exit(96);return;}
 auto folder=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,"Folder",1,Qt::MatchExactly);
 auto file=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,"example.txt",1,Qt::MatchExactly);
 if(folder.isEmpty()||file.isEmpty()){app.exit(97);return;}
 g->setCurrentIndex(folder.first());g->selectionModel()->select(folder.first(),QItemSelectionModel::ClearAndSelect);
 QMetaObject::invokeMethod(menu,"aboutToShow",Qt::DirectConnection);
 if(!names(menu).contains("Rename…")){app.exit(98);return;}
 auto*editor=w.findChild<QLineEdit*>("locationEditor");auto*stack=w.findChild<QStackedWidget*>("locationStack");
 auto*crumb=w.findChild<QWidget*>("breadcrumbs");QAction*edit=nullptr;for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+L"))edit=a;
 if(!edit||!editor||!stack||!crumb){app.exit(99);return;}
 const auto old=editor->text();edit->trigger();editor->setText("/not-a-navigation");
 QFocusEvent away(QEvent::FocusOut,Qt::MouseFocusReason);QApplication::sendEvent(editor,&away);
 if(stack->currentWidget()!=crumb||editor->text()!=old){app.exit(100);return;}
 QMetaObject::invokeMethod(g,"entered",Qt::DirectConnection,Q_ARG(QModelIndex,file.first()));
 auto*hover=w.findChild<QLabel*>("hoverInfo");
 if(!hover||!hover->isVisible()||hover->x()!=0||hover->geometry().bottom()!=g->viewport()->height()-1||!hover->text().contains("example.txt")||!hover->accessibleName().contains("example.txt")){app.exit(101);return;}
 const auto point=g->visualRect(file.first()).center();QHelpEvent tip(QEvent::ToolTip,point,g->viewport()->mapToGlobal(point));QApplication::sendEvent(g->viewport(),&tip);
 if(QToolTip::isVisible()){app.exit(102);return;}
 const auto shots=qEnvironmentVariable("MYFM_UI_SCREENSHOT_DIR");if(!shots.isEmpty())w.grab().save(QDir(shots).filePath("myfm-places-hover.png"));
 auto inspect=[&](const QString&object,const QString&shot,auto check,auto open){
  bool ok=false;QTimer inspectTimer;inspectTimer.setSingleShot(true);
  QObject::connect(&inspectTimer,&QTimer::timeout,&w,[&]{auto*popup=w.findChild<QMenu*>(object);if(!popup)popup=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(popup){
   ok=check(popup);
   auto allIcons=[](QMenu*m,auto&&self)->bool{for(auto*a:m->actions())if(!a->isSeparator()&&a->isVisible()){if(a->icon().isNull()||(a->menu()&&!self(a->menu(),self)))return false;}return true;};
   if(!allIcons(popup,allIcons))ok=false;
   QAction*active=nullptr;for(auto*a:popup->actions())if(!a->isSeparator()&&a->isVisible()&&a->isEnabled()&&!a->menu()&&!active)active=a;
   if(active){popup->setActiveAction(nullptr);const auto row=popup->actionGeometry(active);const auto idle=popup->grab().toImage();const auto pixel=idle.isNull()?QColor():idle.pixelColor(row.topLeft());const auto palette=popup->palette();const bool tinted=pixel==menuSurface(qApp->palette(),QPalette::Active)||pixel==menuSurface(qApp->palette(),QPalette::Inactive);if(idle.isNull()||!tinted||idle.pixelColor(row.bottomRight())!=pixel)ok=false;
    popup->setActiveAction(active);const auto image=popup->grab().toImage();const auto color=menuSelectionSurface(qApp->palette(),popup->palette().currentColorGroup());
    if(image.isNull()||row.left()!=1||row.right()!=popup->width()-2||popup->style()->pixelMetric(QStyle::PM_MenuPanelWidth,nullptr,popup)!=1)ok=false;
    else for(const auto pt:{row.topLeft(),row.topRight(),row.bottomLeft(),row.bottomRight(),QPoint(row.left(),row.center().y()),QPoint(row.right(),row.center().y())})if(image.pixelColor(pt)!=color)ok=false;
   }else ok=false;
   if(!shots.isEmpty())popup->grab().save(QDir(shots).filePath(shot));popup->close();
  }else app.exit(103);});
  inspectTimer.start(120);open();inspectTimer.stop();return ok;
 };
 QApplication::clipboard()->clear();
 if(!inspect("fileContextMenu","myfm-folder-native-menu.png",[&](QMenu*m){const auto n=names(m);bool sub=false;for(auto*a:m->actions())if(a->text()=="Folder Color"&&a->menu())sub=true;QStringList order;for(auto*a:m->actions())order<<(a->isSeparator()?QString():a->text());const int cut=order.indexOf("Cut");return cut>=0&&order.mid(cut,3)==QStringList({"Cut","Copy","Rename"})&&!n.contains("Paste")&&n.contains("Open in New Tab")&&n.contains("Open in New Window")&&!n.contains("Open")&&!n.contains("Search")&&!n.contains("Add to Places")&&sub;},[&]{w.contextMenu(g,g->visualRect(folder.first()).center());})){app.exit(104);return;}
 auto*usableClipboard=new QMimeData;usableClipboard->setUrls({QUrl::fromLocalFile(QDir(old).filePath("example.txt"))});QApplication::clipboard()->setMimeData(usableClipboard);
 if(!inspect("fileContextMenu","myfm-folder-paste-menu.png",[&](QMenu*m){auto n=names(m);const int cut=n.indexOf("Cut");return cut>=0&&n.mid(cut,4)==QStringList({"Cut","Copy","Paste","Rename"});},[&]{w.contextMenu(g,g->visualRect(folder.first()).center());})){app.exit(112);return;}QApplication::clipboard()->clear();
 if(!inspect("placesContextMenu","myfm-home-native-menu.png",[&](QMenu*m){const auto n=names(m);return n.contains("Open in Current Tab")&&n.contains("Open in New Tab")&&n.contains("Open in New Window")&&n.contains("Properties")&&n.contains("Live Disk Usage");},[&]{QMetaObject::invokeMethod(side,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,side->visualItemRect(places->child(0)).center()));})){app.exit(105);return;}
 // Inspect but NEVER trigger the protected device's mount/unmount action.
 auto*device=new QTreeWidgetItem(devicesGroup,{"Protected fixture"});device->setData(0,Qt::UserRole,old);device->setData(0,Qt::UserRole+1,"/dev/myfm-test-never-mount");device->setData(0,Qt::UserRole+2,true);device->setData(0,Qt::UserRole+14,"usb");device->setData(0,Qt::UserRole+15,true);device->parent()->setExpanded(true);side->scrollToItem(device);
 if(!inspect("placesContextMenu","myfm-device-native-menu.png",[&](QMenu*m){bool disabled=false,ejectDisabled=false;for(auto*a:m->actions()){if(a->text()=="Unmount")disabled=!a->isEnabled();if(a->text()=="Eject")ejectDisabled=!a->isEnabled();}return disabled&&ejectDisabled&&names(m).contains("Open in Current Tab")&&names(m).contains("Open in New Tab")&&names(m).contains("Live Disk Usage")&&names(m).contains("Properties");},[&]{QMetaObject::invokeMethod(side,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,side->visualItemRect(device).center()));})){app.exit(106);return;}
 auto*unmounted=new QTreeWidgetItem(devicesGroup,{"Unmounted USB fixture"});unmounted->setData(0,Qt::UserRole+1,"/dev/myfm-test-never-eject");unmounted->setData(0,Qt::UserRole+14,"usb");unmounted->setData(0,Qt::UserRole+15,true);side->scrollToItem(unmounted);
 if(!inspect("placesContextMenu","myfm-unmounted-device-menu.png",[&](QMenu*m){QHash<QString,bool> state;for(auto*a:m->actions())if(!a->isSeparator())state.insert(a->text(),a->isEnabled());return state.value("Mount")&&state.value("Eject")&&state.value("Properties")&&!state.value("Open in Current Tab")&&!state.value("Open in New Tab")&&!state.value("Open in New Window")&&!state.value("Live Disk Usage");},[&]{QMetaObject::invokeMethod(side,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,side->visualItemRect(unmounted).center()));})){app.exit(111);return;}
 // The native toolbar action is only exposed at the Trash root and is
 // enabled exactly when the isolated Trash contains items. Never trigger it.
 QMetaObject::invokeMethod(side,"itemClicked",Qt::DirectConnection,Q_ARG(QTreeWidgetItem*,trashItem),Q_ARG(int,0));
 {QElapsedTimer wait;wait.start();while((!emptyTrash->isVisible()||emptyTrash->isEnabled()!=expectedFull)&&wait.elapsed()<3000){QEventLoop loop;QTimer::singleShot(20,&loop,&QEventLoop::quit);loop.exec();}}
 if(!emptyTrash->isVisible()||emptyTrash->isEnabled()!=expectedFull||emptyTrash->icon().isNull()){app.exit(113);return;}
 QMetaObject::invokeMethod(side,"itemClicked",Qt::DirectConnection,Q_ARG(QTreeWidgetItem*,places->child(0)),Q_ARG(int,0));
 {QElapsedTimer wait;wait.start();while(emptyTrash->isVisible()&&wait.elapsed()<3000){QEventLoop loop;QTimer::singleShot(20,&loop,&QEventLoop::quit);loop.exec();}}
 if(emptyTrash->isVisible()){app.exit(114);return;}
 // Actual sidebar selection fills both left/right edges and all corners.
 side->scrollToItem(places->child(0));side->setCurrentItem(places->child(0));const auto sr=side->visualItemRect(places->child(0));const auto si=side->viewport()->grab().toImage();const auto sc=side->palette().color(QPalette::Highlight);
 if(sr.left()!=0||sr.right()!=side->viewport()->width()-1||si.pixelColor(sr.topLeft())!=sc||si.pixelColor(sr.topRight())!=sc||si.pixelColor(sr.bottomLeft())!=sc||si.pixelColor(sr.bottomRight())!=sc){app.exit(112);return;}
 app.exit(0);
});
if(app.arguments().contains("--usage-test")){w.openUsage(app.arguments().value(1),false);QTimer::singleShot(1500,&w,[&]{w.grab().save(QCoreApplication::applicationDirPath()+"/../.tmp/usage.png");app.exit(0);});}if(app.arguments().contains("--trash-visual-test"))QTimer::singleShot(1100,&w,[&]{auto*v=w.findChild<QTreeView*>("trashList");if(!v||!v->isVisible()){app.exit(77);return;}const bool empty=v->model()->rowCount()==0;if(!empty){
 auto idx=v->model()->index(0,0);v->setCurrentIndex(idx);v->selectionModel()->select(idx,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);const auto img=v->viewport()->grab().toImage();const auto color=v->palette().color(QPalette::Highlight);
 for(int c=0;c<v->model()->columnCount();++c){if(v->isColumnHidden(c))continue;auto rect=v->visualRect(v->model()->index(0,c));if(rect.width()<3||rect.height()<3)continue;for(auto pt:{rect.topLeft(),rect.topRight(),rect.bottomLeft(),rect.bottomRight()})if(img.rect().contains(pt)&&img.pixelColor(pt)!=color){app.exit(113);return;}}
 }w.grab().save(QCoreApplication::applicationDirPath()+QStringLiteral("/../.tmp/trash-")+(empty?QStringLiteral("empty.png"):QStringLiteral("populated.png")));app.exit(0);});if(app.arguments().contains("--self-test"))QTimer::singleShot(1500,&w,[&]{auto*view=app.arguments().contains("--trash-test")?static_cast<QAbstractItemView*>(w.findChild<QTreeView*>("trashList")):static_cast<QAbstractItemView*>(w.findChild<QListView*>("fileGrid"));if(!view||!view->isVisible()||view->model()->rowCount()==0){app.exit(2);return;}view->setCurrentIndex(view->model()->index(1,0));if(app.arguments().contains("--layout-test")){
 auto*g=static_cast<QListView*>(view);
 int count=g->model()->rowCount();
 int base=GridDelegate::cellSize(g->iconSize().width()).width();
 int columns=qMax(1,GridDelegate::availableWidth(g)/base);
 auto cell=GridDelegate::fittedCell(g);
 bool valid=cell.height()>0;
 if(count<=columns){
  valid=valid&&cell.width()==base;
  if(count>0){auto first=g->visualRect(g->model()->index(0,0));for(int row=1;row<count;++row){auto at=g->visualRect(g->model()->index(row,0));valid=valid&&at.y()==first.y()&&at.x()>first.x();}}
  if(count>0&&count<columns)valid=valid&&g->visualRect(g->model()->index(count-1,0)).right()<g->viewport()->width()-base/2;
 }else{
  valid=valid&&cell.width()>=base&&qAbs(columns*cell.width()-GridDelegate::availableWidth(g))<=columns;
  auto first=g->visualRect(g->model()->index(0,0));
  auto next=g->visualRect(g->model()->index(columns,0));
  valid=valid&&first.x()==next.x()&&next.y()>first.y()&&first.width()==next.width();for(int row=0;row<count;++row){auto at=g->visualRect(g->model()->index(row,0));auto ref=g->visualRect(g->model()->index(row%columns,0));auto start=g->visualRect(g->model()->index(row/columns*columns,0));valid=valid&&at.x()==ref.x()&&at.y()==start.y()&&at.height()==start.height();if(row>=columns){auto prev=g->visualRect(g->model()->index((row/columns-1)*columns,0));valid=valid&&at.y()>=prev.bottom()+1;}}
 }
 if(app.arguments().contains("--variable-row-test")){
  int longIndex=-1;for(int row=0;row<count;++row)if(g->model()->index(row,0).data().toString().size()>100){longIndex=row;break;}
  valid=valid&&longIndex>=0&&count>columns;
  if(longIndex>=0){const int tall=longIndex/columns;const int normal=cell.height();int tallHeight=0;
   for(int row=0;row<count;++row){const auto r=g->visualRect(g->model()->index(row,0));if(row/columns==tall){tallHeight=r.height();valid=valid&&r.height()>normal;}else valid=valid&&r.height()==normal;}
   valid=valid&&tallHeight<=normal+2*QFontMetrics(g->font()).lineSpacing();
   // Exercise native hit-testing, extended keyboard selection and MIME drag
   // identity across the tall row rather than implementing custom navigation.
   if(longIndex+columns<count){
    const auto anchor=g->model()->index(longIndex,0),next=g->model()->index(longIndex+columns,0);
    g->scrollTo(anchor);g->setFocus();g->selectionModel()->setCurrentIndex(anchor,QItemSelectionModel::ClearAndSelect);QApplication::processEvents();
    QKeyEvent down(QEvent::KeyPress,Qt::Key_Down,Qt::ShiftModifier);QApplication::sendEvent(g,&down);
    QKeyEvent up(QEvent::KeyRelease,Qt::Key_Down,Qt::ShiftModifier);QApplication::sendEvent(g,&up);
    QApplication::processEvents();
    valid=valid&&g->currentIndex()==next&&g->selectionModel()->isSelected(anchor)&&g->selectionModel()->isSelected(next);
    std::unique_ptr<QMimeData> drag(g->model()->mimeData(g->selectionModel()->selectedIndexes()));
    const auto urls=drag->urls();valid=valid&&std::any_of(urls.begin(),urls.end(),[&](const QUrl&url){return url.fileName()==anchor.data().toString();})
      &&std::any_of(urls.begin(),urls.end(),[&](const QUrl&url){return url.fileName()==next.data().toString();});
    const auto end=g->model()->index(count-1,0);g->scrollTo(end,QAbstractItemView::PositionAtBottom);QApplication::processEvents();
    const auto visible=g->visualRect(end);valid=valid&&g->viewport()->rect().intersects(visible)&&g->indexAt(visible.center())==end;
   }else valid=false;
  }
 }
 if(!valid){fprintf(stderr,"GRID count=%d viewport=%d columns=%d cell=%dx%d base=%d\n",count,g->viewport()->width(),columns,cell.width(),cell.height(),base);for(int n=0;n<count;++n){const auto r=g->visualRect(g->model()->index(n,0));fprintf(stderr,"%d %d,%d %dx%d\n",n,r.x(),r.y(),r.width(),r.height());}app.exit(8);return;}
}if(app.arguments().contains("--hover-test")){auto pt=view->visualRect(view->currentIndex()).center();QMouseEvent move(QEvent::MouseMove,pt,view->viewport()->mapToGlobal(pt),Qt::NoButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(view->viewport(),&move);}if(app.arguments().contains("--menu-test")){auto pt=view->visualRect(view->currentIndex()).center();w.contextMenu(view,pt);}QTimer::singleShot(500,&w,[&]{w.grab().save(QCoreApplication::applicationDirPath()+"/../.tmp/ui.png");app.exit(0);});});if(app.arguments().contains("--interaction-test"))QTimer::singleShot(600,&w,[&]{
 auto*editor=w.findChild<QLineEdit*>("locationEditor");
 auto*stack=w.findChild<QStackedWidget*>("locationStack");
 auto*grid=w.findChild<QListView*>("fileGrid");
 QAction*edit=nullptr;
 for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+L"))edit=a;
 if(!editor||!stack||!grid||!edit){app.exit(3);return;}
 auto old=editor->text();
 auto*crumb=w.findChild<QWidget*>("breadcrumbs");if(!crumb){app.exit(3);return;}QPoint pos(crumb->width()/2,crumb->height()/2);for(int x=crumb->width()-10;x>0;--x)if(!crumb->childAt(x,pos.y())){pos.setX(x);break;}
 QMouseEvent click(QEvent::MouseButtonRelease,pos,crumb->mapToGlobal(pos),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(crumb,&click);
 bool opened=stack->currentWidget()==editor&&editor->hasFocus();
 editor->setText("/tmp/should-not-navigate");
 QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
 QApplication::sendEvent(editor,&escape);
 bool closed=stack->currentWidget()!=editor&&editor->text()==old&&grid->hasFocus();
 edit->trigger();bool shortcut=stack->currentWidget()==editor&&editor->hasFocus();QApplication::sendEvent(editor,&escape);app.exit(opened&&closed&&shortcut?0:4);
});
if(app.arguments().contains("--archive-clipboard-test")||app.arguments().contains("--archive-copy-stale-test")){
 auto*timer=new QTimer(&w);timer->setInterval(25);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();auto step=std::make_shared<int>(0);
 const auto initial=QDir(app.arguments().value(1)).canonicalPath(),dst=QDir(app.arguments().value(3)).canonicalPath(),scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 if(scratch.isEmpty()||!initial.startsWith(scratch+"/")||!dst.startsWith(scratch+"/"))return 77;
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,step,initial,dst]{
  if(elapsed->elapsed()>12000){fprintf(stderr,"Archive clipboard timeout step=%d\n",*step);app.exit(77);return;}
  auto*g=w.findChild<QListView*>("fileGrid");auto*a=w.findChild<QLineEdit*>("locationEditor");if(!g||!a)return;
  auto find=[&](QString name){auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.value(0);};
  auto action=[&](QString key){for(auto*it:w.actions())if(it->shortcut()==QKeySequence(key)){it->trigger();return true;}return false;};
  auto location=[&](const QString&dest){if(!action("Ctrl+L"))return false;a->setText(dest);QMetaObject::invokeMethod(a,"returnPressed");return true;};
  auto clipboard=[&]{auto*m=QApplication::clipboard()->mimeData();return m&&m->hasFormat("application/x-myfm-archive-items+json")&&QJsonDocument::fromJson(m->data("application/x-myfm-archive-items+json")).array().size()==2&&m->data("application/x-kde-cutselection")=="0"&&!m->hasUrls();};
  auto select=[&]{auto file=find("nested.txt"),folder=find("folder");if(!file.isValid()||!folder.isValid())return false;g->selectionModel()->setCurrentIndex(file,QItemSelectionModel::ClearAndSelect);g->selectionModel()->select(folder,QItemSelectionModel::Select);g->setFocus();return true;};
  if(*step==0){if(a->text()!=initial||!find("outer.zip").isValid())return;if(!location(initial+"/outer.zip/inner.zip/deep")){app.exit(78);return;}++*step;return;}
  if(*step==1&&a->text().endsWith("/inner.zip/deep")&&select()){
   if(app.arguments().contains("--archive-copy-stale-test")){
    const auto original=QDir(initial).filePath("outer.zip"),replaced=QDir(initial).filePath("old.zip"),replacement=QDir(dst).filePath("replacement.zip");
    if(!QFile::rename(original,replaced)||!QFile::rename(replacement,original)){app.exit(84);return;}
    QApplication::clipboard()->setText("unchanged clipboard");
    if(!action("Ctrl+C")||QApplication::clipboard()->text()!="unchanged clipboard"||clipboard()){app.exit(85);return;}
    timer->stop();fprintf(stderr,"ARCHIVE COPY STALE SOURCE REFUSED PASS\n");app.exit(0);return;
   }
   // Ctrl+C must set clipboard synchronously and never launch a picker.
   QApplication::clipboard()->setText("previous clipboard");if(!action("Ctrl+C")||!clipboard()){app.exit(79);return;}
   // Right-click Copy must use the same virtual data (and no export).
   QApplication::clipboard()->setText("newer clipboard");timer->stop();
   QTimer::singleShot(0,&w,[&w]{auto*menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)menu=w.findChild<QMenu*>("fileContextMenu");if(!menu)return;for(auto*item:menu->actions())if(item->text()=="Copy"){item->trigger();break;}menu->close();});
   QMetaObject::invokeMethod(g,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,g->visualRect(find("nested.txt")).center()));timer->start();
   if(!clipboard()||!location(dst)){app.exit(80);return;}++*step;return;
  }
  if(*step==2&&a->text()==dst&&g->isVisible()){if(!action("Ctrl+V")){app.exit(81);return;}++*step;return;}
  if(*step==3&&find("nested.txt").isValid()&&find("folder").isValid()){
   if(!clipboard()){app.exit(82);return;}QApplication::clipboard()->setText("replacement");if(!action("Ctrl+V")||QApplication::clipboard()->text()!="replacement"){app.exit(83);return;}
   timer->stop();fprintf(stderr,"ARCHIVE CLIPBOARD PASS multi-selection Ctrl+C, context Copy, Ctrl+V and replacement\n");app.exit(0);
  }
 });timer->start();
}
if(app.arguments().contains("--archive-extract-ui-test")){
 auto*timer=new QTimer(&w);timer->setInterval(25);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();auto step=std::make_shared<int>(0);
 const auto fixture=app.arguments().value(1);
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,step,fixture]{
  if(elapsed->elapsed()>12000){fprintf(stderr,"archive extract UI timeout step=%d\n",*step);app.exit(151);return;}
  auto*g=w.findChild<QListView*>("fileGrid");if(!g||!g->model())return;
  auto find=[&](const QString &name){auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto trigger=[&](QModelIndex clicked,QString label){
   g->scrollTo(clicked);const auto point=g->visualRect(clicked).center();
   struct State{bool active=true,triggered=false;};auto state=std::make_shared<State>();timer->stop();
   QTimer::singleShot(0,&w,[&w,state,label]{if(!state->active)return;auto*m=w.findChild<QMenu*>("fileContextMenu");if(!m)m=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!m)return;for(auto*a:m->actions())if(a->text()==label&&a->isEnabled()){a->trigger();state->triggered=true;break;}m->close();});
   QMetaObject::invokeMethod(g,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,point));state->active=false;timer->start();return state->triggered;
  };
  auto exists=[&](QString name){return QFileInfo::exists(QDir(fixture).filePath(name));};
  if(*step==0){auto single=find("single.zip"),other=find("other.zip");if(!single.isValid()||!other.isValid())return;
   g->selectionModel()->setCurrentIndex(other,QItemSelectionModel::ClearAndSelect);g->selectionModel()->select(single,QItemSelectionModel::Select);
   if(!trigger(single,"Extract Archive")){app.exit(152);return;}++*step;return;}
  if(*step==1&&exists("solo.txt")&&find("solo.txt").isValid()){
   if(!exists("single.zip")||exists("wrong.txt")){app.exit(153);return;}
   auto i=find("many.zip");if(!i.isValid())return;
   g->selectionModel()->setCurrentIndex(i,QItemSelectionModel::ClearAndSelect);
   if(!trigger(i,"Extract and Trash")){app.exit(154);return;}++*step;return;
  }
  if(*step==2&&exists("many/one")&&exists("many/two")&&!exists("many.zip")){app.exit(0);return;}
 });timer->start();
}
if(app.arguments().contains("--archive-copy-cancel-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.archiveCopyCancelFixture());});
if(app.arguments().contains("--archive-selected-version-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.archiveSelectedVersionFixture());});
if(app.arguments().contains("--archive-partial-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.archivePartialFixture());});
if(app.arguments().contains("--mtp-fail-nav-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpFailedNavigationFixture());});
if(app.arguments().contains("--mtp-route-session-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpRouteSessionFixture());});
if(app.arguments().contains("--mtp-nav-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpNavigationFixture());});
if(app.arguments().contains("--mtp-rw-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpRwFixture());});
if(app.arguments().contains("--mtp-cooperative-owner-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpCooperativeOwnerFixture());});
if(app.arguments().contains("--mtp-read-retry-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpReadRetryFixture());});
if(app.arguments().contains("--mtp-cut-retention-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpCutRetentionFixture());});
if(app.arguments().contains("--mtp-tree-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpTreeUiFixture());});
if(app.arguments().contains("--mtp-properties-ui-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpPropertiesUiFixture());});
if(app.arguments().contains("--mtp-clipboard-routing-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.mtpClipboardRoutingFixture());});
if(app.arguments().contains("--archive-ui-test")){
 auto*timer=new QTimer(&w);timer->setInterval(25);auto start=std::make_shared<QElapsedTimer>();start->start();auto step=std::make_shared<int>(0);auto mtpLast=std::make_shared<QString>();
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,start,step,mtpLast]{
  if(start->elapsed()>10000){fprintf(stderr,"archive UI timeout step=%d\n",*step);app.exit(71);return;}
  auto*g=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");if(!g||!address)return;
  auto find=[&](QString name){auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto click=[&](QModelIndex i){g->scrollTo(i);auto p=g->visualRect(i).center();QMouseEvent press(QEvent::MouseButtonPress,p,g->viewport()->mapToGlobal(p),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(g->viewport(),&press);QMouseEvent release(QEvent::MouseButtonRelease,p,g->viewport()->mapToGlobal(p),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(g->viewport(),&release);QMouseEvent twice(QEvent::MouseButtonDblClick,p,g->viewport()->mapToGlobal(p),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(g->viewport(),&twice);QApplication::sendEvent(g->viewport(),&release);};
  auto copyLocation=[&](QModelIndex clicked,QString expected){
   // Invoke the real menu/action. Stop the test's own polling timer while
   // the modal QMenu event loop is running and keep callback state owned.
   struct CopyState{bool active=true,copied=false;};auto state=std::make_shared<CopyState>();timer->stop();
   QApplication::clipboard()->setText(QStringLiteral("archive-clipboard-sentinel"));
   QTimer::singleShot(0,&w,[&w,state]{if(!state->active)return;auto*m=w.findChild<QMenu*>("fileContextMenu");if(!m)m=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!m)return;for(auto*a:m->actions())if(a->text()=="Copy Location"){a->trigger();state->copied=true;break;}m->close();});
   QMetaObject::invokeMethod(g,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,g->visualRect(clicked).center()));state->active=false;timer->start();
   return state->copied&&QApplication::clipboard()->text()==expected;
  };
  if(*step==0){if(address->property("myfmRoute").toString().startsWith("mtp:/")){for(const auto&folder:{QStringLiteral("Storage"),QStringLiteral("Owned")}){auto i=find(folder);if(i.isValid()){if(*mtpLast!=address->property("myfmRoute").toString()){*mtpLast=address->property("myfmRoute").toString();click(i);}return;}}}auto i=find("outer.zip");if(!i.isValid())return;click(i);++*step;return;}
  if(*step==1&&address->text().endsWith("outer.zip/")&&find("folder").isValid()&&find("readme.txt").isValid()){
   // Right click a selected row that is not the current row; the clicked
   // folder, not the other selected file, must be the menu's target.
   auto folder=find("folder");g->scrollTo(folder);g->selectionModel()->setCurrentIndex(find("readme.txt"),QItemSelectionModel::ClearAndSelect);g->selectionModel()->select(folder,QItemSelectionModel::Select);
   if(!copyLocation(folder,address->text()+"folder")){app.exit(72);return;}click(folder);++*step;return;
  }
  if(*step==2&&find("inner.zip").isValid()){click(find("inner.zip"));++*step;return;}
  if(*step==3&&find("deep").isValid()){click(find("deep"));++*step;return;}
  if(*step==4&&find("nested.txt").isValid()){
   const auto shown=address->text();if(!shown.endsWith("outer.zip/folder/inner.zip/deep")||shown.startsWith("archive:/")||shown.contains("member-")){app.exit(72);return;}
   const auto initial=app.arguments().value(1);if(initial.startsWith('/')){const auto outer=QDir(initial).filePath("outer.zip");if(shown!=outer+"/folder/inner.zip/deep"){app.exit(72);return;}auto*crumb=w.findChild<QWidget*>("breadcrumbs");if(!crumb){app.exit(72);return;}QStringList labels;for(auto*b:crumb->findChildren<QToolButton*>(QString(),Qt::FindDirectChildrenOnly))labels<<b->text();if(!labels.contains(QFileInfo(initial).fileName())||!labels.contains("outer.zip")||!labels.contains("inner.zip")){app.exit(72);return;}}

   auto member=find("nested.txt");g->scrollTo(member);g->selectionModel()->setCurrentIndex(member,QItemSelectionModel::ClearAndSelect);
   if(!copyLocation(member,shown+"/nested.txt")){app.exit(72);return;}
   QAction*edit=nullptr;for(auto*a:w.findChildren<QAction*>())if(a->shortcut()==QKeySequence("Ctrl+L"))edit=a;if(!edit){app.exit(72);return;}
   edit->trigger();if(address->text()!=shown){app.exit(72);return;}address->setText(shown+"/wrong");QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);QApplication::sendEvent(address,&escape);if(address->text()!=shown||address->isVisible()){app.exit(72);return;}
   edit->trigger();address->setText(shown.left(shown.size()-4));QMetaObject::invokeMethod(address,"returnPressed");++*step;return;
  }
  if(*step==5&&find("deep").isValid()&&address->text().endsWith("outer.zip/folder/inner.zip/")){for(auto*a:w.findChildren<QAction*>())if(a->shortcut()==QKeySequence("Alt+Left")){a->trigger();++*step;return;}app.exit(72);return;}
  if(*step==6&&find("nested.txt").isValid()&&address->text().endsWith("/deep")){for(auto*a:w.findChildren<QAction*>())if(a->shortcut()==QKeySequence("Alt+Up")){a->trigger();++*step;return;}app.exit(72);return;}
  if(*step==7&&find("deep").isValid()){timer->stop();w.grab().save(QCoreApplication::applicationDirPath()+"/../.tmp/archive-ui.png");fprintf(stderr,"archive UI actual double-click nested ZIP directories and Up passed\n");app.exit(0);}
 });timer->start();
}
if(app.arguments().contains("--mtp-close-test"))QTimer::singleShot(120,&w,[&]{w.close();app.exit(0);});
if(app.arguments().contains("--shutdown-test"))QTimer::singleShot(120,&w,[&]{
 QAction*find=nullptr;for(auto*a:w.findChildren<QAction*>())if(a->shortcut()==QKeySequence("Ctrl+F"))find=a;if(!find){app.exit(78);return;}find->trigger();for(auto*d:w.findChildren<QDialog*>())if(d->windowTitle()=="Search files"){if(auto*q=d->findChild<QLineEdit*>())q->setText("example");}QTimer::singleShot(180,&w,[&]{w.close();app.exit(0);});
});
if(app.arguments().contains("--dialog-size-test"))QTimer::singleShot(650,&w,[&]{w.resize(900,620);w.openDialogSizeFixtures();QTimer::singleShot(250,&w,[&]{auto*search=w.findChild<QDialog*>("searchDialog");auto*rename=w.findChild<QDialog*>("bulkRenameDialog");if(!search||!rename){app.exit(94);return;}for(auto*d:{search,rename}){const auto bound=dialogInitialBound(d,&w);if(d->parentWidget()!=&w||d->windowType()!=Qt::Dialog||d->isMaximized()||d->isFullScreen()||d->width()>bound.width()+2||d->height()>bound.height()+2){fprintf(stderr,"DIALOG_SIZE invalid %s actual=%dx%d bound=%dx%d\n",qPrintable(d->objectName()),d->width(),d->height(),bound.width(),bound.height());app.exit(95);return;}fprintf(stderr,"DIALOG_SIZE %s %dx%d parent=%dx%d\n",qPrintable(d->objectName()),d->width(),d->height(),w.width(),w.height());d->close();}app.exit(0);});});
if(app.arguments().contains("--pending-rename-test"))QTimer::singleShot(900,&w,[&]{
 auto*grid=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");QAction*edit=nullptr,*rename=nullptr;for(auto*a:w.actions()){if(a->shortcut()==QKeySequence("Ctrl+L"))edit=a;if(a->shortcut()==QKeySequence("F2"))rename=a;}
 if(!grid||!address||!edit||!rename){app.exit(112);return;}
 auto start=[grid,rename]()->QWidget*{auto rows=grid->model()->match(grid->model()->index(0,0),Qt::DisplayRole,QStringLiteral("same.txt"),1,Qt::MatchExactly);if(rows.isEmpty())return nullptr;grid->setFocus();grid->selectionModel()->setCurrentIndex(rows.first(),QItemSelectionModel::ClearAndSelect);rename->trigger();return grid->findChild<QWidget*>("myfmInlineRenameEditor");};
 auto*editor=start();if(!editor){app.exit(113);return;}if(auto*wrapped=dynamic_cast<WrappedRenameEditor*>(editor))wrapped->setPlainText("stale.txt");else qobject_cast<QLineEdit*>(editor)->setText("stale.txt");
 const auto source=QFileInfo(app.arguments().value(1)).absoluteFilePath(),target=QFileInfo(app.arguments().value(2)).absoluteFilePath();
 edit->trigger();address->setText(target);QMetaObject::invokeMethod(address,"returnPressed");
 QTimer::singleShot(1250,&w,[&,source,target,address,grid,start]{if(auto*stale=grid->findChild<QWidget*>("myfmInlineRenameEditor")){QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QApplication::sendEvent(stale,&enter);}
 if(address->text()!=target||!QFileInfo::exists(QDir(source).filePath("same.txt"))||!QFileInfo::exists(QDir(target).filePath("same.txt"))||QFileInfo::exists(QDir(source).filePath("stale.txt"))||QFileInfo::exists(QDir(target).filePath("stale.txt"))){app.exit(114);return;}
 auto*current=start();if(!current){app.exit(115);return;}if(auto*wrapped=dynamic_cast<WrappedRenameEditor*>(current))wrapped->setPlainText("renamed.txt");else qobject_cast<QLineEdit*>(current)->setText("renamed.txt");QKeyEvent enter(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);QApplication::sendEvent(current,&enter);
 QTimer::singleShot(800,&w,[&,source,target]{if(!QFileInfo::exists(QDir(source).filePath("same.txt"))||QFileInfo::exists(QDir(target).filePath("same.txt"))||!QFileInfo::exists(QDir(target).filePath("renamed.txt"))){app.exit(116);return;}fprintf(stderr,"PENDING_RENAME PASS canceled stale editor and normal destination rename\n");app.exit(0);});});
});

if(app.arguments().contains("--wrapped-inline-rename-test"))QTimer::singleShot(900,&w,[&]{
 auto*g=w.findChild<QListView*>("fileGrid");QAction*rename=nullptr;
 for(auto*a:w.actions())if(a->shortcut()==QKeySequence("F2"))rename=a;
 if(!g||!rename){app.exit(250);return;}
 const auto dir=app.arguments().value(1),original=app.arguments().value(2);
 auto settle=[](int ms=30){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();};
 auto find=[&](const QString&name){const auto matches=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return matches.isEmpty()?QModelIndex():matches.first();};
 auto editor=[&]()->WrappedRenameEditor*{for(auto*e:g->findChildren<QPlainTextEdit*>("myfmInlineRenameEditor"))if(e->isVisible())return dynamic_cast<WrappedRenameEditor*>(e);return nullptr;};
 auto click=[&](QPoint p,Qt::KeyboardModifiers mods=Qt::NoModifier){const auto global=g->viewport()->mapToGlobal(p);QMouseEvent press(QEvent::MouseButtonPress,p,global,Qt::LeftButton,Qt::LeftButton,mods);QApplication::sendEvent(g->viewport(),&press);QMouseEvent release(QEvent::MouseButtonRelease,p,global,Qt::LeftButton,Qt::NoButton,mods);QApplication::sendEvent(g->viewport(),&release);settle();};
 auto key=[&](QWidget*e,int k){QKeyEvent event(QEvent::KeyPress,k,Qt::NoModifier);QApplication::sendEvent(e,&event);settle();};
 const int slow=QApplication::doubleClickInterval()+60;
 const auto row=find(original),other=find("other.txt");if(!row.isValid()||!other.isValid()){app.exit(251);return;}
 w.resize(820,620);settle(250);g->scrollTo(row);g->setFocus();settle();
 auto label=GridDelegate::labelRect(g->visualRect(row),g->iconSize().width());
 const QPoint text(label.center().x(),label.top()+QFontMetrics(g->font()).lineSpacing()/2);
 const auto cell=g->visualRect(row);const QPoint icon(cell.center().x(),cell.top()+g->iconSize().height()/2);
 g->selectionModel()->clearSelection();click(text);if(editor()){app.exit(252);return;}
 settle(slow);click(icon);if(editor()){app.exit(253);return;} // selected icon is not a rename
 settle(slow);click(text,Qt::ControlModifier);if(editor()){app.exit(254);return;}
 g->selectionModel()->clearSelection();click(text);click(text);if(editor()){app.exit(255);return;} // fast pair not rename
 settle(slow);g->selectionModel()->select(other,QItemSelectionModel::Select);click(text);if(editor()){app.exit(256);return;}
 g->selectionModel()->clearSelection();click(text);settle(slow);click(text);
 auto*e=editor();if(!e){app.exit(257);return;}settle();
 const auto oldStem=original.left(original.lastIndexOf('.'));
 if(e->name()!=original||e->textCursor().selectedText()!=oldStem||
    e->document()->firstBlock().layout()->lineCount()<2||g->visualRect(row)!=cell||
    e->geometry()!=label.adjusted(-1,-1,1,1)){app.exit(258);return;}
 e->setName("should-not-exist.txt");key(e,Qt::Key_Escape);
 if(editor()||!QFileInfo::exists(QDir(dir).filePath(original))||QFileInfo::exists(QDir(dir).filePath("should-not-exist.txt"))){app.exit(259);return;}
 g->setFocus();g->selectionModel()->setCurrentIndex(row,QItemSelectionModel::ClearAndSelect);rename->trigger();settle();e=editor();if(!e){app.exit(260);return;}
 // Offscreen/isolated clipboard; paste replaces only the stem and cannot
 // insert actual newline separators into the visual wrapped filename.
 QApplication::clipboard()->setText("renamed\nwrapped");e->paste();
 if(e->name()!="renamed wrapped.txt"){fprintf(stderr,"WRAPPED_RENAME bad paste: %s\n",qPrintable(e->name()));app.exit(261);return;}
 key(e,Qt::Key_Return);
 for(int i=0;i<40&&!QFileInfo::exists(QDir(dir).filePath("renamed wrapped.txt"));++i)settle(50);
 if(QFileInfo::exists(QDir(dir).filePath(original))||!QFileInfo::exists(QDir(dir).filePath("renamed wrapped.txt"))){app.exit(262);return;}
 // Real double-click event sequence must keep the existing folder-open
 // behavior, not activate a rename with the second click.
 const auto folder=find("double-click-folder");if(!folder.isValid()){app.exit(263);return;}
 g->scrollTo(folder);settle();const auto pt=GridDelegate::labelRect(g->visualRect(folder),g->iconSize().width()).topLeft()+QPoint(10,5);
 click(pt);const auto global=g->viewport()->mapToGlobal(pt);
 QMouseEvent dbl(QEvent::MouseButtonDblClick,pt,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(g->viewport(),&dbl);
 QMouseEvent rel(QEvent::MouseButtonRelease,pt,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(g->viewport(),&rel);
 for(int i=0;i<40&&!find("inside.txt").isValid();++i)settle(50);
 if(editor()||!find("inside.txt").isValid()){app.exit(264);return;}
 fprintf(stderr,"WRAPPED_RENAME PASS live wrapping, unchanged geometry, extension selection, slow/fast/icon/modifier/multiselect, Escape, F2, paste/Enter commit and double-click open\n");app.exit(0);
});
if(app.arguments().contains("--comfortable-grid-test"))QTimer::singleShot(1000,&w,[&]{
 auto*g=w.findChild<QListView*>("fileGrid");if(!g||g->model()->rowCount()!=5||g->iconSize().width()!=64){app.exit(170);return;}
 QFontMetrics font(g->font());int newlyFit=0,fit=0;QStringList metrics;
 for(int i=0;i<5;++i){auto name=g->model()->index(i,0).data().toString();const int advance=font.horizontalAdvance(name);metrics<<name+":"+QString::number(advance);if(advance>90&&advance<=102)++newlyFit;if(advance<=102)++fit;}
 for(int width:{900,1120,680}){
  w.resize(width,620);QApplication::processEvents();g->doItemsLayout();QApplication::processEvents();
  const auto first=g->visualRect(g->model()->index(0,0));int columns=1;while(columns<5&&g->visualRect(g->model()->index(columns,0)).y()==first.y())++columns;
  if(first.width()<116||(width>=900&&(columns!=5||first.width()!=116))||(width==680&&columns>=5)){fprintf(stderr,"COMFORT_GRID bad width %d actual=%d cols=%d\n",width,first.width(),columns);app.exit(171);return;}
  for(int i=0;i<5;++i){const auto r=g->visualRect(g->model()->index(i,0)),column=g->visualRect(g->model()->index(i%columns,0)),row=g->visualRect(g->model()->index(i/columns*columns,0));if(r.x()!=column.x()||r.width()!=first.width()||r.y()!=row.y()||r.height()!=row.height()){app.exit(172);return;}}
  if(width>=900&&fit==5&&first.height()!=64+font.lineSpacing()+22){app.exit(173);return;}
  w.grab().save(QCoreApplication::applicationDirPath()+"/../.tmp/comfortable-grid-"+QString::number(width)+".png");
  fprintf(stderr,"COMFORT_GRID width=%d viewport=%d cell=%dx%d cols=%d\n",width,g->viewport()->width(),first.width(),first.height(),columns);
 }
 fprintf(stderr,"COMFORT_GRID PASS natural folder text widths %s; newly one-line=%d total fit=%d\n",qPrintable(metrics.join("; ")),newlyFit,fit);app.exit(0);
});
if(app.arguments().contains("--hidden-ui-test")){
 auto*g=w.findChild<QListView*>("fileGrid");const auto source=app.arguments().value(1),usage=app.arguments().value(2),log=app.arguments().value(3);const auto scratch=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
 if(!g||!QFileInfo(scratch).fileName().startsWith("hidden-ui-")||!source.startsWith(scratch+"/")||!usage.startsWith(scratch+"/")||!log.startsWith(scratch+"/"))return 157;
 auto countScans=[log,source]{QFile f(log);if(!f.open(QIODevice::ReadOnly))return 0;return int(f.readAll().split('\n').count(source.toUtf8()));};
 auto create=[source](QString leaf){QFile f(QDir(source).filePath(leaf));return f.open(QIODevice::WriteOnly|QIODevice::NewOnly)&&f.write("owned")==5;};
 auto hidden=std::make_shared<bool>(false);auto hiddenSignals=std::make_shared<int>(0);auto observed=[hidden,hiddenSignals]{if(*hidden)++*hiddenSignals;};
 QObject::connect(g->model(),&QAbstractItemModel::dataChanged,&w,[observed]{observed();});QObject::connect(g->model(),&QAbstractItemModel::rowsInserted,&w,[observed]{observed();});QObject::connect(g->model(),&QAbstractItemModel::rowsRemoved,&w,[observed]{observed();});QObject::connect(g->model(),&QAbstractItemModel::modelReset,&w,observed);
 auto*timer=new QTimer(&w);timer->setInterval(40);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();auto stage=std::make_shared<int>(0),scans=std::make_shared<int>(0),initialRows=std::make_shared<int>(0);auto tick=std::make_shared<qint64>(0);auto summaryText=std::make_shared<QString>();auto sibling=std::make_shared<QPointer<QWidget>>();
 auto exposed=[&w]{return w.windowHandle()&&w.windowHandle()->isExposed();};
 QObject::connect(timer,&QTimer::timeout,&w,[&,g,source,usage,log,countScans,create,hidden,hiddenSignals,timer,elapsed,stage,scans,initialRows,tick,summaryText,sibling,exposed]{
  if(elapsed->elapsed()>20000){fprintf(stderr,"HIDDEN_UI timeout stage=%d scans=%d hiddenSignals=%d\n",*stage,countScans(),*hiddenSignals);app.exit(158);return;}
  switch(*stage){
  case 0:{auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,QStringLiteral("keep.txt"),1,Qt::MatchExactly);if(!exposed()||rows.isEmpty()||g->model()->rowCount()!=49||elapsed->elapsed()<500)return;g->selectionModel()->setCurrentIndex(rows.first(),QItemSelectionModel::ClearAndSelect);*initialRows=g->model()->rowCount();*scans=countScans();w.hide();*hidden=true;*tick=elapsed->elapsed();++*stage;break;}
  case 1:if(!exposed()&&elapsed->elapsed()-*tick>100){if(!create("hidden-one.txt")){app.exit(159);return;}*tick=elapsed->elapsed();++*stage;}break;
  case 2:if(elapsed->elapsed()-*tick>180){if(!create("hidden-two.txt")){app.exit(160);return;}*tick=elapsed->elapsed();++*stage;}break;
  case 3:if(elapsed->elapsed()-*tick>180){if(!create("hidden-three.txt")){app.exit(161);return;}*tick=elapsed->elapsed();++*stage;}break;
  case 4:if(elapsed->elapsed()-*tick>650){if(exposed()||countScans()!=*scans||*hiddenSignals||g->model()->rowCount()!=*initialRows){fprintf(stderr,"HIDDEN_UI hidden scan/signal violation %d %d\n",countScans(),*hiddenSignals);app.exit(162);return;}*hidden=false;w.show();++*stage;}break;
  case 5:if(exposed()&&g->model()->rowCount()==*initialRows+3){if(countScans()!=*scans+1||g->currentIndex().data().toString()!="keep.txt"||!g->selectionModel()->isSelected(g->currentIndex())){app.exit(163);return;}*tick=elapsed->elapsed();++*stage;}break;
  case 6:if(elapsed->elapsed()-*tick>500){if(countScans()!=*scans+1){app.exit(164);return;}auto*other=new QWidget;other->setAttribute(Qt::WA_DeleteOnClose);other->resize(200,120);other->show();other->activateWindow();*sibling=other;*tick=elapsed->elapsed();++*stage;}break;
  case 7:if(elapsed->elapsed()-*tick>200){if(!exposed()){if(*sibling)(*sibling)->close();w.activateWindow();++*stage;break;}if(!create("unfocused.txt")){app.exit(165);return;}++*stage;break;}
  case 8:if(!*sibling||g->model()->rowCount()==*initialRows+4){if(*sibling)(*sibling)->close();w.activateWindow();w.openUsage(usage,false);auto*summary=w.findChild<QLabel*>("usageSummary");if(!summary){app.exit(166);return;}*summaryText=summary->text();w.hide();*tick=elapsed->elapsed();++*stage;}break;
  case 9:{auto*summary=w.findChild<QLabel*>("usageSummary");auto*tree=w.findChild<QTreeView*>("usageTree");if(!summary||!tree)return;if(exposed()||summary->text()!=*summaryText){app.exit(167);return;}if(tree->model()->rowCount()>=2048){w.show();++*stage;}break;}
  case 10:{auto*summary=w.findChild<QLabel*>("usageSummary");auto*tree=w.findChild<QTreeView*>("usageTree");if(exposed()&&summary&&tree&&summary->text().startsWith("Complete")&&tree->model()->rowCount()==2200){fprintf(stderr,"HIDDEN_UI PASS hidden hiddenSignals=%d resumed scans=1 usage rows=%d\n",*hiddenSignals,tree->model()->rowCount());timer->stop();app.exit(0);}break;}
  }
 });timer->start();
}
if(app.arguments().contains("--watcher-location-test"))QTimer::singleShot(900,&w,[&]{
 auto*g=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");auto*crumbs=w.findChild<QWidget*>("breadcrumbs");QAction*edit=nullptr;for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+L"))edit=a;
 const auto source=QDir(app.arguments().value(1)).canonicalPath(),target=QDir(app.arguments().value(2)).canonicalPath(),scratch=QDir(QCoreApplication::applicationDirPath()+"/..").canonicalPath();
 if(!g||!address||!crumbs||!edit||!QFileInfo(scratch).fileName().startsWith("model-pref-")||!source.startsWith(scratch+"/")||!target.startsWith(scratch+"/")){app.exit(148);return;}
 const auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,QStringLiteral("keep.txt"),1,Qt::MatchExactly);if(rows.isEmpty()){app.exit(149);return;}g->selectionModel()->setCurrentIndex(rows.first(),QItemSelectionModel::ClearAndSelect);
 QVector<QPointer<QWidget>> widgets;for(auto*child:crumbs->findChildren<QWidget*>(QString(),Qt::FindDirectChildrenOnly))widgets.append(child);if(widgets.isEmpty()){app.exit(150);return;}
 edit->trigger();address->setText(target);address->setCursorPosition(target.size()/2);const int cursor=address->cursorPosition();
 QFile changed(QDir(source).filePath("watcher-change.txt"));if(!changed.open(QIODevice::WriteOnly|QIODevice::NewOnly)){app.exit(151);return;}changed.write("owned");changed.close();
 auto*timer=new QTimer(&w);timer->setInterval(35);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
 QObject::connect(timer,&QTimer::timeout,&w,[&,g,address,crumbs,edit,source,target,cursor,widgets,timer,elapsed]{
  if(elapsed->elapsed()>4000){app.exit(152);return;}
  if(g->model()->match(g->model()->index(0,0),Qt::DisplayRole,QStringLiteral("watcher-change.txt"),1,Qt::MatchExactly).isEmpty())return;
  const auto current=crumbs->findChildren<QWidget*>(QString(),Qt::FindDirectChildrenOnly);if(!address->isVisible()||address->text()!=target||address->cursorPosition()!=cursor||current.size()!=widgets.size()||!g->selectionModel()->isSelected(g->currentIndex())||g->currentIndex().data().toString()!="keep.txt"){app.exit(153);return;}for(const auto&child:widgets)if(!child||!current.contains(child.data())){app.exit(154);return;}
  timer->stop();QMetaObject::invokeMethod(address,"returnPressed");
  QTimer::singleShot(1050,&w,[&,g,address,edit,target,widgets]{if(address->text()!=target||address->isVisible()||g->model()->match(g->model()->index(0,0),Qt::DisplayRole,QStringLiteral("next.txt"),1,Qt::MatchExactly).isEmpty()){app.exit(155);return;}edit->trigger();address->copy();if(QApplication::clipboard()->text()!=target){app.exit(156);return;}fprintf(stderr,"WATCHER_LOCATION PASS retained %lld breadcrumb widgets, editor/cursor/selection and copy/navigation\n",static_cast<long long>(widgets.size()));app.exit(0);});
 });timer->start();
});
if(app.arguments().contains("--pending-tab-history-test")){
 auto*g=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");auto*tabs=w.findChild<QTabBar*>();
 QAction*edit=nullptr,*newTab=nullptr,*back=nullptr,*forward=nullptr;for(auto*a:w.findChildren<QAction*>()){const auto k=a->shortcut();if(k==QKeySequence("Ctrl+L"))edit=a;if(k==QKeySequence("Ctrl+T"))newTab=a;if(k==QKeySequence("Alt+Left"))back=a;if(k==QKeySequence("Alt+Right"))forward=a;}
 if(!g||!address||!tabs||!edit||!newTab||!back||!forward){fprintf(stderr,"PENDING_TAB widgets %d %d %d actions %d %d %d %d\n",bool(g),bool(address),bool(tabs),bool(edit),bool(newTab),bool(back),bool(forward));return 117;}
 const auto a=app.arguments().value(1),b=app.arguments().value(2),c=app.arguments().value(3),d=app.arguments().value(4),missing=app.arguments().value(5);
 auto rows=[g](const QString&name){return g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);};
 auto at=[g,address,rows](const QString&p,const QString&leaf){const auto r=rows(leaf);return address->text()==p&&!r.isEmpty()&&(g->model()->flags(r.first())&Qt::ItemIsEditable);};
 auto nav=[address,edit](const QString&p){edit->trigger();address->setText(p);QMetaObject::invokeMethod(address,"returnPressed");};
 auto selectSame=[g,rows]{auto x=rows("same.txt");if(x.isEmpty())return false;g->selectionModel()->setCurrentIndex(x.first(),QItemSelectionModel::ClearAndSelect);return true;};
 auto*timer=new QTimer(&w);timer->setInterval(35);auto stage=std::make_shared<int>(0);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();auto backAt=std::make_shared<qint64>(0);const auto marker=QFileInfo(a).absolutePath()+"/fail-back",seen=marker+".seen",invalidate=a+"/invalidate.txt";
 QObject::connect(timer,&QTimer::timeout,&w,[&,a,b,c,d,missing,g,tabs,newTab,back,forward,rows,at,nav,selectSame,stage,elapsed,timer,backAt,marker,seen,invalidate]{
  if(elapsed->elapsed()>18000){fprintf(stderr,"PENDING_TAB timeout step=%d\n",*stage);app.exit(118);return;}
  switch(*stage){
  case 0:if(at(a,"a.txt")){newTab->trigger();++*stage;}break;
  case 1:if(tabs->count()==2&&tabs->currentIndex()==1&&at(a,"a.txt")){nav(b);++*stage;}break;
  case 2:if(at(b,"b.txt")){tabs->setCurrentIndex(0);++*stage;}break;
  case 3:if(at(a,"a.txt")){if(!selectSame()){app.exit(119);return;}nav(c);tabs->setCurrentIndex(1);++*stage;}break;
  case 4:if(at(b,"b.txt")){tabs->setCurrentIndex(0);++*stage;}break;
  case 5:if(at(c,"c.txt")){if(g->selectionModel()->hasSelection()||!back->isEnabled()){app.exit(120);return;}back->trigger();++*stage;}break;
  case 6:if(at(a,"a.txt")){if(!selectSame()){app.exit(121);return;}nav(missing);tabs->setCurrentIndex(1);++*stage;}break;
  case 7:if(at(b,"b.txt")){tabs->setCurrentIndex(0);++*stage;}break;
  case 8:if(at(a,"a.txt")&&g->selectionModel()->isSelected(g->currentIndex())&&g->currentIndex().data().toString()=="same.txt"){if(back->isEnabled()||!forward->isEnabled()){app.exit(122);return;}nav(c);tabs->setCurrentIndex(1);++*stage;}break;
  case 9:if(at(b,"b.txt")){tabs->setCurrentIndex(0);nav(d);++*stage;}break;
  case 10:if(at(d,"d.txt")){if(g->selectionModel()->hasSelection()||!back->isEnabled()||forward->isEnabled()){app.exit(123);return;}back->trigger();++*stage;}break;
  case 11:if(at(a,"a.txt")){if(!forward->isEnabled()||back->isEnabled()){app.exit(124);return;}forward->trigger();++*stage;}break;
  case 12:if(at(d,"d.txt")){if(forward->isEnabled()||!back->isEnabled()){app.exit(125);return;}QFile fail(marker),change(invalidate);if(!fail.open(QIODevice::WriteOnly|QIODevice::NewOnly)||!change.open(QIODevice::WriteOnly|QIODevice::NewOnly)){app.exit(126);return;}fail.close();change.write("owned");change.close();*backAt=elapsed->elapsed();++*stage;}break;
  case 13:if(elapsed->elapsed()-*backAt>450){back->trigger();++*stage;}break;
  case 14:if(QFileInfo::exists(seen)&&at(d,"d.txt")){if(!back->isEnabled()||forward->isEnabled()){app.exit(127);return;}QFile::remove(marker);QFile::remove(invalidate);back->trigger();++*stage;}break;
  case 15:if(at(a,"a.txt")){if(back->isEnabled()||!forward->isEnabled()){app.exit(128);return;}fprintf(stderr,"PENDING_TAB PASS resumed intent, fallback selection, exact Back/Forward, rapid supersede and failed Back retry\n");timer->stop();app.exit(0);}break;
  }
 });timer->start();
}
if(app.arguments().contains("--keyboard-actions-test"))QTimer::singleShot(220,&w,[&]{
 const auto root=QDir(qEnvironmentVariable("MYFM_KEYBOARD_TEST_ROOT")).canonicalPath(),source=QDir(app.arguments().value(1)).canonicalPath(),home=QDir::homePath();
 if(root.isEmpty()||source.isEmpty()||!source.startsWith(root+"/")||!home.startsWith(root+"/")){app.exit(460);return;}
 auto*g=w.findChild<QListView*>("fileGrid");auto*side=w.findChild<QTreeWidget*>("placesSidebar");auto*address=w.findChild<QLineEdit*>("locationEditor");if(!g||!side||!address){app.exit(461);return;}
 auto wait=[&](auto predicate){QElapsedTimer elapsed;elapsed.start();while(!predicate()&&elapsed.elapsed()<5000){QEventLoop loop;QTimer::singleShot(10,&loop,&QEventLoop::quit);loop.exec();}return predicate();};
 auto find=[&](const QString&name){auto matches=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return matches.value(0);};
 auto key=[&](QWidget*target,int code,Qt::KeyboardModifiers mods={}){QKeyEvent down(QEvent::KeyPress,code,mods),up(QEvent::KeyRelease,code,mods);QApplication::sendEvent(target,&down);QApplication::sendEvent(target,&up);QApplication::processEvents();};
 if(!wait([&]{return find("keep.txt").isValid()&&find("child").isValid();})){app.exit(462);return;}
 w.activateWindow();g->setFocus();QApplication::processEvents();
 const auto keep=find("keep.txt");g->selectionModel()->setCurrentIndex(keep,QItemSelectionModel::ClearAndSelect);g->selectionModel()->clearSelection();
 if(g->selectionModel()->hasSelection()||g->currentIndex()!=keep){app.exit(463);return;}
 // A regression must not hang on or approve an unexpected confirmation.
 bool unexpected=false;QTimer trap;trap.setInterval(10);QObject::connect(&trap,&QTimer::timeout,&w,[&]{for(auto*widget:QApplication::topLevelWidgets())if(auto*d=qobject_cast<QDialog*>(widget);d&&d->isVisible()&&d->parentWidget()==&w){unexpected=true;d->reject();}});trap.start();
 key(g,Qt::Key_Delete,Qt::ShiftModifier);key(g,Qt::Key_Delete);key(g,Qt::Key_F2);
 QElapsedTimer settle;settle.start();wait([&]{return settle.elapsed()>220;});trap.stop();
 if(unexpected||!QFileInfo::exists(QDir(source).filePath("keep.txt"))||g->findChild<QWidget*>("myfmInlineRenameEditor")){app.exit(464);return;}
 const auto child=find("child");g->selectionModel()->setCurrentIndex(child,QItemSelectionModel::ClearAndSelect);g->setFocus();key(g,Qt::Key_Enter,Qt::KeypadModifier);
 if(!wait([&]{return address->text()==QDir(source).filePath("child");})){fprintf(stderr,"KEYBOARD keypad Enter did not navigate\n");app.exit(465);return;}
 QTreeWidgetItem*homeItem=nullptr;for(QTreeWidgetItemIterator i(side);*i;++i)if((*i)->data(0,Qt::UserRole).toString()==home){homeItem=*i;break;}
 if(!homeItem){app.exit(466);return;}side->setCurrentItem(homeItem);side->setFocus();key(side,Qt::Key_Return);
 if(!wait([&]{return address->text()==home&&find("home-marker").isValid();})){fprintf(stderr,"KEYBOARD sidebar Return did not navigate\n");app.exit(467);return;}
 fprintf(stderr,"KEYBOARD_ACTIONS PASS deselected current no destructive/rename activation, keypad Enter and sidebar keyboard route\n");app.exit(0);
});
if(app.arguments().contains("--pending-navigation-test"))QTimer::singleShot(900,&w,[&]{auto*grid=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");if(!grid||!address){app.exit(108);return;}auto rows=grid->model()->match(grid->model()->index(0,0),Qt::DisplayRole,QStringLiteral("keep.txt"),1,Qt::MatchExactly);if(rows.isEmpty()){app.exit(109);return;}grid->selectionModel()->setCurrentIndex(rows.first(),QItemSelectionModel::ClearAndSelect);QAction*edit=nullptr,*del=nullptr;for(auto*a:w.actions()){if(a->shortcut()==QKeySequence("Ctrl+L"))edit=a;if(a->shortcut()==QKeySequence("Delete"))del=a;}if(!edit||!del){app.exit(110);return;}const auto source=QFileInfo(app.arguments().value(1)).absoluteFilePath(),target=QFileInfo(app.arguments().value(2)).absoluteFilePath();edit->trigger();address->setText(target);QMetaObject::invokeMethod(address,"returnPressed");del->trigger();QTimer::singleShot(1200,&w,[&,source,target,address]{if(!QFileInfo::exists(QDir(source).filePath("keep.txt"))||address->text()!=target){fprintf(stderr,"PENDING_NAV stale mutation or destination not committed\n");app.exit(111);return;}fprintf(stderr,"PENDING_NAV PASS retained stale source, committed destination\n");app.exit(0);});});
if(app.arguments().contains("--usage-context-scope-test")){
 const auto source=app.arguments().value(2),target=app.arguments().value(3);
 auto*timer=new QTimer(&w);timer->setInterval(40);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
 QObject::connect(timer,&QTimer::timeout,&w,[&,source,target,timer,elapsed]{
  if(elapsed->elapsed()>8000){app.exit(129);return;}auto*tree=w.findChild<QTreeView*>("usageTree");auto*address=w.findChild<QLineEdit*>("locationEditor");if(!tree||!address)return;
  auto rows=tree->model()->match(tree->model()->index(0,0),Qt::DisplayRole,QStringLiteral("owned-old.txt"),1,Qt::MatchExactly);if(rows.isEmpty())return;
  QAction*edit=nullptr;for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+L"))edit=a;if(!edit){app.exit(130);return;}
  timer->stop();auto idx=rows.first();tree->scrollTo(idx);tree->selectionModel()->setCurrentIndex(idx,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
  QTimer::singleShot(100,&w,[&,source,target,address,edit,tree]{
   auto*menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu){app.exit(131);return;}QPointer<QAction> stale;
   for(auto*a:menu->actions())if(a->text()=="Move to Trash")stale=a;
   if(!stale||!stale->isEnabled()){menu->close();app.exit(132);return;}
   edit->trigger();address->setText(target);QMetaObject::invokeMethod(address,"returnPressed");
   // The menu is a stack object until this nested callback returns. Exercise
   // its stale action even if the new subscription already closed the popup.
   if(stale)stale->trigger();menu->close();
   QTimer::singleShot(1100,&w,[&,source,target,address,tree]{auto rows=tree->model()->match(tree->model()->index(0,0),Qt::DisplayRole,QStringLiteral("owned-new.txt"),1,Qt::MatchExactly);
    if(address->text()!=target||rows.isEmpty()||!QFileInfo::exists(QDir(source).filePath("owned-old.txt"))||!QFileInfo::exists(QDir(target).filePath("owned-new.txt"))){app.exit(133);return;}
    fprintf(stderr,"USAGE_CONTEXT PASS stale menu scope refused after navigation\n");app.exit(0);});
  });
  QMetaObject::invokeMethod(tree,"customContextMenuRequested",Q_ARG(QPoint,tree->visualRect(idx).center()));
 });timer->start();
}
if(app.arguments().contains("--usage-toolbar-toggle-test")){
 auto*timer=new QTimer(&w);timer->setInterval(35);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
 auto step=std::make_shared<int>(0);const auto root=QFileInfo(app.arguments().value(1)).absoluteFilePath(),child=QDir(root).filePath("child");
 auto analysis=std::make_shared<QPointer<QTreeView>>();
 auto usageIndex=std::make_shared<int>(-1);
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,step,root,child,analysis,usageIndex]{
  if(elapsed->elapsed()>10000){fprintf(stderr,"USAGE_TOOL timeout step=%d\n",*step);app.exit(98);return;}
  auto*a=w.findChild<QAction*>("diskUsageAction");auto*tabs=w.findChild<QTabBar*>();auto*address=w.findChild<QLineEdit*>("locationEditor");auto*grid=w.findChild<QListView*>("fileGrid");
  if(!a||!tabs||!address||!grid){app.exit(99);return;}
  auto normalIcon=[&]{return a->text()=="Live Disk Usage"&&a->property("myfmIconName").toString()=="view-statistics"&&!a->icon().isNull();};
  auto browseIcon=[&]{return a->text()=="Open Folder in New Tab"&&a->property("myfmIconName").toString()=="folder-open"&&!a->icon().isNull();};
  auto has=[&](QString name){return grid->isVisible()&&grid->model()->rowCount()>0&&!grid->model()->match(grid->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly).isEmpty();};
  auto workers=[&]{int n=0;for(auto*p:w.findChildren<QProcess*>())if(p->arguments().value(0)=="usage-session"&&p->state()!=QProcess::NotRunning)++n;return n;};
  if(*step==0&&address->text()==root&&has("child")){
   if(!normalIcon()){app.exit(100);return;}int n=tabs->count();a->trigger();if(tabs->count()!=n+1||!browseIcon()){app.exit(101);return;}*usageIndex=tabs->currentIndex();++*step;return;
  }
  if(*step==1){
   for(auto*t:w.findChildren<QTreeView*>("usageTree"))if(t->isVisible()&&t->model()->rowCount()>0){*analysis=t;break;}if(!*analysis)return;
   QAction*edit=nullptr;for(auto*c:w.actions())if(c->shortcut()==QKeySequence("Ctrl+L"))edit=c;if(!edit||workers()!=1){app.exit(102);return;}
   edit->trigger();address->setText(child);QMetaObject::invokeMethod(address,"returnPressed");++*step;return;
  }
  if(*step==2&&address->text()==child&&*analysis&&(*analysis)->isVisible()){
   if(!browseIcon()||!a->toolTip().contains("current folder")){app.exit(103);return;}const int n=tabs->count();a->trigger();
   if(tabs->count()!=n+1||!normalIcon()){app.exit(104);return;}++*step;return;
  }
  if(*step==3&&address->text()==child&&has("child-file.txt")){
   if(workers()!=1||!*analysis){app.exit(105);return;}tabs->setCurrentIndex(*usageIndex);++*step;return;
  }
  if(*step==4&&address->text()==child&&*analysis&&(*analysis)->isVisible()){
   if(!browseIcon()||workers()!=1){app.exit(106);return;}w.openUsage({},true);if(!browseIcon()||!a->toolTip().contains("Home")){app.exit(107);return;}
   const int n=tabs->count();a->trigger();if(tabs->count()!=n+1||!normalIcon()){app.exit(108);return;}++*step;return;
  }
  if(*step==5&&address->text()==QDir::homePath()&&has("home-file.txt")){
   if(workers()!=1||!normalIcon()){app.exit(109);return;}timer->stop();fprintf(stderr,"USAGE_TOOL PASS contextual icon/tooltip, child browse tab, original scan, scratch Home tab\n");app.exit(0);
  }
 });timer->start();
}
if(app.arguments().contains("--usage-navigation-test")){
 auto*timer=new QTimer(&w);timer->setInterval(35);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();auto step=std::make_shared<int>(0);const auto root=QFileInfo(app.arguments().value(1)).absoluteFilePath(),child=QDir(root).filePath("child");
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,step,root,child]{
  if(elapsed->elapsed()>12000){fprintf(stderr,"USAGE_NAV timeout step=%d\n",*step);app.exit(98);return;}
  auto*address=w.findChild<QLineEdit*>("locationEditor");QTreeView*tree=nullptr;QLabel*summary=nullptr;for(auto*t:w.findChildren<QTreeView*>("usageTree"))if(t->isVisible())tree=t;for(auto*l:w.findChildren<QLabel*>("usageSummary"))if(l->isVisible())summary=l;
  auto workers=[&]{int n=0;for(auto*p:w.findChildren<QProcess*>())if(p->arguments().value(0)=="usage-session"&&p->state()!=QProcess::NotRunning)++n;return n;};
  auto find=[&](QString name){if(!tree)return QModelIndex();auto rows=tree->model()->match(tree->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
  auto click=[&](QModelIndex i){tree->scrollTo(i);auto p=tree->visualRect(i).center();QMouseEvent press(QEvent::MouseButtonPress,p,tree->viewport()->mapToGlobal(p),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(tree->viewport(),&press);QMouseEvent release(QEvent::MouseButtonRelease,p,tree->viewport()->mapToGlobal(p),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(tree->viewport(),&release);QMouseEvent dbl(QEvent::MouseButtonDblClick,p,tree->viewport()->mapToGlobal(p),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(tree->viewport(),&dbl);QApplication::sendEvent(tree->viewport(),&release);};
  if(*step==0){w.openUsage(root,false);++*step;return;}
  if(*step==1&&tree&&find("child").isValid()){auto*menu=w.findChild<QMenu*>("mainMenu");if(!menu){app.exit(105);return;}QMetaObject::invokeMethod(menu,"aboutToShow",Qt::DirectConnection);for(auto*a:menu->actions())if((a->text().startsWith("New Folder")||a->text().startsWith("Rename")||a->objectName()=="hiddenAction")&&a->isVisible()){app.exit(106);return;}if(workers()!=1){app.exit(99);return;}click(find("child"));++*step;return;}
  if(*step==2&&tree&&address&&address->text()==child&&find("child-file.txt").isValid()){for(auto*a:w.findChildren<QAction*>())if(a->shortcut()==QKeySequence("Alt+Up")){a->trigger();++*step;return;}app.exit(100);return;}
  if(*step==3&&tree&&address&&address->text()==root&&find("sibling").isValid()){w.openUsage(child,false);++*step;return;}
  if(*step==4&&tree&&address&&address->text()==child&&find("child-file.txt").isValid()&&summary&&summary->text().startsWith("Complete")){if(workers()!=1){app.exit(101);return;}for(auto*b:w.findChildren<QToolButton*>())if(b->isVisible()&&b->toolTip()=="Refresh analysis"){b->click();for(auto*p:w.findChildren<QToolButton*>("usagePause"))if(p->isVisible()&&p->isEnabled()){p->click();++*step;return;}}app.exit(102);return;}
  if(*step==5&&summary&&summary->text().startsWith("Paused")){for(auto*p:w.findChildren<QToolButton*>("usagePause"))if(p->isVisible()){p->click();++*step;return;}}
  if(*step==6&&summary&&summary->text().startsWith("Complete")){if(workers()!=1){app.exit(103);return;}w.openUsage({},true);++*step;return;}
  if(*step==7&&!tree&&summary&&summary->text()=="Choose a location"){if(workers()!=1){app.exit(104);return;}timer->stop();fprintf(stderr,"USAGE_NAV PASS normal breadcrumb/Up, shared worker, pause/resume, scratch chooser\n");app.exit(0);}
 });timer->start();
}
if(app.arguments().contains("--usage-ipc-test")){auto*timer=new QTimer(&w);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed]{for(auto*table:w.findChildren<QTreeView*>("usageTree"))if(table->isVisible()&&table->model()->rowCount()>0){timer->stop();app.exit(0);return;}if(elapsed->elapsed()>10000){timer->stop();app.exit(93);}});timer->start(50);}
if(app.arguments().contains("--usage-ui-test"))QTimer::singleShot(650,&w,[&]{
 QAction*usage=nullptr;for(auto*a:w.findChildren<QAction*>())if(a->shortcut()==QKeySequence("Ctrl+Shift+U"))usage=a;if(!usage){app.exit(74);return;}usage->trigger();
 auto*timer=new QTimer(&w);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed]{auto*label=w.findChild<QLabel*>("usageSummary");auto*tree=w.findChild<QTreeView*>("usageTree");if(label&&tree&&tree->isVisible()&&label->text().startsWith("Complete")&&tree->model()->rowCount()>0){w.grab().save(QCoreApplication::applicationDirPath()+"/../.tmp/usage-ui.png");timer->stop();app.exit(0);}else if(elapsed->elapsed()>8000){timer->stop();app.exit(76);}});timer->start(50);
});
if(app.arguments().contains("--tooltip-palette-test")){
 auto*timer=new QTimer(&w);timer->setInterval(80);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
 auto step=std::make_shared<int>(0);auto ready=std::make_shared<qint64>(0);
 const auto root=QFileInfo(app.arguments().value(1)).absoluteFilePath(),expected=QDir(root).filePath("example.txt");
 auto dialog=std::make_shared<QPointer<QDialog>>();auto results=std::make_shared<QPointer<QListWidget>>();
 auto setPalette=[&app](bool dark){
  auto p=app.palette();const QColor bg=dark?QColor(34,36,40):QColor(235,237,240),fg=dark?QColor(235,236,238):QColor(29,31,33);
  for(auto g:{QPalette::Active,QPalette::Inactive,QPalette::Disabled}){
   for(auto role:{QPalette::Window,QPalette::Base,QPalette::Button})p.setColor(g,role,bg);
   for(auto role:{QPalette::WindowText,QPalette::Text,QPalette::ButtonText})p.setColor(g,role,fg);
   // Intentional stale light fallback, even in the dark mode.
   p.setColor(g,QPalette::ToolTipBase,QColor(255,255,220));p.setColor(g,QPalette::ToolTipText,Qt::black);
  }app.setPalette(p);
 };
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,step,ready,root,expected,dialog,results,setPalette]{
  if(elapsed->elapsed()>12000){fprintf(stderr,"TOOLTIP timeout step=%d\n",*step);app.exit(110);return;}
  auto*address=w.findChild<QLineEdit*>("locationEditor");auto*toolbar=w.findChild<QToolBar*>("navigationToolbar");auto*search=w.findChild<QAction*>("searchAction");
  if(!address||!toolbar||!search){app.exit(111);return;}
  auto help=[](QWidget*widget,QPoint local){QHelpEvent event(QEvent::ToolTip,local,widget->mapToGlobal(local));QApplication::sendEvent(widget,&event);};
  auto verify=[&](const QString&text){
   const auto p=app.palette();const auto bg=menuSurface(p,QPalette::Active),fg=p.color(QPalette::Active,QPalette::WindowText),edge=surfaceMix(bg,fg,0.16);
   const auto global=QToolTip::palette();const auto group=QPalette::Inactive;
   // These are synthetic fixture labels, not user contents. Report the
   // exact failing stage before deciding whether palette or paint is wrong.
   if(!QToolTip::isVisible()||QToolTip::text()!=text){
    fprintf(stderr,"TOOLTIP visibility=%d text-match=%d global-base=%s expected=%s global-text=%s expected=%s\n",int(QToolTip::isVisible()),int(QToolTip::text()==text),qPrintable(global.color(group,QPalette::ToolTipBase).name()),qPrintable(bg.name()),qPrintable(global.color(group,QPalette::ToolTipText).name()),qPrintable(fg.name()));return false;
   }
   for(auto*popup:QApplication::topLevelWidgets())if(popup->windowType()==Qt::ToolTip&&popup->isVisible()){
    const auto pp=popup->palette();const auto actualBase=pp.color(group,QPalette::ToolTipBase),actualText=pp.color(group,QPalette::ToolTipText);
    if(actualBase!=bg||actualText!=fg){
     fprintf(stderr,"TOOLTIP popup palette base=%s expected=%s text=%s expected=%s global-base=%s global-text=%s window=%s mid=%s active-group=%d\n",qPrintable(actualBase.name()),qPrintable(bg.name()),qPrintable(actualText.name()),qPrintable(fg.name()),qPrintable(global.color(group,QPalette::ToolTipBase).name()),qPrintable(global.color(group,QPalette::ToolTipText).name()),qPrintable(pp.color(group,QPalette::Window).name()),qPrintable(pp.color(group,QPalette::Mid).name()),int(pp.currentColorGroup()));return false;
    }
    const auto pix=popup->grab();const auto image=pix.toImage();if(image.width()<8||image.height()<8){
     fprintf(stderr,"TOOLTIP invalid grab width=%d height=%d dpr=%.2f\n",image.width(),image.height(),double(pix.devicePixelRatio()));return false;
    }
    const int x=image.width()/2,y=qBound(1,qCeil(2*pix.devicePixelRatio()),image.height()-1),borderY=0;
    const auto actualBg=image.pixelColor(x,y),actualEdge=image.pixelColor(x,borderY);
    const bool ok=surfaceDistance(actualBg,bg)<=5&&surfaceDistance(actualEdge,edge)<=5;
    if(!ok)fprintf(stderr,"TOOLTIP paint bg=%s expected=%s edge=%s expected=%s width=%d height=%d dpr=%.2f sample=%d,%d popup-window=%s popup-mid=%s\n",qPrintable(actualBg.name()),qPrintable(bg.name()),qPrintable(actualEdge.name()),qPrintable(edge.name()),image.width(),image.height(),double(pix.devicePixelRatio()),x,y,qPrintable(pp.color(group,QPalette::Window).name()),qPrintable(pp.color(group,QPalette::Mid).name()));
    return ok;
   }
   fprintf(stderr,"TOOLTIP visible flag true but no visible top-level Qt::ToolTip popup\n");return false;
  };
  if(*step==0&&address->text()==root){setPalette(true);*ready=elapsed->elapsed()+400;++*step;return;}
  if(elapsed->elapsed()<*ready)return;
  if(*step==1||*step==5){
   auto*button=toolbar->widgetForAction(search);if(!button){app.exit(112);return;}help(button,button->rect().center());++*step;return;
  }
  if(*step==2||*step==6){
   if(!verify(toolbar->widgetForAction(search)->toolTip())){fprintf(stderr,"TOOLTIP toolbar palette failed step=%d\n",*step);app.exit(113);return;}
   QToolTip::hideText();
   if(*step==2){search->trigger();for(auto*d:w.findChildren<QDialog*>())if(d->windowTitle()=="Search files")*dialog=d;if(!*dialog){app.exit(114);return;}
    *results=(*dialog)->findChild<QListWidget*>();auto*q=(*dialog)->findChild<QLineEdit*>();if(!*results||!q){app.exit(115);return;}q->setText("example");
   }else if(*dialog){(*dialog)->show();}
   ++*step;*ready=elapsed->elapsed()+350;return;
  }
  if(*step==3||*step==7){
   if(!*results||!(*results)->count())return;
   for(int i=0;i<(*results)->count();++i){auto*item=(*results)->item(i);if(item->toolTip()!=expected)continue;
    (*results)->scrollToItem(item);help((*results)->viewport(),(*results)->visualItemRect(item).center());++*step;return;}
   return;
  }
  if(*step==4||*step==8){
   if(!verify(expected)){fprintf(stderr,"TOOLTIP search palette failed step=%d\n",*step);app.exit(116);return;}QToolTip::hideText();
   if(*step==8){timer->stop();(*dialog)->close();fprintf(stderr,"TOOLTIP PALETTE PASS native toolbar/search dark and light live transition\n");app.exit(0);return;}
   (*dialog)->hide();setPalette(false);*ready=elapsed->elapsed()+400;++*step;return;
  }
 });timer->start();
}
if(app.arguments().contains("--search-test"))QTimer::singleShot(600,&w,[&]{
 QAction*find=nullptr;
 for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+F"))find=a;
 if(!find){app.exit(3);return;}
 find->trigger();
 QDialog*d=nullptr;
 for(auto*dialog:w.findChildren<QDialog*>())if(dialog->windowTitle()=="Search files")d=dialog;
 if(!d){app.exit(4);return;}
 auto*q=d->findChild<QLineEdit*>();
 auto*result=d->findChild<QListWidget*>();
 if(!q||!result){app.exit(5);return;}
 q->setText("example");
 QTimer::singleShot(1400,d,[&,d,result]{
  bool found=false;
  for(int i=0;i<result->count();++i)if(result->item(i)->text().endsWith("/example.txt"))found=true;
  d->grab().save(QCoreApplication::applicationDirPath()+"/../.tmp/search-ui.png");
  d->close();
  QTimer::singleShot(50,&w,[&,found]{app.exit(found?0:6);});
 });
});
if(app.arguments().contains("--properties-contents-test"))QTimer::singleShot(650,&w,[&]{
 const auto root=app.arguments().value(1);const bool cancel=qEnvironmentVariableIntValue("MYFM_PROPERTIES_CANCEL_TEST")!=0;
 const auto selected=QDir(root).filePath("Scan");
 w.openPropertiesFixture(selected);
 auto*timer=new QTimer(&w);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
 auto phase=std::make_shared<int>(0);
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,phase,root,cancel]{
  if(elapsed->elapsed()>8000){app.exit(350);return;}
  auto*d=w.findChild<QDialog*>("filePropertiesDialog");
  if(*phase==1&&!d){
   if(cancel){timer->stop();fprintf(stderr,"PROPERTIES_CONTENTS_CANCEL native dialog closed while scanning\n");app.exit(0);return;}
   w.openPropertiesFixture(QDir(root).filePath("ScanLink"));++*phase;return;
  }
  if(*phase==3&&!d){w.openPropertiesFixture(QDir(root).filePath("Unreadable"));++*phase;return;}
  if(!d)return;
  auto*contents=d->findChild<QLabel*>("property_contentsStatus");auto*size=d->findChild<QLabel*>("property_size");auto*allocated=d->findChild<QLabel*>("property_allocated");
  auto*change=d->findChild<QPushButton*>("changeDefaultApp");
  if(!contents||!size||!allocated||!change){app.exit(351);return;}
  if(*phase==0){
   const auto state=d->property("contentsState").toString();
   if(cancel){
    if(state!="scanning"||!d->property("contentsApparent").isValid())return;
    if(!contents->text().contains("calculating")){app.exit(352);return;}
   }else{
    if(state=="scanning"||state.isEmpty())return;
    if(state!="complete"||d->property("contentsApparent").toString()!=qEnvironmentVariable("MYFM_PROPERTIES_APPARENT")||
       d->property("contentsAllocated").toString()!=qEnvironmentVariable("MYFM_PROPERTIES_ALLOCATED")||
       d->property("contentsItems").toLongLong()!=qEnvironmentVariableIntValue("MYFM_PROPERTIES_ITEMS")||
       contents->text().contains("incomplete")||change->isVisible()){app.exit(353);return;}
   }
   ++*phase;d->close();return;
  }
  if(*phase==2){
   // A symbolic link itself retains its ordinary metadata size and never
   // starts a traversal of its target.
   if(contents->isVisible()||d->property("contentsState").isValid()||change->isVisible()){app.exit(354);return;}
   if(qEnvironmentVariableIntValue("MYFM_PROPERTIES_UNREADABLE")!=0){++*phase;d->close();return;}
   timer->stop();d->close();fprintf(stderr,"PROPERTIES_CONTENTS native exact totals, no symlink traversal PASS\n");app.exit(0);return;
  }
  if(*phase==4){
   const auto state=d->property("contentsState").toString();if(state=="scanning"||state.isEmpty())return;
   if(state!="error"||(!contents->text().contains("incomplete")&&!size->text().contains("Unavailable"))){app.exit(355);return;}
   timer->stop();d->close();fprintf(stderr,"PROPERTIES_CONTENTS native exact totals, no symlink traversal, incomplete permissions PASS\n");app.exit(0);
  }
 });
 timer->start(20);
});
if(app.arguments().contains("--properties-default-test"))QTimer::singleShot(650,&w,[&]{
 const auto target=QDir(app.arguments().value(1)).filePath("space name.txt");
 w.openPropertiesFixture(target);
 auto*timer=new QTimer(&w);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();auto phase=std::make_shared<int>(0);
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,phase]{
  if(elapsed->elapsed()>8000){app.exit(356);return;}
  auto*d=w.findChild<QDialog*>("filePropertiesDialog");if(!d)return;
  auto*name=d->findChild<QLabel*>("propertyDefaultApp");auto*change=d->findChild<QPushButton*>("changeDefaultApp");
  if(!name||!change){app.exit(357);return;}
  if(*phase==0){
   if(!change->isEnabled())return;
   if(name->text()!="Fixture alternate"||d->property("associationType").toString()!="text/plain"){app.exit(358);return;}
   change->click();++*phase;return;
  }
  if(*phase==1){
   auto*chooser=w.findChild<QDialog*>("openWithDialog");if(!chooser)return;
   auto*list=chooser->findChild<QListWidget*>("openWithApps");auto*buttons=chooser->findChild<QDialogButtonBox*>();
   if(!list||!buttons||!list->count())return;
   auto*apply=buttons->button(QDialogButtonBox::Open);
   if(!apply||apply->text()!="Set Default"){app.exit(359);return;}
   for(int i=0;i<list->count();++i)if(list->item(i)->data(Qt::UserRole+1)=="myfm-test-default.desktop"){
    list->setCurrentRow(i);apply->click();++*phase;return;
   }
   app.exit(360);return;
  }
  if(*phase==2&&change->isEnabled()&&name->text()=="Fixture default"&&!w.findChild<QDialog*>("openWithDialog")){
   timer->stop();d->close();fprintf(stderr,"PROPERTIES_DEFAULT explicit file-type association updated and row refreshed PASS\n");app.exit(0);
  }
 });
 timer->start(20);
});
if(app.arguments().contains("--properties-ui-test"))QTimer::singleShot(650,&w,[&]{
 const QDir root(app.arguments().value(1));const auto selected=root.filePath("permission target.txt"),folder=root.filePath("folder"),link=root.filePath("link"),child=root.filePath("folder/keep.txt");
 w.openPropertiesFixture(selected);
 auto*timer=new QTimer(&w);auto timeout=std::make_shared<QElapsedTimer>();timeout->start();auto phase=std::make_shared<int>(0);
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,timeout,phase,selected,folder,link,child]{
  if(timeout->elapsed()>10000){fprintf(stderr,"PROPERTIES_UI timeout phase=%d\n",*phase);app.exit(241);return;}
  auto*d=w.findChild<QDialog*>("filePropertiesDialog");if(!d)return;
  auto*tabs=d->findChild<QTabWidget*>("propertiesTabs");auto*mode=d->findChild<QLineEdit*>("permissionOctal");auto*apply=d->findChild<QPushButton*>("applyPermissions");
  auto*reset=d->findChild<QPushButton*>("resetPermissions");auto*advanced=d->findChild<QToolButton*>("advancedPermissions");auto*groupAccess=d->findChild<QComboBox*>("permissionAccess1");auto*ownerAccess=d->findChild<QComboBox*>("permissionAccess0");auto*name=d->findChild<QLabel*>("property_name");
  if(!tabs||tabs->count()!=2||!mode||!apply||!reset||!advanced||!groupAccess||!ownerAccess||!name||!d->findChild<QComboBox*>("propertyGroup")){app.exit(242);return;}
  auto checkMode=[](const QString&p,unsigned expected){struct stat st{};return lstat(QFile::encodeName(p).constData(),&st)==0&&(st.st_mode&07777)==expected;};
  if(*phase==0){
   if(mode->text()!="0640"||apply->isEnabled()||ownerAccess->currentData().toInt()!=6||groupAccess->currentData().toInt()!=4){app.exit(243);return;}
   tabs->setCurrentIndex(1);groupAccess->setCurrentIndex(groupAccess->findData(5));if(mode->text()!="0650"||!apply->isEnabled()||!checkMode(selected,0640)){app.exit(244);return;}
   reset->click();if(mode->text()!="0640"||apply->isEnabled()){app.exit(245);return;}
   advanced->setChecked(true);auto*execute=d->findChild<QCheckBox*>("permissionBit2");
   if(!execute||!execute->isEnabled()||!execute->isVisible()){app.exit(246);return;}execute->click();
   if(mode->text()!="0740"||ownerAccess->currentData().toInt()!=7||!apply->isEnabled()){app.exit(247);return;}
   *phase=1;apply->click();
  }else if(*phase==1){
   if(!checkMode(selected,0740)||apply->isEnabled()||mode->text()!="0740"||d->property("currentMode").toString()!="0740")return;
   auto*problem=d->findChild<QLabel*>("propertiesProblem");if(!problem||!problem->text().isEmpty()){app.exit(248);return;}
   *phase=2;d->close();w.openPropertiesFixture(folder);
  }else if(*phase==2){
   if(name->text()!="folder")return;tabs->setCurrentIndex(1);
   if(mode->text()!="0700"||!ownerAccess->currentText().contains("traverse")||groupAccess->currentData().toInt()!=0){app.exit(249);return;}
   groupAccess->setCurrentIndex(groupAccess->findData(5));advanced->setChecked(true);auto*sticky=d->findChild<QCheckBox*>("permissionBit11");
   if(!sticky||!sticky->isEnabled()){app.exit(250);return;}sticky->click();if(mode->text()!="1750"||!apply->isEnabled()||!checkMode(folder,0700)){app.exit(251);return;}
   *phase=3;apply->click();
  }else if(*phase==3){
   if(!checkMode(folder,01750)||apply->isEnabled()||d->property("currentMode").toString()!="1750")return;
   if(!checkMode(child,0600)){app.exit(252);return;}*phase=4;d->close();w.openPropertiesFixture(link);
  }else if(*phase==4){
   if(name->text()!="link")return;tabs->setCurrentIndex(1);
   auto*scope=d->findChild<QLabel*>("permissionScope");auto*target=d->findChild<QLabel*>("property_link");
   if(!scope||!scope->text().contains("read-only")||!target||target->text()!="permission target.txt"||mode->isEnabled()||ownerAccess->isEnabled()||apply->isEnabled()||!checkMode(selected,0740)){app.exit(253);return;}
   timer->stop();d->close();fprintf(stderr,"PROPERTIES_UI PASS presets, advanced precise bits, explicit apply/reset, directory sticky mode nonrecursive, symlink read-only\n");app.exit(0);
  }
 });timer->start(20);
});
if(app.arguments().contains("--properties-archive-contents-test"))QTimer::singleShot(650,&w,[&]{app.exit(w.archiveContentsFixture(qEnvironmentVariableIntValue("MYFM_ARCHIVE_SUMMARY_CANCEL")!=0));});
if(app.arguments().contains("--properties-trash-contents-test"))QTimer::singleShot(650,&w,[&]{app.exit(w.trashContentsFixture(qEnvironmentVariable("MYFM_TRASH_SUMMARY_MODE")));});
if(app.arguments().contains("--properties-virtual-ui-test")){
 auto*timer=new QTimer(&w);auto timeout=std::make_shared<QElapsedTimer>();timeout->start();auto opened=std::make_shared<bool>(false);
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,timeout,opened]{
  if(timeout->elapsed()>8000){app.exit(254);return;}auto*g=w.findChild<QListView*>("fileGrid");if(!g)return;
  if(!*opened){auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,QStringLiteral("member.txt"),1,Qt::MatchExactly);if(rows.isEmpty())return;auto index=rows.first();g->scrollTo(index);g->setCurrentIndex(index);const auto point=g->visualRect(index).center();*opened=true;timer->stop();
   QTimer::singleShot(50,&w,[&]{auto*menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu){app.exit(255);return;}for(auto*a:menu->actions())if(a->text()=="Properties"){a->trigger();menu->close();return;}menu->close();app.exit(256);});
   QMetaObject::invokeMethod(g,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,point));timer->start(20);return;
  }
  auto*d=w.findChild<QDialog*>("filePropertiesDialog");if(!d)return;auto*tabs=d->findChild<QTabWidget*>("propertiesTabs");auto*name=d->findChild<QLabel*>("property_name");auto*size=d->findChild<QLabel*>("property_size");auto*appButton=d->findChild<QPushButton*>("changeDefaultApp");auto*apply=d->findChild<QPushButton*>("applyPermissions");auto*scope=d->findChild<QLabel*>("permissionScope");
  if(!tabs||!name||name->text()!="member.txt"||!size||!size->text().contains("11 bytes")||!appButton||appButton->isVisible()||!apply||apply->isEnabled()||!scope||!scope->text().contains("Archive contents are read-only")){app.exit(257);return;}
  tabs->setCurrentIndex(1);if(apply->isVisible()){app.exit(258);return;}timer->stop();d->close();fprintf(stderr,"PROPERTIES_VIRTUAL PASS archive context metadata, no local permissions/association or extraction\n");app.exit(0);
 });timer->start(20);
}
if(app.arguments().contains("--default-open-test")){
 auto*timer=new QTimer(&w);timer->setInterval(40);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
 auto step=std::make_shared<int>(0);const auto root=QFileInfo(app.arguments().value(1)).absoluteFilePath();
 const auto record=qEnvironmentVariable("MYFM_DEFAULT_OPEN_RECORD");
 QObject::connect(timer,&QTimer::timeout,&w,[&,timer,elapsed,step,root,record]{
  if(elapsed->elapsed()>10000){fprintf(stderr,"DEFAULT_OPEN timeout step=%d\n",*step);app.exit(190);return;}
  auto*grid=w.findChild<QListView*>("fileGrid");if(!grid||!grid->model()->rowCount())return;
  auto openMenu=[&](const QString&name){
   auto found=grid->model()->match(grid->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);
   if(found.isEmpty())return false;auto idx=found.first();grid->scrollTo(idx);grid->selectionModel()->setCurrentIndex(idx,QItemSelectionModel::ClearAndSelect);
   const auto pt=grid->visualRect(idx).center();
   QTimer::singleShot(50,&w,[&]{
    auto*m=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!m){app.exit(191);return;}QAction*open=nullptr;
    for(auto*a:m->actions()){if(a->text()=="Open")open=a;if(a->text().startsWith("Open With")){m->close();app.exit(192);return;}}
    if(!open){m->close();app.exit(193);return;}open->trigger();m->close();
   });
   QMetaObject::invokeMethod(grid,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,pt));return true;
  };
  auto readRecord=[&]{QFile f(record);if(!f.open(QIODevice::ReadOnly))return QJsonArray();return QJsonDocument::fromJson(f.readAll()).array();};
  if(*step==0){
   timer->stop();if(!openMenu("space name.txt")){app.exit(194);return;}++*step;timer->start();return;
  }
  if(*step==1&&!readRecord().isEmpty()){
   auto data=readRecord();if(data!=QJsonArray{"default",QDir(root).filePath("space name.txt")}||w.findChild<QDialog*>("openWithDialog")){app.exit(195);return;}
   if(!QFile::remove(record)){app.exit(196);return;}w.openWithFixture({QDir(root).filePath("space name.txt")},"text/plain");++*step;return;
  }
  if(*step==2){
   auto*d=w.findChild<QDialog*>("openWithDialog");if(!d)return;auto*list=d->findChild<QListWidget*>("openWithApps");auto*box=d->findChild<QDialogButtonBox*>();
   if(!list||!box||!list->count())return;if(d->windowTitle()!="Change Default Application"||box->button(QDialogButtonBox::Open)->text()!="Set Default"){app.exit(197);return;}
   QListWidgetItem*alternate=nullptr;for(int i=0;i<list->count();++i)if(list->item(i)->data(Qt::UserRole+1)=="myfm-test-alternate.desktop")alternate=list->item(i);
   if(!alternate){app.exit(198);return;}list->setCurrentItem(alternate);box->button(QDialogButtonBox::Open)->click();++*step;return;
  }
  if(*step==3&&!w.findChild<QDialog*>("openWithDialog")){
   if(QFileInfo::exists(record)){app.exit(199);return;}timer->stop();if(!openMenu("space name.txt")){app.exit(200);return;}++*step;timer->start();return;
  }
  if(*step==4&&!readRecord().isEmpty()){
   auto data=readRecord();if(data!=QJsonArray{"alternate",QDir(root).filePath("space name.txt")}||w.findChild<QDialog*>("openWithDialog")){app.exit(201);return;}
   if(!QFile::remove(record)){app.exit(202);return;}timer->stop();if(!openMenu("unknown.bin")){app.exit(203);return;}++*step;timer->start();return;
  }
  if(*step==5){
   auto*d=w.findChild<QDialog*>("openWithDialog");if(!d)return;if(d->windowTitle()!="Open With"||QFileInfo::exists(record)){app.exit(204);return;}
   timer->stop();d->close();fprintf(stderr,"DEFAULT_OPEN PASS native context default launch, explicit MIME default change without launch, fallback chooser\n");app.exit(0);
  }
 });timer->start();
}
if(app.arguments().contains("--local-launch-ui-test"))QTimer::singleShot(400,&w,[&]{
 const auto root=QDir(app.arguments().value(1)).canonicalPath();
 if(!localLaunchFixtureRoot(root)){app.exit(230);return;}
 auto*g=w.findChild<QListView*>("fileGrid");if(!g){app.exit(231);return;}
 const auto receipt=qEnvironmentVariable("MYFM_LAUNCH_RECORD");
 const QString script="odd $; 'name",scriptPath=QDir(root).filePath(script);
 auto record=[&]{QFile f(receipt);return f.open(QIODevice::ReadOnly)?QJsonDocument::fromJson(f.readAll()).array():QJsonArray{};};
 auto until=[&](auto pred){QElapsedTimer elapsed;elapsed.start();while(!pred()&&elapsed.elapsed()<5000){QEventLoop loop;QTimer::singleShot(15,&loop,&QEventLoop::quit);loop.exec();}return pred();};
 auto find=[&](QString name){auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
 auto select=[&](const QString&name){const auto i=find(name);if(i.isValid()){g->selectionModel()->setCurrentIndex(i,QItemSelectionModel::ClearAndSelect);g->scrollTo(i);}return i;};
 auto click=[&](QWidget*widget,QPoint point){
  const auto global=widget->mapToGlobal(point);
  QMouseEvent move(QEvent::MouseMove,point,global,Qt::NoButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(widget,&move);
  QMouseEvent press(QEvent::MouseButtonPress,point,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(widget,&press);
  QMouseEvent release(QEvent::MouseButtonRelease,point,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(widget,&release);
 };
 auto trigger=[&](QString file,QString action,bool expected){
  const auto i=select(file);if(!i.isValid())return false;
  bool settled=false;QElapsedTimer elapsed;elapsed.start();QTimer timer;
  QObject::connect(&timer,&QTimer::timeout,&w,[&]{
   auto*m=w.findChild<QMenu*>("fileContextMenu");if(!m||!m->isVisible())return;
   QAction*target=nullptr;for(auto*a:m->actions())if(a->text()==action&&a->isVisible()&&a->isEnabled()){target=a;break;}
   if(expected&&target){settled=true;timer.stop();click(m,m->actionGeometry(target).center());if(m->isVisible())m->close();return;}
   if(!expected&&elapsed.elapsed()>100&&m->findChildren<QFutureWatcherBase*>().isEmpty()){settled=!target;timer.stop();m->close();return;}
   if(elapsed.elapsed()>4000){timer.stop();m->close();}
  });
  timer.start(15);g->customContextMenuRequested(g->visualRect(i).center());timer.stop();return settled;
 };
 auto prompt=[&](QString title,QString button,bool checkDefault){
  QMessageBox* box=nullptr;if(!until([&]{for(auto*d:w.findChildren<QMessageBox*>())if(d->isVisible()&&d->windowTitle()==title){box=d;return true;}return false;}))return false;
  if(checkDefault&&(!box->defaultButton()||box->defaultButton()->text()!="Open as Text"))return false;
  for(auto*b:box->buttons())if(b->text()==button){click(b,b->rect().center());return true;}return false;
 };
 auto dbl=[&](QString file){const auto i=select(file);if(!i.isValid())return false;const auto pt=g->visualRect(i).center();click(g->viewport(),pt);const auto global=g->viewport()->mapToGlobal(pt);QMouseEvent event(QEvent::MouseButtonDblClick,pt,global,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);QApplication::sendEvent(g->viewport(),&event);QMouseEvent release(QEvent::MouseButtonRelease,pt,global,Qt::LeftButton,Qt::NoButton,Qt::NoModifier);QApplication::sendEvent(g->viewport(),&release);return true;};
 if(!until([&]{return find(script).isValid()&&find("nonexec.sh").isValid()&&find("local.desktop").isValid();})){app.exit(232);return;}
 const auto originalMode=QFileInfo(QDir(root).filePath("nonexec.sh")).permissions();
 if(!trigger(script,"Run",true)||!until([&]{return record()==QJsonArray{root,scriptPath};})){fprintf(stderr,"LOCAL_UI Run receipt missing\n");app.exit(233);return;}QFile::remove(receipt);
 if(!trigger(script,"Run in Terminal",true)||!until([&]{return record()==QJsonArray{root,"--cwd",root,"--shell",scriptPath};})){fprintf(stderr,"LOCAL_UI terminal receipt missing\n");app.exit(234);return;}QFile::remove(receipt);
 for(const auto&name:QStringList{"nonexec.sh","not-a-program","untrusted.desktop","shared.desktop"})if(!trigger(name,"Run",false)||QFileInfo::exists(receipt)){app.exit(235);return;}
 if(!dbl(script)||!prompt("Executable script","Cancel",true)||QFileInfo::exists(receipt)){app.exit(236);return;}
 if(!dbl(script)||!prompt("Executable script","Run",true)||!until([&]{return record()==QJsonArray{root,scriptPath};})){app.exit(237);return;}QFile::remove(receipt);
 if(!dbl(script)||!prompt("Executable script","Open as Text",true)||!until([&]{return record()==QJsonArray{root,"text",scriptPath};})){app.exit(238);return;}QFile::remove(receipt);
 if(!dbl("nonexec.sh")||!until([&]{return record()==QJsonArray{root,"text",QDir(root).filePath("nonexec.sh")};})||QFileInfo(QDir(root).filePath("nonexec.sh")).permissions()!=originalMode){app.exit(239);return;}QFile::remove(receipt);
 if(!trigger("local.desktop","Run",true)||!prompt("Launch application?","Run",true)||!until([&]{return record()==QJsonArray{root,"desktop"};})){app.exit(240);return;}QFile::remove(receipt);
 fprintf(stderr,"LOCAL_LAUNCH_UI PASS native menu clicks, exact terminal argv/cwd, double-click prompt, text fallback, desktop trust, no chmod\n");app.exit(0);
});
if(app.arguments().contains("--context-launch-test"))QTimer::singleShot(400,&w,[&]{
 const auto directory=QDir(app.arguments().value(1)).canonicalPath();
 const auto fixture=QDir(qEnvironmentVariable("MYFM_CONTEXT_LAUNCH_ROOT")).canonicalPath();
 if(fixture.isEmpty()||!directory.startsWith(fixture+"/")||!QFileInfo(qEnvironmentVariable("TERMINAL")).canonicalFilePath().startsWith(fixture+"/")){app.exit(221);return;}
 auto*g=w.findChild<QListView*>("fileGrid");auto*tabs=w.findChild<QTabBar*>("documentTabs");auto*address=w.findChild<QLineEdit*>("locationEditor");
 if(!g||!tabs||!address){app.exit(222);return;}
 const QString folderName=QStringLiteral("odd \n日本 folder"), first=QStringLiteral("current space.txt"),second=QStringLiteral("other \n日本.txt");
 auto find=[&](const QString&name){auto rows=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,name,1,Qt::MatchExactly);return rows.isEmpty()?QModelIndex():rows.first();};
 auto until=[&](auto pred){QElapsedTimer elapsed;elapsed.start();while(!pred()&&elapsed.elapsed()<6000){QEventLoop loop;QTimer::singleShot(15,&loop,&QEventLoop::quit);loop.exec();}return pred();};
 if(!until([&]{return find(folderName).isValid()&&find(first).isValid()&&find(second).isValid();})){app.exit(223);return;}
 auto folder=find(folderName),current=find(first),other=find(second);const auto target=QDir(directory).filePath(folderName);
 g->selectionModel()->setCurrentIndex(current,QItemSelectionModel::ClearAndSelect);
 g->selectionModel()->select(folder,QItemSelectionModel::Select);g->selectionModel()->select(other,QItemSelectionModel::Select);
 auto trigger=[&](const QModelIndex&i,const QString&name){
  bool seen=false;g->scrollTo(i);QTimer menuTimer;menuTimer.setSingleShot(true);QObject::connect(&menuTimer,&QTimer::timeout,&w,[&]{for(auto*widget:QApplication::topLevelWidgets())if(auto*m=qobject_cast<QMenu*>(widget);m&&m->isVisible()&&m->objectName()=="fileContextMenu"){for(auto*a:m->actions())if(a->text()==name){seen=a->isEnabled();if(seen)a->trigger();break;}m->close();break;}});
  menuTimer.start(0);g->customContextMenuRequested(g->visualRect(i).center());menuTimer.stop();return seen;
 };
 if(!trigger(folder,"Copy Location")||QApplication::clipboard()->text()!=target||g->currentIndex()!=current){app.exit(224);return;}
 if(!trigger(folder,"Open Terminal Here")){app.exit(225);return;}
 const auto terminal=qEnvironmentVariable("MYFM_CONTEXT_TERMINAL_RECORD");
 auto record=[&](const QString&name){QFile f(name);return f.open(QIODevice::ReadOnly)?QJsonDocument::fromJson(f.readAll()).array():QJsonArray{};};
 if(!until([&]{return record(terminal)==QJsonArray{target};})){app.exit(226);return;}
 const int initialTabs=tabs->count();if(!trigger(other,"Open")){app.exit(227);return;}
 const auto opened=qEnvironmentVariable("MYFM_CONTEXT_OPEN_RECORD");
 if(!until([&]{return record(opened).size()==2&&address->property("myfmRoute").toString()==target;})){app.exit(228);return;}
 QSet<QString> actual;for(const auto&entry:record(opened))actual.insert(entry.toString());
 if(actual!=QSet<QString>{QDir(directory).filePath(first),QDir(directory).filePath(second)}||tabs->count()!=initialTabs+1){app.exit(229);return;}
 fprintf(stderr,"CONTEXT_LAUNCH PASS clicked target/terminal exact cwd and mixed Open with newline Unicode paths\n");app.exit(0);
});
if(app.arguments().contains("--open-with-test")||app.arguments().contains("--open-with-mixed-test"))QTimer::singleShot(650,&w,[&]{
 const bool mixed=app.arguments().contains("--open-with-mixed-test");const auto directory=app.arguments().value(1);w.openWithFixture({QDir(directory).filePath("space name.txt"),QDir(directory).filePath(mixed?"日本 $(literal).png":"日本 $(literal).txt")});
 auto*d=w.findChild<QDialog*>("openWithDialog");if(!d){app.exit(191);return;}
 auto*list=d->findChild<QListWidget*>("openWithApps");auto*box=d->findChild<QDialogButtonBox*>();auto*query=d->findChild<QLineEdit*>();
 if(!list||!box||!query){app.exit(192);return;}
 auto*t=new QTimer(d);auto elapsed=std::make_shared<QElapsedTimer>();elapsed->start();
 QObject::connect(t,&QTimer::timeout,d,[&,d,list,box,query,t,elapsed,mixed]{
  if(!list->count()){if(elapsed->elapsed()>6000)app.exit(193);return;}
  if(list->item(0)->data(Qt::UserRole+1).toString()!=(mixed?"myfm-test-alternate.desktop":"myfm-test-default.desktop")||list->item(0)->text().contains("(Default)")==mixed){app.exit(194);return;}
  bool alternative=false,other=false,heading=false;
  for(int i=0;i<list->count();++i){auto*item=list->item(i);auto id=item->data(Qt::UserRole+1).toString();if(id=="myfm-test-hidden.desktop"){app.exit(195);return;}if(id=="myfm-test-alternate.desktop")alternative=true;if(id=="myfm-test-other.desktop")other=true;if(item->text()=="Other applications"&&!(item->flags()&Qt::ItemIsSelectable))heading=true;}
  if(!alternative||!other||!heading){app.exit(196);return;}
  query->setText("Fixture Alternate");if(!list->currentItem()||list->currentItem()->data(Qt::UserRole+1).toString()!="myfm-test-alternate.desktop"){app.exit(197);return;}
  t->stop();QObject::connect(d,&QDialog::accepted,&w,[&]{app.exit(0);});box->button(QDialogButtonBox::Open)->click();
 });
 t->start(20);QTimer::singleShot(10000,&w,[&]{app.exit(198);});
});
if(app.arguments().contains("--search-delivery-test"))QTimer::singleShot(600,&w,[&]{
 // Exercise the actual QProcess JSONL cancellation receipt, not a synthetic
 // invocation of the result handler. Stop debounce to deterministically
 // hold an edit between invalidation and launching its real query.
 QAction*find=nullptr;for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+F"))find=a;
 if(!find){app.exit(81);return;}find->trigger();
 auto*d=w.findChild<QDialog*>("searchDialog");auto*p=w.findChild<QProcess*>("searchWorker");
 if(!d||!p){app.exit(82);return;}
 auto*q=d->findChild<QLineEdit*>();auto*results=d->findChild<QListWidget*>();
 auto*label=d->findChild<QLabel*>("searchStatus");auto*delay=d->findChild<QTimer*>("searchDebounce");
 if(!q||!results||!label||!delay){app.exit(83);return;}
 QTimer::singleShot(6000,&w,[&]{app.exit(84);});
 auto phase=std::make_shared<int>(0);
 auto begin=[&,d,p,q,results,label,delay,phase]{
  QObject::connect(p,&QProcess::readyReadStandardOutput,d,[&,d,p,q,results,label,delay,phase]{
   if(*phase==0){
    // A received cancellation acknowledgement must not change pending
    // status or publish a result list for text that was never scanned.
    if(results->count()||label->text()!=QStringLiteral("Searching…")){app.exit(85);return;}
    *phase=1;QMetaObject::invokeMethod(q,"returnPressed",Qt::DirectConnection);
   }else if(*phase==1){
    bool found=false;for(int i=0;i<results->count();++i)if(results->item(i)->text().endsWith("/example.txt"))found=true;
    if(!found||!label->text().contains("entries searched")){app.exit(86);return;}
    *phase=2;q->setText("unlikely-never-match");delay->stop();
   }else if(*phase==2){
    if(results->count()||label->text()!=QStringLiteral("Searching…")){app.exit(87);return;}
    *phase=3;
    QPointer<QProcess> worker=p;
    QObject::connect(p,&QObject::destroyed,&w,[&]{fprintf(stderr,"SEARCH_DELIVERY ignored cancel receipts, displayed real results, asynchronously reaped worker\n");app.exit(0);});
    d->close();
    // The native process object must survive dialog close and remain
    // Window-owned until its asynchronous terminal callback.
    if(!worker||worker->parent()!=&w){app.exit(88);return;}
   }
  });
  q->setText("example");delay->stop();
 };
 if(p->state()==QProcess::Running)begin();
 else QObject::connect(p,&QProcess::started,d,begin);
});
if(app.arguments().contains("--filename-test"))QTimer::singleShot(1600,&w,[&]{
 auto*g=w.findChild<QListView*>("fileGrid");
 auto check=[g,&filenameFixtures]{
  if(!g||g->model()->rowCount()<2)return false;
  auto metrics=QFontMetrics(g->font());
  const int maxHeight=g->iconSize().height()+3*metrics.lineSpacing()+22;
  for(auto file:filenameFixtures){
   auto label=QFileInfo(file).fileName();
   auto matches=g->model()->match(g->model()->index(0,0),Qt::DisplayRole,label,1,Qt::MatchExactly);
   if(matches.isEmpty()||matches.first().data(Qt::ToolTipRole).toString()!=label)return false;
   const auto rect=g->visualRect(matches.first());if(rect.height()>maxHeight||rect.height()<g->iconSize().height()+metrics.lineSpacing()+22)return false;
  }
  return true;
 };
 auto finish=[&app,&filenameFixtures](int code){for(auto file:filenameFixtures)QFile::remove(file);app.exit(code);};
 if(!check()){finish(21);return;}
 g->setIconSize(QSize(24,24));static_cast<GridDelegate*>(g->itemDelegate())->invalidateLayout();g->doItemsLayout();w.resize(900,650);
 QTimer::singleShot(750,&w,[&,check,finish,g]{
  if(!check()){finish(22);return;}
  g->setIconSize(QSize(128,128));static_cast<GridDelegate*>(g->itemDelegate())->invalidateLayout();g->doItemsLayout();w.resize(1300,800);
  QTimer::singleShot(750,&w,[check,finish]{finish(check()?0:23);});
 });
});
if(app.arguments().contains("--model-update-test"))QTimer::singleShot(1400,&w,[&]{
 auto dir=QDir(app.arguments().value(1)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 auto*g=w.findChild<QListView*>("fileGrid");
 if(!dir.startsWith(scratch+"/")||!g||g->model()->rowCount()!=3){app.exit(24);return;}
 auto*m=g->model();
 auto inserts=std::make_shared<int>(0),removes=std::make_shared<int>(0),resets=std::make_shared<int>(0);
 QObject::connect(m,&QAbstractItemModel::rowsInserted,&w,[inserts]{++*inserts;});
 QObject::connect(m,&QAbstractItemModel::rowsRemoved,&w,[removes]{++*removes;});
 QObject::connect(m,&QAbstractItemModel::modelReset,&w,[resets]{++*resets;});
 auto path=QDir(dir).filePath("bb.txt");
 QFile file(path);if(!file.open(QIODevice::WriteOnly|QIODevice::NewOnly)){app.exit(25);return;}
 file.write("new file");file.close();
 QTimer::singleShot(1100,&w,[&,m,path,inserts,removes,resets]{
  if(m->rowCount()!=4||*inserts<1||*resets!=0){QFile::remove(path);app.exit(26);return;}
  QFile::remove(path);
  QTimer::singleShot(1100,&w,[&,m,inserts,removes,resets]{
   app.exit(m->rowCount()==3&&*removes>=1&&*resets==0?0:27);
  });
 });
});
if(app.arguments().contains("--model-mixed-test"))QTimer::singleShot(1400,&w,[&]{
 auto dir=QDir(app.arguments().value(1)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 auto*g=w.findChild<QListView*>("fileGrid");
 if(!dir.startsWith(scratch+"/")||!g||g->model()->rowCount()!=5){app.exit(34);return;}
 auto*m=g->model();
 QModelIndex selected;
 for(int i=0;i<m->rowCount();++i)if(m->index(i,0).data().toString()=="e.txt")selected=m->index(i,0);
 if(!selected.isValid()){app.exit(35);return;}
 g->selectionModel()->setCurrentIndex(selected,QItemSelectionModel::ClearAndSelect);
 auto inserts=std::make_shared<int>(0),removes=std::make_shared<int>(0),resets=std::make_shared<int>(0);
 QObject::connect(m,&QAbstractItemModel::rowsInserted,&w,[inserts]{++*inserts;});
 QObject::connect(m,&QAbstractItemModel::rowsRemoved,&w,[removes]{++*removes;});
 QObject::connect(m,&QAbstractItemModel::modelReset,&w,[resets]{++*resets;});
 QFile::remove(QDir(dir).filePath("b.txt"));QFile::remove(QDir(dir).filePath("d.txt"));
 for(auto name:{"bb.txt","dd.txt"}){QFile f(QDir(dir).filePath(name));if(f.open(QIODevice::WriteOnly|QIODevice::NewOnly)){f.write("new");f.close();}}
 QTimer::singleShot(1100,&w,[&,g,m,inserts,removes,resets]{
  QSet<QString> names;
  for(int i=0;i<m->rowCount();++i)names.insert(m->index(i,0).data().toString());
  bool kept=false;
  for(auto index:g->selectionModel()->selectedIndexes())if(index.data().toString()=="e.txt")kept=true;
  bool okay=m->rowCount()==5&&names==QSet<QString>{"a.txt","bb.txt","c.txt","dd.txt","e.txt"}&&kept&&*inserts>=2&&*removes>=2&&*resets==0;
  if(!okay)std::fprintf(stderr,"MIXED rows=%d inserts=%d removes=%d resets=%d kept=%d names=%s\n",m->rowCount(),*inserts,*removes,*resets,int(kept),names.values().join(",").toUtf8().constData());
  app.exit(okay?0:36);
 });
});
if(app.arguments().contains("--surface-palette-test"))QTimer::singleShot(900,&w,[&]{
 auto*side=w.findChild<QTreeWidget*>("placesSidebar");auto*toolbar=w.findChild<QToolBar*>("navigationToolbar");auto*grid=w.findChild<QListView*>("fileGrid");auto*strip=w.findChild<QWidget*>("tabStrip");
 if(!side||!toolbar||!grid||!strip){app.exit(231);return;}
 w.resize(1150,720);auto*timer=new QTimer(&w);auto mode=std::make_shared<int>(0);
 auto set=[&app](bool dark){
  auto palette=app.palette();const QColor base=dark?QColor(30,32,35):QColor(237,239,241),ink=dark?QColor(238,240,242):QColor(26,29,32);
  for(auto group:{QPalette::Active,QPalette::Inactive,QPalette::Disabled}){
   for(auto role:{QPalette::Base,QPalette::Window,QPalette::Button})palette.setColor(group,role,base);
   for(auto role:{QPalette::Text,QPalette::WindowText,QPalette::ButtonText})palette.setColor(group,role,ink);
  }
  app.setPalette(palette);
 };
 set(true);timer->setInterval(550);
 QObject::connect(timer,&QTimer::timeout,&w,[&,side,toolbar,grid,strip,timer,mode,set]{
  const auto p=app.palette();const auto group=toolbar->palette().currentColorGroup();const auto content=p.color(group,QPalette::Base),panel=placesSurface(p,group),nav=navigationSurface(p,group),menuColor=menuSurface(p,group);
  if(content==panel||panel==nav||nav!=menuColor||side->palette().color(QPalette::Window)!=panel||toolbar->palette().color(QPalette::Button)!=nav||strip->palette().color(QPalette::Window)!=nav||grid->palette().color(QPalette::Base)!=content){fprintf(stderr,"SURFACE_ROLES expected=%s/%s/%s/%s actual sidebar=%s nav=%s strip=%s grid=%s\n",qPrintable(content.name()),qPrintable(panel.name()),qPrintable(nav.name()),qPrintable(menuColor.name()),qPrintable(side->palette().color(QPalette::Window).name()),qPrintable(toolbar->palette().color(QPalette::Button).name()),qPrintable(strip->palette().color(QPalette::Window).name()),qPrintable(grid->palette().color(QPalette::Base).name()));app.exit(232);return;}
  auto pixel=[](QWidget*widget,QPoint pos){auto im=widget->grab().toImage();return im.pixelColor(qRound(pos.x()*im.devicePixelRatio()),qRound(pos.y()*im.devicePixelRatio()));};
  auto*sv=side->viewport();auto*gv=grid->viewport();
  const auto paintedSide=pixel(sv,{sv->width()-5,sv->height()-5}),paintedGrid=pixel(gv,{gv->width()/2,gv->height()-5}),paintedToolbar=pixel(toolbar,{1,1});
  if(paintedSide!=panel||paintedGrid!=content||paintedToolbar!=nav){fprintf(stderr,"SURFACE_PIXELS side=%s expected=%s grid=%s expected=%s nav=%s expected=%s\n",qPrintable(paintedSide.name()),qPrintable(panel.name()),qPrintable(paintedGrid.name()),qPrintable(content.name()),qPrintable(paintedToolbar.name()),qPrintable(nav.name()));app.exit(233);return;}
  QMenu menu(&w);auto*a=menu.addAction("Fixture action");menu.addAction("Second action");menu.ensurePolished();menu.resize(menu.sizeHint());menu.show();QCoreApplication::processEvents();menu.setActiveAction(nullptr);
  auto row=menu.actionGeometry(a);auto idle=menu.grab().toImage();if(row.isEmpty()||row.left()!=1||row.right()!=menu.width()-2||idle.pixelColor(row.topLeft())!=menuSurface(p,menu.palette().currentColorGroup())||idle.pixelColor(0,0)!=surfaceMix(menuSurface(p,menu.palette().currentColorGroup()),p.color(menu.palette().currentColorGroup(),QPalette::WindowText),0.16)){fprintf(stderr,"SURFACE_MENU row=%d,%d width=%d bg=%s expected=%s outline=%s expected=%s\n",row.left(),row.right(),menu.width(),qPrintable(idle.pixelColor(row.topLeft()).name()),qPrintable(menuSurface(p,menu.palette().currentColorGroup()).name()),qPrintable(idle.pixelColor(0,0).name()),qPrintable(surfaceMix(menuSurface(p,menu.palette().currentColorGroup()),p.color(menu.palette().currentColorGroup(),QPalette::WindowText),0.16).name()));app.exit(234);return;}
  menu.setActiveAction(a);auto selected=menu.grab().toImage();const auto highlight=menuSelectionSurface(app.palette(),menu.palette().currentColorGroup());
  for(auto pt:{row.topLeft(),row.topRight(),row.bottomLeft(),row.bottomRight()})if(selected.pixelColor(pt)!=highlight){app.exit(235);return;}
  fprintf(stderr,"SURFACE_PALETTE %s content=%s places=%s navigation=%s menu=%s sharp-highlight PASS\n",*mode?"light":"dark",qPrintable(content.name()),qPrintable(panel.name()),qPrintable(nav.name()),qPrintable(menuColor.name()));
  if(++*mode==2){timer->stop();app.exit(0);}else set(false);
 });timer->start();
});
if(app.arguments().contains("--read-worker-retire-test"))QTimer::singleShot(1000,&w,[&]{w.readWorkerFixture(app.arguments().value(1));});
if(app.arguments().contains("--tab-identity-test"))QTimer::singleShot(1000,&w,[&]{w.tabIdentityFixture(app.arguments().value(1));});
if(app.arguments().contains("--pending-parent-selection-test"))QTimer::singleShot(0,&w,[&]{app.exit(w.pendingParentSelectionFixture());});
if(app.arguments().contains("--history-selection-test"))QTimer::singleShot(1200,&w,[&]{w.historySelectionFixture(app.arguments().value(1));});
if(app.arguments().contains("--bulk-preview-test")||app.arguments().contains("--bulk-preview-missing-test"))QTimer::singleShot(850,&w,[&]{
 const bool missing=app.arguments().contains("--bulk-preview-missing-test");
 w.bulkRenameFixture(qEnvironmentVariable("MYFM_TEST_BULK_PREVIEW"));
 auto*d=w.findChild<QDialog*>("bulkRenameDialog");auto*p=w.findChild<QProcess*>("bulkRenameWorker");
 if(!d||!p){app.exit(201);return;}
 auto*q=d->findChild<QLineEdit*>();auto*view=d->findChild<QPlainTextEdit*>();auto*box=d->findChild<QDialogButtonBox*>();auto*debounce=d->findChild<QTimer*>("bulkRenameDebounce");
 if(!q||!view||!box||!debounce){app.exit(202);return;}auto*apply=box->button(QDialogButtonBox::Apply);
 QTimer::singleShot(7000,&w,[&]{app.exit(203);});
 if(missing){
  QObject::connect(p,&QProcess::errorOccurred,d,[&,d,p,view,apply](QProcess::ProcessError error){
   if(error!=QProcess::FailedToStart||apply->isEnabled()||view->toPlainText().isEmpty()||view->toPlainText()=="Preparing preview…"){app.exit(204);return;}
   QObject::connect(p,&QObject::destroyed,&w,[&]{fprintf(stderr,"BULK_PREVIEW failed start safely reaped\n");app.exit(0);});d->close();
  });return;
 }
 auto phase=std::make_shared<int>(0),timeouts=std::make_shared<int>(0);
 QObject::connect(debounce,&QTimer::timeout,d,[timeouts]{++*timeouts;});
 QObject::connect(p,&QProcess::started,d,[&,d,p,q,view,apply,debounce,phase,timeouts]{
  if(*phase==0){*phase=1;q->setText("latest-{n}");if(apply->isEnabled()){app.exit(205);return;}}
  else if(*phase==3){
   *phase=4;QPointer<QProcess> worker=p;auto reaped=std::make_shared<bool>(false),responsive=std::make_shared<bool>(false);
   auto finish=[&,reaped,responsive]{if(*reaped&&*responsive){fprintf(stderr,"BULK_PREVIEW latest generation, no busy polling, nonblocking close/reap PASS\n");app.exit(0);}};
   QObject::connect(p,&QObject::destroyed,&w,[reaped,finish]{*reaped=true;finish();});
   d->close();if(!worker||worker->parent()!=&w){app.exit(206);return;}
   QTimer::singleShot(0,&w,[responsive,finish]{*responsive=true;finish();});
  }
 });
 QObject::connect(p,&QProcess::finished,d,[&,q,view,apply,debounce,phase,timeouts](int code,QProcess::ExitStatus status){
  if(code||status!=QProcess::NormalExit){app.exit(207);return;}
  if(*phase==1){if(apply->isEnabled()||view->toPlainText()!="Preparing preview…"||*timeouts!=2||debounce->isActive()){app.exit(208);return;}*phase=2;}
  else if(*phase==2){
   const auto text=view->toPlainText();if(!apply->isEnabled()||!text.contains("latest-1.txt")||!text.contains("latest-2.txt")||*timeouts!=2){app.exit(209);return;}
   *phase=3;q->setText("busy-{n}");if(apply->isEnabled()){app.exit(210);return;}
  }
 });
});
if(app.arguments().contains("--rename-ui-test"))QTimer::singleShot(1500,&w,[&]{
 auto*g=w.findChild<QListView*>("fileGrid");
 int row=-1;
 if(g)for(int i=0;i<g->model()->rowCount();++i)if(g->model()->index(i,0).data().toString()==QFileInfo(inlineSource).fileName()){row=i;break;}
 QAction*rename=nullptr;
 for(auto*a:w.actions())if(a->shortcut()==QKeySequence("F2"))rename=a;
 if(!g||row<0||!rename){QFile::remove(inlineSource);app.exit(14);return;}
 g->setFocus();
 g->setCurrentIndex(g->model()->index(row,0));
 rename->trigger();
 auto*editor=g->findChild<QLineEdit*>();
 if(!editor||!editor->isVisible()){QFile::remove(inlineSource);app.exit(15);return;}
 editor->setText(QFileInfo(inlineTarget).fileName());
 QKeyEvent press(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
 QApplication::sendEvent(editor,&press);
 QKeyEvent release(QEvent::KeyRelease,Qt::Key_Return,Qt::NoModifier);
 QApplication::sendEvent(editor,&release);
 QTimer::singleShot(1000,&w,[&]{
  if(!QFileInfo::exists(inlineTarget)||QFileInfo::exists(inlineSource)){
   QFile::remove(inlineSource);QFile::remove(inlineTarget);app.exit(16);return;
  }
  QAction*undo=nullptr;
  for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+Z"))undo=a;
  if(!undo){QFile::remove(inlineTarget);app.exit(17);return;}
  undo->trigger();
  QTimer::singleShot(1000,&w,[&]{
   bool restored=QFileInfo::exists(inlineSource)&&!QFileInfo::exists(inlineTarget);
   QFile::remove(inlineSource);QFile::remove(inlineTarget);
   app.exit(restored?0:18);
  });
 });
});
if(app.arguments().contains("--clipboard-test"))QTimer::singleShot(1400,&w,[&]{
 auto src=QDir(app.arguments().value(1)).canonicalPath(),dst=QDir(app.arguments().value(3)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 auto*g=w.findChild<QListView*>("fileGrid");
 auto*address=w.findChild<QLineEdit*>("locationEditor");
 if(!src.startsWith(scratch+"/")||!dst.startsWith(scratch+"/")||!g||!address){app.exit(42);return;}
 QAction*copy=nullptr,*paste=nullptr,*editLocation=nullptr;
 for(auto*a:w.actions()){
  if(a->shortcut()==QKeySequence("Ctrl+C"))copy=a;
  if(a->shortcut()==QKeySequence("Ctrl+V"))paste=a;
  if(a->shortcut()==QKeySequence("Ctrl+L"))editLocation=a;
 }
 if(!copy||!paste||!editLocation){app.exit(43);return;}
 QModelIndex a,b;
 for(int i=0;i<g->model()->rowCount();++i){
  auto index=g->model()->index(i,0);
  if(index.data().toString()=="a.txt")a=index;
  if(index.data().toString()=="b.txt")b=index;
 }
 if(!a.isValid()||!b.isValid()){app.exit(44);return;}
 g->selectionModel()->setCurrentIndex(a,QItemSelectionModel::ClearAndSelect);
 g->selectionModel()->select(b,QItemSelectionModel::Select);
 if(g->selectionModel()->selectedIndexes().size()!=2){app.exit(45);return;}
 copy->trigger();
 editLocation->trigger();
 address->setText(dst);
 QMetaObject::invokeMethod(address,"returnPressed");
 QTimer::singleShot(850,&w,[&,g,src,dst,paste]{
  if(g->model()->rowCount()!=0){app.exit(46);return;}
  paste->trigger();
  QTimer::singleShot(1250,&w,[&,src,dst]{
   bool okay=QFileInfo::exists(QDir(dst).filePath("a.txt"))&&QFileInfo::exists(QDir(dst).filePath("b.txt"))&&QFileInfo::exists(QDir(src).filePath("a.txt"))&&QFileInfo::exists(QDir(src).filePath("b.txt"));
   app.exit(okay?0:47);
  });
 });
});
if(app.arguments().contains("--cut-clipboard-test"))QTimer::singleShot(1400,&w,[&]{
 auto src=QDir(app.arguments().value(1)).canonicalPath(),dst=QDir(app.arguments().value(3)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 auto*g=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");
 if(!src.startsWith(scratch+"/")||!dst.startsWith(scratch+"/")||!g||!address){app.exit(42);return;}
 QAction*cutAction=nullptr,*paste=nullptr,*editLocation=nullptr;
 for(auto*a:w.actions()){if(a->shortcut()==QKeySequence("Ctrl+X"))cutAction=a;if(a->shortcut()==QKeySequence("Ctrl+V"))paste=a;if(a->shortcut()==QKeySequence("Ctrl+L"))editLocation=a;}
 if(!cutAction||!paste||!editLocation){app.exit(43);return;}
 QModelIndex a,b;
 for(int i=0;i<g->model()->rowCount();++i){auto index=g->model()->index(i,0);if(index.data().toString()=="a.txt")a=index;if(index.data().toString()=="b.txt")b=index;}
 if(!a.isValid()||!b.isValid()){app.exit(44);return;}
 g->selectionModel()->setCurrentIndex(a,QItemSelectionModel::ClearAndSelect);g->selectionModel()->select(b,QItemSelectionModel::Select);
 cutAction->trigger();editLocation->trigger();address->setText(dst);QMetaObject::invokeMethod(address,"returnPressed");
 const bool partial=app.arguments().contains("--partial");
 const bool newer=app.arguments().contains("--newer");
 QTimer::singleShot(850,&w,[&,src,dst,paste,partial,newer]{
  paste->trigger();
  if(newer)QApplication::clipboard()->setText("newer clipboard");
  auto*timer=new QTimer(&w);timer->setInterval(40);
  QObject::connect(timer,&QTimer::timeout,&w,[&,timer,src,dst,partial,newer]{
   if(auto*dialog=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))dialog->accept();
   const auto*data=QApplication::clipboard()->mimeData();
   bool consumed=newer?QApplication::clipboard()->text()=="newer clipboard":
    partial?data&&data->urls()==QList<QUrl>{QUrl::fromLocalFile(src+"/b.txt")}&&data->data("application/x-kde-cutselection")=="1":
    !data||!data->hasUrls();
   const bool moved=QFileInfo::exists(dst+"/a.txt")&&!QFileInfo::exists(src+"/a.txt")&&QFileInfo::exists(dst+"/b.txt")&&(QFileInfo::exists(src+"/b.txt")==partial);
   if(consumed&&moved){timer->stop();app.exit(0);}
  });
  timer->start();QTimer::singleShot(6000,&w,[&,timer]{timer->stop();app.exit(47);});
 });
});
if(app.arguments().contains("--trash-clipboard-test"))QTimer::singleShot(850,&w,[&]{
 auto*trash=w.findChild<QTreeView*>("trashList");auto*grid=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");const auto dst=QDir(app.arguments().value(3)).canonicalPath();
 // The runner owns a disposable Trash and explicit test destination. Do
 // not run these clipboard mutations on an ordinary user invocation.
 const auto fixture=QFileInfo(qEnvironmentVariable("XDG_DATA_HOME")).absolutePath();if(!qEnvironmentVariableIsSet("MYFM_TEST_TRASH_HOME_ONLY")||!trash||!grid||!address||dst.isEmpty()||dst!=QDir(fixture).filePath("destination")){app.exit(301);return;}
 auto wait=[&](auto condition,int ms=4200){QElapsedTimer timer;timer.start();while(!condition()&&timer.elapsed()<ms){QApplication::processEvents();QThread::msleep(10);}return bool(condition());};
 auto find=[](QAbstractItemView*v,const QString&name){for(int row=0;row<v->model()->rowCount();++row){auto i=v->model()->index(row,0);if(i.data().toString()==name)return i;}return QModelIndex();};
 auto action=[&](const QString&key){for(auto*a:w.actions())if(a->shortcut()==QKeySequence(key)){a->trigger();return true;}return false;};
 auto select=[&](QAbstractItemView*v,const QString&name,bool append=false){auto i=find(v,name);if(!i.isValid())return false;v->selectionModel()->setCurrentIndex(i,append?QItemSelectionModel::Select|QItemSelectionModel::Rows:QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);return true;};
 auto location=[&](const QString&target){if(!action("Ctrl+L"))return false;address->setText(target);QMetaObject::invokeMethod(address,"returnPressed");return true;};
 auto clipboard=[&](int count,bool cut){return wait([&]{auto*m=QApplication::clipboard()->mimeData();if(!m||!m->hasFormat("application/x-myfm-trash-items+json"))return false;auto rows=QJsonDocument::fromJson(m->data("application/x-myfm-trash-items+json")).array();return rows.size()==count&&m->data("application/x-kde-cutselection")==QByteArray(cut?"1":"0")&&!m->hasUrls();});};
 if(!wait([&]{return trash->isVisible()&&find(trash,"a.txt").isValid();})||!select(trash,"a.txt")||!select(trash,"b.txt",true)||!action("Ctrl+C")||!clipboard(2,false)||!location(dst)||!wait([&]{return grid->isVisible()&&address->text()==dst;})||!action("Ctrl+V")||!wait([&]{return find(grid,"a.txt").isValid()&&find(grid,"b.txt").isValid();})){app.exit(302);return;}
 if(!QFile::remove(QDir(dst).filePath("b.txt"))||!location("Trash")||!wait([&]{return trash->isVisible()&&find(trash,"folder").isValid();})){app.exit(303);return;}
 auto folder=find(trash,"folder");trash->selectionModel()->setCurrentIndex(folder,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);if(!QMetaObject::invokeMethod(trash,"doubleClicked",Q_ARG(QModelIndex,folder))||!wait([&]{return grid->isVisible()&&find(grid,"nested.txt").isValid();})||!select(grid,"nested.txt")||!action("Ctrl+X")||!clipboard(1,true)||!location(dst)||!wait([&]{return grid->isVisible()&&address->text()==dst;})||!action("Ctrl+V")||!wait([&]{return find(grid,"nested.txt").isValid();})){app.exit(304);return;}
 if(!location("Trash")||!wait([&]{return trash->isVisible()&&find(trash,"b.txt").isValid();})||!select(trash,"b.txt")||!action("Ctrl+X")||!clipboard(1,true)||!location(dst)||!wait([&]{return grid->isVisible()&&address->text()==dst;})||!action("Ctrl+V")||!wait([&]{return find(grid,"b.txt").isValid();})){app.exit(305);return;}
 fprintf(stderr,"TRASH_CLIPBOARD PASS\n");app.exit(0);
});
if(app.arguments().contains("--trash-delete-identity-test"))QTimer::singleShot(1000,&w,[&]{
 const auto source=QDir(qEnvironmentVariable("XDG_DATA_HOME")).canonicalPath();const QFileInfo data(source);const auto parent=data.dir();
 if(!qEnvironmentVariableIsSet("MYFM_TEST_TRASH_HOME_ONLY")||source.isEmpty()||!parent.dirName().startsWith("trash-delete-ui-")||QFileInfo(parent.absolutePath()).dir().dirName()!=".tmp"){app.exit(361);return;}
 auto*v=w.findChild<QTreeView*>("trashList");auto*empty=w.findChild<QAction*>("emptyTrashAction");QAction*del=nullptr;
 for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Delete"))del=a;
 if(!v||!v->isVisible()||!del||!empty||v->model()->rowCount()!=2){app.exit(362);return;}
 const auto files=QDir(source).filePath("Trash/files"),info=QDir(source).filePath("Trash/info");const auto victim=QDir(files).filePath("alpha.txt"),peer=QDir(files).filePath("beta.txt"),held=QDir(files).filePath("held-alpha"),late=QDir(files).filePath("late.txt");
 QModelIndex chosen;for(int r=0;r<v->model()->rowCount();++r)if(v->model()->index(r,0).data(TrashPathRole).toString()==victim)chosen=v->model()->index(r,0);
 if(!chosen.isValid()){app.exit(363);return;}v->selectionModel()->setCurrentIndex(chosen,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);
 auto replaced=std::make_shared<bool>(false);
 QTimer::singleShot(0,&w,[&,victim,held,replaced]{auto*d=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());if(!d||d->windowTitle()!="Delete permanently"||d->defaultButton()!=d->button(QMessageBox::Cancel)){app.exit(364);return;}
   if(!QFile::rename(victim,held)){app.exit(365);d->reject();return;}QFile replacement(victim);if(!replacement.open(QIODevice::WriteOnly)||replacement.write("replacement")!=11){app.exit(366);d->reject();return;}replacement.close();*replaced=true;d->button(QMessageBox::Yes)->click();});
 del->trigger();
 QTimer::singleShot(1000,&w,[&,victim,peer,held,late,info,empty,replaced]{
  QFile replacement(victim);if(!*replaced||!replacement.open(QIODevice::ReadOnly)||replacement.readAll()!="replacement"||!QFileInfo::exists(peer)||!QFileInfo::exists(held)||!empty->isEnabled()){app.exit(367);return;}replacement.close();
  // Empty Trash is global but only the identities listed before its dialog
  // are confirmed. Simulate a new independent arrival while it is open.
  auto*approve=new QTimer(&w);approve->setInterval(15);auto confirmed=std::make_shared<bool>(false);
  QObject::connect(approve,&QTimer::timeout,&w,[&,approve,late,info,confirmed]{auto*d=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());if(!d||d->windowTitle()!="Empty Trash")return;approve->stop();approve->deleteLater();
    QFile f(late);QFile m(QDir(info).filePath("late.txt.trashinfo"));if(!f.open(QIODevice::WriteOnly)||f.write("late")!=4||!m.open(QIODevice::WriteOnly)||m.write("[Trash Info]\nPath=/tmp/myfm-test-late.txt\nDeletionDate=2026-12-24T00:00:00\n")<0){app.exit(368);d->reject();return;}f.close();m.close();*confirmed=true;d->button(QMessageBox::Yes)->click();});
  approve->start();empty->trigger();QTimer::singleShot(2200,&w,[&,victim,peer,held,late,info,confirmed]{
   QFile newArrival(late);if(!*confirmed||QFileInfo::exists(victim)||QFileInfo::exists(peer)||!QFileInfo::exists(held)||!newArrival.open(QIODevice::ReadOnly)||newArrival.readAll()!="late"||!QFileInfo::exists(QDir(info).filePath("late.txt.trashinfo"))){app.exit(369);return;}
   fprintf(stderr,"TRASH_DELETE_IDENTITY_UI PASS stale selection retained, exact Empty Trash snapshot and late arrival retained\n");app.exit(0);
  });
 });
});
if(app.arguments().contains("--trash-band-test"))QTimer::singleShot(1000,&w,[&]{
 if(!qEnvironmentVariableIsSet("MYFM_TEST_TRASH_HOME_ONLY")){app.exit(351);return;}
 auto*v=w.findChild<QTreeView*>("trashList");if(!v||!v->isVisible()||v->model()->rowCount()!=3){app.exit(352);return;}
 auto*vp=v->viewport();v->setFocus();v->clearSelection();auto palette=v->palette();palette.setColor(QPalette::Highlight,QColor(35,160,210));v->setPalette(palette);
 const auto first=v->visualRect(v->model()->index(0,0)),last=v->visualRect(v->model()->index(2,0));
 const QPoint start(24,last.bottom()+80),end(qMin(150,vp->width()/2),first.center().y());
 const QPoint inside((start.x()+end.x())/2,last.bottom()+45),outside(start.x()-10,inside.y());
 if(!vp->rect().contains(start)||v->indexAt(start).isValid()||!v->indexAt(end).isValid()||!vp->rect().contains(outside)){app.exit(353);return;}
 auto sample=[](const QPixmap&pix,QPoint p){const auto scale=pix.devicePixelRatio();return pix.toImage().pixelColor(qRound(p.x()*scale),qRound(p.y()*scale));};
 auto close=[](QColor a,QColor b){return qAbs(a.red()-b.red())<=2&&qAbs(a.green()-b.green())<=2&&qAbs(a.blue()-b.blue())<=2;};
 const auto before=vp->grab();const auto bg=sample(before,inside);const auto outsideBg=sample(before,outside);
 auto send=[vp](QEvent::Type type,QPoint pt,Qt::MouseButton button,Qt::MouseButtons buttons){QMouseEvent e(type,pt,vp->mapToGlobal(pt),button,buttons,Qt::NoModifier);QApplication::sendEvent(vp,&e);};
 const QPoint emptyEnd(end.x(),last.bottom()+20);
 if(v->indexAt(emptyEnd).isValid()){app.exit(360);return;}
 const auto hi=v->palette().color(QPalette::Highlight);
 auto mix=[](int a,int b){return (a*207+b*48+127)/255;};const QColor expected(mix(bg.red(),hi.red()),mix(bg.green(),hi.green()),mix(bg.blue(),hi.blue()));
 send(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
 send(QEvent::MouseMove,emptyEnd,Qt::NoButton,Qt::LeftButton);
 if(v->selectionModel()->hasSelection()||!close(sample(vp->grab(),inside),expected)){app.exit(361);return;}
 send(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);
 if(v->selectionModel()->selectedRows().size()!=3){app.exit(354);return;}
 send(QEvent::MouseMove,emptyEnd,Qt::NoButton,Qt::LeftButton);
 if(!close(sample(vp->grab(),inside),expected)){app.exit(362);return;}
 send(QEvent::MouseMove,end,Qt::NoButton,Qt::LeftButton);
 if(v->selectionModel()->selectedRows().size()!=3){app.exit(363);return;}
 const auto during=vp->grab();
 if(close(bg,expected)||!close(sample(during,inside),expected)||!close(sample(during,outside),outsideBg)){app.exit(355);return;}
 // The band remains borderless and follows a live palette change while
 // native selection stays untouched. The boundary pixel is identical to
 // the interior blank area, with no outline.
 const QPoint edge(start.x(),inside.y());const auto edgeBg=sample(before,edge);
 const QColor edgeExpected(mix(edgeBg.red(),hi.red()),mix(edgeBg.green(),hi.green()),mix(edgeBg.blue(),hi.blue()));
 if(!close(sample(during,edge),edgeExpected)){app.exit(356);return;}
 palette.setColor(QPalette::Highlight,QColor(220,95,65));v->setPalette(palette);
 const auto changedHi=v->palette().color(QPalette::Highlight);
 const QColor changedExpected(mix(bg.red(),changedHi.red()),mix(bg.green(),changedHi.green()),mix(bg.blue(),changedHi.blue()));
 if(close(changedExpected,expected)||!close(sample(vp->grab(),inside),changedExpected)||v->selectionModel()->selectedRows().size()!=3){app.exit(359);return;}
 send(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton);
 if(v->selectionModel()->selectedRows().size()!=3||!close(sample(vp->grab(),inside),bg)){app.exit(357);return;}
 send(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);send(QEvent::MouseMove,emptyEnd,Qt::NoButton,Qt::LeftButton);
 if(!close(sample(vp->grab(),inside),changedExpected)){app.exit(364);return;}
 QEvent ungrab(QEvent::UngrabMouse);QApplication::sendEvent(vp,&ungrab);
 if(!close(sample(vp->grab(),inside),bg)){app.exit(358);return;}
 send(QEvent::MouseButtonRelease,end,Qt::LeftButton,Qt::NoButton);
 fprintf(stderr,"TRASH_BAND PASS native drag selection, blank/intersect/leave, palette fill, square boundary, release and ungrab\n");app.exit(0);
});
if(app.arguments().contains("--trash-header-state-test"))QTimer::singleShot(800,&w,[&]{auto*v=w.findChild<QTreeView*>("trashList");if(!v||!v->isVisible()||v->isColumnHidden(0)||!v->isColumnHidden(1)){app.exit(107);return;}fprintf(stderr,"TRASH_HEADER_PERSIST PASS\n");app.exit(0);});
if(app.arguments().contains("--trash-activation-test"))QTimer::singleShot(1500,&w,[&]{
 auto*v=w.findChild<QTreeView*>("trashList");auto*g=w.findChild<QListView*>("fileGrid");auto*address=w.findChild<QLineEdit*>("locationEditor");
 if(!v||!g||!address||!v->isVisible()||v->model()->rowCount()!=3){app.exit(76);return;}
 auto wait=[&](auto condition,int ms=2600){QElapsedTimer elapsed;elapsed.start();while(!condition()&&elapsed.elapsed()<ms){QApplication::processEvents();QThread::msleep(10);}return bool(condition());};
 auto find=[](QAbstractItemView*view,const QString&name){for(int row=0;row<view->model()->rowCount();++row){auto i=view->model()->index(row,0);if(i.data().toString()==name)return i;}return QModelIndex();};
 auto click=[&](QAbstractItemView*view,QModelIndex index,Qt::KeyboardModifiers mods=Qt::NoModifier,bool doubleClick=true){if(!index.isValid())return false;view->scrollTo(index);if(mods==Qt::NoModifier)view->selectionModel()->setCurrentIndex(index,QItemSelectionModel::ClearAndSelect);QApplication::processEvents();const auto pt=view->visualRect(index).center();
  for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease,QEvent::MouseButtonDblClick,QEvent::MouseButtonRelease}){if(!doubleClick&&type==QEvent::MouseButtonDblClick)break;QMouseEvent event(type,QPointF(pt),view->viewport()->mapToGlobal(pt),Qt::LeftButton,type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,mods);QApplication::sendEvent(view->viewport(),&event);}return true;};
 auto act=[&](const QString&key){for(auto*a:w.findChildren<QAction*>())if(a->shortcut()==QKeySequence(key)){a->trigger();return true;}return false;};
 auto preview=[&](const QString&expected,bool symlink=false){QDialog*d=nullptr;if(!wait([&]{d=w.findChild<QDialog*>("trashReadOnlyPreview");return d&&d->isVisible();}))return false;
  bool ok=d->parentWidget()==&w&&d->windowType()==Qt::Dialog&&!d->isMaximized()&&!d->isFullScreen();auto bound=dialogInitialBound(d,&w);ok&=d->width()<=bound.width()+2&&d->height()<=bound.height()+2;
  auto*text=d->findChild<QPlainTextEdit*>("trashPreviewText");if(symlink){ok&=!text;bool note=false;for(auto*l:d->findChildren<QLabel*>())note|=l->text().contains("Symbolic link");ok&=note;}else ok&=text&&text->isReadOnly()&&text->toPlainText()==expected;
  d->close();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);return ok;};
 for(auto order:{Qt::AscendingOrder,Qt::DescendingOrder}){v->sortByColumn(0,order);if(!v->model()->index(0,0).data(TrashFolderRole).toBool()){app.exit(81);return;}}
 v->sortByColumn(0,Qt::AscendingOrder);
 auto text=find(v,"trashed.txt"),folder=find(v,"trashed-dir");if(!text.isValid()||!folder.isValid()){app.exit(77);return;}const auto stored=folder.data(TrashPathRole).toString(),original=folder.data(TrashOriginalRole).toString();
 if(!click(v,text)||!preview("kept in trash")||QFileInfo::exists(text.data(TrashOriginalRole).toString())){app.exit(79);return;}
 if(!click(v,folder)||!wait([&]{return g->isVisible()&&find(g,"child.txt").isValid();})){app.exit(80);return;}
 const auto rootUri=address->text();if(!trashBrowsePath(rootUri)||rootUri.contains(stored)||!QFileInfo::exists(stored)||QFileInfo::exists(original)){app.exit(78);return;}
 auto pickedTrashRoot=[&]{const auto rows=v->selectionModel()->selectedRows(0);
  return v->isVisible()&&address->text()=="Trash"&&rows.size()==1&&rows.first().data(TrashPathRole).toString()==stored&&v->selectionModel()->selectedIndexes().size()==v->model()->columnCount();};
 if(!act("Alt+Left")||!wait(pickedTrashRoot)||!act("Alt+Right")||!wait([&]{return g->isVisible()&&address->text()==rootUri;})){app.exit(148);return;}
 if(!act("Alt+Up")||!wait(pickedTrashRoot)||!act("Alt+Left")||!wait([&]{return g->isVisible()&&address->text()==rootUri;})){app.exit(149);return;}
 auto sub=find(g,"sub");if(!sub.isValid()||(g->model()->flags(sub)&Qt::ItemIsEditable)||!(g->model()->flags(sub)&Qt::ItemIsDragEnabled)){app.exit(135);return;}
 if(!click(g,sub)||!wait([&]{return find(g,"deep").isValid();})||!click(g,find(g,"deep"))||!wait([&]{return find(g,"deep.txt").isValid();})){app.exit(136);return;}
 const auto deepUri=address->text();if(!deepUri.endsWith("/sub/deep")){app.exit(137);return;}
 if(!click(g,find(g,"escape"))||!preview({},true)||address->text()!=deepUri){app.exit(138);return;}
 if(!click(g,find(g,"deep.txt"))||!preview("read-only deep content")){app.exit(139);return;}
 // Real extended keyboard/Shift-click selection in the read-only nested grid.
 auto anchor=g->model()->index(0,0);g->setFocus();g->scrollTo(anchor);g->selectionModel()->setCurrentIndex(anchor,QItemSelectionModel::ClearAndSelect);QApplication::processEvents();
 for(int key:{Qt::Key_Down,Qt::Key_Up}){QKeyEvent press(QEvent::KeyPress,key,Qt::ShiftModifier);QApplication::sendEvent(g,&press);QKeyEvent release(QEvent::KeyRelease,key,Qt::ShiftModifier);QApplication::sendEvent(g,&release);if(!g->selectionModel()->isSelected(anchor)||(key==Qt::Key_Down&&g->selectionModel()->selectedIndexes().size()<2)){app.exit(140);return;}}
 if(!click(g,g->model()->index(5,0),Qt::ShiftModifier,false)||g->selectionModel()->selectedIndexes().size()<2){app.exit(141);return;}
 std::unique_ptr<QMimeData> mime(g->model()->mimeData(g->selectionModel()->selectedIndexes()));if(!mime->urls().isEmpty()){app.exit(142);return;}
 act("Delete");act("F2");act("Ctrl+Shift+N");QApplication::processEvents();if(!QFileInfo::exists(stored+"/sub/deep/deep.txt")||QFileInfo::exists(original)){app.exit(143);return;}
 if(!act("Alt+Up")||!wait([&]{return address->text()==rootUri+"/sub";})||!act("Alt+Left")||!wait([&]{return address->text()==deepUri;})||!act("Alt+Right")||!wait([&]{return address->text()==rootUri+"/sub";})||!act("Alt+Up")||!wait([&]{return address->text()==rootUri;})){app.exit(144);return;}
 // Simulate the listed root disappearing while browsing; only this owned
 // fixture is renamed, then returned after the view has invalidated itself.
 const auto moved=stored+"-test-moved";if(!QDir().rename(stored,moved)){app.exit(145);return;}
 const bool invalidated=wait([&]{return v->isVisible()&&address->text()=="Trash";},4000);
 const bool restored=QDir().rename(moved,stored);if(!invalidated||!restored){app.exit(146);return;}
 if(!wait([&]{return find(v,"trashed-dir").isValid();},4000)){app.exit(147);return;}
 QModelIndex image;for(int row=0;row<v->model()->rowCount();++row){auto i=v->model()->index(row,0);if(i.data().toString()=="trashed.png")image=i;}
 if(!image.isValid()){app.exit(82);return;}v->scrollTo(image);v->viewport()->repaint();
 auto*delegate=static_cast<TrashDelegate*>(v->itemDelegate());QElapsedTimer elapsed;elapsed.start();
 while(!delegate->thumbnailReady(image)&&elapsed.elapsed()<2000){QApplication::processEvents();QThread::msleep(10);}
 if(!delegate->thumbnailReady(image)){app.exit(83);return;}
 auto dateName=[v](QString name){for(int row=0;row<v->model()->rowCount();++row)if(v->model()->index(row,0).data().toString()==name)return v->model()->index(row,2).data().toString();return QString();};
 if(!dateName("trashed.txt").startsWith("Today ")||!dateName("trashed-dir").startsWith("Yesterday ")){app.exit(84);return;}
 bool headerSeen=false,headerValid=false;QTimer::singleShot(0,&w,[&]{for(auto*widget:QApplication::topLevelWidgets())if(auto*m=qobject_cast<QMenu*>(widget);m&&m->isVisible()){auto a=m->actions();if(a.size()==4){headerSeen=true;headerValid=!a[0]->isEnabled()&&a[0]->isChecked()&&a[1]->isEnabled();a[1]->trigger();}m->close();break;}});
 v->header()->customContextMenuRequested(QPoint(20,8));
 if(!headerSeen||!headerValid||v->isColumnHidden(0)||!v->isColumnHidden(1)||!(QSettings("ItsMeSamey","myfm").value("trashHiddenColumns").toInt()&2)){app.exit(85);return;}
 fprintf(stderr,"TRASH_ACTIVATION PASS nested read-only routes, full-row Back/Up restoration, history/selection, symlink refusal, root invalidation, top-level preview and columns\n");app.exit(0);
});
if(app.arguments().contains("--trash-ui-test"))QTimer::singleShot(1500,&w,[&]{
 auto dir=QDir(app.arguments().value(1)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 auto*g=w.findChild<QListView*>("fileGrid");
 if(!dir.startsWith(scratch+"/")||!g){app.exit(37);return;}
 auto path=QDir(dir).filePath("sample.txt");
 QModelIndex chosen;
 for(int i=0;i<g->model()->rowCount();++i)if(g->model()->index(i,0).data().toString()=="sample.txt")chosen=g->model()->index(i,0);
 QAction*del=nullptr,*undo=nullptr;
 for(auto*a:w.actions()){if(a->shortcut()==QKeySequence("Delete"))del=a;if(a->shortcut()==QKeySequence("Ctrl+Z"))undo=a;}
 if(!chosen.isValid()||!del||!undo){app.exit(38);return;}
 g->selectionModel()->setCurrentIndex(chosen,QItemSelectionModel::ClearAndSelect);
 del->trigger();
 QTimer::singleShot(1200,&w,[&,path,undo]{
  if(QFileInfo::exists(path)){app.exit(39);return;}
  undo->trigger();
  QTimer::singleShot(1200,&w,[&,path]{
   QFile file(path);
   if(!file.open(QIODevice::ReadOnly)){app.exit(40);return;}
   app.exit(file.readAll()=="preserved"?0:41);
  });
 });
});
if(app.arguments().contains("--mkdir-ui-test"))QTimer::singleShot(1500,&w,[&]{
 auto dir=QDir(app.arguments().value(1)).canonicalPath();
 auto scratch=QDir(QCoreApplication::applicationDirPath()+"/../.tmp").canonicalPath();
 if(!dir.startsWith(scratch+"/")){app.exit(28);return;}
 QAction*newFolder=nullptr;
 for(auto*a:w.actions())if(a->shortcut()==QKeySequence("Ctrl+Shift+N"))newFolder=a;
 if(!newFolder){app.exit(29);return;}
 newFolder->trigger();
 auto*editor=w.findChild<QLineEdit*>("newFolderEditor");
 if(!editor||!editor->isVisible()||!editor->hasFocus()){app.exit(30);return;}
 editor->setText("must-not-create");
 QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
 QApplication::sendEvent(editor,&escape);
 QTimer::singleShot(100,&w,[&,newFolder,dir]{
  if(QFileInfo::exists(QDir(dir).filePath("must-not-create"))){app.exit(31);return;}
  newFolder->trigger();
  auto*editor=w.findChild<QLineEdit*>("newFolderEditor");
  if(!editor||!editor->isVisible()){app.exit(32);return;}
  auto name="myfm-folder-"+QString::number(QCoreApplication::applicationPid());
  auto target=QDir(dir).filePath(name);
  editor->setText(name);
  QKeyEvent confirm(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
  QApplication::sendEvent(editor,&confirm);
  QTimer::singleShot(750,&w,[&,target]{
   auto created=QFileInfo(target).isDir();
   if(created)QDir().rmdir(target);
   app.exit(created?0:33);
  });
 });
});
return app.exec();}
