#pragma once
#include "operation_tasks.hpp"
#include "thin_scroll.hpp"
#include <QtWidgets>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusPendingCall>
#include <functional>
#include <limits>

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
 struct Row {
  QWidget *box=nullptr;
  QLabel *title=nullptr,*detail=nullptr,*state=nullptr,*error=nullptr;
  QProgressBar *progress=nullptr;
  QPushButton *pause=nullptr,*cancel=nullptr;
  bool resume=false;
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
 bool open_=false;

 static bool active(State state){
  return state==State::Running||state==State::Pausing||state==State::Paused||state==State::Cancelling;
 }
 static QString stateText(State state){
  switch(state){
   case State::Running:return tr("Running");
   case State::Pausing:return tr("Pausing after current item");
   case State::Paused:return tr("Paused");
   case State::Cancelling:return tr("Cancelling after current item");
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
 static void assign(QLabel*l,const QString&text,int limit=320){
  const auto display=text.size()>limit?text.left(limit)+QStringLiteral("…"):text;
  if(l->text()!=display)l->setText(display);
  const QString tooltip=text.size()>limit?QStringLiteral("<qt>")+text.left(4096).toHtmlEscaped()+QStringLiteral("</qt>"):QString();
  if(l->toolTip()!=tooltip)l->setToolTip(tooltip);
  l->setVisible(!display.isEmpty());
 }
 static void nativeNotify(const QString&summary,const QString&body){
  // No local filenames, paths, error text, clipboard content or external
  // communication beyond the local desktop notification service. Its
  // absence is harmless; the terminal result remains in the task list.
  auto message=QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"),
   QStringLiteral("/org/freedesktop/Notifications"),QStringLiteral("org.freedesktop.Notifications"),QStringLiteral("Notify"));
  const QVariantMap hints{{QStringLiteral("desktop-entry"),QStringLiteral("myfm")}};
  message.setArguments({QStringLiteral("MyFM"),uint(0),QStringLiteral("myfm"),summary,body,QStringList(),hints,int(-1)});
  QDBusConnection::sessionBus().asyncCall(message,2000);
 }
 void finished(const Task&t){
  // Task registry's terminal callback is exactly once. Notify regardless of
  // popup/exposure; cancelled operations remain visible but are not success.
  // Use generic status, never untrusted title/error paths in notification.
  if(t.state==State::Completed)notify_(tr("File operation completed"),tr("Open MyFM Tasks for details."));
  else if(t.state==State::Failed)notify_(tr("File operation failed"),tr("Open MyFM Tasks for details."));
  else if(t.state==State::Cancelled)notify_(tr("File operation cancelled"),tr("Open MyFM Tasks for details."));
 }
 void makeContents(){
  if(contents_)return;
  contents_=new QWidget;
  contents_->setObjectName(QStringLiteral("taskPopup"));
  auto *layout=new QVBoxLayout(contents_);layout->setContentsMargins(8,6,8,6);layout->setSpacing(6);
  auto*top=new QHBoxLayout;top->setContentsMargins(0,0,0,0);
  auto*heading=new QLabel(tr("Tasks"),contents_);auto bold=heading->font();bold.setBold(true);heading->setFont(bold);
  top->addWidget(heading);top->addStretch();
  clear_=new QPushButton(tr("Clear finished"),contents_);clear_->setObjectName(QStringLiteral("clearFinishedTasks"));
  clear_->setIcon(icon_(QStringLiteral("edit-clear"),QStyle::SP_DialogResetButton));
  connect(clear_,&QPushButton::clicked,this,[this]{tasks_->clearFinished();});top->addWidget(clear_);layout->addLayout(top);
  scroll_=new QScrollArea(contents_);scroll_->setWidgetResizable(true);scroll_->setFrameShape(QFrame::NoFrame);
  scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);ThinScrollStyle::install(scroll_,QPalette::Window);
  rowHost_=new QWidget;rows_=new QVBoxLayout(rowHost_);rows_->setContentsMargins(0,0,0,0);rows_->setSpacing(7);
  empty_=new QLabel(tr("No file operations"),rowHost_);empty_->setObjectName(QStringLiteral("emptyTasks"));
  empty_->setAlignment(Qt::AlignCenter);rows_->addWidget(empty_);rows_->addStretch();
  scroll_->setWidget(rowHost_);layout->addWidget(scroll_);
  auto*action=new QWidgetAction(menu_);action->setDefaultWidget(contents_);menu_->addAction(action);
 }
 Row create(const Task&t){
  Row r;r.box=new QWidget(rowHost_);r.box->setObjectName(QStringLiteral("taskRow"));r.box->setProperty("taskId",QVariant::fromValue(t.id));
  auto*column=new QVBoxLayout(r.box);column->setSpacing(4);column->setContentsMargins(3,2,3,5);
  r.title=new QLabel(r.box);r.title->setWordWrap(true);r.title->setTextFormat(Qt::PlainText);r.title->setObjectName(QStringLiteral("taskTitle"));
  auto f=r.title->font();f.setBold(true);r.title->setFont(f);column->addWidget(r.title);
  r.detail=new QLabel(r.box);r.detail->setWordWrap(true);r.detail->setTextFormat(Qt::PlainText);r.detail->setObjectName(QStringLiteral("taskDetail"));column->addWidget(r.detail);
  r.state=new QLabel(r.box);r.state->setWordWrap(true);r.state->setTextFormat(Qt::PlainText);r.state->setObjectName(QStringLiteral("taskState"));column->addWidget(r.state);
  r.progress=new QProgressBar(r.box);r.progress->setObjectName(QStringLiteral("taskProgress"));r.progress->setTextVisible(false);column->addWidget(r.progress);
  r.error=new QLabel(r.box);r.error->setWordWrap(true);r.error->setTextFormat(Qt::PlainText);r.error->setObjectName(QStringLiteral("taskError"));column->addWidget(r.error);
  auto*control=new QHBoxLayout;control->setContentsMargins(0,0,0,0);control->setSpacing(5);control->addStretch();
  r.pause=new QPushButton(tr("Pause"),r.box);r.pause->setObjectName(QStringLiteral("taskPause"));r.cancel=new QPushButton(tr("Cancel"),r.box);r.cancel->setObjectName(QStringLiteral("taskCancel"));
  r.pause->setIcon(icon_(QStringLiteral("media-playback-pause"),QStyle::SP_MediaPause));r.cancel->setIcon(icon_(QStringLiteral("process-stop"),QStyle::SP_DialogCancelButton));
  connect(r.pause,&QPushButton::clicked,this,[this,id=t.id]{auto i=widgets_.constFind(id);if(i==widgets_.cend())return;const bool resume=i->resume;if(resume)tasks_->resume(id);else tasks_->pause(id);});
  connect(r.cancel,&QPushButton::clicked,this,[this,id=t.id]{tasks_->cancel(id);});
  control->addWidget(r.pause);control->addWidget(r.cancel);column->addLayout(control);
  return r;
 }
 void update(Row&r,const Task&t){
  assign(r.title,t.title);assign(r.detail,t.detail);assign(r.error,t.error);
  const auto amount=progressText(t);
  const auto state=t.state==State::Cancelling&&!t.cancelText.isEmpty()?t.cancelText:stateText(t.state);
  assign(r.state,state+(amount.isEmpty()?QString():QStringLiteral(" · ")+amount)+(t.activity.isEmpty()?QString():QStringLiteral("\n")+t.activity));
  const bool running=active(t.state),known=t.total!=0;
  r.progress->setVisible(running||known);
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
  if(r.resume!=resume){r.resume=resume;r.pause->setText(resume?tr("Resume"):tr("Pause"));r.pause->setIcon(icon_(resume?QStringLiteral("media-playback-start"):QStringLiteral("media-playback-pause"),resume?QStyle::SP_MediaPlay:QStyle::SP_MediaPause));}
  r.pause->setVisible(running&&t.canPause);
  r.pause->setEnabled(t.state==State::Running||resume);
  r.cancel->setVisible(running&&t.canCancel);
  r.cancel->setEnabled(t.state!=State::Cancelling);
 }
 void reconcile(){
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
   if(found==widgets_.end())found=widgets_.insert(t.id,create(t));
   update(*found,t);recent|=!current;
  }
  for(auto i=widgets_.begin();i!=widgets_.end();){
   if(present.contains(i.key())){++i;continue;}
   i->box->hide();i->box->deleteLater();rows_->removeWidget(i->box);i=widgets_.erase(i);
  }
  for(int i=0;i<order.size();++i){
   auto*box=widgets_.value(order.at(i)).box;
   if(rows_->indexOf(box)!=i+1){rows_->removeWidget(box);rows_->insertWidget(i+1,box);}
  }
  empty_->setVisible(order.isEmpty());clear_->setEnabled(recent);
  // Compact constrained popup, independent of file pane width. The scroll
  // area doesn't impose its full content size on the native menu.
  const QRect screen=button_->screen()->availableGeometry();
  const int width=qMax(120,qMin(fontWidth(46),screen.width()-24));
  const int height=qMax(64,qMin(fontHeight(22),screen.height()/2));
  if(scroll_->minimumWidth()!=width||scroll_->maximumWidth()!=width)scroll_->setFixedWidth(width);
  const int wanted=order.isEmpty()?fontHeight(3):qMin(height,qMax(fontHeight(7),rowHost_->sizeHint().height()));
  if(scroll_->minimumHeight()!=wanted||scroll_->maximumHeight()!=wanted)scroll_->setFixedHeight(wanted);
 }
 int fontWidth(int chars)const{return button_->fontMetrics().horizontalAdvance(QString(chars,QLatin1Char('M')));}
 int fontHeight(int lines)const{return button_->fontMetrics().height()*lines;}
 void refresh(){
  int count=0;for(const auto&t:tasks_->rows())count+=active(t.state);
  button_->setCount(count);reconcile();
 }
public:
 OperationTaskPanel(OperationTasks*tasks,QToolBar*toolbar,IconResolver icon,Notify notify={},QObject*parent=nullptr)
  :QObject(parent?parent:toolbar),tasks_(tasks),icon_(std::move(icon)),notify_(notify?std::move(notify):Notify(nativeNotify)),
   button_(new Button(toolbar)),menu_(new QMenu(button_)){
  button_->setObjectName(QStringLiteral("operationTasksButton"));button_->setAccessibleName(tr("Tasks"));button_->setToolTip(tr("Tasks"));button_->setAutoRaise(true);
  button_->setPopupMode(QToolButton::InstantPopup);menu_->setObjectName(QStringLiteral("operationTasksMenu"));button_->setMenu(menu_);
  toolbar->addWidget(button_);refreshTheme(toolbar->iconSize());
  // Build the widget action before showing a native menu (Qt can decline
  // to popup an empty menu); no task row widget exists until first show.
  makeContents();
  connect(menu_,&QMenu::aboutToShow,this,[this]{open_=true;reconcile();});
  connect(menu_,&QMenu::aboutToHide,this,[this]{open_=false;});
  const QPointer<OperationTaskPanel> weak(this);
  tasks_->changed=[weak]{if(weak)weak->refresh();};
  tasks_->terminal=[weak](const Task&t){if(weak)weak->finished(t);};
  refresh();
 }
 void refreshTheme(QSize icons){
  button_->setIcon(icon_(QStringLiteral("view-task"),QStyle::SP_FileDialogDetailedView));button_->setIconSize(icons);
  if(!contents_)return;
  clear_->setIcon(icon_(QStringLiteral("edit-clear"),QStyle::SP_DialogResetButton));
  for(auto i=widgets_.begin();i!=widgets_.end();++i){
   i->pause->setIcon(icon_(i->resume?QStringLiteral("media-playback-start"):QStringLiteral("media-playback-pause"),i->resume?QStyle::SP_MediaPlay:QStyle::SP_MediaPause));
   i->cancel->setIcon(icon_(QStringLiteral("process-stop"),QStyle::SP_DialogCancelButton));
  }
  reconcile();
 }
};
