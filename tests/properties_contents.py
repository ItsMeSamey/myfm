"""Real native Properties summary and close cancellation; synthetic files only.

The actual packaged GUI/core handle normal scan. A separate scripted scalar
worker exercises immediate unsubscribe while the dialog is still calculating.
Physical MTP discovery/open is refused in both private fixture instances.
"""
from qa_bundle import install_gui
import json
import os
import pathlib
import shutil
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
GUI = pathlib.Path(os.environ.get("MYFM_GUI", ROOT / "build/qa/myfm")).resolve()
CORE = pathlib.Path(os.environ.get("MYFM_CORE", ROOT / "target/qa/myfm")).resolve()
WRAPPER = r'''
import json, os, sys
assert sys.argv[1]=="--core";args = sys.argv[2:]
if args == ["mtp-detect"]:
    print("[]")
    sys.exit(0)
if args and (args[0].startswith("mtp-") or (args[0]=="scan" and len(args)>1 and args[1].startswith("mtp:/"))):
    sys.exit(1)
if args == ["usage-session"] and os.environ.get("MYFM_PROPERTIES_CANCEL_TEST") == "1":
    log = os.environ["MYFM_PROPERTIES_WIRE_LOG"]
    for line in sys.stdin:
        req = json.loads(line)
        with open(log, "a") as out:
            out.write(json.dumps(req)+"\n")
        if req["op"] == "subscribe":
            assert req["summary_only"] is True and req["cross_mounts"] is True
            identity = dict(id=req["id"], request=req["request"], epoch=1, version=1)
            print(json.dumps(dict(identity,type="begin",path=req["path"])),flush=True)
            print(json.dumps(dict(identity,type="summary",status="scanning",message=None,
                                  allocated="4096",apparent="123",items=1,errors=0)),flush=True)
    sys.exit(0)
real = os.environ["MYFM_PROPERTIES_REAL_CORE"]
os.execv(real, [real,"--core", *args])
'''


def run(work, cancel):
    work.mkdir(mode=0o700)
    for name in ("home","runtime","config","state","data","cache","build",".tmp"):
        (work/name).mkdir(mode=0o700)
    (work/"target/release").mkdir(parents=True)
    install_gui(GUI,work/"build/myfm")
    shim=work/"target/release/myfm-core"
    shim.write_text("#!/usr/bin/python3\n"+WRAPPER); shim.chmod(0o700)
    fixture=work/"fixture";fixture.mkdir()
    scan=fixture/"Scan";scan.mkdir()
    nested=scan/"nested";nested.mkdir()
    regular=scan/"regular";regular.write_bytes(b"abc")
    same=nested/"same";os.link(regular,same)
    payload=nested/"payload";payload.write_bytes(b"payload")
    alias=scan/"alias";alias.symlink_to(scan,target_is_directory=True)
    (fixture/"ScanLink").symlink_to(scan,target_is_directory=True)
    unreadable=fixture/"Unreadable";unreadable.mkdir()
    (unreadable/"hidden-by-permission").write_bytes(b"not visible")
    check_permissions=os.geteuid()!=0 and not cancel
    if check_permissions:unreadable.chmod(0)
    seen=set();apparent=allocated=0
    entries=[nested,regular,same,payload,alias]
    for path in entries:
        st=path.lstat();key=(st.st_dev,st.st_ino)
        if key in seen:continue
        seen.add(key);apparent+=st.st_size;allocated+=st.st_blocks*512
    log=work/"wire.jsonl"
    env=dict(os.environ,HOME=str(work/"home"),XDG_RUNTIME_DIR=str(work/"runtime"),
             XDG_CONFIG_HOME=str(work/"config"),XDG_STATE_HOME=str(work/"state"),
             XDG_DATA_HOME=str(work/"data"),XDG_CACHE_HOME=str(work/"cache"),
             QT_QPA_PLATFORM="offscreen",MYFM_TEST_TRASH_HOME_ONLY="1",
             MYFM_PROPERTIES_REAL_CORE=str(CORE),MYFM_PROPERTIES_WIRE_LOG=str(log),
             MYFM_PROPERTIES_CANCEL_TEST=str(int(cancel)),MYFM_PROPERTIES_UNREADABLE=str(int(check_permissions)),
             MYFM_PROPERTIES_APPARENT=str(apparent),MYFM_PROPERTIES_ALLOCATED=str(allocated),
             MYFM_PROPERTIES_ITEMS=str(len(entries)))
    for k in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","DBUS_SESSION_BUS_ADDRESS","QT_QPA_PLATFORMTHEME","QT_STYLE_OVERRIDE"):
        env.pop(k,None)
    try:
        r=subprocess.run([work/"build/myfm",fixture,"--properties-contents-test"],env=env,capture_output=True,text=True,timeout=15)
        assert r.returncode==0 and "PROPERTIES_CONTENTS" in r.stderr,(cancel,r.returncode,r.stderr)
        if cancel:
            events=[json.loads(line) for line in log.read_text().splitlines()]
            starts=[e for e in events if e["op"]=="subscribe"]
            stops=[e for e in events if e["op"]=="unsubscribe"]
            assert len(starts)==len(stops)==1,events
            st=scan.stat();first,last=starts[0],stops[0]
            assert first["expected_dev"]==str(st.st_dev) and first["expected_ino"]==str(st.st_ino)
            assert (first["id"],first["request"])==(last["id"],last["request"]),events
        print(r.stderr.strip())
    finally:
        if check_permissions:unreadable.chmod(0o700)


if __name__=="__main__":
    (ROOT/".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="properties-contents-") as directory:
        work=pathlib.Path(directory)
        run(work/"real",False)
        run(work/"cancel",True)
