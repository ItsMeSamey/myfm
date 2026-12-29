import sys,json,struct,hashlib,os
mode,log=sys.argv[1:3]
protocol=2 if mode.startswith('v2-') else 1
woke=False
account='a'*64; peer='b'*64; key='c'*64; other='d'*64; setup='e'*64; raw_data=b'owned linked fixture bytes\x00\xff'
selection=lambda device,pub,resource,revision: dict(resource=dict(app_id='centeral.shared-folders',resource_id=resource),public_key=pub,descriptor=dict(version=1,export_id='export',export_revision=revision,protocol='centeral.live-folder.v1',host_account=account,host_device=device,resource_public_key=pub,root='root',state='active'))
chosen=selection(peer,key,'folder-a',2); second=selection(other,'f'*64,'folder-b',1)
def exact(n):
    value=sys.stdin.buffer.read(n)
    if len(value)!=n: raise EOFError
    return value
def receive():
    header=json.loads(exact(struct.unpack('>I',exact(4))[0])); assert exact(4)==b'\0'*4
    with open(log,'a',encoding='utf8') as f:f.write(header['kind']+'\n')
    return header
def send(header,raw=b''):
    data=json.dumps(header,separators=(',',':')).encode(); frame=struct.pack('>I',len(data))+data+struct.pack('>I',len(raw))+raw
    # Deliberately split prefix and header; consumer must handle bounded fragmentation.
    for i in range(0,len(frame),17):sys.stdout.buffer.write(frame[i:i+17]);sys.stdout.buffer.flush()
def reply(request,results,raw=b''):send(dict(kind='reply',request_id=request,results=results),raw)
def catalog():
    send(dict(kind='catalog_begin',version=protocol,account=account,local_device='0'*64))
    peers=[dict(device_id=peer,device_name='Same',has_reviewed_roots=True),dict(device_id=other,device_name='Same',has_reviewed_roots=True),dict(device_id=setup,device_name='Setup',has_reviewed_roots=False)]
    if protocol==2:
        for p in peers:p['readiness']='ready' if p['has_reviewed_roots'] else 'starting' if woke else 'unknown'
        if mode=='v2-bad-readiness':peers[-1]['readiness']='ready'
    send(dict(kind='catalog_connections',peers=peers))
    send(dict(kind='catalog_page',roots=[dict(device_id=peer,device_name='Same',display_name='Shared',selection=chosen,read=True,new_file_upload_hint=False),dict(device_id=other,device_name='Same',display_name='Shared',selection=second,read=True,new_file_upload_hint=False)]))
    send(dict(kind='catalog_end'))
try:
    assert receive()==dict(kind='catalog',version=protocol);catalog()
    r=receive()
    while r['kind'] in ('catalog','wake_device'):
        if r['kind']=='wake_device':
            assert protocol==2 and r['device_id'] in (peer,setup) and len(r['request_id'])==32
            if r['device_id']==setup:assert not woke;woke=True
            send(dict(kind='wake_result',device_id=r['device_id'],request_id=('0'*32 if mode=='v2-wrong-receipt' else r['request_id']),state='starting' if r['device_id']==setup else 'ready'))
        else:assert r==dict(kind='catalog',version=protocol);catalog()
        r=receive()
    if r['kind']=='close':sys.exit(0)
    assert r['kind']=='open' and r['selection']==chosen and r['operation']['sequence']>0
    guard=dict(write=dict(provider_generation='1'*32,local_policy_revision=None,expected_account=account,expected_local_device='0'*64,session_id='fixture-session',session_created_at=1,expected_peer_device=peer,expected_protocol='centeral.live-folder.v1',expected_initiated_by_local=True,peer_transport_generation=1),registration=dict(account_public_key=account,provider_instance='2'*32,app=dict(id='centeral.shared-folders',display_name='Shared folders',protocols=['centeral.live-folder.v1']),registration_revision='owned-revision'),operation=r['operation'])
    if mode=='bad-guard':guard['write']['expected_peer_device']=other
    send(dict(kind='opened',selection=chosen,operation=r['operation'],session='fixture-session',guard=guard))
    seq=1; pending=None
    while True:
        command=receive(); kind=command['kind']
        if kind=='close':send(dict(kind='closed',local_closed=True,remote_settlement='unobserved'));break
        if kind=='ack':
            assert command['request_id']==pending;send(dict(kind='acknowledged',request_id=pending));pending=None;continue
        assert kind=='request' and command['request_id']==seq and pending is None
        request=seq;seq+=1;pending=request;op=command['operation'];k=op['kind']
        if mode=='bad-id':reply(request+1,[dict(kind='entries',entries=[],next_cursor=None)]);continue
        if k=='browse':
            if op['operation']['kind']=='stat':
                assert op['operation']['item']=='file1'
                reply(request,[dict(kind='stat',entry=dict(handle='file1',name='File',directory=False,size=len(raw_data)))])
                continue
            assert op['operation']['kind']=='list' and op['operation']['cursor'] is None
            directory=op['operation']['directory']
            if directory=='root':entries=[dict(handle='dir1',name='Contains/slash',directory=True,size=None),dict(handle='file1',name='File',directory=False,size=len(raw_data))]
            elif directory=='dir1':entries=[dict(handle='dir2',name='Other',directory=True,size=None)]
            else:raise AssertionError(directory)
            reply(request,[dict(kind='entries',entries=entries,next_cursor=None)])
        elif k=='open_copy':
            assert op['item']=='file1';reply(request,[dict(kind='copy_opened',descriptor=dict(token='token',item='file1',version='v1',size=len(raw_data)))])
        elif k=='read_copy':
            assert op['token']=='token' and op['offset']==0 and op['length']==len(raw_data)
            reply(request,[dict(kind='chunk',offset=0,length=5,raw_offset=0,eof=False),dict(kind='chunk',offset=5,length=len(raw_data)-5,raw_offset=5,eof=True)],raw_data)
        elif k=='finish_copy':
            assert op['token']=='token';reply(request,[dict(kind='copy_complete',completion=dict(token='token',version='v1',size=len(raw_data),sha256=hashlib.sha256(raw_data).hexdigest(),eof=True))])
        elif k=='close_copy':
            assert op['token']=='token';reply(request,[dict(kind='copy_closed',token='token')])
        else:raise AssertionError(k)
except EOFError:
    if mode not in ('bad-id','bad-guard','v2-wrong-receipt','v2-bad-readiness'):raise
