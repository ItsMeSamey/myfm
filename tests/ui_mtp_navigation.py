"""Synthetic delayed MTP listing and transfer, actual Qt tab navigation."""
import json, pathlib, subprocess, tempfile
from ui_mtp_rw_mock import ROOT, prepare
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='mtp-nav-ui-') as directory:
    work=pathlib.Path(directory)/'run'
    fixture,audit,env=prepare(work,{'MYFM_MTP_NAV_TEST':'1'})
    r=subprocess.run([work/'build/myfm','mtp:/99/1','--mtp-nav-ui-test'],env=env,capture_output=True,text=True,timeout=45)
    assert r.returncode==0 and 'MTP_NAV PASS' in r.stderr,(r.returncode,r.stderr)
    events=[json.loads(line) for line in audit.read_text().splitlines()]
    assert [e['label'] for e in events if e['op']=='hotplug-probe']==['Before synthetic hotplug','After synthetic hotplug'],events
    assert sum(e['op']=='get' and e.get('result')=='ok' for e in events)==1,events
    assert not any(e['op'] in ('delete','delete-tree','put','put-tree','mkdir','rename','unexpected-stateless') for e in events),events
    assert (fixture/'download/alpha.txt').read_bytes()==b'alpha'
    print(r.stderr.strip().splitlines()[-1])
