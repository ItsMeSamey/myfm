"""Actual Qt key events on disposable paths, no destructive approval."""
from qa_bundle import install_gui
import os, pathlib, subprocess, tempfile, shlex
root = pathlib.Path(__file__).resolve().parents[1]
app = pathlib.Path(os.environ.get('MYFM_GUI', root / 'build/qa/myfm')).resolve()
core = pathlib.Path(os.environ.get('MYFM_CORE', root / 'target/qa/myfm')).resolve()
(root / '.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root / '.tmp', prefix='keyboard-actions-') as scratch:
    p = pathlib.Path(scratch)
    for folder in ('source/child', 'home', 'config', 'state', 'data', 'cache', 'runtime'):
        (p / folder).mkdir(parents=True, mode=0o700)
    (p / 'source/keep.txt').write_text('private fixture')
    (p / 'home/home-marker').write_text('private fixture')
    (p/'build').mkdir()
    (p/'target/release').mkdir(parents=True)
    binary = p/'build/myfm'
    install_gui(app,binary)
    # Never probe the host devices from this private keyboard fixture.
    worker=p/'target/release/myfm-core'
    worker.write_text("#!/bin/sh\n[ \"$1\" = --core ] || exit 92; shift\ncase \"$1\" in devices|mtp*) printf '[]\\n'; exit 0;; esac\nexec "+shlex.quote(str(core))+" --core \"$@\"\n")
    worker.chmod(0o700)
    env = dict(os.environ, HOME=str(p/'home'), XDG_RUNTIME_DIR=str(p/'runtime'),
               XDG_CONFIG_HOME=str(p/'config'), XDG_STATE_HOME=str(p/'state'),
               XDG_DATA_HOME=str(p/'data'), XDG_CACHE_HOME=str(p/'cache'),
               MYFM_KEYBOARD_TEST_ROOT=str(p), MYFM_TEST_TRASH_HOME_ONLY='1',
               QT_QPA_PLATFORM='offscreen',
               DBUS_SESSION_BUS_ADDRESS=f'unix:path={p}/no-session',
               DBUS_SYSTEM_BUS_ADDRESS=f'unix:path={p}/no-system')
    for key in ('DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','XDG_CURRENT_DESKTOP'):
        env.pop(key, None)
    run = subprocess.run([binary,p/'source','--keyboard-actions-test'],env=env,capture_output=True,text=True,timeout=20)
    assert run.returncode == 0 and 'KEYBOARD_ACTIONS PASS' in run.stderr, (run.returncode, run.stderr)
    assert (p/'source/keep.txt').read_text() == 'private fixture'
print('File manager native keyboard activation and explicit selection safety passed')
