// SPDX-License-Identifier: MIT
#pragma once
#include "core_worker.hpp"
#include <QtWidgets>

class TrashDetails final : public QDialog {
    QLabel *summary = new QLabel(this);
    QTreeWidget *tree = new QTreeWidget(this);
    QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Close,this);
    QPushButton *refresh = buttons->addButton("Refresh",QDialogButtonBox::ActionRole);
    QPushButton *copy = buttons->addButton("Copy Location",QDialogButtonBox::ActionRole);
    QProcess scan;
    struct Group {
        QTreeWidgetItem *row = nullptr;
        qint64 bytes = 0;
        bool incomplete = false;
    };
    static QString sizeText(qint64 bytes,bool incomplete) {
        return (incomplete ? QStringLiteral("≥ ") : QString()) + QLocale().formattedDataSize(bytes);
    }
    static void setSize(QTreeWidgetItem *item,qint64 bytes,bool incomplete) {
        item->setText(2,sizeText(bytes,incomplete));
        item->setTextAlignment(2,Qt::AlignRight|Qt::AlignVCenter);
        item->setToolTip(2,QLocale().toString(bytes)+(incomplete?" bytes or more":" bytes"));
    }
    void load() {
        refresh->setEnabled(false);
        tree->clear();
        summary->setText("Measuring Trash…");
        scan.start();
    }
    void populate(const QByteArray &data) {
        refresh->setEnabled(true);
        const auto doc=QJsonDocument::fromJson(data);
        if (!doc.isArray()) {summary->setText("Could not measure Trash.");return;}
        const auto rows=doc.array();
        QMap<QString,Group> groups;
        qint64 total=0;
        bool partial=false;
        for (auto value:rows) {
            const auto item=value.toObject();
            const auto location=QFileInfo(item["file"].toString()).absolutePath();
            auto &group=groups[location];
            if (!group.row) {
                group.row=new QTreeWidgetItem(tree,{item["volume"].toString(),location});
                group.row->setIcon(0,QIcon::fromTheme("drive-harddisk"));
                auto font=tree->font();font.setBold(true);
                for(int c=0;c<3;++c) group.row->setFont(c,font);
            }
            auto *child=new QTreeWidgetItem(group.row,{item["name"].toString(),item["original"].toString()});
            child->setIcon(0,QIcon::fromTheme(item["dir"].toBool()?"folder":"text-plain"));
            const auto size=item["size"].toInteger(-1);
            const bool incomplete=item["incomplete"].toBool() || size<0;
            setSize(child,qMax<qint64>(size,0),incomplete);
            if (size>=0 && size<=std::numeric_limits<qint64>::max()-total) {
                group.bytes+=size;
                total+=size;
            } else group.incomplete=true;
            group.incomplete|=incomplete;
            partial|=group.incomplete;
        }
        for (const auto &group:std::as_const(groups)) {
            setSize(group.row,group.bytes,group.incomplete);
            group.row->setExpanded(true);
        }
        const auto count=rows.size()==1?QStringLiteral("1 item"):QString("%1 items").arg(rows.size());
        summary->setText(QString("%1  ·  %2%3").arg(sizeText(total,partial),count,
            partial?"  ·  Some items could not be fully measured":""));
    }

public:
    TrashDetails(QWidget *parent,const QString &core):QDialog(parent) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle("Trash Details");
        resize(740,440);
        auto *layout=new QVBoxLayout(this);
        auto *header=new QHBoxLayout;
        auto font=summary->font();font.setBold(true);summary->setFont(font);
        header->addWidget(summary,1);
        header->addWidget(new QLabel("No size limit",this));
        layout->addLayout(header);
        tree->setHeaderLabels({"Volume / item","Trash folder / original location","Size"});
        tree->setUniformRowHeights(true);
        tree->setTextElideMode(Qt::ElideMiddle);
        tree->header()->setStretchLastSection(false);
        tree->header()->setSectionResizeMode(QHeaderView::Interactive);
        tree->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        tree->setColumnWidth(0,210);
        tree->setColumnWidth(1,350);
        tree->setColumnWidth(2,120);
        layout->addWidget(tree);
        layout->addWidget(buttons);
        copy->setEnabled(false);
        connect(tree,&QTreeWidget::itemSelectionChanged,this,[this]{copy->setEnabled(!tree->selectedItems().isEmpty());});
        connect(copy,&QPushButton::clicked,this,[this] {
            if(auto *row=tree->currentItem()) QApplication::clipboard()->setText(row->text(1));
        });
        connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
        connect(refresh,&QPushButton::clicked,this,&TrashDetails::load);
        scan.setProgram(core);
        scan.setArguments(CoreWorker::args({"trash-list","--sizes"}));
        connect(&scan,&QProcess::finished,this,[this](int code,QProcess::ExitStatus status){
            populate(!code && status==QProcess::NormalExit?scan.readAllStandardOutput():QByteArray());
        });
        connect(&scan,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
            if (error==QProcess::FailedToStart) populate({});
        });
        load();
    }
    ~TrashDetails() override {
        scan.disconnect(this);
        if (scan.state()!=QProcess::NotRunning) {scan.kill();scan.waitForFinished();}
    }
};
