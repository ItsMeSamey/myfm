#!/usr/bin/env python3
"""Run only inside the actual private synthetic package fixture namespace.
No user paths; sole argument is the exact built core executable and an empty
private fixture root. Does not rebuild anything or test live Wayland DnD."""
import json, os, pathlib as P, stat, subprocess as S, sys
core=P.Path(sys.argv[1]); root=P.Path(sys.argv[2])
assert core.is_absolute() and root.is_absolute() and core.is_file()
assert root.is_dir() and root.resolve()==root and not any(root.iterdir())
assert root.stat().st_uid==os.getuid() and stat.S_IMODE(root.stat().st_mode)==0o700
def identity(p):
    s=os.lstat(p);sec,ns=divmod(s.st_ctime_ns,10**9)
    return f'{s.st_dev}:{s.st_ino}:{sec}:{ns}:{s.st_size}:{s.st_mode}'
def receipt(op, dest, *src):
    s=os.lstat(dest)
    return {'op':op,'destination':{'path':str(dest),'dev':str(s.st_dev),'ino':str(s.st_ino),'mode':str(s.st_mode)},
            'sources':[{'path':str(p),'identity':identity(p)} for p in src]}
def run(r, expected_ok):
    # Preserve the owning stdin until terminal so EOF cannot cancel a valid
    # first item. Bounded cases generate small stdout/stderr.
    p=S.Popen([str(core),"--core",'drop-batch-task'],stdin=S.PIPE,stdout=S.PIPE,stderr=S.PIPE,cwd=root)
    try:
        p.stdin.write(json.dumps(r,separators=(',',':')).encode()+b'\n');p.stdin.flush()
        rc=p.wait(timeout=20)
        out=p.stdout.read().decode('utf-8','strict').splitlines()
        err=p.stderr.read().decode('utf-8','strict')
    finally:
        if p.poll() is None:
            p.kill();p.wait(timeout=5)
        p.stdin.close();p.stdout.close();p.stderr.close()
    assert (rc==0)==expected_ok,(rc,out,err)
    return out
def record(lines,prefix):
    return [json.loads(x[len(prefix):]) for x in lines if x.startswith(prefix)]
def file(name,body=b'exact drop fixture'):
    p=src/name;p.write_bytes(body);return p
src=root/'source';dst=root/'destination';src.mkdir();dst.mkdir()
a=file('copy file.txt');out=run(receipt('copy',dst,a),True)
copied=dst/a.name
assert a.read_bytes()==copied.read_bytes()==b'exact drop fixture'
assert record(out,'undo-copy ')==[{'from':str(copied),'identity':identity(copied)}]
assert not any(x.startswith('move-consumed ') for x in out)
print('COPY retains exact source/payload and target undo receipt')
a=file('move.txt');out=run(receipt('move',dst,a),True)
moved=dst/a.name
assert not a.exists() and moved.read_bytes()==b'exact drop fixture'
assert out.count('move-consumed 0')==1
assert record(out,'undo ')==[{'from':str(moved),'to':str(a),'identity':identity(moved)}]
assert not record(out,'undo-copy ')
print('MOVE consumes one explicit source and exact reverse-undo receipt')
a=file('link.txt');old=identity(a);out=run(receipt('link',dst,a),True);linked=dst/a.name
assert linked.is_symlink() and os.readlink(linked)==str(a) and identity(a)==old
assert record(out,'undo-copy ')==[{'from':str(linked),'identity':identity(linked)}]
assert record(out,'changed ')==[{'path':str(linked),'recursive':False}]
assert not any(x.startswith('move-consumed ') for x in out)
print('LINK exact symlink, receipt only link object, no source delete')
a=src/'dangling';a.symlink_to('missing');old=identity(a)
out=run(receipt('link',dst,a),True);assert identity(a)==old and os.readlink(dst/a.name)==str(a)
print('LINK preserves selected dangling symlink path')
a=file('conflict.txt');b=dst/a.name;b.symlink_to('missing');old=identity(b)
out=run(receipt('link',dst,a),False)
assert identity(b)==old and os.readlink(b)=='missing' and a.read_bytes()==b'exact drop fixture'
assert not record(out,'undo-copy ')
print('LINK existing dangling destination not overwritten')
a=file('stale.txt');r=receipt('move',dst,a);a.rename(src/'retained.txt');a.write_bytes(b'replaced')
out=run(r,False);assert a.read_bytes()==b'replaced' and (src/'retained.txt').read_bytes()==b'exact drop fixture' and not (dst/a.name).exists()
assert not any(x.startswith('move-consumed ') for x in out)
print('STALE source no mutation')
a=file('wrong-dest.txt');other=root/'retired-dir';d=root/'stale-dir';d.mkdir();r=receipt('copy',d,a);d.rename(other);d.mkdir()
out=run(r,False);assert not any(d.iterdir()) and not any(other.iterdir()) and a.exists()
print('STALE destination no mutation')
folder=src/'folder';folder.mkdir();nested=folder/'nested';nested.mkdir()
for op in ('copy','move','link'):
    run(receipt(op,nested,folder),False);assert not any(nested.iterdir()) and folder.exists()
fifo=src/'fifo';os.mkfifo(fifo)
for op in ('copy','move','link'):
    run(receipt(op,dst,fifo),False);assert stat.S_ISFIFO(os.lstat(fifo).st_mode) and not (dst/fifo.name).exists()
print('DIRECTORY descendant and special source refused')
a=file('same.txt');before=set(src.iterdir())
run(receipt('move',src,a),False);assert set(src.iterdir())==before
run(receipt('copy',src,a),True)
created=set(src.iterdir())-before;assert len(created)==1 and next(iter(created)).read_bytes()==a.read_bytes()
print('SAME folder move refused; copy duplicates safely')
# Cancel at the chooser means no receipt and no operation. CLI also fails
# closed if spawned then abandoned before any choice/receipt arrives. This
# does not claim a cancel command after a valid receipt always wins before
# the first item (existing task-control deliberately acknowledges boundaries).
a=file('cancel.txt');before=identity(a)
p=S.run([str(core),"--core",'drop-batch-task'],input=b'',capture_output=True,cwd=root,timeout=10)
assert p.returncode!=0 and a.exists() and identity(a)==before and not (dst/a.name).exists()
assert b'undo-copy ' not in p.stdout and b'move-consumed ' not in p.stdout and b'changed ' not in p.stdout
print('CANCEL no initial receipt: actual CLI fails closed without mutation')
print('MYFM_CHECKED_DROP_CORE_10 PASS synthetic actual binary only')
