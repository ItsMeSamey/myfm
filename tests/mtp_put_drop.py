"""Actual persistent Rust worker checked deferred upload on fake libmtp ABI."""
import json, os, pathlib, subprocess, tempfile
from mtp_rw import ROOT, CORE, Worker, ENDPOINT, STORAGE, OWNED, RO, decode_rows

class Case:
    serial=0
    def __init__(self,root,library,mode="normal"):
        Case.serial+=1
        self.control=root/f"drop-control-{Case.serial}"
        self.worker=Worker(root,library,mode,extra_env={"MYFM_MTP_DROP_CONTROL":str(self.control)})
        self.worker.visit()
    def __enter__(self):return self
    def __exit__(self,*exc):return self.worker.__exit__(*exc)
    def change(self,what):self.control.write_text(what+"\n")

def receipt(path):
    s=path.lstat();sec,ns=divmod(s.st_ctime_ns,10**9)
    return {"path":str(path),"identity":f"{s.st_dev}:{s.st_ino}:{sec}:{ns}:{s.st_size}:{s.st_mode}"}
def file(w,name,data=b"exact bytes"):
    p=w.home/name;p.write_bytes(data);return p
def plan(w,paths,uri=OWNED):
    old=w.mutation_count()
    obj=json.loads(w.call("prepare-put-drop",uri,sources=[receipt(p) for p in paths]))
    assert set(obj)=={"token","total"} and obj["total"]==len(paths) and obj["token"].isdecimal()
    assert w.mutation_count()==old
    return obj["token"]
def commit(w,token,total,uri=OWNED):
    old=w.mutation_count()
    assert json.loads(w.call("commit-put-drop",uri,ticket=token))=={"total":total}
    assert w.mutation_count()==old
def next(w,token,index,uri=OWNED):
    result=json.loads(w.call("put-drop-next",uri,ticket=token,index=index))
    assert result["done"]==index+1 and not result.get("warning"),result
    return result

def valid(root,library):
    with Case(root,library,"drop-parent-touch") as c:
        w=c.worker
        regular=file(w,"regular.bin",b"regular payload")
        folder=w.home/"nested-upload";folder.mkdir();file(w,"nested-upload/.hidden",b"hidden")
        (folder/"deep").mkdir();file(w,"nested-upload/deep/leaf",b"leaf")
        token=plan(w,[regular,folder]);c.change("free-change")
        commit(w,token,2)
        first=next(w,token,0);assert (first["files"],first["folders"],first["total"])==(1,0,2),first
        second=next(w,token,1);assert (second["files"],second["folders"],second["total"])==(2,2,2),second
        assert w.mutation_count()==5,w.audit()
        w.reject_without_mutating("put-drop-next",OWNED,ticket=token,index=1)
        rows=decode_rows(w.call("scan",OWNED));assert rows["regular.bin"][0]==len(b"regular payload") and rows["nested-upload"][1]&1
        assert regular.read_bytes()==b"regular payload" and (folder/"deep/leaf").read_bytes()==b"leaf"
    print("PUT_DROP_WORKER_MIXED_REGULAR_TREE_EXACT_PARENT_ADVANCE_PASS",flush=True)

def stale(root,library):
    for mode in ("replace-file","changed-file","descendant","extra-child","storage-change","storage-readonly","replace11","replace14","ancestor","collision","late-source"):
        with Case(root,library) as c:
            w=c.worker;uri=OWNED;source=file(w,"upload.bin")
            if mode in ("descendant","extra-child"):
                source=w.home/"upload-folder";source.mkdir();(source/"sub").mkdir()
                child=file(w,"upload-folder/sub/leaf",b"before")
            if mode in ("replace14","ancestor"):uri=OWNED+"/14"
            token=plan(w,[source],uri)
            if mode=="replace-file":source.rename(w.home/"retained");source.write_bytes(b"new occupant")
            elif mode=="changed-file":source.write_bytes(b"changed bytes")
            elif mode=="descendant":child.write_bytes(b"after_")
            elif mode=="extra-child":file(w,"upload-folder/sub/extra")
            elif mode in ("storage-change","storage-readonly","replace11","replace14"):c.change(mode)
            elif mode=="ancestor":c.change("replace11")
            elif mode=="collision":c.change("collision:upload.bin")
            elif mode=="late-source":
                commit(w,token,1,uri);source.write_bytes(b"changed after explicit Copy")
                w.reject_without_mutating("put-drop-next",uri,ticket=token,index=0)
                continue
            w.reject_without_mutating("commit-put-drop",uri,ticket=token)
            w.reject_without_mutating("put-drop-next",uri,ticket=token,index=0)
            assert w.mutation_count()==0,(mode,w.audit())
    print("PUT_DROP_WORKER_STALE_SOURCE_TREE_STORAGE_ANCESTOR_COLLISION_NO_NATIVE_MUTATION_PASS",flush=True)

def ownership(root,library):
    with Case(root,library) as c:
        w=c.worker;source=file(w,"upload.bin")
        token=plan(w,[source])
        w.reject_without_mutating("prepare-put-drop",OWNED,sources=[receipt(source)])
        w.reject_without_mutating("commit-put-drop",OWNED,ticket=str(int(token)+1))
        w.reject_without_mutating("commit-put-drop",STORAGE,ticket=token)
        w.reject_without_mutating("put-drop-next",OWNED,ticket=token,index=0)
        # A correctly tokened but uncommitted put is terminally invalid.
        token=plan(w,[source])
        w.call("drop-put-plan",OWNED,ticket=token)
        w.reject_without_mutating("commit-put-drop",OWNED,ticket=token)
        token=plan(w,[source]);w.call("scan",OWNED)
        w.reject_without_mutating("commit-put-drop",OWNED,ticket=token)
        token=plan(w,[source]);commit(w,token,1)
        w.reject_without_mutating("commit-put-drop",OWNED,ticket=token)
        w.reject_without_mutating("put-drop-next",OWNED,ticket=token,index=0)
        assert w.mutation_count()==0
    with Case(root,library) as c:
        w=c.worker;source=file(w,"upload.bin")
        w.reject_without_mutating("commit-put-drop",OWNED,ticket=token)
        w.reject_without_mutating("prepare-put-drop",RO,sources=[receipt(source)])
        old=receipt(source);source.rename(w.home/"retained");source.write_bytes(b"replacement")
        w.reject_without_mutating("prepare-put-drop",OWNED,sources=[old])
        link=w.home/"link";link.symlink_to(source)
        w.reject_without_mutating("prepare-put-drop",OWNED,sources=[receipt(link)])
        assert w.mutation_count()==0
    print("PUT_DROP_WORKER_CANCEL_SCAN_WRONG_TOKEN_SESSION_REPLAY_PREPARE_PIN_PASS",flush=True)

def partial(root,library):
    with Case(root,library) as c:
        w=c.worker;first=file(w,"first.bin");second=file(w,"second.bin")
        token=plan(w,[first,second]);commit(w,token,2);next(w,token,0)
        second.write_bytes(b"changed after first root")
        before=w.mutation_count()
        error=w.call("put-drop-next",OWNED,status=1,ticket=token,index=1)
        assert b"1 of 2 selected roots fully copied" in error and b"no current root write started" in error,error
        assert w.mutation_count()==before==1
        w.reject_without_mutating("put-drop-next",OWNED,ticket=token,index=1)
    with Case(root,library) as c:
        w=c.worker;source=file(w,"upload.bin");token=plan(w,[source]);commit(w,token,1)
        c.change("collision:upload.bin")
        w.reject_without_mutating("put-drop-next",OWNED,ticket=token,index=0)
    with Case(root,library,"metadata-after-put") as c:
        w=c.worker;source=file(w,"upload.bin");token=plan(w,[source]);commit(w,token,1)
        error=w.call("put-drop-next",OWNED,status=1,ticket=token,index=0)
        assert b"0 of 1 selected roots fully copied" in error and b"may be partially uploaded" in error,error
        assert w.mutation_count()==1 and any(x.startswith("put-committed") for x in w.audit())
        w.reject_without_mutating("put-drop-next",OWNED,ticket=token,index=0)
        assert source.read_bytes()==b"exact bytes"
    print("PUT_DROP_WORKER_PARTIAL_LATE_CONFLICT_UNCERTAIN_PUBLICATION_NO_RETRY_PASS",flush=True)

def main():
    (ROOT/".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-put-drop-") as d:
        root=pathlib.Path(d);supplied=os.environ.get("MYFM_FAKE_MTP_LIBRARY")
        library=pathlib.Path(supplied).resolve() if supplied else root/"device.so"
        if supplied:assert library.is_file()
        else:subprocess.run(["cc","-shared","-fPIC",ROOT/"tests/fixtures/mtp_rw_mock.c","-o",library],check=True)
        valid(root,library);stale(root,library);ownership(root,library);partial(root,library)
if __name__=="__main__":main()
