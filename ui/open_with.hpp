#pragma once

#include <QtCore>
#include <memory>
#include <algorithm>
// GLib declares a member named "signals", which Qt uses as a macro.
#pragma push_macro("signals")
#undef signals
#include <gio/gio.h>
#pragma pop_macro("signals")

namespace DesktopApps {
using App = std::shared_ptr<GAppInfo>;
inline App adopt(GAppInfo* app) {
    return App(app, [](GAppInfo* p){ if(p)g_object_unref(p); });
}
struct Choice {
    App app;
    QString id, name, description, icon;
    bool iconPath=false, preferred=false, associated=false;
};
struct Choices {
    QList<Choice> apps;
    QString error;
};
inline QString str(const char* s){return QString::fromUtf8(s?s:"");}
inline bool fileCapable(GAppInfo* app) {
    return app && (g_app_info_supports_files(app)||g_app_info_supports_uris(app));
}
inline Choice describe(App app,bool preferred,bool associated){
    Choice c;
    c.id=str(g_app_info_get_id(app.get()));
    c.name=str(g_app_info_get_display_name(app.get()));
    c.description=str(g_app_info_get_description(app.get()));
    if(auto* icon=g_app_info_get_icon(app.get())){
        if(G_IS_THEMED_ICON(icon)){
            auto names=g_themed_icon_get_names(G_THEMED_ICON(icon));
            if(names&&names[0])c.icon=str(names[0]);
        }else if(G_IS_FILE_ICON(icon)){
            auto* path=g_file_get_path(g_file_icon_get_file(G_FILE_ICON(icon)));
            c.icon=QFile::decodeName(path?path:"");c.iconPath=true;g_free(path);
        }
    }
    c.app=std::move(app);c.preferred=preferred;c.associated=associated;
    return c;
}
using AppList=std::unique_ptr<GList, void(*)(GList*)>;
inline AppList own(GList* list){
    return AppList(list,[](GList* p){g_list_free_full(p,[](gpointer a){g_object_unref(a);});});
}
// GIO implements the MIME Apps, desktop entry, visibility, TryExec and Exec
// specifications. Use the desktop registry, not a shell or a second parser.
inline Choices discover(const QStringList& paths){
    Choices result;
    QSet<QString> types;
    QMimeDatabase mime;
    for(const auto& path:paths){
        const QFileInfo info(path);
        if(!info.isAbsolute()||!info.isFile()){
            result.error=QStringLiteral("Open With requires existing local files.");return result;
        }
        types.insert(mime.mimeTypeForFile(info,QMimeDatabase::MatchDefault).name());
    }
    if(types.isEmpty())return result;
    QSet<QString> common;
    QString defaultId;
    App defaultApp;
    bool first=true;
    for(const auto& type:types){
        auto utf8=type.toUtf8();
        auto def=adopt(g_app_info_get_default_for_type(utf8.constData(),false));
        const auto id=def&&fileCapable(def.get())?str(g_app_info_get_id(def.get())):QString();
        auto list=own(g_app_info_get_all_for_type(utf8.constData()));
        QSet<QString> registered;
        for(auto* p=list.get();p;p=p->next){
            auto* app=G_APP_INFO(p->data);
            if(fileCapable(app)){auto key=str(g_app_info_get_id(app));if(!key.isEmpty())registered.insert(key);}
        }
        if(!id.isEmpty())registered.insert(id);
        if(first){common=registered;defaultId=id;defaultApp=def;first=false;}
        else{common.intersect(registered);if(defaultId!=id){defaultId.clear();defaultApp.reset();}}
    }
    auto all=own(g_app_info_get_all());
    QSet<QString> seen;
    for(auto* p=all.get();p;p=p->next){
        auto* app=G_APP_INFO(p->data);
        const auto id=str(g_app_info_get_id(app));
        // The chosen default may be a valid NoDisplay association. Other
        // hidden/helper entries must not clutter the installed-app chooser.
        if(id.isEmpty()||seen.contains(id)||!fileCapable(app)||(!g_app_info_should_show(app)&&id!=defaultId))continue;
        seen.insert(id);
        result.apps.append(describe(adopt(G_APP_INFO(g_object_ref(app))),id==defaultId,common.contains(id)));
    }
    if(defaultApp&&!defaultId.isEmpty()&&!seen.contains(defaultId))result.apps.append(describe(defaultApp,true,true));
    std::sort(result.apps.begin(),result.apps.end(),[](const Choice&a,const Choice&b){
        if(a.preferred!=b.preferred)return a.preferred;
        if(a.associated!=b.associated)return a.associated;
        const auto cmp=QString::localeAwareCompare(a.name,b.name);
        return cmp?cmp<0:a.id<b.id;
    });
    return result;
}
inline QString launch(const App& app,const QStringList& paths){
    if(!app||paths.isEmpty())return QStringLiteral("No application or file selected.");
    GList* files=nullptr;
    for(const auto& path:paths){
        if(!QDir::isAbsolutePath(path)){g_list_free_full(files,[](gpointer f){g_object_unref(f);});return QStringLiteral("Only local files can be opened.");}
        auto name=QFile::encodeName(path);
        files=g_list_prepend(files,g_file_new_for_path(name.constData()));
    }
    files=g_list_reverse(files);
    GError* error=nullptr;
    // GLib passes exact file/URI arguments and handles %%/%f/%F/%u/%U,
    // desktop activation and multiple invocations where required. No /bin/sh.
    const bool ok=g_app_info_launch(app.get(),files,nullptr,&error);
    g_list_free_full(files,[](gpointer f){g_object_unref(f);});
    const QString message=ok?QString():error?str(error->message):QStringLiteral("Could not start application.");
    if(error)g_error_free(error);
    return message;
}
}
