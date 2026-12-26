"""Read-only incremental MTP Properties; actual worker + synthetic USB mock."""
import json
import pathlib
import subprocess
import tempfile

from mtp_rw import ROOT, ENDPOINT, STORAGE, OWNED, OTHER, RO, Worker, object_uri

NESTED=object_uri(14)

def begin(w,uri=NESTED):
    value=json.loads(w.call("properties-begin",uri))
    assert value["version"]==1 and not value["done"] and not value["complete"]
    assert value["items"]==0 and value["apparent"]=="0"
    assert value["token"].isdecimal()
    return value["token"]

def step(w,token,uri=NESTED):
    value=json.loads(w.call("properties-step",uri,ticket=token))
    assert value["version"]==1 and value["token"]==token
    return value

def finish(w,token):
    previous=(0,0)
    for _ in range(8):
        value=step(w,token)
        counts=(value["items"],int(value["apparent"]))
        assert all(a>=b for a,b in zip(counts,previous)),value
        previous=counts
        if value["done"]:return value
    raise AssertionError("bounded synthetic walk did not complete")

(ROOT/".tmp").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-properties-") as directory:
    work=pathlib.Path(directory);library=work/"fixture.so"
    subprocess.run(["cc","-shared","-fPIC",str(ROOT/"tests/fixtures/mtp_tree_mock.c"),"-o",str(library)],check=True)
    with Worker(work,library) as w:
        w.visit();before=w.mutation_count()
        w.reject_without_mutating("properties-begin",object_uri(43))
        token=begin(w)
        w.reject_without_mutating("properties-step",object_uri(13),ticket=token)
        w.reject_without_mutating("properties-drop",NESTED,ticket=str(int(token)+1))
        w.reject_without_mutating("mkdir",OWNED,path="Nested")
        value=step(w,token)
        assert not value["done"] and (value["items"],value["apparent"])==(3,"13"),value
        # The metadata walk did not replace foreground admission; pin the
        # ordinary listed file without rescanning, then foreground navigate.
        ticket=w.pin(43)
        w.call("unpin",object_uri(43),ticket=ticket)
        w.call("scan",STORAGE)
        w.call("scan",OTHER)
        value=step(w,token)
        assert value["done"] and value["complete"] and (value["items"],value["apparent"],value["unknown"],value["skipped"])==(4,"22",0,0),value
        w.reject_without_mutating("properties-step",NESTED,ticket=token)
        w.reject_without_mutating("properties-begin",NESTED) # not current selection
        w.owned();token=begin(w)
        w.call("properties-drop",NESTED,ticket=token)
        w.reject_without_mutating("properties-step",NESTED,ticket=token)
        assert w.mutation_count()==before
        w.owned();token=begin(w)
        # A foreground mutation must invalidate a pending summary rather
        # than mix pre-/post-write metadata.
        w.call("mkdir",OWNED,path="AfterSummary")
        w.reject_without_mutating("properties-step",NESTED,ticket=token)
        assert w.mutation_count()==before+1
        w.call("scan",ENDPOINT);w.call("scan",RO)
        token=begin(w,object_uri(61,RO))
        value=step(w,token,object_uri(61,RO))
        assert value["done"] and value["complete"] and (value["items"],value["apparent"])==(1,"2"),value
    for mode,expected in (("unknown-tree-size",(4,"13",1,0)),("duplicate-tree",(0,"0",0,1))):
        with Worker(work,library,mode) as w:
            w.visit();token=begin(w);value=finish(w,token)
            assert value["done"] and not value["complete"],value
            assert (value["items"],value["apparent"],value["unknown"],value["skipped"])==expected,value
            assert w.mutation_count()==0
print("MTP_PROPERTIES_METADATA_PASS bounded incremental known/unknown counts, exact token, foreground receipt, drop/mutation and read-only")
