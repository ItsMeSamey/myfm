#!/usr/bin/env python3
"""Run the explicitly uninstalled closed-pane Qt fixture with exact core.

The launcher uses normal worker operations; only the supplied GUI module is
built with CONFIG+=myfm_native_qa. All created files remain under the caller's
empty fixture directory, inside fresh PID/mount/network namespaces.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import zipfile

p = argparse.ArgumentParser()
for name in ('exe', 'module', 'root'):
    p.add_argument('--' + name, required=True, type=Path)
p.add_argument('--inside', action='store_true')
for ns in ('pid', 'mnt', 'net'):
    p.add_argument('--parent-' + ns)
a = p.parse_args()
root = a.root
assert root.is_absolute() and root.resolve() == root and root.is_dir() and not any(root.iterdir())
if not a.inside:
    args = ['bwrap', '--unshare-all', '--ro-bind', '/', '/', '--bind', str(root), str(root),
            '--dev', '/dev', '--proc', '/proc', '--tmpfs', '/run', '--tmpfs', '/tmp',
            '--tmpfs', '/dev/shm', '--die-with-parent', '--new-session', sys.executable,
            '-B', str(Path(__file__).resolve()), '--inside', '--root', str(root),
            '--exe', str(a.exe.resolve()), '--module', str(a.module.resolve())]
    for ns in ('pid', 'mnt', 'net'):
        args.extend(('--parent-' + ns, os.readlink('/proc/self/ns/' + ns)))
    subprocess.run(args, check=True)
    sys.exit(0)
for ns in ('pid', 'mnt', 'net'):
    assert getattr(a, 'parent_' + ns) and os.readlink('/proc/self/ns/' + ns) != getattr(a, 'parent_' + ns)
assert not any(Path(path).exists() for path in ('/dev/dri', '/dev/nvidiactl', '/dev/snd', '/dev/fuse', '/dev/bus/usb'))
env = dict(os.environ)
for name in ('DISPLAY', 'WAYLAND_DISPLAY', 'WAYLAND_SOCKET', 'QT_QPA_PLATFORMTHEME', 'QT_STYLE_OVERRIDE', 'XAUTHORITY'):
    env.pop(name, None)
for key, name in (('HOME','home'), ('XDG_CONFIG_HOME','config'), ('XDG_DATA_HOME','data'),
                  ('XDG_CACHE_HOME','cache'), ('XDG_STATE_HOME','state'), ('TMPDIR','tmp'),
                  ('XDG_RUNTIME_DIR','runtime')):
    path = root / name
    path.mkdir(mode=0o700)
    env[key] = str(path)
for name in ('a','b','c','gone'):
    path = root / name
    path.mkdir(mode=0o700)
    if name != 'gone':
        (path / 'keep.txt').write_text('owned ' + name)
with zipfile.ZipFile(root / 'archive.zip', 'w') as archive:
    archive.writestr('zip-keep.txt', b'owned archive')
install = root / 'install'
install.mkdir(mode=0o700)
exe = install / 'myfm'
shutil.copy2(a.exe, exe)
shutil.copy2(a.module, install / 'libmyfm_gui.so')
env.update(QT_QPA_PLATFORM='offscreen', MYFM_PRIVATE_CLOSED_PANE_ROOT=str(root),
           MYFM_TEST_TRASH_HOME_ONLY='1',
           DBUS_SESSION_BUS_ADDRESS='unix:path=' + str(root / 'runtime/no-session'),
           DBUS_SYSTEM_BUS_ADDRESS='unix:path=' + str(root / 'runtime/no-system'))
p = subprocess.run([exe, root / 'a', '--closed-pane-test'], env=env, timeout=100)
if p.returncode:
    print('Closed-pane fixture exit status:', p.returncode, flush=True)
    sys.exit(1)
