"""Actual confirm dialogs on disposable Trash, with same-path replacements and a late arrival."""
import os,pathlib,subprocess,tempfile,urllib.parse
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='trash-delete-ui-') as d:
 p=pathlib.Path(d);files=p/'data/Trash/files';info=p/'data/Trash/info';files.mkdir(parents=True);info.mkdir();home=p/'home';home.mkdir()
 for name in ('alpha.txt','beta.txt'):
  (files/name).write_text(name);(info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(p/name))+'\nDeletionDate=2026-12-24T00:00:00\n')
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(p/'data'),XDG_CONFIG_HOME=str(p/'config'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 r=subprocess.run([gui,'trash:/','--trash-delete-identity-test'],env=env,capture_output=True,text=True,timeout=20)
 assert r.returncode==0 and 'TRASH_DELETE_IDENTITY_UI PASS' in r.stderr,(r.returncode,r.stderr)
 assert (files/'held-alpha').read_text()=='alpha.txt' and (files/'late.txt').read_text()=='late' and not (files/'alpha.txt').exists() and not (files/'beta.txt').exists()
 assert not (info/'alpha.txt.trashinfo').exists() and not (info/'beta.txt.trashinfo').exists() and (info/'late.txt.trashinfo').exists()
 print('Actual Trash confirmation refuses stale selection and Empty Trash retains late arrivals')
