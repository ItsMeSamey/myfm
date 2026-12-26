#pragma once
#include "operation_tasks.hpp"
#include "thin_scroll.hpp"
#include <QtWidgets>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusPendingCall>
#include <QtDBus/QDBusPendingCallWatcher>
#include <QtDBus/QDBusPendingReply>
#include <functional>
#include <memory>
#include <limits>

// MyFM's own foreground presence, shared by independently opened windows.
// D-Bus owns the lease: disconnect removes it even on abnormal exit. Requests
// are ordered on one connection; ReleaseName also cancels a queued request,
// so a process which lost focus cannot later acquire a stale lease.
class TaskNotificationFocus final:public QObject {
 QDBusConnection bus_=QDBusConnection::sessionBus();
 static QString name(){return QStringLiteral("io.github.ItsMeSamey.MyFM.Foreground");}
 static QDBusMessage request(const QString&method){
  return QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.DBus"),
   QStringLiteral("/org/freedesktop/DBus"),QStringLiteral("org.freedesktop.DBus"),method);
 }
 void publish(Qt::ApplicationState state){
  if(!bus_.isConnected())return;
  const bool active=state==Qt::ApplicationActive;
  auto message=request(active?QStringLiteral("RequestName"):QStringLiteral("ReleaseName"));
  message<<name();if(active)message<<uint(0); // queue if previous owner has not released yet
  bus_.asyncCall(message,2000);
 }
 explicit TaskNotificationFocus(QObject*parent):QObject(parent){
  connect(qApp,&QGuiApplication::applicationStateChanged,this,[this](Qt::ApplicationState state){publish(state);});
  publish(QGuiApplication::applicationState());
 }
public:
 static TaskNotificationFocus& instance(){static auto*focus=new TaskNotificationFocus(qApp);return *focus;}
 void ifBackground(std::function<void()> notify){
  if(QGuiApplication::applicationState()==Qt::ApplicationActive)return;
  if(!bus_.isConnected()){notify();return;}
  auto message=request(QStringLiteral("NameHasOwner"));message<<name();
  // Keep the event loop (not the window) alive through the bounded
  // query if the last window closes after the task became terminal.
  auto keepAlive=std::make_shared<QEventLoopLocker>();
  auto*watcher=new QDBusPendingCallWatcher(bus_.asyncCall(message,2000),this);
  connect(watcher,&QDBusPendingCallWatcher::finished,this,[watcher,notify=std::move(notify),keepAlive]{
   const QDBusPendingReply<bool> reply=*watcher;watcher->deleteLater();
   // If the session bus fails, retain the local-focus fallback. Never
   // block the UI waiting for another process or a desktop service.
   if(QGuiApplication::applicationState()!=Qt::ApplicationActive&&(reply.isError()||!reply.value()))notify();
  });
 }
};

// One window-wide operation entry point. No hidden progress widgets or idle
// refresh timer: the toolbar badge follows registry changes, the popup is
// built on first use, and only visible rows receive progress updates.
class OperationTaskPanel final:public QObject {
public:
 using Task=OperationTasks::Task;
 using State=OperationTasks::State;
 using IconResolver=std::function<QIcon(const QString&,QStyle::StandardPixmap)>;
 using Notify=std::function<void(const QString&,const QString&)>;
private:
 class Button final:public QToolButton {
  int count_=0;
 public:
  using QToolButton::QToolButton;
  int count()const{return count_;}
  void setCount(int count){
   if(count_==count)return;
   count_=count;
   setAccessibleName(count?tr("Tasks, %1 active").arg(count):tr("Tasks"));
   setToolTip(accessibleName());update();
  }
 protected:
  void paintEvent(QPaintEvent*e)override{
   QToolButton::paintEvent(e);
   if(!count_)return;
   QPainter p(this);
   auto f=font();f.setBold(true);f.setPixelSize(qMax(9,fontMetrics().height()*2/3));p.setFont(f);
   const QString text=count_>99?QStringLiteral("99+"):QString::number(count_);
   const auto fm=p.fontMetrics();
   const QRect logical(width()-fm.horizontalAdvance(text)-5,1,fm.horizontalAdvance(text)+4,fm.height()+1);
   const auto box=QStyle::visualRect(layoutDirection(),rect(),logical);
   p.fillRect(box,palette().color(QPalette::Highlight));
   p.setPen(palette().color(QPalette::HighlightedText));p.drawText(box,Qt::AlignCenter,text);
  }
 };
 // Fixed single-line metrics keep long paths/error strings from widening
 // or growing popup rows. Native label text/accessibility remains available;
 // paint only the ellipsized visible text, tooltip holds the full summary.
 class Line final:public QLabel {
 public:
  using QLabel::QLabel;
  QSize minimumSizeHint()const override{return {0,fontMetrics().height()};}
  QSize sizeHint()const override{return {fontMetrics().averageCharWidth()*12,fontMetrics().height()};}
 protected:
  void paintEvent(QPaintEvent*)override{
   QPainter p(this);p.setFont(font());
   const auto area=contentsRect();
   const auto clipped=fontMetrics().elidedText(text(),Qt::ElideMiddle,area.width());
   const auto align=QStyle::visualAlignment(layoutDirection(),Qt::AlignVCenter|Qt::AlignLeft);
   style()->drawItemText(&p,area,align,palette(),isEnabled(),clipped,foregroundRole());
  }
 };
 struct Row {
  QWidget *box=nullptr,*activity=nullptr;
  QLabel *icon=nullptr,*title=nullptr,*detail=nullptr,*state=nullptr,*summary=nullptr;
  QProgressBar *progress=nullptr;
  QToolButton *pause=nullptr,*cancel=nullptr;
  State lastState=State::Running;
  bool resume=false,initialized=false,wasPause=false,wasCancel=false;
 };
 OperationTasks* tasks_;
 IconResolver icon_;
 Notify notify_;
 Button *button_;
 QMenu *menu_;
 QWidget *contents_=nullptr,*rowHost_=nullptr;
 QScrollArea *scroll_=nullptr;
 QVBoxLayout *rows_=nullptr;
 QLabel *empty_=nullptr;
 QPushButton *clear_=nullptr;
 QHash<quint64,Row> widgets_;
 bool open_=false,popupMetricsReady_=false;
 QFont popupMetricsFont_;

 static bool active(State state){
  return state==State::Running||state==State::Pausing||state==State::Paused||state==State::Cancelling;
 }
 static QString stateText(State state,bool currentCopy=false){
  switch(state){
   case State::Running:return tr("Running");
   case State::Pausing:return currentCopy?tr("Pausing current copy"):tr("Pausing after current item");
   case State::Paused:return tr("Paused");
   case State::Cancelling:return currentCopy?tr("Cancelling current copy safely"):tr("Cancelling after current item");
   case State::Completed:return tr("Completed");
   case State::Failed:return tr("Failed");
   case State::Cancelled:return tr("Cancelled");
  }
  return {};
 }
 static QString amount(quint64 n,const QString&unit){
  if(unit==QStringLiteral("bytes")&&n<=quint64(std::numeric_limits<qint64>::max()))
   return QLocale().formattedDataSize(qint64(n));
  return QLocale().toString(n);
 }
 static QString progressText(const Task&t){
  if(!t.total)return t.done?tr("%1 %2 processed").arg(amount(t.done,t.unit),t.unit==QStringLiteral("bytes")?QString():t.unit).simplified():QString();
  auto text=tr("%1 / %2").arg(amount(t.done,t.unit),amount(t.total,t.unit));
  if(t.unit!=QStringLiteral("bytes")&&!t.unit.isEmpty())text+=QStringLiteral(" ")+t.unit;
  return text;
 }
 static QString joined(const QStringList&fields){
  QStringList nonempty;for(const auto&field:fields)if(!field.isEmpty())nonempty.append(field);
  return nonempty.join(QStringLiteral(" · "));
 }
 static void assign(QLabel*l,QString text){
  if(text.size()>4096){text.truncate(4096);text+=QStringLiteral("…");}
  auto display=text;display.replace(QLatin1Char('\n'),QLatin1Char(' '));display.replace(QLatin1Char('\r'),QLatin1Char(' '));
  if(l->text()!=display)l->setText(display);
  const auto tooltip=text.isEmpty()?QString():QStringLiteral("<qt>%1</qt>").arg(text.toHtmlEscaped());
  if(l->toolTip()!=tooltip)l->setToolTip(tooltip);
 }
 static QString shortState(State state){
  if(state==State::Pausing)return tr("Pausing…");
  if(state==State::Cancelling)return tr("Cancelling…");
  return stateText(state);
 }
 int iconExtent()const{return qMax(menu_->fontMetrics().height()-2,menu_->style()->pixelMetric(QStyle::PM_SmallIconSize,nullptr,menu_));}
 void rowIcon(Row&r,State state){
  const auto name=state==State::Completed?QStringLiteral("dialog-ok-apply"):state==State::Failed?QStringLiteral("dialog-error"):state==State::Cancelled?QStringLiteral("process-stop"):state==State::Paused?QStringLiteral("media-playback-pause"):QStringLiteral("view-task");
  const auto fallback=state==State::Completed?QStyle::SP_DialogApplyButton:state==State::Failed?QStyle::SP_MessageBoxCritical:state==State::Cancelled?QStyle::SP_DialogCancelButton:state==State::Paused?QStyle::SP_MediaPause:QStyle::SP_FileDialogDetailedView;
  const int size=iconExtent();r.icon->setFixedSize(size,size);
  r.icon->setPixmap(icon_(name,fallback).pixmap(QSize(size,size),r.icon->devicePixelRatioF()));
 }
 void controlStyle(QToolButton*b,const QString&name,QStyle::StandardPixmap fallback,const QString&label){
  const int size=iconExtent();b->setIconSize(QSize(size,size));b->setFixedSize(size+8,size+6);
  b->setIcon(icon_(name,fallback));b->setAccessibleName(label);b->setToolTip(label);
 }
 void pauseStyle(Row&r){controlStyle(r.pause,r.resume?QStringLiteral("media-playback-start"):QStringLiteral("media-playback-pause"),r.resume?QStyle::SP_MediaPlay:QStyle::SP_MediaPause,r.resume?tr("Resume"):tr("Pause"));}
 static void nativeNotify(const QString&summary,const QString&body){
  // No local filenames, paths, error text, clipboard content or external
  // communication beyond the local desktop notification service. Its
  // absence is harmless; the terminal result remains in the task list.
  auto message=QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"),
   QStringLiteral("/org/freedesktop/Notifications"),QStringLiteral("org.freedesktop.Notifications"),QStringLiteral("Notify"));
  const QVariantMap hints{{QStringLiteral("desktop-entry"),QStringLiteral("myfm")}};
  message.setArguments({QStringLiteral("MyFM"),uint(0),QStringLiteral("myfm"),summary,body,QStringList(),hints,int(-1)});
  const auto bus=QDBusConnection::sessionBus();if(!bus.isConnected())return;
  // The previous foreground query may release the last quit lock. Keep
  // this one until the actual Notify call is delivered or times out.
  auto keepAlive=std::make_shared<QEventLoopLocker>();
  auto*watcher=new QDBusPendingCallWatcher(bus.asyncCall(message,2000),qApp);
  connect(watcher,&QDBusPendingCallWatcher::finished,qApp,[watcher,keepAlive]{watcher->deleteLater();});
 }
 void finished(const Task&t){
  // A cooperating target mirrors the source-owned task; only its actual
  // worker owner sends the desktop completion notification.
  if(!t.notifyCompletion)return;
  // Registry/task rows and inline errors are independent of desktop
  // notifications. Only a background completion may reach the desktop.
  QString summary;
  if(t.state==State::Completed)summary=tr("File operation completed");
  else if(t.state==State::Failed)summary=tr("File operation failed");
  else if(t.state==State::Cancelled)summary=tr("File operation cancelled");
  else return;
  const auto body=tr("Open MyFM Tasks for details.");
  if(!notify_){
   // The production sink is application-owned and does not depend on the
   // panel surviving an asynchronous foreground query. Injected sinks
   // may capture widget/fixture state, so retain their explicit guard.
   TaskNotificationFocus::instance().ifBackground([summary,body]{nativeNotify(summary,body);});
  }else TaskNotificationFocus::instance().ifBackground([weak=QPointer<OperationTaskPanel>(this),summary,body]{if(weak)weak->notify_(summary,body);});
 }
 void makeContents(){
  if(contents_)return;
  contents_=new QWidget;
  contents_->setObjectName(QStringLiteral("taskPopup"));
  auto *layout=new QVBoxLayout(contents_);layout->setContentsMargins(6,4,6,4);layout->setSpacing(4);
  auto*top=new QHBoxLayout;top->setContentsMargins(0,0,0,0);
  auto*heading=new QLabel(tr("Tasks"),contents_);auto bold=heading->font();bold.setBold(true);heading->setFont(bold);
  top->addWidget(heading);top->addStretch();
  clear_=new QPushButton(tr("Clear finished"),contents_);clear_->setObjectName(QStringLiteral("clearFinishedTasks"));
  clear_->setIcon(icon_(QStringLiteral("edit-clear"),QStyle::SP_DialogResetButton));
  connect(clear_,&QPushButton::clicked,this,[this]{tasks_->clearFinished();});top->addWidget(clear_);layout->addLayout(top);
  scroll_=new QScrollArea(contents_);scroll_->setWidgetResizable(true);scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setObjectName(QStringLiteral("taskScroll"));scroll_->setFocusPolicy(Qt::StrongFocus);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);ThinScrollStyle::install(scroll_,QPalette::Window);
  rowHost_=new QWidget;rows_=new QVBoxLayout(rowHost_);rows_->setContentsMargins(0,0,0,0);rows_->setSpacing(2);rows_->setSizeConstraint(QLayout::SetMinimumSize);
  empty_=new QLabel(tr("No file operations"),rowHost_);empty_->setObjectName(QStringLiteral("emptyTasks"));
  empty_->setAlignment(Qt::AlignCenter);rows_->addWidget(empty_);rows_->addStretch();
  scroll_->setWidget(rowHost_);layout->addWidget(scroll_);
  auto*action=new QWidgetAction(menu_);action->setDefaultWidget(contents_);menu_->addAction(action);
 }
 Row create(const Task&t){
  Row r;r.box=new QWidget(rowHost_);r.box->setObjectName(QStringLiteral("taskRow"));r.box->setProperty("taskId",QVariant::fromValue(t.id));
  // The viewport can be taller than the list. Only the final stretch may
  // absorb spare height; a task row remains its natural one/two-line hint.
  r.box->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);
  auto*column=new QVBoxLayout(r.box);column->setSpacing(2);column->setContentsMargins(2,1,2,1);
  auto*top=new QHBoxLayout;top->setContentsMargins(0,0,0,0);top->setSpacing(5);
  r.icon=new QLabel(r.box);r.icon->setObjectName(QStringLiteral("taskIcon"));top->addWidget(r.icon);
  auto line=[&](const char*name){auto*l=new Line(r.box);l->setObjectName(QString::fromLatin1(name));l->setTextFormat(Qt::PlainText);l->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);return l;};
  r.title=line("taskTitle");top->addWidget(r.title,1);
  r.state=new QLabel(r.box);r.state->setObjectName(QStringLiteral("taskState"));r.state->setTextFormat(Qt::PlainText);top->addWidget(r.state);
  r.summary=line("taskSummary");top->addWidget(r.summary,2);
  r.pause=new QToolButton(r.box);r.pause->setObjectName(QStringLiteral("taskPause"));r.cancel=new QToolButton(r.box);r.cancel->setObjectName(QStringLiteral("taskCancel"));
  for(auto*b:{r.pause,r.cancel}){b->setAutoRaise(true);b->setToolButtonStyle(Qt::ToolButtonIconOnly);top->addWidget(b);}
  pauseStyle(r);controlStyle(r.cancel,QStringLiteral("process-stop"),QStyle::SP_DialogCancelButton,tr("Cancel"));
  connect(r.pause,&QToolButton::clicked,this,[this,id=t.id]{auto i=widgets_.constFind(id);if(i==widgets_.cend())return;const bool resume=i->resume;if(resume)tasks_->resume(id);else tasks_->pause(id);});
  connect(r.cancel,&QToolButton::clicked,this,[this,id=t.id]{tasks_->cancel(id);});
  column->addLayout(top);
  r.activity=new QWidget(r.box);auto*activity=new QHBoxLayout(r.activity);activity->setContentsMargins(iconExtent()+5,0,0,0);activity->setSpacing(5);
  r.progress=new QProgressBar(r.activity);r.progress->setObjectName(QStringLiteral("taskProgress"));r.progress->setTextVisible(false);r.progress->setFixedHeight(qMax(5,menu_->fontMetrics().height()/3));activity->addWidget(r.progress,1);
  r.detail=line("taskDetail");activity->addWidget(r.detail,2);column->addWidget(r.activity);
  return r;
 }
 bool update(Row&r,const Task&t){
  const bool running=active(t.state),known=t.total!=0;
  const bool resize=!r.initialized||active(r.lastState)!=running||r.wasPause!=t.canPause||r.wasCancel!=t.canCancel;
  if(!r.initialized||r.lastState!=t.state){rowIcon(r,t.state);r.lastState=t.state;}
  r.initialized=true;r.wasPause=t.canPause;r.wasCancel=t.canCancel;
  const auto count=progressText(t);
  const auto fullState=t.state==State::Cancelling&&!t.cancelText.isEmpty()?t.cancelText:stateText(t.state,t.currentCopyControl);
  assign(r.title,t.title);const auto status=shortState(t.state);
  if(r.state->text()!=status)r.state->setText(status);if(r.state->toolTip()!=fullState)r.state->setToolTip(fullState);
  assign(r.summary,running?QString():joined({t.error,count,t.detail}));
  // Preserve partial/error detail and original paths as a compact terminal
  // summary (full text on hover). Running progress/controls never imply an
  // unsupported cancel or pause. No terminal row allocates extra height.
  assign(r.detail,running?joined({count,t.activity,t.detail}):QString());
  r.summary->setVisible(!running);r.activity->setVisible(running);
  r.progress->setVisible(running);
  if(known){
   constexpr int scale=1000;
   if(r.progress->maximum()!=scale)r.progress->setRange(0,scale);
   const auto value=int(qMin<long double>(1.,static_cast<long double>(t.done)/static_cast<long double>(t.total))*scale);
   if(r.progress->value()!=value)r.progress->setValue(value);
  }else if(running&&t.state!=State::Paused&&t.state!=State::Pausing){
   if(r.progress->maximum()!=0)r.progress->setRange(0,0);
  }else{
   if(r.progress->maximum()!=1)r.progress->setRange(0,1);
   if(r.progress->value()!=0)r.progress->setValue(0);
  }
  const bool resume=t.state==State::Paused||t.state==State::Pausing;
  if(r.resume!=resume){r.resume=resume;pauseStyle(r);}
  r.pause->setVisible(running&&t.canPause);r.pause->setEnabled(t.state==State::Running||resume);
  r.cancel->setVisible(running&&t.canCancel);r.cancel->setEnabled(t.state!=State::Cancelling);
  return resize;
 }
 void reconcile(bool geometryChanged=false){
  if(!open_)return;
  makeContents();
  QSet<quint64> present;
  QList<quint64> order;bool recent=false;
  // Newest-first within active and recent groups, without reconstructing a
  // row or stealing focus on every progress update.
  for(bool current:{true,false})for(auto i=tasks_->rows().crbegin();i!=tasks_->rows().crend();++i){
   const auto&t=*i;if(active(t.state)!=current)continue;
   present.insert(t.id);order.append(t.id);
   auto found=widgets_.find(t.id);
   if(found==widgets_.end()){found=widgets_.insert(t.id,create(t));geometryChanged=true;}
   geometryChanged|=update(*found,t);recent|=!current;
  }
  for(auto i=widgets_.begin();i!=widgets_.end();){
   if(present.contains(i.key())){++i;continue;}
   i->box->hide();i->box->deleteLater();rows_->removeWidget(i->box);i=widgets_.erase(i);geometryChanged=true;
  }
  for(int i=0;i<order.size();++i){
   auto*box=widgets_.value(order.at(i)).box;
   if(rows_->indexOf(box)!=i+1){rows_->removeWidget(box);rows_->insertWidget(i+1,box);box->show();geometryChanged=true;}
  }
  empty_->setVisible(order.isEmpty());clear_->setEnabled(recent);
  if(geometryChanged)fitPopup(order.isEmpty());
 }
 void fitPopup(bool noRows){
  // Use the larger space above/below the toolbar, bounded by the output.
  // A native menu can position itself on either side of its anchor. Keep
  // a little surrounding context instead of capping to half the screen.
  const QRect screen=button_->screen()->availableGeometry();
  const int width=qMax(1,qMin(menu_->fontMetrics().averageCharWidth()*84,screen.width()-24));
  const int header=clear_->sizeHint().height()+16;
  const int above=qMax(0,button_->mapToGlobal(QPoint(0,0)).y()-screen.top());
  const int below=qMax(0,screen.bottom()-button_->mapToGlobal(QPoint(0,button_->height())).y());
  const int available=qMax(1,qMin(screen.height()*4/5,qMax(above,below))-header);
  if(scroll_->minimumWidth()!=width||scroll_->maximumWidth()!=width)scroll_->setFixedWidth(width);
  rows_->invalidate();rows_->activate();
  const int content=qMax(1,rows_->minimumSize().height());
  const int wanted=qMin(available,noRows?qMax(content,menu_->fontMetrics().height()*2):content);
  if(scroll_->minimumHeight()!=wanted||scroll_->maximumHeight()!=wanted)scroll_->setFixedHeight(wanted);
  // Explicit admission avoids disappearing/transient native scrollbars on
  // QWidgetAction popups. The row host minimum is the actual visible rows.
  const auto policy=content>wanted?Qt::ScrollBarAlwaysOn:Qt::ScrollBarAlwaysOff;
  if(scroll_->verticalScrollBarPolicy()!=policy)scroll_->setVerticalScrollBarPolicy(policy);
 }
 // A QMenu is a top-level popup; Qt may preserve a different font from
 // its toolbar parent. Do not size its row icons from the toolbar while
 // painting smaller text (or vice versa). Explicitly synchronize at show
 // and theme/font change, without a timer or hidden-row progress churn.
 void refreshPopupMetrics(bool force=false){
  const auto wanted=button_->font();
  const bool fontChanged=!popupMetricsReady_||popupMetricsFont_!=wanted||menu_->font()!=wanted;
  if(menu_->font()!=wanted)menu_->setFont(wanted);
  if(!fontChanged&&!force)return;
  popupMetricsFont_=wanted;popupMetricsReady_=true;
  for(auto i=widgets_.begin();i!=widgets_.end();++i){
   rowIcon(*i,i->lastState);pauseStyle(*i);
   controlStyle(i->cancel,QStringLiteral("process-stop"),QStyle::SP_DialogCancelButton,tr("Cancel"));
   i->progress->setFixedHeight(qMax(5,menu_->fontMetrics().height()/3));
   if(auto*l=i->activity->layout())l->setContentsMargins(iconExtent()+5,0,0,0);
  }
 }
 void refresh(quint64 id=0){
  if(id){
   if(!open_)return;
   const auto*t=tasks_->row(id);auto found=widgets_.find(id);
   if(!t||found==widgets_.end()){reconcile();return;}
   if(update(*found,*t))fitPopup(false);
   return;
  }
  button_->setCount(tasks_->activeCount());reconcile();
 }
public:
 OperationTaskPanel(OperationTasks*tasks,QToolBar*toolbar,IconResolver icon,Notify notify={},QObject*parent=nullptr)
  :QObject(parent?parent:toolbar),tasks_(tasks),icon_(std::move(icon)),notify_(std::move(notify)),
   button_(new Button(toolbar)),menu_(new QMenu(button_)){
  TaskNotificationFocus::instance();
  button_->setObjectName(QStringLiteral("operationTasksButton"));button_->setAccessibleName(tr("Tasks"));button_->setToolTip(tr("Tasks"));button_->setAutoRaise(true);
  button_->setPopupMode(QToolButton::InstantPopup);menu_->setFont(button_->font());menu_->setObjectName(QStringLiteral("operationTasksMenu"));button_->setMenu(menu_);
  toolbar->addWidget(button_);refreshTheme(toolbar->iconSize());
  // Build the widget action before showing a native menu (Qt can decline
  // to popup an empty menu); no task row widget exists until first show.
  makeContents();
  connect(menu_,&QMenu::aboutToShow,this,[this]{open_=true;refreshPopupMetrics();reconcile(true);QTimer::singleShot(0,this,[this]{if(open_)scroll_->setFocus(Qt::PopupFocusReason);});});
  connect(menu_,&QMenu::aboutToHide,this,[this]{open_=false;});
  const QPointer<OperationTaskPanel> weak(this);
  tasks_->changed=[weak](quint64 id){if(weak)weak->refresh(id);};
  tasks_->terminal=[weak](const Task&t){if(weak)weak->finished(t);};
  refresh();
 }
 void refreshTheme(QSize icons){
  button_->setIcon(icon_(QStringLiteral("view-task"),QStyle::SP_FileDialogDetailedView));button_->setIconSize(icons);
  if(!contents_)return;
  clear_->setIcon(icon_(QStringLiteral("edit-clear"),QStyle::SP_DialogResetButton));
  refreshPopupMetrics(true);
  reconcile(true);
 }
};
