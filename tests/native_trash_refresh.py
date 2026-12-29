"""Private real MyWM+MyFM top-level Trash refresh. No real clipboard/user data."""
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
assert sys.argv[1]=="--core";args=sys.argv[2:]
if args==['devices'] or args==['mtp-detect']:print('[]');sys.exit(0)
if not args or args[0] not in ('trash-list','trash-state','trash-transfer-describe','trash-transfer-describe-checked','trash-browse-preview-checked'):sys.exit(92)
base=pathlib.Path(os.environ['MYFM_TRASH_AUDIT']).parent
if args==['trash-list'] and (base/'hold-next-list').exists():
 (base/'hold-next-list').unlink();(base/'list-held').touch(exist_ok=False)
 for _ in range(400):
  if (base/'release-list').exists():break
  time.sleep(.01)
 else:sys.exit(96)
if args[0] in ('trash-transfer-describe-checked','trash-browse-preview-checked') and (base/'hold-next-action').exists():
 (base/'hold-next-action').unlink();(base/'action-held').touch(exist_ok=False)
 for _ in range(400):
  if (base/'release-action').exists():break
  time.sleep(.01)
 else:sys.exit(96)
res=subprocess.run([os.environ['MYFM_REAL_CORE'],'--core',*args],capture_output=True)
sys.stdout.buffer.write(res.stdout);sys.stdout.buffer.flush();sys.stderr.buffer.write(res.stderr);sys.stderr.buffer.flush()
with open(os.environ['MYFM_TRASH_AUDIT'],'a') as f:f.write(json.dumps({'args':args,'code':res.returncode,'stdout':len(res.stdout)})+'\\n')
sys.exit(res.returncode)
''');worker.chmod(0o700)
 d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
 try:
  base=root/'trash';base.mkdir(mode=0o700);env=dict(d.env,WAYLAND_DEBUG='client',QT_QPA_PLATFORMTHEME='xdgdesktopportal',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_REAL_CORE=str(a.core),MYFM_TRASH_AUDIT=str(base/'audit.jsonl'))
  for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
   path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
  files=base/'data/Trash/files';info=base/'data/Trash/info';files.mkdir(parents=True);info.mkdir();original=base/'original';original.mkdir()
  def add(name,contents):
   (files/name).write_text(contents);(info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/name))+'\nDeletionDate=2026-12-24T00:00:00\n')
  add('alpha.txt','alpha');add('beta.txt','beta');add('zeta.txt','zeta')
  c=d.client(exe,'trash:/',env,dict(ready=str(base/'points.json'),kind='folder' if a.mode=='latest' else 'blank',label='zeta.txt',tag='trash',names=['alpha.txt'] if a.mode in ('checked-preview','valid-preview') else ['alpha.txt','beta.txt']))
  d.ipc('focus',id=c[1]);log=root/'trash.log';wait(lambda:re.search(r'wl_keyboard[#@]\d+\.enter\([^,]+, wl_surface[#@]\d+,',log.read_text(errors='replace')),'real keyboard focus',3)
  audit=base/'audit.jsonl'
  def events(op):return [e for l in audit.read_text().splitlines() if (e:=json.loads(l))['args'][0]==op and e['code']==0]
  def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False)
  def copy():
   d.ipc('key',code=29,pressed=True)
   try:key(46)
   finally:d.ipc('key',code=29,pressed=False)
  if a.mode in ('checked-copy','checked-preview','valid-preview'):
   op='trash-transfer-describe-checked' if a.mode=='checked-copy' else 'trash-browse-preview-checked'
   if a.mode!='valid-preview':(base/'hold-next-action').touch(exist_ok=False)
   if op=='trash-transfer-describe-checked':copy()
   else:
    x,y=d.geometry(c,'source');d.ipc('pointer',x=x,y=y);time.sleep(.035)
    for _ in range(2):d.ipc('button',code=272,pressed=True);time.sleep(.04);d.ipc('button',code=272,pressed=False);time.sleep(.06)
   if a.mode!='valid-preview':
    wait(lambda:(base/'action-held').exists(),'real selected checked action held',4)
    # Existing displayed data path is unchanged; new original-name info
    # is deliberately substituted before real worker reads it.
    (info/'alpha.txt.trashinfo').rename(base/'retired-alpha.trashinfo')
    (info/'alpha.txt.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/'substituted.txt'))+'\nDeletionDate=2026-12-24T00:00:00\n')
    (base/'release-action').touch(exist_ok=False)
   all_actions=lambda:[e for l in audit.read_text().splitlines() if (e:=json.loads(l))['args'][0]==op]
   result=wait(lambda:all_actions() or None,'checked worker terminal receipt',5)[0]
   if op=='trash-transfer-describe-checked':assert (len(result['args'])-1)%5==0 and len(result['args'])==11,result
   else:assert len(result['args'])==7,result
   if a.mode=='valid-preview':assert result['code']==0 and result['stdout']==13,result
   else:assert result['code']!=0 and result['stdout']==0,result
   assert not list(original.iterdir()) and (files/'alpha.txt').read_text()=='alpha' and (files/'beta.txt').read_text()=='beta'
   print('TRASH_CHECKED_NATIVE_PASS',a.mode,'real GUI input and exact checked worker receipt',flush=True)
   d.stop(c);return
  describe_op='trash-transfer-describe' if a.mode=='baseline' else 'trash-transfer-describe-checked'
  def names(event):return sorted(pathlib.Path(x).name for x in event['args'][1::(3 if event['args'][0]=='trash-transfer-describe' else 5)])
  copy();initial=wait(lambda:events(describe_op) or None,'first exact selection copy',4)[-1]
  assert names(initial)==['alpha.txt','beta.txt'],initial
  old=len(events('trash-list'))
  expected=['alpha.txt','beta.txt']
  if a.mode in ('baseline','unrelated'):
   add('aardvark.txt','unrelated')
  elif a.mode=='replacement':
   # Replace selected alpha's payload in place and selected beta's info
   # receipt without changing visible names. Keep zeta unselected.
   (files/'alpha.txt').rename(base/'old-alpha');(files/'alpha.txt').write_text('new payload')
   (info/'beta.txt.trashinfo').rename(base/'old-beta.trashinfo');(info/'beta.txt.trashinfo').write_bytes((base/'old-beta.trashinfo').read_bytes())
   expected=[]
  else:
   assert a.mode=='latest';(base/'hold-next-list').touch(exist_ok=False)
  key(63) # F5, explicit same-route refresh
  if a.mode=='latest':
   wait(lambda:(base/'list-held').exists(),'actual asynchronous refresh held',4)
   x,y=d.geometry(c,'target');d.ipc('pointer',x=x,y=y);time.sleep(.035);d.ipc('button',code=272,pressed=True);time.sleep(.045);d.ipc('button',code=272,pressed=False);time.sleep(.07)
   # Prove the physical selection before allowing the pending worker to
   # return, without reading the host clipboard or mutating any user data.
   copy();changed=wait(lambda:len(events(describe_op))>=2,'new selection while refresh pending',3)
   assert names(events(describe_op)[-1])==['zeta.txt']
   (base/'release-list').touch(exist_ok=False);expected=['zeta.txt']
  wait(lambda:len(events('trash-list'))>old,'actual same-route Trash refresh completed',4)
  time.sleep(.35);before=len(events(describe_op));copy();time.sleep(.5);copies=events(describe_op)
  if a.mode=='baseline':
   assert len(copies)==before or names(copies[-1])!=expected,copies
   print('TRASH_REFRESH_BASELINE_SELECTION_LOST',len(copies),names(copies[-1]),flush=True)
  elif expected:
   assert len(copies)==before+1 and names(copies[-1])==expected,copies
   print('TRASH_REFRESH_NATIVE_SELECTION_PASS',a.mode,expected,flush=True)
  else:
   assert len(copies)==before,('replacement selection must clear',copies)
   print('TRASH_REFRESH_NATIVE_REPLACEMENT_CLEAR_PASS',flush=True)
  assert not list(original.iterdir()) and (files/'alpha.txt').read_text()==('new payload' if a.mode=='replacement' else 'alpha') and (files/'beta.txt').read_text()=='beta'
  d.stop(c)
 finally:d.close()
if __name__=='__main__':
 p=argparse.ArgumentParser()
 for name in ('root','gui','core','wm','weston'):p.add_argument('--'+name,type=pathlib.Path,required=True)
 for name in ('pid','mnt','net'):p.add_argument('--parent-'+name,required=True)
 p.add_argument('--cases',nargs='+',choices=('baseline','unrelated','replacement','latest','checked-copy','checked-preview','valid-preview'));a=p.parse_args();a.mode=(a.cases or ['unrelated'])[0];run(a)
