"""Add MyFM's Linux hooks to a build-local copy of the verified Qt frontend."""
from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:])
text = source.read_text()
hooks = {
    'int main(int argc,char**argv){': '''
 if (auto status = DesktopCli::dispatch(argc, argv)) return *status;
''',
    'class Window:public QMainWindow{': '''
public:
 void receiveCli(const QString &operation, const QString &location) {
  if (shuttingDown) return;
  if (operation == "unmount") {
   if (MySync::inside(path)) navigate(QDir::homePath());
   return;
  }
  if (operation == "usage") openUsage(location);
  else if (!location.isEmpty()) addTab(location);
  if (isMinimized()) showNormal();
  raise(); activateWindow();
 }
private:''',
    'Window w;themeWindow=&w;': '''
 DesktopCli::listen(&w, [&w](const QString &op, const QString &location) { w.receiveCli(op,location); });''',
    '#include "directory_self_watch.hpp"': '''
#include "desktop_cli.hpp"
#include "mysync.hpp"''',
    'deviceRoot->setExpanded(true);': '''
 auto *syncItem = new QTreeWidgetItem(deviceRoot, {"MySync"});
 syncItem->setData(0, Qt::UserRole + 30, true);
 syncItem->setToolTip(0, "Browse linked Centeral devices");
 setSidebarIcon(syncItem, "folder-remote", style()->standardIcon(QStyle::SP_DriveNetIcon));''',
    'void activateSidebarEntry(QTreeWidgetItem*item){': '''
  if (!shuttingDown && item && item->data(0, Qt::UserRole + 30).toBool()) {
   const auto owner = activeTabIdentity(), request = generation;
   MySync::open(this, [this,owner,request] {
    if (!shuttingDown && activeTabIdentity()==owner && generation==request) navigate(MySync::root());
   });
   return;
  }''',
    'const auto target=item->data(0,Qt::UserRole).toString();': '''
  if (item->data(0, Qt::UserRole + 30).toBool()) {
   const bool online = MySync::mounted();
   add(online ? "Open MySync" : "Mount and Open MySync", "folder-remote", [this,item] { activateSidebarEntry(item); });
   if (online) {
    add("Open in New Tab", "tab-new", [this] { if (MySync::mounted()) addTab(MySync::root()); });
    add("Unmount MySync", "media-eject", [this] {
     MySync::unmount(this, [this] {
      if (!shuttingDown && MySync::inside(path)) navigate(QDir::homePath());
     });
    });
   }
   add("Manage Shared Folders…", "folder-publicshare", [this] { MySync::manage(this); });
   menu.exec(side->viewport()->mapToGlobal(point));
   return;
  }
  if (target.startsWith('/') && target!="/" && !MySync::inside(target))
   add("Share with MySync…", "folder-publicshare", [this,target] { MySync::share(this,target); });''',
    'if(local&&(!item||folder)){': '''
  if ((!item || !model.symlink(index.row())) && target!="/" && !MySync::inside(target))
   add(&menu, "Share with MySync…", "folder-publicshare", "", [this,target] { MySync::share(this,target); });''',
}
for anchor, extra in hooks.items():
    if text.count(anchor) != 1:
        sys.exit(f"Review MySync hook after UI revision: {anchor}")
    text = text.replace(anchor, anchor + extra)
detach = 'QProcess::startDetached(QCoreApplication::applicationFilePath(),{target});'
if text.count(detach) != 1:
    sys.exit("Review explicit new-window hook after UI revision")
text = text.replace(detach, detach.replace('{target}', '{target,"--new-window"}'))
if not output.exists() or output.read_text() != text:
    output.write_text(text)
