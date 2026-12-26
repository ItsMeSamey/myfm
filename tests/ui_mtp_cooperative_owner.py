"""Synthetic existing-worker cooperative download owner, no real MTP.

The exact private mock worker proves the source-owned copy helper refuses
a replaced destination, cannot be used to Move, and performs no native
get before its admitted recipient callback. Positive file/tree work
still uses the same pinned worker and exact staged parent receipts.
"""
import json
import pathlib
import subprocess
import tempfile
from ui_mtp_rw_mock import ROOT, prepare

(ROOT / ".tmp").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="mtp-cooperative-owner-") as d:
    work = pathlib.Path(d) / "app"
    fixture, audit, env = prepare(work, {"MYFM_MTP_TREE_UI_TEST": "1"})
    (fixture / "stale").mkdir()
    p = subprocess.run([work / "build/myfm", "mtp:/99/1", "--mtp-cooperative-owner-test"],
        env=env, capture_output=True, text=True, timeout=45)
    assert p.returncode == 0 and "MTP_COOPERATIVE_OWNER_PASS" in p.stderr, (p.returncode, p.stdout, p.stderr)
    events = [json.loads(line) for line in audit.read_text().splitlines()]
    assert sum(e["op"] == "open" for e in events) == 1, events
    def ops(name):
        return [e for e in events if e["op"] == name]
    assert len(ops("get")) == len(ops("get-tree")) == 1, events
    assert ops("get")[0]["object"] == 41 and ops("get-tree")[0]["object"] == 60, events
    assert all(e.get("result") == "ok" for e in ops("get") + ops("get-tree")), events
    assert len(ops("pin")) == len(ops("unpin")) == 2, events
    assert {e["issued"] for e in ops("pin")} == {e["ticket"] for e in ops("unpin")}, events
    assert not any(e["op"] in ("delete", "delete-tree", "put", "put-tree", "unexpected-stateless") for e in events), events
    assert (fixture / "download/alpha.txt").read_bytes() == b"alpha"
    assert (fixture / "download/RemoteTree/nested/child.txt").read_bytes() == b"tree-child"
    assert (fixture / "stale/sentinel").read_bytes() == b"keep"
    assert not list((fixture / "stale.held").iterdir())
    assert not list((fixture / "download").glob(".myfm-mtp-*"))

print("MTP_COOPERATIVE_OWNER_WORKER_PASS exact selected pinned same worker copy-only no writes for refusal/loss/stale destination")
