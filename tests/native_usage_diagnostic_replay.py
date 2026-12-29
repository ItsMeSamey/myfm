#!/usr/bin/env python3
"""Actual UsagePanel tooltip/summary from the scanner's injected-fault receipt.

The core unit test emits a real state event after saturating its error sample
pool. This private panel fixture replays that exact message/diagnostics via
UsageSession's native worker protocol, not a fabricated drive fault.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import time

p=argparse.ArgumentParser()
p.add_argument('--panel',type=Path,required=True)
p.add_argument('--receipt-log',type=Path,required=True)
p.add_argument('--root',type=Path,required=True)
for kind in ('pid','mnt','net'): p.add_argument('--parent-'+kind,required=True)
a=p.parse_args()
root=a.root
assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
for kind in ('pid','mnt','net'): assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
assert not any(Path(x).exists() for x in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
marker='USAGE_DIAGNOSTIC_UI_STATE '
receipt=next(json.loads(line.split(marker,1)[1]) for line in a.receipt_log.read_text().splitlines() if marker in line)
assert receipt['status']=='error' and receipt['errors']==259 and 'os error 13' in receipt['message'] and 'os error 2' in receipt['message']
fault=next(d for d in receipt['diagnostics'] if 'faulted-mount' in d['message'])
assert 'os error 5' in fault['message'] and 'available memory' in fault['message']
(root/'receipt.json').write_text(json.dumps(receipt))
worker=root/'owned-worker'
worker.write_text('''#!/usr/bin/python3
import json,sys,pathlib
receipt=json.loads(pathlib.Path(__file__).with_name('receipt.json').read_text())
fault=next(d for d in receipt['diagnostics'] if 'faulted-mount' in d['message'])
assert sys.argv[1:] in [['usage-session'],['--core','usage-session']]
for line in sys.stdin:
    cmd=json.loads(line)
    if cmd['op']!='subscribe': continue
    common=dict(id=cmd['id'],request=cmd['request'],epoch=1)
    print(json.dumps(dict(common,type='begin',version=1,path=cmd['path'],root_token='1',root_dev='1',root_ino='1')),flush=True)
    print(json.dumps(dict(common,type='rows',version=1,rows=[[fault['node'],'faulted-mount',True,4096,4096,1,2,True,True,False]])),flush=True)
    print(json.dumps(dict(receipt,**common)),flush=True)
''')
worker.chmod(0o700)
folder=root/'folder';folder.mkdir(mode=0o700)
env=dict(os.environ)
for key in ('DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','QT_STYLE_OVERRIDE','XAUTHORITY'):env.pop(key,None)
for key,name in [('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('XDG_RUNTIME_DIR','runtime'),('TMPDIR','tmp')]:
    path=root/name;path.mkdir(mode=0o700);env[key]=str(path)
env.update(QT_QPA_PLATFORM='offscreen',DBUS_SESSION_BUS_ADDRESS='unix:path='+str(root/'runtime/no-session'),DBUS_SYSTEM_BUS_ADDRESS='unix:path='+str(root/'runtime/no-system'))
obs=root/'panel.json'
with (root/'panel.log').open('wb') as log:
    proc=subprocess.Popen([a.panel,worker,folder,obs],env=env,stdout=log,stderr=log)
    try:
        deadline=time.monotonic()+10
        while time.monotonic()<deadline:
            assert proc.poll() is None,proc.returncode
            try: state=json.loads(obs.read_text())
            except (FileNotFoundError,json.JSONDecodeError):time.sleep(.05);continue
            if state['summary'].startswith('Error:') and state['rows']:
                assert '259 scan errors' in state['summary'] and 'os error 5' in state['tooltip'] and 'available memory' in state['tooltip'],state
                row=next(r for r in state['rows'] if r['name']=='faulted-mount')
                assert row['errors']=='2' and '≥' in row['size'] and 'os error 5' in row['tooltip'] and 'available memory' in row['tooltip'],row
                print('NATIVE_USAGE_DIAGNOSTIC_REPLAY_PASS actual Error header, exact EIO/cache cause in summary and row tooltip, known size lower bound',flush=True)
                break
            time.sleep(.05)
        else:raise AssertionError('No actual panel diagnostic state')
    finally:
        proc.terminate()
        try:proc.wait(timeout=3)
        except subprocess.TimeoutExpired:proc.kill();proc.wait()
