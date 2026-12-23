"""Real Qt double clicks must not restore disposable trash objects."""
import os,pathlib,subprocess,tempfile,urllib.parse
root=pathlib.Path(__file__).resolve().parents[1]
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='trash-activate-') as d:
 p=pathlib.Path(d);home=p/'home';home.mkdir()
 trash=p/'data/Trash';files=trash/'files';info=trash/'info'
 files.mkdir(parents=True);info.mkdir()
 originals=p/'original';originals.mkdir()
 (files/'trashed.txt').write_text('kept in trash')
 (files/'trashed-dir').mkdir();(files/'trashed-dir'/'child.txt').write_text('retained folder contents')
 for name in ('trashed.txt','trashed-dir'):
  (info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(originals/name))+'\nDeletionDate=2026-12-23T09:00:00\n')
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(p/'data'),XDG_CONFIG_HOME=str(p/'config'),
          XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',
          QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 result=subprocess.run([root/'build/myfm','trash:/','--trash-activation-test'],env=env,capture_output=True,text=True,timeout=15)
 assert result.returncode==0,(result.returncode,result.stderr)
 assert 'TRASH_ACTIVATION PASS' in result.stderr
 assert not list(originals.iterdir())
 assert (files/'trashed.txt').read_text()=='kept in trash'
 assert (files/'trashed-dir'/'child.txt').read_text()=='retained folder contents'
 assert sorted(x.name for x in info.iterdir())==['trashed-dir.trashinfo','trashed.txt.trashinfo']
 print('Read-only Trash activation preserved original absence and both entries')
