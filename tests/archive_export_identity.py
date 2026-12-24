"""Focused fallback drag export identity, without unrelated archive fixtures."""
import io,os,pathlib,subprocess,tempfile,urllib.parse,zipfile
root=pathlib.Path(__file__).resolve().parents[1]
core=pathlib.Path(os.environ.get("MYFM_CORE",root/"target/release/myfm-core"))
def stamp(path):
 st=path.stat()
 return ":".join(map(str,(st.st_dev,st.st_ino,st.st_ctime_ns//10**9,st.st_ctime_ns%10**9,st.st_size,st.st_mtime_ns//10**9,st.st_mtime_ns%10**9)))
def enc(value):return urllib.parse.quote(str(value),safe="")
with tempfile.TemporaryDirectory(dir=root/".tmp",prefix="export-identity-") as tmp:
 p=pathlib.Path(tmp);chosen=p/"selected.zip";inner=io.BytesIO()
 with zipfile.ZipFile(inner,"w") as z:z.writestr("deep/nested.txt","nested hello")
 with zipfile.ZipFile(chosen,"w") as z:z.writestr("dir/inner.zip",inner.getvalue())
 old=stamp(chosen)
 replacement=p/"replacement.zip";replacement.write_bytes(chosen.read_bytes());replacement.replace(chosen)
 uri="archive:/"+enc(chosen)+"!/"+enc("dir/inner.zip")+"!/"
 for member,kind in [("deep/nested.txt","file"),("deep","directory")]:
  dest=p/("stale-"+kind)
  def export(identity):
   return subprocess.run([core,"archive-export",uri+enc(member),dest,kind,"12","2",identity],capture_output=True,timeout=15)
  stale=export(old);assert stale.returncode and b"changed" in stale.stderr and not dest.exists(),stale.stderr
  live=export(stamp(chosen));assert live.returncode==0,live.stderr
  result=dest if kind=="file" else dest/"nested.txt"
  assert result.read_text()=="nested hello"
 print("Fallback archive file/directory export rejects stale selected inode, preserves current export PASS")
