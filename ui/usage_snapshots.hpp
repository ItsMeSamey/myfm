// SPDX-License-Identifier: MIT
#pragma once
#include <QtCore>
#include <functional>

struct UsageSnapshotRow {
    quint64 node=0,allocated=0,apparent=0,items=0,errors=0;
    QString name;
    bool dir=false,done=false,safe=false,excluded=false;
};

// Preserve complete projections across worker retirement. No disk cache.
class UsageSnapshots {
    struct View { QString path; std::function<void()> discard; };
    using Rows=QVector<UsageSnapshotRow>;
    QHash<quint64,View> views;
    QCache<QString,Rows> cache{16*1024*1024};
    static QString key(const QString &path,bool cross){return (cross?"A":"P")+path;}
public:
    void detach(quint64 id){views.remove(id);}
    void invalidate(const QString &path,bool recursive) {
        if(!path.startsWith('/')) return;
        const auto changed=QDir::cleanPath(path);
        auto covers=[](const QString &a,const QString &b){return a=="/" || a==b || b.startsWith(a+"/");};
        auto affected=[&](const QString &root){return covers(root,changed) || (recursive && covers(changed,root));};
        for(const auto &k:cache.keys()) if(affected(k.mid(1))) cache.remove(k);
        for(const auto &v:std::as_const(views)) if(affected(v.path)) v.discard();
    }
    Rows load(quint64 id,const QString &path,bool cross,std::function<void()> discard) {
        views.insert(id,{path,std::move(discard)});
        const auto *rows=cache.object(key(path,cross));
        return rows?*rows:Rows{};
    }
    template<class Model> void save(const QString &path,bool cross,const Model &model) {
        const auto k=key(path,cross);
        cache.remove(k);
        const auto count=model.rowCount();
        if(!count || count>16384)return;
        qsizetype cost=1024+k.size()*2+count*(sizeof(UsageSnapshotRow)+32);
        Rows rows;
        rows.reserve(count);
        for(int i=0;i<count;++i){
            auto row=*model.at(i);
            row.safe=false;
            cost+=row.name.size()*2;
            if(cost>cache.maxCost()/2)return;
            rows.append(std::move(row));
        }
        cache.insert(k,new Rows(std::move(rows)),cost);
    }
};
