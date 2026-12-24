#pragma once
#include <QtWidgets>
#include <algorithm>

// A visual multiline editor for one filename, not a multiline name field.
// Its text document is one logical block and wraps at the same cell width
// as the file label. No model geometry change while the user edits.
class WrappedRenameEditor final:public QPlainTextEdit{
    bool preediting=false;
    static bool separator(QChar c){return c==u'\r'||c==u'\n'||c==QChar::LineSeparator||c==QChar::ParagraphSeparator;}
    static QString oneLine(QString text){
        text.replace(QStringLiteral("\r\n"),QStringLiteral(" "));
        for(qsizetype i=0;i<text.size();++i)if(separator(text.at(i)))text[i]=u' ';
        return text;
    }
protected:
    void insertFromMimeData(const QMimeData*source)override{
        if(source&&source->hasText())insertPlainText(oneLine(source->text()));
    }
    void inputMethodEvent(QInputMethodEvent*event)override{
        preediting=!event->preeditString().isEmpty();
        // Keep IME preedit attributes and replacement positions exactly.
        // Only a committed line separator needs normalization.
        const auto commit=oneLine(event->commitString());
        if(commit==event->commitString()){QPlainTextEdit::inputMethodEvent(event);return;}
        QInputMethodEvent filtered(event->preeditString(),event->attributes());
        filtered.setCommitString(commit,event->replacementStart(),event->replacementLength());
        QPlainTextEdit::inputMethodEvent(&filtered);event->setAccepted(filtered.isAccepted());
    }
    void keyPressEvent(QKeyEvent*event)override{
        // Delegate owns commit/cancel. A raw Return not consumed by the IME
        // must never insert a paragraph or line separator into a filename.
        if(event->key()==Qt::Key_Return||event->key()==Qt::Key_Enter||
           event->matches(QKeySequence::InsertParagraphSeparator)||event->matches(QKeySequence::InsertLineSeparator)){
            event->accept();return;
        }
        const auto text=event->text();
        if(std::any_of(text.cbegin(),text.cend(),separator)){
            event->accept();return;
        }
        QPlainTextEdit::keyPressEvent(event);
    }
public:
    explicit WrappedRenameEditor(QWidget*parent):QPlainTextEdit(parent){
        setObjectName("myfmInlineRenameEditor");
        setLineWrapMode(QPlainTextEdit::WidgetWidth);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setCenterOnScroll(false);setTabChangesFocus(true);
        document()->setDocumentMargin(0);
        setStyleSheet("QPlainTextEdit#myfmInlineRenameEditor{background:palette(base);color:palette(text);border:1px solid palette(mid);border-radius:0;padding:0;}");
    }
    // QTextDocument normalizes literal paragraph separators. Retain a
    // QLineEdit for the rare existing filename with such characters rather
    // than silently altering a legal on-disk name when the user edits it.
    static bool canWrap(const QString&name){return std::none_of(name.cbegin(),name.cend(),separator);}
    QString name()const{return document()->toRawText();}
    bool composing()const{return preediting;}
    void cancelComposition(){if(preediting){QGuiApplication::inputMethod()->reset();preediting=false;}}
    void setName(const QString&name){
        setPlainText(name);
        auto cursor=textCursor();QTextBlockFormat format;format.setAlignment(Qt::AlignHCenter);
        cursor.setBlockFormat(format);
        const int dot=name.lastIndexOf('.');
        cursor.setPosition(dot>0?dot:name.size());cursor.setPosition(0,QTextCursor::KeepAnchor);
        setTextCursor(cursor);document()->clearUndoRedoStacks();
        verticalScrollBar()->setValue(0);
    }
};
