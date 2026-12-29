"""Native secondary dialog layout/validation, isolated paths and no mutations."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='secondary-dialog-') as d:
 p=pathlib.Path(d);(p/'owned.zip').write_bytes(b'keep exactly');home=p/'home';home.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(p/'data'),XDG_CONFIG_HOME=str(p/'config'),XDG_CACHE_HOME=str(p/'cache'),QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 r=subprocess.run([gui,'--secondary-dialog-test',p],env=env,capture_output=True,text=True,timeout=15)
 assert r.returncode==0 and 'SECONDARY_DIALOGS PASS' in r.stderr,(r.returncode,r.stderr)
 assert (p/'owned.zip').read_bytes()==b'keep exactly' and not (p/'valid.tar.xz').exists() and not (p/'member.custom').exists()
 print('Native secondary dialogs: correct format, destinations, no overwrite, cancel default and compact details')
