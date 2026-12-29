"""Actual private program launch/terminal argv/desktop trust fixture."""
from qa_bundle import install_gui
import os, pathlib, shutil, subprocess, tempfile, shlex
root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI", root / "build/qa/myfm")).resolve()
core = pathlib.Path(os.environ.get("MYFM_CORE", root / "target/qa/myfm")).resolve()
with tempfile.TemporaryDirectory(dir=root / ".tmp", prefix="local-launch-") as tmp:
    p = pathlib.Path(tmp)
    apps = p / "data" / "applications"
    apps.mkdir(parents=True)
    bin_dir = p / "bin"
    bin_dir.mkdir()
    (p/"records").mkdir()
    (p/"config").mkdir()
    (p/"runtime").mkdir(mode=0o700)
    (p/"state").mkdir()
    (p/"cache").mkdir()
    (p/"data"/"mime").symlink_to("/usr/share/mime",target_is_directory=True)
    (p/"build").mkdir()
    (p/"target/release").mkdir(parents=True)
    binary=p/"build/myfm"
    install_gui(gui,binary)
    worker=p/"target/release/myfm-core"
    worker.write_text('''#!/bin/sh\n[ "$1" = --core ] || exit 92; shift\ncase "$1" in devices|mtp*) printf '[]\\n'; exit 0;; esac\nexec '''+shlex.quote(str(core))+' --core "$@"\n')
    worker.chmod(0o700)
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
    (apps / "text-fixture.desktop").write_text(f'[Desktop Entry]\nType=Application\nName=Fixture editor\nExec="{desktop_recorder}" text %F\nPath={p}\nMimeType=text/plain;\n')
    (apps / "mimeinfo.cache").write_text("[MIME Cache]\ntext/plain=text-fixture.desktop;\n")
    (p/"config"/"mimeapps.list").write_text("[Default Applications]\ntext/plain=text-fixture.desktop;\n[Added Associations]\ntext/plain=text-fixture.desktop;\n")
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", HOME=str(p), XDG_DATA_HOME=str(p/"data"),
               XDG_CONFIG_HOME=str(p/"config"), XDG_DATA_DIRS=str(p/"no-data"),
               XDG_CONFIG_DIRS=str(p/"no-config"), MYFM_LAUNCH_RECORD=str(p/"records/receipt.json"),
               MYFM_PRIVATE_LOCAL_LAUNCH_ROOT=str(p), XDG_RUNTIME_DIR=str(p/"runtime"),
               XDG_CACHE_HOME=str(p/"cache"), XDG_STATE_HOME=str(p/"state"),
               DBUS_SESSION_BUS_ADDRESS=f"unix:path={p}/no-session", DBUS_SYSTEM_BUS_ADDRESS=f"unix:path={p}/no-system", MYFM_TEST_TRASH_HOME_ONLY="1",
               PATH=str(bin_dir)+":/usr/bin")
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "QT_QPA_PLATFORMTHEME"):
        env.pop(key, None)
    run = subprocess.run([binary, "--local-launch-test", p], env=env, capture_output=True, text=True, timeout=25)
    assert run.returncode == 0 and "LOCAL_LAUNCH PASS" in run.stderr, (run.returncode, run.stderr)
    print(run.stderr.strip().splitlines()[-1])
    ui = subprocess.run([binary, p, "--local-launch-ui-test"],env=env,capture_output=True,text=True,timeout=45)
    assert ui.returncode == 0 and "LOCAL_LAUNCH_UI PASS" in ui.stderr,(ui.returncode,ui.stderr,ui.stdout)
    print(ui.stderr.strip().splitlines()[-1])
