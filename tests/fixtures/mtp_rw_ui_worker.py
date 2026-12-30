"""Private MTP protocol substitute for the actual Qt window regression.
No libmtp, USB, system device or user-data access is performed here.
"""
import json, os, pathlib, struct, sys, time

fixture = pathlib.Path(os.environ["MYFM_MTP_RW_TEST_DIR"]).resolve()
audit_path = pathlib.Path(os.environ["MYFM_MTP_RW_AUDIT"]).resolve()
real = pathlib.Path(os.environ["MYFM_MTP_RW_REAL_CORE"]).resolve()
bad_receipt = os.environ.get("MYFM_MTP_RW_TEST_BAD_RECEIPT") == "1"
tree_mode = os.environ.get("MYFM_MTP_TREE_UI_TEST") == "1"
tree_fail = os.environ.get("MYFM_MTP_TREE_UI_FAIL") == "1"
nav_mode = os.environ.get("MYFM_MTP_NAV_TEST") == "1"
read_retry_mode = os.environ.get("MYFM_MTP_READ_RETRY_MODE", "")
nav_fail = os.environ.get("MYFM_MTP_NAV_FAIL_TEST", "")
cut_mode = os.environ.get("MYFM_MTP_CUT_RETENTION_MODE", "")
clipboard_hold = os.environ.get("MYFM_MTP_CLIPBOARD_HOLD_FIRST") == "1"
properties_mode = os.environ.get("MYFM_MTP_PROPERTIES_MODE", "")
args = sys.argv[2:] if sys.argv[1:2]==["--core"] else sys.argv[1:]
endpoint = "mtp:/99/2" if (nav_fail=="other" or read_retry_mode=="other-device") and args==["mtp-session","mtp:/99/2"] else "mtp:/99/1"
writable = endpoint + "/3"
owned = writable + "/4"
readonly = endpoint + "/5"


def audit(**entry):
    with audit_path.open("a", encoding="utf-8") as out:
        out.write(json.dumps(entry, ensure_ascii=False) + "\n")


def local(path):
    p = pathlib.Path(path)
    assert p.is_absolute() and p.resolve(strict=False).is_relative_to(fixture), path
    return p


def frame(request, status, data=b""):
    sys.stdout.buffer.write(struct.pack("<QII", request, status, len(data)) + data)
    sys.stdout.buffer.flush()


def rows(entries):
    arena = bytearray(); records = bytearray(struct.pack("<I", len(entries)))
    for name, size, flags, obj in entries:
        raw = name.encode(); records.extend(struct.pack("<QqIIII", size, 1700000000, len(arena), len(raw), flags, obj)); arena.extend(raw)
    return bytes(records + arena)


# The private navigation fixture owns device discovery completely. It may
# deliberately fail lsblk without accessing sysfs or a real device.
discovery_phase = os.environ.get("MYFM_MTP_NAV_DISCOVERY_PHASE", "")
if (nav_mode or cut_mode or read_retry_mode or properties_mode) and args == ["devices"]:
    block_phase = os.environ.get("MYFM_MTP_NAV_BLOCK_PHASE", "")
    if block_phase:
        sentinel = {"path":"/dev/myfm-fixture-never-opened","mount":"","label":"Never publish partial block"}
        if block_phase == "missing":
            data = [sentinel, {"mount":"","label":"Invalid block"}]
        elif block_phase == "duplicate":
            data = [sentinel, dict(sentinel,label="Invalid block")]
        elif block_phase == "multiparent":
            base = dict(sentinel,label="Synthetic block sentinel",filesystem="ext4",size=None,
                        protected=False,removable=True,eject_kind="usb",
                        eject_target="/dev/myfm-parent-a",eject_ready=True)
            root = dict(path="/dev/myfm-fixture-root",mount="/",label="Root",filesystem="ext4",protected=True)
            data = [base, dict(base,protected=True,eject_target="/dev/myfm-parent-b"), root, dict(root)]
        elif block_phase == "invalid-target":
            base=dict(sentinel,label="Synthetic block sentinel",eject_kind="usb",
                      eject_target="/dev/../myfm-invalid-parent",eject_ready=True)
            data=[base,dict(base,eject_target="/dev/myfm-valid-parent"),
                  dict(base,path="/dev/myfm-fixture-invalid-kind",label="Invalid removal mechanism",
                       eject_kind="custom",eject_target="/dev/myfm-valid-parent")]
        elif block_phase == "older":
            ready, release = fixture/"old-block-ready", fixture/"old-block-release"
            with ready.open("x") as marker:
                marker.write("snapshot already taken")
            for _ in range(500):
                if release.exists():
                    break
                time.sleep(.01)
            else:
                sys.exit(96)
            data = [dict(sentinel,label="Older block snapshot")]
        elif block_phase == "newer":
            data = [dict(sentinel,label="Newer block snapshot")]
        else:
            sys.exit(97)
        audit(op="block-snapshot",phase=block_phase)
        print(json.dumps(data),flush=True)
        sys.exit(0)
    if discovery_phase in ("block-fail", "mtp-fail", "mtp-malformed"):
        audit(op="block-discovery",phase=discovery_phase,result="failed")
        print("Synthetic block enumeration failed", file=sys.stderr)
        sys.exit(94)
    audit(op="block-discovery",phase=discovery_phase,result="ok")
    print(json.dumps([{"path":"/dev/myfm-fixture-never-opened","mount":"","label":"Synthetic block sentinel"}]))
    sys.exit(0)
if args == ["mtp-detect"]:
    if nav_mode and discovery_phase:
        audit(op="independent-mtp-discovery",phase=discovery_phase)
        if discovery_phase == "mtp-fail":
            print("Synthetic MTP enumeration failed",file=sys.stderr)
            sys.exit(95)
        if discovery_phase == "mtp-malformed":
            # Valid JSON but invalid/duplicate identity: never publish even
            # the valid first row or clear the previous MTP snapshot.
            print(json.dumps([{"label":"Never publish partial snapshot","mount":endpoint},
                              {"label":"Duplicate mount","mount":endpoint}]))
            sys.exit(0)
        if discovery_phase == "block-fail":
            print(json.dumps([{"label":"Discovered despite block failure","mount":endpoint}]))
            sys.exit(0)
        if discovery_phase == "mtp-empty":
            print("[]")
            sys.exit(0)

    if nav_mode and os.environ.get("MYFM_MTP_NAV_DELAY_PROBE") == "1":
        import signal
        # This copied synthetic worker deliberately ignores cooperative
        # stop so the UI can switch tabs before discovery's finished event.
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
        with (fixture/"delayed-probe-ready").open("x") as marker:
            marker.write("ready")
        time.sleep(3)
    label = "Disposable writable MTP fixture"
    if nav_mode and os.environ.get("MYFM_MTP_NAV_HOTPLUG_PROBE") == "1":
        release = fixture/"hotplug-probe-release"
        if not release.exists():
            label = "Before synthetic hotplug"
            with (fixture/"hotplug-probe-ready").open("x") as marker:
                marker.write("snapshot already taken")
            for _ in range(500):
                if release.exists():
                    break
                time.sleep(.01)
            else:
                sys.exit(93)
        else:
            label = "After synthetic hotplug"
        audit(op="hotplug-probe",label=label)
    print(json.dumps([{"label": label, "mount": endpoint}]))
    sys.exit(0)
if args != ["mtp-session", endpoint]:
    if os.environ.get("MYFM_MTP_STAGE_CLEANUP_AUDIT")=="1" and len(args)==4 and args[:2]==["batch","delete"]:
        stage=local(args[3])
        # Audit only the private download stage, not an unrelated
        # ordinary local file operation. Keep the actual native helper.
        if stage.parent==fixture/"download" and stage.name.startswith(".myfm-mtp-"):
            identity=json.loads(args[2])
            st=stage.lstat()
            sec,ns=divmod(st.st_ctime_ns,10**9)
            exact=f"{st.st_dev}:{st.st_ino}:{sec}:{ns}:{st.st_size}:{st.st_mode}"
            assert identity==[exact],(identity,exact)
            audit(op="stage-cleanup-helper",path=str(stage),identity=exact)
    if args and args[0] in ("open","open-with"):
        audit(op="unexpected-external-open",argv=args)
        sys.exit(92)
    if args and (args[0].startswith("mtp-") or (args[0] == "scan" and len(args) > 1 and args[1].startswith("mtp:/"))):
        audit(op="unexpected-stateless", argv=args)
        sys.exit(91)
    if read_retry_mode=="tab-reentry" and args==["scan",str(fixture/"download")]:
        audit(op="reentry-local-start")
        (fixture/"reentry-local-ready").touch(exist_ok=False)
        # The UI must retire this unrelated read-only worker, not wait for
        # it or allow its future result to commit into the restored tab.
        time.sleep(8)
        sys.exit(89)
    if read_retry_mode in ("navigate-away","navigate-away-failed") and args==["scan",str(fixture/"download")]:
        import subprocess
        audit(op="local-scan-start")
        # The old read-only worker must actually terminate before the
        # result for the unrelated local directory is allowed to return.
        for _ in range(300):
            if (fixture/"read-stall-terminal").exists():break
            time.sleep(.01)
        else:sys.exit(90)
        time.sleep(.25)
        if read_retry_mode=="navigate-away-failed":
            audit(op="local-scan-finished",rc=1)
            sys.stderr.write("Synthetic local scan failure")
            sys.exit(1)
        result=subprocess.run([str(real),*args],capture_output=True,timeout=3)
        audit(op="local-scan-finished",rc=result.returncode)
        sys.stdout.buffer.write(result.stdout);sys.stdout.buffer.flush()
        sys.stderr.buffer.write(result.stderr);sys.stderr.buffer.flush()
        sys.exit(result.returncode)
    os.execv(real, [str(real), "--core", *args])

# The fake worker intentionally enforces its current folder and ticket
# scope. It does not decide GUI cut safety: an invalid receipt still leaves a
# real copied local file, and the GUI must independently withhold deletion.
entries = {
    41: ["alpha.txt", b"alpha", 0],
    42: ["move.txt", b"move", 0],
    43: ["Empty", b"", 1],
    51: ["protected.txt", b"protected", 4|128],
}
if os.environ.get("MYFM_MTP_PREVIEW_MODE")=="zero":entries[41][1]=b""
folder_trees = {43: {}}
if cut_mode:
    assert cut_mode in ("clean","partial","uncertain","lost","replacement")
    entries[44]=["tail.txt",b"tail",0]
get_count=delete_count=clipboard_download_count=0
def clipboard_barrier():
    global clipboard_download_count
    if not clipboard_hold:return
    assert tree_mode and not cut_mode
    clipboard_download_count+=1
    if clipboard_download_count!=1:return
    ready=fixture/"clipboard-download-held";release=fixture/"clipboard-download-release"
    with ready.open("x") as marker:marker.write("first destination published, native terminal withheld")
    deadline=time.monotonic()+12
    while not release.exists():
        if time.monotonic()>=deadline:raise SystemExit(98)
        time.sleep(.01)
def cut_barrier():
    ready=fixture/"cut-ready";release=fixture/"cut-release"
    with ready.open("x") as marker: marker.write("download published before terminal receipt")
    deadline=time.monotonic()+6
    while not release.exists():
        if time.monotonic()>=deadline: raise SystemExit(98)
        time.sleep(.01)
if tree_mode:
    entries.pop(42);entries.pop(43);folder_trees.clear()
    entries[60]=["RemoteTree",b"",1]
    folder_trees[60]={"nested":None,"nested/child.txt":b"tree-child","top.txt":b"top","EmptyInside":None}
    if os.environ.get("MYFM_MTP_CLIPBOARD_ROUTING")=="1":
        entries[61]=["remote.zip",(fixture/"remote.zip").read_bytes(),0]

def summary(contents):
    return {"files":sum(data is not None for data in contents.values()),
            "folders":1+sum(data is None for data in contents.values()),
            "bytes":sum(len(data) for data in contents.values() if data is not None),"unknownSizes":0}

next_id = 60
next_ticket = 100
latest = None
tickets = {}
tree_plan = None
put_drop_plan = None
properties = None
audit(op="open",endpoint=endpoint)
frame(0, 0)
try:
    for line in sys.stdin:
        req = json.loads(line); op=req["op"]; uri=req["uri"]; request=req["id"]; path=req.get("path", ""); token=req.get("ticket")
        event = {"op":op,"uri":uri,"ticket":None if token is None else str(token),"path":path}
        if op == "scan":
            put_drop_plan=None
            audit(**event)
            if uri == endpoint:
                tree_plan=None
                latest=None; frame(request,0,rows([("Storage",123456,1,3),("ReadOnly",123456,1|4|128,5)]))
            elif uri == writable:
                listing=[("Owned",0,1,4)]
                if nav_mode:
                    listing.append(("Owned",0,1,9))
                    # Retain a real pending parent listing long enough to
                    # switch tabs while the navigation receipt is in flight.
                    time.sleep(.25)
                latest=writable; frame(request,0,rows(listing))
            elif uri == owned:
                if read_retry_mode and (fixture/"read-stall-arm").exists() and not (fixture/"read-stall-ready").exists():
                    if read_retry_mode in ("hide-reveal","local-refresh","fresh-root","other-device","lost-terminal","tab-reentry","root-new-tab"):
                        # Keep the exact private read-only worker alive until
                        # the production bounded kill, not a fabricated state.
                        import signal
                        signal.signal(signal.SIGTERM,signal.SIG_IGN)
                    if read_retry_mode in ("navigate-away","navigate-away-failed"):
                        import signal
                        def stopped(sig,_frame):
                            audit(op="read-worker-terminated")
                            (fixture/"read-stall-terminal").touch(exist_ok=False)
                            signal.signal(signal.SIGTERM,signal.SIG_DFL)
                            os.kill(os.getpid(),signal.SIGTERM)
                        signal.signal(signal.SIGTERM,stopped)
                    with (fixture/"read-stall-ready").open("x") as marker:marker.write("exact read-only listing stalled")
                    audit(op="read-stall",mode=read_retry_mode)
                    if read_retry_mode=="lost-terminal":
                        audit(op="terminal-lost",uri=uri)
                        frame(request,2,b"synthetic transport lost before native cleanup")
                        # A normal exit here would not exercise retirement.
                        time.sleep(15)
                        sys.exit(99)
                    for _ in range(1500):
                        if (fixture/"read-stall-release").exists():break
                        time.sleep(.01)
                    else:sys.exit(98)
                listing=[(name,0 if obj==41 and os.environ.get("MYFM_MTP_PREVIEW_MODE")=="unknown" else len(data),flags,obj) for obj,(name,data,flags) in entries.items() if obj != 51]
                if nav_mode and req.get("listing"):
                    frame(request,4,rows(listing[:1]))
                    gate=next((kind for kind in ("close","depart") if
                               (fixture/f"{kind}-queued-listing-arm").exists() and
                               not (fixture/f"{kind}-queued-listing-ready").exists()),None)
                    if gate:
                        ready=fixture/f"{gate}-queued-listing-ready"
                        with ready.open("x") as marker: marker.write("exact private streamed listing held")
                        audit(op=f"nav-{gate}-queued-owner",phase="held",uri=uri)
                        deadline=time.monotonic()+8
                        while not (fixture/f"{gate}-queued-listing-release").exists():
                            if time.monotonic()>=deadline: raise SystemExit(98)
                            time.sleep(.01)
                        audit(op=f"nav-{gate}-queued-owner",phase="released",uri=uri)
                    else: time.sleep(.55)
                    frame(request,4,rows(listing[1:]))
                latest=owned;frame(request,0,rows(listing))
            elif uri == readonly:
                latest=readonly; name,data,flags=entries[51]
                frame(request,0,rows([] if os.environ.get("MYFM_MTP_READONLY_EMPTY") == "1" else [(name,len(data),flags,51)]))
            else:
                latest=None;frame(request,1,b"unadmitted folder")
            continue
        if op == "pin":
            obj=int(uri.rsplit("/",1)[1]); prefix=readonly if obj==51 else writable
            if obj not in entries or uri!=f"{prefix}/{obj}" or latest!=(readonly if obj==51 else owned):
                audit(**event,result="rejected");frame(request,1,b"unadmitted object");continue
            next_ticket+=1;token=str(next_ticket);tickets[token]=(uri,obj)
            audit(**event,issued=token);frame(request,0,token.encode());continue
        if op == "unpin":
            if token is not None and tickets.get(str(token), (None,None))[0]==uri:tickets.pop(str(token),None)
            audit(**event)
            if cut_mode and token is not None:
                assert str(token).isdigit()
                with (fixture/("cut-unpin-"+str(token))).open("x") as marker:marker.write("exact release")
            frame(request,0);continue
        if op == "properties-begin" and properties_mode:
            obj=int(uri.rsplit("/",1)[1])
            if latest!=owned or uri!=f"{writable}/{obj}" or obj!=60 or token is not None:
                audit(**event,result="rejected");frame(request,1,b"unadmitted properties");continue
            if properties_mode=="begin-reject":
                audit(**event,result="rejected");frame(request,1,b"Synthetic begin rejection");continue
            next_ticket+=1;properties=[str(next_ticket),uri,0]
            result=dict(version=1,token=properties[0],apparent="0",items=0,unknown=0,skipped=0,limited=False,done=False,complete=False)
            audit(**event,result="ok",issued=properties[0]);frame(request,0,json.dumps(result).encode());continue
        if op in ("properties-step","properties-drop") and properties_mode:
            if properties is None or properties[:2]!=[str(token),uri]:
                audit(**event,result="rejected");frame(request,1,b"stale properties");continue
            if op=="properties-drop":
                properties=None;audit(**event,result="ok");frame(request,0);continue
            properties[2]+=1;stage=properties[2]
            assert stage in (1,2)
            if stage==1:
                ready,release=fixture/"properties-ready",fixture/"properties-release"
                with ready.open("x") as marker:marker.write("one metadata directory held")
                audit(op="properties-held",uri=uri)
                deadline=time.monotonic()+8
                while not release.exists():
                    if time.monotonic()>=deadline:raise SystemExit(98)
                    time.sleep(.01)
            done=stage==2
            historical=properties_mode in ("reject","lost")
            if historical and done:
                lost=properties_mode=="lost"
                audit(**event,result="lost" if lost else "rejected",stage=stage)
                frame(request,2 if lost else 1,b"Synthetic device lost" if lost else b"Synthetic step rejection")
                if lost:break
                continue
            result=dict(version=1,token=str(token),apparent="13" if done else "3",items=4 if done else 3,
                        unknown=int(historical),skipped=int(historical),limited=False,done=done,complete=done)
            audit(**event,result="ok",stage=stage)
            if done:properties=None
            frame(request,0,json.dumps(result).encode());continue
        if op == "plan-delete-tree":
            obj=int(uri.rsplit("/",1)[1]); receipt=tickets.get(str(token)) if token is not None else None
            admitted=receipt==(uri,obj) if token is not None else latest==owned and uri==f"{writable}/{obj}"
            if not admitted or obj not in entries or not entries[obj][2]&1 or obj==51:
                audit(**event,result="rejected");frame(request,1,b"unadmitted tree");continue
            next_ticket+=1; plan_token=str(next_ticket); tree_plan=(plan_token,uri,obj)
            counts=summary(folder_trees[obj]);plan_summary={"token":plan_token,**counts}
            audit(**event,object=obj,issued=plan_token,result="ok",counts=counts);frame(request,0,json.dumps(plan_summary).encode());continue
        if op in ("delete-tree","cancel-tree-plan"):
            if tree_plan is None or tree_plan[:2]!=(str(token),uri):
                audit(**event,result="rejected");frame(request,1,b"stale tree plan");continue
            obj=tree_plan[2]
            if op=="cancel-tree-plan":
                tree_plan=None;audit(**event,object=obj,result="ok");frame(request,0);continue
            assert req.get("confirm") is True,event
            name=entries[obj][0];counts=summary(folder_trees.pop(obj));del entries[obj];tree_plan=None;latest=None
            for saved,value in list(tickets.items()):
                if value[1]==obj:tickets.pop(saved)
            audit(**event,object=obj,name=name,result="ok",confirm=True,counts=counts)
            if req.get("progress"):frame(request,3,struct.pack("<QQ",counts["files"]+counts["folders"],counts["files"]+counts["folders"]))
            frame(request,0,json.dumps(counts).encode());continue
        if op=="get-tree":
            obj=int(uri.rsplit("/",1)[1]); receipt=tickets.get(str(token))
            if obj not in folder_trees or receipt!=(uri,obj):
                audit(**event,result="rejected");frame(request,1,b"stale tree ticket");continue
            dest=local(path);stage=local(req["stage"])
            assert stage.parent.parent==dest.parent and stage.name=="tree.part" and stage.parent.name.startswith(".myfm-mtp-") and not dest.exists()
            stage_stat=stage.parent.stat();parent_stat=dest.parent.stat()
            assert req.get("stageIdentity")==f"{stage_stat.st_dev}:{stage_stat.st_ino}",event
            assert req.get("parentIdentity")==f"{parent_stat.st_dev}:{parent_stat.st_ino}",event
            stage.mkdir(mode=0o700)
            if tree_fail:
                (stage/"partial.bin").write_bytes(b"partial fixture")
                audit(**event,object=obj,result="failed",stage=str(stage));frame(request,1,b"No partial destination was published; caller owns staging for cleanup");continue
            contents=folder_trees[obj]
            for relative,data in sorted(contents.items(),key=lambda x:(len(pathlib.PurePosixPath(x[0]).parts),x[0])):
                item=stage/relative
                if data is None:item.mkdir(mode=0o700)
                else:item.write_bytes(data)
            os.rename(stage,dest)
            counts=summary(contents);counts["sourceUnknownSizes"]=0
            if req.get("progress"):frame(request,3,struct.pack("<QQ",counts["files"]+counts["folders"],counts["files"]+counts["folders"]))
            audit(**event,object=obj,result="ok",counts=counts);clipboard_barrier();frame(request,0,json.dumps(counts).encode());continue
        if op in ("get","preview-get","delete","rename"):
            receipt=tickets.get(str(token)) if token is not None else None
            obj=int(uri.rsplit("/",1)[1]);prefix=readonly if obj==51 else writable
            admitted=(receipt==(uri,obj)) if token is not None else (latest==(readonly if obj==51 else owned) and uri==f"{prefix}/{obj}")
            if obj not in entries or not admitted:
                audit(**event,result="rejected");frame(request,1,b"stale object");continue
            name,data,flags=entries[obj]
            if op in ("get","preview-get"):
                if nav_fail and endpoint=="mtp:/99/1":
                    audit(**event,result="transport-lost");time.sleep(.35);sys.exit(0)
                if nav_mode:time.sleep(.45)
                if os.environ.get("MYFM_MTP_PREVIEW_MODE")=="stale":
                    (fixture/"preview-get-started").touch(exist_ok=False)
                    for _ in range(500):
                        if (fixture/"preview-get-release").exists():break
                        time.sleep(.01)
                    else:sys.exit(98)
                if token is None and (op=="preview-get" or os.environ.get("MYFM_MTP_PREVIEW_MODE")):
                    audit(**event,object=obj,result="unpinned-preview-rejected");frame(request,1,b"Missing exact object ticket");continue
                assert not flags&1, event
                dest=local(path);stage=local(req["stage"])
                assert stage.parent.parent==dest.parent and stage.name=="payload.part" and stage.parent.name.startswith(".myfm-mtp-")
                st_root=stage.parent.stat();parent_stat=dest.parent.stat()
                assert req.get("stageIdentity")==f"{st_root.st_dev}:{st_root.st_ino}",event
                assert req.get("parentIdentity")==f"{parent_stat.st_dev}:{parent_stat.st_ino}",event
                with stage.open("xb") as out:out.write(data)
                stage_change=os.environ.get("MYFM_MTP_REGULAR_STAGE_CHANGE","")
                if stage_change:
                    assert stage_change in ("payload","root")
                    if stage_change=="payload":
                        original=stage.with_name("original-held");stage.rename(original)
                    else:
                        moved=stage.parent.with_name(stage.parent.name+"-original");stage.parent.rename(moved)
                        original=moved/"payload.part";stage.parent.mkdir(mode=0o700)
                    stage.write_bytes(b"foreign")
                    audit(**event,result="stage-substitution",original=str(original),stage=str(stage))
                    frame(request,1,b"Download staging changed; private data retained");continue
                os.link(stage,dest);stage.unlink()
                if req.get("progress"):frame(request,3,struct.pack("<QQ",len(data),len(data)))
                st=dest.lstat();sec,ns=divmod(st.st_ctime_ns,10**9)
                inode=st.st_ino+1 if (bad_receipt and obj==42) or os.environ.get("MYFM_MTP_PREVIEW_MODE")=="bad" else st.st_ino
                identity=f"{st.st_dev}:{inode}:{sec}:{ns}:{st.st_size}:{st.st_mode}"
                audit(**event,object=obj,result="ok",bad_receipt=bad_receipt and obj==42)
                get_count+=1;clipboard_barrier()
                if (cut_mode in ("clean","replacement") and get_count==1) or (cut_mode=="partial" and get_count==2):
                    cut_barrier()
                frame(request,0,identity.encode());continue
            if obj==51:
                audit(**event,object=obj,result="readonly-rejected");frame(request,1,b"read only");continue
            if op=="delete":
                assert token is not None, event
                # The UI is responsible for whether a failed publication
                # receipt permits deletion. Record every actual attempt.
                del entries[obj];latest=None
                for saved,value in list(tickets.items()):
                    if value[1]==obj:tickets.pop(saved)
                delete_count+=1
                if cut_mode in ("uncertain","lost") and delete_count==1:
                    # Simulate the remote deletion having happened but no
                    # successful receipt; GUI must not offer it again.
                    audit(**event,object=obj,name=name,result="delete-unconfirmed")
                    frame(request,2 if cut_mode=="lost" else 1,b"synthetic source removal receipt lost")
                    if cut_mode=="lost":sys.exit(0)
                    continue
                audit(**event,object=obj,name=name,result="ok");frame(request,0);continue
            assert op=="rename" and latest==owned and token is None, event
            assert path=="renamed.txt" and name=="upload-a.txt", event
            entries[obj][0]=path;latest=None
            for saved,value in list(tickets.items()):
                if value[1]==obj:tickets.pop(saved)
            audit(**event,object=obj,old_name=name,result="ok");frame(request,0);continue
        # UI-only synthetic counterpart for the legacy portal fixture.
        # The independent checked-drop test uses the actual Rust/libmtp
        # worker, not this scripted transport.
        if op in ("prepare-put-drop","commit-put-drop","drop-put-plan","put-drop-next"):
            def current(row):
                source=local(row["path"]);st=source.lstat();sec,ns=divmod(st.st_ctime_ns,10**9)
                return source.is_file() and not source.is_symlink() and row["identity"]==f"{st.st_dev}:{st.st_ino}:{sec}:{ns}:{st.st_size}:{st.st_mode}"
            if op=="prepare-put-drop":
                sources=req.get("sources",[])
                valid=uri==owned and latest==owned and put_drop_plan is None and token is None and len(sources)==1 and all(current(row) for row in sources)
                if not valid:audit(**event,result="refused");frame(request,1,b"invalid upload plan");continue
                next_ticket+=1;put_drop_plan=dict(token=str(next_ticket),uri=uri,sources=sources,committed=False)
                audit(**event,result="ok");frame(request,0,json.dumps({"token":str(next_ticket),"total":1}).encode());continue
            if not put_drop_plan or str(token)!=put_drop_plan["token"] or uri!=put_drop_plan["uri"]:
                audit(**event,result="stale");frame(request,1,b"stale synthetic upload plan");continue
            if op=="drop-put-plan":
                put_drop_plan=None;audit(**event,result="ok");frame(request,0);continue
            plan=put_drop_plan;put_drop_plan=None
            if not all(current(row) for row in plan["sources"]):
                audit(**event,result="stale");frame(request,1,b"upload source changed");continue
            if op=="commit-put-drop" and not plan["committed"]:
                plan["committed"]=True;put_drop_plan=plan
                audit(**event,result="ok");frame(request,0,b'{"total":1}');continue
            if op!="put-drop-next" or not plan["committed"] or req.get("index")!=0:
                audit(**event,result="refused");frame(request,1,b"invalid upload plan decision");continue
            source=local(plan["sources"][0]["path"]);assert source.name=="upload-a.txt"
            data=source.read_bytes();next_id+=1;entries[next_id]=[source.name,data,0];latest=None
            if req.get("progress"):frame(request,3,struct.pack("<QQ",len(data),len(data)))
            audit(**event,object=next_id,name=source.name,result="ok")
            frame(request,0,json.dumps(dict(files=1,folders=0,bytes=len(data),unknownSizes=0,done=1,total=1)).encode());continue
        if op in ("put","mkdir","put-tree"):
            if uri!=owned or latest!=owned:
                audit(**event,result="unadmitted-destination");frame(request,1,b"destination not writable/admitted");continue
            next_id+=1
            if op=="put-tree":
                source=local(path);assert tree_mode and source.name=="upload-tree" and source.is_dir()
                contents={}
                for child in source.rglob("*"):
                    assert not child.is_symlink(),child
                    contents[child.relative_to(source).as_posix()]=None if child.is_dir() else child.read_bytes()
                folder_trees[next_id]=contents;entries[next_id]=[source.name,b"",1];latest=None
                counts=summary(contents)
                if req.get("progress"):frame(request,3,struct.pack("<QQ",counts["files"]+counts["folders"],counts["files"]+counts["folders"]))
                audit(**event,object=next_id,name=source.name,result="ok",counts=counts);frame(request,0,json.dumps(counts).encode());continue
            if op=="put":
                source=local(path);assert source.name in (("upload-single.txt",) if tree_mode else ("upload-a.txt","upload-b.txt"))
                data=source.read_bytes();name=source.name;flags=0
                if req.get("progress"):frame(request,3,struct.pack("<QQ",len(data),len(data)))
            else:
                assert path=="Created", event
                name=path;data=b"";flags=1;folder_trees[next_id]={}
            entries[next_id]=[name,data,flags];latest=None
            audit(**event,object=next_id,name=name,result="ok");frame(request,0);continue
        audit(**event,result="unexpected");frame(request,1,b"unexpected operation")
finally:
    audit(op="close", remaining={str(obj):name for obj,(name,_data,_flags) in entries.items()})
