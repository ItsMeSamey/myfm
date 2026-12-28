#include "../ui/device_mutation_task.hpp"
#include <QCoreApplication>
#include <QSemaphore>
#include <cassert>

static bool until(const std::function<bool()> &ready){
 QElapsedTimer elapsed;elapsed.start();
 while(!ready()&&elapsed.elapsed()<3000){
  QCoreApplication::processEvents();QThread::msleep(1);
 }
 return ready();
}

int main(int argc,char**argv){
 QCoreApplication app(argc,argv);
 QObject owner;
 OperationTasks tasks;
 QList<OperationTasks::Task> receipts;
 tasks.terminal=[&](const auto&t){receipts.append(t);};
 QList<bool> membership;
 tasks.membershipChanged=[&](bool started){membership.append(started);};
 QString route="first",doneError;int done=0,visibleRefresh=0;
 QSemaphore release;
 const quint64 first=DeviceMutationTask::start(&owner,tasks,"Copy files","first",[&]{
  release.acquire();return QString{};
 },[&](QString error){++done;doneError=error;if(route=="first")++visibleRefresh;});
 assert(first&&tasks.activeCount()==1&&tasks.row(first)&&!tasks.row(first)->canPause&&!tasks.row(first)->canCancel);
 tasks.cancel(first);tasks.pause(first);assert(tasks.row(first)->state==OperationTasks::State::Running);
 route="second";QCoreApplication::processEvents();
 assert(tasks.active()&&done==0&&receipts.isEmpty());
 const auto second=DeviceMutationTask::start(&owner,tasks,"Delete files","second",[]{return QString("failed");},
  [&](QString error){++done;doneError=error;if(route=="second")++visibleRefresh;});
 assert(second>first&&tasks.activeCount()==2);
 assert(until([&]{return receipts.size()==1;}));
 assert(receipts.first().id==second&&receipts.first().state==OperationTasks::State::Failed&&doneError=="failed");
 assert(tasks.activeCount()==1&&done==1&&visibleRefresh==1);
 release.release();
 assert(until([&]{return !tasks.active();}));
 assert(receipts.size()==2&&receipts.last().id==first&&receipts.last().state==OperationTasks::State::Completed);
 assert(done==2&&doneError.isEmpty()&&visibleRefresh==1);
 assert(membership==QList<bool>({true,true,false,false}));
 const auto exception=DeviceMutationTask::start(&owner,tasks,"Rename","second",[]()->QString{throw 1;},
  [&](QString error){++done;doneError=error;});
 assert(until([&]{return !tasks.active();}));
 assert(receipts.size()==3&&receipts.last().id==exception&&receipts.last().state==OperationTasks::State::Failed);
 assert(!doneError.isEmpty()&&done==3);
 tasks.shutdown();
 assert(!DeviceMutationTask::start(&owner,tasks,"Copy files","second",[]{assert(false);return QString{};},[](QString){assert(false);}));
 puts("DEVICE_MUTATION_TASK PASS exact active token, independent routes, error/exception terminal, controls withheld, shutdown admission");
}
