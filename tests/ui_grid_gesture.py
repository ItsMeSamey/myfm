"""Synthetic native FileGrid gesture and palette band, no file operations."""
import os,pathlib,subprocess
root=pathlib.Path(__file__).resolve().parents[1]
binary=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
env={**os.environ,'QT_QPA_PLATFORM':'offscreen','QT_STYLE_OVERRIDE':'Fusion'}
for name in ('DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','MYWM_QT_THEME_DEFAULT'):
    env.pop(name,None)
r=subprocess.run([binary,'--grid-gesture-test'],env=env,capture_output=True,text=True,timeout=10)
assert r.returncode==0 and 'GRID_GESTURE PASS' in r.stderr,(r.returncode,r.stderr)
print(r.stderr.strip())
