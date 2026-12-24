#pragma once
#include "selection_band.hpp"
#include "thin_scroll.hpp"
#include "compact_switch.hpp"
#include "usage_session.hpp"
#include <algorithm>

class UsageRows final:public QAbstractTableModel{
public:
 struct Row{quint64 node=0,allocated=0,apparent=0,items=0,errors=0;QString name;bool dir=false,done=false,safe=false,excluded=false;};
 explicit UsageRows(QObject*p):QAbstractTableModel(p){}
 int rowCount(const QModelIndex&p={})const override{return p.isValid()?0:rows.size();}
 int columnCount(const QModelIndex&p={})const override{return p.isValid()?0:5;}
 QVariant headerData(int c,Qt::Orientation o,int role)const override{if(o==Qt::Horizontal&&role==Qt::DisplayRole)return QStringList{"Name","Size","Share","Items","Errors"}.value(c);return {};}
 quint64 total()const{return apparentMode?apparentTotal:allocatedTotal;}
 const Row*at(int i)const{return i>=0&&i<rows.size()?&rows[i]:nullptr;}
 quint64 amount(const Row&r)const{return apparentMode?r.apparent:r.allocated;}
 QVariant data(const QModelIndex&i,int role)const override{
  if(!i.isValid())return {};const auto*r=at(i.row());if(!r)return {};const auto n=amount(*r);const int c=i.column();
  if(role==Qt::DecorationRole&&c==0)return r->dir?compactIcon("folder"):mimeIcon(QMimeDatabase().mimeTypeForFile(r->name,QMimeDatabase::MatchExtension));
  if(role==Qt::UserRole){switch(c){case 0:return r->name;case 1:return QVariant::fromValue(n);case 2:return total()?double(n)/double(total()):0.;case 3:return QVariant::fromValue(r->items);case 4:return QVariant::fromValue(r->errors);}}
  if(role==Qt::ForegroundRole&&r->excluded)return QBrush(QApplication::palette().color(QPalette::PlaceholderText));
  if(role==Qt::TextAlignmentRole&&c!=0)return int(Qt::AlignRight|Qt::AlignVCenter);
  if(role!=Qt::DisplayRole)return {};
  switch(c){case 0:return r->name;case 1:return r->excluded?QStringLiteral("Other filesystem"):QLocale().formattedDataSize(n);case 2:return total()?QString::number(100.*double(n)/double(total()),'f',1)+"%":QStringLiteral("0%");case 3:return QLocale().toString(r->items);case 4:return r->errors?QLocale().toString(r->errors):QString();default:return {};}
 }
 void reset(bool trim=false){beginResetModel();if(trim&&rows.capacity()>8192){QVector<Row>().swap(rows);QHash<quint64,int>().swap(indices);}else{rows.clear();indices.clear();}allocatedTotal=apparentTotal=0;endResetModel();}
 void setApparent(bool value){if(apparentMode==value)return;apparentMode=value;if(rowCount())emit dataChanged(index(0,1),index(rowCount()-1,2));}
 void apply(QVector<Row>&changes){
  if(changes.isEmpty())return;added.clear();int first=rows.size(),last=-1;const auto oldTotal=total();
  for(auto&r:changes){auto existing=indices.constFind(r.node);if(existing==indices.cend()){indices.insert(r.node,rows.size()+added.size());allocatedTotal+=r.allocated;apparentTotal+=r.apparent;added.append(std::move(r));continue;}const int i=*existing;auto&old=i<rows.size()?rows[i]:added[i-rows.size()];allocatedTotal-=old.allocated;apparentTotal-=old.apparent;allocatedTotal+=r.allocated;apparentTotal+=r.apparent;old=std::move(r);if(i<rows.size()){first=qMin(first,i);last=qMax(last,i);}}
  if(!added.isEmpty()){const int start=rows.size();beginInsertRows({},start,start+added.size()-1);for(auto&r:added)rows.append(std::move(r));added.clear();endInsertRows();}
  if(last>=first)emit dataChanged(index(first,0),index(last,4));if(oldTotal!=total()&&rowCount())emit dataChanged(index(0,2),index(rowCount()-1,2),{Qt::DisplayRole,Qt::UserRole});
 }
 void remove(quint64 node){auto found=indices.find(node);if(found==indices.end())return;const int i=*found;beginRemoveRows({},i,i);allocatedTotal-=rows[i].allocated;apparentTotal-=rows[i].apparent;rows.removeAt(i);indices.erase(found);for(int j=i;j<rows.size();++j)indices[rows[j].node]=j;endRemoveRows();if(rowCount())emit dataChanged(index(0,2),index(rowCount()-1,2),{Qt::DisplayRole,Qt::UserRole});}
private:
 QVector<Row> rows,added;QHash<quint64,int> indices;quint64 allocatedTotal=0,apparentTotal=0;bool apparentMode=false;
};
class UsagePercent final:public QStyledItemDelegate{
public:using QStyledItemDelegate::QStyledItemDelegate;
 void paint(QPainter*p,const QStyleOptionViewItem&o,const QModelIndex&i)const override{auto opt=o;initStyleOption(&opt,i);const auto*style=o.widget?o.widget->style():QApplication::style();if(i.column()!=2){drawSharpItem(p,opt,style,o.widget);return;}opt.text.clear();drawSharpItem(p,opt,style,o.widget);p->save();auto bar=o.rect.adjusted(7,6,-7,-6);auto ratio=qBound(0.,i.data(Qt::UserRole).toDouble(),1.);auto bg=o.palette.mid().color();bg.setAlpha(90);p->fillRect(bar,bg);auto fill=bar;fill.setWidth(qRound(bar.width()*ratio));auto color=o.palette.highlight().color();color.setAlpha(170);p->fillRect(fill,color);p->setPen(o.state&QStyle::State_Selected?o.palette.highlightedText().color():o.palette.text().color());p->drawText(bar,Qt::AlignCenter,i.data().toString());p->restore();}
};
class UsagePanel final:public QWidget{
public:
 std::function<void(QString)> navigateRequested;
 std::function<void(QString,QString)> locationResolved;
 std::function<void()> chooseRequested;
 std::function<void(QStringList,bool)> deleteRequested;
 std::function<void(QString)> openFileTabRequested;
 explicit UsagePanel(UsageSession*session,QWidget*parent=nullptr):QWidget(parent),session(session){
  id=session->attach([this](QJsonObject msg){accept(std::move(msg));});
  auto*l=new QVBoxLayout(this);l->setContentsMargins(0,0,0,0);l->setSpacing(0);auto*bar=new QWidget;auto*controls=new QHBoxLayout(bar);controls->setContentsMargins(8,4,8,4);controls->setSpacing(5);
  pause=button("media-playback-pause","Pause scan");stop=button("media-playback-stop","Stop scan");pause->setObjectName("usagePause");stop->setObjectName("usageStop");auto*refresh=button("view-refresh","Refresh analysis");controls->addWidget(pause);controls->addWidget(stop);controls->addWidget(refresh);mode=new QComboBox;mode->setObjectName("usageScope");mode->addItems({"This filesystem","Include mounted folders"});mode->setToolTip("Filesystem scope");controls->addWidget(mode);auto*apparent=new CompactSwitch("Apparent size");apparent->setObjectName("usageApparent");controls->addWidget(apparent);controls->addStretch();summary=new QLabel("Choose a location");summary->setObjectName("usageSummary");controls->addWidget(summary);l->addWidget(bar);
  pages=new QStackedWidget;auto*empty=new QWidget;auto*el=new QVBoxLayout(empty);el->addStretch();auto*title=new QLabel("Disk usage");auto font=title->font();font.setPointSizeF(font.pointSizeF()+3);font.setBold(true);title->setFont(font);title->setAlignment(Qt::AlignHCenter);el->addWidget(title);auto*hint=new QLabel("Choose a folder or drive from Places");hint->setAlignment(Qt::AlignHCenter);el->addWidget(hint);auto*choose=new QPushButton(themed("folder-open"),"Choose Folder…");el->addWidget(choose,0,Qt::AlignHCenter);el->addStretch();pages->addWidget(empty);
  table=new SelectionBandTree;ThinScrollStyle::install(table);table->setObjectName("usageTree");table->setRootIsDecorated(false);table->setUniformRowHeights(true);table->setSelectionBehavior(QAbstractItemView::SelectRows);table->setSelectionMode(QAbstractItemView::ExtendedSelection);table->setSortingEnabled(true);table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setContextMenuPolicy(Qt::CustomContextMenu);table->setItemDelegate(new UsagePercent(table));model=new UsageRows(table);proxy=new QSortFilterProxyModel(table);proxy->setSourceModel(model);proxy->setSortRole(Qt::UserRole);proxy->setSortCaseSensitivity(Qt::CaseInsensitive);table->setModel(proxy);table->header()->setSectionResizeMode(0,QHeaderView::Stretch);table->setColumnWidth(1,125);table->setColumnWidth(2,170);table->setColumnWidth(3,100);table->setColumnWidth(4,80);table->sortByColumn(1,Qt::DescendingOrder);pages->addWidget(table);l->addWidget(pages,1);
  flushTimer.setSingleShot(true);flushTimer.setInterval(45);connect(&flushTimer,&QTimer::timeout,this,[this]{flush();});
  connect(choose,&QPushButton::clicked,this,[this]{if(chooseRequested)chooseRequested();});connect(pause,&QToolButton::clicked,this,[this]{if(path.isEmpty())return;this->session->action(id,status=="scanning"?"pause":"resume");});connect(stop,&QToolButton::clicked,this,[this]{if(!path.isEmpty())this->session->action(id,"stop");});connect(refresh,&QToolButton::clicked,this,[this]{if(!path.isEmpty())subscribe(true);});connect(mode,&QComboBox::currentIndexChanged,this,[this]{if(!path.isEmpty())subscribe(false);});connect(apparent,&QCheckBox::toggled,this,[this](bool checked){model->setApparent(checked);updateSummary();});
  connect(table,&QAbstractItemView::doubleClicked,this,[this](QModelIndex i){const auto*r=model->at(proxy->mapToSource(i).row());if(r&&r->dir&&r->safe&&navigateRequested)navigateRequested(QDir(path).filePath(r->name));});connect(table,&QWidget::customContextMenuRequested,this,[this](QPoint point){context(point);});updateSummary();
 }
 ~UsagePanel()override{retire();}
 void setWindowExposed(bool exposed){windowExposed=exposed;syncProjection();}
 void retire(){if(retired)return;retired=true;projectionExposed=false;if(activeMenu)activeMenu->close();flushTimer.stop();if(session)session->detach(id);}
 QAbstractItemView*view()const{return table;}
 QString location()const{return path;}
 bool partitionOnly()const{return mode->currentIndex()==0;}
 QStringList selection()const{QStringList paths;for(const auto&i:table->selectionModel()->selectedRows()){auto*r=model->at(proxy->mapToSource(i).row());if(!r||!r->safe||r->excluded)return {};paths<<QDir(path).filePath(r->name);}return paths;}
 void showPath(QString p,bool force=false){if(retired||p.isEmpty())return;p=QDir::cleanPath(p);if(path==p&&!force)return;const bool changed=path!=p;path=p;pages->setCurrentWidget(table);subscribe(force,changed);}
 void setPartitionOnly(bool value){QSignalBlocker block(mode);mode->setCurrentIndex(value?0:1);}
protected:
 void showEvent(QShowEvent*e)override{QWidget::showEvent(e);syncProjection();}
 void hideEvent(QHideEvent*e)override{QWidget::hideEvent(e);syncProjection();}
private:
 void syncProjection(){
  const bool next=windowExposed&&isVisible()&&!retired;if(projectionExposed==next)return;projectionExposed=next;
  if(!next){if(activeMenu)activeMenu->close();flushTimer.stop();proxy->setDynamicSortFilter(false);return;}
  // Keep worker demand while hidden; admit queued model rows and sort once
  // when this panel becomes visible, without a per-batch hidden summary.
  flush();if(!proxy->dynamicSortFilter())proxy->setDynamicSortFilter(true);
 }
 UsageSession*session;quint64 id=0,request=0,epoch=0;bool retired=false,windowExposed=true,projectionExposed=false;QString path,status="idle",message;QStackedWidget*pages;QTreeView*table;UsageRows*model;QSortFilterProxyModel*proxy;QToolButton*pause,*stop;QComboBox*mode;QLabel*summary;QTimer flushTimer;QVector<UsageRows::Row> pending;QPointer<QMenu> activeMenu;
 static QToolButton*button(const QString&icon,const QString&tooltip){auto*b=new QToolButton;b->setAutoRaise(true);b->setIcon(compactIcon(icon));b->setToolTip(tooltip);b->setIconSize({18,18});return b;}
 void subscribe(bool force,bool trim=false){if(activeMenu)activeMenu->close();flushTimer.stop();pending.clear();model->reset(trim);epoch=0;status="scanning";message.clear();updateSummary();session->subscribe(id,++request,path,!partitionOnly(),force);}
 void flush(){flushTimer.stop();if(!pending.isEmpty()){proxy->setDynamicSortFilter(false);model->apply(pending);pending.clear();if(projectionExposed&&(model->rowCount()<=12000||status!="scanning"))proxy->setDynamicSortFilter(true);}updateSummary();}
 void updateSummary(){if(!projectionExposed)return;const bool scanning=status=="scanning";pause->setEnabled(scanning||status=="paused"||status=="stopped");pause->setIcon(compactIcon(scanning?"media-playback-pause":"media-playback-start"));pause->setToolTip(scanning?"Pause scan":"Resume scan");stop->setEnabled(scanning||status=="paused");auto title=status=="idle"?QStringLiteral("Choose a location"):status=="scanning"?QStringLiteral("Scanning"):status=="complete"?QStringLiteral("Complete"):status=="paused"?QStringLiteral("Paused"):status=="stopped"?QStringLiteral("Stopped"):QStringLiteral("Error");if(status=="error"&&!message.isEmpty())title+=": "+message.left(100);else if(status!="idle")title+=" · "+QLocale().formattedDataSize(model->total());summary->setText(title);summary->setToolTip(message);}
 void accept(QJsonObject o){if(retired)return;const auto type=o.value("type").toString();if(type=="worker_error"){flush();status="error";message=o.value("message").toString();updateSummary();return;}if(quint64(o.value("request").toInteger())!=request)return;const auto e=quint64(o.value("epoch").toInteger());if(type=="begin"){if(activeMenu)activeMenu->close();flushTimer.stop();pending.clear();model->reset();if(o.value("version").toInt()!=1){epoch=0;status="error";message="Unsupported usage worker protocol";updateSummary();return;}epoch=e;const auto resolved=o.value("path").toString();if(resolved.startsWith('/')&&resolved!=path){auto previous=path;path=resolved;if(locationResolved)locationResolved(previous,resolved);}status="scanning";message.clear();updateSummary();return;}if(epoch!=e)return;
  if(type=="rows"){const auto batch=o.value("rows").toArray();if(o.value("version").toInt()!=1||batch.size()>256){status="error";message="Invalid usage row batch";updateSummary();return;}const auto previous=pending.size();for(const auto&v:batch){auto r=v.toArray();if((r.size()!=10&&r.size()!=11)||!r[1].isString()||!r[2].isBool()||!r[7].isBool()||!r[8].isBool()||!r[9].isBool()){pending.resize(previous);status="error";message="Invalid usage row";updateSummary();return;}const qint64 node=r[0].toInteger(-1),allocated=r[3].toInteger(-1),apparent=r[4].toInteger(-1),items=r[5].toInteger(-1),errors=r[6].toInteger(-1);if(node<=0||allocated<0||apparent<0||items<0||errors<0){pending.resize(previous);status="error";message="Invalid usage size or identity";updateSummary();return;}auto name=r[1].toString();const bool safe=r[8].toBool()&&!name.isEmpty()&&!name.contains('/')&&name!="."&&name!="..";pending.append({quint64(node),quint64(allocated),quint64(apparent),quint64(items),quint64(errors),std::move(name),r[2].toBool(),r[7].toBool(),safe,r[9].toBool()});}if(projectionExposed&&!flushTimer.isActive())flushTimer.start();if(pending.size()>=2048)flush();}
  else if(type=="remove"){flush();model->remove(quint64(o.value("node").toInteger()));updateSummary();}else if(type=="state"){status=o.value("status").toString();message=o.value("message").toString();flush();if(projectionExposed&&status!="scanning"&&!proxy->dynamicSortFilter())proxy->setDynamicSortFilter(true);updateSummary();}
 }
 void context(QPoint point){auto i=table->indexAt(point);if(!i.isValid())return;if(!table->selectionModel()->isSelected(i)){table->selectionModel()->select(i,QItemSelectionModel::ClearAndSelect|QItemSelectionModel::Rows);table->setCurrentIndex(i);}const auto*r=model->at(proxy->mapToSource(i).row());if(!r)return;QMenu menu;activeMenu=&menu;QPointer<UsagePanel> self(this);const auto scope=path;const auto viewRequest=request,viewEpoch=epoch;auto admitted=[self,scope,viewRequest,viewEpoch]{return self&&!self->retired&&self->path==scope&&self->request==viewRequest&&self->epoch==viewEpoch;};const auto target=r->safe?QDir(path).filePath(r->name):QString();if(r->dir&&!target.isEmpty()){auto*a=menu.addAction(compactIcon("folder-open"),"Analyze Folder");connect(a,&QAction::triggered,&menu,[self,target,admitted]{if(admitted()&&self->navigateRequested)self->navigateRequested(target);});auto*file=menu.addAction(compactIcon("tab-new"),"Open in File Tab");connect(file,&QAction::triggered,&menu,[self,target,admitted]{if(admitted()&&self->openFileTabRequested)self->openFileTabRequested(target);});menu.addSeparator();}auto paths=selection();auto*trash=menu.addAction(compactIcon("user-trash"),"Move to Trash");auto*remove=menu.addAction(compactIcon("edit-delete"),"Delete Permanently…");trash->setShortcut(QKeySequence("Delete"));trash->setShortcutContext(Qt::WidgetShortcut);remove->setShortcut(QKeySequence("Shift+Delete"));remove->setShortcutContext(Qt::WidgetShortcut);trash->setEnabled(!paths.isEmpty());remove->setEnabled(!paths.isEmpty());connect(trash,&QAction::triggered,&menu,[self,paths,admitted]{if(admitted()&&self->deleteRequested)self->deleteRequested(paths,false);});connect(remove,&QAction::triggered,&menu,[self,paths,admitted]{if(admitted()&&self->deleteRequested)self->deleteRequested(paths,true);});menu.exec(table->viewport()->mapToGlobal(point));if(self)self->activeMenu.clear();}
};
