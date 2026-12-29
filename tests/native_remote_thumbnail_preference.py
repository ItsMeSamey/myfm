import argparse,json,os,pathlib,re,stat,sys,subprocess,time,shutil
sys.path.insert(0,'/source/tests')
from qa_bundle import install_gui
from native_myfm_dnd import Desktop,wait
from native_thumbnail_invalidation import pixels,classify
p=argparse.ArgumentParser()
for k in ('pid','mnt','net'):p.add_argument('--parent-'+k,required=True)
a=p.parse_args();root=pathlib.Path('/fixture')
assert root.is_dir() and not any(root.iterdir()) and root.stat().st_uid==os.getuid() and stat.S_IMODE(root.stat().st_mode)==0o700
for k in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+k)!=getattr(a,'parent_'+k)
assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
exe=install/'build/myfm';install_gui('/inputs/myfm',exe)
worker=install/'target/release/myfm-core';worker.write_text('#!/usr/bin/sh\n[ "$1" = --core ] || exit 92; shift\ncase "$1" in devices|mtp*) printf \'[]\\n\'; exit 0;; esac\nexec /inputs/core --core "$@"\n');worker.chmod(0o700)
(root/'version').write_text('1'*64)
d=Desktop(root,pathlib.Path('/inputs/mywm'),'/weston',a.parent_pid,a.parent_mnt,use_portal=False)
try:
 shared=root/'shared';shared.mkdir(mode=0o700)
 for n in ('config','data','cache','state'): (shared/n).mkdir(mode=0o700)
 def client(tag):
  base=root/tag;base.mkdir(mode=0o700);(base/'home').mkdir(mode=0o700);(base/'tmp').mkdir(mode=0o700)
  env=dict(d.env,MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',WAYLAND_DEBUG='client',THUMB_TAG=tag,HOME=str(base/'home'),TMPDIR=str(base/'tmp'))
  for k,n in (('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state')):env[k]=str(shared/n)
  return d.client(exe,'devices:/Phone/Docs',env,dict(ready=str(base/'points.json'),kind='blank',tag=tag))
 def audit():
  p=root/'requests.jsonl';return [json.loads(l) for l in p.read_text().splitlines()] if p.exists() else []
 def click(x,y):
  d.ipc('pointer',x=x,y=y);time.sleep(.08);d.ipc('button',code=272,pressed=True);time.sleep(.04);d.ipc('button',code=272,pressed=False);time.sleep(.12)
 def key(code):
  d.ipc('key',code=code,pressed=True);time.sleep(.03);d.ipc('key',code=code,pressed=False);time.sleep(.1)
 def capture(name):
  cap=d.ipc('screenshot')['capture_id'];src=pathlib.Path(wait(lambda:d.ipc('screenshot_result',capture_id=cap).get('path'),'screenshot',5));assert src.is_relative_to(root/'wm-home');shutil.copy2(src,root/(name+'.png'));src.unlink()
 a1=client('one');a2=client('two')
 def geometry(c):return d.windows()[c[1]]['rect']
 def focus(c):d.ipc('focus',id=c[1]);time.sleep(.2)
 menu_rect={}
 def menu(c):
  focus(c);x,y,w,h=geometry(c);tag=c[2].parent.name;log=root/(tag+'.log');start=log.stat().st_size
  click(x+w-15,y+15)
  def configured():
   match=re.search(r'xdg_popup#(\d+)\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',log.read_text(errors='replace')[start:])
   return tuple(map(int,match.groups()[1:])) if match else None
  px,py,pw,ph=wait(configured,'actual popup configure for '+tag,4)
  assert pw>100 and ph>30
  menu_rect[tag]=(x+px,y+py,pw,ph)
  return x+px+100,y+py+14
 def refresh(c):
  focus(c);x,y,w,h=geometry(c);click(x+137,y+18)
 def sample(c,name):
  capture(name);x,y,w,h=geometry(c);return classify(pixels(root/(name+'.png'),x+249,[y+101])[0][0][1])
 def listings(tag):return sum(e['tag']==tag and e['op']=='list' and e['id']=='docs' for e in [json.loads(l) for l in (root/'all-requests.jsonl').read_text().splitlines()])
 wait(lambda:set(e['tag'] for e in audit())=={'one','two'},'both remote image request starts',10)
 time.sleep(.3)
 assert sample(a1,'one-enabled')==sample(a2,'two-enabled')=='red'
 # Hold actual already-admitted worker on second process while first toggles.
 (root/'version').write_text('2'*64);(root/'hold-version').write_text('2'*64)
 refresh(a2)
 held=wait(lambda:next((e for e in audit() if e['tag']=='two' and e['version']=='2'*64),None),'active second-process new version',5)
 assert pathlib.Path('/proc',str(held['pid'])).exists()
 point=menu(a1);capture('one-checked-menu');checked_rect=menu_rect['one'];click(*point)
 cfg=shared/'config/ItsMeSamey/myfm.conf'
 wait(lambda:cfg.exists() and 'remoteThumbnails=false' in cfg.read_text(),'global preference disabled',5)
 wait(lambda:not pathlib.Path('/proc',str(held['pid'])).exists(),'other process actual canceled helper exit',4)
 assert sample(a1,'one-disabled')!='red' and sample(a2,'two-disabled')!='red'
 # Live menu state: compare checkbox pixels against other process, both unchecked.
 menu(a1);capture('one-disabled-menu');key(1)
 menu(a2);capture('two-disabled-menu');key(1)
 def checkbox(rect,name):
  x,y,w,h=rect;return [rgb for dx in range(7,18) for _,rgb in pixels(root/(name+'.png'),x+dx,list(range(y+8,y+19)))[0]]
 first=checkbox(menu_rect['one'],'one-disabled-menu');second=checkbox(menu_rect['two'],'two-disabled-menu')
 assert first==second and first!=checkbox(checked_rect,'one-checked-menu')
 # Physical toolbar Refresh cannot start thumbnails while disabled.
 (root/'version').write_text('3'*64);before=len(audit());old=listings('two');refresh(a2)
 wait(lambda:listings('two')>old,'real disabled refresh listing',5);time.sleep(.5);assert len(audit())==before,audit()
 # Switch first window to parent before re-enable; no speculative fetch on it.
 focus(a1);x,y,w,h=geometry(a1);click(x+98,y+18);time.sleep(.4)
 click(*menu(a2));wait(lambda:'remoteThumbnails=true' in cfg.read_text(),'global re-enable from second live menu',5)
 wait(lambda:any(e['tag']=='two' and e['version']=='3'*64 for e in audit()[before:]),'visible second image demand after enable',6)
 time.sleep(.5);assert len(audit())==before+1 and audit()[-1]['tag']=='two',audit()
 # Return first process to original folder; request only on visible demand.
 focus(a1);x,y,w,h=geometry(a1);click(x+19,y+18)
 wait(lambda:any(e['tag']=='one' and e['version']=='3'*64 for e in audit()[before:]),'first process visible returned folder demand',6)
 assert sample(a2,'two-reenabled')=='red';print('NATIVE_GLOBAL_THUMBNAILS_PASS',audit(),flush=True)
finally:
 (root/'release-thumbnail').touch(exist_ok=True)
 d.close()
