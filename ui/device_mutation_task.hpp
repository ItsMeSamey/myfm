#pragma once
#include "operation_tasks.hpp"
#include <QtConcurrent>

// A linked-device mutation belongs to the window, not to a route or its
// dialog. Keep the registry admission until the future is truly terminal.
// The remote API currently has no acknowledged rollback/cancel protocol.
namespace DeviceMutationTask {
template<class Work,class Done>
quint64 start(QObject *owner,OperationTasks &tasks,QString title,QString detail,Work work,Done done){
 const auto task=tasks.begin(std::move(title),std::move(detail));
 if(!task)return 0;
 auto *watch=new QFutureWatcher<QString>(owner);
 QObject::connect(watch,&QFutureWatcherBase::finished,owner,[&tasks,watch,task,done=std::move(done),guard=QPointer<QObject>(owner)]{
  // Even exceptions from the worker must settle the exact admitted task.
  QString error;
  try {error=watch->result();}catch(...){error=QObject::tr("Linked-device operation failed unexpectedly.");}
  watch->deleteLater();
  tasks.finish(task,error.isEmpty(),error);
  if(guard)done(std::move(error));
 });
 watch->setFuture(QtConcurrent::run(std::move(work)));
 return task;
}
}
