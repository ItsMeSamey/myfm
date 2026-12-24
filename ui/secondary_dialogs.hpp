#pragma once
#include <QtWidgets>
#include <QTextDocument>
#include <cstdio>
#include "dialog_size.hpp"

// Explicit destination selection stays inside Qt; file operations cannot
// accidentally enter a desktop portal. Archive output is always no-replace.
inline QString chooseLocalDirectory(QWidget*parent,const QString&title,const QString&initial){
    QFileDialog dialog(parent);dialog.setOption(QFileDialog::DontUseNativeDialog,true);dialog.setWindowTitle(title);dialog.setDirectory(initial);
    dialog.setFileMode(QFileDialog::Directory);dialog.setOption(QFileDialog::ShowDirsOnly,true);
    dialog.setAcceptMode(QFileDialog::AcceptOpen);dialog.setViewMode(QFileDialog::Detail);
    fitNaturalDialog(&dialog,parent,64,22);
    return dialog.exec()==QDialog::Accepted?dialog.selectedFiles().value(0):QString();
}
class DestinationDialog final:public QFileDialog{
    struct Format{QString filter,suffix;QStringList aliases;};
    QList<Format> formats;
    QLabel*notice=nullptr;
    QPointer<QLineEdit> nameEditor;
    QString nameBeforeFilter;
    int previous=-1;
    int formatIndex(const QString&filter)const{for(int i=0;i<formats.size();++i)if(formats[i].filter==filter)return i;return -1;}
    QString matchingSuffix(const QString&name,int i)const{
        if(i<0||i>=formats.size())return {};
        for(const auto&s:formats[i].aliases)if(name.endsWith(QStringLiteral(".")+s,Qt::CaseInsensitive))return QStringLiteral(".")+s;
        return {};
    }
    bool matchesFormat(const QString&name,int i)const{
        // Prefer long compound extensions before the single-file .xz filter.
        for(int j=0;j<formats.size();++j)if(!matchingSuffix(name,j).isEmpty())return i==j;
        return false;
    }
    void explain(QString message){notice->setText(std::move(message));notice->setVisible(!notice->text().isEmpty());}
    void formatChanged(const QString&filter){
        const int next=formatIndex(filter);if(next<0)return;
        // Qt's widget QFileDialog rewrites the last extension before emitting
        // filterSelected (for *.tar.xz it uses only "xz"). Use the raw filename
        // retained while the preceding filter was selected; otherwise a
        // round trip through tar.xz would produce e.g. archive.tar.zip.
        const auto original=nameEditor?nameBeforeFilter:selectedFiles().value(0);
        auto desired=original;const auto old=matchingSuffix(original,previous);
        if(previous!=next&&!old.isEmpty()&&matchesFormat(original,previous))
            desired=original.chopped(old.size())+QStringLiteral(".")+formats[next].suffix;
        const bool changed=previous!=next;previous=next;setDefaultSuffix(formats[next].suffix);
        if(changed){
            // Restore the intended name if Qt replaced a compound suffix or
            // rewrote an unrecognized extension. Explicit mismatches still
            // fail validation; do not auto-approve a different destination.
            if(nameEditor){if(nameEditor->text()!=desired)nameEditor->setText(desired);nameBeforeFilter=nameEditor->text();}
            else if(!old.isEmpty()&&desired!=original)selectFile(desired);
        }
        explain({});
    }
public:
    // archive=false preserves the exact extracted member's filename, without
    // guessing a format from an arbitrary existing file extension.
    DestinationDialog(QWidget*parent,const QString&title,const QString&initial,bool archive=false,bool oneRegularFile=false)
      :QFileDialog(parent){
        setObjectName(archive?"archiveDestinationDialog":"memberDestinationDialog");
        setOption(DontUseNativeDialog,true);setWindowTitle(title);setDirectory(QFileInfo(initial).absolutePath());setOption(DontConfirmOverwrite,true);
        setFileMode(AnyFile);setAcceptMode(AcceptSave);setViewMode(Detail);
        setLabelText(Accept,archive?QStringLiteral("Create"):QStringLiteral("Extract"));
        if(archive){
            formats={{"ZIP (*.zip)","zip",{"zip"}},
                     {"Tar + XZ (*.tar.xz *.txz)","tar.xz",{"tar.xz","txz"}},
                     {"Tar + gzip (*.tar.gz *.tgz)","tar.gz",{"tar.gz","tgz"}},
                     {"Tar + zstd (*.tar.zst)","tar.zst",{"tar.zst"}},
                     {"Tar + bzip2 (*.tar.bz2 *.tbz2)","tar.bz2",{"tar.bz2","tbz2"}},
                     {"Tar (*.tar)","tar",{"tar"}}};
            if(oneRegularFile)formats.append(Format{"XZ single file (*.xz)","xz",{"xz"}});
            QStringList filters;for(const auto&format:formats)filters<<format.filter;
            setNameFilters(filters);selectNameFilter(filters.first());previous=0;setDefaultSuffix(formats.first().suffix);
        }
        selectFile(QFileInfo(initial).fileName());
        notice=new QLabel(this);notice->setObjectName("destinationValidation");notice->setTextFormat(Qt::PlainText);notice->setWordWrap(true);notice->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);notice->setMinimumWidth(0);notice->hide();
        if(auto*grid=qobject_cast<QGridLayout*>(layout()))grid->addWidget(notice,grid->rowCount(),0,1,qMax(1,grid->columnCount()));
        else if(layout())layout()->addWidget(notice);
        connect(this,&QFileDialog::filterSelected,this,[this](const QString&s){formatChanged(s);});
        connect(this,&QFileDialog::directoryEntered,this,[this]{explain({});});
        nameEditor=findChild<QLineEdit*>("fileNameEdit");
        if(nameEditor){nameBeforeFilter=nameEditor->text();connect(nameEditor.data(),&QLineEdit::textChanged,this,[this](const QString&name){
            // The native combo index has changed by the time Qt rewrites
            // the text, so that intermediate text is not a user filename.
            if(formats.isEmpty()||formatIndex(selectedNameFilter())==previous)nameBeforeFilter=name;
            explain({});
        });}
    }
    void accept()override{
        const auto dest=selectedFiles().value(0);if(dest.isEmpty())return;
        const QFileInfo info(dest);
        if(info.isDir()){setDirectory(info.absoluteFilePath());selectFile(QString());explain({});return;} // navigation, never an output
        if(info.exists()||info.isSymLink()){explain("This destination already exists. Choose a different name; existing files are not overwritten.");return;}
        if(!formats.isEmpty()){
            const int selected=formatIndex(selectedNameFilter());
            if(selected<0||!matchesFormat(info.fileName(),selected)){explain(QStringLiteral("The filename must match the selected archive format (%1).").arg(selected<0?QStringLiteral("choose a format"):QStringLiteral(".")+formats[selected].suffix));return;}
        }
        explain({});QFileDialog::accept();
    }
};
inline QString chooseLocalDestination(QWidget*parent,const QString&title,const QString&initial,bool archive=false,bool oneRegularFile=false){
    DestinationDialog dialog(parent,title,initial,archive,oneRegularFile);fitNaturalDialog(&dialog,parent,64,22);
    return dialog.exec()==QDialog::Accepted?dialog.selectedFiles().value(0):QString();
}
inline bool confirmDestruction(QWidget*parent,const QString&title,const QString&text,const QString&action){
    QMessageBox confirm(QMessageBox::Warning,title,text,QMessageBox::Yes|QMessageBox::Cancel,parent);
    confirm.setTextFormat(Qt::PlainText);confirm.setDefaultButton(QMessageBox::Cancel);confirm.setEscapeButton(QMessageBox::Cancel);
    confirm.button(QMessageBox::Yes)->setText(action);
    return confirm.exec()==QMessageBox::Yes;
}
inline QString askFileName(QWidget*parent,const QString&title,const QString&label,const QString&initial,const QString&action,bool*ok){
    QInputDialog dialog(parent);dialog.setWindowTitle(title);dialog.setInputMode(QInputDialog::TextInput);dialog.setLabelText(label);
    dialog.setTextValue(initial);dialog.setOkButtonText(action);if(auto*edit=dialog.findChild<QLineEdit*>())edit->selectAll();fitNaturalDialog(&dialog,parent,32,0);
    const bool accepted=dialog.exec()==QDialog::Accepted;if(ok)*ok=accepted;return accepted?dialog.textValue():QString();
}
inline void deviceDetails(QWidget*parent,const QString&label,const QString&device,const QString&filesystem,const QString&capacity,const QString&mount,quint64 total,quint64 available){
    auto*d=new QDialog(parent);d->setAttribute(Qt::WA_DeleteOnClose);d->setWindowTitle("Device Properties");d->setObjectName("devicePropertiesDialog");
    auto*l=new QVBoxLayout(d);l->setSpacing(6);auto*form=new QFormLayout;form->setRowWrapPolicy(QFormLayout::WrapLongRows);form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto add=[&](const QString&name,const QString&value){auto*field=new QLineEdit(value,d);field->setReadOnly(true);field->setFrame(false);field->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);field->setMinimumWidth(0);field->setToolTip(Qt::convertFromPlainText(value));field->setCursorPosition(0);field->setAccessibleName(name);form->addRow(name,field);};
    add("Name",label);add("Device",device);add("Filesystem",filesystem.isEmpty()?QStringLiteral("Unknown"):filesystem);
    add("Capacity",capacity);add("Mount point",mount.isEmpty()?QStringLiteral("Not mounted"):mount);
    if(total)add("Free space",QStringLiteral("%1 of %2").arg(QLocale().formattedDataSize(available),QLocale().formattedDataSize(total)));
    l->addLayout(form);auto*buttons=new QDialogButtonBox(QDialogButtonBox::Close,d);QObject::connect(buttons,&QDialogButtonBox::rejected,d,&QDialog::close);l->addWidget(buttons);
    fitNaturalDialog(d,parent,42,0);d->show();
}

// Synthetic native dialog acceptance, no file operations or external apps.
inline int secondaryDialogFixture(const QString&fixture){
    const QFileInfo root(fixture);const auto dir=root.canonicalFilePath();
    if(!root.isDir()||!root.fileName().startsWith("secondary-dialog-")||root.dir().dirName()!=".tmp"||!QFileInfo(QDir(dir).filePath("owned.zip")).isFile())return 1;
    QWidget parent;parent.resize(430,540);auto f=parent.font();f.setPointSize(qMax(16,f.pointSize()));parent.setFont(f);parent.show();
    const auto local=[&](const QString&name){return QDir(dir).filePath(name);};
    DestinationDialog output(&parent,"Create archive",local("archive.zip"),true,false);output.show();
    if(!output.testOption(QFileDialog::DontUseNativeDialog)||!output.testOption(QFileDialog::DontConfirmOverwrite)||output.nameFilters().size()!=6)return 2;
    auto*notice=output.findChild<QLabel*>("destinationValidation");if(!notice)return 3;
    output.selectFile(local("owned.zip"));output.accept();if(output.result()==QDialog::Accepted||!notice->text().contains("already exists"))return 4;
    const auto tar=output.nameFilters().value(1);output.selectFile(local("archive.zip"));output.selectNameFilter(tar);output.filterSelected(tar);
    if(output.selectedFiles().value(0)!=local("archive.tar.xz")){fprintf(stderr,"archive filter ZIP→Tar+XZ actual: %s\n",qPrintable(output.selectedFiles().value(0)));return 5;}
    const auto zip=output.nameFilters().first();output.selectNameFilter(zip);output.filterSelected(zip);
    if(output.selectedFiles().value(0)!=local("archive.zip")){fprintf(stderr,"archive filter Tar+XZ→ZIP actual: %s\n",qPrintable(output.selectedFiles().value(0)));return 5;}
    output.selectNameFilter(tar);output.filterSelected(tar);
    if(output.selectedFiles().value(0)!=local("archive.tar.xz")){fprintf(stderr,"archive filter second ZIP→Tar+XZ actual: %s\n",qPrintable(output.selectedFiles().value(0)));return 5;}
    output.selectFile(local("wrong.zip"));output.accept();if(output.result()==QDialog::Accepted||!notice->text().contains("selected archive format"))return 6;
    output.selectFile(local("valid.tar.xz"));output.accept();if(output.result()!=QDialog::Accepted||output.selectedFiles().value(0)!=local("valid.tar.xz")||QFileInfo::exists(local("valid.tar.xz")))return 7;
    DestinationDialog single(&parent,"Create archive",local("archive.zip"),true,true);if(single.nameFilters().size()!=7)return 8;
    DestinationDialog member(&parent,"Extract file",local("member.custom"));member.selectFile(local("owned.zip"));member.accept();if(member.result()==QDialog::Accepted)return 9;
    member.selectFile(local("member.custom"));member.accept();if(member.result()!=QDialog::Accepted||member.selectedFiles().value(0)!=local("member.custom")||QFileInfo::exists(local("member.custom")))return 10;
    bool approvedByDefault=false,modalSeen=false;
    QTimer::singleShot(0,&parent,[&]{if(auto*d=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){modalSeen=true;approvedByDefault=d->defaultButton()!=d->button(QMessageBox::Cancel)||d->escapeButton()!=d->button(QMessageBox::Cancel)||d->textFormat()!=Qt::PlainText;d->button(QMessageBox::Cancel)->click();}});
    if(confirmDestruction(&parent,"Delete permanently","Permanently delete 3 Trash items?","Delete Permanently")||!modalSeen||approvedByDefault)return 11;
    const auto literal=QStringLiteral("Drive <b>raw</b>"),mount=QStringLiteral("/mnt/")+QString(2000,'x');deviceDetails(&parent,literal,"/dev/test",QStringLiteral("ext4"),"1 GiB",mount,1024,512);
    auto*details=parent.findChild<QDialog*>("devicePropertiesDialog");if(!details)return 12;
    bool literalFound=false,mountFound=false;for(auto*field:details->findChildren<QLineEdit*>()){if(!field->isReadOnly())return 13;literalFound|=field->text()==literal;mountFound|=field->text()==mount;}
    if(!literalFound||!mountFound||details->minimumSizeHint().width()>parent.width()||details->width()>parent.width())return 14;
    fprintf(stderr,"SECONDARY_DIALOGS PASS internal destinations, archive filter/suffix, no overwrite, cancel default and compact literal device details\n");return 0;
}
