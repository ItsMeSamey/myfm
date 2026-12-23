import pathlib,tempfile,subprocess
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);src=p/'source';dst=p/'dest';dst.mkdir();src.write_bytes(b'x'*1048576)
 cmd=[root/'target/release/myfm-core','batch-progress','copy',dst,src]
 r=subprocess.run(cmd,capture_output=True,text=True,check=True)
 assert 'bytes 1048576 1048576' in r.stdout
 assert (dst/'source').read_bytes()==src.read_bytes()
 assert subprocess.run(cmd,capture_output=True).returncode!=0
 print('Byte progress, copied content and conflict protection passed')
