#pragma once
#include <QtWidgets>
#include <QtMath>

// KDE/Qt distinguish View (Base), Window and Button surfaces. Keep those
// native roles when they are visibly distinct; some platform palettes map
// all three to one color. In that case derive modest separation from the
// same palette's foreground, in either light or dark mode.
static QColor surfaceMix(QColor base,QColor ink,qreal strength){
 return QColor(qRound(base.red()+(ink.red()-base.red())*strength),
  qRound(base.green()+(ink.green()-base.green())*strength),
  qRound(base.blue()+(ink.blue()-base.blue())*strength),base.alpha());
}
static int surfaceDistance(QColor a,QColor b){
 return qMax(qAbs(a.red()-b.red()),qMax(qAbs(a.green()-b.green()),qAbs(a.blue()-b.blue())));
}
static QColor placesSurface(const QPalette&p,QPalette::ColorGroup group){
 const auto view=p.color(group,QPalette::Base),window=p.color(group,QPalette::Window);
 if(surfaceDistance(view,window)>=10)return window;
 return surfaceMix(view,p.color(group,QPalette::WindowText),0.075);
}
static QColor navigationSurface(const QPalette&p,QPalette::ColorGroup group){
 const auto view=p.color(group,QPalette::Base),side=placesSurface(p,group),button=p.color(group,QPalette::Button);
 if(surfaceDistance(button,side)>=8&&surfaceDistance(button,view)>=8)return button;
 return surfaceMix(side,p.color(group,QPalette::WindowText),0.075);
}
static QColor menuSurface(const QPalette&p,QPalette::ColorGroup group){
 return navigationSurface(p,group);
}
static QColor menuSelectionSurface(const QPalette&p,QPalette::ColorGroup group){
 return surfaceMix(menuSurface(p,group),p.color(group,QPalette::Highlight),0.32);
}

// Retain the platform style for dialogs and controls. Menus reuse the
// navigation surface, with one quiet outline and borderless item highlights.
// QMenu still handles actions,
// keyboard navigation, shortcut display, placement and real submenus.
class SharpMenuStyle final:public QProxyStyle{
 static constexpr int pad=7,iconSize=16,iconGap=4,arrowWidth=12,checkWidth=15;
 static bool menu(const QStyleOption*o,const QWidget*w){return qobject_cast<const QMenu*>(w)||qstyleoption_cast<const QStyleOptionMenuItem*>(o);}
 static int checkSpace(const QStyleOptionMenuItem&m){return m.menuHasCheckableItems?checkWidth:0;}
 static int iconSpace(const QStyleOptionMenuItem&m){return m.maxIconWidth>0||!m.icon.isNull()?iconSize+iconGap:0;}
 static QString label(const QStyleOptionMenuItem&m){return m.text.section('\t',0,0);}
 static QString shortcut(const QStyleOptionMenuItem&m){const auto tab=m.text.indexOf('\t');return tab<0?QString():m.text.mid(tab+1);}
 static constexpr qreal fontScale=1.08;
 static QFont itemFont(const QStyleOptionMenuItem&m){auto f=m.font;if(f.pointSizeF()>0)f.setPointSizeF(f.pointSizeF()*fontScale);else if(f.pixelSize()>0)f.setPixelSize(qCeil(f.pixelSize()*fontScale));if(m.menuItemType==QStyleOptionMenuItem::DefaultItem)f.setBold(true);return f;}
 // Qt reserves the maximum shortcut width itself, *after* its per-action
 // sizeFromContents pass. Keep shortcut text at the menu font and account
 // for only the extra gap in sizing. Paint uses the same widget/device font.
 struct Columns{int arrows=0,shortcut=0;};
 static QFont keysFont(const QStyleOptionMenuItem&m,const QWidget*w){return w?w->font():m.font;}
 static Columns columns(const QStyleOptionMenuItem&m,const QWidget*w,bool measuring){
  Columns c;const QFontMetrics fm(keysFont(m,w),w);
  c.shortcut=qMax(m.reservedShortcutWidth,fm.horizontalAdvance(shortcut(m)));
  if(m.menuItemType==QStyleOptionMenuItem::SubMenu)c.arrows=arrowWidth;
  if(const auto*menu=qobject_cast<const QMenu*>(w)){
   for(const auto*a:menu->actions()){
    if(!a->isVisible()||a->isSeparator())continue;
    if(a->menu())c.arrows=arrowWidth;
    // In paint Qt has already populated the final global shortcut width.
    if(!measuring){if(c.arrows)break;continue;}
    const QString text=a->text();
    const auto tab=text.indexOf('\t');
    const auto keys=tab>=0?text.mid(tab+1):a->isShortcutVisibleInContextMenu()?a->shortcut().toString(QKeySequence::NativeText):QString();
    c.shortcut=qMax(c.shortcut,fm.horizontalAdvance(keys));
   }
  }
  return c;
 }
 static constexpr int keyGap=12;
 static int titleWidth(const QStyleOptionMenuItem&m,const QWidget*w){
  const QFontMetrics fm(itemFont(m),w);
  return fm.size(Qt::TextSingleLine|Qt::TextShowMnemonic,label(m)).width()+2;
 }
 static QRect availableRow(const QStyleOptionMenuItem&m,const QWidget*w){
  return w?m.rect.intersected(w->rect().adjusted(1,0,-1,0)):m.rect;
 }
 static QPalette::ColorGroup menuGroup(const QPalette&p,const QWidget*w){
  // Qt explicitly marks each disabled action's option palette Disabled.
  // All rows must share the actual popup's background, not their action's
  // foreground group; disabled rows differ only in ink.
  return w?w->palette().currentColorGroup():p.currentColorGroup();
 }
 static QColor foreground(const QPalette&p,QPalette::ColorGroup popupGroup,bool enabled){
  const auto group=enabled?popupGroup:QPalette::Disabled;
  // The selection is a subtle tint, not a fully saturated Highlight brush.
  // WindowText remains the natural foreground on this related surface.
  return p.color(group,QPalette::WindowText);
 }
 static void paintIcon(QPainter*p,const QIcon&icon,const QRect&r,const QColor&fg,bool enabled,bool checked){
  const auto dpr=p->device()->devicePixelRatioF();
  const auto state=checked?QIcon::On:QIcon::Off;
  const auto mode=enabled?QIcon::Normal:QIcon::Disabled;
  const auto key=QStringLiteral("myfm-menu-icon/%1/%2/%3/%4/%5").arg(icon.cacheKey()).arg(fg.rgba()).arg(dpr).arg(int(mode)).arg(int(state));
  QPixmap pix;
  if(!QPixmapCache::find(key,&pix)){
   pix=icon.pixmap(r.size(),dpr,QIcon::Normal,state);
   // The selected icon theme can contain hard-coded dark/light SVG ink.
   // Recolor only monochrome neutral artwork; preserve multicolour and
   // semantic coloured folder assets. Cache this tiny raster by state+DPR.
   const auto im=pix.toImage().convertToFormat(QImage::Format_ARGB32);
   QColor sample;bool neutral=true;
   for(int y=0;y<im.height()&&neutral;++y){
    const auto*line=reinterpret_cast<const QRgb*>(im.constScanLine(y));
    for(int x=0;x<im.width();++x){const QRgb px=line[x];if(qAlpha(px)<96)continue;
     const auto color=QColor::fromRgb(px);
     if(qMax(color.red(),qMax(color.green(),color.blue()))-qMin(color.red(),qMin(color.green(),color.blue()))>32||
        (sample.isValid()&&surfaceDistance(sample,color)>24)){neutral=false;break;}
     sample=color;
    }
   }
   if(neutral&&sample.isValid()){
    QPainter tint(&pix);tint.setCompositionMode(QPainter::CompositionMode_SourceIn);
    tint.fillRect(QRectF(QPointF(),pix.deviceIndependentSize()),fg);
   }
   else if(!enabled)pix=icon.pixmap(r.size(),dpr,QIcon::Disabled,state);
   if(!pix.isNull())QPixmapCache::insert(key,pix);
  }
  const auto size=pix.deviceIndependentSize();
  p->drawPixmap(QPointF(r.x()+(r.width()-size.width())/2,r.y()+(r.height()-size.height())/2),pix);
 }
 static QColor background(const QPalette&p){return menuSurface(qApp->palette(),p.currentColorGroup());}
 static void outline(QPainter*p,const QRect&r,const QPalette&palette){
  if(r.isEmpty())return;
  const auto bg=background(palette),ink=qApp->palette().color(palette.currentColorGroup(),QPalette::WindowText);
  const auto color=surfaceMix(bg,ink,0.16);
  p->fillRect(r.left(),r.top(),r.width(),1,color);p->fillRect(r.left(),r.bottom(),r.width(),1,color);
  p->fillRect(r.left(),r.top(),1,r.height(),color);p->fillRect(r.right(),r.top(),1,r.height(),color);
 }
public:
 using QProxyStyle::QProxyStyle;
 int pixelMetric(PixelMetric metric,const QStyleOption*o=nullptr,const QWidget*w=nullptr)const override{
  if(menu(o,w)){if(metric==PM_MenuPanelWidth)return 1;if(metric==PM_MenuHMargin||metric==PM_MenuVMargin)return 0;if(metric==PM_SmallIconSize)return iconSize;}
  return QProxyStyle::pixelMetric(metric,o,w);
 }
 int styleHint(StyleHint hint,const QStyleOption*o=nullptr,const QWidget*w=nullptr,QStyleHintReturn*ret=nullptr)const override{
  // The native tip label uses a flat panel; no platform rounded mask.
  if(hint==SH_ToolTip_Mask)return 0;
  if(menu(o,w)&&hint==SH_Menu_Mask)return 0;
  if(menu(o,w)&&hint==SH_Menu_Scrollable)return 1;
  return QProxyStyle::styleHint(hint,o,w,ret);
 }
 QSize sizeFromContents(ContentsType type,const QStyleOption*o,const QSize&s,const QWidget*w=nullptr)const override{
  if(type==CT_MenuItem)if(const auto*m=qstyleoption_cast<const QStyleOptionMenuItem*>(o)){
   if(m->menuItemType==QStyleOptionMenuItem::Separator)return QSize(1,7);
   if(m->menuItemType==QStyleOptionMenuItem::Normal||m->menuItemType==QStyleOptionMenuItem::DefaultItem||m->menuItemType==QStyleOptionMenuItem::SubMenu){
    const QFontMetrics fm(itemFont(*m),w);const auto c=columns(*m,w,true);
    int width=2*pad+checkSpace(*m)+iconSpace(*m)+titleWidth(*m,w)+(c.shortcut?keyGap:0)+c.arrows;
    // The native popup can be constrained by a tiny output, but must not
    // arbitrarily inherit the file pane/window width. Qt adds shortcut
    // width to the final column, so subtract its reservation from the cap.
    if(w&&w->screen()){
     const int screenWidth=w->screen()->availableGeometry().width()-2*pixelMetric(PM_MenuDesktopFrameWidth,o,w)-2;
     width=qMin(width,qMax(1,qMin(screenWidth,w->maximumWidth()-2)-c.shortcut));
    }
    return QSize(qMax(1,width),qMax(24,fm.height()+8));
   }
  }
  return QProxyStyle::sizeFromContents(type,o,s,w);
 }
 void drawPrimitive(PrimitiveElement element,const QStyleOption*o,QPainter*p,const QWidget*w=nullptr)const override{
  if(o&&element==PE_PanelTipLabel){
   // Do not style QToolTip through global QSS palette(window): Qt resolves
   // that brush against the application palette and assigns it to QTipLabel
   // even when its dedicated ToolTipBase palette is already correct.
   const auto native=qApp->palette();const auto bg=menuSurface(native,QPalette::Active);
   const auto edge=surfaceMix(bg,native.color(QPalette::Active,QPalette::WindowText),.16);
   const auto r=o->rect;
   p->save();p->fillRect(r,bg);p->setPen(edge);p->setBrush(Qt::NoBrush);
   if(!r.isEmpty())p->drawRect(r.adjusted(0,0,-1,-1));p->restore();return;
  }
  if(o&&menu(o,w)){if(element==PE_PanelMenu){p->fillRect(o->rect,background(o->palette));outline(p,o->rect,o->palette);return;}if(element==PE_FrameMenu){outline(p,o->rect,o->palette);return;}}
  QProxyStyle::drawPrimitive(element,o,p,w);
 }
 void drawControl(ControlElement element,const QStyleOption*o,QPainter*p,const QWidget*w=nullptr)const override{
  if(o&&element==CE_MenuEmptyArea&&menu(o,w)){p->fillRect(o->rect,background(o->palette));return;}
  if(element!=CE_MenuItem){QProxyStyle::drawControl(element,o,p,w);return;}
  auto*m=qstyleoption_cast<const QStyleOptionMenuItem*>(o);if(!m){QProxyStyle::drawControl(element,o,p,w);return;}
  const auto r=availableRow(*m,w);const bool enabled=m->state&State_Enabled,selected=enabled&&(m->state&State_Selected);
  if(r.isEmpty())return;
  const auto group=menuGroup(m->palette,w);
  p->save();p->setClipRect(r,Qt::IntersectClip);p->fillRect(r,selected?menuSelectionSurface(qApp->palette(),group):menuSurface(qApp->palette(),group));
  if(m->menuItemType==QStyleOptionMenuItem::Separator){const auto line=surfaceMix(menuSurface(qApp->palette(),group),qApp->palette().color(group,QPalette::WindowText),0.14);p->fillRect(QRect(r.left()+pad,r.center().y(),qMax(0,r.width()-2*pad),1),line);p->restore();return;}
  if(m->menuItemType!=QStyleOptionMenuItem::Normal&&m->menuItemType!=QStyleOptionMenuItem::DefaultItem&&m->menuItemType!=QStyleOptionMenuItem::SubMenu){p->restore();QProxyStyle::drawControl(element,o,p,w);return;}
  const auto fg=foreground(m->palette,group,enabled);
  const auto vr=[&](QRect a){return visualRect(m->direction,r,a);};
  const int check=checkSpace(*m),icons=iconSpace(*m),cy=r.center().y(),left=r.left()+pad;
  if(m->checkType!=QStyleOptionMenuItem::NotCheckable){
   QRect box=vr(QRect(left,cy-5,11,11));p->setPen(fg);p->setBrush(Qt::NoBrush);p->drawRect(box.adjusted(0,0,-1,-1));
   if(m->checked){if(m->checkType==QStyleOptionMenuItem::Exclusive)p->fillRect(box.adjusted(3,3,-3,-3),fg);
    else{QPen pen(fg,1.5,Qt::SolidLine,Qt::SquareCap);p->setPen(pen);p->drawLine(box.left()+2,box.top()+5,box.left()+4,box.top()+7);p->drawLine(box.left()+4,box.top()+7,box.right()-1,box.top()+2);}}
  }
  if(!m->icon.isNull()){auto ir=vr(QRect(left+check,cy-iconSize/2,iconSize,iconSize));paintIcon(p,m->icon,ir,fg,enabled,m->checked);}
  const auto f=itemFont(*m);p->setFont(f);p->setPen(fg);
  const auto keys=shortcut(*m);const auto c=columns(*m,w,false);
  const int right=r.right()-pad-c.arrows,leading=left+check+icons;
  const int available=qMax(0,right-leading+1);
  const int keyWidth=keys.isEmpty()?0:qMin(c.shortcut,qMax(0,available-keyGap-20));
  const int titleRoom=qMax(0,available-(keyWidth?keyWidth+keyGap:0));
  const auto titleRect=vr(QRect(leading,r.top(),titleRoom,r.height()));
  const int mnemonic=styleHint(SH_UnderlineShortcut,m,w)?Qt::TextShowMnemonic:Qt::TextHideMnemonic;
  const QFontMetrics fm(f,w);const bool rtl=m->direction==Qt::RightToLeft;
  p->drawText(titleRect,int(Qt::AlignAbsolute|(rtl?Qt::AlignRight:Qt::AlignLeft)|Qt::AlignVCenter|Qt::TextSingleLine)|mnemonic,
    fm.elidedText(label(*m),Qt::ElideRight,titleRoom,mnemonic));
  if(keyWidth){const auto k=vr(QRect(right-keyWidth+1,r.top(),keyWidth,r.height()));const auto kf=keysFont(*m,w);p->setFont(kf);
   p->drawText(k,Qt::AlignAbsolute|(rtl?Qt::AlignLeft:Qt::AlignRight)|Qt::AlignVCenter|Qt::TextSingleLine,QFontMetrics(kf,w).elidedText(keys,Qt::ElideLeft,keyWidth));}
  if(m->menuItemType==QStyleOptionMenuItem::SubMenu){const auto a=vr(QRect(r.right()-pad-arrowWidth+1,cy-4,arrowWidth,8));const int sign=m->direction==Qt::RightToLeft?-1:1;const int x=a.center().x();p->setPen(QPen(fg,1.2));p->drawLine(x-2*sign,cy-4,x+2*sign,cy);p->drawLine(x+2*sign,cy,x-2*sign,cy+4);}
  p->restore();
 }
};

// All selected/hovered item content is still drawn by the native style.
// Paint only the highlight ourselves; strip the native rounded focus ring
// and selected panel so all cells share exact, contiguous square edges.
static void drawSharpItem(QPainter*p,QStyleOptionViewItem opt,const QStyle*style,const QWidget*w){
 const bool selected=opt.state&QStyle::State_Selected,hover=opt.state&QStyle::State_MouseOver,focus=opt.state&QStyle::State_HasFocus;
 if(selected||hover||focus){
  auto fill=opt.palette.color(QPalette::Highlight);if(!selected)fill.setAlpha(focus?65:38);
  p->fillRect(opt.rect,fill);
  if(selected){const auto fg=opt.palette.color(QPalette::HighlightedText);opt.palette.setColor(QPalette::Text,fg);opt.palette.setColor(QPalette::WindowText,fg);}
  opt.state&=~(QStyle::State_Selected|QStyle::State_MouseOver|QStyle::State_HasFocus);
  opt.features&=~QStyleOptionViewItem::Alternate;
  opt.backgroundBrush=Qt::NoBrush;
 }
 style->drawControl(QStyle::CE_ItemViewItem,&opt,p,w);
}
