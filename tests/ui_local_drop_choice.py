#!/usr/bin/env python3
"""Actual guarded local-drop chooser fixture; no user files or device access."""
from qa_bundle import install_gui
import os,pathlib,shlex,shutil,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
gui=(root/'build/qa/myfm').resolve(strict=True)
core=(root/'target/qa/myfm').resolve(strict=True)
assert gui.is_file() and core.is_file()
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='local-drop-choice-') as tmp:
    outer=pathlib.Path(tmp);install=outer/'install'
    for p in (install/'build',install/'target/release',install/'.tmp/choice/source',install/'.tmp/choice/destination',outer/'home',outer/'runtime'):
        p.mkdir(mode=0o700,parents=True)
    app=install/'build/myfm';install_gui(gui,app)
    fake=install/'target/release/myfm-core'
    fake.write_text("#!/bin/sh\n[ \"$1\" = --core ] || exit 92; shift\ncase \"$1\" in devices|mtp*) printf '[]\\n'; exit 0;; esac\nexec "+shlex.quote(str(core))+" --core \"$@\"\n")
    fake.chmod(0o700)
    fixture=install/'.tmp/choice';source=fixture/'source';dest=fixture/'destination'
    env=dict(os.environ,HOME=str(outer/'home'),XDG_RUNTIME_DIR=str(outer/'runtime'),
        XDG_DATA_HOME=str(outer/'data'),XDG_CONFIG_HOME=str(outer/'config'),XDG_CACHE_HOME=str(outer/'cache'),XDG_STATE_HOME=str(outer/'state'),
        QT_QPA_PLATFORM='offscreen',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_LOCAL_DROP_ROOT=str(fixture),
        MYFM_TEST_TRASH_HOME_ONLY='1',DBUS_SESSION_BUS_ADDRESS=f'unix:path={outer}/no-session',DBUS_SYSTEM_BUS_ADDRESS=f'unix:path={outer}/no-system')
    for key in ('DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','QT_STYLE_OVERRIDE','XAUTHORITY','WAYLAND_DEBUG'):env.pop(key,None)
    r=subprocess.run([app,dest,'--local-drop-choice-test'],env=env,capture_output=True,text=True,timeout=65)
    assert r.returncode==0 and r.stderr.count('LOCAL_DROP_CHOICE PASS')==1,(r.returncode,r.stderr)
    body=b'exact local drop fixture'
    assert (source/'cancel.txt').read_bytes()==body and not (dest/'cancel.txt').exists()
    assert (source/'stale.txt').read_bytes()==b'replacement' and (source/'retired.txt').read_bytes()==body and not (dest/'stale.txt').exists()
    assert (source/'copy.txt').read_bytes()==(dest/'copy.txt').read_bytes()==body
    assert (dest/'link.txt').is_symlink() and os.readlink(dest/'link.txt')==str(source/'link.txt') and (source/'link.txt').read_bytes()==body
    assert not (source/'move.txt').exists() and (dest/'move.txt').read_bytes()==body
    print('LOCAL_DROP_CHOICE_PRIVATE_SYNTHETIC_PASS')
