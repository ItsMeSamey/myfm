"""Exact top-level Trash Properties summary, shared observers and stale metadata."""
import os
import pathlib
import shutil
import subprocess
import tempfile
from urllib.parse import quote

ROOT = pathlib.Path(__file__).resolve().parents[1]
GUI = pathlib.Path(os.environ.get("MYFM_GUI", ROOT / "build/myfm")).resolve()
CORE = pathlib.Path(os.environ.get("MYFM_CORE", ROOT / "target/release/myfm-core")).resolve()
WRAPPER = r"""
import json, os, sys, time
from pathlib import Path
args = sys.argv[1:]
if args == ["mtp-detect"]:
    print("[]")
    sys.exit(0)
if args and args[0].startswith("mtp-"):
    sys.exit(1)
if args and args[0] == "trash-folder-summary-progress":
    root = Path(os.environ["MYFM_TRASH_SUMMARY_PRIVATE"]).resolve()
    assert len(args) == 6 and args[1] == str(root / "data/Trash/files/folder")
    assert args[2] and args[3] == "" and args[2] == args[4] and args[5]
    with open(os.environ["MYFM_TRASH_SUMMARY_LOG"], "a") as log: log.write("summary\n")
    mode = os.environ["MYFM_TRASH_SUMMARY_MODE"]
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
    if mode == "stale":
        metadata = root / "data/Trash/info/folder.trashinfo"
        assert metadata.is_file() and not metadata.is_symlink()
        replacement = metadata.with_suffix(".replacement")
        replacement.write_bytes(metadata.read_bytes())
        replacement.replace(metadata)
real = os.environ["MYFM_TRASH_REAL_CORE"]
os.execv(real, [real, *args])
"""


def run(work, mode):
    work.mkdir(mode=0o700)
    for name in ("home", "runtime", "config", "state", "data", "cache", "build"):
        (work / name).mkdir(mode=0o700)
    (work / "target/release").mkdir(parents=True)
    shutil.copy2(GUI, work / "build/myfm")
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
    print(result.stderr.strip())


if __name__ == "__main__":
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="trash-contents-") as directory:
        for mode in ("real", "partial", "cancel", "stale", "limited", "regress"):
            run(pathlib.Path(directory) / mode, mode)
