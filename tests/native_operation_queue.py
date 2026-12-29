#!/usr/bin/env python3
"""Actual MyFM native Empty Trash, queued Delete/Trash, cancellation and stale receipt.
All input goes through private MyWM; only an owned test worker is briefly
SIGSTOPed after its genuine first recursive progress receipt, to deterministically
keep the initial real operation active while the subsequent UI actions are made.
"""
import argparse,json,os,pathlib,signal,subprocess,time,shutil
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
    audit=root/'audit';audit.mkdir();observation=audit/'queue.json';marker=audit/'stopped-worker';wire=audit/'worker-wire.jsonl'
    worker=install/'target/release/myfm-core';worker.write_text('''#!/usr/bin/python3
import json,os,pathlib,signal,subprocess,sys
assert sys.argv[1]=="--core";args=sys.argv[2:];audit=pathlib.Path(os.environ['MYFM_QUEUE_AUDIT']);wire=audit/'worker-wire.jsonl';marker=audit/'stopped-worker';core=os.environ['MYFM_REAL_CORE']
def record(v):
 with wire.open('a') as out:out.write(json.dumps(v)+'\\n')
if args in (['devices'],['mtp-detect']):print('[]');sys.exit(0)
if not args or args[0] not in ('trash-state','trash-list','scan','trash-watch','trash-delete-task','mutation-batch-task','archive-retire-leases','properties','usage-session'):sys.exit(92)
mutation=args[0] in ('trash-delete-task','mutation-batch-task')
if not mutation:sys.exit(subprocess.run([core,"--core",*args]).returncode)
record(dict(event='start',op=args[0]))
p=subprocess.Popen([core,"--core",*args],stdin=sys.stdin.buffer,stdout=subprocess.PIPE)
for line in p.stdout:
 sys.stdout.buffer.write(line);sys.stdout.buffer.flush()
 if args[0]=='trash-delete-task' and line.startswith(b'delete-progress ') and not marker.exists():
  os.kill(p.pid,signal.SIGSTOP)
  marker.write_text(str(p.pid))
code=p.wait();record(dict(event='end',op=args[0],code=code));sys.exit(code)
''');worker.chmod(0o700)
    owned=pathlib.Path('/tmp/owned-queue');owned.mkdir();local=owned/'local';local.mkdir();home=owned/'home';home.mkdir();data=owned/'data';data.mkdir()
    large=local/'large';large.mkdir();nested=large/'nested';nested.mkdir()
    # Empty files in a tiny isolated tmpfs: no persistent SSD build or data writes.
    count=12000
    for i in range(count):(nested/f'{i:05}').touch()
    for name in ('permanent','trashme','cancelme','stale'):(local/name).write_text(name)
    d=Desktop(root,a.wm,a.weston,os.environ['MYFM_TEST_PARENT_PID_NS'],os.environ['MYFM_TEST_PARENT_MNT_NS'],use_portal=False)
    stopped=None
    try:
        env=dict(d.env,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_PRIVATE_DRAG_TEST='1',MYFM_PRIVATE_DND_ROOT=str(root),MYFM_REAL_CORE=a.core,MYFM_QUEUE_AUDIT=str(audit))
        for key,label in (('XDG_CONFIG_HOME','config'),('XDG_CACHE_HOME','cache'),('XDG_STATE_HOME','state'),('TMPDIR','scratch')):
            x=owned/label;x.mkdir();env[key]=str(x)
        subprocess.run([a.core,"--core",'trash',str(large)],env=env,check=True,capture_output=True)
        c=d.client(exe,'trash:/',env,dict(ready=str(audit/'points.json'),kind='blank',tag='queue',names=[],queueObservation=str(observation),queueNames=['permanent','trashme','cancelme','stale']))
        def state():return read(observation)
        def ready(predicate,label):return wait(lambda:s if (s:=state()) and predicate(s) else None,label,15)
        def task(i):return next((t for t in (state() or {}).get('tasks',[]) if t['id']==i),None)
        def click(point,ident=None,dimensions=None):
            ident=ident or c[1];w=d.windows()[ident];s=state()
            assert w['rect'][2:]==(dimensions or [s['width'],s['height']]),(w,s)
            d.ipc('pointer',x=w['rect'][0]+point[0],y=w['rect'][1]+point[1]);time.sleep(.035);d.ipc('button',code=272,pressed=True);d.ipc('button',code=272,pressed=False);time.sleep(.025)
        def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False);time.sleep(.025)
        def modified(mod,code):d.ipc('key',code=mod,pressed=True);key(code);d.ipc('key',code=mod,pressed=False);time.sleep(.075)
        def approve(title):
            s=ready(lambda s:s['dialog'].get('title')==title,'native confirmation '+title);m=s['dialog'];size=[m['width'],m['height']]
            ident=wait(lambda:next((i for i,w in d.windows().items() if i!=c[1] and w['modal'] and w['rect'][2:]==size),None),'actual native modal geometry')
            click(m['yes'],ident,size);ready(lambda s:not s['dialog'],'confirmation dismissed')
        def events():return [json.loads(line) for line in wire.read_text().splitlines()] if wire.exists() else []
        d.ipc('focus',id=c[1]);s=ready(lambda s:s['stable'] and bool(s['empty']) and d.windows()[c[1]]['rect'][2:]==[s['width'],s['height']],'Empty Trash toolbar ready');click(s['empty']);approve('Empty Trash')
        wait(marker.exists,'genuine recursive worker first progress');stopped=int(marker.read_text());assert pathlib.Path(f'/proc/{stopped}/exe').resolve()==pathlib.Path(a.core).resolve();assert '\nState:\tT' in pathlib.Path(f'/proc/{stopped}/status').read_text()
        s=ready(lambda s:len(s['tasks'])==1 and s['tasks'][0]['state']=='running' and int(s['tasks'][0]['discovered'])>0,'actual running Empty Trash progress');empty_id=s['tasks'][0]['id'];assert s['batchActive'] and s['pending']==0
        # The existing actual address bar supports Ctrl+L; all typing uses
        # compositor key input, no programmatic navigation or selection.
        modified(29,38);codes={'/':53,'t':20,'m':50,'p':25,'o':24,'w':17,'n':49,'e':18,'d':32,'-':12,'q':16,'u':22,'l':38,'c':46,'a':30}
        for ch in str(local):key(codes[ch])
        key(28);ready(lambda s:s['path']==str(local) and s['stable'] and len(s['points'])==4,'actual local folder navigation')
        def admit(name,permanent=False):
            s=state();old={t['id'] for t in s['tasks']};click(s['points'][name]);ready(lambda z:z['selected']==[name],'actual local selection '+name)
            if permanent:modified(42,111);approve('Delete permanently')
            else:key(111)
            s=ready(lambda z:len([t for t in z['tasks'] if t['id'] not in old])==1,'new task accepted '+name);t=next(t for t in s['tasks'] if t['id'] not in old);assert t['state']=='queued',t;return t['id']
        delete_id=admit('permanent',True);trash_id=admit('trashme');cancel_id=admit('cancelme');stale_id=admit('stale',True)
        assert state()['pending']==4 and [e['op'] for e in events() if e['event']=='start']==['trash-delete-task'],state()
        (local/'stale').rename(local/'old-stale');(local/'stale').write_text('replacement')
        # Open the actual task popup and cancel solely through its native
        # queued row control; the progress bar for deletion must be hidden.
        click(state()['tasksButton']);s=ready(lambda s:all(t.get('cancel') for t in s['tasks'] if t['id']==cancel_id) and task(empty_id).get('progressVisible') is False,'actual queued task controls and no deletion progress bar')
        assert task(empty_id)['counts'] and task(empty_id)['progressVisible'] is False;click(task(cancel_id)['cancel']);ready(lambda s:task(cancel_id)['state']=='cancelled' and s['pending']==3,'queued cancel without worker');assert (local/'cancelme').read_text()=='cancelme'
        key(1) # dismiss Tasks popup, not an operation
        os.kill(stopped,signal.SIGCONT);stopped=None
        s=ready(lambda s:all(t['state'] in ('completed','failed','cancelled') for t in s['tasks']) and len(s['tasks'])==5,'FIFO terminal tasks')
        assert [task(i)['state'] for i in (empty_id,delete_id,trash_id,cancel_id,stale_id)]==['completed','completed','completed','cancelled','failed'],s
        assert not s['batchActive'] and s['pending']==0
        assert (int(task(empty_id)['discovered']),int(task(empty_id)['deleted']),int(task(empty_id)['failed']))==(count+2,count+2,0)
        assert (int(task(delete_id)['discovered']),int(task(delete_id)['deleted']),int(task(delete_id)['failed']))==(1,1,0)
        assert 'changed since confirmation' in task(stale_id)['error'];assert (local/'old-stale').read_text()=='stale' and (local/'stale').read_text()=='replacement'
        assert not (local/'permanent').exists() and not (local/'trashme').exists() and (local/'cancelme').read_text()=='cancelme'
        listed=json.loads(subprocess.check_output([a.core,"--core",'trash-list'],env=env));assert [pathlib.Path(x['file']).name for x in listed]==['trashme'] and pathlib.Path(listed[0]['file']).read_text()=='trashme',listed
        assert [e['op'] for e in events() if e['event']=='start']==['trash-delete-task','mutation-batch-task','mutation-batch-task','mutation-batch-task'],events()
        assert [e['code'] for e in events() if e['event']=='end']==[0,0,0,1],events()
        print('NATIVE FIFO QUEUE PASS exact IDs, running large Empty Trash, queued permanent Delete and Trash, queued cancel no spawn, stale replacement retained, counts/no progress bar',flush=True)
    finally:
        if stopped is not None:
            try:os.kill(stopped,signal.SIGCONT)
            except ProcessLookupError:pass
        d.close()
if __name__=='__main__':main()
