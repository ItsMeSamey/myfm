#!/usr/bin/env python3
"""Actual core single-file scope, sparse/metadata, receipts, and tiny fallback."""
import hashlib
import json
import os
import pathlib
import stat
import subprocess
import sys
import tempfile

core=pathlib.Path(sys.argv[1]).resolve()
root=pathlib.Path(__file__).resolve().parents[1]/".tmp"
root.mkdir(exist_ok=True)

def run(src,dest):
    p=subprocess.Popen([str(core),"--core","batch-task","copy",str(dest),str(src)],
                       stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                       text=True,start_new_session=True)
    # Keep the owner channel open until terminal; EOF intentionally cancels.
    try:
        code=p.wait(timeout=15)
        out,err=p.stdout.read(),p.stderr.read()
        assert code==0 and not err,(code,out,err)
        return out.splitlines()
    finally:
        if p.poll() is None:
            p.stdin.close()
            try:p.wait(timeout=10)
            except subprocess.TimeoutExpired:
                # The private test only. No live/user process.
                import signal
                if p.poll() is None and os.getpgid(p.pid)==p.pid:
                    os.killpg(p.pid,signal.SIGKILL)
                p.wait(timeout=5)
        if not p.stdin.closed:p.stdin.close()

def records(lines,prefix):
    return [json.loads(x[len(prefix):]) for x in lines if x.startswith(prefix)]
def exact(source,dest):
    a,b=source.stat(),dest.stat()
    assert a.st_size==b.st_size and stat.S_IMODE(a.st_mode)==stat.S_IMODE(b.st_mode)
    assert a.st_mtime_ns==b.st_mtime_ns
    if a.st_blocks<2048:assert b.st_blocks<2048,"sparse allocation inflated"
    with source.open("rb") as x,dest.open("rb") as y:
        assert hashlib.file_digest(x,"sha256").digest()==hashlib.file_digest(y,"sha256").digest()

def receipt(lines,src,dst,scope):
    assert lines.count("task-scope current-copy")==int(scope),lines
    assert [o["from"] for o in records(lines,"undo-copy ")]==[str(dst)]
    assert records(lines,"changed ")==[dict(path=str(dst),recursive=True)]
    assert f"bytes {src.stat().st_size} {src.stat().st_size}" in lines,lines
    assert not list(dst.parent.glob(".myfm-copy-*"))
    exact(src,dst)

with tempfile.TemporaryDirectory(dir=root,prefix="controlled-regular-") as d:
    d=pathlib.Path(d);source=d/"source";target=d/"target";source.mkdir();target.mkdir()
    src=source/"sparse file.bin"
    with src.open("wb") as f:
        f.write(b"begin");f.seek(16*1024*1024-4);f.write(b"tail")
    src.chmod(0o640);os.utime(src,ns=(17_000_000_000,19_000_000_001))
    dst=target/src.name
    receipt(run(src,target),src,dst,True)
    old=source/"sparse file (copy).bin";old.write_bytes(b"independent")
    receipt(run(src,source),src,source/"sparse file (copy 2).bin",True)
    assert old.read_bytes()==b"independent"
    tiny=source/"tiny";tiny.write_bytes(b"tiny")
    receipt(run(tiny,target),tiny,target/tiny.name,False)
print("CONTROLLED_REGULAR_COPY_RECEIPTS_PASS actual scope, sparse metadata, exact copy/numbering/undo and tiny fallback")

with tempfile.TemporaryDirectory(dir=root,prefix="controlled-tree-") as d:
    base=pathlib.Path(d)
    src=base/"tree.v1"
    dest=base/"dest"
    dest.mkdir()
    (src/"nested").mkdir(parents=True)
    original=src/"file"
    original.write_bytes(b"linked")
    os.link(original,src/"nested"/"alias")
    (src/"dangling").symlink_to("../absent")
    (src/"loop").symlink_to(".")
    src.chmod(0o751)
    os.utime(src,ns=(17_000_000_000,19_000_000_001))
    for parent,name in [(dest,src.name),(base,"tree.v1 (copy)")]:
        lines=run(src,parent)
        copy=parent/name
        assert lines.count("task-scope current-copy")==1,lines
        assert not records(lines,"undo-copy "),lines
        assert records(lines,"changed ")==[dict(path=str(copy),recursive=True)]
        assert (copy/"nested"/"alias").samefile(copy/"file")
        assert not original.samefile(copy/"file")
        exact(original,copy/"file")
        assert os.readlink(copy/"dangling")=="../absent"
        assert os.readlink(copy/"loop")=="."
        assert copy.stat().st_mode==src.stat().st_mode
        assert copy.stat().st_mtime_ns==src.stat().st_mtime_ns
        assert not list(parent.glob(".myfm-copy-*"))
print("CONTROLLED_TREE_COPY_PASS directory receipts, naming, mode, timestamps, hardlinks and symlinks")
