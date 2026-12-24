#pragma once
// Isolated synthetic fixture only, never uses a user executable or desktop.
inline bool localLaunchFixtureRoot(const QString& root) {
    const auto requested=qEnvironmentVariable("MYFM_PRIVATE_LOCAL_LAUNCH_ROOT");if(root.isEmpty()||requested.isEmpty())return false;
    const auto actual=QDir(root).canonicalPath(),declared=QDir(requested).canonicalPath();
    const QFileInfo info(actual);
    if(actual.isEmpty()||actual!=declared||!info.fileName().startsWith("local-launch-")||
       info.ownerId()!=::geteuid()||(info.permissions()&(QFileDevice::ReadGroup|QFileDevice::WriteGroup|QFileDevice::ExeGroup|QFileDevice::ReadOther|QFileDevice::WriteOther|QFileDevice::ExeOther)))return false;
    const auto record=qEnvironmentVariable("MYFM_LAUNCH_RECORD");
    if(record!=QDir(actual).filePath("records/receipt.json")||
       QFileInfo(QFileInfo(record).absolutePath()).canonicalFilePath()!=QDir(actual).filePath("records"))return false;
    if(LocalLaunch::terminalProgram()!=QDir(actual).filePath("bin/myterm"))return false;
    for(const auto& name:QStringList{"odd $; 'name","nonexec.sh","native binary","not-a-program","local.desktop","untrusted.desktop","shared.desktop","desktop-recorder","bin/myterm"}){
        const auto path=QDir(actual).filePath(name);const QFileInfo file(path);
        if(!file.isFile()||file.isSymLink()||file.canonicalFilePath()!=path||file.ownerId()!=::geteuid())return false;
    }
    return true;
}
inline int localLaunchFixture(const QString& root) {
    if(!localLaunchFixtureRoot(root))return 209;
    const auto p=[&](const QString& name){return QDir(root).filePath(name);};
    const auto record=qEnvironmentVariable("MYFM_LAUNCH_RECORD");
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
