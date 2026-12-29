"""Real Trash clipboard task boundaries with a private synthetic Trash only.

Hold the first actual cp open with a kernel lease, admit Pause/Cancel, then
release. A started item commits normally; no unstarted item may mutate.
"""
import contextlib
import fcntl
import json
import os
import pathlib
import queue
import signal
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse

CORE = pathlib.Path(sys.argv[1]).resolve(strict=True)
ROOT = pathlib.Path(__file__).resolve().parents[1] / "target" / "myfm-trash-task-fixtures"
ROOT.mkdir(exist_ok=True)
SIG = {signal.SIGIO}


def exercise(cancel=False, prior_failure=False, moving=False):
    assert not (moving and prior_failure)
    cross_device = moving and cancel
    # A same-filesystem cut is atomic rename, so no cp lease to hold. For
    # this case, put only the tiny owned receipt fixture on a second filesystem.
    with contextlib.ExitStack() as stack:
        work = stack.enter_context(tempfile.TemporaryDirectory(prefix="trash-task-", dir=ROOT))
        root = pathlib.Path(work)
        files = root / "data/Trash/files"
        infos = root / "data/Trash/info"
        dest = (pathlib.Path(stack.enter_context(tempfile.TemporaryDirectory(
            prefix="myfm-trash-cut-task-", dir="/dev/shm"))) / "dest"
                if cross_device else root / "dest")
        original = root / "original"
        for directory in (files, infos, dest, original):
            directory.mkdir(parents=True)
        if cross_device:
            assert files.stat().st_dev != dest.stat().st_dev, "cross-device cut fixture requires distinct filesystems"
        env = {**os.environ, "XDG_DATA_HOME": str(root / "data"),
               "MYFM_TEST_TRASH_HOME_ONLY": "1", "PATH": "/usr/bin"}
        names = ("first", "second", "third")
        for name in names:
            (files / name).write_text(name)
            (infos / (name + ".trashinfo")).write_text(
                "[Trash Info]\nPath=" + urllib.parse.quote(str(original / name)) +
                "\nDeletionDate=2026-12-24T00:00:00\n")
        metadata_before = {n: (infos / (n + ".trashinfo")).read_bytes() for n in names}
        listed = json.loads(subprocess.check_output([CORE,"--core", "trash-list"], env=env, timeout=10))
        identities = {r["file"]: r["identity"] for r in listed}
        args = []
        for name in names:
            args += [str(files / name), identities[str(files / name)], ""]
        rows = json.loads(subprocess.check_output(
            [CORE,"--core", "trash-transfer-describe", *args], env=env, timeout=10))
        descriptors = [json.dumps(row) for row in rows]
        if prior_failure:
            (dest / "first").write_text("independent")
        held_name = "second" if prior_failure else "first"
        lines = queue.Queue()
        received = []
        proc = None
        leased = False
        previous = signal.pthread_sigmask(signal.SIG_BLOCK, SIG)
        assert not signal.sigpending().intersection(SIG)
        with (files / held_name).open("r+b") as held:
            try:
                if not moving or cross_device:
                    fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_WRLCK)
                    leased = True
                proc = subprocess.Popen(
                    [CORE,"--core", "trash-transfer-paste-task", "move" if moving else "copy",
                     str(dest), *descriptors],
                    env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE, text=True, start_new_session=True)

                def read():
                    for line in proc.stdout:
                        line = line.rstrip("\n")
                        received.append(line)
                        lines.put(line)

                reader = threading.Thread(target=read, daemon=True)
                reader.start()

                def command(cmd):
                    proc.stdin.write(cmd + "\n")
                    proc.stdin.flush()

                def await_line(expected):
                    deadline = time.monotonic() + 8
                    while time.monotonic() < deadline:
                        if lines.get(timeout=max(.01, deadline - time.monotonic())) == expected:
                            return
                    raise AssertionError((expected, received))

                if not moving or cross_device:
                    assert signal.sigtimedwait(SIG, 8) is not None, "actual cp did not break lease"
                    action = "cancel" if cancel else "pause"
                    command(action + " 1")
                    await_line("task-command " + action + " 1")
                    assert not (dest / held_name).exists()
                    fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_UNLCK)
                    leased = False
                    state = "task-state cancelled 1" if cancel else "task-state paused 1"
                    await_line(state)
                    assert (dest / held_name).read_text() == held_name
                    assert not (dest / "third").exists()
                    if cross_device:
                        assert not (files / held_name).exists() and not (infos / (held_name + ".trashinfo")).exists()
                        assert all((files / n).read_text() == n and (infos / (n + ".trashinfo")).read_bytes() == metadata_before[n] for n in names[1:])
                    else:
                        assert all((files / n).read_text() == n and (infos / (n + ".trashinfo")).read_bytes() == metadata_before[n] for n in names)
                    if not prior_failure:
                        assert not (dest / "second").exists()
                    if not cancel:
                        command("resume 2")
                        await_line("task-state running 2")
                code = proc.wait(timeout=8)
                reader.join(timeout=2)
                assert not reader.is_alive()
                errors = proc.stderr.read()
                assert (code != 0) == prior_failure, (code, errors, received)
                if prior_failure:
                    assert "Destination exists: first" in errors
                    assert (dest / "first").read_text() == "independent"
                else:
                    assert (dest / "first").read_text() == "first"
                if moving:
                    expected = names[:1] if cross_device else names
                    assert all((dest / n).read_text() == n for n in expected)
                    assert all(not (files / n).exists() and not (infos / (n + ".trashinfo")).exists() for n in expected)
                    assert all(not (dest / n).exists() and (files / n).read_text() == n
                               and (infos / (n + ".trashinfo")).read_bytes() == metadata_before[n]
                               for n in names[len(expected):])
                    assert [line for line in received if line.startswith("trash-consumed ")] == [
                        f"trash-consumed {i}" for i in range(len(expected))]
                    changed = [json.loads(line[8:]) for line in received if line.startswith("changed ")]
                    assert [x["path"] for x in changed] == [str(dest / n) for n in expected]
                    roots = [json.loads(line[11:]) for line in received if line.startswith("trash-root ")]
                    assert roots == [{"stored": str(files / n), "old": identities[str(files / n)], "identity": ""}
                                     for n in expected], roots
                    assert not any(line.startswith("undo-copy ") for line in received)
                    if cross_device:
                        assert received.index("1 3") < received.index(state), received
                else:
                    assert all((files / n).read_text() == n and (infos / (n + ".trashinfo")).exists() for n in names)
                    changed = [json.loads(line[8:]) for line in received if line.startswith("changed ")]
                    expected = [held_name] if cancel else list(names)
                    assert [x["path"] for x in changed] == [str(dest / n) for n in expected], received
                    assert [x["from"] for x in [json.loads(line[10:]) for line in received if line.startswith("undo-copy ")]] == [
                        str(dest / n) for n in expected], received
                    if not cancel:
                        assert all((dest / n).read_text() == n for n in names)
                    assert received.index("2 3" if prior_failure else "1 3") < received.index(state), received
                assert not any(n.name.startswith(".myfm-trash-transfer-") for directory in (dest, files) for n in directory.iterdir())
                assert not list(original.iterdir())
            finally:
                if leased:
                    fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_UNLCK)
                if proc is not None and proc.poll() is None:
                    # Only our private newly created process group and its
                    # synthetic copy child; no actual Trash or other task.
                    try:
                        proc.stdin.write("cancel 9\n")
                        proc.stdin.flush()
                    except (BrokenPipeError, OSError):
                        pass
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        os.killpg(proc.pid, signal.SIGKILL)
                        proc.wait(timeout=5)
                while signal.sigpending().intersection(SIG):
                    signal.sigtimedwait(SIG, 0)
                signal.pthread_sigmask(signal.SIG_SETMASK, previous)


exercise()
exercise(cancel=True)
exercise(cancel=True, prior_failure=True)
exercise(moving=True)
exercise(cancel=True, moving=True)
print("MYFM_TRASH_TRANSFER_TASK_BOUNDARIES_PASS actual copy pause/resume/cancel, prior failure, full/partial cut receipts")
