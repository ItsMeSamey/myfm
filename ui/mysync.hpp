#pragma once
#include <QString>
#include <functional>

class QWidget;
namespace MySync {
QString root();
bool inside(const QString &path);
bool mounted();
QString connectDrive();
QString disconnectDrive();
void open(QWidget *parent, std::function<void()> ready);
void unmount(QWidget *parent, std::function<void()> done);
void share(QWidget *parent, const QString &path);
void manage(QWidget *parent);
}
