#!/usr/bin/env python3
"""Ordinary release MyFM keyboard reopen in a private nested MyWM.

No MyFM QA switches or callback shortcuts. Folder locations/history are
observed through the app's actual private QSettings writes. The size pane
is deliberately not persisted; inspect the owned before/closed/reopened
screenshots for the visible Usage tab, folder and fresh rows. The QA-only
closed-pane fixture separately checks the recreated UsagePanel and new
tab identity. Never run on the user's live compositor or data.
"""
import argparse
import configparser
import hashlib
import json
import os
import pathlib
import shutil
import sys
import time

p = argparse.ArgumentParser()
for name in ("root", "gui", "module", "wm", "weston", "tests"):
    p.add_argument("--" + name, type=pathlib.Path, required=True)
for name in ("gui", "module", "wm"):
    p.add_argument("--" + name + "-sha", required=True)
for kind in ("pid", "mnt", "net"):
    p.add_argument("--parent-" + kind, required=True)
a = p.parse_args()
root = a.root
assert root.is_absolute() and root.resolve() == root and root.is_dir() and not any(root.iterdir())
for kind in ("pid", "mnt", "net"):
    assert os.readlink("/proc/self/ns/" + kind) != getattr(a, "parent_" + kind)
assert not any(pathlib.Path(path).exists() for path in (
    "/dev/dri", "/dev/nvidiactl", "/dev/snd", "/dev/bus/usb", "/dev/fuse"))
for name in ("gui", "module", "wm"):
    item = getattr(a, name)
    assert hashlib.sha256(item.read_bytes()).hexdigest() == getattr(a, name + "_sha")

sys.path.insert(0, str(a.tests))
from native_myfm_dnd import Desktop, wait

fixtures = root / "owned"
fixtures.mkdir(mode=0o700)
locations = {name: fixtures / name for name in ("a", "b", "c", "gone")}
for name, path in locations.items():
    path.mkdir(mode=0o700)
    if name != "gone":
        (path / "keep.txt").write_text("owned " + name)
install = root / "install"
install.mkdir(mode=0o700)
exe = install / "myfm"
module = install / "libmyfm_gui.so"
shutil.copy2(a.gui, exe)
shutil.copy2(a.module, module)
assert hashlib.sha256(exe.read_bytes()).hexdigest() == a.gui_sha
assert hashlib.sha256(module.read_bytes()).hexdigest() == a.module_sha
d = Desktop(root, a.wm, str(a.weston), a.parent_pid, a.parent_mnt, use_portal=False)
client = root / "client"
client.mkdir(mode=0o700)
env = dict(d.env)
for key, name in (("HOME", "home"), ("XDG_CONFIG_HOME", "config"),
                  ("XDG_DATA_HOME", "data"), ("XDG_CACHE_HOME", "cache"),
                  ("XDG_STATE_HOME", "state"), ("TMPDIR", "tmp")):
    path = client / name
    path.mkdir(mode=0o700)
    env[key] = str(path)
settings = client / "config/ItsMeSamey/myfm.conf"

# Real Linux evdev keycodes, never QVariant shortcuts or Qt sendEvent.
letters = dict(zip("qwertyuiop", range(16, 26)))
letters.update(zip("asdfghjkl", range(30, 39)))
letters.update(zip("zxcvbnm", range(44, 51)))
digits = dict(zip("1234567890", range(2, 12)))
plain = dict(letters, **digits)
plain.update({"/": 53, "-": 12, ".": 52})
def key(code, modifiers=()):
    for mod in modifiers:
        d.ipc("key", code=mod, pressed=True)
    try:
        d.ipc("key", code=code, pressed=True)
        d.ipc("key", code=code, pressed=False)
    finally:
        for mod in reversed(modifiers):
            d.ipc("key", code=mod, pressed=False)
    time.sleep(.035)
def ctrl(code, shift=False):
    key(code, (29, 42) if shift else (29,))
def type_path(path):
    for ch in str(path):
        if ch == "_":
            key(12, (42,))
        elif ch.isupper() and ch.lower() in letters:
            key(letters[ch.lower()], (42,))
        else:
            assert ch in plain, ("unsupported private fixture path character", ch)
            key(plain[ch])
def nav(path):
    ctrl(38)  # Ctrl+L
    type_path(path)
    key(28)

def read_session():
    config = configparser.RawConfigParser(interpolation=None)
    config.optionxform = str
    try:
        config.read_string(settings.read_text())
        count = int(config["tabs"]["size"])
        paths = [config["tabs"][str(i) + "\\path"] for i in range(1, count + 1)]
        return paths, int(config["General"]["activeTab"])
    except (OSError, KeyError, ValueError, configparser.Error):
        return None

def expect(paths, active, label):
    expected = ([str(locations.get(x, x)) for x in paths], active)
    return wait(lambda: got if (got := read_session()) == expected else None, label, 10)

def capture(label):
    capture_id = d.ipc("screenshot")["capture_id"]
    path = wait(lambda: d.ipc("screenshot_result", capture_id=capture_id).get("path"),
                "actual private screenshot " + label, 5)
    image = pathlib.Path(path).resolve()
    # Only the nested fixture's runtime, never a host screenshot.
    assert image.is_relative_to(root) and image.is_file(), image
    out = root / (label + ".png")
    if image != out:
        shutil.copy2(image, out)
    print("SCREENSHOT", label, out.name, hashlib.sha256(out.read_bytes()).hexdigest(), flush=True)

try:
    old = set(d.windows())
    proc = d.launch([exe, locations["a"]], env, "ordinary-myfm")
    ident = wait(lambda: next(iter(set(d.windows()) - old), None), "ordinary release Wayland surface")
    d.ipc("focus", id=ident)
    expect(["a"], 0, "initial A")
    ctrl(20, True)  # Empty closed stack: no change.
    expect(["a"], 0, "empty closed stack")
    ctrl(20)
    expect(["a", "a"], 1, "new tab")
    nav(locations["b"])
    expect(["a", "b"], 1, "B")
    nav(locations["c"])
    expect(["a", "c"], 1, "C")
    ctrl(17)  # Ctrl+W
    expect(["a"], 0, "close C")
    ctrl(20, True)
    expect(["a", "c"], 1, "actual Ctrl+Shift+T restores C")
    key(105, (56,))  # Alt+Left, exact previous B
    expect(["a", "b"], 1, "restored Back to B")
    key(106, (56,))  # Alt+Right
    expect(["a", "c"], 1, "restored Forward to C")
    ctrl(17)
    expect(["a"], 0, "close C again")
    ctrl(20)
    expect(["a", "a"], 1, "new tab before B")
    nav(locations["b"])
    expect(["a", "b"], 1, "B before close")
    ctrl(17)
    expect(["a"], 0, "close B")
    ctrl(20, True)
    expect(["a", "b"], 1, "LIFO restores B")
    ctrl(20, True)
    expect(["a", "b", "c"], 2, "LIFO restores C")
    # Address-field focus should not conflict with the window shortcut.
    ctrl(17)
    expect(["a", "b"], 1, "close C before address-focus test")
    ctrl(38)
    ctrl(20, True)
    expect(["a", "b", "c"], 2, "reopen through address focus")
    print("NATIVE_FOLDER_LIFO_PASS", flush=True)

    # Genuine size-pane operation. Its data isn't persisted to QSettings.
    # Snapshot the actual screen for explicit visible review, not an inferred PASS.
    ctrl(22, True)  # Ctrl+Shift+U
    time.sleep(1.25)
    capture("usage-open")
    ctrl(17)
    time.sleep(.7)
    capture("usage-closed")
    # A reopened scan must reflect mutation while its old panel was retired.
    (locations["c"] / "after-close.txt").write_bytes(b"fresh owned content" * 600)
    ctrl(20, True)
    time.sleep(1.25)
    capture("usage-reopened")
    print("NATIVE_SIZE_VISUAL_REVIEW_REQUIRED verify Usage · c, new after-close.txt row and no Usage tab in closed screenshot", flush=True)
    ctrl(17)
    expect(["a", "b", "c"], 2, "close reopened size pane")
    ctrl(20)
    expect(["a", "b", "c", "c"], 3, "create fourth folder tab")
    nav(locations["gone"])
    expect(["a", "b", "c", "gone"], 3, "owned empty folder")
    ctrl(17)
    expect(["a", "b", "c"], 2, "close owned empty folder")
    locations["gone"].rmdir()
    ctrl(20, True)
    expect(["a", "b", "c", "gone"], 3, "unavailable pane retains exact requested route")
    assert proc.poll() is None and ident in d.windows()
    capture("missing-location")
    print("NATIVE_MISSING_PANE_ROUTE_PASS; inspect screenshot for exact error and empty nonactionable grid", flush=True)
finally:
    d.close()
