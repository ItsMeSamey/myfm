// Pure mount and grant handling. No running Centeral, account, FUSE or user services.
#include "../ui/mysync.cpp"
#include <cassert>

int main() {
    using namespace MySync;
    const QString path = "/home/A B/MySync";
    const QByteArray line = "12 1 0:18 / /home/A\\040B/MySync rw - fuse MySync rw,user_id="
        + QByteArray::number(getuid()) + ",group_id=1000\n";
    assert(inspect(line,path) == Mount::Ours);
    assert(inspect(line,path + "/Other") == Mount::Absent);
    assert(inspect(line+line,path) == Mount::Foreign);
    assert(inspect(QByteArray(line).replace("fuse MySync","ext4 MySync"),path) == Mount::Foreign);
    assert(inspect(QByteArray(line).replace("user_id=", "other="),path) == Mount::Foreign);
    assert(inspect(QByteArray(line).replace("fuse MySync","fuse Other"),path) == Mount::Foreign);

    QTemporaryDir home;
    assert(home.isValid());
    const auto name = home.filePath("mysync/grants.json");
    QJsonObject a{{"path","/some/a"},{"binding","1:2:3"},{"writable",false}};
    QJsonObject b{{"path","/some/b"},{"binding","1:2:4"},{"writable",false}};
    assert(update(name,"/some/a",a));
    assert(update(name,"/some/b",b));
    a["writable"] = true;
    assert(update(name,"/some/a",a));
    QFile saved(name);
    assert(saved.open(QIODevice::ReadOnly));
    assert(!(saved.permissions() & (QFile::ReadGroup | QFile::ReadOther)));
    assert(QJsonDocument::fromJson(saved.readAll()).array() == (QJsonArray{b,a}));
    saved.close();
    assert(saved.open(QIODevice::WriteOnly | QIODevice::Truncate));
    saved.write("{broken");
    saved.close();
    assert(!update(name,"/some/a",a));
    assert(saved.open(QIODevice::ReadOnly) && saved.readAll()=="{broken");
    assert(QFile::link(name,home.filePath("link.json")));
    assert(!update(home.filePath("link.json"),"/some/a",a));
}
