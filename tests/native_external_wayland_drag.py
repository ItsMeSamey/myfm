#!/usr/bin/env python3
"""Real external Qt Wayland URI-list copy/move in both directions.

Requires isolated bwrap runtime (no physical devices/network/user bus), exact
package GUI/core, private nested MyWM, Weston, and the small compiled peer.
The MyFM test hook reports widget coordinates only; all drag events are native
pointer/button/key events in the private compositor.
"""
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import subprocess
import sys
import time
import urllib.parse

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
for key in ("DISPLAY","WAYLAND_DISPLAY","WAYLAND_SOCKET","QT_QPA_PLATFORMTHEME","QT_STYLE_OVERRIDE","XAUTHORITY"):
    env.pop(key,None)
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

# No actual device discovery or mutations. Only local file operations inside
# the writeable test tree; outer bwrap binds everything else read-only.
install=root/"install"
(install/"build").mkdir(parents=True)
(install/"target/release").mkdir(parents=True)
app=install/"build/myfm"
shutil.copy2(gui,app)
script=install/"target/release/myfm-core"
script.write_text("#!/bin/sh\ncase \"$1\" in devices|mtp*) printf '[]\\n'; exit 0;; esac\nexec "+shlex.quote(str(core))+" \"$@\"\n")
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
    def point(window,ready,key):
        def sample():
            r=readjson(ready);w=windows().get(window)
            if not r or not w:return None
            x,y,width,height=w["rect"]
            if (width,height)!=(r["width"],r["height"]):return None
            p=r.get(key)
            if not p:return None
            assert 0<=p[0]<width and 0<=p[1]<height,(r,w)
            return x+p[0],y+p[1]
        return wait(sample,f"stable point {ready.name}")
    def move(p):ipc("pointer",x=p[0],y=p[1])
    def button(pressed):ipc("button",code=272,pressed=pressed)
    def key(code,pressed):ipc("key",code=code,pressed=pressed)
    def drag(sx,tx,action):
        mod=29 if action=="copy" else 42 # evdev left Ctrl / Shift
        move(sx);time.sleep(.12)
        button(True)
        try:
            # Initiate without modifiers so MyFM treats the initial click
            # as a drag rather than range selection. Modifier is introduced
            # after crossing the real native drag distance.
            dx=24 if tx[0]>=sx[0] else -24
            move((sx[0]+dx,sx[1]));time.sleep(.20)
            key(mod,True)
            for i in range(1,13):
                move((sx[0]+dx+(tx[0]-sx[0]-dx)*i//12,sx[1]+(tx[1]-sx[1])*i//12))
                time.sleep(.035)
            time.sleep(.30)
            button(False);time.sleep(.15)
        finally:
            button(False);key(mod,False)
    for outgoing in (True,False):
        for action in ("copy","move","move-only"):
            tag=("out-" if outgoing else "in-")+action
            src=root/f"{tag}-source";dst=root/f"{tag}-destination"
            src.mkdir();dst.mkdir()
            name="external % 日本語.txt"
            origin=src/name;expected=dst/name
            body=(tag+" synthetic exact bytes\n").encode();origin.write_bytes(body)
            fmready=root/f"{tag}-fm.json";peerready=root/f"{tag}-peer.json";result=root/f"{tag}-result.json"
            plan={"ready":str(fmready),"kind":"source" if outgoing else "blank",
                  "names":[name] if outgoing else [],"tag":f"MYFM_{tag}"}
            fmproc,fmid=new_client([app,src if outgoing else dst,"--dnd-points-test"],
                dict(clientenv,MYFM_PRIVATE_DND_PLAN=json.dumps(plan)),f"{tag}-fm",fmready)
            extproc,extid=new_client([peer,root,peerready,result,dst if outgoing else origin,
                f"EXTERNAL_{tag}","receive" if outgoing else "send",action],clientenv,f"{tag}-external",peerready)
            a=point(fmid,fmready,"source" if outgoing else "target")
            b=point(extid,peerready,"point")
            drag(a if outgoing else b,b if outgoing else a,action)
            r=wait(lambda:readjson(result),f"{tag} external actual drop/drag-exec")
            # External transfers are deliberately copy-only at an async
            # boundary. Shift must not misreport success as Move, which
            # could cause an unrelated source app to delete its only copy.
            assert r["action"]==(0 if action=="move-only" else 1),(tag,r)
            if outgoing and action=="move-only":
                assert r["has-uris"] and r["offered"]==1,(tag,r)
            elif outgoing:
                assert Path(r["source"])==origin and Path(r["destination"])==expected,(tag,r)
                uri=r["uri-list"].strip()
                assert Path(urllib.parse.unquote(urllib.parse.urlsplit(uri).path))==origin,(tag,r)
            if action=="move-only":
                # No accepted move, no asynchronous copy started. Leave
                # the source unchanged even after the event loop settles.
                time.sleep(.5)
                assert not expected.exists(),(tag,expected)
            else:
                wait(lambda:expected.is_file() and expected.read_bytes()==body,f"{tag} transferred exact bytes",20)
            assert origin.is_file() and origin.read_bytes()==body,(tag,origin)
            print(f"NATIVE_WAYLAND_EXTERNAL {tag} PASS truthful action, source retained, {'rejection' if action=='move-only' else 'exact copy'}",flush=True)
            stop(extproc);stop(fmproc)
            wait(lambda:fmid not in windows() and extid not in windows(),"previous windows removed")
finally:
    for p in reversed(processes):stop(p)
    for log in logs:log.close()
