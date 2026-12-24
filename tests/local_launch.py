"""Actual private program launch/terminal argv/desktop trust fixture."""
import os, pathlib, shutil, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI", root / "build/myfm"))
with tempfile.TemporaryDirectory(dir=root / ".tmp", prefix="local-launch-") as tmp:
    p = pathlib.Path(tmp)
    apps = p / "data" / "applications"
    apps.mkdir(parents=True)
    bin_dir = p / "bin"
    bin_dir.mkdir()
    recorder = '''#!/usr/bin/python3
import json, os, pathlib, sys
pathlib.Path(os.environ["MYFM_LAUNCH_RECORD"]).write_text(json.dumps([os.getcwd(), *sys.argv]))
'''
    script = p / "odd $; 'name"
    script.write_text(recorder)
    script.chmod(0o700)
    (p / "nonexec.sh").write_text(recorder)
    (p / "not-a-program").write_text("not a script or ELF")
    (p / "not-a-program").chmod(0o700)
    shutil.copyfile("/usr/bin/true", p / "native binary")
    (p / "native binary").chmod(0o700)
    terminal = bin_dir / "myterm"
    terminal.write_text(recorder.replace("*sys.argv", "*sys.argv[1:]"))
    terminal.chmod(0o700)
    desktop_recorder = p / "desktop-recorder"
    desktop_recorder.write_text(recorder.replace("*sys.argv", "*sys.argv[1:]"))
    desktop_recorder.chmod(0o700)
    entry = f'[Desktop Entry]\nType=Application\nName=Private Fixture\nExec="{desktop_recorder}" desktop\nPath={p}\n'
    for name, mode in (("local.desktop", 0o700), ("untrusted.desktop", 0o600), ("shared.desktop", 0o722)):
        (p / name).write_text(entry)
        (p / name).chmod(mode)
    (apps / "myfm-fixture.desktop").write_text(entry)
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", HOME=str(p), XDG_DATA_HOME=str(p/"data"),
               XDG_CONFIG_HOME=str(p/"config"), XDG_DATA_DIRS=str(p/"no-data"),
               XDG_CONFIG_DIRS=str(p/"no-config"), MYFM_LAUNCH_RECORD=str(p/"receipt.json"),
               PATH=str(bin_dir)+":/usr/bin")
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DBUS_SESSION_BUS_ADDRESS", "QT_QPA_PLATFORMTHEME"):
        env.pop(key, None)
    run = subprocess.run([gui, "--local-launch-test", p], env=env, capture_output=True, text=True, timeout=25)
    assert run.returncode == 0 and "LOCAL_LAUNCH PASS" in run.stderr, (run.returncode, run.stderr)
    print(run.stderr.strip().splitlines()[-1])
