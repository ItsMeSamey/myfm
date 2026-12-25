"""Native explicit read-only listing restart and retained clipboard protection."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
from ui_mtp_rw_mock import prepare, ROOT

assert os.environ.get("MYFM_MTP_READ_RETRY_FIXTURE")=="1"
all_modes=("retry","protected","navigate-away","navigate-away-failed","hide-reveal","local-refresh","fresh-root","other-device","lost-terminal","tab-reentry","root-new-tab")
selected=os.environ.get("MYFM_MTP_READ_RETRY_CASES")
modes=tuple(selected.split(",")) if selected is not None else all_modes
assert modes and len(set(modes))==len(modes) and all(mode in all_modes for mode in modes)
with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-read-retry-") as directory:
    for mode in modes:
        work=Path(directory)/mode
        fixture,audit,env=prepare(work,{"MYFM_MTP_READ_RETRY_MODE":mode})
        if mode=="navigate-away":
            (fixture/"download"/"marker.txt").write_bytes(b"local listing synthetic")
        r=subprocess.run([work/"build/myfm","mtp:/99/1","--mtp-read-retry-ui-test"],
                         env=env,capture_output=True,text=True,timeout=30)
        assert r.returncode==0 and "MTP_READ_RETRY PASS "+mode in r.stderr,(mode,r.returncode,r.stderr)
        events=[json.loads(line) for line in audit.read_text().splitlines()]
        assert sum(e["op"]=="read-stall" for e in events)==1,events
        assert sum(e["op"]=="open" for e in events)==(2 if mode in ("retry","fresh-root","other-device","lost-terminal","tab-reentry","root-new-tab") else 1),events
        assert not any(e["op"] in ("get","get-tree","put","put-tree","delete","delete-tree","mkdir","rename","unexpected-stateless","unexpected-external-open") for e in events),events
        if mode=="protected":
            assert sum(e["op"]=="pin" for e in events)==1 and not any(e["op"]=="unpin" for e in events),events
        if mode in ("retry","fresh-root","tab-reentry","root-new-tab"):
            last_open=max(i for i,e in enumerate(events) if e["op"]=="open")
            assert all(e.get("uri")=="mtp:/99/1" for e in events[last_open+1:] if e["op"]=="scan"),events
        if mode=="tab-reentry":
            assert sum(e["op"]=="reentry-local-start" for e in events)==1,events
        if mode=="lost-terminal":
            assert sum(e["op"]=="terminal-lost" for e in events)==1,events
            last_open=max(i for i,e in enumerate(events) if e["op"]=="open")
            assert all(e.get("uri")=="mtp:/99/1" for e in events[last_open+1:] if e["op"]=="scan"),events
        if mode=="other-device":
            assert [e["endpoint"] for e in events if e["op"]=="open"]==["mtp:/99/1","mtp:/99/2"],events
            assert [e["uri"] for e in events if e["op"]=="scan"][-1]=="mtp:/99/2",events
        if mode in ("navigate-away","navigate-away-failed"):
            terminal=[i for i,e in enumerate(events) if e["op"]=="read-worker-terminated"]
            local=[(i,e) for i,e in enumerate(events) if e["op"]=="local-scan-finished"]
            assert len(terminal)==len(local)==1 and terminal[0]<local[0][0],events
            assert local[0][1]["rc"]==(1 if mode=="navigate-away-failed" else 0),events
        if mode=="navigate-away":
            assert [p.name for p in (fixture/"download").iterdir()]==["marker.txt"]
            assert (fixture/"download"/"marker.txt").read_bytes()==b"local listing synthetic"
        else:assert not list((fixture/"download").iterdir())
        print(r.stderr.strip().splitlines()[-1],flush=True)
