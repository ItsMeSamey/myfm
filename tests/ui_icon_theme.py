"""Actual sidebar symbolic pixmap contrast and live configured icon theme."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
if not all(pathlib.Path(f'/usr/share/icons/{name}/index.theme').is_file() for name in ('breeze','breeze-dark')):
 print('ICON_THEME skipped: optional Breeze icon themes unavailable')
 raise SystemExit(0)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='icon-theme-') as tmp:
 p=pathlib.Path(tmp);home=p/'home';home.mkdir();fixture=home/'Fixture';fixture.mkdir()
 (fixture/'sample.txt').write_text('disposable icon benchmark')
 conf=p/'config';conf.mkdir();initial=os.environ.get('MYFM_TEST_ICON_INITIAL_THEME','breeze-dark');(conf/'kdeglobals').write_text('[Icons]\nTheme='+initial+'\n')
 system=p/'system-config';system.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(conf),XDG_CONFIG_DIRS=str(system),XDG_STATE_HOME=str(p/'state'),
   XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',
   MYFM_PRIVATE_ICON_TEST='1',MYFM_TEST_ICON_CONFIG_DIR=str(conf),QT_SCALE_FACTOR='1',
   QT_STYLE_OVERRIDE='Breeze',QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 if env['QT_QPA_PLATFORM']=='wayland':
  env.update(QT_QPA_PLATFORMTHEME='gtk3',GTK_THEME='Breeze-Dark' if initial=='breeze-dark' else 'Breeze',GDK_BACKEND='wayland',MYFM_TEST_NATIVE_ICON_PALETTE='1')
 else:
  env.pop('QT_QPA_PLATFORMTHEME',None);env.pop('MYFM_TEST_NATIVE_ICON_PALETTE',None)
 binary=pathlib.Path(os.environ.get('MYFM_TEST_BINARY',str(root/'build/qa/myfm')))
 r=subprocess.run([binary,fixture,'--icon-theme-test'],env=env,capture_output=True,text=True,timeout=12)
 print(r.stderr)
 assert r.returncode==0 and 'ICON_THEME PASS' in r.stderr,(r.returncode,r.stdout,r.stderr)
