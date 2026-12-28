"""Real core: selected Trash receipts must precede clipboard/preview admission."""
import json,os,pathlib,stat,struct,subprocess,tempfile,urllib.parse
ROOT=pathlib.Path(__file__).resolve().parents[1];CORE=pathlib.Path(os.environ.get('MYFM_CORE',ROOT/'target/release/myfm-core')).resolve()
(ROOT/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='trash-checked-receipts-') as d:
 p=pathlib.Path(d);home=p/'home';home.mkdir();data=p/'data';files=data/'Trash/files';info=data/'Trash/info';files.mkdir(parents=True);info.mkdir();original=p/'original';original.mkdir();dest=p/'dest';dest.mkdir();env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1')
 def run(*args,ok=True):
  r=subprocess.run([CORE,*map(str,args)],env=env,capture_output=True,timeout=10)
  assert (r.returncode==0)==ok,(args,r.returncode,r.stderr,r.stdout[:256]);assert ok or not r.stdout,(args,r.stdout[:256]);return r.stdout
 def meta(name,original_name=None):
  (info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/(original_name or name)))+'\nDeletionDate=2026-12-24T00:00:00\n')
 def list_rows():return {x['name']:x for x in json.loads(run('trash-list'))}
 def ident(path):
  st=path.lstat();sec,nsec=divmod(st.st_ctime_ns,10**9);return f'{st.st_dev}:{st.st_ino}:{sec}:{nsec}:{st.st_size}:{st.st_mode}'
 def sidecar(root,relative):
  data=run('trash-browse-transfer-receipts',root['file'],root['identity'],relative,root['info_identity']);assert data[:4]==b'MTR2';length,=struct.unpack_from('<I',data,4);assert length%32==0
  side=data[8:8+length];raw=data[8+length:];n,=struct.unpack_from('<I',raw);assert length<=32*n and len(raw)>=4+32*n;names=raw[4+32*n:];rows={}
  for i in range(n):
   size,mtime,off,num,flags,record=struct.unpack_from('<QqIIII',raw,4+32*i);name=names[off:off+num].decode();assert off+num<=len(names)
   if not record:rows[name]=None;continue
   pos=record-1;assert pos%32==0 and pos+32<=length;dev,ino,ctime,nsec,mode=struct.unpack_from('<QQqII',side,pos);rows[name]=f'{dev}:{ino}:{ctime}:{nsec}:{size}:{mode}'
  return rows
 def fields(root,relative,leaf):return [root['file'],root['identity'],relative,leaf,root['info_identity']]
 def describe(*args,ok=True):return json.loads(run('trash-transfer-describe-checked',*args,ok=ok)) if ok else run('trash-transfer-describe-checked',*args,ok=False)
 def preview(root,relative,leaf,mode='prefix',ok=True):return run('trash-browse-preview-checked',root['file'],root['identity'],relative,mode,leaf,root['info_identity'],ok=ok)
 (files/'top.txt').write_text('original top');meta('top.txt');(files/'folder/sub').mkdir(parents=True);meta('folder');(files/'folder/sub/leaf.txt').write_text('original child');(files/'folder/sub/dir').mkdir();(files/'folder/sub/link').symlink_to('leaf.txt');os.mkfifo(files/'folder/sub/pipe')
 old=list_rows();top=old['top.txt'];folder=old['folder'];sub=files/'folder/sub';rows=sidecar(folder,'sub')
 assert rows=={n:ident(sub/n) for n in ('leaf.txt','dir','link')}|{'pipe':None},rows
 first=describe(*fields(top,'',top['identity']),*fields(folder,'sub/leaf.txt',rows['leaf.txt']));assert len(first)==2 and first[1]['leaf']==rows['leaf.txt']
 assert preview(folder,'sub/leaf.txt',rows['leaf.txt'])[8:]==b'original child'
 assert describe(*fields(folder,'sub/link',rows['link']))[0]['leaf']==rows['link']
 # Stale metadata and deep replacement do not authorize a new descriptor
 # or publish preview bytes. No stale copy/cut/delete is even attempted.
 (info/'top.txt.trashinfo').rename(p/'retired-info');meta('top.txt','substituted.txt');(sub/'leaf.txt').rename(p/'retired-leaf');(sub/'leaf.txt').write_text('replacement child')
 fresh=list_rows();assert fresh['substituted.txt']['identity']==top['identity'] and fresh['folder']['identity']==folder['identity']
 describe(*fields(top,'',top['identity']),ok=False);describe(*fields(folder,'sub/leaf.txt',rows['leaf.txt']),ok=False)
 describe(*fields(folder,'sub/dir',rows['dir']),*fields(top,'',top['identity']),ok=False)
 preview(top,'',top['identity'],ok=False);preview(folder,'sub/leaf.txt',rows['leaf.txt'],ok=False);preview(folder,'sub/leaf.txt',rows['leaf.txt'],'full',ok=False)
 describe(*fields(folder,'sub/leaf.txt',''),ok=False);describe(folder['file'],folder['identity'],'sub/leaf.txt',ok=False)
 assert not list(dest.iterdir()) and (files/'top.txt').read_text()=='original top' and (sub/'leaf.txt').read_text()=='replacement child'
 # Explicit legacy CLI still describes current objects, not displayed ones.
 assert json.loads(run('trash-transfer-describe',top['file'],top['identity'],''))[0]['name']=='substituted.txt'
 # A deliberate fresh listing admits exact currently visible object and
 # its descriptor works with existing legitimate copy/cut processing.
 updated=sidecar(fresh['folder'],'sub');row=describe(*fields(fresh['folder'],'sub/leaf.txt',updated['leaf.txt']))[0];run('trash-transfer-paste','copy',dest,json.dumps(row));assert (dest/'leaf.txt').read_text()=='replacement child'
 assert (sub/'leaf.txt').exists() and (info/'folder.trashinfo').exists()
 move_dest=p/'move';move_dest.mkdir();run('trash-transfer-paste','move',move_dest,json.dumps(row));assert (move_dest/'leaf.txt').read_text()=='replacement child' and not (sub/'leaf.txt').exists() and (info/'folder.trashinfo').exists()
 assert not list(original.iterdir())
 print('TRASH_CHECKED_DESCRIBE_PASS exact packed file/dir/symlink, changed info/leaf refused, preview no bytes, valid copy/cut, legacy unchanged')
