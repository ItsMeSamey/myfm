// No real desktop launcher is run. Verify the existing GIO association
// resolver refuses generic opener commands before calling g_app_info_launch.
#include "../ui/open_with.hpp"
#include <QCoreApplication>
#include <iostream>
int main(int argc,char**argv){
    QCoreApplication app(argc,argv);
    for(const auto*command:{"xdg-open","kde-open6","gio","kioclient6","mimeopen"}){
        GError*error=nullptr;
        auto entry=DesktopApps::adopt(g_app_info_create_from_commandline(command,"Synthetic opener",G_APP_INFO_CREATE_SUPPORTS_URIS,&error));
        if(error){g_error_free(error);return 1;}
        if(!entry||!DesktopApps::externalChooser(entry.get())||DesktopApps::fileCapable(entry.get()))return 2;
        // A nonempty rejection proves launch was short-circuited.
        if(DesktopApps::launch(entry,{"/nonexistent/myfm-synthetic-file"}).isEmpty())return 3;
    }
    auto normal=DesktopApps::adopt(g_app_info_create_from_commandline("/bin/true","Synthetic direct app",G_APP_INFO_CREATE_SUPPORTS_URIS,nullptr));
    if(!normal||DesktopApps::externalChooser(normal.get())||!DesktopApps::fileCapable(normal.get()))return 4;
    std::cout<<"NO_EXTERNAL_PICKER PASS generic association wrappers rejected before launch\n";
}
