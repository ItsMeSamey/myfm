"""Ordinary archive extraction uses the selected archive version, not a replacement."""
import os,pathlib,subprocess,tempfile,urllib.parse,zipfile
ROOT=pathlib.Path(__file__).resolve().parents[1]
CORE=pathlib.Path(os.environ.get('MYFM_CORE',ROOT/'target/qa/myfm'))
WORK=pathlib.Path(os.environ.get('MYFM_TEST_WORK',ROOT/'.tmp'))
WORK.mkdir(exist_ok=True)
def stamp(p):
 s=p.stat();return ':'.join(map(str,(s.st_dev,s.st_ino,s.st_ctime_ns//10**9,s.st_ctime_ns%10**9,s.st_size,s.st_mtime_ns//10**9,s.st_mtime_ns%10**9)))
with tempfile.TemporaryDirectory(dir=WORK,prefix='local-archive-receipt-') as d:
 p=pathlib.Path(d);src=p/'selected.zip';replacement=p/'replacement.zip'
 def archive(path,data):
  with zipfile.ZipFile(path,'w') as z:z.writestr('proof.txt',data)
 archive(src,b'displayed');old=stamp(src);archive(replacement,b'unrelated replacement');src.rename(p/'old-held.zip');replacement.replace(src);current=stamp(src);assert old!=current
 uri='archive:/'+urllib.parse.quote(str(src),safe='')+'!/'
 def run(dest,receipt=None):
  dest.mkdir();args=[CORE,"--core",'archive-extract-here',uri,dest,'keep']
  if receipt is not None:args.append(receipt)
  return subprocess.run(args,capture_output=True,timeout=15)
 legacy=p/'legacy';assert run(legacy).returncode==0 and (legacy/'proof.txt').read_bytes()==b'unrelated replacement'
 stale=p/'stale';r=run(stale,old);assert r.returncode!=0 and b'changed' in r.stderr and not list(stale.iterdir())
 fresh=p/'current';assert run(fresh,current).returncode==0 and (fresh/'proof.txt').read_bytes()==b'unrelated replacement'
 assert (p/'old-held.zip').exists() and src.exists()
 # Exact current stamp retains regular symlink source semantics.
 link=p/'alias.zip';link.symlink_to(src);assert stamp(link)==current
 print('LOCAL_ARCHIVE_RECEIPT_CORE_PASS path-only replacement admitted; stale receipt refuses before publication; current receipt exact bytes; sources retained')

if os.environ.get('MYFM_TEST_LOCAL_ARCHIVE_UI')=='1':
 GUI=pathlib.Path(os.environ.get('MYFM_GUI',ROOT/'build/qa/myfm'))
 with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='local-archive-ui-') as d:
  p=pathlib.Path(d);fixture=p/'fixture';fixture.mkdir();archive(fixture/'selected.zip',b'old');archive(fixture/'replacement.zip',b'fresh exact bytes')
  home=p/'home';home.mkdir();runtime=p/'runtime';runtime.mkdir(mode=0o700)
  env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),XDG_STATE_HOME=str(p/'state'),XDG_RUNTIME_DIR=str(runtime),QT_QPA_PLATFORM='offscreen',MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_LOCAL_ARCHIVE_RECEIPT_FIXTURE=str(fixture),DBUS_SESSION_BUS_ADDRESS='unix:path='+str(runtime/'no-bus'),DBUS_SYSTEM_BUS_ADDRESS='unix:path='+str(runtime/'no-system'))
  r=subprocess.run([GUI,fixture,'--local-archive-receipt-ui-test'],env=env,capture_output=True,text=True,timeout=25)
  assert r.returncode==0 and 'LOCAL_ARCHIVE_RECEIPT_UI_PASS' in r.stderr,(r.returncode,r.stderr)
  assert (fixture/'proof.txt').read_bytes()==b'fresh exact bytes' and (fixture/'held.zip').exists() and (fixture/'selected.zip').exists()
  print('LOCAL_ARCHIVE_RECEIPT_UI_PASS actual context action rejects replacement and admits fresh extraction')
