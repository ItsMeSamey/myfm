#pragma once
#include <QtWidgets>

// Vow-inspired, compact square switch for a real binary preference. Keep
// QCheckBox's accessibility, mnemonic, keyboard and change signals. It is
// not a replacement for menu checkmarks or ordinary file selection.
class CompactSwitch final : public QCheckBox {
    QVariantAnimation motion;
    qreal fraction=0;
    static QColor mix(QColor bg,QColor fg,qreal weight){
        return QColor::fromRgbF(bg.redF()+(fg.redF()-bg.redF())*weight,
            bg.greenF()+(fg.greenF()-bg.greenF())*weight,
            bg.blueF()+(fg.blueF()-bg.blueF())*weight);
    }
    int trackHeight()const{return qMax(16,(fontMetrics().height()*3)/4+4);}
    int trackWidth()const{return 2*trackHeight();}
    int gap()const{return qMax(6,trackHeight()/3);}
    void snap(){motion.stop();fraction=isChecked()?1.:0.;update();}
public:
    explicit CompactSwitch(const QString&text,QWidget*parent=nullptr):QCheckBox(text,parent){
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);
        motion.setEasingCurve(QEasingCurve::OutCubic);
        connect(&motion,&QVariantAnimation::valueChanged,this,[this](const QVariant&value){fraction=value.toDouble();update();});
        connect(this,&QCheckBox::toggled,this,[this](bool on){
            motion.stop();
            const int duration=style()->styleHint(QStyle::SH_Widget_Animation_Duration,nullptr,this);
            if(!isVisible()||duration<=0){snap();return;}
            motion.setDuration(qMin(145,duration));motion.setStartValue(fraction);motion.setEndValue(on?1.:0.);motion.start();
        });
    }
    QSize sizeHint()const override{return {fontMetrics().horizontalAdvance(text())+gap()+trackWidth()+4,qMax(fontMetrics().height()+6,trackHeight()+4)};}
    QSize minimumSizeHint()const override{return {trackWidth()+gap()+fontMetrics().horizontalAdvance(QStringLiteral("…"))+4,sizeHint().height()};}
    QRect trackRect()const{
        const QRect logical(qMax(1,width()-trackWidth()-2),(height()-trackHeight())/2,qMin(trackWidth(),qMax(0,width()-2)),trackHeight());
        return QStyle::visualRect(layoutDirection(),rect(),logical);
    }
protected:
    bool hitButton(const QPoint&p)const override{return rect().contains(p);}
    void hideEvent(QHideEvent*event)override{snap();QCheckBox::hideEvent(event);}
    void enterEvent(QEnterEvent*event)override{QCheckBox::enterEvent(event);update();}
    void leaveEvent(QEvent*event)override{QCheckBox::leaveEvent(event);update();}
    void paintEvent(QPaintEvent*)override{
        if(motion.state()!=QAbstractAnimation::Running)fraction=isChecked()?1.:0.;
        QStyleOptionButton option;initStyleOption(&option);
        const auto pal=option.palette;const auto group=!isEnabled()?QPalette::Disabled:pal.currentColorGroup();
        const auto window=pal.color(group,QPalette::Window),ink=pal.color(group,QPalette::WindowText),accent=pal.color(group,QPalette::Highlight);
        const auto highlighted=pal.color(group,QPalette::HighlightedText);
        QPainter p(this);const auto track=trackRect();
        if(track.isValid()){
            const auto neutral=mix(window,ink,underMouse()&&isEnabled()?.38:.27);
            p.fillRect(track,mix(neutral,accent,fraction));
            const int thumb=qMax(1,qMin(track.height()-6,track.width()-6)),travel=qMax(0,track.width()-thumb-6);
            const QRect logical(track.left()+3+qRound(travel*fraction),track.top()+3,thumb,thumb);
            p.fillRect(QStyle::visualRect(layoutDirection(),track,logical),mix(window,highlighted,fraction));
            if(hasFocus()){p.setPen(accent);p.drawRect(track.adjusted(-1,-1,1,1));}
        }
        const QRect logicalLabel(0,0,qMax(0,width()-trackWidth()-gap()-2),height());
        const auto label=QStyle::visualRect(layoutDirection(),rect(),logicalLabel);
        p.setPen(ink);p.drawText(label,int(QStyle::visualAlignment(layoutDirection(),Qt::AlignLeft|Qt::AlignVCenter))|Qt::TextShowMnemonic,fontMetrics().elidedText(text(),Qt::ElideRight,label.width()));
    }
};
