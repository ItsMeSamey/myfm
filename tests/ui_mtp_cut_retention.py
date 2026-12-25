"""Actual GUI cut clipboard reconciliation through private synthetic MTP receipts."""
import json
import os
from pathlib import Path
import subprocess
import tempfile

from ui_mtp_rw_mock import prepare, ROOT

assert os.environ.get("MYFM_MTP_CUT_RETENTION_FIXTURE") == "1"
with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-cut-retention-") as directory:
    for mode in ("clean","partial","uncertain","lost","replacement"):
        work=Path(directory)/mode
        fixture,audit,env=prepare(work,{"MYFM_MTP_CUT_RETENTION_MODE":mode})
        r=subprocess.run([work/"build/myfm","mtp:/99/1","--mtp-cut-retention-ui-test"],
                         env=env,capture_output=True,text=True,timeout=35)
        assert r.returncode==0 and "MTP_CUT_RETENTION PASS "+mode in r.stderr,(mode,r.returncode,r.stderr)
        events=[json.loads(line) for line in audit.read_text().splitlines()]
        assert sum(e["op"]=="open" for e in events)==1,(mode,events)
        assert not any(e["op"] in ("put","put-tree","mkdir","rename","delete-tree","unexpected-stateless","unexpected-external-open") for e in events),(mode,events)
        gets=[e for e in events if e["op"]=="get"]
        deletes=[e for e in events if e["op"]=="delete"]
        assert len(gets)==(2 if mode=="partial" else 1),(mode,events)
        assert len(deletes)==(1 if mode in ("partial","uncertain","lost") else 0),(mode,events)
        if deletes:
            assert deletes[0]["object"]==gets[0]["object"]
            assert deletes[0]["result"]==("ok" if mode=="partial" else "delete-unconfirmed")
        pinned=[e["issued"] for e in events if e["op"]=="pin"]
        unpinned=[e["ticket"] for e in events if e["op"]=="unpin"]
        assert len(pinned)==3 and len(set(pinned))==3,(mode,events)
        expected=(pinned if mode=="replacement" else [gets[0]["ticket"]] if mode in ("partial","uncertain") else [])
        assert sorted(unpinned)==sorted(expected),(mode,events)
        payloads={41:b"alpha",42:b"move",44:b"tail"}
        names={41:"alpha.txt",42:"move.txt",44:"tail.txt"}
        assert {p.name:p.read_bytes() for p in (fixture/"download").iterdir()}=={names[e["object"]]:payloads[e["object"]] for e in gets},(mode,events)
        print(r.stderr.strip().splitlines()[-1],flush=True)
