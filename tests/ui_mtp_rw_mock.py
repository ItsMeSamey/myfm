"""Actual Qt MTP read/write UI regression with strictly synthetic worker.

A copy of the exact package GUI is placed beside a fake worker. Any MTP
command is intercepted; ordinary local commands use the exact real core.
The two modes distinguish a valid cut publication receipt from a copied
file whose receipt does not authorize remote deletion.
"""
from qa_bundle import install_gui
import json, os, pathlib, shutil, subprocess, sys, tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
GUI = pathlib.Path(os.environ.get("MYFM_GUI", ROOT / "build/qa/myfm")).resolve()
CORE = pathlib.Path(os.environ.get("MYFM_CORE", ROOT / "target/qa/myfm")).resolve()
WORKER = ROOT / "tests/fixtures/mtp_rw_ui_worker.py"


def prepare(work, extra_env=None):
    work.mkdir(mode=0o700)
    (work / "build").mkdir(); (work / "target/release").mkdir(parents=True); (work / ".tmp").mkdir()
    for name in ("home","config","state","data","cache","runtime"):
        (work / name).mkdir(mode=0o700)
    install_gui(GUI,work / "build/myfm")
    fake = work / "target/release/myfm-core"
    fake.write_text("#!" + sys.executable + "\n" + WORKER.read_text()); fake.chmod(0o700)
    fixture=work / "fixture"; fixture.mkdir(); (fixture / "download").mkdir()
    audit=work / "events.jsonl"
    env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get("MYFM_TEST_PLATFORM","offscreen"),
             HOME=str(work/"home"), XDG_CONFIG_HOME=str(work/"config"), XDG_STATE_HOME=str(work/"state"),
             XDG_DATA_HOME=str(work/"data"), XDG_CACHE_HOME=str(work/"cache"),
             MYFM_TEST_TRASH_HOME_ONLY="1", MYFM_MTP_RW_TEST_DIR=str(fixture),
             MYFM_MTP_RW_AUDIT=str(audit), MYFM_MTP_RW_REAL_CORE=str(CORE),
             MYFM_MTP_RW_TEST_BAD_RECEIPT="0", MYFM_MTP_TREE_UI_TEST="0", MYFM_MTP_TREE_UI_FAIL="0")
    env.update(extra_env or {})
    if env["QT_QPA_PLATFORM"] != "wayland":
        env["XDG_RUNTIME_DIR"]=str(work/"runtime")
        env["DBUS_SESSION_BUS_ADDRESS"]="unix:path="+str(work/"runtime/no-bus")
        for key in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","XAUTHORITY"):
            env.pop(key,None)
    return fixture,audit,env


def test(work,bad):
    fixture,audit,env=prepare(work,{"MYFM_MTP_RW_TEST_BAD_RECEIPT":"1" if bad else "0"})
    (fixture / "upload-a.txt").write_bytes(b"local upload A")
    (fixture / "upload-b.txt").write_bytes(b"local upload B")
    result=subprocess.run([work/"build/myfm","mtp:/99/1","--mtp-rw-ui-test"],env=env,capture_output=True,text=True,timeout=45)
    assert result.returncode==0 and "MYFM_MTP_RW_UI_OK" in result.stderr,(bad,result.returncode,result.stdout,result.stderr)
    events=[json.loads(line) for line in audit.read_text().splitlines()]
    assert sum(e["op"]=="open" for e in events)==1,events
    def successful(op):return [e for e in events if e["op"]==op and e.get("result")=="ok"]
    assert [(pathlib.Path(e["path"]).name) for e in successful("put")]==["upload-a.txt","upload-b.txt"],events
    assert [e["path"] for e in successful("mkdir")]==["Created"],events
    assert len(successful("rename"))==1 and successful("rename")[0]["old_name"]=="upload-a.txt" and successful("rename")[0]["path"]=="renamed.txt",events
    expected={"Empty","renamed.txt"} | (set() if bad else {"move.txt"})
    deletes=successful("delete")+successful("delete-tree");assert {e["name"] for e in deletes}==expected and len(deletes)==len(expected),events
    assert [e["name"] for e in successful("delete-tree")]==["Empty"],events
    downloads=successful("get");assert {e["object"] for e in downloads}=={41,42} and len(downloads)==2,events
    if not bad:
        get_i=next(i for i,e in enumerate(events) if e["op"]=="get" and e.get("object")==42)
        del_i=next(i for i,e in enumerate(events) if e["op"]=="delete" and e.get("object")==42)
        assert get_i<del_i,events
    else:
        assert not any(e["op"]=="delete" and e.get("object")==42 for e in events),events
    # No tentative/read-only, unsupported MTP-to-MTP or local-cut upload
    # was even sent to the fake worker; these actions are hidden by UI admission.
    assert not any(e["op"] in ("put","mkdir","rename","delete","put-tree","delete-tree") and e.get("result")!="ok" for e in events),events
    assert not any(e["op"] in ("put","mkdir","rename","delete","put-tree","delete-tree") and str(e.get("uri","")).startswith("mtp:/99/1/5") for e in events),events
    assert not any(e["op"]=="unexpected-stateless" for e in events),events
    assert (fixture/"download/alpha.txt").read_bytes()==b"alpha"
    assert (fixture/"download/move.txt").read_bytes()==b"move"
    assert (fixture/"upload-a.txt").read_bytes()==b"local upload A"
    assert (fixture/"upload-b.txt").read_bytes()==b"local upload B"
    print("MTP_RW_NATIVE_UI_BAD_RECEIPT_SOURCE_RETAINED" if bad else "MTP_RW_NATIVE_UI_COPY_CUT_PASTE_MKDIR_RENAME_DELETE_READONLY",flush=True)


def stage_substitution(work, change):
    fixture,audit,env=prepare(work, {"MYFM_MTP_REGULAR_STAGE_CHANGE":change})
    result=subprocess.run([work/"build/myfm","mtp:/99/1","--mtp-rw-ui-test"],env=env,timeout=35,capture_output=True)
    assert result.returncode==0,(result.returncode,result.stdout,result.stderr)
    events=[json.loads(line) for line in audit.read_text().splitlines()]
    matches=[event for event in events if event.get("result")=="stage-substitution"]
    assert len(matches)==1 and matches[0]["op"]=="get",events
    original=pathlib.Path(matches[0]["original"]);stage=pathlib.Path(matches[0]["stage"])
    assert original.is_relative_to(fixture) and stage.is_relative_to(fixture)
    assert original.read_bytes()==b"alpha" and stage.read_bytes()==b"foreign"
    assert not (fixture/"download/alpha.txt").exists()
    assert not any(event.get("op")=="delete" for event in events),events
    print("MTP_REGULAR_QT_STAGE_RETAINED",change,flush=True)


if __name__=="__main__":
    (ROOT/".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-rw-ui-") as directory:
        work=pathlib.Path(directory)
        test(work/"normal",False)
        test(work/"bad-receipt",True)
        for change in ("payload","root"): stage_substitution(work/("stage-"+change),change)
