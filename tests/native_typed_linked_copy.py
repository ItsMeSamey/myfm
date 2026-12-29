#!/usr/bin/python3
"""Private actual normal MyFM linked browse UI; no test helper override.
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
    require(len(sys.argv)==3,'exact delay stage and baseline/fixed expectation')
    stage,expected=sys.argv[1:];require(stage in ('copy','revoke','cancel','partial') and expected=='fixed','valid owned test case')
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
        # Same private network namespace, same original owned Provider endpoint.
        # Do not read/copy the endpoint token; ordinary native helper opens it.
        client=root/'client';client.mkdir(mode=0o700);proof_dir=client/'proof';proof_dir.mkdir(mode=0o700);proof=proof_dir/'linked.json'
        env=dict(d.env,MYFM_DELAY_STAGE="copy_read" if stage=="cancel" else stage,MYFM_PRIVATE_DND_ROOT=str(root),MYFM_LINKED_OBSERVE_PATH=str(proof),MYFM_TEST_TRASH_HOME_ONLY='1',WAYLAND_DEBUG='client')
        if stage in ('cancel','partial'):env['MYFM_LINKED_OBSERVE_TASKS']='1'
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
        time.sleep(.5);mod(29,20) # second local tab; source tab can close while clipboard remains
        mod(29,38);mod(29,30) # Ctrl+L, Ctrl+A
        for code in (32,18,47,23,46,18,31):key(code) # devices
        mod(42,39);key(53);key(28) # :/ Enter
        roots=obs(lambda o:o['path']=='devices:/' and row(o,0) is not None,'actual linked catalog root')
        activate(roots,row(roots,0,'Same ('+hashlib.sha256(('b'*64).encode()).hexdigest()[:8]+')'));peer=obs(lambda o:o['path']!='devices:/' and row(o,2) is not None,'actual reviewed export row')
        log=runtime/'helper.jsonl'
        def events():return [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
        activate(peer,row(peer,2));opened=obs(lambda o:o['pane']>0 and row(o,4,'alpha.bin') is not None and row(o,4,'beta.bin') is not None,'actual two linked files')
        original_pids={e['pid'] for e in events() if e['kind']=='open'};require(len(original_pids)==1,'one original Open');pid=next(iter(original_pids))
        # Genuine multi-selection, then Copy: no source command yet.
        alpha=row(opened,4,'alpha.bin');beta=row(opened,4,'beta.bin');click(alpha['point']);d.ipc('key',code=29,pressed=True);click(beta['point']);d.ipc('key',code=29,pressed=False);mod(29,46) # Ctrl+C
        time.sleep(.2);require(not any(e['kind']=='open_copy' for e in events()),'Copy performs no remote work before Paste')
        mod(29,17) # close original source tab, old local tab remains
        time.sleep(.35);require(proc.poll() is None and Path('/proc',str(pid)).exists(),'clipboard retains exact original after source tab close')
        if stage=='revoke':(runtime/'revoke').touch(exist_ok=False)
        if stage=='cancel':(runtime/'armed').touch(exist_ok=False)
        mod(29,47) # Ctrl+V
        expected_files={'alpha.bin':b'owned-alpha\x00\xff','beta.bin':b'owned-beta\x00\x80'}
        if stage=='cancel':
            wait(lambda:any(e['kind']=='held_copy_read' for e in events()),'original actual read held before result',5)
            report=obs(lambda o:o['path']==str(local) and o.get('task',{}).get('active')==1 and len(o['task']['button'])==2,'actual local task badge')
            click(report['task']['button'])
            report=obs(lambda o:len(o.get('task',{}).get('cancel',[]))==2,'actual native task popup Cancel target',5)
            click(report['task']['cancel'])
            wait(lambda:not Path('/proc',str(pid)).exists(),'cancel retired original source helper',7)
            terminal=obs(lambda o:o.get('task',{}).get('active')==0 and o['task'].get('state') in (5,6),'actual terminal task state',6)
            require(terminal['task']['done']==0,'no invented committed count')
            require(not any((local/name).exists() for name in expected_files),'cancel before held range produced no final file')
            journals=list(local.glob('.myfm-linked-*/journal.json'));require(len(journals)==1,'exact durable original partial retained')
            receipt=json.loads(journals[0].read_text());require(receipt['phase']=='receiving' and receipt['durable_offset']==0,'known partial prefix, no falsely committed journal')
            require(receipt['identity']['item'] in ('file1','file2'),'original selected file identity')
            before=len([e for e in events() if e['kind']=='open_copy']);require(before==1,'one original source open')
            key(1);mod(29,47);time.sleep(.5);require(len([e for e in events() if e['kind']=='open_copy'])==before,'cancelled uncertain clipboard never replayed')
        elif stage=='partial':
            wait(lambda:len([e for e in events() if e['kind']=='open_copy'])==2,'first original copied and second original OpenCopy denied',8)
            wait(lambda:not Path('/proc',str(pid)).exists(),'partial group original helper retired',7)
            terminal=obs(lambda o:o.get('task',{}).get('active')==0 and o['task'].get('state')==5,'actual terminal partial failure',6)
            require(terminal['task']['done']==1 and terminal['task']['total']==2,'exact one of two committed')
            opens=[e for e in events() if e['kind']=='open_copy'];closed=[e for e in events() if e['kind']=='close_copy']
            require(len(closed)==1 and closed[0]['item']==opens[0]['item'] and opens[0]['item']!=opens[1]['item'],'first exact source retired, second denied before publication')
            first={'file1':'alpha.bin','file2':'beta.bin'}[opens[0]['item']];second={'file1':'alpha.bin','file2':'beta.bin'}[opens[1]['item']]
            require((local/first).is_file() and (local/first).read_bytes()==expected_files[first] and not (local/second).exists(),'exact first final only')
            require(not list(local.glob('.myfm-linked-*/journal.json')),'first settled original journal removed; no second source admitted journal')
            key(1);mod(29,47);time.sleep(.5);require(len([e for e in events() if e['kind']=='open_copy'])==2,'invalid original group clipboard never replayed')
        elif stage=='revoke':
            wait(lambda:any(e['kind']=='open_copy' for e in events()),'actual revoked original OpenCopy',5)
            wait(lambda:not Path('/proc',str(pid)).exists(),'revoked exact original retired',5)
            require(not any((local/name).exists() for name in expected_files),'revoked source produced no final file')
            before=len([e for e in events() if e['kind']=='open_copy']);mod(29,47);time.sleep(.5);require(len([e for e in events() if e['kind']=='open_copy'])==before,'revoked clipboard no replay')
        else:
            def verified(dest):return all((dest/name).is_file() and (dest/name).read_bytes()==data for name,data in expected_files.items())
            wait(lambda:verified(local),'actual two files copied to local destination',8)
            wait(lambda:len([e for e in events() if e['kind']=='close_copy'])==2,'actual two source token cleanup receipts',5)
            before=len([e for e in events() if e['kind']=='open_copy']);mod(29,47);time.sleep(.7)
            require(before==2 and len([e for e in events() if e['kind']=='open_copy'])==before,'existing destination conflict before any source OpenCopy');require(verified(local),'no overwrite')
            # Dismiss any actual conflict dialog, then replace clipboard with normal address text.
            key(1);mod(29,38);mod(29,30);mod(29,46);key(1)
            wait(lambda:any(e['pid']==pid and e['kind']=='close' for e in events()),'original session Close after clipboard replacement',5)
            wait(lambda:not Path('/proc',str(pid)).exists(),'original helper joined after clipboard replacement',5)
            require(len({e['pid'] for e in events() if e['kind']=='open'})==1,'no new session or replay')
        mod(29,16);proc.wait(timeout=10);require(proc.returncode==0,'normal GUI graceful exit')
        print('QT_ACTUAL_TYPED_GUI_COPY_PASS',stage,flush=True)
    finally:d.close()
if __name__=='__main__':main()
