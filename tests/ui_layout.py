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
  r=subprocess.run([root/'build/qa/myfm',fixture,'--self-test','--layout-test'],env=isolated,capture_output=True,text=True,timeout=20)
  assert r.returncode==0,(count,r.returncode,r.stderr)
  print(f'{count} files: grid layout rule passed')

 # A single three-line label in a later visual row must not inflate any
 # unrelated row, while every item in its row shares height and alignment.
 fixture=p/'variable';fixture.mkdir()
 for n in range(40):
  name=f'item-{n:03}.txt' if n!=17 else f'item-{n:03}-'+('long-name-'*15)+'.txt'
  (fixture/name).touch()
 (config/'myfm.conf').write_text('[General]\niconSize=80\nsidebarWidth=193\n')
 r=subprocess.run([root/'build/qa/myfm',fixture,'--self-test','--layout-test','--variable-row-test'],env=isolated,capture_output=True,text=True,timeout=20)
 assert r.returncode==0,(r.returncode,r.stderr)
 print('One long filename affects only its visual row')

 # Normal zoom, realistic folder names: independently verify actual geometry
 # rather than merely recomputing the implementation's cellSize formula.
 fixture=p/'comfortable';fixture.mkdir()
 for name in ('Downloads','Archived projects','Personal records','Travel documents','Research notes'):(fixture/name).mkdir()
 (config/'myfm.conf').write_text('[General]\niconSize=64\nsidebarWidth=193\n')
 r=subprocess.run([root/'build/qa/myfm',fixture,'--comfortable-grid-test'],env=isolated,capture_output=True,text=True,timeout=15)
 assert r.returncode==0 and 'COMFORT_GRID PASS' in r.stderr,(r.returncode,r.stderr)
 print(r.stderr)
