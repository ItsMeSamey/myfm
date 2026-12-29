#!/usr/bin/python3
"""Owned synthetic retained wire peer; never installed or used as provider proof."""
import hashlib,json,os,struct,sys
assert sys.argv[1:]==['--linked-browse-v1'],sys.argv[1:]
mode=os.environ['MYFM_OWNED_LINKED_CLI_MODE']; log=os.environ['MYFM_OWNED_LINKED_CLI_LOG']
assert mode in {'good','renamed','replace-peer','replace-root','bad-guard','bad-page','wrong-digest','lost-close-copy'}
account='a'*64; peer='b'*64; other='d'*64; setup='e'*64; local='0'*64
current='9'*64 if mode=='replace-peer' else peer
root_label='Renamed share' if mode=='renamed' else 'Shared'; peer_label='Renamed phone' if mode=='renamed' else 'Same'
def selection(device,pub,resource,export):
 return dict(resource=dict(app_id='centeral.shared-folders',resource_id=resource),public_key=pub,
   descriptor=dict(version=1,export_id=export,export_revision=2,protocol='centeral.live-folder.v1',host_account=account,host_device=device,resource_public_key=pub,root='root',state='active'))
chosen=selection(current,'c'*64,'folder-a','new-export' if mode=='replace-root' else 'export-a')
second=selection(other,'f'*64,'folder-b','export-b')
def exact(n):
 b=sys.stdin.buffer.read(n)
 if len(b)!=n:raise EOFError
 return b
def receive():
 n=struct.unpack('>I',exact(4))[0];assert 0<n<=65536
 h=json.loads(exact(n));assert exact(4)==bytes(4)
 # Only synthetic operation kind/IDs, no account token or contents.
 with open(log,'a',encoding='utf8') as f:f.write(json.dumps(h,separators=(',',':'))+'\n')
 return h
def send(h,raw=b''):
 b=json.dumps(h,separators=(',',':')).encode();frame=struct.pack('>I',len(b))+b+struct.pack('>I',len(raw))+raw
 sys.stdout.buffer.write(frame[:3]);sys.stdout.buffer.flush();sys.stdout.buffer.write(frame[3:]);sys.stdout.buffer.flush()
def reply(request,results,raw=b''):send(dict(kind='reply',request_id=request,results=results),raw)
def catalog():
 send(dict(kind='catalog_begin',version=1,account=account,local_device=local))
 send(dict(kind='catalog_connections',peers=[dict(device_id=current,device_name=peer_label,has_reviewed_roots=True),dict(device_id=other,device_name='Same',has_reviewed_roots=True),dict(device_id=setup,device_name='Setup',has_reviewed_roots=False)]))
 send(dict(kind='catalog_page',roots=[dict(device_id=current,device_name=peer_label,display_name=root_label,selection=chosen,read=True,new_file_upload_hint=False),dict(device_id=other,device_name='Same',display_name='Shared',selection=second,read=True,new_file_upload_hint=False)]))
 send(dict(kind='catalog_end'))
data=bytes(i%251 for i in range(70001)); nested=b'owned nested bytes'; contents={'file':data,'empty':b'','nested':nested}
entries=[dict(handle='file',name='File.bin',directory=False,size=len(data)),dict(handle='empty',name='Empty.bin',directory=False,size=0)]
for i in range(2,69):
 h=f'item-{i:02}'; contents[h]=bytes([i]);entries.append(dict(handle=h,name=f'Item-{i:02}.bin',directory=False,size=1))
entries.append(dict(handle='dir',name='Nested',directory=True,size=None));assert len(entries)==70
nested_entry=dict(handle='nested',name='Nested.bin',directory=False,size=len(nested)); by_handle={e['handle']:e for e in entries+[nested_entry,dict(handle='root',name='Shared',directory=True,size=None)]}
try:
 assert receive()==dict(kind='catalog',version=1);catalog();op=receive()
 if op['kind']=='close':sys.exit(0)
 assert op['kind']=='open' and op['selection'] in (chosen,second) and op['operation']['sequence']>0
 selected=op['selection']; selected_peer=selected['descriptor']['host_device']
 guard=dict(write=dict(provider_generation='1'*32,local_policy_revision=None,expected_account=account,expected_local_device=local,session_id='owned-cli-session',session_created_at=1,expected_peer_device=selected_peer,expected_protocol='centeral.live-folder.v1',expected_initiated_by_local=True,peer_transport_generation=1),registration=dict(account_public_key=account,provider_instance='2'*32,app=dict(id='centeral.shared-folders',display_name='Shared folders',protocols=['centeral.live-folder.v1']),registration_revision='owned-revision'),operation=op['operation'])
 if mode=='bad-guard':guard['write']['expected_peer_device']=setup
 send(dict(kind='opened',selection=selected,operation=op['operation'],session='owned-cli-session',guard=guard))
 seq=1;pending=None;copy=None
 while True:
  command=receive();kind=command['kind']
  if kind=='close':
   assert pending is None;send(dict(kind='closed',local_closed=True,remote_settlement='unobserved'));break
  if kind=='ack':
   assert command['request_id']==pending;send(dict(kind='acknowledged',request_id=pending));pending=None;continue
  assert kind=='request' and command['request_id']==seq and pending is None
  request=seq;seq+=1;pending=request;op=command['operation'];k=op['kind']
  if k=='browse':
   inner=op['operation'];kind=inner['kind']
   if kind=='stat':reply(request,[dict(kind='stat',entry=by_handle[inner['item']])]);continue
   assert kind=='list';directory=inner['directory'];cursor=inner['cursor']
   if directory=='root':
    start={None:0,'page-32':32,'page-64':64}[cursor];end=min(start+32,len(entries));rows=entries[start:end]
    if mode=='bad-page':rows=rows+[rows[0]]
    reply(request,[dict(kind='entries',entries=rows,next_cursor=f'page-{end}' if end<len(entries) else None)])
   else:assert directory=='dir' and cursor is None;reply(request,[dict(kind='entries',entries=[nested_entry],next_cursor=None)])
  elif k=='open_copy':
   assert copy is None and op['item'] in contents;item=op['item'];copy=dict(item=item,token=f'token-{request}',version='owned-version',offset=0)
   reply(request,[dict(kind='copy_opened',descriptor=dict(token=copy['token'],item=item,version=copy['version'],size=len(contents[item])))])
  elif k=='read_copy':
   assert copy and op['token']==copy['token'] and op['offset']==copy['offset'];source=contents[copy['item']];start=copy['offset'];end=min(start+op['length'],len(source));raw=source[start:end];assert raw
   outputs=[]
   for pos in range(0,len(raw),8192):
    n=min(8192,len(raw)-pos);outputs.append(dict(kind='chunk',offset=start+pos,length=n,raw_offset=pos,eof=start+pos+n==len(source)))
   copy['offset']=end;reply(request,outputs,raw)
  elif k=='finish_copy':
   assert copy and op['token']==copy['token'] and copy['offset']==len(contents[copy['item']]);value=contents[copy['item']]
   digest=hashlib.sha256(value).hexdigest() if mode!='wrong-digest' else '0'*64
   reply(request,[dict(kind='copy_complete',completion=dict(token=copy['token'],version=copy['version'],size=len(value),sha256=digest,eof=True))])
  elif k=='close_copy':
   assert copy and op['token']==copy['token']
   if mode=='lost-close-copy':sys.exit(0)
   reply(request,[dict(kind='copy_closed',token=copy['token'])]);copy=None
  else:raise AssertionError(k)
except EOFError:
 if mode not in {'bad-guard','bad-page','wrong-digest'}:raise
