#pragma once
#include <QtCore>
#include <cstddef>
#include <cstdint>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

namespace LinkedDevices {
inline const QString root = QStringLiteral("devices:/");
// Reviewed read/copy and explicit device-grant RW are distinct routes.
inline const QString sharedRoot = QStringLiteral("device-files:/");
inline bool sharedInside(const QString &path){return path.startsWith(sharedRoot);}
inline bool reviewedInside(const QString &path){return path.startsWith(root);}
inline bool inside(const QString &path){return sharedInside(path)||reviewedInside(path);}
inline const QString& routeRoot(const QString &path){return sharedInside(path)?sharedRoot:root;}
inline bool routeTop(const QString &path){return path==routeRoot(path);}
inline QString child(const QString &parent, const QString &name) {
    return parent + (routeTop(parent) ? "" : "/") + name;
}
inline QString up(const QString &path) {
    return path.count('/') < 2 ? routeRoot(path) : path.left(path.lastIndexOf('/'));
}
using CopyNamePlanner=std::size_t (*)(const uint8_t*,std::size_t,uint8_t,uint32_t,uint8_t*,std::size_t);
void setCopyNamePlanner(CopyNamePlanner);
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
    QSet<QString> removable, trashable, mountable, unmountable;
    bool trash = false;
    QString folder;
    bool writable = false;
};
bool valid(const QString &path);
class ListingRead;
struct ThumbnailData {QByteArray bytes;std::shared_ptr<void> original;};
ThumbnailData thumbnail(const QString &id,const QString &version,const std::shared_ptr<ListingRead>&read);
// Admission and cancellation of exactly the original active native call.
// No process, polling, numeric PID, or replay. The token is valid under
// mutex until the worker has detached, then freed by that worker.
class ListingRead final {
    mutable std::mutex mutex;
    std::atomic_bool stopped{false};
    bool terminalLaunch=false; // protected by mutex, no subsequent cancellation admission
    void *token=nullptr;
    void (*cancelToken)(void*)=nullptr;
public:
    bool admitted()const{return !stopped.load(std::memory_order_acquire);}
    bool attach(void *original,void (*stop)(void*)){
        std::lock_guard lock(mutex);if(!admitted()||token||terminalLaunch)return false;
        token=original;cancelToken=stop;return true;
    }
    void detach(void *original){std::lock_guard lock(mutex);if(token==original){token=nullptr;cancelToken=nullptr;}}
    // The UI may cancel a private preview until its native default launch is
    // admitted. Cancel and launch commit share one lock: a successful cancel
    // cannot be followed by launch, and a committed launch is too late to cancel.
    bool beginTerminalLaunch(){
        std::lock_guard lock(mutex);if(!admitted()||token||terminalLaunch)return false;
        terminalLaunch=true;return true;
    }
    bool cancel(){
        std::lock_guard lock(mutex);if(terminalLaunch||stopped.exchange(true,std::memory_order_acq_rel))return false;
        if(token)cancelToken(token);return true;
    }
};
Listing list(const QString &path, const Folder &hint = {}, const std::shared_ptr<ListingRead>& read = {}, bool exactOwner=false);
QString transfer(const QStringList &sources, const QString &destination, bool move,
                 const QHash<QString,QString> &expected = {});
QString previewFile(const QString &source,const QString &expectedId,const QString &destination,const std::shared_ptr<ListingRead>& read);
QString changeItems(const QStringList &paths, const QString &operation,
                    const QHash<QString,QString> &expected = {});
QString change(const QString &folder, const QString &id, const QString &operation, const QString &name);
QString changePartition(const QString &path,const QString &id,const QString &operation);
}
