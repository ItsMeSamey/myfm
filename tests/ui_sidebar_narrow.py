"""Private normal-window geometry, real splitter gestures and persistence."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='sidebar-narrow-') as tmp:
 p=pathlib.Path(tmp);home=p/'home';home.mkdir();fixture=home/'Fixture';fixture.mkdir()
 for i in range(8):(fixture/f'file-{i}.txt').write_text('fixture')
 config=p/'config'/'ItsMeSamey';config.mkdir(parents=True)
 env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(config.parent),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),MYFM_TEST_TRASH_HOME_ONLY='1')
 for width in (185,0):
  (config/'myfm.conf').write_text(f'[General]\nsidebarWidth={width}\niconSize=64\n')
  r=subprocess.run([root/'build/qa/myfm',fixture,'--narrow-sidebar-test'],env=env,capture_output=True,text=True,timeout=15)
  assert r.returncode==0 and 'SIDEBAR_NARROW PASS' in r.stderr,(width,r.returncode,r.stderr)
  print(f'initial sidebarWidth={width}\n'+r.stderr)
