import pathlib,tempfile,subprocess
root=pathlib.Path(__file__).resolve().parents[1];core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);a=p/'a';b=p/'b';b.write_text('original')
 def run(*args):return subprocess.run([core,*args],capture_output=True)
 ident=run('identity',b).stdout.decode().strip()
 a.write_text('conflict');assert run('undo-move',b,a,ident).returncode!=0
 a.unlink();assert run('undo-move',b,a,ident).returncode==0 and a.read_text()=='original'
 a.rename(b);ident=run('identity',b).stdout.decode().strip();b.write_text('changed')
 assert run('undo-move',b,a,ident).returncode!=0 and b.read_text()=='changed'
 print('Undo identity, conflict and modification protection passed')
