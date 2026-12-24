#pragma once
#include <algorithm>

// Logical Qt UI metrics. Device pixel ratio is deliberately not an input:
// Qt scales the vector icon and layout to physical pixels itself. Desktop
// font and style metrics may change independently of DPR.
struct ChromeMetrics{
 int sideIcon,sidePad,textGap,sideRow,usageRow,headingFirst,headingOther;
 int ejectIcon,ejectHit,barHeight,barGap;
 int toolbarIcon,toolbarHeight;
 int tabIcon,tabClose,tabHeight;
 friend constexpr bool operator==(const ChromeMetrics&,const ChromeMetrics&)=default;
 static constexpr ChromeMetrics from(int small,int tool,int sideFont,int toolFont){
  small=std::max(1,small);tool=std::max(small,tool);
  sideFont=std::max(1,sideFont);toolFont=std::max(1,toolFont);
  const int pad=std::max(2,(small+3)/5);
  const int toolPad=std::max(3,small/4);
  // Places symbols should be just larger than native small icons, not
  // toolbar-sized. Accessibility fonts still raise the logical icon size.
  const int places=std::max((small*5+2)/4,sideFont+std::max(1,pad/2));
  const int toolbar=std::max(tool,toolFont+toolPad);
  const int row=std::max(places,sideFont)+2*pad;
  const int bar=std::max(2,small/5),gap=std::max(2,pad/2);
  const int heading=std::max(places+3,sideFont+2*pad);
  const int eject=std::max(small,places-pad);
  const int tabIcon=std::max(small,toolFont-2);
  const int close=std::max(tabIcon+2,toolFont+3);
  const int tabHeight=std::max(close+6,toolFont+10);
  return {places,pad,pad+1,row,std::max(row,sideFont+bar+gap+2*pad),heading,heading+pad+1,
          eject,eject+2*pad,bar,gap,toolbar,
          std::max(toolbar+2*(toolPad+2),toolFont+2*(toolPad+3)),tabIcon,close,tabHeight};
 }
 constexpr int labelStart()const{return sidePad+sideIcon+textGap;}
 constexpr int labelWidth(int width,bool ejectable)const{
  return std::max(0,width-labelStart()-sidePad-(ejectable?ejectHit:0));
 }
};
constexpr auto chromeNormal=ChromeMetrics::from(16,22,16,16);
static_assert(chromeNormal.sideIcon==20&&chromeNormal.sideRow==26);
static_assert(chromeNormal.toolbarIcon==22&&chromeNormal.toolbarHeight==34);
static_assert(chromeNormal.tabHeight>=chromeNormal.tabClose+6);
static_assert(chromeNormal.labelWidth(110,true)>0);
static_assert(chromeNormal.labelWidth(110,true)<chromeNormal.labelWidth(110,false));
static_assert(chromeNormal.labelWidth(1,true)==0);
constexpr auto chromeLarge=ChromeMetrics::from(16,22,28,28);
static_assert(chromeLarge.sideIcon>=28&&chromeLarge.sideRow>=chromeLarge.sideIcon+2*chromeLarge.sidePad);
static_assert(chromeLarge.toolbarIcon>=28&&chromeLarge.toolbarHeight>chromeLarge.toolbarIcon);
static_assert(chromeLarge.tabHeight>chromeNormal.tabHeight&&chromeLarge.tabClose>chromeNormal.tabClose);
constexpr auto chromeScaledStyle=ChromeMetrics::from(20,28,20,20);
static_assert(chromeScaledStyle.sideIcon==25&&chromeScaledStyle.sideRow==33);
static_assert(chromeScaledStyle.toolbarIcon==28&&chromeScaledStyle.toolbarHeight==42);
