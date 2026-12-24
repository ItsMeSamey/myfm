#pragma once
#include <QtWidgets>
#include <QJsonObject>
#include <QJsonArray>
#include <QMimeDatabase>
#include <array>
#include <limits>
#include <utility>
#include <functional>

// The view has no filesystem access: snapshot and mutations run on the
// backend process, and every mutation carries the original inode identity.
class FilePropertiesDialog final : public QDialog {
    QString target;
    QJsonObject data;
    QHash<QString,QLabel*> fields;
    QLineEdit *octal=nullptr,*ownerId=nullptr;
    QComboBox *group=nullptr;
    QPushButton *applyMode=nullptr,*applyGroup=nullptr,*applyOwner=nullptr;
    QLabel *problem=nullptr,*explanation=nullptr;
    std::array<QCheckBox*,12> bits{};
    bool editable=false,busy=false;
    static constexpr std::array<unsigned,12> masks={0400,0200,0100,0040,0020,0010,0004,0002,0001,04000,02000,01000};
    static QString timestamp(const QJsonValue&v){
        bool ok=false;auto n=v.toString().toLongLong(&ok);return ok?QLocale().toString(QDateTime::fromSecsSinceEpoch(n),QLocale::ShortFormat):QStringLiteral("Unavailable");
    }
    static QString sizeText(const QString&s){
        bool ok=false;auto n=s.toULongLong(&ok);
        return ok?QLocale().formattedDataSize(qint64(qMin(n,qulonglong(std::numeric_limits<qint64>::max()))))+QStringLiteral(" (%1 bytes)").arg(QLocale().toString(n)):QStringLiteral("Unavailable");
    }
    unsigned currentMode(bool*ok=nullptr)const{return octal->text().toUInt(ok,8);}
    void syncEnabled(){
        for(auto*b:bits)b->setEnabled(editable&&!busy);
        octal->setEnabled(editable&&!busy);
        group->setEnabled(editable&&!busy);
        ownerId->setEnabled(data["owner_editable"].toBool()&&!busy);
        bool ok=false;auto mode=currentMode(&ok);
        applyMode->setEnabled(editable&&!busy&&ok&&mode<=07777&&mode!=data["mode"].toString().toUInt(nullptr,8));
        applyGroup->setEnabled(editable&&!busy&&!group->currentData().toString().isEmpty()&&group->currentData().toString()!=data["gid"].toString());
        bool ownerOk=false;auto uid=ownerId->text().toUInt(&ownerOk);
        applyOwner->setEnabled(data["owner_editable"].toBool()&&!busy&&ownerOk&&uid!=std::numeric_limits<unsigned>::max()&&ownerId->text()!=data["uid"].toString());
    }
    void syncBits(unsigned mode){for(size_t i=0;i<bits.size();++i){QSignalBlocker b(bits[i]);bits[i]->setChecked(mode&masks[i]);}}
    void setField(const QString&key,const QString&value){if(auto*label=fields.value(key))label->setText(value);}
    void perform(const QString&field,const QString&value){
        if(!change||busy)return;
        problem->clear();setBusy(true);
        change(field,value,data);
    }
public:
    std::function<void(QString,QString,QJsonObject)> change;
    FilePropertiesDialog(QString path,const QJsonObject&snapshot,QWidget*parent)
        :QDialog(parent),target(std::move(path)){
        setObjectName("filePropertiesDialog");setWindowTitle("Properties");setAttribute(Qt::WA_DeleteOnClose);
        auto*outer=new QVBoxLayout(this);auto*tabs=new QTabWidget(this);tabs->setObjectName("propertiesTabs");outer->addWidget(tabs);
        auto*general=new QWidget(tabs);auto*form=new QFormLayout(general);form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        auto field=[&](const QString&key,const QString&label){
            auto*v=new QLabel(general);v->setTextFormat(Qt::PlainText);v->setWordWrap(true);v->setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);
            v->setMinimumWidth(150);fields.insert(key,v);form->addRow(label,v);
        };
        field("name","Name:");field("location","Location:");field("kind","Type:");field("size","Size:");field("allocated","Allocated size:");
        field("modified","Modified:");field("accessed","Accessed:");field("changed","Metadata changed:");field("created","Created:");field("links","Hard links:");field("identity","Device / inode:");field("link","Link target:");
        tabs->addTab(general,"General");
        auto*permissions=new QWidget(tabs);auto*perm=new QVBoxLayout(permissions);
        explanation=new QLabel(permissions);explanation->setWordWrap(true);explanation->setTextFormat(Qt::PlainText);perm->addWidget(explanation);
        auto*ownership=new QFormLayout;fieldOwner(ownership);perm->addLayout(ownership);
        auto*matrix=new QGridLayout;matrix->addWidget(new QLabel("Read"),0,1);matrix->addWidget(new QLabel("Write"),0,2);matrix->addWidget(new QLabel("Execute / traverse"),0,3);
        const QStringList rows{"Owner","Group","Others"};
        for(int r=0;r<3;++r){matrix->addWidget(new QLabel(rows[r]),r+1,0);for(int c=0;c<3;++c){
            auto*box=new QCheckBox(permissions);bits[r*3+c]=box;box->setObjectName(QString("permissionBit%1").arg(r*3+c));
            box->setAccessibleName(rows[r]+" "+QStringList{"read","write","execute / traverse"}[c]);matrix->addWidget(box,r+1,c,Qt::AlignHCenter);
        }}
        perm->addLayout(matrix);
        auto*special=new QHBoxLayout;
        const QStringList specials{"Set user ID","Set group ID","Sticky bit"};
        for(int i=0;i<3;++i){auto*box=new QCheckBox(specials[i],permissions);bits[9+i]=box;box->setObjectName(QString("permissionBit%1").arg(9+i));special->addWidget(box);}
        perm->addLayout(special);
        auto*modeRow=new QHBoxLayout;modeRow->addWidget(new QLabel("Octal mode:"));octal=new QLineEdit(permissions);octal->setObjectName("permissionOctal");octal->setMaxLength(4);octal->setValidator(new QRegularExpressionValidator(QRegularExpression("[0-7]{1,4}"),octal));modeRow->addWidget(octal);applyMode=new QPushButton("Apply permissions",permissions);applyMode->setObjectName("applyPermissions");modeRow->addWidget(applyMode);perm->addLayout(modeRow);
        for(auto*box:bits)connect(box,&QCheckBox::toggled,this,[this]{unsigned mode=0;for(size_t i=0;i<bits.size();++i)if(bits[i]->isChecked())mode|=masks[i];octal->setText(QString::number(mode,8).rightJustified(4,'0'));syncEnabled();});
        connect(octal,&QLineEdit::textChanged,this,[this]{bool ok=false;auto mode=currentMode(&ok);if(ok&&mode<=07777)syncBits(mode);syncEnabled();});
        connect(applyMode,&QPushButton::clicked,this,[this]{perform("mode",octal->text());});
        connect(applyGroup,&QPushButton::clicked,this,[this]{perform("group",group->currentData().toString());});
        connect(applyOwner,&QPushButton::clicked,this,[this]{perform("owner",ownerId->text());});
        connect(group,&QComboBox::currentIndexChanged,this,[this]{if(octal)syncEnabled();});
        connect(ownerId,&QLineEdit::textChanged,this,[this]{if(octal)syncEnabled();});
        problem=new QLabel(permissions);problem->setTextFormat(Qt::PlainText);problem->setWordWrap(true);problem->setObjectName("propertiesProblem");problem->setTextInteractionFlags(Qt::TextSelectableByMouse);perm->addWidget(problem);perm->addStretch(1);
        tabs->addTab(permissions,"Permissions");
        auto*buttons=new QDialogButtonBox(QDialogButtonBox::Close,this);connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::close);outer->addWidget(buttons);
        setSnapshot(snapshot);
    }
    void fieldOwner(QFormLayout*form){
        auto*ownerRow=new QWidget(this);auto*orow=new QHBoxLayout(ownerRow);orow->setContentsMargins(0,0,0,0);
        auto*ownerName=new QLabel(ownerRow);ownerName->setTextFormat(Qt::PlainText);ownerName->setTextInteractionFlags(Qt::TextSelectableByMouse);fields.insert("owner",ownerName);orow->addWidget(ownerName,1);
        ownerId=new QLineEdit(ownerRow);ownerId->setObjectName("ownerId");ownerId->setMaxLength(10);ownerId->setMaximumWidth(104);ownerId->setValidator(new QRegularExpressionValidator(QRegularExpression("[0-9]{1,10}"),ownerId));orow->addWidget(ownerId);
        applyOwner=new QPushButton("Change owner",ownerRow);orow->addWidget(applyOwner);form->addRow("Owner:",ownerRow);
        auto*groupRow=new QWidget(this);auto*grow=new QHBoxLayout(groupRow);grow->setContentsMargins(0,0,0,0);
        group=new QComboBox(groupRow);group->setObjectName("propertyGroup");grow->addWidget(group,1);applyGroup=new QPushButton("Change group",groupRow);grow->addWidget(applyGroup);form->addRow("Group:",groupRow);
    }
    void setBusy(bool state){busy=state;syncEnabled();}
    void fail(const QString&error){problem->setText(error.isEmpty()?QStringLiteral("Operation failed"):error);setBusy(false);}
    void setSnapshot(const QJsonObject&snapshot){
        data=snapshot;editable=data["editable"].toBool();busy=false;setProperty("currentMode",data["mode"].toString());
        QFileInfo fi(target);setField("name",fi.fileName().isEmpty()?target:fi.fileName());setField("location",fi.absolutePath());
        auto kind=data["kind"].toString();if(kind=="File"){const auto type=QMimeDatabase().mimeTypeForFile(fi.fileName(),QMimeDatabase::MatchExtension);kind+=QStringLiteral(" — ")+type.comment();}setField("kind",kind);
        setField("size",sizeText(data["size"].toString())+(data["kind"].toString()=="Folder"?" (directory entry; use Live Disk Usage for total contents)":""));
        setField("allocated",sizeText(data["allocated"].toString()));setField("modified",timestamp(data["modified"]));setField("accessed",timestamp(data["accessed"]));setField("changed",timestamp(data["changed"]));setField("created",timestamp(data["created"]));setField("links",data["links"].toString());setField("identity",data["dev"].toString()+" / "+data["ino"].toString());setField("link",data["link"].isNull()?QStringLiteral("Not a symbolic link"):data["link"].toString());setField("owner",data["owner"].toString());
        const bool root=data["owner_editable"].toBool();applyOwner->setVisible(root);ownerId->setText(data["uid"].toString());ownerId->setReadOnly(!root);
        {QSignalBlocker block(group);group->clear();for(auto v:data["groups"].toArray()){
            auto g=v.toObject();group->addItem(g["name"].toString()+QStringLiteral(" (%1)").arg(g["id"].toString()),g["id"].toString());
        }group->setCurrentIndex(group->findData(data["gid"].toString()));}
        {QSignalBlocker b(octal);octal->setText(data["mode"].toString());}syncBits(data["mode"].toString().toUInt(nullptr,8));
        explanation->setText(editable?QStringLiteral("Changes apply only to this item, not recursively. Ownership changes may clear special mode bits according to Linux rules."):data["kind"].toString()=="Symbolic link"?QStringLiteral("Symbolic link permissions are shown without following or altering its target."):QStringLiteral("The current account cannot change these permissions; no automatic elevation is performed."));
        problem->clear();syncEnabled();
    }
};
