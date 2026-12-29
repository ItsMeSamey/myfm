#!/usr/bin/env python3
"""Focused consolidation gate: exact packaged binaries, common scanner, actual PTY.

Only private synthetic data. A separate tmpfs is available only inside a
private bwrap namespace. A failed mount capability probe is an explicit skip,
not a passing cross-filesystem result.
"""
import argparse
import errno
import fcntl
import hashlib
import json
import os
from pathlib import Path
import pty
import queue
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
ARGS = argparse.ArgumentParser()
ARGS.add_argument("--core", required=True, type=Path)
ARGS.add_argument("--ldu", required=True, type=Path)
ARGS.add_argument("--myfm-package", required=True, type=Path)
ARGS.add_argument("--ldu-package", required=True, type=Path)
ARGS.add_argument("--inside", type=Path, help=argparse.SUPPRESS)
ARGS.add_argument("--cross-fixture", action="store_true", help=argparse.SUPPRESS)
ARGS.add_argument("--skip-pty", action="store_true", help="Reuse an already-qualified identical standalone binary")
ARGS.add_argument("--verified-ldu-sha256", help="Exact binary hash recorded by the prior standalone PTY gate")
args = ARGS.parse_args()
for field in ("core", "ldu", "myfm_package", "ldu_package"):
    setattr(args, field, getattr(args, field).resolve())
if args.skip_pty:
    assert args.verified_ldu_sha256, "--skip-pty requires the independently verified exact ELF hash"
    with args.ldu.open("rb") as f:
        actual = hashlib.file_digest(f, "sha256").hexdigest()
    assert actual == args.verified_ldu_sha256, "PTY certification does not cover this binary"

def run(*cmd, timeout=20, **kw):
    return subprocess.run(cmd, capture_output=True, timeout=timeout, **kw)

def package_info(path):
    info = run("bsdtar", "-xOf", path, ".PKGINFO")
    assert info.returncode == 0, info.stderr
    entries = {}
    for line in info.stdout.decode().splitlines():
        if " = " in line:
            k, v = line.split(" = ", 1)
            entries.setdefault(k, []).append(v)
    listing = run("bsdtar", "-tf", path)
    assert listing.returncode == 0
    names = {n for line in listing.stdout.decode().splitlines()
             if (n := line.removeprefix("./")) and not n.endswith("/") and not n.startswith(".")}
    return entries, names

def check_package(work):
    fm, fm_files = package_info(args.myfm_package)
    ldu, ldu_files = package_info(args.ldu_package)
    assert fm["pkgname"] == ["itsmesamey.myfm"] and ldu["pkgname"] == ["itsmesamey.ldu"]
    assert "usr/bin/myfm" in fm_files and "usr/lib/myfm/libmyfm_gui.so" in fm_files and "usr/lib/myfm/myfm-core" not in fm_files and "usr/bin/myfm-devices" not in fm_files
    assert "usr/bin/ldu" in ldu_files and "usr/bin/ldu" not in fm_files
    assert "usr/bin/myfm" not in ldu_files and "usr/lib/myfm/myfm-core" not in ldu_files
    assert not (fm_files & ldu_files), fm_files & ldu_files
    for dep in ldu.get("depend", []):
        name = re.split(r"[<>=]", dep)[0]
        assert name in ("glibc", "libgcc"), dep
    assert {re.split(r"[<>=]", p)[0] for p in ldu.get("provides", [])} >= {"ldu"}
    assert {re.split(r"[<>=]", p)[0] for p in ldu.get("conflict", [])} >= {"ldu", "ldu-bin"}
    assert all("ldu" not in dep.lower() for dep in fm.get("depend", [])), fm
    license_dir = "usr/share/licenses/itsmesamey.ldu/"
    for name in ("LICENSE", "LICENSE-LDU", "THIRD-PARTY-NOTICES.txt.gz", "RUST-STDLIB-COPYRIGHT.html.gz"):
        assert license_dir + name in ldu_files, name
    for package, member, binary in ((args.myfm_package, "usr/bin/myfm", args.core),
                                    (args.ldu_package, "usr/bin/ldu", args.ldu)):
        elf = run("bsdtar", "-xOf", package, member)
        assert elf.returncode == 0 and elf.stdout.startswith(b"\x7fELF")
        with binary.open("rb") as f:
            assert hashlib.sha256(elf.stdout).digest() == hashlib.file_digest(f, "sha256").digest()
    dynamic = run("readelf", "-d", args.ldu)
    assert dynamic.returncode == 0, dynamic.stderr
    needs = re.findall(r"\(NEEDED\).*\[(.*?)\]", dynamic.stdout.decode())
    assert not any(re.search(r"qt|mtp|myfm|gtk|glib-2|x11|wayland", lib, re.I) for lib in needs), needs
    print("LDU_PACKAGE_INDEPENDENT", needs, flush=True)

class UsageSession:
    def __init__(self):
        self.proc = subprocess.Popen([args.core,"--core", "usage-session"], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.pending = queue.Queue()
        self.requests = {}
        self.views = {}
        threading.Thread(target=self.reader, daemon=True).start()

    def reader(self):
        try:
            for line in self.proc.stdout:
                self.pending.put(json.loads(line))
        finally:
            self.pending.put(None)

    def send(self, **event):
        if event["op"] == "subscribe":
            self.requests[event["id"]] = event["request"]
            self.views.pop(event["id"], None)
        self.proc.stdin.write(json.dumps(event) + "\n")
        self.proc.stdin.flush()

    def subscribe(self, view, path, request=1, cross=False):
        self.send(op="subscribe", version=1, id=view, request=request, path=str(path), cross_mounts=cross)

    def event(self, timeout):
        event = self.pending.get(timeout=timeout)
        assert event is not None, "unexpected loss of usage-session"
        view = event["id"]
        if event["request"] != self.requests.get(view):
            return
        kind = event["type"]
        if kind == "begin":
            self.views[view] = {"epoch": event["epoch"], "rows": {}, "state": None, "errors": 0}
            return
        v = self.views[view]
        assert event["epoch"] == v["epoch"], event
        if kind == "rows":
            assert event["version"] == 1 and 1 <= len(event["rows"]) <= 256
            for row in event["rows"]:
                assert len(row) in (10, 11)
                rec = dict(zip(("node", "name", "dir", "allocated", "apparent", "items",
                                "errors", "done", "safe", "excluded", "name_hex"), row))
                v["rows"][rec["node"]] = rec
        elif kind == "remove":
            v["rows"].pop(event["node"], None)
        elif kind == "state":
            v["state"] = event["status"]
            v["errors"] = event.get("errors", 0)

    def wait(self, states, timeout=12):
        until = time.monotonic() + timeout
        while any(self.views.get(v, {}).get("state") != status for v, status in states.items()):
            self.event(max(.01, until - time.monotonic()))
            assert time.monotonic() < until, [(v, self.views.get(v, {}).get("state")) for v in states]

    def named(self, view):
        return {r["name"]: r for r in self.views[view]["rows"].values()}

    def close(self):
        self.proc.stdin.close()
        try:
            assert self.proc.wait(timeout=4) == 0, self.proc.stderr.read()
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
            raise

def pair(path):
    stat = path.lstat()
    return stat.st_blocks * 512, stat.st_size

def sums(rows):
    return tuple(sum(r[key] for r in rows) for key in ("allocated", "apparent"))

def plus(items):
    return tuple(map(sum, zip((0, 0), *items)))

def ncdu_node(raw):
    if isinstance(raw, list):
        record, *children = raw
        assert isinstance(record, dict) and "name" in record
    else:
        record, children = raw, []
    assert isinstance(record, dict) and isinstance(record["name"], str)
    assert all(isinstance(record.get(key, 0), int) and record.get(key, 0) >= 0 for key in ("dsize", "asize"))
    return record, children

def ncdu_sum(tree):
    record, children = ncdu_node(tree)
    return plus([(record.get("dsize", 0), record.get("asize", 0)), *(ncdu_sum(c) for c in children)])

def export(path, cross=False, allow_partial=False):
    cmd = [args.ldu, path, "-o", "-"]
    if cross:
        cmd.append("--cross-mounts")
    result = run(*cmd, stdin=subprocess.DEVNULL, timeout=20)
    assert result.returncode == 0 or allow_partial, result.stderr
    assert b"\x1b" not in result.stdout, "ANSI in redirected ncdu export"
    value = json.loads(result.stdout)
    assert value[:2] == [1, 2] and len(value) == 4 and isinstance(value[2], dict), value[:3]
    record, children = ncdu_node(value[3])
    assert Path(record["name"]).name == path.name, record
    return record, {ncdu_node(x)[0]["name"]: x for x in children}

def export_row_totals(path, cross=False):
    _, children = export(path, cross)
    return plus([ncdu_sum(x) for x in children.values()]), children

def make_scan_tree(path, cross):
    a, b = path / "branch-a", path / "branch-b"
    a.mkdir(); b.mkdir()
    payload = a / "shared.bin"
    payload.write_bytes(b"s" * 8192)
    os.link(payload, b / "hardlink.bin")
    (b / "symbolic").symlink_to(payload)
    # Sparse allocation and apparent-size accounting must be independent.
    with (a / "sparse.bin").open("wb") as f:
        f.seek(3 * 1024 * 1024)
        f.write(b"x")
    (b / "nested").mkdir()
    (b / "nested" / "leaf").write_bytes(b"leaf-data")
    mount = path / "foreign"
    if cross:
        assert mount.stat().st_dev != path.stat().st_dev, "mount fixture is not a different device"
        (mount / "mount-only").write_bytes(b"m" * 16384)
    else:
        assert mount.stat().st_dev == path.stat().st_dev
        mount.rmdir()
    return a, b, payload, mount

def scan_gate(path, cross):
    a, b, payload, mount = make_scan_tree(path, cross)
    expected = plus([pair(x) for x in (a, b, payload, a / "sparse.bin",
                                      b / "symbolic", b / "nested", b / "nested" / "leaf")])
    s = UsageSession()
    try:
        # Child, parent, identical child view: same backing token, no duplicate
        # hardlink bytes across a parent; standalone child has its own accounting.
        s.subscribe(1, a)
        s.subscribe(2, path)
        s.subscribe(3, a)
        s.subscribe(4, b)
        states = {v: "complete" for v in (1, 2, 3, 4)}
        if cross:
            s.subscribe(5, path, cross=True)
            states[5] = "complete"
        s.wait(states)
        children = s.named(2)
        assert sums(children.values()) == expected, (children, expected)
        assert s.named(1) == s.named(3), "identical views don't share arena row identities"
        assert s.named(4)["hardlink.bin"]["allocated"] == pair(payload)[0]
        assert s.named(4)["hardlink.bin"]["apparent"] == pair(payload)[1]
        assert s.named(4)["symbolic"]["dir"] is False
        cli, cli_tree = export_row_totals(path)
        assert cli == expected, (cli, expected)
        assert set(cli_tree) >= {"branch-a", "branch-b"}
        assert "leaf" in {ncdu_node(n)[0]["name"] for n in ncdu_node(next(
            x for x in ncdu_node(cli_tree["branch-b"])[1] if ncdu_node(x)[0]["name"] == "nested"))[1]}
        assert export_row_totals(a)[0] == sums(s.named(1).values())
        assert export_row_totals(b)[0] == sums(s.named(4).values())
        if cross:
            excluded = children["foreign"]
            assert excluded["excluded"] is True and sums([excluded]) == (0, 0)
            foreign = s.named(5)["foreign"]
            add = plus([pair(mount), pair(mount / "mount-only")])
            assert foreign["excluded"] is False and sums([foreign]) == add
            assert sums(s.named(5).values()) == plus([expected, add])
            assert export_row_totals(path, cross=True)[0] == plus([expected, add])
            print("LDU_PRIVATE_CROSS_MOUNT_PARITY", flush=True)
        # Shared node identity persists through navigating away and back.
        s.subscribe(3, b, request=2)
        s.wait({3: "complete"})
        assert s.named(3) == s.named(4), "overlapping view lost shared node identity"
        s.subscribe(3, a, request=3)
        s.wait({3: "complete"})
        assert s.named(3) == s.named(1)
    finally:
        s.close()
    print("LDU_SHARED_SCAN_HARDLINK_SPARSE_SYMLINK_NAVIGATION_PARITY", flush=True)

def permission_gate(path):
    root = path / "permission-fixture"
    root.mkdir()
    denied = root / "unreadable"
    denied.mkdir(); (denied / "secret-fixture").write_bytes(b"test")
    denied.chmod(0)
    try:
        try:
            list(denied.iterdir())
        except PermissionError:
            pass
        else:
            print("LDU_PERMISSION_SKIPPED: runner can read mode-000 directory", flush=True)
            return
        s = UsageSession()
        try:
            s.subscribe(1, root)
            s.wait({1: "error"})
            assert s.views[1]["errors"] > 0
            assert s.named(1)["unreadable"]["errors"] > 0
        finally:
            s.close()
        rec, children = export(root, allow_partial=True)
        assert rec.get("read_error") or ncdu_node(children["unreadable"])[0].get("read_error"), (rec, children)
        print("LDU_PERMISSION_INCOMPLETE_EXPLICIT", flush=True)
    finally:
        denied.chmod(0o700)

def pty_gate(work):
    root = work / "pty-navigation"
    root.mkdir()
    folder = root / "browse-this"
    folder.mkdir()
    (folder / "inside-proof").write_bytes(b"n" * 16384)
    # Non-TTY cannot enable raw mode or emit UI escapes.
    redirected = run(args.ldu, root, stdin=subprocess.DEVNULL)
    assert redirected.returncode != 0 and b"\x1b" not in redirected.stdout + redirected.stderr
    help_result = run(args.ldu, "--help", stdin=subprocess.DEVNULL)
    assert help_result.returncode == 0 and b"\x1b" not in help_result.stdout
    master, slave = pty.openpty()
    original = termios.tcgetattr(slave)
    def resize(rows, cols):
        fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    resize(28, 100)
    def child_setup():
        os.setsid()
        fcntl.ioctl(slave, termios.TIOCSCTTY, 0)
    env = {**os.environ, "TERM": "xterm-256color", "COLORTERM": "truecolor"}
    proc = subprocess.Popen([args.ldu, root, "--no-mouse"], stdin=slave, stdout=slave, stderr=slave,
                            env=env, preexec_fn=child_setup)
    tail = bytearray()
    def pump(timeout=.2):
        readable, _, _ = select.select([master], [], [], timeout)
        if readable:
            try:
                data = os.read(master, 32768)
            except OSError as exc:
                if exc.errno != errno.EIO:
                    raise
                data = b""
            tail.extend(data)
            if len(tail) > 250000:
                del tail[:-150000]
    def wait_for(text, timeout=8):
        deadline = time.monotonic() + timeout
        while text not in tail and time.monotonic() < deadline:
            assert proc.poll() is None, bytes(tail[-1000:])
            pump()
        assert text in tail, (text, bytes(tail[-1000:]))
    try:
        wait_for(b"browse-this")
        # Home selects the parent pseudo-row; j selects the only child.
        os.write(master, b"\x1b[Hj\r")
        tail.clear()
        wait_for(b"inside-proof")
        # One PTY write contains the destructive shortcut and stale approval
        # keys. The file worker can finish while parser events are still
        # buffered. None of those events may approve a not-yet-rendered
        # confirmation; do not send a fresh approval to this fixture.
        tail.clear()
        # More than the parser's 1024-byte read buffer checks that
        # level-triggered input wakes do not strand a second read.
        burst = b"\x1b[Hjd" + b"\r" * 2048
        assert os.write(master, burst) == len(burst)
        resize(29, 101)
        wait_for(b"[Enter] Yes")
        until = time.monotonic() + .3
        while time.monotonic() < until:
            pump(.03)
        assert (folder / "inside-proof").is_file(), "queued Enter approved deletion"
        os.write(master, b"\x1b")
        # Line-diff rendering need not repaint the unchanged target row after
        # dismissal. The following actual resize forces a complete redraw.
        pump(.2)
        assert proc.poll() is None
        print("LDU_REAL_PTY_STALE_CONFIRM_INPUT_REJECTED", flush=True)
        tail.clear()
        resize(10, 48)
        wait_for(b"inside-proof")
        tail.clear()
        os.write(master, b"\x7f")
        wait_for(b"browse-this")
        os.write(master, b"q")
        assert proc.wait(timeout=4) == 0
        pump(.2)
        assert termios.tcgetattr(slave) == original, "terminal modes not restored"
        print("LDU_REAL_PTY_NAVIGATION_RESIZE_REDIRECT_RESTORE", flush=True)
    finally:
        if proc.poll() is None:
            os.killpg(proc.pid, signal.SIGTERM)
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
        os.close(master); os.close(slave)

def inside(work):
    # Do not inherit desktop settings or real session endpoints in the fallback
    # path either; the only filesystem data inspected is the synthetic fixture.
    for name in ("home", "config", "cache", "data", "state", "runtime"):
        (work / name).mkdir(mode=0o700, exist_ok=True)
    os.environ.update(HOME=str(work / "home"), XDG_CONFIG_HOME=str(work / "config"),
                      XDG_CACHE_HOME=str(work / "cache"), XDG_DATA_HOME=str(work / "data"),
                      XDG_STATE_HOME=str(work / "state"), XDG_RUNTIME_DIR=str(work / "runtime"))
    for name in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DBUS_SESSION_BUS_ADDRESS",
                 "DBUS_SYSTEM_BUS_ADDRESS"):
        os.environ.pop(name, None)
    scan_gate(work / "scan", args.cross_fixture)
    permission_gate(work)
    if args.skip_pty:
        print("LDU_PTY_REUSED_EXACT_VERIFIED_HASH", args.verified_ldu_sha256, flush=True)
    else:
        pty_gate(work)

def main():
    if args.inside:
        inside(args.inside)
        return
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="ldu-consolidation-") as directory:
        work = Path(directory)
        check_package(work)
        (work / "scan" / "foreign").mkdir(parents=True)
        # Run entirely in an isolated namespace when available. The host
        # mountpoint is an empty ordinary directory and never mounted itself.
        bwrap = shutil.which("bwrap")
        command = [sys.executable, str(Path(__file__).resolve()), "--inside", str(work),
                   "--core", str(args.core), "--ldu", str(args.ldu),
                   "--myfm-package", str(args.myfm_package), "--ldu-package", str(args.ldu_package)]
        if args.skip_pty:
            command.extend(["--skip-pty", "--verified-ldu-sha256", args.verified_ldu_sha256])
        if bwrap:
            prefix = [bwrap, "--ro-bind", "/", "/", "--bind", str(work), str(work),
                      "--dev", "/dev", "--tmpfs", "/dev/shm", "--tmpfs", "/tmp",
                      "--proc", "/proc", "--unshare-pid", "--unshare-ipc", "--unshare-net",
                      "--die-with-parent", "--tmpfs", str(work / "scan" / "foreign")]
            probe = run(*prefix, "/bin/true", timeout=5)
            if probe.returncode == 0:
                subprocess.run([*prefix, *command, "--cross-fixture"], check=True, timeout=100)
                assert (work / "scan" / "foreign").stat().st_dev == work.stat().st_dev
                assert not list((work / "scan" / "foreign").iterdir())
                return
        print("LDU_CROSS_MOUNT_SKIPPED: private bwrap mount unavailable", flush=True)
        inside(work)

if __name__ == "__main__":
    main()
