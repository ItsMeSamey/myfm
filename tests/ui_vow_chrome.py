"""Focused Vow-style tabs and explicit usage preference in actual MyFM UI."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI', root/'build/qa/myfm'))
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='vow-chrome-') as tmp:
    p=pathlib.Path(tmp); fixture=p/'fixture';fixture.mkdir()
    with (fixture/'sparse.bin').open('wb') as f:f.truncate(1024*1024)
    env=dict(os.environ,QT_QPA_PLATFORM='offscreen',QT_SCALE_FACTOR='1.25',
             XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),
             XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),
             HOME=str(p),MYFM_TEST_TRASH_HOME_ONLY='1')
    for key in ['DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','MYWM_QT_THEME_DEFAULT','XDG_CURRENT_DESKTOP']:env.pop(key,None)
    r=subprocess.run([gui,fixture,'--vow-chrome-test'],env=env,capture_output=True,text=True,timeout=15)
    assert r.returncode==0 and 'VOW_CHROME PASS' in r.stderr,(r.returncode,r.stderr)
    print(r.stderr.strip().splitlines()[-1])
