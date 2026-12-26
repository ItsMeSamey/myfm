#include "../ui/operation_task_panel.hpp"
#include <cstdio>
#include <QSocketNotifier>
#include <QtDBus/QDBusVirtualObject>
#include <unistd.h>


// Only on the private fixture bus. The ordinary peer receives the real
// production Notify call without exposing a desktop notification daemon.
class FixtureNotificationSink final:public QDBusVirtualObject {
public:
 using QDBusVirtualObject::QDBusVirtualObject;
 QString introspect(const QString&)const override{return {};}
 bool handleMessage(const QDBusMessage&message,const QDBusConnection&connection)override{
  if(message.interface()!=QStringLiteral("org.freedesktop.Notifications")||message.member()!=QStringLiteral("Notify"))return false;
  const auto a=message.arguments();
  if(a.size()!=8||a.at(0).toString()!=QStringLiteral("MyFM")||a.at(3).toString()!=QStringLiteral("File operation completed")||a.at(4).toString()!=QStringLiteral("Open MyFM Tasks for details.")){
   fprintf(stderr,"TEST_NATIVE_NOTIFY unexpected payload\n");qApp->exit(21);return true;
  }
  fprintf(stdout,"TEST_NATIVE_NOTIFY received generic completed\n");fflush(stdout);
  // Keep the sending process's quit lock observable across the actual
  // asynchronous service reply. No production delay or timer.
  QTimer::singleShot(100,this,[connection,message]{connection.send(message.createReply(QVariant::fromValue(uint(1))));});
  return true;
 }
};
static bool privateFocusBus(){return qEnvironmentVariable("MYFM_PRIVATE_TASK_FOCUS_BUS")=="1"&&qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS").endsWith("/task-focus-bus");}
static int closingNotificationFixture(QApplication&app){
 if(!privateFocusBus())return 20;
 auto*window=new QMainWindow;window->setWindowTitle("Task notification closing");window->resize(360,240);
 OperationTasks tasks;
 new OperationTaskPanel(&tasks,window->addToolBar("Navigation"),[](const QString&,QStyle::StandardPixmap icon){return qApp->style()->standardIcon(icon);});
 auto state=[]{fprintf(stdout,"TASK_CLOSE_STATE %s\n",QGuiApplication::applicationState()==Qt::ApplicationActive?"active":"inactive");fflush(stdout);};
 QObject::connect(&app,&QGuiApplication::applicationStateChanged,&app,[state](Qt::ApplicationState){state();});
 QSocketNotifier input(STDIN_FILENO,QSocketNotifier::Read,&app);
 QObject::connect(&input,&QSocketNotifier::activated,&app,[&]{
  char bytes[128];const auto n=::read(STDIN_FILENO,bytes,sizeof(bytes));
  input.setEnabled(false);
  if(n<=0||QByteArray(bytes,n).trimmed()!="complete-close"||QGuiApplication::applicationState()==Qt::ApplicationActive){app.exit(22);return;}
  const auto task=tasks.begin("Delete",QStringLiteral("/private/fixture"));tasks.finish(task,true);tasks.finish(task,true);
  if(tasks.active()){app.exit(23);return;}
  window->close();delete window;window=nullptr;
  fprintf(stdout,"TASK_CLOSE_PANEL_DESTROYED\n");fflush(stdout);
 });
 window->show();state();return app.exec();
}

// Opt-in native-platform fixture. A separate peer process takes real
// compositor focus; private stdin commands only complete synthetic tasks.
static int focusNotificationsFixture(QApplication&app,bool peer,bool secondInstance){
 QMainWindow primary,secondary;
 primary.setWindowTitle(peer?QStringLiteral("Task notification peer"):secondInstance?QStringLiteral("Task notification other MyFM"):QStringLiteral("Task notification primary"));
 primary.resize(360,240);primary.show();
 if(peer){
  if(!privateFocusBus())return 20;
  auto bus=QDBusConnection::sessionBus();FixtureNotificationSink sink;
  if(!bus.registerVirtualObject("/org/freedesktop/Notifications",&sink)||!bus.registerService("org.freedesktop.Notifications"))return 24;
  return app.exec();
 }
 secondary.setWindowTitle(QStringLiteral("Task notification secondary"));secondary.resize(360,240);
 OperationTasks tasks;QStringList notifications;
 OperationTaskPanel panel(&tasks,primary.addToolBar("Navigation"),[](const QString&,QStyle::StandardPixmap icon){return qApp->style()->standardIcon(icon);},
  [&](const QString&title,const QString&body){notifications.append(title+" "+body);});
 auto state=[]{
  const auto title=QGuiApplication::focusWindow()?QGuiApplication::focusWindow()->title():QString();
  fprintf(stdout,"TASK_FOCUS_STATE %s %s\n",QGuiApplication::applicationState()==Qt::ApplicationActive?"active":"inactive",qPrintable(title));fflush(stdout);
 };
 QObject::connect(&app,&QGuiApplication::applicationStateChanged,&primary,[state](Qt::ApplicationState){state();});
 QObject::connect(&app,&QGuiApplication::focusWindowChanged,&primary,[state](QWindow*){state();});
 QSocketNotifier input(STDIN_FILENO,QSocketNotifier::Read,&primary);QByteArray pending;
 QObject::connect(&input,&QSocketNotifier::activated,&primary,[&]{
  char bytes[512];const auto n=::read(STDIN_FILENO,bytes,sizeof(bytes));
  if(n<=0){input.setEnabled(false);app.quit();return;}
  pending.append(bytes,n);
  while(pending.contains('\n')){
   const auto end=pending.indexOf('\n');const auto command=pending.left(end);pending.remove(0,end+1);
   if(command=="show-secondary"){secondary.show();continue;}
   if(command=="state"){state();continue;}
   if(command=="quit"){app.quit();return;}
   if(command!="foreground"&&command!="background"&&command!="other-myfm"){app.exit(2);return;}
   const bool focused=command=="foreground", expectNotifications=command=="background";const auto before=notifications.size();
   if((QGuiApplication::applicationState()==Qt::ApplicationActive)!=focused){app.exit(3);return;}
   const auto completed=tasks.begin("Delete",QStringLiteral("/private/fixture"),2,"items");
   tasks.progress(completed,1,2,"items");
   if(notifications.size()!=before){app.exit(4);return;}
   tasks.finish(completed,true);tasks.finish(completed,true);
   const auto failed=tasks.begin("Delete");
   tasks.finish(failed,false,QStringLiteral("Private inline error"));
   const auto cancelled=tasks.begin("Copy from device",{},2,"items");
   tasks.acknowledgeCancellation(cancelled);tasks.finish(cancelled,false);tasks.finish(cancelled,false);
   const auto&rows=tasks.rows();
   if(rows.size()<3||tasks.active()||
      rows.at(rows.size()-3).state!=OperationTasks::State::Completed||rows.at(rows.size()-3).done!=2||
      rows.at(rows.size()-2).state!=OperationTasks::State::Failed||rows.at(rows.size()-2).error!=QStringLiteral("Private inline error")||
      rows.last().state!=OperationTasks::State::Cancelled){app.exit(5);return;}
   // Barrier on the same connection, after all three NameHasOwner calls.
   // Test-only delay lets queued finished callbacks settle; no product timer.
   input.setEnabled(false);
   auto barrier=QDBusMessage::createMethodCall("org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","GetId");
   auto*watcher=new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(barrier,2000),&primary);
   QObject::connect(watcher,&QDBusPendingCallWatcher::finished,&primary,[&,watcher,before,command,expectNotifications]{
    const QDBusPendingReply<QString> reply=*watcher;watcher->deleteLater();
    if(reply.isError()){app.exit(7);return;}
    QTimer::singleShot(100,&primary,[&,before,command,expectNotifications]{
     if(notifications.size()!=before+(expectNotifications?3:0)){app.exit(5);return;}
     if(expectNotifications&&(!notifications.at(before).contains("completed")||!notifications.at(before+1).contains("failed")||
        !notifications.at(before+2).contains("cancelled")||notifications.at(before).contains("/private/fixture")||
        notifications.at(before+1).contains("Private inline error"))){app.exit(6);return;}
     fprintf(stdout,"TASK_FOCUS_NOTIFY_PASS %s delta=%lld total=%lld\n",command.constData(),
             static_cast<long long>(notifications.size()-before),static_cast<long long>(notifications.size()));fflush(stdout);
     input.setEnabled(true);
    });
   });
   return;
  }
 });
 state();return app.exec();
}

// Private Qt test with no real file operations and an injected notification
// sink. A harmless cat process captures control protocol bytes. No host
// notification service, clipboard, device, or user filesystem access.
int main(int argc,char**argv){
 // Ordinary panel checks deliberately exercise the disconnected fallback.
 bool focusFixture=false;for(int i=1;i<argc;++i)if(QByteArray(argv[i]).startsWith("--focus-"))focusFixture=true;
 if(!focusFixture)qputenv("DBUS_SESSION_BUS_ADDRESS","unix:path=/dev/null/myfm-test-no-bus");
 QApplication app(argc,argv);
 if(app.arguments().contains("--focus-close-notification"))return closingNotificationFixture(app);
 if(focusFixture)return focusNotificationsFixture(app,app.arguments().contains("--focus-peer"),app.arguments().contains("--focus-other-myfm"));
 QMainWindow window;
 auto*toolbar=window.addToolBar("Navigation");
 OperationTasks tasks;
 QStringList notifications;
 OperationTaskPanel panel(&tasks,toolbar,[](const QString&,QStyle::StandardPixmap icon){return qApp->style()->standardIcon(icon);},
  [&](const QString&title,const QString&body){notifications.append(title+" "+body);});
 auto fail=[](int line){fprintf(stderr,"TASK_PANEL FAIL line %d\n",line);return 1;};
 #define CHECK(test) do{if(!(test))return fail(__LINE__);}while(false)
 qsizetype expectedNotifications=0;
 auto finish=[&](quint64 task,bool success,QString error={}){
  if(QGuiApplication::applicationState()!=Qt::ApplicationActive)++expectedNotifications;
  tasks.finish(task,success,std::move(error));
 };
 auto*button=toolbar->findChild<QToolButton*>("operationTasksButton");
 CHECK(button&&button->menu());
 QProcess worker;worker.start("/bin/cat",QStringList());CHECK(worker.waitForStarted(1500));
 const auto id=tasks.begin("Copy",QStringLiteral("/private/path/file"),4,"items",&worker,true);
 CHECK(id&&button->accessibleName().contains("1")&&button->menu()->findChildren<QWidget*>("taskRow").isEmpty());
 tasks.progress(id,1,4,"items");
 window.show();app.processEvents();
 button->menu()->popup(button->mapToGlobal(QPoint(0,button->height())));app.processEvents();
 CHECK(button->menu()->isVisible());
 auto getRow=[&](quint64 taskId)->QWidget*{
  for(auto*row:button->menu()->findChildren<QWidget*>("taskRow"))if(row->property("taskId").toULongLong()==taskId&&row->isVisible())return row;
  return nullptr;
 };
 auto*row=getRow(id);CHECK(row);
 auto*bar=row->findChild<QProgressBar*>("taskProgress");
 auto*pause=row->findChild<QToolButton*>("taskPause");auto*cancel=row->findChild<QToolButton*>("taskCancel");
 auto*state=row->findChild<QLabel*>("taskState");
 CHECK(bar&&bar->isVisible()&&bar->value()==250&&pause&&pause->isEnabled()&&cancel&&state);
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Pausing&&state->toolTip()=="Pausing after current item");
 tasks.currentCopyScope(id);CHECK(state->toolTip()=="Pausing current copy");
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Running);
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Pausing);
 // Pause1's delayed boundary acknowledgement must not complete Pause3.
 for(const QByteArray&stale:{QByteArray("paused"),QByteArray("paused 1"),QByteArray("running 2"),QByteArray("paused 03"),QByteArray("paused 4")}){
  tasks.acknowledge(id,stale);CHECK(tasks.rows().first().state==OperationTasks::State::Pausing);
 }
 tasks.acknowledge(id,"paused 3");CHECK(state->text().contains("Paused")&&pause->accessibleName().contains("Resume"));
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Running);
 cancel->click();CHECK(tasks.rows().first().state==OperationTasks::State::Cancelling&&!cancel->isEnabled()&&!pause->isEnabled()&&state->toolTip()=="Cancelling current copy safely");
 QByteArray commands;QElapsedTimer timer;timer.start();
 const QByteArray expected="pause 1\nresume 2\npause 3\nresume 4\ncancel 5\n";
 while(commands.size()<expected.size()&&timer.elapsed()<1500){
  worker.waitForReadyRead(100);commands+=worker.readAllStandardOutput();
 }
 CHECK(commands==expected);
 tasks.acknowledge(id,"cancelled 5");finish(id,true,"Partial result: 1 item copied");
 CHECK(notifications.size()==expectedNotifications&&bar->value()==250&&!bar->isVisible()&&!pause->isVisible()&&!cancel->isVisible()&&state->text().contains("Cancelled"));
 tasks.finish(id,false,"duplicate completion");CHECK(notifications.size()==expectedNotifications);
 if(!notifications.isEmpty())CHECK(!notifications.first().contains("/private/path"));
 button->menu()->hide();app.processEvents();
 const auto other=tasks.begin("Extract","Test",0,{});
 CHECK(other&&button->accessibleName().contains("1")&&!getRow(other));
 button->menu()->popup(button->mapToGlobal(QPoint(0,button->height())));app.processEvents();
 auto*otherRow=getRow(other);CHECK(otherRow&&otherRow->findChild<QProgressBar*>("taskProgress")->maximum()==0);
 CHECK(!otherRow->findChild<QToolButton*>("taskPause")->isVisible()&&!otherRow->findChild<QToolButton*>("taskCancel")->isVisible());
 auto*clear=button->menu()->findChild<QPushButton*>("clearFinishedTasks");CHECK(clear&&clear->isEnabled());clear->click();app.processEvents();
 CHECK(!getRow(id)&&getRow(other)==otherRow&&tasks.active());
 const auto otherBefore=notifications.size();finish(other,false,"Not extracted");CHECK(notifications.size()==expectedNotifications);if(notifications.size()>otherBefore)CHECK(notifications.last().contains("failed"));
 const auto third=tasks.begin("Rename");const auto thirdBefore=notifications.size();finish(third,true);CHECK(notifications.size()==expectedNotifications);if(notifications.size()>thirdBefore)CHECK(notifications.last().contains("completed"));
 clear->click();app.processEvents();CHECK(tasks.rows().isEmpty()&&button->accessibleName()=="Tasks");
 // A group owns its progress and a safe-boundary cancellation callback,
 // rather than treating native child replies as terminal user operations.
 // Ensure the menu is open after clearing its last recent row. Inserting
 // a new QWidget into an already visible Qt layout queues the child's
 // show event. Let that event run, as a real user would between clicks.
 if(!button->menu()->isVisible())button->menu()->popup(button->mapToGlobal(QPoint(0,button->height())));
 app.processEvents();CHECK(button->menu()->isVisible());
 unsigned cancellations=0;const auto group=tasks.begin("Copy from device","Private destination",3,"items");
 tasks.setCancelHandler(group,[&]{++cancellations;return true;},"Cancelling after current selected item");
 tasks.progress(group,1,3,"items");tasks.activity(group,"Current selection: 2 / 4 MiB");
 app.processEvents();
 CHECK(button->menu()->isVisible()&&tasks.rows().size()==1&&tasks.rows().last().id==group&&notifications.size()==expectedNotifications);
 auto*groupRow=getRow(group);CHECK(groupRow);
 auto*groupCancel=groupRow->findChild<QToolButton*>("taskCancel");CHECK(groupCancel&&groupCancel->isVisible());
 groupCancel->click();CHECK(cancellations==1&&tasks.active()&&notifications.size()==expectedNotifications&&!groupCancel->isEnabled());
 tasks.progress(group,2,3,"items");tasks.activity(group,"Current selection completed");
 CHECK(notifications.size()==expectedNotifications&&tasks.rows().last().state==OperationTasks::State::Cancelling);
 tasks.acknowledgeCancellation(group);finish(group,false,"Two selected roots completed; third not started");
 CHECK(notifications.size()==expectedNotifications&&tasks.rows().last().state==OperationTasks::State::Cancelled&&tasks.rows().last().done==2);
 // Late successful publication and uncertain failure must not be reported
 // as acknowledged cancellation merely because the user requested it.
 const auto late=tasks.begin("Archive");tasks.setCancelHandler(late,[]{return true;},"Cancelling safely");tasks.cancel(late);finish(late,true);
 CHECK(tasks.rows().last().state==OperationTasks::State::Completed&&notifications.size()==expectedNotifications);
 const auto uncertain=tasks.begin("Archive");tasks.setCancelHandler(uncertain,[]{return true;},"Cancelling safely");tasks.cancel(uncertain);finish(uncertain,false,"Output published; original retained");
 CHECK(tasks.rows().last().state==OperationTasks::State::Failed&&notifications.size()==expectedNotifications);
 // A well-framed stale terminal stop is irreversible, not a stale
 // Pause/Resume presentation ACK. Preserve it as an unconfirmed stop.
 const auto stale=tasks.begin("Copy",{},1,"items",&worker,true);tasks.pause(stale);tasks.cancel(stale);
 tasks.acknowledge(stale,"cancelled 1");finish(stale,true);
 CHECK(tasks.rows().last().state==OperationTasks::State::Failed&&!tasks.rows().last().error.isEmpty());
 // Future, malformed and untagged receipts cannot invent a stop.
 const auto invalid=tasks.begin("Copy",{},1,"items",&worker,true);tasks.pause(invalid);tasks.cancel(invalid);
 tasks.acknowledge(invalid,"cancelled 3");tasks.acknowledge(invalid,"cancelled 02");
 tasks.acknowledge(invalid,"cancelled");tasks.acknowledgeCancellation(invalid);finish(invalid,true);
 CHECK(tasks.rows().last().state==OperationTasks::State::Completed&&notifications.size()==expectedNotifications);
 // A worker may acknowledge a later Cancel but exit nonzero because
 // earlier items failed. The row/error/progress stay Failed, not Cancelled.
 const auto failedThenCancel=tasks.begin("Copy",{},3,"items",&worker,true);
 tasks.progress(failedThenCancel,2,3,"items");tasks.cancel(failedThenCancel);
 tasks.acknowledge(failedThenCancel,"cancelled 1");
 finish(failedThenCancel,false,"First destination already exists");
 CHECK(tasks.row(failedThenCancel)->state==OperationTasks::State::Failed&&tasks.row(failedThenCancel)->done==2&&
       tasks.row(failedThenCancel)->error=="First destination already exists");
 // Owner EOF's epoch can exactly match the latest intent (or zero). It
 // cannot label a task user-cancelled; even a clean worker exit is Failed.
 const auto lost=tasks.begin("Copy",{},2,"items",&worker,true);
 tasks.acknowledge(lost,"cancelled 0");finish(lost,true);
 CHECK(tasks.row(lost)->state==OperationTasks::State::Failed&&!tasks.row(lost)->error.isEmpty());
 const auto lostPaused=tasks.begin("Copy",{},2,"items",&worker,true);
 tasks.pause(lostPaused);tasks.acknowledge(lostPaused,"paused 1");
 tasks.acknowledge(lostPaused,"cancelled 1");finish(lostPaused,true);
 CHECK(tasks.row(lostPaused)->state==OperationTasks::State::Failed&&!tasks.row(lostPaused)->error.isEmpty());
 QProcess absent;
 const auto failedSend=tasks.begin("Copy",{},1,"items",&absent,true);tasks.pause(failedSend);tasks.cancel(failedSend);
 CHECK(tasks.row(failedSend)->state==OperationTasks::State::Running&&tasks.row(failedSend)->controlEpoch==0);
 finish(failedSend,false,"Worker unavailable");
 // Unknown single-directory progress stays indeterminate and reports
 // process I/O explicitly, never an invented completed-byte total.
 const auto unknown=tasks.begin("Copy files","Private destination",1,"items",&worker,true);
 tasks.transferPhase(unknown,"preparing",true,false);app.processEvents();
 auto*unknownRow=getRow(unknown);CHECK(unknownRow);
 auto*unknownBar=unknownRow->findChild<QProgressBar*>("taskProgress");CHECK(unknownBar&&unknownBar->maximum()==0&&tasks.row(unknown)->total==0);
 const auto initialActivity=tasks.row(unknown)->activity;tasks.transferIo(unknown,"123 456");
 CHECK(tasks.row(unknown)->activity==initialActivity);
 tasks.transferPhase(unknown,"copy-unknown",true,false);
 tasks.transferIo(unknown,"123 456");
 const auto ioText=tasks.row(unknown)->activity;
 CHECK(ioText.contains("process I/O")&&ioText.contains("total unknown")&&unknownBar->maximum()==0);
 tasks.transferIo(unknown,"0123 456");tasks.transferIo(unknown,"123 456 extra");
 CHECK(tasks.row(unknown)->activity==ioText&&tasks.row(unknown)->done==0&&tasks.row(unknown)->total==0);
 // A clean-up phase is only possible for the admitted single-copy
 // scope, disables controls without inventing a terminal receipt, and
 // rejects late I/O samples.
 tasks.transferPhase(unknown,"retiring-copy",true,false);
 CHECK(tasks.row(unknown)->activity==ioText);
 tasks.currentCopyScope(unknown);tasks.transferPhase(unknown,"retiring-copy",true,false);
 CHECK(tasks.row(unknown)->activity=="Cleaning up private copy"&&!tasks.row(unknown)->canPause&&!tasks.row(unknown)->canCancel&&unknownBar->maximum()==0);
 tasks.transferIo(unknown,"999 999");CHECK(tasks.row(unknown)->activity=="Cleaning up private copy");
 tasks.transferPhase(unknown,"finalizing",true,false);
 tasks.transferIo(unknown,"999 999");CHECK(tasks.row(unknown)->activity=="Finalizing result");
 tasks.progress(unknown,1,1,"items");
 button->menu()->hide();app.processEvents();finish(unknown,true);
 CHECK(!tasks.active()&&button->accessibleName()=="Tasks"&&tasks.row(unknown)->activity.isEmpty()&&tasks.row(unknown)->state==OperationTasks::State::Completed);
 button->menu()->popup(button->mapToGlobal(QPoint(0,button->height())));app.processEvents();
 unknownRow=getRow(unknown);CHECK(unknownRow&&!unknownRow->findChild<QProgressBar*>("taskProgress")->isVisible());
 // Multiple items retain their completed-item count when the current
 // item's byte total is unknown.
 const auto multi=tasks.begin("Copy files",{},3,"items",&worker,true);
 tasks.progress(multi,1,3,"items");tasks.transferPhase(multi,"copy-unknown",false,false);tasks.transferIo(multi,"123 456");
 CHECK(tasks.row(multi)->done==1&&tasks.row(multi)->total==3);
 finish(multi,false,"Synthetic boundary stop");
 // A destroyed worker owner without terminal receipt retires the row
 // once as Failed. Destruction after a real finish is a no-op.
 int ownerLosses=0;auto*lostWorker=new QProcess;
 const auto ownerTask=tasks.begin("Copy files",{},1,"items",lostWorker,true);
 tasks.watchOwner(ownerTask,lostWorker,[&]{++ownerLosses;finish(ownerTask,false,"Worker ended without receipt");});
 delete lostWorker;CHECK(ownerLosses==1&&!tasks.active()&&tasks.row(ownerTask)->state==OperationTasks::State::Failed&&button->accessibleName()=="Tasks");
 auto*doneWorker=new QProcess;const auto doneOwnerTask=tasks.begin("Copy files",{},1,"items",doneWorker,true);
 tasks.watchOwner(doneOwnerTask,doneWorker,[&]{++ownerLosses;finish(doneOwnerTask,false,"Invalid late callback");});
 finish(doneOwnerTask,true);delete doneWorker;
 CHECK(ownerLosses==1&&tasks.row(doneOwnerTask)->state==OperationTasks::State::Completed&&!tasks.active());
 // Compact completed rows and actual overflowing scrollbar in a narrow
 // window with a larger system font. Use a bounded synthetic history;
 // no file tasks/process creation beyond the harmless cat above.
 auto*scroll=button->menu()->findChild<QScrollArea*>("taskScroll");CHECK(scroll);
 tasks.clearFinished();app.processEvents();
 window.resize(300,200);auto large=window.font();large.setPointSizeF(qMax(16.,large.pointSizeF()*1.5));window.setFont(large);
 button->menu()->hide();app.processEvents();
 quint64 newest=0;
 for(int i=0;i<32;++i){newest=tasks.begin("Copy "+QString::number(i),QStringLiteral("/synthetic/long/path/").repeated(80),5,"items");finish(newest,i%2==0,i%2?QStringLiteral("Partial operation, source retained. ").repeated(40):QString());}
 button->menu()->popup(button->mapToGlobal(QPoint(0,button->height())));app.processEvents();
 CHECK(button->menu()->isVisible()&&scroll->isVisible());
 auto*recent=getRow(newest);CHECK(recent);
 CHECK(!recent->findChild<QProgressBar*>("taskProgress")->isVisible());
 auto*summary=recent->findChild<QLabel*>("taskSummary");CHECK(summary&&summary->isVisible()&&summary->toolTip().contains("Partial operation"));
 auto*title=recent->findChild<QLabel*>("taskTitle");auto*terminalState=recent->findChild<QLabel*>("taskState");auto*statusIcon=recent->findChild<QLabel*>("taskIcon");CHECK(title&&terminalState&&statusIcon);
 // Measure the actual one-line contents, including native icon metrics,
 // rather than assuming a default-font pixel height on a scaled desktop.
 const auto margins=recent->layout()->contentsMargins();
 const int line=qMax(qMax(title->sizeHint().height(),summary->sizeHint().height()),qMax(terminalState->sizeHint().height(),statusIcon->height()));
 fprintf(stderr,"TASK_PANEL recent height=%d hint=%d minimum=%d line=%d margins=%d font=%d toolbar=%d icon=%d\n",recent->height(),recent->sizeHint().height(),recent->minimumSizeHint().height(),line,margins.top()+margins.bottom(),recent->fontMetrics().height(),button->fontMetrics().height(),statusIcon->height());
 CHECK(recent->fontMetrics().height()==button->menu()->fontMetrics().height());
 CHECK(recent->height()==recent->sizeHint().height()&&recent->height()<=line+margins.top()+margins.bottom()+1);
 for(auto*label:{title,terminalState,summary,statusIcon})CHECK(label->isVisible()&&label->geometry().top()>=0&&label->geometry().bottom()<recent->height());
 const auto screen=button->screen()->availableGeometry();CHECK(button->menu()->height()<=screen.height()&&button->menu()->width()<=screen.width());
 auto*vertical=scroll->verticalScrollBar();fprintf(stderr,"TASK_PANEL overflow viewport=%d host=%d range=%d height=%d screen=%d scrollbar=%d\n",scroll->viewport()->height(),scroll->widget()->height(),vertical->maximum()-vertical->minimum(),scroll->height(),screen.height(),vertical->width());CHECK(vertical->isVisible()&&vertical->maximum()>vertical->minimum()&&vertical->width()==ThinScrollStyle::extent);
 vertical->setValue(vertical->minimum());const int start=vertical->value();
 QKeyEvent page(QEvent::KeyPress,Qt::Key_PageDown,Qt::NoModifier);QApplication::sendEvent(scroll,&page);app.processEvents();
 CHECK(vertical->value()>start);
 vertical->setValue(vertical->minimum());
 const auto center=scroll->viewport()->rect().center();
 QWheelEvent wheel(center,scroll->viewport()->mapToGlobal(center),QPoint(),QPoint(0,-120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
 QApplication::sendEvent(scroll->viewport(),&wheel);app.processEvents();CHECK(vertical->value()>start);
 tasks.clearFinished();app.processEvents();CHECK(vertical->maximum()==0&&!vertical->isVisible());
 // A targeted progress update must not reconcile every unaffected row.
 // Deliberately mark the unrelated label; a structural reconcile later
 // restores it. This directly tests the panel, not merely callback IDs.
 const auto first=tasks.begin("Old running",{},3,"items"),second=tasks.begin("Other running",{},3,"items");
 app.processEvents();auto*firstRow=getRow(first);auto*secondRow=getRow(second);CHECK(firstRow&&secondRow&&tasks.activeCount()==2);
 auto*unrelated=secondRow->findChild<QLabel*>("taskTitle");CHECK(unrelated);unrelated->setText("unchanged sentinel");
 tasks.progress(first,2,3,"items");CHECK(unrelated->text()=="unchanged sentinel"&&firstRow->findChild<QProgressBar*>("taskProgress")->value()==666);
 tasks.progress(first,5,3,"items");CHECK(tasks.row(first)->done==3);
 auto*firstDetail=firstRow->findChild<QLabel*>("taskDetail");CHECK(firstDetail);firstDetail->setText("normalized sentinel");
 tasks.progress(first,6,3,"items");CHECK(firstDetail->text()=="normalized sentinel");
 finish(second,true);CHECK(tasks.activeCount()==1&&tasks.row(first));
 // An older task finishing after 32 newer jobs must be the newest recent
 // row, not immediately evicted by the bounded history.
 for(int i=0;i<32;++i){const auto recentId=tasks.begin("Newer copy "+QString::number(i));finish(recentId,true);}
 CHECK(tasks.rows().size()==33&&tasks.row(first));finish(first,true);CHECK(!tasks.active()&&tasks.rows().size()==32&&tasks.rows().last().id==first&&getRow(first));
 auto*host=qobject_cast<QVBoxLayout*>(getRow(first)->parentWidget()->layout());CHECK(host&&host->indexOf(getRow(first))==1);
 tasks.clearFinished();app.processEvents();CHECK(vertical->maximum()==0&&!vertical->isVisible());
 tasks.shutdown();worker.closeWriteChannel();CHECK(worker.waitForFinished(1500));
 CHECK(notifications.size()==expectedNotifications);
 button->menu()->hide();fprintf(stderr,"TASK_PANEL PASS progress, controls, hidden updates, recent clear and one-shot notifications\n");return 0;
}
