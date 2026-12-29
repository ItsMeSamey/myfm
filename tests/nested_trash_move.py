"""Actual checked nested Move and dedicated Undo worker against owned Trash.
Use exact installed old core for negative baseline or built candidate for positive."""
import json, os, pathlib, signal, subprocess, tempfile, urllib.parse
ROOT=pathlib.Path(__file__).resolve().parents[1]
CORE=pathlib.Path(os.environ.get("MYFM_CORE",ROOT/"target/qa/myfm"))
(ROOT/".tmp").mkdir(exist_ok=True)
def ident(p):
 m=p.lstat();return ":".join(map(str,(m.st_dev,m.st_ino,m.st_ctime_ns//10**9,m.st_ctime_ns%10**9,m.st_size,m.st_mode)))
def dest_receipt(p):
 m=p.stat();fd=os.open(p,os.O_PATH|os.O_DIRECTORY)
 try:mount=next(line.split(":",1)[1].strip() for line in pathlib.Path(f"/proc/self/fdinfo/{fd}").read_text().splitlines() if line.startswith("mnt_id:"))
 finally:os.close(fd)
 return dict(path=str(p),dev=str(m.st_dev),ino=str(m.st_ino),mode=str(m.st_mode),mount=mount)
def advance(records,u):
 for r in records:
  if r["stored"]!=u["stored"] or r["root"]!=u["oldRoot"]:continue
  r["root"]=u["root"]
  if r["relative"].rpartition("/")[0]==u["relativeParent"] and r["parent"]==u["oldParent"]:r["parent"]=u["parent"]
def events(out,prefix):return [json.loads(line[len(prefix):]) for line in out.decode().splitlines() if line.startswith(prefix)]
with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="nested-trash-move-") as td:
 p=pathlib.Path(td);home=p/"home";home.mkdir();data=p/"data";files=data/"Trash/files";infos=data/"Trash/info";files.mkdir(parents=True);infos.mkdir()
 env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY="1")
 dest=p/"dest";dest.mkdir();original=p/"original";original.mkdir()
 root=files/"folder";root.mkdir();sub=root/"sub";sub.mkdir()
 info=infos/"folder.trashinfo";info.write_text("[Trash Info]\nPath="+urllib.parse.quote(str(original/"folder"))+"\nDeletionDate=2026-12-28T00:00:00\n")
 original_info=ident(info)
 (root/"direct").write_bytes(b"direct");(sub/"deep").write_bytes(b"deep");(root/"symlink").symlink_to("missing");(sub/"dir").mkdir();(sub/"dir/f").write_bytes(b"tree")
 def rows(*rel):
  e=next(e for e in json.loads(subprocess.check_output([CORE,"--core","trash-list"],env=env,timeout=5)) if e["file"]==str(root))
  args=[]
  for r in rel:args += [e["file"],e["identity"],r,ident(root/r),e["info_identity"]]
  return json.loads(subprocess.check_output([CORE,"--core","trash-transfer-describe-checked",*args],env=env,timeout=5))
 def run(rs,ok,destination=dest):
  rec=dict(kind="trash",op="move",destination=dest_receipt(destination),sources=rs)
  child=subprocess.Popen([CORE,"--core","virtual-drop-task"],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,start_new_session=True)
  try:
   child.stdin.write(json.dumps(rec).encode()+b"\n");child.stdin.flush();code=child.wait(timeout=20);out=child.stdout.read();err=child.stderr.read()
   assert (code==0)==ok,(code,out,err);return out,err
  finally:
   if child.poll() is None:os.killpg(child.pid,signal.SIGTERM);child.wait(timeout=5)
   child.stdin.close();child.stdout.close();child.stderr.close()
 rs=rows("direct","sub/deep","symlink","sub/dir")
 if os.environ.get("MYFM_NESTED_BASELINE")=="1":
  out,err=run(rs,False);assert b"complete Trash items" in err and not list(dest.iterdir()) and ident(info)==original_info
  print("BASELINE_NESTED_MOVE_REJECTED");raise SystemExit(0)
 # Stale root/leaf/info and duplicate/overlap reject before any worker mutation.
 (dest/"deep").write_bytes(b"conflict")
 run(rs,False);assert (root/"direct").is_file() and (dest/"deep").read_bytes()==b"conflict";(dest/"deep").unlink()
 (root/"unrelated").write_bytes(b"new root receipt")
 run(rs,False);assert not list(dest.iterdir());rs=rows("direct","sub/deep","symlink","sub/dir")
 (sub/"deep").write_bytes(b"changed")
 run(rs,False);assert not list(dest.iterdir());rs=rows("direct","sub/deep","symlink","sub/dir")
 bad=[dict(rs[0]),dict(rs[1],info="stale metadata")]
 run(bad,False);assert not list(dest.iterdir())
 # Complete same-mount multi-child move, including mixed direct/deep
 # parent identity updates and symlink/subtree. Root and metadata stay.
 out,err=run(rs,True);assert not err,(out,err)
 assert (dest/"direct").read_bytes()==b"direct" and (dest/"deep").read_bytes()==b"changed"
 assert (dest/"symlink").is_symlink() and os.readlink(dest/"symlink")=="missing" and (dest/"dir/f").read_bytes()==b"tree"
 assert root.is_dir() and sub.is_dir() and (root/"unrelated").read_bytes()==b"new root receipt" and ident(info)==original_info
 assert not any((data/"Trash").glob(".myfm-nested-move-*"))
 undo=[]
 for line in out.decode().splitlines():
  if line.startswith("nested-root-update "):advance(undo,json.loads(line[19:]))
  elif line.startswith("undo-trash-nested "):undo.append(json.loads(line[18:]))
 assert len(undo)==4 and len([l for l in out.splitlines() if l.startswith(b"trash-consumed ")])==4,out
 # LIFO undo uses exact root + parent receipts updated ONLY from worker
 # transitions. A conflict refuses without detaching target or overwriting.
 conflict=sub/"dir";conflict.mkdir();(conflict/"other").write_bytes(b"independent")
 stale=subprocess.run([CORE,"--core","undo-trash-nested",json.dumps(undo[-1])],env=env,capture_output=True,timeout=5)
 assert stale.returncode and (dest/"dir/f").read_bytes()==b"tree" and (conflict/"other").read_bytes()==b"independent"
 # Removing the conflict alters the exact parent stamp. Do not forge a
 # fresh receipt to undo it; instead run the valid undo chain on another
 # exact fixture/operation below. Existing moved data stays recoverable.
 assert ident(info)==original_info
 # Fresh independent root for valid exact inverse chain.
 root=files/"fresh";root.mkdir();sub=root/"sub";sub.mkdir()
 info=infos/"fresh.trashinfo";info.write_text("[Trash Info]\nPath="+urllib.parse.quote(str(original/"fresh"))+"\nDeletionDate=2026-12-28T00:00:00\n");original_info=ident(info)
 (root/"a").write_bytes(b"a");(sub/"b").write_bytes(b"b");(root/"c").write_bytes(b"c");(sub/"d").write_bytes(b"d")
 out,err=run(rows("a","sub/b","c","sub/d"),True);undo=[]
 for line in out.decode().splitlines():
  if line.startswith("nested-root-update "):advance(undo,json.loads(line[19:]))
  elif line.startswith("undo-trash-nested "):undo.append(json.loads(line[18:]))
 while undo:
  row=undo.pop()
  result=subprocess.run([CORE,"--core","undo-trash-nested",json.dumps(row)],env=env,capture_output=True,timeout=8)
  assert result.returncode==0,(row,result.stdout,result.stderr)
  updates=events(result.stdout,"nested-root-update ");assert len(updates)==1
  advance(undo,updates[0])
 assert (root/"a").read_bytes()==b"a" and (sub/"b").read_bytes()==b"b" and (root/"c").read_bytes()==b"c" and (sub/"d").read_bytes()==b"d"
 assert ident(info)==original_info and not any((data/"Trash").glob(".myfm-nested-move-*"))
 print("NESTED_TRASH_MOVE_PASS checked mixed sibling Move/Undo, parent metadata exact, stale/conflict no mutation, symlink/subtree")
