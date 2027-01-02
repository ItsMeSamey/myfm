#!/usr/bin/python3
"""Owned private MyWM actual MyFM GUI direct ABI round trip.
Synthetic remote data belongs to the ABI fixture. Separate real provider
principal/network and actual filesystem host qualification remains required.
No user files, account, device, or live session.
"""
import hashlib,json,os,pathlib,stat,sys,time
from pathlib import Path
from native_myfm_dnd import Desktop,wait
def require(condition,reason):
    if not condition:raise AssertionError(reason)
def sha(path):
    with open(path,'rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
def main():
    runtime=Path('/fixture');require(runtime.is_dir() and stat.S_IMODE(runtime.stat().st_mode)==0o700,'owned fixture')
    for k in ('pid','mnt','net'):require(os.readlink('/proc/self/ns/'+k)!=os.environ['MYFM_BROAD_PARENT_'+k.upper()],'private '+k)
    require(not any(Path(p).exists() for p in ('/dev/dri','/dev/bus/usb','/dev/nvidiactl','/dev/snd')),'no physical devices')
    gui=Path('/inputs/myfm/myfm');plugin=gui.with_name('libmyfm_gui.so');wm=Path('/inputs/mywm')
    require(sha(gui)==os.environ['MYFM_BROAD_GUI_SHA'] and sha(plugin)==os.environ['MYFM_BROAD_PLUGIN_SHA'] and sha(wm)==os.environ['MYFM_BROAD_WM_SHA'],'exact product/QA binary')
    require(sha('/inputs/native/libmysync.so.1')==os.environ['MYFM_BROAD_LIB_SHA'],'exact direct ABI fixture')
    require(not any(os.access(x,os.X_OK) for x in ('/usr/bin/centeral-folders','/usr/bin/centeral-passwords')),'no executable legacy helper')
    root=runtime/'owned';root.mkdir(mode=0o700)
    local=root/'local';local.mkdir(mode=0o700)
    sending=root/'sending';sending.mkdir(mode=0o700);(sending/'move.bin').write_bytes(b'local move\0\xff')
    moved=root/'moved';moved.mkdir(mode=0o700)
    desktop=Desktop(root,wm,'/weston',os.environ['MYFM_BROAD_PARENT_PID'],os.environ['MYFM_BROAD_PARENT_MNT'],use_portal=False)
    try:
        proof_dir=root/'proof';proof_dir.mkdir(mode=0o700)
        proof=proof_dir/'linked.json';env=dict(desktop.env,MYFM_PRIVATE_DND_ROOT=str(root),MYFM_LINKED_OBSERVE_PATH=str(proof),MYFM_LINKED_OBSERVE_TASKS='1',MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_FIXTURE_REVIEW_MODE='gui-broad',MYFM_FIXTURE_LOG_ROOT=str(runtime),LD_LIBRARY_PATH='/inputs/native')
        private=root/'preview-tmp';private.mkdir(mode=0o700);env['TMPDIR']=str(private)
        apps=root/'data/applications';apps.mkdir();(root/'data/mime').symlink_to('/usr/share/mime',target_is_directory=True)
        receipt=root/'opened.json';recorder=root/'preview-recorder';started=root/'handler-started';release=root/'handler-release'
        recorder.write_text('#!/usr/bin/python3\nimport pathlib,sys,json,time\np=pathlib.Path(sys.argv[1]);pathlib.Path('+repr(str(started))+').touch(exist_ok=False)\nend=time.monotonic()+8\nwhile not pathlib.Path('+repr(str(release))+').exists():\n if time.monotonic()>=end:raise TimeoutError("owned handler release")\n time.sleep(.025)\nr=pathlib.Path('+repr(str(receipt))+');t=r.with_suffix(".new");t.write_text(json.dumps({"name":p.name,"bytes":p.read_bytes().hex(),"private":p.is_relative_to(pathlib.Path('+repr(str(private))+'))}));t.replace(r)\n');recorder.chmod(0o700)
        (apps/'recorder.desktop').write_text('[Desktop Entry]\nType=Application\nName=Preview fixture\nExec='+str(recorder)+' %F\nMimeType=application/octet-stream;\n')
        (apps/'mimeinfo.cache').write_text('[MIME Cache]\napplication/octet-stream=recorder.desktop;\n')
        (root/'config/mimeapps.list').write_text('[Default Applications]\napplication/octet-stream=recorder.desktop;\n')
        env.update(XDG_DATA_DIRS=str(root/'no-system-data'),XDG_CONFIG_DIRS=str(root/'no-system-config'))
        proc=desktop.launch([str(gui),str(local),'--linked-typed-observe'],env,'broad-ui')
        window=wait(lambda:next(iter(desktop.windows()),None),'actual window',10);desktop.ipc('focus',id=window)
        maps=Path(f'/proc/{proc.pid}/maps').read_text();require('/inputs/native/libmysync.so.1' in maps and not any('libmysync' in line and '/inputs/native/libmysync.so.1' not in line for line in maps.splitlines()),'exact one direct native library mapped')
        def key(code):
            desktop.ipc('key',code=code,pressed=True);desktop.ipc('key',code=code,pressed=False);time.sleep(.025)
        def combo(modifiers,code):
            for mod in modifiers:desktop.ipc('key',code=mod,pressed=True)
            key(code)
            for mod in reversed(modifiers):desktop.ipc('key',code=mod,pressed=False)
            time.sleep(.06)
        chars=dict(zip('abcdefghijklmnopqrstuvwxyz',(30,48,46,32,18,33,34,35,23,36,37,38,50,49,24,25,16,19,31,20,22,47,17,45,21,44)))
        chars.update({'/':53,'-':12,'.':52,'_':12,':':39,' ':57})
        def text(value):
            for c in value:
                k=chars[c.lower()]
                if c.isupper() or c in ':_':combo((42,),k)
                else:key(k)
        def go(path):
            combo((29,),38);combo((29,),30);text(str(path));key(28)
        def observed():
            require(proc.poll() is None,'GUI ended unexpectedly')
            try:return json.loads(proof.read_text())
            except (FileNotFoundError,json.JSONDecodeError):return None
        def obs(predicate,label,timeout=12):return wait(lambda:o if (o:=observed()) and predicate(o) else None,label,timeout)
        def row(o,name):return next((r for r in o['rows'] if r['name']==name),None)
        def click(o,item,count=1):
            require(item and len(item['point'])==2,'actual row geometry')
            w=desktop.windows()[window];require(list(w['rect'][2:])==[o['width'],o['height']],'actual Qt/compositor geometry')
            x,y=item['point'];desktop.ipc('pointer',x=w['rect'][0]+x,y=w['rect'][1]+y);time.sleep(.035)
            for _ in range(count):
                desktop.ipc('button',code=272,pressed=True);time.sleep(.04);desktop.ipc('button',code=272,pressed=False);time.sleep(.07)
        def events():
            p=runtime/'peer.jsonl'
            return [json.loads(l) for l in p.read_text().splitlines()] if p.exists() else []
        go('devices:/')
        peers=obs(lambda o:o['path']==str(local) and any(x['name']=='Fixture' for x in o['sidebar']),'actual connected sidebar peer, existing local page')
        require(sum(r['name']=='Fixture' for r in peers['sidebar'])==1 and all(r['route']!='devices:/' for r in peers['sidebar']) and not peers['rows'],'no duplicate sidebar peer or Devices page')
        click(peers,next(x for x in peers['sidebar'] if x['name']=='Fixture'))
        peer=obs(lambda o:row(o,'Device files') is not None and row(o,'Shared') is not None,'explicit independent broad/reviewed capability rows')
        click(peer,row(peer,'Device files'),2)
        broad=obs(lambda o:o['broad'] and row(o,'Shared') is not None,'actual broad peer listing')
        require(not broad['broadWritable'],'peer root cannot create')
        before=sum(e['op']=='create' for e in events());combo((29,42),49);time.sleep(.15)
        require(sum(e['op']=='create' for e in events())==before,'root create unavailable')
        click(broad,row(broad,'Shared'),2)
        folder=obs(lambda o:o['broad'] and o['broadWritable'] and row(o,'seed.bin') is not None,'exact writable shared folder')
        route=folder['path'];before=len(events());click(folder,row(folder,'seed.bin'));key(28)
        wait(lambda:started.exists(),'actual native default handler process started',8)
        require(not receipt.exists(),'handler deliberately has not read preview')
        click(folder,next(x for x in folder['sidebar'] if x['name']=='Fixture'));obs(lambda o:not o['broad'] and row(o,'Device files') is not None,'actual sidebar navigation away after native handoff')
        release.touch(exist_ok=False)
        opened=wait(lambda:json.loads(receipt.read_text()) if receipt.exists() else None,'delayed real handler read exact private bytes after owner navigation',8)
        require(opened=={'name':'seed.bin','bytes':b'owned\0seed\xff'.hex(),'private':True},'exact private remote preview bytes')
        preview_events=events()[before:]
        require(sum(e['op']=='read' for e in preview_events)==1 and not any(e['op'] in ('create','write','delete','rename','trash','restore') for e in preview_events),'one native source read, no remote mutation')
        go(route);folder=obs(lambda o:o['path']==route and row(o,'seed.bin') is not None,'same actual remote folder after opening and return')
        click(folder,row(folder,'seed.bin'));combo((29,),46);go(local);combo((29,),47)
        wait(lambda:(local/'seed.bin').is_file() and (local/'seed.bin').read_bytes()==b'owned\0seed\xff','actual remote raw copy to local')
        go(route);folder=obs(lambda o:o['path']==route and o['broadWritable'],'original folder route with exact receipt')
        # Exact shared local naming planner via native GUI entry. Same-folder
        # copies create a sibling, not overwrite or copy through a CLI.
        click(folder,row(folder,'seed.bin'));combo((29,),46);combo((29,),47)
        folder=obs(lambda o:o['path']==route and row(o,'seed (copy).bin') is not None,'actual same-folder duplicate suffix')
        click(folder,row(folder,'seed (copy).bin'));combo((29,),46);go(local);combo((29,),47)
        wait(lambda:(local/'seed (copy).bin').is_file() and (local/'seed (copy).bin').read_bytes()==b'owned\0seed\xff','exact duplicate content')
        go(route);folder=obs(lambda o:o['path']==route and o['broadWritable'],'original writable route after duplicate')
        combo((29,42),49);time.sleep(.2);text('created');key(28)
        folder=obs(lambda o:o['path']==route and row(o,'created') is not None,'actual native create folder')
        click(folder,row(folder,'created'));key(60);time.sleep(.2);combo((29,),30);text('renamed');key(28)
        folder=obs(lambda o:o['path']==route and row(o,'renamed') is not None and row(o,'created') is None,'actual native rename folder')
        go(sending);obs(lambda o:o['path']==str(sending),'local source route');combo((29,),30);combo((29,),45)
        go(route);obs(lambda o:o['path']==route and o['broadWritable'],'selected remote destination');combo((29,),47)
        folder=obs(lambda o:o['path']==route and row(o,'move.bin') is not None and not (sending/'move.bin').exists(),'verified move local to remote')
        click(folder,row(folder,'move.bin'));combo((29,),45);go(moved);combo((29,),47)
        wait(lambda:(moved/'move.bin').is_file() and (moved/'move.bin').read_bytes()==b'local move\0\xff','verified move remote to local')
        go(route);folder=obs(lambda o:o['path']==route and row(o,'move.bin') is None and row(o,'Slow') is not None,'exact source deletion after verified copy')
        click(folder,row(folder,'Slow'),2)
        held=wait(lambda:next((e for e in events() if e['op']=='list' and e['id'].endswith('.slow')),None),'original native slow listing')
        go(local)
        wait(lambda:any(e['op']=='retired' and e['token']==held['token'] for e in events()),'original native cancellation retired')
        obs(lambda o:o['path']==str(local) and not o['broad'],'local navigation after cancellation')
        require(sum(e['op']=='list' and e['id'].endswith('.slow') for e in events())==1,'no stale automatic retry')
        require(any(e['op']=='digest' for e in events()) and any(e['op']=='delete' for e in events()),'actual verified remote operations')
        combo((29,),16);proc.wait(timeout=10);require(proc.returncode==0,'normal graceful close')
        require(not list(private.rglob('seed.bin')),'private broad preview lease removed after owner exit')
        print('NATIVE_BROAD_GUI_COPY_CREATE_RENAME_MOVE_CANCEL_CAPABILITY_PASS',flush=True)
    finally:desktop.close()
if __name__=='__main__':main()
