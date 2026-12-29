"""Actual checked top-level cross-mount Move/Undo in private mount namespace.
No fallback to a user path or host Trash. Invoke strict bwrap runner."""
import json,os,pathlib,signal,stat,subprocess,tempfile,urllib.parse
CORE=pathlib.Path(os.environ["MYFM_CORE"])
SRC=pathlib.Path(os.environ["MYFM_CROSS_VERIFY_SOURCE"])
DST=pathlib.Path(os.environ["MYFM_CROSS_VERIFY_DEST"])
assert SRC==pathlib.Path("/fixture") and DST==pathlib.Path("/cross")
assert not pathlib.Path("/dev/bus/usb").exists() and not pathlib.Path("/dev/dri").exists()
def receipt(p):
 s=p.stat();fd=os.open(p,os.O_PATH|os.O_DIRECTORY)
 try:mid=next(x.split(":",1)[1].strip() for x in pathlib.Path(f"/proc/self/fdinfo/{fd}").read_text().splitlines() if x.startswith("mnt_id:"))
 finally:os.close(fd)
 return dict(path=str(p),dev=str(s.st_dev),ino=str(s.st_ino),mode=str(s.st_mode),mount=mid)
assert receipt(SRC)["mount"]!=receipt(DST)["mount"]
def attrs(p):return {n:os.getxattr(p,n,follow_symlinks=False) for n in os.listxattr(p,follow_symlinks=False)}
def exact_info(p):
 s=p.lstat();return p.read_bytes(),s.st_mode,s.st_uid,s.st_gid,s.st_mtime_ns,attrs(p)
def rows(core,env,stored):
 e=next(v for v in json.loads(subprocess.check_output([core,"--core","trash-list"],env=env,timeout=6)) if v["file"]==str(stored))
 return json.loads(subprocess.check_output([core,"--core","trash-transfer-describe-checked",e["file"],e["identity"],"",e["identity"],e["info_identity"]],env=env,timeout=6))
def run_move(env,record,ok):
 child=subprocess.Popen([CORE,"--core","virtual-drop-task"],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
 try:
  child.stdin.write(json.dumps(record).encode()+b"\n");child.stdin.flush();code=child.wait(timeout=25);out=child.stdout.read();err=child.stderr.read()
  assert (code==0)==ok,(code,out,err);return out,err
 finally:
  if child.poll() is None:os.killpg(child.pid,signal.SIGTERM);child.wait(timeout=5)
  child.stdin.close();child.stdout.close();child.stderr.close()
def undo(env,row,ok):
 q=subprocess.run([CORE,"--core","undo-trash-cross-mount"],input=json.dumps(row).encode()+b"\n",env=env,capture_output=True,timeout=25)
 assert (q.returncode==0)==ok,(q.returncode,q.stdout,q.stderr)
 return q
def extract(out,prefix):
 lines=[json.loads(l[len(prefix):]) for l in out.decode().splitlines() if l.startswith(prefix)]
 assert len(lines)==1,out;return lines[0]
def stages(p):return list(p.glob(".myfm-cross-move-*"))
with tempfile.TemporaryDirectory(dir=SRC,prefix="worker-cross-src-") as a,tempfile.TemporaryDirectory(dir=DST,prefix="worker-cross-dst-") as b:
 p=pathlib.Path(a);dest=pathlib.Path(b);home=p/"home";home.mkdir();data=p/"data";trash=data/"Trash";files=trash/"files";infos=trash/"info";files.mkdir(parents=True);infos.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY="1")
 original=p/"original";original.mkdir()
 def make(name):
  stored=files/name;stored.mkdir();(stored/"nested").mkdir();(stored/"a").write_bytes(b"exact regular")
  os.link(stored/"a",stored/"hardlink");(stored/"symlink").symlink_to("missing")
  (stored/"nested"/"literal 日本語").write_bytes(b"nested bytes")
  with (stored/"sparse").open("wb") as f:f.write(b"first");f.seek(1024*1024);f.write(b"tail")
  os.setxattr(stored/"a","user.payload",b"payload attr");os.setxattr(stored,"user.root",b"root attr")
  subprocess.run(["setfacl","-m",f"u:{os.getuid()}:r--",stored/"a"],check=True)
  info=infos/(name+".trashinfo")
  info.write_text("[Trash Info]\nPath="+urllib.parse.quote(str(original/(name+" displayed")))+"\nDeletionDate=2026-12-28T00:00:00\nX-Original=preserved exactly\n")
  info.chmod(0o640);os.setxattr(info,"user.info",b"metadata attribute")
  subprocess.run(["setfacl","-m",f"u:{os.getuid()}:r--",info],check=True)
  os.utime(info,ns=(1700000000123456789,1700000000234567890))
  return stored,info,dest/(name+" displayed")
 def record(stored):return dict(kind="trash",op="move",destination=receipt(dest),sources=rows(CORE,env,stored))
 stored,info,target=make("owned");initial=exact_info(info);record0=record(stored)
 if os.environ.get("MYFM_CROSS_MOVE_BASELINE")=="1":
  out,err=run_move(env,record0,False);assert b"same mount" in err and stored.is_dir() and info.is_file() and not target.exists()
  print("BASELINE_CROSS_MOUNT_MOVE_REJECTED");raise SystemExit(0)
 out,err=run_move(env,record0,True);assert not err,(out,err)
 assert b"trash-consumed 0" in out and not stored.exists() and not info.exists()
 assert (target/"a").read_bytes()==b"exact regular" and (target/"a").stat().st_ino==(target/"hardlink").stat().st_ino
 assert (target/"nested"/"literal 日本語").read_bytes()==b"nested bytes" and os.readlink(target/"symlink")=="missing"
 assert attrs(target/"a")["user.payload"]==b"payload attr" and "system.posix_acl_access" in attrs(target/"a")
 assert (target/"sparse").stat().st_blocks*512<(target/"sparse").stat().st_size
 assert not stages(trash) and not stages(dest)
 u=extract(out,"undo-trash-cross-mount ");assert u["metadata"]["text"].encode()==initial[0] and u["from"]==str(target)
 done=undo(env,u,True);extract(done.stdout,"cross-trash-undo-done ")
 assert not target.exists() and stored.is_dir() and exact_info(info)==initial
 assert (stored/"a").read_bytes()==b"exact regular" and (stored/"a").stat().st_ino==(stored/"hardlink").stat().st_ino
 assert attrs(stored/"a")["user.payload"]==b"payload attr" and "system.posix_acl_access" in attrs(stored/"a")
 assert not stages(trash) and not stages(dest)
 # Changed descendant with same logical size/mtime after publication must
 # reject Undo even though top-level directory identity is unchanged.
 stored2,info2,target2=make("stale");out,_=run_move(env,record(stored2),True);u2=extract(out,"undo-trash-cross-mount ")
 leaf=target2/"nested"/"literal 日本語";t=leaf.stat();leaf.write_bytes(b"changed data");os.utime(leaf,ns=(t.st_atime_ns,t.st_mtime_ns))
 q=undo(env,u2,False);assert b"tree changed since operation" in q.stderr,q.stderr
 assert leaf.read_bytes()==b"changed data" and not stored2.exists() and not info2.exists()
 # Independent live .trashinfo collision and malformed original metadata
 # receipt both refuse before outgoing target consumption.
 stored3,info3,target3=make("conflict");out,_=run_move(env,record(stored3),True);u3=extract(out,"undo-trash-cross-mount ")
 info3.write_bytes(b"independent metadata")
 q=undo(env,u3,False);assert target3.exists() and info3.read_bytes()==b"independent metadata" and not stored3.exists()
 info3.unlink()
 bad=dict(u3,metadata=dict(u3["metadata"],text="[Trash Info]\nPath=/different\nDeletionDate=2026-12-28T00:00:00\n"))
 q=undo(env,bad,False);assert target3.exists() and not stored3.exists() and not info3.exists()
 print("CROSS_MOUNT_TRASH_MOVE_WORKER_PASS exact durable paired Move/Undo; ACL/xattrs/hardlinks/sparse/symlink; stale digest and metadata collision refused")
