import pathlib, subprocess, tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/qa/myfm'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);a=p/'original';b=p/'renamed'
 a.write_text('data')
 r=subprocess.run([core,"--core",'rename-record',a,b],capture_output=True,text=True,check=True)
 ident=r.stdout.strip();assert ident.count(':')==5 and b.read_text()=='data'
 assert subprocess.run([core,"--core",'rename-record',b,a],capture_output=True).returncode==0
 assert subprocess.run([core,"--core",'undo-move',b,a,ident],capture_output=True).returncode!=0
 assert subprocess.run([core,"--core",'rename-record',a,b],capture_output=True,text=True,check=True).stdout.strip()
 assert subprocess.run([core,"--core",'undo-move',b,a,ident],capture_output=True).returncode!=0
 print('Atomic rename record and stale identity protection passed')
