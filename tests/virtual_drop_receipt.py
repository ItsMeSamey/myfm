"""Checked explicit virtual Copy: exact destination/source, no stale publication."""
import fcntl,json,os,pathlib,signal,subprocess,tempfile,urllib.parse,zipfile
ROOT=pathlib.Path(__file__).resolve().parents[1];CORE=pathlib.Path(os.environ.get('MYFM_CORE',ROOT/'target/qa/myfm'))
(ROOT/'.tmp').mkdir(exist_ok=True)
def stamp(p):
 s=p.stat();return ':'.join(map(str,(s.st_dev,s.st_ino,s.st_ctime_ns//10**9,s.st_ctime_ns%10**9,s.st_size,s.st_mtime_ns//10**9,s.st_mtime_ns%10**9)))
def dest_receipt(p):
 s=p.stat();fd=os.open(p,os.O_PATH|os.O_DIRECTORY)
 try:mount=next(line.split(':',1)[1].strip() for line in pathlib.Path(f'/proc/self/fdinfo/{fd}').read_text().splitlines() if line.startswith('mnt_id:'))
 finally:os.close(fd)
 return dict(path=str(p),dev=str(s.st_dev),ino=str(s.st_ino),mode=str(s.st_mode),mount=mount)
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='virtual-drop-receipt-') as d:
 p=pathlib.Path(d);home=p/'home';home.mkdir();data=p/'data';files=data/'Trash/files';infos=data/'Trash/info';files.mkdir(parents=True);infos.mkdir();original=p/'original';original.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1')
 archive=p/'selected.zip';stored=files/'owned';info=infos/'owned.trashinfo'
 with zipfile.ZipFile(archive,'w') as z:z.writestr('archive.txt',b'original archive bytes')
 stored.write_bytes(b'original Trash bytes');info.write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/'trash.txt'))+'\nDeletionDate=2026-12-28T00:00:00\n')
 archive_rows=[dict(uri='archive:/'+urllib.parse.quote(str(archive),safe='')+'!/archive.txt',kind='file',identity=stamp(archive))]
 def trash_rows():
  r=json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env,timeout=5))[0]
  return json.loads(subprocess.check_output([CORE,"--core",'trash-transfer-describe-checked',r['file'],r['identity'],'',r['identity'],r['info_identity']],env=env,timeout=5))
 tr=trash_rows()
 def receipt(kind,dest,rows,op='copy'):
  return dict(kind=kind,op=op,destination=dest_receipt(dest),sources=rows)
 def begin(record):
  child=subprocess.Popen([CORE,"--core",'virtual-drop-task'],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
  child.stdin.write(json.dumps(record).encode()+b'\n');child.stdin.flush();return child
 def finish(child,ok):
  try:
   code=child.wait(timeout=15);out=child.stdout.read();err=child.stderr.read();assert (code==0)==ok,(code,out,err);return out,err
  finally:
   if child.poll() is None:
    os.killpg(child.pid,signal.SIGTERM)
    try:child.wait(timeout=5)
    except subprocess.TimeoutExpired:os.killpg(child.pid,signal.SIGKILL);child.wait()
   child.stdin.close();child.stdout.close();child.stderr.close()
 def run(record,ok):return finish(begin(record),ok)
 # Destination substitution after consent rejected, including both virtual types.
 for kind,rows in (('archive',archive_rows),('trash',tr)):
  dst=p/(kind+'-stale-dest');dst.mkdir();r=receipt(kind,dst,rows);old=p/(kind+'-held-dest');dst.rename(old);dst.mkdir();run(r,False);assert not list(dst.iterdir()) and not list(old.iterdir())
  alias=p/(kind+'-symlink');alias.symlink_to(dst,target_is_directory=True);r=receipt(kind,alias,rows);run(r,False);assert not list(dst.iterdir())
  os.chmod(dst,0o755);r=receipt(kind,dst,rows);os.chmod(dst,0o700);run(r,False);assert not list(dst.iterdir())
 # Unsupported operations explicit refusal before creating data.
 dst=p/'unsupported';dst.mkdir()
 for kind,rows,op in [('archive',archive_rows,'move'),('archive',archive_rows,'link'),('trash',tr,'link')]:
  run(receipt(kind,dst,rows,op),False);assert not list(dst.iterdir())
 # A real held cp starts only after valid receipt. Rename the actual
 # destination while its source read is blocked; neither replacement nor
 # renamed directory may receive final bytes, source and info stay intact.
 dst=p/'during';dst.mkdir();r=receipt('trash',dst,tr);retired=p/'during-retired'
 sig={signal.SIGIO};oldmask=signal.pthread_sigmask(signal.SIG_BLOCK,sig)
 child=None
 with stored.open('r+b') as f:
  fcntl.fcntl(f,fcntl.F_SETLEASE,fcntl.F_WRLCK);leased=True
  try:
   child=begin(r);assert signal.sigtimedwait(sig,10) is not None,'actual cp did not open owned source'
   dst.rename(retired);dst.mkdir();fcntl.fcntl(f,fcntl.F_SETLEASE,fcntl.F_UNLCK);leased=False
   finish(child,False);child=None;assert not list(dst.iterdir()) and not list(retired.iterdir())
  finally:
   if leased:fcntl.fcntl(f,fcntl.F_SETLEASE,fcntl.F_UNLCK)
   if child is not None and child.poll() is None:os.killpg(child.pid,signal.SIGTERM);child.wait(timeout=5)
   while signal.sigpending().intersection(sig):signal.sigtimedwait(sig,0)
   signal.pthread_sigmask(signal.SIG_SETMASK,oldmask)
 assert stored.read_bytes()==b'original Trash bytes' and info.exists()
 # Valid Archive and Trash source receipts publish actual bytes.
 for kind,rows,name,expected in [('archive',archive_rows,'archive.txt',b'original archive bytes'),('trash',tr,'trash.txt',b'original Trash bytes')]:
  dst=p/(kind+'-fresh');dst.mkdir();run(receipt(kind,dst,rows),True);assert (dst/name).read_bytes()==expected
 # Exact source receipts become stale, without silently acquiring new ones.
 dst=p/'stale-source';dst.mkdir();archive.rename(p/'retired-archive.zip')
 with zipfile.ZipFile(archive,'w') as z:z.writestr('archive.txt',b'new bytes')
 run(receipt('archive',dst,archive_rows),False);assert not list(dst.iterdir())
 info.rename(p/'retired-info');info.write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/'other'))+'\nDeletionDate=2026-12-28T00:00:00\n')
 run(receipt('trash',dst,tr),False);assert not list(dst.iterdir()) and stored.exists() and info.exists()
 # A complete Trash item on the same mount can be explicitly moved;
 # source pair is consumed and exact original-name bytes are published.
 def add_trash(name,data):
  (files/name).write_bytes(data);(infos/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/name))+'\nDeletionDate=2026-12-28T00:00:00\n')
 def describe(*names):
  listed={pathlib.Path(x['file']).name:x for x in json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env,timeout=5))}
  args=[]
  for name in names:
   e=listed[name];args.extend([e['file'],e['identity'],'',e['identity'],e['info_identity']])
  return json.loads(subprocess.check_output([CORE,"--core",'trash-transfer-describe-checked',*args],env=env,timeout=5))
 add_trash('move-a',b'move a');add_trash('move-b',b'move b')
 move_dest=p/'move-dest';move_dest.mkdir();mr=describe('move-a','move-b')
 # Entire checked Move selection is prevalidated before any item detaches.
 (move_dest/'move-b').write_bytes(b'independent conflict')
 run(receipt('trash',move_dest,mr,'move'),False)
 assert not (move_dest/'move-a').exists() and (move_dest/'move-b').read_bytes()==b'independent conflict'
 assert (files/'move-a').exists() and (infos/'move-a.trashinfo').exists()
 (move_dest/'move-b').unlink()
 # Malformed nested receipt and cross-mount Move refused, never auto-copy.
 bad=[dict(mr[0],relative='nested')]
 run(receipt('trash',move_dest,bad,'move'),False);assert not list(move_dest.iterdir())
 # Complete and nested cross-mount success are covered in the private
 # actual mount suite. A stale nested receipt still refuses, never copies.
 nested_dir=files/'cross-nested';nested_dir.mkdir();leaf=nested_dir/'child';leaf.write_bytes(b'nested cross')
 (infos/'cross-nested.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/'cross-nested'))+'\nDeletionDate=2026-12-28T00:00:00\n')
 e=next(e for e in json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env,timeout=5)) if e['file']==str(nested_dir))
 m=leaf.lstat();leaf_id=':'.join(map(str,(m.st_dev,m.st_ino,m.st_ctime_ns//10**9,m.st_ctime_ns%10**9,m.st_size,m.st_mode)))
 nested=json.loads(subprocess.check_output([CORE,"--core",'trash-transfer-describe-checked',e['file'],e['identity'],'child',leaf_id,e['info_identity']],env=env,timeout=5))
 leaf.write_bytes(b'new nested bytes')
 with tempfile.TemporaryDirectory(prefix='myfm-virtual-move-cross-',dir='/dev/shm') as other:
  cross=pathlib.Path(other);run(receipt('trash',cross,nested,'move'),False);assert not list(cross.iterdir()) and leaf.read_bytes()==b'new nested bytes'

 run(receipt('trash',move_dest,mr,'move'),True)
 assert (move_dest/'move-a').read_bytes()==b'move a' and (move_dest/'move-b').read_bytes()==b'move b'
 assert all(not (files/n).exists() and not (infos/(n+'.trashinfo')).exists() for n in ('move-a','move-b'))
 print('VIRTUAL_DROP_RECEIPT_PASS checked Copy and same-mount full-item Move; stale source/destination, cp race, preflight conflict, malformed/stale nested cross-mount receipt')

