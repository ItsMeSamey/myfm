"""Exact controlled Trash snapshot task: reject same-path replacements and never delete unconfirmed arrivals."""
import json,os,pathlib,subprocess,tempfile,urllib.parse
root=pathlib.Path(__file__).resolve().parents[1]
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/qa/myfm'))
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='trash-checked-') as tmp:
 p=pathlib.Path(tmp).resolve();data=p/'data';files=data/'Trash/files';info=data/'Trash/info';files.mkdir(parents=True);info.mkdir();home=p/'home';home.mkdir();outside=p/'outside';outside.mkdir();(outside/'safe').write_text('untouched')
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1')
 def run(*args):return subprocess.run([core,"--core",*map(str,args)],env=env,check=True,capture_output=True).stdout
 def add(name,content):
  (files/name).write_text(content);(info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(p/name))+'\nDeletionDate=2026-12-24T00:00:00\n')
 def snapshot(*names):
  rows={pathlib.Path(e['file']).name:e for e in json.loads(run('trash-list'))}
  return [{'stored':rows[n]['file'],'file':rows[n]['identity'],'info':rows[n]['info_identity']} for n in names]
 def task(rows,success):
  proc=subprocess.Popen([core,"--core",'trash-delete-task'],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  try:
   proc.stdin.write(json.dumps(rows).encode()+b'\n');proc.stdin.flush() # keep controlling owner alive
   code=proc.wait(timeout=15);out=proc.stdout.read().decode();err=proc.stderr.read().decode()
   assert (code==0)==success,(code,out,err)
   if not success:assert 'changed since confirmation' in err or 'Duplicate' in err,(out,err)
   return out
  finally:
   if proc.poll() is None:proc.kill();proc.wait()
   proc.stdin.close();proc.stdout.close();proc.stderr.close()
 add('a','original a');add('b','original b');approved=snapshot('a','b')
 (files/'a').rename(files/'a-old');(files/'a').write_text('replacement')
 task(approved,False);assert (files/'a').read_text()=='replacement' and (files/'b').read_text()=='original b' and (info/'a.trashinfo').exists()
 approved=snapshot('a','b');(info/'b.trashinfo').rename(info/'b-old');(info/'b.trashinfo').write_bytes((info/'b-old').read_bytes())
 task(approved,False);assert (files/'a').exists() and (files/'b').exists() and (info/'b.trashinfo').exists()
 approved=snapshot('a','b');task([approved[0],approved[0]],False);assert (files/'a').exists()
 # Arrivals after the confirmed snapshot must not be silently included.
 add('late','not confirmed');out=task(approved,True)
 assert '2 2' in out and not (files/'a').exists() and not (files/'b').exists() and not (info/'a.trashinfo').exists() and not (info/'b.trashinfo').exists()
 assert (files/'late').read_text()=='not confirmed' and (info/'late.trashinfo').exists() and (files/'a-old').read_text()=='original a'
 # Legacy explicit single-entry deletion still handles non-followed symlinks.
 add('link','unused');(files/'link').unlink();(files/'link').symlink_to(outside,target_is_directory=True)
 run('trash-delete',files/'link');assert not (files/'link').is_symlink() and (outside/'safe').read_text()=='untouched'
 assert not list((data/'Trash').glob('.myfm-delete-*'))
 print('TRASH_CHECKED PASS stale data, stale metadata, duplicates, exact snapshot, healthy and legacy symlink deletion')
