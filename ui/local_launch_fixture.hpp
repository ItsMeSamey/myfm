#pragma once
// Isolated synthetic fixture only, never uses a user executable or desktop.
inline int localLaunchFixture(const QString& root) {
    const auto p=[&](const QString& name){return QDir(root).filePath(name);};
    const auto record=p("receipt.json");
    auto waitRecord=[&](){
        QDeadlineTimer until(4000);
        while(!until.hasExpired()){
            QFile f(record);
            if(f.open(QIODevice::ReadOnly)){
                const auto json=QJsonDocument::fromJson(f.readAll());
                if(json.isArray())return json.array();
            }
            QThread::msleep(5);
        }
        return QJsonArray{};
    };
    const auto script=LocalLaunch::inspect(p("odd $; 'name"));
    if(script.kind!=LocalLaunch::Kind::Script||!script.runnable())return 210;
    const auto noexec=LocalLaunch::inspect(p("nonexec.sh"));
    if(noexec.kind!=LocalLaunch::Kind::Script||noexec.runnable()||LocalLaunch::launch(noexec).isEmpty())return 211;
    const auto data=LocalLaunch::inspect(p("not-a-program"));
    if(data.runnable()||data.kind!=LocalLaunch::Kind::Data)return 212;
    const auto binary=LocalLaunch::inspect(p("native binary"));
    if(binary.kind!=LocalLaunch::Kind::Binary||!binary.runnable()||!LocalLaunch::launch(binary).isEmpty())return 213;
    if(!LocalLaunch::launch(script).isEmpty()||waitRecord()!=QJsonArray{root,script.resolved})return 214;
    QFile::remove(record);
    if(!LocalLaunch::launch(script,true).isEmpty()||waitRecord()!=QJsonArray{root,"--cwd",root,"--shell",script.resolved})return 215;
    QFile::remove(record);
    const auto desktop=LocalLaunch::inspect(p("local.desktop"));
    if(!desktop.runnable()||desktop.kind!=LocalLaunch::Kind::Desktop||!LocalLaunch::launch(desktop).isEmpty()||waitRecord()!=QJsonArray{root,"desktop"})return 216;
    QFile::remove(record);
    if(LocalLaunch::inspect(p("untrusted.desktop")).runnable()||LocalLaunch::inspect(p("shared.desktop")).runnable())return 217;
    const auto registered=LocalLaunch::inspect(qEnvironmentVariable("XDG_DATA_HOME")+"/applications/myfm-fixture.desktop");
    if(!registered.runnable()||registered.executable||!LocalLaunch::launch(registered).isEmpty()||waitRecord()!=QJsonArray{root,"desktop"})return 218;
    QFile::remove(record);
    QFile changed(script.path);
    if(!changed.open(QIODevice::Append)||changed.write("\n# changed\n")<=0)return 219;
    changed.close();
    if(LocalLaunch::launch(script).isEmpty()||QFileInfo::exists(record))return 220;
    fprintf(stderr,"LOCAL_LAUNCH PASS exact program/cwd, terminal arguments, trusted desktop, nonexec/data/stale refusal\n");
    return 0;
}
