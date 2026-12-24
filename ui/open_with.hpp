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
inline bool genericOpener(const QString&program) {
    const auto exe=QFileInfo(program).fileName();
    return exe=="xdg-open"||exe=="xdg-desktop-portal"||exe=="kde-open"||
        exe=="kde-open5"||exe=="kde-open6"||exe=="gnome-open"||exe=="exo-open"||
        exe=="mimeopen"||exe=="kioclient"||exe=="kioclient5"||exe=="kioclient6"||exe=="gio";
}
inline bool externalChooser(GAppInfo* app) {
    if(!app)return false;
    // GIO's get_executable() can return the raw first whitespace-delimited
    // piece of Exec (including quotes), e.g. '"/path/space' for
    // '"/path/space dir/xdg-open" %u'. Parse the actual metadata with GLib's
    // quoting grammar; this is only tokenization, never shell evaluation.
    const char* command=g_app_info_get_commandline(app);
    if(!command||!*command)command=g_app_info_get_executable(app);
    gint count=0;gchar**raw=nullptr;
    if(!command||!g_shell_parse_argv(command,&count,&raw,nullptr)||count<1){
        g_strfreev(raw);return true; // malformed/ambiguous launcher
    }
    const std::unique_ptr<gchar*,decltype(&g_strfreev)> parsed(raw,g_strfreev);
    const auto argAt=[&](int index){return str(raw[index]);};
    int i=0;
    // Conventional env prefixes are desktop-entry launchers too. Resolve
    // variable assignments and simple options, but refuse options that
    // reinterpret command strings or obscure the executable (e.g. env -S).
    if(QFileInfo(argAt(0)).fileName()=="env"){
        ++i;
        while(i<count){
            const auto arg=argAt(i);
            if(arg=="--"){++i;break;}
            if(arg=="-i"||arg=="--ignore-environment"||arg.startsWith("--unset=")||arg.startsWith("--chdir=")){++i;continue;}
            if(arg=="-u"||arg=="--unset"||arg=="-C"||arg=="--chdir"){i+=2;continue;}
            if(arg.startsWith('-'))return true;
            break;
        }
        while(i<count&&argAt(i).indexOf('=')>0)++i;
    }
    if(i>=count)return true;
    const auto executable=argAt(i);
    return executable.isEmpty()||executable.startsWith('%')||genericOpener(executable);
}
inline bool fileCapable(GAppInfo* app) {
    return app && !externalChooser(app) &&
        (g_app_info_supports_files(app)||g_app_info_supports_uris(app));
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
struct Association {
    QString type;
    App app;
    QString name,error;
};
inline QString fileType(const QString&path){
    const QFileInfo info(path);
    if(!info.isAbsolute()||!info.isFile())return {};
    return QMimeDatabase().mimeTypeForFile(info,QMimeDatabase::MatchDefault).name();
}
inline Association association(const QString&path){
    Association result;
    result.type=fileType(path);
    if(result.type.isEmpty()){result.error=QStringLiteral("An existing local file is required.");return result;}
    result.app=adopt(g_app_info_get_default_for_type(result.type.toUtf8().constData(),false));
    if(!fileCapable(result.app.get())||str(g_app_info_get_id(result.app.get())).isEmpty())result.app.reset();
    if(result.app)result.name=str(g_app_info_get_display_name(result.app.get()));
    return result;
}
inline QString setDefault(const App&app,const QString&type){
    if(!fileCapable(app.get())||str(g_app_info_get_id(app.get())).isEmpty()||!QMimeDatabase().mimeTypeForName(type).isValid())
        return QStringLiteral("Select an installed file application and a valid file type.");
    GError*error=nullptr;
    const bool ok=g_app_info_set_as_default_for_type(app.get(),type.toUtf8().constData(),&error);
    const QString result=ok?QString():error?str(error->message):QStringLiteral("Could not set the default application.");
    if(error)g_error_free(error);
    return result;
}
inline Choices discoverTypes(const QSet<QString>&types){
    Choices result;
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
inline Choices discover(const QStringList&paths){
    QSet<QString>types;
    for(const auto&path:paths){
        const auto type=fileType(path);
        if(type.isEmpty())return {{},QStringLiteral("Open With requires existing local files.")};
        types.insert(type);
    }
    return discoverTypes(types);
}
inline QString launch(const App& app,const QStringList& paths){
    if(!fileCapable(app.get())||paths.isEmpty())return QStringLiteral("Select an installed file application.");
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
struct OpenResult {QStringList missing;QString error;};
inline OpenResult openDefaults(const QStringList&paths,bool textOnly=false){
    struct Group {App app;QStringList paths;};
    OpenResult result;
    QHash<QString,App> defaults;
    QList<Group> groups;
    QHash<QString,int> groupIndex;
    for(const auto&path:paths){
        const auto actual=fileType(path);
        if(actual.isEmpty())return {{},QStringLiteral("Opening requires existing local files.")};
        const auto type=textOnly?QStringLiteral("text/plain"):actual;
        auto it=defaults.find(type);
        if(it==defaults.end()){
            auto app=adopt(g_app_info_get_default_for_type(type.toUtf8().constData(),false));
            if(!fileCapable(app.get())||str(g_app_info_get_id(app.get())).isEmpty())app.reset();
            it=defaults.insert(type,std::move(app));
        }
        const auto app=it.value();
        if(!app){result.missing<<path;continue;}
        const auto id=str(g_app_info_get_id(app.get()));
        auto group=groupIndex.find(id);
        if(group==groupIndex.end()){
            const int index=groups.size();
            groups.append(Group{app,{path}});groupIndex.insert(id,index);
        }else groups[group.value()].paths<<path;
    }
    for(const auto&g:groups){
        const auto error=launch(g.app,g.paths);
        if(!error.isEmpty()){
            if(!result.error.isEmpty())result.error+=QStringLiteral("\n");
            result.error+=error;
        }
    }
    return result;
}

}
