"""Actual Qt Cut/Copy/Paste actions through disposable Trash and navigation."""
import os,pathlib,subprocess,tempfile,urllib.parse
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-trash-clipboard-') as d:
 p=pathlib.Path(d);files=p/'data/Trash/files';info=p/'data/Trash/info';files.mkdir(parents=True);info.mkdir()
 original=p/'original';original.mkdir();dst=p/'destination';dst.mkdir();home=p/'home';home.mkdir()
 (files/'stored-a.1').write_text('alpha');(files/'b.txt').write_text('beta')
 (files/'folder').mkdir();(files/'folder'/'nested.txt').write_text('nested')
 for name,orig in [('stored-a.1','a.txt'),('b.txt','b.txt'),('folder','folder')]:
  (info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/orig))+'\nDeletionDate=2026-12-24T00:00:00\n')
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(p/'data'),XDG_CONFIG_HOME=str(p/'config'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 r=subprocess.run([gui,'trash:/','--trash-clipboard-test',dst],env=env,capture_output=True,text=True,timeout=35)
 assert r.returncode==0 and 'TRASH_CLIPBOARD PASS' in r.stderr,(r.returncode,r.stderr)
 assert (dst/'a.txt').read_text()=='alpha' and (dst/'nested.txt').read_text()=='nested' and (dst/'b.txt').read_text()=='beta'
 assert (files/'stored-a.1').read_text()=='alpha' and (info/'stored-a.1.trashinfo').exists()
 assert (files/'folder').exists() and not (files/'folder/nested.txt').exists() and (info/'folder.trashinfo').exists()
 assert not (files/'b.txt').exists() and not (info/'b.txt.trashinfo').exists() and not list(original.iterdir())
print('Native Trash clipboard multi-copy, nested cut, root cut, source metadata and navigation passed')
