"""Actual Qt tabs with old transport A and same-endpoint transport B.
The intervening synthetic endpoint retires A by the ordinary session path.
"""
import json
import pathlib
import subprocess
import tempfile
from ui_mtp_rw_mock import ROOT, prepare

with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='mtp-route-session-') as directory:
    work=pathlib.Path(directory)/'run'
    _,audit,env=prepare(work,{'MYFM_MTP_NAV_FAIL_TEST':'other'})
    result=subprocess.run([work/'build/myfm','mtp:/99/1','--mtp-route-session-test'],
                          env=env,capture_output=True,text=True,timeout=45)
    marker='MTP_ROUTE_SESSION PASS stale tab and Back/Forward root, fresh same handles usable'
    assert result.returncode==0 and result.stderr.splitlines().count(marker)==1,(result.returncode,result.stderr)
    events=[json.loads(line) for line in audit.read_text().splitlines()]
    assert [e['endpoint'] for e in events if e['op']=='open']==['mtp:/99/1','mtp:/99/2','mtp:/99/1'],events
    mount='mtp:/99/1'; storage=mount+'/3'; owned=storage+'/4'
    # A traversal, B traversal, stale restoration and history only visit
    # root, then B fresh restoration/history issue exact nested requests.
    scans=[e['uri'] for e in events if e['op']=='scan']
    assert scans==[mount,storage,owned,'mtp:/99/2',mount,storage,owned,mount,mount,owned,storage,owned],scans
    assert not any(e['op'] in ('put','delete','rename','mkdir','get','pin','delete-tree','put-tree') for e in events),events
    print(marker)
