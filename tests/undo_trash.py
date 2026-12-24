import json,os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/release/myfm-core'))
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d).resolve();f=p/'example.txt';f.write_text('original')
 env=dict(os.environ,XDG_DATA_HOME=str(p/'data'),MYFM_TEST_TRASH_HOME_ONLY='1')
 def run(*a):return subprocess.run([core,*map(str,a)],env=env,text=True,capture_output=True)
 r=run('batch-progress','trash','',f)
 assert r.returncode==0,(r.stdout,r.stderr)
 entries=[json.loads(x[11:]) for x in r.stdout.splitlines() if x.startswith('undo-trash ')]
 assert len(entries)==1 and not f.exists(),r.stdout
 e=entries[0];assert e['to']==str(f) and e['identity'].count(':')==5 and e['info'].count(':')==5
 def undo(e):return run('undo-trash',e['from'],e['identity'],e['info'],e['to'])
 assert undo(e).returncode==0
 assert f.read_text()=='original'
 r=run('batch-progress','trash','',f)
 e=next(json.loads(x[11:]) for x in r.stdout.splitlines() if x.startswith('undo-trash '))
 pathlib.Path(e['from']).write_text('modified')
 assert undo(e).returncode!=0 and not f.exists()
 # Ensure both the source and the modified Trash item are protected.
 assert pathlib.Path(e['from']).read_text()=='modified'
 # A payload not changed since Trash is still unsafe if metadata changes.
 g=p/'metadata.txt';g.write_text('exact data')
 r=run('batch-progress','trash','',g)
 assert r.returncode==0,r.stderr
 receipt=next(json.loads(x[11:]) for x in r.stdout.splitlines() if x.startswith('undo-trash '))
 payload=pathlib.Path(receipt['from'])
 info=payload.parent.parent/'info'/(payload.name+'.trashinfo')
 original=info.read_text()
 redirect=p/'unapproved.txt'
 info.write_text(original.replace('Path='+str(g),'Path='+str(redirect)))
 assert 'Path='+str(redirect) in info.read_text()
 assert undo(receipt).returncode!=0
 assert payload.read_text()=='exact data' and not g.exists() and not redirect.exists()
 # Fresh unchanged receipt + conflict: neither object should be touched.
 h=p/'conflict.txt';h.write_text('original')
 r=run('batch-progress','trash','',h)
 assert r.returncode==0,r.stderr
 receipt=next(json.loads(x[11:]) for x in r.stdout.splitlines() if x.startswith('undo-trash '))
 payload=pathlib.Path(receipt['from']);info=payload.parent.parent/'info'/(payload.name+'.trashinfo')
 assert run('undo-trash',receipt['from'],receipt['identity']).returncode!=0
 h.write_text('independent')
 assert undo(receipt).returncode!=0 and h.read_text()=='independent'
 assert payload.read_text()=='original' and info.is_file()
 h.unlink()
 assert undo(receipt).returncode==0 and h.read_text()=='original'
 assert not payload.exists() and not info.exists()
 print('Trash undo: exact payload/metadata/path, stale and conflict refusal passed')
