#pragma once
// Actual QMenu widget/raster fixture; synthetic palettes and icon only.
// No filesystem/clipboard/live desktop access.
static int menuGeometryFixture(QApplication&app){
 const auto original=app.palette();
 auto pixel=[](const QImage&im,QPoint pt){return im.pixelColor(qFloor((pt.x()+0.5)*im.devicePixelRatio()),qFloor((pt.y()+0.5)*im.devicePixelRatio()));};
 auto snapshot=[&](QMenu&menu){
  menu.ensurePolished();menu.resize(menu.sizeHint());menu.show();app.processEvents();
  menu.setActiveAction(nullptr);return menu.grab().toImage();
 };
 QPixmap neutral(16,16);neutral.fill(Qt::black);
 QPixmap coloured(16,16);coloured.fill(QColor(190,48,12));
 for(bool dark:{true,false}){
  QPalette p=original;
  // Deliberately different Disabled surface to expose the previous stripe.
  for(auto g:{QPalette::Active,QPalette::Inactive,QPalette::Disabled}){
   const bool disabled=g==QPalette::Disabled,inactive=g==QPalette::Inactive;
   const QColor bg=dark?(disabled?QColor(6,8,12):inactive?QColor(34,36,39):QColor(40,42,45)):
                         (disabled?QColor(196,197,198):inactive?QColor(239,240,241):QColor(245,246,247));
   const QColor ink=dark?(disabled?QColor(135,140,146):QColor(236,239,242)):
                          (disabled?QColor(130,131,132):QColor(24,28,33));
   for(auto role:{QPalette::Base,QPalette::Window,QPalette::Button})p.setColor(g,role,bg);
   for(auto role:{QPalette::Text,QPalette::WindowText,QPalette::ButtonText})p.setColor(g,role,ink);
   p.setColor(g,QPalette::Highlight,QColor(53,125,204));
  }
  app.setPalette(p);
  QMenu reference;
  QFont f=reference.font();f.setPointSizeF(qMax(16.,f.pointSizeF()*1.5));reference.setFont(f);
  auto*ref=reference.addAction(QIcon(neutral),QStringLiteral("Open in New Tab"));
  const auto refImage=snapshot(reference);const auto refRow=reference.actionGeometry(ref);const auto refBase=menuSurface(p,reference.palette().currentColorGroup());
  reference.hide();
  QMenu mixed;mixed.setFont(f);
  auto*first=mixed.addAction(QIcon(neutral),ref->text());
  auto*disabled=mixed.addAction(QIcon(neutral),QStringLiteral("Unavailable"));disabled->setEnabled(false);
  auto*colored=mixed.addAction(QIcon(coloured),QStringLiteral("Folder Color"));
  auto*separator=mixed.addSeparator();
  auto*shortKeys=mixed.addAction(QIcon(neutral),QStringLiteral("Copy\tCtrl+C"));
  auto*longKeys=mixed.addAction(QIcon(neutral),QStringLiteral("Cut\tCtrl+Alt+Shift+Delete"));
  auto*sub=mixed.addMenu(QIcon(neutral),QStringLiteral("Sort By"));sub->addAction(QStringLiteral("Name"));
  const auto im=snapshot(mixed);const auto r=mixed.actionGeometry(first),d=mixed.actionGeometry(disabled),c=mixed.actionGeometry(colored);
  const auto group=mixed.palette().currentColorGroup();
  const auto base=menuSurface(p,group),ink=p.color(group,QPalette::WindowText),disabledInk=p.color(QPalette::Disabled,QPalette::WindowText);
  if(r.isEmpty()||r.left()!=1||r.right()!=mixed.width()-2||r.width()<refRow.width()||
     pixel(im,r.topLeft())!=base||pixel(im,d.topLeft())!=base||pixel(im,d.bottomRight())!=base||
     pixel(im,{r.left()+14,r.center().y()})!=ink||pixel(im,{d.left()+14,d.center().y()})!=disabledInk||
     pixel(im,{c.left()+14,c.center().y()})!=QColor(190,48,12))return 1;
  // Compare the complete painted title (not a guessed rectangle size)
  // against its unconstrained one-item reference at the same font and DPI.
  for(int y=0;y<refRow.height();++y)for(int x=27;x<refRow.width()-7;++x){
   const auto a=pixel(refImage,refRow.topLeft()+QPoint(x,y)),b=pixel(im,r.topLeft()+QPoint(x,y));
   if((surfaceDistance(a,refBase)>24)!=(surfaceDistance(b,base)>24))return 2;
  }
  auto rightmostInk=[&](QAction*a){
   const auto row=mixed.actionGeometry(a);int right=-1;
   for(int y=row.top()+2;y<row.bottom()-1;++y)for(int x=row.center().x();x<row.right()-7;++x)if(pixel(im,{x,y})!=base)right=qMax(right,x);
   return right;
  };
  const int a=rightmostInk(shortKeys),b=rightmostInk(longKeys);
  if(a<r.center().x()||b<r.center().x()||qAbs(a-b)>4)return 3;
  const auto sep=mixed.actionGeometry(separator);
  const auto line=surfaceMix(base,p.color(group,QPalette::WindowText),0.14);
  // The filled logical 1px line can cover one or two *physical* rows
  // at fractional DPR; the old center-point test sampled the adjacent
  // pixel when the rasterized center rounded to a different device row.
  const qreal dpr=im.devicePixelRatio();
  const int x=qFloor((sep.center().x()+0.5)*dpr);
  int firstLine=-1,lastLine=-1,count=0,other=0;
  for(int y=qCeil((sep.top()+1)*dpr);y<qFloor(sep.bottom()*dpr);++y){
   const auto color=im.pixelColor(x,y);
   if(color==line){if(firstLine<0)firstLine=y;lastLine=y;++count;}
   else if(color!=base)++other;
  }
  if(sep.height()!=7||pixel(im,sep.topLeft())!=base||pixel(im,sep.bottomRight())!=base||other||
     count<1||count>qCeil(dpr)||lastLine-firstLine+1!=count||
     qAbs((firstLine+lastLine+1)/2.0/dpr-(sep.center().y()+0.5))>1.0){
   fprintf(stderr,"MENU_SEPARATOR dpr=%.2f height=%d count=%d other=%d first=%d last=%d center=%d bg=%s line=%s\n",
      dpr,sep.height(),count,other,firstLine,lastLine,sep.center().y(),qPrintable(base.name()),qPrintable(line.name()));
   return 6;
  }
  mixed.setActiveAction(shortKeys);auto selected=mixed.grab().toImage();
  const auto sr=mixed.actionGeometry(shortKeys);const auto selectedBg=menuSelectionSurface(p,group);
  if(selectedBg==base||pixel(selected,sr.topLeft())!=selectedBg||pixel(selected,sr.bottomRight())!=selectedBg||
     pixel(selected,d.topLeft())!=base||pixel(selected,r.topLeft())!=base)return 4;
  mixed.hide();
  // A truly constrained popup must stay within its width, rendering
  // elision rather than painting outside the available row.
  QMenu narrow;narrow.setFont(f);narrow.setMaximumWidth(130);
  narrow.addAction(QStringLiteral("A very long label that will necessarily be elided"));
  const auto narrowed=snapshot(narrow);
  if(narrow.width()>130||narrowed.isNull())return 5;
  narrow.hide();
 }
 app.setPalette(original);
 fprintf(stderr,"MENU_GEOMETRY actual popup early label, shortcut alignment, disabled/normal background, icon tint, selected row, narrow elision PASS\n");
 return 0;
}
