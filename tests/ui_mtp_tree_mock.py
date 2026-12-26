"""Actual Qt tree copy/upload and recursive delete confirmation, private mock.

Also check failed get-tree: caller destroys its private stage, never publishes
partial remote tree or sends a deletion. No real device is accessed.
"""
import json,pathlib,subprocess,tempfile
from ui_mtp_rw_mock import ROOT,prepare


def exercise(work,fail):
    fixture,audit,env=prepare(work,{"MYFM_MTP_TREE_UI_TEST":"1","MYFM_MTP_TREE_UI_FAIL":"1" if fail else "0","MYFM_MTP_STAGE_CLEANUP_AUDIT":"1"})
    upload=fixture/"upload-tree";upload.mkdir();(upload/"inside").mkdir();(upload/"empty").mkdir()
    (upload/"inside/local.txt").write_bytes(b"local tree data")
    (fixture/"upload-single.txt").write_bytes(b"single local file")
    result=subprocess.run([work/"build/myfm","mtp:/99/1","--mtp-tree-ui-test"],env=env,capture_output=True,text=True,timeout=55)
    marker="MYFM_MTP_TREE_UI_FAIL_OK" if fail else "MYFM_MTP_TREE_UI_OK"
    assert result.returncode==0 and marker in result.stderr,(fail,result.returncode,result.stdout,result.stderr)
    events=[json.loads(line) for line in audit.read_text().splitlines()]
    assert sum(e["op"]=="open" for e in events)==1,events
    def ok(op):return [e for e in events if e["op"]==op and e.get("result")=="ok"]
    assert not any(e["op"]=="unexpected-stateless" for e in events),events
    target=fixture/"download/RemoteTree"
    if fail:
        failures=[e for e in events if e["op"]=="get-tree" and e.get("result")=="failed"]
        assert len(failures)==1 and failures[0]["object"]==60,events
        assert not target.exists(),"partial destination published"
        stage=pathlib.Path(failures[0]["stage"]);assert not stage.parent.exists(),"private stage was not cleaned"
        helpers=[e for e in events if e["op"]=="stage-cleanup-helper"]
        assert len(helpers)==1 and pathlib.Path(helpers[0]["path"])==stage.parent,helpers
        alpha=fixture/"download/alpha.txt"
        if alpha.exists():assert alpha.read_bytes()==b"alpha"
        assert not any(e["op"] in ("put-tree","put","delete-tree","delete") for e in events),events
        print("MTP_TREE_NATIVE_UI_FAILED_COPY_NO_PUBLICATION_PRIVATE_STAGE_CLEANED",flush=True)
        return
    assert not any(e["op"]=="stage-cleanup-helper" for e in events),"empty published tree spawned recursive cleanup"
    assert len(ok("get-tree"))==1 and ok("get-tree")[0]["object"]==60,events
    assert ok("get-tree")[0]["counts"]=={"files":2,"folders":3,"bytes":13,"unknownSizes":0,"sourceUnknownSizes":0},events
    assert (target/"nested/child.txt").read_bytes()==b"tree-child"
    assert (target/"top.txt").read_bytes()==b"top"
    assert (target/"EmptyInside").is_dir() and not list((target/"EmptyInside").iterdir())
    assert (fixture/"download/alpha.txt").read_bytes()==b"alpha"
    assert len(ok("get"))==1 and ok("get")[0]["object"]==41,events
    assert len(ok("put-tree"))==1 and ok("put-tree")[0]["name"]=="upload-tree",events
    assert ok("put-tree")[0]["counts"]=={"files":1,"folders":3,"bytes":len(b"local tree data"),"unknownSizes":0},events
    assert len(ok("put"))==1 and ok("put")[0]["name"]=="upload-single.txt",events
    assert (upload/"inside/local.txt").read_bytes()==b"local tree data" and (upload/"empty").is_dir()
    assert (fixture/"upload-single.txt").read_bytes()==b"single local file"
    plans=ok("plan-delete-tree");cancels=ok("cancel-tree-plan");deletes=ok("delete-tree")
    assert len(plans)==2 and all(e["object"]==60 for e in plans),events
    assert len(cancels)==1 and cancels[0]["ticket"]==plans[0]["issued"],events
    assert len(deletes)==1 and deletes[0]["ticket"]==plans[1]["issued"] and deletes[0]["confirm"] is True,events
    assert plans[0]["issued"]!=plans[1]["issued"],events
    assert events.index(plans[0])<events.index(cancels[0])<events.index(plans[1])<events.index(deletes[0]),events
    assert len(ok("delete"))==1 and ok("delete")[0]["object"]==41,events
    assert events.index(ok("delete")[0])>events.index(deletes[0]),events
    assert not any(e["op"] in ("delete","delete-tree") for e in events[:events.index(cancels[0])]),events
    assert not any(e["op"] in ("put","put-tree","delete","delete-tree") and e.get("result")!="ok" for e in events),events
    assert not list((fixture/"download").glob(".myfm-mtp-*")),"private staging left behind"
    print("MTP_TREE_NATIVE_UI_MIXED_COPY_UPLOAD_FOLDER_CUT_REFUSED_CANCEL_AND_CONFIRMED_DELETE",flush=True)

if __name__=="__main__":
    (ROOT/".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-tree-ui-") as directory:
        work=pathlib.Path(directory)
        exercise(work/"normal",False)
        exercise(work/"failed-copy",True)
