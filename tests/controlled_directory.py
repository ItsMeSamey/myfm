#!/usr/bin/env python3
"""Linux batch-task integration test. Requires a temporary FS with file leases."""
import ctypes
import os
import fcntl
import json
import pathlib
import signal
import subprocess
import sys
import tempfile

# A write lease holds the actual cp at open until we have a pause receipt.
# This avoids timing assumptions about filesystem speed, caching or reflinks.
signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGIO})
signal.alarm(90)
# Reap the test copy ourselves after killing its owner (PR_SET_CHILD_SUBREAPER).
assert ctypes.CDLL(None).prctl(36, 1, 0, 0, 0) == 0

with tempfile.TemporaryDirectory() as d:
    src = pathlib.Path(d) / "src"
    nested = src / "sub"
    nested.mkdir(parents=True)
    alias = pathlib.Path(d) / "alias"
    alias.symlink_to(nested)
    with subprocess.Popen([sys.argv[1], "--core", "batch-task", "copy", alias, src],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as p:
        assert p.wait(timeout=5) != 0 and b"into itself" in p.stderr.read()
        assert not list(nested.iterdir())


for command in ("cancel", "eof", "resume", "death", "ancestor", "replace", "missing", "outer", "permissions"):
    with tempfile.TemporaryDirectory() as d:
        base = pathlib.Path(d)
        src, dest = base / "src", base / "dest"
        src.mkdir()
        dest.mkdir()
        with (src / "file").open("wb") as f:
            f.write(b"x")
            f.flush()
            fcntl.fcntl(f, fcntl.F_SETLEASE, fcntl.F_WRLCK)
            with subprocess.Popen([sys.argv[1], "--core", "batch-task", "copy", dest, src],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as p:
                assert signal.sigtimedwait({signal.SIGIO}, 5)
                p.stdin.write("pause 1\n")
                p.stdin.flush()
                for line in p.stdout:
                    if line.strip() == "task-state paused 1":
                        break
                else:
                    raise AssertionError("worker exited without pausing")
                assert not (dest / "src").exists()
                fcntl.fcntl(f, fcntl.F_SETLEASE, fcntl.F_UNLCK)
                stage, = dest.glob(".myfm-copy-*")
                payload = stage / "payload"
                if command == "death":
                    p.kill()
                    assert p.wait(timeout=5) == -signal.SIGKILL
                    pid, status = os.waitpid(-1, 0)
                    assert pid > 0 and os.waitstatus_to_exitcode(status) == -signal.SIGKILL
                    assert payload.is_dir() and not (dest / "src").exists()
                    continue
                if command == "permissions":
                    # The originally private outer stage becoming accessible
                    # must refuse both cleanup and publication. Test teardown
                    # owns the synthetic residue; the worker must not chmod.
                    stage.chmod(0o755)
                    p.stdin.write("cancel 2\n")
                    p.stdin.flush()
                    assert p.wait(timeout=5) != 0
                    assert "no longer private" in p.stderr.read()
                    assert "task-state cancelled" not in p.stdout.read()
                    assert stage.is_dir() and payload.is_dir()
                    assert (stage.stat().st_mode & 0o777) == 0o755
                    assert not (dest / "src").exists()
                    stage.chmod(0o700)
                    continue
                if command in ("ancestor", "replace", "missing", "outer"):
                    moved = base / "moved"
                    victim = dict(ancestor=dest, outer=stage).get(command, payload)
                    victim.rename(moved)
                    if command == "missing":
                        # The exact admitted payload was displaced while its
                        # owned cp is confirmed stopped. No other process
                        # should touch that displaced tree. Capture identity
                        # and the small synthetic tree after our rename.
                        def receipt(path):
                            st = path.lstat()
                            return st.st_dev, st.st_ino, st.st_mode, st.st_uid, st.st_gid, st.st_size
                        def tree_receipt(path):
                            return [(str(x.relative_to(path)), receipt(x),
                                     x.read_bytes() if x.is_file() else None)
                                    for x in sorted(path.rglob("*"))]
                        moved_identity = receipt(moved)
                        moved_contents = tree_receipt(moved)
                        stage_identity = receipt(stage)
                    if command != "missing":
                        victim.mkdir()
                        (victim / "sentinel").write_text("independent")
                    action = "cancel" if command in ("replace", "missing") else "resume"
                    p.stdin.write(action + " 2\n")
                    p.stdin.flush()
                    result = p.wait(timeout=5)
                    out = p.stdout.read()
                    error = p.stderr.read()
                    expected = {"ancestor": "Source or destination changed",
                                "replace": "Private copy tree replaced",
                                "missing": "Private copy-stage cleanup incomplete; possible residue at the original destination: Private copy payload moved or missing; cleanup unverified",
                                "outer": "Private copy stage identity changed"}
                    assert expected[command] in error and "panicked" not in error, error
                    assert result != 0 and "task-state cancelled" not in out, (command, out)
                    assert not (dest / "src").exists() and not (moved / "src").exists()
                    if command == "ancestor":
                        assert not list(moved.iterdir())
                    if command != "missing":
                        assert (victim / "sentinel").read_text() == "independent"
                    else:
                        # Cancellation reaped the owned child but could not
                        # prove retirement: no clean receipt/publication and
                        # neither the empty original private stage nor the
                        # displaced payload may be removed or substituted.
                        lines = out.splitlines()
                        # The numeric item receipt counts processed attempts,
                        # not successful publications. A failed attempted
                        # item still emits 1/1 after exact invalidation, but
                        # does not advance confirmed bytes or generate undo.
                        assert lines.count("1 1") == 1, out
                        assert "task-phase retiring-copy" in lines, out
                        assert "task-phase finalizing" in lines, out
                        assert "task-scope final-item" in lines, out
                        assert lines.index("task-phase retiring-copy") < lines.index("task-phase finalizing") < lines.index("1 1") < lines.index("task-scope final-item"), out
                        assert not any(x.startswith(("undo ", "undo-copy ", "move-consumed ")) for x in lines), out
                        changes = [json.loads(x[8:]) for x in lines if x.startswith("changed ")]
                        # A failed owned staging attempt invalidates the
                        # parent scope (the residual stage may be there).
                        assert changes == [{"path": str(dest), "recursive": True}], out
                        byte_receipts = [x.split() for x in lines if x.startswith("bytes ")]
                        if byte_receipts:
                            assert byte_receipts[-1][1] == "0" and int(byte_receipts[-1][2]) > 0, out
                        assert not payload.exists() and not payload.is_symlink()
                        assert stage.is_dir() and receipt(stage) == stage_identity
                        assert (stage.stat().st_mode & 0o777) == 0o700
                        assert not list(stage.iterdir())
                        assert moved.is_dir() and receipt(moved) == moved_identity
                        assert tree_receipt(moved) == moved_contents
                        assert (src / "file").read_bytes() == b"x"
                    assert moved.is_dir()
                    continue
                if command == "eof":
                    p.stdin.close()
                else:
                    p.stdin.write(command + " 2\n")
                    p.stdin.flush()
                assert p.wait(timeout=5) == 0
                out = p.stdout.read().splitlines()
                assert not list(dest.glob(".myfm-copy-*"))
                if command == "resume":
                    assert "task-state running 2" in out and "1 1" in out
                    assert (dest / "src" / "file").read_bytes() == b"x"
                else:
                    epoch = 1 if command == "eof" else 2
                    assert f"task-state cancelled {epoch}" in out
                    assert "1 1" not in out and not (dest / "src").exists()
print("CONTROLLED_DIRECTORY_PASS pause/resume, cancel, EOF, worker death, alias and replacement")

# Exercise the new *single* directory path beyond the existing 8192-entry
# planner budget. Keep the FM53 multi-item boundary fixture independent.
with tempfile.TemporaryDirectory() as name:
    base = pathlib.Path(name)
    src = base / "large-tree"
    src.mkdir()
    for i in range(8200):
        (src / f"entry-{i:05d}").touch()
    payload = src / "actual"
    payload.write_bytes(b"exact staged data")
    os.link(payload, src / "hardlink")
    (src / "symlink").symlink_to("actual")
    for cancel in (False, True):
        dest = base / ("cancelled" if cancel else "published")
        dest.mkdir()
        with payload.open("r+b") as held:
            fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_WRLCK)
            with subprocess.Popen([sys.argv[1], "--core", "batch-task", "copy", dest, src],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True) as worker:
                assert signal.sigtimedwait({signal.SIGIO}, 10)
                lines = []
                for line in worker.stdout:
                    line = line.rstrip("\n")
                    lines.append(line)
                    if line.startswith("task-io "):
                        fields = line.split()
                        assert len(fields) == 3 and all(v.isdecimal() for v in fields[1:])
                        break
                else:
                    raise AssertionError("missing owned-child I/O receipt")
                assert "task-phase preparing" in lines
                assert "task-phase copy-unknown" in lines
                assert "task-scope current-copy" in lines
                worker.stdin.write("pause 1\n")
                worker.stdin.flush()
                for line in worker.stdout:
                    lines.append(line.rstrip("\n"))
                    if line.strip() == "task-state paused 1":
                        break
                else:
                    raise AssertionError("missing actual pause receipt")
                assert not (dest / src.name).exists()
                fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_UNLCK)
                worker.stdin.write(("cancel" if cancel else "resume") + " 2\n")
                worker.stdin.flush()
                assert worker.wait(timeout=20) == 0, worker.stderr.read()
                lines.extend(worker.stdout.read().splitlines())
                assert not any(x.startswith("bytes ") for x in lines)
                assert not list(dest.glob(".myfm-copy-*"))
                result = dest / src.name
                if cancel:
                    assert "task-state cancelled 2" in lines
                    assert "task-phase retiring-copy" in lines
                    assert lines.index("task-phase retiring-copy") < lines.index("task-state cancelled 2")
                    assert "1 1" not in lines and not result.exists()
                else:
                    assert "task-state running 2" in lines and "1 1" in lines
                    assert len(list(result.iterdir())) == 8203
                    assert (result / "actual").read_bytes() == b"exact staged data"
                    assert (result / "actual").samefile(result / "hardlink")
                    assert not (result / "actual").samefile(payload)
                    assert os.readlink(result / "symlink") == "actual"
                assert payload.read_bytes() == b"exact staged data"
print("CONTROLLED_UNKNOWN_DIRECTORY_PROGRESS_PASS actual >8192, current-copy pause/resume/cancel, owned process I/O, exact publication and cleanup")
