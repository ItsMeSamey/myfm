"""Cancel actual archive resolver/scan workers with a disposable delayed core."""
from qa_bundle import install_gui
import os,pathlib,subprocess,tempfile,zipfile,shutil
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/qa/myfm'))
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='read-worker-') as tmp:
 p=pathlib.Path(tmp);fixture=p/'fixture';fixture.mkdir();(fixture/'other').mkdir()
 with zipfile.ZipFile(fixture/'outer.zip','w') as archive:archive.writestr('folder/file.txt','fixture')
 # Run the real GUI in a disposable prefix containing a test-only core wrapper.
 # All unrelated operations exec the exact backend immediately.
 bin=p/'bin';bin.mkdir();application=bin/'myfm';install_gui(gui,application,mock=p/"lib/myfm/myfm-core")
 lib=p/'lib'/'myfm';lib.mkdir(parents=True);helper=lib/'myfm-core'
 helper.write_text('#!/usr/bin/python3\nimport os,sys,time\nassert sys.argv[1]=="--core";sys.argv.pop(1)\nif sys.argv[1]=="archive-locate" or (sys.argv[1]=="scan" and sys.argv[2].startswith("archive:/")):time.sleep(1.2)\nos.execv('+repr(str(core.resolve()))+',['+repr(str(core.resolve()))+',"--core",*sys.argv[1:]])\n')
 helper.chmod(0o700)
 env=dict(os.environ,QT_QPA_PLATFORM='offscreen',XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 for key in ['DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME']:env.pop(key,None)
 r=subprocess.run([application,fixture,'--read-worker-retire-test'],env=env,capture_output=True,text=True,timeout=15)
 assert r.returncode==0 and 'READ_WORKER_RETIRE' in r.stderr,(r.returncode,r.stderr)
 print('Archive resolver and scan: running/starting cancellation, asynchronous reap and latest local navigation PASS')
