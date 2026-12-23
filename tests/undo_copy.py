import json, os, pathlib, subprocess, tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d).resolve();src=p/'source';dst=p/'target';dst.mkdir();src.write_text('original')
 env=dict(os.environ,XDG_DATA_HOME=str(p/'data'))
 def run(*args):return subprocess.run([core,*map(str,args)],env=env,capture_output=True,text=True)
 result=run('batch-progress','copy',dst,src)
 assert result.returncode==0,result.stderr
 records=[json.loads(line[10:]) for line in result.stdout.splitlines() if line.startswith('undo-copy ')]
 assert len(records)==1 and records[0]['identity'].count(':')==5
 copied=dst/'source';assert copied.read_text()=='original'
 assert run('undo-copy',copied,records[0]['identity']).returncode==0
 assert not copied.exists() and src.read_text()=='original'
 copied.write_text('changed');ident=run('identity',copied).stdout.strip();copied.write_text('updated')
 assert run('undo-copy',copied,ident).returncode!=0 and copied.read_text()=='updated'
 folder=p/'folder';folder.mkdir();(folder/'nested').write_text('x')
 assert run('undo-copy',folder,run('identity',folder).stdout.strip()).returncode!=0 and folder.exists()
 print('Copy undo via isolated Trash, source preserved, modification and directory safeguards passed')
