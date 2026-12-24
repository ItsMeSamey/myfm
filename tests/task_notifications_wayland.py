#!/usr/bin/env python3
"""Actual Qt application focus transitions in private MyWM, no file operations.

The panel uses an injected sink for focus counts, then a private synthetic
D-Bus service for close-safe production delivery. No host service/device.
"""
import argparse
import os
import pathlib
import subprocess
import sys
import tempfile

from native_myfm_dnd import Desktop, wait

ROOT = pathlib.Path(__file__).resolve().parents[1]


def run(root, panel, wm, weston, parent_pid_ns, parent_mnt_ns):
    assert os.readlink("/proc/self/ns/pid") != parent_pid_ns
    assert os.readlink("/proc/self/ns/mnt") != parent_mnt_ns
    assert not any(pathlib.Path(p).exists() for p in
                   ("/dev/dri", "/dev/nvidiactl", "/dev/snd", "/dev/fuse", "/dev/bus/usb"))
    desktop = Desktop(root, wm, weston, parent_pid_ns, parent_mnt_ns, use_portal=False)
    try:
        # Separate synthetic session bus, no host services or notification daemon.
        address = f"unix:path={desktop.runtime}/task-focus-bus"
        bus = desktop.launch(["dbus-daemon", "--session", "--nofork", "--address=" + address],
                             desktop.env, "task-focus-bus")
        wait(lambda: (desktop.runtime / "task-focus-bus").is_socket(), "private focus bus")
        desktop.env["DBUS_SESSION_BUS_ADDRESS"] = address
        desktop.env["MYFM_PRIVATE_TASK_FOCUS_BUS"] = "1"

        def foreground_owner():
            assert bus.poll() is None
            result = subprocess.run(["busctl", "--address=" + address, "call", "org.freedesktop.DBus",
                                     "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner", "s",
                                     "io.github.ItsMeSamey.MyFM.Foreground"],
                                    text=True, capture_output=True, timeout=3)
            return result.stdout.split('"')[1] if result.returncode == 0 else None

        log = root / "task-focus-owner.log"
        with log.open("wb") as output:
            owner = subprocess.Popen([panel, "--focus-notifications"], env=desktop.env,
                                     stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT)
        desktop.procs.append(owner)

        def send(command):
            assert owner.poll() is None, (owner.returncode, log.read_text(errors="replace"))
            owner.stdin.write((command + "\n").encode())
            owner.stdin.flush()

        def new_window(previous):
            return wait(lambda: next(iter(set(desktop.windows()) - previous), None),
                        "actual native Qt test window")

        primary = new_window(set())
        send("show-secondary")
        secondary = new_window({primary})
        peer = desktop.launch([panel, "--focus-peer"], desktop.env, "task-focus-peer")
        external = new_window({primary, secondary})
        other_log = root / "task-focus-other.log"
        with other_log.open("wb") as output:
            other = subprocess.Popen([panel, "--focus-other-myfm"], env=desktop.env,
                                     stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT)
        desktop.procs.append(other)
        other_window = new_window({primary, secondary, external})

        def focus_and_state(ident, state, title=""):
            expected = ("TASK_FOCUS_STATE " + state + (" " + title if title else "")).rstrip()
            desktop.ipc("focus", id=ident)
            wait(lambda: desktop.windows().get(ident, {}).get("focused"),
                 "compositor focused target")

            def latest_state():
                assert owner.poll() is None, (owner.returncode, log.read_text(errors="replace"))
                lines = [line.rstrip() for line in log.read_text(errors="replace").splitlines()
                         if line.startswith("TASK_FOCUS_STATE ")]
                return bool(lines and (lines[-1] == expected if title else
                                       lines[-1] == expected or lines[-1].startswith(expected + " ")))
            wait(latest_state, "actual Qt application state " + expected)

        def complete(command, delta, total):
            expected = f"TASK_FOCUS_NOTIFY_PASS {command} delta={delta} total={total}"
            before = log.read_text(errors="replace").count(expected)
            send(command)

            def receipt():
                text = log.read_text(errors="replace")
                assert owner.poll() is None, (owner.returncode, text)
                return text.count(expected) > before
            wait(receipt, "notification count " + expected)
            print(expected, flush=True)

        focus_and_state(primary, "active", "Task notification primary")
        owner_name = wait(foreground_owner, "first MyFM foreground lease")
        complete("foreground", 0, 0)
        # The task panel belongs to primary; focus another window in the same
        # application and prove it still suppresses completion notifications.
        focus_and_state(secondary, "active", "Task notification secondary")
        complete("foreground", 0, 0)
        assert peer.poll() is None
        focus_and_state(other_window, "inactive")
        wait(lambda: (name := foreground_owner()) and name != owner_name,
             "independent MyFM foreground lease")
        complete("other-myfm", 0, 0)
        focus_and_state(external, "inactive")
        wait(lambda: foreground_owner() is None, "foreground lease released")
        complete("background", 3, 3)
        focus_and_state(primary, "active", "Task notification primary")
        wait(lambda: foreground_owner() == owner_name, "original foreground lease reacquired")
        complete("foreground", 0, 3)
        send("quit")
        assert owner.wait(timeout=5) == 0
        print("NATIVE_TASK_NOTIFICATION_FOCUS PASS", flush=True)

        # Run the default production sink, not a panel-owned injection.
        # Close and destroy its last window immediately after background
        # completion, before NameHasOwner's asynchronous reply can run.
        before_windows = set(desktop.windows())
        close_log = root / "task-focus-closing.log"
        with close_log.open("wb") as output:
            closing = subprocess.Popen([panel, "--focus-close-notification"], env=desktop.env,
                                       stdin=subprocess.PIPE, stdout=output, stderr=subprocess.STDOUT)
        desktop.procs.append(closing)
        closer = new_window(before_windows)
        desktop.ipc("focus", id=external)
        wait(lambda: desktop.windows().get(external, {}).get("focused"), "non-MyFM focus for close")
        def close_inactive():
            assert closing.poll() is None, (closing.returncode, close_log.read_text(errors="replace"))
            states = [line for line in close_log.read_text(errors="replace").splitlines()
                      if line.startswith("TASK_CLOSE_STATE ")]
            return states and states[-1] == "TASK_CLOSE_STATE inactive"
        wait(close_inactive, "closing MyFM inactive")
        wait(lambda: foreground_owner() is None, "no foreground MyFM before close")
        closing.stdin.write(b"complete-close\n"); closing.stdin.flush()
        peer_log = root / "task-focus-peer.log"
        wait(lambda: "TEST_NATIVE_NOTIFY received generic completed" in peer_log.read_text(errors="replace"),
             "production notification after closing window")
        assert closing.wait(timeout=5) == 0, close_log.read_text(errors="replace")
        assert "TASK_CLOSE_PANEL_DESTROYED" in close_log.read_text(errors="replace")
        assert peer_log.read_text(errors="replace").count("TEST_NATIVE_NOTIFY received generic completed") == 1
        print("NATIVE_TASK_NOTIFICATION_CLOSE PASS generic exactly-once after panel destruction", flush=True)
    finally:
        desktop.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--panel", type=pathlib.Path, required=True)
    parser.add_argument("--wm", type=pathlib.Path, required=True)
    parser.add_argument("--weston")
    parser.add_argument("--inside", type=pathlib.Path)
    parser.add_argument("--parent-pid-ns")
    parser.add_argument("--parent-mnt-ns")
    args = parser.parse_args()
    if args.inside:
        assert args.parent_pid_ns and args.parent_mnt_ns
        run(args.inside, args.panel, args.wm, args.weston, args.parent_pid_ns, args.parent_mnt_ns)
        return
    repo = pathlib.Path(subprocess.check_output(
        ["git", "-C", str(ROOT), "rev-parse", "--path-format=absolute", "--git-common-dir"],
        text=True).strip()).parent
    root = pathlib.Path(tempfile.mkdtemp(prefix="task-focus.", dir=repo/".tmp"))
    cmd = ["bwrap", "--ro-bind", "/", "/", "--bind", str(root), str(root), "--dev", "/dev",
           "--tmpfs", "/dev/shm", "--tmpfs", "/tmp", "--tmpfs", "/run/user", "--proc", "/proc",
           "--unshare-pid", "--unshare-ipc", "--unshare-net", "--die-with-parent",
           sys.executable, __file__, "--panel", str(args.panel.resolve()), "--wm", str(args.wm.resolve()),
           "--inside", str(root), "--parent-pid-ns", os.readlink("/proc/self/ns/pid"),
           "--parent-mnt-ns", os.readlink("/proc/self/ns/mnt")]
    if args.weston:
        cmd.extend(("--weston", args.weston))
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "XAUTHORITY",
                "DBUS_SESSION_BUS_ADDRESS", "DBUS_SYSTEM_BUS_ADDRESS", "QT_QPA_PLATFORMTHEME"):
        env.pop(key, None)
    print("Private task focus fixture:", root, flush=True)
    subprocess.run(cmd, env=env, check=True)


if __name__ == "__main__":
    main()
