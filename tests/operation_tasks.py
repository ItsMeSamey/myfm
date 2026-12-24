#!/usr/bin/env python3
"""Focused real core batch-task test; synthetic files, no desktop or notifications."""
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


def exercise(mode, cancel):
    with tempfile.TemporaryDirectory(prefix="task-control-", dir=ROOT) as work:
        root = pathlib.Path(work)
        src, dst, bins = (root / name for name in ("source", "dest", "bin"))
        for directory in (src, dst, bins):
            directory.mkdir()
        names = ("first", "second", "third")
        for name in names:
            (src / name).write_text(name)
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
        env = dict(os.environ, PATH=f"{bins}:/usr/bin", TASK_FIRST=str(src / "first"),
                   TASK_MARKER=str(marker), TASK_GATE=str(gate))
        proc = subprocess.Popen(
            [CORE, "batch-task", mode, str(dst), *(str(src / name) for name in names)],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=env, text=True, start_new_session=True,
        )
        lines = queue.Queue()
        reader = threading.Thread(target=lambda: [lines.put(line.strip()) for line in proc.stdout],
                                  daemon=True)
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
            command(request)
            # This acknowledgement is from the real command reader, not a
            # timing guess; the current child remains held until admitted.
            await_line("task-command " + request)
            with gate.open("w") as pipe:
                pipe.write("continue\n")
            await_line("task-state cancelled" if cancel else "task-state paused")
            assert (dst / "first").read_text() == "first"
            assert not (dst / "second").exists()
            assert (src / "second").exists()
            if not cancel:
                command("resume")
                await_line("task-state running")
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
print("OPERATION_TASK_BOUNDARY PASS copy pause/resume; move cancel retains untouched sources")
