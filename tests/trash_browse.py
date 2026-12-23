"""Exact read-only Trash worker: root identity, nested fd traversal and refusal."""
import json, os, pathlib, struct, subprocess, tempfile, urllib.parse
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='trash-browse-') as d:
 p=pathlib.Path(d);files=p/'data/Trash/files';info=p/'data/Trash/info';files.mkdir(parents=True);info.mkdir();original=p/'original';original.mkdir()
 outside=p/'outside';outside.mkdir();(outside/'secret.txt').write_text('outside owned sentinel')
 entry=files/'folder';entry.mkdir();sub=entry/'sub';sub.mkdir();deep=sub/'deep';deep.mkdir()
 (deep/'inside.txt').write_text('retained inside');(deep/'escape').symlink_to(outside,target_is_directory=True);os.mkfifo(deep/'pipe')
 with (deep/'large').open('wb') as f:f.truncate(40*1024*1024)
 target=original/'folder'
 (info/'folder.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(target))+'\nDeletionDate=2026-12-23T00:00:00\n')
 env=dict(os.environ,XDG_DATA_HOME=str(p/'data'),MYFM_TEST_TRASH_HOME_ONLY='1')
 def run(*args,ok=True):
  r=subprocess.run([core,*map(str,args)],env=env,capture_output=True,timeout=5)
  assert (r.returncode==0)==ok,(args,r.returncode,r.stderr)
  return r.stdout
 listing=json.loads(run('trash-list'));item=next(x for x in listing if x['file']==str(entry));identity=item['identity']
 def names(raw):
  n=struct.unpack_from('<I',raw)[0];off=4+n*32;out={}
  for i in range(n):
   size,time,offset,length,flags,reserved=struct.unpack_from('<QqIIII',raw,4+i*32);out[raw[off+offset:off+offset+length].decode()]=flags
  return out
 assert names(run('trash-browse',entry,identity,''))=={'sub':1}
 assert names(run('trash-browse',entry,identity,'sub'))=={'deep':1}
 rows=names(run('trash-browse',entry,identity,'sub/deep'));assert rows['escape']==2 and rows['inside.txt']==0 and rows['pipe']==0
 preview=run('trash-browse-preview',entry,identity,'sub/deep/inside.txt','prefix');assert struct.unpack_from('<Q',preview)[0]==len(b'retained inside') and preview[8:]==b'retained inside'
 large=run('trash-browse-preview',entry,identity,'sub/deep/large','prefix');assert struct.unpack_from('<Q',large)[0]==40*1024*1024 and len(large)==65544
 for bad in ('../outside','/sub','sub//deep','sub/./deep','sub/deep/escape'):
  assert not run('trash-browse',entry,identity,bad,ok=False)
 for bad in ('sub/deep/escape/secret.txt','sub/deep/pipe','sub/deep'):
  assert not run('trash-browse-preview',entry,identity,bad,'prefix',ok=False)
 assert not run('trash-browse-preview',entry,identity,'sub/deep/large','full',ok=False)
 assert not run('trash-browse',outside,identity,'',ok=False)
 assert not run('trash-browse',entry,'wrong-identity','',ok=False)
 assert not target.exists() and (outside/'secret.txt').read_text()=='outside owned sentinel'
 run('restore',entry);assert (target/'sub/deep/inside.txt').read_text()=='retained inside'
 assert not run('trash-browse',entry,identity,'',ok=False)
 # Reused leaf name with new inode must not admit stale root capability.
 entry.mkdir();(entry/'replacement.txt').write_text('different owned item')
 (info/'folder.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(target))+'\nDeletionDate=2026-12-23T00:00:01\n')
 assert not run('trash-browse',entry,identity,'',ok=False)
print('Read-only Trash nested listing/preview, no symlink/FIFO/traversal, stale root and explicit restore passed')
