#!/usr/bin/python3
"""Owned synthetic catalog peer: connected first, review becomes available only by explicit fixture marker."""
import sys,struct,json,pathlib,os,re,time
root=pathlib.Path('/f'); account='a'*64; peer='b'*64; setup='e'*64; key='c'*64
protocol=int(os.environ.get('MYFM_PEER_FIXTURE_PROTOCOL','1'));stale_ad=os.environ.get('MYFM_PEER_FIXTURE_STALE_AD')=='1'
if sys.argv[1:]==['--linked-browse-capabilities']:
    if protocol==2: print('linked-browse-v2');sys.exit(0)
    sys.exit(1)
assert sys.argv[1:]==[f'--linked-browse-v{protocol}']
def exact(n):
    value=sys.stdin.buffer.read(n)
    if len(value)!=n: raise EOFError
    return value
def receive():
    header=json.loads(exact(struct.unpack('>I',exact(4))[0])); assert exact(4)==b'\0'*4
    with (root/'wire.log').open('a') as f:f.write(header['kind']+'\n')
    return header
def send(h):
    b=json.dumps(h,separators=(',',':')).encode();sys.stdout.buffer.write(struct.pack('>I',len(b))+b+b'\0'*4);sys.stdout.buffer.flush()
def row(device,name):
    selected=dict(resource=dict(app_id='centeral.shared-folders',resource_id='fixture-'+device[0]),public_key=key,descriptor=dict(version=1,export_id='export',export_revision=1,protocol='centeral.live-folder.v1',host_account=account,host_device=device,resource_public_key=key,root='root',state='active'))
    return dict(device_id=device,device_name=name,display_name='Shared',selection=selected,read=True,new_file_upload_hint=False)
def catalog():
    ready=(root/'ready').exists();advertised=ready or stale_ad;name='Renamed' if ready else 'Setup'
    send(dict(kind='catalog_begin',version=protocol,account=account,local_device='0'*64))
    peers=[dict(device_id=peer,device_name='Same',has_reviewed_roots=True),dict(device_id=setup,device_name=name,has_reviewed_roots=advertised)]
    if protocol==2:
        for p in peers:p['readiness']='ready' if p['has_reviewed_roots'] else 'unknown'
    send(dict(kind='catalog_connections',peers=peers))
    send(dict(kind='catalog_page',roots=[row(peer,'Same')]+([row(setup,name)] if advertised else [])))
    send(dict(kind='catalog_end'))
try:
    while True:
        command=receive()
        if command['kind']=='close':break
        if protocol==2 and command['kind']=='wake_device':
            assert command['device_id']==setup and len(command)==3 and re.fullmatch('[a-f0-9]{32}',command['request_id'])
            with (root/'wake.log').open('a') as f:f.write(command['device_id']+'\n')
            state='starting'
            if stale_ad:
                deadline=time.monotonic()+3
                while not (root/'ready').exists() and time.monotonic()<deadline:time.sleep(.02)
                state='ready' if (root/'ready').exists() else 'starting'
            send(dict(kind='wake_result',device_id=setup,request_id=command['request_id'],state=state));continue
        assert command==dict(kind='catalog',version=protocol),command
        if (root/'stale').exists():(root/'stale').unlink();send(dict(kind='error'));continue
        catalog()
except EOFError:pass
