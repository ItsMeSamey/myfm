"""Synthetic delayed MTP listing and transfer, actual Qt tab navigation."""
import json, pathlib, subprocess, tempfile
from ui_mtp_rw_mock import ROOT, prepare
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='mtp-nav-ui-') as directory:
    work=pathlib.Path(directory)/'run'
    fixture,audit,env=prepare(work,{'MYFM_MTP_NAV_TEST':'1'})
    r=subprocess.run([work/'build/myfm','mtp:/99/1','--mtp-nav-ui-test'],env=env,capture_output=True,text=True,timeout=45)
    assert r.returncode==0 and 'MTP_NAV PASS' in r.stderr and 'MTP_DISCOVERY_INDEPENDENT PASS' in r.stderr and 'BLOCK_DISCOVERY_SNAPSHOT PASS' in r.stderr,(r.returncode,r.stderr,audit.read_text() if audit.exists() else 'no audit')
    events=[json.loads(line) for line in audit.read_text().splitlines()]
    marker="MTP_NAV_CLOSED_QUEUED_OWNER_PASS held listing receipt preserved before foreground return"
    assert r.stderr.splitlines().count(marker)==1,(r.stderr,events)
    close_events=[(e.get("phase"),e.get("uri")) for e in events if e["op"]=="nav-close-queued-owner"]
    assert close_events==[("held","mtp:/99/1/3/4"),("released","mtp:/99/1/3/4")],events
    print("MTP_NAV_CLOSED_QUEUED_OWNER_AUDIT PASS exact private barrier",flush=True)
    marker="MTP_NAV_DEPARTED_QUEUED_OWNER_PASS held listing receipt preserved on same-tab local navigation"
    assert r.stderr.splitlines().count(marker)==1,(r.stderr,events)
    depart_events=[(e.get("phase"),e.get("uri")) for e in events if e["op"]=="nav-depart-queued-owner"]
    assert depart_events==[("held","mtp:/99/1/3/4"),("released","mtp:/99/1/3/4")],events
    print("MTP_NAV_DEPARTED_QUEUED_OWNER_AUDIT PASS exact private barrier",flush=True)
    assert [e['label'] for e in events if e['op']=='hotplug-probe']==['Before synthetic hotplug','After synthetic hotplug'],events
    # Exact one native probe per independent explicit refresh and no
    # accidental second USB session even when the block job fails.
    assert [e["phase"] for e in events if e["op"]=="independent-mtp-discovery"]==["block-fail","mtp-fail","mtp-malformed","mtp-empty"],events
    assert [e["phase"] for e in events if e["op"]=="block-discovery" and e["result"]=="failed"]==["block-fail","mtp-fail","mtp-malformed"],events
    assert any(e["op"]=="block-discovery" and e["phase"]=="mtp-empty" and e["result"]=="ok" for e in events),events
    print("MTP_DISCOVERY_INDEPENDENT_AUDIT PASS exact failed-block/failed-MTP/malformed/empty phases",flush=True)
    assert [e["phase"] for e in events if e["op"]=="block-snapshot"]==["missing","duplicate","multiparent","invalid-target","newer","older"],events
    print("BLOCK_DISCOVERY_SNAPSHOT_AUDIT PASS malformed, multiparent and newer reply before delayed older",flush=True)
    assert sum(e['op']=='get' and e.get('result')=='ok' for e in events)==1,events
    assert not any(e['op'] in ('delete','delete-tree','put','put-tree','mkdir','rename','unexpected-stateless') for e in events),events
    assert (fixture/'download/alpha.txt').read_bytes()==b'alpha'
    print(r.stderr.strip().splitlines()[-1])
