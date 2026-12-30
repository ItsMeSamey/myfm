#!/usr/bin/env python3
"""Actual controlled permanent-delete worker. Partial effect invalidation only.

Ordinary UID, freshly owned synthetic tree. The baseline mode intentionally
requires the known missing receipt from the exact installed old worker.
The default candidate mode requires the new recursive receipt.
"""
import argparse,json,os,pathlib,subprocess,tempfile
p=argparse.ArgumentParser()
p.add_argument("core",type=pathlib.Path)
p.add_argument("root",type=pathlib.Path)
p.add_argument("--expect-missing-baseline",action="store_true")
a=p.parse_args()
core=a.core.resolve(strict=True)
root=a.root.resolve(strict=True)
assert os.geteuid()!=0
assert root.is_dir() and root.stat().st_uid==os.geteuid() and not any(root.iterdir())
def identity(path):
    s=path.lstat()
    return f"{s.st_dev}:{s.st_ino}:{s.st_ctime_ns//1_000_000_000}:{s.st_ctime_ns%1_000_000_000}:{s.st_size}:{s.st_mode}"
with tempfile.TemporaryDirectory(dir=root,prefix="owned-delete-") as name:
    fixture=pathlib.Path(name)
    home=fixture/"home";home.mkdir(mode=0o700)
    data=fixture/"data";data.mkdir(mode=0o700)
    runtime=fixture/"runtime";runtime.mkdir(mode=0o700)
    env=dict(PATH="/usr/bin",LANG="C.UTF-8",HOME=str(home),
             XDG_DATA_HOME=str(data),XDG_CONFIG_HOME=str(fixture/"config"),
             XDG_CACHE_HOME=str(fixture/"cache"),XDG_RUNTIME_DIR=str(runtime),
             MYFM_TEST_TRASH_HOME_ONLY="1")
    partial=fixture/"partial";partial.mkdir()
    (partial/"one").mkdir();(partial/"two").mkdir()
    # Use actual filesystem enumeration order, not guessed alphabetic order.
    # The first child is removable and the second retains a nonempty file
    # in its own directory, with no write permission for this ordinary UID.
    order=list(partial.iterdir());assert len(order)==2
    removed,blocked=order
    marker=blocked/"must-retain";marker.write_bytes(b"owned exact retained bytes")
    blocked.chmod(0o500)
    stale=fixture/"stale";stale.write_bytes(b"original")
    stale_identity=identity(stale)
    old=fixture/"stale-original";stale.rename(old);stale.write_bytes(b"replacement")
    later=fixture/"later";later.write_bytes(b"independent later item")
    try:
        # Re-observe the exact native enumeration order after fixture
        # setup. The directory membership never changes before admission.
        assert list(partial.iterdir())==order
        payload=dict(op="delete",paths=[str(partial),str(stale),str(later)],
                     identities=[identity(partial),stale_identity,identity(later)])
        # Keep the original owner command pipe open until terminal. A
        # communicate()/stdin EOF would cancel actual later item admission.
        worker=subprocess.Popen([core,"--core","mutation-batch-task"],env=env,
                                stdin=subprocess.PIPE,stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE,text=True)
        try:
            worker.stdin.write(json.dumps(payload,separators=(",",":"))+"\n")
            worker.stdin.flush()
            code=worker.wait(timeout=20)
            stdout=worker.stdout.read();stderr=worker.stderr.read()
        finally:
            if worker.poll() is None:worker.kill();worker.wait()
            worker.stdin.close();worker.stdout.close();worker.stderr.close()
        assert code!=0 and "os error 13" in stderr and marker.name in stderr,stderr
        assert "changed since confirmation" in stderr,stderr
        assert partial.is_dir() and not removed.exists()
        assert blocked.is_dir() and marker.read_bytes()==b"owned exact retained bytes"
        assert old.read_bytes()==b"original" and stale.read_bytes()==b"replacement"
        assert not later.exists()
        events=stdout.splitlines()
        counts=[tuple(map(int,line.split()[1:])) for line in events if line.startswith("delete-progress ")]
        assert counts and counts[0]==(1,0,0) and counts[-1]==(6,2,2),counts
        assert all(all(a>=b for a,b in zip(cur,prev)) for prev,cur in zip(counts,counts[1:])),counts
        assert all(deleted<=seen for seen,deleted,_ in counts)
        assert [line for line in events if line in {"1 3","2 3","3 3"}]==["1 3","2 3","3 3"]
        receipts=[json.loads(line.removeprefix("changed ")) for line in events if line.startswith("changed ")]
        partial_receipt=dict(path=str(partial),recursive=True)
        later_receipt=dict(path=str(later),recursive=True)
        expected=[later_receipt] if a.expect_missing_baseline else [partial_receipt,later_receipt]
        assert receipts==expected,receipts
        assert not any(line.startswith("bytes ") or line.startswith("undo") for line in events)
        print("ACTUAL_PARTIAL_DELETE_COUNTS",counts[-1],"partial removed one, permission failure, stale untouched, later succeeded",flush=True)
        print("ACTUAL_PARTIAL_DELETE_BASELINE_MISSING_CHANGE" if a.expect_missing_baseline else "ACTUAL_PARTIAL_DELETE_RECURSIVE_CHANGE_EXACT_ONCE",flush=True)
    finally:
        blocked.chmod(0o700)
