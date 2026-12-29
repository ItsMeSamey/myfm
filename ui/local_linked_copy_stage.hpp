#pragma once
#include "core_worker.hpp"
#include "retained_linked_browse.hpp"
#include <QtEndian>

namespace RetainedLinkedBrowse {
// One native local destination worker per explicit copy. It reuses the
// existing Rust held Stage/no-replace implementation; Qt never opens or
// publishes the destination itself. The GUI supplies the existing exact
// VirtualDropPin receipt of its selected destination directory.
class LocalCopyStage final {
    QProcess process;bool begun=false,committed=false,retired=false,joinedCleanly=false;
    std::optional<CopyIdentity> original;quint64 durableOffset=0;QString committedSha;
    std::function<void(quint64,quint64)> progress;
    static constexpr int HEADER_MAX=65536,RAW_MAX=262144;
    static void active(const Admission &a){require(!a||a(),"Linked copy cancelled");}
    static int remaining(const QDeadlineTimer&t){return int(qBound(qint64(0),t.remainingTime(),qint64(100)));}
    QByteArray exact(int count,QDeadlineTimer &timer,const Admission&a){QByteArray result;result.reserve(count);while(result.size()<count){active(a);require(!timer.hasExpired(),"Linked local stage timed out");if(process.bytesAvailable()){auto bytes=process.read(count-result.size());require(!bytes.isEmpty(),"Linked local stage truncated");result+=bytes;continue;}require(process.state()!=QProcess::NotRunning,"Linked local stage ended");process.waitForReadyRead(remaining(timer));}return result;}
    QJsonObject exchange(const QJsonObject&header,const QByteArray &raw,const Admission&a){
        active(a);QDeadlineTimer timer(20000);auto data=QJsonDocument(header).toJson(QJsonDocument::Compact);require(!data.isEmpty()&&data.size()<=HEADER_MAX&&raw.size()<=RAW_MAX,"Invalid local linked stage frame");
        QByteArray frame(4,Qt::Uninitialized);qToBigEndian<quint32>(data.size(),frame.data());frame+=data;QByteArray prefix(4,Qt::Uninitialized);qToBigEndian<quint32>(raw.size(),prefix.data());frame+=prefix;frame+=raw;
        require(process.write(frame)==frame.size(),"Linked local stage write uncertain");while(process.bytesToWrite()){active(a);require(!timer.hasExpired()&&process.state()!=QProcess::NotRunning,"Linked local stage write uncertain");process.waitForBytesWritten(remaining(timer));}
        auto h=exact(4,timer,a);const auto n=qFromBigEndian<quint32>(h.constData());require(n>0&&n<=HEADER_MAX,"Invalid linked stage reply bound");QJsonParseError err;auto result=QJsonDocument::fromJson(exact(int(n),timer,a),&err);require(err.error==QJsonParseError::NoError&&result.isObject(),"Invalid linked stage reply");auto r=exact(4,timer,a);require(qFromBigEndian<quint32>(r.constData())==0,"Unexpected local linked payload");return result.object();
    }
    bool stop(){
        if(retired)return joinedCleanly;retired=true;process.closeWriteChannel();bool forced=false;
        if(process.state()!=QProcess::NotRunning&&!process.waitForFinished(1000)){forced=true;process.terminate();if(!process.waitForFinished(1000)){process.kill();process.waitForFinished(1000);}}
        joinedCleanly=!forced&&process.state()==QProcess::NotRunning&&process.exitStatus()==QProcess::NormalExit&&process.exitCode()==0;
        return joinedCleanly;
    }
    static QJsonObject identity(const CopyIdentity&i){return {{"selection",i.selection.selection},{"session",i.session},{"original_operation",i.originalOperation},{"guard",i.guard},{"item",i.item},{"token",i.token},{"version",i.version},{"size",qint64(i.size)}};}
public:
    LocalCopyStage(const QString&core,const QJsonObject&destination,const QString&name,std::function<void(quint64,quint64)> observe,const Admission&a):progress(std::move(observe)){
        process.setProgram(core);process.setArguments(CoreWorker::args({"linked-copy-stage"}));process.start();require(process.waitForStarted(3000),"Linked local stage worker unavailable");
        try{const auto receipt=exchange({{"kind","init"},{"destination",destination},{"name",name}},{},a);require(receipt.size()==1&&receipt.value("kind")=="ready","Linked destination selection refused");}
        catch(...){stop();const auto reason=QString::fromUtf8(process.readAllStandardError().left(512)).trimmed();
            // Exact pre-source local rejection only, never infer a failed publication from stderr.
            if(reason=="Destination already exists"||reason=="Linked copy destination changed"||reason=="Invalid linked filename"||reason=="Invalid selected linked filename"||reason=="Cannot confirm destination absence")throw Error{reason};throw;}
    }
    ~LocalCopyStage(){stop();}
    LocalCopyStage(const LocalCopyStage&)=delete;LocalCopyStage&operator=(const LocalCopyStage&)=delete;
    CopySink sink(const Admission&a){
        return {
            [this,a](const CopyIdentity&i){try{require(!begun&&!committed&&!retired,"Linked destination already begun");auto exact=identity(i);auto r=exchange({{"kind","begin"},{"identity",exact}},{},a);begun=r.size()==1&&r.value("kind")=="begun";if(begun)original=i;return begun;}catch(...){stop();return false;}},
            [this,a](const CopyIdentity&i,quint64 offset,const QByteArray&bytes)->std::optional<quint64>{try{require(begun&&!committed&&!retired&&original&&*original==i&&offset==durableOffset&&offset<=i.size&&!bytes.isEmpty()&&quint64(bytes.size())<=i.size-offset,"Linked destination stage changed");auto r=exchange({{"kind","block"},{"offset",qint64(offset)},{"length",qint64(bytes.size())}},bytes,a);const auto stored=r.value("offset").toInteger(-1);require(r.size()==2&&r.value("kind")=="stored"&&stored>=0&&quint64(stored)==offset+quint64(bytes.size()),"Linked destination progress uncertain");durableOffset=quint64(stored);if(progress)progress(durableOffset,i.size);return durableOffset;}catch(...){stop();return {};}},
            [this,a](const CopyReceipt&r){try{require(begun&&!committed&&!retired&&original&&*original==r.identity&&r.bytes==durableOffset&&r.bytes==r.identity.size,"Linked destination stage changed");auto receipt=exchange({{"kind","commit"},{"sha256",r.sha256},{"size",qint64(r.bytes)},{"eof",true}},{},a);committed=receipt.size()==3&&receipt.value("kind")=="committed"&&receipt.value("size").toInteger(-1)==qint64(r.bytes)&&receipt.value("sha256")==r.sha256;if(committed)committedSha=r.sha256;return committed?CommitDisposition::Committed:CommitDisposition::Uncertain;}catch(...){stop();return CommitDisposition::Uncertain;}},
            [this](const CopyReceipt&r){try{require(committed&&!retired&&original&&*original==r.identity&&r.sha256==committedSha&&r.bytes==durableOffset,"Linked destination commit absent");auto receipt=exchange({{"kind","settle"},{"source_cleanup_confirmed",r.sourceCleanupConfirmed}},{},{});const bool acknowledged=receipt.size()==3&&receipt.value("kind")=="settled"&&receipt.value("local_committed")==true&&receipt.value("source_cleanup_confirmed")==r.sourceCleanupConfirmed;const bool joined=stop();return acknowledged&&r.sourceCleanupConfirmed&&joined;}catch(...){stop();return false;}}
        };
    }
};
}
