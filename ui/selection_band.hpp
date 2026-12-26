#pragma once
#include <QtWidgets>
#include <functional>
#include <utility>

// QTreeView supports native extended drag selection but (unlike QListView)
// has no selectionRectVisible property. Paint only the selection gesture's
// area, without replacing Qt's selection model, drag, or autoscroll handling.
// Qt may remain in NoState while the rectangle intersects no row. The
// admitted press and drag threshold, not Qt selection state, own the paint.
class SelectionBandTree final : public QTreeView {
    QPoint anchor, cursor;
    QRect band;
    bool tracking=false, moved=false, bandCancelled=false;
    bool dropPane=false;
    // The optional Trash file-drag path is separate from native selection
    // rubber-band behavior. Usage/ordinary trees leave the callback empty.
    QPersistentModelIndex dragAnchor;
    QItemSelection dragPrevious;
    QPoint dragOrigin;
    bool dragTracking=false,dragConsumed=false,dragPressed=false,dragRevoked=false;
    quint64 dragGesture_=1;
    void advanceDragGesture(){if(++dragGesture_==0)++dragGesture_;}
    void clearDragTracking(){dragTracking=false;dragAnchor=QPersistentModelIndex();dragPrevious.clear();}
    QPoint contentOffset() const {return {horizontalOffset(),verticalOffset()};}
    void updateBand(){
        const auto old=band;
        band=tracking&&moved
            ?QRect(anchor-contentOffset(),cursor).normalized().intersected(viewport()->rect())
            :QRect();
        if(old!=band)viewport()->update(old.united(band));
    }
    void cancelBand(){if(tracking){bandCancelled=true;stopAutoScroll();setState(QAbstractItemView::NoState);}clearBand();}
    void clearBand(){
        tracking=moved=false;
        if(!band.isEmpty()){const auto old=band;band={};viewport()->update(old);}
    }
protected:
    void mousePressEvent(QMouseEvent*event)override{
        if(event->button()==Qt::LeftButton){
            clearBand();bandCancelled=false;tracking=selectionMode()==ExtendedSelection||selectionMode()==MultiSelection||selectionMode()==ContiguousSelection;cursor=event->position().toPoint();anchor=cursor+contentOffset();
            if(beginFileDrag){
                advanceDragGesture();clearDragTracking();dragPressed=true;dragConsumed=dragRevoked=false;
                const auto index=indexAt(cursor);const auto row=index.siblingAtColumn(0);
                if(event->modifiers()==Qt::NoModifier&&row.isValid()&&(model()->flags(row)&Qt::ItemIsDragEnabled)){
                    dragAnchor=row;dragOrigin=cursor;dragTracking=true;clearBand();
                    if(selectionModel()->isSelected(row))dragPrevious=selectionModel()->selection();
                }
            }
        }
        QTreeView::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent*event)override{
        if(bandCancelled){
            if(event->buttons().testFlag(Qt::LeftButton)){event->accept();return;}
            bandCancelled=false;
        }
        if(beginFileDrag){
            const bool left=event->buttons().testFlag(Qt::LeftButton);
            if(!left&&dragPressed){advanceDragGesture();dragPressed=dragConsumed=dragRevoked=false;clearDragTracking();}
            if(left&&dragConsumed){event->accept();return;}
            if(left&&dragTracking){
                if(!dragAnchor.isValid()){cancelDragGesture();event->accept();return;}
                if((event->position().toPoint()-dragOrigin).manhattanLength()<QApplication::startDragDistance()){event->accept();return;}
                dragTracking=false;dragConsumed=true;clearBand();
                if(!dragPrevious.isEmpty())selectionModel()->select(dragPrevious,QItemSelectionModel::ClearAndSelect);
                dragPrevious.clear();
                if(!selectionModel()->isSelected(dragAnchor))selectionModel()->select(dragAnchor,QItemSelectionModel::Select|QItemSelectionModel::Rows);
                setState(QAbstractItemView::NoState);event->accept();beginFileDrag();return;
            }
        }
        if(tracking){
            if(!event->buttons().testFlag(Qt::LeftButton)){stopAutoScroll();clearBand();}
            else{
                cursor=event->position().toPoint();
                moved|=(cursor-(anchor-contentOffset())).manhattanLength()>=QApplication::startDragDistance();
            }
        }
        QTreeView::mouseMoveEvent(event);
        updateBand();
    }
    void mouseReleaseEvent(QMouseEvent*event)override{
        if(event->button()==Qt::LeftButton){
            clearBand();const bool cancelled=std::exchange(bandCancelled,false);if(beginFileDrag){
                advanceDragGesture();dragPressed=dragRevoked=false;clearDragTracking();
                if(dragConsumed){dragConsumed=false;stopAutoScroll();setState(QAbstractItemView::NoState);event->accept();return;}
            }
            if(cancelled){stopAutoScroll();setState(QAbstractItemView::NoState);event->accept();return;}
        }
        QTreeView::mouseReleaseEvent(event);
    }
    void paintEvent(QPaintEvent*event)override{
        QTreeView::paintEvent(event);
        if(dropPane||!band.isEmpty()){
            QPainter painter(viewport());auto fill=palette().color(QPalette::Highlight);
            if(dropPane){fill.setAlpha(32);painter.fillRect(event->rect(),fill);}
            if(!band.isEmpty()){fill.setAlpha(48);painter.fillRect(band,fill);}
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
        if(event->type()==QEvent::Hide)setDestinationDropPane(false);
        if(event->type()==QEvent::UngrabMouse||event->type()==QEvent::Hide||event->type()==QEvent::WindowDeactivate)cancelBand();
        if(beginFileDrag&&(event->type()==QEvent::Hide||(!dragConsumed&&(event->type()==QEvent::UngrabMouse||event->type()==QEvent::WindowDeactivate))))cancelDragGesture();
        return QTreeView::viewportEvent(event);
    }
    void focusOutEvent(QFocusEvent*event)override{cancelBand();if(beginFileDrag&&!dragConsumed)cancelDragGesture();QTreeView::focusOutEvent(event);}
    void keyPressEvent(QKeyEvent*event)override{if(event->key()==Qt::Key_Escape&&(tracking||(beginFileDrag&&dragConsumed))){cancelDragGesture();event->accept();return;}QTreeView::keyPressEvent(event);}
public:
    explicit SelectionBandTree(QWidget*parent=nullptr):QTreeView(parent){}
    std::function<void()> beginFileDrag;
    void setDestinationDropPane(bool active){if(dropPane!=active){dropPane=active;viewport()->update();}}
    bool destinationDropPane()const{return dropPane;}
    quint64 dragGesture()const{return dragGesture_;}
    bool heldDrag(quint64 expected)const{return expected==dragGesture_&&dragPressed&&dragConsumed&&!dragRevoked&&(QApplication::mouseButtons()&Qt::LeftButton);}
    void cancelDragGesture(){cancelBand();advanceDragGesture();clearDragTracking();dragRevoked=true;dragConsumed=dragPressed||dragConsumed;setState(QAbstractItemView::NoState);}
    Qt::DropAction exportVirtualItems(const char*type,const QByteArray&payload,const QList<QUrl>&urls={}){
        if(payload.isEmpty()||!heldDrag(dragGesture_))return Qt::IgnoreAction;
        auto*drag=new QDrag(this);auto*mime=new QMimeData;mime->setData(type,payload);if(!urls.isEmpty())mime->setUrls(urls);drag->setMimeData(mime);
        setState(QAbstractItemView::NoState);return drag->exec(Qt::CopyAction,Qt::CopyAction);
    }
    void reset()override{setDestinationDropPane(false);cancelBand();if(beginFileDrag)cancelDragGesture();QTreeView::reset();}
};
