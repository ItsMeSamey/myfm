"""Real MyFM context menu extraction with actual native input and exact worker receipt."""
from qa_bundle import install_gui
import argparse,json,os,pathlib,re,stat,subprocess,time,zipfile
from native_myfm_dnd import Desktop,wait

def stamp(path):
 s=path.stat();return ':'.join(map(str,(s.st_dev,s.st_ino,s.st_ctime_ns//10**9,s.st_ctime_ns%10**9,s.st_size,s.st_mtime_ns//10**9,s.st_mtime_ns%10**9)))
def run(a):
 root=a.root;assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
 assert stat.S_IMODE(root.stat().st_mode)==0o700 and root.stat().st_uid==os.getuid()
 for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
 assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
 install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
 exe=install/'build/myfm';install_gui(a.gui,exe)
 worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import json,os,pathlib,sys,subprocess,time
assert sys.argv[1]=="--core";args=sys.argv[2:];base=pathlib.Path(os.environ['MYFM_ARCHIVE_AUDIT']).parent
if args==['devices'] or args==['mtp-detect']:print('[]');sys.exit(0)
if not args or args[0] not in ('scan','trash-state','trash-list','archive-extract-here'):sys.exit(92)
if args[0]=='archive-extract-here':
 if len(args)!=5 or args[3]!='keep':sys.exit(93)
 (base/'admitted.json').write_text(json.dumps(args))
 if (base/'hold').exists():
  for _ in range(500):
   if (base/'release').exists():break
   time.sleep(.01)
  else:sys.exit(96)
r=subprocess.run([os.environ['MYFM_REAL_CORE'],'--core',*args])
with open(os.environ['MYFM_ARCHIVE_AUDIT'],'a') as f:f.write(json.dumps({'args':args,'code':r.returncode})+'\\n')
sys.exit(r.returncode)
''');worker.chmod(0o700)
 d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
 try:
  base=root/'archive';base.mkdir(mode=0o700);env=dict(d.env,WAYLAND_DEBUG='client',QT_QPA_PLATFORMTHEME='xdgdesktopportal',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_REAL_CORE=str(a.core),MYFM_ARCHIVE_AUDIT=str(base/'audit.jsonl'))
  for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
   path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
  route=base/'route';route.mkdir();source=route/'selected.zip';replacement=base/'replacement.zip'
  for p,data in ((source,b'displayed original'),(replacement,b'unrelated replacement')):
   with zipfile.ZipFile(p,'w') as z:z.writestr('proof.txt',data)
  expected=stamp(source);c=d.client(exe,str(route),env,dict(ready=str(base/'points.json'),kind='blank',tag='archive',names=['selected.zip']))
  d.ipc('focus',id=c[1]);log=root/'archive.log'
  wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log.read_text(errors='replace')),'real keyboard focus',3)
  if a.mode=='stale':(base/'hold').touch(exist_ok=False)
  def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False);time.sleep(.065)
  x,y=d.geometry(c,'source');d.ipc('pointer',x=x,y=y);time.sleep(.045);start=len(log.read_text(errors='replace'))
  d.ipc('button',code=273,pressed=True);time.sleep(.045);d.ipc('button',code=273,pressed=False);time.sleep(.065)
  def popup():
   wire=log.read_text(errors='replace')[start:];role=re.search(r'xdg_popup[#@](\d+)\.configure\(',wire)
   if not role:return None
   surf=re.search(r'xdg_surface[#@](\d+)\.get_popup\(new id xdg_popup[#@]'+role.group(1)+r',',wire)
   if not surf:return None
   raw=re.search(r'get_xdg_surface\(new id xdg_surface[#@]'+surf.group(1)+r', wl_surface[#@](\d+)\)',wire)
   return role.group(1) if raw and re.search(r'wl_surface[#@]'+raw.group(1)+r'\.attach\(wl_buffer[#@]\d+',wire[role.end():]) and re.search(r'wl_surface[#@]'+raw.group(1)+r'\.commit\(',wire[role.end():]) else None
  role=wait(popup,'actual native archive menu',3)
  # Open, Browse Archive, Extract Archive (Run is hidden for non-executable zip).
  key(102);key(108);key(108);key(28)
  admitted=base/'admitted.json';wait(admitted.exists,'actual physical Extract Archive admission',4)
  args=json.loads(admitted.read_text());assert args[4]==expected,args
  if a.mode=='stale':
   source.rename(base/'held.zip');replacement.replace(source);(base/'release').touch(exist_ok=False)
  audit=base/'audit.jsonl'
  def terminal():
   return next((e for line in audit.read_text().splitlines() if (e:=json.loads(line))['args'][0]=='archive-extract-here'),None)
  result=wait(terminal,'actual core archive extraction terminal',8)
  assert re.search(r'xdg_popup[#@]'+role+r'\.destroy\(',log.read_text(errors='replace')[start:]),'old menu retired'
  output=route/'proof.txt'
  if a.mode=='stale':assert result['code']!=0 and not output.exists() and (base/'held.zip').exists() and source.exists()
  else:assert result['code']==0 and output.read_bytes()==b'displayed original' and source.exists()
  print('LOCAL_ARCHIVE_RECEIPT_NATIVE_PASS',a.mode,'physical context menu action exact receipt',flush=True);d.stop(c)
 finally:d.close()
if __name__=='__main__':
 p=argparse.ArgumentParser()
 for name in ('root','gui','core','wm','weston'):p.add_argument('--'+name,type=pathlib.Path,required=True)
 for name in ('pid','mnt','net'):p.add_argument('--parent-'+name,required=True)
 p.add_argument('--cases',nargs='+',choices=('valid','stale'));a=p.parse_args();a.mode=(a.cases or ['valid'])[0];run(a)
