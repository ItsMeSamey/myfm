#!/usr/bin/env python3
"""Actual MyFM native Wayland drag/drop via an isolated MyWM compositor.

Uses the compositor's existing pointer/button IPC on a private nested
session only. The GUI hook reports coordinates/setup; no synthesized Qt
drop events, no direct operation callbacks, no discovered host device.
Expects exact packaged binaries and an existing Weston/bwrap.
"""
import argparse
import json
import os
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse
import zipfile
from private_document_portal import PrivateDocumentPortal
from qa_bundle import install_gui

ROOT = pathlib.Path(__file__).resolve().parents[1]
WORKER = ROOT / "tests/fixtures/mtp_rw_ui_worker.py"


def wait(predicate, label, timeout=12):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        result = predicate()
        if result:
            return result
        time.sleep(.04)
    raise AssertionError("Timed out: " + label)


class Desktop:
    def __init__(self, root, wm, weston_prefix, parent_pid_ns, parent_mnt_ns, use_portal=True):
        self.root = root
        self.procs = []
        self.runtime = root / "runtime"
        home = root / "wm-home"
        for p in (self.runtime, home, root/"config", root/"cache", root/"state", root/"data"):
            p.mkdir(mode=0o700,exist_ok=True)
        self.live_topology=os.environ.get("MYFM_PRIVATE_LIVE_TOPOLOGY")=="1"
        if self.live_topology:(root/"config/mywm").mkdir(mode=0o700)
        if self.live_topology:(root/"config/mywm/input.conf").write_text("mouse_sensitivity = -0.5\ntouchpad_sensitivity = -0.5\ndrag_lock = true\nrepeat_rate = 40\nrepeat_delay = 190\n")
        self.env = dict(os.environ, HOME=str(home), XDG_RUNTIME_DIR=str(self.runtime),
                        XDG_CONFIG_HOME=str(root/"config"), XDG_CACHE_HOME=str(root/"cache"),
                        XDG_STATE_HOME=str(root/"state"), XDG_DATA_HOME=str(root/"data"),
                        DBUS_SESSION_BUS_ADDRESS=f"unix:path={self.runtime}/no-session",
                        DBUS_SYSTEM_BUS_ADDRESS=f"unix:path={self.runtime}/no-system",
                        LIBGL_ALWAYS_SOFTWARE="1", LP_NUM_THREADS="1",
                        __EGL_VENDOR_LIBRARY_FILENAMES="/usr/share/glvnd/egl_vendor.d/50_mesa.json")
        for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "QT_QPA_PLATFORMTHEME",
                    "QT_STYLE_OVERRIDE", "QT_SCALE_FACTOR", "QT_SCREEN_SCALE_FACTORS", "XAUTHORITY"):
            self.env.pop(key, None)
        self.portal=None
        if use_portal:
            self.portal=PrivateDocumentPortal(root,self.env,parent_pid_ns,parent_mnt_ns)
            self.env.update(DBUS_SESSION_BUS_ADDRESS=self.portal.env["DBUS_SESSION_BUS_ADDRESS"],
                            DBUS_SYSTEM_BUS_ADDRESS=self.portal.env["DBUS_SYSTEM_BUS_ADDRESS"])
        try:
            weston_env = dict(self.env)
            if weston_prefix:
                base = pathlib.Path(weston_prefix)
                backend = next((base/"lib").rglob("headless-backend.so"))
                modules = backend.parent
                weston_bin = base/"bin/weston"
                weston_env.update(
                    LD_LIBRARY_PATH=f"{base}/lib:{base}/lib/weston",
                    WESTON_MODULE_MAP=f"headless-backend.so={backend};pixman-renderer.so={modules}/pixman-renderer.so;kiosk-shell.so={base}/lib/weston/kiosk-shell.so")
            else:
                weston_bin = shutil.which("weston")
            assert weston_bin
            self.launch([weston_bin,"--backend=headless","--renderer=pixman","--shell=kiosk",
                         "--socket=dnd-parent",*(["--width=1920","--height=1080","--scale=2"] if self.live_topology else ["--width=1600","--height=900"]),"--no-config","--idle-time=0",
                         f"--log={root}/weston.log"],weston_env,"weston-start")
            wait(lambda:(self.runtime/"dnd-parent").is_socket(),"private Weston socket")
            wm_env=dict(self.env,WAYLAND_DISPLAY="dnd-parent")
            if os.environ.get("MYFM_PRIVATE_IME")=="1":wm_env.update(WAYLAND_DEBUG="client")
            self.launch([wm],wm_env,"mywm")
            def ctl_ready():
                m = re.search(r"mywm nested socket: ([^\s]+)",(root/"mywm.log").read_text(errors="replace"))
                return m.group(1) if m and (self.runtime/f"mywm-{m.group(1)}.ctl").is_socket() else None
            display = wait(ctl_ready,"private MyWM socket")
            self.ctl = self.runtime/f"mywm-{display}.ctl"
            self.stats_socket=self.runtime/f"mywm-{display}.stats"
            wait(lambda:self.stats_socket.is_socket(),"private MyWM statistics")
            # Wait for the real parent output configure; initial winit
            # observation can precede the actual scale event.
            if self.live_topology:
                outputs=wait(lambda:rows if (rows:=self.ipc("outputs")) and len(rows)==1 and rows[0]["scale"]==2.0 and rows[0]["rect"]==[0,0,1920,1080] else None,"actual scale2 logical1920x1080",5)
                print("ACTUAL_PRIVATE_OUTPUT",outputs,flush=True)
                self.ipc("workspace",bank="normal",slot=1)
            self.env.update(WAYLAND_DISPLAY=display,QT_QPA_PLATFORM="wayland",
                            QT_WAYLAND_DISABLE_WINDOWDECORATION="1")

        except BaseException:
            self.close()
            raise

    def launch(self, args, env, tag):
        if tag=="mywm" and os.environ.get("MYFM_PRIVATE_IME")=="1":
            server,provider=socket.socketpair();control,endpoint=socket.socketpair(socket.AF_UNIX,socket.SOCK_DGRAM)
            env=dict(env,WAYLAND_DEBUG='client',MYWM_PRIVATE_IME_FIXTURE='1',MYWM_PRIVATE_IME_SERVER_FD=str(server.fileno()));env.pop('MYWM_IME_EXEC',None)
            with (self.root/'mywm.log').open('wb') as log:proc=subprocess.Popen([*args,'--test-ime-private'],env=env,stdout=log,stderr=subprocess.STDOUT,pass_fds=(server.fileno(),))
            self.procs.append(proc);server.close()
            pe=dict(env,WAYLAND_SOCKET=str(provider.fileno()),MYWM_DICTATION='1');pe.pop('WAYLAND_DISPLAY',None);pe.pop('MYWM_PRIVATE_IME_SERVER_FD',None)
            with (self.root/'provider.log').open('wb') as log:pp=subprocess.Popen(['/inputs/mykb/mykb-ime'],env=pe,stdin=endpoint,stdout=log,stderr=subprocess.STDOUT,pass_fds=(provider.fileno(),))
            self.procs.append(pp);provider.close();endpoint.close();self.control=control
            return proc
        with (self.root/(tag+".log")).open("wb") as log:
            proc = subprocess.Popen(args,env=env,stdout=log,stderr=subprocess.STDOUT)
        self.procs.append(proc)
        return proc

    def ipc(self, action, **args):
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as s:
            s.settimeout(3)
            s.connect(str(self.ctl))
            s.sendall(json.dumps(dict(action=action,**args)).encode()+b"\n")
            reply=json.loads(s.makefile().readline())
        assert reply["ok"],reply
        return reply["result"]

    def stats(self):
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as s:
            s.settimeout(4);s.connect(str(self.stats_socket))
            return json.loads(s.makefile().read())

    def windows(self):
        return {w["id"]:w for w in self.ipc("windows") if w["rect"]}

    def client(self, binary, location, env, plan):
        fake=pathlib.Path(binary).parent.parent/"target/release/myfm-core"
        assert fake.is_file()
        env=dict(env,MYFM_TEST_CORE=str(fake))
        old = set(self.windows())
        ready = pathlib.Path(plan["ready"])
        proc = self.launch([binary, location, "--dnd-points-test"],
                           dict(env,MYFM_PRIVATE_DND_PLAN=json.dumps(plan)),plan["tag"])
        ident = wait(lambda:next(iter(set(self.windows())-old),None),"actual client Wayland surface")
        wait(lambda:ready.exists() and proc.poll() is None,"client points "+plan["tag"])
        return proc,ident,ready

    def geometry(self, client, point):
        proc,ident,ready=client
        def aligned():
            assert proc.poll() is None,(proc.returncode,ready)
            w=self.windows().get(ident)
            if not w or not ready.exists():return None
            p=json.loads(ready.read_text())
            x,y,width,height=w["rect"]
            # Use no client-side decoration; ensure local QWidget size
            # agrees with compositor geometry before interpreting points.
            if (width,height)!=(p["width"],p["height"]):return None
            if not p[point]:return None
            px,py=p[point]
            assert 0<=px<width and 0<=py<height,(w,p)
            return x+px,y+py
        return wait(aligned,f"matching compositor/client geometry: {ready.name}")

    def drag(self, source, receiver, *, shift=False, ctrl=False, cancel=False, settle=.7, require_start=True, via_transit=False, feedback=None):
        self.ipc("focus",id=source[1])
        sx,sy=self.geometry(source,"source")
        tx,ty=self.geometry(receiver,"target")
        assert (sx,sy)!=(tx,ty)
        transit=self.geometry(receiver,"transit") if via_transit else None
        if transit:assert transit!=(tx,ty)
        def sample(phase):
            request=pathlib.Path(f"{feedback}.{phase}.request")
            output=pathlib.Path(f"{feedback}.{phase}.json")
            request.touch(exist_ok=False)
            def read():
                try:return json.loads(output.read_text())
                except (FileNotFoundError,json.JSONDecodeError):return None
            return wait(read,"native drop pane "+phase)
        baseline=sample("baseline") if feedback else None
        before=self.stats()["drags"]
        self.ipc("pointer",x=sx,y=sy)
        time.sleep(.10)
        self.ipc("button",code=272,pressed=True)
        modifier=42 if shift else 29 if ctrl else None
        try:
            dx = 25 if tx>=sx else -25
            self.ipc("pointer",x=sx+dx,y=sy)
            if require_start:
                # QDrag may return to the native event loop before the
                # start_drag wire request is dispatched. Wait for the
                # compositor's real admission, not a fixed delay guess.
                wait(lambda:(v if (v:=self.stats())["drags"]==before+1 and v["drag_active"] else None),
                     "native start_drag admission",max(4,settle+2))
            else:time.sleep(settle)
            if modifier:self.ipc("key",code=modifier,pressed=True)
            ox,oy=sx+dx,sy
            if transit:
                # Force the first entry into this viewport at the declared
                # invalid header (or valid row for the inverse test), not
                # a guessed desktop coordinate. Then move within that widget.
                self.ipc("pointer",x=transit[0],y=transit[1])
                time.sleep(.35)
                assert self.stats()["drag_active"],"drag retired while over transit point"
                ox,oy=transit
            for i in range(1,13):
                self.ipc("pointer",x=ox+(tx-ox)*i//12,y=oy+(ty-oy)*i//12)
                time.sleep(.025)
            time.sleep(.55)
            if feedback:assert self.stats()["drag_active"],"blank feedback sampled after drag retired"
            active=sample("active") if feedback else None
            if cancel:
                self.ipc("key",code=1,pressed=True)
                self.ipc("key",code=1,pressed=False)
        finally:
            self.ipc("button",code=272,pressed=False)
            if modifier:self.ipc("key",code=modifier,pressed=False)
        wait(lambda:not self.stats()["drag_active"],"native drag retirement")
        if feedback:
            clear=sample("clear")
            assert baseline["point"]==active["point"]==clear["point"],(baseline,active,clear)
            assert baseline["pixel"]==active["pixel"]==clear["pixel"],(baseline,active,clear)
            print("NATIVE_BLANK_DESTINATION_UNTINTED_PASS unchanged blank pixel through real drag",flush=True)

    def chord(self, client, code, *, blank=False):
        self.ipc("focus",id=client[1])
        if blank:
            x,y=self.geometry(client,"target")
            self.ipc("pointer",x=x,y=y)
            self.ipc("button",code=272,pressed=True)
            self.ipc("button",code=272,pressed=False)
        self.ipc("key",code=29,pressed=True)
        try:
            self.ipc("key",code=code,pressed=True)
            self.ipc("key",code=code,pressed=False)
        finally:self.ipc("key",code=29,pressed=False)

    def stop(self, *clients):
        for entry in clients:
            proc=entry[0]
            if proc.poll() is None:
                proc.terminate()
                try:proc.wait(timeout=4)
                except subprocess.TimeoutExpired:proc.kill();proc.wait()
        wait(lambda:not self.windows(),"all fixture surfaces retired")

    def close(self):
        for proc in reversed(self.procs):
            if proc.poll() is None:
                proc.terminate()
                try:proc.wait(timeout=4)
                except subprocess.TimeoutExpired:proc.kill();proc.wait()
        if self.portal:self.portal.close()


def run_cases(root, gui, core, wm, weston, cases, parent_pid_ns, parent_mnt_ns, same_process_only):
    install=root/"install"
    (install/"build").mkdir(parents=True)
    (install/"target/release").mkdir(parents=True)
    (install/".tmp").mkdir()
    exe=install/"build/myfm"
    install_gui(gui,exe)
    fake=install/"target/release/myfm-core"
    fake.write_text("#!"+sys.executable+"\n"+'''import os,runpy,sys
assert sys.argv[1]=="--core";sys.argv.pop(1)
a=sys.argv[1:]
if a==["devices"]:print("[]");sys.exit(0)
real=os.environ["MYFM_MTP_RW_REAL_CORE"]
if os.environ.get("MYFM_DND_NATIVE_LIBMTP")=="1" and a and a[0] in ("mtp-session","mtp-detect"):
    lib=os.environ["MYFM_TEST_FAKE_MTP_LIBRARY"]
    assert lib=="/inputs/fake-libmtp.so" and os.path.isfile(lib)
    os.execve(real,[real,"--core",*a],dict(os.environ,LD_PRELOAD=lib))
if os.environ.get("MYFM_DND_MTP")=="1":
    runpy.run_path(os.environ["MYFM_DND_MTP_WORKER"],run_name="__main__")
    sys.exit(0)
if a==["mtp-detect"]:print("[]");sys.exit(0)
if a and (a[0].startswith("mtp-") or a[0] in ("open","open-with") or (a[0]=="scan" and len(a)>1 and a[1].startswith("mtp:/"))):sys.exit(92)
real=os.environ["MYFM_MTP_RW_REAL_CORE"]
os.execv(real,[real,"--core",*a])
''')
    fake.chmod(0o700)
    d=Desktop(root,wm,weston,parent_pid_ns,parent_mnt_ns,use_portal=not same_process_only)
    def client_env(case,sub,mtp=False):
        p=case/sub
        p.mkdir()
        env=dict(d.env,MYFM_PRIVATE_DRAG_TEST="1",MYFM_PRIVATE_DND_ROOT=str(root),
                 MYFM_TEST_TRASH_HOME_ONLY="1",MYFM_TEST_DISABLE_STREAM_DRAG="1",
                 MYFM_MTP_RW_REAL_CORE=str(core),MYFM_DND_MTP_WORKER=str(WORKER),
                 MYFM_DND_MTP="1" if mtp else "0",MYFM_MTP_RW_TEST_DIR=str(case),
                 MYFM_MTP_RW_AUDIT=str(case/"mtp-audit.jsonl"))
        for key,name in (("HOME","home"),("XDG_CONFIG_HOME","config"),("XDG_DATA_HOME","data"),
                         ("XDG_CACHE_HOME","cache"),("XDG_STATE_HOME","state"),("TMPDIR","tmp")):
            target=p/name;target.mkdir(mode=0o700);env[key]=str(target)
        return env
    def launch(case, location, env, sub, kind, names=(), destination="", label="", task_receipt="", task_count=1, clipboard_ready="", clipboard_revoke=False, ordinary_clipboard="", ordinary_proof="",drop_proof="",choice_ready="",task_title="Copy from device"):
        tag=case.name+"-"+sub
        return d.client(exe, str(location), env, dict(ready=str(case/(sub+".json")),kind=kind,
                           tag=tag,names=list(names),destination=str(destination),label=label,taskReceipt=str(task_receipt),taskReceiptCount=task_count,taskTitle=task_title,clipboardReady=str(clipboard_ready),clipboardRevokeTest=clipboard_revoke,ordinaryClipboard=str(ordinary_clipboard),ordinaryClipboardProof=str(ordinary_proof),dropProof=str(drop_proof),choiceReady=str(choice_ready),clipboardTest=case.name in ("mtp-clipboard-repeat","mtp-clipboard-active-replacement")))
    def choose_virtual(ready,target,choice,preexisting=None,move_unavailable=False):
        def read():
            try:return json.loads(ready.read_text())
            except (FileNotFoundError,json.JSONDecodeError):return {}
        def selected():
            state=read()
            return state if state.get("active") and state.get("focused")=="virtualDropCancel" else None
        state=wait(selected,"actual virtual choice dialog",4)
        assert state["default"]=="virtualDropCancel" and state["actualDefaults"]==["virtualDropCancel"],state
        if preexisting is None:assert not target.exists(),"a virtual Drop mutated before consent"
        else:assert target.read_bytes()==preexisting,"a virtual Drop overwrote before consent"
        if move_unavailable:assert "virtualDropMove" not in state["enabled"],state
        def key(code):
            d.ipc("key",code=code,pressed=True);d.ipc("key",code=code,pressed=False);time.sleep(.07)
        name={"copy":"virtualDropCopy","move":"virtualDropMove","cancel":"virtualDropCancel"}[choice]
        assert name in state["enabled"] and "virtualDropLink" not in state["enabled"],state
        if choice=="cancel":key(1)
        else:
            key(15)
            wait(lambda:read().get("focused")=="virtualDropCopy","actual Copy focus",3)
            if choice=="move":key(15);wait(lambda:read().get("focused")=="virtualDropMove","actual Move focus",3)
            key(57)
        wait(lambda:read().get("clicked")==name,"actual virtual choice accepted",4)
    def file(path, data):
        path.write_bytes(data);return path
    def contents(path,data):
        return path.is_file() and path.read_bytes()==data
    try:
        for name in cases:
            case=root/name;case.mkdir()
            local=case/"local";local.mkdir()
            data=b"native drop exact bytes"
            src=file(local/"drag source.txt",data)
            if name=="local-folder":
                dest=local/"destination";dest.mkdir()
                env=client_env(case,"app")
                second=file(local/"second 日本語.txt",b"second exact bytes")
                a=launch(case,local,env,"app","folder",[src.name,second.name],label=dest.name)
                d.drag(a,a)
                wait(lambda:contents(dest/src.name,data) and contents(dest/second.name,b"second exact bytes"),"local multi-file folder drop")
                assert src.read_bytes()==data and second.read_bytes()==b"second exact bytes"
                d.stop(a)
            elif name in ("local-sidebar","local-tab","local-move","local-cancel"):
                env=client_env(case,"app")
                dest=pathlib.Path(env["HOME"])
                kind="tab" if name=="local-tab" else "sidebar"
                a=launch(case,local,env,"app",kind,[src.name],destination=dest)
                d.drag(a,a,shift=name=="local-move",cancel=name=="local-cancel")
                if name=="local-cancel":
                    time.sleep(.6);assert not (dest/src.name).exists() and src.read_bytes()==data
                else:
                    wait(lambda:contents(dest/src.name,data),"local "+kind+" drop")
                    assert src.exists()==(name!="local-move")
                d.stop(a)
            elif name=="local-blank-feedback":
                env=client_env(case,"app")
                proof=case/"drop-feedback"
                a=launch(case,local,env,"app","blank",[src.name],drop_proof=proof)
                # A successful native same-directory Ctrl-copy proves
                # this was an accepted blank destination, not a rejected
                # drag whose absence of tint would be trivial.
                d.drag(a,a,ctrl=True,feedback=proof)
                duplicate=local/"drag source (copy).txt"
                wait(lambda:contents(duplicate,data),"accepted untinted native blank drop")
                assert set(p.name for p in local.iterdir())=={src.name,duplicate.name} and src.read_bytes()==data
                d.stop(a)
            elif name in ("local-self-copy","local-self-noop"):
                env=client_env(case,"app")
                a=launch(case,local,env,"app","blank",[src.name])
                d.drag(a,a,ctrl=name=="local-self-copy")
                duplicate=local/"drag source (copy).txt"
                if name=="local-self-copy":
                    wait(lambda:contents(duplicate,data),"explicit native Ctrl-copy within source directory")
                else:
                    time.sleep(.5);assert not duplicate.exists()
                assert src.read_bytes()==data
                d.stop(a)
            elif name=="local-descendant":
                env=client_env(case,"app")
                folder=local/"parent";folder.mkdir();dest=folder/"child";dest.mkdir()
                file(folder/"kept.txt",data)
                a=launch(case,local,env,"app","tab",[folder.name],destination=dest)
                d.drag(a,a)
                time.sleep(.6)
                assert (folder/"kept.txt").read_bytes()==data and not (dest/folder.name).exists()
                d.stop(a)
            elif name=="local-special":
                env=client_env(case,"app")
                fifo=local/"pipe";os.mkfifo(fifo,0o600);dest=local/"destination";dest.mkdir()
                a=launch(case,local,env,"app","folder",[fifo.name],label=dest.name)
                d.drag(a,a,require_start=False)
                time.sleep(.6)
                assert fifo.exists() and not any(dest.iterdir())
                d.stop(a)
            elif name=="local-trash":
                env=client_env(case,"app")
                a=launch(case,local,env,"app","sidebar",[src.name],destination="trash:/")
                d.drag(a,a)
                trash=pathlib.Path(env["XDG_DATA_HOME"])/"Trash"
                stored=trash/"files"/src.name
                wait(lambda:contents(stored,data) and not src.exists(),"trusted in-process drop to Trash")
                info=trash/"info"/(src.name+".trashinfo")
                assert info.is_file() and urllib.parse.quote(str(src),safe="/") in info.read_text()
                d.stop(a)
            elif name in ("archive-sidebar","archive-sidebar-invalid","archive-sidebar-cancel"):
                env=client_env(case,"app")
                env["WAYLAND_DEBUG"]="client"
                dest=pathlib.Path(env["HOME"])
                archive=case/"outer.zip"
                with zipfile.ZipFile(archive,"w") as z:z.writestr(src.name,data)
                original=archive.read_bytes()
                loc="archive:/"+urllib.parse.quote(str(archive),safe="")+"!/"
                invalid=name=="archive-sidebar-invalid"
                choice=case/"choice.json"
                a=launch(case,loc,env,"app","sidebar-invalid" if invalid else "sidebar",[src.name],destination=dest,choice_ready="" if invalid else str(choice))
                d.drag(a,a,settle=1.2,via_transit=True)
                if invalid:
                    time.sleep(.6)
                    assert not (dest/src.name).exists(),"invalid final header copied files"
                else:
                    choose_virtual(choice,dest/src.name,"cancel" if name=="archive-sidebar-cancel" else "copy")
                    if name=="archive-sidebar-cancel":time.sleep(.3);assert not (dest/src.name).exists()
                    else:wait(lambda:contents(dest/src.name,data),"archive receipt copied only after explicit choice")
                assert archive.read_bytes()==original and src.read_bytes()==data
                d.stop(a)
                # Assert truthful native negotiation: a prior legal hover must
                # not cause an invalid final target to be treated as Copy.
                wire=(root/(name+"-app.log")).read_text(errors="replace")
                accepts=re.findall(r"wl_data_offer#[0-9]+\.accept\([^,]+, ([^)]+)\)",wire)
                assert any(x=="nil" for x in accepts) and any(x.startswith('"') for x in accepts),accepts
                if invalid:
                    assert accepts[-1]=="nil" and "wl_data_source#" in wire and ".cancelled()" in wire,accepts
                    assert ".dnd_drop_performed()" not in wire,"invalid final target acknowledged a drop"
                else:
                    first_invalid=accepts.index("nil")
                    assert any(x.startswith('"') for x in accepts[first_invalid+1:]),accepts
                    assert re.search(r"wl_data_device#[0-9]+\.drop\(\)",wire),"no native drop after recovering valid target"
            elif name in ("local-cross","archive-cross"):
                target=case/"receiver";target.mkdir()
                env=client_env(case,"source");recv_env=client_env(case,"receiver-app")
                if name=="archive-cross":
                    archive=case/"outer.zip"
                    with zipfile.ZipFile(archive,"w") as z:z.writestr(src.name,data)
                    loc="archive:/"+urllib.parse.quote(str(archive),safe="")+"!/"
                else:loc=str(local)
                a=launch(case,loc,env,"source","source",[src.name])
                choice=case/"choice.json"
                b=launch(case,target,recv_env,"receiver-app","blank",choice_ready=str(choice) if name=="archive-cross" else "")
                d.drag(a,b,settle=1.2 if name=="archive-cross" else .6)
                if name=="archive-cross":choose_virtual(choice,target/src.name,"copy")
                wait(lambda:contents(target/src.name,data),"actual receiving MyFM grid")
                assert src.read_bytes()==data
                if name=="archive-cross":assert archive.is_file()
                d.stop(a,b)
            elif name in ("trash-out","trash-out-move","trash-out-cancel","trash-out-conflict"):
                env=client_env(case,"app")
                trash=pathlib.Path(env["XDG_DATA_HOME"])/"Trash"
                (trash/"files").mkdir(parents=True);(trash/"info").mkdir()
                stored=file(trash/"files"/src.name,data)
                file(trash/"info"/(src.name+".trashinfo"),
                     ("[Trash Info]\nPath="+urllib.parse.quote(str(src))+"\nDeletionDate=2026-12-24T00:00:00\n").encode())
                dest=pathlib.Path(env["HOME"])
                conflict=b"independent existing destination" if name=="trash-out-conflict" else None
                if conflict is not None:file(dest/src.name,conflict)
                choice=case/"choice.json"
                a=launch(case,"trash:/",env,"app","sidebar",[src.name],destination=dest,choice_ready=str(choice))
                d.drag(a,a,settle=1.2)
                action="move" if name=="trash-out-move" else "cancel" if name in ("trash-out-cancel","trash-out-conflict") else "copy"
                choose_virtual(choice,dest/src.name,action,preexisting=conflict,move_unavailable=conflict is not None)
                if action=="cancel":
                    time.sleep(.3)
                    if conflict is None:assert not (dest/src.name).exists()
                    else:assert (dest/src.name).read_bytes()==conflict
                else:wait(lambda:contents(dest/src.name,data),"Trash receipt drag "+action)
                if action=="move":assert not stored.exists() and not (trash/"info"/(src.name+".trashinfo")).exists()
                else:assert stored.read_bytes()==data and (trash/"info"/(src.name+".trashinfo")).is_file()
                d.stop(a)
            elif name in ("trash-nested-move","trash-nested-cancel","trash-nested-clipboard"):
                owner=None
                if name=="trash-nested-clipboard":
                    clipboard=file(local/"unrelated-cut.txt",b"unrelated exact cut")
                    sink=case/"paste-receiver";sink.mkdir()
                    owner_env=client_env(case,"clipboard-owner");owner_env["WAYLAND_DEBUG"]="client"
                    owner=launch(case,local,owner_env,"clipboard-owner","tab",[clipboard.name],destination=sink)
                    d.ipc("focus",id=owner[1]);wire=root/(case.name+"-clipboard-owner.log")
                    wait(lambda:"wl_keyboard" in wire.read_text(errors="replace") and ".enter(" in wire.read_text(errors="replace"),"native clipboard owner focus",4)
                    d.ipc("key",code=29,pressed=True);d.ipc("key",code=45,pressed=True);d.ipc("key",code=45,pressed=False);d.ipc("key",code=29,pressed=False)
                    wait(lambda:"set_selection(" in wire.read_text(errors="replace") and "application/x-kde-cutselection" in wire.read_text(errors="replace"),"native unrelated cut ownership",4)
                env=client_env(case,"app")
                trash=pathlib.Path(env["XDG_DATA_HOME"])/"Trash"
                stored=trash/"files"/"folder";stored.mkdir(parents=True);(trash/"info").mkdir()
                owned=file(stored/src.name,data);meta=file(trash/"info"/"folder.trashinfo",
                     ("[Trash Info]\nPath="+urllib.parse.quote(str(local/"folder"))+"\nDeletionDate=2026-12-24T00:00:00\n").encode())
                before=meta.stat();dest=pathlib.Path(env["HOME"]);choice=case/"choice.json";ready=case/"app.json"
                a=d.client(exe,"trash:/",env,dict(ready=str(ready),kind="sidebar",tag=case.name+"-app",
                     names=[src.name],destination=str(dest),choiceReady=str(choice),trashFolder="folder"))
                # Geometry only came from actual root row. Physical double
                # click must enter the real nested route before native drag.
                d.ipc("focus",id=a[1]);x,y=d.geometry(a,"source");d.ipc("pointer",x=x,y=y);time.sleep(.08)
                for _ in range(2):
                    d.ipc("button",code=272,pressed=True);time.sleep(.035);d.ipc("button",code=272,pressed=False);time.sleep(.07)
                def nested_ready():
                    try:return json.loads(ready.read_text()).get("nested") is True
                    except (FileNotFoundError,json.JSONDecodeError):return False
                wait(nested_ready,"real nested Trash navigation",5)
                d.drag(a,a,settle=1.2)
                action="cancel" if name=="trash-nested-cancel" else "move"
                choose_virtual(choice,dest/src.name,action)
                if action=="cancel":time.sleep(.3);assert owned.read_bytes()==data and not (dest/src.name).exists()
                else:
                    wait(lambda:contents(dest/src.name,data) and not owned.exists(),"real nested Trash move")
                    assert stored.is_dir() and meta.stat().st_ino==before.st_ino
                    # Real Ctrl+Z, not fixture callback. Wait for exact
                    # app operation worker's normal completion/refresh.
                    d.ipc("focus",id=a[1]);time.sleep(.3)
                    d.ipc("key",code=29,pressed=True);d.ipc("key",code=44,pressed=True);d.ipc("key",code=44,pressed=False);d.ipc("key",code=29,pressed=False)
                    wait(lambda:contents(owned,data) and not (dest/src.name).exists(),"real nested Trash Undo")
                after=meta.stat();assert (after.st_ino,after.st_ctime_ns,after.st_size)==(before.st_ino,before.st_ctime_ns,before.st_size)
                if owner:
                    # Original owner remains a genuine separate app while
                    # nested Move/Undo runs. Paste through its actual second
                    # tab: the strict fixture intentionally has no external
                    # XDG document portal for cross-process URI pastes.
                    wire=root/(case.name+"-clipboard-owner.log")
                    assert not re.search(r"wl_data_source#[0-9]+\.cancelled\(",wire.read_text(errors="replace")),"unrelated selection cancelled"
                    d.ipc("focus",id=owner[1]);x,y=d.geometry(owner,"target");d.ipc("pointer",x=x,y=y);time.sleep(.06)
                    d.ipc("button",code=272,pressed=True);d.ipc("button",code=272,pressed=False);time.sleep(.35)
                    d.ipc("key",code=29,pressed=True);d.ipc("key",code=47,pressed=True);d.ipc("key",code=47,pressed=False);d.ipc("key",code=29,pressed=False)
                    wait(lambda:contents(sink/clipboard.name,b"unrelated exact cut") and not clipboard.exists(),"original native cut selection still paste-moves",8)
                    d.stop(a,owner)
                else:d.stop(a)
            elif name in ("trash-cross-move","trash-cross-file","trash-cross-cancel","trash-cross-stale","trash-cross-conflict","trash-cross-nested-move","trash-cross-nested-cancel","trash-cross-nested-stale","trash-cross-nested-conflict","trash-cross-nested-clipboard","trash-cross-nested-siblings","trash-cross-clipboard"):
                owner=None
                if name in ("trash-cross-clipboard","trash-cross-nested-clipboard"):
                    clipboard=file(local/"unrelated-cut.txt",b"unrelated exact cut")
                    sink=case/"paste-receiver";sink.mkdir();owner_env=client_env(case,"clipboard-owner");owner_env["WAYLAND_DEBUG"]="client"
                    owner=launch(case,local,owner_env,"clipboard-owner","tab",[clipboard.name],destination=sink)
                    d.ipc("focus",id=owner[1]);wire=root/(case.name+"-clipboard-owner.log")
                    wait(lambda:"wl_keyboard" in wire.read_text(errors="replace") and ".enter(" in wire.read_text(errors="replace"),"native clipboard owner focus",4)
                    d.ipc("key",code=29,pressed=True);d.ipc("key",code=45,pressed=True);d.ipc("key",code=45,pressed=False);d.ipc("key",code=29,pressed=False)
                    wait(lambda:"set_selection(" in wire.read_text(errors="replace") and "application/x-kde-cutselection" in wire.read_text(errors="replace"),"native unrelated cut ownership",4)
                env=client_env(case,"app")
                trash=pathlib.Path(env["XDG_DATA_HOME"])/"Trash"
                files=trash/"files";files.mkdir(parents=True);infos=trash/"info";infos.mkdir()
                dir_source=name!="trash-cross-file"
                display="folder" if dir_source else "folder.txt"
                stored=files/"owned";meta=infos/"owned.trashinfo"
                if dir_source:stored.mkdir();owned=file(stored/src.name,data)
                else:owned=file(stored,data)
                sibling=file(stored/"second nested.txt",b"second nested receipt") if name=="trash-cross-nested-siblings" else None
                text=("[Trash Info]\nPath="+urllib.parse.quote(str(local/display))+"\nDeletionDate=2026-12-24T00:00:00\nX-Retain=exact\n").encode()
                file(meta,text);meta.chmod(0o640);before=meta.stat()
                dest=pathlib.Path("/cross")/case.name;dest.mkdir();env["HOME"]=str(dest)
                def mount(path):
                    fd=os.open(path,os.O_PATH|os.O_DIRECTORY)
                    try:return next(l.split(":",1)[1].strip() for l in pathlib.Path(f"/proc/self/fdinfo/{fd}").read_text().splitlines() if l.startswith("mnt_id:"))
                    finally:os.close(fd)
                assert mount(files)!=mount(dest),"cross-mount native fixture requires actual distinct mount IDs"
                nested=name.startswith("trash-cross-nested-");target=dest/(src.name if nested else display)
                conflict=b"independent existing destination" if name in ("trash-cross-conflict","trash-cross-nested-conflict") else None
                if conflict is not None:file(target,conflict)
                choice=case/"choice.json";ready=case/"app.json"
                if nested:
                    a=d.client(exe,"trash:/",env,dict(ready=str(ready),kind="sidebar",tag=case.name+"-app",
                         names=[src.name]+([sibling.name] if sibling else []),destination=str(dest),choiceReady=str(choice),trashFolder=display))
                    d.ipc("focus",id=a[1]);x,y=d.geometry(a,"source");d.ipc("pointer",x=x,y=y);time.sleep(.08)
                    for _ in range(2):
                        d.ipc("button",code=272,pressed=True);time.sleep(.035);d.ipc("button",code=272,pressed=False);time.sleep(.07)
                    def nested_ready():
                        try:return json.loads(ready.read_text()).get("nested") is True
                        except (FileNotFoundError,json.JSONDecodeError):return False
                    wait(nested_ready,"native nested Trash navigation for cross-mount choice",5)
                else:a=launch(case,"trash:/",env,"app","sidebar",[display],destination=dest,choice_ready=str(choice))
                d.drag(a,a,settle=1.2)
                action="cancel" if name in ("trash-cross-cancel","trash-cross-conflict","trash-cross-nested-cancel","trash-cross-nested-conflict") else "move"
                retired=None
                if name in ("trash-cross-stale","trash-cross-nested-stale"):
                    def modal_ready():
                        try:return json.loads(choice.read_text()).get("focused")=="virtualDropCancel"
                        except (FileNotFoundError,json.JSONDecodeError):return False
                    wait(modal_ready,"actual cross-mount choice before destination replacement",4)
                    retired=dest.with_name(dest.name+"-retired");dest.rename(retired);dest.mkdir()
                choose_virtual(choice,target,action,preexisting=conflict,move_unavailable=conflict is not None)
                if action=="cancel" or retired:
                    time.sleep(.3);assert owned.read_bytes()==data and meta.read_bytes()==text
                    if conflict is not None:assert target.read_bytes()==conflict
                    else:assert not target.exists()
                    if retired:assert not (retired/target.name).exists()
                    assert not list(dest.glob(".myfm-cross-move-*"))
                else:
                    final=target/src.name if dir_source and not nested else target
                    wait(lambda:contents(final,data) and ((stored.is_dir() and meta.is_file() and not owned.exists()) if nested else (not stored.exists() and not meta.exists())) and (not sibling or (not sibling.exists() and contents(dest/sibling.name,b"second nested receipt"))),"actual durable cross-mount Trash Move",8)
                    if nested:assert meta.read_bytes()==text and meta.stat().st_ino==before.st_ino and meta.stat().st_ctime_ns==before.st_ctime_ns
                    d.ipc("focus",id=a[1]);time.sleep(.3)
                    d.ipc("key",code=29,pressed=True);d.ipc("key",code=44,pressed=True);d.ipc("key",code=44,pressed=False);d.ipc("key",code=29,pressed=False)
                    if sibling:
                        wait(lambda:(owned.exists()!=sibling.exists()),"one actual sibling Undo",8)
                        time.sleep(.35)
                        d.ipc("key",code=29,pressed=True);d.ipc("key",code=44,pressed=True);d.ipc("key",code=44,pressed=False);d.ipc("key",code=29,pressed=False)
                        wait(lambda:contents(sibling,b"second nested receipt") and not (dest/sibling.name).exists(),"earlier sibling receipt Undo after root advance",8)
                    wait(lambda:contents(owned,data) and meta.is_file() and not target.exists(),"actual cross-mount Undo",8)
                    after=meta.stat();assert meta.read_bytes()==text and (after.st_mode,after.st_mtime_ns)==(before.st_mode,before.st_mtime_ns)
                    if nested:assert (after.st_ino,after.st_ctime_ns)==(before.st_ino,before.st_ctime_ns)
                    assert not list(trash.glob(".myfm-cross-move-*")) and not list(dest.glob(".myfm-cross-move-*"))
                if owner:
                    wire=root/(case.name+"-clipboard-owner.log")
                    assert not re.search(r"wl_data_source#[0-9]+\.cancelled\(",wire.read_text(errors="replace")),"unrelated selection cancelled"
                    d.ipc("focus",id=owner[1]);x,y=d.geometry(owner,"target");d.ipc("pointer",x=x,y=y);time.sleep(.06)
                    d.ipc("button",code=272,pressed=True);d.ipc("button",code=272,pressed=False);time.sleep(.35)
                    d.ipc("key",code=29,pressed=True);d.ipc("key",code=47,pressed=True);d.ipc("key",code=47,pressed=False);d.ipc("key",code=29,pressed=False)
                    wait(lambda:contents(sink/clipboard.name,b"unrelated exact cut") and not clipboard.exists(),"cross-mount operation preserved unrelated native cut",8)
                    d.stop(a,owner)
                else:d.stop(a)
            elif name in ("mtp-out","mtp-out-cancel"):
                env=client_env(case,"app",mtp=True)
                dest=pathlib.Path(env["HOME"])
                task=case/"task.json"
                # The production private observer does not admit MTP
                # sidebar choiceReady; use actual compositor dialog
                # ownership and screenshot, not an artificial UI event.
                a=launch(case,"mtp:/99/1/3/4",env,"app","sidebar",["alpha.txt"],destination=dest,task_receipt=task)
                d.drag(a,a,settle=1.5)
                def held():
                    return next((v for v in d.windows().values() if v.get("modal") and v.get("parent")==a[1]),None)
                modal=wait(held,"same-window authenticated MTP choice surface",5)
                capture=d.ipc("screenshot")["capture_id"]
                image=wait(lambda:d.ipc("screenshot_result",capture_id=capture).get("path"),"private MTP choice screenshot",4)
                shutil.copyfile(image,case/"choice.png")
                time.sleep(.15)
                rows=[json.loads(x) for x in (case/"mtp-audit.jsonl").read_text().splitlines()]
                assert not any(e.get("op") in ("get","get-tree","put","delete") for e in rows) and not task.exists()
                assert not (dest/"alpha.txt").exists()
                if name=="mtp-out-cancel":d.ipc("key",code=1,pressed=True);d.ipc("key",code=1,pressed=False)
                else:
                    d.ipc("key",code=15,pressed=True);d.ipc("key",code=15,pressed=False);time.sleep(.2)
                    capture=d.ipc("screenshot")["capture_id"]
                    image=wait(lambda:d.ipc("screenshot_result",capture_id=capture).get("path"),"private Copy focus screenshot",4)
                    shutil.copyfile(image,case/"copy-focus.png")
                    d.ipc("key",code=57,pressed=True);d.ipc("key",code=57,pressed=False)
                wait(lambda:not held(),"actual MTP choice surface retired",5)
                if name=="mtp-out":
                    wait(lambda:contents(dest/"alpha.txt",b"alpha") and task.is_file(),"mock MTP ticket copy")
                    assert json.loads(task.read_text())==dict(state=4,done=1,total=1,notify=True,error="")
                else:
                    wait(lambda:any(json.loads(x).get("op")=="unpin" for x in (case/"mtp-audit.jsonl").read_text().splitlines()),"cancel retires ticket")
                    assert not (dest/"alpha.txt").exists() and not task.exists()
                d.stop(a)
                events=[json.loads(x) for x in (case/"mtp-audit.jsonl").read_text().splitlines()]
                assert len([e for e in events if e.get("op")=="get" and e.get("result")=="ok"])==int(name=="mtp-out"),events
                assert not any(e.get("op") in ("put","delete","delete-tree") for e in events),events
            elif name in ("mtp-cooperative-copy","mtp-cooperative-conflict","mtp-cooperative-cancel","mtp-cooperative-native-cancel","mtp-cooperative-stale","mtp-cooperative-revoke"):
                target=case/"receiver";target.mkdir()
                src_env=client_env(case,"source",mtp=True)
                src_env["MYFM_MTP_TREE_UI_TEST"]="1"
                dst_env=client_env(case,"receiver-app") # this process has no MTP backend
                source_receipt=case/"source-task.json";target_receipt=case/"target-task.json"
                if name=="mtp-cooperative-conflict":
                    file(target/"alpha.txt",b"unrelated target sentinel")
                a=launch(case,"mtp:/99/1/3/4",src_env,"source","source",["alpha.txt","RemoteTree"],task_receipt=source_receipt)
                choice=case/"choice.json"
                b=launch(case,target,dst_env,"receiver-app","blank",task_receipt=target_receipt,choice_ready=str(choice))
                # Both are actual native Qt clients; no URI/document portal
                # is needed for the opaque cooperative MTP capability.
                d.drag(a,b,cancel=name=="mtp-cooperative-native-cancel",settle=1.5)
                audit=case/"mtp-audit.jsonl"
                def events():
                    if not audit.exists():return []
                    try:return [json.loads(line) for line in audit.read_text().splitlines()]
                    except json.JSONDecodeError:return []
                def released():
                    rows=events()
                    pins=[e for e in rows if e.get("op")=="pin"]
                    unpins=[e for e in rows if e.get("op")=="unpin"]
                    return len(pins)==len(unpins)==2 and {e["issued"] for e in pins}=={e["ticket"] for e in unpins}
                def receipt(path):
                    if not path.is_file():return None
                    try:return json.loads(path.read_text())
                    except json.JSONDecodeError:return None
                if name!="mtp-cooperative-native-cancel":
                    def held():
                        try:return json.loads(choice.read_text()).get("focused")=="virtualDropCancel"
                        except (FileNotFoundError,json.JSONDecodeError):return False
                    wait(held,"actual cross-client authenticated MTP choice",5)
                    if name=="mtp-cooperative-copy":time.sleep(4.2)
                    assert not any(e.get("op") in ("get","get-tree","put","put-tree","delete") for e in events()),events()
                    assert not source_receipt.exists() and not target_receipt.exists()
                    if name=="mtp-cooperative-stale":
                        old=target.with_name(target.name+"-retired");target.rename(old);target.mkdir()
                    if name=="mtp-cooperative-revoke":
                        # Real source route change while receiver still holds
                        # the choice; no simulated cancel/transfer callback.
                        d.ipc("focus",id=a[1]);time.sleep(.08)
                        d.ipc("key",code=56,pressed=True);d.ipc("key",code=103,pressed=True);d.ipc("key",code=103,pressed=False);d.ipc("key",code=56,pressed=False)
                    else:
                        choose_virtual(choice,target/"alpha.txt","cancel" if name=="mtp-cooperative-cancel" else "copy",
                                       preexisting=b"unrelated target sentinel" if name=="mtp-cooperative-conflict" else None,move_unavailable=True)
                if name=="mtp-cooperative-copy":
                    wait(lambda:contents(target/"alpha.txt",b"alpha") and contents(target/"RemoteTree/nested/child.txt",b"tree-child"),"cooperative MTP regular and tree copy")
                    source_task=wait(lambda:receipt(source_receipt),"source terminal task receipt")
                    target_task=wait(lambda:receipt(target_receipt),"target terminal task receipt")
                    assert source_task==dict(state=4,done=2,total=2,notify=True,error=""),source_task
                    assert target_task==dict(state=4,done=2,total=2,notify=False,error=""),target_task
                elif name=="mtp-cooperative-conflict":
                    target_task=wait(lambda:receipt(target_receipt),"target refusal receipt")
                    assert target_task["state"]==5 and target_task["done"]==0 and target_task["total"]==2 and not target_task["notify"],target_task
                    assert "destination already exists" in target_task["error"],target_task
                    assert contents(target/"alpha.txt",b"unrelated target sentinel") and not (target/"RemoteTree").exists()
                    assert not source_receipt.exists()
                else:
                    assert not (target/"alpha.txt").exists() and not (target/"RemoteTree").exists()
                    assert not source_receipt.exists() and not target_receipt.exists()
                wait(released,"exact source drag ticket retirement")
                rows=events()
                assert sum(e.get("op")=="open" for e in rows)==1,rows
                gets=[e for e in rows if e.get("op") in ("get","get-tree")]
                if name=="mtp-cooperative-copy":
                    assert {(e["op"],e["object"],e["result"]) for e in gets}=={("get",41,"ok"),("get-tree",60,"ok")} and len(gets)==2,rows
                else:assert not gets,rows
                assert not any(e.get("op") in ("delete","delete-tree","put","put-tree","unexpected-stateless") for e in rows),rows
                # TreeStage::cleanup dispatches an identity-checked
                # detached native delete helper. The terminal task and
                # unpin receipts can precede its actual empty-stage
                # retirement; require that retirement while both live
                # clients still own the operation, not after teardown.
                def stages_retired():
                    assert a[0].poll() is None and b[0].poll() is None
                    return not any(target.glob(".myfm-mtp-*"))
                wait(stages_retired,"exact private MTP staging retirement")
                print("NATIVE_MTP_STAGE_RETIREMENT",name,"PASS live clients",flush=True)
                d.stop(a,b)
            elif name=="mtp-clipboard-repeat":
                src_env=client_env(case,"source",mtp=True)
                src_env.update(MYFM_MTP_TREE_UI_TEST="1",WAYLAND_DEBUG="client")
                source_receipt=case/"source-task.json";ready=case/"clipboard-owner"
                source_home=pathlib.Path(src_env["HOME"])
                a=launch(case,"mtp:/99/1/3/4",src_env,"source","sidebar",["alpha.txt","RemoteTree"],
                         destination=source_home,task_receipt=source_receipt,task_count=2,clipboard_ready=ready)
                audit=case/"mtp-audit.jsonl"
                def events():
                    if not audit.exists():return []
                    try:return [json.loads(line) for line in audit.read_text().splitlines()]
                    except json.JSONDecodeError:return []
                def receipt(path):
                    if not path.is_file():return None
                    try:return json.loads(path.read_text())
                    except json.JSONDecodeError:return None
                def owner_idle(n):
                    assert a[0].poll() is None
                    path=ready if n==0 else pathlib.Path(str(ready)+"."+str(n))
                    return contents(path,b"owner-active\n")
                def pins_retained():
                    rows=events()
                    assert sum(e.get("op")=="open" for e in rows)==1,rows
                    assert sum(e.get("op")=="pin" for e in rows)==2,rows
                    assert not any(e.get("op")=="unpin" for e in rows),rows
                d.chord(a,46) # physical Ctrl+C
                wait(lambda:owner_idle(0),"exact owned clipboard publication including active listener")
                pins_retained()
                def source_offer():
                    wire=(root/(case.name+"-source.log")).read_text(errors="replace")
                    return re.search(r'wl_data_source#[0-9]+\.offer\("application/x-myfm-mtp-clipboard-copy-v1"\)',wire) and re.search(r'wl_data_device#[0-9]+\.set_selection\(',wire) and not re.search(r'wl_data_source#[0-9]+\.offer\("text/uri-list"\)',wire)
                wait(source_offer,"actual native versioned clipboard publication without URI")
                receivers=[]
                for n in (1,2):
                    target=case/("receiver-"+str(n));target.mkdir()
                    target_receipt=case/("receiver-"+str(n)+"-task.json")
                    env=client_env(case,"receiver-app-"+str(n))
                    env["WAYLAND_DEBUG"]="client"
                    b=launch(case,target,env,"receiver-app-"+str(n),"blank",task_receipt=target_receipt)
                    receivers.append(b)
                    d.chord(b,47,blank=True) # physical Ctrl+V
                    wait(lambda:contents(target/"alpha.txt",b"alpha") and
                         contents(target/"RemoteTree/nested/child.txt",b"tree-child"),"exact copied file and tree")
                    expected_source=source_receipt if n==1 else pathlib.Path(str(source_receipt)+".2")
                    s=wait(lambda:receipt(expected_source),"source terminal receipt")
                    t=wait(lambda:receipt(target_receipt),"recipient terminal receipt")
                    assert s==dict(state=4,done=2,total=2,notify=True,error=""),s
                    assert t==dict(state=4,done=2,total=2,notify=False,error=""),t
                    wait(lambda:owner_idle(n),"source lease and real worker idle, permission still current")
                    pins_retained()
                    def stages_retired():
                        assert a[0].poll() is None and all(entry[0].poll() is None for entry in receivers)
                        return not any(target.glob(".myfm-mtp-*"))
                    wait(stages_retired,"exact private MTP stage retirement while all clients alive")
                    wire=(root/(case.name+"-receiver-app-"+str(n)+".log")).read_text(errors="replace")
                    assert re.search(r'wl_data_offer#[0-9]+\.receive\("application/x-myfm-mtp-clipboard-copy-v1",',wire),wire[-4000:]
                    if n==1:
                        # Real sidebar click commits a local source route
                        # between pastes. The clipboard remains attached
                        # to the prior pinned worker, not the current tab.
                        d.ipc("focus",id=a[1]);x,y=d.geometry(a,"target")
                        d.ipc("pointer",x=x,y=y);d.ipc("button",code=272,pressed=True);d.ipc("button",code=272,pressed=False)
                        wait(lambda:contents(pathlib.Path(str(ready)+".navigated"),b"owner-navigated\n"),
                             "source navigated to real Home with same active clipboard")
                        pins_retained()
                # The exact old source tickets are released only when a
                # real ordinary Ctrl+C replaces the MTP clipboard.
                ordinary_env=client_env(case,"ordinary");ordinary_env["WAYLAND_DEBUG"]="client"
                ordinary=launch(case,local,ordinary_env,"ordinary","source",[src.name])
                d.chord(ordinary,46)
                def ordinary_offer():
                    wire=(root/(case.name+"-ordinary.log")).read_text(errors="replace")
                    return re.search(r'wl_data_source#[0-9]+\.offer\("text/uri-list"\)',wire) and not re.search(r'wl_data_source#[0-9]+\.offer\("application/x-myfm-mtp-clipboard-copy-v1"\)',wire)
                wait(ordinary_offer,"ordinary clipboard replacement offered real file URI")
                def released():
                    rows=events();pins=[e for e in rows if e.get("op")=="pin"]
                    unpins=[e for e in rows if e.get("op")=="unpin"]
                    return len(pins)==len(unpins)==2 and {e["issued"] for e in pins}=={e["ticket"] for e in unpins}
                wait(released,"clipboard ownership replacement retires exact MTP pins")
                rows=events()
                assert sum(e.get("op")=="open" for e in rows)==1,rows
                gets=[e for e in rows if e.get("op") in ("get","get-tree")]
                assert len(gets)==4 and sum(e["op"]=="get" and e["object"]==41 and e["result"]=="ok" for e in gets)==2 and sum(e["op"]=="get-tree" and e["object"]==60 and e["result"]=="ok" for e in gets)==2,rows
                assert not any(e.get("op") in ("delete","delete-tree","put","put-tree","unexpected-stateless") for e in rows),rows
                assert all(entry[0].poll() is None for entry in [a,*receivers,ordinary]) and src.read_bytes()==data
                print("NATIVE_MTP_CLIPBOARD_REPEAT_PASS exact source ownership, two native pastes across source navigation, one worker, pins retained until replacement",flush=True)
                d.stop(a,*receivers,ordinary)
            elif name=="mtp-clipboard-active-replacement":
                src_env=client_env(case,"source",mtp=True)
                src_env.update(MYFM_MTP_TREE_UI_TEST="1",MYFM_MTP_CLIPBOARD_HOLD_FIRST="1")
                ready=case/"clipboard-owner";source_receipt=case/"source-task.json"
                a=launch(case,"mtp:/99/1/3/4",src_env,"source","source",["alpha.txt","RemoteTree"],
                         task_receipt=source_receipt,clipboard_ready=ready,clipboard_revoke=True)
                target=case/"receiver";target.mkdir();target_receipt=case/"target-task.json"
                b=launch(case,target,client_env(case,"receiver-app"),"receiver-app","blank",task_receipt=target_receipt)
                ordinary_proof=case/"ordinary-owner"
                ordinary=launch(case,local,client_env(case,"ordinary"),"ordinary","source",[src.name],
                                ordinary_clipboard=src,ordinary_proof=ordinary_proof)
                audit=case/"mtp-audit.jsonl";held=case/"clipboard-download-held";release=case/"clipboard-download-release"
                def events():
                    try:return [json.loads(line) for line in audit.read_text().splitlines()]
                    except (FileNotFoundError,json.JSONDecodeError):return []
                def receipt(path):
                    try:return json.loads(path.read_text())
                    except (FileNotFoundError,json.JSONDecodeError):return None
                d.chord(a,46)
                wait(lambda:contents(ready,b"owner-active\n"),"exact clipboard owner before held copy")
                d.chord(b,47,blank=True)
                try:
                    wait(lambda:contents(held,b"first destination published, native terminal withheld"),"deterministic first worker receipt held")
                    rows=events();pins=[e for e in rows if e.get("op")=="pin"]
                    assert len(pins)==2 and sum(e.get("op")=="open" for e in rows)==1,rows
                    assert len([e for e in rows if e.get("op") in ("get","get-tree")])==1,rows
                    assert not source_receipt.exists() and not target_receipt.exists()
                    d.chord(ordinary,46)
                    wait(lambda:contents(pathlib.Path(str(ready)+".revoked"),b"revoked-active\n"),
                         "source revoked exact old clipboard but retained active lease and deferred pins",7)
                    rows=events()
                    assert not any(e.get("op")=="unpin" for e in rows) and not source_receipt.exists() and not target_receipt.exists(),rows
                finally:
                    # Always release a successfully admitted synthetic
                    # barrier, even if a test assertion fails. Bounded
                    # worker timeout still prevents orphaned held work.
                    if held.exists() and not release.exists():release.touch(exist_ok=False)
                wait(lambda:contents(target/"alpha.txt",b"alpha") and contents(target/"RemoteTree/nested/child.txt",b"tree-child"),
                     "held copy finishes both exact files despite clipboard replacement")
                s=wait(lambda:receipt(source_receipt),"source terminal after replacement")
                t=wait(lambda:receipt(target_receipt),"recipient terminal after replacement")
                assert s==dict(state=4,done=2,total=2,notify=True,error=""),s
                assert t==dict(state=4,done=2,total=2,notify=False,error=""),t
                def released():
                    rows=events();unpins=[e for e in rows if e.get("op")=="unpin"]
                    return len(unpins)==2 and {e["issued"] for e in pins}=={e["ticket"] for e in unpins}
                wait(released,"exact old pins retire only after source terminal")
                rows=events();gets=[e for e in rows if e.get("op") in ("get","get-tree")]
                assert len(gets)==2 and {(e["op"],e["object"],e["result"]) for e in gets}=={("get",41,"ok"),("get-tree",60,"ok")},rows
                assert sum(e.get("op")=="open" for e in rows)==1 and len([e for e in rows if e.get("op")=="pin"])==2,rows
                assert not any(e.get("op") in ("delete","delete-tree","put","put-tree","unexpected-stateless") for e in rows),rows
                pathlib.Path(str(ordinary_proof)+".request").touch(exist_ok=False)
                wait(lambda:contents(ordinary_proof,b"ordinary-owned\n"),"exact ordinary replacement still owned after old transfer")
                def stages_retired():
                    assert all(entry[0].poll() is None for entry in (a,b,ordinary))
                    return not any(target.glob(".myfm-mtp-*"))
                wait(stages_retired,"exact private MTP stages retired while clients alive")
                assert src.read_bytes()==data
                print("NATIVE_MTP_CLIPBOARD_ACTIVE_REPLACEMENT_PASS first native receipt held, pins deferred, both copied, new ordinary clipboard retained",flush=True)
                d.stop(a,b,ordinary)

            elif name in ("mtp-in-checked-copy","mtp-in-checked-tree","mtp-in-checked-uncertain","mtp-in-checked-cancel","mtp-in-checked-stale-source","mtp-in-checked-stale-dest","mtp-in-checked-prepare-revoke"):
                # Standard native URI-list from an actual raw Wayland
                # client, not a fabricated QDropEvent or private URI. The
                # receiving actual Rust worker opens only the synthetic
                # libmtp ABI in this strict no-USB/no-portal fixture.
                raw_peer=pathlib.Path(os.environ["MYFM_TEST_RAW_MTP_PEER"]);lib=pathlib.Path(os.environ["MYFM_TEST_FAKE_MTP_LIBRARY"])
                assert str(raw_peer)=="/inputs/raw-uri-peer" and str(lib)=="/inputs/fake-libmtp.so" and raw_peer.is_file() and lib.is_file()
                env=client_env(case,"app")
                audit=case/"actual-native.log";control=case/"control";release=case/"release"
                env.update(MYFM_DND_NATIVE_LIBMTP="1",MYFM_TEST_FAKE_MTP_LIBRARY=str(lib),
                            MYFM_MTP_RW_LOG=str(audit),MYFM_MTP_RW_MODE="metadata-after-put" if name=="mtp-in-checked-uncertain" else "drop-parent-touch",MYFM_MTP_DROP_CONTROL=str(control),
                            MYFM_MTP_DROP_RELEASE=str(release))
                choice=case/"choice.json";task=case/"upload-task.json"
                b=launch(case,"mtp:/99/2/7/11",env,"app","blank",choice_ready=str(choice),task_receipt=task,task_title="Copy to device")
                raw_ready=case/"raw.json";raw_result=case/"raw-result.json";wire=case/"uri-list"
                paths=[src]
                if name=="mtp-in-checked-tree":
                    folder=local/"upload-folder";folder.mkdir();file(folder/"child.txt",b"folder child");paths.append(folder)
                wire.write_bytes(("".join(p.as_uri()+"\r\n" for p in paths)).encode())
                raw_env=client_env(case,"raw")
                prior=set(d.windows());tag=case.name+"-raw"
                raw=d.launch([raw_peer,root,raw_ready,raw_result,wire,tag,"send","copy"],raw_env,tag)
                ident=wait(lambda:next(iter(set(d.windows())-prior),None),"raw native URI source surface")
                wait(lambda:raw_ready.is_file() and raw.poll() is None,"raw native URI source mapped")
                a=(raw,ident,raw_ready)
                def mutations():
                    if not audit.exists():return []
                    return [line for line in audit.read_text().splitlines() if line.startswith(("put-attempt","mkdir-attempt","delete-attempt","rename-attempt"))]
                if name=="mtp-in-checked-prepare-revoke":control.write_text("delay-storage\n")
                d.ipc("focus",id=ident);time.sleep(.3)
                sx,sy=d.geometry(a,"point");tx,ty=d.geometry(b,"target");before=d.stats()["drags"]
                d.ipc("pointer",x=sx,y=sy);time.sleep(.08);d.ipc("button",code=272,pressed=True)
                wait(lambda:d.stats()["drags"]==before+1 and d.stats()["drag_active"],"real external URI drag admission")
                for step in range(1,11):
                    d.ipc("pointer",x=round(sx+(tx-sx)*step/10),y=round(sy+(ty-sy)*step/10));time.sleep(.04)
                time.sleep(.4);d.ipc("button",code=272,pressed=False)
                wait(lambda:raw_result.is_file() and json.loads(raw_result.read_text()).get("action")==1,"native accepted Copy transport only",5)
                if name=="mtp-in-checked-prepare-revoke":
                    wait(lambda:audit.is_file() and "drop storage blocked" in audit.read_text(),"actual worker read-only preparation blocked",5)
                    assert not mutations() and not task.exists() and not choice.exists()
                    d.ipc("focus",id=b[1])
                    wait(lambda:d.windows().get(b[1],{}).get("focused"),"actual destination keyboard focus")
                    time.sleep(.2) # allow the Wayland keyboard-enter to reach the Qt client
                    d.ipc("key",code=56,pressed=True);d.ipc("key",code=103,pressed=True);d.ipc("key",code=103,pressed=False);d.ipc("key",code=56,pressed=False)
                    # The test deliberately blocks a read-only worker. Give the
                    # real route shortcut a dispatch turn before releasing it.
                    time.sleep(.4)
                    release.touch();time.sleep(1)
                    assert not task.exists() and not mutations() and not choice.exists()
                else:
                    def held():
                        try:return json.loads(choice.read_text()).get("focused")=="virtualDropCancel"
                        except (FileNotFoundError,json.JSONDecodeError):return False
                    wait(held,"actual prepared local-to-device Copy selection",8)
                    assert not mutations() and not task.exists()
                    if name=="mtp-in-checked-stale-source":
                        src.rename(local/"retained source.txt");src.write_bytes(b"replacement")
                    elif name=="mtp-in-checked-stale-dest":control.write_text("replace11\n")
                    choose_virtual(choice,case/"no-local-target","cancel" if name=="mtp-in-checked-cancel" else "copy",move_unavailable=True)
                    if name in ("mtp-in-checked-copy","mtp-in-checked-tree"):
                        wait(lambda:task.is_file() and json.loads(task.read_text()).get("state")==4,"actual checked upload task completion",8)
                        receipt=json.loads(task.read_text());assert receipt["done"]==receipt["total"]==len(paths),receipt
                        attempts=mutations()
                        assert len(attempts)==(3 if name=="mtp-in-checked-tree" else 1) and "put-attempt 7 11 drag source.txt" in attempts
                        if name=="mtp-in-checked-tree":
                            assert "mkdir-attempt 7 11 upload-folder" in attempts and any(v.endswith(" child.txt") for v in attempts)
                            assert (folder/"child.txt").read_bytes()==b"folder child"
                        assert "put-committed" in audit.read_text() and src.read_bytes()==data
                    elif name=="mtp-in-checked-uncertain":
                        wait(lambda:task.is_file(),"uncertain upload terminal receipt",8)
                        receipt=json.loads(task.read_text());assert receipt["state"]==5 and receipt["done"]==0 and receipt["total"]==1,receipt
                        assert "may be partially uploaded" in receipt["error"] and len(mutations())==1
                        assert "put-committed" in audit.read_text() and src.read_bytes()==data
                    elif name=="mtp-in-checked-stale-dest":
                        wait(lambda:task.is_file(),"checked upload rejected stale destination task",8)
                        assert json.loads(task.read_text())["state"]==5 and not mutations()
                    else:
                        time.sleep(.45);assert not mutations() and not task.exists()
                d.stop(a,b)
            elif name=="mtp-in":
                src.rename(local/"upload-a.txt");src=local/"upload-a.txt"
                a=launch(case,local,client_env(case,"source"),"source","source",[src.name])
                choice=case/"choice.json"
                b=launch(case,"mtp:/99/1/3/4",client_env(case,"receiver",mtp=True),"receiver","blank",choice_ready=str(choice))
                d.drag(a,b)
                def uploaded():
                    audit=case/"mtp-audit.jsonl"
                    if not audit.exists():return False
                    return any(e.get("op")=="put-drop-next" and e.get("result")=="ok" for e in map(json.loads,audit.read_text().splitlines()))
                def held():
                    try:return json.loads(choice.read_text()).get("focused")=="virtualDropCancel"
                    except (FileNotFoundError,json.JSONDecodeError):return False
                wait(held,"actual portal MTP upload choice",5);assert not uploaded()
                choose_virtual(choice,case/"no-local-target","copy",move_unavailable=True)
                wait(uploaded,"mock checked MTP upload")
                assert src.read_bytes()==data
                d.stop(a,b)
            else:raise ValueError(name)
            print("NATIVE_MYFM_WAYLAND_DND",name,"PASS",flush=True)
    finally:
        d.close()


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--gui",required=True,type=pathlib.Path)
    parser.add_argument("--core",required=True,type=pathlib.Path)
    parser.add_argument("--wm",required=True,type=pathlib.Path)
    parser.add_argument("--weston")
    parser.add_argument("--inside",type=pathlib.Path)
    parser.add_argument("--parent-pid-ns")
    parser.add_argument("--parent-mnt-ns")
    parser.add_argument("--same-process-only",action="store_true")
    parser.add_argument("--cases",nargs="+",default=["local-folder","local-cross","local-sidebar","local-tab",
                                                         "local-move","local-cancel","local-self-copy","local-self-noop","local-blank-feedback","local-descendant","local-special",
                                                        "local-trash","archive-sidebar","archive-sidebar-invalid","archive-sidebar-cancel","archive-cross","trash-out","trash-out-move","trash-out-cancel","trash-out-conflict","trash-nested-move","trash-nested-cancel","trash-nested-clipboard","trash-cross-move","trash-cross-file","trash-cross-cancel","trash-cross-stale","trash-cross-conflict","trash-cross-nested-move","trash-cross-nested-cancel","trash-cross-nested-stale","trash-cross-nested-conflict","trash-cross-nested-clipboard","trash-cross-nested-siblings","trash-cross-clipboard","mtp-out","mtp-out-cancel","mtp-in",
                                                        "mtp-cooperative-copy","mtp-cooperative-conflict","mtp-cooperative-cancel","mtp-cooperative-native-cancel","mtp-cooperative-stale","mtp-cooperative-revoke","mtp-clipboard-repeat","mtp-clipboard-active-replacement"])
    a=parser.parse_args()
    if a.inside:
        assert a.parent_pid_ns and os.readlink("/proc/self/ns/pid")!=a.parent_pid_ns
        assert not any(pathlib.Path(p).exists() for p in ("/dev/dri","/dev/nvidiactl","/dev/snd","/dev/bus/usb"))
        assert a.parent_mnt_ns and os.readlink("/proc/self/ns/mnt")!=a.parent_mnt_ns
        if a.same_process_only:
            assert not pathlib.Path("/dev/fuse").exists(),"Same-process fixture does not require FUSE"
            assert not set(a.cases)&{"local-cross","archive-cross","mtp-in"},"Cross-process URL routes need real portal"
        run_cases(a.inside,a.gui,a.core,a.wm,a.weston,a.cases,a.parent_pid_ns,a.parent_mnt_ns,a.same_process_only)
        return
    # The Wayland and compositor Unix socket paths must fit sun_path,
    # including when this script lives in a long detached worktree.
    repo=pathlib.Path(subprocess.check_output(["git","-C",str(ROOT),"rev-parse","--path-format=absolute","--git-common-dir"],text=True).strip()).parent
    root=pathlib.Path(tempfile.mkdtemp(prefix="dnd.",dir=repo/".tmp"))
    # Keep only fixture-generated logs / files for diagnosis; mount and
    # PID namespaces die with the subprocess. No host Wayland or user bus.
    if a.same_process_only:
        skipped={"local-cross","archive-cross","mtp-in"}
        a.cases=[case for case in a.cases if case not in skipped]
        print("No-portal native mode; cross-process URL portal routes not exercised:",", ".join(sorted(skipped)),flush=True)
    devices=["--dev","/dev"]
    cmd=["bwrap","--ro-bind","/","/","--bind",str(root),str(root),*devices,"--tmpfs","/dev/shm",
         "--tmpfs","/tmp","--tmpfs","/run/user","--proc","/proc","--unshare-pid","--unshare-ipc","--unshare-net","--die-with-parent",
         sys.executable,__file__,"--gui",str(a.gui.resolve()),"--core",str(a.core.resolve()),"--wm",str(a.wm.resolve()),
         "--inside",str(root),"--parent-pid-ns",os.readlink("/proc/self/ns/pid"),"--parent-mnt-ns",os.readlink("/proc/self/ns/mnt"),"--cases",*a.cases]
    if a.weston:cmd.extend(("--weston",a.weston))
    if a.same_process_only:cmd.append("--same-process-only")
    print("Private Wayland drag fixture:",root,flush=True)
    if not a.same_process_only:
        # Use the ordinary-user private portal host runner, never a child
        # FUSE mount or actual user's session bus.
        child=cmd[cmd.index(sys.executable):]
        cmd=[sys.executable,str(ROOT/"tests/private_host_document_portal.py"),str(root),"--",*child]
    subprocess.run(cmd,check=True)


if __name__=="__main__":main()
