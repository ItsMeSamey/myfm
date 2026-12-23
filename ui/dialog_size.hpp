#pragma once
#include <QtWidgets>

// Content-driven initial size for app-owned transient dialogs. The parent
// is the actual window, not an output: no compositor geometry workarounds,
// fixed screen sizes or permanent resize restrictions. Font-based preferences
// scale with the user's UI font; small parents reduce the initial footprint.
inline QSize dialogInitialBound(const QDialog*dialog,const QWidget*parent){
 const auto minimum=dialog->minimumSizeHint().expandedTo(dialog->minimumSize());
 const auto area=parent?parent->contentsRect().size():dialog->sizeHint();
 return QSize(qMax(1,area.width()*4/5),qMax(1,area.height()*4/5)).expandedTo(minimum);
}
inline void fitNaturalDialog(QDialog*dialog,QWidget*parent,int columns=0,int lines=0){
 if(dialog->layout())dialog->layout()->activate();const QFontMetrics fm(dialog->font());const auto minimum=dialog->minimumSizeHint().expandedTo(dialog->minimumSize());
 auto desired=dialog->sizeHint().expandedTo(QSize(columns*fm.averageCharWidth(),lines*fm.lineSpacing()));
 dialog->resize(desired.boundedTo(dialogInitialBound(dialog,parent)).expandedTo(minimum));
}
// A full path must not force the minimum width of a resizable search dialog.
class ElidedScope final:public QLabel{
public:
 explicit ElidedScope(QString text,QWidget*parent=nullptr):QLabel(parent),full(std::move(text)){setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);setMinimumWidth(0);setTextFormat(Qt::PlainText);updateText();}
protected:void resizeEvent(QResizeEvent*e)override{QLabel::resizeEvent(e);updateText();}
private:QString full;void updateText(){const auto shown=fontMetrics().elidedText(full,Qt::ElideMiddle,qMax(1,contentsRect().width()));if(text()!=shown)setText(shown);setToolTip(shown==full?QString():full);}
};
