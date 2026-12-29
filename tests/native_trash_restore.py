"""Real private MyFM menu Restore on synthetic owned files only."""
from qa_bundle import install_gui
import argparse,json,os,pathlib,re,stat,subprocess,time,urllib.parse
from native_myfm_dnd import Desktop,wait

def run(a):
 root=a.root;assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
 assert stat.S_IMODE(root.stat().st_mode)==0o700 and root.stat().st_uid==os.getuid()
 for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
 assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
 install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
 exe=install/'build/myfm';install_gui(a.gui,exe)
 worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import json,os,pathlib,subprocess,sys,time
assert sys.argv[1]=="--core";args=sys.argv[2:];base=pathlib.Path(os.environ['MYFM_TRASH_AUDIT']).parent
if args==['devices'] or args==['mtp-detect']:print('[]');sys.exit(0)
if not args or args[0] not in ('trash-list','trash-state','trash-restore-task'):sys.exit(92)
if args==['trash-restore-task'] and (base/'hold').exists():
 (base/'held').touch(exist_ok=False)
 for _ in range(500):
  if (base/'release').exists():break
  time.sleep(.01)
 else:sys.exit(96)
r=subprocess.run([os.environ['MYFM_REAL_CORE'],'--core',*args])
with open(os.environ['MYFM_TRASH_AUDIT'],'a') as f:f.write(json.dumps({'args':args,'code':r.returncode})+'\\n')
sys.exit(r.returncode)
''');worker.chmod(0o700)
 d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
 try:
  base=root/'trash';base.mkdir(mode=0o700);env=dict(d.env,WAYLAND_DEBUG='client',QT_QPA_PLATFORMTHEME='xdgdesktopportal',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_REAL_CORE=str(a.core),MYFM_TRASH_AUDIT=str(base/'audit.jsonl'))
  for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
   path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
  files=base/'data/Trash/files';info=base/'data/Trash/info';files.mkdir(parents=True);info.mkdir();original=base/'original';original.mkdir();dest=original/'missing'/'deep'
  for name in ('alpha.txt','beta.txt'):
   (files/name).write_text(name);(info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(dest/name))+'\nDeletionDate=2026-12-24T00:00:00\n')
  c=d.client(exe,'trash:/',env,dict(ready=str(base/'points.json'),kind='blank',tag='trash',names=['alpha.txt','beta.txt']))
  d.ipc('focus',id=c[1]);log=root/'trash.log';wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log.read_text(errors='replace')),'real keyboard focus',3)
  audit=base/'audit.jsonl'
  def events(op):return [e for l in audit.read_text().splitlines() if (e:=json.loads(l))['args'][0]==op]
  def click(code):d.ipc('button',code=code,pressed=True);time.sleep(.045);d.ipc('button',code=code,pressed=False);time.sleep(.065)
  if a.mode=='stale':(base/'hold').touch(exist_ok=False)
  x,y=d.geometry(c,'source');d.ipc('pointer',x=x,y=y);time.sleep(.04);start=len(log.read_text(errors='replace'));click(273)
  def popup():
   wire=log.read_text(errors='replace')[start:];m=re.search(r'xdg_popup[#@](\d+)\.configure\((\d+), (\d+), (\d+), (\d+)\)',wire);return m if m and re.search(r'wl_surface[#@]\d+\.attach\(wl_buffer[#@]\d+',wire) else None
  menu=wait(popup,'actual native Restore menu',3);window=d.windows()[c[1]];ox,oy,_,_=window['rect'];px,py,w,h=map(int,menu.groups()[1:]);assert w>80 and h>20
  # Root file menu's first actual action is Restore. Verify the resulting
  # core task, rather than inferring success from a pixel or click alone.
  d.ipc('pointer',x=ox+px+30,y=oy+py+12);time.sleep(.04);click(272)
  if a.mode=='stale':
   wait(lambda:(base/'held').exists(),'checked Restore task began',4)
   (info/'beta.txt.trashinfo').rename(base/'retired-beta.trashinfo');(info/'beta.txt.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/'substituted.txt'))+'\nDeletionDate=2026-12-24T00:00:00\n');(base/'release').touch(exist_ok=False)
  result=wait(lambda:events('trash-restore-task') or None,'actual checked Restore terminal',8)[0]
  if a.mode=='stale':assert result['code']!=0 and not (original/'missing').exists() and not (original/'substituted.txt').exists() and all((files/n).exists() and (info/(n+'.trashinfo')).exists() for n in ('alpha.txt','beta.txt'))
  else:assert result['code']==0 and all((dest/n).read_text()==n and not (files/n).exists() and not (info/(n+'.trashinfo')).exists() for n in ('alpha.txt','beta.txt'))
  print('TRASH_RESTORE_NATIVE_PASS',a.mode,'actual context menu action checked task',flush=True);d.stop(c)
 finally:d.close()
if __name__=='__main__':
 p=argparse.ArgumentParser()
 for name in ('root','gui','core','wm','weston'):p.add_argument('--'+name,type=pathlib.Path,required=True)
 for name in ('pid','mnt','net'):p.add_argument('--parent-'+name,required=True)
 p.add_argument('--cases',nargs='+',choices=('valid','stale'));a=p.parse_args();a.mode=(a.cases or ['valid'])[0];run(a)
