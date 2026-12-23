import pathlib,subprocess,tempfile,os
root=pathlib.Path(__file__).resolve().parents[1]
env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-layout-') as d:
 p=pathlib.Path(d)
 for count in (4,5,40):
  fixture=p/str(count);fixture.mkdir()
  for n in range(count):(fixture/f'item-{n:03}.txt').touch()
  config=p/'config'/'ItsMeSamey';config.mkdir(parents=True,exist_ok=True);(config/'myfm.conf').write_text('[General]\niconSize=80\nsidebarWidth=193\n')
  isolated=dict(env,XDG_CONFIG_HOME=str(config.parent),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'))
  r=subprocess.run([root/'build/myfm',fixture,'--self-test','--layout-test'],env=isolated,capture_output=True,text=True,timeout=20)
  assert r.returncode==0,(count,r.returncode,r.stderr)
  print(f'{count} files: grid layout rule passed')
