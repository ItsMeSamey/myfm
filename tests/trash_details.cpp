// Self-host the worker fixture to exercise the asynchronous Qt dialog offscreen.
#include "../ui/trash_details.hpp"
#include <QtTest>
#include <cassert>

int main(int argc,char **argv) {
    if (argc==4) {
        assert(QByteArray(argv[1])=="--core" && QByteArray(argv[2])=="trash-list" && QByteArray(argv[3])=="--sizes");
        puts(R"([
          {"name":"A","original":"/home/a/A","file":"/home/a/Trash/files/A","volume":"/home","size":50},
          {"name":"B","original":"/home/a/B","file":"/home/a/Trash/files/B","volume":"/home","size":125,"dir":true},
          {"name":"C","original":"/mnt/D/C","file":"/mnt/D/.Trash-1000/files/C","volume":"/mnt/D","size":12,"incomplete":true}
        ])");
        return 0;
    }
    assert(argc==1); // Unexpected worker roles must not recursively launch the dialog.
    QApplication app(argc,argv);
    TrashDetails details(nullptr,app.applicationFilePath());
    details.show();
    auto *tree=details.findChild<QTreeWidget*>();
    auto *summary=details.findChild<QLabel*>();
    auto *buttons=details.findChild<QDialogButtonBox*>();
    auto *copy=buttons->findChildren<QPushButton*>().value(0);
    for (auto *button:buttons->findChildren<QPushButton*>())
        if (button->text()=="Copy Location") copy=button;
    QElapsedTimer timer;
    timer.start();
    while (tree->topLevelItemCount()==0 && timer.elapsed()<5000)
        app.processEvents(QEventLoop::AllEvents,20);
    assert(tree->topLevelItemCount()==2);
    auto *home=tree->topLevelItem(0);
    assert(home->text(0)=="/home" && home->text(1)=="/home/a/Trash/files");
    assert(home->childCount()==2 && home->text(2)==QLocale().formattedDataSize(175));
    assert(home->child(1)->text(2)==QLocale().formattedDataSize(125));
    assert(tree->topLevelItem(1)->text(2).startsWith("≥ "));
    assert(summary->text().contains(QLocale().formattedDataSize(187)));
    assert(summary->text().contains("3 items") && summary->text().contains("could not"));
    tree->setCurrentItem(home->child(1));
    assert(copy && copy->isEnabled());
    copy->click();
    assert(QApplication::clipboard()->text()=="/home/a/B");
    details.resize(1100,440);
    QApplication::processEvents();
    auto *header=tree->header();
    assert(!header->stretchLastSection());
    QList<int> widths;
    for (int i=0;i<3;++i) {
        assert(header->sectionResizeMode(i)==QHeaderView::Interactive);
        const int before=header->sectionSize(i);
        const QPoint edge(header->sectionViewportPosition(i)+before-1,header->height()/2);
        QTest::mousePress(header->viewport(),Qt::LeftButton,Qt::NoModifier,edge);
        QTest::mouseMove(header->viewport(),edge+QPoint(26,0),5);
        QTest::mouseRelease(header->viewport(),Qt::LeftButton,Qt::NoModifier,edge+QPoint(26,0));
        QApplication::processEvents();
        assert(header->sectionSize(i)>before+10);
        widths << header->sectionSize(i);
    }
    auto *refreshButton=static_cast<QPushButton*>(nullptr);
    for(auto *button:buttons->findChildren<QPushButton*>())
        if(button->text()=="Refresh")refreshButton=button;
    assert(refreshButton);
    refreshButton->click();
    timer.restart();
    while(tree->topLevelItemCount()==0 && timer.elapsed()<5000)
        app.processEvents(QEventLoop::AllEvents,20);
    assert(tree->topLevelItemCount()==2);
    for(int i=0;i<3;++i)assert(header->sectionSize(i)==widths[i]);
    details.resize(260,300);
    QApplication::processEvents();
    assert(tree->horizontalScrollMode()==QAbstractItemView::ScrollPerPixel);
    assert(tree->horizontalScrollBar()->maximum()>0);
    puts("Trash summary, per-volume paths, item sizes, partial totals, copy, all three native header drags, refresh and narrow scrolling passed");
}
