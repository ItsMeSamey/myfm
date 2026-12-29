"""Paint distinct surfaces from equal-role light/dark platform palettes."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='surface-palette-') as tmp:
 p=pathlib.Path(tmp);fixture=p/'fixture';fixture.mkdir();(fixture/'example.txt').write_text('fixture')
 env=dict(os.environ,QT_QPA_PLATFORM='offscreen',QT_SCALE_FACTOR='1',XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 for key in ['DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','QT_STYLE_OVERRIDE']:env.pop(key,None)
 r=subprocess.run([gui,fixture,'--surface-palette-test'],env=env,capture_output=True,text=True,timeout=12)
 assert r.returncode==0 and 'SURFACE_PALETTE dark' in r.stderr and 'SURFACE_PALETTE light' in r.stderr,(r.returncode,r.stderr)
 print(r.stderr.strip())
