#include "linked_devices.hpp"
#include <cassert>
int main(int argc,char**argv){
 QCoreApplication app(argc,argv);
 assert(!QFileInfo("/usr/bin/centeral-folders").exists());
 assert(!QFileInfo("/usr/bin/centeral-passwords").exists());
 QTemporaryDir d("/fixture/local-XXXXXX");assert(d.isValid());
 QDir root(d.path());assert(root.mkdir("destination"));
 const auto source=root.filePath("source.bin"),destination=root.filePath("destination");
 QFile input(source);assert(input.open(QIODevice::WriteOnly));const QByteArray exact("local data\0bytes",16);assert(input.write(exact)==exact.size());input.close();
 const auto copy=LinkedDevices::transfer({source},destination,false);assert(copy.isEmpty());
 QFile result(destination+"/source.bin");assert(result.open(QIODevice::ReadOnly)&&result.readAll()==exact);
 const auto page=LinkedDevices::list(LinkedDevices::root);
 assert(page.packet.isEmpty()&&!page.error.isEmpty()&&page.error.contains("unavailable",Qt::CaseInsensitive));
 puts("SERVICE_ABSENT_LOCAL_COPY_EXACT_AND_LINKED_UNAVAILABLE_NO_HELPER");
}
