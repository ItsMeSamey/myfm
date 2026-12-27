"""Headless operations and same-user forwarding in a private home and runtime."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
GUI = ROOT / 'build/myfm'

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

    # This executable has no adjacent backend. Only the running instance can copy.
    client = base / 'bin/myfm'
    client.parent.mkdir()
    shutil.copyfile(GUI,client)
    client.chmod(0o700)
    cli('copy',src/item,'out',binary=client,success=False)
    (base/'ready').mkdir()
    app = subprocess.Popen([GUI,src],env=env,cwd=tmp,stdout=subprocess.DEVNULL,stderr=subprocess.PIPE)
    try:
        for _ in range(80):
            assert app.poll() is None, app.stderr.read()
            result = subprocess.run([client,'copy',src/item,'ready'],cwd=tmp,env=env,
                                    capture_output=True,timeout=12)
            if result.returncode == 0:
                break
            time.sleep(.05)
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
