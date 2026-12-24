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
 auto*pause=row->findChild<QPushButton*>("taskPause");auto*cancel=row->findChild<QPushButton*>("taskCancel");
 auto*state=row->findChild<QLabel*>("taskState");
 CHECK(bar&&bar->isVisible()&&bar->value()==250&&pause&&pause->isEnabled()&&cancel&&state);
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Pausing);
 tasks.acknowledge(id,"paused");CHECK(state->text().contains("Paused")&&pause->text().contains("Resume"));
 pause->click();CHECK(tasks.rows().first().state==OperationTasks::State::Running);
 cancel->click();CHECK(tasks.rows().first().state==OperationTasks::State::Cancelling&&!cancel->isEnabled()&&!pause->isEnabled());
 QByteArray commands;QElapsedTimer timer;timer.start();
 while(commands.size()<qstrlen("pause\nresume\ncancel\n")&&timer.elapsed()<1500){
  worker.waitForReadyRead(100);commands+=worker.readAllStandardOutput();
 }
 CHECK(commands=="pause\nresume\ncancel\n");
 tasks.acknowledge(id,"cancelled");tasks.finish(id,false,"Partial result: 1 item copied");
 CHECK(notifications.size()==1&&bar->value()==250&&!pause->isVisible()&&!cancel->isVisible()&&state->text().contains("Cancelled"));
 tasks.finish(id,false,"duplicate completion");CHECK(notifications.size()==1);
 CHECK(!notifications.first().contains("/private/path"));
 button->menu()->hide();app.processEvents();
 const auto other=tasks.begin("Extract","Test",0,{});
 CHECK(other&&button->accessibleName().contains("1")&&!getRow(other));
 button->menu()->popup(button->mapToGlobal(QPoint(0,button->height())));app.processEvents();
 auto*otherRow=getRow(other);CHECK(otherRow&&otherRow->findChild<QProgressBar*>("taskProgress")->maximum()==0);
 CHECK(!otherRow->findChild<QPushButton*>("taskPause")->isVisible()&&!otherRow->findChild<QPushButton*>("taskCancel")->isVisible());
 auto*clear=button->menu()->findChild<QPushButton*>("clearFinishedTasks");CHECK(clear&&clear->isEnabled());clear->click();app.processEvents();
 CHECK(!getRow(id)&&getRow(other)==otherRow&&tasks.active());
 tasks.finish(other,false,"Not extracted");CHECK(notifications.size()==2&&notifications.last().contains("failed"));
 const auto third=tasks.begin("Rename");tasks.finish(third,true);CHECK(notifications.size()==3&&notifications.last().contains("completed"));
 clear->click();app.processEvents();CHECK(tasks.rows().isEmpty()&&button->accessibleName()=="Tasks");
 tasks.shutdown();worker.closeWriteChannel();CHECK(worker.waitForFinished(1500));
 button->menu()->hide();fprintf(stderr,"TASK_PANEL PASS progress, controls, hidden updates, recent clear and one-shot notifications\n");return 0;
}
