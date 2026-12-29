"""Actual Qt task controls with deterministic synthetic archive worker receipts."""
from qa_bundle import install_gui
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

root=pathlib.Path(__file__).resolve().parents[1]
gui=pathlib.Path(os.environ.get("MYFM_GUI",root/"build/qa/myfm")).resolve()
core=pathlib.Path(os.environ.get("MYFM_CORE",root/"target/qa/myfm")).resolve()
with tempfile.TemporaryDirectory(dir=root/".tmp",prefix="archive-cancel-") as tmp:
    p=pathlib.Path(tmp);work=p/"work";work.mkdir()
    (work/"build").mkdir();(work/"target/release").mkdir(parents=True);(work/".tmp").mkdir()
    install_gui(gui,work/"build/myfm")
    fixture=work/".tmp/fixture";fixture.mkdir();(fixture/"dest").mkdir();(fixture/"other").mkdir()
    fake=work/"target/release/myfm-core"
    fake.write_text("#!"+sys.executable+"\n"+r'''
import os,sys,pathlib,signal,json,time
assert sys.argv[1]=="--core";args=sys.argv[2:]
if not args or args[0]!="archive-transfer-paste":
    real=os.environ["MYFM_ARCHIVE_CANCEL_REAL_CORE"]
    os.execv(real,[real,"--core",*args])
root=pathlib.Path(os.environ["MYFM_ARCHIVE_CANCEL_FIXTURE"]).resolve()
mode=os.environ["MYFM_ARCHIVE_CANCEL_MODE"]
assert mode in ("clean","partial","late") and args==["archive-transfer-paste",str(root/"dest"),"fixture-item"]
def cancel(*_):
    if mode=="late":sys.exit(0)
    print("Archive copy cancelled after 1 confirmed item(s) published; completed copies retained" if mode=="partial" else "Archive operation cancelled",file=sys.stderr,flush=True)
    sys.exit(1)
signal.signal(signal.SIGTERM,cancel)
if mode=="partial":
    target=root/"dest/copied.txt"
    with target.open("xb") as f:f.write(b"retained published file")
    st=target.stat()
    print("changed "+json.dumps({"path":str(target),"recursive":True}),flush=True)
    identity=f"{st.st_dev}:{st.st_ino}:{st.st_ctime_ns//1000000000}:{st.st_ctime_ns%1000000000}:{st.st_size}:{st.st_mode}"
    print("undo-copy "+json.dumps({"from":str(target),"identity":identity}),flush=True)
    print("1 2",flush=True)
with (root/(mode+"-ready")).open("x") as marker:marker.write("SIGTERM handler ready")
while True:time.sleep(.1)
''')
    fake.chmod(0o700)
    home=p/"home";home.mkdir()
    env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(p/"config"),XDG_STATE_HOME=str(p/"state"),
             XDG_CACHE_HOME=str(p/"cache"),XDG_DATA_HOME=str(p/"data"),
             MYFM_ARCHIVE_CANCEL_FIXTURE=str(fixture),MYFM_ARCHIVE_CANCEL_REAL_CORE=str(core),
             MYFM_TEST_TRASH_HOME_ONLY="1",QT_QPA_PLATFORM=os.environ.get("MYFM_TEST_PLATFORM","offscreen"))
    r=subprocess.run([work/"build/myfm",fixture/"dest","--archive-copy-cancel-ui-test"],env=env,capture_output=True,text=True,timeout=35)
    assert r.returncode==0 and "ARCHIVE_COPY_CANCEL PASS" in r.stderr,(r.returncode,r.stderr)
    assert (fixture/"dest/copied.txt").read_bytes()==b"retained published file"
    print(r.stderr.strip().splitlines()[-1])
