// SPDX-License-Identifier: MIT
#pragma once
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QSettings>
#include <QTimer>
#include <functional>

// One observer per process, not per view. The parent directory watch survives
// QSettings' atomic file replacement; a file watch also handles in-place edits.
// A missing configuration directory is observed via its nearest existing
// ancestor, then narrowed as directories appear. No idle polling or read writes.
class RemoteThumbnailPreference final : public QObject {
    QFileSystemWatcher watcher;
    QString file;
    QHash<QObject*,std::function<void(bool)>> observers;
    bool enabled=true,refreshQueued=false;
    static QSettings settings(){return QSettings("ItsMeSamey","myfm");}
    void publish(bool value){
        if(enabled==value)return;
        enabled=value;
        const auto owners=observers.keys();
        for(auto*owner:owners){auto it=observers.constFind(owner);if(it!=observers.cend()){auto callback=*it;callback(value);}}
    }
    bool rearm(){
        auto parent=QFileInfo(file).absoluteDir();
        while(!parent.exists()&&parent.cdUp()){}
        const auto dir=parent.absolutePath();
        const auto dirs=watcher.directories();
        if(!dirs.contains(dir)&&!watcher.addPath(dir))return false;
        for(const auto&old:dirs)if(old!=dir)watcher.removePath(old);
        if(QFileInfo(file).isFile()&&!watcher.files().contains(file)&&!watcher.addPath(file))
            return !QFileInfo(file).exists(); // replacement raced the arm; parent still observes it
        return true;
    }
    void refresh(){
        // Fresh QSettings + sync imports concurrent changes; never persist a
        // stale cached value or feed an observer update back into settings.
        const bool watching=rearm();auto prefs=settings();prefs.sync();
        if(!watching||prefs.status()!=QSettings::NoError){
            publish(false);qWarning("Could not observe remote thumbnail preference");return;
        }
        publish(prefs.value("remoteThumbnails",true).toBool());
    }
    void scheduleRefresh(){
        if(refreshQueued)return;
        refreshQueued=true;QTimer::singleShot(0,this,[this]{refreshQueued=false;refresh();});
    }
    explicit RemoteThumbnailPreference(QObject*parent):QObject(parent){
        auto prefs=settings();file=prefs.fileName();
        connect(&watcher,&QFileSystemWatcher::fileChanged,this,[this]{scheduleRefresh();});
        connect(&watcher,&QFileSystemWatcher::directoryChanged,this,[this]{scheduleRefresh();});
        refresh();
    }
public:
    static RemoteThumbnailPreference& instance(){static auto*owner=new RemoteThumbnailPreference(QCoreApplication::instance());return *owner;}
    bool isEnabled()const{return enabled;}
    void observe(QObject*owner,std::function<void(bool)> callback){
        Q_ASSERT(owner&&!observers.contains(owner));observers.insert(owner,callback);
        connect(owner,&QObject::destroyed,this,[this,owner]{observers.remove(owner);});callback(enabled);
    }
    void setEnabled(bool value){
        if(value==enabled)return;
        if(!value)publish(false); // local views/active requests retire before disk I/O
        auto prefs=settings();prefs.setValue("remoteThumbnails",value);prefs.sync();
        if(prefs.status()!=QSettings::NoError){publish(false);qWarning("Could not persist remote thumbnail preference");}
        else refresh(); // enabling requires an observed, persisted current value
    }
};
