#pragma once
#include <QtWidgets>

// QTreeView supports native extended drag selection but (unlike QListView)
// has no selectionRectVisible property. Paint only the selection gesture's
// area, without replacing Qt's selection model, drag, or autoscroll handling.
class SelectionBandTree final : public QTreeView {
    QPoint anchor, cursor;
    QRect band;
    bool tracking=false, moved=false;
    QPoint contentOffset() const {return {horizontalOffset(),verticalOffset()};}
    void updateBand(){
        const auto old=band;
        band=tracking&&moved&&state()==DragSelectingState
            ?QRect(anchor-contentOffset(),cursor).normalized().intersected(viewport()->rect())
            :QRect();
        if(old!=band)viewport()->update(old.united(band));
    }
    void clearBand(){
        tracking=moved=false;
        if(!band.isEmpty()){const auto old=band;band={};viewport()->update(old);}
    }
protected:
    void mousePressEvent(QMouseEvent*event)override{
        if(event->button()==Qt::LeftButton){
            clearBand();tracking=true;cursor=event->position().toPoint();anchor=cursor+contentOffset();
        }
        QTreeView::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent*event)override{
        if(tracking){
            if(!event->buttons().testFlag(Qt::LeftButton))clearBand();
            else{
                cursor=event->position().toPoint();
                moved|=(cursor-(anchor-contentOffset())).manhattanLength()>=QApplication::startDragDistance();
            }
        }
        QTreeView::mouseMoveEvent(event);
        updateBand();
    }
    void mouseReleaseEvent(QMouseEvent*event)override{
        if(event->button()==Qt::LeftButton)clearBand();
        QTreeView::mouseReleaseEvent(event);
    }
    void paintEvent(QPaintEvent*event)override{
        QTreeView::paintEvent(event);
        if(!band.isEmpty()&&state()==DragSelectingState){
            QPainter painter(viewport());
            auto fill=palette().color(QPalette::Highlight);fill.setAlpha(48);
            painter.fillRect(band,fill);
        }
    }
    void scrollContentsBy(int dx,int dy)override{
        const bool painting=!band.isEmpty();
        QTreeView::scrollContentsBy(dx,dy);
        if(tracking)updateBand();
        // Native scroll may copy painted viewport pixels, including the
        // previous band; erase that damage only during an active gesture.
        if(painting)viewport()->update();
    }
    bool viewportEvent(QEvent*event)override{
        if(event->type()==QEvent::UngrabMouse||event->type()==QEvent::Hide||event->type()==QEvent::WindowDeactivate)clearBand();
        return QTreeView::viewportEvent(event);
    }
    void focusOutEvent(QFocusEvent*event)override{clearBand();QTreeView::focusOutEvent(event);}
public:
    explicit SelectionBandTree(QWidget*parent=nullptr):QTreeView(parent){}
    void reset()override{clearBand();QTreeView::reset();}
};
