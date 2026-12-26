#pragma once
#include <QtWidgets>
#include <QJsonObject>
#include <QJsonArray>
#include <QMimeDatabase>
#include <array>
#include <limits>
#include <utility>
#include <functional>
#include "usage_session.hpp"

// The view has no filesystem access: snapshot and mutations run on the
// backend process, and every mutation carries the original inode identity.
class FilePropertiesDialog final : public QDialog {
    QString target;
    QJsonObject data;
    QHash<QString,QLabel*> fields;
    QLineEdit *octal=nullptr,*ownerId=nullptr;
    QComboBox *group=nullptr;
    QPushButton *applyMode=nullptr,*applyGroup=nullptr,*applyOwner=nullptr,*resetMode=nullptr,*resetOwnership=nullptr;
    QLabel *headerIcon=nullptr,*modeStatus=nullptr,*accessHelp=nullptr,*identifiersHeading=nullptr;
    QToolButton *advancedButton=nullptr;
    QWidget *advanced=nullptr,*accessSection=nullptr,*ownershipSection=nullptr;
    std::array<QComboBox*,3> access{};
    std::array<QLabel*,3> bitHeadings{};
    QLabel *problem=nullptr,*explanation=nullptr,*defaultAppName=nullptr;
    QPushButton*changeApp=nullptr;
    QWidget*defaultAppRow=nullptr;
    QFormLayout*generalForm=nullptr;
    QString associationType;
    QPointer<UsageSession> usage;
    quint64 summaryId=0,summaryEpoch=0,summaryRequest=0;
    bool summaryStarted=false,closed=false,summaryBegun=false;
    std::array<QCheckBox*,12> bits{};
    bool editable=false,busy=false,confirmingOwner=false;
    QString pendingField,pendingValue;
    static constexpr std::array<unsigned,12> masks={0400,0200,0100,0040,0020,0010,0004,0002,0001,04000,02000,01000};
    static QString timestamp(const QJsonValue&v){
        bool ok=false;auto n=v.toString().toLongLong(&ok);return ok?QLocale().toString(QDateTime::fromSecsSinceEpoch(n),QLocale::ShortFormat):QStringLiteral("Unavailable");
    }
    static QString sizeText(const QString&s){
        bool ok=false;auto n=s.toULongLong(&ok);
        return ok?QLocale().formattedDataSize(qint64(qMin(n,qulonglong(std::numeric_limits<qint64>::max()))))+QStringLiteral(" (%1 bytes)").arg(QLocale().toString(n)):QStringLiteral("Unavailable");
    }
    unsigned currentMode(bool*ok=nullptr)const{return octal->text().toUInt(ok,8);}
    bool virtualItem()const{return data.value("virtual").toBool();}
    bool folderItem()const{return data.value("kind").toString()=="Folder";}
    unsigned storedMode()const{return data.value("mode").toString().toUInt(nullptr,8);}
    static QString modeText(unsigned mode){return QString::number(mode,8).rightJustified(4,'0');}
    static QLabel* heading(QString text,QWidget*parent){auto*l=new QLabel(std::move(text),parent);auto f=l->font();f.setWeight(QFont::DemiBold);l->setFont(f);return l;}
    static QLabel* hint(QString text,QWidget*parent){auto*l=new QLabel(std::move(text),parent);l->setWordWrap(true);l->setTextFormat(Qt::PlainText);l->setForegroundRole(QPalette::PlaceholderText);return l;}
    static void formStyle(QFormLayout*f){f->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);f->setRowWrapPolicy(QFormLayout::WrapLongRows);f->setLabelAlignment(Qt::AlignLeft|Qt::AlignTop);f->setHorizontalSpacing(12);f->setVerticalSpacing(5);}
    static QWidget* scrollPage(QTabWidget*tabs,QString title){auto*scroll=new QScrollArea(tabs);scroll->setFrameShape(QFrame::NoFrame);scroll->setWidgetResizable(true);auto*page=new QWidget;scroll->setWidget(page);tabs->addTab(scroll,title);return page;}
    static QString accessLabel(unsigned bits,bool folder){
        const QStringList file{"No access","Execute only","Write only","Write and execute","Read only","Read and execute","Read and write","Read, write and execute"};
        const QStringList dir{"No access","Traverse only","Write only (no traverse)","Write and traverse","List names only","List and traverse","List and write (no traverse)","List, write and traverse"};
        return (folder?dir:file).value(bits);
    }
    void rebuildAccess(){
        for(int r=0;r<3;++r){QSignalBlocker block(access[r]);access[r]->clear();for(unsigned mode=0;mode<8;++mode)access[r]->addItem(accessLabel(mode,folderItem()),int(mode));}
        bitHeadings[0]->setText(folderItem()?"List":"Read");bitHeadings[1]->setText(folderItem()?"Write entries":"Write");bitHeadings[2]->setText(folderItem()?"Traverse":"Execute");
        accessHelp->setObjectName("permissionAccessHelp");accessHelp->setText((folderItem()?QStringLiteral("List reads names; traverse allows entering/accessing known entries; changing entries requires write and traverse. These are POSIX mode bits, not necessarily effective access."):QStringLiteral("Read opens contents; write modifies contents; execute allows running executable files. Deleting depends on parent directory permissions. These are POSIX mode bits, not necessarily effective access."))+QStringLiteral(" With an extended ACL, Group / ACL mask limits effective access for named users and groups; changing it can affect them too."));
    }
    void syncEnabled(){
        const bool available=!closed&&!busy&&!confirmingOwner;
        for(auto*b:bits)b->setEnabled(editable&&available);
        for(auto*c:access)c->setEnabled(editable&&available);
        octal->setEnabled(editable&&available);
        group->setEnabled(editable&&available);
        ownerId->setEnabled(data.value("owner_editable").toBool()&&available);
        bool ok=false;auto mode=currentMode(&ok);
        const bool changed=ok&&mode<=07777&&mode!=storedMode();
        applyMode->setEnabled(editable&&available&&changed);resetMode->setEnabled(editable&&available&&(!ok||changed));
        modeStatus->setText(virtualItem()?QStringLiteral("Mode unavailable"):!ok?QStringLiteral("Enter a valid octal mode"):QStringLiteral("%1 · %2").arg(modeText(mode),changed?QStringLiteral("Not applied"):QStringLiteral("Current permissions")));
        const bool groupDraft=!group->currentData().toString().isEmpty()&&group->currentData().toString()!=data.value("gid").toString();
        applyGroup->setEnabled(editable&&available&&groupDraft);
        bool ownerOk=false;auto uid=ownerId->text().toUInt(&ownerOk);const bool ownerDraft=ownerId->text()!=data.value("uid").toString();
        applyOwner->setEnabled(data.value("owner_editable").toBool()&&available&&ownerOk&&uid!=std::numeric_limits<unsigned>::max()&&uid!=data.value("uid").toString().toUInt());
        resetOwnership->setEnabled(available&&((editable&&groupDraft)||(data.value("owner_editable").toBool()&&ownerDraft)));
    }
    void syncBits(unsigned mode){
        for(size_t i=0;i<bits.size();++i){QSignalBlocker b(bits[i]);bits[i]->setChecked(mode&masks[i]);}
        for(int r=0;r<3;++r){QSignalBlocker b(access[r]);access[r]->setCurrentIndex(access[r]->findData(int((mode>>(6-3*r))&7)));}
    }
    void setField(const QString&key,const QString&value){if(auto*label=fields.value(key);label&&label->text()!=value)label->setText(value);}
    void stopContents(){
        const auto id=std::exchange(summaryId,quint64(0));
        if(id&&usage)usage->detach(id);
        summaryBegun=false;
    }
    void contentsUnavailable(QString message){
        setField("size","Unavailable");setField("allocated","Unavailable");
        setField("contentsStatus",message.isEmpty()?QStringLiteral("Contents unavailable"):message);
        setProperty("contentsState","error");setProperty("contentsApparent",QVariant());setProperty("contentsAllocated",QVariant());setProperty("contentsItems",QVariant());stopContents();
    }
    void acceptContents(const QJsonObject&msg){
        if(closed||!summaryId)return;
        const auto type=msg["type"].toString();
        if(type=="worker_error"){contentsUnavailable(msg["message"].toString());return;}
        if(quint64(msg["request"].toInteger())!=summaryRequest)return;
        const auto epoch=quint64(msg["epoch"].toInteger());
        if(type=="begin"){
            if(msg["version"].toInt()!=1){contentsUnavailable("Unsupported contents protocol");return;}
            summaryEpoch=epoch;summaryBegun=true;return;
        }
        if(!summaryBegun||epoch!=summaryEpoch)return;
        if(type=="state"&&msg["status"].toString()=="error"){contentsUnavailable(msg["message"].toString());return;}
        if(type!="summary")return;
        const auto status=msg["status"].toString();
        bool a=false,b=false;const auto apparent=msg["apparent"].toString().toULongLong(&a),allocated=msg["allocated"].toString().toULongLong(&b);
        const auto items=msg["items"].toInteger(-1),errors=msg["errors"].toInteger(-1);
        if(msg["version"].toInt()!=1||!a||!b||items<0||errors<0||(status!="scanning"&&status!="complete"&&status!="error")){
            contentsUnavailable("Invalid contents response");return;
        }
        // Values are known scanned descendants, never advertised as a
        // complete total before the backend settles every requested branch.
        setField("size",sizeText(QString::number(apparent)));
        setField("allocated",sizeText(QString::number(allocated)));
        auto text=QStringLiteral("%1 items").arg(QLocale().toString(items));
        if(status=="scanning")text+=QStringLiteral(" · calculating…");
        else if(status=="error")text+=QStringLiteral(" · incomplete");
        if(errors)text+=QStringLiteral(" · %1 errors").arg(QLocale().toString(errors));
        setField("contentsStatus",text);
        fields.value("contentsStatus")->setToolTip(QStringLiteral("All mounted folders; symbolic links are not followed. Hardlinked data is counted once.")+(msg["message"].toString().isEmpty()?QString():QStringLiteral("\n")+msg["message"].toString().left(512)));
        setProperty("contentsState",status);setProperty("contentsApparent",QString::number(apparent));
        setProperty("contentsAllocated",QString::number(allocated));setProperty("contentsItems",items);
        if(status!="scanning")stopContents();
    }
    void perform(const QString&field,const QString&value){
        if(!change||busy||closed||confirmingOwner)return;
        pendingField=field;pendingValue=value;problem->clear();setBusy(true);
        change(field,value,data);
    }
    void confirmOwner(){
        if(!applyOwner->isEnabled()||closed||busy||confirmingOwner)return;
        const auto originalText=ownerId->text();const auto approved=QString::number(originalText.toUInt());const auto expected=data;
        const bool hardlinked=data.value("kind").toString()=="File"&&data.value("links").toString().toULongLong()>1;
        auto text=QStringLiteral("Change ownership to UID %1? This can clear special permission bits. No subfolders are affected.").arg(approved);
        if(hardlinked)text+=QStringLiteral(" Every hard link to this inode is affected.");
        auto*box=new QMessageBox(QMessageBox::Warning,"Change owner",text,QMessageBox::Yes|QMessageBox::Cancel,this);
        box->setObjectName("confirmPropertyOwner");box->setTextFormat(Qt::PlainText);box->setDefaultButton(QMessageBox::Cancel);box->setAttribute(Qt::WA_DeleteOnClose);box->setWindowModality(Qt::WindowModal);
        confirmingOwner=true;syncEnabled();QPointer<FilePropertiesDialog> guard(this);
        connect(box,&QMessageBox::finished,this,[guard,approved,originalText,expected](int answer){
            if(!guard)return;guard->confirmingOwner=false;
            if(guard->closed||guard->busy){guard->syncEnabled();return;}
            guard->syncEnabled();if(answer!=QMessageBox::Yes)return;
            // Never re-read a different UID after a nested event/dialog. The
            // mutation is bound to the exact displayed and approved snapshot.
            if(guard->data!=expected||guard->ownerId->text()!=originalText||!guard->applyOwner->isEnabled()){
                guard->problem->setText("Owner or file details changed while confirming; review and try again.");return;
            }
            guard->perform("owner",approved);
        });box->QDialog::open();
    }
public:
    std::function<void(QString,QString,QJsonObject)> change;
    std::function<void(QString)> changeDefault;
    bool acceptsUpdates()const{return !closed;}
    bool regularFile()const{return !virtualItem()&&data.value("kind").toString()=="File";}
    void startContents(UsageSession*session){
        stopContents();summaryStarted=true;usage=session;
        if(closed||virtualItem()||data.value("kind").toString()!="Folder")return;
        const auto path=data.value("scan_path").toString(),dev=data.value("dev").toString(),ino=data.value("ino").toString();
        setField("size","Calculating…");setField("allocated","Calculating…");
        setField("contentsStatus","Calculating contents…");
        fields.value("contentsStatus")->setToolTip(QStringLiteral("All mounted folders; symbolic links are not followed. Hardlinked data is counted once."));
        setProperty("contentsState","scanning");setProperty("contentsApparent",QVariant());
        setProperty("contentsAllocated",QVariant());setProperty("contentsItems",QVariant());
        if(!session||!path.startsWith('/')||dev.isEmpty()||ino.isEmpty()){
            contentsUnavailable("Could not establish the selected folder identity");return;
        }
        QPointer<FilePropertiesDialog> guard(this);
        summaryId=session->attach([guard](QJsonObject message){if(guard)guard->acceptContents(message);});
        session->subscribeSummary(summaryId,++summaryRequest,path,dev,ino);
    }
    void archiveContentsLoading(){
        if(closed||!virtualItem()||!folderItem())return;
        setField("size","Calculating…");setField("allocated","Unavailable");
        setField("contentsStatus","Calculating contents…");
        fields.value("contentsStatus")->setToolTip(QStringLiteral("Declared uncompressed archive sizes only. No files are extracted."));
        setProperty("contentsState","scanning");setProperty("contentsApparent",QVariant());setProperty("contentsItems",QVariant());
    }
    void archiveContentsResult(const QJsonObject&msg,const QString&error,bool provisional=false){
        if(closed||!virtualItem()||!folderItem())return;
        bool ok=false;const auto bytes=msg["apparent"].toString().toULongLong(&ok);
        const auto items=msg["items"].toInteger(-1),unknown=msg["unknown"].toInteger(-1),skipped=msg["skipped"].toInteger(-1);
        if(!error.isEmpty()||msg["version"].toInt()!=1||!ok||items<0||unknown<0||unknown>items||skipped<0||!msg["complete"].isBool()||msg["complete"].toBool()!=(!provisional&&unknown==0&&skipped==0)){
            contentsUnavailable(error.isEmpty()?QStringLiteral("Invalid archive contents response"):error.left(512));return;
        }
        const bool complete=msg["complete"].toBool();
        setField("size",complete?sizeText(QString::number(bytes)):(provisional?QStringLiteral("Known so far: %1"):QStringLiteral("Known: %1")).arg(sizeText(QString::number(bytes))));
        setField("allocated","Unavailable");
        auto text=QStringLiteral("%1 items").arg(QLocale().toString(items));
        if(provisional)text+=QStringLiteral(" · calculating…");else if(!complete)text+=QStringLiteral(" · incomplete");
        if(unknown)text+=QStringLiteral(" · %1 unknown sizes").arg(QLocale().toString(unknown));
        if(skipped)text+=QStringLiteral(" · %1 skipped archive entries").arg(QLocale().toString(skipped));
        setField("contentsStatus",text);setProperty("contentsState",provisional?"scanning":complete?"complete":"incomplete");
        setProperty("contentsApparent",QString::number(bytes));setProperty("contentsItems",items);
    }
    void mtpContentsLoading(bool waiting=false){
        if(closed||!virtualItem()||!folderItem())return;
        setField("size","Calculating…");setField("allocated","Unavailable");
        setField("contentsStatus",waiting?QStringLiteral("Waiting for another device contents calculation…"):QStringLiteral("Calculating device contents…"));
        fields.value("contentsStatus")->setToolTip(QStringLiteral("Reported device metadata only; not an atomic snapshot. Allocation on the device is unavailable. Foreground device operations take priority."));
        setProperty("contentsState","scanning");setProperty("contentsApparent",QVariant());setProperty("contentsItems",QVariant());
    }
    void mtpContentsResult(const QJsonObject&msg){
        if(closed||!virtualItem()||!folderItem())return;
        // Window's incremental receipt validator checked types, exact
        // token and monotonic accounting before delivering this snapshot.
        const auto bytes=msg["apparent"].toString();const auto items=msg["items"].toInteger();
        const auto unknown=msg["unknown"].toInteger(),skipped=msg["skipped"].toInteger();
        const bool done=msg["done"].toBool(),complete=msg["complete"].toBool();
        setField("size",complete?sizeText(bytes):(done?QStringLiteral("Known: %1"):QStringLiteral("Known so far: %1")).arg(sizeText(bytes)));
        setField("allocated","Unavailable");
        auto text=QStringLiteral("%1 items").arg(QLocale().toString(items));
        if(!done)text+=QStringLiteral(" · calculating…");else if(!complete)text+=QStringLiteral(" · incomplete");
        if(unknown)text+=QStringLiteral(" · %1 unknown sizes").arg(QLocale().toString(unknown));
        if(skipped)text+=QStringLiteral(" · %1 skipped or unreadable").arg(QLocale().toString(skipped));
        if(msg["limited"].toBool())text+=QStringLiteral(" · scan limit reached");
        setField("contentsStatus",text);setProperty("contentsState",!done?"scanning":complete?"complete":"incomplete");
        setProperty("contentsApparent",bytes);setProperty("contentsItems",items);
    }
    void virtualContentsUnavailable(const QString&message){
        if(!closed&&virtualItem()&&folderItem())contentsUnavailable(message);
    }
    void trashContentsLoading(){
        if(closed||!virtualItem()||!folderItem())return;
        setField("size","Calculating…");setField("allocated","Calculating…");
        setField("contentsStatus","Calculating contents…");
        fields.value("contentsStatus")->setToolTip(QStringLiteral("Metadata only. Symbolic links and mount points are not followed; hardlinked data is counted once."));
        setProperty("contentsState","scanning");setProperty("contentsApparent",QVariant());
        setProperty("contentsAllocated",QVariant());setProperty("contentsItems",QVariant());
    }
    void trashContentsResult(const QJsonObject&msg,const QString&error,bool provisional=false){
        if(closed||!virtualItem()||!folderItem())return;
        bool apparentOk=false,allocatedOk=false;
        const auto apparent=msg["apparent"].toString().toULongLong(&apparentOk),allocated=msg["allocated"].toString().toULongLong(&allocatedOk);
        const auto items=msg["items"].toInteger(-1),errors=msg["errors"].toInteger(-1);
        const bool limited=msg["limited"].toBool();
        if(!error.isEmpty()||msg["version"].toInt()!=1||!apparentOk||!allocatedOk||items<0||errors<0||
           !msg["limited"].isBool()||!msg["complete"].isBool()||msg["complete"].toBool()!=(!provisional&&errors==0&&!limited)){
            contentsUnavailable(error.isEmpty()?QStringLiteral("Invalid Trash contents response"):error.left(512));return;
        }
        const bool complete=msg["complete"].toBool();
        auto display=[complete,provisional](quint64 value){const auto size=sizeText(QString::number(value));return complete?size:(provisional?QStringLiteral("Known so far: %1"):QStringLiteral("Known: %1")).arg(size);};
        setField("size",display(apparent));setField("allocated",display(allocated));
        auto text=QStringLiteral("%1 items").arg(QLocale().toString(items));
        if(provisional)text+=QStringLiteral(" · calculating…");else if(!complete)text+=QStringLiteral(" · incomplete");
        if(errors)text+=QStringLiteral(" · %1 skipped or unreadable").arg(QLocale().toString(errors));
        if(limited)text+=QStringLiteral(" · scan limit reached (not all contents counted)");
        setField("contentsStatus",text);setProperty("contentsState",provisional?"scanning":complete?"complete":"incomplete");
        setProperty("contentsApparent",QString::number(apparent));setProperty("contentsAllocated",QString::number(allocated));setProperty("contentsItems",items);
    }
    void associationLoading(){
        associationType.clear();defaultAppName->setText("Checking…");defaultAppName->setToolTip({});changeApp->setEnabled(false);
    }
    void setAssociation(const QString&type,const QString&name,const QString&error){
        associationType=error.isEmpty()?type:QString();
        defaultAppName->setText(error.isEmpty()?(name.isEmpty()?QStringLiteral("No default application"):name):QStringLiteral("Unavailable"));
        defaultAppName->setToolTip(error.isEmpty()?type:error);
        changeApp->setEnabled(!associationType.isEmpty()&&!closed);
        setProperty("associationType",associationType);
    }
    ~FilePropertiesDialog()override{stopContents();}
protected:
    void closeEvent(QCloseEvent*e)override{closed=true;stopContents();QDialog::closeEvent(e);}
public:
    FilePropertiesDialog(QString path,const QJsonObject&snapshot,QWidget*parent)
        :QDialog(parent),target(std::move(path)){
        setObjectName("filePropertiesDialog");setWindowTitle("Properties");setAttribute(Qt::WA_DeleteOnClose);
        auto*outer=new QVBoxLayout(this);outer->setContentsMargins(12,10,12,10);outer->setSpacing(8);
        auto*header=new QHBoxLayout;header->setSpacing(10);headerIcon=new QLabel(this);headerIcon->setFixedSize(48,48);headerIcon->setAlignment(Qt::AlignCenter);header->addWidget(headerIcon,0,Qt::AlignTop);
        auto*name=new QLabel(this);name->setObjectName("property_name");name->setTextFormat(Qt::PlainText);name->setTextInteractionFlags(Qt::TextSelectableByMouse);name->setWordWrap(true);auto nameFont=name->font();nameFont.setWeight(QFont::DemiBold);if(nameFont.pointSizeF()>0)nameFont.setPointSizeF(nameFont.pointSizeF()*1.15);else if(nameFont.pixelSize()>0)nameFont.setPixelSize(qRound(nameFont.pixelSize()*1.15));name->setFont(nameFont);fields.insert("name",name);header->addWidget(name,1);outer->addLayout(header);
        auto*tabs=new QTabWidget(this);tabs->setObjectName("propertiesTabs");tabs->setDocumentMode(true);outer->addWidget(tabs,1);
        auto*general=scrollPage(tabs,"General");auto*form=new QFormLayout(general);generalForm=form;formStyle(form);
        auto field=[&](const QString&key,const QString&label){
            auto*v=new QLabel(general);v->setTextFormat(Qt::PlainText);v->setWordWrap(true);v->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);
            v->setObjectName("property_"+key);v->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);fields.insert(key,v);form->addRow(label,v);
        };
        form->addRow(heading("File details",general));field("location","Location:");field("kind","Type:");field("link","Link target:");
        defaultAppRow=new QWidget(general);auto*appLayout=new QHBoxLayout(defaultAppRow);appLayout->setContentsMargins(0,0,0,0);
        defaultAppName=new QLabel(defaultAppRow);defaultAppName->setObjectName("propertyDefaultApp");defaultAppName->setTextFormat(Qt::PlainText);defaultAppName->setWordWrap(true);defaultAppName->setTextInteractionFlags(Qt::TextSelectableByMouse);
        changeApp=new QPushButton("Change…",defaultAppRow);changeApp->setObjectName("changeDefaultApp");changeApp->setEnabled(false);changeApp->setToolTip("Change the default for all files of this type, not just this file.");
        appLayout->addWidget(defaultAppName,1);appLayout->addWidget(changeApp);form->addRow("Default application:",defaultAppRow);
        connect(changeApp,&QPushButton::clicked,this,[this]{if(changeDefault&&!associationType.isEmpty())changeDefault(associationType);});
        connect(this,&QDialog::finished,this,[this]{closed=true;stopContents();});
        form->addRow(heading("Storage",general));field("size","Size:");field("allocated","On disk:");field("contentsStatus","Contents:");fields.value("allocated")->setToolTip("Filesystem-allocated blocks; sparse or compressed files can occupy less space than their apparent size.");
        form->addRow(heading("Dates",general));field("modified","Modified:");field("accessed","Accessed:");field("changed","Metadata changed:");field("created","Created:");field("deleted","Deleted:");
        identifiersHeading=heading("File identifiers",general);form->addRow(identifiersHeading);field("links","Hard links:");field("identity","Device / inode:");

        auto*permissions=scrollPage(tabs,"Permissions");auto*perm=new QVBoxLayout(permissions);perm->setSpacing(8);
        explanation=hint({},permissions);explanation->setObjectName("permissionScope");perm->addWidget(explanation);
        accessSection=new QWidget(permissions);auto*accessLayout=new QVBoxLayout(accessSection);accessLayout->setContentsMargins(0,0,0,0);accessLayout->setSpacing(5);
        accessLayout->addWidget(heading("Access",accessSection));accessHelp=hint({},accessSection);accessLayout->addWidget(accessHelp);
        auto*presets=new QFormLayout;formStyle(presets);const QStringList rows{"Owner","Group / ACL mask","Others"};
        for(int r=0;r<3;++r){access[r]=new QComboBox(accessSection);access[r]->setObjectName(QString("permissionAccess%1").arg(r));access[r]->setAccessibleName(rows[r]+" access");access[r]->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);access[r]->setMinimumContentsLength(10);presets->addRow(rows[r]+":",access[r]);}
        accessLayout->addLayout(presets);
        advancedButton=new QToolButton(accessSection);advancedButton->setObjectName("advancedPermissions");advancedButton->setText("Advanced permissions");advancedButton->setCheckable(true);advancedButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);advancedButton->setArrowType(Qt::RightArrow);advancedButton->setAutoRaise(true);accessLayout->addWidget(advancedButton,0,Qt::AlignLeft);
        advanced=new QWidget(accessSection);auto*detail=new QVBoxLayout(advanced);detail->setContentsMargins(0,0,0,0);detail->setSpacing(6);
        auto*matrix=new QGridLayout;for(int c=0;c<3;++c){bitHeadings[c]=new QLabel(advanced);bitHeadings[c]->setWordWrap(true);bitHeadings[c]->setAlignment(Qt::AlignCenter);matrix->addWidget(bitHeadings[c],0,c+1);matrix->setColumnStretch(c+1,1);}
        for(int r=0;r<3;++r){matrix->addWidget(new QLabel(rows[r],advanced),r+1,0);for(int c=0;c<3;++c){
            auto*box=new QCheckBox(advanced);bits[r*3+c]=box;box->setObjectName(QString("permissionBit%1").arg(r*3+c));
            box->setAccessibleName(rows[r]+" "+QStringList{"read / list","write","execute / traverse"}[c]);matrix->addWidget(box,r+1,c+1,Qt::AlignHCenter);
        }}detail->addLayout(matrix);
        detail->addWidget(heading("Special permissions",advanced));
        const QStringList specials{"Set user ID","Set group ID","Sticky bit"};
        const QStringList specialHelp{"Set executable process effective user ID; use only intentionally.","Inherit directory group, or set executable process effective group ID.","On a directory, restrict deletion/rename of other users’ entries."};
        for(int i=0;i<3;++i){auto*box=new QCheckBox(specials[i],advanced);bits[9+i]=box;box->setObjectName(QString("permissionBit%1").arg(9+i));box->setToolTip(specialHelp[i]);detail->addWidget(box);}
        auto*octalForm=new QFormLayout;formStyle(octalForm);octal=new QLineEdit(advanced);octal->setObjectName("permissionOctal");octal->setMaxLength(4);octal->setValidator(new QRegularExpressionValidator(QRegularExpression("[0-7]{1,4}"),octal));octal->setAccessibleName("Exact octal permission mode");octalForm->addRow("Octal mode:",octal);detail->addLayout(octalForm);accessLayout->addWidget(advanced);advanced->hide();
        connect(advancedButton,&QToolButton::toggled,this,[this](bool open){advancedButton->setArrowType(open?Qt::DownArrow:Qt::RightArrow);advanced->setVisible(open);});
        auto*modeRow=new QHBoxLayout;modeStatus=hint({},accessSection);modeStatus->setObjectName("permissionModeStatus");modeRow->addWidget(modeStatus,1);resetMode=new QPushButton("Reset",accessSection);resetMode->setObjectName("resetPermissions");modeRow->addWidget(resetMode);applyMode=new QPushButton("Apply permissions",accessSection);applyMode->setObjectName("applyPermissions");modeRow->addWidget(applyMode);accessLayout->addLayout(modeRow);perm->addWidget(accessSection);
        ownershipSection=new QWidget(permissions);auto*ownLayout=new QVBoxLayout(ownershipSection);ownLayout->setContentsMargins(0,0,0,0);ownLayout->setSpacing(5);ownLayout->addWidget(heading("Ownership",ownershipSection));auto*ownership=new QFormLayout;formStyle(ownership);fieldOwner(ownership);ownLayout->addLayout(ownership);resetOwnership=new QPushButton("Reset ownership",ownershipSection);resetOwnership->setObjectName("resetOwnership");ownLayout->addWidget(resetOwnership,0,Qt::AlignRight);perm->addWidget(ownershipSection);
        for(int r=0;r<3;++r)connect(access[r],&QComboBox::currentIndexChanged,this,[this,r](int index){if(index<0)return;bool ok=false;auto mode=currentMode(&ok);if(!ok)mode=storedMode();const auto shift=6-3*r;mode=(mode&~(7u<<shift))|(unsigned(access[r]->currentData().toInt())<<shift);octal->setText(modeText(mode));});
        for(auto*box:bits)connect(box,&QCheckBox::toggled,this,[this]{unsigned mode=0;for(size_t i=0;i<bits.size();++i)if(bits[i]->isChecked())mode|=masks[i];octal->setText(modeText(mode));syncEnabled();});
        connect(octal,&QLineEdit::textChanged,this,[this]{bool ok=false;auto mode=currentMode(&ok);if(ok&&mode<=07777)syncBits(mode);syncEnabled();});
        connect(resetMode,&QPushButton::clicked,this,[this]{octal->setText(modeText(storedMode()));});
        connect(applyMode,&QPushButton::clicked,this,[this]{if(applyMode->isEnabled())perform("mode",octal->text());});
        connect(applyGroup,&QPushButton::clicked,this,[this]{if(applyGroup->isEnabled())perform("group",group->currentData().toString());});
        connect(applyOwner,&QPushButton::clicked,this,[this]{confirmOwner();});
        connect(resetOwnership,&QPushButton::clicked,this,[this]{group->setCurrentIndex(group->findData(data.value("gid").toString()));ownerId->setText(data.value("uid").toString());syncEnabled();});
        connect(group,&QComboBox::currentIndexChanged,this,[this]{if(octal)syncEnabled();});
        connect(ownerId,&QLineEdit::textChanged,this,[this]{if(octal)syncEnabled();});
        problem=new QLabel(permissions);problem->setTextFormat(Qt::PlainText);problem->setWordWrap(true);problem->setObjectName("propertiesProblem");problem->setTextInteractionFlags(Qt::TextSelectableByMouse);perm->addWidget(problem);perm->addStretch(1);
        auto*buttons=new QDialogButtonBox(QDialogButtonBox::Close,this);connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::close);outer->addWidget(buttons);
        // Enter in a permission/UID field is not implicit consent to mutate.
        for(auto*b:findChildren<QPushButton*>()){b->setAutoDefault(false);b->setDefault(false);}
        setSnapshot(snapshot);
    }
    void fieldOwner(QFormLayout*form){
        auto*ownerRow=new QWidget(this);auto*orow=new QHBoxLayout(ownerRow);orow->setContentsMargins(0,0,0,0);
        auto*ownerName=new QLabel(ownerRow);ownerName->setTextFormat(Qt::PlainText);ownerName->setWordWrap(true);ownerName->setTextInteractionFlags(Qt::TextSelectableByMouse);fields.insert("owner",ownerName);orow->addWidget(ownerName,1);
        ownerId=new QLineEdit(ownerRow);ownerId->setObjectName("ownerId");ownerId->setMaxLength(10);ownerId->setMaximumWidth(104);ownerId->setValidator(new QRegularExpressionValidator(QRegularExpression("[0-9]{1,10}"),ownerId));orow->addWidget(ownerId);
        applyOwner=new QPushButton("Change owner",ownerRow);applyOwner->setObjectName("changePropertyOwner");orow->addWidget(applyOwner);form->addRow("Owner:",ownerRow);
        auto*groupRow=new QWidget(this);auto*grow=new QHBoxLayout(groupRow);grow->setContentsMargins(0,0,0,0);
        group=new QComboBox(groupRow);group->setObjectName("propertyGroup");group->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);group->setMinimumContentsLength(8);grow->addWidget(group,1);applyGroup=new QPushButton("Change group",groupRow);applyGroup->setObjectName("changePropertyGroup");grow->addWidget(applyGroup);form->addRow("Group:",groupRow);
    }
    void setBusy(bool state){busy=state;syncEnabled();}
    void fail(const QString&error){pendingField.clear();pendingValue.clear();problem->setText(error.isEmpty()?QStringLiteral("Operation failed"):error);setBusy(false);}
    void setSnapshot(const QJsonObject&snapshot){
        const auto completedField=std::exchange(pendingField,QString()),requestedValue=std::exchange(pendingValue,QString());
        const auto oldMode=data.value("mode").toString();const auto draftMode=octal->text(),draftGroup=group->currentData().toString(),draftOwner=ownerId->text();
        const bool refreshing=!completedField.isEmpty();
        const bool keepMode=refreshing&&completedField!="mode"&&draftMode!=oldMode;
        const bool keepGroup=refreshing&&completedField!="group"&&!draftGroup.isEmpty()&&draftGroup!=data.value("gid").toString();
        const bool keepOwner=refreshing&&completedField!="owner"&&draftOwner!=data.value("uid").toString();
        QStringList notices;
        data=snapshot;editable=!virtualItem()&&data.value("editable").toBool();busy=false;rebuildAccess();setProperty("currentMode",data.value("mode").toString());
        QFileInfo fi(target);const auto shownName=virtualItem()?data.value("name").toString():fi.fileName().isEmpty()?target:fi.fileName();
        setField("name",shownName);setField("location",virtualItem()?data.value("location").toString():fi.absolutePath());
        auto mime=QMimeDatabase().mimeTypeForFile(shownName,QMimeDatabase::MatchExtension);auto icon=QIcon::fromTheme(folderItem()?QStringLiteral("folder"):mime.iconName());
        if(icon.isNull())icon=style()->standardIcon(folderItem()?QStyle::SP_DirIcon:QStyle::SP_FileIcon);headerIcon->setPixmap(icon.pixmap(QSize(40,40),devicePixelRatioF()));
        auto kind=data.value("kind").toString();if(kind=="File"){const auto type=QMimeDatabase().mimeTypeForFile(shownName,QMimeDatabase::MatchExtension);if(!type.comment().isEmpty())kind+=QStringLiteral(" — ")+type.comment();}setField("kind",kind);
        const bool folder=data.value("kind").toString()=="Folder";
        generalForm->setRowVisible(fields.value("contentsStatus"),folder);
        generalForm->setRowVisible(defaultAppRow,regularFile());
        generalForm->setRowVisible(fields.value("link"),data.value("kind").toString()=="Symbolic link"&&!virtualItem());
        generalForm->setRowVisible(fields.value("deleted"),!data.value("deletedDisplay").toString().isEmpty());
        generalForm->setRowVisible(identifiersHeading,!virtualItem());generalForm->setRowVisible(fields.value("identity"),!virtualItem());generalForm->setRowVisible(fields.value("links"),!virtualItem());
        for(const auto*key:{"accessed","changed","created"})generalForm->setRowVisible(fields.value(QString::fromLatin1(key)),!virtualItem());
        if(virtualItem()){
            stopContents();summaryStarted=false;setField("size",sizeText(data.value("size").toString()));setField("allocated","Unavailable");setField("contentsStatus","Not scanned (virtual folder)");
        }else if(!folder){
            stopContents();summaryStarted=false;
            setField("size",sizeText(data.value("size").toString()));setField("allocated",sizeText(data.value("allocated").toString()));
        }else if(!summaryStarted){
            setField("size","Calculating…");setField("allocated","Calculating…");setField("contentsStatus","Calculating contents…");
        }
        setField("modified",virtualItem()?(data.value("modifiedDisplay").toString().isEmpty()?QStringLiteral("Unavailable"):data.value("modifiedDisplay").toString()):timestamp(data.value("modified")));setField("deleted",data.value("deletedDisplay").toString());setField("accessed",timestamp(data.value("accessed")));setField("changed",timestamp(data.value("changed")));setField("created",timestamp(data.value("created")));setField("links",data.value("links").toString());setField("identity",data.value("dev").toString()+" / "+data.value("ino").toString());setField("link",!data.value("link").isString()?(data.value("kind").toString()=="Symbolic link"?QStringLiteral("Unavailable"):QStringLiteral("Not a symbolic link")):data.value("link").toString());setField("owner",data.value("owner").toString()+(data.value("uid").toString().isEmpty()?QString():QStringLiteral(" (UID %1)").arg(data.value("uid").toString())));
        const bool root=data.value("owner_editable").toBool();applyOwner->setVisible(root);ownerId->setVisible(root);ownerId->setText(data.value("uid").toString());ownerId->setReadOnly(!root);
        {QSignalBlocker block(group);group->clear();for(auto v:data.value("groups").toArray()){
            auto g=v.toObject();group->addItem(g["name"].toString()+QStringLiteral(" (%1)").arg(g["id"].toString()),g["id"].toString());
        }group->setCurrentIndex(group->findData(data.value("gid").toString()));}
        // Ownership and permission changes are separate operations. Do not
        // silently discard another control's draft when refreshed metadata
        // arrives. If the draft is no longer permissible, state that clearly.
        if(keepGroup){const int index=group->findData(draftGroup);if(editable&&index>=0)group->setCurrentIndex(index);else notices<<"Unapplied group is no longer available; current group shown.";}
        if(keepOwner){if(root)ownerId->setText(draftOwner);else notices<<"Unapplied owner is no longer editable; current owner shown.";}
        const auto actualMode=data.value("mode").toString();auto modeDraft=keepMode&&editable?draftMode:actualMode;
        if(keepMode&&editable&&(completedField=="owner"||completedField=="group")){
            bool valid=false;const unsigned requested=draftMode.toUInt(&valid,8),old=oldMode.toUInt(nullptr,8),actual=storedMode();
            // Preserve explicitly edited special bits, but do not silently
            // put back bits cleared by chown that the draft never changed.
            if(valid&&requested<=07777){const unsigned untouchedSpecial=07000u&~(requested^old);const unsigned rebased=(requested&~untouchedSpecial)|(actual&untouchedSpecial);
                if(rebased!=requested){modeDraft=modeText(rebased);notices<<"Unedited special mode bits were refreshed after the ownership change.";}}
        }
        if(keepMode&&!editable)notices<<"Unapplied permissions are no longer editable; current mode shown.";
        {QSignalBlocker b(octal);octal->setText(modeDraft);}bool draftOk=false;const auto bitsMode=modeDraft.toUInt(&draftOk,8);syncBits(draftOk&&bitsMode<=07777?bitsMode:storedMode());
        if(completedField=="mode"&&requestedValue.toUInt(nullptr,8)!=storedMode())notices<<QStringLiteral("Requested mode %1; filesystem applied %2.").arg(modeText(requestedValue.toUInt(nullptr,8)),actualMode);
        if((completedField=="owner"||completedField=="group")&&oldMode!=actualMode)notices<<QStringLiteral("Ownership change updated the actual mode from %1 to %2.").arg(oldMode,actualMode);
        if(completedField=="owner"&&requestedValue!=data.value("uid").toString())notices<<QStringLiteral("Requested owner differs from the refreshed ownership.");
        if(completedField=="group"&&requestedValue!=data.value("gid").toString())notices<<QStringLiteral("Requested group differs from the refreshed ownership.");
        accessSection->setVisible(!virtualItem());ownershipSection->setVisible(!virtualItem());
        if(storedMode()&07000)advancedButton->setChecked(true);
        auto scope=virtualItem()?data.value("readonlyReason").toString():editable?QStringLiteral("Changes affect this inode, never recursively. Ownership changes may clear special mode bits according to Linux rules."):data.value("kind").toString()=="Symbolic link"?QStringLiteral("Link metadata is shown read-only without following or changing its target."):QStringLiteral("The current account cannot change these permissions; no automatic elevation is performed.");
        if(editable&&data.value("kind").toString()=="File"&&data.value("links").toString().toULongLong()>1)scope+=QStringLiteral(" This file has %1 hard links: every name sharing this inode is affected.").arg(data.value("links").toString());
        explanation->setText(scope);problem->setText(notices.join(QChar('\n')));syncEnabled();
    }
};
