#pragma once
#include "operation_tasks.hpp"
#include <QtConcurrent>
#include <QCoreApplication>
#include <QThreadPool>

// A linked-device mutation belongs to the window, not to a route or its
// dialog. Keep the registry admission until the future is truly terminal.
// The remote API currently has no acknowledged rollback/cancel protocol.
namespace DeviceMutationTask {
// Blocking linked-device I/O must not occupy the global CPU pool or
// serialize independent routes on a one-CPU system. Match the existing
// bounded device-thumbnail pool: two workers, lazy creation, default
// idle expiry, application-owned lifetime and queued excess work.
inline QThreadPool *workers(){
 static auto *pool=[]{
  auto *p=new QThreadPool(QCoreApplication::instance());
  p->setMaxThreadCount(2);
  return p;
 }();
 return pool;
}

// Remote previews do their final native association only on a completed
// transfer callback, never by waiting on another job from either worker.
inline QThreadPool *previewWorkers(bool remote){return remote?workers():QThreadPool::globalInstance();}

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
 watch->setFuture(QtConcurrent::run(workers(),std::move(work)));
 return task;
}
}
