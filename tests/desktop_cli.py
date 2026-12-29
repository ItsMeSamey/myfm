"""Headless operations and same-user forwarding in a private home and runtime."""
from qa_bundle import install_gui
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import sys

ROOT = Path(__file__).resolve().parents[1]
GUI = Path(os.environ.get('MYFM_GUI',ROOT / 'build/myfm')).resolve()

# Release no longer accepts test-only Trash flags. Isolate the actual GUI's
# startup device/Trash probes from the host home and mounted volumes instead.
if os.environ.get('MYFM_CLI_PRIVATE_ROOT')!='1':
    here=Path(__file__).resolve().parent;module=GUI.parent/'libmyfm_gui.so'
    assert GUI.is_file() and module.is_file()
    env={**os.environ,'MYFM_CLI_PRIVATE_ROOT':'1','MYFM_TEST_PARENT_MNT_NS':os.readlink('/proc/self/ns/mnt'),'MYFM_TEST_PARENT_PID_NS':os.readlink('/proc/self/ns/pid'),'MYFM_GUI':'/inputs/myfm','PYTHONDONTWRITEBYTECODE':'1'}
    subprocess.run(['bwrap','--ro-bind','/usr','/usr','--ro-bind','/etc','/etc','--symlink','usr/bin','/bin','--symlink','usr/lib','/lib','--symlink','usr/lib','/lib64','--symlink','usr/bin','/sbin','--dev','/dev','--tmpfs','/dev/shm','--tmpfs','/tmp','--tmpfs','/run/user','--tmpfs','/sys','--proc','/proc','--unshare-pid','--unshare-ipc','--unshare-net','--die-with-parent','--ro-bind',str(GUI),'/inputs/myfm','--ro-bind',str(module),'/inputs/libmyfm_gui.so','--ro-bind',str(here/'desktop_cli.py'),'/inputs/desktop_cli.py','--ro-bind',str(here/'qa_bundle.py'),'/inputs/qa_bundle.py','/usr/bin/python3','-B','/inputs/desktop_cli.py'],env=env,check=True)
    sys.exit(0)
assert os.readlink('/proc/self/ns/mnt')!=os.environ['MYFM_TEST_PARENT_MNT_NS'] and os.readlink('/proc/self/ns/pid')!=os.environ['MYFM_TEST_PARENT_PID_NS']
assert not Path('/home/a').exists() and not Path('/dev/dri').exists()

with tempfile.TemporaryDirectory(prefix='myfm-cli-') as tmp:
    base = Path(tmp)
    env = dict(os.environ, HOME=tmp, XDG_RUNTIME_DIR=tmp, XDG_CONFIG_HOME=tmp+'/config',
               XDG_CACHE_HOME=tmp+'/cache', XDG_DATA_HOME=tmp+'/data', XDG_STATE_HOME=tmp+'/state',
               QT_QPA_PLATFORM='offscreen', MYFM_TEST_TRASH_HOME_ONLY='1')
    env.pop('DBUS_SESSION_BUS_ADDRESS', None)
    env.pop('DISPLAY', None)
    env.pop('WAYLAND_DISPLAY', None)
    def cli(*args, binary=GUI, success=True):
        r = subprocess.run([binary, *args], cwd=tmp, env={**env, 'QT_QPA_PLATFORM':'no-gui'},
                           capture_output=True, timeout=12)
        assert (r.returncode == 0) if success else (r.returncode == 1), (args,r.returncode,r.stderr)
        return r.stdout

    src = base / 'input'
    src.mkdir()
    (base/'copy').mkdir()
    (base/'out').mkdir()
    item = 'notes & 文書.txt'
    (src/item).write_text('first')
    assert json.loads(cli('list','input')) == [item]
    cli('copy',src/item,'copy')
    (src/item).write_text('second')
    cli('move',src/item,'copy',success=False)
    assert (src/item).read_text() == 'second' and (base/'copy'/item).read_text() == 'first'
    cli('list','devices:/../outside',success=False)
    cli('list','missing',success=False)

    # A relocated complete native executable/module can operate independently.
    # It must also forward to the running same-user instance when available.
    client = base / 'bin/myfm'
    client.parent.mkdir()
    install_gui(GUI,client)
    client.chmod(0o700)
    cli('copy',src/item,'out',binary=client)
    assert (base/'out'/item).read_text()=='second'
    (base/'out'/item).unlink()
    (base/'ready').mkdir()
    app = subprocess.Popen([GUI,src],env=env,cwd=tmp,stdout=subprocess.DEVNULL,stderr=subprocess.PIPE)
    try:
        # The one-executable client can now also run standalone. Wait for
        # the actual private abstract listener rather than treating a copy
        # success as proof the GUI owner is ready.
        import hashlib
        scope=os.fsencode(env['XDG_RUNTIME_DIR'])+b'\0'+os.fsencode(env['HOME'])
        endpoint='@myfm-'+str(os.getuid())+'-'+hashlib.sha256(scope).hexdigest()[:24]
        for _ in range(120):
            assert app.poll() is None, app.stderr.read()
            if any(line.split()[-1]==endpoint for line in Path('/proc/net/unix').read_text().splitlines()[1:] if len(line.split())>=8):break
            time.sleep(.05)
        else:raise AssertionError('actual GUI forwarding socket never appeared')
        cli('copy',src/item,'ready',binary=client)
        assert (base/'ready'/item).read_text() == 'second'
        cli('open','out',binary=client)
        cli('move',src/item,'out',binary=client)
        assert not (src/item).exists() and (base/'out'/item).read_text() == 'second'
        assert json.loads(cli('list','out',binary=client)) == [item]
        assert app.poll() is None
    finally:
        app.terminate()
        app.wait(timeout=5)
    print("MyFM CLI headless list, copy, conflict and forwarded open, move, list passed")
