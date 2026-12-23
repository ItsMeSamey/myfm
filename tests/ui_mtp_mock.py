"""Exercise MTP virtual navigation+archive download without a real phone."""
import pathlib, tempfile, zipfile, io, shutil, os, subprocess, sys
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='mtp-mock-') as tmp:
 p=pathlib.Path(tmp);(p/'build').mkdir();(p/'target/release').mkdir(parents=True);(p/'.tmp').mkdir()
 shutil.copy2(root/'build/myfm',p/'build/myfm')
 inner=io.BytesIO()
 with zipfile.ZipFile(inner,'w') as z:z.writestr('deep/nested.txt','hello')
 outer=p/'outer.zip'
 with zipfile.ZipFile(outer,'w') as z:z.writestr('folder/inner.zip',inner.getvalue());z.writestr('readme.txt','hello')
 mock=p/'target/release/myfm-core'
 mock.write_text('#!'+sys.executable+'\n'+'''import pathlib,os,sys,struct,json,shutil,time
real=pathlib.Path('''+repr(str(root/'target/release/myfm-core'))+''')
outer=pathlib.Path('''+repr(str(outer))+''')
a=sys.argv[1:]
if a==['mtp-detect']:
 time.sleep(.45)
 print(json.dumps([{'label':'Disposable mock MTP','mount':'mtp:/99/1'}]));sys.exit(0)
if a==['scan','mtp:/99/1/3']:
 name=b'outer.zip';sys.stdout.buffer.write(struct.pack('<IQqIIII',1,outer.stat().st_size,0,0,len(name),0,42)+name);sys.exit(0)
if a[:2]==['mtp-get','mtp:/99/1/3/42'] and len(a)==3:
 with open(a[2],'xb') as out,outer.open('rb') as src:shutil.copyfileobj(src,out)
 sys.exit(0)
os.execv(real,[str(real),*a])
''');mock.chmod(0o700)
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'))
 runs=1 if env['QT_QPA_PLATFORM']=='wayland' else 5
 for n in range(runs):
  r=subprocess.run([p/'build/myfm','mtp:/99/1/3','--archive-ui-test'],env=env,capture_output=True,text=True,timeout=20)
  assert r.returncode==0,(n,r.returncode,r.stderr)
 # Normal close while the mock device enumeration and search worker are live.
 fixture=p/'fixture';fixture.mkdir();(fixture/'example.txt').write_text('text')
 for n in range(32):(fixture/f'preview-{n}.png').write_bytes(b'not-an-image')
 for _ in range(3):
  r=subprocess.run([p/'build/myfm',fixture,'--shutdown-test'],env=env,capture_output=True,text=True,timeout=10)
  assert r.returncode==0,(r.returncode,r.stderr)
 print(f'Mock MTP device archive private download, nested GUI navigation and clean exit passed ({runs} runs); close with active async jobs passed')
