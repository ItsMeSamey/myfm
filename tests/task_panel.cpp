#include "../ui/operation_task_panel.hpp"
#include <cstdio>

// Private Qt test with no real file operations and an injected notification
// sink. A harmless cat process captures control protocol bytes. No host
// notification service, clipboard, device, or user filesystem access.
int main(int argc,char**argv){
 QApplication app(argc,argv);
 QMainWindow window;
 auto*toolbar=window.addToolBar("Navigation");
 OperationTasks tasks;
 QStringList notifications;
 OperationTaskPanel panel(&tasks,toolbar,[](const QString&,QStyle::StandardPixmap icon){return qApp->style()->standardIcon(icon);},
  [&](const QString&title,const QString&body){notifications.append(title+" "+body);});
 auto fail=[](int line){fprintf(stderr,"TASK_PANEL FAIL line %d\n",line);return 1;};
 #define CHECK(test) do{if(!(test))return fail(__LINE__);}while(false)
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
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Pausing);
 tasks.acknowledge(id,"paused");CHECK(state->text().contains("Paused")&&pause->accessibleName().contains("Resume"));
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Running);
 cancel->click();CHECK(tasks.rows().first().state==OperationTasks::State::Cancelling&&!cancel->isEnabled()&&!pause->isEnabled());
 QByteArray commands;QElapsedTimer timer;timer.start();
 while(commands.size()<qstrlen("pause\nresume\ncancel\n")&&timer.elapsed()<1500){
  worker.waitForReadyRead(100);commands+=worker.readAllStandardOutput();
 }
 CHECK(commands=="pause\nresume\ncancel\n");
 tasks.acknowledge(id,"cancelled");tasks.finish(id,false,"Partial result: 1 item copied");
 CHECK(notifications.size()==1&&bar->value()==250&&!bar->isVisible()&&!pause->isVisible()&&!cancel->isVisible()&&state->text().contains("Cancelled"));
 tasks.finish(id,false,"duplicate completion");CHECK(notifications.size()==1);
 CHECK(!notifications.first().contains("/private/path"));
 button->menu()->hide();app.processEvents();
 const auto other=tasks.begin("Extract","Test",0,{});
 CHECK(other&&button->accessibleName().contains("1")&&!getRow(other));
 button->menu()->popup(button->mapToGlobal(QPoint(0,button->height())));app.processEvents();
 auto*otherRow=getRow(other);CHECK(otherRow&&otherRow->findChild<QProgressBar*>("taskProgress")->maximum()==0);
 CHECK(!otherRow->findChild<QToolButton*>("taskPause")->isVisible()&&!otherRow->findChild<QToolButton*>("taskCancel")->isVisible());
 auto*clear=button->menu()->findChild<QPushButton*>("clearFinishedTasks");CHECK(clear&&clear->isEnabled());clear->click();app.processEvents();
 CHECK(!getRow(id)&&getRow(other)==otherRow&&tasks.active());
 tasks.finish(other,false,"Not extracted");CHECK(notifications.size()==2&&notifications.last().contains("failed"));
 const auto third=tasks.begin("Rename");tasks.finish(third,true);CHECK(notifications.size()==3&&notifications.last().contains("completed"));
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
 CHECK(button->menu()->isVisible()&&tasks.rows().size()==1&&tasks.rows().last().id==group&&notifications.size()==3);
 auto*groupRow=getRow(group);CHECK(groupRow);
 auto*groupCancel=groupRow->findChild<QToolButton*>("taskCancel");CHECK(groupCancel&&groupCancel->isVisible());
 groupCancel->click();CHECK(cancellations==1&&tasks.active()&&notifications.size()==3&&!groupCancel->isEnabled());
 tasks.progress(group,2,3,"items");tasks.activity(group,"Current selection completed");
 CHECK(notifications.size()==3&&tasks.rows().last().state==OperationTasks::State::Cancelling);
 tasks.acknowledge(group,"cancelled");tasks.finish(group,false,"Two selected roots completed; third not started");
 CHECK(notifications.size()==4&&tasks.rows().last().state==OperationTasks::State::Cancelled&&tasks.rows().last().done==2);
 // Late successful publication and uncertain failure must not be reported
 // as acknowledged cancellation merely because the user requested it.
 const auto late=tasks.begin("Archive");tasks.setCancelHandler(late,[]{return true;},"Cancelling safely");tasks.cancel(late);tasks.finish(late,true);
 CHECK(tasks.rows().last().state==OperationTasks::State::Completed&&notifications.size()==5);
 const auto uncertain=tasks.begin("Archive");tasks.setCancelHandler(uncertain,[]{return true;},"Cancelling safely");tasks.cancel(uncertain);tasks.finish(uncertain,false,"Output published; original retained");
 CHECK(tasks.rows().last().state==OperationTasks::State::Failed&&notifications.size()==6);
 // Compact completed rows and actual overflowing scrollbar in a narrow
 // window with a larger system font. Use a bounded synthetic history;
 // no file tasks/process creation beyond the harmless cat above.
 auto*scroll=button->menu()->findChild<QScrollArea*>("taskScroll");CHECK(scroll);
 tasks.clearFinished();app.processEvents();
 window.resize(300,200);auto large=window.font();large.setPointSizeF(qMax(16.,large.pointSizeF()*1.5));window.setFont(large);
 button->menu()->hide();app.processEvents();
 quint64 newest=0;
 for(int i=0;i<32;++i){newest=tasks.begin("Copy "+QString::number(i),QStringLiteral("/synthetic/long/path/").repeated(80),5,"items");tasks.finish(newest,i%2==0,i%2?QStringLiteral("Partial operation, source retained. ").repeated(40):QString());}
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
 tasks.shutdown();worker.closeWriteChannel();CHECK(worker.waitForFinished(1500));
 button->menu()->hide();fprintf(stderr,"TASK_PANEL PASS progress, controls, hidden updates, recent clear and one-shot notifications\n");return 0;
}
