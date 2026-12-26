#!/usr/bin/env python3
"""Actual source shutdown and delayed helper, using only private synthetic trees."""
import json,os,pathlib,select,subprocess,sys,tempfile,time

CORE=pathlib.Path(sys.argv[1]).resolve()
OWNER=pathlib.Path(sys.argv[2]).resolve()
ROOT=pathlib.Path(__file__).resolve().parents[1]/".tmp"
ROOT.mkdir(exist_ok=True)
def clock():return time.monotonic_ns()//1_000_000
def wait(predicate,deadline,label):
    while clock()<deadline:
        if predicate():return
        time.sleep(.02)
    assert predicate(),label
def private(root,name):
    path=root/name;path.mkdir(mode=0o700);return path
def owner(core,env,duration,count):
    result=subprocess.run([OWNER,core,str(duration),str(count)],env=env,capture_output=True,text=True,timeout=10)
    assert result.returncode==0,(result.returncode,result.stdout,result.stderr)
    rows=json.loads(result.stdout);assert len(rows)==count
    return rows
def exact(root,expected):
    assert root.is_dir() and not root.is_symlink()
    assert sorted(p.name for p in root.iterdir())==["recipient.txt"]
    assert (root/"recipient.txt").read_bytes()==expected
def record(path,deadline):
    s=path.lstat();p=path.parent.lstat()
    return dict(path=str(path),identity=f"{s.st_dev}:{s.st_ino}:{s.st_ctime_ns//1_000_000_000}:{s.st_ctime_ns%1_000_000_000}:{s.st_size}:{s.st_mode}",
                parent=f"{p.st_dev}:{p.st_ino}",deadline=str(deadline))
def direct(env,rows,expected):
    proc=subprocess.Popen([CORE,"archive-retire-leases",json.dumps(rows)],env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True)
    try:
        ready,_,_=select.select([proc.stdout],[],[],5)
        assert ready,"cleanup helper did not report exact admission"
        assert proc.stdout.readline().strip()==f"ARCHIVE_RETIRE_ADMITTED {expected}"
        return proc
    except BaseException:
        proc.terminate();proc.wait(timeout=5);raise
def finish(proc,expected):
    try:
        _,error=proc.communicate(timeout=8)
        assert (proc.returncode==0)==expected,(proc.returncode,error)
    finally:
        if proc.poll() is None:proc.terminate();proc.wait(timeout=5)
with tempfile.TemporaryDirectory(dir=ROOT,prefix="retire-leases-") as d:
    root=pathlib.Path(d).resolve();runtime=private(root,"runtime");tmp=private(root,"tmp");home=private(root,"home")
    env=dict(os.environ,HOME=str(home),TMPDIR=str(tmp),XDG_RUNTIME_DIR=str(runtime),
             XDG_CONFIG_HOME=str(home/"config"),XDG_STATE_HOME=str(home/"state"),XDG_DATA_HOME=str(home/"data"),XDG_CACHE_HOME=str(home/"cache"),
             QT_QPA_PLATFORM="offscreen",DBUS_SESSION_BUS_ADDRESS=f"unix:path={runtime}/no-bus",DBUS_SYSTEM_BUS_ADDRESS=f"unix:path={runtime}/no-system")
    for key in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","QT_QPA_PLATFORMTHEME","QT_STYLE_OVERRIDE"):
        env.pop(key,None)
    rows=owner(CORE,env,4000,2)
    deadline=int(rows[0]["deadline"]);assert int(rows[1]["deadline"])==deadline and clock()<deadline-500
    first,second=(pathlib.Path(row["path"]) for row in rows)
    assert first.parent==second.parent and first.parent in (runtime,tmp)
    # Real source is already gone. An asynchronous recipient can still
    # open the URI and read its exact bytes, not just an old file descriptor.
    exact(first,b"late recipient 0");exact(second,b"late recipient 1")
    old=second.with_name(second.name+".moved");second.rename(old)
    second.mkdir(mode=0o700);(second/"recipient.txt").write_bytes(b"independent replacement")
    wait(lambda:not first.exists(),deadline+5000,"accepted export did not retire at original deadline")
    assert clock()>=deadline,"accepted export retired before original deadline"
    exact(old,b"late recipient 1");exact(second,b"independent replacement")
    print("ARCHIVE_RETIRE_SOURCE_EXIT_LATE_OPEN_PASS original deadline and replacement preserved",flush=True)
    # Failed helper start must not turn an accepted lease into an immediate
    # destructor delete, even after the very short fixture deadline.
    row=owner(root/"no-such-core",env,200,1)[0];path=pathlib.Path(row["path"])
    assert path.parent in (runtime,tmp)
    wait(lambda:clock()>=int(row["deadline"]),int(row["deadline"])+1000,"failed-start deadline")
    exact(path,b"late recipient 0")
    print("ARCHIVE_RETIRE_FAILED_START_PRESERVES_PASS",flush=True)
    # Synchronize actual helper admission of two exact roots: a valid
    # one must expire, but the replacement of the other must be preserved.
    first=private(tmp,"myfm-drag-Exact1");(first/"recipient.txt").write_bytes(b"valid")
    leaf=private(tmp,"myfm-drag-Exact2");(leaf/"recipient.txt").write_bytes(b"original")
    deadline=clock()+1700
    proc=direct(env,[record(first,deadline),record(leaf,deadline)],2)
    try:
        moved=leaf.with_name("leaf-moved");leaf.rename(moved)
        replacement=private(tmp,leaf.name);(replacement/"recipient.txt").write_bytes(b"replacement")
        finish(proc,False)
    finally:
        if proc.poll() is None:proc.terminate();proc.wait(timeout=5)
    assert not first.exists()
    exact(moved,b"original");exact(replacement,b"replacement")
    print("ARCHIVE_RETIRE_PINNED_LEAF_REPLACEMENT_PASS",flush=True)
    # Synchronize exact helper admission, then replace the *parent*
    # while it sleeps. Neither original nor replacement is eligible.
    parent=private(root,"parent");path=private(parent,"myfm-drag-Parent");(path/"recipient.txt").write_bytes(b"original")
    tenv=dict(env,TMPDIR=str(parent));deadline=clock()+1700
    proc=direct(tenv,[record(path,deadline)],1)
    try:
        moved=parent.with_name("parent-moved");parent.rename(moved)
        parent.mkdir(mode=0o700);replacement=private(parent,"myfm-drag-Parent");(replacement/"recipient.txt").write_bytes(b"replacement")
        finish(proc,False)
    finally:
        if proc.poll() is None:proc.terminate();proc.wait(timeout=5)
    exact(moved/path.name,b"original");exact(replacement,b"replacement")
    print("ARCHIVE_RETIRE_PINNED_PARENT_REPLACEMENT_PASS",flush=True)
    # A matching basename and exact receipt alone is insufficient: not a
    # known runtime/temp parent. Deadline or count violations admit nothing.
    stranger=private(root,"stranger");unknown=private(stranger,"myfm-drag-Other1");(unknown/"recipient.txt").write_bytes(b"not a lease")
    proc=direct(env,[record(unknown,clock()+500)],0);finish(proc,False);exact(unknown,b"not a lease")
    sample=record(unknown,clock()+1_810_000)
    result=subprocess.run([CORE,"archive-retire-leases",json.dumps([sample])],env=env,capture_output=True,text=True,timeout=4)
    assert result.returncode!=0 and "ADMITTED" not in result.stdout
    result=subprocess.run([CORE,"archive-retire-leases",json.dumps([record(unknown,clock()+500)]*9)],env=env,capture_output=True,text=True,timeout=4)
    assert result.returncode!=0 and "ADMITTED" not in result.stdout
    exact(unknown,b"not a lease")
    print("ARCHIVE_RETIRE_SCOPE_AND_BOUND_PASS wrong parent, deadline and count refused",flush=True)
