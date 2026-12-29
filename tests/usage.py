import pathlib,tempfile,subprocess,json,os
root=pathlib.Path(__file__).resolve().parents[1]
binary=pathlib.Path(os.environ.get("MYFM_CORE",root/"target/qa/myfm"))
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);(p/'a').mkdir();(p/'b').mkdir();f=p/'a'/'file';f.write_bytes(b'x'*8192);os.link(f,p/'b'/'link');(p/'b'/'sym').symlink_to(f)
 rows=[json.loads(x) for x in subprocess.check_output([binary,"--core",'usage',p]).splitlines()]
 done=[x for x in rows if x['done']];assert len(done)==2
 expected=sum(x.stat().st_blocks*512 for x in [p/'a',p/'b',f])+ (p/'b'/'sym').lstat().st_blocks*512
 assert sum(x['allocated'] for x in done)==expected
 assert sum(x['items'] for x in done)==5
 print('Parallel usage scan, hardlink deduplication and symlink accounting passed')
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d)
 for i in range(2000):(p/f'file-{i:04}').touch()
 proc=subprocess.Popen([binary,"--core",'usage',p],stdout=subprocess.PIPE,stderr=subprocess.DEVNULL)
 proc.stdout.close()
 try:proc.wait(timeout=5)
 except subprocess.TimeoutExpired:
  proc.kill();proc.wait();raise AssertionError('disk-usage workers deadlocked after result pipe closed')
 assert proc.returncode!=0
print('Disk-usage output cancellation releases bounded worker queues')
