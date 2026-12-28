#!/usr/bin/python3
import json,os,pathlib,sys,time
state=pathlib.Path(os.environ.get('MYFM_NATIVE_MUTATION_FIXTURE','/fixture'))
q=json.load(sys.stdin);op=q.get('op');item=q.get('id')
def entry(name,id,dir=False,writable=True):
 return {'name':name,'id':id,'mime':'vnd.android.document/directory' if dir else 'text/plain','size':0 if dir else 3,'writable':writable}
def row():
 return entry('file.txt','file')
if op=='roots': result=[entry('Phone','phone',True,False)]
elif op=='list':
 result={'phone':[entry('Docs','docs',True)],'docs':[row()]}[item]
elif op=='rename' and item=='file' and q.get('name')=='x':
  (state/'rename-started').write_text('exact fixture rename')
  until=time.monotonic()+15
  while time.monotonic()<until and not (state/'release').exists():time.sleep(.02)
  if not (state/'release').exists():raise SystemExit(5)
  (state/'rename-terminal').write_text('exact synthetic failed operation')
  result={'error':'Synthetic device failure'}
else:raise SystemExit(3)
print(json.dumps(result))
