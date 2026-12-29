"""Isolated semantic/visual Places and native menu fixture. No mount/eject or user Trash actions."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-places-') as tmp:
 p=pathlib.Path(tmp);home=p/'home';home.mkdir();fixture=home/'Fixture';fixture.mkdir()
 (fixture/'Folder').mkdir();(fixture/'example.txt').write_text('example');(fixture/'trash-probe.txt').write_text('trash probe')
 for name in ('Desktop','Documents','Downloads','Music','Pictures','Videos'):(home/name).mkdir()
 config=home/'.config';config.mkdir()
 (config/'user-dirs.dirs').write_text('\n'.join(f'XDG_{key}_DIR="$HOME/{name}"' for key,name in (('DESKTOP','Desktop'),('DOCUMENTS','Documents'),('DOWNLOAD','Downloads'),('MUSIC','Music'),('PICTURES','Pictures'),('VIDEOS','Videos')))+'\n')
 colors=pathlib.Path('/usr/share/color-schemes/BreezeDark.colors')
 if colors.is_file():
  (config/'kdeglobals').write_text(colors.read_text()+'\n[Icons]\nTheme=breeze-dark\n[KDE]\nwidgetStyle=Breeze\n')
 env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(config),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',QT_SCALE_FACTOR='1',QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 if colors.is_file():env.update(QT_STYLE_OVERRIDE='Breeze',KDE_COLOR_SCHEME_PATH=str(colors))
 def check(full):
  shots=p/('shots-full' if full else 'shots-empty');shots.mkdir()
  e=dict(env,MYFM_UI_SCREENSHOT_DIR=str(shots),MYFM_TEST_EXPECT_TRASH_FULL=str(int(full)))
  r=subprocess.run([root/'build/qa/myfm',fixture,'--places-ui-test'],env=e,capture_output=True,text=True,timeout=25)
  assert r.returncode==0,(full,r.returncode,r.stderr)
  for name in ('myfm-places-hover.png','myfm-folder-native-menu.png','myfm-home-native-menu.png','myfm-device-native-menu.png','myfm-unmounted-device-menu.png'):
   assert (shots/name).stat().st_size>100
  # Persist selected visual acceptance artifacts only when explicitly requested.
  if os.environ.get('MYFM_KEEP_PLACES_SCREENSHOTS')=='1':
   import shutil
   dest=root/'.tmp'/'places-ui-shots'/shots.name;dest.mkdir(parents=True,exist_ok=True)
   for f in shots.iterdir():shutil.copyfile(f,dest/f.name)
 check(False)
 # This is a disposable test-only Trash root; external volume Trash is disabled.
 subprocess.run([root/'target/qa/myfm',"--core",'trash',fixture/'trash-probe.txt'],env=env,check=True,capture_output=True)
 check(True)
 print('Native Places icons (empty/full), menu actions, protected device, breadcrumb focus-out, hover strip and toolbar passed')
