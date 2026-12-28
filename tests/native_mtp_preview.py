"""Actual MTP file activation via existing private MyWM Desktop. No real USB."""
import argparse,json,os,pathlib,re,stat,subprocess,sys,time
from native_myfm_dnd import Desktop,wait,WORKER

def run(a):
 root=a.root;assert root.is_absolute() and root.resolve()==root and root.is_dir() and not any(root.iterdir())
 assert stat.S_IMODE(root.stat().st_mode)==0o700 and root.stat().st_uid==os.getuid()
 for kind in ('pid','mnt','net'):assert os.readlink('/proc/self/ns/'+kind)!=getattr(a,'parent_'+kind)
 assert not any(pathlib.Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse'))
 install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
 exe=install/'build/myfm';subprocess.run(['cp','--reflink=auto',a.gui,exe],check=True)
 worker=install/'target/release/myfm-core';worker.write_text('#!/usr/bin/python3\n'+WORKER.read_text());worker.chmod(0o700)
 d=Desktop(root,a.wm,str(a.weston),a.parent_pid,a.parent_mnt,use_portal=False)
 try:
  base=root/'preview';base.mkdir(mode=0o700);env=dict(d.env,WAYLAND_DEBUG='client',QT_QPA_PLATFORMTHEME='xdgdesktopportal',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_MTP_RW_REAL_CORE=str(a.core),MYFM_MTP_RW_TEST_DIR=str(base),MYFM_MTP_RW_AUDIT=str(base/'mtp-audit.jsonl'),MYFM_MTP_PREVIEW_MODE=a.mode)
  for key,name in (('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')):
   path=base/name;path.mkdir(mode=0o700);env[key]=str(path)
  apps=base/'data/applications';apps.mkdir();(base/'data/mime').symlink_to('/usr/share/mime',target_is_directory=True)
  receipt=base/'opened.json';recorder=base/'recorder';recorder.write_text('#!/usr/bin/python3\nimport pathlib,sys,json\np=pathlib.Path(sys.argv[1]);pathlib.Path('+repr(str(receipt))+').write_text(json.dumps({"name":p.name,"bytes":p.read_bytes().hex(),"private":p.is_relative_to(pathlib.Path('+repr(str(base/'tmp'))+'))}))\n');recorder.chmod(0o700)
  (apps/'recorder.desktop').write_text('[Desktop Entry]\nType=Application\nName=Preview fixture\nExec='+str(recorder)+' %F\nMimeType=text/plain;application/x-zerosize;\n');(apps/'mimeinfo.cache').write_text('[MIME Cache]\ntext/plain=recorder.desktop;\napplication/x-zerosize=recorder.desktop;\n');(base/'config/mimeapps.list').write_text('[Default Applications]\ntext/plain=recorder.desktop;\napplication/x-zerosize=recorder.desktop;\n')
  env.update(XDG_DATA_DIRS=str(base/'no-system-data'),XDG_CONFIG_DIRS=str(base/'no-system-config'))
  c=d.client(exe,'mtp:/99/1/3/4',env,dict(ready=str(base/'points.json'),kind='blank',tag='preview',names=['alpha.txt']))
  d.ipc('focus',id=c[1]);x,y=d.geometry(c,'source');d.ipc('pointer',x=x,y=y)
  for _ in range(2):d.ipc('button',code=272,pressed=True);time.sleep(.035);d.ipc('button',code=272,pressed=False);time.sleep(.075)
  audit=base/'mtp-audit.jsonl'
  def events():return [json.loads(line) for line in audit.read_text().splitlines()] if audit.exists() else []
  result=wait(lambda:json.loads(receipt.read_text()) if receipt.exists() else None,'real local preview launch',8)
  assert result=={'name':'alpha.txt','bytes':(b'' if a.mode=='zero' else b'alpha').hex(),'private':True},result
  rows=events();gets=[e for e in rows if e.get('op')=='preview-get' and e.get('result')=='ok'];assert len(gets)==1 and gets[0]['object']==41,rows
  assert sum(e.get('op')=='open' for e in rows)==1 and not any(e['op'] in ('unexpected-stateless','unexpected-external-open','delete','delete-tree','put','rename') for e in rows),rows
  assert any(e['op']=='pin' and e.get('uri','').endswith('/41') and str(e.get('issued'))==str(gets[0].get('ticket')) for e in rows),rows
  print(f'NATIVE_MTP_SESSION_PREVIEW_PASS {a.mode} real double click, exact private bytes, one device session',flush=True)
  d.stop(c)
 finally:d.close()

if __name__=='__main__':
 p=argparse.ArgumentParser()
 for name in ('root','gui','core','wm','weston'):p.add_argument('--'+name,type=pathlib.Path,required=True)
 p.add_argument('--mode',choices=('good','unknown','zero'),default='good')
 for name in ('pid','mnt','net'):p.add_argument('--parent-'+name,required=True)
 run(p.parse_args())
