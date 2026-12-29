import argparse,json,os,pathlib,re,stat,sys,subprocess,time,shutil
sys.path.insert(0,'/source/tests')
from qa_bundle import install_gui
from native_myfm_dnd import Desktop,wait
from native_thumbnail_invalidation import pixels,classify
p=argparse.ArgumentParser()
for k in ('pid','mnt','net'):p.add_argument('--parent-'+k,required=True)
a=p.parse_args();root=pathlib.Path('/fixture');assert root.is_dir() and not any(root.iterdir()) and stat.S_IMODE(root.stat().st_mode)==0o700 and root.stat().st_uid==os.getuid()
for k in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+k)!=getattr(a,'parent_'+k)
assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
exe=install/'build/myfm';install_gui('/inputs/myfm',exe)
worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import os,sys,json,time
assert sys.argv[1]=="--core";args=sys.argv[2:]
if args in (['devices'],['mtp-detect']):print('[]');sys.exit(0)
if not args or args[0].startswith('mtp-') or args[0] in ('open','open-with','batch','rename-record'):sys.exit(92)
with open('/fixture/local.jsonl','a') as f:f.write(json.dumps({'args':args,'time':time.monotonic()})+'\\n')
os.execv('/inputs/core',['/inputs/core','--core',*args])
''');worker.chmod(0o700)
d=Desktop(root,pathlib.Path('/inputs/mywm'),'/weston',a.parent_pid,a.parent_mnt,use_portal=False)
try:
 base=root/'client';base.mkdir(mode=0o700);env=dict(d.env,MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',WAYLAND_DEBUG='client')
 for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
  path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
 (base/'home'/'owned-local.txt').write_text('local')
 c=d.client(exe,'devices:/Phone',env,dict(ready=str(base/'points.json'),kind='blank',tag='linked'))
 pid,ident,_=c;d.ipc('focus',id=ident);wait(lambda:re.search(r'wl_keyboard#\d+\.enter\(', (root/'linked.log').read_text(errors='replace')),'real keyboard focus',3)
 def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False);time.sleep(.015)
 def chord(mod,code):d.ipc('key',code=mod,pressed=True);key(code);d.ipc('key',code=mod,pressed=False);time.sleep(.05)
 keymap=dict(zip('qwertyuiopasdfghjklzxcvbnm',[16,17,18,19,20,21,22,23,24,25,30,31,32,33,34,35,36,37,38,44,45,46,47,48,49,50]))
 def location(s):
  chord(29,38)
  for char in s:
   if char==':':chord(42,39)
   elif char=='/':key(53)
   elif char.isupper():chord(42,keymap[char.lower()])
   else:key(keymap[char])
  key(28)
 def peer():return [json.loads(s) for s in (root/'peer.jsonl').read_text().splitlines()]
 def local():return [json.loads(s) for s in (root/'local.jsonl').read_text().splitlines()] if (root/'local.jsonl').exists() else []
 def click(x,y):d.ipc('pointer',x=x,y=y);time.sleep(.06);d.ipc('button',code=272,pressed=True);time.sleep(.03);d.ipc('button',code=272,pressed=False);time.sleep(.1)
 def sample():
  capture=d.ipc('screenshot')['capture_id'];path=pathlib.Path(wait(lambda:d.ipc('screenshot_result',capture_id=capture).get('path'),'private screenshot',4));assert path.is_relative_to(root/'wm-home')
  x,y,w,h=d.windows()[ident]['rect'];rgb=pixels(path,x+249,[y+101])[0][0][1];path.unlink();return classify(rgb)
 location('devices:/Phone/Slow')
 held=wait(lambda:next((e for e in peer() if e['op']=='list' and e['id']=='slow'),None),'real slow list helper',4)
 assert pathlib.Path('/proc',str(held['pid'])).exists()
 x,y,w,h=d.windows()[ident]['rect'];click(x+60,y+73)
 local_done=wait(lambda:next((r for r in local() if r['args']==['scan',str(base/'home')]),None),'real local home scan during stale read',4)
 location('devices:/Phone/Fast')
 fast=wait(lambda:next((r for r in peer() if r['op']=='list' and r['id']=='fast'),None),'fresh route list',4)
 wait(lambda:sample()=='green','real current fast image visible',5)
 alive=pathlib.Path('/proc',str(held['pid'])).exists()
 print('ACTUAL_ROUTE',{'held_pid':held['pid'],'stale_alive_after_new_route':alive,'local_ms':round((local_done['time']-held['time'])*1000),'fresh_ms':round((fast['time']-held['time'])*1000)},flush=True)
 assert not alive,'obsolete read-only helper still alive after current route visible'
 # Three more physical rapid reentries while the original folder read is
 # pending: each new route retires only the exact preceding helper.
 held_pids=[]
 for n in range(3):
  old=sum(r['op']=='list' and r['id']=='slow' for r in peer());location('devices:/Phone/Slow')
  newest=wait(lambda:([r for r in peer() if r['op']=='list' and r['id']=='slow']+ [None])[old],'actual pending slow reentry',4)
  assert pathlib.Path('/proc',str(newest['pid'])).exists();held_pids.append(newest['pid'])
  if len(held_pids)>1:wait(lambda:not pathlib.Path('/proc',str(held_pids[-2])).exists(),'preceding reentry helper retired',3)
 location('devices:/Phone/Fast')
 wait(lambda:all(not pathlib.Path('/proc',str(p)).exists() for p in held_pids),'all rapid stale helpers retire',4)
 wait(lambda:sample()=='green','latest fast pixels after rapid reentry',5)
 assert not any(r['op']=='thumbnail' and str(r['id']).startswith('a') for r in peer())
 old=sum(r['op']=='list' and r['id']=='slow' for r in peer());location('devices:/Phone/Slow')
 closing=wait(lambda:([r for r in peer() if r['op']=='list' and r['id']=='slow']+[None])[old],'closing original slow helper',4)
 chord(29,16) # genuine Ctrl+Q, current window close while read only
 wait(lambda:pid.poll() is not None,'window close while linked read pending',4)
 wait(lambda:not pathlib.Path('/proc',str(closing['pid'])).exists(),'closing original helper retired',3)
 assert pid.returncode==0
 print('LINKED_READ_RETIRE_PASS rapid helper identities',held_pids,'close',closing['pid'],flush=True)
finally:
 (root/'release-slow').touch(exist_ok=True);d.close()
