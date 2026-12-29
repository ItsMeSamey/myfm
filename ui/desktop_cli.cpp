// SPDX-License-Identifier: MIT
#include "desktop_cli.hpp"
#include "linked_devices.hpp"
#include "typed_linked_cli.hpp"
#include <QtConcurrent>
#include <QImageReader>
#include <QPainter>
#include <QBuffer>
#include <sys/stat.h>
#include <fcntl.h>
#include <QLocalServer>
#include <QLocalSocket>
#include <dirent.h>
#include <sys/socket.h>
#include <unistd.h>

namespace DesktopCli {
static constexpr int MaxRequest = 128 * 1024;
static constexpr char usage[] =
    "myfm [open] [PATH] | --usage PATH\n"
    "myfm list DIR | copy SOURCE... DIR | move SOURCE... DIR\n"
    "myfm stat LINKED_ITEM\n"
    "Linked devices: list devices:/, then select the returned peer and folder route names.\n"
    "List returns a JSON array; stat returns item metadata. Linked file copy to local directories is supported.\n"
    "Linked upload, move, trash, restore and delete require a supported reviewed write route.\n";

static QString endpoint() {
    // Kernel-owned lifetime, scoped to this user's runtime and home.
    auto scope = qgetenv("XDG_RUNTIME_DIR") + '\0' + QFile::encodeName(QDir::homePath());
    auto id = QCryptographicHash::hash(scope, QCryptographicHash::Sha256).toHex().left(24);
    return QString("myfm-%1-%2").arg(getuid()).arg(QString::fromLatin1(id));
}
static bool sameUser(QLocalSocket *socket) {
    ucred peer{};
    socklen_t len = sizeof(peer);
    return getsockopt(socket->socketDescriptor(), SOL_SOCKET, SO_PEERCRED, &peer, &len) == 0
        && len == sizeof(peer) && peer.uid == getuid();
}
static int fail(const QString &error) {
    fprintf(stderr,"myfm: %s\n",qPrintable(error));
    return 1;
}
struct Result {
    QString error;
    QByteArray output;
    Result(QString error = {}, QByteArray bytes = {}) : error(error), output(bytes) {}
};
static Result list(const QString &path) {
    DIR *dir = opendir(QFile::encodeName(path).constData());
    if (!dir) return QString::fromLocal8Bit(strerror(errno));
    QStringList names;
    qsizetype bytes = 0;
    while (true) {
        errno = 0;
        auto *entry = readdir(dir);
        if (!entry) break;
        const QByteArray name(entry->d_name);
        if (name == "." || name == "..") continue;
        bytes += name.size();
        if (bytes > 8*1024*1024 || names.size() >= 250000 || !name.isValidUtf8()) {
            closedir(dir);
            return QStringLiteral("Directory too large or filename is not UTF-8.");
        }
        names.append(QString::fromUtf8(name));
    }
    const int e = errno;
    closedir(dir);
    if (e) return QString::fromLocal8Bit(strerror(e));
    names.sort();
    return {{}, QJsonDocument(QJsonArray::fromStringList(names)).toJson(QJsonDocument::Compact) + '\n'};
}

static QString coreExecutable(){
    const auto base=QCoreApplication::applicationDirPath();auto core=base+"/../lib/myfm/myfm-core";
    if(!QFileInfo::exists(core))core=base+"/../target/release/myfm-core";return core;
}
static Result execute(QString op, QStringList paths) {
    const bool transfer = op == "copy" || op == "move";
    const bool modify = op=="trash" || op=="restore" || op=="delete";
    if (!(modify ? !paths.isEmpty() : transfer ? paths.size() >= 2 : ((op == "list"||op=="stat") ? paths.size() == 1 :
          (op == "open" || op == "usage") && paths.size() <= 1)))
        return QString::fromLatin1(usage);
    bool remote = false;
    for (const auto &path : paths) {
        if (LinkedDevices::inside(path)) {
            if (!LinkedDevices::valid(path)) return QStringLiteral("Invalid device path.");
            remote=true;
            continue;
        }
        if (!path.startsWith('/') || path.contains(QChar::Null) || path != QDir::cleanPath(path))
            return QStringLiteral("Invalid path.");
    }
    if (modify) return remote?QStringLiteral("Linked folder mutation requires a supported reviewed write route."):
        QStringLiteral("Choose an item inside a shared folder or Trash.");
    if (remote && op=="usage") return QStringLiteral("Disk usage requires a local directory.");
    if (op=="stat"&&!remote)return QStringLiteral("Linked stat requires a linked item.");
    if(remote){
        try{
            if(op=="list")return {{},QJsonDocument(QJsonArray::fromStringList(TypedLinkedCli::list(paths.first()))).toJson(QJsonDocument::Compact)+'\n'};
            if(op=="stat")return {{},QJsonDocument(TypedLinkedCli::stat(paths.first())).toJson(QJsonDocument::Compact)+'\n'};
            if(transfer){
                const auto destination=paths.takeLast();
                if(op=="move"||LinkedDevices::inside(destination))return QStringLiteral("Linked upload or move requires a supported reviewed write route.");
                if(std::any_of(paths.cbegin(),paths.cend(),[](const QString&p){return !LinkedDevices::inside(p);}))
                    return QStringLiteral("Copy linked files and local files in separate commands.");
                TypedLinkedCli::copyToLocal(paths,destination,coreExecutable());return {};
            }
        }catch(const RetainedLinkedBrowse::Error&e){return e.message;}
        catch(...){return QStringLiteral("Original linked operation failed unexpectedly; do not retry an uncertain transfer.");}
    }
    if (op == "list") return list(paths.first());
    if (!transfer) return {};
    const auto destination = paths.takeLast();
    if (!QFileInfo(destination).isDir()) return QStringLiteral("Destination must be an existing directory.");
    const auto core=coreExecutable();
    QProcess worker;
    worker.setStandardInputFile(QProcess::nullDevice());
    worker.start(core, QStringList{"batch", op, destination} + paths);
    if (!worker.waitForFinished(-1)) return worker.errorString();
    if (worker.exitCode() || worker.exitStatus() != QProcess::NormalExit) {
        auto message = QString::fromUtf8(worker.readAllStandardError()).trimmed();
        return message.isEmpty() ? QStringLiteral("Transfer failed.") : message;
    }
    return {};
}

static int print(const Result &result) {
    if (!result.error.isEmpty()) return fail(result.error);
    return fwrite(result.output.constData(),1,result.output.size(),stdout) == size_t(result.output.size()) ? 0 : 1;
}

static int hostThumbnail(int &argc, char **argv, const QStringList &args) {
    // Internal bounded host-side decoder. Accept only an inherited, read-only
    // regular FD; a peer cannot select or reopen a pathname.
    if (args.size()!=2) return 1;
    bool ok=false; const int fd=args[1].toInt(&ok);
    struct stat st{};
    if(!ok || fd<3 || fstat(fd,&st) || !S_ISREG(st.st_mode) || st.st_nlink!=1
       || (fcntl(fd,F_GETFL)&O_ACCMODE)!=O_RDONLY) return 1;
    QCoreApplication app(argc,argv);
    QImageReader::setAllocationLimit(64);
    QFile file;
    if(!file.open(fd,QIODevice::ReadOnly,QFileDevice::DontCloseHandle)) return 1;
    QImageReader reader(&file);
    reader.setAutoTransform(true);
    // Do not admit SVG/XML, playlist or document decoders through remote input.
    const auto format=reader.format().toLower();
    if(!QList<QByteArray>{"png","jpeg","jpg","webp","gif","bmp","avif","tiff"}.contains(format)) return 1;
    const auto original=reader.size();
    if(!original.isValid() || original.width()>32768 || original.height()>32768 ||
       qint64(original.width())*original.height()>16000000) return 1;
    auto size=original;size.scale(128,128,Qt::KeepAspectRatio);reader.setScaledSize(size);
    auto image=reader.read();
    if(image.isNull())return 1;
    if(image.width()>128 || image.height()>128)image=image.scaled(128,128,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    // Discard source image metadata (EXIF/text/ICC) with a fresh raster.
    QImage raster(image.size(),QImage::Format_ARGB32);raster.fill(Qt::transparent);
    { QPainter painter(&raster);painter.drawImage(0,0,image); }
    QByteArray bytes;QBuffer out(&bytes);out.open(QIODevice::WriteOnly);
    if(!raster.save(&out,"PNG") || bytes.size()>96*1024 || bytes.size()<33)return 1;
    return fwrite(bytes.constData(),1,bytes.size(),stdout)==size_t(bytes.size())?0:1;
}
std::optional<int> dispatch(int &argc, char **argv) {
    QStringList args;
    for (int i=1; i<argc; ++i) args << QFile::decodeName(argv[i]);
    if(args.value(0)=="--host-thumbnail")return hostThumbnail(argc,argv,args);
    if (args == QStringList{"--help"}) { fputs(usage,stdout); return 0; }
    QString op = "open";
    if (!args.isEmpty()) {
        const auto first = args.first();
        if (first == "--usage") { op = "usage"; args.removeFirst(); }
        else if (first=="delete") {
            args.removeFirst();
            if (args.value(0)=="--permanent") { args.removeFirst(); op="delete"; }
            else op="trash";
        }
        else if (QStringList{"list","stat","copy","move","open","trash","restore"}.contains(first))
            op = args.takeFirst();
        else if (first.startsWith('-')) return {};
    }
    const bool gui = op == "open" || op == "usage";
    // Explicit new windows, test fixtures and virtual routes keep their startup handling.
    if (gui && (args.size()>1 || args.value(0).startsWith("mtp:/")
        || args.value(0).startsWith("archive:") || args.value(0).startsWith("trash:"))) return {};
    for (auto &path : args) {
        if (path.isEmpty()) return fail("Empty path.");
        if (LinkedDevices::inside(path)) {
            if (!LinkedDevices::valid(path)) return fail("Invalid device path.");
            continue;
        }
        path = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    }
    auto request = QJsonDocument(QJsonObject{{"op",op},{"paths",QJsonArray::fromStringList(args)}})
                       .toJson(QJsonDocument::Compact) + '\n';
    if (request.size() > MaxRequest) return fail("Command too long.");
    std::unique_ptr<QCoreApplication> app;
    if (!gui) app = std::make_unique<QCoreApplication>(argc,argv);
    // A previous running GUI may predate the typed route. Do not send a
    // new linked CLI command to that listener (or retry after acceptance).
    // Its own retained helper is the exact original operation owner.
    if(!gui&&(op=="stat"||std::any_of(args.cbegin(),args.cend(),[](const QString&p){return LinkedDevices::inside(p);})))
        return print(execute(op,args));
    QLocalSocket socket;
    socket.setSocketOptions(QLocalSocket::AbstractNamespaceOption);
    socket.connectToServer(endpoint());
    if (socket.waitForConnected(1000)) {
        // Never repeat a command locally once a listener has accepted it.
        if (!sameUser(&socket) || socket.write(request) != request.size()) return fail("Cannot send command.");
        QByteArray reply;
        while (socket.state() == QLocalSocket::ConnectedState) {
            if (!socket.bytesAvailable() && !socket.waitForReadyRead(-1)) break;
            reply += socket.readAll();
        }
        reply += socket.readAll();
        if (!reply.endsWith('\n')) return fail("MyFM disconnected before reporting the result.");
        if (reply.startsWith('!')) return fail(QString::fromUtf8(reply.mid(1)).trimmed());
        if (!reply.startsWith('+')) return fail("Invalid response.");
        return print({{},reply.mid(1,reply.size()-2)});
    }
    if (socket.error() != QLocalSocket::ServerNotFoundError &&
        socket.error() != QLocalSocket::ConnectionRefusedError) return fail(socket.errorString());
    if (!gui) return print(execute(op,args));
    if (auto error = execute(op,args).error; !error.isEmpty()) return fail(error);
    if (argc>1 && QByteArray(argv[1])=="open") { --argc; argv[1]=argv[2]; argv[argc]=nullptr; }
    if (!args.isEmpty()) {
        static QByteArray path;
        path = QFile::encodeName(args.first());
        argv[argc-1]=path.data();
    }
    return {};
}

void listen(QObject *window, std::function<void(QString,QString)> activate) {
    auto *server = new QLocalServer(window);
    server->setSocketOptions(QLocalServer::AbstractNamespaceOption);
    if (!server->listen(endpoint())) return;
    QObject::connect(server,&QLocalServer::newConnection,window,[server,activate] {
        auto *socket = server->nextPendingConnection();
        if (!socket) return;
        QObject::connect(socket,&QLocalSocket::disconnected,socket,&QObject::deleteLater);
        if (!sameUser(socket)) { socket->abort(); return; }
        socket->setReadBufferSize(MaxRequest+1);
        auto *timer = new QTimer(socket);
        QObject::connect(timer,&QTimer::timeout,socket,&QLocalSocket::abort);
        timer->start(5000);
        QObject::connect(socket,&QLocalSocket::readyRead,socket,[socket,timer,activate] {
            if (!timer->isActive()) return;
            if (socket->bytesAvailable()>MaxRequest) { socket->abort(); return; }
            if (!socket->canReadLine()) return;
            timer->stop();
            auto request = QJsonDocument::fromJson(socket->readLine()).object();
            const auto op = request.value("op").toString();
            const auto paths = request.value("paths").toVariant().toStringList();
            auto *watch = new QFutureWatcher<Result>(socket);
            QObject::connect(watch,&QFutureWatcherBase::finished,socket,[watch,socket,op,paths,activate] {
                const auto result = watch->result();
                if (result.error.isEmpty() && (op=="open" || op=="usage"))
                    activate(op,paths.value(0));
                socket->write((result.error.isEmpty() ? "+" + result.output : "!" + result.error.toUtf8()) + '\n');
                socket->disconnectFromServer();
            });
            watch->setFuture(QtConcurrent::run(execute,op,paths));
        });
    });
}
}
