#!/usr/bin/python3
"""Normal CLI entry + real local MIT stage, owned synthetic wire only.
Independent actual encrypted native helper/host qualification follows this test.
"""
import hashlib,json,os,pathlib,socket,stat,subprocess,sys
from pathlib import Path
binary=Path(sys.argv[1]);root=Path(sys.argv[2]);assert root==Path('/fixture') and not any(root.iterdir())
for name in ('home','config','data','cache','runtime','state','logs','destination','local'):(root/name).mkdir(mode=0o700)
env=dict(os.environ,HOME=str(root/'home'),XDG_CONFIG_HOME=str(root/'config'),XDG_DATA_HOME=str(root/'data'),XDG_CACHE_HOME=str(root/'cache'),XDG_RUNTIME_DIR=str(root/'runtime'),XDG_STATE_HOME=str(root/'state'),QT_QPA_PLATFORM='offscreen')
for k in ('DISPLAY','WAYLAND_DISPLAY','DBUS_SESSION_BUS_ADDRESS','DBUS_SYSTEM_BUS_ADDRESS','MYFM_PRIVATE_DND_ROOT'):env.pop(k,None)
number=0

def invoke(*args,mode='good',success=True):
 global number;number+=1;log=root/'logs'/f'{number}.jsonl'
 result=subprocess.run([binary,*map(str,args)],env={**env,'MYFM_OWNED_LINKED_CLI_MODE':mode,'MYFM_OWNED_LINKED_CLI_LOG':str(log)},capture_output=True,timeout=45)
 assert result.returncode==(0 if success else 1),(args,mode,result.returncode,result.stderr.decode(errors='replace'))
 calls=[json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
 return result,calls

def listing(path,**kwargs):
 result,calls=invoke('list',path,**kwargs);return json.loads(result.stdout),calls

def kinds(calls):return [c['kind'] for c in calls]
def requests(calls):return [c['operation'] for c in calls if c['kind']=='request']
def check_session(calls,count):
 seq=[c['request_id'] for c in calls if c['kind']=='request'];acks=[c['request_id'] for c in calls if c['kind']=='ack']
 assert kinds(calls).count('catalog')==1 and kinds(calls).count('open')==1 and kinds(calls).count('close')==1
 assert seq==acks==list(range(1,count+1)),(seq,acks)

def find(names,tag):return next(n for n in names if n.endswith(' ['+tag+']'))
# A previous same-user GUI listener may still implement the retired protocol.
# Typed CLI commands own a new helper locally and must never reach it.
scope=env['XDG_RUNTIME_DIR'].encode()+b'\0'+env['HOME'].encode();endpoint='myfm-%d-%s'%(os.getuid(),hashlib.sha256(scope).hexdigest()[:24])
with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as previous:
 previous.bind('\0'+endpoint);previous.listen();previous.settimeout(.1)
 peers,calls=listing('devices:/');assert len(peers)==3 and kinds(calls)==['catalog','close']
 try:previous.accept()
 except TimeoutError:pass
 else:raise AssertionError('Typed CLI forwarded to the existing listener')
peer=find(peers,'b'*64);other=find(peers,'d'*64);setup=find(peers,'e'*64)
assert peer!=other and peer.startswith('Same') and other.startswith('Same')
assert not (root/'data/myfm/linked-browse-operation.json').exists()
result,calls=invoke('list','devices:/'+setup,success=False);assert b'no reviewed folder' in result.stderr and kinds(calls)==['catalog','close']
# No bare display name can select a peer or export.
result,calls=invoke('list','devices:/Same',success=False);assert not calls
shares,calls=listing('devices:/'+peer);assert len(shares)==1 and kinds(calls)==['catalog','close']
other_shares,calls=listing('devices:/'+other);assert len(other_shares)==1 and other_shares!=shares and kinds(calls)==['catalog','close']
route='devices:/'+peer+'/'+shares[0];names,calls=listing(route);assert len(names)==70 and {'File.bin','Empty.bin','Nested'}<=set(names);check_session(calls,3)
assert [o['operation']['cursor'] for o in requests(calls)]==[None,'page-32','page-64']
state_path=root/'data/myfm/linked-browse-operation.json';state=json.loads(state_path.read_text());assert len(state['namespace'])==32 and state['sequence']=='1' and stat.S_IMODE(state_path.stat().st_mode)==0o600
nested,calls=listing(route+'/Nested');assert nested==['Nested.bin'];check_session(calls,4)
assert [o['operation']['directory'] for o in requests(calls)]==['root','root','root','dir']
renamed,calls=listing(route,mode='renamed');assert renamed==names;check_session(calls,3)
for mode in ('replace-peer','replace-root'):
 result,calls=invoke('list',route,mode=mode,success=False);assert kinds(calls)==['catalog','close'] and not result.stdout
result,calls=invoke('stat',route+'/File.bin');assert json.loads(result.stdout)=={'name':'File.bin','directory':False,'size':70001};check_session(calls,4)
assert requests(calls)[-1]=={'kind':'browse','operation':{'kind':'stat','item':'file'}}
result,calls=invoke('list',route,mode='bad-guard',success=False);assert 'ack' not in kinds(calls) and 'request' not in kinds(calls)
result,calls=invoke('list',route,mode='bad-page',success=False);assert 'ack' not in kinds(calls)
# Two files from one original reviewed root: catalog once, Open once and
# three pages total, not a rescan per source file. Each local stage is real.
dest=root/'destination';result,calls=invoke('copy',route+'/File.bin',route+'/Empty.bin',dest);check_session(calls,10)
assert [o['kind'] for o in requests(calls)]==['browse']*3+['open_copy','read_copy','finish_copy','close_copy','open_copy','finish_copy','close_copy']
data=bytes(i%251 for i in range(70001));assert (dest/'File.bin').read_bytes()==data and (dest/'Empty.bin').read_bytes()==b''
assert sorted(p.name for p in dest.iterdir())==['Empty.bin','File.bin']
# Original shared namespace retained; no reset/new random namespace per file.
finished=json.loads(state_path.read_text());assert finished['namespace']==state['namespace'] and int(finished['sequence'])>int(state['sequence'])
conflict=root/'conflict';conflict.mkdir();(conflict/'File.bin').write_bytes(b'foreign existing bytes')
result,calls=invoke('copy',route+'/File.bin',conflict,success=False);assert (conflict/'File.bin').read_bytes()==b'foreign existing bytes'
assert kinds(calls).count('open')==1 and all(o['kind']=='browse' for o in requests(calls)) and not list(conflict.glob('.myfm-linked-*'))
wrong=root/'wrong';wrong.mkdir();result,calls=invoke('copy',route+'/File.bin',wrong,mode='wrong-digest',success=False)
assert not (wrong/'File.bin').exists();pending=list(wrong.glob('.myfm-linked-*/journal.json'));assert len(pending)==1
j=json.loads(pending[0].read_text());assert j['version']==2 and j['phase']=='receiving' and j['durable_offset']==70001 and j['destination']['path']==str(wrong)
assert j['local_stage']['payload']['ino']==str((pending[0].parent/'payload.part').stat().st_ino)
assert calls[-1]['kind']=='request' and calls[-1]['operation']['kind']=='finish_copy'
lost=root/'lost';lost.mkdir();result,calls=invoke('copy',route+'/File.bin',lost,mode='lost-close-copy',success=False)
assert b'already committed' in result.stderr and (lost/'File.bin').read_bytes()==data
pending=list(lost.glob('.myfm-linked-*/journal.json'));assert len(pending)==1
j=json.loads(pending[0].read_text());assert j['phase']=='committed' and j['sha256']==hashlib.sha256(data).hexdigest() and j['local_stage']['payload']['ino']==str((lost/'File.bin').stat().st_ino)
assert calls[-1]['kind']=='request' and calls[-1]['operation']['kind']=='close_copy'
# No unsupported mutation dispatches old or typed remote traffic.
local=root/'local';(local/'owned.txt').write_text('ordinary local file')
for args in (('copy',local/'owned.txt',route),('move',route+'/File.bin',dest),('trash',route+'/File.bin'),('delete','--permanent',route+'/File.bin'),('restore',route+'/File.bin')):
 result,calls=invoke(*args,success=False);assert not calls
names,calls=listing(str(local));assert names==['owned.txt'] and not calls
locdest=root/'local-destination';locdest.mkdir();result,calls=invoke('copy',local/'owned.txt',locdest);assert (locdest/'owned.txt').read_text()=='ordinary local file' and not calls
print('MYFM_TYPED_CLI_PASS actual normal entry, stable original route, one retained session, paged list/stat, durable local copy, wrong digest/lost close retained debt, no legacy or old listener, local unchanged',flush=True)
