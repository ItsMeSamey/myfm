from qa_bundle import install_gui
import argparse,os,pathlib,shutil,subprocess,time,sys,re
sys.path.insert(0,'/source/tests')
from native_myfm_dnd import Desktop,wait
p=argparse.ArgumentParser()
for name in ('root','gui','core','wm','weston'):p.add_argument('--'+name,type=pathlib.Path,required=True)
for kind in ('pid','mnt','net'):p.add_argument('--parent-'+kind,required=True)
a=p.parse_args();root=a.root
assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
exe=install/'build/myfm';install_gui(a.gui,exe)
worker=install/'target/release/myfm-core';worker.write_text('#!/usr/bin/sh\n[ "$1" = --core ] || exit 92; shift\ncase "$1" in devices|mtp*) printf \'[]\\n\'; exit 0;; esac\nexec /inputs/core --core "$@"\n');worker.chmod(0o700)
d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
def key(code):
 d.ipc('key',code=code,pressed=True);time.sleep(.04);d.ipc('key',code=code,pressed=False);time.sleep(.06)
def chord(code):
 d.ipc('key',code=29,pressed=True)
 try:key(code)
 finally:d.ipc('key',code=29,pressed=False)
def dialog_role(title,start):
 # MyWM windows IPC enumerates tiled roots, not transient child roles.
 # Actual Wayland toplevel title/configure and keyboard entry prove mapping.
 log=(root/'device.log').read_text(errors='replace')[start:]
 match=re.search(r'xdg_toplevel#(\d+)\.set_title\("'+re.escape(title)+r'"\)',log)
 if not match:return None
 role=match.group(1)
 return role if re.search(r'xdg_toplevel#'+role+r'\.configure\(',log[match.end():]) and re.search(r'wl_keyboard#\d+\.enter\(',log[match.end():]) else None
def retired(role,start):
 return re.search(r'xdg_toplevel#'+role+r'\.destroy\(', (root/'device.log').read_text(errors='replace')[start:])
def size():return len((root/'device.log').read_text(errors='replace'))
try:
 base=root/'client';base.mkdir(mode=0o700)
 env=dict(d.env,MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_NATIVE_MUTATION_FIXTURE=str(root),WAYLAND_DEBUG='client')
 for keyname,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
  path=base/name;path.mkdir(mode=0o700);env[keyname]=str(path)
 c=d.client(exe,'devices:/Phone/Docs',env,dict(ready=str(base/'points.json'),kind='blank',tag='device',names=['file.txt']))
 proc,ident,_=c;d.ipc('focus',id=ident);x,y=d.geometry(c,'source')
 d.ipc('pointer',x=x,y=y);time.sleep(.08)
 d.ipc('button',code=272,pressed=True);time.sleep(.05);d.ipc('button',code=272,pressed=False);time.sleep(.12)
 start=size();key(60)
 dialog=wait(lambda:dialog_role('Rename',start),'real Wayland rename dialog',5)
 chord(30);key(45);key(28)
 wait(lambda:(root/'rename-started').exists(),'actual synthetic remote rename admitted',6)
 assert not (root/'rename-terminal').exists()
 d.ipc('focus',id=ident);start=size();chord(16)
 close=wait(lambda:dialog_role('File operations in progress',start),'real pending-close modal',5)
 assert proc.poll() is None and not (root/'rename-terminal').exists()
 start=size();key(1)
 wait(lambda:retired(close,start),'actual Escape keeps window open',5)
 assert proc.poll() is None and ident in d.windows()
 d.ipc('focus',id=ident);start=size();chord(16)
 close=wait(lambda:dialog_role('File operations in progress',start),'second real pending-close modal',5)
 start=size();key(15);key(28)
 wait(lambda:retired(close,start),'deferred close consent modal gone',5)
 assert proc.poll() is None and ident in d.windows()
 (root/'release').touch()
 wait(lambda:(root/'rename-terminal').exists(),'synthetic remote terminal failure',4)
 wait(lambda:proc.poll() is not None,'actual window closes after future terminal',6)
 assert proc.returncode==0,proc.returncode
 print('NATIVE_DEVICE_TASK_CLOSE_PASS real Wayland rename, pending close modal, Escape keep-open, deferred close only after terminal failure',flush=True)
finally:
 if not (root/'release').exists():(root/'release').touch()
 d.close()
