// SPDX-License-Identifier: MIT
#pragma once
#include "linked_devices.hpp"
#include <QListView>
#include <QScrollBar>
#include <QPainter>
#include <QPixmap>
#include <QImage>
#include <QThreadPool>
#include <QFutureWatcher>
#include "remote_thumbnail_preference.hpp"
#include <QCache>
#include <QtConcurrentRun>
#include <atomic>
#include <memory>

// Per-listing metadata plus a tiny in-memory decoded cache. The only
// producer is a visible grid paint; workers carry opaque IDs and versions.
class RemoteThumbnailGrid : public QObject {
    QListView *view;
    QString route;
    struct Target{QString id,version;};
    // QHash shares the immutable receipt already owned by BroadPane.
    QHash<QString,QString> itemIds,itemVersions;
    Target targetFor(const QString &key)const{
        auto version=itemVersions.constFind(key);
        if(version==itemVersions.cend())return {};
        return {itemIds.value(key),*version};
    }
    struct Pending{QPersistentModelIndex index;std::shared_ptr<LinkedDevices::ListingRead> canceled;};
    QHash<QString,Pending> pending;
    QCache<QString,QPixmap> cache{4096};
    // A grid may close before a native request acknowledges cancellation.
    // Workers capture values only. Join the bounded pool at application exit.
    static QThreadPool* workers(){
        static auto *pool=[]{
            auto *p=new QThreadPool(QCoreApplication::instance());
            p->setMaxThreadCount(2);
            return p;
        }();
        return pool;
    }
    int active=0;
    bool enabled=true,exposed=true,retired=false,listingReady=false;
    void cancel(){
        for(auto &entry:pending)entry.canceled->cancel();
        pending.clear();
    }
    bool visible(const QModelIndex&i)const {
        return enabled&&exposed&&!retired&&listingReady&&view->isVisible()&&i.isValid()&&i.model()==view->model()&&
            view->visualRect(i).intersects(view->viewport()->rect());
    }
    void repaint(){if(!retired&&exposed&&view->isVisible())view->viewport()->update();}
public:
    explicit RemoteThumbnailGrid(QListView*v,QObject*owner):QObject(owner),view(v){
        RemoteThumbnailPreference::instance().observe(this,[this](bool yes){setEnabled(yes);});
        // QListView already paints the newly exposed strip. Invalidate only
        // when a result arrives or the listing changes. An extra viewport
        // update here discards Qt's scroll reuse, even on local directories.
        auto prune=[this]{for(auto it=pending.begin();it!=pending.end();){
            if(!visible(it->index)){it->canceled->cancel();it=pending.erase(it);}else ++it;
        }};
        connect(v->verticalScrollBar(),&QScrollBar::valueChanged,this,prune);
        connect(v->horizontalScrollBar(),&QScrollBar::valueChanged,this,prune);
        connect(v->model(),&QAbstractItemModel::modelAboutToBeReset,this,[this]{listingReady=false;cancel();});
    }
    ~RemoteThumbnailGrid(){retire();}
    void setDirectory(const QString&p){if(route!=p){route=p;listingReady=false;itemIds.clear();itemVersions.clear();cancel();cache.clear();}}
    void setListing(const QString&p,const QHash<QString,QString>&ids,const QHash<QString,QString>&versions){
        setDirectory(p);cancel();
        // Only decoded entries need validation. Never rebuild a per-row
        // index on the GUI thread. A refresh also retries negative results.
        for(const auto &key:cache.keys()){
            const auto *pix=cache.object(key);
            if(!pix||pix->isNull()||itemIds.value(key)!=ids.value(key)||
               itemVersions.value(key)!=versions.value(key))cache.remove(key);
        }
        itemIds=ids;itemVersions=versions;listingReady=true;repaint();
    }
    void resumeAfterResort(){
        if(!retired&&!listingReady){listingReady=true;repaint();}
    }
    void setEnabled(bool yes){if(enabled==yes)return;enabled=yes;cancel();cache.clear();repaint();}
    bool isEnabled()const{return enabled;}
    void setExposed(bool yes){exposed=yes;if(!yes){cancel();cache.clear();}else repaint();}
    void retire(){retired=true;cancel();}
    bool paint(QPainter*p,const QRect&rect,const QString&name,const QModelIndex&i){
        if(!LinkedDevices::inside(route)||!visible(i))return false;
        const auto key=LinkedDevices::child(route,name);
        const auto target=targetFor(key);
        if(target.id.isEmpty()||target.version.isEmpty())return false;
        if(auto*pix=cache.object(key)){
            if(pix->isNull())return false;
            auto sz=pix->size();sz.scale(rect.size(),Qt::KeepAspectRatio);
            QRect dest(QPoint(),sz);dest.moveCenter(rect.center());p->drawPixmap(dest,*pix);return true;
        }
        if(pending.contains(key)||active>=2)return false;
        const auto flag=std::make_shared<LinkedDevices::ListingRead>();
        pending.insert(key,{QPersistentModelIndex(i),flag});++active;
        auto *watch=new QFutureWatcher<QImage>(this);
        connect(watch,&QFutureWatcherBase::finished,this,[this,watch,key,target,flag]{
            auto image=watch->result();watch->deleteLater();--active;
            auto it=pending.find(key);
            if(it!=pending.end()&&it->canceled==flag){
                const auto index=it->index;pending.erase(it);
                const auto now=targetFor(key);
                if(flag->admitted()&&visible(index)&&now.id==target.id&&now.version==target.version&&
                   LinkedDevices::child(route,index.data().toString())==key)
                    cache.insert(key,new QPixmap(image.isNull()?QPixmap():QPixmap::fromImage(image)),
                        qMax(1,int(image.sizeInBytes()/1024)));
            }
            repaint();
        });
        watch->setFuture(QtConcurrent::run(workers(),[target,flag]{
            if(!flag->admitted())return QImage();
            auto bytes=LinkedDevices::thumbnail(target.id,target.version,flag);
            return !flag->admitted()?QImage():QImage::fromData(bytes.bytes,"PNG");
        }));
        return false;
    }
};
