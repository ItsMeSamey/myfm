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
    QHash<QString,Target> items;
    struct Pending{QPersistentModelIndex index;std::shared_ptr<std::atomic_bool> canceled;};
    QHash<QString,Pending> pending;
    QCache<QString,QPixmap> cache{4096};
    QThreadPool workers;
    int active=0;
    bool enabled=true,exposed=true,retired=false,listingReady=false;
    void cancel(){
        for(auto &entry:pending)entry.canceled->store(true);
        pending.clear();
    }
    bool visible(const QModelIndex&i)const {
        return enabled&&exposed&&!retired&&listingReady&&view->isVisible()&&i.isValid()&&i.model()==view->model()&&
            view->visualRect(i).intersects(view->viewport()->rect());
    }
    void repaint(){if(!retired&&exposed&&view->isVisible())view->viewport()->update();}
public:
    explicit RemoteThumbnailGrid(QListView*v,QObject*owner):QObject(owner),view(v){
        workers.setMaxThreadCount(2);
        RemoteThumbnailPreference::instance().observe(this,[this](bool yes){setEnabled(yes);});
        auto prune=[this]{for(auto it=pending.begin();it!=pending.end();){
            if(!visible(it->index)){it->canceled->store(true);it=pending.erase(it);}else ++it;
        }repaint();};
        connect(v->verticalScrollBar(),&QScrollBar::valueChanged,this,prune);
        connect(v->horizontalScrollBar(),&QScrollBar::valueChanged,this,prune);
        connect(v->model(),&QAbstractItemModel::modelAboutToBeReset,this,[this]{listingReady=false;cancel();});
    }
    ~RemoteThumbnailGrid(){retire();workers.waitForDone();}
    void setDirectory(const QString&p){if(route!=p){route=p;listingReady=false;items.clear();cancel();cache.clear();}}
    void setListing(const QString&p,const QHash<QString,QString>&ids,const QHash<QString,QString>&versions){
        setDirectory(p);cancel();
        QHash<QString,Target> next;
        for(auto it=versions.cbegin();it!=versions.cend();++it)
            if(ids.contains(it.key()))next.insert(it.key(),{ids.value(it.key()),it.value()});
        for(auto it=items.cbegin();it!=items.cend();++it){
            auto current=next.value(it.key());
            const auto *cached=cache.object(it.key());
            // A failed/overloaded peer can recover. Explicit listing refresh
            // retries misses without discarding successful unchanged images.
            if(current.id!=it->id||current.version!=it->version||(cached&&cached->isNull()))cache.remove(it.key());
        }
        items=std::move(next);listingReady=true;repaint();
    }
    void setEnabled(bool yes){if(enabled==yes)return;enabled=yes;cancel();cache.clear();repaint();}
    bool isEnabled()const{return enabled;}
    void setExposed(bool yes){exposed=yes;if(!yes){cancel();cache.clear();}else repaint();}
    void retire(){retired=true;cancel();workers.clear();}
    bool paint(QPainter*p,const QRect&rect,const QString&name,const QModelIndex&i){
        if(!LinkedDevices::inside(route)||!visible(i))return false;
        const auto key=LinkedDevices::child(route,name);
        const auto target=items.value(key);
        if(target.version.isEmpty())return false;
        if(auto*pix=cache.object(key)){
            if(pix->isNull())return false;
            auto sz=pix->size();sz.scale(rect.size(),Qt::KeepAspectRatio);
            QRect dest(QPoint(),sz);dest.moveCenter(rect.center());p->drawPixmap(dest,*pix);return true;
        }
        if(pending.contains(key)||active>=2)return false;
        const auto flag=std::make_shared<std::atomic_bool>(false);
        pending.insert(key,{QPersistentModelIndex(i),flag});++active;
        auto *watch=new QFutureWatcher<QImage>(this);
        connect(watch,&QFutureWatcherBase::finished,this,[this,watch,key,target,flag]{
            auto image=watch->result();watch->deleteLater();--active;
            auto it=pending.find(key);
            if(it!=pending.end()&&it->canceled==flag){
                const auto index=it->index;pending.erase(it);
                const auto now=items.value(key);
                if(!flag->load()&&visible(index)&&now.id==target.id&&now.version==target.version&&
                   LinkedDevices::child(route,index.data().toString())==key)
                    cache.insert(key,new QPixmap(image.isNull()?QPixmap():QPixmap::fromImage(image)),
                        qMax(1,int(image.sizeInBytes()/1024)));
            }
            repaint();
        });
        watch->setFuture(QtConcurrent::run(&workers,[target,flag]{
            auto bytes=LinkedDevices::thumbnail(target.id,target.version,[flag]{return !flag->load();});
            return flag->load()?QImage():QImage::fromData(bytes,"PNG");
        }));
        return false;
    }
};
