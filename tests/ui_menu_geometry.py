"""Native Qt popup sizing and palette pixels at two DPRs, private fixture."""
import os
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI", root / "build/qa/myfm"))
(root / ".tmp").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root / ".tmp", prefix="menu-geometry-") as tmp:
    private = pathlib.Path(tmp)
    for key in ("home", "runtime", "config", "state", "data", "cache"):
        (private / key).mkdir(mode=0o700)
    env = dict(
        os.environ, HOME=str(private/"home"), XDG_RUNTIME_DIR=str(private/"runtime"),
        XDG_CONFIG_HOME=str(private/"config"), XDG_STATE_HOME=str(private/"state"),
        XDG_DATA_HOME=str(private/"data"), XDG_CACHE_HOME=str(private/"cache"),
        QT_QPA_PLATFORM="offscreen",
    )
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "DBUS_SESSION_BUS_ADDRESS",
                "QT_QPA_PLATFORMTHEME", "QT_STYLE_OVERRIDE", "QT_SCREEN_SCALE_FACTORS"):
        env.pop(key, None)
    for scale in ("1", "1.25"):
        r = subprocess.run(
            [gui, "--menu-geometry-test"], env=dict(env, QT_SCALE_FACTOR=scale),
            capture_output=True, text=True, timeout=10,
        )
        assert r.returncode == 0 and "MENU_GEOMETRY actual popup" in r.stderr, (
            scale, r.returncode, r.stderr
        )
        print(r.stderr.strip())
