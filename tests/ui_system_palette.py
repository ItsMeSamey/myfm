"""Explicit system colors must override MyWM's generic Qt fallback, live."""
import os
import pathlib
import subprocess
import tempfile
from qa_bundle import qa_fixture_root

root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI", root / "build/qa/myfm")).resolve()
# Native fixture refuses paths outside the running binary’s private .tmp.
# Package tests may copy the exact binary into an isolated project subroot.
assert root in gui.parents, "palette fixture requires a project-local test binary"
private_root=qa_fixture_root(gui) / ".tmp"
private_root.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix="system-palette-", dir=private_root) as tmp:
    p = pathlib.Path(tmp)
    config = p / "config"
    config.mkdir()
    fixture = p / "fixture"
    fixture.mkdir()

    def scheme(dark):
        ink = "243,241,239" if dark else "26,29,31"
        roles = {
            "Window": "29,32,35" if dark else "228,231,233",
            "View": "18,20,22" if dark else "246,248,250",
            "Button": "37,41,44" if dark else "216,220,223",
            "Selection": "42,110,168",
        }
        # Exercise stale Breeze icon choice: application must match palette.
        return "[Icons]\nTheme=breeze-dark\n" + "".join(
            f"[Colors:{role}]\nBackgroundNormal={background}\nForegroundNormal={ink if role != 'Selection' else '251,252,253'}\n"
            for role, background in roles.items()
        )

    (config / "kdeglobals").write_text(scheme(True))
    (p / "light").write_text(scheme(False))
    (p / "dark").write_text(scheme(True))
    env = dict(os.environ, HOME=str(p), XDG_CURRENT_DESKTOP="mywm",
               XDG_CONFIG_HOME=str(config), XDG_CONFIG_DIRS=str(p / "no-system-config"),
               XDG_DATA_HOME=str(p / "data"), XDG_STATE_HOME=str(p / "state"),
               XDG_CACHE_HOME=str(p / "cache"), QT_QPA_PLATFORM="offscreen",
               MYFM_TEST_TRASH_HOME_ONLY="1", MYFM_PRIVATE_SYSTEM_PALETTE=str(p))
    for k in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "QT_QPA_PLATFORMTHEME", "QT_STYLE_OVERRIDE", "MYWM_QT_THEME_DEFAULT"):
        env.pop(k, None)
    result = subprocess.run([gui, fixture, "--system-palette-test"], env=env,
                            capture_output=True, text=True, timeout=15)
    assert result.returncode == 0 and "SYSTEM_PALETTE PASS" in result.stderr, (result.returncode, result.stderr)
    print(result.stderr.strip())
    # A compositor-managed portal preference is not a full palette provider.
    # Do not contact any real session bus/portal from this synthetic test.
    (config / "kdeglobals").write_text(scheme(True))
    managed={**env,"QT_QPA_PLATFORMTHEME":"xdgdesktopportal","MYWM_QT_THEME_DEFAULT":"xdgdesktopportal",
             "DBUS_SESSION_BUS_ADDRESS":f"unix:path={p / 'no-session-bus'}"}
    result=subprocess.run([gui,fixture,"--system-palette-test"],env=managed,
                          capture_output=True,text=True,timeout=15)
    assert result.returncode==0 and "SYSTEM_PALETTE PASS" in result.stderr,(result.returncode,result.stderr)
    print("MANAGED_PORTAL_PALETTE PASS")
