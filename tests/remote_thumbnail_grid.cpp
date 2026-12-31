// SPDX-License-Identifier: MIT
// Run with QT_QPA_PLATFORM=offscreen. No native provider or account needed.
#include "remote_thumbnail_grid.hpp"
#include <QApplication>
#include <QBuffer>
#include <QSemaphore>
#include <QPaintEvent>
#include <QStringListModel>
#include <cassert>
#include <cstdio>

static QSemaphore started, releaseRead, finished;
static std::atomic_int calls{}, cancelled{};
static QByteArray png;

LinkedDevices::ThumbnailData LinkedDevices::thumbnail(
        const QString &id,const QString &version,const std::shared_ptr<ListingRead>&read) {
    assert((id=="original" || id=="replacement") && (version=="v1" || version=="v2"));
    ++calls;
    started.release();
    releaseRead.tryAcquire(1,500);
    if(!read->admitted())++cancelled;
    finished.release();
    return {png,{}};
}
// Compare the same view on the same platform, including platforms that
// choose a full invalidation themselves. A thumbnail observer must not
// increase the damaged region of an ordinary pixel scroll.
static void checkScrollDamage(QApplication &app){
    struct View final : QListView {
        qint64 pixels=0;
        void paintEvent(QPaintEvent *event) override {
            for(const auto &r:event->region())pixels+=qint64(r.width())*r.height();
            QListView::paintEvent(event);
        }
    };
    QStringList rows;
    for(int i=0;i<256;i++)rows.append(QString::number(i));
    QStringListModel model(rows);
    View view;
    view.setModel(&model);
    view.setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    view.setUniformItemSizes(true);
    view.resize(640,360);
    view.show();
    app.processEvents();
    auto scroll=[&]{
        auto *bar=view.verticalScrollBar();
        bar->setValue(0);app.processEvents();app.processEvents();
        view.pixels=0;
        for(int i=1;i<=32;i++){bar->setValue(i*8);app.processEvents();}
        return view.pixels;
    };
    scroll(); // Establish the same focus and scrollbar state before each sample.
    const auto baseline=scroll();
    assert(baseline>0);
    RemoteThumbnailGrid grid(&view,&view);
    grid.setDirectory("/owned");
    const auto local=scroll();
    grid.setListing("device-files:/owned",{},{});const auto empty=scroll();
    grid.setListing("device-files:/owned",{{"x","id"}},{{"x","version"}});
    const auto remote=scroll();
    grid.setEnabled(false);const auto disabled=scroll();
    fprintf(stderr,"Scroll pixels stock=%lld local=%lld empty=%lld remote=%lld disabled=%lld\n",
            baseline,local,empty,remote,disabled);
    assert(local<=baseline&&empty<=baseline&&remote<=baseline&&disabled<=baseline);
}

int main(int argc,char**argv){
    QTemporaryDir home;
    assert(home.isValid());
    qputenv("XDG_CONFIG_HOME",home.path().toUtf8());
    qputenv("XDG_CACHE_HOME",home.path().toUtf8());
    QApplication app(argc,argv);
    checkScrollDamage(app);
    QImage tile(16,16,QImage::Format_ARGB32);
    tile.fill(Qt::red);
    QBuffer buffer(&png);
    assert(buffer.open(QIODevice::WriteOnly)&&tile.save(&buffer,"PNG"));
    QStringListModel model({"a","b"});
    QListView view;
    view.setModel(&model);
    view.show();
    app.processEvents();
    auto grid=std::make_unique<RemoteThumbnailGrid>(&view,&view);
    QString route="device-files:/peer";
    auto key=LinkedDevices::child(route,"a");
    QHash<QString,QString> ids{{key,"original"}},versions{{key,"v1"}};
    for(int n=0;n<50000;n++){
        auto k=route+"/"+QString::number(n);
        ids.insert(k,"original");versions.insert(k,"v1");
    }
    QElapsedTimer timer;
    timer.start();
    for(int n=0;n<10;n++)grid->setListing(route,ids,versions);
    printf("50k listing mean us %lld\n",static_cast<long long>(timer.nsecsElapsed()/10000));
    QImage canvas(64,64,QImage::Format_ARGB32);
    QPainter painter(&canvas);
    auto paint=[&]{return grid->paint(&painter,canvas.rect(),"a",model.index(model.stringList().indexOf("a"),0));};
    auto ready=[&]{
        QElapsedTimer deadline;deadline.start();
        do {app.processEvents();if(paint())return true;QThread::msleep(1);}while(deadline.elapsed()<250);
        return false;
    };
    assert(!paint() && started.tryAcquire(1,1000));
    assert(!paint() && calls==1);
    releaseRead.release();
    assert(ready()&&finished.tryAcquire(1,1000));
    model.setStringList({"b","a"});
    assert(!paint());
    grid->resumeAfterResort();
    const bool resumed=paint();
    printf("cached after resort %d\n",resumed);
    grid->setListing(route,ids,versions);
    assert(paint()&&calls==1);
    ids[key]="replacement";
    grid->setListing(route,ids,versions);
    assert(!paint()&&started.tryAcquire(1,1000));
    versions[key]="v2";
    grid->setListing(route,ids,versions);
    releaseRead.release();
    assert(finished.tryAcquire(1,1000)&&cancelled==1);
    assert(!paint()&&started.tryAcquire(1,1000));
    // The scroll observer must still revoke the original in-flight read.
    assert(model.insertRows(2,100));
    view.doItemsLayout();
    view.scrollToBottom();
    assert(!paint());
    releaseRead.release();
    assert(finished.tryAcquire(1,1000)&&cancelled==2);
    app.processEvents();
    view.scrollToTop();
    assert(!paint()&&started.tryAcquire(1,1000));
    timer.restart();
    grid.reset();
    const auto elapsed=timer.elapsed();
    printf("destroy ms %lld\n",static_cast<long long>(elapsed));
    releaseRead.release();
    assert(finished.tryAcquire(1,1000)&&cancelled==3);
    app.processEvents();
    return resumed && elapsed<200 ? 0 : 1;
}
