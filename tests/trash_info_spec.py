"""FreeDesktop Trash relative paths, first keys and bounded invalid metadata."""
import json,os,pathlib,subprocess,tempfile
ROOT=pathlib.Path(__file__).resolve().parents[1];CORE=pathlib.Path(os.environ.get('MYFM_CORE',ROOT/'target/qa/myfm'))
WORK=pathlib.Path(os.environ.get('MYFM_TEST_WORK',ROOT/'.tmp'));WORK.mkdir(exist_ok=True)
BASELINE=os.environ.get('MYFM_TEST_BASELINE')=='1'
with tempfile.TemporaryDirectory(dir=WORK,prefix='trash-info-spec-') as d:
 p=pathlib.Path(d);home=p/'home';home.mkdir();data=p/'data';files=data/'Trash/files';info=data/'Trash/info';files.mkdir(parents=True);info.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1')
 records={
   'relative':'[Trash Info]\r\nPath=folder/a%20b\r\nDeletionDate=2026-12-28T01:02:03\r\n',
   'repeat':'[Trash Info]\nPath='+str(p/'first')+'\nPath='+str(p/'second')+'\nDeletionDate=first\nDeletionDate=second\n',
   'header':'[Other]\nPath='+str(p/'invalid-header')+'\n',
   'first-malformed':'[Trash Info]\nPath=%ZZ\nPath='+str(p/'invalid-first')+'\n',
   'parent-relative':'[Trash Info]\nPath=foo/%2e%2e/escape\n',
   'parent-absolute':'[Trash Info]\nPath='+str(p)+'/foo/../escape\n',
   'hex-plus':'[Trash Info]\nPath='+str(p)+'/foo%+1\n',
   'zero':'[Trash Info]\nPath='+str(p)+'/foo%00\n',
   'current':'[Trash Info]\nPath='+str(p/'current')+'\nDeletionDate=2026-12-28T01:02:03\n',
 }
 for name,record in records.items():
  (files/name).write_text(name);(info/(name+'.trashinfo')).write_bytes(record.encode())
 def rows():return {pathlib.Path(x['file']).name:x for x in json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env,timeout=8))}
 listed=rows()
 if BASELINE:
  assert 'relative' not in listed and listed['repeat']['original']==str(p/'second') and listed['repeat']['date']=='second'
  assert all(k in listed for k in ['header','first-malformed','parent-absolute','hex-plus']),listed.keys()
  print('TRASH_INFO_SPEC_BASELINE confirmed missing relative, last keys, wrong header and malformed first/path accepted')
 else:
  assert set(listed)=={'relative','repeat','current'},listed.keys()
  assert listed['relative']['original']==str(data/'folder/a b')
  assert listed['repeat']['original']==str(p/'first') and listed['repeat']['date']=='first'
  # Restore through the actual shared exact lookup, including a relative Path.
  row=listed['relative'];snapshot=[dict(stored=row['file'],file=row['identity'],info=row['info_identity'],original=row['original'])]
  x=subprocess.Popen([CORE,"--core",'trash-restore-task'],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  try:
   x.stdin.write(json.dumps(snapshot).encode()+b'\n');x.stdin.flush();assert x.wait(timeout=15)==0,x.stderr.read()
  finally:
   if x.poll() is None:x.kill();x.wait()
   x.stdin.close();x.stdout.close();x.stderr.close()
  assert (data/'folder/a b').read_text()=='relative' and not (files/'relative').exists()
  assert all((files/k).exists() for k in records if k!='relative')
  print('TRASH_INFO_SPEC_PASS shared listing and checked Restore use first keys, correct home-relative path, malformed records retained')
