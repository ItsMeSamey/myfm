"""Deletion metadata and explicit privilege admission, disposable only."""
import json,os,pathlib,struct,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/qa/myfm'
(root/'.tmp').mkdir(exist_ok=True)
def scan(path):
 b=subprocess.check_output([core,"--core",'scan',path]);n,=struct.unpack_from('<I',b)
 pool=b[4+n*32:];result={}
 for i in range(n):
  size,mtime,off,length,flags,identity=struct.unpack_from('<QqIIII',b,4+i*32)
  result[pool[off:off+length]]=flags
 return result
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='delete-access-') as d:
 p=pathlib.Path(d);file=p/'read-only.txt';file.write_text('not deleted');file.chmod(0o444)
 (p/'link').symlink_to(file)
 before=scan(p)
 assert not before[b'read-only.txt']&4, 'target write mode does not control unlink'
 assert before[b'link']&2 and not before[b'link']&4
 # Ordinary owned directories in a sticky parent are not administrator-only.
 owned=p/'owned-folder';owned.mkdir()
 p.chmod(0o1777)
 try:
  assert not scan(p)[b'owned-folder']&4
 finally:p.chmod(0o755)
 try:
  p.chmod(0o555)
  if os.geteuid()!=0:
   denied=scan(p)
   assert denied[b'read-only.txt']&4 and denied[b'link']&4
 finally:
  p.chmod(0o755)
 if os.geteuid()!=0:
  assert subprocess.run([core,"--core",'privileged-probe',file],capture_output=True).returncode!=0
 # Never provide PKEXEC_UID or invoke pkexec; direct execution must refuse
 # before any unlink. This is safe even when tests happen to run as root.
 env=dict(os.environ);env.pop('PKEXEC_UID',None)
 assert subprocess.run([core,"--core",'privileged-unlink',file,'0','0','0','0'],env=env,capture_output=True).returncode!=0
 assert file.read_text()=='not deleted' and (p/'link').is_symlink()
 # Both the grid and disk-usage permanent-delete UI send this ordered
 # no-follow identity list. A replacement must not be deleted even when
 # another item from the same confirmed selection is still valid.
 def identity(path):
  st=path.lstat();sec,nsec=divmod(st.st_ctime_ns,1_000_000_000)
  return f'{st.st_dev}:{st.st_ino}:{sec}:{nsec}:{st.st_size}:{st.st_mode}'
 replaced=p/'replaced';replaced.write_text('original')
 unchanged=p/'unchanged';unchanged.write_text('delete')
 ids=json.dumps([identity(replaced),identity(unchanged)])
 replaced.rename(p/'old-original');replaced.write_text('replacement')
 result=subprocess.run([core,"--core",'batch-progress','delete',ids,replaced,unchanged],capture_output=True)
 assert result.returncode!=0 and b'changed since confirmation' in result.stderr,result
 assert replaced.read_text()=='replacement' and not unchanged.exists()
 assert (p/'old-original').read_text()=='original'

print('Deletion metadata: parent access, no-follow symlink, privileged refusal passed')
