#!/usr/bin/env python3
"""Real external Qt Wayland URI-list drag and explicit local drop choices.

Requires isolated bwrap runtime (no physical devices/network/user bus), exact
package GUI/core, private nested MyWM, Weston, and the small compiled peer.
The MyFM test hook reports coordinates/modal focus only; all drag and chooser
events are native pointer/button/key events in the private compositor.
A separate exact hold first-cross diagnostic requires the explicitly private
absent-portal bus and checks real target action, rendered icon elements,
wire icon/transfer, and exact bytes. It never retries another portal or device
path; a release before native admission is a separate rejected gesture.
"""
import json
import hashlib
import io
import zipfile
import os
import shutil
from pathlib import Path
import re
import shlex
import socket
import struct
import subprocess
import sys
import time
import urllib.parse
from private_document_portal import PrivateDocumentPortal
from qa_bundle import install_gui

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
no_portal=os.environ.get("MYFM_TEST_NO_PORTAL")=="1"
controlled_portal=os.environ.get("MYFM_TEST_CONTROLLED_PORTAL")=="1"
assert no_portal==controlled_portal and not (no_portal and raw_mode)
first_cross=os.environ.get("MYFM_TEST_FIRST_CROSSING","")
first_case=os.environ.get("MYFM_TEST_EXTERNAL_CASES","")
if first_cross:
    # Rapid release before a native start is a distinct legitimate stale
    # serial rejection, not a successful drag requirement.
    assert first_cross=="hold" and first_case in ("out-plain","out-fm-plain") and controlled_portal
archive_late_open=os.environ.get("MYFM_TEST_ARCHIVE_LATE_OPEN")=="1"
if archive_late_open:
    assert raw_mode and os.environ.get("MYFM_TEST_EXTERNAL_CASES")=="out-archive-nested"
trace_in_move=os.environ.get("MYFM_TEST_TRACE_IN_MOVE")=="1"
assert not first_cross or (not trace_in_move and not archive_late_open)
if trace_in_move:
    assert not raw_mode and (not os.environ.get("MYFM_TEST_EXTERNAL_CASES") or "in-move" in os.environ["MYFM_TEST_EXTERNAL_CASES"].split(","))
portal=None
if not raw_mode and not no_portal:
    portal=PrivateDocumentPortal(root,env,os.environ["MYFM_TEST_PARENT_PID_NS"],os.environ["MYFM_TEST_PARENT_MNT_NS"])
    env.update(DBUS_SESSION_BUS_ADDRESS=portal.env["DBUS_SESSION_BUS_ADDRESS"],
               DBUS_SYSTEM_BUS_ADDRESS=portal.env["DBUS_SYSTEM_BUS_ADDRESS"])
else:
    assert not Path("/dev/fuse").exists(),"Raw/controlled absent portal fixture does not need FUSE"
    if controlled_portal:
        addr=os.environ["DBUS_SESSION_BUS_ADDRESS"]
        assert addr.startswith("unix:path=/tmp/") and ";" not in addr and os.environ["DBUS_SYSTEM_BUS_ADDRESS"]=="unix:path=/run/no-system"
        # The outer private runner has already verified the isolated bus.
        # Recheck absent service, not a replacement portal or host bus.
        socket_path=Path(addr.split(",",1)[0].removeprefix("unix:path="))
        assert socket_path.resolve()==socket_path and socket_path.is_socket()
        check=subprocess.run(["/usr/bin/busctl","--address="+addr,"call","org.freedesktop.DBus","/org/freedesktop/DBus","org.freedesktop.DBus","NameHasOwner","s","org.freedesktop.portal.Documents"],check=True,capture_output=True,text=True,timeout=5)
        assert check.stdout.strip()=="b false"
        env.update(DBUS_SESSION_BUS_ADDRESS=addr)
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
install_gui(gui,app)
script=install/"target/release/myfm-core"
script.write_text("#!/bin/sh\n[ \"$1\" = --core ] || exit 92; shift\ncase \"$1\" in devices|mtp*) printf '[]\\n'; exit 0;; esac\n"
                  "case \"$1\" in archive-export|archive-export-group|archive-vfs) if [ -n \"$MYFM_TEST_ARCHIVE_GROUP_AUDIT\" ]; then printf '%s\\n' \"$1\" >> \"$MYFM_TEST_ARCHIVE_GROUP_AUDIT\"; fi;; esac\n"
                  "case \"$1\" in archive-retire-leases) if [ -n \"$MYFM_TEST_ARCHIVE_RETIRE_AUDIT\" ]; then "
                  "printf '%s\\n' \"$1\" >> \"$MYFM_TEST_ARCHIVE_RETIRE_AUDIT\"; "
                  "exec "+shlex.quote(str(core))+" --core \"$@\" >> \"$MYFM_TEST_ARCHIVE_RETIRE_AUDIT\" 2>&1; fi;; esac\n"
                  "case \"$1\" in drop-batch-task) if [ -n \"$MYFM_TEST_FAIL_BATCH\" ]; then "
                  "IFS= read -r receipt || exit 43; printf '%s\\n%s\\n' \"$1\" \"$receipt\" > \"$MYFM_TEST_FAIL_BATCH\"; "
                  "echo synthetic-transfer-refusal >&2; exit 42; fi;; esac\n"
                  "case \"$1\" in batch|batch-task|batch-progress) if [ -n \"$MYFM_TEST_FAIL_BATCH\" ]; then "
                  "printf '%s\\n' \"$@\" > \"$MYFM_TEST_FAIL_BATCH\"; "
                  "echo synthetic-transfer-refusal >&2; exit 42; fi;; esac\n"
                  "exec "+shlex.quote(str(core))+" --core \"$@\"\n")
script.chmod(0o700)
env["MYFM_TEST_CORE"]=str(script)

try:
    base=weston
    backend=next((base/"lib").rglob("headless-backend.so"))
    modules=backend.parent
    we=dict(env,LD_LIBRARY_PATH=f"{base}/lib:{base}/lib/weston",
            WESTON_MODULE_MAP=f"headless-backend.so={backend};pixman-renderer.so={modules}/pixman-renderer.so;kiosk-shell.so={base}/lib/weston/kiosk-shell.so")
    private_bus_case=first_case=="out-cancel-menu-repeat-product-release-private-bus"
    release_observable=private_bus_case or first_case=="out-cancel-menu-repeat-product-release-observable"
    # Only the restricted synthetic headless outer output gets capture.
    # MyWM's own screenshot action deliberately suppresses drag preview.
    outer_capture=["--debug"] if release_observable else []
    host=launch([base/"bin/weston","--backend=headless","--renderer=pixman","--shell=kiosk",
                 "--socket=outer","--width=1600","--height=900","--no-config","--idle-time=0",
                 f"--log={root}/weston-render.log",*outer_capture],we,"weston")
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
    if release_observable:
        assert not stats_socket.exists(),"normal release run cannot depend on debug statistics"
    else:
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
            return next(iter(fresh)) if fresh and (ready is None or readjson(ready)) else None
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
    def sample_feedback(path,phase):
        request=Path(str(path)+"."+phase+".request")
        output=Path(str(path)+"."+phase+".json")
        request.touch(exist_ok=False)
        return wait(lambda:readjson(output),"actual blank viewport pixel "+phase)
    def drag(sx,tx,action,transit,rects,specs,source_id,target_id,clear_at=None,feedback=None):
        # "plain" is the normal user gesture. A source with a fixture-
        # selected row is first clicked on a proved blank point, making
        # the next actual press responsible for selecting the dragged file.
        mod=None if action in ("plain","fm-plain","archive-nested","choose-move","choose-link","choose-cancel") else 29 if action in ("copy","mixed") else 42
        before=stats()["drags"]
        baseline=sample_feedback(feedback,"baseline") if feedback else None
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
        if first_cross:
            # One first movement crosses the actual source surface boundary.
            # No synthetic intra-source threshold motion, target nudge, or
            # progress wait before an immediate physical button release.
            assert clear_at is not None and action in ("plain", "fm-plain") and mod is None and transit is None
            start=stats();assert start["drags"]==before and not start["drag_active"]
            icon_before=start["drag_icon_frames"]
            assert abs(sx[0]-tx[0])+abs(sx[1]-tx[1]) >= 48
            final=geometry_sample(specs)
            assert final and final[0]==rects and final[1][source_id,"source"]==sx
            receiver_keys=next(keys for ident,_,keys in specs if ident==target_id)
            assert final[1][target_id,receiver_keys[0]]==tx
            assert_hit(rects,source_id,sx);assert_hit(rects,target_id,tx)
            down=False
            press_ns=press_end_ns=move_start_ns=move_end_ns=release_start_ns=release_end_ns=None
            try:
                press_ns=time.monotonic_ns();down=True;button(True);press_end_ns=time.monotonic_ns()
                move_start_ns=time.monotonic_ns();move(tx);move_end_ns=time.monotonic_ns()
                wait(lambda:(v if (v:=stats())["drags"]==before+1 and v["drag_active"] and v["drag_icon_frames"]>icon_before else None),"first-cross native drag and rendered icon")
                # Real source Copy action follows target acceptance. Do not
                # inject another motion to help find the current target.
                source_log=root/f"{first_case}-fm.log"
                wait(lambda:source_log.is_file() and re.search(r"wl_data_source[#@]\d+\.action\(1\)",source_log.read_text(errors="replace")),"first-cross actual target Copy action")
                time.sleep(.30)
                unchanged()
                final=geometry_sample(specs)
                assert final and final[0]==rects and final[1][target_id,receiver_keys[0]]==tx
                current=stats()
                assert current["drag_active"] and current["drag_icon_frames"]>icon_before
                print("FIRST_CROSS_ICON_RENDERED",icon_before,current["drag_icon_frames"],flush=True)
                release_start_ns=time.monotonic_ns();button(False);down=False;release_end_ns=time.monotonic_ns()
                # Wait for the actual admission AND retirement, not merely
                # an initially idle compositor before dispatching the move.
                after=wait(lambda:(v if (v:=stats())["drags"]==before+1 and not v["drag_active"] else None),"first-cross native admission+retirement")
                # A target MyFM intentionally opens its drop-choice modal;
                # that can change the post-release layout. The independent
                # peer still requires unchanged geometry after release.
                if first_case=="out-plain":unchanged()
            except BaseException:
                if down and stats()["drag_active"]:
                    key(1,True);key(1,False)
                raise
            finally:
                if down:button(False)
                print("FIRST_CROSS_POINTER_TIMING",json.dumps(dict(mode=first_cross,press_ns=press_ns,press_end_ns=press_end_ns,move_start_ns=move_start_ns,move_end_ns=move_end_ns,release_start_ns=release_start_ns,release_end_ns=release_end_ns),sort_keys=True),flush=True)
            return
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
            if feedback:
                assert stats()["drag_active"],"blank sample occurred after drag retired"
                active=sample_feedback(feedback,"active")
                assert active["point"]==baseline["point"] and active["pixel"]==baseline["pixel"],(active,baseline)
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
    def verify_held_ghost(tag,origin,expected,body):
        if not first_cross:return
        assert tag==first_case and origin.is_file() and expected.is_file()
        assert origin.read_bytes()==expected.read_bytes()==body
        import hashlib
        receipt={}
        for label,file in (("source",origin),("destination",expected)):
            value=file.read_bytes()
            receipt[label]={"names":sorted(x.name for x in file.parent.iterdir()),"size":len(value),"sha256":hashlib.sha256(value).hexdigest(),"exact":value==body}
        proof=root/f"{tag}-ghost-byte-receipt.json"
        with proof.open("x") as stream:json.dump(receipt,stream,sort_keys=True)
        subprocess.run([sys.executable,"-I","-B",str(Path(__file__).with_name("verify_drag_icon.py")),
            str(root/f"{tag}-fm.log"),str(root/f"{tag}-external.log"),str(proof),"--tag",tag],check=True,timeout=10)
        print("NATIVE_FIRST_CROSSING_PASS",first_cross,tag,"real wire finish and exact retained/copy bytes",flush=True)

    def choose_drop(ready,name):
        def active_choice():
            state=readjson(ready)
            return state if state and state.get("active") else None
        def key_pair(state,linux_code,qt_key,activating=False):
            before=len(state["keys"])
            focused=state["focused"]
            key(linux_code,True);key(linux_code,False)
            def delivered():
                next_state=readjson(ready)
                if not next_state:return None
                n=len(next_state["keys"])
                if n>before+2:raise AssertionError(("unexpected repeated native key",next_state))
                if n!=before+2 or (activating and not next_state.get("clicked")):return None
                return next_state
            after=wait(delivered,"actual native chooser key delivery",3)
            events=after["keys"][before:]
            assert [(e["key"],e["press"],e["spontaneous"],e["repeat"]) for e in events]==[(qt_key,True,True,False),(qt_key,False,True,False)],events
            assert events[0]["receiver"]==focused,(focused,events)
            if activating:assert events[1]["receiver"]==focused and after["clicked"]==focused,after
            else:assert after["active"] and not after["clicked"] and after["focused"]!=focused,after
            assert after["actualDefaults"]==["localDropCancel"],after
            return after
        state=wait(active_choice,"actual active local drop chooser")
        assert state["default"]=="localDropCancel" and state["actualDefaults"]==["localDropCancel"] and name in state["enabled"],state
        assert state["focused"]=="localDropCancel" and not state["keys"] and not state["clicked"],state
        for _ in range(8):
            if state["focused"]==name:break
            state=key_pair(state,15,0x01000001) # actual Tab
        assert state["focused"]==name,(name,state)
        state=key_pair(state,57,0x20,True) # actual Space
        assert state["clicked"]==name,state
        print(f"NATIVE_DROP_CHOICE {name} actual delivered keys and clicked object exact",flush=True)

    def multi_repeat():
        src=root/"out-multi-source";dst=root/"out-multi-destination";src.mkdir();dst.mkdir()
        markers={}
        for i in range(16):
            name=f"item-{i:02d}.txt";markers[name]=f"owned synthetic marker {i}\n".encode()
            (src/name).write_bytes(markers[name])
        folder="folder";(src/folder).mkdir();(src/folder/"child.txt").write_bytes(b"owned folder marker\n")
        names=list(markers)+[folder]
        points=root/"multi-points";points.mkdir(mode=0o700)
        fmready=points/"fm.json";peerready=root/"multi-peer.json";result=root/"multi-result.json"
        caseenv=dict(clientenv,WAYLAND_DEBUG="client")
        plan={"ready":str(fmready),"kind":"source","names":names,"tag":"MYFM_MULTI_REPEAT"}
        fmproc,fmid=new_client([app,src,"--dnd-points-test"],dict(caseenv,MYFM_PRIVATE_DND_PLAN=json.dumps(plan)),"multi-fm",fmready)
        extproc,extid=new_client([peer,root,peerready,result,dst,"MULTI_EXTERNAL","multi-receive","copy"],caseenv,"multi-external",peerready)
        specs=((fmid,fmready,("source",)),(extid,peerready,("point",)))
        for round in (1,2):
            ipc("focus",id=fmid)
            rects,pts=settled_geometry(specs)
            sx,tx=pts[fmid,"source"],pts[extid,"point"]
            assert_hit(rects,fmid,sx);assert_hit(rects,extid,tx)
            before=stats();assert not before["drag_active"]
            # First motion directly enters the adjacent independent Qt surface.
            # Hold the original physical press until actual native admission,
            # target Copy negotiation and a rendered ghost, then release once.
            move(sx);time.sleep(.12);button(True)
            try:
                move(tx)
                admitted=wait(lambda:v if (v:=stats())["drags"]==before["drags"]+1 and v["drag_active"] and v["drag_icon_frames"]>before["drag_icon_frames"] else None,"actual first-cross drag and rendered ghost")
                assert admitted["drag_active"]
                wait(lambda:sum(".action(1)" in line and "wl_data_source" in line for line in (root/"multi-fm.log").read_text(errors="replace").splitlines())>=round,"actual target Copy negotiation")
                final=geometry_sample(specs)
                assert final and final[0]==rects and final[1][extid,"point"]==tx
                button(False)
                wait(lambda:not stats()["drag_active"],"exact native retirement")
            finally:
                if stats()["drag_active"]:
                    key(1,True);key(1,False)
                button(False)
            receipt=wait(lambda:r if (r:=readjson(result)) and r.get("round")==round else None,"independent Qt target exact round receipt")
            assert receipt["action"]==1 and {row["name"] for row in receipt["files"]}==set(names) and len(receipt["files"])==17,receipt
            out=dst/f"round-{round}"
            assert {p.name for p in out.iterdir()}==set(names)
            for name,b in markers.items():assert (src/name).read_bytes()==(out/name).read_bytes()==b
            assert (src/folder/"child.txt").read_bytes()==(out/folder/"child.txt").read_bytes()==b"owned folder marker\n"
            wait(lambda:(root/"multi-fm.log").read_text(errors="replace").count(".dnd_finished()")>=round,"actual finished protocol")
            print("NATIVE_REAL_PORTAL_MULTI_REPEAT_PASS",round,"17 exact entries, source retained, actual ghost",flush=True)
        stop(extproc);stop(fmproc)
        wait(lambda:fmid not in windows() and extid not in windows(),"multi clients retired")

    def product_multi_repeat():
        # Actual RELEASE MyFM, no fixture entrypoint, no fake worker, no
        # internal observation or selection injection. WM physical pointer,
        # Ctrl+A, compositor drag evidence and independent external receipt.
        src=root/"product-multi-source";dst=root/"product-multi-destination";src.mkdir();dst.mkdir()
        markers={}
        for i in range(16):
            name=f"item-{i:02d}.txt";markers[name]=f"owned synthetic product marker {i}\n".encode();(src/name).write_bytes(markers[name])
        (src/"folder").mkdir();(src/"folder/child.txt").write_bytes(b"product owned folder\n")
        names=set(markers)|{"folder"};peerready=root/"product-peer.json";result=root/"product-result.json"
        caseenv=dict(clientenv,WAYLAND_DEBUG="client");caseenv.pop("MYFM_TEST_CORE",None)
        fmproc,fmid=new_client([app,src],caseenv,"product-fm",None)
        maps=Path(f"/proc/{fmproc.pid}/maps").read_text();assert "libmyfm_gui.so" in maps and "libQt6Widgets" in maps
        extproc,extid=new_client([peer,root,peerready,result,dst,"PRODUCT_MULTI_EXTERNAL","multi-receive","copy"],caseenv,"product-external",peerready)
        for round in (() if first_case == "out-single-product" else (1,2)):
            ipc("focus",id=fmid);time.sleep(.65)
            snapshot=windows();assert set(snapshot)=={fmid,extid};rects={i:tuple(w["rect"]) for i,w in snapshot.items()};x,y,width,height=rects[fmid];r=readjson(peerready);ex,ey,ew,eh=rects[extid];assert (ew,eh)==(r["width"],r["height"])
            # The default grid has its first icon at the same visible tile as
            # the verified normal MyFM window, relative to actual WM geometry.
            # Save native screenshot for independently reviewable geometry.
            assert width>=650 and height>=400;source=(x+248,y+124);target=(ex+r["point"][0],ey+r["point"][1]);assert_hit(rects,fmid,source);assert_hit(rects,extid,target)
            capture=ipc("screenshot")["capture_id"];image=wait(lambda:ipc("screenshot_result",capture_id=capture).get("path"),"actual product screenshot");shutil.copyfile(image,root/f"product-before-{round}.png")
            move(source);time.sleep(.12);button(True);time.sleep(.08);button(False);time.sleep(.1)
            key(29,True);key(30,True);key(30,False);key(29,False);time.sleep(.15)
            capture=ipc("screenshot")["capture_id"];image=wait(lambda:ipc("screenshot_result",capture_id=capture).get("path"),"actual selected product screenshot");shutil.copyfile(image,root/f"product-selected-{round}.png")
            before=stats();assert not before["drag_active"];move(source);time.sleep(.1);button(True)
            try:
                move(target);time.sleep(.25)
                capture=ipc("screenshot")["capture_id"];image=wait(lambda:ipc("screenshot_result",capture_id=capture).get("path"),"actual held product screenshot");shutil.copyfile(image,root/f"product-held-{round}.png")
                wait(lambda:v if (v:=stats())["drags"]==before["drags"]+1 and v["drag_active"] and v["drag_icon_frames"]>before["drag_icon_frames"] else None,"actual product drag ghost")
                wait(lambda:sum(".action(1)" in l and "wl_data_source" in l for l in (root/"product-fm.log").read_text(errors="replace").splitlines())>=round,"actual product Copy negotiation")
                button(False);wait(lambda:not stats()["drag_active"],"actual product native drag retired")
            finally:
                if stats()["drag_active"]:key(1,True);key(1,False)
                button(False)
            receipt=wait(lambda:r if (r:=readjson(result)) and r.get("round")==round else None,"actual product independent receipt")
            assert receipt["action"]==1 and {row["name"] for row in receipt["files"]}==names and len(receipt["files"])==17,receipt
            out=dst/f"round-{round}";assert {p.name for p in out.iterdir()}==names
            for name,b in markers.items():assert (src/name).read_bytes()==(out/name).read_bytes()==b
            assert (src/"folder/child.txt").read_bytes()==(out/"folder/child.txt").read_bytes()==b"product owned folder\n"
            print("NATIVE_RELEASE_PORTAL_MULTI_REPEAT_PASS",round,"17 actual selected entries, real ghost, exact cross-app bytes, no QA hook",flush=True)
        stop(extproc);wait(lambda:extid not in windows(),"actual multi receiver retired")
        # Ordinary single selection after the actual right-click menu cycle.
        single_dst=root/"product-single-destination";single_dst.mkdir();ready=root/"product-single-peer.json";single_result=root/"product-single-result.json"
        single,sid=new_client([peer,root,ready,single_result,single_dst,"PRODUCT_SINGLE_EXTERNAL","receive","copy"],caseenv,"product-single",ready)
        ipc("focus",id=fmid);time.sleep(.4);snapshot=windows();rects={i:tuple(w["rect"]) for i,w in snapshot.items()};x,y,w,h=rects[fmid];px,py,pw,ph=rects[sid];point=readjson(ready)["point"];target=(px+point[0],py+point[1]);item=(x+370,y+106);blank=(x+w-45,y+h-80)
        assert_hit(rects,fmid,item);assert_hit(rects,fmid,blank);assert_hit(rects,sid,target)
        for at in (blank,item):move(at);time.sleep(.08);button(True);time.sleep(.06);button(False);time.sleep(.08)
        wire=root/"product-fm.log";before_menu=wire.read_text(errors="replace");move(item);time.sleep(.08);ipc("button",code=273,pressed=True);time.sleep(.08);ipc("button",code=273,pressed=False)
        popup=wait(lambda:next((m.group(1) for m in re.finditer(r"xdg_surface#\d+\.get_popup\(new id (xdg_popup#\d+)",wire.read_text(errors="replace")[len(before_menu):])),None),"actual release file context menu")
        key(1,True);key(1,False);wait(lambda:popup+".destroy()" in wire.read_text(errors="replace")[len(before_menu):],"actual release context menu dismissed");time.sleep(.1)
        before=stats();before_drag=wire.stat().st_size;move(item);time.sleep(.12);button(True)
        try:
            move(target);wait(lambda:v if (v:=stats())["drag_active"] and v["drag_icon_frames"]>before["drag_icon_frames"] else None,"ordinary release single file drag after context menu")
            wait(lambda:any(".action(1)" in line and "wl_data_source" in line for line in wire.read_bytes()[before_drag:].decode(errors="replace").splitlines()),"single real target Copy negotiation")
            button(False);wait(lambda:not stats()["drag_active"],"ordinary single product drag retired")
        finally:
            if stats()["drag_active"]:key(1,True);key(1,False)
            button(False)
        result1=wait(lambda:readjson(single_result),"single file peer exact receipt");assert result1["action"]==1 and list(single_dst.iterdir())==[single_dst/"item-00.txt"]
        assert (single_dst/"item-00.txt").read_bytes()==markers["item-00.txt"]==(src/"item-00.txt").read_bytes()
        print("NATIVE_RELEASE_SINGLE_AFTER_MENU_PASS actual context menu dismissal, one file, exact external bytes, ghost",flush=True)
        stop(single);wait(lambda:sid not in windows(),"single receiver retired")
        # Incoming native Qt file drag: no operation is allowed before the
        # actual local drop chooser. Cancel is the default; Tab selects Copy.
        for choice in ("cancel","copy"):
            incoming=root/f"incoming-{choice}.txt";body=f"owned incoming {choice}\n".encode();incoming.write_bytes(body)
            incoming_ready=root/f"incoming-{choice}-peer.json";incoming_result=root/f"incoming-{choice}-result.json"
            sender,sid=new_client([peer,root,incoming_ready,incoming_result,incoming,"PRODUCT_INCOMING_"+choice,"send","copy"],caseenv,"product-in-"+choice,incoming_ready)
            ipc("focus",id=sid);time.sleep(.4);snapshot=windows();rects={i:tuple(w["rect"]) for i,w in snapshot.items()};x,y,w,h=rects[fmid];px,py,pw,ph=rects[sid];pt=readjson(incoming_ready)["point"];sourcep=(px+pt[0],py+pt[1]);targetp=(x+w-45,y+h-80)
            assert_hit(rects,sid,sourcep);assert_hit(rects,fmid,targetp);move(sourcep);time.sleep(.12);button(True)
            try:
                move((sourcep[0]+30,sourcep[1]));wait(lambda:stats()["drag_active"],"actual incoming Qt native drag");move(targetp);time.sleep(.18);button(False);wait(lambda:not stats()["drag_active"],"incoming native drag retired")
            finally:
                if stats()["drag_active"]:key(1,True);key(1,False)
                button(False)
            native_result=wait(lambda:readjson(incoming_result),"external sender action receipt");assert native_result["action"]==1,native_result
            modal=wait(lambda:next((i for i,w in windows().items() if i not in (fmid,sid) and w.get("modal")),None),"actual release Copy/Move/Link dialog")
            outfile=src/incoming.name;assert not outfile.exists(),"No auto-copy before explicit choice"
            capture=ipc("screenshot")["capture_id"];image=wait(lambda:ipc("screenshot_result",capture_id=capture).get("path"),"actual chooser screenshot");shutil.copyfile(image,root/f"product-chooser-{choice}.png")
            if choice=="cancel":key(1,True);key(1,False)
            else:
                key(15,True);key(15,False);time.sleep(.12);key(57,True);key(57,False)
            wait(lambda:modal not in windows(),"actual release chooser closed")
            if choice=="copy":wait(lambda:outfile.is_file() and outfile.read_bytes()==body,"actual selected Copy wrote exact owned bytes",20)
            else:assert not outfile.exists()
            assert incoming.read_bytes()==body
            print("NATIVE_RELEASE_DROP_CHOICE_PASS",choice,"real dialog, no pre-choice mutation, owned exact result",flush=True)
            stop(sender);wait(lambda:sid not in windows(),"incoming sender retired")
        stop(fmproc);wait(lambda:fmid not in windows(),"actual product client retired")

    def product_cancel_menu_repeat():
        # Ordinary release, explicit private bus or document portal and independent
        # Qt recipient. No QA input hooks or synthetic native serials.
        src=root/"cancel-menu-source";dst=root/"cancel-menu-destination"
        src.mkdir();dst.mkdir();(src/"folder").mkdir()
        source_file=src/"item-00.txt";body=b"owned cancel menu exact bytes\n";source_file.write_bytes(body)
        (src/"folder/marker.txt").write_bytes(b"owned separate folder\n")
        ready=root/"cancel-menu-peer.json";result=root/"cancel-menu-result.json"
        caseenv=dict(clientenv,WAYLAND_DEBUG="client");caseenv.pop("MYFM_TEST_CORE",None)
        fmproc,fmid=new_client([app,src],caseenv,"cancel-menu-fm",None)
        extproc,extid=new_client([peer,root,ready,result,dst,"CANCEL_MENU_PEER","receive","copy"],caseenv,"cancel-menu-peer",ready)
        maps=Path(f"/proc/{fmproc.pid}/maps").read_text()
        assert "libmyfm_gui.so" in maps and "libQt6Widgets" in maps
        ipc("focus",id=fmid);time.sleep(.45)
        snapshot=windows();assert set(snapshot)=={fmid,extid}
        rects={i:tuple(w["rect"]) for i,w in snapshot.items()}
        x,y,w,h=rects[fmid];ex,ey,ew,eh=rects[extid];r=readjson(ready)
        assert (ew,eh)==(r["width"],r["height"]) and w>=650 and h>=400
        folder=(x+248,y+124);item=(x+370,y+106);blank=(x+w-45,y+h-80)
        target=(ex+r["point"][0],ey+r["point"][1])
        for at in (folder,item,blank):assert_hit(rects,fmid,at)
        assert_hit(rects,extid,target)
        wire=root/"cancel-menu-fm.log"
        def tail(offset):return wire.read_bytes()[offset:].decode(errors="replace")
        def click_at(at,code):
            move(at);time.sleep(.08);ipc("button",code=code,pressed=True)
            time.sleep(.06);ipc("button",code=code,pressed=False)
        def mapped_popup(offset,label):
            def mapped():
                data=tail(offset)
                surf=re.search(r"xdg_surface[#@](\d+)\.get_popup\(new id xdg_popup[#@](\d+),",data)
                if not surf:return None
                role=re.search(r"xdg_popup[#@]"+surf.group(2)+r"\.configure\(",data)
                if not role:return None
                obj=re.search(r"get_xdg_surface\(new id xdg_surface[#@]"+surf.group(1)+r", wl_surface[#@](\d+)\)",data)
                if not obj:return None
                later=data[role.end():]
                return surf.group(2) if re.search(r"wl_surface[#@]"+obj.group(1)+r"\.attach\(wl_buffer[#@]\d+",later) and re.search(r"wl_surface[#@]"+obj.group(1)+r"\.commit\(",later) else None
            return wait(mapped,label,3)
        def destroyed(offset,role):return re.search(r"xdg_popup[#@]"+role+r"\.destroy\(",tail(offset))
        def outer_pixels(label):
            # Weston captures the actual submitted nested output, without
            # triggering inner MyWM screenshot mode or suppressing the ghost.
            assert release_observable and host.poll() is None
            assert (runtime/"outer").is_socket() and (runtime/"outer").stat().st_uid==os.getuid()
            with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as check:
                check.settimeout(2);check.connect(str(runtime/"outer"))
                pid,uid,_gid=struct.unpack("3i",check.getsockopt(socket.SOL_SOCKET,socket.SO_PEERCRED,12))
                assert pid==host.pid and uid==os.getuid(),"private outer capture owner mismatch"
            outputs=ipc("outputs");assert len(outputs)==1 and outputs[0]["rect"]==[0,0,1600,900] and outputs[0]["scale"]==1
            assert ipc("pointer_position")=={"x":target[0],"y":target[1]}
            folder=root/f"outer-{label}";folder.mkdir(mode=0o700)
            ce=dict(we,WAYLAND_DISPLAY="outer",HOME=str(folder))
            subprocess.run([base/"bin/weston-screenshooter","--source-type=framebuffer","--buffer-type=shm"],
                           env=ce,cwd=folder,check=True,timeout=6,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
            images=list(folder.glob("wayland-screenshot-*.png"))
            assert len(images)==1 and images[0].is_file() and not images[0].is_symlink(),images
            image=images[0]
            with image.open("rb") as f:head=f.read(24)
            assert head[:8]==b"\x89PNG\r\n\x1a\n" and head[12:16]==b"IHDR"
            width=int.from_bytes(head[16:20],"big");height=int.from_bytes(head[20:24],"big")
            assert (width,height)==(1600,900),(width,height)
            # The private nested kiosk fills the output. Probe the inner
            # ghost's card away from cursor hotspot and 28x22 fallback outline.
            # Exact target peer is static and does not paint drag hover state.
            rx,ry=target[0]+48,target[1]+16;rw,rh=44,25
            assert ex<=rx and ey<=ry and rx+rw<=ex+ew and ry+rh<=ey+eh
            raw=subprocess.check_output(["/usr/bin/ffmpeg","-v","error","-threads","1","-i",str(image),
                "-filter_threads","1","-vf",f"crop={rw}:{rh}:{rx}:{ry}:exact=1",
                "-frames:v","1","-f","rawvideo","-pix_fmt","rgb24","-threads","1","pipe:1"],env=dict(env,HOME=str(folder)),timeout=6)
            assert len(raw)==rw*rh*3
            assert ipc("pointer_position")=={"x":target[0],"y":target[1]}
            return raw
        def visible_ghost(tag,baseline):
            # Copy negotiation is not a frame fence. Sample the actual outer
            # surface until paint, without retrying the pointer gesture.
            begin=time.monotonic()
            for n in range(8):
                held=outer_pixels(f"{tag}-held-{n}")
                changed=sum(held[i:i+3]!=baseline[i:i+3] for i in range(0,len(held),3))
                elapsed=time.monotonic()-begin
                if changed>=32 and len({held[i:i+3] for i in range(0,len(held),3)})>1:
                    print("NATIVE_RELEASE_GHOST_OBSERVED",tag,n+1,round(elapsed*1000),"ms including capture",flush=True)
                    return held,changed
                if elapsed>=1:break
            raise AssertionError(("no real ghost beyond fallback/cursor",tag,changed))
        def release_drag_once(cancel):
            tag="cancel" if cancel else "finish"
            click_at(blank,272);click_at(item,272);move(target);time.sleep(.12)
            assert {i:tuple(v["rect"]) for i,v in windows().items()}==rects
            baseline=outer_pixels(tag+"-before")
            move(item);time.sleep(.1);offset=wire.stat().st_size
            down=True;button(True)
            terminal=False
            try:
                move(target)
                start=wait(lambda:re.search(r"wl_data_device[#@]\d+\.start_drag\((wl_data_source[#@]\d+), wl_surface[#@]\d+, (wl_surface[#@]\d+),",tail(offset)),"actual native drag source and icon surface")
                owned=re.escape(start.group(1));icon=re.escape(start.group(2))
                def mapped_icon():
                    data=tail(offset)
                    attached=re.search(icon+r"\.attach\(wl_buffer[#@]\d+",data)
                    return attached and re.search(icon+r"\.commit\(",data[attached.end():])
                wait(mapped_icon,"exact native drag icon buffer attached then committed")
                wait(lambda:re.search(owned+r"\.action\(1\)",tail(offset)),"actual independent Copy action on exact source")
                assert {i:tuple(v["rect"]) for i,v in windows().items()}==rects
                held,changed=visible_ghost(tag,baseline)
                assert {i:tuple(v["rect"]) for i,v in windows().items()}==rects
                assert not result.exists() and not list(dst.iterdir()) and source_file.read_bytes()==body
                if cancel:
                    key(1,True);key(1,False)
                    wait(lambda:re.search(owned+r"\.cancelled\(",tail(offset)),"actual cancelled source lifecycle")
                    terminal=True;button(False);down=False
                    assert not re.search(owned+r"\.dnd_finished\(",tail(offset))
                else:
                    button(False);down=False
                    wait(lambda:re.search(owned+r"\.dnd_finished\(",tail(offset)),"actual source finished")
                    terminal=True
                    assert not re.search(owned+r"\.cancelled\(",tail(offset))
                assert len(re.findall(r"wl_data_device[#@]\d+\.start_drag\(",tail(offset)))==1
                # Exact same synthetic point after physical release, with
                # no ghost and no unrelated tile/peer redraw in the ROI.
                time.sleep(.12)
                after=outer_pixels(tag+"-retired")
                assert after==baseline,("native ghost pixels retained or peer changed",tag)
                print("NATIVE_RELEASE_OUTER_GHOST_PIXELS",tag,changed,hashlib.sha256(baseline).hexdigest(),hashlib.sha256(held).hexdigest(),flush=True)
            finally:
                if not terminal:key(1,True);key(1,False)
                if down:button(False)
        def drag_once(cancel):
            click_at(blank,272);click_at(item,272);move(item);time.sleep(.1)
            base=stats();assert not base["drag_active"];offset=wire.stat().st_size
            down=True;button(True)
            try:
                move(target)
                wait(lambda:v if (v:=stats())["drags"]==base["drags"]+1 and v["drag_active"] and v["drag_icon_frames"]>base["drag_icon_frames"] else None,"actual fresh native drag and ghost")
                start=wait(lambda:re.search(r"wl_data_device[#@]\d+\.start_drag\((wl_data_source[#@]\d+),",tail(offset)),"exact native drag source")
                owned=re.escape(start.group(1))
                wait(lambda:re.search(owned+r"\.action\(1\)",tail(offset)),"actual independent Copy action on exact source")
                if cancel:
                    key(1,True);key(1,False)
                    wait(lambda:not stats()["drag_active"],"actual native Escape cancellation")
                    wait(lambda:re.search(owned+r"\.cancelled\(",tail(offset)),"actual cancelled source lifecycle")
                    button(False);down=False
                    assert not re.search(owned+r"\.dnd_finished\(",tail(offset))
                else:
                    button(False);down=False
                    wait(lambda:not stats()["drag_active"],"actual native successful retirement")
                    wait(lambda:re.search(owned+r"\.dnd_finished\(",tail(offset)),"actual source finished")
                    assert not re.search(owned+r"\.cancelled\(",tail(offset))
            finally:
                if stats()["drag_active"]:key(1,True);key(1,False)
                if down:button(False)
            assert stats()["drags"]==base["drags"]+1
        capture=ipc("screenshot")["capture_id"];image=wait(lambda:ipc("screenshot_result",capture_id=capture).get("path"),"ordinary product geometry screenshot")
        shutil.copyfile(image,root/"cancel-menu-before.png")
        (release_drag_once if release_observable else drag_once)(True)
        assert not result.exists() and not list(dst.iterdir()) and source_file.read_bytes()==body
        print("NATIVE_RELEASE_CANCEL_BEFORE_CONTEXT_PASS",flush=True)
        # Leave the first mapped folder popup active through two successive
        # genuine stationary right press/release pairs. It may stay mapped
        # or be replaced, but it must never disappear without replacement.
        offset=wire.stat().st_size;click_at(folder,273);role=mapped_popup(offset,"first folder context after cancelled drag")
        capture=ipc("screenshot")["capture_id"];image=wait(lambda:ipc("screenshot_result",capture_id=capture).get("path"),"actual folder menu screenshot")
        shutil.copyfile(image,root/"cancel-menu-first-popup.png")
        for i in range(2):
            offset=wire.stat().st_size
            ipc("button",code=273,pressed=True);time.sleep(.06);ipc("button",code=273,pressed=False);time.sleep(.18)
            data=tail(offset)
            old=bool(destroyed(offset,role))
            fresh=bool(re.search(r"get_popup\(new id xdg_popup[#@]\d+",data))
            assert not old or fresh,("cancelled drag left a broken popup chain",i,data)
            if old:role=mapped_popup(offset,f"stationary replacement {i+2}")
            else:assert not re.search(r"xdg_popup[#@]"+role+r"\.popup_done\(",data),data
            print("NATIVE_RELEASE_CANCEL_CONTEXT_CHAIN",i+2,"replacement" if old else "retained",flush=True)
        offset=wire.stat().st_size;key(1,True);key(1,False);wait(lambda:destroyed(offset,role),"actual folder popup dismissed")
        # Move off the popup and use one ordinary fresh file drag; never
        # retry if it fails, nor credit a canceled or malformed transfer.
        assert not result.exists() and not list(dst.iterdir())
        (release_drag_once if release_observable else drag_once)(False)
        receipt=wait(lambda:readjson(result),"fresh independent receiver exact receipt")
        assert receipt["action"]==1 and list(dst.iterdir())==[dst/source_file.name]
        assert (dst/source_file.name).read_bytes()==source_file.read_bytes()==body
        assert (src/"folder/marker.txt").read_bytes()==b"owned separate folder\n"
        print("NATIVE_RELEASE_CANCEL_CONTEXT_FRESH_DRAG_PASS three real stationary context presses, exact one subsequent cross-app file and rendered ghost",flush=True)
        if private_bus_case:
            # Dismiss and reopen on an actual blank area before starting a
            # fresh drag from the release to a separate Qt test peer.
            for i in range(3):
                offset=wire.stat().st_size;click_at(blank,273)
                role=mapped_popup(offset,f"blank after successful drag {i+1}")
                offset=wire.stat().st_size;key(1,True);key(1,False)
                wait(lambda:destroyed(offset,role),"blank popup dismissed")
            print("NATIVE_RELEASE_POST_DROP_BLANK_REPEAT_PASS",flush=True)
            stop(extproc);wait(lambda:extid not in windows(),"retire first recipient")
            ipc("workspace",bank="normal",slot=2);time.sleep(.45)
            dst=root/"workspace-destination";dst.mkdir()
            ready=root/"workspace-peer.json";result=root/"workspace-result.json"
            extproc,extid=new_client([peer,root,ready,result,dst,"WORKSPACE_PEER","receive","copy"],caseenv,"workspace-peer",ready)
            time.sleep(.45)
            def single_window(ident):
                snapshot=windows()
                assert set(snapshot)=={ident},snapshot
                return tuple(snapshot[ident]["rect"])
            ex,ey,ew,eh=single_window(extid)
            r=readjson(ready)
            assert (ew,eh)==(r["width"],r["height"])
            target=(ex+r["point"][0],ey+r["point"][1])
            move(target);time.sleep(.12)
            baseline=outer_pixels("workspace-before")
            ipc("workspace",bank="normal",slot=1);time.sleep(.45)
            x,y,w,h=single_window(fmid)
            item=(x+370,y+106);blank=(x+w-45,y+h-80)
            click_at(blank,272);move(item);time.sleep(.10)
            offset=wire.stat().st_size;button(True)
            try:
                move((item[0]+32,item[1]))
                start=wait(lambda:re.search(r"wl_data_device[#@]\d+\.start_drag\((wl_data_source[#@]\d+), wl_surface[#@]\d+, wl_surface[#@]\d+,",tail(offset)),"workspace drag admission")
                owned=re.escape(start.group(1))
                # Use the normal workspace keybinding during the pointer grab.
                key(125,True);key(3,True);key(3,False);key(125,False)
                time.sleep(.45)
                assert single_window(extid)==(ex,ey,ew,eh)
                assert not re.search(owned+r"\.cancelled\(",tail(offset)),"workspace switch cancelled original drag"
                move(target)
                wait(lambda:re.search(r"wl_data_offer[#@]\d+\.accept\(\d+, .text/uri-list", (root/"workspace-peer.log").read_text()),"workspace peer accepted URI")
                wait(lambda:re.search(owned+r"\.action\(1\)",tail(offset)),"workspace Copy action")
                _,changed=visible_ghost("workspace",baseline)
                assert not result.exists() and not list(dst.iterdir())
            finally:button(False)
            wait(lambda:re.search(owned+r"\.dnd_finished\(",tail(offset)),"workspace source finished")
            assert not re.search(owned+r"\.cancelled\(",tail(offset))
            assert len(re.findall(r"wl_data_device[#@]\d+\.start_drag\(",tail(offset)))==1
            receipt=wait(lambda:readjson(result),"workspace destination receipt")
            assert receipt["action"]==1 and list(dst.iterdir())==[dst/source_file.name]
            assert (dst/source_file.name).read_bytes()==source_file.read_bytes()==body
            time.sleep(.15)
            assert outer_pixels("workspace-retired")==baseline
            print("NATIVE_RELEASE_WORKSPACE_COPY_PASS",changed,"ghost pixels, one start, exact bytes",flush=True)
        stop(extproc);stop(fmproc);wait(lambda:extid not in windows() and fmid not in windows(),"owned product clients retired")

    # The guarded native test entry requires the readiness file's parent
    # to be a strict descendant of the fixture root. Keep these receipts
    # outside both visible source and destination trees.
    points=root/"points"
    points.mkdir(mode=0o700)
    if first_case in ("out-multi-product","out-single-product"):
        assert not raw_mode and not no_portal and not first_cross
        product_multi_repeat()
    if private_bus_case:
        assert controlled_portal and no_portal and not raw_mode and not first_cross
        product_cancel_menu_repeat()
    elif first_case in ("out-cancel-menu-repeat-product","out-cancel-menu-repeat-product-release-observable"):
        assert not raw_mode and not no_portal and not first_cross
        product_cancel_menu_repeat()
    if os.environ.get("MYFM_TEST_EXTERNAL_CASES")=="out-multi-repeat":
        assert not raw_mode and not no_portal and not first_cross
        multi_repeat()
    for outgoing in (True,False):
        for action in (("copy","move","move-only","plain","fm-plain","archive-nested") if outgoing else ("copy","move","move-only","mixed","fail-copy","plain","choose-move","choose-link","choose-cancel")):
            tag=("out-" if outgoing else "in-")+action
            requested=set(filter(None,os.environ.get("MYFM_TEST_EXTERNAL_CASES","").split(",")))
            if requested and tag not in requested:continue
            if action.startswith("choose-") and (not raw_mode or tag not in requested):
                print(f"SKIP {tag}: explicit private raw-URI chooser operation",flush=True)
                continue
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
            ordinary=action in ("plain","fm-plain","choose-move","choose-link","choose-cancel")
            fm_peer=action=="fm-plain"
            caseenv=dict(clientenv)
            if recover or ordinary or archive_case or (raw_mode and not outgoing):
                # Capture both actual wire clients even in a full matrix,
                # but no trace for unrelated cases or helper processes.
                caseenv["WAYLAND_DEBUG"]="client"
            choice_ready=points/f"{tag}-choice.json"
            plan={"ready":str(fmready),"kind":("blank" if ordinary else "source") if outgoing else ("blank-transit" if recover else "blank"),
                  "names":archive_names if archive_case else [name] if outgoing else [],"tag":f"MYFM_{tag}"}
            if not outgoing:plan["choiceReady"]=str(choice_ready)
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
            feedback=points/f"{tag}-blank-feedback" if fm_peer and not first_cross else None
            if fm_peer:
                peerready=points/f"{tag}-second-fm.json"
                extproc,extid=new_client([app,dst,"--dnd-points-test"],
                    dict(caseenv,MYFM_PRIVATE_DND_PLAN=json.dumps({"ready":str(peerready),"kind":"blank",
                        "names":[],"tag":f"EXTERNAL_{tag}","choiceReady":str(choice_ready),"dropProof":str(feedback) if feedback else ""})),f"{tag}-external",peerready)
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
            drag(a if outgoing else b,b if outgoing else a,action,transit,rects,specs,source_id,target_id,clear_at=clear_at,feedback=feedback)
            if fm_peer:
                assert not expected.exists() and origin.read_bytes()==body,"no mutation before explicit Copy"
                choose_drop(choice_ready,"localDropCopy")
                wait(lambda:expected.is_file() and expected.read_bytes()==body,"second MyFM exact copy",20)
                assert origin.read_bytes()==body,"ordinary Copy removed or altered source"
                if feedback:
                    baseline=readjson(Path(str(feedback)+".baseline.json"))
                    active=readjson(Path(str(feedback)+".active.json"))
                    clear=sample_feedback(feedback,"clear")
                    assert baseline["point"]==active["point"]==clear["point"] and baseline["pixel"]==active["pixel"]==clear["pixel"],(baseline,active,clear)
                    print("NATIVE_BLANK_DESTINATION_UNTINTED_PASS unchanged blank pixel through actual drag and explicit Copy",flush=True)
                finished_wire(root/f"{tag}-fm.log",root/f"{tag}-external.log","1",target_finishes=True)
                verify_held_ghost(tag,origin,expected,body)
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
            if not outgoing and not rejected:
                assert r["action"]==1 and not expected.exists() and not expected.is_symlink() and origin.read_bytes()==body,(tag,r)
                choice={"choose-move":"localDropMove","choose-link":"localDropLink","choose-cancel":"localDropCancel"}.get(action,"localDropCopy")
                choose_drop(choice_ready,choice)
            if action=="fail-copy":
                assert r["action"]==1,(tag,r)
                # Prove that the real target admitted a COPY worker and
                # that its deterministic refusal did not promise Move.
                wait(lambda:failure.is_file() and failure.read_text().endswith("\n"),"failing copy worker invoked")
                args=failure.read_text().splitlines()
                assert len(args)==2 and args[0]=="drop-batch-task",args
                receipt=json.loads(args[1])
                assert receipt["op"]=="copy" and receipt["destination"]["path"]==str(dst),receipt
                assert [row["path"] for row in receipt["sources"]]==[str(origin)],receipt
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
            if rejected or action=="fail-copy" or action=="choose-cancel":
                # No source-side deletion or destination mutation after
                # rejection or asynchronous copy-worker failure. Leave
                # the source unchanged even after the event loop settles.
                time.sleep(.5)
                assert not expected.exists() and not expected.is_symlink(),(tag,expected)
                if rejected and not outgoing:assert not choice_ready.exists(),"rejected offer displayed a chooser"
            elif not (raw_mode and outgoing):
                wait(lambda:expected.is_file() and expected.read_bytes()==body,f"{tag} transferred exact bytes",20)
            if action=="choose-link":
                assert expected.is_symlink() and os.readlink(expected)==str(origin),(tag,expected)
            if action=="choose-move":
                assert not origin.exists() and not origin.is_symlink(),(tag,origin)
            else:assert origin.is_file() and origin.read_bytes()==body,(tag,origin)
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
            mode_label="RAW_URI" if raw_mode else ("QT_CONTROLLED_PORTAL" if controlled_portal else "QT_PORTAL")
            outcome="worker failure" if action=="fail-copy" else ("rejection" if rejected else
                {"choose-cancel":"explicit Cancel","choose-link":"exact Link","choose-move":"explicit Move"}.get(action,
                    "exact URI/readback" if raw_mode and outgoing else "exact copy"))
            if ordinary:
                source_tag=f"{tag}-fm" if outgoing else f"{tag}-external"
                target_tag=f"{tag}-external" if outgoing else f"{tag}-fm"
                finished_wire(root/f"{source_tag}.log",root/f"{target_tag}.log","1" if outgoing else "3",target_finishes=True)
            verify_held_ghost(tag,origin,expected,body)
            source_outcome="source moved by explicit app operation" if action=="choose-move" else "source retained"
            print(f"NATIVE_WAYLAND_EXTERNAL {mode_label} {tag} PASS truthful action, {source_outcome}, {outcome}",flush=True)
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
