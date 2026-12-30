#!/usr/bin/python3
"""Actual single native executable, owned private account + provider fixture.
The helper stubs are bound only in a private namespace; no real account,
clipboard, device, service or external network is contacted.
"""
import base64, hashlib, json, os, pathlib, subprocess, sys, zlib, struct, socket
ROOT=pathlib.Path('/tmp/myfm-native-host')
HOME=ROOT/'home'; SHARED=HOME/'Shared'; ACCOUNT='a'*64

# This fixture's owned socket emulates the public C ABI transport. The
# production Rust host performs all filesystem work. No helper process.
CONNECTION=None;REQUEST_ID=0
def exact(length):
    data=bytearray()
    while len(data)<length:
        chunk=CONNECTION.recv(length-len(data));assert chunk
        data.extend(chunk)
    return bytes(data)
def line(value):
    global REQUEST_ID
    REQUEST_ID+=1;raw=b''
    if 'hex' in value:
        value=dict(value);raw=bytes.fromhex(value.pop('hex'))
    meta=json.dumps(dict(kind='request',request_id=REQUEST_ID,operation=value),separators=(',',':')).encode()
    CONNECTION.sendall(struct.pack('>I',len(meta))+meta+struct.pack('>I',len(raw))+raw)
    response=json.loads(exact(struct.unpack('>I',exact(4))[0]))
    payload=exact(struct.unpack('>I',exact(4))[0])
    if value['op']=='read' and 'length'in response:assert response['length']==len(payload);return dict(hex=payload.hex())
    if value['op']=='thumbnail' and 'length'in response:assert response.pop('length')==len(payload);response['png']=base64.b64encode(payload).decode()
    else:assert not payload
    return response

def require_denied(value):assert 'error'in value or value.get('ok') is False,value

def peer():
    if (ROOT/'hardware-phase').exists():return hardware_peer()
    roots=line({'op':'roots'});assert len(roots)==2 and roots[1]['id']=='trash',roots
    root=roots[0]['id'];assert roots[0]['writable']
    def query(op,id=root,**fields):return line(dict(op=op,id=id,**fields))
    def rows(id=root):return {row['name']:row for row in query('list',id)}
    names=rows();optional={name for name in ('video.mp4','page.pdf') if (SHARED/name).is_file()};assert set(names)=={'owned.txt','pic.png','folder','to-trash.txt'}|optional,names
    original=names['owned.txt']['id'];pic=names['pic.png']['id'];folder=names['folder']['id']
    assert query('read',original,offset=0,length=8)['hex']==b'original'.hex()
    stat=query('stat',original);version=stat['digestVersion'];digest=query('digest',original,size=8,version=version)
    assert digest==dict(id=original,size=8,version=version,sha256=hashlib.sha256(b'original').hexdigest()),digest
    require_denied(query('digest',original,size=7,version=version))
    thumb_version=query('stat',pic)['thumbnailVersion'];th=query('thumbnail',pic,edge=128,version=thumb_version)
    assert 'png' in th,th
    png=base64.b64decode(th['png'],validate=True);assert png.startswith(b'\x89PNG\r\n\x1a\n') and th['version']==thumb_version,th
    require_denied(query('thumbnail',pic,edge=129,version=thumb_version))
    for name in sorted(optional):
        item=names[name];version=query('stat',item['id'])['thumbnailVersion'];thumb=query('thumbnail',item['id'],edge=128,version=version)
        assert 'png' in thumb,thumb
        data=base64.b64decode(thumb['png'],validate=True);assert data.startswith(b'\x89PNG\r\n\x1a\n') and thumb['version']==version
        print('ACTUAL OPTIONAL HOST THUMBNAIL '+name,file=sys.stderr,flush=True)
    made=query('create',name='working.txt',mime='text/plain');working=made['id']
    assert query('write',working,offset=0,hex='61626364')['written']==4
    assert query('truncate',working,size=3)=={'ok':True}
    assert query('read',working,offset=1,length=2)['hex']=='6263'
    require_denied(query('rename',working,name='owned.txt'))
    moved=query('rename',working,name='nested.txt',parent=folder);assert (SHARED/'folder/nested.txt').read_bytes()==b'abc'
    require_denied(query('stat',working));assert query('delete',moved['id'])=={'ok':True}
    assert query('delete',folder)=={'ok':True};assert not (SHARED/'folder').exists()
    require_denied(query('create',name='.git-credentials',mime='text/plain'))
    require_denied(query('create',name='../outside.txt',mime='text/plain'))
    require_denied(query('read',original,offset=0,length=262145))
    require_denied(query('write',original,offset=-1,hex='61'))
    # Actual Trash metadata (same private filesystem) and restoration.
    trashid=names['to-trash.txt']['id'];assert query('trash',trashid)=={'ok':True}
    assert not (SHARED/'to-trash.txt').exists();trash=query('list','trash');assert len(trash)==1,trash
    tid=trash[0]['id'];assert query('stat',tid)['originalName']=='to-trash.txt'
    assert query('restore',tid)=={'ok':True};assert (SHARED/'to-trash.txt').read_bytes()==b'trash-owned'
    again=rows()['to-trash.txt']['id'];assert query('trash',again)=={'ok':True};trash=query('list','trash');assert len(trash)==1
    assert query('delete',trash[0]['id'])=={'ok':True};assert query('list','trash')==[]
    # A stale handle cannot touch the independently replaced entry.
    (SHARED/'owned.txt').rename(SHARED/'retired.txt');(SHARED/'owned.txt').write_bytes(b'replacement')
    require_denied(query('delete',original));require_denied(query('read',original,offset=0,length=4))
    assert (SHARED/'retired.txt').read_bytes()==b'original' and (SHARED/'owned.txt').read_bytes()==b'replacement'
    require_denied(query('mount',root));require_denied(query('unmount',root));require_denied(query('unknown',root))
    # Revoke live account grant; owner data remains, only access disappears.
    cfg=HOME/'.config/myfm/devices'/f'{ACCOUNT}.json';cfg.write_text('[]');cfg.chmod(0o600)
    require_denied(query('stat',root));assert line({'op':'roots'})==[]
    (ROOT/'provider-pass').write_text('NATIVE DEVICE HOST PASS actual account grant, roots/list/stat, file read/write/truncate/create/rename/delete, digest, PNG thumbnail, exact trash/restore/delete, denial and stale identities, live revoke\n')

def hardware_peer():
    def observations():
        path=ROOT/'owned-lsblk-calls.jsonl'
        return [json.loads(row) for row in path.read_text().splitlines()] if path.exists() else []
    def roots():
        before=len(observations())
        rows=[r for r in line({'op':'roots'}) if r['id']!='trash']
        observed=observations()[before:]
        # Two independent topology snapshots, both started directly by
        # the exact synthetic host service (not a self-executed GUI worker).
        assert len(observed)==2 and [r['kind'] for r in observed]==['tree','flat'],observed
        assert observed[0]['parent']==observed[1]['parent'] and all(r['command']==['/inputs/myfm','devices','serve'] for r in observed),observed
        return rows
    def q(op,row,**fields):return line(dict(op=op,id=row['id'],**fields))
    home,disk=roots();assert home['name']=='Home' and not disk['partition']['mounted'],(home,disk)
    require_denied(q('mount',{'id':'untrusted'}));mounted=q('mount',disk);assert mounted['ok'],mounted
    home,disk=roots();assert disk['partition']['mounted'] and disk['partition']['canUnmount'];assert q('stat',disk)['name']=='My Disk'
    rows={r['name']:r for r in q('list',home)};assert 'Downloads' in rows and rows['Downloads']['id']!=disk['id'];assert q('stat',rows['Downloads'])['name']=='Downloads'
    assert q('unmount',disk)['ok'];assert not (ROOT/'disk-mounted').exists()
    home,disk=roots();assert not disk['partition']['mounted']
    # The service must reject a stale disk handle after a different UUID is
    # reported by the synthetic platform inventory, without another action.
    (ROOT/'disk-replaced').touch();require_denied(q('mount',disk));assert not (ROOT/'disk-mounted').exists()
    (ROOT/'hardware-pass').write_text('NATIVE DEVICE HARDWARE PASS actual worker mount/unmount route through private platform stub, root alias, managed ownership, stale replacement and refusal\n')
    print("EXACT_HOST_ROOTS_TWO_LSBLK_SNAPSHOTS_SAME_ORIGINAL_HOST_NO_SELF_EXEC")

def mount_id(path):
    fd=os.open(path,os.O_PATH|os.O_DIRECTORY)
    try:return int(next(l.split()[1] for l in pathlib.Path(f'/proc/self/fdinfo/{fd}').read_text().splitlines() if l.startswith('mnt_id:')))
    finally:os.close(fd)

def platform_findmnt():
    rows=[]
    if (ROOT/'hardware-phase').exists():
        rows.append(dict(target=str(HOME),uuid='home',id=mount_id(HOME),options='rw'))
        if (ROOT/'disk-mounted').exists():rows.append(dict(target=str(HOME/'Downloads'),uuid='replacement' if (ROOT/'disk-replaced').exists() else 'tests-disk',id=mount_id(HOME/'Downloads'),label='My Disk',options='rw'))
    print(json.dumps(dict(filesystems=rows)))

def platform_lsblk():
    rows=[]
    if (ROOT/'hardware-phase').exists():
        args=sys.argv[1:]
        tree=['-J','--tree','-o','PATH,TYPE,FSTYPE,LABEL,SIZE,MOUNTPOINTS,RM,TRAN,ROTA']
        flat=['-blJ','-o','PATH,TYPE,UUID,PARTUUID,MAJ:MIN,SIZE,RO,MOUNTPOINTS']
        assert args in (tree,flat),args
        # Only the owned private fixture parent; never inspect actual host
        # processes. The stub is bound solely in the existing pid namespace.
        parent=os.getppid()
        cmd=pathlib.Path(f'/proc/{parent}/cmdline').read_bytes().rstrip(b'\0').decode().split('\0')
        with (ROOT/'owned-lsblk-calls.jsonl').open('a') as out:
            out.write(json.dumps(dict(kind='flat' if args==flat else 'tree',parent=parent,command=cmd))+'\n')
        mount=str(HOME/'Downloads') if (ROOT/'disk-mounted').exists() else None
        rows.append(dict(path='/dev/test',type='part',fstype='ext4',label='My Disk',size=4000 if '-blJ' in sys.argv else '4K',mountpoints=[mount],rm=False,tran='usb',rota=False,ro=False,uuid='replacement' if (ROOT/'disk-replaced').exists() else 'tests-disk',partuuid='tests-part',**{'maj:min':'9:2'}))
    print(json.dumps(dict(blockdevices=rows)))

def platform_udisksctl():
    assert sys.argv[1:] in (['mount','-b','/dev/test'],['unmount','-b','/dev/test']),sys.argv
    state=ROOT/'disk-mounted'
    if sys.argv[1]=='mount':assert not state.exists();state.touch()
    else:assert state.exists();state.unlink()
    print('synthetic platform operation')

def platform_systemctl():
    assert sys.argv[1] =='--user';state=ROOT/'service-active'
    if sys.argv[2:]==['is-active','--quiet','myfm-devices.service']:sys.exit(0 if state.exists() else 3)
    assert sys.argv[2:]==['enable','--now','myfm-devices.service'],sys.argv;state.touch()

def pdf_page():
    # Tiny original silent visual document, exact valid xref offsets.
    content=b'0 0 1 rg 10 10 80 40 re f\n'
    objects=[b'<< /Type /Catalog /Pages 2 0 R >>',b'<< /Type /Pages /Kids [3 0 R] /Count 1 >>',b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 60] /Contents 4 0 R >>',b'<< /Length '+str(len(content)).encode()+b' >>\nstream\n'+content+b'endstream']
    pdf=bytearray(b'%PDF-1.4\n');offsets=[]
    for i,obj in enumerate(objects,1):offsets.append(len(pdf));pdf.extend(f'{i} 0 obj\n'.encode()+obj+b'\nendobj\n')
    pos=len(pdf);pdf.extend(b'xref\n0 5\n0000000000 65535 f \n');pdf.extend(b''.join(f'{off:010d} 00000 n \n'.encode() for off in offsets));pdf.extend(f'trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n{pos}\n%%EOF\n'.encode());return bytes(pdf)

def png_pixel():
    def chunk(kind,data):return struct.pack('>I',len(data))+kind+data+struct.pack('>I',zlib.crc32(kind+data)&0xffffffff)
    return b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',1,1,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(b'\x00\xff\x00\x00'))+chunk(b'IEND',b'')

def run():
    for kind in ('pid','mnt'):assert os.readlink('/proc/self/ns/'+kind)!=os.environ['MYFM_TEST_PARENT_'+kind.upper()+'_NS']
    assert not any(pathlib.Path(x).exists() for x in ['/dev/dri','/dev/bus/usb','/dev/nvidiactl'])
    binary=pathlib.Path(sys.argv[1]);assert binary.is_file()
    assert not any(pathlib.Path(x).exists() for x in ['/usr/bin/centeral-folders','/usr/bin/centeral-passwords'])
    HOME.mkdir();SHARED.mkdir();(SHARED/'folder').mkdir();(SHARED/'owned.txt').write_bytes(b'original');(SHARED/'pic.png').write_bytes(png_pixel());(SHARED/'to-trash.txt').write_bytes(b'trash-owned');(HOME/'outside.txt').write_bytes(b'private synthetic');(SHARED/'link.txt').symlink_to(HOME/'outside.txt');os.link(HOME/'outside.txt',SHARED/'hard.txt');(SHARED/'.env').write_text('private synthetic');os.mkfifo(SHARED/'fifo');(SHARED/'denied').mkdir();(SHARED/'denied/owned').write_bytes(b'private owned unreadable');(SHARED/'denied').chmod(0)
    if os.access('/usr/bin/ffmpeg',os.X_OK):subprocess.run(['/usr/bin/ffmpeg','-v','error','-nostdin','-f','lavfi','-i','color=c=red:s=128x72:d=0.2','-frames:v','1','-threads','1','-c:v','mpeg4',str(SHARED/'video.mp4')],check=True,timeout=8)
    if os.access('/usr/bin/pdftoppm',os.X_OK):(SHARED/'page.pdf').write_bytes(pdf_page())
    config=dict(os.environ,HOME=str(HOME),XDG_DATA_HOME=str(ROOT/'data'),XDG_CONFIG_HOME=str(HOME/'.config'),XDG_RUNTIME_DIR=str(ROOT/'runtime'),XDG_STATE_HOME=str(ROOT/'state'),XDG_CACHE_HOME=str(ROOT/'cache'),QT_QPA_PLATFORM='offscreen',DBUS_SESSION_BUS_ADDRESS='unix:path=/tmp/myfm-native-host/no-session',DBUS_SYSTEM_BUS_ADDRESS='unix:path=/tmp/myfm-native-host/no-system')
    for name in ('data','runtime','state','cache'):(ROOT/name).mkdir(mode=0o700)
    for key in ('DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME'):config.pop(key,None)
    worker=subprocess.Popen([str(binary),'--core','usage-session'],env=config,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    try:
        import time;time.sleep(.1);assert worker.poll() is None
        assert pathlib.Path(f'/proc/{worker.pid}/exe').resolve()==binary.resolve()
        maps=pathlib.Path(f'/proc/{worker.pid}/maps').read_text();assert not any(n in maps for n in ('libQt6','libmyfm_gui','libEGL','libGLX'))
    finally:worker.stdin.close();worker.wait(timeout=5)
    for size,data,ok in [(0,b'',True),(3,b'abc',True),(2,b'abc',False),(3,b'ab',False)]:
        result=subprocess.run([str(binary),'--devices-digest-worker',str(size)],env=config,input=data,capture_output=True,timeout=5)
        assert (result.returncode==0)==ok
        if ok:assert result.stdout.strip()==hashlib.sha256(data).hexdigest().encode()
    def cli(*args):return subprocess.run([str(binary),'devices',*args],env=config,check=True,capture_output=True,text=True,timeout=20).stdout
    cli('grant-write',str(SHARED));assert json.loads(cli('list'))==[dict(path=str(SHARED),writable=True)]
    assert json.loads(cli('volumes'))==[]
    cli('start');assert (ROOT/'service-active').exists();cli('start')
    def serve(stem):
        global CONNECTION,REQUEST_ID
        import time
        path=ROOT/'native-host.sock';path.unlink(missing_ok=True)
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as server:
            server.bind(str(path));server.listen(1);server.settimeout(8)
            service=subprocess.Popen([str(binary),'devices','serve'],env=config)
            try:
                CONNECTION,_=server.accept();CONNECTION.settimeout(120);REQUEST_ID=0
                process=pathlib.Path(f'/proc/{service.pid}');assert (process/'exe').resolve()==binary.resolve()
                maps=(process/'maps').read_text();assert 'libmysync.so.1' in maps and not any(n in maps for n in ('libQt6','libmyfm_gui','libEGL','libGLX'))
                assert not (process/'task'/str(service.pid)/'children').read_text().strip()
                keys={'Rss','Pss','Private_Clean','Private_Dirty'};memory={}
                for line in (process/'smaps_rollup').read_text().splitlines():
                    key,sep,value=line.partition(':')
                    if key not in keys:continue
                    assert sep==':' and key not in memory,line
                    amount,unit=value.split()
                    assert unit=='kB' and amount.isdecimal(),line
                    memory[key]=int(amount)
                assert set(memory)==keys,memory
                (ROOT/(stem+'-memory.json')).write_text(json.dumps(memory))
                peer();CONNECTION.close();CONNECTION=None
                # Provider terminal unavailability retires original host;
                # production systemd failure/backoff owns any later start.
                assert service.wait(timeout=15)!=0
            finally:
                if CONNECTION is not None:CONNECTION.close();CONNECTION=None
                if service.poll() is None:service.kill();service.wait(timeout=5)
            path.unlink()
    serve('service')
    print((ROOT/'provider-pass').read_text(),end='');print('NATIVE SERVICE MEMORY KiB', (ROOT/'service-memory.json').read_text());assert json.loads(cli('list'))==[]
    assert (HOME/'outside.txt').read_bytes()==b'private synthetic'
    (HOME/'Downloads').mkdir();(ROOT/'hardware-phase').touch();serve('hardware')
    print((ROOT/'hardware-pass').read_text(),end='');print('NATIVE HARDWARE SERVICE MEMORY KiB',(ROOT/'hardware-memory.json').read_text())
    volumes=json.loads(cli('volumes'));assert volumes==[dict(path=str(HOME),name='Home',mode='write')],volumes
    assert cli('access','read',str(HOME)).strip()=='ok';assert json.loads(cli('volumes'))[0]['mode']=='read'
    assert cli('access','off',str(HOME)).strip()=='ok';assert json.loads(cli('volumes'))[0]['mode']=='off'
    # An unavailable provider does not start any old identity helper;
    # precise native status propagates directly.
    (ROOT/'identity-unavailable').touch()
    failed=subprocess.run([str(binary),'devices','list'],env=config,capture_output=True,text=True,timeout=12)
    assert failed.returncode!=0 and failed.stderr.strip()=='MyFM device access failed: Open MySync client: MySync provider unavailable (MySync status 4)',failed.stderr
    print('NATIVE PROVIDER UNAVAILABLE PASS no legacy helper present')
    (ROOT/'identity-unavailable').unlink()
    (ROOT/'identity-empty-success').touch()
    failed=subprocess.run([str(binary),'devices','serve'],env=config,capture_output=True,text=True,timeout=12)
    assert failed.returncode!=0 and failed.stderr.strip()=='MyFM device access failed: Open MySync client: success without client handle',failed.stderr
    (ROOT/'identity-empty-success').unlink()
    (ROOT/'claim-empty-success').touch()
    failed=subprocess.run([str(binary),'devices','serve'],env=config,capture_output=True,text=True,timeout=12)
    assert failed.returncode!=0 and failed.stderr.strip()=='MyFM device access failed: Claim linked-device host: success without host handle',failed.stderr
    (ROOT/'claim-empty-success').unlink()
    (ROOT/'claim-refused').touch()
    failed=subprocess.run([str(binary),'devices','serve'],env=config,capture_output=True,text=True,timeout=12)
    assert failed.returncode!=0 and failed.stderr.strip()=='MyFM device access failed: Claim linked-device host: Original linked-device request refused (MySync status 2): Original folder application registration revision changed',failed.stderr
    (ROOT/'claim-refused').unlink()
    (ROOT/'hardware-phase').unlink()
    cli('grant-write',str(SHARED))
    def diagnostic_host(marker, expected, body=None):
        global CONNECTION,REQUEST_ID
        path=ROOT/'native-host.sock';assert not path.exists()
        with socket.socket(socket.AF_UNIX,socket.SOCK_STREAM) as server:
            server.bind(str(path));server.listen(1);server.settimeout(8)
            if marker.startswith('receive-'):(ROOT/marker).touch()
            service=subprocess.Popen([str(binary),'devices','serve'],env=config,stderr=subprocess.PIPE,text=True)
            try:
                CONNECTION,_=server.accept();CONNECTION.settimeout(8);REQUEST_ID=0
                if body is not None:body(marker)
                # Terminal original stream must retire; no duplicate reply,
                # retry or helper can appear on this socket.
                assert CONNECTION.recv(1)==b''
                assert service.wait(timeout=12)!=0
                assert service.stderr.read().strip()==expected
            finally:
                if CONNECTION is not None:CONNECTION.close();CONNECTION=None
                if service.poll() is None:service.kill();service.wait(timeout=5)
                (ROOT/marker).unlink(missing_ok=True)
            path.unlink()
    diagnostic_host('receive-unknown','MyFM device access failed: Receive original linked-device request: Original request reception unobserved (MySync status 3)')
    diagnostic_host('receive-empty-success','MyFM device access failed: Receive original linked-device request: success without request frame')
    def malformed_request(_marker):
        meta=b'{"kind":"request","request_id":0,"operation":{"op":"roots"}}'
        CONNECTION.sendall(struct.pack('>I',len(meta))+meta+struct.pack('>I',0))
    diagnostic_host('malformed-sequence','MyFM device access failed: Receive original linked-device request: missing or invalid request sequence',malformed_request)
    def request_frame(payload):
        CONNECTION.sendall(struct.pack('>I',len(payload))+payload+struct.pack('>I',0))
    def valid_request(_marker):
        request_frame(b'{"kind":"request","request_id":1,"operation":{"op":"roots"}}')
    for marker,reason in [
        ('receive-null-metadata','MySync metadata has null data with length 17'),
        ('receive-oversized-metadata','MySync metadata length 600001 exceeds 600000 byte limit'),
        ('receive-null-raw','MySync raw request has null data with length 17'),
        ('receive-oversized-raw','MySync raw request length 262145 exceeds 262144 byte limit'),
    ]:
        diagnostic_host(marker,'MyFM device access failed: Receive original linked-device request: '+reason,valid_request)
    diagnostic_host('malformed-json','MyFM device access failed: Receive original linked-device request: MySync metadata JSON syntax error at line 1, column 2',lambda _: request_frame(b'{!secret'))
    def mutate_and_unknown(marker):
        root=line({'op':'roots'})[0]['id'];(ROOT/marker).touch()
        name=marker+'.txt';assert not (SHARED/name).exists()
        result=line({'op':'create','id':root,'name':name,'mime':'text/plain'})
        assert result['name']==name and (SHARED/name).is_file(),result
        if marker=='reply-settled-unknown':
            (ROOT/marker).unlink()
            # Only a subsequent independent command is allowed on the
            # retained host after validated original unknown settlement.
            rows=line({'op':'list','id':root})
            assert sum(row['name']==name for row in rows)==1
            CONNECTION.shutdown(socket.SHUT_WR)
    diagnostic_host('reply-unknown','MyFM device access failed: Settle original linked-device reply: Original linked-device operation outcome unobserved (MySync status 3)',mutate_and_unknown)
    diagnostic_host('reply-settled-unknown','MyFM linked request settlement: Settle original linked-device reply: Original linked-device operation outcome unobserved (MySync status 3): Original folder transport changed\nMyFM device access failed: Receive original linked-device request: MySync provider unavailable (MySync status 4)',mutate_and_unknown)
    print('NATIVE HOST STAGE DIAGNOSTICS PASS actual host initial open/claim/receive/settle, malformed frame, unknown retirement and independent next after exact settlement')
    (SHARED/'denied').chmod(0o700)

if __name__=='__main__':
    name=pathlib.Path(sys.argv[0]).name
    if name=='findmnt':platform_findmnt()
    elif name=='lsblk':platform_lsblk()
    elif name=='udisksctl':platform_udisksctl()
    elif name=='systemctl':platform_systemctl()
    else:run()
