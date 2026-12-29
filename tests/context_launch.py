"""Private actual context-menu launch: selected/current divergence and exact argv/cwd."""
from qa_bundle import install_gui
import os,pathlib,subprocess,tempfile,shlex,json
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get("MYFM_GUI",root/"build/qa/myfm")).resolve()
core=pathlib.Path(os.environ.get("MYFM_CORE",root/"target/qa/myfm")).resolve()
(root/".tmp").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/".tmp",prefix="context-launch-") as temporary:
    p=pathlib.Path(temporary);data=p/"data";apps=data/"applications";apps.mkdir(parents=True)
    config=p/"config";config.mkdir();files=p/"files";files.mkdir()
    (files/"odd \n日本 folder").mkdir()
    for name in ("current space.txt","other \n日本.txt"):(files/name).write_text("fixture")
    (data/"mime").symlink_to("/usr/share/mime",target_is_directory=True)
    (p/"build").mkdir();(p/"target/release").mkdir(parents=True)
    binary=p/"build/myfm";install_gui(gui,binary)
    worker=p/"target/release/myfm-core"
    worker.write_text("#!/bin/sh\n[ \"$1\" = --core ] || exit 92; shift\ncase \"$1\" in devices|mtp*) printf '[]\\n'; exit 0;; esac\nexec "+shlex.quote(str(core))+" --core \"$@\"\n");worker.chmod(0o700)
    opened=p/"opened.json";terminal=p/"terminal.json"
    recorder=p/"application recorder"
    recorder.write_text("#!/usr/bin/python3\nimport json,sys,os,pathlib\np=pathlib.Path(os.environ['MYFM_CONTEXT_OPEN_RECORD']);t=p.with_suffix('.part');t.write_text(json.dumps(sys.argv[1:]));t.rename(p)\n")
    recorder.chmod(0o700)
    term=p/"terminal recorder"
    term.write_text("#!/usr/bin/python3\nimport os,json,pathlib\np=pathlib.Path(os.environ['MYFM_CONTEXT_TERMINAL_RECORD']);t=p.with_suffix('.part');t.write_text(json.dumps([os.getcwd()]));t.rename(p)\n")
    term.chmod(0o700)
    (apps/"context-fixture.desktop").write_text(f'[Desktop Entry]\nType=Application\nName=Context fixture\nExec="{recorder}" %F\nMimeType=text/plain;\n')
    (apps/"mimeinfo.cache").write_text("[MIME Cache]\ntext/plain=context-fixture.desktop;\n")
    (config/"mimeapps.list").write_text("[Default Applications]\ntext/plain=context-fixture.desktop;\n[Added Associations]\ntext/plain=context-fixture.desktop;\n")
    for name in ("home","state","cache","runtime"):(p/name).mkdir(mode=0o700)
    env=dict(os.environ,HOME=str(p/"home"),QT_QPA_PLATFORM="offscreen",XDG_CONFIG_HOME=str(config),XDG_DATA_HOME=str(data),
             XDG_DATA_DIRS=str(p/"no-system-data"),XDG_CONFIG_DIRS=str(p/"no-system-config"),XDG_STATE_HOME=str(p/"state"),
             XDG_CACHE_HOME=str(p/"cache"),XDG_RUNTIME_DIR=str(p/"runtime"),MYFM_TEST_TRASH_HOME_ONLY="1",
             DBUS_SESSION_BUS_ADDRESS=f"unix:path={p}/no-session",DBUS_SYSTEM_BUS_ADDRESS=f"unix:path={p}/no-system",
             TERMINAL=str(term),MYFM_CONTEXT_LAUNCH_ROOT=str(p),MYFM_CONTEXT_OPEN_RECORD=str(opened),MYFM_CONTEXT_TERMINAL_RECORD=str(terminal))
    for key in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","QT_QPA_PLATFORMTHEME","XDG_CURRENT_DESKTOP"):env.pop(key,None)
    r=subprocess.run([binary,files,"--context-launch-test"],env=env,capture_output=True,text=True,timeout=25)
    assert r.returncode==0 and "CONTEXT_LAUNCH PASS" in r.stderr,(r.returncode,r.stderr,r.stdout)
    assert json.loads(terminal.read_text())==[str(files/"odd \n日本 folder")]
    assert set(json.loads(opened.read_text()))=={str(files/"current space.txt"),str(files/"other \n日本.txt")}
    print("Actual context clicked target, terminal cwd, mixed selection and exact filename bytes PASS")
