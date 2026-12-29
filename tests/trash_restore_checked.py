"""Checked restore task, exact displayed receipts and owned missing directories."""
import json,os,pathlib,subprocess,tempfile,urllib.parse,stat
ROOT=pathlib.Path(__file__).resolve().parents[1];CORE=pathlib.Path(os.environ.get('MYFM_CORE',ROOT/'target/qa/myfm')).resolve()
(ROOT/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='trash-restore-checked-') as d:
 p=pathlib.Path(d);home=p/'home';home.mkdir();data=p/'data';files=data/'Trash/files';info=data/'Trash/info';files.mkdir(parents=True);info.mkdir();original=p/'original';original.mkdir();outside=p/'outside';outside.mkdir();(outside/'sentinel').write_text('untouched');env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1')
 def add(name,dest,contents):
  (files/name).write_text(contents);(info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(dest))+'\nDeletionDate=2026-12-24T00:00:00\n')
 def snap(*names):
  rows={pathlib.Path(e['file']).name:e for e in json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env,timeout=5))}
  return [dict(stored=rows[n]['file'],file=rows[n]['identity'],info=rows[n]['info_identity'],original=rows[n]['original']) for n in names]
 def task(rows,ok):
  proc=subprocess.Popen([CORE,"--core",'trash-restore-task'],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  try:
   proc.stdin.write(json.dumps(rows).encode()+b'\n');proc.stdin.flush();code=proc.wait(timeout=15);out=proc.stdout.read().decode();err=proc.stderr.read().decode();assert (code==0)==ok,(rows,code,out,err);return out,err
  finally:
   if proc.poll() is None:proc.kill();proc.wait()
   proc.stdin.close();proc.stdout.close();proc.stderr.close()
 def no_stage():assert not list((data/'Trash').glob('.myfm-delete-*')) and not list(original.rglob('.myfm-restore-parent-*'))
 # Stale root or metadata/original must reject the entire displayed set,
 # before creating destination dirs or moving any selected object.
 a_dest=original/'missing-a'/'deep'/'a';b_dest=original/'missing-b'/'b';add('a',a_dest,'old a');add('b',b_dest,'old b');old=snap('a','b')
 (files/'b').rename(p/'retired-b');(files/'b').write_text('replacement');task(old,False);assert not (original/'missing-a').exists() and not (original/'missing-b').exists() and (files/'a').read_text()=='old a'
 old=snap('a','b');(info/'b.trashinfo').rename(p/'retired-b.trashinfo');(info/'b.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/'substituted'))+'\nDeletionDate=2026-12-24T00:00:00\n');task(old,False);assert not (original/'substituted').exists() and not (original/'missing-a').exists() and (files/'b').exists()
 wrong=snap('a');wrong[0]['original']=str(outside/'sentinel');task(wrong,False);assert (outside/'sentinel').read_text()=='untouched' and (files/'a').exists()
 # Missing parent restoration works with normal directory permissions.
 approved=snap('a');add('late',original/'late','not selected');out,_=task(approved,True);assert '1 1' in out and a_dest.read_text()=='old a' and not (files/'a').exists() and not (info/'a.trashinfo').exists() and (files/'late').exists();assert stat.S_IMODE(a_dest.parent.stat().st_mode)==stat.S_IMODE(a_dest.parent.parent.stat().st_mode)
 # Existing conflict and symlink destination refuse before detaching.
 conflict=original/'conflict';conflict.write_text('independent');add('conflict',conflict,'reviewed');task(snap('conflict'),False);assert conflict.read_text()=='independent' and (files/'conflict').read_text()=='reviewed' and (info/'conflict.trashinfo').exists()
 (original/'symlink').symlink_to(outside,target_is_directory=True);add('symlinked',original/'symlink'/'new'/'file','owned');task(snap('symlinked'),False);assert (files/'symlinked').exists() and not (outside/'new').exists();no_stage()
 # Valid existing target parent and explicit current restored payload.
 add('current',original/'current','current data');task(snap('current'),True);assert (original/'current').read_text()=='current data' and not (files/'current').exists() and not (info/'current.trashinfo').exists();no_stage()
 print('TRASH_RESTORE_CHECKED_PASS stale file/info/original no mutation, owned missing parent, conflict/symlink refusal, valid restore')
