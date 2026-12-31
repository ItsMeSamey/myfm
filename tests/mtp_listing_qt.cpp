// SPDX-License-Identifier: MIT
// Run only with the owned libmtp fixture injected into the child process.
#include "mtp_session.hpp"
#include <cassert>
#include <cstdio>

int main(int argc,char **argv){
    QApplication app(argc,argv);
    if(argc!=3 || !QFileInfo(argv[2]).isFile())return 2;
    QTemporaryDir owned;
    if(!owned.isValid())return 2;
    qputenv("LD_PRELOAD",argv[2]);
    qputenv("MYFM_MTP_RW_MODE","delayed-listing");
    qputenv("MYFM_MTP_RW_LOG",owned.filePath("audit").toUtf8());
    qputenv("MYFM_MTP_RW_CONTROL",owned.filePath("external").toUtf8());
    const auto gate=owned.filePath("release");
    qputenv("MYFM_MTP_RW_LIST_RELEASE",gate.toUtf8());
    QWidget holder;
    MtpSession session(argv[1],&holder);
    const QString endpoint="mtp:/99/2",storage=endpoint+"/7",folder=storage+"/11";
    auto failure=[](QString message){qFatal("%s",qPrintable(message));};
    int previews=0,beats=0,failures=0;
    QTimer pulse;
    pulse.setInterval(5);
    QObject::connect(&pulse,&QTimer::timeout,&app,[&]{++beats;});
    session.sessionClosed=[&]{
        assert(previews==1 && failures==1 && beats>=5 && !session.listingReceipt(folder));
        printf("Qt MTP preview before blocking row, %d event ticks, cancel retired exact read\n",beats);
        app.quit();
    };
    auto preview=[&](QByteArray batch){
        assert(++previews==1 && batch.endsWith("Empty") && !session.listingReceipt(folder));
        pulse.start();
        QTimer::singleShot(150,&app,[&]{
            assert(beats>=5 && !QFile::exists(gate));
            assert(session.cancelReadListing(42)==MtpSession::ListingCancel::NoMatch);
            assert(session.cancelReadListing(3)==MtpSession::ListingCancel::Stopping);
            assert(QFile(gate).open(QIODevice::WriteOnly));
        });
    };
    session.request("scan",endpoint,{},[&](QByteArray){
        session.request("scan",storage,{},[&](QByteArray){
            session.request("scan",folder,{},[](QByteArray){qFatal("Cancelled read completed");},
                [&](QString){++failures;},{},false,false,preview,3,session.token());
        },failure);
    },failure);
    QTimer::singleShot(5000,&app,[]{qFatal("MTP cancellation timed out");});
    return app.exec();
}
