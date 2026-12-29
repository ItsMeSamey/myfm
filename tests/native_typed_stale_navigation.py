#!/usr/bin/python3
"""Private actual MyFM Wayland navigation with a delayed synthetic typed helper.
The runner binds only owned fixture files and exact supplied GUI/core/WM bytes;
no live endpoint, account, user files, or application helper override is used.
"""
from qa_bundle import install_gui
import hashlib,json,os,pathlib,re,shutil,stat,subprocess,sys,time
from pathlib import Path

def require(condition,reason):
    if not condition:raise AssertionError(reason)

def sha(path):
    with open(path,'rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()

def main():
    require(len(sys.argv)==3,'exact delay stage and baseline/fixed expectation')
    stage,expected=sys.argv[1:];require(stage in ('catalog','open','list','accepted') and expected in ('baseline','fixed'),'valid owned test case')
    runtime=Path('/f');require(runtime.is_dir() and stat.S_IMODE(runtime.stat().st_mode)==0o700 and runtime.stat().st_uid==os.getuid(),'owned runtime identity')
    helper=Path('/code/helper');require(sha(helper)==sha('/usr/bin/centeral-folders'),'exact owned helper bind')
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
        # All input and helper state remain in the private fixture namespace.
        client=root/'client';client.mkdir(mode=0o700);proof_dir=client/'proof';proof_dir.mkdir(mode=0o700);proof=proof_dir/'linked.json'
        env=dict(d.env,MYFM_DELAY_STAGE=stage,MYFM_PRIVATE_DND_ROOT=str(root),MYFM_LINKED_OBSERVE_PATH=str(proof),MYFM_TEST_TRASH_HOME_ONLY='1',WAYLAND_DEBUG='client')
        for key,name in [('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')]:
            target=client/name;target.mkdir(mode=0o700);env[key]=str(target)
        operation=client/'data/myfm/linked-browse-operation.json';operation.parent.mkdir(mode=0o700)
        local=client/'local';local.mkdir(mode=0o700);(local/'owned-local-marker').write_text('owned')
        (client/'home'/'owned-home-marker').write_text('local')
        # Audit actual core scans; all work delegated to exact packaged core.
        worker.write_text('''#!/usr/bin/python3\nimport os,sys,json,time\nassert sys.argv[1]=='--core';sys.argv.pop(1)\nwith open('/f/local.jsonl','a') as f:f.write(json.dumps(dict(args=sys.argv[1:],time=time.monotonic()))+'\\n')\nos.execv('/code/myfm-core',['/code/myfm-core','--core',*sys.argv[1:]])\n''');worker.chmod(0o700)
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
        def row(o,kind=None,name=None):return next((r for r in o['rows'] if (kind is None or r['kind']==kind) and (name is None or r['name']==name)),None)
        def activate(o,entry):
            require(entry and len(entry['point'])==2,'visible actual linked row');w=d.windows()[ident];require(list(w['rect'][2:])==[o['width'],o['height']],'matching actual Qt/compositor geometry');click(entry['point'],count=2)
        time.sleep(.5)
        mod(29,38);mod(29,30) # Ctrl+L, Ctrl+A
        for code in (32,18,47,23,46,18,31):key(code) # devices
        mod(42,39);key(53);key(28) # :/ Enter
        roots=obs(lambda o:o['path']=='devices:/' and row(o,0) is not None,'actual linked catalog root')
        activate(roots,row(roots,0,'Same ('+hashlib.sha256(('b'*64).encode()).hexdigest()[:8]+')'));peer=obs(lambda o:o['path']!='devices:/' and row(o,2) is not None,'actual reviewed export row')
        log=runtime/'helper.jsonl'
        def events():return [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
        if stage=='accepted':
            activate(peer,row(peer,2));opened=obs(lambda o:o['pane']>0 and row(o,3) is not None and row(o,4,'File') is not None,'actual reviewed root')
            serial=opened['pane'];root_path=opened['path'];catalog=opened['catalog']
            activate(opened,row(opened,3));nested=obs(lambda o:o['path']!=root_path and row(o,3,'Other') is not None,'actual retained nested child')
            require(nested['pane']==serial and nested['catalog']==catalog,'same accepted original child route')
            mod(56,105);back=obs(lambda o:o['path']==root_path and row(o,4,'File') is not None,'actual Back to accepted root')
            require(back['pane']==serial and back['catalog']==catalog,'same accepted original Back route')
            file=row(back,4,'File');before=(root/'linked-ui.log').stat().st_size;click(file['point'],button=273)
            wait(lambda:b'get_popup(' in (root/'linked-ui.log').read_bytes()[before:],'actual native Properties popup',4);key(102);key(28)
            inspected=obs(lambda o:'File' in o['status'] and ' bytes' in o['status'],'actual Stat on accepted original');require(inspected['pane']==serial,'same original Stat')
            original_pids={e['pid'] for e in events() if e['kind']=='open'};require(len(original_pids)==1,'one original Open')
            pid=next(iter(original_pids));require(Path('/proc',str(pid)).exists(),'accepted current lease alive')
            mod(29,16);proc.wait(timeout=10);require(proc.returncode==0,'normal GUI graceful exit')
            wait(lambda:not Path('/proc',str(pid)).exists(),'accepted original retired on explicit close',4)
            print('QT_ACTUAL_TYPED_ACCEPTED_PASS same original nested Back Stat and Close',flush=True)
            return
        (runtime/'armed').touch(exist_ok=False)
        activate(peer,row(peer,2));held=wait(lambda:next((x for x in events() if x['kind']=='held_'+stage),None),'actual delayed original '+stage,8)
        # Genuine sidebar Home pointer while the new typed original is held.
        click((60,73))
        home=wait(lambda:next((x for x in [json.loads(v) for v in (runtime/'local.jsonl').read_text().splitlines()] if x['args']==['scan',str(client/'home')] and x['time']>held['time']),None),'actual local Home scan',4)
        require(home['time']-held['time']<2.5,'Home must supersede before delayed result')
        wait(lambda:any(x['pid']==held['pid'] and x['kind']=='released_'+stage for x in events()),'actual original delayed reply released',4)
        time.sleep(1.1)
        original=[x['kind'] for x in events() if x['pid']==held['pid']];alive=Path('/proc',str(held['pid'])).exists()
        print('ACTUAL_TYPED_STALE',dict(stage=stage,expected=expected,home_ms=round((home['time']-held['time'])*1000),original=original,alive=alive),flush=True)
        if expected=='baseline':
            require('request' in original and alive,'old obsolete root retained, List dispatched')
        else:
            require('close' in original and not alive,'exact original Close and child join')
            if stage=='catalog':require('open' not in original and 'request' not in original,'no obsolete Open or List')
            if stage=='open':require('open' in original and 'request' not in original,'known Open retired, no List')
            if stage=='list':require('request' in original and 'ack' in original and original.count('request')==1,'exact started List ACK, no next page')
        mod(29,16);proc.wait(timeout=10);require(proc.returncode==0,'normal GUI graceful exit')
        print('QT_ACTUAL_TYPED_STALE_PASS',flush=True)
    finally:d.close()
if __name__=='__main__':main()
