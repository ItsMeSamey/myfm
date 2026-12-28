#pragma once
#include <QtCore>
#include <functional>

namespace LinkedDevices {
inline const QString root = QStringLiteral("devices:/");
inline bool inside(const QString &path) { return path.startsWith(root); }
inline QString child(const QString &parent, const QString &name) {
    return parent + (parent == root ? "" : "/") + name;
}
inline QString up(const QString &path) {
    return path.count('/') < 2 ? root : path.left(path.lastIndexOf('/'));
}
struct Folder {
    QString id;
    bool writable = false;
};
struct Listing {
    QHash<QString,Folder> folders;
    QString error;
    QStringList names;
    QByteArray packet;
    QHash<QString,QString> ids;
    QHash<QString,QString> thumbnailVersions;
    QSet<QString> removable, trashable;
    bool trash = false;
    QString folder;
    bool writable = false;
};
bool valid(const QString &path);
QByteArray thumbnail(const QString &id,const QString &version,const std::function<bool()> &admitted);
Listing list(const QString &path, const Folder &hint = {});
QString transfer(const QStringList &sources, const QString &destination, bool move,
                 const QHash<QString,QString> &expected = {});
QString changeItems(const QStringList &paths, const QString &operation,
                    const QHash<QString,QString> &expected = {});
QString change(const QString &folder, const QString &id, const QString &operation, const QString &name);
}
