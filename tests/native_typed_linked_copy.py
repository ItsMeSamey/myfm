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
    require(len(sys.argv)==3,'exact delay stage and baseline/fixed expectation')
    stage,expected=sys.argv[1:];require(stage in ('copy','revoke','cancel','partial','open','open-cancel','open-no-handler') and expected=='fixed','valid owned test case')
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
        env=dict(d.env,LD_LIBRARY_PATH='/code/native',MYFM_FIXTURE_REVIEW_MODE='gui-typed-copy',MYFM_FIXTURE_LOG_ROOT=str(runtime),MYFM_DELAY_STAGE="copy_read" if stage in ("cancel","open-cancel") else stage,MYFM_PRIVATE_DND_ROOT=str(root),MYFM_LINKED_OBSERVE_PATH=str(proof),MYFM_TEST_TRASH_HOME_ONLY='1',WAYLAND_DEBUG='client')
        if stage in ('cancel','partial','open','open-cancel','open-no-handler'):env['MYFM_LINKED_OBSERVE_TASKS']='1'
        for key,name in [('HOME','home'),('XDG_CONFIG_HOME','config'),('XDG_DATA_HOME','data'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','tmp')]:
            target=client/name;target.mkdir(mode=0o700);env[key]=str(target)
        preview_receipt=client/'opened.json';started=client/'handler-started';release=client/'handler-release'
        if stage in ('open','open-cancel','open-no-handler'):
            apps=client/'data/applications';apps.mkdir();(client/'data/mime').symlink_to('/usr/share/mime',target_is_directory=True)
            env.update(XDG_DATA_DIRS=str(client/'no-system-data'),XDG_CONFIG_DIRS=str(client/'no-system-config'))
            if stage!='open-no-handler':
                recorder=client/'preview-recorder'
                recorder.write_text('#!/usr/bin/python3\nimport pathlib,sys,json,time\np=pathlib.Path(sys.argv[1]);pathlib.Path('+repr(str(started))+').touch(exist_ok=False)\nend=time.monotonic()+8\nwhile not pathlib.Path('+repr(str(release))+').exists():\n if time.monotonic()>=end:raise TimeoutError("owned handler release")\n time.sleep(.025)\nr=pathlib.Path('+repr(str(preview_receipt))+');t=r.with_suffix(".new");t.write_text(json.dumps({"name":p.name,"bytes":p.read_bytes().hex(),"path":str(p),"private":p.is_relative_to(pathlib.Path('+repr(str(client/'tmp'))+'))}));t.replace(r)\n');recorder.chmod(0o700)
                (apps/'recorder.desktop').write_text('[Desktop Entry]\nType=Application\nName=Preview fixture\nExec='+str(recorder)+' %F\nMimeType=application/octet-stream;\n')
                (apps/'mimeinfo.cache').write_text('[MIME Cache]\napplication/octet-stream=recorder.desktop;\n')
                (client/'config/mimeapps.list').write_text('[Default Applications]\napplication/octet-stream=recorder.desktop;\n')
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
        def activate(o,entry):
            require(entry and len(entry['point'])==2,'visible actual linked row');w=d.windows()[ident];require(list(w['rect'][2:])==[o['width'],o['height']],'matching actual Qt/compositor geometry');click(entry['point'],count=2)
        time.sleep(.5);mod(29,20) # second local tab; source tab can close while clipboard remains
        mod(29,38);mod(29,30) # Ctrl+L, Ctrl+A
        for code in (32,18,47,23,46,18,31):key(code) # devices
        mod(42,39);key(53);key(28) # :/ Enter
        roots=obs(lambda o:o['path']==str(local) and any(x['kind']==0 for x in o['sidebar']),'actual sidebar roster, local page retained')
        require(not roots['rows'] and all(x['route']!='devices:/' for x in roots['sidebar']),'no redundant Devices page or row')
        selected='Same ('+hashlib.sha256(('b'*64).encode()).hexdigest()[:8]+')'
        other='Same ('+hashlib.sha256(('d'*64).encode()).hexdigest()[:8]+')'
        duplicate_rows=[x for x in roots['sidebar'] if x['name'] in (selected,other)]
        require(len(duplicate_rows)==2 and {x['name'] for x in duplicate_rows}=={selected,other} and len({x['route'] for x in duplicate_rows})==2,'actual two distinct same-name authenticated peers')
        place=next((x for x in roots['sidebar'] if x['name']==selected),None)
        require(place and place['selectable'] and len(place['point'])==2,'exact distinct selected sidebar peer')
        click(place['point']);peer=obs(lambda o:o['path']!='devices:/' and row(o,'reviewed-export') is not None,'actual reviewed export row')
        log=runtime/'native-peer.jsonl'
        def events():return [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []
        activate(peer,row(peer,'reviewed-export'));opened=obs(lambda o:o['pane']>0 and row(o,'file','alpha.bin') is not None and row(o,'file','beta.bin') is not None,'actual two linked files')
        original_sessions={e['session'] for e in events() if e['kind']=='open'};require(len(original_sessions)==1,'one original native Open');session=next(iter(original_sessions))
        if stage in ('open','open-cancel','open-no-handler'):
            alpha=row(opened,'file','alpha.bin')
            if stage=='open-cancel':(runtime/'armed').touch(exist_ok=False)
            click(alpha['point']);key(28)
            if stage=='open-cancel':
                wait(lambda:any(e['kind']=='held_copy_read' for e in events()),'genuine original preview read held',5)
                report=obs(lambda o:o.get('task',{}).get('active')==1 and len(o['task']['button'])==2,'actual preview cancel task button')
                wire=root/'linked-ui.log';prior=wire.read_bytes();popup_start=len(prior)
                focus=re.findall(rb'wl_keyboard#(\d+)\.enter\(\d+, wl_surface#(\d+),',prior)
                require(bool(focus),'actual original keyboard focus');keyboard,top_surface=focus[-1]
                shells=re.findall(rb'get_xdg_surface\(new id xdg_surface#(\d+), wl_surface#'+top_surface+rb'\)',prior)
                require(len(shells)==1 and b'xdg_surface#'+shells[0]+b'.get_toplevel(' in prior,'actual original toplevel surface');top_shell=shells[0]
                click(report['task']['button'])
                report=obs(lambda o:len(o.get('task',{}).get('cancel',[]))==2,'actual preview cancel action')
                popup_wire=wire.read_bytes()[popup_start:]
                popups=re.findall(rb'xdg_surface#(\d+)\.get_popup\(new id xdg_popup#(\d+), xdg_surface#'+top_shell+rb',',popup_wire)
                require(len(popups)==1,'actual one task popup on original toplevel');popup_shell,popup_id=popups[0]
                surfaces=re.findall(rb'get_xdg_surface\(new id xdg_surface#'+popup_shell+rb', wl_surface#(\d+)\)',popup_wire)
                require(len(surfaces)==1 and b'xdg_popup#'+popup_id+b'.grab(' in popup_wire,'actual task popup grab')
                require(re.search(rb'wl_keyboard#'+keyboard+rb'\.enter\(\d+, wl_surface#'+surfaces[0]+rb',',popup_wire) is not None,'actual task popup keyboard focus')
                click(report['task']['cancel'])
                wait(lambda:any(e['session']==session and e['kind']=='free' for e in events()),'exact original preview transport retired',7)
                obs(lambda o:o.get('task',{}).get('active')==0 and o['task'].get('state') in (5,6),'actual terminal preview cancellation/failure')
                require(not started.exists() and not preview_receipt.exists() and not list((client/'tmp').rglob('alpha.bin')),'cancelled preview never published/launched')
                # The real task menu retains its keyboard grab even after the cancelled row settles.
                # Dismiss that exact owned popup, prove focus returned, then use unchanged normal Ctrl+Q.
                close_start=wire.stat().st_size;key(1)
                def retired_popup():
                    after=wire.read_bytes()[close_start:]
                    return b'xdg_popup#'+popup_id+b'.destroy()' in after and re.search(rb'wl_keyboard#'+keyboard+rb'\.enter\(\d+, wl_surface#'+top_surface+rb',',after) is not None
                wait(retired_popup,'actual task popup dismissed and keyboard returned to original toplevel',5)
            elif stage=='open-no-handler':
                terminal=obs(lambda o:o.get('task',{}).get('active')==0 and 'No default application for this preview' in o['status'],'actual no-handler terminal error')
                require(terminal['task']['state']==5 and not started.exists() and not preview_receipt.exists(),'no actual handler launched')
                wait(lambda:not list((client/'tmp').rglob('alpha.bin')),'unused private no-handler lease cleanup',5)
                require(len([e for e in events() if e['kind']=='close_copy'])==1,'actual source settled before no-handler denial')
            else:
                wait(lambda:started.exists(),'actual native default handler process started',8)
                require(not preview_receipt.exists(),'handler deliberately has not read preview')
                mod(29,15);obs(lambda o:o['path']==str(local),'actual local tab after native handoff')
                release.touch(exist_ok=False)
                result=wait(lambda:json.loads(preview_receipt.read_text()) if preview_receipt.exists() else None,'delayed real handler read exact typed bytes after tab switch',8)
                require(result['name']=='alpha.bin' and result['bytes']==b'owned-alpha\x00\xff'.hex() and result['private'],'exact genuine typed preview bytes')
                path=Path(result['path']);require(path.is_file() and path.read_bytes()==b'owned-alpha\x00\xff','private lease retained after launch')
                require(len([e for e in events() if e['kind']=='open_copy'])==1 and len([e for e in events() if e['kind']=='close_copy'])==1,'one original exact copy and source cleanup')
            require(not list(local.glob('*.bin')),'no ordinary local destination overwritten')
            mod(29,16);proc.wait(timeout=10);require(proc.returncode==0,'normal GUI graceful exit')
            require(not list((client/'tmp').rglob('alpha.bin')),'private preview lease removed on owner exit')
            print('QT_ACTUAL_TYPED_GUI_PREVIEW_PASS',stage,flush=True);return
        # Genuine multi-selection, then Copy: no source command yet.
        alpha=row(opened,'file','alpha.bin');beta=row(opened,'file','beta.bin');click(alpha['point']);d.ipc('key',code=29,pressed=True);click(beta['point']);d.ipc('key',code=29,pressed=False);mod(29,46) # Ctrl+C
        time.sleep(.2);require(not any(e['kind']=='open_copy' for e in events()),'Copy performs no remote work before Paste')
        mod(29,17) # close original source tab, old local tab remains
        time.sleep(.35);require(proc.poll() is None and not any(e['session']==session and e['kind']=='free' for e in events()),'clipboard retains exact original after source tab close')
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
            wait(lambda:any(e['session']==session and e['kind']=='free' for e in events()),'cancel retired original native source',7)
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
            wait(lambda:any(e['session']==session and e['kind']=='free' for e in events()),'partial group original native actor freed',7)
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
            wait(lambda:any(e['session']==session and e['kind']=='free' for e in events()),'revoked exact original retired',5)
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
            wait(lambda:any(e['session']==session and e['kind']=='close' for e in events()),'original session Close after clipboard replacement',5)
            wait(lambda:any(e['session']==session and e['kind']=='free' for e in events()),'original native actor freed after clipboard replacement',5)
            require(len({e['session'] for e in events() if e['kind']=='open'})==1,'no new session or replay')
        mod(29,16);proc.wait(timeout=10);require(proc.returncode==0,'normal GUI graceful exit')
        print('QT_ACTUAL_TYPED_GUI_COPY_PASS',stage,flush=True)
    finally:d.close()
if __name__=='__main__':main()
