// SPDX-License-Identifier: MIT
#include "desktop_cli.hpp"
#include "linked_devices.hpp"
#include <QtConcurrent>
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
    "myfm trash PATH... | restore PATH... | delete [--permanent] PATH... (linked devices only)\n"
    "Use devices:/Device/Folder/path for linked devices. List returns a JSON array.\n";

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

static Result execute(QString op, QStringList paths) {
    const bool transfer = op == "copy" || op == "move";
    const bool modify = op=="trash" || op=="restore" || op=="delete";
    if (!(modify ? !paths.isEmpty() : transfer ? paths.size() >= 2 : (op == "list" ? paths.size() == 1 :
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
    if (modify) return LinkedDevices::changeItems(paths,op);
    if (remote && op=="usage") return QStringLiteral("Disk usage requires a local directory.");
    if (remote && op=="list") {
        auto result=LinkedDevices::list(paths.first());
        result.names.sort();
        return {result.error,QJsonDocument(QJsonArray::fromStringList(result.names)).toJson(QJsonDocument::Compact)+'\n'};
    }
    if (op == "list") return list(paths.first());
    if (!transfer) return {};
    const auto destination = paths.takeLast();
    if (remote) return LinkedDevices::transfer(paths,destination,op=="move");
    if (!QFileInfo(destination).isDir()) return QStringLiteral("Destination must be an existing directory.");
    const auto base = QCoreApplication::applicationDirPath();
    auto core = base + "/../lib/myfm/myfm-core";
    if (!QFileInfo::exists(core)) core = base + "/../target/release/myfm-core";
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

std::optional<int> dispatch(int &argc, char **argv) {
    QStringList args;
    for (int i=1; i<argc; ++i) args << QFile::decodeName(argv[i]);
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
        else if (QStringList{"list","copy","move","open","trash","restore"}.contains(first))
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
