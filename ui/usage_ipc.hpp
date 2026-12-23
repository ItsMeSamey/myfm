#pragma once
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QStandardPaths>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <memory>
#include <functional>

// Only the size-analysis launcher reuses an existing window; ordinary file
// manager invocations may still open independent windows. Runtime socket and
// lock are same-user only, no background service or persistent index.
class UsageIpc final:public QObject{
public:
 static QString socketPath(){const auto dir=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);return dir.isEmpty()?QString():dir+"/myfm-usage.sock";}
 static bool forward(const QString&path){const auto name=socketPath();if(name.isEmpty())return false;QLocalSocket socket;socket.connectToServer(name);if(!socket.waitForConnected(150))return false;auto line=QJsonDocument(QJsonObject{{"op","usage"},{"path",path}}).toJson(QJsonDocument::Compact)+'\n';if(socket.write(line)!=line.size())return false;socket.flush();socket.waitForBytesWritten(150);socket.waitForReadyRead(250);return true; /* A delivered command must not be repeated merely because its UI ack is late. */}
 UsageIpc(std::function<void(QString)> handler,QObject*parent):QObject(parent){const auto name=socketPath();if(name.isEmpty())return;lock=std::make_unique<QLockFile>(name+".lock");lock->setStaleLockTime(0);if(!lock->tryLock(0))return;server.setSocketOptions(QLocalServer::UserAccessOption);QLocalServer::removeServer(name);if(!server.listen(name)){lock.reset();return;}
  connect(&server,&QLocalServer::newConnection,this,[this,handler]{while(auto*s=server.nextPendingConnection()){auto data=std::make_shared<QByteArray>();auto consume=[s,data,handler]{*data+=s->readAll();if(data->size()>4096){s->abort();return;}if(!data->contains('\n'))return;auto o=QJsonDocument::fromJson(data->left(data->indexOf('\n'))).object();const auto path=o.value("path").toString();if(o.value("op").toString()=="usage"&&(path.isEmpty()||path.startsWith('/'))){handler(path);s->write("OK\n");s->flush();}s->disconnectFromServer();};connect(s,&QLocalSocket::readyRead,s,consume);connect(s,&QLocalSocket::disconnected,s,&QObject::deleteLater);QTimer::singleShot(1500,s,[s]{if(s->state()!=QLocalSocket::UnconnectedState)s->disconnectFromServer();});if(s->bytesAvailable())consume();}});
 }
private:QLocalServer server;std::unique_ptr<QLockFile> lock;
};
