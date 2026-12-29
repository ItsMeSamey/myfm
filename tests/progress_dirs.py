import pathlib,tempfile,subprocess
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/qa/myfm'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);a=p/'folder';(a/'nested').mkdir(parents=True);b=p/'target';b.mkdir()
 data=b'1234567890'*120_000
 (a/'nested'/'large').write_bytes(data)
 (a/'small').write_bytes(b'abcd')
 (a/'link').symlink_to('nested/large')
 total=len(data)+4
 result=subprocess.run([core,"--core",'batch-progress','copy',b,a],capture_output=True,text=True,check=True)
 assert f'bytes {total} {total}' in result.stdout
 assert (b/'folder'/'nested'/'large').read_bytes()==data
 assert (b/'folder'/'small').read_bytes()==b'abcd'
 assert (b/'folder'/'link').is_symlink()
 assert subprocess.run([core,"--core",'batch-progress','copy',b,a],capture_output=True).returncode!=0
 print('Recursive byte progress, nested content, symlinks and overwrite protection passed')
