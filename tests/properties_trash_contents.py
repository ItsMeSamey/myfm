"""Exact top-level Trash Properties summary, shared observers and stale metadata."""
from qa_bundle import install_gui
import os
import pathlib
import shutil
import subprocess
import struct
import tempfile
from urllib.parse import quote

ROOT = pathlib.Path(__file__).resolve().parents[1]
GUI = pathlib.Path(os.environ.get("MYFM_GUI", ROOT / "build/qa/myfm")).resolve()
CORE = pathlib.Path(os.environ.get("MYFM_CORE", ROOT / "target/qa/myfm")).resolve()
WRAPPER = r"""
import json, os, sys, time
from pathlib import Path
assert sys.argv[1]=="--core";args = sys.argv[2:]
if args == ["mtp-detect"]:
    print("[]")
    sys.exit(0)
if args and args[0].startswith("mtp-"):
    sys.exit(1)
if args and args[0] == "trash-folder-summary-progress":
    root = Path(os.environ["MYFM_TRASH_SUMMARY_PRIVATE"]).resolve()
    assert len(args) == 6 and args[1] == str(root / "data/Trash/files/folder")
    mode = os.environ["MYFM_TRASH_SUMMARY_MODE"]
    nested = mode.startswith("nested-")
    assert args[2] and args[5] and args[4]
    if nested:
        assert args[3] == "sub/selected" and args[2] != args[4]
    else:
        assert args[3] == "" and args[2] == args[4]
    with open(os.environ["MYFM_TRASH_SUMMARY_LOG"], "a") as log: log.write("summary\n")
    mode = mode.removeprefix("nested-")
    if mode == "cancel":
        print(json.dumps(dict(type="progress",version=1,apparent="3",allocated="4096",
                              items=1,errors=0,limited=False,complete=False)), flush=True)
        Path(os.environ["MYFM_TRASH_SUMMARY_MARKER"]).touch()
        while True: time.sleep(1)
    if mode == "regress":
        # A regressing provisional receipt must fail closed, not retain
        # the earlier count or advertise a terminal total.
        row = dict(type="progress",version=1,apparent="3",allocated="4096",
                   items=1,errors=0,limited=False,complete=False)
        print(json.dumps(row),flush=True)
        row["apparent"] = "2"
        print(json.dumps(row),flush=True)
        sys.exit(0)
    if mode == "limited":
        # UI protocol-only limit receipt; Rust unit fixture exercises the
        # actual bounded walk with a deliberately near-exhausted budget.
        print(json.dumps(dict(type="result",version=1,apparent=os.environ["MYFM_TRASH_SUMMARY_APPARENT"],
            allocated=os.environ["MYFM_TRASH_SUMMARY_ALLOCATED"],items=int(os.environ["MYFM_TRASH_SUMMARY_ITEMS"]),
            errors=0,limited=True,complete=False)),flush=True)
        sys.exit(0)
    if mode in ("stale", "stale-info"):
        metadata = root / "data/Trash/info/folder.trashinfo"
        assert metadata.is_file() and not metadata.is_symlink()
        replacement = metadata.with_suffix(".replacement")
        replacement.write_bytes(metadata.read_bytes())
        replacement.replace(metadata)
    if mode == "stale-leaf":
        selected = root / "data/Trash/files/folder/sub/selected"
        selected.rename(selected.with_name("retired"))
        selected.mkdir()
        (selected / "replacement").write_bytes(b"new object")
real = os.environ["MYFM_TRASH_REAL_CORE"]
os.execv(real, [real,"--core", *args])
"""


def run(work, mode):
    work.mkdir(mode=0o700)
    for name in ("home", "runtime", "config", "state", "data", "cache", "build"):
        (work / name).mkdir(mode=0o700)
    (work / "target/release").mkdir(parents=True)
    install_gui(GUI,work / "build/myfm")
    shim = work / "target/release/myfm-core"
    shim.write_text("#!/usr/bin/python3\n" + WRAPPER)
    shim.chmod(0o700)
    folder = work / "data/Trash/files/folder"
    folder.mkdir(parents=True)
    info = work / "data/Trash/info"
    info.mkdir(parents=True)
    origin = work / "original/folder"
    origin.parent.mkdir()
    metadata = info / "folder.trashinfo"
    metadata.write_text("[Trash Info]\nPath=" + quote(str(origin)) +
                        "\nDeletionDate=2026-12-24T00:00:00\n")
    (folder / "a").write_bytes(b"abc")
    (folder / "alias").hardlink_to(folder / "a")
    (folder / "sub").mkdir()
    (folder / "sub/b").write_bytes(b"12345")
    outside = work / "outside"
    outside.write_bytes(b"do not include")
    (folder / "link").symlink_to(outside)
    entries = [folder / p for p in ("a", "alias", "sub", "sub/b", "link")]
    blocked = folder / "blocked"
    if mode == "partial":
        assert os.geteuid() != 0
        blocked.mkdir()
        (blocked / "unreadable.txt").write_bytes(b"not known")
        blocked.chmod(0)
        entries.append(blocked)

    if mode.startswith("nested-"):
        selected = folder / "sub/selected"
        selected.mkdir()
        (selected / "c").write_bytes(b"nested exact")
        (selected / "alias").hardlink_to(selected / "c")
        (selected / "link").symlink_to(outside)
        entries = [selected / name for name in ("c", "alias", "link")]
    if mode == "limited":
        entries = [folder / "a"]
    seen = set()
    apparent = allocated = 0
    for path in entries:
        data = path.lstat()
        identity = (data.st_dev, data.st_ino)
        if identity not in seen:
            seen.add(identity)
            apparent += data.st_size
            allocated += data.st_blocks * 512
    log, marker = work / "wire.log", work / "started"
    env = dict(os.environ, HOME=str(work / "home"), XDG_RUNTIME_DIR=str(work / "runtime"),
               XDG_CONFIG_HOME=str(work / "config"), XDG_STATE_HOME=str(work / "state"),
               XDG_DATA_HOME=str(work / "data"), XDG_CACHE_HOME=str(work / "cache"),
               QT_QPA_PLATFORM="offscreen", MYFM_TEST_TRASH_HOME_ONLY="1",
               MYFM_TRASH_REAL_CORE=str(CORE), MYFM_TRASH_SUMMARY_PRIVATE=str(work),
               MYFM_TRASH_SUMMARY_LOG=str(log), MYFM_TRASH_SUMMARY_MARKER=str(marker),
               MYFM_TRASH_SUMMARY_MODE=mode, MYFM_TRASH_SUMMARY_ITEMS=str(len(entries)),
               MYFM_TRASH_SUMMARY_APPARENT=str(apparent), MYFM_TRASH_SUMMARY_ALLOCATED=str(allocated))
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DBUS_SESSION_BUS_ADDRESS",
                "QT_QPA_PLATFORMTHEME", "QT_STYLE_OVERRIDE"):
        env.pop(key, None)
    if mode == "nested-real":
        def identity(path):
            m = path.lstat()
            return f"{m.st_dev}:{m.st_ino}:{m.st_ctime_ns // 1000000000}:{m.st_ctime_ns % 1000000000}:{m.st_size}:{m.st_mode}"
        args = [str(folder), identity(folder), "sub", identity(metadata)]
        output = subprocess.check_output([CORE,"--core", "trash-browse-receipts", *args], env=env, timeout=5)
        assert output[:4] == b"MTR1"
        count = struct.unpack_from("<I", output, 4)[0]
        assert 0 < count <= 8 * 1024 * 1024
        side, packet = output[8:8+count], output[8+count:]
        rows = struct.unpack_from("<I", packet)[0]
        arena = packet[4+32*rows:]
        receipts = {}
        ordinary = {}
        for i in range(rows):
            size, mtime, start, length, flags, offset = struct.unpack_from("<QqIIII", packet, 4+32*i)
            name = arena[start:start+length].decode()
            ordinary[name] = (size, mtime, flags)
            if offset:
                n = struct.unpack_from("<H", side, offset-1)[0]
                receipts[name] = side[offset+1:offset+1+n].decode()
        assert receipts == {"selected": identity(folder / "sub/selected")}
        legacy = subprocess.check_output([CORE,"--core", "trash-browse", *args[:3]], env=env, timeout=5)
        old_rows = struct.unpack_from("<I", legacy)[0]
        old_arena = legacy[4+32*old_rows:]
        old = {}
        for i in range(old_rows):
            size, mtime, start, length, flags, offset = struct.unpack_from("<QqIIII", legacy, 4+32*i)
            assert offset == 0
            old[old_arena[start:start+length].decode()] = (size, mtime, flags)
        assert old == ordinary
        print("TRASH_NESTED_RECEIPT legacy packed listing unchanged PASS")
        for bad in ([args[0], args[1], "sub/../escape", args[3]],
                    [args[0], args[1], "sub", "stale"],
                    [str(outside), identity(outside), "", args[3]]):
            rejected = subprocess.run([CORE,"--core", "trash-browse-receipts", *bad], env=env,
                                      capture_output=True, timeout=5)
            assert rejected.returncode != 0 and not rejected.stdout
        print("TRASH_NESTED_RECEIPT exact header/leaf and escape rejection PASS")
    try:
        result = subprocess.run([work / "build/myfm", "trash:/", "--properties-trash-contents-test"],
                                env=env, capture_output=True, text=True, timeout=15)
    finally:
        if mode == "partial":
            blocked.chmod(0o700)

    assert result.returncode == 0 and f"TRASH_CONTENTS {mode} PASS" in result.stderr, (
        result.returncode, result.stderr)
    assert log.read_text() == "summary\n"
    assert (folder / "a").read_bytes() == (folder / "alias").read_bytes() == b"abc"
    assert (folder / "sub/b").read_bytes() == b"12345" and outside.read_bytes() == b"do not include"
    assert (folder / "link").is_symlink() and metadata.exists() and not origin.exists()
    if mode == "nested-stale-leaf":
        assert (folder / "sub/retired/c").read_bytes() == b"nested exact"
        assert (folder / "sub/selected/replacement").read_bytes() == b"new object"
    elif mode.startswith("nested-"):
        assert (folder / "sub/selected/c").read_bytes() == b"nested exact"
    print(result.stderr.strip())


if __name__ == "__main__":
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="trash-contents-") as directory:
        all_modes = ("real", "partial", "cancel", "stale", "limited", "regress",
                     "nested-real", "nested-cancel", "nested-stale-info", "nested-stale-leaf")
        cases = os.environ.get("MYFM_TRASH_SUMMARY_CASES")
        modes = tuple(cases.split(",")) if cases is not None else all_modes
        assert modes and len(set(modes)) == len(modes) and all(mode in all_modes for mode in modes)
        for mode in modes:
            run(pathlib.Path(directory) / mode, mode)
