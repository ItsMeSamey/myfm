#!/usr/bin/env python3
"""Actual complete MyFM binary: native Size view gutter/keys via private MyWM."""
import argparse,json,os,pathlib,subprocess,time,shutil
from native_myfm_dnd import Desktop,wait
from qa_bundle import install_gui

def read(path):
    try:return json.loads(path.read_text())
    except (FileNotFoundError,json.JSONDecodeError):return None

def main():
    p=argparse.ArgumentParser();p.add_argument('work',type=pathlib.Path);p.add_argument('gui');p.add_argument('core');p.add_argument('wm');p.add_argument('weston');a=p.parse_args()
    for kind in ('pid','mnt'):assert os.readlink('/proc/self/ns/'+kind)!=os.environ['MYFM_TEST_PARENT_'+kind.upper()+'_NS']
    assert not any(pathlib.Path(x).exists() for x in ['/dev/dri','/dev/nvidiactl','/dev/bus/usb','/dev/fuse'])
    root=a.work;install=root/'install';(install/'build').mkdir(parents=True);(install/'target/release').mkdir(parents=True)
    exe=install/'build/myfm';install_gui(a.gui,exe)
    worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import os,subprocess,sys
assert sys.argv[1]=="--core";args=sys.argv[2:]
if args in (['devices'],['mtp-detect']):print('[]');sys.exit(0)
if not args or args[0] not in ('trash-state','trash-list','scan','trash-watch','archive-retire-leases','usage-session','properties'):sys.exit(92)
sys.exit(subprocess.run([os.environ['MYFM_REAL_CORE'],'--core',*args]).returncode)
''');worker.chmod(0o700)
    owned=pathlib.Path('/tmp/owned-size');owned.mkdir();browse=owned/'browse';browse.mkdir();home=owned/'home';home.mkdir();data=owned/'data';data.mkdir()
    for i in range(90):folder=browse/f'dir-{i:02}';folder.mkdir();(folder/'owned').write_bytes(b'x'*(i+1)*1024)
    (browse/'ordinary-file').write_text('owned file');denied=browse/'denied';denied.mkdir();(denied/'unseen').write_text('owned');denied.chmod(0)
    obs=root/'observations';obs.mkdir();usage=obs/'usage.json';names=[f'dir-{i:02}' for i in range(80,90)]+['ordinary-file','denied']
    d=Desktop(root,a.wm,a.weston,os.environ['MYFM_TEST_PARENT_PID_NS'],os.environ['MYFM_TEST_PARENT_MNT_NS'],use_portal=False)
    try:
        env=dict(d.env,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_REAL_CORE=a.core)
        for key,label in (('XDG_CONFIG_HOME','config'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','scratch')):x=owned/label;x.mkdir();env[key]=str(x)
        c=d.client(exe,str(browse),env,dict(ready=str(obs/'points.json'),kind='blank',tag='sizeproduct',names=[],usageObservation=str(usage),usageNames=names))
        def current():return read(usage)
        def ready(predicate,label):return wait(lambda:s if (s:=current()) and s['live'] and predicate(s) else None,label,20)
        def pos(pt):
            s=ready(lambda s:d.windows()[c[1]]['rect'][2:]==[s['width'],s['height']],'aligned actual geometry');w=d.windows()[c[1]];return w['rect'][0]+pt[0],w['rect'][1]+pt[1]
        def move(pt):x,y=pos(pt);d.ipc('pointer',x=x,y=y);time.sleep(.08)
        def button(on):d.ipc('button',code=272,pressed=on);time.sleep(.08)
        def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False)
        def click(pt):move(pt);button(True);button(False)
        def screenshot(label):
            capture=d.ipc('screenshot')['capture_id'];path=wait(lambda:d.ipc('screenshot_result',capture_id=capture).get('path'),'private screenshot');src=pathlib.Path(path);assert src.resolve().is_relative_to(root);shutil.copyfile(src,obs/(label+'.png'))
        d.ipc('focus',id=c[1]);d.ipc('key',code=29,pressed=True);d.ipc('key',code=42,pressed=True);key(22);d.ipc('key',code=42,pressed=False);d.ipc('key',code=29,pressed=False)
        s=ready(lambda s:s['path']==str(browse) and s['count']==92 and s['maximum']>0 and len(s['points'])>=8,'actual Size view settles')
        top=sorted(s['points'],key=lambda n:s['points'][n][1]);assert s['top']==s['tokens'][top[0]],s
        def gutter(name,xdelta):return [s['scrollbar'][0]-xdelta,s['points'][name][1]]
        screenshot('size-before-gutter');move(gutter(top[5],25));button(True);move(gutter(top[2],95));screenshot('size-held-gutter');expected={s['tokens'][n] for n in top[2:6]};ready(lambda z:set(z['selected'])==expected,'actual product exact 4 gutter rows');button(False)
        # Start from the third visible row, retain its identity across all
        # native autoscroll, no native item activation or changing anchors.
        s=current();move(gutter(top[2],25));button(True);move([s['scrollbar'][0]-95,s['scrollbar'][1]+s['scrollbar'][3]-3]);ready(lambda z:z['vertical']==z['maximum'],'actual product gutter scroll maximum');button(False)
        s=ready(lambda z:len(z['selected'])==90,'actual product exact 90 selected');assert not {s['tokens'][n] for n in top[:2]}&set(s['selected']);assert all(s['tokens'][n] in s['selected'] for n in names if n not in top[:2])
        assert 'ordinary-file' in s['points'] and 'denied' in s['points'];click(s['points']['ordinary-file']);key(28);key(106);time.sleep(.2);assert current()['path']==str(browse)
        move(s['points']['denied']);time.sleep(.8);screenshot('size-partial-and-tooltip')
        # Left parent then Right and Return selected directory through real
        # navigation; re-enter the size location by selecting its directory.
        key(105);ready(lambda z:z['path']==str(owned),'actual product Left parent')
        # The complete product has a normal model at the parent; use Alt+Left
        # retained history to revisit the scan, then actual selected dir key.
        d.ipc('key',code=56,pressed=True);key(105);d.ipc('key',code=56,pressed=False)
        s=ready(lambda z:z['path']==str(browse) and z['count']==92 and bool(z['points']),'actual product history returns size view')
        name=next(n for n in s['points'] if n.startswith('dir-'));click(s['points'][name]);key(28);ready(lambda z:z['path']==str(browse/name),'actual product Enter opens selected folder');key(105);s=ready(lambda z:z['path']==str(browse) and z['count']==92 and bool(z['points']),'actual product Left returns directory parent');name=next(n for n in s['points'] if n.startswith('dir-'));click(s['points'][name]);key(106);ready(lambda z:z['path']==str(browse/name),'actual product Right opens selected folder');key(105);ready(lambda z:z['path']==str(browse),'actual product Left returns')
        print('NATIVE PRODUCT SIZE PASS 4 gutter rows, 90 after autoscroll, file inert, Enter/Right/Left, actual partial tooltip screenshot',flush=True)
    finally:d.close();denied.chmod(0o700)
if __name__=='__main__':main()
