// SPDX-License-Identifier: MIT
// MySync and Centeral own the protocol, identity, FUSE process and share service.
#include "mysync.hpp"
#include <QtConcurrent>
#include <QtWidgets>
#include <unistd.h>

namespace MySync {
QString root() { return QDir::home().filePath("MySync"); }
bool inside(const QString &path) {
    const auto clean = QDir::cleanPath(path);
    return clean == root() || clean.startsWith(root() + '/');
}

enum class Mount { Absent, Ours, Foreign };
static Mount inspect(const QByteArray &table, const QString &path) {
    auto target = QFile::encodeName(path);
    target.replace("\\", "\\134").replace(" ", "\\040").replace("\t", "\\011").replace("\n", "\\012");
    Mount state = Mount::Absent;
    for (auto line : table.split('\n')) {
        const auto fields = line.split(' ');
        if (fields.value(4) != target) continue;
        const auto sep = fields.indexOf("-", 6);
        if (state != Mount::Absent || sep < 6 || fields.value(3) != "/"
            || !(fields.value(sep+1) == "fuse" || fields.value(sep+1).startsWith("fuse."))
            || fields.value(sep+2) != "MySync"
            || !fields.value(sep+3).split(',').contains("user_id=" + QByteArray::number(getuid())))
            return Mount::Foreign;
        state = Mount::Ours;
    }
    return state;
}
static Mount mountState() {
    QFile table("/proc/self/mountinfo");
    if (!table.open(QIODevice::ReadOnly)) return Mount::Foreign;
    return inspect(table.readAll(), root());
}
bool mounted() { return mountState() == Mount::Ours; }

static bool run(const QString &program, const QStringList &args, QByteArray *output = nullptr) {
    QProcess task;
    task.setStandardInputFile(QProcess::nullDevice());
    task.start(program, args);
    if (!task.waitForFinished(10000) || task.exitStatus() != QProcess::NormalExit || task.exitCode())
        return false;
    if (output) *output = task.readAllStandardOutput().trimmed();
    return true;
}
static QString account() {
    QByteArray bytes;
    if (!run("/usr/bin/centeral-passwords", {"--identity"}, &bytes) || bytes.size() != 64) return {};
    for (char c : bytes) if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f')) return {};
    return QString::fromLatin1(bytes);
}

QString connectDrive() {
    static QMutex mutex;
    QMutexLocker lock(&mutex);
    if (mounted()) return {};
    if (!QFileInfo("/usr/lib/mysync/drive").isExecutable() ||
        !QFileInfo("/usr/bin/centeral-folders").isExecutable())
        return "Install MySync, Centeral folder support and FUSE 3 to browse linked devices.";
    if (account().isEmpty()) return "Connect your Centeral account first.";
    const auto path = root();
    if (mountState() != Mount::Absent || !QDir().mkpath(path))
        return "The MySync mount point is unavailable or already in use.";
    QFileInfo dir(path);
    if (!dir.isDir() || dir.isSymLink() || dir.ownerId() != getuid() ||
        !QDir(path).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        return "Use an empty MySync folder in your home directory, without symlinks.";
    if (!QProcess::startDetached("/usr/lib/mysync/drive", {path}))
        return "Could not start the MySync drive.";
    for (int attempt = 0; attempt < 60; ++attempt) {
        if (mounted()) return {};
        QThread::msleep(100);
    }
    return "MySync did not mount. Check FUSE access and try again.";
}

// Keep window lifetime and tab navigation independent of slow helper processes.
template<class Work, class Done>
static void background(QWidget *parent, Work work, Done done) {
    using Result = decltype(work());
    auto *watch = new QFutureWatcher<Result>(parent);
    QObject::connect(watch, &QFutureWatcherBase::finished, parent, [watch,done] {
        watch->deleteLater();
        done(watch->result());
    });
    watch->setFuture(QtConcurrent::run(std::move(work)));
}

static void drive(QWidget *parent, QString (*work)(), std::function<void()> done) {
    if (parent->property("mySyncBusy").toBool()) return;
    parent->setProperty("mySyncBusy", true);
    background(parent, work, [parent,done](const QString &error) {
        parent->setProperty("mySyncBusy", false);
        if (error.isEmpty()) done();
        else QMessageBox::warning(parent, "MySync", error);
    });
}
void open(QWidget *parent, std::function<void()> ready) {
    drive(parent, connectDrive, std::move(ready));
}
QString disconnectDrive() {
    if (!mounted()) return "This is not an active MySync drive.";
    if (!run("/usr/bin/fusermount3", {"-u", root()}) || mounted())
        return "Close open files on the MySync drive and try again.";
    return {};
}
void unmount(QWidget *parent, std::function<void()> done) {
    drive(parent, disconnectDrive, std::move(done));
}
void manage(QWidget *parent) {
    if (!QProcess::startDetached("/usr/bin/mysync", QStringList{}))
        QMessageBox::information(parent, "MySync", "Install MySync to manage shared folders.");
}

static QJsonObject describe(const QString &path) {
    QByteArray raw;
    if (inside(path) || !run("/usr/lib/centeral/shares", {"--describe", path}, &raw)) return {};
    const auto grant = QJsonDocument::fromJson(raw).object();
    if (grant.value("path").toString() != path || grant.value("binding").toString().isEmpty()) return {};
    return grant;
}

static bool update(const QString &name, const QString &path, QJsonObject grant) {
    const auto dir = QFileInfo(name).absolutePath();
    if (QFileInfo(dir).isSymLink() || !QDir().mkpath(dir)) return false;
    QLockFile lock(name + ".lock");
    if (!lock.tryLock(1500)) return false;
    QJsonArray next;
    const QFileInfo info(name);
    if (info.isSymLink()) return false;
    if (info.exists()) {
        QFile file(name);
        if (!info.isFile() || info.ownerId() != getuid() || !file.open(QIODevice::ReadOnly)) return false;
        const auto doc = QJsonDocument::fromJson(file.read(1024*1024));
        if (!doc.isArray() || !file.atEnd()) return false;
        for (const auto value : doc.array()) {
            const auto entry = value.toObject();
            if (entry.value("path").toString().isEmpty()) return false;
            if (entry.value("path").toString() != path) next.append(entry);
        }
    }
    if (!grant.isEmpty()) next.append(grant);
    QSaveFile out(name);
    const auto bytes = QJsonDocument(next).toJson();
    return out.open(QIODevice::WriteOnly) && out.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
        && out.write(bytes) == bytes.size() && out.commit();
}
void share(QWidget *parent, const QString &path) {
    background(parent, [path] { return std::pair{account(), describe(path)}; },
        [parent,path](const auto &details) {
        const auto &[owner, description] = details;
        if (owner.isEmpty() || description.isEmpty()) {
            QMessageBox::warning(parent, "MySync",
                "Connect Centeral, install MySync and select a local data folder without symlinks.");
            return;
        }
        QMessageBox box(QMessageBox::Question, "Share with linked devices", {}, QMessageBox::Cancel, parent);
        box.setTextFormat(Qt::PlainText);
        box.setText(path);
        box.setInformativeText("Starts MySync for this account, including previously approved shares. "
            "Hidden files, links and nested mounts are excluded. Write access permits deletion.");
        auto *read = box.addButton("Read only", QMessageBox::AcceptRole);
        auto *write = box.addButton("Read and write", QMessageBox::DestructiveRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (box.clickedButton() != read && box.clickedButton() != write) return;
        const bool writable = box.clickedButton() == write;
        background(parent, [owner,path,description,writable]() -> QString {
            auto checked = describe(path);
            if (checked != description || account() != owner)
                return "Folder or account changed. No share was added.";
            checked.insert("writable", writable);
            const auto name = QDir::home().filePath(".config/mysync/" + owner + ".json");
            if (!update(name,path,checked)) return "Could not update MySync's shared folders.";
            if (!run("/usr/bin/systemctl", {"--user","start","centeral-shares.service"}))
                return "Share saved but the service did not start. Open MySync to retry or revoke access.";
            return {};
        }, [parent,writable](const QString &error) {
            if (!error.isEmpty()) QMessageBox::warning(parent,"MySync",error);
            else QMessageBox::information(parent,"MySync",writable ? "Shared with write access." : "Shared read only.");
        });
    });
}
}
