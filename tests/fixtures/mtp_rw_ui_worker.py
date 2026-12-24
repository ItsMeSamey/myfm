"""Private MTP protocol substitute for the actual Qt window regression.
No libmtp, USB, system device or user-data access is performed here.
"""
import json, os, pathlib, struct, sys

fixture = pathlib.Path(os.environ["MYFM_MTP_RW_TEST_DIR"]).resolve()
audit_path = pathlib.Path(os.environ["MYFM_MTP_RW_AUDIT"]).resolve()
real = pathlib.Path(os.environ["MYFM_MTP_RW_REAL_CORE"]).resolve()
bad_receipt = os.environ.get("MYFM_MTP_RW_TEST_BAD_RECEIPT") == "1"
endpoint = "mtp:/99/1"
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


args = sys.argv[1:]
if args == ["mtp-detect"]:
    print(json.dumps([{"label": "Disposable writable MTP fixture", "mount": endpoint}]))
    sys.exit(0)
if args != ["mtp-session", endpoint]:
    if args and (args[0].startswith("mtp-") or (args[0] == "scan" and len(args) > 1 and args[1].startswith("mtp:/"))):
        audit(op="unexpected-stateless", argv=args)
        sys.exit(91)
    os.execv(real, [str(real), *args])

# The fake worker intentionally enforces its current folder and ticket
# scope. It does not decide GUI cut safety: an invalid receipt still leaves a
# real copied local file, and the GUI must independently withhold deletion.
entries = {
    41: ["alpha.txt", b"alpha", 0],
    42: ["move.txt", b"move", 0],
    43: ["Empty", b"", 1],
    51: ["protected.txt", b"protected", 4|128],
}
next_id = 60
next_ticket = 100
latest = None
tickets = {}
tree_plan = None
audit(op="open")
frame(0, 0)
try:
    for line in sys.stdin:
        req = json.loads(line); op=req["op"]; uri=req["uri"]; request=req["id"]; path=req.get("path", ""); token=req.get("ticket")
        event = {"op":op,"uri":uri,"ticket":None if token is None else str(token),"path":path}
        if op == "scan":
            audit(**event)
            if uri == endpoint:
                tree_plan=None
                latest=None; frame(request,0,rows([("Storage",123456,1,3),("ReadOnly",123456,1|4|128,5)]))
            elif uri == writable:
                latest=writable; frame(request,0,rows([("Owned",0,1,4)]))
            elif uri == owned:
                latest=owned; frame(request,0,rows([(name,len(data),flags,obj) for obj,(name,data,flags) in entries.items() if obj != 51]))
            elif uri == readonly:
                latest=readonly; name,data,flags=entries[51];frame(request,0,rows([(name,len(data),flags,51)]))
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
            audit(**event);frame(request,0);continue
        if op == "plan-delete-tree":
            obj=int(uri.rsplit("/",1)[1]); receipt=tickets.get(str(token)) if token is not None else None
            admitted=receipt==(uri,obj) if token is not None else latest==owned and uri==f"{writable}/{obj}"
            if not admitted or obj not in entries or not entries[obj][2]&1 or obj==51:
                audit(**event,result="rejected");frame(request,1,b"unadmitted tree");continue
            next_ticket+=1; plan_token=str(next_ticket); tree_plan=(plan_token,uri,obj)
            assert obj==43, event # FM25 regression deletes the Empty fixture only
            summary={"token":plan_token,"files":0,"folders":1,"bytes":0,"unknownSizes":0}
            audit(**event,object=obj,issued=plan_token,result="ok");frame(request,0,json.dumps(summary).encode());continue
        if op in ("delete-tree","cancel-tree-plan"):
            if tree_plan is None or tree_plan[:2]!=(str(token),uri):
                audit(**event,result="rejected");frame(request,1,b"stale tree plan");continue
            obj=tree_plan[2]
            if op=="cancel-tree-plan":
                tree_plan=None;audit(**event,object=obj,result="ok");frame(request,0);continue
            assert req.get("confirm") is True,event
            name=entries[obj][0];del entries[obj];tree_plan=None;latest=None
            for saved,value in list(tickets.items()):
                if value[1]==obj:tickets.pop(saved)
            audit(**event,object=obj,name=name,result="ok")
            frame(request,0,json.dumps({"files":0,"folders":1,"bytes":0,"unknownSizes":0}).encode());continue
        if op in ("get","delete","rename"):
            receipt=tickets.get(str(token)) if token is not None else None
            obj=int(uri.rsplit("/",1)[1]);prefix=readonly if obj==51 else writable
            admitted=(receipt==(uri,obj)) if token is not None else (latest==(readonly if obj==51 else owned) and uri==f"{prefix}/{obj}")
            if obj not in entries or not admitted:
                audit(**event,result="rejected");frame(request,1,b"stale object");continue
            name,data,flags=entries[obj]
            if op=="get":
                assert not flags&1 and token is not None, event
                dest=local(path);stage=local(req["stage"])
                assert stage.parent.parent==dest.parent and stage.name=="payload.part" and stage.parent.name.startswith(".myfm-mtp-")
                with stage.open("xb") as out:out.write(data)
                os.link(stage,dest);stage.unlink()
                if req.get("progress"):frame(request,3,struct.pack("<QQ",len(data),len(data)))
                st=dest.lstat();sec,ns=divmod(st.st_ctime_ns,10**9)
                inode=st.st_ino+1 if bad_receipt and obj==42 else st.st_ino
                identity=f"{st.st_dev}:{inode}:{sec}:{ns}:{st.st_size}:{st.st_mode}"
                audit(**event,object=obj,result="ok",bad_receipt=bad_receipt and obj==42)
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
                audit(**event,object=obj,name=name,result="ok");frame(request,0);continue
            assert op=="rename" and latest==owned and token is None, event
            assert path=="renamed.txt" and name=="upload-a.txt", event
            entries[obj][0]=path;latest=None
            for saved,value in list(tickets.items()):
                if value[1]==obj:tickets.pop(saved)
            audit(**event,object=obj,old_name=name,result="ok");frame(request,0);continue
        if op in ("put","mkdir"):
            if uri!=owned or latest!=owned:
                audit(**event,result="unadmitted-destination");frame(request,1,b"destination not writable/admitted");continue
            next_id+=1
            if op=="put":
                source=local(path);assert source.name in ("upload-a.txt","upload-b.txt")
                data=source.read_bytes();name=source.name;flags=0
                if req.get("progress"):frame(request,3,struct.pack("<QQ",len(data),len(data)))
            else:
                assert path=="Created", event
                name=path;data=b"";flags=1
            entries[next_id]=[name,data,flags];latest=None
            audit(**event,object=next_id,name=name,result="ok");frame(request,0);continue
        audit(**event,result="unexpected");frame(request,1,b"unexpected operation")
finally:
    audit(op="close", remaining={str(obj):name for obj,(name,_data,_flags) in entries.items()})
