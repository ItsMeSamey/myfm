#!/usr/bin/python3
"""Private actual MyFM GUI with owned current native MySync ABI fixture.
The real product maps the exact test-scoped C ABI in a private PID/mount/net
namespace. Physical MyWM pointer/key input and gated read-only observer are
unchanged. No retired helper executable or real user endpoint/data.
"""
from qa_bundle import install_gui
import hashlib,json,os,pathlib,re,shutil,stat,subprocess,sys,time
from pathlib import Path

def require(condition,reason):
    if not condition:raise AssertionError(reason)

def sha(path):
    with open(path,'rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()

def main():
    require(len(sys.argv)==3,'stage and baseline/fixed expectation')
    stage,expected=sys.argv[1:];require(stage in ('readiness','wake','starting','rapid','advertised') and expected=='fixed','valid owned test case')
    runtime=Path('/f');require(runtime.is_dir() and stat.S_IMODE(runtime.stat().st_mode)==0o700 and runtime.stat().st_uid==os.getuid(),'owned runtime identity')
    native=Path('/code/native/libmysync.so.1');require(native.is_file() and sha(native)==os.environ['MYFM_UI_NATIVE_SHA'],'exact owned native ABI fixture')
    require(not os.access('/usr/bin/centeral-folders',os.X_OK),'no retired helper executable')
    require(not any(Path(p).exists() for p in ('/dev/dri','/dev/nvidiactl','/dev/snd','/dev/bus/usb','/dev/fuse')),'private device namespace')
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
        # Same private network namespace, exact native fixture only.
        # No user endpoint token or obsolete helper process.
        client=root/'client';client.mkdir(mode=0o700);proof_dir=client/'proof';proof_dir.mkdir(mode=0o700);proof=proof_dir/'linked.json'
        env=dict(d.env,LD_LIBRARY_PATH='/code/native',MYFM_FIXTURE_REVIEW_MODE='gui-typed-readiness',MYFM_FIXTURE_LOG_ROOT=str(runtime),MYFM_PEER_FIXTURE_STAGE=stage,MYFM_PEER_FIXTURE_STALE_AD='1' if stage=='advertised' else '0',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_LINKED_OBSERVE_PATH=str(proof),MYFM_LINKED_OBSERVE_TASKS='1',MYFM_TEST_TRASH_HOME_ONLY='1',WAYLAND_DEBUG='client')
        for key,name in [('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')]:
            target=client/name;target.mkdir(mode=0o700);env[key]=str(target)
        operation=client/'data/myfm/linked-browse-operation.json';operation.parent.mkdir(mode=0o700)
        local=client/'local';local.mkdir(mode=0o700);(local/'owned-local-marker').write_text('owned')
        (client/'home'/'owned-home-marker').write_text('local')
        # Audit actual core scans; all work delegated to exact packaged core.
        worker.write_text('''#!/usr/bin/python3\nimport os,sys,json,time\nassert sys.argv[1]=='--core';sys.argv.pop(1)\nwith open('/f/local.jsonl','a') as f:f.write(json.dumps(dict(args=sys.argv[1:],time=time.monotonic()))+'\\n')\nos.execv('/code/myfm-core',['/code/myfm-core','--core',*sys.argv[1:]])\n''');worker.chmod(0o700)
        proc=d.launch([exe,str(local),'--linked-typed-observe'],env,'linked-ui')
        ident=wait(lambda:next(iter(d.windows()),None),'actual MyFM window',10);d.ipc('focus',id=ident)
        maps=Path(f'/proc/{proc.pid}/maps').read_text();require('/code/native/libmysync.so.1' in maps and not any('libmysync' in line and '/code/native/libmysync.so.1' not in line for line in maps.splitlines()),'actual one exact current native library mapped')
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
        def reviewed_empty(o):return [(r['kindName'],r['name']) for r in o['rows']]==[('device-files','Device files')]
        def reviewed_ready(o):return sorted((r['kindName'],r['name']) for r in o['rows'])==[('device-files','Device files'),('reviewed-export','Shared')]
        def activate(o,entry):
            require(entry and len(entry['point'])==2,'visible actual linked row');w=d.windows()[ident];require(list(w['rect'][2:])==[o['width'],o['height']],'matching actual Qt/compositor geometry');click(entry['point'],count=2)
        time.sleep(.5);mod(29,20) # second local tab; source tab can close while clipboard remains
        mod(29,38);mod(29,30) # Ctrl+L, Ctrl+A
        for code in (32,18,47,23,46,18,31):key(code) # devices
        mod(42,39);key(53);key(28) # :/ Enter
        roots=obs(lambda o:o['path']==str(local) and any(x['name']=='Setup' for x in o['sidebar']),'actual sidebar roster and unchanged local page')
        require(not roots['rows'] and all(x['route']!='devices:/' for x in roots['sidebar']),'no redundant Devices page')
        setup=next(x for x in roots['sidebar'] if x['name']=='Setup')
        require(setup['kind']==(0 if stage=='advertised' else 1),'exact connected setup identity/readiness')
        log=runtime/'native-peer.jsonl'
        def events():return [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
        def wakes():return [e['item'] for e in events() if e['kind']=='wake_device']
        if stage=='wake':
            (runtime/'stale').touch(exist_ok=False)
            mod(29,38);mod(29,30)
            for code in (32,18,47,23,46,18,31):key(code)
            mod(42,39);key(53);key(28)
            wait(lambda:not (runtime/'stale').exists(),'failed catalog fixture consumed',5)
            # This real app keeps its prior roster rather than claiming offline.
            stale=obs(lambda o:o['path']==str(local) and any(x['name']=='Setup' and 'Last seen connected' in x['tip'] for x in o['sidebar']),'last known exact sidebar roster after catalog failure')
            key(1) # dismiss ordinary nonfatal operation error, if present
            setup=next(x for x in stale['sidebar'] if x['name']=='Setup')

        if stage=='readiness':
            place=next((x for x in roots['sidebar'] if x['name']=='Setup'),None);require(place and place['selectable'] and len(place['point'])==2 and 'Connected' in place['tip'],'actual connected selectable sidebar row');click(place['point'])
        else:require(setup['selectable'] and len(setup['point'])==2,'actual exact sidebar target');click(setup['point'])
        if stage!='readiness':
            wait(lambda:wakes()==['e'*64],'exact one authenticated selected peer wake',5)
            if stage in ('wake','advertised'):(runtime/'ready').touch(exist_ok=False)
            if stage=='rapid':
                place=next((x for x in roots['sidebar'] if x['name']=='Setup'),None);require(place and place['point'],'actual same peer sidebar target')
                click(place['point']) # actual rapid second explicit activation while first wake settles
            settled=obs(lambda o:(o['path'].startswith('devices:/Renamed') and reviewed_ready(o)) if stage in ('wake','advertised') else (o['path']=='devices:/Setup' and reviewed_empty(o) and 'starting' in o['status'].lower()),'fresh catalog readiness after wake',12)
            require(settled['pane']==0 and wakes()==['e'*64],'no read/session grant or repeated wake')
            require(len(wakes())==1,'one selected device wake only')
            if stage=='starting':
                # Actual tab restoration is not a new selected-peer wake.
                mod(29,15);obs(lambda o:o['path']==str(local),'actual passive switch to other local tab');mod(29,15)
                obs(lambda o:o['path']=='devices:/Setup' and reviewed_empty(o),'actual passive tab restoration to same peer without reviewed export')
                time.sleep(.5);require(wakes()==['e'*64],'passive refresh did not dispatch wake')
            require(not any(e['kind'] in ('open','request') for e in events()),'no reviewed Open or List on peer-only route')
            print('NATIVE_TYPED_PEER_WAKE_PASS',stage,'actual pointer, exact same stable peer, one wake, bounded catalog only')
            return
        empty=obs(lambda o:o['path']=='devices:/Setup' and reviewed_empty(o) and o['status']=='Connected · shared folders not available. Peer wake unsupported.','connected setup has only independent Device files, no reviewed export, exact unsupported wake')
        require(empty['pane']==0,'no unreviewed Open session')
        require(wakes()==['e'*64],'one actual native unsupported selected-peer wake')
        require(sum(e['kind']=='catalog' for e in events())>=2,'actual selected device requested fresh catalog')
        (runtime/'ready').touch(exist_ok=False)
        key(63) # F5: selected device now announces reviewed root, name changed
        settled=obs(lambda o:o['path']!='devices:/Setup' and reviewed_ready(o),'refresh same exact device after alias change')
        require(settled['path'].startswith('devices:/Renamed'),'exact device, not same-name peer')
        require(not any(e['kind']=='open' for e in events()),'catalog-only setup and refresh')
        print('NATIVE_TYPED_PEER_READINESS_PASS actual physical sidebar click, no reviewed export initially, F5 refresh same stable device, no permissionless Open')
    finally:d.close()
if __name__=='__main__':main()
