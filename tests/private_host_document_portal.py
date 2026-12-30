"""Ordinary-user, exact synthetic document mount, never the host session bus.
Only this fixture's private portal helpers run outside bwrap, because the
existing setuid fusermount is intentionally disabled inside its namespace.
"""
import json, os, pathlib, signal, stat, subprocess, sys, time
root=pathlib.Path(sys.argv[1])
assert sys.argv[2]=="--" and len(sys.argv)>3
child_args=sys.argv[3:]
repo=pathlib.Path(subprocess.check_output(["git","rev-parse","--path-format=absolute","--git-common-dir"],text=True).strip()).parent
assert os.getuid()==os.geteuid()!=0
assert root==root.resolve() and root.parent==repo/".tmp" and root.name.startswith(("dnd.","external-wayland."))
st=root.stat()
assert st.st_uid==os.getuid() and stat.S_IMODE(st.st_mode)==0o700
runtime=root/"runtime";doc=runtime/"doc"
for path in (runtime,root/"portal-home",root/"portal-config",root/"portal-data",root/"portal-cache",root/"portal-state"):
    path.mkdir(mode=0o700,exist_ok=False)
assert not doc.exists()
address=f"unix:path={runtime}/bus"
env={"PATH":"/usr/bin:/bin","LANG":"C.UTF-8","HOME":str(root/"portal-home"),
     "XDG_RUNTIME_DIR":str(runtime),"XDG_CONFIG_HOME":str(root/"portal-config"),
     "XDG_DATA_HOME":str(root/"portal-data"),"XDG_CACHE_HOME":str(root/"portal-cache"),
     "XDG_STATE_HOME":str(root/"portal-state"),"DBUS_SESSION_BUS_ADDRESS":address,
     "DBUS_SYSTEM_BUS_ADDRESS":f"unix:path={runtime}/no-system-bus",
     "MYFM_TEST_EXTERNAL_CASES":os.environ.get("MYFM_TEST_EXTERNAL_CASES",""),
     "MYFM_TEST_TRACE_IN_MOVE":os.environ.get("MYFM_TEST_TRACE_IN_MOVE",""),
     "PYTHONDONTWRITEBYTECODE":"1",
     "MYFM_TEST_PARENT_PID_NS":os.readlink("/proc/self/ns/pid"),
     "MYFM_TEST_PARENT_MNT_NS":os.readlink("/proc/self/ns/mnt"),
     "MYFM_DND_HOST_PORTAL":"1","MYFM_DND_PARENT_MOUNT_NS":os.readlink("/proc/self/ns/mnt")}
processes=[]
mount_identity=None
def mount_row():
    found=[]
    for line in pathlib.Path("/proc/self/mountinfo").read_text().splitlines():
        left,right=line.split(" - ",1)
        fields=left.split()
        if fields[4]==str(doc): found.append((fields[0],fields[2],fields[3],right.split()))
    assert len(found)<=1,found
    return found[0] if found else None
def validate_mount(row):
    assert row is not None
    mid,device,mount_root,fields=row
    assert mount_root=="/",row
    assert fields[0]=="fuse.portal" and fields[1]=="portal",row
    assert f"user_id={os.getuid()}" in fields[2].split(","),row
    return (mid,device,mount_root)
def launch(command,log):
    with open(root/log,"w") as f:
        p=subprocess.Popen(command,env=env,stdout=f,stderr=subprocess.STDOUT)
    processes.append(p);return p
def wait(check,seconds):
    deadline=time.monotonic()+seconds
    while time.monotonic()<deadline:
        if check():return
        time.sleep(.05)
    raise RuntimeError("private portal readiness timeout")
def name_owned(name):
    result=subprocess.run(["gdbus","call","--session","--dest","org.freedesktop.DBus",
        "--object-path","/org/freedesktop/DBus","--method","org.freedesktop.DBus.NameHasOwner",name],
        env=env,capture_output=True,text=True,timeout=2)
    return result.returncode==0 and "true" in result.stdout
def term(proc):
    if proc.poll() is None:
        proc.terminate()
        try:proc.wait(timeout=3)
        except subprocess.TimeoutExpired:proc.kill();proc.wait(timeout=3)
def interrupted(signum,frame): raise InterruptedError(f"private fixture signal {signum}")
signal.signal(signal.SIGTERM,interrupted)
signal.signal(signal.SIGINT,interrupted)
assert mount_row() is None
try:
    config=root/"bus.conf"
    config.write_text(f"""<busconfig><type>session</type><listen>{address}</listen><auth>EXTERNAL</auth>
      <policy context="default"><allow send_destination="*"/><allow receive_sender="*"/>
      <allow own="*"/></policy></busconfig>""")
    bus=launch(["/usr/bin/dbus-daemon",f"--config-file={config}","--nofork"],"bus.log")
    wait(lambda:(runtime/"bus").is_socket(),5)
    permission=launch(["/usr/lib/xdg-permission-store"],"permissions.log")
    wait(lambda:name_owned("org.freedesktop.impl.portal.PermissionStore"),5)
    portal=launch(["/usr/lib/xdg-document-portal","--verbose"],"documents.log")
    def ready():
        if portal.poll() is not None:raise RuntimeError((root/"documents.log").read_text(errors="replace"))
        return name_owned("org.freedesktop.portal.Documents") and mount_row() is not None
    wait(ready,8)
    mount_identity=validate_mount(mount_row())
    # Independent read-only validation of the actual private FileTransfer v1 service.
    version=subprocess.check_output(["gdbus","call","--session","--dest","org.freedesktop.portal.Documents",
         "--object-path","/org/freedesktop/portal/documents","--method","org.freedesktop.DBus.Properties.Get",
         "org.freedesktop.portal.FileTransfer","version"],env=env,text=True,timeout=4)
    assert "uint32 1" in version,version
    print("PRIVATE_HOST_DOCUMENT_PORTAL_READY",mount_identity,flush=True)
    env["MYFM_DND_EXPECT_DEVICE"]=mount_identity[1]
    env["MYFM_DND_EXPECT_ROOT"]=mount_identity[2]
    # An uninstrumented product may enumerate regular Trash roots. Never
    # mount the user's host home or any mounted volume into this release
    # fixture; bind only exact reviewed binaries, shared system libraries,
    # test code and the freshly owned synthetic portal directory.
    if env["MYFM_TEST_EXTERNAL_CASES"] in ("out-multi-product","out-single-product","out-cancel-menu-repeat-product","out-cancel-menu-repeat-product-release-observable"):
        assert len(child_args)==8 and child_args[0]=="python3" and pathlib.Path(child_args[1]).name=="native_external_wayland_drag.py"
        script=pathlib.Path(child_args[1]).resolve();gui,core,wm,peer,weston=map(lambda p:pathlib.Path(p).resolve(),child_args[3:])
        base=["--ro-bind","/usr","/usr","--ro-bind","/etc","/etc","--symlink","usr/bin","/bin","--symlink","usr/lib","/lib","--symlink","usr/lib","/lib64","--symlink","usr/bin","/sbin","--tmpfs","/sys"]
        for item in (script.parent,gui,gui.parent/"libmyfm_gui.so",core,wm,peer,weston):
            assert item.exists(),item;base += ["--ro-bind",str(item),str(item)]
        for helper in ("/usr/bin/centeral-folders","/usr/bin/myfm-devices"):
            if pathlib.Path(helper).exists():base += ["--ro-bind","/usr/bin/false",helper]
    else:base=["--ro-bind","/","/"]
    command=["bwrap",*base,"--bind",str(root),str(root),
        "--bind",str(doc),str(doc),"--dev","/dev","--tmpfs","/dev/shm","--tmpfs","/tmp",
        "--tmpfs","/run/user","--proc","/proc","--unshare-pid","--unshare-ipc","--unshare-net","--die-with-parent",
        "/bin/sh","-c",'[ ! -e /dev/dri ] && [ ! -e /dev/nvidiactl ] && [ ! -e /dev/snd ] && [ ! -e /dev/fuse ] && [ ! -e /dev/bus/usb ] && exec "$@"',"sh",*child_args]
    child=subprocess.Popen(command,env=env);processes.append(child)
    result=child.wait(timeout=600)
    if result: raise SystemExit(result)
finally:
    # Never unmount another mount or a tree. Child first, then portal;
    # verify mount identity before using normal user fusermount on this
    # exact unique synthetic path if daemon shutdown leaves it behind.
    signal.signal(signal.SIGTERM,signal.SIG_IGN)
    signal.signal(signal.SIGINT,signal.SIG_IGN)
    try:
        for process in reversed(processes):term(process)
    finally:
        row=mount_row()
        if row is not None:
            actual=validate_mount(row)
            assert mount_identity is None or actual==mount_identity,(actual,mount_identity)
            subprocess.run(["/usr/bin/fusermount3","-u","--",str(doc)],env=env,check=True,timeout=5)
        assert mount_row() is None,"retained exact private doc mount; manual inspection required"
        print("PRIVATE_HOST_DOCUMENT_PORTAL_RETIRED",flush=True)
