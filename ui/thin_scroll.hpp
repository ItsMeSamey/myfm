#pragma once
#include <QtWidgets>
#include <cmath>

// App-owned scrollbars only. The native QScrollBar continues to own its
// value, accessibility, mouse/keyboard, page repeat and wheel handling.
// One constant logical extent; hover/drag only change the thumb color.
class ThinScrollStyle final:public QProxyStyle{
 QPalette::ColorRole trackRole_;
 struct Colors{QColor track,low,high;};
 mutable qint64 colorKey_=-1;mutable int colorGroup_=-1,colorState_=-1;mutable Colors cached_;
 static double luminance(QColor c){const auto linear=[](double v){return v<=.04045?v/12.92:std::pow((v+.055)/1.055,2.4);};return .2126*linear(c.redF())+.7152*linear(c.greenF())+.0722*linear(c.blueF());}
 static double contrast(QColor a,QColor b){double x=luminance(a),y=luminance(b);return (qMax(x,y)+.05)/(qMin(x,y)+.05);}
 Colors colors(const QPalette&palette,QPalette::ColorGroup group,bool hot,bool enabled)const{
  const int state=int(hot)+2*int(enabled);if(colorKey_==palette.cacheKey()&&colorGroup_==int(group)&&colorState_==state)return cached_;
  colorKey_=palette.cacheKey();colorGroup_=int(group);colorState_=state;
  const auto color=[&](QPalette::ColorRole role){return palette.color(group,role);};
  auto track=color(trackRole_),low=color(hot?QPalette::Highlight:QPalette::Mid),high=color(QPalette::Midlight);
  // Some Breeze variants intentionally assign Mid/Midlight nearly the
  // same color as Base. Keep readable semantic native colors, otherwise
  // derive just the missing contrast from the existing palette foreground.
  auto fg=color(QPalette::Text);for(auto role:{QPalette::WindowText,QPalette::HighlightedText})if(contrast(color(role),track)>contrast(fg,track))fg=color(role);
  if(contrast(low,track)<3.){const auto native=low;for(int i=1;i<=8;++i){low=mix(native,fg,i,8);if(contrast(low,track)>=3.)break;}}
  if(hot||contrast(high,track)<3.||qAbs(qGray(high.rgb())-qGray(low.rgb()))<8)high=mix(low,fg,1,4);
  if(!enabled){low=mix(low,track,1,2);high=mix(high,track,1,2);}
  return cached_={track,low,high};
 }
 bool eventFilter(QObject*object,QEvent*event)override{
  if(object==parent()&&(event->type()==QEvent::PaletteChange||event->type()==QEvent::ApplicationPaletteChange||event->type()==QEvent::ThemeChange))if(auto*area=qobject_cast<QAbstractScrollArea*>(object)){
   colorKey_=-1;area->verticalScrollBar()->update();area->horizontalScrollBar()->update();
  }return QProxyStyle::eventFilter(object,event);
 }
 static QColor mix(QColor a,QColor b,int n,int d){return QColor((a.red()*(d-n)+b.red()*n)/d,(a.green()*(d-n)+b.green()*n)/d,(a.blue()*(d-n)+b.blue()*n)/d);}
 static QRect along(const QStyleOptionSlider&s,int start,int length){
  if(length<=0)return {};
  const auto r=s.rect;
  const auto logical=s.orientation==Qt::Horizontal?QRect(r.x()+start,r.y(),length,r.height()):QRect(r.x(),r.y()+start,r.width(),length);
  return visualRect(s.direction,r,logical);
 }
public:
 static constexpr int extent=6;
 explicit ThinScrollStyle(QPalette::ColorRole trackRole=QPalette::Base):trackRole_(trackRole){}
 static void install(QAbstractScrollArea*area,QPalette::ColorRole trackRole=QPalette::Base){
  auto*style=new ThinScrollStyle(trackRole);style->setParent(area);area->installEventFilter(style);
  for(auto*bar:{area->verticalScrollBar(),area->horizontalScrollBar()}){bar->setStyle(style);bar->setAttribute(Qt::WA_Hover);bar->updateGeometry();}
 }
 int pixelMetric(PixelMetric m,const QStyleOption*o=nullptr,const QWidget*w=nullptr)const override{
  if(m==PM_ScrollBarExtent)return extent;
  if(m==PM_ScrollBarSliderMin)return 20;
  return QProxyStyle::pixelMetric(m,o,w);
 }
 int styleHint(StyleHint h,const QStyleOption*o=nullptr,const QWidget*w=nullptr,QStyleHintReturn*r=nullptr)const override{
  if(h==SH_ScrollBar_Transient)return 0; // stable layout, no hover resizing
  return QProxyStyle::styleHint(h,o,w,r);
 }
 QSize sizeFromContents(ContentsType type,const QStyleOption*o,const QSize&s,const QWidget*w=nullptr)const override{
  auto result=QProxyStyle::sizeFromContents(type,o,s,w);
  if(type==CT_ScrollBar){const auto*slider=qstyleoption_cast<const QStyleOptionSlider*>(o);const auto*bar=qobject_cast<const QScrollBar*>(w);
   const auto horizontal=slider?slider->orientation==Qt::Horizontal:bar&&bar->orientation()==Qt::Horizontal;
   if(horizontal)result.setHeight(extent);else result.setWidth(extent);
  }return result;
 }
 QRect subControlRect(ComplexControl c,const QStyleOptionComplex*o,SubControl sc,const QWidget*w=nullptr)const override{
  const auto*s=qstyleoption_cast<const QStyleOptionSlider*>(o);if(c!=CC_ScrollBar||!s)return QProxyStyle::subControlRect(c,o,sc,w);
  const int length=qMax(0,s->orientation==Qt::Horizontal?s->rect.width():s->rect.height());if(!length)return {};
  if(sc==SC_ScrollBarGroove)return s->rect;
  const qint64 range=qMax(qint64(0),qint64(s->maximum)-s->minimum),page=qMax(0,s->pageStep);
  const int thumb=range?qBound(qMin(20,length),int(page*length/(range+page)),length):length;
  const int start=sliderPositionFromValue(s->minimum,s->maximum,s->sliderPosition,length-thumb,s->upsideDown);
  if(sc==SC_ScrollBarSlider)return along(*s,start,thumb);
  if(sc==SC_ScrollBarSubPage)return s->upsideDown?along(*s,start+thumb,length-start-thumb):along(*s,0,start);
  if(sc==SC_ScrollBarAddPage)return s->upsideDown?along(*s,0,start):along(*s,start+thumb,length-start-thumb);
  return {}; // no invisible arrow-button hit regions
 }
 SubControl hitTestComplexControl(ComplexControl c,const QStyleOptionComplex*o,const QPoint&p,const QWidget*w=nullptr)const override{
  if(c!=CC_ScrollBar||!qstyleoption_cast<const QStyleOptionSlider*>(o))return QProxyStyle::hitTestComplexControl(c,o,p,w);
  for(auto sc:{SC_ScrollBarSlider,SC_ScrollBarSubPage,SC_ScrollBarAddPage})if(subControlRect(c,o,sc,w).contains(p))return sc;
  return SC_None;
 }
 void drawComplexControl(ComplexControl c,const QStyleOptionComplex*o,QPainter*p,const QWidget*w=nullptr)const override{
  const auto*s=qstyleoption_cast<const QStyleOptionSlider*>(o);if(c!=CC_ScrollBar||!s){QProxyStyle::drawComplexControl(c,o,p,w);return;}
  const auto*area=qobject_cast<const QAbstractScrollArea*>(parent());const auto&palette=area?area->palette():s->palette;
  const bool hot=(s->state&(State_MouseOver|State_Sunken))&&(s->activeSubControls&SC_ScrollBarSlider);
  const auto shade=colors(palette,s->palette.currentColorGroup(),hot,s->state&State_Enabled);p->fillRect(s->rect,shade.track);
  if(s->maximum<=s->minimum||!(s->subControls&SC_ScrollBarSlider))return;
  const auto thumb=subControlRect(c,o,SC_ScrollBarSlider,w);if(thumb.isEmpty())return;
  const auto low=shade.low,high=shade.high;
  // Six simple cross-axis bands give the slight gloss without allocating
  // a gradient/stops or retaining raster assets on every scroll event.
  const bool vertical=s->orientation==Qt::Vertical;const int width=vertical?thumb.width():thumb.height();
  for(int i=0;i<width;++i){const auto color=mix(high,low,i,qMax(1,width-1));p->fillRect(vertical?QRect(thumb.x()+i,thumb.y(),1,thumb.height()):QRect(thumb.x(),thumb.y()+i,thumb.width(),1),color);}
 }
};
