#define MYFM_LINKED_WIRE_FIXTURE
// Owned wire lifecycle test only. The normal CLI integration separately runs
// the real descriptor-owned Rust destination worker and actual local writes.
#include "../ui/retained_linked_browse.hpp"
#include <cassert>
using namespace RetainedLinkedBrowse;
int main(int argc,char**argv){
    QCoreApplication app(argc,argv);assert(argc==3);
    const QString helper=QString::fromLocal8Bit(argv[1]);QTemporaryDir own(QString::fromLocal8Bit(argv[2])+"/linked-copy-lifecycle-XXXXXX");assert(own.isValid());
    const auto state=own.filePath("operation.json");
    for(bool uncertainSettlement:{false,true}){
        Client client;auto catalog=client.catalog({},"/usr/bin/python3",{helper,"good",own.filePath(uncertainSettlement?"uncertain.log":"normal.log")});
        auto root=client.open(catalog.roots.first().identity,[&]{return allocateOperation(state);});auto page=client.list(root);client.acknowledge(page.request);
        int begins=0,blocks=0,commits=0,settlements=0;QByteArray observed;std::optional<CopyIdentity> original;
        CopySink sink{
            [&](const CopyIdentity&i){++begins;original=i;return true;},
            [&](const CopyIdentity&i,quint64 offset,const QByteArray&bytes)->std::optional<quint64>{++blocks;assert(original&&*original==i&&offset==quint64(observed.size()));observed+=bytes;return quint64(observed.size());},
            [&](const CopyReceipt&r){++commits;assert(original&&*original==r.identity&&r.bytes==quint64(observed.size())&&r.sha256==QString::fromLatin1(QCryptographicHash::hash(observed,QCryptographicHash::Sha256).toHex()));return CommitDisposition::Committed;},
            [&](const CopyReceipt&r)->bool{++settlements;assert(r.sourceCleanupConfirmed);if(uncertainSettlement)throw Error{"Owned settlement response lost after dispatch"};return true;}
        };
        const auto result=client.copyFile(root,"file1",sink);
        assert(begins==1&&blocks==1&&commits==1&&settlements==1); // Not per 8KiB output, never replay settlement.
        assert(result.sourceCleanupConfirmed&&result.localJournalSettled==!uncertainSettlement&&client.close());
    }
    fprintf(stderr,"LINKED_TYPED_COPY_ADAPTER_PASS one range stage, exact source receipt, settle once even lost result\n");
}
