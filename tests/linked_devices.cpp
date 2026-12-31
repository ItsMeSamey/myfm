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
    bool corrupt=false,digestEnabled=false;
    QString digestFault;
    int maxWrite=0,digestCalls=0,readCalls=0;
    auto sha=[](const QByteArray &bytes){return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());};
    auto entry=[&](const QString &id,bool withDigest=false){
        const bool dir=dirs.contains(id);
        QJsonObject row{{"name",id.section('/',-1)},{"id",id},{"mime",dir?directory:QString("text/plain")},
                           {"writable",id!="Phone"},{"size",dir?0:files.value(id).size()}};
        if(digestEnabled&&withDigest&&!dir)row["digestVersion"]=sha(files.value(id));
        if(withDigest&&digestFault=="destination-size"&&id.endsWith("/bad-size.txt")&&!files.value(id).isEmpty())
            row["size"]=files.value(id).size()+1;
        return row;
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
        if (op=="stat") result=entry(id,true);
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
        } else if (op=="digest") {
            ++digestCalls;const auto bytes=files.value(id);
            assert(digestEnabled&&query["size"].toInteger()==bytes.size()&&query["version"]==sha(bytes));
            if(digestFault=="unavailable")throw QStringLiteral("Device unavailable");
            result={{"id",id},{"size",bytes.size()},{"version",query["version"]},{"sha256",sha(bytes)}};
            if(digestFault=="sha")result["sha256"]=QString(64,'b');
            if(digestFault=="version")result["version"]=QString(64,'b');
            if(digestFault=="id")result["id"]="other";
            if(digestFault=="size")result["size"]=bytes.size()+1;
            if(digestFault=="fields")result["extra"]=true;
            if(digestFault=="post-change")files[id]=QByteArray(bytes.size(),'!');
        } else if (op=="read") {
            ++readCalls;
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
    // Exact copy destination receipt replaces all readback chunks, not the
    // source SHA or write accounting. An advertised failure never downgrades.
    corrupt=false;digestEnabled=true;readCalls=0;
    QFile digest(localDir.filePath("digest.txt"));assert(digest.open(QIODevice::WriteOnly));
    assert(digest.write("digest fixture")==14);digest.close();
    assert(transfer({digest.fileName()},docs,false).isEmpty());
    assert(digestCalls==1&&readCalls==0&&files.value("Phone/Docs/digest.txt")=="digest fixture");
    for(const auto &fault:{"sha","version","id","size","fields","unavailable","post-change"}){
        QFile bad(localDir.filePath(QString("bad-")+fault+".txt"));
        assert(bad.open(QIODevice::WriteOnly));assert(bad.write("bad")==3);bad.close();
        digestFault=fault;
        assert(!transfer({bad.fileName()},docs,false).isEmpty());
        assert(bad.exists()&&!files.contains("Phone/Docs/"+QFileInfo(bad.fileName()).fileName())&&readCalls==0);
    }
    assert(digestCalls==8);
    digestFault="destination-size";
    QFile wrongSize(localDir.filePath("bad-size.txt"));assert(wrongSize.open(QIODevice::WriteOnly));
    assert(wrongSize.write("bad")==3);wrongSize.close();
    assert(!transfer({wrongSize.fileName()},docs,false).isEmpty());
    assert(wrongSize.exists()&&!files.contains("Phone/Docs/bad-size.txt")&&digestCalls==8&&readCalls==0);
    digestFault.clear();
    QFile moved(localDir.filePath("moved-digest.txt"));
    assert(moved.open(QIODevice::WriteOnly));assert(moved.write("move")==4);moved.close();
    assert(transfer({moved.fileName()},docs,true).isEmpty());
    assert(!moved.exists()&&files.value("Phone/Docs/moved-digest.txt")=="move"&&digestCalls==8&&readCalls==1);
    // Malformed advertisement is neither a digest nor an old peer; reject.
    assert(!entry("Phone/Docs/digest.txt").contains("digestVersion"));
    auto badCapability=entry("Phone/Docs/digest.txt",true);
    for(const auto &f:{"version","size","dir","trash"}){
        auto row=badCapability;
        if(QString::fromLatin1(f)=="version")row["digestVersion"]="bad";
        if(QString::fromLatin1(f)=="size")row["size"]=digestMax+1;
        if(QString::fromLatin1(f)=="dir")row["mime"]=directory;
        if(QString::fromLatin1(f)=="trash")row["trashed"]=true;
        bool refused=false;
        try{parse(row,docs);}catch(const QString &){refused=true;}
        assert(refused);
    }
    // Absence of capability retains ordinary verified readback.
    digestEnabled=false;
    QFile legacy(localDir.filePath("legacy-digest.txt"));assert(legacy.open(QIODevice::WriteOnly));
    assert(legacy.write("legacy")==6);legacy.close();
    assert(transfer({legacy.fileName()},docs,false).isEmpty());
    assert(digestCalls==8&&readCalls==2);
    QString peer="account_device",folder=peer+".docs",last;
    const auto bin=root+"Phone/Trash",item=docs+"/Notes",discarded=bin+"/Notes";
    bool trashed=false,removed=false;
    int calls=0;
    request=[&](QJsonObject q)->QByteArray {
        ++calls;
        const auto op=q["op"].toString(),id=q["id"].toString();
        QJsonArray rows;
        auto add=[&](QString label,QString key,bool write,bool inTrash=false) {
            rows.append(QJsonObject{{"name",label},{"id",key},{"mime",directory},
                {"writable",write},{"trashed",inTrash},{"trash",write&&!inTrash}});
        };
        if (op=="roots") add("Phone",peer,false);
        else if (op=="list") {
            if (id==peer) { add("Docs",folder,true);add("Trash",peer+".trash",false); }
            else if (id==folder) { if (!trashed&&!removed) add("Notes",peer+".notes",true); }
            else if (id==peer+".trash") { if (trashed&&!removed) add("Notes",peer+".discarded",true,true); }
            else throw QStringLiteral("Stale handle");
        } else {
            if (op=="trash") {assert(id==peer+".notes");trashed=true;}
            else if (op=="restore") {assert(id==peer+".discarded");trashed=false;}
            else {assert(op=="delete"&&id==peer+".discarded");removed=true;}
            last=op;
            return QJsonDocument(QJsonObject{{"ok",true}}).toJson();
        }
        return QJsonDocument(rows).toJson();
    };
    auto listing=list(docs);
    assert(calls==3 && listing.trashable.contains(item));
    calls=0;
    assert(list(docs,listing.folders.value(docs)).names==listing.names && calls==1);
    folder=peer+".new";
    const auto refreshed=list(docs,listing.folders.value(docs));
    assert(refreshed.folder==folder);
    assert(!changeItems({item},"trash",{{item,"wrong"}}).isEmpty() && last.isEmpty());
    assert(changeItems({item},"trash",listing.ids).isEmpty() && last=="trash");
    const auto trash=list(bin);
    assert(trash.trash && !trash.writable && trash.removable.contains(discarded));
    assert(!changeItems({discarded},"trash").isEmpty() && last=="trash");
    assert(changeItems({discarded},"restore",trash.ids).isEmpty() && last=="restore");
    assert(!changeItems({item},"restore").isEmpty() && last=="restore");
    assert(changeItems({item},"trash").isEmpty());
    assert(changeItems({discarded},"delete").isEmpty() && removed && list(bin).names.isEmpty());
    peer="another_device"; folder=peer+".docs";
    assert(!list(docs,refreshed.folders.value(docs)).error.isEmpty());
    // Exact bounded request only for an advertised validated receipt.
    const QString v=QString(64,'a'), validPeer=QString(64,'a')+"_"+QString(64,'b'),
        id=validPeer+".image";
    // Existing peers omit the capability. Malformed/directory receipts
    // must not reach the visible-thumbnail producer either.
    request=[&](QJsonObject q)->QByteArray {
        assert(q["op"]=="list" && q["id"]==validPeer+".folder");
        QJsonArray rows;
        for(auto name:{"legacy.png","wrong.png","image.png","directory"}){
            const auto label=QString::fromLatin1(name);const bool dir=label=="directory";
            QJsonObject row{{"name",label},{"id",validPeer+"."+label.section('.',0,0)},
                {"mime",dir?directory:QString("image/png")},{"writable",false},{"size",dir?0:100}};
            if(label=="wrong.png")row["thumbnailVersion"]="bad";
            if(label=="image.png"||dir)row["thumbnailVersion"]=v;
            rows.append(row);
        }
        return QJsonDocument(rows).toJson();
    };
    const auto capabilities=list(docs,{validPeer+".folder",false});
    assert(capabilities.error.isEmpty() && capabilities.names.size()==4);
    assert(capabilities.thumbnailVersions.size()==1 && capabilities.thumbnailVersions.value(docs+"/image.png")==v);
    assert(!capabilities.thumbnailVersions.contains(docs+"/legacy.png"));
    // Variable MIME hints use the same little-endian packed row/name arena
    // consumed by Rust; fixed 32-byte records and low flags stay unchanged.
    auto packetHints=[](const QByteArray&packet){
        QHash<QByteArray,QByteArray> hints;
        const auto*raw=reinterpret_cast<const uchar*>(packet.constData());
        const auto rows=qFromLittleEndian<quint32>(raw);
        const auto arena=4+qsizetype(rows)*32;assert(arena<=packet.size());
        for(quint32 i=0;i<rows;++i){
            const auto*r=raw+4+32*i;const auto offset=qFromLittleEndian<quint32>(r+16),
                len=qFromLittleEndian<quint32>(r+20),flags=qFromLittleEndian<quint32>(r+24);
            assert(arena+offset+len+(flags>>8)<=packet.size());
            hints.insert(packet.mid(arena+offset,len),packet.mid(arena+offset+len,flags>>8));
            assert(!(flags&1)||!(flags>>8));
        }
        return hints;
    };
    const auto hints=packetHints(capabilities.packet);
    assert(hints.value("legacy.png")=="image/png" && hints.value("wrong.png")=="image/png" &&
           hints.value("image.png")=="image/png" && hints.contains("directory") && hints.value("directory").isEmpty());
    request=[&](QJsonObject q)->QByteArray{
        assert(q["op"]=="list" && q["id"]==validPeer+".folder");
        QJsonArray rows;for(const auto&pair:QList<QPair<QString,QString>>{
            {"extensionless","application/pdf"},{"slides.pptx","application/zip"},{"unknown","application/octet-stream"},
            {"malformed","/etc/passwd"},{"oversized","text/"+QString(256,'x')}})
            rows.append(QJsonObject{{"name",pair.first},{"id",validPeer+"."+pair.first},{"mime",pair.second},{"writable",false},{"size",123}});
        return QJsonDocument(rows).toJson();
    };
    const auto names=packetHints(list(docs,{validPeer+".folder",false}).packet);
    assert(names.size()==5 && names.value("extensionless")=="application/pdf" && names.value("slides.pptx")=="application/zip");
    for(const auto&name:QList<QByteArray>{"unknown","malformed","oversized"})assert(names.contains(name)&&names.value(name).isEmpty());

    // Device list parses exactly 1024 owned synthetic rows, mixing real
    // lowercase SHA-256 receipts and invalid/absent thumbnail capabilities.
    // An invalid digest remains an explicit error, never a stream fallback.
    assert(thumbnailVersion(v)&&thumbnailVersion(QString(64,'0'))&&
           thumbnailVersion(QString(64,'f')));
    for(const auto&bad:QList<QString>{QString(63,'a'),QString(65,'a'),QString(64,'A'),
            QString(64,'g'),v+"\n",v+"\r",QString(64,QChar(0xff41))})
        assert(!thumbnailVersion(bad));
    int mixedListCalls=0,refreshCalls=0;bool badDigest=false;
    request=[&](QJsonObject q)->QByteArray{
        // A cached navigation error re-resolves the original displayed
        // directory through roots and its exact peer; resolving the same
        // opaque folder must rethrow the original malformed-digest error.
        // Only this exact recovery is permitted; no new owner/data read.
        if(q["op"]=="roots"){
            assert(badDigest&&mixedListCalls==2&&refreshCalls==0&&q==QJsonObject({{"op","roots"}}));
            ++refreshCalls;
            return QJsonDocument(QJsonArray{QJsonObject{{"name","Phone"},{"id",validPeer},{"mime",directory},{"writable",false},{"size",0}}}).toJson();
        }
        if(q["op"]=="list"&&q["id"]==validPeer){
            assert(badDigest&&mixedListCalls==2&&refreshCalls==1&&q==QJsonObject({{"op","list"},{"id",validPeer}}));
            ++refreshCalls;
            return QJsonDocument(QJsonArray{QJsonObject{{"name","Docs"},{"id",validPeer+".folder"},{"mime",directory},{"writable",false},{"size",0}}}).toJson();
        }
        ++mixedListCalls;
        assert(q==QJsonObject({{"op","list"},{"id",validPeer+".folder"}}));
        QJsonArray rows;
        for(int i=0;i<1024;++i){
            const auto label=QString("owned-%1.png").arg(i);
            QJsonObject row{{"name",label},{"id",validPeer+".item-"+QString::number(i)},
                {"mime","image/png"},{"writable",false},{"size",100}};
            switch(i%4){
            case 0:row["digestVersion"]=badDigest&&i==0?v+"\n":v;row["thumbnailVersion"]=v;break;
            case 1:row["thumbnailVersion"]=v.toUpper();break;
            case 2:row["thumbnailVersion"]=v+"\n";break;
            case 3:row["digestVersion"]=v;break;
            }
            rows.append(row);
        }
        return QJsonDocument(rows).toJson();
    };
    const auto mixed=list(docs,{validPeer+".folder",false});
    assert(mixed.error.isEmpty()&&mixed.names.size()==1024&&mixed.ids.size()==1024&&
           mixed.thumbnailVersions.size()==256&&mixedListCalls==1);
    for(int i=0;i<1024;++i){
        const auto path=docs+"/"+QString("owned-%1.png").arg(i);
        assert(mixed.ids.contains(path));
        assert(mixed.thumbnailVersions.value(path)==(i%4==0?v:QString()));
    }
    badDigest=true;
    const auto rejected=list(docs,{validPeer+".folder",false});
    assert(rejected.error=="Invalid device digest capability."&&rejected.thumbnailVersions.isEmpty()&&
           mixedListCalls==2&&refreshCalls==2);
    puts("ACTUAL_MALFORMED_DIGEST_ORIGINAL_OWNER_REFRESH_TWO_LISTINGS_TWO_CONTROL_NO_FALLBACK");

    // A peer or volume label collision is display-only. Ordinary folder
    // names must never alias, including repeated rows for the same item.
    auto collision=[](QString other){
        auto row=[](QString id){return QJsonObject{{"name","Phone"},{"id",id},{"mime",directory}};};
        return QJsonDocument(QJsonArray{row("first"),row(other)}).toJson();
    };
    request=[&](QJsonObject){return collision("second");};
    auto peers=list(root);
    assert(peers.error.isEmpty()&&peers.names.size()==2&&peers.names[0]!=peers.names[1]);
    assert(peers.ids.value(child(root,peers.names[0]))=="first");
    assert(peers.ids.value(child(root,peers.names[1]))=="second");
    request=[&](QJsonObject query){
        if(query["op"]=="stat")return QJsonDocument(QJsonObject{
            {"name","Docs"},{"id",validPeer+".folder"},{"mime",directory}
        }).toJson();
        assert(query["op"]=="list");
        return collision("second");
    };
    assert(list(docs,{validPeer+".folder",false},{},true).error=="Ambiguous device filename.");
    request=[&](QJsonObject){return collision("first");};
    assert(list(root).error=="Duplicate device name.");

    QByteArray png=QByteArray::fromHex("89504e470d0a1a0a0000000d4948445200000080000000480802000000");
    png.append(QByteArray(10,'x')); // transport checks dimensions only; decoder validates image content
    int thumbCalls=0;bool oversized=false;
    request=[&](QJsonObject q){
       ++thumbCalls;
       assert(q==QJsonObject({{"op","thumbnail"},{"id",id},{"edge",128},{"version",v}}));
       return oversized?QByteArray(96*1024+1,'x'):png;
    };
    auto stopped=std::make_shared<ListingRead>();assert(stopped->cancel());
    assert(thumbnail(id,v,stopped).bytes.isEmpty() && thumbCalls==0);
    assert(thumbnail("invalid",v,std::make_shared<ListingRead>()).bytes.isEmpty() && thumbCalls==0);
    assert(thumbnail(id+"\n",v,std::make_shared<ListingRead>()).bytes.isEmpty() && thumbCalls==0);
    assert(thumbnail(id,v+"\n",std::make_shared<ListingRead>()).bytes.isEmpty() && thumbCalls==0);
    assert(thumbnail(id,v,std::make_shared<ListingRead>()).bytes==png && thumbCalls==1);
    oversized=true;
    assert(thumbnail(id,v,std::make_shared<ListingRead>()).bytes.isEmpty() && thumbCalls==2);
    puts("Device transfers, rollback, cached handles, account switch, Trash and thumbnail receipt passed");
}
