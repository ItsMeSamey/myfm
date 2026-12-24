#pragma once
#include "open_with.hpp"
#pragma push_macro("signals")
#undef signals
#include <gio/gdesktopappinfo.h>
#pragma pop_macro("signals")
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <array>

namespace LocalLaunch {
enum class Kind { Data, Script, Binary, Desktop };
struct File {
    QString path, resolved, identity;
    Kind kind=Kind::Data;
    bool executable=false, desktopTrusted=false, terminalAvailable=false;
    bool runnable() const {
        return kind==Kind::Desktop?desktopTrusted:
            executable&&(kind==Kind::Binary||kind==Kind::Script);
    }
};
inline QString identity(const struct stat& s) {
    return QString("%1:%2:%3:%4:%5:%6").arg(qulonglong(s.st_dev)).arg(qulonglong(s.st_ino))
        .arg(qlonglong(s.st_ctim.tv_sec)).arg(qlonglong(s.st_ctim.tv_nsec)).arg(qlonglong(s.st_size)).arg(qulonglong(s.st_mode));
}
inline bool registeredDesktop(const QString& path) {
    // Resolve through the actual XDG desktop registry, including nested IDs.
    // An arbitrary nonexecutable file merely named *.desktop is not trusted.
    QStringList roots{QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)};
    roots+=QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    roots.removeDuplicates();
    for(const auto&root:roots){
        const auto base=QDir(root).filePath("applications");
        const auto relative=QDir(base).relativeFilePath(path);
        if(relative.startsWith("../")||relative==".."||QDir::isAbsolutePath(relative))continue;
        auto id=relative;id.replace('/','-');
        auto desktop=DesktopApps::adopt(G_APP_INFO(g_desktop_app_info_new(id.toUtf8().constData())));
        if(!desktop)continue;
        const auto actual=g_desktop_app_info_get_filename(G_DESKTOP_APP_INFO(desktop.get()));
        if(actual&&QFileInfo(QFile::decodeName(actual)).canonicalFilePath()==path)return true;
    }
    return false;
}
inline File inspect(const QString& path,bool registry=true) {
    File result;result.path=path;
    if(!QDir::isAbsolutePath(path)||path.contains(QChar(0)))return result;
    result.resolved=QFileInfo(path).canonicalFilePath();
    if(result.resolved.isEmpty())return result;
    const auto name=QFile::encodeName(result.resolved);
    if(QFile::decodeName(name)!=result.resolved)return result;
    const int fd=::open(name.constData(),O_PATH|O_NOFOLLOW|O_CLOEXEC);
    if(fd<0)return result;
    struct stat s{},after{};
    std::array<unsigned char,4096> prefix{};
    const bool regular=::fstat(fd,&s)==0&&S_ISREG(s.st_mode);
    // Pin a regular inode before opening it for reading. A substituted
    // FIFO/device cannot cause a block or device-specific open side effect.
    const auto fdPath=QByteArray("/proc/self/fd/")+QByteArray::number(fd);
    const int stream=regular?::open(fdPath.constData(),O_RDONLY|O_NONBLOCK|O_CLOEXEC):-1;
    const auto n=stream>=0?::read(stream,prefix.data(),prefix.size()):-1;
    if(stream>=0)::close(stream);
    const bool unchanged=regular&&::fstat(fd,&after)==0&&identity(s)==identity(after);
    ::close(fd);
    if(!unchanged||n<0)return result;
    result.identity=identity(s);
    result.executable=(s.st_mode&0111)&&::access(name.constData(),X_OK)==0;
    const auto desktop=path.endsWith(".desktop",Qt::CaseInsensitive)||result.resolved.endsWith(".desktop",Qt::CaseInsensitive);
    if(desktop){
        result.kind=Kind::Desktop;
        // Require a safe owner and no writable bits for other principals.
        // Unregistered local launchers additionally need explicit execute
        // permission; no chmod is ever performed on behalf of the user.
        result.desktopTrusted=registry&&s.st_size>0&&s.st_size<=1024*1024&&
            (s.st_uid==::geteuid()||s.st_uid==0)&&!(s.st_mode&0022)&&
            (result.executable||registeredDesktop(result.resolved));
    }else if(n>=4&&prefix[0]==0x7f&&prefix[1]=='E'&&prefix[2]=='L'&&prefix[3]=='F'){
        // Reject arbitrary data and ELF object files. Shared libraries with
        // no entry point are not runnable either. Kernel validates the full
        // ELF and interpreter; do not implement a second loader.
        if(n>=52&&(prefix[4]==1||prefix[4]==2)&&(prefix[5]==1||prefix[5]==2)&&prefix[6]==1){
            const bool little=prefix[5]==1;
            const auto type=little?unsigned(prefix[16])|(unsigned(prefix[17])<<8):unsigned(prefix[17])|(unsigned(prefix[16])<<8);
            bool entry=false;for(int i=24;i<24+(prefix[4]==1?4:8);++i)entry|=prefix[i]!=0;
            if((type==2||type==3)&&entry)result.kind=Kind::Binary;
        }
    }else if(n>=3&&prefix[0]=='#'&&prefix[1]=='!'){
        size_t i=2;while(i<size_t(n)&&(prefix[i]==' '||prefix[i]=='\t'))++i;
        if(i<size_t(n)&&prefix[i]=='/')result.kind=Kind::Script;
    }
    result.terminalAvailable=result.runnable()&&result.kind!=Kind::Desktop&&!QStandardPaths::findExecutable("myterm").isEmpty();
    return result;
}
inline bool same(const File& f,const File& now) {
    return !f.identity.isEmpty()&&f.identity==now.identity&&f.resolved==now.resolved&&f.kind==now.kind;
}
inline QString terminalProgram() {
    // MyTerm's --shell takes one exact executable, not a shell command.
    // Never guess flags for arbitrary $TERMINAL strings.
    return QStandardPaths::findExecutable("myterm");
}
inline QString launch(const File& f,bool terminal=false) {
    const auto now=inspect(f.path);
    if(!same(f,now)||!now.runnable())return QStringLiteral("File changed or is not executable. Reopen it before running.");
    if(now.kind==Kind::Desktop){
        if(terminal)return QStringLiteral("Desktop launchers use their configured terminal setting.");
        auto app=DesktopApps::adopt(G_APP_INFO(g_desktop_app_info_new_from_filename(QFile::encodeName(now.resolved).constData())));
        if(!app||g_desktop_app_info_get_is_hidden(G_DESKTOP_APP_INFO(app.get())))return QStringLiteral("Invalid or unavailable desktop launcher.");
        GError* error=nullptr;
        const bool launched=g_app_info_launch(app.get(),nullptr,nullptr,&error);
        const auto message=launched?QString():error?DesktopApps::str(error->message):QStringLiteral("Could not start desktop application.");
        if(error)g_error_free(error);
        return message;
    }
    QProcess process;
    process.setWorkingDirectory(QFileInfo(now.path).absolutePath());
    if(terminal){
        const auto term=terminalProgram();
        if(term.isEmpty())return QStringLiteral("Run in Terminal requires MyTerm.");
        process.setProgram(term);
        process.setArguments({"--cwd",process.workingDirectory(),"--shell",now.resolved});
    }else process.setProgram(now.resolved);
    if(!process.startDetached())return QStringLiteral("Could not run %1: %2").arg(QFileInfo(now.path).fileName(),process.errorString());
    return {};
}
}
