"""Drive real Qt preview reception using a delayed, disposable executable."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/qa/myfm'))
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='bulk-preview-') as tmp:
 p=pathlib.Path(tmp);fixture=p/'fixture';fixture.mkdir()
 for name in ['example.txt','second.txt']:(fixture/name).write_text(name)
 helper=p/'preview'
 helper.write_text('#!/usr/bin/python3\nimport os,sys,time\nassert sys.argv[1]=="--core";sys.argv.pop(1)\nif sys.argv[2] in ["{name}-{n}","busy-{n}"]:time.sleep(1.2)\nos.execv('+repr(str(core.resolve()))+',['+repr(str(core.resolve()))+',"--core",*sys.argv[1:]])\n')
 helper.chmod(0o700)
 for flag,program,expected in [('--bulk-preview-test',helper,'nonblocking close/reap PASS'),('--bulk-preview-missing-test',p/'not-installed','failed start safely reaped')]:
  env=dict(os.environ,QT_QPA_PLATFORM='offscreen',XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_TEST_BULK_PREVIEW=str(program))
  for key in ['DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME']:env.pop(key,None)
  r=subprocess.run([gui,fixture,flag],env=env,capture_output=True,text=True,timeout=15)
  assert r.returncode==0 and expected in r.stderr,(flag,r.returncode,r.stderr)
  assert sorted(f.name for f in fixture.iterdir())==['example.txt','second.txt']
 print('Bulk rename preview: delayed latest generation, no busy polling, asynchronous dialog close, failed process and unchanged files PASS')
