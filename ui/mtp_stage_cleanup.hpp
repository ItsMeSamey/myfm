#pragma once
#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace MtpStageCleanup {
// Only remove an empty directory matching the still-open stage receipt.
// Both the final check and removal use one already-pinned parent, so
// renaming/replacing an ancestor between them cannot redirect unlinkat.
inline bool removeEmptyExactAt(int root,int parent,const QByteArray&leaf){
 if(root<0||parent<0||leaf.isEmpty()||leaf=="."||leaf==".."||leaf.contains('/')||leaf.contains('\0'))return false;
 struct stat old{},now{},base{};
 if(::fstat(root,&old)!=0||!S_ISDIR(old.st_mode)||old.st_uid!=::geteuid()||(old.st_mode&077)||
    ::fstat(parent,&base)!=0||!S_ISDIR(base.st_mode)||
    ::fstatat(parent,leaf.constData(),&now,AT_SYMLINK_NOFOLLOW)!=0||!S_ISDIR(now.st_mode)||
    old.st_dev!=now.st_dev||old.st_ino!=now.st_ino||base.st_dev!=now.st_dev||now.st_uid!=::geteuid()||(now.st_mode&077))return false;
 // The kernel refuses nonempty directories and mountpoints. No recursive
 // deletion, symlink traversal, or absolute-path use follows this check.
 return ::unlinkat(parent,leaf.constData(),AT_REMOVEDIR)==0;
}
inline bool removeEmptyExact(int root,const QString&path){
 if(root<0||!path.startsWith('/')||path.contains(QChar(0)))return false;
 const QFileInfo info(path);
 const auto leaf=QFile::encodeName(info.fileName()),parentPath=QFile::encodeName(info.absolutePath());
 if(QFile::decodeName(leaf)!=info.fileName()||QFile::decodeName(parentPath)!=info.absolutePath())return false;
 const int parent=::open(parentPath.constData(),O_PATH|O_DIRECTORY|O_CLOEXEC);
 if(parent<0)return false;
 const bool removed=removeEmptyExactAt(root,parent,leaf);
 ::close(parent);return removed;
}
}
