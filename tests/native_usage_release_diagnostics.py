#!/usr/bin/env python3
"""Ordinary release scanner: actual OS denial + isolated headroom fault.

Run only inside a fresh no-device PID/mount/network namespace with its
private writable meminfo file bind-mounted read-only over /proc/meminfo.
This injects the OS memory observation, not real system memory pressure.
All enumerated entries live on the private test namespace's tmpfs.
"""
import argparse
import json
import os
from pathlib import Path
import queue
import subprocess
import threading
import time

p=argparse.ArgumentParser()
p.add_argument('--exe',type=Path,required=True)
p.add_argument('--root',type=Path,required=True)
for kind in ('pid','mnt','net'):p.add_argument('--parent-'+kind,required=True)
a=p.parse_args()
root=a.root
assert root.is_absolute() and root.resolve()==root and root.is_dir()
for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
assert not any(Path(x).exists() for x in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
meminfo=root/'meminfo'
assert os.path.samefile(meminfo,'/proc/meminfo') and meminfo.read_text()==Path('/proc/meminfo').read_text()
assert os.geteuid()!=0
owned=Path('/tmp/myfm-owned-release-diagnostics');owned.mkdir(mode=0o700)
for i in range(260):
    path=owned/f'denied-{i:03}';path.mkdir(mode=0o700);path.chmod(0)
(owned/'known.txt').write_bytes(b'owned readable bytes')
later=owned/'later';later.mkdir(mode=0o700)
# Establish real OS EACCES, not a synthetic denial flag.
try:next((owned/'denied-000').iterdir())
except PermissionError as exc:assert exc.errno==13
else:raise AssertionError('Actual denied fixture is readable')
q=queue.Queue();states={};rows={};requests={};epochs={}
proc=subprocess.Popen([a.exe,'--core','usage-session'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
def reader():
    for line in proc.stdout:q.put(json.loads(line))
    q.put(None)
threading.Thread(target=reader,daemon=True).start()
def subscribe(view,request,path,force=False):
    requests[view]=request;states.pop(view,None)
    proc.stdin.write(json.dumps(dict(op='subscribe',version=1,id=view,request=request,path=str(path),cross_mounts=False,force=force))+'\n');proc.stdin.flush()
def wait(predicate,timeout=15):
    deadline=time.monotonic()+timeout
    while not predicate():
        e=q.get(timeout=max(.01,deadline-time.monotonic()));assert e is not None,proc.stderr.read()
        view=e['id']
        if requests.get(view)!=e['request']:continue
        kind=e['type']
        if kind=='begin':epochs[view]=e['epoch'];rows[view]={}
        elif epochs.get(view)==e['epoch']:
            if kind=='rows':
                for row in e['rows']:rows[view][row[0]]=row
            elif kind=='remove':rows[view].pop(e['node'],None)
            elif kind=='state':states[view]=e
        assert time.monotonic()<deadline,states.keys()
try:
    subscribe(1,1,owned)
    wait(lambda:states.get(1,{}).get('status') in ('complete','partial','error'))
    state=states[1];assert state['status']=='partial' and state['errors']==260 and 'os error 13' in state['message'],state
    known=next(row for row in rows[1].values() if row[1]=='known.txt')
    assert known[4]==len(b'owned readable bytes') and known[6]==0 and known[7]
    assert sum(row[6] for row in rows[1].values())==260
    print('NORMAL_USAGE_ACTUAL_PERMISSION_PARTIAL_PASS 260 real EACCES directories, readable sibling complete, exact errno 13',flush=True)
    # Keep the original subscribed scope, including the full permission
    # sample pool. Force a scan of a newly populated existing descendant.
    # The actual OS budget source is injected private data, never host RAM.
    for i in range(512):(later/f'entry-{i:04}-owned-test-name').touch()
    meminfo.write_text('MemTotal: 65536 kB\nMemAvailable: 0 kB\nMemFree: 0 kB\n')
    assert Path('/proc/meminfo').read_text()==meminfo.read_text()
    time.sleep(.4)
    subscribe(2,1,later,True)
    wait(lambda:states.get(2,{}).get('status') in ('complete','partial','error'))
    fault=states[2];assert fault['status']=='error' and 'available memory' in fault['message'],fault
    wait(lambda:states.get(1,{}).get('status')=='error')
    aggregate=states[1];assert aggregate['errors']>=261 and 'available memory' in aggregate['message'] and 'os error 13' in aggregate['message'],aggregate
    later_row=next(row for row in rows[1].values() if row[1]=='later')
    details=next(d['message'] for d in aggregate['diagnostics'] if d['node']==later_row[0])
    assert 'available memory' in details and '/later/' in details and later_row[6]>0,details
    print('NORMAL_USAGE_INJECTED_HEADROOM_AFTER_SATURATION_PASS exact pressure cause in parent and row, no false partial; injected private meminfo only',flush=True)
finally:
    proc.stdin.close()
    try:assert proc.wait(timeout=5)==0,proc.stderr.read()
    except subprocess.TimeoutExpired:proc.kill();proc.wait();raise
