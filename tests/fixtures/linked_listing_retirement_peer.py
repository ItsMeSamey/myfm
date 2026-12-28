#!/usr/bin/python3
import json,os,pathlib,sys,struct,zlib,time
root=pathlib.Path('/fixture');q=json.load(sys.stdin);op=q.get('op');item=q.get('id');pid=os.getpid()
with open(root/'peer.jsonl','a') as f:f.write(json.dumps({'op':op,'id':item,'pid':pid,'time':time.monotonic()})+'\n')
def folder(name,id):return {'name':name,'id':id,'mime':'vnd.android.document/directory','size':0,'writable':False}
def image(name,kind):return {'name':name,'id':kind*64+'_'+'b'*64+'.image','mime':'image/png','size':100,'writable':False,'thumbnailVersion':kind*64}
if op=='roots':result=[folder('Phone','phone')]
elif op=='list' and item=='phone':result=[folder('Fast','fast'),folder('Slow','slow')]
elif op=='list' and item=='slow':
 until=time.monotonic()+15
 while not (root/'release-slow').exists():
  if time.monotonic()>until:raise SystemExit(8)
  time.sleep(.025)
 result=[image('obsolete.png','a')]
elif op=='list' and item=='fast':result=[image('current.png','c')]
elif op=='thumbnail':
 def chunk(tag,data):return struct.pack('>I',len(data))+tag+data+struct.pack('>I',zlib.crc32(tag+data))
 color=(235,27,23) if str(item).startswith('a') else (20,215,40)
 raw=(b'\0'+bytes(color)*96)*96
 sys.stdout.buffer.write(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',96,96,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''));sys.exit(0)
else:raise SystemExit(3)
print(json.dumps(result))
