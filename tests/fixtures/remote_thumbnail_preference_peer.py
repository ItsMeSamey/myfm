#!/usr/bin/python3
import json,os,pathlib,sys,struct,zlib,time
state=pathlib.Path('/fixture')
q=json.load(sys.stdin);op=q.get('op');item=q.get('id')
with open(state/"all-requests.jsonl","a") as f:f.write(json.dumps({"tag":os.environ["THUMB_TAG"],"op":op,"id":item})+"\n")
def entry(name,id,dir=False):
 return {'name':name,'id':id,'mime':'vnd.android.document/directory' if dir else 'image/png','size':0 if dir else 100,'writable':False,**({} if dir else {'thumbnailVersion':(state/'version').read_text().strip()})}
if op=='roots': result=[entry('Phone','phone',True)]
elif op=='list': result={'phone':[entry('Docs','docs',True)],'docs':[entry('sample.png','a'*64+'_'+'b'*64+'.image')]}[item]
elif op=='thumbnail':
 with open(state/'requests.jsonl','a') as f:f.write(json.dumps({'tag':os.environ['THUMB_TAG'],'version':q['version'],'pid':os.getpid()})+'\n')
 if (state/'hold-version').exists() and (state/'hold-version').read_text().strip()==q['version']:
  deadline=time.monotonic()+12
  while not (state/'release-thumbnail').exists():
   if time.monotonic()>deadline:raise SystemExit(8)
   time.sleep(.025)
 def chunk(tag,data):return struct.pack('>I',len(data))+tag+data+struct.pack('>I',zlib.crc32(tag+data))
 raw=(b'\0'+bytes((231,29,23))*96)*96
 sys.stdout.buffer.write(b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',96,96,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(raw))+chunk(b'IEND',b''));sys.exit(0)
else:raise SystemExit(3)
print(json.dumps(result))
