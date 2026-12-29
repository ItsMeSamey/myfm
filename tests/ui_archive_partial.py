"""Private native archive publication followed by deterministic checked Trash failure."""
import os
import pathlib
import subprocess
import tempfile
import zipfile

root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get("MYFM_GUI", root/"build/qa/myfm")).resolve()
with tempfile.TemporaryDirectory(dir=root/".tmp", prefix="archive-partial-") as tmp:
    p=pathlib.Path(tmp)
    fixture=p/"fixture";fixture.mkdir();(fixture/"other").mkdir()
    home=p/"home";home.mkdir()
    data=p/"data";data.mkdir()
    # A regular file at the private Trash root cannot be admitted as a
    # checked Trash directory. No real Trash roots are inspected.
    (data/"Trash").write_bytes(b"fixture prevents checked Trash admission")
    with zipfile.ZipFile(fixture/"partial.zip","w") as z:
        z.writestr("published.txt",b"published despite failed Trash")
    env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(p/"config"),
             XDG_STATE_HOME=str(p/"state"),XDG_CACHE_HOME=str(p/"cache"),
             XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY="1",GIO_USE_VFS="local",
             MYFM_ARCHIVE_PARTIAL_FIXTURE=str(fixture),
             QT_QPA_PLATFORM=os.environ.get("MYFM_TEST_PLATFORM","offscreen"))
    r=subprocess.run([gui,fixture,"--archive-partial-ui-test"],env=env,capture_output=True,text=True,timeout=25)
    assert r.returncode==0 and "ARCHIVE_PARTIAL_RECONCILE PASS" in r.stderr,(r.returncode,r.stderr)
    assert (fixture/"partial.zip").is_file()
    assert (fixture/"published.txt").read_bytes()==b"published despite failed Trash"
    assert (data/"Trash").read_bytes()==b"fixture prevents checked Trash admission"
    assert not list(fixture.glob(".myfm-extract-*"))
    print(r.stderr.strip().splitlines()[-1])
