"""Private delayed parent scan, tab departure/reentry and actual Up highlight."""
from qa_bundle import install_gui
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

root=Path(__file__).resolve().parents[1]
gui=Path(os.environ.get("MYFM_GUI",root/"build/qa/myfm")).resolve()
core=Path(os.environ.get("MYFM_CORE",root/"target/qa/myfm")).resolve()
assert os.environ.get("MYFM_PENDING_PARENT_SELECTION_TEST")=="1"
with tempfile.TemporaryDirectory(dir=root/".tmp",prefix="pending-parent-") as scratch:
    tmp=Path(scratch);fixture=tmp/".tmp/fixture";fixture.mkdir(parents=True)
    parent=fixture/"parent";child=parent/"child";child.mkdir(parents=True)
    other=fixture/"other";other.mkdir()
    (child/"leaf").write_text("owned child")
    (other/"child").write_text("unrelated row with same name")
    (parent/"unrelated").mkdir()
    (tmp/"build").mkdir();(tmp/"target/release").mkdir(parents=True)
    install_gui(gui,tmp/"build/myfm")
    wrapper=tmp/"target/release/myfm-core"
    wrapper.write_text("#!"+sys.executable+"\n"+f'''
import os, pathlib, sys, time
fixture=pathlib.Path({str(fixture)!r})
real={str(core)!r}
assert sys.argv[1]=="--core";sys.argv.pop(1)
if sys.argv[1:]==["scan",str(fixture/"parent")] and not (fixture/"parent-release").exists():
    try:
        (fixture/"parent-started").touch(exist_ok=False)
    except FileExistsError:
        (fixture/"parent-resumed").touch(exist_ok=True)
    deadline=time.monotonic()+12
    while not (fixture/"parent-release").exists():
        if time.monotonic()>deadline:sys.exit(70)
        time.sleep(.02)
os.execv(real,[real,"--core",*sys.argv[1:]])
''')
    wrapper.chmod(0o700)
    home=tmp/"home";home.mkdir();runtime=tmp/"runtime";runtime.mkdir(mode=0o700)
    env=dict(os.environ,QT_QPA_PLATFORM="offscreen",HOME=str(home),XDG_CONFIG_HOME=str(tmp/"config"),
             XDG_DATA_HOME=str(tmp/"data"),XDG_STATE_HOME=str(tmp/"state"),XDG_CACHE_HOME=str(tmp/"cache"),XDG_RUNTIME_DIR=str(runtime),
             DBUS_SESSION_BUS_ADDRESS="unix:path="+str(runtime/"no-bus"),DBUS_SYSTEM_BUS_ADDRESS="unix:path="+str(runtime/"no-system"),
             MYFM_TEST_TRASH_HOME_ONLY="1",MYFM_PENDING_PARENT_FIXTURE=str(fixture))
    result=subprocess.run([tmp/"build/myfm",child,"--pending-parent-selection-test"],env=env,capture_output=True,text=True,timeout=30)
    print(result.stderr,end="")
    assert result.returncode==0 and result.stderr.splitlines().count("PENDING_PARENT_SELECTION PASS delayed Up across tab switch restores exact previous child and Back/Forward")==1,(result.returncode,result.stderr)
    assert (fixture/"parent-started").is_file() and (fixture/"parent-resumed").is_file() and (fixture/"parent-release").is_file()
    assert (child/"leaf").read_text()=="owned child" and (other/"child").read_text()=="unrelated row with same name"
