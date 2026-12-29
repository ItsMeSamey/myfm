import pathlib,subprocess,tempfile,os,io,zipfile
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-archive-') as tmp:
 p=pathlib.Path(tmp);fixture=p/'fixture 100% ! 日本語';fixture.mkdir();inner=io.BytesIO()
 with zipfile.ZipFile(inner,'w') as z:z.writestr('deep/nested.txt','hello')
 with zipfile.ZipFile(fixture/'outer.zip','w') as z:z.writestr('folder/inner.zip',inner.getvalue());z.writestr('readme.txt','hello')
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'))
 r=subprocess.run([gui,fixture,'--archive-ui-test'],env=env,capture_output=True,text=True,timeout=20)
 assert r.returncode==0,(r.returncode,r.stderr)
 print(r.stderr.strip())
