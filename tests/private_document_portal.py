"""Validate exact host-private fixture-owned portal inherited into bwrap.
No helper launch or unmount here. Ordinary-user outer orchestrator owns the
only portal processes, exact mount identity and cleanup.
"""
import os
import pathlib
import subprocess

class PrivateDocumentPortal:
    def __init__(self, root, env, parent_pid_ns, parent_mnt_ns):
        self.root=pathlib.Path(root).resolve()
        runtime=pathlib.Path(env["XDG_RUNTIME_DIR"]).resolve()
        mount=runtime/"doc"
        assert parent_pid_ns and os.readlink("/proc/self/ns/pid")!=parent_pid_ns
        assert parent_mnt_ns and os.readlink("/proc/self/ns/mnt")!=parent_mnt_ns
        assert os.environ.get("MYFM_DND_HOST_PORTAL")=="1"
        assert os.environ["MYFM_DND_PARENT_MOUNT_NS"]==parent_mnt_ns
        assert runtime==self.root/"runtime"
        for key in ("HOME","XDG_CONFIG_HOME","XDG_CACHE_HOME","XDG_STATE_HOME","XDG_DATA_HOME"):
            assert pathlib.Path(env[key]).resolve().is_relative_to(self.root),(key,env[key])
        assert not any(pathlib.Path(p).exists() for p in ("/dev/dri","/dev/nvidiactl","/dev/snd","/dev/bus/usb","/dev/fuse"))
        device=os.environ["MYFM_DND_EXPECT_DEVICE"]
        mount_root=os.environ["MYFM_DND_EXPECT_ROOT"]
        assert mount_root=="/" and (runtime/"bus").is_socket()
        mounts=[]
        for line in pathlib.Path("/proc/self/mountinfo").read_text().splitlines():
            left,right=line.split(" - ",1)
            fields=left.split()
            if fields[4]!=str(mount):continue
            row=right.split()
            assert fields[2]==device and fields[3]==mount_root and row[0]=="fuse.portal" and row[1]=="portal",line
            assert f"user_id={os.getuid()}" in row[2].split(","),line
            mounts.append(line)
        assert mounts,"Missing exact private document portal mount"
        st=mount.stat()
        assert f"{os.major(st.st_dev)}:{os.minor(st.st_dev)}"==device
        self.env=dict(env)
        self.env["DBUS_SESSION_BUS_ADDRESS"]=f"unix:path={runtime}/bus"
        self.env["DBUS_SYSTEM_BUS_ADDRESS"]=f"unix:path={runtime}/no-system-bus"
        assert os.environ["DBUS_SESSION_BUS_ADDRESS"]==self.env["DBUS_SESSION_BUS_ADDRESS"]
        assert os.environ["DBUS_SYSTEM_BUS_ADDRESS"]==self.env["DBUS_SYSTEM_BUS_ADDRESS"]
        version=subprocess.check_output(["gdbus","call","--session","--dest","org.freedesktop.portal.Documents",
            "--object-path","/org/freedesktop/portal/documents","--method","org.freedesktop.DBus.Properties.Get",
            "org.freedesktop.portal.FileTransfer","version"],env=self.env,text=True,timeout=4)
        assert "uint32 1" in version,version
        print("PRIVATE_DOCUMENT_PORTAL_READY",version.strip(),flush=True)

    def close(self):
        # Child never manages the outer-owned portal/mount.
        pass
