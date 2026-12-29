#!/usr/bin/env python3
"""Focused real core batch-task test; synthetic files, no desktop or notifications."""
import json
import os
import pathlib
import queue
import subprocess
import sys
import tempfile
import threading
import time

CORE = str(pathlib.Path(sys.argv[1]).resolve())
ROOT = pathlib.Path(__file__).resolve().parents[1] / ".tmp"
ROOT.mkdir(exist_ok=True)


def wait_for(predicate, timeout=8):
    end = time.monotonic() + timeout
    while not predicate():
        if time.monotonic() >= end:
            raise AssertionError("Timed out waiting for controlled operation")
        time.sleep(0.01)


def exercise(mode, cancel, prior_failure=False):
    with tempfile.TemporaryDirectory(prefix="task-control-", dir=ROOT) as work:
        root = pathlib.Path(work)
        src, dst, bins = (root / name for name in ("source", "dest", "bin"))
        for directory in (src, dst, bins):
            directory.mkdir()
        names = ("first", "second", "third")
        for name in names:
            (src / name).write_text(name)
        if prior_failure:
            assert mode=="copy" and cancel
            (dst/names[0]).write_text("independent")
        marker, gate = root / "started", root / "gate"
        os.mkfifo(gate)
        tool = "mv" if mode == "move" else "cp"
        wrapper = bins / tool
        wrapper.write_text(
            '#!/bin/sh\n'
            'for arg do if [ "$arg" = "$TASK_FIRST" ]; then\n'
            '  : > "$TASK_MARKER"\n'
            '  read line < "$TASK_GATE"\n'
            '  break\n'
            'fi; done\n'
            f'exec /usr/bin/{tool} "$@"\n'
        )
        wrapper.chmod(0o700)
        env = dict(os.environ, PATH=f"{bins}:/usr/bin", TASK_FIRST=str(src / (names[1] if prior_failure else names[0])),
                   TASK_MARKER=str(marker), TASK_GATE=str(gate))
        proc = subprocess.Popen(
            [CORE,"--core", "batch-task", mode, str(dst), *(str(src / name) for name in names)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=env, text=True, start_new_session=True,
        )
        lines = queue.Queue()
        received=[]
        def consume():
            for line in proc.stdout:
                line=line.strip()
                received.append(line)
                lines.put(line)
        reader = threading.Thread(target=consume,daemon=True)
        reader.start()

        def command(text):
            proc.stdin.write(text + "\n")
            proc.stdin.flush()

        def await_line(expected):
            deadline = time.monotonic() + 8
            while True:
                line = lines.get(timeout=max(0.01, deadline - time.monotonic()))
                if line == expected:
                    return

        try:
            wait_for(marker.exists)
            request = "cancel" if cancel else "pause"
            command(request + " 1")
            # This acknowledgement is from the real command reader, not a
            # timing guess; the current child remains held until admitted.
            await_line("task-command " + request + " 1")
            with gate.open("w") as pipe:
                pipe.write("continue\n")
            await_line("task-state cancelled 1" if cancel else "task-state paused 1")
            if prior_failure:
                assert proc.wait(timeout=8)!=0
                error=proc.stderr.read()
                reader.join(timeout=1)
                assert "Destination exists:" in error and str(src/"first") in error,error
                assert (dst/"first").read_text()=="independent"
                assert (dst/"second").read_text()=="second"
                assert not (dst/"third").exists()
                assert all((src/n).read_text()==n for n in names)
                undo=[json.loads(x[10:]) for x in received if x.startswith("undo-copy ")]
                assert [x["from"] for x in undo]==[str(dst/"second")],received
                changes=[json.loads(x[8:]) for x in received if x.startswith("changed ")]
                assert changes==[dict(path=str(dst/"second"),recursive=True)],received
                return
            assert (dst / "first").read_text() == "first"
            assert not (dst / "second").exists()
            assert (src / "second").exists()
            if not cancel:
                # A duplicate epoch must not resume the worker. A newer
                # Pause is acknowledged even though it is already asleep.
                command("resume 1")
                command("pause 2")
                await_line("task-state paused 2")
                assert not (dst / "second").exists()
                command("resume 3")
                await_line("task-state running 3")
            assert proc.wait(timeout=8) == 0, proc.stderr.read()
            for name in names[1:]:
                assert (dst / name).exists() != cancel
                assert (src / name).exists() == (cancel or mode == "copy")
            assert (src / "first").exists() == (mode == "copy")
        finally:
            # Synthetic-only emergency fixture cleanup.
            if proc.poll() is None:
                import signal
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()
            reader.join(timeout=1)


exercise("copy", False)
exercise("move", True)
exercise("copy", True, prior_failure=True)
print("OPERATION_TASK_BOUNDARY PASS copy pause/resume; move cancel retains untouched sources; acknowledged cancel preserves prior failure and exact partial receipts")
