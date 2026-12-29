"""Private native Wayland task-button click with actual held Trash copy."""
from qa_bundle import install_gui
import argparse,fcntl,json,os,pathlib,re,signal,stat,subprocess,time,urllib.parse,shutil
from native_myfm_dnd import Desktop,wait
def run(a):
 root=a.root;assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
 assert stat.S_IMODE(root.stat().st_mode)==0o700 and root.stat().st_uid==os.getuid()
 for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
 assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
 install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
 exe=install/'build/myfm';install_gui(a.gui,exe)
 worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import json,os,pathlib,subprocess,sys
assert sys.argv[1]=="--core";args=sys.argv[2:];base=pathlib.Path(os.environ['MYFM_TRASH_AUDIT']).parent
if args==['devices'] or args==['mtp-detect']:print('[]');sys.exit(0)
if not args or args[0] not in ('trash-list','trash-state','trash-transfer-describe-checked','trash-transfer-paste-task','scan'):sys.exit(92)
if args[0]=='trash-transfer-paste-task':
 (base/'admitted.json').write_text(json.dumps(args))
 x=subprocess.Popen([os.environ['MYFM_REAL_CORE'],'--core',*args],stdin=sys.stdin.buffer,stdout=subprocess.PIPE)
 for line in x.stdout:
  sys.stdout.buffer.write(line);sys.stdout.buffer.flush()
  with open(base/'transfer-wire','ab') as f:f.write(line)
 code=x.wait()
else:
 code=subprocess.run([os.environ['MYFM_REAL_CORE'],'--core',*args]).returncode
with open(os.environ['MYFM_TRASH_AUDIT'],'a') as f:f.write(json.dumps({'args':args,'code':code})+'\\n')
sys.exit(code)
''');worker.chmod(0o700)
 d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
 try:
  base=root/'trash';base.mkdir(mode=0o700);env=dict(d.env,WAYLAND_DEBUG='client',QT_QPA_PLATFORMTHEME='xdgdesktopportal',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_REAL_CORE=str(a.core),MYFM_TRASH_AUDIT=str(base/'audit.jsonl'))
  for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
   path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
  files=base/'data/Trash/files';info=base/'data/Trash/info';files.mkdir(parents=True);info.mkdir();original=base/'original';original.mkdir();dest=base/'dest';dest.mkdir()
  for name in ('first','second','third'):
   (files/name).write_text(name);(info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/name))+'\nDeletionDate=2026-12-28T00:00:00\n')
  sig={signal.SIGIO};prev=signal.pthread_sigmask(signal.SIG_BLOCK,sig)
  with (files/'first').open('r+b') as held:
   leased=False
   try:
    fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_WRLCK);leased=True
    c=d.client(exe,'trash:/',env,dict(ready=str(base/'points.json'),kind='blank',tag='trash',clipboardTest=True,names=['first','second','third']))
    d.ipc('focus',id=c[1]);log=root/'trash.log';wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log.read_text(errors='replace')),'real keyboard focus',3)
    audit=base/'audit.jsonl'
    def records(op):return [e for line in audit.read_text().splitlines() if (e:=json.loads(line))['args'][0]==op]
    def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False);time.sleep(.025)
    def ctrl(code):d.ipc('key',code=29,pressed=True);key(code);d.ipc('key',code=29,pressed=False);time.sleep(.075)
    ctrl(46) # Ctrl+C, genuine private clipboard
    wait(lambda:records('trash-transfer-describe-checked'),'actual private copy receipt',4);time.sleep(.25)
    ctrl(38) # Ctrl+L, actual location entry
    for k in (53,33,23,45,20,22,19,18,53,20,19,30,31,35,53,32,18,31,20):key(k)
    key(28)
    wait(lambda:any(e['args'][1]==str(dest) for e in records('scan') if len(e['args'])>1),'actual destination listing',5)
    time.sleep(.3);ctrl(47)
    wait((base/'admitted.json').exists,'actual controlled Paste admission',4)
    assert signal.sigtimedwait(sig,5) is not None,'actual first cp held'
    def screenshot(name):
     capture=d.ipc('screenshot')['capture_id']
     path=wait(lambda:d.ipc('screenshot_result',capture_id=capture).get('path'),'private screenshot',4)
     src=pathlib.Path(path);assert src.resolve().is_relative_to(root)
     shutil.copyfile(src,root/(name+'.png'));print('SCREENSHOT',name,flush=True)
    # The isolated harness uses a 1600x900 output, default system font
    # and a single maximized fixture window. Coordinates were measured
    # from these actual screenshots (toolbar and task popup). A future
    # layout change must update the fixture, not fabricate task receipts.
    def click(x,y):
     d.ipc('pointer',x=x,y=y);time.sleep(.045);d.ipc('button',code=272,pressed=True);time.sleep(.045);d.ipc('button',code=272,pressed=False);time.sleep(.1)
    screenshot('toolbar');click(1540,18);screenshot('task-menu')
    cancelling=a.mode=='cancel'
    click(1578 if cancelling else 1549,81)
    fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_UNLCK);leased=False
    wire=base/'transfer-wire';expected='task-state cancelled 1' if cancelling else 'task-state paused 1'
    wait(lambda:wire.exists() and expected in wire.read_text(),'actual Cancel/Pause acknowledgement from physical button',5)
    assert (dest/'first').read_text()=='first' and not (dest/'second').exists() and not (dest/'third').exists()
    if not cancelling:
     screenshot('task-paused');click(1549,81)
     wait(lambda:'task-state running 2' in wire.read_text(),'actual Resume acknowledgement',5)
    wait(lambda:records('trash-transfer-paste-task'),'transfer terminal',8)
    names=('first',) if cancelling else ('first','second','third')
    assert records('trash-transfer-paste-task')[-1]['code']==0 and {x.name for x in dest.iterdir()}==set(names)
    assert all((dest/n).read_text()==n for n in names) and all((files/n).exists() and (info/(n+'.trashinfo')).exists() for n in ('first','second','third'))
    print('TRASH_CONTROL_NATIVE_CLICK_PASS',a.mode,'physical toolbar task controls, real worker first-item boundary',flush=True);d.stop(c)
   finally:
    if leased:fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_UNLCK)
    while signal.sigpending().intersection(sig):signal.sigtimedwait(sig,0)
    signal.pthread_sigmask(signal.SIG_SETMASK,prev)
 finally:d.close()
if __name__=='__main__':
 p=argparse.ArgumentParser()
 for name in ('root','gui','core','wm','weston'):p.add_argument('--'+name,type=pathlib.Path,required=True)
 for name in ('pid','mnt','net'):p.add_argument('--parent-'+name,required=True)
 p.add_argument('--cases',nargs='+',choices=('pause','cancel'));a=p.parse_args();a.mode=(a.cases or ['pause'])[0];run(a)
