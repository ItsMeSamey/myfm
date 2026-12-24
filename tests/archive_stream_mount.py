"""Opt-in isolated native FUSE test, never invoked by ordinary package checks."""
import json
import mmap
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse
import zipfile

if os.environ.get("MYFM_TEST_STREAM_MOUNT") != "1":
    raise SystemExit("Explicit MYFM_TEST_STREAM_MOUNT=1 required for native private FUSE test")
parent_namespace = os.environ.get("MYFM_TEST_PARENT_MNT_NS")
if not parent_namespace or parent_namespace == os.readlink("/proc/self/ns/mnt"):
    raise SystemExit("Run the fixture in a separate private mount namespace")
parent_pid_namespace=os.environ.get("MYFM_TEST_PARENT_PID_NS")
if not parent_pid_namespace or parent_pid_namespace == os.readlink("/proc/self/ns/pid"):
    raise SystemExit("Run the fixture in a separate PID namespace for guaranteed descendant cleanup")
with open("/proc/self/mountinfo") as info:
    if any(any(part.startswith("shared:") for part in line.split(" - ", 1)[0].split()[6:])
           for line in info):
        raise SystemExit("Shared mount propagation is not allowed for this fixture")
root = pathlib.Path(__file__).resolve().parents[1]
core = pathlib.Path(os.environ.get("MYFM_CORE", root / "target/release/myfm-core")).resolve()
base = pathlib.Path(os.environ.get("MYFM_TEST_STREAM_TMP", root / ".tmp")).resolve()
base.mkdir(exist_ok=True)
fixture = pathlib.Path(tempfile.mkdtemp(prefix="vfs-", dir=base))
lease = fixture / "myfm-stream-fixture"
mount = lease / "files"
control = lease / "control"
lease.mkdir(mode=0o700)
mount.mkdir(mode=0o700)
proc = peer = fd = dirfd = None
server = socket.socket(socket.AF_UNIX)
try:
    assert len(os.fsencode(control)) < 108, "Use a short project-local MYFM_TEST_STREAM_TMP path"
    archive = fixture / "archive.zip"
    data = bytes(range(251)) * 32000
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as z:
        z.writestr("tree/media.bin", data)
        z.writestr("tree/stored.bin", data, compress_type=zipfile.ZIP_STORED)
        z.writestr("not-selected.txt", "private")
    st = archive.stat()
    identity = ":".join(str(v) for v in (st.st_dev, st.st_ino, st.st_ctime_ns // 10**9,
        st.st_ctime_ns % 10**9, st.st_size, st.st_mtime_ns // 10**9, st.st_mtime_ns % 10**9))
    payload = json.dumps([{"uri": "archive:/" + urllib.parse.quote(str(archive), safe="") + "!/tree",
                           "kind": "directory", "identity": identity}])
    server.bind(str(control))
    server.listen(1)
    server.settimeout(5)
    proc = subprocess.Popen([core, "archive-vfs", mount, payload, control],
                            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    peer, _ = server.accept()
    peer.settimeout(20)
    server.close()
    control.unlink(missing_ok=True)
    response = b""
    while len(response) < 6:
        chunk = peer.recv(6 - len(response))
        assert chunk, ("helper unavailable", proc.poll())
        response += chunk
    assert response == b"READY\n", response
    assert os.path.ismount(mount)
    assert sorted(p.name for p in mount.iterdir()) == ["tree"]
    # A is sent only after the native drag's exec() returns accepted.
    peer.sendall(b"A")
    time.sleep(.1)
    visible = mount / "tree/media.bin"
    assert visible.stat().st_size == len(data)
    # A separate receiving process opens the advertised ordinary local paths
    # only after the accepted lease marker, rather than accessing the archive.
    for path in (visible, mount / "tree/stored.bin"):
        subprocess.run([sys.executable, "-c",
            "import os,sys; f=os.open(sys.argv[1],os.O_RDONLY); "
            "assert os.pread(f,257,12345)==bytes((i%251 for i in range(12345,12602))); os.close(f)",
            str(path)], check=True, timeout=10)
    assert not (mount / "not-selected.txt").exists()
    try:
        probe = os.open(visible, os.O_WRONLY)
    except OSError:
        pass
    else:
        os.close(probe)
        raise AssertionError("read-only mount accepted write open")
    for path in (visible, mount / "tree/stored.bin"):
        first = os.open(path, os.O_RDONLY)
        second = os.open(path, os.O_RDONLY)
        try:
            for offset in (len(data)-200, 17, len(data)-401, 1003):
                for handle in (first, second):
                    assert os.pread(handle, 97, offset) == data[offset:offset+97]
            os.close(second); second = None
            second = os.open(path, os.O_RDONLY)
            assert os.pread(second, 97, len(data)-300) == data[-300:-203]
            with mmap.mmap(first, 0, access=mmap.ACCESS_READ) as mapped:
                assert mapped[100:150] == data[100:150]
        finally:
            os.close(first)
            if second is not None:
                os.close(second)
    fd = os.open(visible, os.O_RDONLY)
    dirfd = os.open(mount / "tree", os.O_RDONLY | os.O_DIRECTORY)
    # A canceled/expired lease denies new opens, but the fd held by a
    # recipient remains usable until it closes. No timed forced unmount.
    peer.sendall(b"C")
    for _ in range(100):
        try:
            probe = os.open(visible, os.O_RDONLY)
        except OSError:
            break
        else:
            os.close(probe)
            time.sleep(.02)
    else:
        raise AssertionError("retiring mount still accepts new opens")
    assert os.pread(fd, 70, len(data)-70) == data[-70:]
    assert proc.poll() is None
    os.close(fd); fd = None
    assert proc.poll() is None, "open directory was revoked during retirement"
    assert sorted(os.listdir(dirfd)) == ["media.bin", "stored.bin"]
    os.close(dirfd); dirfd = None
    assert proc.wait(timeout=10) == 0, proc.stderr.read()
    report = proc.stderr.read().decode()
    assert "STREAM_RETIRE handles=0" in report, report
    line = next(line for line in report.splitlines() if line.startswith("STREAM_WORK "))
    work = dict(item.split("=") for item in line.split()[1:])
    print("Native archive member work:", work)
    assert 0 < int(work["logical"]) <= int(work["decoded"]) <= 8*1024**3
    assert int(work["replayed"]) <= 256*1024**2 and int(work["restarts"]) <= 64
    assert not os.path.ismount(mount)
    assert archive.is_file()
    print("FUSE archive stream PASS: exact seek/mmap, selected files only, read-only, held-handle retirement")
finally:
    if fd is not None:
        os.close(fd)
    if dirfd is not None:
        os.close(dirfd)
    if peer:
        try:
            peer.sendall(b"C")
        except OSError:
            pass
        peer.close()
    server.close()
    if proc and proc.poll() is None:
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
    # Never recursively clean a mount that failed to retire.
    if proc and proc.returncode:
        print("Native helper stderr on failure:", proc.stderr.read().decode(errors="replace"), file=sys.stderr)
    def mounted():
        # os.path.ismount can return false for a disconnected FUSE endpoint.
        with open("/proc/self/mountinfo") as info:
            return any(line.split(" - ",1)[0].split()[4] == str(mount) for line in info)
    if mounted():
        # This process already proved a private user/mount/PID namespace;
        # unmount only the exact fixture mount, never a user mount.
        subprocess.run(["fusermount3", "-u", "--", str(mount)], check=False, timeout=10)
    if not mounted():
        shutil.rmtree(fixture)
    else:
        print(f"Private fixture mount retained until namespace exit: {mount}", file=sys.stderr)
