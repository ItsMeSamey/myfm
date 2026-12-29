"""Archive address completion across reorder/close and unavailable tab recovery."""
from qa_bundle import install_gui
import os,pathlib,subprocess,tempfile,zipfile,shutil
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm')).resolve()
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/qa/myfm')).resolve()
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='tab-identity-') as tmp:
 p=pathlib.Path(tmp);fixture=p/'fixture';fixture.mkdir();(fixture/'other').mkdir();(p/'home').mkdir()
 with zipfile.ZipFile(fixture/'outer.zip','w') as archive:
  archive.writestr('folder/file.txt','fixture');archive.writestr('second/file.txt','fixture')
 bin=p/'bin';bin.mkdir();application=bin/'myfm';install_gui(gui,application,mock=p/"lib/myfm/myfm-core")
 lib=p/'lib'/'myfm';lib.mkdir(parents=True);helper=lib/'myfm-core'
 helper.write_text('#!/usr/bin/python3\nimport os,sys,time\nassert sys.argv[1]=="--core";sys.argv.pop(1)\nif sys.argv[1]=="archive-locate":time.sleep(.4)\nos.execv('+repr(str(core))+',['+repr(str(core))+',"--core",*sys.argv[1:]])\n');helper.chmod(0o700)
 env=dict(os.environ,QT_QPA_PLATFORM='offscreen',HOME=str(p/'home'),XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 r=subprocess.run([application,fixture,'--tab-identity-test'],env=env,capture_output=True,text=True,timeout=45)
 assert r.returncode==0 and 'TAB_IDENTITY PASS' in r.stderr and r.stderr.splitlines().count('ARCHIVE_DRAG_TAB_OWNER PASS exact prepared owner survives earlier/later background close, active source close cancels')==1,(r.returncode,r.stderr,r.stdout)
 print(r.stderr,end='')
