"""Latest directory parse survives preference changes; pending source stays read-only."""
import os,pathlib,subprocess,tempfile,shutil,sys
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='model-pref-') as d:
 p=pathlib.Path(d);env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 r=subprocess.run([root/'build/myfm','--model-pref-race-test'],env=env,capture_output=True,text=True,timeout=8);assert r.returncode==0 and 'MODEL_PREF PASS' in r.stderr and 'MODEL_CANCEL PASS' in r.stderr,(r.returncode,r.stderr)
 (p/'build').mkdir();(p/'target/release').mkdir(parents=True);(p/'.tmp').mkdir();shutil.copy2(root/'build/myfm',p/'build/myfm')
 old=p/'old';old.mkdir();(old/'keep.txt').write_text('owned fixture retained');new=p/'new';new.mkdir();(new/'next.txt').touch()
 core=p/'target/release/myfm-core';core.write_text('#!'+sys.executable+'\n'+f'import os,sys,time\nreal={str(root/"target/release/myfm-core")!r}\nif sys.argv[1:]==["scan",{str(new)!r}]:time.sleep(.65)\nos.execv(real,[real,*sys.argv[1:]])\n');core.chmod(0o700)
 r=subprocess.run([p/'build/myfm',old,new,'--pending-navigation-test'],env=env,capture_output=True,text=True,timeout=8);assert r.returncode==0 and 'PENDING_NAV PASS' in r.stderr,(r.returncode,r.stderr)
 assert (old/'keep.txt').read_text()=='owned fixture retained'
 (old/'same.txt').write_text('old owned identity');(new/'same.txt').write_text('new owned identity')
 r=subprocess.run([p/'build/myfm',old,new,'--pending-rename-test'],env=env,capture_output=True,text=True,timeout=8);assert r.returncode==0 and 'PENDING_RENAME PASS' in r.stderr,(r.returncode,r.stderr)
 assert (old/'same.txt').read_text()=='old owned identity'
 assert (new/'renamed.txt').read_text()=='new owned identity'
print('Async source preference reconciliation and actual stale-navigation Delete refusal passed')
