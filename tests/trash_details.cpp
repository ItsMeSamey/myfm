// Self-host the worker fixture to exercise the asynchronous Qt dialog offscreen.
#include "../ui/trash_details.hpp"
#include <cassert>

int main(int argc,char **argv) {
    if (argc==3) {
        assert(QByteArray(argv[1])=="trash-list" && QByteArray(argv[2])=="--sizes");
        puts(R"([
          {"name":"A","original":"/home/a/A","file":"/home/a/Trash/files/A","volume":"/home","size":50},
          {"name":"B","original":"/home/a/B","file":"/home/a/Trash/files/B","volume":"/home","size":125,"dir":true},
          {"name":"C","original":"/mnt/D/C","file":"/mnt/D/.Trash-1000/files/C","volume":"/mnt/D","size":12,"incomplete":true}
        ])");
        return 0;
    }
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
    puts("Trash summary, per-volume paths, item sizes, partial totals and copy passed");
}
