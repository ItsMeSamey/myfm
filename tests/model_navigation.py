"""Latest directory parse survives preference changes; pending source stays read-only."""
from qa_bundle import install_gui
import os,pathlib,subprocess,tempfile,shutil,sys
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='model-pref-') as d:
 p=pathlib.Path(d);env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 r=subprocess.run([root/'build/qa/myfm','--model-pref-race-test'],env=env,capture_output=True,text=True,timeout=8);assert r.returncode==0 and 'MODEL_PREF PASS' in r.stderr and 'MODEL_CANCEL PASS' in r.stderr,(r.returncode,r.stderr)
 mime=p/'mime';mime.mkdir();r=subprocess.run([root/'build/qa/myfm','--model-mime-test'],env=dict(env,MYFM_MIME_TEST_DIR=str(mime)),capture_output=True,text=True,timeout=10);assert r.returncode==0 and 'MIME_CADENCE PASS' in r.stderr,(r.returncode,r.stderr)
 (p/'build').mkdir();(p/'target/release').mkdir(parents=True);(p/'.tmp').mkdir();install_gui(root/'build/qa/myfm',p/'build/myfm')
 old=p/'old';old.mkdir();(old/'keep.txt').write_text('owned fixture retained');new=p/'new';new.mkdir();(new/'next.txt').touch()
 a,b,c,d=(p/key for key in ('A','B','C','D'));missing=p/'missing'
 for folder,leaf in ((a,'a.txt'),(b,'b.txt'),(c,'c.txt'),(d,'d.txt')):
  folder.mkdir();(folder/leaf).write_text('owned '+leaf);(folder/'same.txt').write_text('owned same in '+folder.name)
 core=p/'target/release/myfm-core';core.write_text('#!'+sys.executable+'\n'+f'import os,sys,time\nreal={str(root/"target/qa/myfm")!r}\nassert sys.argv[1]=="--core";sys.argv.pop(1)\nif sys.argv[1:]==["scan",{str(a)!r}] and os.path.exists({str(p/"fail-back")!r}):\n open({str(p/"fail-back.seen")!r},"w").close();sys.exit(1)\nif len(sys.argv)==3 and sys.argv[1]=="scan" and sys.argv[2] in {list(map(str,(new,c,missing)))!r}:time.sleep(.65)\nos.execv(real,[real,"--core",*sys.argv[1:]])\n');core.chmod(0o700)
 env["MYFM_TEST_CORE"]=str(core) # refresh explicit owned mock admission after install_gui
 r=subprocess.run([p/'build/myfm',old,new,'--pending-navigation-test'],env=env,capture_output=True,text=True,timeout=8);assert r.returncode==0 and 'PENDING_NAV PASS' in r.stderr,(r.returncode,r.stderr)
 assert (old/'keep.txt').read_text()=='owned fixture retained'
 (old/'same.txt').write_text('old owned identity');(new/'same.txt').write_text('new owned identity')
 r=subprocess.run([p/'build/myfm',old,new,'--pending-rename-test'],env=env,capture_output=True,text=True,timeout=8);assert r.returncode==0 and 'PENDING_RENAME PASS' in r.stderr,(r.returncode,r.stderr)
 assert (old/'same.txt').read_text()=='old owned identity'
 assert (new/'renamed.txt').read_text()=='new owned identity'
 r=subprocess.run([p/'build/myfm',old,new,'--watcher-location-test'],env=env,capture_output=True,text=True,timeout=9);assert r.returncode==0 and 'WATCHER_LOCATION PASS' in r.stderr,(r.returncode,r.stderr)
 r=subprocess.run([p/'build/myfm',a,b,c,d,missing,'--pending-tab-history-test'],env=env,capture_output=True,text=True,timeout=22);assert r.returncode==0 and 'PENDING_TAB PASS' in r.stderr,(r.returncode,r.stderr)
print('Async model preferences, stale-navigation safety, inline rename, pending tab history and failure recovery passed')
