#!/usr/bin/env python3
"""Actual Ctrl+C / context Copy / Ctrl+V, private portal-capable Qt.
No real device, desktop clipboard, portal or external application launch."""
import json
import shlex
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import zipfile
from ui_mtp_rw_mock import prepare, ROOT

if os.environ.get("MYFM_PRIVATE_PORTAL_FIXTURE") != "1":
    env={**os.environ,"MYFM_PRIVATE_PORTAL_FIXTURE":"1"}
    os.execvpe("dbus-run-session",["dbus-run-session","--",sys.executable,*sys.argv],env)
bus=os.environ["DBUS_SESSION_BUS_ADDRESS"]
assert bus.startswith("unix:") and "/run/user/" not in bus
(ROOT/".tmp").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-clipboard-routing-") as workdir:
    base=Path(workdir);work=base/"run"
    fixture,audit,env=prepare(work,{"MYFM_MTP_TREE_UI_TEST":"1","MYFM_MTP_CLIPBOARD_ROUTING":"1"})
    (fixture/"members").mkdir()
    with zipfile.ZipFile(fixture/"remote.zip","w") as z:
        z.writestr("member.txt",b"member-data")
        z.writestr("second.txt",b"second-data")
    portal_audit=base/"portal.log";portal_audit.touch();ready=base/"portal.ready"
    # The minimal Arch fixture already has compiler/pkg-config and Gio headers
    # (GIO is a MyFM build dependency). No Python GObject bindings needed.
    portal_bin=base/"portal-fixture"
    flags=shlex.split(subprocess.check_output(["pkg-config","--cflags","--libs","gio-2.0"],text=True))
    subprocess.run([os.environ.get("CC","cc"),"-std=c11","-Wall","-Wextra","-Werror",
                    str(ROOT/"tests/fixtures/no_picker_portal.c"),"-o",str(portal_bin),*flags],check=True)
    portal=subprocess.Popen([str(portal_bin),str(portal_audit),str(ready)],env=os.environ)
    try:
        deadline=time.monotonic()+5
        while not ready.exists() and portal.poll() is None and time.monotonic()<deadline:time.sleep(.02)
        assert ready.exists() and portal.poll() is None
        # Confirm synthetic capability exists before starting Qt.
        result=subprocess.check_output(["gdbus","call","--session","--dest","org.freedesktop.portal.Desktop",
            "--object-path","/org/freedesktop/portal/desktop","--method","org.freedesktop.DBus.Properties.Get",
            "org.freedesktop.portal.FileChooser","version"],text=True)
        assert "uint32 4" in result,result
        control=subprocess.run(["gdbus","call","--session","--dest","org.freedesktop.portal.Desktop",
            "--object-path","/org/freedesktop/portal/desktop","--method","org.freedesktop.portal.FileChooser.OpenFile","","Synthetic audit control","{}"],capture_output=True,text=True,timeout=5)
        assert control.returncode and "Unexpected picker/open" in control.stderr,control.stderr
        uri_control=subprocess.run(["gdbus","call","--session","--dest","org.freedesktop.portal.Desktop",
            "--object-path","/org/freedesktop/portal/desktop","--method","org.freedesktop.portal.OpenURI.OpenURI",
            "","file:///synthetic-audit-control","{}"],capture_output=True,text=True,timeout=5)
        assert uri_control.returncode and "Unexpected picker/open" in uri_control.stderr,uri_control.stderr
        assert portal_audit.read_text()=="org.freedesktop.portal.FileChooser.OpenFile\norg.freedesktop.portal.OpenURI.OpenURI\n"
        portal_audit.write_text("")
        env.update(DBUS_SESSION_BUS_ADDRESS=bus,QT_QPA_PLATFORMTHEME="xdgdesktopportal",QT_QPA_PLATFORM="offscreen")
        bin_dir=work/"blocked-bin";bin_dir.mkdir();launch_audit=work/"external.log"
        for executable in ("xdg-open","kde-open","kde-open5","kde-open6","kioclient","kioclient6","gio"):
            entry=bin_dir/executable
            entry.write_text("#!/bin/sh\nprintf '%s\\n' \"$0 $*\" >>\"$MYFM_EXTERNAL_LAUNCH_AUDIT\"\nexit 93\n")
            entry.chmod(0o700)
        env["PATH"]=str(bin_dir)+":"+env.get("PATH","/usr/bin")
        env["MYFM_EXTERNAL_LAUNCH_AUDIT"]=str(launch_audit)
        result=subprocess.run([work/"build/myfm","mtp:/99/1","--mtp-clipboard-routing-test"],env=env,capture_output=True,text=True,timeout=50)
        events=[json.loads(line) for line in audit.read_text().splitlines()]
        assert not any(e["op"]=="unexpected-external-open" for e in events),events
        assert not portal_audit.read_text(),portal_audit.read_text()
        assert not launch_audit.exists(),launch_audit.read_text() if launch_audit.exists() else ""
        assert result.returncode==0 and "MTP_CLIPBOARD_ROUTING PASS" in result.stderr,(result.returncode,result.stderr,result.stdout,events)
        print(result.stderr,end="")
        print("PRIVATE_PORTAL PASS FileChooser/OpenURI capability available, zero calls and external launches")
    finally:
        portal.terminate()
        try:portal.wait(3)
        except subprocess.TimeoutExpired:portal.kill();portal.wait()
