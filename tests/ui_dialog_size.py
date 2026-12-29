"""Actual Qt custom dialogs fit their parent, not a hard-coded output."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='dialog-size-') as d:
 p=pathlib.Path(d);folder=p/('long-'+'x'*180);folder.mkdir();(folder/'first.txt').touch();(folder/'second.txt').touch()
 env=dict(os.environ,QT_QPA_PLATFORM='offscreen',XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 r=subprocess.run([root/'build/qa/myfm',folder,'--dialog-size-test'],env=env,capture_output=True,text=True,timeout=12)
 assert r.returncode==0,(r.returncode,r.stderr)
 assert 'DIALOG_SIZE searchDialog' in r.stderr and 'DIALOG_SIZE bulkRenameDialog' in r.stderr,r.stderr
 print('\n'.join(line for line in r.stderr.splitlines() if line.startswith('DIALOG_SIZE')))
