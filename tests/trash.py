import tempfile,pathlib,os,subprocess,json
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/qa/myfm'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d).resolve();env=dict(os.environ,XDG_DATA_HOME=str(p/'data'))
 def run(*a):return subprocess.run([core,"--core",*map(str,a)],env=env,check=True,capture_output=True).stdout
 f=p/'test space.txt';f.write_text('hello')
 run('trash',f);assert not f.exists()
 rows=json.loads(run('trash-list'));r=next(x for x in rows if x['original']==str(f));assert r['date']
 run('restore',r['file']);assert f.read_text()=='hello'
 run('trash',f);r=next(x for x in json.loads(run('trash-list')) if x['original']==str(f))
 f.write_text('existing')
 assert subprocess.run([core,"--core",'restore',r['file']],env=env,capture_output=True).returncode!=0
 assert f.read_text()=='existing'
 run('trash-delete',r['file']);assert not pathlib.Path(r['file']).exists()
 # Never run empty against real mounted trash; test only isolated item operations.
 assert str(p/'data/Trash/files') in json.loads(run('trash-watch'))
 print('Trash integration passed')
