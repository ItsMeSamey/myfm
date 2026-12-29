"""Pinned compressor output, cancellation and replacement races (synthetic only)."""
import gzip
import os
from pathlib import Path
import shutil
import select
import signal
import subprocess
import tarfile
import tempfile
import time
import zipfile

ROOT = Path(__file__).resolve().parents[1]
CORE = Path(os.environ.get("MYFM_CORE", ROOT / "target/qa/myfm")).resolve()
assert os.environ.get("MYFM_ARCHIVE_COMPRESSION_STAGE_FIXTURE") == "1"
assert CORE.is_file()

def wait(predicate, proc):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if predicate():
            return
        assert proc.poll() is None, "compressor terminated before fixture barrier"
        time.sleep(.01)
    raise AssertionError("private fixture barrier timed out")

with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="archive-compress-stage-") as tmp:
    root = Path(tmp)
    source = root / "source"
    source.mkdir()
    payload = b"exact source bytes\n"
    (source / "one.txt").write_bytes(payload)
    (source / "two.txt").write_bytes(b"two")
    # Actual supported commands: stdout archive streams must retain normal
    # member names, payloads and the raw compressor's exact contents.
    assert shutil.which("bsdtar") and shutil.which("gzip")
    for suffix in (".zip", ".tar.gz", ".tar.zst"):
        dest = root / ("ordinary" + suffix)
        subprocess.run([CORE,"--core", "archive", dest, source, "one.txt", "two.txt"],
                       check=True, capture_output=True, timeout=10)
        if suffix == ".zip":
            with zipfile.ZipFile(dest) as archive:
                assert sorted(archive.namelist()) == ["one.txt", "two.txt"]
                assert archive.read("one.txt") == payload
                assert archive.read("two.txt") == b"two"
        elif suffix == ".tar.zst":
            listing = subprocess.run(["bsdtar", "-tf", dest], check=True,
                                     capture_output=True, timeout=10)
            assert sorted(listing.stdout.splitlines()) == [b"one.txt", b"two.txt"]
            for name, data in (("one.txt", payload), ("two.txt", b"two")):
                member = subprocess.run(["bsdtar", "-xOf", dest, name], check=True,
                                        capture_output=True, timeout=10)
                assert member.stdout == data
        else:
            with tarfile.open(dest) as archive:
                assert sorted(archive.getnames()) == ["one.txt", "two.txt"]
                assert archive.extractfile("one.txt").read() == payload
                assert archive.extractfile("two.txt").read() == b"two"
    raw = root / "ordinary.gz"
    subprocess.run([CORE,"--core", "archive", raw, source, "one.txt"], check=True, capture_output=True, timeout=10)
    assert gzip.decompress(raw.read_bytes()) == payload
    (source / "-").write_bytes(b"literal dash filename")
    dash = root / "literal-dash.gz"
    subprocess.run([CORE,"--core", "archive", dash, source, "-"], check=True, capture_output=True, timeout=10)
    assert gzip.decompress(dash.read_bytes()) == b"literal dash filename"
    assert not list(root.glob(".myfm-extract-*"))

    fakebin = root / "bin"
    fakebin.mkdir()
    worker = fakebin / "bsdtar"
    worker.write_text("""#!/usr/bin/python3
import io, os, pathlib, sys, time, zipfile
assert sys.argv[1:] == ['-c', '--format=zip', '-f', '/proc/self/fd/1', '--', 'one.txt']
assert pathlib.Path('one.txt').read_bytes() == b'exact source bytes\\n'
# Barrier after the native helper has acquired stdout and cwd, before any
# bytes are written. The test can replace only its disposable fixture paths.
ready=pathlib.Path(os.environ['MYFM_COMPRESS_READY'])
release=pathlib.Path(os.environ['MYFM_COMPRESS_RELEASE'])
marker=ready.with_suffix(".pid.tmp")
marker.write_text(str(os.getpid()))
marker.replace(ready)
deadline=time.monotonic()+6
while not release.exists():
    if time.monotonic()>=deadline: raise SystemExit(97)
    time.sleep(.01)
buffer=io.BytesIO()
with zipfile.ZipFile(buffer,'w') as archive: archive.writestr('one.txt',pathlib.Path('one.txt').read_bytes())
with open('/proc/self/fd/1', 'wb') as output:
    output.write(buffer.getvalue())
""")
    worker.chmod(0o700)

    def run_case(case):
        parent = root / case
        parent.mkdir()
        dest = parent / "result.zip"
        ready = root / (case + ".ready")
        release = root / (case + ".release")
        env = dict(os.environ, PATH=str(fakebin), MYFM_COMPRESS_READY=str(ready),
                   MYFM_COMPRESS_RELEASE=str(release))
        proc = subprocess.Popen([CORE,"--core", "archive", dest, source, "one.txt"],
                                env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        pidfd = None
        try:
            wait(ready.is_file, proc)
            pidfd = os.pidfd_open(int(ready.read_text()))
            stages = list(parent.glob(".myfm-extract-*"))
            assert len(stages) == 1 and (stages[0] / "archive").is_file(), stages
            stage = stages[0]
            if case == "parent-replaced":
                moved = root / "moved-parent"
                parent.rename(moved)
                parent.mkdir()
                (parent / "sentinel").write_bytes(b"keep parent replacement")
                # Create a pathname matching the moved stage, but with an
                # unrelated decoy file; never write or remove this inode.
                decoy = parent / stage.name
                decoy.mkdir()
                (decoy / "archive").write_bytes(b"keep exact replacement")
            elif case == "member-replaced":
                (stage / "archive").rename(stage / "held-original")
                decoy = parent / "sentinel"
                decoy.write_bytes(b"keep unrelated file")
                (stage / "archive").symlink_to(decoy)
            elif case == "destination-exists":
                dest.write_bytes(b"keep winner")
            elif case == "cancel":
                proc.send_signal(signal.SIGTERM)
            else:
                raise AssertionError(case)
            if case != "cancel":
                release.touch()
            stdout, stderr = proc.communicate(timeout=10)
            assert proc.returncode != 0, (case, stdout, stderr)
            if case == "parent-replaced":
                assert not dest.exists() and (parent / "sentinel").read_bytes() == b"keep parent replacement"
                assert (decoy / "archive").read_bytes() == b"keep exact replacement"
                # The helper completed the original still-held descriptor,
                # never the replacement, but no destination was published.
                with zipfile.ZipFile(moved / stage.name / "archive") as archive:
                    assert archive.read("one.txt") == payload
            elif case == "member-replaced":
                assert not dest.exists() and decoy.read_bytes() == b"keep unrelated file"
                assert (stage / "archive").is_symlink()
                with zipfile.ZipFile(stage / "held-original") as archive:
                    assert archive.read("one.txt") == payload
            elif case == "destination-exists":
                assert dest.read_bytes() == b"keep winner" and not stage.exists()
            elif case == "cancel":
                assert stderr.strip() == b"Archive operation cancelled", stderr
                assert not dest.exists() and not stage.exists()
                # Exact pidfd was acquired while our private fake helper
                # held the barrier. No PID-reuse-based status or signal.
                assert select.select([pidfd], [], [], 0)[0], "helper still alive after cancel"
            print("ARCHIVE_COMPRESS_STAGE_PASS", case, flush=True)
        finally:
            if pidfd is not None:
                os.close(pidfd)
            if proc.poll() is None:
                # Cooperative cancellation only; bounded synthetic helper
                # will exit at its own deadline even if the test assertion fails.
                proc.send_signal(signal.SIGTERM)
                proc.communicate(timeout=10)

    for case in ("parent-replaced", "member-replaced", "destination-exists", "cancel"):
        run_case(case)
    assert (source / "one.txt").read_bytes() == payload
    print("ARCHIVE_COMPRESS_STAGE_PASS actual ZIP/TAR/GZIP/ZSTD and four exact private races", flush=True)
