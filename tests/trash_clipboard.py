"""Trash clipboard transfer: exact destination names, safe capabilities and metadata."""
import json,os,pathlib,subprocess,tempfile,urllib.parse
root=pathlib.Path(__file__).resolve().parents[1]
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/release/myfm-core'))
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='trash-clipboard-') as d:
 p=pathlib.Path(d);files=p/'data/Trash/files';info=p/'data/Trash/info';files.mkdir(parents=True);info.mkdir()
 original=p/'original';original.mkdir();dst=p/'dest';dst.mkdir();other=p/'other';other.mkdir()
 env=dict(os.environ,XDG_DATA_HOME=str(p/'data'),MYFM_TEST_TRASH_HOME_ONLY='1')
 def run(*args,ok=True):
  r=subprocess.run([core,*map(str,args)],env=env,capture_output=True,text=True,timeout=20)
  assert (r.returncode==0)==ok,(args,r.returncode,r.stdout,r.stderr)
  return r.stdout
 def add(stored,name=None,content='original',directory=False):
  entry=files/stored
  if directory:entry.mkdir()
  else:entry.write_text(content)
  meta=info/(stored+'.trashinfo');meta.write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/(name or stored)))+'\nDeletionDate=2026-12-24T00:00:00\n')
  return entry,meta
 def current(entry):
  return next(x for x in json.loads(run('trash-list')) if x['file']==str(entry))
 def capture(entry,*relatives):
  identity=current(entry)['identity'];args=[]
  for relative in relatives:args += [entry,identity,relative]
  return json.loads(run('trash-transfer-describe',*args))
 def paste(rows,destination=dst,move=False,ok=True):
  return run('trash-transfer-paste','move' if move else 'copy',destination,*[json.dumps(x,ensure_ascii=False) for x in rows],ok=ok)
 f,fi=add('same.1','same & Ω.txt','root file')
 snapshot=capture(f,'')
 paste(snapshot);assert (dst/'same & Ω.txt').read_text()=='root file' and f.exists() and fi.exists()
 paste(snapshot,move=True,ok=False);assert f.exists() and fi.exists() and (dst/'same & Ω.txt').read_text()=='root file'
 assert 'trash-consumed 0' in paste(snapshot,other,move=True)
 assert (other/'same & Ω.txt').read_text()=='root file' and not f.exists() and not fi.exists()
 folder,foldermeta=add('directory',directory=True);(folder/'a').write_text('a');(folder/'b').write_text('b')
 nested=folder/'sub';nested.mkdir();(nested/'inside').write_text('nested file')
 outside=p/'outside';outside.mkdir();(outside/'sentinel').write_text('protected')
 (nested/'link').symlink_to(outside,target_is_directory=True)
 deep=nested/'deep';deep.mkdir();(deep/'data').write_text('nested folder')
 paste(capture(folder,''),dst);assert (dst/'directory/sub/link').is_symlink() and (dst/'directory/sub/deep/data').read_text()=='nested folder' and foldermeta.exists()
 # Both selected direct descendants share original root identity. The first
 # successful move changes its root ctime; the second must still succeed.
 rows=capture(folder,'a','b');out=paste(rows,other,move=True);assert 'trash-consumed 0' in out and 'trash-consumed 1' in out
 assert (other/'a').read_text()=='a' and (other/'b').read_text()=='b' and not (folder/'a').exists() and not (folder/'b').exists() and foldermeta.exists()
 paste(capture(folder,'sub/inside','sub/deep','sub/link'),other,move=True)
 assert (other/'inside').read_text()=='nested file' and (other/'deep/data').read_text()=='nested folder' and (other/'link').is_symlink()
 assert nested.exists() and list(nested.iterdir())==[] and foldermeta.exists() and (outside/'sentinel').read_text()=='protected'
 # In-place deep source edit after selection must not move unintended bytes.
 (nested/'stale').write_text('old')
 stale=capture(folder,'sub/stale');(nested/'stale').write_text('new content')
 paste(stale,other,move=True,ok=False);assert (nested/'stale').read_text()=='new content' and not (other/'stale').exists()
 # Stale metadata capability and traversal are refused; no original path writes.
 item=current(folder);run('trash-transfer-describe',folder,item['identity'],'sub/../../outside',ok=False)
 (nested/'escape').symlink_to(outside,target_is_directory=True)
 item=current(folder);run('trash-transfer-describe',folder,item['identity'],'sub/escape/sentinel',ok=False)
 stale=capture(folder,'sub/stale');foldermeta.write_text(foldermeta.read_text()+'\n')
 paste(stale,other,move=True,ok=False);assert (nested/'stale').exists()
 # Overlapping references rejected before any operation.
 paste(capture(folder,'sub','sub/stale'),other,move=True,ok=False)
 assert nested.exists() and foldermeta.exists()
 # Copy failure on unsupported special file must retain source, no published destination.
 bad,badinfo=add('bad-folder',directory=True);os.mkfifo(bad/'pipe')
 paste(capture(bad,''),dst,ok=False);assert bad.exists() and badinfo.exists() and not (dst/'bad-folder').exists()
 # Per-item conflict, successful item metadata cleaned, failed item metadata untouched.
 a,ai=add('partial-a');b,bi=add('partial-b');(other/'partial-b').write_text('existing')
 out=paste(capture(a,'')+capture(b,''),other,move=True,ok=False)
 assert 'trash-consumed 0' in out and 'trash-consumed 1' not in out and not a.exists() and not ai.exists() and b.exists() and bi.exists()
 assert (other/'partial-b').read_text()=='existing' and not any(x.name.startswith('.myfm-trash-transfer-') for x in dst.iterdir())
 assert not list(original.iterdir())
 # Optional private cross-device mount supplied by the isolated native fixture.
 cross=os.environ.get('MYFM_TEST_CROSSDEV_DIR')
 if cross:
  cross=pathlib.Path(cross).resolve()
  assert cross.is_dir() and cross.stat().st_dev!=files.stat().st_dev
  with tempfile.TemporaryDirectory(dir=cross,prefix='myfm-trash-crossdev-') as cd:
   dest=pathlib.Path(cd);tree,meta=add('cross-folder',directory=True);(tree/'data').write_text('cross-device')
   (tree/'link').symlink_to(outside,target_is_directory=True)
   paste(capture(tree,''),dest,move=True)
   assert (dest/'cross-folder/data').read_text()=='cross-device' and (dest/'cross-folder/link').is_symlink() and not tree.exists() and not meta.exists()
print('Trash clipboard exact top-level/nested names, copy/cut, conflict, stale, symlink, multi-selection and metadata passed')
