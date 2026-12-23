import pathlib,tempfile,subprocess,json
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d)
 for n in ['report.txt','Report.txt','日本語.txt','unrelated.bin']: (p/n).touch()
 def search(q):return [pathlib.Path(json.loads(l)['path']).name for l in subprocess.check_output([root/'target/release/myfm-core','search',d,q],text=True).splitlines()]
 assert 'report.txt' in search('rpt')
 assert search('Rpt')==['Report.txt']
 assert search('日本')==['日本語.txt']
 assert not search('zzzzzz')
 print('Fuzzy search: subsequence, smart case, Unicode and no-match passed')
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);(p/'sub').mkdir();(p/'sub'/'needle.txt').touch();(p/'other').mkdir();(p/'other'/'other.txt').touch();(p/'alias').symlink_to('sub',target_is_directory=True)
 r=subprocess.check_output([root/'target/release/myfm-core','search',str(p)+'/.','needle'],text=True)
 paths=[json.loads(l)['path'] for l in r.splitlines()]
 assert len(paths)==1 and pathlib.Path(paths[0])==p/'sub'/'needle.txt',paths
 print('Reusable search path preserves nested paths and does not follow symlink directories')
