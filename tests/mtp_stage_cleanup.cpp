#include "../ui/mtp_stage_cleanup.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <cstdio>

struct Pin{
 int fd=-1;
 explicit Pin(const QString&p):fd(::open(QFile::encodeName(p).constData(),O_PATH|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)){}
 ~Pin(){if(fd>=0)::close(fd);}
 Pin(const Pin&)=delete;Pin&operator=(const Pin&)=delete;
};
static bool makePrivate(const QString&p){return ::mkdir(QFile::encodeName(p).constData(),0700)==0;}
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);QTemporaryDir temp;if(!temp.isValid())return 1;
 const QString parent=temp.filePath("parent"),held=temp.filePath("held"),leaf=QStringLiteral(".myfm-mtp-stage");
 const auto nativeLeaf=QFile::encodeName(leaf);
 if(!makePrivate(parent)||!makePrivate(parent+"/"+leaf))return 2;
 {
  Pin parentFd(parent),stage(parent+"/"+leaf);
  if(parentFd.fd<0||stage.fd<0||!QDir().rename(parent,held)||!makePrivate(parent)||!makePrivate(parent+"/"+leaf))return 3;
  // An ancestor changes after parent pinning. Delete only the original
  // exact empty stage via that pinned parent; preserve replacement.
  if(!MtpStageCleanup::removeEmptyExactAt(stage.fd,parentFd.fd,nativeLeaf)||
     QFileInfo::exists(held+"/"+leaf)||!QFileInfo(parent+"/"+leaf).isDir())return 4;
 }
 const auto original=parent+"/original";
 {
  Pin parentFd(parent),stage(parent+"/"+leaf);
  if(parentFd.fd<0||stage.fd<0||!QDir().rename(parent+"/"+leaf,original)||!makePrivate(parent+"/"+leaf))return 5;
  // Same parent, different leaf inode: never remove the replacement.
  if(MtpStageCleanup::removeEmptyExactAt(stage.fd,parentFd.fd,nativeLeaf)||
     !QFileInfo(original).isDir()||!QFileInfo(parent+"/"+leaf).isDir())return 6;
  if(!QDir().rmdir(parent+"/"+leaf)||::symlink(QFile::encodeName(original).constData(),QFile::encodeName(parent+"/"+leaf).constData())!=0)return 7;
  if(MtpStageCleanup::removeEmptyExactAt(stage.fd,parentFd.fd,nativeLeaf)||
     !QFileInfo(parent+"/"+leaf).isSymLink()||!QFileInfo(original).isDir())return 8;
  if(!QFile::remove(parent+"/"+leaf))return 9;
 }
 if(!makePrivate(parent+"/"+leaf))return 10;
 {
  Pin stage(parent+"/"+leaf);QFile marker(parent+"/"+leaf+"/partial");
  if(stage.fd<0||!marker.open(QIODevice::WriteOnly)||marker.write("retain",6)!=6)return 11;
  marker.close();
  // Empty-only fast path cannot remove partially transferred data.
  if(MtpStageCleanup::removeEmptyExact(stage.fd,parent+"/"+leaf)||
     !marker.open(QIODevice::ReadOnly)||marker.readAll()!="retain")return 12;
  marker.close();if(!marker.remove()||!MtpStageCleanup::removeEmptyExact(stage.fd,parent+"/"+leaf)||QFileInfo::exists(parent+"/"+leaf))return 13;
 }
 std::puts("MTP_EMPTY_STAGE_PARENT_PIN_LEAF_IDENTITY_PASS");
 return 0;
}
