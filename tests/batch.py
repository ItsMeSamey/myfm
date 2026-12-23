import pathlib,tempfile,subprocess
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);a=p/'a';b=p/'b';a.mkdir();b.mkdir()
 for n in ('one','two'):(a/n).write_text(n)
 def batch(op,dest,*files):return subprocess.run([core,'batch',op,dest,*files],capture_output=True)
 r=batch('copy',b,a/'one',a/'two');assert r.returncode==0 and r.stdout==b'1 2\n2 2\n'
 assert (b/'one').read_text()=='one'
 assert batch('move',b,a/'one').returncode!=0 and (a/'one').exists()
 (b/'one').unlink()
 assert batch('move',b,a/'one').returncode==0 and not (a/'one').exists()
 print('Batch progress, copy, move and conflict protection passed')
