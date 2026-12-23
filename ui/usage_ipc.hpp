#pragma once
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QFile>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <memory>
#include <functional>

// Only the size-analysis launcher reuses an existing window; ordinary file
// manager invocations may still open independent windows. Runtime socket and
// lock are same-user only, no background service or persistent index.
class UsageRuntimeEndpoint final{
 int fd=-1;QString anchor;
public:
 UsageRuntimeEndpoint(){const auto dir=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);if(!dir.startsWith('/'))return;auto raw=QFile::encodeName(dir);fd=::open(raw.constData(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)return;struct stat st{},resolved{};anchor=QStringLiteral("/proc/self/fd/%1").arg(fd);auto encoded=QFile::encodeName(anchor);if(::fstat(fd,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=::geteuid()||(st.st_mode&0777)!=0700||::stat(encoded.constData(),&resolved)||resolved.st_dev!=st.st_dev||resolved.st_ino!=st.st_ino){::close(fd);fd=-1;anchor.clear();}}
 ~UsageRuntimeEndpoint(){if(fd>=0)::close(fd);}
 UsageRuntimeEndpoint(const UsageRuntimeEndpoint&)=delete;UsageRuntimeEndpoint&operator=(const UsageRuntimeEndpoint&)=delete;
 QString socketPath()const{return fd<0?QString():anchor+"/myfm-usage.sock";}
};
// A Linux filesystem socket is addressed by its inode. The short anchored
// proc-fd path avoids sockaddr_un's 108-byte path limit without leaving the
// exact private XDG_RUNTIME_DIR or exposing an abstract/public endpoint.
class UsageIpc final:public QObject{
public:
 static bool forward(const QString&path){UsageRuntimeEndpoint endpoint;const auto name=endpoint.socketPath();if(name.isEmpty())return false;QLocalSocket socket;socket.connectToServer(name);if(!socket.waitForConnected(150))return false;auto line=QJsonDocument(QJsonObject{{"op","usage"},{"path",path}}).toJson(QJsonDocument::Compact)+'\n';if(line.size()>4096||socket.write(line)!=line.size()){socket.abort();return false;}socket.flush();if(socket.bytesToWrite()>0)socket.waitForBytesWritten(150);if(socket.bytesToWrite()>0){socket.abort();return false;}socket.waitForReadyRead(250);return true; /* A delivered command must not be repeated merely because its UI ack is late. */}
 ~UsageIpc()override{server.close();lock.reset();}
 UsageIpc(std::function<void(QString)> handler,QObject*parent):QObject(parent){const auto name=endpoint.socketPath();if(name.isEmpty())return;lock=std::make_unique<QLockFile>(name+".lock");lock->setStaleLockTime(0);if(!lock->tryLock(0))return;server.setSocketOptions(QLocalServer::UserAccessOption);QLocalServer::removeServer(name);if(!server.listen(name)){lock.reset();return;}
  connect(&server,&QLocalServer::newConnection,this,[this,handler]{while(auto*s=server.nextPendingConnection()){s->setReadBufferSize(4097);auto data=std::make_shared<QByteArray>();auto handled=std::make_shared<bool>(false);auto consume=[s,data,handled,handler]{if(*handled)return;*data+=s->read(4097-data->size());if(data->size()>4096){s->abort();return;}if(!data->contains('\n'))return;*handled=true;auto o=QJsonDocument::fromJson(data->left(data->indexOf('\n'))).object();const auto path=o.value("path").toString();if(o.value("op").toString()=="usage"&&(path.isEmpty()||path.startsWith('/'))){handler(path);s->write("OK\n");s->flush();}s->disconnectFromServer();};connect(s,&QLocalSocket::readyRead,s,consume);connect(s,&QLocalSocket::disconnected,s,&QObject::deleteLater);QTimer::singleShot(1500,s,[s]{if(s->state()!=QLocalSocket::UnconnectedState)s->disconnectFromServer();});if(s->bytesAvailable())consume();}});
 }
private:UsageRuntimeEndpoint endpoint;QLocalServer server;std::unique_ptr<QLockFile> lock;
};
