#!/usr/bin/env python3
"""Native XDND regression with a separate Qt receiving process.

Requires an existing Xvfb executable (MYFM_TEST_XVFB) and libXtst.
Creates its own X display, never uses an inherited graphical session.
Run against the exact package binary via MYFM_GUI, in an isolated sandbox.
"""
import ctypes
import contextlib
import shutil
import ctypes.util
import io
import json
import os
import pathlib
import select
import subprocess
import tempfile
import time
import urllib.parse
import zipfile

root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI", root / "build/qa/myfm")).resolve()
xvfb = pathlib.Path(os.environ["MYFM_TEST_XVFB"]).resolve()
stream_mode = os.environ.get("MYFM_TEST_STREAM_GUI") == "1"
if stream_mode:
    parent_ns = os.environ.get("MYFM_TEST_PARENT_MNT_NS")
    assert parent_ns and parent_ns != os.readlink("/proc/self/ns/mnt"), "Private mount namespace required"
    parent_pid_ns = os.environ.get("MYFM_TEST_PARENT_PID_NS")
    assert parent_pid_ns and parent_pid_ns != os.readlink("/proc/self/ns/pid"), "Private PID namespace required"
    with open("/proc/self/mountinfo") as info:
        assert not any(any(part.startswith("shared:") for part in line.split(" - ", 1)[0].split()[6:])
                       for line in info), "Shared mount propagation refused"
base = pathlib.Path(os.environ.get("MYFM_TEST_STREAM_TMP", root / ".tmp")).resolve()
base.mkdir(exist_ok=True)

@contextlib.contextmanager
def fixture_dir():
    path = pathlib.Path(tempfile.mkdtemp(prefix="native-drag-", dir=base))
    try:
        yield path
    finally:
        # Only test-owned paths in the verified private namespace. Never
        # recursively remove an active FUSE mount even on test failure.
        active = [p for p in (path / "runtime").glob("myfm-stream-*/files") if os.path.ismount(p)]
        for mount in active:
            subprocess.run(["umount", "--", str(mount)], check=False, timeout=10)
        if any(os.path.ismount(p) for p in active):
            raise RuntimeError(f"Retained test directory with live private mount: {path}")
        shutil.rmtree(path)

with fixture_dir() as tmp:
    p = pathlib.Path(tmp)
    env = dict(os.environ)
    for name in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "QT_QPA_PLATFORMTHEME",
                 "QT_STYLE_OVERRIDE", "XAUTHORITY", "DBUS_SESSION_BUS_ADDRESS"):
        env.pop(name, None)
    env.update(QT_QPA_PLATFORM="xcb", MYFM_PRIVATE_DRAG_TEST="1",
               MYFM_TEST_TRASH_HOME_ONLY="1", HOME=str(p / "home"),
               XDG_CONFIG_HOME=str(p / "config"), XDG_STATE_HOME=str(p / "state"),
               XDG_DATA_HOME=str(p / "data"), XDG_CACHE_HOME=str(p / "cache"),
               XDG_RUNTIME_DIR=str(p / "runtime"), TMPDIR=str(p / "private-temp"))
    if stream_mode: env.pop("MYFM_TEST_DISABLE_STREAM_DRAG", None)
    else: env["MYFM_TEST_DISABLE_STREAM_DRAG"] = "1"
    for name in ("HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME",
                 "XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "TMPDIR"):
        pathlib.Path(env[name]).mkdir(mode=0o700)
    rd, wr = os.pipe()
    server_env = dict(env)
    if os.environ.get("MYFM_TEST_XVFB_LIB"):
        server_env["LD_LIBRARY_PATH"] = os.environ["MYFM_TEST_XVFB_LIB"]
    xlog = (p / "xvfb.log").open("wb")
    server = subprocess.Popen([xvfb, "-displayfd", str(wr), "-screen", "0",
                               "1600x900x24", "-nolisten", "tcp", "-noreset"],
                              env=server_env, pass_fds=(wr,), stdout=xlog, stderr=xlog)
    os.close(wr)
    dpy = None
    processes = []
    try:
        assert select.select([rd], [], [], 10)[0], "private Xvfb timed out"
        display = os.read(rd, 128).decode().strip()
        assert display.isdigit(), (display, server.poll(), (p / "xvfb.log").read_text())
        env["DISPLAY"] = ":" + display
        x11 = ctypes.CDLL(ctypes.util.find_library("X11") or "libX11.so.6")
        xtst = ctypes.CDLL(ctypes.util.find_library("Xtst") or "libXtst.so.6")
        x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
        x11.XOpenDisplay.restype = ctypes.c_void_p
        x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
        x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
        xtst.XTestFakeMotionEvent.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int,
                                            ctypes.c_int, ctypes.c_ulong]
        xtst.XTestFakeButtonEvent.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int,
                                            ctypes.c_ulong]
        dpy = x11.XOpenDisplay(env["DISPLAY"].encode())
        assert dpy, "cannot open private display"

        def move(x, y):
            assert xtst.XTestFakeMotionEvent(dpy, 0, x, y, 0)
            x11.XSync(dpy, 0)

        def button(pressed):
            assert xtst.XTestFakeButtonEvent(dpy, 1, int(pressed), 0)
            x11.XSync(dpy, 0)

        def point(path, proc):
            for _ in range(200):
                if path.exists() and path.stat().st_size:
                    return tuple(map(int, path.read_text().split()))
                assert proc.poll() is None, (proc.returncode, path)
                time.sleep(.05)
            raise AssertionError(f"private drag fixture not ready: {path}")

        def stop(proc):
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()

        local = p / "local"; local.mkdir()
        names = ["local name.txt", "日本語 %!.txt"]
        (local / names[0]).write_text("local one")
        (local / names[1]).write_text("local two")
        inner = io.BytesIO()
        with zipfile.ZipFile(inner, "w") as z:
            z.writestr("folder/inside.txt", "folder contents")
            z.writestr("nested %!.txt", "nested contents")
        outer = p / "outer archive.zip"
        with zipfile.ZipFile(outer, "w") as z:
            z.writestr("nested.zip", inner.getvalue())
        enc = lambda s: urllib.parse.quote(str(s), safe="")
        nested = "archive:/" + enc(outer) + "!/" + enc("nested.zip") + "!/"
        if stream_mode:
            # Streaming admission intentionally permits top-level ZIP only.
            outer = p / "streamed.zip"
            outer.write_bytes(inner.getvalue())
            nested = "archive:/" + enc(outer) + "!/"

        for tag, location, selected, expected in (
            ("local", str(local), names, dict(zip(names, ("local one", "local two")))),
            ("archive", nested, ["folder", "nested %!.txt"],
             {"folder": "folder contents", "nested %!.txt": "nested contents"}),
        ):
            ready, receiver_ready, result = [p / f"{tag}-{n}" for n in ("ready", "target", "result")]
            with (p / f"{tag}-receiver.log").open("wb") as rlog, (p / f"{tag}-source.log").open("wb") as slog:
                receiver = subprocess.Popen([gui, "--drag-receiver-test", result, receiver_ready],
                                            env=env, stdout=rlog, stderr=rlog)
                processes.append(receiver)
                source = subprocess.Popen([gui, location, "--external-drag-ui-test", ready, *selected],
                                          env=env, stdout=slog, stderr=slog)
                processes.append(source)
                sx, sy = point(ready, source)
                tx, ty = point(receiver_ready, receiver)
                move(sx, sy); time.sleep(.1); button(True)
                move(sx + 22, sy); time.sleep(.5)
                # Real crossing of the XDND target while the button is held.
                for n in range(1, 11):
                    move(sx + 22 + (tx - sx - 22) * n // 10, sy + (ty - sy) * n // 10)
                    time.sleep(.035)
                time.sleep(.8); button(False)
                code = receiver.wait(timeout=15)
                assert code == 0 and result.exists(), (tag, code, (p / f"{tag}-source.log").read_text(), (p / f"{tag}-receiver.log").read_text())
                records = json.loads(result.read_text())
                assert {r["name"]: r["content"] for r in records} == expected, records
                assert len(records) == len(selected), records
                if tag == "local":
                    assert {pathlib.Path(r["path"]).parent for r in records} == {local}
                    assert all((local / n).is_file() for n in names), "source files deleted"
                else:
                    if stream_mode:
                        mount = pathlib.Path(records[0]["path"]).parent
                        assert mount.name == "files" and mount.parent.parent == pathlib.Path(env["XDG_RUNTIME_DIR"]), records
                        assert os.path.ismount(mount), "streaming unexpectedly fell back to staging"
                        assert all(pathlib.Path(r["path"]).parent == mount for r in records)
                        assert not any(list(pathlib.Path(env[k]).glob("myfm-drag-*")) for k in ("TMPDIR","XDG_RUNTIME_DIR")), "streaming staged files"
                    else:
                        assert pathlib.Path(records[0]["path"]).parent.parent == pathlib.Path(env["TMPDIR"])
                    assert all(pathlib.Path(r["path"]).exists() for r in records), "lease released too early"
                    assert outer.is_file(), "source archive deleted"
                    if stream_mode:
                        # The receiver process has exited and closed all FDs.
                        # Explicitly retire this exact synthetic mount rather
                        # than waiting through the production idle lease.
                        subprocess.run(["umount", "--", str(mount)], check=True, timeout=10)
                stop(source)
            print(f"NATIVE_DND {tag} PASS exact multi-file copy URIs, receiver read after drop")
    finally:
        if dpy:
            button(False)
            x11.XCloseDisplay(dpy)
        for proc in reversed(processes):
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        if server.poll() is None:
            server.terminate(); server.wait(timeout=5)
        os.close(rd)
        xlog.close()
