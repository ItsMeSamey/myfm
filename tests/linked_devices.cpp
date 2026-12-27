// Exercise the production device resolver and streaming engine without a real account.
#define MYFM_DEVICE_TEST
#include "../ui/linked_devices.cpp"
#include <cassert>

int main() {
    using namespace LinkedDevices;
    assert(valid(root) && valid("devices:/Phone/DCIM"));
    assert(!valid("devices:/../etc") && !valid("devices://home") && !valid("devices:/a\\b"));
    assert(up("devices:/Phone")==root && up("devices:/Phone/DCIM")=="devices:/Phone");
    QTemporaryDir localDir;
    assert(localDir.isValid());
    QHash<QString,QByteArray> files;
    QSet<QString> dirs{"Phone","Phone/Docs","Phone/Photos"};
    bool corrupt=false;
    int maxWrite=0;
    auto entry=[&](const QString &id){
        const bool dir=dirs.contains(id);
        return QJsonObject{{"name",id.section('/',-1)},{"id",id},{"mime",dir?directory:QString("text/plain")},
                           {"writable",id!="Phone"},{"size",dir?0:files.value(id).size()}};
    };
    request=[&](QJsonObject query) -> QByteArray {
        auto op=query["op"].toString(),id=query["id"].toString();
        const auto pos=query["offset"].toInteger();
        if (op=="roots" || op=="list") {
            QJsonArray rows;
            for (const auto &path:dirs.values()+files.keys())
                if (path.section('/',0,-2)==id) rows<<entry(path);
            return QJsonDocument(rows).toJson();
        }
        QJsonObject result;
        if (op=="stat") result=entry(id);
        else if (op=="create") {
            auto path=id+"/"+query["name"].toString();
            require(!files.contains(path)&&!dirs.contains(path),"exists");
            if (query["mime"]==directory) dirs.insert(path); else files[path]={};
            result=entry(path);
        } else if (op=="write") {
            const auto bytes=QByteArray::fromHex(query["hex"].toString().toLatin1());
            maxWrite=qMax(maxWrite,int(bytes.size()));
            assert(files[id].size()==pos);
            files[id]+=bytes;
            result={{"written",bytes.size()}};
        } else if (op=="read") {
            auto bytes=files.value(id).mid(pos,query["length"].toInteger());
            if (corrupt && !bytes.isEmpty()) bytes[0]='!';
            return bytes;
        } else if (op=="delete") {
            require(dirs.remove(id)||files.remove(id),"missing");
            result={{"ok",true}};
        } else throw QStringLiteral("Unexpected operation");
        return QJsonDocument(result).toJson();
    };
    assert(list(root).names==QStringList{"Phone"});
    const auto docs=root+"Phone/Docs",photos=root+"Phone/Photos";
    const auto source=localDir.filePath("nested");
    assert(QDir().mkpath(source+"/empty"));
    const QByteArray content(700000,'a');
    QFile input(source+"/test");
    assert(input.open(QIODevice::WriteOnly) && input.write(content)==content.size());
    input.close();
    assert(transfer({source},docs,false).isEmpty() && maxWrite==block);
    assert(files.value("Phone/Docs/nested/test")==content && dirs.contains("Phone/Docs/nested/empty"));
    assert(!transfer({source},docs,true).isEmpty() && input.exists());
    assert(!transfer({docs+"/nested"},docs+"/nested/empty",false).isEmpty());
    assert(transfer({docs+"/nested"},photos,true).isEmpty());
    assert(!dirs.contains("Phone/Docs/nested"));
    QTemporaryDir out;
    assert(transfer({photos+"/nested"},out.path(),false).isEmpty());
    QFile received(out.filePath("nested/test"));
    assert(received.open(QIODevice::ReadOnly) && received.readAll()==content);
    corrupt=true;
    assert(!transfer({source},docs,true).isEmpty());
    assert(input.exists() && !dirs.contains("Phone/Docs/nested"));
    assert(!transfer({source},docs,false,{{docs,"other"}}).isEmpty());
    puts("Devices discovery, nested transfer, move verification, rollback and stale identity passed");
}
