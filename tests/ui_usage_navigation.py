import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='usage-nav-') as d:
 p=pathlib.Path(d);folder=p/'owned';folder.mkdir();(folder/'child').mkdir();(folder/'sibling').mkdir();(folder/'child'/'child-file.txt').write_text('child');(folder/'sibling'/'sibling-file.txt').write_text('sibling')
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 r=subprocess.run([root/'build/qa/myfm',folder,'--usage-navigation-test'],env=env,capture_output=True,text=True,timeout=15)
 assert r.returncode==0,(r.returncode,r.stderr)
 assert 'USAGE_NAV PASS' in r.stderr,r.stderr
 a=p/'context-a';b=p/'context-b';a.mkdir();b.mkdir();(a/'owned-old.txt').write_text('old fixture');(b/'owned-new.txt').write_text('new fixture')
 r=subprocess.run([root/'build/qa/myfm','--usage',a,b,'--usage-context-scope-test'],env=env,capture_output=True,text=True,timeout=13)
 assert r.returncode==0 and 'USAGE_CONTEXT PASS' in r.stderr,(r.returncode,r.stderr)
 assert (a/'owned-old.txt').read_text()=='old fixture' and (b/'owned-new.txt').read_text()=='new fixture'
 print('Native usage tabs: normal navigation, shared worker, pause/resume, scratch chooser and stale context guard passed')
