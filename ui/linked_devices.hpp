#pragma once
#include <QtCore>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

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
// A single original read-only listing. The GUI may stop admission and queue
// retirement of only its actual worker-process object; never a process name,
// numeric PID, mutation, or a replacement listing.
class ListingRead final {
    mutable std::mutex mutex;
    std::atomic_bool stopped{false};
    QProcess *process=nullptr;
public:
    bool admitted()const{return !stopped.load(std::memory_order_acquire); }
    bool start(QProcess *owner,const QString&program,const QStringList&arguments){
        std::lock_guard lock(mutex);if(!admitted()||process)return false;
        process=owner;owner->start(program,arguments);return true;
    }
    void detach(QProcess *owner){std::lock_guard lock(mutex);if(process==owner)process=nullptr;}
    void cancel(){
        std::lock_guard lock(mutex);stopped.store(true,std::memory_order_release);
        if(process)QMetaObject::invokeMethod(process,[owner=process]{owner->kill();},Qt::QueuedConnection);
    }
};
Listing list(const QString &path, const Folder &hint = {}, const std::shared_ptr<ListingRead>& read = {});
QString transfer(const QStringList &sources, const QString &destination, bool move,
                 const QHash<QString,QString> &expected = {});
QString changeItems(const QStringList &paths, const QString &operation,
                    const QHash<QString,QString> &expected = {});
QString change(const QString &folder, const QString &id, const QString &operation, const QString &name);
}
