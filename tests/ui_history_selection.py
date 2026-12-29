"""Actual Back/Forward selection and grid wheel ownership in one private fixture."""
from qa_bundle import install_gui
import os,pathlib,subprocess,tempfile,shutil
root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get("MYFM_GUI",root/"build/qa/myfm")).resolve()
core=pathlib.Path(os.environ.get("MYFM_CORE",root/"target/qa/myfm")).resolve()
(root/".tmp").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/".tmp",prefix="history-selection-") as directory:
    p=pathlib.Path(directory);fixture=p/"fixture";fixture.mkdir()
    # Keep the deliberately selected sibling beyond the initial viewport too.
    # The native fixture verifies actual nonzero scroll for each selection.
    for i in range(30):(fixture/f"000-prefix-{i:03d}").mkdir()
    for i in range(240):(fixture/f"folder-{i:03d}").mkdir()
    for i in range(120):(fixture/"folder-180"/f"leaf-{i:03d}.txt").touch()
    (p/"home").mkdir();(p/"bin").mkdir();(p/"lib/myfm").mkdir(parents=True)
    install_gui(gui,p/"bin/myfm",mock=p/"lib/myfm/myfm-core");shutil.copy2(core,p/"lib/myfm/myfm-core")
    env={**os.environ,"QT_QPA_PLATFORM":"offscreen","HOME":str(p/"home"),"XDG_CONFIG_HOME":str(p/"config"),
         "XDG_DATA_HOME":str(p/"data"),"XDG_CACHE_HOME":str(p/"cache"),"XDG_STATE_HOME":str(p/"state"),
         "MYFM_TEST_TRASH_HOME_ONLY":"1"}
    r=subprocess.run([p/"bin/myfm",fixture,"--history-selection-test"],env=env,capture_output=True,text=True,timeout=40)
    print(r.stderr,end="")
    assert r.returncode==0 and "BACK_HISTORY PASS" in r.stderr,(r.returncode,r.stdout,r.stderr)
    r=subprocess.run([p/"bin/myfm",fixture,"--grid-wheel-owner-test"],env=env,capture_output=True,text=True,timeout=25)
    print(r.stderr,end="")
    assert r.returncode==0 and "GRID_WHEEL_OWNER_PASS" in r.stderr,(r.returncode,r.stdout,r.stderr)
