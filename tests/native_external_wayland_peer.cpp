// Separate real Qt Wayland client: no MyFM internal MIME or direct drop APIs.
#include <QApplication>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QMimeData>
#include <QMouseEvent>
#include <QSaveFile>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QWidget>
#include <utility>

class Peer final : public QWidget {
    QString root, ready, result, source, destination;
    Qt::DropAction wanted;
    bool sending, moveOnly, mixed, multi, dragging=false;
    int rounds=0;
    QPoint down;
    bool within(const QString &p) const {
        const auto canonical=QFileInfo(p).canonicalFilePath();
        return !canonical.isEmpty() && canonical.startsWith(root+"/");
    }
    static bool publish(const QString &path,const QJsonObject &record) {
        QSaveFile out(path);
        return out.open(QIODevice::WriteOnly)
            && out.write(QJsonDocument(record).toJson(QJsonDocument::Compact))>=0 && out.commit();
    }
    bool admissible(const QDropEvent *e) const {
        if(sending || moveOnly || !e->possibleActions().testFlag(Qt::CopyAction)
            || !e->mimeData()->hasFormat("text/uri-list"))return false;
        const auto urls=e->mimeData()->urls();
        if(multi){
            if(urls.size()!=17)return false;
            QSet<QString> exact;
            int dirs=0;
            for(const auto&url:urls){
                const QFileInfo info(url.toLocalFile());
                if(!url.isLocalFile()||!within(info.filePath())||info.isSymLink()||(!info.isFile()&&!info.isDir())
                   ||exact.contains(info.fileName()))return false;
                exact.insert(info.fileName());dirs+=info.isDir();
            }
            return dirs==1;
        }
        return urls.size()==1 && urls.front().isLocalFile() && within(urls.front().toLocalFile())
            && QFileInfo(urls.front().toLocalFile()).isFile()
            && !QFileInfo(urls.front().toLocalFile()).isSymLink();
    }
    void receive(QDropEvent *event) {
        if(!admissible(event)){event->ignore();return;}
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }
protected:
    void resizeEvent(QResizeEvent *) override {
        publish(ready,{{"width",width()},{"height",height()},
                      {"point",QJsonArray{width()/2,height()/2}}});
    }
    void mousePressEvent(QMouseEvent *e) override {
        if(sending && e->button()==Qt::LeftButton)down=e->position().toPoint();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if(!sending||dragging||!e->buttons().testFlag(Qt::LeftButton)
           ||(e->position().toPoint()-down).manhattanLength()<QApplication::startDragDistance())return;
        dragging=true;
        auto *drag=new QDrag(this);
        auto *mime=new QMimeData;
        QList<QUrl> urls{QUrl::fromLocalFile(source)};
        if(mixed)urls.append(QUrl("https://example.invalid/unsupported-fixture"));
        mime->setUrls(urls);
        drag->setMimeData(mime);
        const auto action=drag->exec(moveOnly?Qt::DropActions(Qt::MoveAction):Qt::DropActions(Qt::CopyAction|Qt::MoveAction),wanted);
        publish(result,{{"action",int(action)}});
        drag->deleteLater();
        dragging=false;
    }
    void dragEnterEvent(QDragEnterEvent *e) override {
        if(moveOnly) {
            // A strict Move-only external target must see a Copy-only offer
            // and reject it. Report the actual native enter, never a fake
            // timeout that could also mean the source drag didn't start.
            publish(result,{{"action",int(Qt::IgnoreAction)},{"offered",int(e->possibleActions())},
                            {"has-uris",e->mimeData()->hasFormat("text/uri-list")}});
            e->ignore();return;
        }
        receive(e);
    }
    void dragMoveEvent(QDragMoveEvent *e) override {receive(e);}
    void dropEvent(QDropEvent *e) override {
        if(!admissible(e)){e->ignore();return;}
        if(multi){
            // This independent fixture consumes the real native selected URLs
            // twice. Copy only the known owned regular files and fixture folder.
            const auto dst=QDir(destination).filePath(QString("round-%1").arg(rounds+1));
            if(!within(destination)||!QDir().mkdir(dst)){e->ignore();return;}
            QJsonArray files;
            for(const auto&url:e->mimeData()->urls()){
                const QFileInfo info(url.toLocalFile());
                const auto output=QDir(dst).filePath(info.fileName());
                bool ok=false;
                if(info.isDir()){
                    const auto child=QDir(info.filePath()).filePath("child.txt");
                    ok=within(child)&&QFileInfo(child).isFile()&&!QFileInfo(child).isSymLink()
                       &&QDir().mkdir(output)&&QFile::copy(child,QDir(output).filePath("child.txt"));
                }else ok=QFile::copy(info.filePath(),output);
                if(!ok){e->ignore();return;}
                files.append(QJsonObject{{"name",info.fileName()},{"directory",info.isDir()}});
            }
            ++rounds;
            e->setDropAction(Qt::CopyAction);e->accept();
            publish(result,{{"action",int(e->dropAction())},{"round",rounds},{"files",files}});
            return;
        }
        const auto path=e->mimeData()->urls().front().toLocalFile();
        const auto dst=QDir(destination).filePath(QFileInfo(path).fileName());
        if(!within(destination)||QFileInfo::exists(dst)){e->ignore();return;}
        // MyFM exposes only Copy to other clients. Never request a
        // Move on the external (untrusted asynchronous) drag boundary.
        const bool ok=QFile::copy(path,dst);
        if(!ok){e->ignore();return;}
        e->setDropAction(Qt::CopyAction);e->accept();
        publish(result,{{"action",int(e->dropAction())},{"source",path},{"destination",dst},
                        {"uri-list",QString::fromUtf8(e->mimeData()->data("text/uri-list"))}});
    }
public:
    Peer(QString r,QString rd,QString res,QString value,QString title,
         bool send,Qt::DropAction action,bool onlyMove,bool mixedUris,bool multiReceive)
        :root(std::move(r)),ready(std::move(rd)),result(std::move(res)),
         source(send?value:QString{}),destination(send?QString{}:value),
         wanted(action),sending(send),moveOnly(onlyMove),mixed(mixedUris),multi(multiReceive) {
        setWindowTitle(title);
        setAcceptDrops(!sending);
        resize(400,400);
    }
};
int main(int argc,char **argv) {
    QApplication app(argc,argv);
    const auto args=app.arguments();
    if(args.size()!=8||qEnvironmentVariable("MYFM_PRIVATE_DRAG_TEST")!="1"
       ||app.platformName()!="wayland")return 2;
    const auto root=QFileInfo(args[1]).canonicalFilePath();
    if(root.isEmpty()||root!=qEnvironmentVariable("MYFM_PRIVATE_DND_ROOT"))return 3;
    for(auto i:{2,3})if(QFileInfo(args[i]).absolutePath()!=root)return 4;
    const auto value=QFileInfo(args[4]).canonicalFilePath();
    if(!value.startsWith(root+"/"))return 5;
    const bool sender=args[6]=="send";
    const bool multi=args[6]=="multi-receive";
    if(!sender&&!multi&&args[6]!="receive")return 6;
    if(args[7]!="copy"&&args[7]!="move"&&args[7]!="move-only"&&args[7]!="mixed")return 7;
    if(args[7]=="mixed"&&!sender)return 7;
    if(sender!=QFileInfo(value).isFile())return 8;
    Peer peer(root,args[2],args[3],value,args[5],sender,(args[7]=="copy"||args[7]=="mixed")?Qt::CopyAction:Qt::MoveAction,args[7]=="move-only",args[7]=="mixed",multi);
    peer.show();
    QTimer::singleShot(45000,&app,[&]{app.exit(9);});
    return app.exec();
}
