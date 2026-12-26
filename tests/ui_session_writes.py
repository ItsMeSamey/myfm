"""Repeated real watcher refreshes must not rewrite unchanged session settings."""
import hashlib
import os
import pathlib
import subprocess
import tempfile
import time

root = pathlib.Path(__file__).resolve().parents[1]
binary = root / "build/myfm"

with tempfile.TemporaryDirectory(dir=root / ".tmp", prefix="session-writes-") as tmp:
    p = pathlib.Path(tmp)
    for name in ("home", "runtime", "config", "data", "state", "cache", "A", "B"):
        (p / name).mkdir(mode=0o700)
    env = dict(os.environ, HOME=str(p / "home"), XDG_RUNTIME_DIR=str(p / "runtime"),
               XDG_CONFIG_HOME=str(p / "config"), XDG_DATA_HOME=str(p / "data"),
               XDG_STATE_HOME=str(p / "state"), XDG_CACHE_HOME=str(p / "cache"),
               QT_QPA_PLATFORM="offscreen", MYFM_TEST_TRASH_HOME_ONLY="1",
               DBUS_SESSION_BUS_ADDRESS="unix:path=" + str(p / "runtime/no-bus"),
               DBUS_SYSTEM_BUS_ADDRESS="unix:path=" + str(p / "runtime/no-system"))
    config = p / "config/ItsMeSamey/myfm.conf"

    def snapshot():
        st = config.stat()
        return (st.st_ino, st.st_mtime_ns, hashlib.sha256(config.read_bytes()).hexdigest())

    def launch(*args):
        return subprocess.Popen([binary, *args], env=env,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def end(proc):
        proc.terminate()
        try:
            proc.wait(4)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()

    def wait_path(proc, path):
        deadline = time.monotonic() + 7
        wanted = ("1\\path=" + str(path) + "\n").encode()
        while time.monotonic() < deadline:
            assert proc.poll() is None, proc.returncode
            if config.exists() and wanted in config.read_bytes():
                time.sleep(.8)
                return snapshot()
            time.sleep(.05)
        raise AssertionError("session did not persist " + str(path))

    (p / "A" / "initial.txt").write_text("owned")
    first = launch(p / "A")
    try:
        before = wait_path(first, p / "A")
        for i in range(3):
            (p / "A" / f"new-{i}.txt").write_text("owned")
            time.sleep(1.1)
            assert snapshot() == before, "watcher refresh rewrote unchanged settings"
        assert first.poll() is None
    finally:
        end(first)

    second = launch(p / "B")
    try:
        changed = wait_path(second, p / "B")
        assert changed[2] != before[2], "genuine location change was not persisted"
        time.sleep(1.2)
        assert snapshot() == changed, "idle session rewritten after real change"
    finally:
        end(second)

    restart = launch()
    try:
        time.sleep(1.7)
        assert restart.poll() is None
        assert snapshot() == changed, "unchanged restored session rewritten"
    finally:
        end(restart)

    # Simulate the persisted choices from previous user interactions.
    # The default-only restart above never exercises startup sort changes
    # or the hidden-file action's toggled signal. Both must be read-only.
    original = config.read_bytes()
    assert original.count(b"[General]\n") == 1
    for key in (b"sortColumn=", b"sortOrder=", b"showHidden="):
        assert key not in original
    config.write_bytes(original.replace(b"[General]\n",
        b"[General]\nsortColumn=1\nsortOrder=1\nshowHidden=true\n"))
    nondefault = snapshot()
    for _ in range(2):
        restart = launch()
        try:
            time.sleep(1.7)
            assert restart.poll() is None
            assert snapshot() == nondefault, "unchanged restored preferences rewrote configuration"
        finally:
            end(restart)
    changed = nondefault

    failed = launch(p / "missing")
    try:
        time.sleep(1.5)
        assert failed.poll() is None
        assert snapshot() == changed, "failed startup navigation overwrote prior session"
    finally:
        end(failed)

print("Session watcher/idle/restart and nondefault preference restore no-op writes suppressed; real path change and failed path retained")
