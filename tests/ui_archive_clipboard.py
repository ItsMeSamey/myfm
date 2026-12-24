"""Actual native Window archive Copy/Paste regression in an isolated Qt session."""
import io, os, pathlib, subprocess, tempfile, zipfile
root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI",root/"build/myfm"))
scratch=gui.resolve().parent.parent/".tmp";scratch.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=scratch,prefix="ui-archive-copy-") as tmp:
    p=pathlib.Path(tmp); src=p/"source"; dst=p/"dest"; src.mkdir(); dst.mkdir()
    inner=io.BytesIO()
    with zipfile.ZipFile(inner,"w") as z:
        z.writestr("deep/nested.txt","nested payload")
        z.writestr("deep/folder/child.txt","folder payload")
    outer=src/"outer.zip"
    with zipfile.ZipFile(outer,"w") as z: z.writestr("inner.zip",inner.getvalue())
    original=outer.read_bytes()
    env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get("MYFM_TEST_PLATFORM","offscreen"),XDG_CONFIG_HOME=str(p/"config"),XDG_STATE_HOME=str(p/"state"),XDG_DATA_HOME=str(p/"data"),XDG_CACHE_HOME=str(p/"cache"))
    r=subprocess.run([gui,src,"--archive-clipboard-test",dst],env=env,capture_output=True,text=True,timeout=20)
    assert r.returncode==0,(r.returncode,r.stderr)
    assert (dst/"nested.txt").read_text()=="nested payload"
    assert (dst/"folder/child.txt").read_text()=="folder payload"
    assert outer.read_bytes()==original
    assert set(a.name for a in dst.iterdir())=={"folder","nested.txt"}
    print(r.stderr.strip())
