"""Native context-menu regression on the existing isolated MyWM Desktop harness.

The package GUI is real. Its existing private geometry hook only identifies
viewport coordinates; every menu invocation/dismissal and navigation uses real
Wayland pointer/key events. No real device, host bus, user files or picker.
"""
import argparse,json,os,pathlib,re,shlex,stat,subprocess,time,urllib.parse
from native_myfm_dnd import Desktop,wait,WORKER


def run(a):
 root=a.root;assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
 assert stat.S_IMODE(root.stat().st_mode)==0o700 and root.stat().st_uid==os.getuid()
 for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
 assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
 assert all(p.is_absolute() and p.is_file() for p in (a.gui,a.core,a.wm))
 install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
 exe=install/'build/myfm';subprocess.run(['cp','--reflink=auto',a.gui,exe],check=True)
 worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import json,os,runpy,sys
args=sys.argv[1:]
if args==['devices']:print('[]');sys.exit(0)
if os.environ.get('MYFM_MENU_MTP')=='1' and args and args[0].startswith('mtp-'):
    runpy.run_path(os.environ['MYFM_MENU_WORKER'],run_name='__main__');sys.exit(0)
if args==['mtp-detect']:print('[]');sys.exit(0)
if not args or args[0].startswith('mtp-') or args[0] in ('open','open-with','batch','privileged-unlink','new-file','mkdir','rename-record'):sys.exit(92)
with open(os.environ['MYFM_MENU_LOCAL_AUDIT'],'a') as f:f.write(json.dumps(args)+'\\n')
if args==['usage-session']:
    import subprocess,threading
    peer=subprocess.Popen([os.environ['MYFM_MTP_RW_REAL_CORE'],*args],stdin=subprocess.PIPE,stdout=subprocess.PIPE)
    def pump(source,sink,audit):
        try:
            with open(audit,'ab',buffering=0) as f:
                for line in source:
                    f.write(line);sink.write(line);sink.flush()
        except (BrokenPipeError,OSError):pass
        finally:
            if sink==peer.stdin:sink.close()
    threading.Thread(target=pump,args=(sys.stdin.buffer,peer.stdin,os.environ['MYFM_MENU_USAGE_COMMANDS']),daemon=True).start()
    pump(peer.stdout,sys.stdout.buffer,os.environ['MYFM_MENU_USAGE_EVENTS']);sys.exit(peer.wait())
os.execv(os.environ['MYFM_MTP_RW_REAL_CORE'],[os.environ['MYFM_MTP_RW_REAL_CORE'],*args])
''');worker.chmod(0o700)
 d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
 def client(tag,route,names=(),mtp=False,trash=False):
  base=root/tag;base.mkdir(mode=0o700);env=dict(d.env,WAYLAND_DEBUG='client',QT_QPA_PLATFORMTHEME='xdgdesktopportal',GDK_BACKEND='wayland',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_MENU_MTP='1' if mtp else '0',MYFM_MENU_WORKER=str(WORKER),MYFM_MTP_RW_REAL_CORE=str(a.core),MYFM_MTP_RW_TEST_DIR=str(base),MYFM_MTP_RW_AUDIT=str(base/'mtp-audit.jsonl'),MYFM_MTP_READONLY_EMPTY='1',MYFM_MENU_LOCAL_AUDIT=str(base/'local-audit.jsonl'),MYFM_MENU_USAGE_COMMANDS=str(base/'usage-commands.jsonl'),MYFM_MENU_USAGE_EVENTS=str(base/'usage-events.jsonl'))
  for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
   path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
  if trash:
   folder=base/'data/Trash/files/empty';folder.mkdir(parents=True);info=base/'data/Trash/info';info.mkdir();origin=base/'original/empty';(info/'empty.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(origin))+'\nDeletionDate=2026-12-24T00:00:00\n')
  return d.client(exe,str(route),env,dict(ready=str(base/'points.json'),kind='folder' if tag in ('reentry-second-folder','reentry-inside-menu') else 'blank',label='other' if tag=='reentry-inside-menu' else 'folder',tag=tag,names=list(names)))
 def log(tag):return (root/(tag+'.log')).read_text(errors='replace')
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
 try:
  if 'local' in a.cases:
   for tag,isfolder in (('folder',True),('file',False)):
    route=root/(tag+'-route');route.mkdir();item=route/('folder' if isfolder else 'file.txt');item.mkdir() if isfolder else item.write_text('generated')
    c=client(tag,route,[item.name]);d.ipc('focus',id=c[1]);point=d.geometry(c,'source');blank=d.geometry(c,'target')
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
    c=client(tag,route,[original_name]);d.ipc('focus',id=c[1]);point=d.geometry(c,'source');second=point if where=='same' else d.geometry(c,'target')
    original=open_at(tag,point,'original folder');start=len(log(tag))
    if second!=point:move(second)
    click();time.sleep(.15)
    wire=log(tag)[start:]
    assert destroyed(tag,start,original),('old popup not retired',tag,wire)
    if where=='inside-menu':
     # This second point is on the old popup's actual top edge, NOT the
     # underlying other folder. Do not manufacture a context under it.
     assert re.search(r'wl_pointer[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',wire),wire
     assert not re.search(r'get_popup\(new id xdg_popup[#@]\d+',wire),wire
    else:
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
      start=len(log(tag));click();assert destroyed(tag,start,current),'second popup not retired'
      escape(tag,fresh(start,'third real stationary right'))
    escape(tag,open_at(tag,point,'post-dismiss control'))
    move(point);click(272);click(272)
    audit=root/tag/'local-audit.jsonl';wait(lambda:any(json.loads(l)[:2]==['scan',str(route/original_name)] for l in audit.read_text().splitlines()),'normal primary double-click exact navigation',5)
    assert (route/'folder').is_dir() and (route/'other').is_dir();d.stop(c)
  if 'empty' in a.cases:
   route=root/'empty-local';route.mkdir();c=client('empty',route);d.ipc('focus',id=c[1]);repeat_blank('empty',d.geometry(c,'target'));assert not any(route.iterdir());d.stop(c)
  if 'trash' in a.cases:
   c=client('trash','trash:/',['empty'],trash=True);d.ipc('focus',id=c[1]);point=d.geometry(c,'source');blank=d.geometry(c,'target');repeat_blank('trash',blank)
   move(point);click(272);click(272)
   audit=root/'trash/local-audit.jsonl';wait(lambda:audit.exists() and any('trash-browse' in line for line in audit.read_text().splitlines()),'actual Trash folder navigation',5)
   time.sleep(.25);repeat_blank('trash',blank);assert not any((root/'trash/data/Trash/files/empty').iterdir());d.stop(c)
  if 'mtp' in a.cases:
   c=client('mtp','mtp:/99/1/5',mtp=True);d.ipc('focus',id=c[1]);repeat_blank('mtp',d.geometry(c,'target'))
   events=[json.loads(line) for line in (root/'mtp/mtp-audit.jsonl').read_text().splitlines()];assert not any(e['op'] in ('put','mkdir','rename','delete','put-tree','delete-tree','get','unexpected-stateless','unexpected-external-open') for e in events),events;d.stop(c)
  if 'usage' in a.cases:
   route=root/'empty-usage';route.mkdir();c=client('usage',route);d.ipc('focus',id=c[1]);wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log('usage')),'actual usage client keyboard focus',3);d.ipc('key',code=29,pressed=True);d.ipc('key',code=42,pressed=True)
   try:key(22)
   finally:d.ipc('key',code=42,pressed=False);d.ipc('key',code=29,pressed=False)
   audit=root/'usage/local-audit.jsonl';wait(lambda:audit.exists() and any('usage-session' in line for line in audit.read_text().splitlines()),'actual analysis session',5)
   time.sleep(.6);repeat_blank('usage',d.geometry(c,'target'));assert not any(route.iterdir());d.stop(c)
  if 'usage-refresh' in a.cases:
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
   # Actual keyboard F5 goes through the focused MyFM action, not a fake command.
   d.ipc('focus',id=c[1]);time.sleep(.25);key(63)
   refresh=wait(lambda:next((e for e in records('usage-commands.jsonl') if e.get('op')=='subscribe' and e.get('path')==str(route) and e.get('force') and e['request']!=first['request']),None),'actual physical F5 force refresh',5)
   updated=wait(lambda:complete(refresh['request']),'actual refreshed size-view completion',8)
   assert updated['target.txt'][4]==len(b'new exact replacement bytes') and updated['target.txt'][0]!=initial['target.txt'][0],(initial,updated)
   assert updated['keep.txt'][0]==initial['keep.txt'][0] and updated['child'][0]==initial['child'][0],(initial,updated)
   assert len([e for e in records('usage-commands.jsonl') if e.get('op')=='subscribe' and e.get('force')])==1
   assert old.read_bytes()==b'new exact replacement bytes' and keep.read_bytes()==b'keep bytes' and (child/'nested.txt').read_bytes()==b'nested owned'
   assert len([a for a in records('local-audit.jsonl') if a==['usage-session']])==1
   print('NATIVE_USAGE_REFRESH_PASS actual F5, exact replaced token and untouched tokens, one retained worker',flush=True);d.stop(c)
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
 p.add_argument('--cases',nargs='+',choices=('local','empty','trash','mtp','usage','usage-refresh','cross','reentry'),default=['local','empty','trash','mtp','usage','cross','reentry']);run(p.parse_args())
