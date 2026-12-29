// Actual shared UsagePanel/SelectionBandTree on a private Wayland surface.
// Only displays owned input and reports geometry/selection; all interaction
// enters via the compositor's native pointer and keyboard events.
#include <QtWidgets>
#include <QMimeDatabase>
#include <QJsonDocument>
#include <QSaveFile>
#include "sharp_style.hpp"
// Fixture-only icon provider: presentation fallback doesn't alter input,
// controller, selection, rows, worker protocol, or navigation.
static QIcon compactIcon(const QString&name){return QIcon::fromTheme(name,QApplication::style()->standardIcon(QStyle::SP_FileIcon));}
static QIcon themed(const QString&name){return compactIcon(name);}
static QIcon mimeIcon(const QMimeType&type){return compactIcon(type.iconName());}
#include "usage_panel.hpp"
int main(int argc,char**argv){
 QApplication app(argc,argv);if(argc!=4)return 2;
 const auto worker=QString::fromLocal8Bit(argv[1]),root=QString::fromLocal8Bit(argv[2]),statePath=QString::fromLocal8Bit(argv[3]);
 if(!QFileInfo(worker).isExecutable()||!QFileInfo(root).isDir())return 3;
 QWidget surface;surface.setWindowTitle("myfm-usage-native-fixture");surface.resize(1100,650);
 auto*layout=new QVBoxLayout(&surface);layout->setContentsMargins(0,0,0,0);
 UsageSession session(worker,&surface);auto*panel=new UsagePanel(&session,&surface);layout->addWidget(panel);
 auto*tree=qobject_cast<QTreeView*>(panel->view());Q_ASSERT(tree);QJsonArray navigation;
 panel->navigateRequested=[&](const QString&path){navigation.append(path);panel->showPath(path);};
 panel->showPath(root);surface.show();tree->setFocus();
 QByteArray previous;QTimer timer;timer.setInterval(25);
 QObject::connect(&timer,&QTimer::timeout,&surface,[&]{
  QJsonObject state{{"width",surface.width()},{"height",surface.height()},{"location",panel->location()},{"navigation",navigation}};
  auto*summary=surface.findChild<QLabel*>("usageSummary");state["summary"]=summary->text();state["tooltip"]=summary->toolTip();
  QJsonArray rows,selected,allRows;auto*vp=tree->viewport();auto*model=tree->model();
  for(int i=0;i<model->rowCount();++i){auto idx=model->index(i,0);allRows.append(idx.data().toString());auto rect=tree->visualRect(idx);if(!rect.intersects(vp->rect()))continue;
    const int y=rect.center().y(),x=vp->width()-20,gutter2=qMax(1,x-70);if(y<0||y>=vp->height())continue;
    auto item=vp->mapTo(&surface,rect.center()),gutter=vp->mapTo(&surface,QPoint(x,y)),other=vp->mapTo(&surface,QPoint(gutter2,y));
    const auto name=idx.data().toString();rows.append(QJsonObject{{"name",name},{"y",y},{"item",QJsonArray{item.x(),item.y()}},{"gutter",QJsonArray{gutter.x(),gutter.y()}},{"gutter2",QJsonArray{other.x(),other.y()}},{"gutterBlank",!tree->indexAt({x,y}).isValid()},{"gutter2Blank",!tree->indexAt({gutter2,y}).isValid()},{"size",model->index(i,1).data().toString()},{"errors",model->index(i,4).data().toString()},{"tooltip",idx.data(Qt::ToolTipRole).toString()}});
  }
  for(const auto&idx:tree->selectionModel()->selectedRows())selected.append(idx.data().toString());state["rows"]=rows;state["selected"]=selected;state["scroll"]=tree->verticalScrollBar()->value();state["scrollMax"]=tree->verticalScrollBar()->maximum();state["allRows"]=allRows;
  QFile request(statePath+".sample");if(request.open(QIODevice::ReadOnly)){const auto a=QJsonDocument::fromJson(request.readAll()).array();request.close();request.remove();auto pix=vp->grab();const auto image=pix.toImage();QJsonArray pixels;for(auto v:a){auto pt=v.toArray();auto local=vp->mapFrom(&surface,QPoint(pt[0].toInt(),pt[1].toInt()));local=QPoint(qRound(local.x()*pix.devicePixelRatio()),qRound(local.y()*pix.devicePixelRatio()));pixels.append(image.valid(local)?image.pixelColor(local).name(QColor::HexArgb):QString());}QSaveFile save(statePath+".pixels");if(save.open(QIODevice::WriteOnly)){save.write(QJsonDocument(pixels).toJson(QJsonDocument::Compact));save.commit();}}
  const auto bytes=QJsonDocument(state).toJson(QJsonDocument::Compact);if(bytes==previous)return;previous=bytes;QSaveFile save(statePath);if(save.open(QIODevice::WriteOnly)){save.write(bytes);save.commit();}
 });timer.start();return app.exec();
}
