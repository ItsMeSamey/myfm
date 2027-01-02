#!/usr/bin/python3
"""Private actual normal MyFM linked browse and Copy/Paste UI; no synthetic helper override.
Run inside the same owned bwrap net/mount namespace as the synthetic native
provider. Exact helper is ro-bound at /usr/bin/centeral-folders. The existing
private MyWM Desktop supplies real Wayland pointer/key events; the app's gated
read-only linked observer reports geometry and local pane serial only.
"""
from qa_bundle import install_gui
import hashlib,json,os,pathlib,re,shutil,stat,subprocess,sys,time
from pathlib import Path

def require(condition,reason):
    if not condition:raise AssertionError(reason)

def sha(path):
    with open(path,'rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()

def main():
    require(len(sys.argv)==5,'exact synthetic helper/state/account/resource arguments')
    helper,state,account,resource=Path(sys.argv[1]),Path(sys.argv[2]),sys.argv[3],sys.argv[4]
    runtime=Path(os.environ['XDG_RUNTIME_DIR']);require(runtime.name=='owned-browse-helper-runtime' and state.parent==runtime and resource=='owned-browse-root' and re.fullmatch('[0-9a-f]{64}',account),'owned runtime only')
    require(runtime.is_dir() and runtime.resolve()==runtime and stat.S_IMODE(runtime.stat().st_mode)==0o700 and runtime.stat().st_uid==os.getuid(),'owned runtime identity')
    require(not any(Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse')),'private device namespace')
    require(sha(helper)==sha('/usr/bin/centeral-folders'),'exact native helper bind')
    for key in ('MYFM_UI_PARENT_PID','MYFM_UI_PARENT_MNT','MYFM_UI_PARENT_NET'):
        kind=key.rsplit('_',1)[-1].lower();require(os.readlink('/proc/self/ns/'+kind)!=os.environ[key],'private namespace '+kind)
    gui=Path(os.environ['MYFM_UI_GUI']);core=Path(os.environ['MYFM_UI_CORE']);wm=Path(os.environ['MYFM_UI_WM']);weston=Path(os.environ['MYFM_UI_WESTON']);tests=Path(os.environ['MYFM_UI_TESTS'])
    for path in (gui,core,wm):require(path.is_absolute() and path.is_file(),'exact fixture binary')
    require(sha(gui)==os.environ['MYFM_UI_GUI_SHA'] and sha(core)==os.environ['MYFM_UI_CORE_SHA'] and sha(wm)==os.environ['MYFM_UI_WM_SHA'],'exact fixture binary hash')
    sys.path.insert(0,str(tests));from native_myfm_dnd import Desktop,wait
    root=runtime/'owned-myfm-ui';root.mkdir(mode=0o700);install=root/'install';(install/'build').mkdir(parents=True,mode=0o700);(install/'target/release').mkdir(parents=True,mode=0o700)
    exe=install/'build/myfm';worker=install/'target/release/myfm-core';install_gui(gui,exe);shutil.copy2(core,worker)
    require(sha(exe)==sha(gui) and sha(worker)==sha(core),'exact copied application bytes')
    d=Desktop(root,wm,str(weston),os.environ['MYFM_UI_PARENT_PID'],os.environ['MYFM_UI_PARENT_MNT'],use_portal=False)
    try:
        # Same private network namespace, same original owned Provider endpoint.
        # Do not read/copy the endpoint token; ordinary native helper opens it.
        (d.runtime/'centeral').symlink_to(runtime/'centeral',target_is_directory=True)
        client=root/'client';client.mkdir(mode=0o700);proof_dir=client/'proof';proof_dir.mkdir(mode=0o700);proof=proof_dir/'linked.json'
        env=dict(d.env,MYFM_PRIVATE_DND_ROOT=str(root),MYFM_LINKED_OBSERVE_PATH=str(proof),MYFM_LINKED_OBSERVE_TASKS="1",MYFM_TEST_TRASH_HOME_ONLY='1',WAYLAND_DEBUG='client')
        for key,name in [('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')]:
            target=client/name;target.mkdir(mode=0o700);env[key]=str(target)
        operation=client/'data/myfm/linked-browse-operation.json';operation.parent.mkdir(mode=0o700)
        require(not state.exists() and not state.is_symlink(),'fresh external operation receipt path');state.symlink_to(operation)
        local=client/'local';local.mkdir(mode=0o700);(local/'owned-local-marker').write_text('owned')
        proc=d.launch([exe,str(local),'--linked-typed-observe'],env,'linked-ui')
        ident=wait(lambda:next(iter(d.windows()),None),'actual MyFM window',10);d.ipc('focus',id=ident)
        def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False);time.sleep(.035)
        def mod(code,keycode):d.ipc('key',code=code,pressed=True);key(keycode);d.ipc('key',code=code,pressed=False)
        def observation():
            require(proc.poll() is None,'normal GUI terminated early')
            try:return json.loads(proof.read_text())
            except (FileNotFoundError,json.JSONDecodeError):return None
        def obs(predicate,label,timeout=22):return wait(lambda:o if (o:=observation()) and predicate(o) else None,label,timeout)
        def click(point,button=272,count=1):
            w=d.windows()[ident];x,y=point;d.ipc('pointer',x=w['rect'][0]+x,y=w['rect'][1]+y);time.sleep(.04)
            for _ in range(count):d.ipc('button',code=button,pressed=True);time.sleep(.045);d.ipc('button',code=button,pressed=False);time.sleep(.08)
        def row(o,kind=None,name=None):return next((r for r in o['rows'] if (kind is None or r['kindName']==kind) and (name is None or r['name']==name)),None)
        def activate(o,entry):
            require(entry and len(entry['point'])==2,'visible actual linked row');w=d.windows()[ident];require(list(w['rect'][2:])==[o['width'],o['height']],'matching actual Qt/compositor geometry');click(entry['point'],count=2)
        time.sleep(.5);mod(29,20) # second ordinary local tab; linked tab can later close while GUI remains alive
        mod(29,38);mod(29,30) # Ctrl+L, Ctrl+A
        for code in (32,18,47,23,46,18,31):key(code) # devices
        mod(42,39);key(53);key(28) # :/ Enter
        expect_wake=os.environ.get('MYFM_UI_EXPECT_WAKE')=='1';peer_kind=1 if expect_wake else 0
        roots=obs(lambda o:o['path']==str(local) and any(x['kind']==peer_kind for x in o['sidebar']),'actual sidebar roster, local page retained')
        require(not roots['rows'] and all(x['route']!='devices:/' for x in roots['sidebar']),'no redundant Devices page or row')
        place=next((x for x in roots['sidebar'] if x['kind']==peer_kind),None)
        require(place and place['selectable'] and len(place['point'])==2,'actual selectable sidebar peer')
        if expect_wake:require(len(roots['sidebar'])==1 and roots['pane']==0 and 'Connected' in place['tip'],'one connected peer initially without reviewed root catalog lease')
        click(place['point']) # sole user-selected peer Open: no extra F5
        peer=obs(lambda o:o['path']!='devices:/' and row(o,'reviewed-export') is not None,'actual reviewed export row')
        activate(peer,row(peer,'reviewed-export'));opened=obs(lambda o:len(o['rows'])==70 and o['pane']>0 and row(o,'directory','owned-dir') is not None,'actual 70 reviewed root rows')
        original=opened['pane'];catalog=opened['catalog'];root_path=opened['path'];require(operation.is_file(),'actual GUI durable operation state')
        activate(opened,row(opened,'directory','owned-dir'));nested=obs(lambda o:o['path']!=root_path and row(o,'file','owned-nested.bin') is not None,'actual retained nested child')
        require(nested['pane']==original and nested['catalog']==catalog,'nested route reopened requester/catalog')
        mod(56,105);back=obs(lambda o:o['path']==root_path and len(o['rows'])==70,'actual Back to reviewed root');require(back['pane']==original and back['catalog']==catalog,'Back reopened requester/catalog')
        file=row(back,'file','owned-source.bin');require(file is not None,'actual selected source file')
        if not file['point']:
            visible=next(r for r in back['rows'] if r['point']);click(visible['point']);key(107) # End scroll actual grid
            back=obs(lambda o:o['path']==root_path and (r:=row(o,'file','owned-source.bin')) is not None and r['point'],'actual selected file visible');file=row(back,'file','owned-source.bin')
        log=root/'linked-ui.log';before=log.stat().st_size;click(file['point'],button=273)
        wait(lambda:b'get_popup(' in log.read_bytes()[before:],'actual native Properties context popup',4);key(102);key(108);key(28) # Home, Down, Enter: exact current Copy, Properties, Refresh menu
        inspected=obs(lambda o:'owned-source.bin' in o['status'] and '70001 bytes' in o['status'],'actual exact Stat receipt');require(inspected['pane']==original and inspected['catalog']==catalog,'Stat reopened requester/catalog')
        # The original retained session and its displayed file receipt are
        # copied by genuine native input. Neither a second Open nor a new
        # selection by display label is needed after the source tab closes.
        file=row(inspected,'file','owned-source.bin');require(file and file['point'],'actual selected source file still visible')
        click(file['point']);mod(29,46)
        copied=obs(lambda o:'Copied 1 linked file' in o['status'],'actual original linked clipboard admitted')
        require(copied['pane']==original and copied['catalog']==catalog,'Copy reopened original session')
        durable_original=operation.read_bytes()
        mod(29,17)
        obs(lambda o:o['path']==str(local),'linked tab closed, ordinary local tab remains')
        require(proc.poll() is None and ident in d.windows(),'linked tab closed, ordinary local tab remains')
        mod(29,47)
        destination=local/'owned-source.bin';expected=bytes(i%251 for i in range(70001))
        wait(lambda:destination.is_file() and destination.read_bytes()==expected,'actual encrypted copy bytes in local destination',22)
        terminal=obs(lambda o:o.get('task',{}).get('active')==0 and o['task'].get('state')==4,'actual original local copy settled',12)
        require(terminal['task']['done']==1 and terminal['task']['total']==1,'actual one committed file')
        require(not list(local.glob('.myfm-linked-*')),'actual local stage retired after original source cleanup')
        require(operation.read_bytes()==durable_original,'no second original operation allocated')
        # Replace the native clipboard with a selected local address text.
        # This releases only the original clipboard-held session; the
        # independent native host test must observe exact terminal ACK/Close.
        mod(29,38);mod(29,30);mod(29,46);key(1)
        mod(29,16);proc.wait(timeout=10);require(proc.returncode==0,'normal GUI graceful exit')
        require(destination.read_bytes()==expected,'actual local byte identity remains after closure')
        print(('QT_ACTUAL_MYFM_ENCRYPTED_WAKE_COPY_PASS' if expect_wake else 'QT_ACTUAL_MYFM_ENCRYPTED_COPY_PASS')+' rows=70 nested/back/stat=yes same_pane=yes bytes=70001 sha256='+hashlib.sha256(expected).hexdigest(),flush=True)
    finally:d.close()
if __name__=='__main__':main()
