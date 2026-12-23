import json,os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d).resolve();f=p/'example.txt';f.write_text('original')
 env=dict(os.environ,XDG_DATA_HOME=str(p/'data'))
 def run(*a):return subprocess.run([core,*map(str,a)],env=env,text=True,capture_output=True)
 r=run('batch-progress','trash','',f)
 assert r.returncode==0,(r.stdout,r.stderr)
 entries=[json.loads(x[11:]) for x in r.stdout.splitlines() if x.startswith('undo-trash ')]
 assert len(entries)==1 and not f.exists(),r.stdout
 e=entries[0];assert e['to']==str(f) and e['identity'].count(':')==5
 assert run('undo-trash',e['from'],e['identity']).returncode==0
 assert f.read_text()=='original'
 r=run('batch-progress','trash','',f)
 e=next(json.loads(x[11:]) for x in r.stdout.splitlines() if x.startswith('undo-trash '))
 pathlib.Path(e['from']).write_text('modified')
 assert run('undo-trash',e['from'],e['identity']).returncode!=0 and not f.exists()
 # Ensure both the source and the modified Trash item are protected.
 assert pathlib.Path(e['from']).read_text()=='modified'
 print('Trash undo: identity-safe restore and modified-item refusal passed')
