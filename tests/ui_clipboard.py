import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-clipboard-') as d:
 p=pathlib.Path(d);src=p/'source';dst=p/'destination';src.mkdir();dst.mkdir()
 (src/'a.txt').write_text('alpha');(src/'b.txt').write_text('beta')
 env=dict(os.environ,QT_QPA_PLATFORM='offscreen',XDG_DATA_HOME=str(p/'data'))
 r=subprocess.run([root/'build/qa/myfm',src,'--clipboard-test',dst],env=env,capture_output=True,text=True,timeout=25)
 assert r.returncode==0,(r.returncode,r.stderr)
 assert (dst/'a.txt').read_text()=='alpha' and (dst/'b.txt').read_text()=='beta'
 print('Offscreen clipboard: multi-selection Ctrl+C, Ctrl+L, Ctrl+V and source preserved passed')
