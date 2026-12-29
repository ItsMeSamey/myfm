"""Actual thumbnail pixels via private nested MyWM, no product rebuild.

Invoke only inside an isolated mount/PID/network namespace with owned RAM
scratch and exact prebuilt GUI/core/WM/Weston. The existing private DnD
points hook provides coordinates only; thumbnails are rendered normally.
On an affected build, the in-place result is reported before the test
fails so atomic replacement and explicit Refresh remain distinguishable.
"""
from qa_bundle import install_gui
import argparse
import hashlib
import json
import os
import pathlib
import stat
import struct
import subprocess
import time
import zlib

from native_myfm_dnd import Desktop, wait

RED = (235, 27, 23)
BLUE = (24, 40, 235)
GREEN = (20, 215, 40)
COLORS = {"red": RED, "blue": BLUE, "green": GREEN}


def png(color):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    # Uncompressed deflate makes all three replacement PNGs the same size.
    size = 96
    data = (b"\0" + bytes(color) * size) * size
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(data, 0)) + chunk(b"IEND", b"")


def pixels(path, x, ys):
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n" and len(data) <= 16 * 1024 * 1024
    off = 8
    compressed = bytearray()
    while off + 12 <= len(data):
        n = struct.unpack_from(">I", data, off)[0]
        tag, blob = data[off+4:off+8], data[off+8:off+8+n]
        assert off+n+12 <= len(data)
        off += n+12
        if tag == b"IHDR":
            width, height, bits, color, _, _, interlace = struct.unpack(">IIBBBBB", blob)
            assert bits == 8 and color in (2, 6) and not interlace
            assert 0 <= x < width <= 4096 and 0 <= min(ys) <= max(ys) < height <= 4096
        elif tag == b"IDAT":
            compressed.extend(blob)
        elif tag == b"IEND":
            break
    components = 3 if color == 2 else 4
    stride = width * components
    expected = (stride+1) * height
    decode = zlib.decompressobj()
    raw = decode.decompress(compressed, expected+1)
    assert len(raw) == expected and decode.eof and not decode.unconsumed_tail
    prev = bytearray(stride)
    result = []
    wanted = set(ys)
    for y in range(max(ys)+1):
        start = y*(stride+1)
        filter_type = raw[start]
        row = bytearray(raw[start+1:start+1+stride])
        assert filter_type <= 4
        if filter_type:
            for i in range(stride):
                a = row[i-components] if i >= components else 0
                b = prev[i]
                c = prev[i-components] if i >= components else 0
                if filter_type == 1:
                    predictor = a
                elif filter_type == 2:
                    predictor = b
                elif filter_type == 3:
                    predictor = (a+b)//2
                else:
                    p = a+b-c
                    pa, pb, pc = abs(p-a), abs(p-b), abs(p-c)
                    predictor = a if pa <= pb and pa <= pc else b if pb <= pc else c
                row[i] = (row[i] + predictor) & 255
        if y in wanted:
            result.append((y, tuple(row[x*components:x*components+3])))
        prev = row
    return result, hashlib.sha256(data).hexdigest()


def classify(rgb):
    return next((name for name, color in COLORS.items() if max(abs(a-b) for a,b in zip(rgb,color)) <= 25), None)


def run(a):
    root = a.root
    assert root.is_absolute() and root.resolve() == root and root.is_dir() and not any(root.iterdir())
    assert stat.S_IMODE(root.stat().st_mode) == 0o700 and root.stat().st_uid == os.getuid()
    for kind in ("pid", "mnt", "net"):
        assert os.readlink("/proc/self/ns/"+kind) != getattr(a,"parent_"+kind)
    assert not any(pathlib.Path(p).exists() for p in ("/dev/dri","/dev/nvidiactl","/dev/snd","/dev/bus/usb","/dev/fuse"))
    assert all(p.is_absolute() and p.is_file() for p in (a.gui,a.core,a.wm))
    install = root/"install";(install/"build").mkdir(parents=True);(install/"target/release").mkdir(parents=True)
    exe = install/"build/myfm";install_gui(a.gui,exe)
    worker = install/"target/release/myfm-core"
    worker.write_text("#!/usr/bin/python3\n"+'''import os,sys
assert sys.argv[1]=="--core";a=sys.argv[2:]
if a in (["devices"],["mtp-detect"]): print("[]");sys.exit(0)
if not a or a[0].startswith("mtp-") or a[0] in ("open","open-with") or (a[0]=="scan" and len(a)>1 and a[1].startswith("mtp:/")):sys.exit(92)
if a[0]=="scan" and len(a)>1 and a[1]==os.environ["THUMBNAIL_TEST_DIRECTORY"]:
    with open(os.environ["THUMBNAIL_SCAN_AUDIT"],"a") as f:f.write("scan\\n")
os.execv(os.environ["THUMBNAIL_REAL_CORE"],[os.environ["THUMBNAIL_REAL_CORE"],"--core",*a])
''')
    worker.chmod(0o700)
    local = root/"contents";local.mkdir(mode=0o700)
    image = local/"sample.png"
    image.write_bytes(png(RED))
    d = Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
    try:
        scan_audit=root/"scan-audit.log"
        env = dict(d.env,MYFM_PRIVATE_DRAG_TEST="1",MYFM_PRIVATE_DND_ROOT=str(root),
                   MYFM_TEST_TRASH_HOME_ONLY="1",MYFM_TEST_DISABLE_STREAM_DRAG="1",THUMBNAIL_REAL_CORE=str(a.core),
                   THUMBNAIL_TEST_DIRECTORY=str(local),THUMBNAIL_SCAN_AUDIT=str(scan_audit))
        for key,name in (("HOME","app-home"),("XDG_CONFIG_HOME","app-config"),("XDG_DATA_HOME","app-data"),
                         ("XDG_CACHE_HOME","app-cache"),("XDG_STATE_HOME","app-state"),("TMPDIR","app-tmp")):
            p=root/name;p.mkdir(mode=0o700);env[key]=str(p)
        # "folder" is the existing coordinate-only fixture route, which
        # matches a displayed item name without selecting or activating it.
        points=root/"points";points.mkdir(mode=0o700)
        client=d.client(exe,str(local),env,dict(ready=str(points/"app-points.json"),kind="folder",
                          tag="thumbnail-fixture",names=[],destination="",label=image.name))
        d.ipc("focus",id=client[1])
        offset=None

        def shot():
            nonlocal offset
            x,y=d.geometry(client,"target")
            capture=d.ipc("screenshot")["capture_id"]
            original=pathlib.Path(wait(lambda:d.ipc("screenshot_result",capture_id=capture).get("path"),
                                        "private thumbnail screenshot",timeout=5))
            assert original.is_absolute() and not original.is_symlink()
            path=original.resolve()
            assert path==original and path.is_file() and path.is_relative_to(root/"wm-home")
            ys=[y+offset] if offset is not None else [y-24,y-12,y]
            samples,sha=pixels(path,x,ys)
            # Private screenshot only; capture bytes need not survive.
            path.unlink()
            if offset is None:
                for py,rgb in samples:
                    if classify(rgb)=="red":
                        offset=py-y
                        return "red",rgb,sha
                return None,samples,sha
            return classify(samples[0][1]),samples[0][1],sha

        def observed(expected, label, tries=3):
            result=None
            for _ in range(tries):
                time.sleep(.55)
                result=shot()
                if result[0]==expected:
                    break
            print("THUMBNAIL_PIXEL",label,json.dumps(result),flush=True)
            return result

        def scan_count():
            lines=scan_audit.read_text().splitlines() if scan_audit.exists() else []
            assert all(line=="scan" for line in lines)
            return len(lines)
        counts={}
        first=observed("red","initial")
        assert first[0]=="red",first
        counts["initial"]=scan_count();assert counts["initial"]>0

        def overwrite_bytes(data,label="THUMBNAIL_MUTATION same-inode"):
            old=image.stat();parent=local.stat()
            with image.open("r+b") as f:
                assert old.st_size==len(data)
                assert f.write(data)==len(data)
            new=image.stat()
            assert (old.st_dev,old.st_ino,old.st_size)==(new.st_dev,new.st_ino,new.st_size)
            assert old.st_mtime_ns!=new.st_mtime_ns and local.stat().st_mtime_ns==parent.st_mtime_ns
            assert image.read_bytes()==data
            print(label,json.dumps({"dev":new.st_dev,"ino":new.st_ino,"size":new.st_size,
                  "mtime_changed":True,"parent_mtime_unchanged":True,"sha256":hashlib.sha256(data).hexdigest()}),flush=True)
        def overwrite(color):
            overwrite_bytes(png(color))

        overwrite(BLUE)
        inplace=observed("blue","same-inode-in-place")
        counts["in_place"]=scan_count();assert counts["in_place"]==counts["initial"],counts
        # Continue after this expected old-build failure to distinguish it
        # from structural replacement or explicit Refresh behaviour.
        old=image.stat();tmp=local/".replacement.png"
        green=png(GREEN)
        with tmp.open("xb") as f:assert f.write(green)==len(green)
        os.replace(tmp,image)
        replaced=image.stat()
        assert replaced.st_ino!=old.st_ino and replaced.st_size==old.st_size and image.read_bytes()==green
        print("THUMBNAIL_MUTATION atomic",json.dumps({"old_ino":old.st_ino,"new_ino":replaced.st_ino,
              "size":replaced.st_size,"sha256":hashlib.sha256(green).hexdigest()}),flush=True)
        atom=observed("green","atomic-replace")
        counts["atomic"]=scan_count()
        overwrite(BLUE)
        before=observed("blue","before-manual-refresh",tries=2)
        counts["before_manual"]=scan_count();assert counts["before_manual"]==counts["atomic"],counts
        # Native F5 (Linux KEY_F5=63), not a synthetic Qt callback.
        d.ipc("key",code=63,pressed=True);d.ipc("key",code=63,pressed=False)
        manual=observed("blue","manual-refresh")
        # On the fixed build its pixels are already blue; independently
        # wait for the normal explicit Refresh's actual scan to be issued.
        wait(lambda:scan_count()>counts["before_manual"],"explicit Refresh scan")
        counts["manual"]=scan_count()
        result={"initial":first[0],"in_place":inplace[0],"atomic":atom[0],"before_manual":before[0],"manual":manual[0]}
        print("THUMBNAIL_INVALIDATION_RESULT "+json.dumps(result,sort_keys=True),flush=True)
        assert atom[0]=="green" and manual[0]=="blue",result
        assert inplace[0]=="blue" and before[0]=="blue",("same-inode thumbnail stale",result)
        # A corrupt image must retire its old successful pixmap and cache
        # a failed decode; fixing the same inode must retry that null entry.
        # The original in-place/manual controls above remain unchanged.
        overwrite_bytes(b"\0"*len(png(RED)),"THUMBNAIL_NEGATIVE_MUTATION corrupt")
        failed=observed(None,"failed-decode")
        assert failed[0] is None,failed
        settled=observed(None,"failed-decode-stable",tries=1)
        assert settled[0] is None,settled
        counts["failed_decode"]=scan_count();assert counts["failed_decode"]==counts["manual"],counts
        overwrite_bytes(png(RED),"THUMBNAIL_NEGATIVE_MUTATION repair")
        repaired=observed("red","repair-failed-decode")
        assert repaired[0]=="red",repaired
        counts["repair"]=scan_count();assert counts["repair"]==counts["failed_decode"],counts
        print("THUMBNAIL_SCAN_COUNTS "+json.dumps(counts,sort_keys=True),flush=True)
        print("NATIVE_THUMBNAIL_FAILED_DECODE_RECOVERY_PASS",flush=True)
        d.stop(client)
        print("NATIVE_THUMBNAIL_INVALIDATION_PASS",flush=True)
    finally:
        d.close()


def main():
    p=argparse.ArgumentParser()
    for name in ("root","gui","core","wm","weston"):p.add_argument("--"+name,type=pathlib.Path,required=True)
    for name in ("pid","mnt","net"):p.add_argument("--parent-"+name,required=True)
    run(p.parse_args())


if __name__=="__main__":main()
