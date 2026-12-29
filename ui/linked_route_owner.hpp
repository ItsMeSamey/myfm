#pragma once
#include <QtCore>
#include <optional>
#include <utility>

namespace LinkedRouteOwner {
// This is an identity receipt only. Catalog/Open independently check the
// original Provider, current connection and exact reviewed selection. No
// persisted route, alias or resource identity grants access.
inline bool hex64(const QString &value) {
    if(value.size()!=64)return false;
    for(auto c:value)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;
    return true;
}
inline bool opaque(const QString &value,int maxBytes) {
    if(value.isEmpty()||value.toUtf8().size()>maxBytes)return false;
    for(auto c:value)if(c.category()==QChar::Other_Control)return false;
    return true;
}
inline bool exportId(const QString &value) {
    if(value.isEmpty()||value.size()>128)return false;
    for(auto c:value)if(!((c>='0'&&c<='9')||(c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'||c=='-'))return false;
    return true;
}
inline bool route(const QString &path) {
    if(!path.startsWith("devices:/")||path=="devices:/"||path.toUtf8().size()>8192)return false;
    for(const auto &part:path.mid(9).split('/')) {
        if(!opaque(part,255)||part=="."||part==".."||part.contains('\\'))return false;
    }
    return true;
}
inline bool within(const QString &path,const QString &root) {
    return route(path)&&route(root)&&(path==root||path.startsWith(root+"/"));
}
struct Identity {
    QJsonObject selection;
    QString peer() const {return selection.value("descriptor").toObject().value("host_device").toString();}
    QString account() const {return selection.value("descriptor").toObject().value("host_account").toString();}
    friend bool operator==(const Identity&,const Identity&)=default;
    bool sameStableRoot(const Identity &other)const {
        auto a=selection,b=other.selection;
        auto ad=a.value("descriptor").toObject(),bd=b.value("descriptor").toObject();
        ad.remove("export_revision");bd.remove("export_revision");a["descriptor"]=ad;b["descriptor"]=bd;
        return a==b;
    }
    qint64 revision()const{return selection.value("descriptor").toObject().value("export_revision").toInteger(0);}
    static std::optional<Identity> parse(const QJsonObject &s) {
        if(s.size()!=3||!s.value("resource").isObject()||!s.value("descriptor").isObject()||!s.value("public_key").isString())return {};
        const auto r=s.value("resource").toObject(),d=s.value("descriptor").toObject();
        if(r.size()!=2||r.value("app_id")!="centeral.shared-folders"||!opaque(r.value("resource_id").toString(),1024))return {};
        if(d.size()!=9||d.value("version").toInteger(-1)!=1||d.value("export_revision").toInteger(0)<=0||
           d.value("protocol")!="centeral.live-folder.v1"||d.value("root")!="root"||d.value("state")!="active"||
           !exportId(d.value("export_id").toString())||!hex64(d.value("host_account").toString())||
           !hex64(d.value("host_device").toString())||!hex64(d.value("resource_public_key").toString())||
           s.value("public_key")!=d.value("resource_public_key"))return {};
        return Identity{s};
    }
    static std::optional<Identity> fromCatalog(const QJsonObject &row,const QString &account) {
        auto result=parse(row.value("selection").toObject());
        if(!result||!hex64(account)||result->account()!=account||result->peer()!=row.value("device_id").toString()||row.value("read")!=true)return {};
        return result;
    }
};
struct BoundRoute {
    Identity owner; QString root,path;
    friend bool operator==(const BoundRoute&,const BoundRoute&)=default;
    static std::optional<BoundRoute> bind(const Identity &owner,const QString &root,const QString &path) {
        if(!Identity::parse(owner.selection)||!within(path,root))return {};
        return BoundRoute{owner,root,path};
    }
    std::optional<BoundRoute> descendant(const QString &target)const {return bind(owner,root,target);}
    // A fresh admitted catalog may update the revision of the same stable
    // authenticated export. The operation must use that exact current full
    // selection, never an old session or operation receipt. Different peer,
    // account, resource key/public key or export root requires explicit choice.
    std::optional<BoundRoute> rebase(const Identity &current,const QString &newRoot)const {
        if(!Identity::parse(current.selection)||!owner.sameStableRoot(current)||current.revision()<owner.revision()||!route(newRoot)||!within(path,root))return {};
        return bind(current,newRoot,newRoot+path.mid(root.size()));
    }
    QJsonObject persist()const {return {{"selection",owner.selection},{"root",root},{"path",path}};}
    static std::optional<BoundRoute> restore(const QJsonObject &saved) {
        if(saved.size()!=3||!saved.value("selection").isObject())return {};
        auto owner=Identity::parse(saved.value("selection").toObject());
        return owner?bind(*owner,saved.value("root").toString(),saved.value("path").toString()):std::nullopt;
    }
};
// Persist identity-only route receipts, not live session/item handles. A
// fresh requester can reopen the same reviewed root; historical nested names
// remain presentation and must not be used to recover opaque child handles.
using History=QHash<int,std::optional<BoundRoute>>;
inline QByteArray persistHistory(const History &owners,const QStringList &paths){
    QJsonArray rows;for(int index=0;index<paths.size();++index){auto owner=owners.value(index);if(owner&&owner->path==paths[index])rows.append(QJsonObject{{"index",index},{"route",owner->persist()}});}
    return rows.isEmpty()?QByteArray():QJsonDocument(rows).toJson(QJsonDocument::Compact);
}
inline History restoreHistory(const QByteArray &serialized,const QStringList &paths){
    History result;if(serialized.isEmpty())return result;QJsonParseError err;auto doc=QJsonDocument::fromJson(serialized,&err);
    if(err.error!=QJsonParseError::NoError||!doc.isArray()||doc.array().size()>paths.size())return {};
    for(auto value:doc.array()){auto row=value.toObject();const auto index=row.value("index").toInteger(-1);auto route=BoundRoute::restore(row.value("route").toObject());if(row.size()!=2||index<0||index>=paths.size()||!route||route->path!=paths[index]||result.contains(int(index)))return {};result.insert(int(index),route);}
    return result;
}
struct Admission {quint64 tab,generation;int cursor;BoundRoute requested;};
struct TabRoutes {
    std::optional<BoundRoute> current;
    QHash<int,BoundRoute> history;
    std::optional<Admission> pending;
    // Explicit choice comes only from the actual current catalog row.
    // History/restore with no previous owner never consults a global label map.
    std::optional<Admission> begin(quint64 tab,quint64 generation,const QString &path,int cursor,bool restoring,
                                    std::optional<BoundRoute> explicitChoice={}) {
        pending.reset();if(!tab||!generation||!route(path))return {};
        std::optional<BoundRoute> selected;
        if(explicitChoice&&explicitChoice->path==path)selected=explicitChoice;
        else if(cursor>=0) {
            auto at=history.constFind(cursor);if(at!=history.cend()&&at->path==path)selected=*at;
        } else if(current) {
            if(restoring){if(current->path==path)selected=current;}
            else selected=current->descendant(path);
        }
        if(!selected)return {};
        pending=Admission{tab,generation,cursor,*selected};return pending;
    }
    // Call only after the native helper returned a successful exact current
    // selection and accepted directory listing for this navigation generation.
    std::optional<BoundRoute> accept(quint64 tab,quint64 generation,const Identity &owner,
                                    const QString &canonicalRoot,int committedCursor,bool recordsNewHistory) {
        if(!pending||pending->tab!=tab||pending->generation!=generation)return {};
        auto admitted=std::exchange(pending,std::nullopt);
        auto result=admitted->requested.rebase(owner,canonicalRoot);if(!result)return {};
        current=result;
        if(committedCursor>=0){
            if(recordsNewHistory)for(auto i=history.begin();i!=history.end();){if(i.key()>=committedCursor)i=history.erase(i);else ++i;}
            history.insert(committedCursor,*result);
        }
        return result;
    }
    void retire(){pending.reset();}
};
}
