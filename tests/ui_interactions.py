import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-interactions-') as tmp:
 p=pathlib.Path(tmp);fixture=p/'fixture';fixture.mkdir();(fixture/'example.txt').write_text('example');(fixture/'second.txt').write_text('second');(fixture/'folder').mkdir()
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 for args in (['--interaction-test'],['--self-test','--menu-test'],['--filename-test'],['--rename-ui-test'],['--mkdir-ui-test'],['--search-test'],['--search-delivery-test'],['--usage-ui-test']):
  capped=[]
  try:
   if args==['--search-delivery-test']:
    for i in range(501):
     item=fixture/f'capmatch-{i:05}.log'
     item.touch(exist_ok=False);capped.append(item)
   r=subprocess.run([root/'build/qa/myfm',fixture,*args],env=env,capture_output=True,text=True,timeout=20)
   assert r.returncode==0,(args,r.returncode,r.stderr)
  finally:
   for item in capped:item.unlink()
  print('Native GUI',args,'passed')
 # Exact disposable Trash list screenshots, no user Trash records.
 def trash_view():
  r=subprocess.run([root/'build/qa/myfm','trash:/','--trash-visual-test'],env=env,capture_output=True,text=True,timeout=10);assert r.returncode==0,r.stderr
 trash_view();f=fixture/'trash-example.txt';f.write_text('example')
 subprocess.run([root/'target/qa/myfm',"--core",'trash',f],env=env,check=True,capture_output=True)
 trash_view();print('Disposable Trash empty/populated GUI views passed')
