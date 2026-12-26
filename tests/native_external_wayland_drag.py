#!/usr/bin/env python3
"""Real external Qt Wayland URI-list copy/move in both directions.

Requires isolated bwrap runtime (no physical devices/network/user bus), exact
package GUI/core, private nested MyWM, Weston, and the small compiled peer.
The MyFM test hook reports widget coordinates only; all drag events are native
pointer/button/key events in the private compositor.
"""
import json
import hashlib
import io
import zipfile
import os
from pathlib import Path
import re
import shlex
import socket
import subprocess
import sys
import time
import urllib.parse
from private_document_portal import PrivateDocumentPortal

root, gui, core, wm, peer, weston = [Path(a).resolve() for a in sys.argv[1:]]
assert root.is_dir() and all(p.is_file() for p in (gui, core, wm, peer))
assert os.environ.get("MYFM_TEST_PARENT_MNT_NS") != os.readlink("/proc/self/ns/mnt")
assert os.environ.get("MYFM_TEST_PARENT_MNT_NS")
assert os.environ.get("MYFM_TEST_PARENT_PID_NS") != os.readlink("/proc/self/ns/pid")
assert os.environ.get("MYFM_TEST_PARENT_PID_NS")
assert not any(Path(p).exists() for p in ("/dev/dri", "/dev/snd", "/dev/nvidiactl", "/dev/bus/usb"))
runtime=root/"runtime"
for name in ("runtime","home","config","cache","state","data","tmp"):
    (root/name).mkdir(mode=0o700,exist_ok=True)
env=dict(os.environ,HOME=str(root/"home"),XDG_RUNTIME_DIR=str(runtime),
         XDG_CONFIG_HOME=str(root/"config"),XDG_CACHE_HOME=str(root/"cache"),
         XDG_STATE_HOME=str(root/"state"),XDG_DATA_HOME=str(root/"data"),
         TMPDIR=str(root/"tmp"),QT_QPA_PLATFORM="wayland",QT_WAYLAND_DISABLE_WINDOWDECORATION="1",
         DBUS_SESSION_BUS_ADDRESS=f"unix:path={runtime}/nonexistent-session",
         DBUS_SYSTEM_BUS_ADDRESS=f"unix:path={runtime}/nonexistent-system",
         LIBGL_ALWAYS_SOFTWARE="1",LP_NUM_THREADS="1",
         __EGL_VENDOR_LIBRARY_FILENAMES="/usr/share/glvnd/egl_vendor.d/50_mesa.json",
         MYFM_PRIVATE_DRAG_TEST="1",MYFM_PRIVATE_DND_ROOT=str(root))
for key in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","QT_QPA_PLATFORMTHEME","QT_STYLE_OVERRIDE","XAUTHORITY","WAYLAND_DEBUG"):
    env.pop(key,None)
raw_mode=os.environ.get("MYFM_TEST_RAW_URI_PEER")=="1"
archive_late_open=os.environ.get("MYFM_TEST_ARCHIVE_LATE_OPEN")=="1"
if archive_late_open:
    assert raw_mode and os.environ.get("MYFM_TEST_EXTERNAL_CASES")=="out-archive-nested"
trace_in_move=os.environ.get("MYFM_TEST_TRACE_IN_MOVE")=="1"
if trace_in_move:
    assert not raw_mode and (not os.environ.get("MYFM_TEST_EXTERNAL_CASES") or "in-move" in os.environ["MYFM_TEST_EXTERNAL_CASES"].split(","))
portal=None
if not raw_mode:
    portal=PrivateDocumentPortal(root,env,os.environ["MYFM_TEST_PARENT_PID_NS"],os.environ["MYFM_TEST_PARENT_MNT_NS"])
    env.update(DBUS_SESSION_BUS_ADDRESS=portal.env["DBUS_SESSION_BUS_ADDRESS"],
               DBUS_SYSTEM_BUS_ADDRESS=portal.env["DBUS_SYSTEM_BUS_ADDRESS"])
else:
    assert not Path("/dev/fuse").exists(),"Raw URI fixture does not need FUSE"
processes=[]
logs=[]
def launch(args,childenv,tag):
    log=open(root/f"{tag}.log","w");logs.append(log)
    p=subprocess.Popen(args,env=childenv,stdout=log,stderr=subprocess.STDOUT)
    processes.append(p);return p
def stop(p):
    if p.poll() is None:
        p.terminate()
        try:p.wait(4)
        except subprocess.TimeoutExpired:p.kill();p.wait()
def wait(fn,description,timeout=12):
    until=time.monotonic()+timeout
    while time.monotonic()<until:
        v=fn()
        if v:return v
        time.sleep(.035)
    raise AssertionError(f"timeout: {description}")
def readjson(path):
    try:return json.loads(path.read_text())
    except (OSError,ValueError):return None

def finished_wire(source_path,target_path,source_actions,target_finishes=False):
    # The peer can publish exact bytes inside its drop callback before
    # Qt's native finish request/response has reached the client logs.
    # Keep the real protocol receipt, but wait boundedly for its delivery.
    def complete():
        source=source_path.read_text(errors="replace")
        target=target_path.read_text(errors="replace")
        if (re.search(r"wl_data_source[#@]\d+\.set_actions\("+source_actions+r"\)",source)
                and ".dnd_finished()" in source
                and re.search(r"wl_data_device[#@]\d+\.drop\(\)",target)
                and (not target_finishes or re.search(r"wl_data_offer[#@]\d+\.finish\(\)",target))):
            return True
        return False
    wait(complete,"ordinary actual native drop/finish protocol receipt",4)

# No actual device discovery or mutations. Only local file operations inside
# the writeable test tree; outer bwrap binds everything else read-only.
install=root/"install"
(install/"build").mkdir(parents=True)
(install/"target/release").mkdir(parents=True)
app=install/"build/myfm"
subprocess.run(["cp","--reflink=auto",gui,app],check=True)
script=install/"target/release/myfm-core"
script.write_text("#!/bin/sh\ncase \"$1\" in devices|mtp*) printf '[]\\n'; exit 0;; esac\n"
                  "case \"$1\" in archive-export|archive-export-group|archive-vfs) if [ -n \"$MYFM_TEST_ARCHIVE_GROUP_AUDIT\" ]; then printf '%s\\n' \"$1\" >> \"$MYFM_TEST_ARCHIVE_GROUP_AUDIT\"; fi;; esac\n"
                  "case \"$1\" in archive-retire-leases) if [ -n \"$MYFM_TEST_ARCHIVE_RETIRE_AUDIT\" ]; then "
                  "printf '%s\\n' \"$1\" >> \"$MYFM_TEST_ARCHIVE_RETIRE_AUDIT\"; "
                  "exec "+shlex.quote(str(core))+" \"$@\" >> \"$MYFM_TEST_ARCHIVE_RETIRE_AUDIT\" 2>&1; fi;; esac\n"
                  "case \"$1\" in batch|batch-task|batch-progress) if [ -n \"$MYFM_TEST_FAIL_BATCH\" ]; then "
                  "printf '%s\\n' \"$@\" > \"$MYFM_TEST_FAIL_BATCH\"; "
                  "echo synthetic-transfer-refusal >&2; exit 42; fi;; esac\n"
                  "exec "+shlex.quote(str(core))+" \"$@\"\n")
script.chmod(0o700)

try:
    base=weston
    backend=next((base/"lib").rglob("headless-backend.so"))
    modules=backend.parent
    we=dict(env,LD_LIBRARY_PATH=f"{base}/lib:{base}/lib/weston",
            WESTON_MODULE_MAP=f"headless-backend.so={backend};pixman-renderer.so={modules}/pixman-renderer.so;kiosk-shell.so={base}/lib/weston/kiosk-shell.so")
    host=launch([base/"bin/weston","--backend=headless","--renderer=pixman","--shell=kiosk",
                 "--socket=outer","--width=1600","--height=900","--no-config","--idle-time=0",
                 f"--log={root}/weston-render.log"],we,"weston")
    wait(lambda:(runtime/"outer").is_socket(),"private Weston")
    nested=launch([wm],dict(env,WAYLAND_DISPLAY="outer"),"wm")
    def ctl_ready():
        m=re.search(r"mywm nested socket: (\S+)",(root/"wm.log").read_text(errors="replace"))
        return m.group(1) if m and (runtime/f"mywm-{m.group(1)}.ctl").is_socket() else None
    display=wait(ctl_ready,"nested compositor")
    clientenv=dict(env,WAYLAND_DISPLAY=display)
    ctl=runtime/f"mywm-{display}.ctl"
    def ipc(action,**args):
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as s:
            s.settimeout(4);s.connect(str(ctl))
            s.sendall(json.dumps(dict(action=action,**args)).encode()+b"\n")
            reply=json.loads(s.makefile().readline())
        assert reply["ok"],reply
        return reply["result"]
    stats_socket=runtime/f"mywm-{display}.stats"
    wait(lambda:stats_socket.is_socket(),"private MyWM statistics")
    def stats():
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as s:
            s.settimeout(4);s.connect(str(stats_socket))
            return json.loads(s.makefile().read())

    def windows():
        return {w["id"]:w for w in ipc("windows") if w.get("rect")}
    def new_client(args,e,tag,ready):
        prior=set(windows())
        proc=launch(args,e,tag)
        def active():
            assert proc.poll() is None,(tag,proc.returncode,(root/f"{tag}.log").read_text())
            fresh=set(windows())-prior
            assert len(fresh)<=1,(tag,fresh)
            return next(iter(fresh)) if fresh and readjson(ready) else None
        return proc,wait(active,f"{tag} mapped")
    def geometry_sample(specs):
        # Every global point is derived from one compositor snapshot and one
        # readiness record per client. Individual queries can straddle a
        # focus-induced tile rearrangement and mix different window origins.
        snapshot=windows()
        rects={ident:tuple(snapshot[ident]["rect"]) for ident,_,_ in specs if ident in snapshot}
        if len(rects)!=len(specs) or set(snapshot)!=set(rects):return None
        points={}
        for ident,ready,keys in specs:
            r=readjson(ready)
            if not r:return None
            x,y,width,height=rects[ident]
            if (width,height)!=(r["width"],r["height"]):return None
            for key in keys:
                p=r.get(key)
                if not p:return None
                assert 0<=p[0]<width and 0<=p[1]<height,(r,rects)
                points[ident,key]=(x+p[0],y+p[1])
        return rects,points

    def assert_hit(rects,ident,p):
        hits=[window for window,(x,y,w,h) in rects.items()
              if x<=p[0]<x+w and y<=p[1]<y+h]
        assert hits==[ident],("fixture hit-test ambiguity",ident,p,rects,hits)

    def settled_geometry(specs):
        last=None;since=None
        def sample():
            nonlocal last,since
            now=time.monotonic();current=geometry_sample(specs)
            if current is None or current!=last:
                last=current;since=now
                return None
            # Do not rely on a single lucky stable frame after focus.
            return current if now-since>=.30 else None
        return wait(sample,"two-client atomic geometry settled")
    def move(p):ipc("pointer",x=p[0],y=p[1])
    def button(pressed):ipc("button",code=272,pressed=pressed)
    def key(code,pressed):ipc("key",code=code,pressed=pressed)
    def drag(sx,tx,action,transit,rects,specs,source_id,target_id,clear_at=None):
        # "plain" is the normal user gesture. A source with a fixture-
        # selected row is first clicked on a proved blank point, making
        # the next actual press responsible for selecting the dragged file.
        mod=None if action in ("plain","fm-plain","archive-nested") else 29 if action in ("copy","mixed") else 42
        before=stats()["drags"]
        def unchanged():
            actual={ident:tuple(w["rect"]) for ident,w in windows().items()}
            assert actual==rects,("fixture geometry drift; do not credit a product drop",rects,actual)
        assert_hit(rects,source_id,sx);assert_hit(rects,target_id,tx)
        if transit is not None:assert_hit(rects,target_id,transit)
        if clear_at is not None:
            assert_hit(rects,source_id,clear_at)
            assert clear_at!=sx
            move(clear_at);time.sleep(.12);button(True);time.sleep(.06);button(False);time.sleep(.15)
            unchanged()
            assert stats()["drags"]==before and not stats()["drag_active"], "blank click initiated drag"
        move(sx);time.sleep(.12)
        unchanged()
        button(True)
        try:
            # Initiate without modifiers so MyFM treats the initial click
            # as a drag rather than range selection. Modifier is introduced
            # after crossing the real native drag distance.
            dx=24 if tx[0]>=sx[0] else -24
            move((sx[0]+dx,sx[1]))
            wait(lambda:(v if (v:=stats())["drags"]==before+1 and v["drag_active"] else None),"actual native drag start")
            unchanged()
            if mod is not None:key(mod,True)
            ox,oy=sx[0]+dx,sx[1]
            if transit is not None:
                # One direct movement makes the invalid header the first
                # enter on the target surface, not a guessed edge crossing.
                assert transit!=tx
                move(transit);time.sleep(.35)
                assert stats()["drag_active"],"drag retired over invalid transit"
                unchanged()
                ox,oy=transit
            for i in range(1,13):
                move((ox+(tx[0]-ox)*i//12,oy+(tx[1]-oy)*i//12))
                time.sleep(.035)
            time.sleep(.55 if transit is not None else .30)
            unchanged()
            # Re-read the declared local target and hit-test the exact final
            # pointer against the same fresh origin before actual release.
            final=geometry_sample(specs)
            assert final and final[0]==rects,("fixture geometry changed at release",rects,final)
            receiver_keys=next(keys for ident,_,keys in specs if ident==target_id)
            assert final[1][target_id,receiver_keys[0]]==tx,("fixture target moved before release",tx,final)
            assert_hit(final[0],target_id,tx)
            button(False);time.sleep(.15)
        except BaseException:
            # A fixture geometry failure must never be credited as a drop;
            # request normal native cancellation before releasing the button.
            if stats()["drag_active"]:
                key(1,True);key(1,False)
            raise
        finally:
            button(False)
            if mod is not None:key(mod,False)
        wait(lambda:not stats()["drag_active"],"native drag retirement")
    # The guarded native test entry requires the readiness file's parent
    # to be a strict descendant of the fixture root. Keep these receipts
    # outside both visible source and destination trees.
    points=root/"points"
    points.mkdir(mode=0o700)
    for outgoing in (True,False):
        for action in (("copy","move","move-only","plain","fm-plain","archive-nested") if outgoing else ("copy","move","move-only","mixed","fail-copy","plain")):
            tag=("out-" if outgoing else "in-")+action
            requested=set(filter(None,os.environ.get("MYFM_TEST_EXTERNAL_CASES","").split(",")))
            if requested and tag not in requested:continue
            if action=="archive-nested" and (not raw_mode or tag not in requested):
                print("SKIP out-archive-nested: explicit private RAM raw URI qualification",flush=True)
                continue
            if raw_mode and action=="fm-plain":
                print("SKIP RAW_URI out-fm-plain: two real Qt clients use the private document portal",flush=True)
                continue
            if not raw_mode and action=="mixed":
                print("SKIP QT_PORTAL in-mixed: Qt exports local URLs only; use actual raw URI sender",flush=True)
                continue
            src=root/f"{tag}-source";dst=root/f"{tag}-destination"
            src.mkdir();dst.mkdir()
            name="external % 日本語.txt"
            origin=src/name;expected=dst/name
            body=(tag+" synthetic exact bytes\n").encode()
            archive_case=action=="archive-nested"
            archive_names=["alpha %.txt","folder","second 日本語.txt"]
            archive_audit=root/f"{tag}-archive-audit"
            retirement_audit=root/f"{tag}-archive-retire-audit"
            location=src if outgoing else dst
            if archive_case:
                assert subprocess.check_output(["stat","-f","-c","%T",runtime]).strip()==b"tmpfs","native archive fallback fixture requires private RAM runtime"
                outer=src/"outer %!.zip";inner=io.BytesIO()
                with zipfile.ZipFile(inner,"w",compression=zipfile.ZIP_DEFLATED) as z:
                    z.writestr("deep/alpha %.txt",b"alpha")
                    z.writestr("deep/folder/sub/child.txt",b"nested")
                    z.writestr("deep/folder/empty/","")
                    z.writestr("deep/second 日本語.txt",b"second")
                with zipfile.ZipFile(outer,"w") as z:z.writestr("dir/inner !.zip",inner.getvalue())
                original_archive=hashlib.sha256(outer.read_bytes()).hexdigest()
                enc=lambda s:urllib.parse.quote(str(s),safe="")
                location="archive:/"+enc(outer)+"!/"+enc("dir/inner !.zip")+"!/"+enc("deep")
            else:origin.write_bytes(body)
            fmready=points/f"{tag}-fm.json";peerready=root/f"{tag}-peer.json";result=root/f"{tag}-result.json"
            recover=tag=="in-move" and not raw_mode
            ordinary=action in ("plain","fm-plain")
            fm_peer=action=="fm-plain"
            caseenv=dict(clientenv)
            if recover or ordinary or archive_case or (raw_mode and action=="mixed"):
                # Capture both actual wire clients even in a full matrix,
                # but no trace for unrelated cases or helper processes.
                caseenv["WAYLAND_DEBUG"]="client"
            plan={"ready":str(fmready),"kind":("blank" if ordinary else "source") if outgoing else ("blank-transit" if recover else "blank"),
                  "names":archive_names if archive_case else [name] if outgoing else [],"tag":f"MYFM_{tag}"}
            fmenv=dict(caseenv,MYFM_PRIVATE_DND_PLAN=json.dumps(plan))
            failure=root/f"{tag}-failed-batch"
            if action=="fail-copy":fmenv["MYFM_TEST_FAIL_BATCH"]=str(failure)
            if archive_case:
                fmenv["MYFM_TEST_ARCHIVE_GROUP_AUDIT"]=str(archive_audit)
                fmenv["MYFM_TEST_DISABLE_STREAM_DRAG"]="1"
                if archive_late_open:
                    fmenv["MYFM_TEST_ARCHIVE_RETIRE_AUDIT"]=str(retirement_audit)
            fmproc,fmid=new_client([app,location,"--dnd-points-test"],
                fmenv,f"{tag}-fm",fmready)
            value=dst if outgoing else origin
            if raw_mode and not outgoing:
                value=root/f"{tag}-wire-uri-list"
                wire=origin.as_uri()+"\r\n"
                if action=="mixed":wire+="https://example.invalid/unsupported.txt\r\n"
                value.write_bytes(wire.encode("ascii"))
            if fm_peer:
                peerready=points/f"{tag}-second-fm.json"
                extproc,extid=new_client([app,dst,"--dnd-points-test"],
                    dict(caseenv,MYFM_PRIVATE_DND_PLAN=json.dumps({"ready":str(peerready),"kind":"blank",
                        "names":[],"tag":f"EXTERNAL_{tag}"})),f"{tag}-external",peerready)
            else:
                peer_action="copy" if ordinary or archive_case else "move" if action=="fail-copy" else action
                extproc,extid=new_client([peer,root,peerready,result,value,
                    f"EXTERNAL_{tag}","receive" if outgoing else "send",peer_action],caseenv,f"{tag}-external",peerready)
            source_id,target_id=(fmid,extid) if outgoing else (extid,fmid)
            ipc("focus",id=source_id)
            fmkey="source" if outgoing else "target"
            peerkey="target" if fm_peer else "point"
            fmkeys=(fmkey,"transit") if recover else ((fmkey,"target") if outgoing and ordinary else (fmkey,))
            specs=((fmid,fmready,fmkeys),(extid,peerready,(peerkey,)))
            rects,mapped_points=settled_geometry(specs)
            a,b=mapped_points[fmid,fmkey],mapped_points[extid,peerkey]
            transit=mapped_points[fmid,"transit"] if recover else None
            clear_at=mapped_points[fmid,"target"] if outgoing and ordinary else None
            print(f"NATIVE_GEOMETRY {tag} {rects} source={a if outgoing else b} target={b if outgoing else a} transit={transit} clear_at={clear_at}",flush=True)
            drag(a if outgoing else b,b if outgoing else a,action,transit,rects,specs,source_id,target_id,clear_at=clear_at)
            if fm_peer:
                wait(lambda:expected.is_file() and expected.read_bytes()==body,"second MyFM exact copy",20)
                assert origin.read_bytes()==body,"ordinary Copy removed or altered source"
                finished_wire(root/f"{tag}-fm.log",root/f"{tag}-external.log","1",target_finishes=True)
                print("NATIVE_WAYLAND_EXTERNAL QT_PORTAL out-fm-plain PASS unmodified click-to-drag, second MyFM exact copy",flush=True)
                stop(extproc);stop(fmproc)
                wait(lambda:fmid not in windows() and extid not in windows(),"previous windows removed")
                continue
            r=wait(lambda:readjson(result),f"{tag} external actual drop/drag-exec")
            if archive_case:
                assert r["action"]==1 and r["has-uris"] and r["offered"]==1,r
                raw=Path(str(result)+".uris").read_bytes().decode("ascii")
                uris=[line for line in raw.splitlines() if line and not line.startswith("#")]
                paths=[]
                for uri in uris:
                    parsed=urllib.parse.urlsplit(uri)
                    assert parsed.scheme=="file" and not parsed.netloc and not parsed.query and not parsed.fragment,uri
                    paths.append(Path(urllib.parse.unquote(parsed.path)))
                assert len(paths)==3 and {x.name for x in paths}==set(archive_names),paths
                export=paths[0].parent
                assert export.parent==runtime and export.name.startswith("myfm-drag-") and all(x.parent==export for x in paths),paths
                if archive_late_open:
                    # The real raw drop already finished. Let the actual WM
                    # send xdg_toplevel.close; wait for clean process exit,
                    # never signal the GUI or touch an unrelated process.
                    # Do not read any URI content before source retirement.
                    finished_wire(root/f"{tag}-fm.log",root/f"{tag}-external.log","1",target_finishes=True)
                    ipc("close",id=fmid)
                    wait(lambda:fmproc.poll() is not None,"source graceful close",10)
                    assert fmproc.returncode==0,fmproc.returncode
                    wait(lambda:fmid not in windows(),"source window removed")
                    wait(lambda:retirement_audit.is_file() and
                         retirement_audit.read_text()=="archive-retire-leases\nARCHIVE_RETIRE_ADMITTED 1\n",
                         "real core admitted retained archive export after source exit",8)
                assert set(x.name for x in export.iterdir())==set(archive_names)
                assert (export/"alpha %.txt").read_bytes()==b"alpha"
                assert (export/"folder/sub/child.txt").read_bytes()==b"nested"
                assert (export/"folder/empty").is_dir() and not list((export/"folder/empty").iterdir())
                assert (export/"second 日本語.txt").read_bytes()==b"second"
                assert hashlib.sha256(outer.read_bytes()).hexdigest()==original_archive
                assert archive_audit.read_text()=="archive-export-group\n",archive_audit.read_text()
                finished_wire(root/f"{tag}-fm.log",root/f"{tag}-external.log","1",target_finishes=True)
                print("NATIVE_WAYLAND_RAW_ARCHIVE_GROUP_PASS one grouped native worker, exact nested file/folder bytes, real private RAM URIs, original retained",flush=True)
                if archive_late_open:
                    print("NATIVE_WAYLAND_RAW_ARCHIVE_SOURCE_EXIT_LATE_OPEN_PASS graceful source close, real core admission, exact URI bytes first read after exit",flush=True)
                # The accepted production lease retains its real 30-minute
                # deadline; the outer private PID namespace retires its
                # synthetic cleanup helper. Expiry is covered by the
                # independent short-deadline owner fixture, not accelerated
                # in the actual application.
                stop(extproc);stop(fmproc)
                wait(lambda:fmid not in windows() and extid not in windows(),"previous windows removed")
                continue
            # External transfers are deliberately copy-only at an async
            # boundary. Shift must not misreport success as Move, which
            # could cause an unrelated source app to delete its only copy.
            rejected=action in ("move-only","mixed")
            if action=="fail-copy":
                assert r["action"] in (0,1),(tag,r)
                # Prove that the real target admitted a COPY worker and
                # that its deterministic refusal did not promise Move.
                wait(lambda:failure.is_file() and failure.read_text().endswith("\n"),"failing copy worker invoked")
                args=failure.read_text().splitlines()
                assert args[0] in ("batch","batch-task","batch-progress") and args[1]=="copy",args
                assert str(dst) in args and str(origin) in args,args
            else:
                assert r["action"]==(0 if rejected else 1),(tag,r)
            if outgoing and action=="move-only":
                assert r["has-uris"] and r["offered"]==1,(tag,r)
            elif outgoing:
                if raw_mode:
                    # Raw Wayland consumer receives the actual text bytes;
                    # read the offered file after drop (no fabricated portal
                    # URI or direct invocation of the sender's handler).
                    uri=Path(str(result)+".uris").read_bytes().decode("ascii").strip()
                    parsed=urllib.parse.urlsplit(uri)
                    assert parsed.scheme=="file" and not parsed.netloc and not parsed.query and not parsed.fragment
                    path=Path(urllib.parse.unquote(parsed.path));assert path==origin and path.read_bytes()==body,(tag,r)
                else:
                    assert Path(r["source"])==origin and Path(r["destination"])==expected,(tag,r)
                    uri=r["uri-list"].strip()
                    assert Path(urllib.parse.unquote(urllib.parse.urlsplit(uri).path))==origin,(tag,r)
            if rejected or action=="fail-copy":
                # No source-side deletion or destination mutation after
                # rejection or asynchronous copy-worker failure. Leave
                # the source unchanged even after the event loop settles.
                time.sleep(.5)
                assert not expected.exists(),(tag,expected)
            elif not (raw_mode and outgoing):
                wait(lambda:expected.is_file() and expected.read_bytes()==body,f"{tag} transferred exact bytes",20)
            assert origin.is_file() and origin.read_bytes()==body,(tag,origin)
            if raw_mode and action=="mixed":
                # Prove the receiver saw the actual offered raw URI bytes:
                # otherwise an unrelated canceled drag could look like a
                # successful atomic rejection of malformed/mixed input.
                source=(root/f"{tag}-external.log").read_text(errors="replace")
                target=(root/f"{tag}-fm.log").read_text(errors="replace")
                assert re.search(r'wl_data_source[#@]\d+\.send\("text/uri-list",',source),source
                assert re.search(r'wl_data_offer[#@]\d+\.receive\("text/uri-list",',target),target
                print("NATIVE_WAYLAND_RAW_MIXED actual URI read, entire mixed offer rejected",flush=True)
            if recover:
                # Prove recovery on the same native offer/serial: the
                # invalid Places header rejects, then the valid file pane
                # accepts Copy, receives bytes and finishes the protocol.
                source=(root/f"{tag}-external.log").read_text(errors="replace")
                target=(root/f"{tag}-fm.log").read_text(errors="replace")
                assert re.search(r"wl_data_source[#@]\d+\.set_actions\(3\)",source),source
                assert re.search(r"wl_keyboard[#@]\d+\.modifiers\(\d+, 1,",source),source
                assert re.search(r"wl_data_source[#@]\d+\.action\(1\)",source),source
                assert ".dnd_finished()" in source,source
                accepts={}
                for offer,serial,mime in re.findall(r"(wl_data_offer[#@]\d+)\.accept\((\d+), ([^)]+)\)",target):
                    accepts.setdefault((offer,serial),[]).append(mime)
                recovered=[offer for (offer,_),mimes in accepts.items()
                           if "nil" in mimes and any(m.startswith('"') for m in mimes[mimes.index("nil")+1:])]
                assert any(f"{offer}.source_actions(3)" in target and f"{offer}.action(1)" in target
                           and re.search(re.escape(offer)+r"\.set_actions\([13], 1\)",target)
                           and f"{offer}.finish()" in target for offer in recovered),(recovered,accepts)
                assert re.search(r"wl_data_device[#@]\d+\.drop\(\)",target),target
                print("NATIVE_WAYLAND_EXTERNAL IN_MOVE_INVALID_TRANSIT_RECOVERED Copy|Move -> Copy",flush=True)
            mode_label="RAW_URI" if raw_mode else "QT_PORTAL"
            outcome="worker failure" if action=="fail-copy" else ("rejection" if rejected else ("exact URI/readback" if raw_mode and outgoing else "exact copy"))
            if ordinary:
                source_tag=f"{tag}-fm" if outgoing else f"{tag}-external"
                target_tag=f"{tag}-external" if outgoing else f"{tag}-fm"
                finished_wire(root/f"{source_tag}.log",root/f"{target_tag}.log","1" if outgoing else "3",target_finishes=True)
            print(f"NATIVE_WAYLAND_EXTERNAL {mode_label} {tag} PASS truthful action, source retained, {outcome}",flush=True)
            stop(extproc);stop(fmproc)
            wait(lambda:fmid not in windows() and extid not in windows(),"previous windows removed")
finally:
    for p in reversed(processes):stop(p)
    for log in logs:log.close()
    if portal:portal.close()
    if trace_in_move:
        # Print the wire negotiation and exact-byte outcome even when the
        # unchanged positive Copy assertion failed; full client logs remain
        # in this fixture's private tree for later inspection.
        for label in ("in-move-external","in-move-fm"):
            path=root/f"{label}.log"
            print(f"TRACE {label}",flush=True)
            if path.is_file():
                for line in path.read_text(errors="replace").splitlines():
                    if re.search(r"wl_data_(source|offer|device)[#@]\d+\.",line) or re.search(r"wl_keyboard[#@]\d+\.modifiers\(",line):
                        print(line,flush=True)
        name="external % 日本語.txt"
        for label in ("source","destination"):
            path=root/f"in-move-{label}"/name
            contents=path.read_bytes() if path.is_file() else None
            print("TRACE_BYTES",label, None if contents is None else
                  {"size":len(contents),"sha256":hashlib.sha256(contents).hexdigest(),
                   "exact":contents==b"in-move synthetic exact bytes\n"},flush=True)
