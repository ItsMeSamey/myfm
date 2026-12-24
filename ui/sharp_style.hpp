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
 static int shortcutWidth(const QStyleOptionMenuItem&m,const QFontMetrics&fm){return qMax(qCeil(m.reservedShortcutWidth*fontScale),fm.horizontalAdvance(shortcut(m)));}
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
  if(menu(o,w)&&hint==SH_Menu_Mask)return 0;
  return QProxyStyle::styleHint(hint,o,w,ret);
 }
 QSize sizeFromContents(ContentsType type,const QStyleOption*o,const QSize&s,const QWidget*w=nullptr)const override{
  if(type==CT_MenuItem)if(const auto*m=qstyleoption_cast<const QStyleOptionMenuItem*>(o)){
   if(m->menuItemType==QStyleOptionMenuItem::Separator)return QSize(1,7);
   if(m->menuItemType==QStyleOptionMenuItem::Normal||m->menuItemType==QStyleOptionMenuItem::DefaultItem||m->menuItemType==QStyleOptionMenuItem::SubMenu){
    const QFontMetrics fm(itemFont(*m));const int title=fm.size(Qt::TextShowMnemonic,label(*m)).width();
    const int keys=shortcutWidth(*m,fm);
    return QSize(2*pad+checkSpace(*m)+iconSpace(*m)+title+(keys?12+keys:0)+arrowWidth,qMax(24,fm.height()+8));
   }
  }
  return QProxyStyle::sizeFromContents(type,o,s,w);
 }
 void drawPrimitive(PrimitiveElement element,const QStyleOption*o,QPainter*p,const QWidget*w=nullptr)const override{
  if(o&&menu(o,w)){if(element==PE_PanelMenu){p->fillRect(o->rect,background(o->palette));outline(p,o->rect,o->palette);return;}if(element==PE_FrameMenu){outline(p,o->rect,o->palette);return;}}
  QProxyStyle::drawPrimitive(element,o,p,w);
 }
 void drawControl(ControlElement element,const QStyleOption*o,QPainter*p,const QWidget*w=nullptr)const override{
  if(o&&element==CE_MenuEmptyArea&&menu(o,w)){p->fillRect(o->rect,background(o->palette));return;}
  if(element!=CE_MenuItem){QProxyStyle::drawControl(element,o,p,w);return;}
  auto*m=qstyleoption_cast<const QStyleOptionMenuItem*>(o);if(!m){QProxyStyle::drawControl(element,o,p,w);return;}
  const auto r=m->rect;const bool enabled=m->state&State_Enabled,selected=enabled&&(m->state&State_Selected);
  p->save();p->fillRect(r,selected?m->palette.color(QPalette::Highlight):background(m->palette));
  if(m->menuItemType==QStyleOptionMenuItem::Separator){auto line=m->palette.color(QPalette::Mid);line.setAlpha(120);p->setPen(line);p->drawLine(r.left()+pad,r.center().y(),r.right()-pad,r.center().y());p->restore();return;}
  if(m->menuItemType!=QStyleOptionMenuItem::Normal&&m->menuItemType!=QStyleOptionMenuItem::DefaultItem&&m->menuItemType!=QStyleOptionMenuItem::SubMenu){p->restore();QProxyStyle::drawControl(element,o,p,w);return;}
  const auto group=enabled?QPalette::Active:QPalette::Disabled;
  const auto fg=m->palette.color(group,selected?QPalette::HighlightedText:QPalette::WindowText);
  const auto vr=[&](QRect a){return visualRect(m->direction,r,a);};
  const int check=checkSpace(*m),icons=iconSpace(*m),cy=r.center().y(),left=r.left()+pad;
  if(m->checkType!=QStyleOptionMenuItem::NotCheckable){
   QRect box=vr(QRect(left,cy-5,11,11));p->setPen(fg);p->setBrush(Qt::NoBrush);p->drawRect(box.adjusted(0,0,-1,-1));
   if(m->checked){if(m->checkType==QStyleOptionMenuItem::Exclusive)p->fillRect(box.adjusted(3,3,-3,-3),fg);
    else{QPen pen(fg,1.5,Qt::SolidLine,Qt::SquareCap);p->setPen(pen);p->drawLine(box.left()+2,box.top()+5,box.left()+4,box.top()+7);p->drawLine(box.left()+4,box.top()+7,box.right()-1,box.top()+2);}}
  }
  if(!m->icon.isNull()){auto ir=vr(QRect(left+check,cy-iconSize/2,iconSize,iconSize));m->icon.paint(p,ir,Qt::AlignCenter,enabled?(selected?QIcon::Selected:QIcon::Normal):QIcon::Disabled,m->checked?QIcon::On:QIcon::Off);}
  const auto f=itemFont(*m);p->setFont(f);p->setPen(fg);
  const auto keys=shortcut(*m);const int keyWidth=shortcutWidth(*m,QFontMetrics(f));const int right=r.right()-pad-arrowWidth;
  auto titleRect=vr(QRect(left+check+icons,r.top(),qMax(0,right-(left+check+icons)-(keyWidth?keyWidth+12:0)+1),r.height()));
  const int mnemonic=styleHint(SH_UnderlineShortcut,m,w)?Qt::TextShowMnemonic:Qt::TextHideMnemonic;
  p->drawText(titleRect,int(Qt::AlignLeading|Qt::AlignVCenter)|mnemonic,label(*m));
  if(!keys.isEmpty()){auto k=vr(QRect(right-keyWidth+1,r.top(),keyWidth,r.height()));p->drawText(k,Qt::AlignTrailing|Qt::AlignVCenter,keys);}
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
