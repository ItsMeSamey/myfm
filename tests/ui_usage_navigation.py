import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='usage-nav-') as d:
 p=pathlib.Path(d);folder=p/'owned';folder.mkdir();(folder/'child').mkdir();(folder/'sibling').mkdir();(folder/'child'/'child-file.txt').write_text('child');(folder/'sibling'/'sibling-file.txt').write_text('sibling')
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 r=subprocess.run([root/'build/myfm',folder,'--usage-navigation-test'],env=env,capture_output=True,text=True,timeout=15)
 assert r.returncode==0,(r.returncode,r.stderr)
 assert 'USAGE_NAV PASS' in r.stderr,r.stderr
 print('Native usage tabs: normal navigation, one shared worker, pause/resume and scratch chooser passed')
