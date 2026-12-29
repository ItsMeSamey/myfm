"""Actual Trash drag rectangle + selection, using disposable XDG trash only."""
import os,pathlib,subprocess,tempfile,urllib.parse
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-trash-band-') as d:
 p=pathlib.Path(d);files=p/'data/Trash/files';info=p/'data/Trash/info';files.mkdir(parents=True);info.mkdir()
 home=p/'home';home.mkdir();original=p/'original';original.mkdir()
 for name in ('alpha.txt','beta.txt','gamma.txt'):
  (files/name).write_text(name)
  (info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/name))+'\nDeletionDate=2026-12-24T00:00:00\n')
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(p/'data'),XDG_CONFIG_HOME=str(p/'config'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 r=subprocess.run([gui,'trash:/','--trash-band-test'],env=env,capture_output=True,text=True,timeout=15)
 assert r.returncode==0 and 'TRASH_BAND PASS' in r.stderr,(r.returncode,r.stderr)
 assert all((files/name).read_text()==name and (info/(name+'.trashinfo')).is_file() for name in ('alpha.txt','beta.txt','gamma.txt')) and not list(original.iterdir())
 print('Native Trash selection rectangle is visible, borderless and disappears on release/ungrab')
