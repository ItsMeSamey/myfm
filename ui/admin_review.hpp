#pragma once
#include <cerrno>
#include <QFileInfo>
#include <QFile>
#include <sys/stat.h>
#include <unistd.h>

// This only selects the UI. The native probe checks eligibility and identity.
inline bool needsAdminReview(const QString &target) {
    const auto parent = QFile::encodeName(QFileInfo(target).absolutePath());
    struct stat dir{}, item{};
    if (::geteuid()==0 || ::lstat(parent.constData(),&dir) || !S_ISDIR(dir.st_mode) ||
        dir.st_uid!=0 || ::lstat(QFile::encodeName(target).constData(),&item)) return false;
    if ((dir.st_mode&S_ISVTX) && item.st_uid==0) return true;
    return !(dir.st_mode&0022) && ::access(parent.constData(),W_OK|X_OK)!=0 && errno==EACCES;
}
