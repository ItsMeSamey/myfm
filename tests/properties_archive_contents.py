"""Actual archive Properties summary and isolated last-observer cancellation."""
from qa_bundle import install_gui
import os
import pathlib
import shutil
import subprocess
import tempfile
import zipfile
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
if args and args[0] == "archive-folder-summary-progress":
    with open(os.environ["MYFM_ARCHIVE_SUMMARY_LOG"], "a") as f:
        f.write("summary\n")
    if os.environ["MYFM_ARCHIVE_SUMMARY_CANCEL"] == "1":
        # Test-only known provisional protocol record. The worker remains
        # held for late observer attachment/cancellation.
        print(json.dumps(dict(type="progress",version=1,apparent="3",items=1,
                              unknown=0,skipped=0,complete=False)), flush=True)
        Path(os.environ["MYFM_ARCHIVE_SUMMARY_MARKER"]).touch()
        while True: time.sleep(1)
real = os.environ["MYFM_ARCHIVE_REAL_CORE"]
os.execv(real, [real,"--core", *args])
"""

def run(work, cancel):
    work.mkdir(mode=0o700)
    for name in ("home", "runtime", "config", "state", "data", "cache", "build"):
        (work / name).mkdir(mode=0o700)
    (work / "target/release").mkdir(parents=True)
    install_gui(GUI,work / "build/myfm")
    shim = work / "target/release/myfm-core"
    shim.write_text("#!/usr/bin/python3\n" + WRAPPER)
    shim.chmod(0o700)
    archive = work / "fixture.zip"
    with zipfile.ZipFile(archive, "w") as z:
        z.writestr("folder/a", b"abc")
        z.writestr("folder/sub/b", b"12345")
        z.writestr("elsewhere", b"outside")
    log, marker = work / "wire.log", work / "started"
    env = dict(os.environ, HOME=str(work / "home"), XDG_RUNTIME_DIR=str(work / "runtime"),
               XDG_CONFIG_HOME=str(work / "config"), XDG_STATE_HOME=str(work / "state"),
               XDG_DATA_HOME=str(work / "data"), XDG_CACHE_HOME=str(work / "cache"),
               QT_QPA_PLATFORM="offscreen", MYFM_TEST_TRASH_HOME_ONLY="1",
               MYFM_ARCHIVE_REAL_CORE=str(CORE), MYFM_ARCHIVE_SUMMARY_LOG=str(log),
               MYFM_ARCHIVE_SUMMARY_MARKER=str(marker), MYFM_ARCHIVE_SUMMARY_CANCEL=str(int(cancel)))
    for k in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DBUS_SESSION_BUS_ADDRESS",
              "QT_QPA_PLATFORMTHEME", "QT_STYLE_OVERRIDE"):
        env.pop(k, None)
    uri = "archive:/" + quote(str(archive), safe="") + "!/"
    result = subprocess.run([work / "build/myfm", uri, "--properties-archive-contents-test"],
                            env=env, capture_output=True, text=True, timeout=15)
    assert result.returncode == 0 and "ARCHIVE_CONTENTS" in result.stderr, (result.returncode, result.stderr)
    assert log.read_text().splitlines() == ["summary"]
    print(result.stderr.strip())

if __name__ == "__main__":
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="archive-contents-") as directory:
        work = pathlib.Path(directory)
        run(work / "real", False)
        run(work / "cancel", True)
