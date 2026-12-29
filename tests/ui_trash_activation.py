"""Real Qt double clicks must not restore disposable trash objects."""
import os,pathlib,subprocess,tempfile,urllib.parse,datetime,struct,zlib
root=pathlib.Path(__file__).resolve().parents[1]
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='trash-activate-') as d:
 p=pathlib.Path(d);home=p/'home';home.mkdir()
 trash=p/'data/Trash';files=trash/'files';info=trash/'info'
 files.mkdir(parents=True);info.mkdir()
 originals=p/'original';originals.mkdir()
 (files/'trashed.txt').write_text('kept in trash')
 (files/'trashed-dir').mkdir();(files/'trashed-dir'/'child.txt').write_text('retained folder contents')
 deep=files/'trashed-dir'/'sub'/'deep';deep.mkdir(parents=True)
 (deep/'deep.txt').write_text('read-only deep content')
 for i in range(40):(deep/f'row-{i:02}.txt').write_text('owned row')
 outside=p/'outside';outside.mkdir();(outside/'secret.txt').write_text('must not be reached')
 (deep/'escape').symlink_to(outside,target_is_directory=True)
 def chunk(typ,data):return struct.pack('>I',len(data))+typ+data+struct.pack('>I',zlib.crc32(typ+data)&0xffffffff)
 png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>2I5B',2,2,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(b'\x00\xff\x00\x00\x00\xff\x00'*2))+chunk(b'IEND',b'')
 (files/'trashed.png').write_bytes(png)
 now=datetime.datetime.now()
 for name,date in [('trashed.txt',now),('trashed-dir',now-datetime.timedelta(days=1)),('trashed.png',datetime.datetime(2000,1,1))]:
  (info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(originals/name))+'\nDeletionDate='+date.strftime('%Y-%m-%dT%H:%M:%S')+'\n')
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(p/'data'),XDG_CONFIG_HOME=str(p/'config'),
          XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',
          QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 result=subprocess.run([root/'build/qa/myfm','trash:/','--trash-activation-test'],env=env,capture_output=True,text=True,timeout=28)
 assert result.returncode==0,(result.returncode,result.stderr)
 assert 'TRASH_ACTIVATION PASS' in result.stderr
 second=subprocess.run([root/'build/qa/myfm','trash:/','--trash-header-state-test'],env=env,capture_output=True,text=True,timeout=10)
 assert second.returncode==0 and 'TRASH_HEADER_PERSIST PASS' in second.stderr,(second.returncode,second.stderr)
 assert not list(originals.iterdir())
 assert (files/'trashed.txt').read_text()=='kept in trash'
 assert (files/'trashed-dir'/'child.txt').read_text()=='retained folder contents'
 assert (deep/'deep.txt').read_text()=='read-only deep content' and (deep/'escape').is_symlink()
 assert len(list(deep.glob('row-*.txt')))==40 and (outside/'secret.txt').read_text()=='must not be reached'
 assert (files/'trashed.png').read_bytes()==png
 assert sorted(x.name for x in info.iterdir())==['trashed-dir.trashinfo','trashed.png.trashinfo','trashed.txt.trashinfo']
 print('Read-only nested Trash grid, history/selection/preview, symlink refusal, invalidation and top-level columns passed')
