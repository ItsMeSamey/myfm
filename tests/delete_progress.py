#!/usr/bin/env python3
"""Real native deletion worker, exact owned payloads and progress receipts."""
import json,os,pathlib,queue,subprocess,sys,tempfile,threading,time
CORE=str(pathlib.Path(sys.argv[1]).resolve())
ROOT=pathlib.Path(sys.argv[2]).resolve();assert ROOT.is_dir() and not any(ROOT.iterdir()) and ROOT.stat().st_uid==os.getuid()
def identity(path):
    s=path.lstat();return f'{s.st_dev}:{s.st_ino}:{s.st_ctime_ns//1_000_000_000}:{s.st_ctime_ns%1_000_000_000}:{s.st_size}:{s.st_mode}'
def tree(path,files):
    path.mkdir();nested=path/'nested';nested.mkdir()
    for i in range(files):(nested/f'{i:05}').touch()
    return files+2
def proc(op,payload,env):
    p=subprocess.Popen([CORE,"--core",op],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,env=env,text=True)
    events=[];q=queue.Queue()
    def read():
        for line in p.stdout:
            line=line.strip();events.append(line);q.put(line)
    t=threading.Thread(target=read,daemon=True);t.start();p.stdin.write(json.dumps(payload,separators=(',',':'))+'\n');p.stdin.flush()
    return p,events,q,t
def counts(events):
    values=[tuple(map(int,x.split()[1:])) for x in events if x.startswith('delete-progress ')]
    assert values and all(a>=b for cur,prev in zip(values[1:],values) for a,b in zip(cur,prev)),values
    assert all(deleted<=seen for seen,deleted,_ in values),values
    assert not any(x.startswith('bytes ') for x in events),events
    return values

def finish(p,events,t):
    code=p.wait(timeout=20);t.join(timeout=2);return code,p.stderr.read(),events

def wait_line(q,predicate):
    end=time.monotonic()+15
    while time.monotonic()<end:
        line=q.get(timeout=max(.01,end-time.monotonic()))
        if predicate(line):return line
    raise AssertionError('no expected native receipt')

def mutation(paths,ids,op,env):
    p,events,q,t=proc('mutation-batch-task',dict(op=op,paths=list(map(str,paths)),identities=ids),env)
    return finish(p,events,t)

with tempfile.TemporaryDirectory(prefix='owned-',dir=ROOT) as temp:
    root=pathlib.Path(temp);home=root/'home';data=root/'data';home.mkdir();data.mkdir();env=dict(os.environ,HOME=str(home),XDG_DATA_HOME=str(data),MYFM_TEST_TRASH_HOME_ONLY='1')
    base=root/'ordinary';base.mkdir();payload=base/'nested';total=tree(payload,2400)
    code,error,events=mutation([payload],[identity(payload)],'delete',env);assert code==0 and not payload.exists(),(code,error)
    c=counts(events);assert c[0]==(1,0,0) and c[-1]==(total,total,0),c
    print('ACTUAL RECURSIVE DISCOVERY AND DELETE',c,flush=True)
    blocked=base/'blocked';blocked.mkdir();(blocked/'child').write_text('retained');blocked.chmod(0o500)
    try:
        code,error,events=mutation([blocked],[identity(blocked)],'delete',env);assert code!=0 and 'os error 13' in error and 'child' in error,error
        assert counts(events)[-1]==(2,0,1),events;assert (blocked/'child').read_text()=='retained'
    finally:blocked.chmod(0o700)
    print('ACTUAL PERMISSION FAILURE COUNTS EXACT',flush=True)
    for operation in ['delete','trash']:
        source=base/f'stale-{operation}';source.write_text('old');stamp=identity(source);old=base/f'old-{operation}';source.rename(old);source.write_text('replacement')
        code,error,events=mutation([source],[stamp],operation,env);assert code!=0 and 'changed' in error.lower(),(operation,error);assert old.read_text()=='old' and source.read_text()=='replacement'
        if operation=='delete':assert counts(events)[-1]==(1,0,1),events
    print('ACTUAL DELAYED STALE DELETE/TRASH RETAINS BOTH IDENTITIES',flush=True)
    for cancel in [False,True]:
        stem='cancel' if cancel else 'resume';large=base/f'{stem}-large';second=base/f'{stem}-second';large_count=tree(large,4800);second.write_text('second')
        for item in [large,second]:subprocess.run([CORE,'--core','trash',str(item)],env=env,check=True,capture_output=True)
        listed=json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env));byname={pathlib.Path(x['file']).name:x for x in listed}
        entries=[byname[large.name],byname[second.name]];receipt=[dict(stored=x['file'],file=x['identity'],info=x['info_identity']) for x in entries]
        p,events,q,t=proc('trash-delete-task',receipt,env)
        try:
            wait_line(q,lambda x:x.startswith('delete-progress '));p.stdin.write('pause 1\n');p.stdin.flush()
            wait_line(q,lambda x:x=='task-state paused 1');assert not pathlib.Path(entries[0]['file']).exists() and pathlib.Path(entries[1]['file']).exists()
            assert counts(events)[-1]==(large_count,large_count,0),counts(events)
            p.stdin.write(('cancel' if cancel else 'resume')+' 2\n');p.stdin.flush()
            code,error,events=finish(p,events,t);assert code==0,(code,error,events)
            final=counts(events)[-1];expected=large_count+(0 if cancel else 1);assert final==(expected,expected,0),final
            assert pathlib.Path(entries[1]['file']).exists()==cancel
            assert not pathlib.Path(entries[0]['info']).exists()
            if cancel:assert 'task-state cancelled 2' in events
            print('ACTUAL EMPTY TRASH',stem,'payload-only counts',final,'safe item boundary',flush=True)
        finally:
            if p.poll() is None:p.kill();p.wait(timeout=2)
print('DELETE PROGRESS NATIVE PASS',flush=True)
