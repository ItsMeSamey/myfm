"""Abrupt fake transport closure during download must not start duplicate workers."""
import json,pathlib,subprocess,tempfile
from ui_mtp_rw_mock import ROOT,prepare
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='mtp-failed-nav-') as directory:
    for mode in ('same','other'):
        work=pathlib.Path(directory)/mode
        fixture,audit,env=prepare(work,{'MYFM_MTP_NAV_FAIL_TEST':mode})
        r=subprocess.run([work/'build/myfm','mtp:/99/1','--mtp-fail-nav-ui-test'],env=env,
                         capture_output=True,text=True,timeout=30)
        assert r.returncode==0 and 'MTP_FAILED_NAV PASS' in r.stderr,(mode,r.returncode,r.stderr)
        events=[json.loads(line) for line in audit.read_text().splitlines()]
        opens=[e['endpoint'] for e in events if e['op']=='open']
        assert opens==['mtp:/99/1','mtp:/99/1' if mode=='same' else 'mtp:/99/2'],events
        assert sum(e['op']=='get' and e.get('result')=='transport-lost' for e in events)==1,events
        assert not any(e['op'] in ('delete','put','put-tree','delete-tree','rename','mkdir','unexpected-stateless') for e in events),events
        assert not (fixture/'download/alpha.txt').exists()
        print(r.stderr.strip().splitlines()[-1])
