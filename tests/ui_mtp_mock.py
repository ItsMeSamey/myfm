"""Exercise MTP virtual navigation+archive download without a real phone."""
from qa_bundle import install_gui
import pathlib, tempfile, zipfile, io, shutil, os, subprocess, sys
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='mtp-mock-') as tmp:
 p=pathlib.Path(tmp);(p/'build').mkdir();(p/'target/release').mkdir(parents=True);(p/'.tmp').mkdir()
 install_gui(root/'build/qa/myfm',p/'build/myfm')
 inner=io.BytesIO()
 with zipfile.ZipFile(inner,'w') as z:z.writestr('deep/nested.txt','hello')
 outer=p/'outer.zip'
 with zipfile.ZipFile(outer,'w') as z:z.writestr('folder/inner.zip',inner.getvalue());z.writestr('readme.txt','hello')
 mock=p/'target/release/myfm-core'
 mock.write_text('#!'+sys.executable+'\n'+'''import pathlib,os,sys,struct,json,shutil,time
real=pathlib.Path('''+repr(str(root/'target/qa/myfm'))+''')
outer=pathlib.Path('''+repr(str(outer))+''')
assert sys.argv[1]=="--core";a=sys.argv[2:]
if a==['mtp-detect']:
 time.sleep(.45)
 print(json.dumps([{'label':'Disposable mock MTP','mount':'mtp:/99/1'}]));sys.exit(0)
if a==['mtp-session','mtp:/99/1']:
 with (outer.parent/'sessions.log').open('a') as log:log.write('open\\n')
 def frame(i,status,data=b''):
  sys.stdout.buffer.write(struct.pack('<QII',i,status,len(data))+data);sys.stdout.buffer.flush()
 def row(name,size,flags,obj):
  name=name.encode();return struct.pack('<IQqIIII',1,size,0,0,len(name),flags,obj)+name
 if os.environ.get('MYFM_MOCK_MTP_SLOW'):time.sleep(1)
 frame(0,0)
 for line in sys.stdin:
  req=json.loads(line);uri=req['uri'];op=req['op'];i=req['id']
  if op=='scan' and uri=='mtp:/99/1':frame(i,0,row('Storage',123456,1,3))
  elif op=='scan' and uri=='mtp:/99/1/3':frame(i,0,row('Owned',0,1,4))
  elif op=='scan' and uri=='mtp:/99/1/3/4':frame(i,0,row('outer.zip',outer.stat().st_size,0,42))
  elif op=='get' and uri=='mtp:/99/1/3/42':
   with open(req['stage'],'xb') as out,outer.open('rb') as src:shutil.copyfileobj(src,out)
   os.link(req['stage'],req['path']);os.unlink(req['stage']);frame(i,0)
  else:frame(i,1,b'unexpected/stale object request')
 sys.exit(0)
if a and (a[0].startswith('mtp-') or a[0]=='scan' and len(a)>1 and a[1].startswith('mtp:/')):
 print('stateless MTP path must not be used',file=sys.stderr);sys.exit(91)
os.execv(real,[str(real),"--core",*a])
''');mock.chmod(0o700)
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'))
 runs=1 if env['QT_QPA_PLATFORM']=='wayland' else 5
 for n in range(runs):
  r=subprocess.run([p/'build/myfm','mtp:/99/1','--archive-ui-test'],env=env,capture_output=True,text=True,timeout=20)
  assert r.returncode==0,(n,r.returncode,r.stderr)
 assert len((p/'sessions.log').read_text().splitlines())==runs,'expected exactly one persistent process per MTP navigation/download'
 r=subprocess.run([p/'build/myfm','mtp:/99/1','--mtp-close-test'],env=dict(env,MYFM_MOCK_MTP_SLOW='1'),capture_output=True,text=True,timeout=10)
 assert r.returncode==0,r.stderr
 # Normal close while the mock device enumeration and search worker are live.
 fixture=p/'fixture';fixture.mkdir();(fixture/'example.txt').write_text('text')
 for n in range(32):(fixture/f'preview-{n}.png').write_bytes(b'not-an-image')
 for _ in range(3):
  r=subprocess.run([p/'build/myfm',fixture,'--shutdown-test'],env=env,capture_output=True,text=True,timeout=10)
  assert r.returncode==0,(r.returncode,r.stderr)
 print(f'Mock MTP device archive private download, nested GUI navigation and clean exit passed ({runs} runs); close with active async jobs passed')
