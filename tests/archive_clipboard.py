"""Virtual archive copy: single streaming selection, exact source version, no clobber."""
import io, json, os, pathlib, subprocess, tempfile, urllib.parse, zipfile
root = pathlib.Path(__file__).resolve().parents[1]
core = pathlib.Path(os.environ.get("MYFM_CORE", root / "target/qa/myfm"))
def enc(s):
    return urllib.parse.quote(str(s), safe="")
def identity(p):
    st = p.stat()
    return ":".join(map(str, [st.st_dev, st.st_ino, st.st_ctime_ns//10**9, st.st_ctime_ns%10**9, st.st_size, st.st_mtime_ns//10**9, st.st_mtime_ns%10**9]))
def row(p, nesting, name, kind):
    uri = "archive:/" + enc(p) + "!/" + "".join(enc(n) + "!/" for n in nesting) + enc(name)
    return json.dumps({"uri": uri, "kind": kind, "identity": identity(p)})
def paste(dest, *rows, good=True):
    r = subprocess.run([core,"--core", "archive-transfer-paste", dest, *rows], capture_output=True, text=True, timeout=15)
    assert (r.returncode == 0) == good, (r.returncode, r.stdout, r.stderr)
    assert not list(dest.glob(".myfm-extract-*")), list(dest.iterdir())
    return r
with tempfile.TemporaryDirectory(dir=root/".tmp", prefix="archive-copy-") as tmp:
    p = pathlib.Path(tmp)
    outer = p/"some ! %.zip"
    nested = io.BytesIO()
    with zipfile.ZipFile(nested, "w", compression=zipfile.ZIP_DEFLATED) as z:
        z.writestr("deep/text 日本語.txt", "payload")
        z.writestr("deep/folder/sub/file.txt", "nested folder payload")
        z.writestr("deep/empty/", "")
        z.writestr("deep/second.txt", "second")
    with zipfile.ZipFile(outer, "w") as z:
        z.writestr("a/inner !.zip", nested.getvalue())
    stamp = identity(outer)
    dest = p/"dest"; dest.mkdir()
    rows = [row(outer, ["a/inner !.zip"], "deep/"+name, kind) for name, kind in [
        ("text 日本語.txt", "file"), ("folder", "directory"), ("empty", "directory"), ("second.txt", "file")]]
    r = paste(dest, *rows)
    assert (dest/"text 日本語.txt").read_text() == "payload"
    assert (dest/"folder/sub/file.txt").read_text() == "nested folder payload"
    assert (dest/"empty").is_dir() and (dest/"second.txt").read_text() == "second"
    assert identity(outer) == stamp and "undo-copy " in r.stdout
    dest2 = p/"partial"; dest2.mkdir()
    (dest2/"second.txt").write_text("sentinel")
    paste(dest2, *rows, good=False)
    assert (dest2/"second.txt").read_text() == "sentinel"
    assert (dest2/"text 日本語.txt").read_text() == "payload"
    route=json.loads(rows[0])["uri"].rsplit("!/",1)[0]+"!/"+enc("deep")
    ok_scan=subprocess.run([core,"--core","scan",route,stamp],capture_output=True,timeout=15)
    assert ok_scan.returncode==0,ok_scan.stderr
    dest3 = p/"stale"; dest3.mkdir()
    outer.rename(p/"old.zip")
    outer.write_bytes((p/"old.zip").read_bytes())
    stale_scan=subprocess.run([core,"--core","scan",route,stamp],capture_output=True,timeout=15)
    assert stale_scan.returncode!=0 and not stale_scan.stdout
    paste(dest3, *rows, good=False)
    assert not list(dest3.iterdir())
    dest4 = p/"unsafe"; dest4.mkdir()
    bad = p/"bad.zip"
    with zipfile.ZipFile(bad, "w") as z:
        z.writestr("folder/good", "good")
        z.writestr("../escape", "bad")
    paste(dest4, row(bad, [],"folder","directory"), good=False)
    assert not list(dest4.iterdir()) and not (p/"escape").exists()
    duplicate = p/"duplicate.zip"
    with zipfile.ZipFile(duplicate, "w") as z:
        z.writestr("same","first")
        z.writestr("same","second")
    paste(dest4, row(duplicate, [],"same","file"), good=False)
    assert not list(dest4.iterdir())
print("Virtual archive selection: multiple nested files/folders, collision, stale source and invalid archive safety passed")
