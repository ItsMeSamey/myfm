"""Exact real Qt deferred virtual drop confirmation: Cancel/Copy/Move."""
import json,os,pathlib,subprocess,tempfile,urllib.parse,zipfile
ROOT=pathlib.Path(__file__).resolve().parents[1];CORE=pathlib.Path(os.environ.get('MYFM_CORE',ROOT/'target/qa/myfm'));GUI=pathlib.Path(os.environ.get('MYFM_GUI',ROOT/'build/qa/myfm'))
(ROOT/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='virtual-drop-ui-') as d:
 p=pathlib.Path(d);dest=p/'dest';dest.mkdir();swap=p/'swap';swap.mkdir();home=p/'home';home.mkdir();runtime=p/'runtime';runtime.mkdir(mode=0o700);data=p/'data';files=data/'Trash/files';info=data/'Trash/info';files.mkdir(parents=True);info.mkdir();original=p/'original';original.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),XDG_RUNTIME_DIR=str(runtime),QT_QPA_PLATFORM='offscreen',MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_VIRTUAL_DROP_FIXTURE=str(p),DBUS_SESSION_BUS_ADDRESS='unix:path='+str(runtime/'no-bus'),DBUS_SYSTEM_BUS_ADDRESS='unix:path='+str(runtime/'no-system'))
 arc=p/'archive.zip'
 with zipfile.ZipFile(arc,'w') as z:z.writestr('archive.txt',b'archive exact bytes')
 s=arc.stat();stamp=':'.join(map(str,(s.st_dev,s.st_ino,s.st_ctime_ns//10**9,s.st_ctime_ns%10**9,s.st_size,s.st_mtime_ns//10**9,s.st_mtime_ns%10**9)))
 (p/'archive.json').write_text(json.dumps([dict(uri='archive:/'+urllib.parse.quote(str(arc),safe='')+'!/archive.txt',kind='file',identity=stamp)]))
 stored=files/'owned';stored.write_bytes(b'Trash exact bytes');(info/'owned.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/'trash.txt'))+'\nDeletionDate=2026-12-28T00:00:00\n')
 item=json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env,timeout=5))[0]
 (p/'trash.json').write_bytes(subprocess.check_output([CORE,"--core",'trash-transfer-describe-checked',item['file'],item['identity'],'',item['identity'],item['info_identity']],env=env,timeout=5))
 q=subprocess.run([GUI,dest,'--virtual-drop-choice-ui-test'],env=env,capture_output=True,text=True,timeout=35)
 assert q.returncode==0 and 'VIRTUAL_DROP_CHOICE_UI_PASS' in q.stderr,(q.returncode,q.stderr)
 assert (dest/'archive.txt').read_bytes()==b'archive exact bytes' and (dest/'trash.txt').read_bytes()==b'Trash exact bytes'
 assert not stored.exists() and not (info/'owned.trashinfo').exists() and arc.exists() and not list(swap.iterdir()) and not list((p/'swap-retired').iterdir()) and not list(original.iterdir())
 print('VIRTUAL_DROP_CHOICE_UI_PASS Cancel/stale no worker, exact explicit Copy/Move, unrelated clipboard unchanged')
