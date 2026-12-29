"""Genuine private distinct-mount nested Trash Move/Undo worker regressions."""
import json,os,pathlib,signal,subprocess,tempfile,urllib.parse
CORE=pathlib.Path(os.environ["MYFM_CORE"])
SOURCE=pathlib.Path(os.environ["MYFM_CROSS_VERIFY_SOURCE"]);DEST=pathlib.Path(os.environ["MYFM_CROSS_VERIFY_DEST"])
assert SOURCE==pathlib.Path("/fixture") and DEST==pathlib.Path("/cross")
assert not pathlib.Path("/dev/dri").exists() and not pathlib.Path("/dev/bus/usb").exists()
def ident(path):
 s=path.lstat();return ":".join(map(str,(s.st_dev,s.st_ino,s.st_ctime_ns//10**9,s.st_ctime_ns%10**9,s.st_size,s.st_mode)))
def receipt(path):
 s=path.stat();fd=os.open(path,os.O_PATH|os.O_DIRECTORY)
 try:mid=next(l.split(":",1)[1].strip() for l in pathlib.Path(f"/proc/self/fdinfo/{fd}").read_text().splitlines() if l.startswith("mnt_id:"))
 finally:os.close(fd)
 return dict(path=str(path),dev=str(s.st_dev),ino=str(s.st_ino),mode=str(s.st_mode),mount=mid)
assert receipt(SOURCE)["mount"]!=receipt(DEST)["mount"]
def info_snapshot(path):
 return ident(path),path.read_bytes(),{n:os.getxattr(path,n,follow_symlinks=False) for n in os.listxattr(path,follow_symlinks=False)}
def advance(records,update):
 for r in records:
  if r["stored"]!=update["stored"] or r["root"]!=update["oldRoot"]:continue
  r["root"]=update["root"]
  if r["relative"].rpartition("/")[0]==update["relativeParent"] and r["parent"]==update["oldParent"]:r["parent"]=update["parent"]
def events(out):
 undo=[]
 for line in out.decode().splitlines():
  if line.startswith("nested-root-update "):advance(undo,json.loads(line[19:]))
  elif line.startswith("undo-trash-nested-cross "):undo.append(json.loads(line[24:]))
  elif line.startswith("undo-trash-nested "):undo.append(json.loads(line[18:]))
 return undo
def run_move(env,rec,ok):
 child=subprocess.Popen([CORE,"--core","virtual-drop-task"],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
 try:
  child.stdin.write(json.dumps(rec).encode()+b"\n");child.stdin.flush()
  code=child.wait(timeout=25);out=child.stdout.read();err=child.stderr.read()
  assert (code==0)==ok,(code,out,err);return out,err
 finally:
  if child.poll() is None:os.killpg(child.pid,signal.SIGTERM);child.wait(timeout=5)
  child.stdin.close();child.stdout.close();child.stderr.close()
def run_undo(env,row,ok):
 if row.get("kind")=="nested-cross-trash":q=subprocess.run([CORE,"--core","undo-trash-nested-cross"],input=json.dumps(row).encode()+b"\n",env=env,capture_output=True,timeout=25)
 else:q=subprocess.run([CORE,"--core","undo-trash-nested",json.dumps(row)],env=env,capture_output=True,timeout=10)
 assert (q.returncode==0)==ok,(q.returncode,q.stdout,q.stderr)
 if not ok:return q
 updates=[json.loads(l[19:]) for l in q.stdout.decode().splitlines() if l.startswith("nested-root-update ")]
 assert len(updates)==1,q.stdout;return updates[0]
def stages(path):return list(path.glob(".myfm-cross-move-*"))
with tempfile.TemporaryDirectory(dir=SOURCE,prefix="nested-cross-src-") as a,tempfile.TemporaryDirectory(dir=DEST,prefix="nested-cross-dst-") as b:
 p=pathlib.Path(a);dest=pathlib.Path(b);home=p/"home";home.mkdir();data=p/"data";trash=data/"Trash";files=trash/"files";infos=trash/"info";files.mkdir(parents=True);infos.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY="1")
 same=p/"same";same.mkdir()
 def make(name):
  stored=files/name;stored.mkdir();(stored/"sub").mkdir()
  (stored/"a").write_bytes(b"direct a");(stored/"c").write_bytes(b"direct c");(stored/"sub/b").write_bytes(b"deep b");(stored/"sub/d").write_bytes(b"deep d")
  (stored/"sub/dir").mkdir();(stored/"sub/dir/item").write_bytes(b"tree item");os.link(stored/"sub/dir/item",stored/"sub/dir/hardlink")
  (stored/"sub/dir/symlink").symlink_to("missing")
  with (stored/"sub/dir/sparse").open("wb") as f:f.write(b"start");f.seek(1024*1024);f.write(b"end")
  os.setxattr(stored/"sub/dir/item","user.payload",b"payload exact")
  subprocess.run(["setfacl","-m",f"u:{os.getuid()}:r--",stored/"sub/dir/item"],check=True)
  info=infos/(name+".trashinfo");info.write_text("[Trash Info]\nPath="+urllib.parse.quote(str(p/name))+"\nDeletionDate=2026-12-28T00:00:00\nX-Raw=preserved\n")
  os.setxattr(info,"user.parent-info",b"exact metadata");subprocess.run(["setfacl","-m",f"u:{os.getuid()}:r--",info],check=True)
  return stored,info
 def rows(stored,*rel):
  e=next(v for v in json.loads(subprocess.check_output([CORE,"--core","trash-list"],env=env,timeout=5)) if v["file"]==str(stored))
  args=[]
  for r in rel:args += [e["file"],e["identity"],r,ident(stored/r),e["info_identity"]]
  return json.loads(subprocess.check_output([CORE,"--core","trash-transfer-describe-checked",*args],env=env,timeout=6))
 def record(stored,target,*rel):return dict(kind="trash",op="move",destination=receipt(target),sources=rows(stored,*rel))
 stored,info=make("owned");initial=info_snapshot(info)
 rec=record(stored,dest,"a","sub/b","c","sub/d","sub/dir")
 if os.environ.get("MYFM_NESTED_CROSS_BASELINE")=="1":
  out,err=run_move(env,rec,False);assert b"cross-mount Move unsupported" in err and not list(dest.iterdir()) and info_snapshot(info)==initial,(out,err)
  print("BASELINE_NESTED_CROSS_MOVE_REJECTED");raise SystemExit(0)
 # All selected targets prevalidated before first mutation.
 (dest/"b").write_bytes(b"independent conflict")
 run_move(env,rec,False);assert (stored/"a").is_file() and not (dest/"a").exists();(dest/"b").unlink()
 out,err=run_move(env,rec,True);assert not err,(out,err)
 undo=events(out);assert len(undo)==5 and all(u["kind"]=="nested-cross-trash" for u in undo),out
 assert len([l for l in out.splitlines() if l.startswith(b"trash-consumed ")])==5
 assert stored.is_dir() and (stored/"sub").is_dir() and not (stored/"a").exists() and not (stored/"sub/dir").exists()
 assert info_snapshot(info)==initial and not stages(dest) and not stages(trash)
 assert (dest/"a").read_bytes()==b"direct a" and (dest/"b").read_bytes()==b"deep b" and (dest/"dir/item").read_bytes()==b"tree item"
 assert (dest/"dir/item").stat().st_ino==(dest/"dir/hardlink").stat().st_ino and os.readlink(dest/"dir/symlink")=="missing"
 while undo:
  row=undo.pop();update=run_undo(env,row,True);advance(undo,update)
 assert info_snapshot(info)==initial and not list(dest.iterdir()) and not stages(trash)
 assert (stored/"a").read_bytes()==b"direct a" and (stored/"sub/b").read_bytes()==b"deep b" and (stored/"c").read_bytes()==b"direct c" and (stored/"sub/d").read_bytes()==b"deep d"
 assert (stored/"sub/dir/item").stat().st_ino==(stored/"sub/dir/hardlink").stat().st_ino and "system.posix_acl_access" in os.listxattr(stored/"sub/dir/item")
 # Mixed same/cross batches share exact root/parent transition receipts.
 first=events(run_move(env,record(stored,same,"a"),True)[0]);assert len(first)==1 and "kind" not in first[0]
 out,_=run_move(env,record(stored,dest,"c"),True)
 for line in out.decode().splitlines():
  if line.startswith("nested-root-update "):advance(first,json.loads(line[19:]))
 second=events(out);assert len(second)==1
 update=run_undo(env,second[0],True);advance(first,update);run_undo(env,first[0],True)
 assert info_snapshot(info)==initial and (stored/"a").read_bytes()==b"direct a" and (stored/"c").read_bytes()==b"direct c"
 assert not list(same.iterdir()) and not list(dest.iterdir())
 # Stale parent metadata rejects original displayed receipt before staging.
 stale,stale_info=make("stale");rec=record(stale,dest,"a");stale_info.write_bytes(stale_info.read_bytes()+b"Other=changed\n")
 run_move(env,rec,False);assert (stale/"a").exists() and not (dest/"a").exists()
 # Published subtree change with unchanged root/mtime is not undoable.
 stale,stale_info=make("undo-stale");before=info_snapshot(stale_info)
 out,_=run_move(env,record(stale,dest,"sub/dir"),True);u=events(out)[0]
 leaf=dest/"dir/item";t=leaf.stat();leaf.write_bytes(b"other data");os.utime(leaf,ns=(t.st_atime_ns,t.st_mtime_ns))
 q=run_undo(env,u,False);assert b"tree changed since operation" in q.stderr,q.stderr
 assert leaf.read_bytes()==b"other data" and not (stale/"sub/dir").exists() and info_snapshot(stale_info)==before
 print("NESTED_CROSS_MOUNT_TRASH_WORKER_PASS siblings/mixed Undo exact parent metadata, hardlinks/ACL/sparse/symlink, stale/conflict refused")
