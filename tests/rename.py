import pathlib,tempfile,subprocess,json
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);a=p/'a.txt';b=p/'b.txt';a.write_text('a');b.write_text('b')
 def run(op,pattern):return subprocess.run([core,op,pattern,a,b],capture_output=True)
 r=run('bulk-rename-preview','file-{n}');assert r.returncode==0,r.stderr
 assert len(r.stdout.splitlines())==2 and a.exists() and b.exists()
 (p/'file-2.txt').write_text('conflict');assert run('bulk-rename','file-{n}').returncode!=0
 assert a.exists() and b.exists()
 (p/'file-2.txt').unlink();assert run('bulk-rename','file-{n}').returncode==0
 assert (p/'file-1.txt').read_text()=='a' and (p/'file-2.txt').read_text()=='b'
 print('Bulk rename preview, conflict protection and rename passed')
