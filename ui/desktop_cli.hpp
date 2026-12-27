#pragma once
#include <QString>
#include <functional>
#include <optional>

class QObject;
namespace DesktopCli {
std::optional<int> dispatch(int &argc, char **argv);
void listen(QObject *window, std::function<void(QString,QString)> activate);
}
