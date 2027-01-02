"""Native context-menu regression on the existing isolated MyWM Desktop harness.

The package GUI is real. Its existing private geometry hook only identifies
viewport coordinates; every menu invocation/dismissal and navigation uses real
Wayland pointer/key events. No real device, host bus, user files or picker.
"""
from qa_bundle import install_gui
import argparse,json,os,pathlib,re,shlex,stat,subprocess,time,urllib.parse,zipfile
from native_myfm_dnd import Desktop,wait,WORKER



def usage_wire_order(wire,role):
 # The old Escape helper only waited for a destroy after its log snapshot.
 # It could pass even when the exact popup died before the delivered release
 # or Escape. Require actual same-role grab serial and delivered input order.
 press=re.search(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, 1\)',wire)
 release=re.search(r'wl_pointer[#@]\d+\.button\([^,]+, [^,]+, 273, 0\)',wire)
 escape=re.search(r'wl_keyboard[#@]\d+\.key\([^,]+, [^,]+, 1, 1\)',wire)
 destroy=re.search(r'xdg_popup[#@]'+re.escape(role)+r'\.destroy\(',wire)
 if not all((press,release,escape,destroy)):return False
 grab=re.search(r'xdg_popup[#@]'+re.escape(role)+r'\.grab\([^,]+, '+press.group(1)+r'\)',wire)
 return bool(grab and press.start()<grab.start()<destroy.start() and press.start()<release.start()<escape.start()<destroy.start())


def run(a):
 root=a.root;assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
 assert stat.S_IMODE(root.stat().st_mode)==0o700 and root.stat().st_uid==os.getuid()
 for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
 assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
 assert all(p.is_absolute() and p.is_file() for p in (a.gui,a.core,a.wm))
 install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
 exe=install/'build/myfm';install_gui(a.gui,exe)
 worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import json,os,runpy,sys
assert sys.argv[1]=="--core";args=sys.argv[2:]
if args==['devices']:print('[]');sys.exit(0)
if os.environ.get('MYFM_MENU_MTP')=='1' and args and args[0].startswith('mtp-'):
    runpy.run_path(os.environ['MYFM_MENU_WORKER'],run_name='__main__');sys.exit(0)
if args==['mtp-detect']:print('[]');sys.exit(0)
if not args or args[0].startswith('mtp-') or args[0] in ('open','open-with','batch','privileged-unlink','new-file','mkdir','rename-record'):sys.exit(92)
with open(os.environ['MYFM_MENU_LOCAL_AUDIT'],'a') as f:f.write(json.dumps(args)+'\\n')
if args==['usage-session']:
    import subprocess,threading,pathlib,time
    peer=subprocess.Popen([os.environ['MYFM_MTP_RW_REAL_CORE'],'--core',*args],stdin=subprocess.PIPE,stdout=subprocess.PIPE)
    def pump(source,sink,audit):
        try:
            with open(audit,'ab',buffering=0) as f:
                for line in source:
                    f.write(line)
                    if audit==os.environ['MYFM_MENU_USAGE_EVENTS']:
                        gate=pathlib.Path(os.environ['MYFM_MENU_USAGE_GATE']);event=json.loads(line)
                        if event.get('type')=='begin' and gate.is_file() and gate.read_text().strip()==str(event.get('request')):
                            request=str(event['request']);held=gate.with_name('usage-held-'+request);held.touch()
                            released=gate.with_name('usage-release-'+request);deadline=time.monotonic()+10
                            while not released.exists():
                                if time.monotonic()>deadline:raise RuntimeError('private usage gate expired')
                                time.sleep(.01)
                    sink.write(line);sink.flush()
        except (BrokenPipeError,OSError):pass
        finally:
            if sink==peer.stdin:sink.close()
    threading.Thread(target=pump,args=(sys.stdin.buffer,peer.stdin,os.environ['MYFM_MENU_USAGE_COMMANDS']),daemon=True).start()
    pump(peer.stdout,sys.stdout.buffer,os.environ['MYFM_MENU_USAGE_EVENTS']);sys.exit(peer.wait())
os.execv(os.environ['MYFM_MTP_RW_REAL_CORE'],[os.environ['MYFM_MTP_RW_REAL_CORE'],'--core',*args])
''');worker.chmod(0o700)
 d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
 def client(tag,route,names=(),mtp=False,trash=False,usage_observe=False,sidebar=False):
  base=root/tag;base.mkdir(mode=0o700);env=dict(d.env,WAYLAND_DEBUG='client',QT_QPA_PLATFORMTHEME='xdgdesktopportal',GDK_BACKEND='wayland',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_MENU_MTP='1' if mtp else '0',MYFM_MENU_WORKER=str(WORKER),MYFM_MTP_RW_REAL_CORE=str(a.core),MYFM_MTP_RW_TEST_DIR=str(base),MYFM_MTP_RW_AUDIT=str(base/'mtp-audit.jsonl'),MYFM_MTP_READONLY_EMPTY='1',MYFM_MENU_LOCAL_AUDIT=str(base/'local-audit.jsonl'),MYFM_MENU_USAGE_COMMANDS=str(base/'usage-commands.jsonl'),MYFM_MENU_USAGE_EVENTS=str(base/'usage-events.jsonl'),MYFM_MENU_USAGE_GATE=str(base/'usage-gate'))
  env['QT_SCALE_FACTOR']=str(a.client_scale)
  for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
   path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
  if trash:
   folder=base/'data/Trash/files/empty';folder.mkdir(parents=True);info=base/'data/Trash/info';info.mkdir();origin=base/'original/empty';(info/'empty.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(origin))+'\nDeletionDate=2026-12-24T00:00:00\n')
  plan=dict(ready=str(base/'points.json'),kind='folder' if tag in ('reentry-second-folder','reentry-inside-menu') or usage_observe else 'blank',label='other' if tag=='reentry-inside-menu' else 'folder',tag=tag,names=list(names))
  if sidebar:plan.update(kind='sidebar',destination=env['HOME'])
  if usage_observe:plan.update(usageObservation=str(base/'usage-observation.json'),usageNames=['target.txt','keep.txt','folder'])
  c=d.client(exe,str(route),env,plan)
  if a.client_scale==2:
   def actual_scale():
    dims=json.loads(c[2].read_text());window=d.windows().get(c[1])
    if not window:return None
    w,h=window['rect'][2:];wire=log(tag)
    # Qt Wayland fractional-scale/viewporter path can keep wl_buffer
    # scale=1. The actual doubled application logical size must match the
    # compositor configure, viewport destination and committed buffer.
    if w!=dims['width']*2 or h!=dims['height']*2:return None
    if not re.search(r'xdg_toplevel[#@]\d+\.configure\('+str(w)+r', '+str(h)+r',',wire):return None
    if not re.search(r'wp_viewport[#@]\d+\.set_destination\('+str(w)+r', '+str(h)+r'\)',wire):return None
    if not re.search(r'create_buffer\(new id wl_buffer[#@]\d+, [^,]+, '+str(w)+r', '+str(h)+r',',wire):return None
    return (dims['width'],dims['height'],w,h)
   print('NATIVE_ACTUAL_2X',tag,wait(actual_scale,'actual doubled Qt logical and Wayland destination/buffer geometry',4),flush=True)
  return c
 def log(tag):return (root/(tag+'.log')).read_text(errors='replace')
 def projection(rect,logical,point):
  # Derive exact compositor-to-Qt coordinate relation from actual
  # observed undecorated window bounds, never assume physical == logical.
  if not rect or not logical.get('width') or not logical.get('height'):return None
  w,h=rect[2:];lw,lh=logical['width'],logical['height']
  factor=next((n for n in (1,a.client_scale) if w==lw*n and h==lh*n),None)
  if factor is None:return None
  px,py=point
  assert 0<=px<lw and 0<=py<lh,(rect,logical,point)
  return rect[0]+px*factor,rect[1]+py*factor
 def geometry(client,point):
  proc,ident,ready=client
  def aligned():
   assert proc.poll() is None,(proc.returncode,ready)
   w=d.windows().get(ident)
   if not w or not ready.exists():return None
   p=json.loads(ready.read_text());pos=p.get(point)
   return projection(w['rect'],p,pos) if pos else None
  return wait(aligned,'actual matching compositor/client scaled geometry '+ready.name)

 def button(code,pressed):d.ipc('button',code=code,pressed=pressed)
 def click(code=273):button(code,True);time.sleep(.045);button(code,False);time.sleep(.07)
 def move(point):d.ipc('pointer',x=point[0],y=point[1]);time.sleep(.04)
 def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False)
 def popup(tag,start,label):
  def mapped():
   wire=log(tag)[start:]
   role=re.search(r'xdg_popup[#@](\d+)\.configure\(',wire)
   if not role:return None
   surface=re.search(r'xdg_surface[#@](\d+)\.get_popup\(new id xdg_popup[#@]'+role.group(1)+r',',wire)
   if not surface:return None
   raw=re.search(r'get_xdg_surface\(new id xdg_surface[#@]'+surface.group(1)+r', wl_surface[#@](\d+)\)',wire)
   if not raw:return None
   tail=wire[role.end():];obj=raw.group(1)
   return role.group(1) if re.search(r'wl_surface[#@]'+obj+r'\.attach\(wl_buffer[#@]\d+',tail) and re.search(r'wl_surface[#@]'+obj+r'\.commit\(',tail) else None
  try:result=wait(mapped,tag+' '+label,3)
  except Exception:
   print('CONTEXT_NATIVE_FAILURE',tag,label,log(tag)[start:][-9000:],flush=True);raise
  print('CONTEXT_NATIVE_MAPPED',tag,label,result,flush=True);return result
 def open_at(tag,point,label,stationary=False):
  if not stationary:move(point)
  start=len(log(tag));click();return popup(tag,start,label)
 def destroyed(tag,start,role):return re.search(r'xdg_popup[#@]'+role+r'\.destroy\(',log(tag)[start:])
 def escape(tag,role):
  start=len(log(tag));key(1);wait(lambda:destroyed(tag,start,role),'Escape removes actual popup',3);time.sleep(.08)
 def repeat_blank(tag,point):
  for n in range(3):escape(tag,open_at(tag,point,'blank-'+str(n),stationary=n>0))
 def repeat_usage_blank(tag,point):
  for n in range(3):
   start=len(log(tag));role=open_at(tag,point,'blank-'+str(n),stationary=n>0)
   # A prior spontaneous destroy must never count as an Escape outcome.
   assert not destroyed(tag,start,role),('Usage popup retired before Escape',role,log(tag)[start:])
   escape(tag,role)
   wire=log(tag)[start:]
   assert usage_wire_order(wire,role),('Usage popup release/Escape/destroy out of order',role,wire)
   print('NATIVE_USAGE_ORDERED_RELEASE_ESCAPE_DESTROY',n,role,flush=True)
 try:
  if 'jitter' in a.cases:
   # Actual native popup chrome overlaps the original source by a few
   # logical pixels. A repeat must either re-enter on the same original
   # target with the new real serial or leave the actual action popup
   # intact; never destroy without replacement on the same owner.
   for target_kind in ('folder','blank'):
    tag='jitter-'+target_kind;route=root/(tag+'-route');route.mkdir()
    if target_kind=='folder':(route/'folder').mkdir();(route/'other').mkdir()
    c=client(tag,route,['folder'] if target_kind=='folder' else [])
    d.ipc('focus',id=c[1]);point=geometry(c,'source' if target_kind=='folder' else 'target')
    if target_kind=='folder':
     move(geometry(c,'target'));click(272) # physical clear of initial geometry setup selection
    # Move away from the constrained bottom-right edge for a real blank.
    if target_kind=='blank':point=(point[0]-200*a.client_scale,point[1]-200*a.client_scale)
    def close_chain(role):
     start=len(log(tag))
     for _ in range(3):
      key(1);time.sleep(.12)
      if destroyed(tag,start,role):return
     raise AssertionError(('Escape could not remove actual popup chain',role,log(tag)[start:]))
    for dx,dy in ((1,0),(-1,0),(0,1),(0,-1),(3,0),(0,3),(-3,0),(0,-3),(2,2),(-2,-2),(5,5),(10,10)):
     role=open_at(tag,point,'original jitter '+str((dx,dy)));start=len(log(tag));move((point[0]+dx*a.client_scale,point[1]+dy*a.client_scale));click();time.sleep(.15)
     old=bool(destroyed(tag,start,role));wire=log(tag)[start:]
     new=re.search(r'get_popup\(new id xdg_popup[#@](\d+)',wire)
     print('JITTER_RESULT',target_kind,dx,dy,'old_destroyed',old,'new_popup',bool(new),flush=True)
     assert not old or new,('same-target secondary destroyed context without replacement',target_kind,dx,dy,wire)
     if old:
      fresh=popup(tag,start,'same-target jitter replacement')
      press=re.search(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, 1\)',wire)
      assert press and re.search(r'xdg_popup[#@]'+fresh+r'\.grab\([^,]+, '+press.group(1)+r'\)',wire),wire
      role=fresh
     close_chain(role)
    # Leave one popup chain active across twelve successive physical
    # presses instead of resetting Qt state with Escape each time.
    role=open_at(tag,point,'continuous chain start')
    for n in range(12):
     start=len(log(tag));move((point[0]+(n%2)*a.client_scale,point[1]));click();time.sleep(.12)
     wire=log(tag)[start:];old=bool(destroyed(tag,start,role));new=re.search(r'get_popup\(new id xdg_popup[#@](\d+)',wire)
     assert not old or new,('same-target chain lost context',n,wire)
     if old:
      role=popup(tag,start,'continuous chain '+str(n));wire=log(tag)[start:]
      press=re.search(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, 1\)',wire)
      assert press and re.search(r'xdg_popup[#@]'+role+r'\.grab\([^,]+, '+press.group(1)+r'\)',wire),wire
     else:print('CONTEXT_NATIVE_RETAINED',tag,'continuous chain',n,role,flush=True)
    close_chain(role)
    audit=root/tag/'local-audit.jsonl';events=[json.loads(line) for line in audit.read_text().splitlines()]
    assert not any(e[0]=='folder-color' or (e[0]=='scan' and e[1]!=str(route)) for e in events),events
    d.stop(c)
  if 'first-stalled-client' in a.cases:
   import signal
   tag='first-stalled-client';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir()
   c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');move(point)
   start=len(log(tag));os.kill(c[0].pid,signal.SIGSTOP)
   try:
    click();time.sleep(.15)
   finally:os.kill(c[0].pid,signal.SIGCONT)
   role=popup(tag,start,'real first press/release queued during delayed Qt dispatch');escape(tag,role)
   escape(tag,open_at(tag,point,'second ordinary folder'));d.stop(c)
  if 'outside-stalled-client' in a.cases:
   import signal
   tag='outside-stalled-client';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'other').mkdir()
   c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');blank=geometry(c,'target')
   role=open_at(tag,point,'initial genuine folder');move(blank)
   # Only this disposable, namespace-isolated fixture process is held.
   # The compositor still receives genuine second physical press and
   # release. Simulate delayed Qt event processing without touching host.
   start=len(log(tag));os.kill(c[0].pid,signal.SIGSTOP)
   try:
    click();time.sleep(.15)
   finally:os.kill(c[0].pid,signal.SIGCONT)
   wait(lambda:destroyed(tag,start,role),'old popup retired after held fixture client resumes',3)
   second=popup(tag,start,'same-client real outside while prior Qt popup close pending')
   def balanced():
    wire=log(tag)[start:];old=re.search(r'xdg_popup[#@]'+role+r'\.destroy\(',wire)
    presses=list(re.finditer(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, 1\)',wire))
    releases=list(re.finditer(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, 0\)',wire))
    if not releases:return None
    assert old and len(presses)==len(releases)==1 and old.start()<presses[0].start()<releases[0].start(),wire
    assert re.search(r'xdg_popup[#@]'+second+r'\.grab\([^,]+, '+presses[0].group(1)+r'\)',wire),wire
    return presses[0].group(1),releases[0].group(1)
   print('OUTSIDE_STALLED_NATIVE_BALANCED',wait(balanced,'exact old popup retired before genuine second down/up and new grab',3),flush=True)
   escape(tag,second);escape(tag,open_at(tag,point,'third ordinary folder'));d.stop(c)
  if 'prolonged' in a.cases:
   tag='prolonged';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'file.txt').write_text('owned')
   c=client(tag,route,['folder','file.txt']);d.ipc('focus',id=c[1]);point=geometry(c,'source');blank=geometry(c,'target')
   # Open, dismiss via genuinely different routes, then repeat at the
   # unmodified original point. All close evidence is from the wire.
   for i in range(12):
    hit=point if i%2==0 else blank;outside=blank if i%2==0 else point
    start=len(log(tag));role=open_at(tag,hit,'long sequence '+str(i))
    if i%3==0:escape(tag,role)
    elif i%3==1:
     start=len(log(tag));move(outside);click(272);wait(lambda:destroyed(tag,start,role),'outside primary closes actual popup',3)
    else:
     start=len(log(tag));move(outside);click();wait(lambda:destroyed(tag,start,role),'outside secondary retires actual popup',3)
     replacement=popup(tag,start,'fresh outside secondary');escape(tag,replacement)
   audit=root/tag/'local-audit.jsonl';events=[json.loads(line) for line in audit.read_text().splitlines()]
   assert not any(e[0]=='folder-color' or (e[0]=='scan' and e[1]!=str(route)) for e in events),events
   d.stop(c)
  if 'right-action' in a.cases:
   tag='right-action';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'other').mkdir()
   c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');start=len(log(tag));role=open_at(tag,point,'original folder')
   wire=log(tag)[start:];cfg=re.findall(r'xdg_popup[#@]'+role+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire);assert cfg,wire
   px,py,pw,ph=map(int,cfg[-1]);rx,ry,_,_=d.windows()[c[1]]['rect'];action_point=(rx+px+pw//2,ry+py+12)
   start=len(log(tag));move(action_point);time.sleep(.12);click(273);time.sleep(.5)
   audit=root/tag/'local-audit.jsonl';events=[json.loads(line) for line in audit.read_text().splitlines()];print('RIGHT_ACTION_AUDIT',events,flush=True)
   assert not any(e[:2]==['scan',str(route/'folder')] for e in events),('right click on real open-in-new-tab action navigated',events)
   assert not destroyed(tag,start,role),'secondary click on action dismissed current context';escape(tag,role)
   blank=geometry(c,'target');escape(tag,open_at(tag,blank,'post secondary blank'));start=len(log(tag));role=open_at(tag,point,'post secondary folder');wire=log(tag)[start:];cfg=re.findall(r'xdg_popup[#@]'+role+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire);assert cfg
   px,py,pw,ph=map(int,cfg[-1]);rx,ry,_,_=d.windows()[c[1]]['rect'];move((rx+px+pw//2,ry+py+12));click(272)
   wait(lambda:any(json.loads(line)[:2]==['scan',str(route/'folder')] for line in audit.read_text().splitlines()),'ordinary primary menu action opens exact folder tab',5);d.stop(c)
  if 'right-edge-repeat' in a.cases:
   tag='right-edge-repeat';route=root/(tag+'-route');route.mkdir();c=client(tag,route);d.ipc('focus',id=c[1]);x,y=geometry(c,'target');point=(x-100,y-100);original=open_at(tag,point,'blank constrained');start=len(log(tag));click();time.sleep(.4);wire=log(tag)[start:]
   assert destroyed(tag,start,original),'first blank popup not retired';role=popup(tag,start,'second constrained blank');escape(tag,role);d.stop(c)
  if 'right-submenu' in a.cases:
   tag='right-submenu';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');start=len(log(tag));role=open_at(tag,point,'folder root menu');wire=log(tag)[start:];cfg=re.findall(r'xdg_popup[#@]'+role+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire);assert cfg
   px,py,pw,ph=map(int,cfg[-1]);start=len(log(tag))
   for _ in range(8):key(108)
   key(106);child=popup(tag,start,'Folder Color submenu after real keyboard');wire=log(tag)[start:];cfg=re.findall(r'xdg_popup[#@]'+child+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire);assert cfg,wire
   cx,cy,cw,ch=map(int,cfg[-1]);rx,ry,_,_=d.windows()[c[1]]['rect'];start=len(log(tag));move((rx+px+cx+cw//2,ry+py+cy+12));time.sleep(.12);click(273);time.sleep(.4)
   events=[json.loads(line) for line in (root/tag/'local-audit.jsonl').read_text().splitlines()];print('RIGHT_SUBMENU_AUDIT',events,flush=True)
   assert not any(e[0]=='folder-color' for e in events),('right click on real Folder Color action executed',events)
   assert not destroyed(tag,start,role) and not destroyed(tag,start,child),'secondary click dismissed existing submenu';start=len(log(tag));click(272)
   audit=root/tag/'local-audit.jsonl';wait(lambda:any(json.loads(line)==['folder-color',str(route/'folder'),'folder'] for line in audit.read_text().splitlines()),'ordinary primary submenu action executes exact chosen row',5)
   wait(lambda:destroyed(tag,start,role) and destroyed(tag,start,child),'primary submenu action retires full popup chain',3)
   assert sum(json.loads(line)[0]=='folder-color' for line in audit.read_text().splitlines())==1
   escape(tag,open_at(tag,point,'post submenu secondary'));d.stop(c)
  if 'held-right-release' in a.cases:
   tag='held-right-release';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');move(point);start=len(log(tag));button(273,True)
   try:
    role=popup(tag,start,'folder popup while right held');wire=log(tag)[start:];cfg=re.findall(r'xdg_popup[#@]'+role+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire);assert cfg
    px,py,pw,ph=map(int,cfg[-1]);rx,ry,_,_=d.windows()[c[1]]['rect'];move((rx+px+pw//2,ry+py+12));time.sleep(.12)
   finally:button(273,False)
   time.sleep(.4);events=[json.loads(line) for line in (root/tag/'local-audit.jsonl').read_text().splitlines()];print('HELD_RIGHT_AUDIT',events,flush=True)
   assert not any(e[:2]==['scan',str(route/'folder')] for e in events),('opening right-release executed action',events)
   assert not destroyed(tag,start,role),'opening right release dismissed current context';escape(tag,role)
   escape(tag,open_at(tag,point,'new context after held release'));d.stop(c)
  if 'fast-right' in a.cases:
   tag='fast-right';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');blank=geometry(c,'target')
   for pos in (point,point,blank,blank,point):
    move(pos);start=len(log(tag));button(273,True);button(273,False);role=popup(tag,start,'immediate physical right pair');time.sleep(.08);assert not destroyed(tag,start,role),'right pair unexpectedly closes menu';escape(tag,role)
   d.stop(c)
  if 'keyboard-action' in a.cases:
   tag='keyboard-action';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');role=open_at(tag,point,'keyboard control menu');start=len(log(tag));key(108);key(28)
   audit=root/tag/'local-audit.jsonl';wait(lambda:any(json.loads(line)[:2]==['scan',str(route/'folder')] for line in audit.read_text().splitlines()),'ordinary keyboard menu action opens exact folder tab',5);wait(lambda:destroyed(tag,start,role),'activated popup retired',3);d.stop(c)
  if 'mixed-left-release' in a.cases:
   tag='mixed-left-release';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');move(point);start=len(log(tag));button(272,True)
   try:
    click(273);role=popup(tag,start,'right context with earlier left held');wire=log(tag)[start:];cfg=re.findall(r'xdg_popup[#@]'+role+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire);assert cfg
    px,py,pw,ph=map(int,cfg[-1]);rx,ry,_,_=d.windows()[c[1]]['rect'];move((rx+px+pw//2,ry+py+12));time.sleep(.12)
   finally:button(272,False)
   time.sleep(.4);events=[json.loads(line) for line in (root/tag/'local-audit.jsonl').read_text().splitlines()];print('MIXED_LEFT_AUDIT',events,flush=True)
   assert not any(e[:2]==['scan',str(route/'folder')] for e in events),('left-up from before popup activated unexpectedly',events)
   assert not destroyed(tag,start,role),'earlier unadmitted left release dismissed popup';escape(tag,role)
   start=len(log(tag));role=open_at(tag,point,'new context after mixed click');wire=log(tag)[start:];cfg=re.findall(r'xdg_popup[#@]'+role+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire);assert cfg
   px,py,pw,ph=map(int,cfg[-1]);rx,ry,_,_=d.windows()[c[1]]['rect'];move((rx+px+pw//2,ry+py+12));click(272);audit=root/tag/'local-audit.jsonl'
   wait(lambda:any(json.loads(line)[:2]==['scan',str(route/'folder')] for line in audit.read_text().splitlines()),'fresh actual primary menu gesture after mixed release',5);d.stop(c)
  if 'after-band' in a.cases:
   tag='after-band';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'file.txt').write_text('owned');c=client(tag,route,['folder']);d.ipc('focus',id=c[1]);point=geometry(c,'source');blank=geometry(c,'target')
   move(blank);button(272,True)
   try:
    for i in range(1,8):move((blank[0]+(point[0]-blank[0])*i//7,blank[1]+(point[1]-blank[1])*i//7))
   finally:button(272,False)
   escape(tag,open_at(tag,point,'folder context after physical selection band'));escape(tag,open_at(tag,blank,'blank context after physical selection band'));d.stop(c)
  if 'ime-repro' in a.cases or 'ime-fixed' in a.cases:
   assert os.environ.get('MYFM_PRIVATE_IME')=='1'
   hidden=[]
   for n in range(3):
    d.ipc('workspace',bank='normal',slot=n+2);route=root/f'ime-hidden-{n}-route';route.mkdir();hidden.append(client(f'ime-hidden-{n}',route))
   d.ipc('workspace',bank='normal',slot=1);tag='ime-repro';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'other').mkdir();(route/'file.txt').write_text('owned')
   c=client(tag,route,['folder']);out=d.ipc('outputs')[0];wait(lambda:ws if (ws:=d.windows()) and c[1] in ws and ws[c[1]]['rect']==out['rect'] else None,'actual full tile',5);d.ipc('focus',id=c[1]);point=geometry(c,'source');edge=geometry(c,'target');blank=(edge[0]-240,edge[1]-240);move(point)
   def ime_active():
    wire=(root/'provider.log').read_text(errors='replace');activation=list(re.finditer(r'zwp_input_method_v2#\d+\.(activate|deactivate)\(',wire));return bool(activation and activation[-1].group(1)=='activate' and re.search(r'zwp_input_method_v2#\d+\.grab_keyboard\(',wire) and re.search(r'zwp_text_input_v3#\d+\.enable\(',log(tag)))
   wait(ime_active,'actual current MyFM input method activate/grab',8);print('ACTUAL_MYFM_IME_ACTIVE',flush=True)
   if 'ime-fixed' in a.cases:
    def settled(start,role):
     time.sleep(.28);wire=log(tag)[start:];assert not re.search(r'xdg_popup[#@]'+role+r'\.popup_done\(',wire),wire
    start=len(log(tag));role=open_at(tag,point,'active IME first');settled(start,role)
    for n in range(2):
     start=len(log(tag));click();wait(lambda:destroyed(tag,start,role),'prior active IME popup retired',3);role=popup(tag,start,f'active IME stationary {n+2}');settled(start,role)
    escape(tag,role);move(blank);wait(ime_active,'actual IME active before blank',4)
    for n in range(2):
     start=len(log(tag));role=open_at(tag,blank,f'active IME interior blank {n}');settled(start,role);escape(tag,role)
    print('ACTUAL_MYFM_IME_RIGHT_FIXED five retained menus',flush=True)
   else:
    results=[]
    for target in (point,point,point,blank,blank):
     move(target);wait(ime_active,'current input method active before real press',4);start=len(log(tag));click();time.sleep(.35);wire=log(tag)[start:];mapped=list(re.findall(r'get_popup\(new id xdg_popup[#@](\d+)',wire));done=list(re.findall(r'xdg_popup[#@](\d+)\.popup_done\(',wire));results.append(dict(target=target,mapped=mapped,done=done));
    print('ACTUAL_MYFM_IME_RIGHT',json.dumps(results),flush=True)
   key(1);time.sleep(.2);move(point);wait(ime_active,'current input method active before Super',4);initial=d.windows()[c[1]];start=len(log(tag));d.ipc('key',code=125,pressed=True);button(272,True)
   try:
    for j in range(1,7):move((point[0]+j*20,point[1]+j*10))
    key(3);time.sleep(.25)
   finally:button(272,False);d.ipc('key',code=125,pressed=False)
   moved=next(w for w in d.ipc('windows') if w['id']==c[1]);wire=log(tag)[start:];print('ACTUAL_MYFM_IME_SUPER',json.dumps(dict(before=initial,after=moved,client_buttons=len(re.findall(r'wl_pointer[#@]\d+\.button\(',wire)))),flush=True)
   if 'ime-fixed' in a.cases:assert moved['slot']==2 and not re.search(r'wl_pointer[#@]\d+\.button\(',wire),(initial,moved,wire)
   d.stop(c,*hidden)
  if 'edge-matrix' in a.cases:
   tag='edge-matrix';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'other').mkdir();(route/'file.txt').write_text('owned')
   c=client(tag,route,['folder']);out=d.ipc('outputs')[0];wait(lambda:ws if (ws:=d.windows()) and c[1] in ws and ws[c[1]]['rect']==out['rect'] else None,'full tile mapped',5);d.ipc('focus',id=c[1]);point=geometry(c,'source');edge=geometry(c,'target')
   results=[]
   for offset in (0,12,40,120,240,480):
    for hold in (.025,.16):
     blank=(edge[0]-offset,edge[1]-offset)
     # The prior popup may map before its button release reaches Qt.
     # Capture both complete clicks and verify the replacement grab serial.
     pair_start=len(log(tag))
     role=open_at(tag,point,f'prior item offset={offset} hold={hold}');start=len(log(tag));move(blank);button(273,True);time.sleep(hold);button(273,False)
     wait(lambda:destroyed(tag,start,role),'old popup retired',3)
     try:
      replacement=popup(tag,start,f'blank offset={offset} hold={hold}');escape(tag,replacement);ok=True
     except AssertionError:
      ok=False;key(1);time.sleep(.1)
     wire=log(tag)[pair_start:]
     buttons=re.findall(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, ([01])\)',wire)
     assert [state for _,state in buttons]==['1','0','1','0'],(offset,hold,buttons,wire)
     down,up=buttons[2][0],buttons[3][0]
     if ok:
      assert re.search(r'xdg_popup[#@]'+replacement+r'\.grab\(wl_seat[#@]\d+, '+down+r'\)',log(tag)[start:]),(offset,hold,wire)
     results.append(dict(offset=offset,hold=hold,popup=ok,down=down,up=up))
   events=[json.loads(line) for line in (root/tag/'local-audit.jsonl').read_text().splitlines()];assert not any(e[0]=='scan' and e[1]!=str(route) for e in events),events
   print('ACTUAL_EDGE_MATRIX',json.dumps(results),flush=True);assert all(row['popup'] for row in results),results;d.stop(c)
  if 'live-topology' in a.cases:
   # Real compositor output scale2, one visible full tile, three hidden
   # actual clients on other workspaces. No QT_SCALE_FACTOR spoof.
   hidden=[]
   for n in range(3):
    d.ipc('workspace',bank='normal',slot=n+2);route=root/f'hidden-{n}-route';route.mkdir();hidden.append(client(f'hidden-{n}',route))
   d.ipc('workspace',bank='normal',slot=1);tag='live-topology';route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'other').mkdir();(route/'file.txt').write_text('owned synthetic')
   c=client(tag,route,['folder','other','file.txt']);out=d.ipc('outputs')[0];visible=wait(lambda:ws if (ws:=d.windows()) and c[1] in ws and ws[c[1]]['rect']==out['rect'] else None,'actual full tile mapped',5);d.ipc('focus',id=c[1]);visible=d.windows();print('ACTUAL_PRIVATE_TOPOLOGY',out,[(x,w['rect'],w['slot']) for x,w in visible.items()],flush=True)
   assert len(visible)==1 and visible[c[1]]['rect']==out['rect'] and visible[c[1]]['slot']==1,(visible,out)
   point=geometry(c,'source');edge=geometry(c,'target');blank=(edge[0]-240,edge[1]-240);move(point)
   print('ACTUAL_BLANK_POINTS',edge,blank,flush=True)
   # Repeat at original anchor without Escape, then move to empty-space
   # while menu still open; capture exact Wayland button/grab serials.
   role=open_at(tag,point,'single full tile first',True)
   for n in range(2):
    start=len(log(tag));click();wait(lambda:destroyed(tag,start,role),'old popup retired on repeat',3);role=popup(tag,start,f'single full tile stationary {n+2}')
    wire=log(tag)[start:];press=re.search(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, 1\)',wire);assert press and re.search(r'xdg_popup[#@]'+role+r'\.grab\([^,]+, '+press.group(1)+r'\)',wire),wire
   start=len(log(tag));move(blank);click();wait(lambda:destroyed(tag,start,role),'old popup retired on blank',3);role=popup(tag,start,'true empty space while prior popup open');escape(tag,role)
   repeat_blank(tag,blank)
   for interior in ((blank[0]-200,blank[1]-120),(blank[0]-420,blank[1]-220)):
    escape(tag,open_at(tag,interior,'additional interior blank'))
   # Mouse down on actual file item with Super already held, then move
   # to a different normal workspace via Super+2 while still held.
   move(point);initial=d.windows()[c[1]];start=len(log(tag));d.ipc('key',code=125,pressed=True);button(272,True)
   try:
    for j in range(1,7):move((point[0]+j*20,point[1]+j*10))
    key(3);time.sleep(.25)
   finally:button(272,False);d.ipc('key',code=125,pressed=False)
   print('ACTUAL_PRIVATE_SUPER',initial,d.ipc('windows'),flush=True)
   moved=next(w for w in d.ipc('windows') if w['id']==c[1]);assert moved['slot']==2,(initial,moved,log(tag)[start:]);assert not re.search(r'wl_data_device[#@]\d+\.start_drag',log(tag)[start:]),'file drag incorrectly started'
   d.stop(c,*hidden)
  if 'sidebar-archive' in a.cases:
   tag='sidebar-archive';route=root/(tag+'-route');route.mkdir();archive=route/'owned.zip'
   with zipfile.ZipFile(archive,'w') as z:z.writestr('file.txt','owned bytes');z.writestr('folder/child.txt','owned child')
   original=archive.read_bytes();c=client(tag,'archive:/'+urllib.parse.quote(str(archive),safe='')+'!/', ['file.txt'],sidebar=True)
   d.ipc('focus',id=c[1]);point=geometry(c,'source');side=geometry(c,'target')
   role=open_at(tag,point,'archive item first')
   for n in range(2):
    start=len(log(tag));click();wait(lambda:destroyed(tag,start,role),'archive prior popup retired',3);role=popup(tag,start,f'archive stationary {n+2}')
   start=len(log(tag));move(side);click();wait(lambda:destroyed(tag,start,role),'archive popup retired at sidebar',3);role=popup(tag,start,'Home sidebar from archive')
   for n in range(2):
    start=len(log(tag));click();wait(lambda:destroyed(tag,start,role),'sidebar prior popup retired',3);role=popup(tag,start,f'sidebar stationary {n+2}')
   escape(tag,role);assert archive.read_bytes()==original;d.stop(c)
  if 'local' in a.cases:
   for tag,isfolder in (('folder',True),('file',False)):
    route=root/(tag+'-route');route.mkdir();item=route/('folder' if isfolder else 'file.txt');item.mkdir() if isfolder else item.write_text('generated')
    c=client(tag,route,[item.name]);d.ipc('focus',id=c[1]);point=geometry(c,'source');blank=geometry(c,'target')
    role=open_at(tag,point,'first item');start=len(log(tag));move(blank);click(272);wait(lambda:destroyed(tag,start,role),'outside left closes popup',3)
    escape(tag,open_at(tag,point,'second item'));escape(tag,open_at(tag,point,'third stationary',True));repeat_blank(tag,blank)
    role=open_at(tag,point,'before outside right');start=len(log(tag));move(blank);click();wait(lambda:destroyed(tag,start,role),'outside right closes popup',3)
    # A real outside right must map its new context without requiring
    # an extra click. The prior popup must be gone first.
    new=popup(tag,start,'blank on outside right itself');escape(tag,new)
    escape(tag,open_at(tag,blank,'blank after dismissal',True));assert item.exists();d.stop(c)
  if 'reentry' in a.cases:
   # Keep a real preexisting menu open between presses, not an Escape or
   # left-click workaround. Test stationary original anchor and true
   # outside root hits separately from the menu's actual interactive area.
   for where in ('same','blank','second-folder','inside-menu'):
    tag='reentry-'+where;route=root/(tag+'-route');route.mkdir();(route/'folder').mkdir();(route/'other').mkdir()
    original_name='other' if where=='second-folder' else 'folder'
    c=client(tag,route,[original_name]);d.ipc('focus',id=c[1]);point=geometry(c,'source');second=point if where=='same' else geometry(c,'target')
    original=open_at(tag,point,'original folder');start=len(log(tag))
    if second!=point:move(second)
    click();time.sleep(.15)
    wire=log(tag)[start:]
    if where=='inside-menu':
     # This second point is on the old popup's actual top edge, over a
     # different underlying folder. Do not manufacture context beneath it
     # or close the existing real popup in response to its inert chrome.
     assert re.search(r'wl_pointer[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',wire),wire
     assert not destroyed(tag,start,original) and not re.search(r'get_popup\(new id xdg_popup[#@]\d+',wire),wire
     escape(tag,original)
    else:
     assert destroyed(tag,start,original),('old popup not retired',tag,wire)
     def fresh(start,label):
      role=popup(tag,start,label);segment=log(tag)[start:]
      press=re.search(r'wl_pointer[#@]\d+\.button\((\d+), [^,]+, 273, 1\)',segment)
      assert press and re.search(r'xdg_popup[#@]'+role+r'\.grab\([^,]+, '+press.group(1)+r'\)',segment),(tag,segment)
      return role
     current=fresh(start,'second real right')
     # At an unconstrained item anchor, a third stationary click must
     # map with its own real serial. The blank fixture is bottom-right
     # (the compositor may place the popup over that screen-edge point,
     # making it a real menu action rather than a non-action anchor).
     if where=='blank':escape(tag,current)
     else:
      start=len(log(tag));click();wait(lambda:destroyed(tag,start,current),'second popup retired after actual third right',3)
      escape(tag,fresh(start,'third real stationary right'))
    escape(tag,open_at(tag,point,'post-dismiss control'))
    move(point);click(272);click(272)
    audit=root/tag/'local-audit.jsonl';wait(lambda:any(json.loads(l)[:2]==['scan',str(route/original_name)] for l in audit.read_text().splitlines()),'normal primary double-click exact navigation',5)
    assert (route/'folder').is_dir() and (route/'other').is_dir();d.stop(c)
  if 'empty' in a.cases:
   route=root/'empty-local';route.mkdir();c=client('empty',route);d.ipc('focus',id=c[1]);repeat_blank('empty',geometry(c,'target'));assert not any(route.iterdir());d.stop(c)
  if 'trash' in a.cases:
   c=client('trash','trash:/',['empty'],trash=True);d.ipc('focus',id=c[1]);point=geometry(c,'source');blank=geometry(c,'target');repeat_blank('trash',blank)
   move(point);click(272);click(272)
   audit=root/'trash/local-audit.jsonl';wait(lambda:audit.exists() and any('trash-browse' in line for line in audit.read_text().splitlines()),'actual Trash folder navigation',5)
   time.sleep(.25);repeat_blank('trash',blank);assert not any((root/'trash/data/Trash/files/empty').iterdir());d.stop(c)
  if 'mtp' in a.cases:
   c=client('mtp','mtp:/99/1/5',mtp=True);d.ipc('focus',id=c[1]);repeat_blank('mtp',geometry(c,'target'))
   events=[json.loads(line) for line in (root/'mtp/mtp-audit.jsonl').read_text().splitlines()];assert not any(e['op'] in ('put','mkdir','rename','delete','put-tree','delete-tree','get','unexpected-stateless','unexpected-external-open') for e in events),events;d.stop(c)
  if 'usage' in a.cases:
   route=root/'empty-usage';route.mkdir();c=client('usage',route);d.ipc('focus',id=c[1]);wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log('usage')),'actual usage client keyboard focus',3);d.ipc('key',code=29,pressed=True);d.ipc('key',code=42,pressed=True)
   try:key(22)
   finally:d.ipc('key',code=42,pressed=False);d.ipc('key',code=29,pressed=False)
   audit=root/'usage/local-audit.jsonl';wait(lambda:audit.exists() and any('usage-session' in line for line in audit.read_text().splitlines()),'actual analysis session',5)
   time.sleep(.6);repeat_usage_blank('usage',geometry(c,'target'));assert not any(route.iterdir());d.stop(c)
  if 'usage-owner-lifecycle' in a.cases:
   # Actual original app, private compositor and real input; no synthetic
   # setter calls. Explicit structural owner transitions must retire its
   # popup even though passive raw exposure alone does not.
   tag='usage-owner-lifecycle';route=root/'usage-owner-lifecycle-route';route.mkdir()
   c=client(tag,route);d.ipc('focus',id=c[1]);wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log(tag)),'actual lifecycle Usage focus',3)
   d.ipc('key',code=29,pressed=True);d.ipc('key',code=42,pressed=True)
   try:key(22)
   finally:d.ipc('key',code=42,pressed=False);d.ipc('key',code=29,pressed=False)
   audit=root/tag/'local-audit.jsonl';wait(lambda:audit.exists() and any('usage-session' in line for line in audit.read_text().splitlines()),'actual lifecycle analysis session',5)
   time.sleep(.6)
   def held_owner(label):
    start=len(log(tag));role=open_at(tag,geometry(c,'target'),label)
    assert not destroyed(tag,start,role),('Usage lifecycle popup retired before explicit owner change',label,role,log(tag)[start:])
    return role,len(log(tag))
   # The current MyWM isolation policy deliberately parks ordinary popup
   # focus across a workspace switch when all physical buttons are up.
   # This is not explicit app owner retirement. Verify real status and no
   # new hidden physical key delivery, restore exactly the same role, then
   # its own Escape must close it using the strict ordered native wire.
   status=d.ipc('status');assert status['retain_workspace_focus'] and status['bank']=='normal' and status['slot']==1,status
   invocation=len(log(tag));role,start=held_owner('actual workspace park')
   d.ipc('workspace',bank='normal',slot=2)
   def parked():
    info=d.ipc('status')
    return info if info['retain_workspace_focus'] and info['bank']=='normal' and info['slot']==2 and c[1] not in d.windows() else None
   park=wait(parked,'actual isolated workspace parked original window',3)
   hidden=len(log(tag));assert c[0].poll() is None and not destroyed(tag,start,role)
   key(57);time.sleep(.12) # harmless distinct Space on empty private workspace
   d.ipc('workspace',bank='normal',slot=1)
   def restored():
    info=d.ipc('status')
    return info if info['retain_workspace_focus'] and info['bank']=='normal' and info['slot']==1 and c[1] in d.windows() else None
   restore=wait(restored,'actual isolated workspace restored original window',3)
   parked_wire=log(tag)[hidden:]
   assert not re.search(r'wl_keyboard[#@]\d+\.key\(',parked_wire),('hidden physical key delivered to parked owner',parked_wire)
   assert not destroyed(tag,start,role) and not re.search(r'get_popup\(new id xdg_popup[#@]\d+',log(tag)[start:]),('parked role replaced or retired',role,log(tag)[start:])
   escape(tag,role);wire=log(tag)[invocation:]
   assert not re.search(r'wl_keyboard[#@]\d+\.key\([^,]+, [^,]+, 57, [01]\)',log(tag)[hidden:]),('hidden distinct Space reached original after restore',role,log(tag)[hidden:])
   assert usage_wire_order(wire,role),('restored same popup did not close on actual Escape',role,wire)
   print('NATIVE_USAGE_OWNER_WORKSPACE_PARK_PASS',role,'slot',park['slot'],'restored',restore['slot'],flush=True)
   role,start=held_owner('actual minimize')
   d.ipc('minimize',id=c[1])
   wait(lambda:c[1] not in d.windows() and destroyed(tag,start,role),'actual minimize retires exact Usage popup',3)
   assert c[0].poll() is None
   wire=log(tag)[start:];done=re.search(r'xdg_popup[#@]'+re.escape(role)+r'\.popup_done\(',wire);gone=destroyed(tag,start,role)
   assert done and gone and done.start()<gone.start(),('actual minimize popup_done before owner destroy',role,wire)
   print('NATIVE_USAGE_OWNER_MINIMIZE_PASS',role,flush=True)
   d.ipc('focus',id=c[1]);wait(lambda:c[1] in d.windows(),'actual minimize restore',3)
   # Open in File Tab is the second ordinary blank context action; use real
   # keyboard traversal (no guessed screen pixels) and actual worker route.
   role,start=held_owner('actual pane action')
   before=len(audit.read_text().splitlines());key(108);key(108);key(28)
   wait(lambda:destroyed(tag,start,role) and any(json.loads(line)[:2]==['scan',str(route)] for line in audit.read_text().splitlines()[before:]),'actual blank Open in File Tab and old panel popup retirement',5)
   assert not any(route.iterdir())
   wire=log(tag)[start:];enter=re.search(r'wl_keyboard[#@]\d+\.key\([^,]+, [^,]+, 28, 1\)',wire);gone=destroyed(tag,start,role)
   assert enter and gone and enter.start()<gone.start(),('actual pane action key before owner destroy',role,wire)
   print('NATIVE_USAGE_OWNER_PANE_ACTION_PASS',role,flush=True)
   d.ipc('key',code=29,pressed=True)
   try:key(17)
   finally:d.ipc('key',code=29,pressed=False)
   # The real close-tab shortcut returns to the original analysis owner.
   wait(lambda:c[0].poll() is None and c[1] in d.windows(),'actual previous analysis owner restored',3)
   time.sleep(.15);role,start=held_owner('actual window retirement')
   d.ipc('close',id=c[1])
   wait(lambda:c[0].poll() is not None and c[1] not in d.windows(),'actual native window natural retirement',5)
   assert c[0].returncode==0,('window retirement not natural success',c[0].returncode)
   wire=log(tag)[start:]
   close=re.search(r'xdg_toplevel[#@]\d+\.close\(',wire)
   gone=destroyed(tag,start,role)
   assert close and gone and close.start()<gone.start(),('actual owner close did not retire exact popup role',role,wire)
   print('NATIVE_USAGE_OWNER_WINDOW_RETIRE_PASS',role,flush=True)
   assert not any(route.iterdir())
  if 'usage-hardlinks' in a.cases:
   # Actual packaged worker and native UI, no external files. The exact
   # same inode is visible from different immediate rows; after F5 the
   # first owning row changes and the other row must acquire its bytes.
   route=root/'owned-usage-hardlinks';route.mkdir();alpha=route/'alpha';beta=route/'beta';alpha.mkdir();beta.mkdir()
   shared=alpha/'shared.bin';shared.write_bytes(b'share'*31)
   alias=alpha/'alias.bin';os.link(shared,alias);remote_alias=beta/'same.bin';os.link(shared,remote_alias)
   unique=beta/'unique.bin';unique.write_bytes(b'other'*17)
   c=client('usage-hardlinks',route,['alpha','beta']);base=root/'usage-hardlinks'
   d.ipc('focus',id=c[1]);wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log('usage-hardlinks')),'actual initial hardlink focus',3)
   def records(file):
    try:return [json.loads(line) for line in (base/file).read_text().splitlines()]
    except (FileNotFoundError,json.JSONDecodeError):return []
   def exact_size(paths):
    seen=set();allocated=apparent=0
    for path in paths:
     st=path.lstat();key=(st.st_dev,st.st_ino)
     if key in seen:continue
     seen.add(key);allocated+=st.st_blocks*512;apparent+=st.st_size
    return allocated,apparent
   # Properties on alpha: use actual menu geometry and physical final row
   # click, then wait for complete real scalar summary. No synthetic QAction.
   original=set(d.windows());start=len(log('usage-hardlinks'))
   role=open_at('usage-hardlinks',geometry(c,'source'),'hardlink folder Properties')
   wire=log('usage-hardlinks')[start:]
   cfg=re.findall(r'xdg_popup[#@]'+role+r'\.configure\((-?\d+), (-?\d+), (\d+), (\d+)\)',wire)
   assert cfg,wire[-3000:]
   px,py,pw,ph=map(int,cfg[-1]);rx,ry,_,_=d.windows()[c[1]]['rect']
   target=(rx+px+pw//2,ry+py+ph-12);assert 0<=target[0]<1600 and 0<=target[1]<900
   action_start=len(log('usage-hardlinks'));move(target);click(272)
   wait(lambda:destroyed('usage-hardlinks',action_start,role),'actual Properties menu retired',3)
   dialog=wait(lambda:next(iter(set(d.windows())-original),None),'actual Properties toplevel',5)
   def actual_dialog():
    wire=log('usage-hardlinks')[action_start:]
    top=re.search(r'xdg_toplevel[#@](\d+)\.set_title\("Properties — MyFm"\)',wire)
    if not top:return None
    xdg=re.search(r'xdg_surface[#@](\d+)\.get_toplevel\(new id xdg_toplevel[#@]'+top.group(1)+r'\)',wire)
    if not xdg:return None
    raw=re.search(r'get_xdg_surface\(new id xdg_surface[#@]'+xdg.group(1)+r', wl_surface[#@](\d+)\)',wire)
    if not raw:return None
    obj=raw.group(1)
    if not re.search(r'xdg_toplevel[#@]'+top.group(1)+r'\.set_parent\(xdg_toplevel[#@]\d+\)',wire):return None
    if not re.search(r'wl_surface[#@]'+obj+r'\.attach\(wl_buffer[#@]\d+',wire):return None
    if not re.search(r'wl_keyboard[#@]\d+\.enter\(\d+, wl_surface[#@]'+obj+r',',wire):return None
    painted=re.findall(r'wl_surface[#@]'+obj+r'\.damage_buffer\(0, 0, (\d+), (\d+)\)',wire)
    rect=d.windows().get(dialog,{}).get('rect')
    if not painted or not rect or tuple(rect[2:])!=tuple(map(int,painted[-1])):return None
    return obj,rect
   wait(actual_dialog,'actual mapped owned Properties dialog with focused matching surface and geometry',5)
   req=wait(lambda:next((e for e in records('usage-commands.jsonl') if e.get('op')=='subscribe' and e.get('path')==str(alpha) and e.get('summary_only') is True),None),'actual alpha Properties summary subscription',5)
   summary=wait(lambda:next((e for e in records('usage-events.jsonl') if e.get('type')=='summary' and e.get('id')==req['id'] and e.get('request')==req['request'] and e.get('status')=='complete'),None),'actual hardlink summary complete',8)
   assert (int(summary['allocated']),int(summary['apparent']))==exact_size([shared,alias]) and summary['items']==2,summary
   surface,(dx,dy,dw,dh)=wait(actual_dialog,'actual final Properties close geometry',5)
   print('NATIVE_HARDLINK_PROPERTIES_DIALOG',surface,[dx,dy,dw,dh],flush=True)
   close_start=len(log('usage-hardlinks'))
   move((dx+dw-45,dy+dh-24));click(272);wait(lambda:dialog not in d.windows(),'actual Properties Close',5)
   wait(lambda:re.search(r'xdg_toplevel[#@]\d+\.destroy\(',log('usage-hardlinks')[close_start:]),'Properties actual role destroyed',3)
   # Physical analysis shortcut after the owned dialog closes.
   command_start=len(records('usage-commands.jsonl'));event_start=len(records('usage-events.jsonl'))
   d.ipc('key',code=29,pressed=True);d.ipc('key',code=42,pressed=True)
   try:key(22)
   finally:d.ipc('key',code=42,pressed=False);d.ipc('key',code=29,pressed=False)
   def subscribe(after):
    return next((e for e in records('usage-commands.jsonl')[after:] if e.get('op')=='subscribe' and e.get('path')==str(route) and not e.get('summary_only')),None)
   def complete(req,after):
    rows={};ended=False
    for e in records('usage-events.jsonl')[after:]:
     if e.get('id')!=req['id'] or e.get('request')!=req['request']:continue
     if e['type']=='begin':rows={};ended=False
     elif e['type']=='rows':
      for row in e['rows']:rows[row[0]]=row
     elif e['type']=='remove':rows.pop(e['node'],None)
     elif e['type']=='state' and e['status']=='complete':ended=True
    return {r[1]:r for r in rows.values()} if ended and {'alpha','beta'}=={r[1] for r in rows.values()} else None
   first=wait(lambda:subscribe(command_start),'actual hardlink analysis subscription',5)
   initial=wait(lambda:complete(first,event_start),'actual hardlink analysis complete',8)
   assert tuple(initial['alpha'][3:5])==exact_size([alpha,shared,alias]),initial
   assert tuple(initial['beta'][3:5])==exact_size([beta,unique]),initial
   command_start=len(records('usage-commands.jsonl'));event_start=len(records('usage-events.jsonl'))
   shared.unlink();alias.unlink();replacement=alpha/'replacement.bin';replacement.write_bytes(b'replacement'*41)
   # Surviving beta alias becomes the first remaining identity owner. Actual
   # F5 initiates the new worker generation and recomputes both rows.
   key(63)
   second=wait(lambda:subscribe(command_start),'actual hardlink F5 subscription',5)
   final=wait(lambda:complete(second,event_start),'actual hardlink F5 complete',8)
   assert tuple(final['alpha'][3:5])==exact_size([alpha,replacement]),final
   assert tuple(final['beta'][3:5])==exact_size([beta,remote_alias,unique]),final
   assert initial['alpha'][0]==final['alpha'][0] and initial['beta'][0]==final['beta'][0]
   assert remote_alias.read_bytes()==b'share'*31 and unique.read_bytes()==b'other'*17
   print('NATIVE_USAGE_HARDLINK_PASS physical Properties exact summary; physical size view and F5 exact cross-row identity attribution',json.dumps({'before':initial,'after':final,'summary':summary},sort_keys=True),flush=True)
   d.stop(c)
  if 'usage-refresh' in a.cases or 'usage-refresh-scroll' in a.cases:
   test_scroll='usage-refresh-scroll' in a.cases
   route=root/'owned-usage-refresh';route.mkdir();old=route/'target.txt';old.write_bytes(b'old');keep=route/'keep.txt';keep.write_bytes(b'keep bytes')
   child=route/'child';child.mkdir();(child/'nested.txt').write_bytes(b'nested owned')
   c=client('usage-refresh',route);d.ipc('focus',id=c[1]);wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log('usage-refresh')),'actual initial analysis keyboard focus',3)
   d.ipc('key',code=29,pressed=True);d.ipc('key',code=42,pressed=True)
   try:key(22)
   finally:d.ipc('key',code=42,pressed=False);d.ipc('key',code=29,pressed=False)
   base=root/'usage-refresh'
   def records(file):
    try:return [json.loads(line) for line in (base/file).read_text().splitlines()]
    except (FileNotFoundError,json.JSONDecodeError):return []
   def complete(req):
    rows={};ended=False
    for e in records('usage-events.jsonl'):
     if e.get('request')!=req:continue
     if e['type']=='begin':rows={};ended=False
     elif e['type']=='rows':
      for row in e['rows']:rows[row[0]]=row
     elif e['type']=='remove':rows.pop(e['node'],None)
     elif e['type']=='state' and e['status']=='complete':ended=True
    return {r[1]:r for r in rows.values()} if ended and {'target.txt','keep.txt','child'}.issubset(r[1] for r in rows.values()) else None
   first=wait(lambda:next((e for e in records('usage-commands.jsonl') if e.get('op')=='subscribe' and e.get('path')==str(route)),None),'first real GUI subscription',5)
   initial=wait(lambda:complete(first['request']),'actual initial size-view worker completion',6)
   assert initial['target.txt'][4]==3 and initial['keep.txt'][4]==len(b'keep bytes'),initial
   before=old.stat().st_ino;replacement=root/'new-target';replacement.write_bytes(b'new exact replacement bytes');os.replace(replacement,old);assert old.stat().st_ino!=before
   if test_scroll:
    for n in range(96):(route/f'owned-scroll-{n:03}.txt').touch()
   # Actual keyboard F5 goes through the focused MyFM action, not a fake command.
   d.ipc('focus',id=c[1]);time.sleep(.25);key(63)
   refresh=wait(lambda:next((e for e in records('usage-commands.jsonl') if e.get('op')=='subscribe' and e.get('path')==str(route) and e.get('force') and e['request']!=first['request']),None),'actual physical F5 force refresh',5)
   updated=wait(lambda:complete(refresh['request']),'actual refreshed size-view completion',8)
   assert updated['target.txt'][4]==len(b'new exact replacement bytes') and updated['target.txt'][0]!=initial['target.txt'][0],(initial,updated)
   assert updated['keep.txt'][0]==initial['keep.txt'][0] and updated['child'][0]==initial['child'][0],(initial,updated)
   assert len([e for e in records('usage-commands.jsonl') if e.get('op')=='subscribe' and e.get('force')])==1
   assert old.read_bytes()==b'new exact replacement bytes' and keep.read_bytes()==b'keep bytes' and (child/'nested.txt').read_bytes()==b'nested owned'
   assert len([a for a in records('local-audit.jsonl') if a==['usage-session']])==1
   print('NATIVE_USAGE_REFRESH_PASS actual F5, exact replaced token and untouched tokens, one retained worker',flush=True)
   if test_scroll:
    # Physical vertical scrollbar drag in the actual analysis table. Locate
    # the six-pixel track and thumb from compositor-captured owned pixels;
    # no Qt test hook sets slider state or synthesizes a mouse event.
    import shutil,struct
    class RGBImage:
     def __init__(self,path):
      with path.open('rb') as f:header=f.read(24)
      assert header[:8]==b'\x89PNG\r\n\x1a\n' and header[12:16]==b'IHDR' and len(header)==24
      self.width,self.height=struct.unpack('>II',header[16:24]);assert 0<self.width<=4096 and 0<self.height<=4096
      self.data=subprocess.check_output(['ffmpeg','-v','error','-threads','1','-i',str(path),'-f','rawvideo','-pix_fmt','rgb24','-'],timeout=8)
      assert len(self.data)==self.width*self.height*3
     def getpixel(self,point):
      x,y=point;offset=(y*self.width+x)*3;return tuple(self.data[offset:offset+3])
     def cropbytes(self,x0,y0,x1,y1):
      return b''.join(self.data[(y*self.width+x0)*3:(y*self.width+x1)*3] for y in range(y0,y1))
    assert len(updated)==99,updated.keys()
    x,y,width,height=d.windows()[c[1]]['rect']
    def shot(name):
     capture=d.ipc('screenshot')['capture_id'];path=wait(lambda:d.ipc('screenshot_result',capture_id=capture).get('path'),'private usage scrollbar screenshot',4)
     out=base/name;shutil.copyfile(path,out);return RGBImage(out)
    def runs(img,column,lo,hi):
     out=[];start=lo;color=img.getpixel((column,lo))
     for yy in range(lo+1,hi):
      pixel=img.getpixel((column,yy))
      if pixel!=color:out.append((start,yy,color));start=yy;color=pixel
     out.append((start,hi,color));return out
    move((x+width//2,y+34));time.sleep(.3);img=shot('scroll-before.png');lo=y+140;hi=y+height-12
    candidates=[]
    for xx in range(x+width-9,x+width-1):
     rr=runs(img,xx,lo,hi)
     for first,second in zip(rr,rr[1:]):
      if first[0]<=lo+20 and second[1]>=hi-20 and first[1]-first[0]>=25 and second[1]-second[0]>=60 and sum(abs(a-b) for a,b in zip(first[2],second[2]))>=18:
       candidates.append((first[1]-first[0]+second[1]-second[0],xx,first,second))
    assert candidates,[(xx,[(a,b,c) for a,b,c in runs(img,xx,lo,hi) if b-a>5]) for xx in range(x+width-9,x+width-1)]
    _,xx,thumb,track=max(candidates);sy=(thumb[0]+thumb[1])//2;dy=min(track[1]-25,sy+(hi-lo)//2)
    move((xx,sy));button(272,True);time.sleep(.06)
    for step in range(1,13):d.ipc('pointer',x=xx,y=round(sy+(dy-sy)*step/12));time.sleep(.025)
    button(272,False);move((x+width//2,y+34));time.sleep(.3);after=shot('scroll-after.png')
    moved=[r for r in runs(after,xx,lo,hi) if r[2]==thumb[2] and r[1]-r[0]>=20]
    assert moved and max(r[0] for r in moved)>=thumb[0]+80,(thumb,track,moved,runs(after,xx,lo,hi))
    assert img.cropbytes(x+200,y+140,x+min(width-20,540),y+height-20)!=after.cropbytes(x+200,y+140,x+min(width-20,540),y+height-20),'content did not scroll'
    print(f'NATIVE_USAGE_SCROLL_PASS physical thumb {thumb[0]}->{max(r[0] for r in moved)} and actual changed table pixels',flush=True)
   d.stop(c)
  if 'usage-selection' in a.cases:
   route=root/'owned-usage-selection';route.mkdir();(route/'folder').mkdir();(route/'folder'/'nested.txt').write_bytes(b'nested');(route/'target.txt').write_bytes(b'old');(route/'keep.txt').write_bytes(b'keep')
   for n in range(96):(route/f'owned-scroll-{n:03}.txt').touch()
   c=client('usage-selection',route,usage_observe=True);base=root/'usage-selection';d.ipc('focus',id=c[1]);wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log('usage-selection')),'actual usage selection keyboard focus',3)
   d.ipc('key',code=29,pressed=True);d.ipc('key',code=42,pressed=True)
   try:key(22)
   finally:d.ipc('key',code=42,pressed=False);d.ipc('key',code=29,pressed=False)
   def records(name):
    try:return [json.loads(line) for line in (base/name).read_text().splitlines()]
    except (FileNotFoundError,json.JSONDecodeError):return []
   def observation():
    try:return json.loads((base/'usage-observation.json').read_text())
    except (FileNotFoundError,json.JSONDecodeError):return {}
   def state(req):return next((e for e in records('usage-events.jsonl') if e.get('request')==req and e.get('type')=='state' and e.get('status')=='complete'),None)
   def begin(req):return next((e for e in records('usage-events.jsonl') if e.get('request')==req and e.get('type')=='begin'),None)
   def subscribe_after(prev,path):return next((e for e in records('usage-commands.jsonl') if e.get('op')=='subscribe' and e.get('request',0)>prev and e.get('path')==str(path)),None)
   def point(name):
    def aligned():
     o=observation();rect=d.windows().get(c[1],{}).get('rect');pos=o.get('points',{}).get(name)
     return projection(rect,o,pos) if rect and pos else None
    return wait(aligned,'visible actual usage row '+name,5)
   def actual_click(name,ctrl=False):
    if ctrl:d.ipc('key',code=29,pressed=True)
    try:move(point(name));click(272)
    finally:
     if ctrl:d.ipc('key',code=29,pressed=False)
   def refresh_after(prev):
    d.ipc('focus',id=c[1]);time.sleep(.2);key(63)
    return wait(lambda:subscribe_after(prev,route),'real F5 subscription',6)['request']
   first=wait(lambda:subscribe_after(0,route),'actual initial analysis subscription',6)['request'];wait(lambda:state(first),'initial analysis complete',8)
   initial=wait(lambda:o if (o:=observation()).get('count')==99 and 'keep.txt' in o.get('points',{}) and 'target.txt' in o.get('points',{}) else None,'initial exact usage rows',5)
   assert begin(first)['root_token'] and begin(first)['root_dev'] and begin(first)['root_ino']
   target=initial['tokens']['target.txt'];keep=initial['tokens']['keep.txt'];actual_click('target.txt');actual_click('keep.txt',True)
   wait(lambda:set(observation().get('selected',[]))=={target,keep} and observation().get('current')==keep,'physical multi-selection exact tokens',4)
   o=observation();rect=d.windows()[c[1]]['rect'];sx,sy,sw,sh=o['scrollbar']
   first_point=projection(rect,o,(sx+sw//2,sy+30));last_point=projection(rect,o,(sx+sw//2,sy+sh//2))
   assert first_point and last_point;xx,start=first_point;end=last_point[1]
   assert o['maximum']>0 and sw>0 and end>start;move((xx,start));button(272,True);time.sleep(.05)
   for step in range(1,10):d.ipc('pointer',x=xx,y=round(start+(end-start)*step/9));time.sleep(.025)
   button(272,False)
   # Wait for an actual post-release observation to remain unchanged across
   # multiple observer periods, not a stale frame from mid-thumb drag.
   last=[None,0]
   def settled_scroll():
    o=observation();value=(o.get('top'),o.get('vertical'),tuple(o.get('selected',[])),o.get('current'))
    now=time.monotonic()
    if value!=last[0]:last[:]=[value,now]
    return o if value[0] and value[1] and now-last[1]>=.15 else None
   scrolled=wait(settled_scroll,'actual stable post-release scrolled observation',4)
   anchor=scrolled['top'];assert set(scrolled['selected'])=={target,keep} and scrolled['current']==keep
   print('NATIVE_USAGE_SELECTION_PRE_REFRESH',json.dumps(scrolled,sort_keys=True),flush=True)
   replacement=root/'new-selection-target';replacement.write_bytes(b'new exact bytes');os.replace(replacement,route/'target.txt')
   second=refresh_after(first);wait(lambda:state(second),'same-route refreshed complete',8)
   try:restored=wait(lambda:o if (o:=observation()).get('count')==99 and set(o.get('selected',[]))=={keep} and o.get('current')==keep and o.get('top')==anchor else None,'exact unchanged token/current/top restored, replaced not selected',6)
   except AssertionError:
    print('NATIVE_USAGE_SELECTION_EXPECTED',anchor,keep,'ACTUAL',json.dumps(observation(),sort_keys=True),flush=True);raise
   print('NATIVE_USAGE_SELECTION_RESTORED',json.dumps(restored,sort_keys=True),flush=True)
   assert restored['tokens']['target.txt']!=target and restored['tokens']['keep.txt']==keep and begin(second)['root_token']==begin(first)['root_token']
   # Hold actual worker begin, then intervene with an actual read-only
   # previous projection click. Pending historical selection must cancel.
   (base/'usage-gate').write_text(str(second+1));third=refresh_after(second);assert third==second+1
   wait(lambda:(base/f'usage-held-{third}').exists(),'actual worker begin held',5);wait(lambda:o if (o:=observation()).get('live') is False and o.get('count')==99 else None,'actual cached read-only preview during delayed refresh',5)
   x,y,w,h=d.windows()[c[1]]['rect'];move((x+w//2,y+h//2));click(272);(base/f'usage-release-{third}').touch();wait(lambda:state(third),'user-intervened refresh complete',8)
   wait(lambda:observation().get('live') is True and observation().get('count')==99 and not observation().get('selected'),'intervening input prevents deferred old selection',5)
   # The cancelled historical selection does not force a scroll reset.
   # If keep is outside the actual viewport, give the live table focus
   # and physically press Home before the next intentional selection.
   if 'keep.txt' not in observation().get('points',{}):
    x,y,w,h=d.windows()[c[1]]['rect'];move((x+w//2,y+h//2));click(272);key(102)
    wait(lambda:'keep.txt' in observation().get('points',{}),'actual Home reveals next intended row',5)
   # Replaced root at identical path must not inherit any old row token.
   actual_click('keep.txt');wait(lambda:observation().get('current')==keep,'actual selected before root replacement',4)
   retired=root/'retained-old-selection-root';route.rename(retired);route.mkdir();(route/'folder').mkdir();(route/'keep.txt').write_bytes(b'replacement keep');(route/'target.txt').write_bytes(b'replacement target')
   fourth=refresh_after(third);wait(lambda:state(fourth),'replaced root refreshed complete',8)
   current=wait(lambda:o if (o:=observation()).get('count')==3 and not o.get('selected') else None,'replaced root selection not restored',5)
   assert begin(fourth)['root_token']!=begin(third)['root_token'] and current['tokens']['keep.txt']!=keep
   # Delayed old begin delivered only after real Alt+Up route supersedes it.
   actual_click('keep.txt');(base/'usage-gate').write_text(str(fourth+1));fifth=refresh_after(fourth);assert fifth==fourth+1
   wait(lambda:(base/f'usage-held-{fifth}').exists(),'old route worker begin held',5)
   d.ipc('key',code=56,pressed=True);key(103);d.ipc('key',code=56,pressed=False)
   new=wait(lambda:subscribe_after(fifth,root),'actual new route subscription',6)['request'];(base/f'usage-release-{fifth}').touch()
   wait(lambda:state(new),'superseding route complete',12);wait(lambda:observation().get('path')==str(root) and not observation().get('selected'),'stale old reply cannot restore selection across route',6)
   assert (retired/'target.txt').read_bytes()==b'new exact bytes' and (route/'keep.txt').read_bytes()==b'replacement keep'
   print('NATIVE_USAGE_SELECTION_PASS same-route F5 exact selected/current/top, changed row/root, intervening input, stale cross-route reply',flush=True);d.stop(c)
  if 'cross' in a.cases:
   paths=[];clients=[]
   for tag in ('cross-a','cross-b'):
    route=root/(tag+'-route');route.mkdir();(route/'file.txt').write_text(tag);paths.append(route);clients.append(client(tag,route,['file.txt']))
   aclient,bclient=clients;ap=d.geometry(aclient,'source');bp=d.geometry(bclient,'source');d.ipc('focus',id=aclient[1]);role=open_at('cross-a',ap,'A item')
   abefore=len(log('cross-a'));bbefore=len(log('cross-b'));move(bp);click();wait(lambda:destroyed('cross-a',abefore,role),'A popup retired on cross-client click',3)
   brole=popup('cross-b',bbefore,'B right first, not swallowed');escape('cross-b',brole);escape('cross-b',open_at('cross-b',bp,'B second ordinary stationary',True));d.stop(*clients)
  print('NATIVE_CONTEXT_MENU_PASS',','.join(a.cases),flush=True)
 finally:d.close()

if __name__=='__main__':
 p=argparse.ArgumentParser()
 for name in ('root','gui','core','wm','weston'):p.add_argument('--'+name,type=pathlib.Path,required=True)
 for name in ('pid','mnt','net'):p.add_argument('--parent-'+name,required=True)
 p.add_argument('--client-scale',type=int,choices=(1,2),default=1);p.add_argument('--cases',nargs='+',choices=('sidebar-archive','ime-fixed','ime-repro','edge-matrix','live-topology','jitter','first-stalled-client','outside-stalled-client','prolonged','after-band','mixed-left-release','keyboard-action','fast-right','held-right-release','right-submenu','right-edge-repeat','right-action','local','empty','trash','mtp','usage','usage-owner-lifecycle','usage-refresh','usage-refresh-scroll','usage-selection','usage-hardlinks','cross','reentry'),default=['jitter','prolonged','first-stalled-client','outside-stalled-client','local','empty','trash','mtp','usage','cross','reentry','right-action','right-submenu','held-right-release','fast-right','right-edge-repeat','keyboard-action','mixed-left-release','after-band']);run(p.parse_args())
