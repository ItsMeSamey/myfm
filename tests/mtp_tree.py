"""FM26 actual persistent worker + synthetic recursive MTP device tests.

The FM25 mock is reused with test-only virtual deep trees, mutations and
native failure controls. No real USB device is discovered or opened.
"""
import json, os, pathlib, subprocess, tempfile, time, sys
from mtp_rw import ROOT, ENDPOINT, STORAGE, OWNED, RO, Worker, decode_rows, object_uri

NESTED = object_uri(14)
TOTAL = {"files":3,"folders":2,"bytes":22,"unknownSizes":0}


class TreeCase:
    serial = 0
    def __init__(self, work, library, mode="normal"):
        TreeCase.serial += 1
        self.control = work / f"tree-control-{TreeCase.serial}"
        self.release = work / f"tree-release-{TreeCase.serial}"
        self.w = Worker(work, library, mode, extra_env={
            "MYFM_MTP_TREE_CONTROL":str(self.control),
            "MYFM_MTP_TREE_RELEASE":str(self.release),
        })
    def __enter__(self):return self
    def __exit__(self,*exc):return self.w.__exit__(*exc)
    def marker(self,prefix):
        deadline=time.monotonic()+8
        while time.monotonic()<deadline:
            if any(line.startswith(prefix) for line in self.w.audit()):return
            assert self.w.proc.poll() is None,(prefix,self.w.audit())
            time.sleep(.01)
        raise AssertionError((prefix,self.w.audit()))
    def plan(self, handle=14, storage=STORAGE):
        uri=object_uri(handle,storage)
        ticket=self.w.pin(handle,storage)
        obj=json.loads(self.w.call("plan-delete-tree",uri,ticket=ticket))
        assert isinstance(obj["token"],str) and obj["token"].isdecimal() and int(obj["token"])>0
        return obj
    def stage(self,name):
        hidden=self.w.home/(".myfm-mtp-"+name);hidden.mkdir(mode=0o700)
        return hidden/"tree.part"


def counts(value):return {k:value[k] for k in TOTAL}
def deleted(log):return [int(line.rsplit(" ",1)[1]) for line in log if line.startswith("delete-committed ")]
def attempts(log):return [int(line.rsplit(" ",1)[1]) for line in log if line.startswith("delete-attempt ")]


def plans_and_delete(work, library):
    with TreeCase(work,library) as c:
        w=c.w; w.visit(); before=w.mutation_count()
        w.reject_without_mutating("plan-delete-tree",object_uri(43))
        p=c.plan();assert counts(p)==TOTAL,p
        assert w.mutation_count()==before
        w.reject_without_mutating("delete-tree",NESTED,ticket=p["token"],confirm=False)
        w.reject_without_mutating("delete-tree",object_uri(13),ticket=p["token"],confirm=True)
        w.reject_without_mutating("delete-tree",NESTED,ticket=str(int(p["token"])+1),confirm=True)
        w.call("cancel-tree-plan",NESTED,ticket=p["token"])
        w.reject_without_mutating("delete-tree",NESTED,ticket=p["token"],confirm=True)
        p=c.plan()
        # Device-root re-enumeration invalidates an outstanding tree plan.
        w.call("scan",ENDPOINT)
        w.reject_without_mutating("delete-tree",NESTED,ticket=p["token"],confirm=True)
        w.call("scan",STORAGE);w.owned();p=c.plan()
        # A second plan in this worker supersedes the first, not a hidden
        # authorization to delete either tree without the exact current token.
        empty=c.plan(13);assert counts(empty)=={"files":0,"folders":1,"bytes":0,"unknownSizes":0}
        w.reject_without_mutating("delete-tree",NESTED,ticket=p["token"],confirm=True)
        w.call("cancel-tree-plan",object_uri(13),ticket=empty["token"])
        p=c.plan();reply,progress=w.terminal(w.send("delete-tree",NESTED,ticket=p["token"],confirm=True,progress=True))
        assert counts(json.loads(reply))==TOTAL
        assert progress and all(total==5 for _,total in progress),progress
        log=w.audit();order=deleted(log)
        assert order==[54,53,51,15,14],order
        assert attempts(log)==order and not any(x.startswith("unsafe-nonempty-delete") for x in log),log
        rows=w.owned();assert "Nested" not in rows and rows["Existing.bin"][2]==43 and rows["Empty"][2]==13
        w.reject_without_mutating("delete-tree",NESTED,ticket=p["token"],confirm=True)
    # Plan tokens are worker-local even when a device reuses the same object IDs.
    with TreeCase(work,library) as c:
        c.w.visit();old=c.plan()["token"]
    with TreeCase(work,library) as c:
        c.w.visit();c.w.reject_without_mutating("delete-tree",NESTED,ticket=old,confirm=True)
        c.w.call("scan",ENDPOINT);c.w.call("scan",RO)
        c.w.reject_without_mutating("plan-delete-tree",object_uri(61,RO))
    print("MTP_TREE_PLAN_CONFIRM_CANCEL_REPLAY_READONLY_BOTTOM_UP_EXACT_COUNTS",flush=True)


def preflight_and_partial(work, library):
    with TreeCase(work,library) as c:
        w=c.w;w.visit();p=c.plan();c.control.write_text("replace51\n")
        error=w.call("delete-tree",NESTED,ticket=p["token"],confirm=True,status=1)
        assert b"no objects were deleted" in error or b"acknowledged 0 files and 0 folders" in error,error
        assert not attempts(w.audit()),w.audit()
    for mode in ("duplicate-tree","case-remote-tree","deep-tree"):
        with TreeCase(work,library,mode) as c:
            c.w.visit();c.w.reject_without_mutating("plan-delete-tree",NESTED)
            assert not attempts(c.w.audit()),c.w.audit()
    for mode,expected in (("fail-tree-delete-second",[54]),("late-tree-child",[54,53,51]),("late-folder-identity",[54,53,51])):
        with TreeCase(work,library,mode) as c:
            w=c.w;w.visit();p=c.plan()
            error=w.call("delete-tree",NESTED,ticket=p["token"],confirm=True,status=1)
            assert f"acknowledged {len(expected)} files and 0 folders".encode() in error,error
            log=w.audit();assert deleted(log)==expected,(mode,log)
            assert 14 not in attempts(log) and 15 not in attempts(log) and 90 not in attempts(log),log
            assert not any(x.startswith("unsafe-nonempty-delete") for x in log),log
            if mode=="fail-tree-delete-second":assert attempts(log)==[54,53],log
            if mode=="late-tree-child":assert "tree late-child 90" in log,log
            if mode=="late-folder-identity":assert "tree late-folder-identity 15" in log,log
    with TreeCase(work,library,"wait-tree-delete-second") as c:
        w=c.w;w.visit();p=c.plan();ident=w.send("delete-tree",NESTED,ticket=p["token"],confirm=True,progress=True)
        c.marker("tree delete-wait 53");w.proc.terminate();c.release.touch()
        error,_=w.terminal(ident,2);assert b"acknowledged 1 files and 0 folders" in error,error
        assert w.proc.wait(timeout=5)==0
        assert deleted(w.audit())==[54] and attempts(w.audit())==[54,53],w.audit()
    print("MTP_TREE_PREFLIGHT_DUPLICATE_DEPTH_CHANGED_CHILD_AND_PARTIAL_CANCEL_SAFE",flush=True)


def local_tree(path):
    path.mkdir(); (path/"sub").mkdir()
    (path/"top.bin").write_bytes(b"top-local")
    (path/"sub"/"deep.bin").write_bytes(b"nested-local")
    (path/".hidden").write_bytes(b"hidden")
    (path/"zero").touch()
    return {str(p.relative_to(path)):p.read_bytes() for p in path.rglob('*') if p.is_file()}


def upload_and_roundtrip(work, library):
    source=work/"UploadTree";expected=local_tree(source)
    with TreeCase(work,library) as c:
        w=c.w;w.visit()
        # Complete local preflight, not silently skipping symlinks, special
        # entries, invalid UTF-8 or casefold collisions before a root mkdir.
        for kind in ("symlink","fifo","casefold","invalid-utf8"):
            bad=work/("bad-"+kind);bad.mkdir();(bad/"regular").write_bytes(b"safe")
            if kind=="symlink":(bad/"linked").symlink_to(source/"top.bin")
            elif kind=="fifo":os.mkfifo(bad/"pipe",0o600)
            elif kind=="casefold":(bad/"A").touch();(bad/"a").touch()
            else:
                fd=os.open(os.fsencode(bad)+b"/invalid-\xff",os.O_CREAT|os.O_WRONLY,0o600);os.close(fd)
            w.owned();w.reject_without_mutating("put-tree",OWNED,path=str(bad))
        collision=work/"nested";collision.mkdir();(collision/"owned").write_bytes(b"collision")
        w.owned();w.reject_without_mutating("put-tree",OWNED,path=str(collision))
        w.call("scan",ENDPOINT);w.call("scan",RO)
        w.reject_without_mutating("put-tree",RO,path=str(source))
        w.call("scan",STORAGE);w.owned()
        reply,progress=w.terminal(w.send("put-tree",OWNED,path=str(source),progress=True))
        result=json.loads(reply);assert counts(result)=={"files":4,"folders":2,"bytes":sum(map(len,expected.values())),"unknownSizes":0},result
        assert progress and all(total==6 for _,total in progress),progress
        assert {str(p.relative_to(source)):p.read_bytes() for p in source.rglob('*') if p.is_file()}==expected
        w.reject_without_mutating("put-tree",OWNED,path=str(source)) # invalidated listing
        rows=w.owned();rid=rows["UploadTree"][2];ticket=w.pin(rid)
        dest=w.home/"roundtrip";stage=c.stage("roundtrip")
        reply,progress=w.terminal(w.send("get-tree",object_uri(rid),ticket=ticket,path=str(dest),stage=str(stage),progress=True))
        result=json.loads(reply);assert counts(result)=={"files":4,"folders":2,"bytes":sum(map(len,expected.values())),"unknownSizes":0},result
        assert result["sourceUnknownSizes"]==1,result # zero metadata is a placeholder
        assert dest.is_dir() and not stage.exists() and (dest/"sub").is_dir()
        assert {str(p.relative_to(dest)):p.read_bytes() for p in dest.rglob('*') if p.is_file()}==expected
        assert not attempts(w.audit()),w.audit()
    print("MTP_TREE_UPLOAD_ANCHORED_PREFLIGHT_NO_OVERWRITE_AND_COMPLETE_ROUNDTRIP",flush=True)


def partial_upload(work,library):
    source=work/"ChangingTree";expected=local_tree(source)
    with TreeCase(work,library,"wait-tree-mkdir") as c:
        w=c.w;w.visit();ident=w.send("put-tree",OWNED,path=str(source),progress=True)
        c.marker("tree mkdir-wait")
        # In-place same-length replacement is not a rename: parent directory
        # inode/mtime unchanged, file ctime/mtime identity changed.
        (source/"top.bin").write_bytes(b"new-local")
        c.release.touch();error,_=w.terminal(ident,1)
        assert b"acknowledged 1 files and 2 folders" in error and b"Local" in error,error
        assert not any(line.startswith("put-attempt") and line.endswith("top.bin") for line in w.audit()),w.audit()
        assert (source/"top.bin").read_bytes()==b"new-local" and (source/"sub/deep.bin").exists()
    with TreeCase(work,library,"late-tree-upload-collision") as c:
        w=c.w;w.visit();error=w.call("put-tree",OWNED,path=str(source),status=1)
        assert b"acknowledged 1 files and 2 folders" in error,error
        log=w.audit();assert "tree late-upload-collision 90" in log,log
        assert not any(line.startswith("put-attempt") and line.endswith("top.bin") for line in log),log
        assert not attempts(log),log # never delete independent collision or partially uploaded tree
        assert source.is_dir() and (source/"top.bin").read_bytes()==b"new-local"
    print("MTP_TREE_LOCAL_MUTATION_AND_LATE_REMOTE_COLLISION_EXPLICIT_PARTIAL",flush=True)


def download_safety(work,library):
    expected={"nested-keep.bin":b"keep","top.bin":b"top-bytes","Deep/deep.bin":b"deep-data"}
    with TreeCase(work,library,"unknown-tree-size") as c:
        w=c.w;w.visit();ticket=w.pin(14);dest=w.home/"complete";stage=c.stage("complete")
        reply,progress=w.terminal(w.send("get-tree",NESTED,ticket=ticket,path=str(dest),stage=str(stage),progress=True))
        result=json.loads(reply);assert counts(result)==TOTAL and result["sourceUnknownSizes"]==1,result
        assert dest.is_dir() and not stage.exists() and (dest/"Deep").is_dir()
        assert {str(p.relative_to(dest)):p.read_bytes() for p in dest.rglob('*') if p.is_file()}==expected
        assert progress and all(total==5 for _,total in progress),progress
        assert not attempts(w.audit()),w.audit()
        existing=w.home/"existing";existing.mkdir();(existing/"sentinel").write_bytes(b"independent")
        before=sum(x.startswith("get-attempt") for x in w.audit());stage=c.stage("existing")
        w.call("get-tree",NESTED,ticket=ticket,path=str(existing),stage=str(stage),status=1)
        assert (existing/"sentinel").read_bytes()==b"independent" and not stage.exists()
        assert sum(x.startswith("get-attempt") for x in w.audit())==before
    for mode in ("mutate-tree-source","wait-tree-get","cancel-tree-get"):
        with TreeCase(work,library,mode) as c:
            w=c.w;w.visit();ticket=w.pin(14);dest=w.home/"failed";stage=c.stage("failed")
            ident=w.send("get-tree",NESTED,ticket=ticket,path=str(dest),stage=str(stage),progress=True)
            if mode=="wait-tree-get":
                c.marker("tree get-wait");dest.mkdir();(dest/"independent").write_bytes(b"untouched");c.release.touch()
            elif mode=="cancel-tree-get":
                c.marker("tree get-cancel-wait");w.proc.terminate()
            error,_=w.terminal(ident,2 if mode=="cancel-tree-get" else 1)
            assert b"No partial destination was published" in error,error
            if mode=="wait-tree-get":
                assert list(p.name for p in dest.iterdir())==["independent"] and (dest/"independent").read_bytes()==b"untouched"
            else:assert not dest.exists()
            assert stage.is_dir(), "worker must leave failed private staging to its caller"
            assert not attempts(w.audit()),w.audit()
            if mode=="cancel-tree-get":assert w.proc.wait(timeout=5)==0
    # Replace the stage directory pathname after native copying starts. The
    # worker holds its descriptor, but publication must still reject the
    # replacement pathname rather than publish or recursively erase it.
    with TreeCase(work,library,"wait-tree-get") as c:
        w=c.w;w.visit();ticket=w.pin(14);dest=w.home/"changed-stage";stage=c.stage("changed-stage")
        ident=w.send("get-tree",NESTED,ticket=ticket,path=str(dest),stage=str(stage))
        c.marker("tree get-wait");original=stage.parent/"tree-original";stage.rename(original);stage.mkdir();(stage/"sentinel").write_bytes(b"independent");c.release.touch()
        error,_=w.terminal(ident,1);assert b"staging root changed" in error or b"No partial destination was published" in error,error
        assert not dest.exists() and (stage/"sentinel").read_bytes()==b"independent" and original.is_dir()
        assert not attempts(w.audit()),w.audit()
    print("MTP_TREE_COPY_ONLY_SOURCE_MUTATION_CANCEL_ATOMIC_NOREPLACE_STAGE_IDENTITY",flush=True)


def directory_receipt(path):
    st=path.stat()
    return f"{st.st_dev}:{st.st_ino}"


def download_destination_receipts(work,library):
    expected={"nested-keep.bin":b"keep","top.bin":b"top-bytes","Deep/deep.bin":b"deep-data"}
    with TreeCase(work,library) as c:
        w=c.w;w.visit();tree_ticket=w.pin(14);file_ticket=w.pin(43)
        # Both explicit receipts retain ordinary copy/readback and the
        # existing no-overwrite rule. A legacy client omitting both is
        # still supported, but any supplied malformed value is rejected.
        for op,uri,ticket,leaf,stage_leaf in (
                ("get-tree",NESTED,tree_ticket,"folder","tree.part"),
                ("get",object_uri(43),file_ticket,"file.bin","payload.part")):
            parent=w.home/("positive-"+op);parent.mkdir()
            stage_dir=parent/".myfm-mtp-real";stage_dir.mkdir(mode=0o700)
            dest=parent/leaf;stage=stage_dir/stage_leaf
            identities=dict(parentIdentity=directory_receipt(parent),stageIdentity=directory_receipt(stage_dir))
            for field,value in (("parentIdentity",None),("parentIdentity","01:2"),
                                ("stageIdentity",123),("stageIdentity","1:2:3")):
                before=sum(x.startswith("get-attempt") for x in w.audit())
                args=dict(identities);args[field]=value
                error=w.call(op,uri,ticket=ticket,path=str(dest),stage=str(stage),status=1,**args)
                assert b"Invalid MTP directory identity receipt" in error,error
                assert not dest.exists() and not stage.exists()
                assert sum(x.startswith("get-attempt") for x in w.audit())==before
            reply=w.call(op,uri,ticket=ticket,path=str(dest),stage=str(stage),**identities)
            assert not stage.exists()
            if op=="get-tree":
                assert counts(json.loads(reply))==TOTAL
                assert {str(p.relative_to(dest)):p.read_bytes() for p in dest.rglob("*") if p.is_file()}==expected
            else:
                assert len(reply.decode().split(":"))==6 and dest.read_bytes()==b"existing"
            before=sum(x.startswith("get-attempt") for x in w.audit())
            w.call(op,uri,ticket=ticket,path=str(dest),stage=str(stage),status=1,**identities)
            assert sum(x.startswith("get-attempt") for x in w.audit())==before and not stage.exists()
        legacy=w.home/"legacy";stage=c.stage("legacy-receipt")
        reply=w.call("get-tree",NESTED,ticket=tree_ticket,path=str(legacy),stage=str(stage))
        assert counts(json.loads(reply))==TOTAL and not stage.exists()
        assert {str(p.relative_to(legacy)):p.read_bytes() for p in legacy.rglob("*") if p.is_file()}==expected
        assert not attempts(w.audit()),w.audit()

    # Replace the exact destination or stage after a controller captured
    # its receipt but before a worker begins. Retain decoys and originals;
    # no native file transfer or stage payload creation is admitted.
    for op,uri,handle,stage_leaf in (("get-tree",NESTED,14,"tree.part"),
                                      ("get",object_uri(43),43,"payload.part")):
        with TreeCase(work,library) as c:
            w=c.w;w.visit();ticket=w.pin(handle)
            for change in ("parent","private"):
                parent=w.home/change;parent.mkdir()
                private=parent/".myfm-mtp-selected";private.mkdir(mode=0o700)
                dest=parent/"destination";stage=private/stage_leaf
                parent_id=directory_receipt(parent);stage_id=directory_receipt(private)
                if change=="parent":
                    held=w.home/"parent-held";parent.rename(held);parent.mkdir()
                    private.mkdir(mode=0o700)
                    # Isolate the stale parent check even with a valid
                    # replacement private directory receipt.
                    stage_id=directory_receipt(private)
                    original=held/".myfm-mtp-selected"
                else:
                    original=parent/"private-held";private.rename(original);private.mkdir(mode=0o700)
                sentinel=private/"untouched";sentinel.write_bytes(b"independent")
                before=sum(x.startswith("get-attempt") for x in w.audit())
                error=w.call(op,uri,ticket=ticket,path=str(dest),stage=str(stage),status=1,
                             parentIdentity=parent_id,stageIdentity=stage_id)
                expected_error=b"destination directory changed" if change=="parent" else b"staging directory changed"
                assert expected_error in error,error
                assert sum(x.startswith("get-attempt") for x in w.audit())==before
                assert not dest.exists() and not stage.exists() and not list(original.iterdir())
                assert sentinel.read_bytes()==b"independent"
            assert not attempts(w.audit()),w.audit()

    # Replacement after native transfer begins cannot turn a pinned
    # descriptor to a detached old directory into a successful visible
    # publication. The caller still owns the exact failed private tree.
    for change in ("parent","private"):
        with TreeCase(work,library,"wait-tree-get") as c:
            w=c.w; w.visit(); ticket=w.pin(14)
            parent=w.home/"selected";parent.mkdir()
            private=parent/".myfm-mtp-selected";private.mkdir(mode=0o700)
            dest=parent/"destination";stage=private/"tree.part"
            ident=w.send("get-tree",NESTED,ticket=ticket,path=str(dest),stage=str(stage),
                         parentIdentity=directory_receipt(parent),stageIdentity=directory_receipt(private),progress=True)
            c.marker("tree get-wait")
            if change=="parent":
                held=w.home/"selected-held";parent.rename(held);parent.mkdir()
                private.mkdir(mode=0o700);original=held/".myfm-mtp-selected"
                assert not (held/"destination").exists()
            else:
                original=parent/"private-held";private.rename(original);private.mkdir(mode=0o700)
            sentinel=private/"untouched";sentinel.write_bytes(b"independent")
            c.release.touch();error,_=w.terminal(ident,1)
            assert b"No partial destination was published" in error and b"directory changed" in error,error
            assert not dest.exists() and not stage.exists() and sentinel.read_bytes()==b"independent"
            assert (original/"tree.part").is_dir(),"failed original private tree not retained"
            if change=="parent":assert not (held/"destination").exists()
            assert not attempts(w.audit()),w.audit()
    print("MTP_DESTINATION_RECEIPTS exact file/tree, legacy, malformed/stale preflight, held parent/private rejection, no overwrite/source deletion",flush=True)

def main():
    (ROOT/".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-tree-fixture-") as directory:
        work=pathlib.Path(directory);library=work/"tree-device.so"
        subprocess.run(["cc","-shared","-fPIC",str(ROOT/"tests/fixtures/mtp_tree_mock.c"),"-o",str(library)],check=True)
        if sys.argv[1:]==["--destination-receipts-only"]:
            download_destination_receipts(work,library);return
        assert not sys.argv[1:]
        download_destination_receipts(work,library)
        plans_and_delete(work,library)
        preflight_and_partial(work,library)
        upload_and_roundtrip(work,library)
        partial_upload(work,library)
        download_safety(work,library)

if __name__=="__main__":main()
