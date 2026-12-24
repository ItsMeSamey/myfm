// No real desktop launcher is run. Verify the existing GIO association
// resolver refuses generic opener commands before calling g_app_info_launch.
#include "../ui/open_with.hpp"
#include <QCoreApplication>
#include <iostream>
int main(int argc,char**argv){
    QCoreApplication app(argc,argv);
    QDir().mkpath(".tmp");
    QTemporaryDir directory(".tmp/no-external-picker-XXXXXX");
    if(!directory.isValid())return 1;
    const auto receipt=directory.filePath("unexpected-launch");
    auto rejected=[&](const QString&metadata){
        GError*error=nullptr;
        auto entry=DesktopApps::adopt(g_app_info_create_from_commandline(metadata.toUtf8().constData(),"Synthetic opener",G_APP_INFO_CREATE_SUPPORTS_URIS,&error));
        if(error){std::cerr<<"GIO metadata error: "<<error->message<<"\n";g_error_free(error);return false;}
        if(!entry||!DesktopApps::externalChooser(entry.get())||DesktopApps::fileCapable(entry.get())){
            std::cerr<<"Generic wrapper was not refused: "<<metadata.toStdString()<<"\n";return false;
        }
        // A nonempty rejection proves launch was short-circuited.
        if(DesktopApps::launch(entry,{"/nonexistent/myfm-synthetic-file"}).isEmpty()){
            std::cerr<<"Generic wrapper launch was not rejected\n";return false;
        }
        return true;
    };
    for(const auto*command:{"xdg-open","kde-open6","gio","kioclient6","mimeopen"}){
        for(const auto&subdir:{QStringLiteral("plain"),QStringLiteral("space dir")}){
            if(!QDir(directory.path()).mkpath(subdir))return 1;
            const auto executable=QFileInfo(directory.filePath(subdir+"/"+command)).absoluteFilePath();
            QFile script(executable);
            if(!script.open(QIODevice::WriteOnly))return 1;
            script.write(("#!/bin/sh\nprintf error > '"+QFileInfo(receipt).absoluteFilePath()+"'\n").toUtf8());
            script.close();
            if(!script.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner))return 1;
            const auto quoted=QStringLiteral("\"")+executable+QStringLiteral("\"");
            if(!rejected(quoted)||!rejected(QStringLiteral("'")+executable+QStringLiteral("'"))||
               !rejected(QStringLiteral("env TEST=value ")+quoted))return 2;
            if(subdir=="plain"&&!rejected(executable))return 2;
        }
    }
    if(!rejected("env -S 'xdg-open'"))return 2;
    // GIO versions may reject malformed metadata at construction. If
    // they retain it, the launch guard must still refuse it.
    auto malformed=DesktopApps::adopt(g_app_info_create_from_commandline("\"/bin/true","Malformed synthetic metadata",G_APP_INFO_CREATE_SUPPORTS_URIS,nullptr));
    if(malformed&&(!DesktopApps::externalChooser(malformed.get())||DesktopApps::fileCapable(malformed.get())))return 5;
    if(QFileInfo::exists(receipt))return 3;
    for(const auto*command:{"/bin/true","\"/bin/true\"","env TEST=value /bin/true"}){
        auto normal=DesktopApps::adopt(g_app_info_create_from_commandline(command,"Synthetic direct app",G_APP_INFO_CREATE_SUPPORTS_URIS,nullptr));
        if(!normal||DesktopApps::externalChooser(normal.get())||!DesktopApps::fileCapable(normal.get())){
            std::cerr<<"Direct application incorrectly refused: "<<command<<"\n";return 4;
        }
    }
    std::cout<<"NO_EXTERNAL_PICKER PASS generic association wrappers rejected before launch\n";
}
