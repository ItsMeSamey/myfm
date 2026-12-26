"""Single bounded grouped fallback export, no mount or real user data.

Optional MYFM_ARCHIVE_GROUP_TEST_TMP points to private RAM scratch.
"""
import io,json,os,pathlib,signal,subprocess,tempfile,time,urllib.parse,zipfile
repo=pathlib.Path(__file__).resolve().parents[1]
core=pathlib.Path(os.environ.get("MYFM_CORE",repo/"target/release/myfm-core"))
base=pathlib.Path(os.environ.get("MYFM_ARCHIVE_GROUP_TEST_TMP",repo/".tmp"))
def enc(value):return urllib.parse.quote(str(value),safe="")
def stamp(path):
    s=path.stat()
    return ":".join(map(str,(s.st_dev,s.st_ino,s.st_ctime_ns//10**9,s.st_ctime_ns%10**9,s.st_size,s.st_mtime_ns//10**9,s.st_mtime_ns%10**9)))
def pin(path):
    s=path.stat();return f"{s.st_dev}:{s.st_ino}"
def rows(outer,selection,identity=None):
    root="archive:/"+enc(outer)+"!/"+enc("dir/inner !.zip")+"!/"
    return [json.dumps({"uri":root+enc(name),"kind":kind,"identity":identity or stamp(outer)}) for name,kind in selection]
def cmd(dest,selection,byte_limit=17,node_limit=6,identity=None):
    return [core,"archive-export-group",dest,str(byte_limit),str(node_limit),identity or pin(dest),*selection]
with tempfile.TemporaryDirectory(dir=base,prefix="archive-group-export-") as td:
    p=pathlib.Path(td)
    outer=p/"outer %!.zip";inner=io.BytesIO()
    with zipfile.ZipFile(inner,"w",compression=zipfile.ZIP_DEFLATED) as z:
        z.writestr("deep/alpha %.txt",b"alpha")
        z.writestr("deep/folder/sub/child.txt",b"nested")
        z.writestr("deep/empty/","")
        z.writestr("deep/second 日本語.txt",b"second")
        z.writestr("elsewhere/not-selected.txt",b"not selected")
    with zipfile.ZipFile(outer,"w") as z:z.writestr("dir/inner !.zip",inner.getvalue())
    original=outer.read_bytes();identity=stamp(outer)
    selection=rows(outer,[("deep/alpha %.txt","file"),("deep/folder","directory"),("deep/empty","directory"),("deep/second 日本語.txt","file")])
    def dest(name):
        d=p/name;d.mkdir(mode=0o700);return d
    def reject(d,sel=selection,**kw):
        before={x.name:x.read_bytes() for x in d.iterdir() if x.is_file()}
        result=subprocess.run(cmd(d,sel,**kw),capture_output=True,timeout=15)
        assert result.returncode!=0 and not result.stdout,(result.returncode,result.stdout,result.stderr)
        assert {x.name:x.read_bytes() for x in d.iterdir() if x.is_file()}==before
        assert set(x.name for x in d.iterdir())==set(before),list(d.iterdir())
    good=dest("good")
    r=subprocess.run(cmd(good,selection),capture_output=True,timeout=15)
    assert r.returncode==0 and r.stdout==b"17 6\n",(r.returncode,r.stdout,r.stderr)
    assert (good/"alpha %.txt").read_bytes()==b"alpha"
    assert (good/"folder/sub/child.txt").read_bytes()==b"nested"
    assert (good/"empty").is_dir() and not list((good/"empty").iterdir())
    assert (good/"second 日本語.txt").read_bytes()==b"second"
    assert set(x.name for x in good.iterdir())=={"alpha %.txt","folder","empty","second 日本語.txt"}
    assert stamp(outer)==identity and outer.read_bytes()==original
    reject(dest("byte-limit"),byte_limit=16)
    reject(dest("node-limit"),node_limit=5)
    reject(dest("missing"),selection+rows(outer,[("deep/missing","file")]))
    reject(dest("duplicate"),selection+[selection[0]])
    reject(dest("mixed-directory"),selection+rows(outer,[("elsewhere/not-selected.txt","file")]))
    collision=dest("collision");(collision/"second 日本語.txt").write_bytes(b"sentinel")
    reject(collision)
    stale_parent=dest("stale-parent");old_pin=pin(stale_parent);stale_parent.rename(p/"held")
    stale_parent.mkdir(mode=0o700);reject(stale_parent,identity=old_pin)
    assert not list((p/"held").iterdir())
    link=p/"symlink-parent";link.symlink_to(stale_parent,target_is_directory=True)
    reject(link,identity=pin(stale_parent))
    moved=p/"old-outer.zip";outer.rename(moved);outer.write_bytes(original)
    reject(dest("stale-source"));assert moved.read_bytes()==original
    print("ARCHIVE_GROUP_EXPORT_PASS exact nested group, byte/node caps, missing/duplicate/mixed, no-clobber, stale parent/source and symlink",flush=True)

    if os.environ.get("MYFM_TEST_ARCHIVE_GROUP_CANCEL")!="1":
        raise SystemExit(0) # explicit higher-volume private cancellation fixture
    # Real group worker, not a simulated callback. A nested directory
    # contains enough small entries to leave a deterministic observation
    # window after its private stage appears. Freeze the exact subprocess
    # while its staging exists, send cooperative SIGTERM, resume and
    # require a clean failure and complete private stage retirement.
    cancel_inner=io.BytesIO()
    with zipfile.ZipFile(cancel_inner,"w",compression=zipfile.ZIP_DEFLATED) as z:
        for i in range(3000):z.writestr(f"deep/many/item-{i:04d}",b"cancel-fixture")
    cancel_outer=p/"cancel.zip"
    with zipfile.ZipFile(cancel_outer,"w") as z:z.writestr("dir/inner !.zip",cancel_inner.getvalue())
    target=dest("cancel-target")
    proc=subprocess.Popen(cmd(target,rows(cancel_outer,[("deep/many","directory")]),byte_limit=100000,node_limit=6000),
                          stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    stopped=False
    try:
        deadline=time.monotonic()+10
        while proc.poll() is None and time.monotonic()<deadline:
            if any((stage/"many").is_dir() for stage in target.glob(".myfm-extract-*")):
                proc.send_signal(signal.SIGSTOP)
                while proc.poll() is None and time.monotonic()<deadline:
                    status=pathlib.Path(f"/proc/{proc.pid}/status").read_text()
                    if any(line.startswith("State:") and line.split()[1]=="T" for line in status.splitlines()):
                        stopped=True;break
                    time.sleep(.001)
                break
            time.sleep(.001)
        assert stopped and proc.poll() is None,"worker was not observed in live private staging"
        assert any(target.glob(".myfm-extract-*")) and not (target/"many").exists()
        proc.send_signal(signal.SIGTERM);proc.send_signal(signal.SIGCONT);stopped=False
        stdout,stderr=proc.communicate(timeout=15)
        assert proc.returncode!=0 and not stdout and b"Archive operation cancelled" in stderr,(proc.returncode,stdout,stderr)
        assert not list(target.iterdir()),list(target.iterdir())
        print("ARCHIVE_GROUP_CANCEL_PASS exact stopped native staging, cooperative cancel, no exported paths or residual stage",flush=True)
    finally:
        if proc.poll() is None:
            if stopped:proc.send_signal(signal.SIGCONT)
            proc.terminate()
            try:proc.wait(timeout=3)
            except subprocess.TimeoutExpired:proc.kill();proc.wait()
