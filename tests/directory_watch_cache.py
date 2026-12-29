#!/usr/bin/env python3
"""Synthetic local scan packet and genuine QFileSystemWatcher changes."""
from qa_bundle import install_gui
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

repo = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI", repo / "build/qa/myfm")).resolve()
core = pathlib.Path(os.environ.get("MYFM_CORE", repo / "target/qa/myfm")).resolve()
with tempfile.TemporaryDirectory(dir=repo / ".tmp", prefix="watch-cache-") as scratch:
    root = pathlib.Path(scratch)
    for name in ("home", "runtime", "build", "target/release", "large", "slow", "last"):
        (root / name).mkdir(parents=True)
    for name in ("large", "slow", "last"):
        (root / name / "before.txt").write_text("fixture")
    (root / "runtime").chmod(0o700)
    install_gui(gui,root / "build/qa/myfm")
    worker = root / "target/qa/myfm"
    worker.write_text(f"#!{sys.executable}\n" + f'''import pathlib,os,subprocess,sys,time
root=pathlib.Path({str(root)!r})
real={str(core)!r}
assert sys.argv[1]=="--core";sys.argv.pop(1)
if len(sys.argv)==3 and sys.argv[1]=="scan" and pathlib.Path(sys.argv[2]).parent==root:
 name=pathlib.Path(sys.argv[2]).name
 if name in {{"large","slow","last"}}:
  with (root/(name+".count")).open("ab") as counter:counter.write(b"1\\n")
  if name=="slow" and (root/"slow"/"failure.txt").exists() and not (root/"failure.captured").exists():
   (root/"failure.captured").touch()
   deadline=time.monotonic()+6
   while not (root/"failure.release").exists():
    if time.monotonic()>deadline:sys.exit(2)
    time.sleep(.02)
   sys.stderr.write("Synthetic failed refresh\\n");sys.exit(1)
  data=subprocess.check_output([real,"--core",*sys.argv[1:]])
  if name=="large":data+=b"\\0"*(8*1024*1024)
  if name=="slow" and (root/"slow"/"identity-hold.txt").exists() and not (root/"identity.captured").exists():
   (root/"identity.captured").touch()
   deadline=time.monotonic()+6
   while not (root/"identity.release").exists():
    if time.monotonic()>deadline:sys.exit(2)
    time.sleep(.02)
  if name=="slow" and not (root/"slow.captured").exists():
   (root/"slow.captured").touch()
   deadline=time.monotonic()+6
   while not (root/"slow.release").exists():
    if time.monotonic()>deadline:sys.exit(2)
    time.sleep(.02)
  sys.stdout.buffer.write(data);sys.exit(0)
os.execv(real,[real,"--core",*sys.argv[1:]])
''')
    worker.chmod(0o700)
    env = dict(os.environ, HOME=str(root / "home"), XDG_CONFIG_HOME=str(root / "config"),
               XDG_CACHE_HOME=str(root / "cache"), XDG_DATA_HOME=str(root / "data"),
               XDG_STATE_HOME=str(root / "state"), XDG_RUNTIME_DIR=str(root / "runtime"),
               DBUS_SESSION_BUS_ADDRESS="unix:path=/dev/null/myfm-test-no-bus",
               DBUS_SYSTEM_BUS_ADDRESS="unix:path=/dev/null/myfm-test-no-system",
               QT_QPA_PLATFORM="offscreen", MYFM_TEST_TRASH_HOME_ONLY="1", MYFM_WATCH_CACHE_TEST_ROOT=str(root))
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "XAUTHORITY", "QT_QPA_PLATFORMTHEME"):
        env.pop(key, None)
    # Use a private host/device/network view; all actual file changes are in
    # the single synthetic fixture, never the user's real filesystem.
    cmd = ["bwrap", "--ro-bind", "/", "/", "--bind", str(root), str(root), "--dev", "/dev",
           "--tmpfs", "/dev/shm", "--tmpfs", "/tmp", "--tmpfs", "/run/user", "--proc", "/proc",
           "--unshare-pid", "--unshare-ipc", "--unshare-net", "--die-with-parent",
           str(root / "build/qa/myfm"), str(root / "large"), str(root), "--directory-watch-cache-test"]
    result = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=22)
    assert result.returncode == 0 and "DIRECTORY_WATCH_CACHE PASS" in result.stderr, (result.returncode, result.stderr)
    print(result.stderr, end="")
