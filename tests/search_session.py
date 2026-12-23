import json,pathlib,select,subprocess,tempfile,time
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d)
 for n in ['report.txt','Report.txt','unrelated.bin','日本語.txt','plot.csv']: (p/n).touch()
 for i in range(2500): (p/f'item-{i:05}.log').touch()
 proc=subprocess.Popen([core,'search-session',p],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,bufsize=1)
 def result(id,query):
  proc.stdin.write(json.dumps({'id':id,'q':query})+'\n');proc.stdin.flush()
  until=time.monotonic()+10
  while time.monotonic()<until:
   if select.select([proc.stdout],[],[],1)[0]:
    o=json.loads(proc.stdout.readline())
    if o.get('id')==id:return o
  raise AssertionError('session timeout')
 try:
  one=result(1,'rpt')
  assert any(x['path'].endswith('report.txt') for x in one['results'])
  assert one['indexed']==2505 and not one['truncated']
  (p/'fresh-report.txt').touch()
  fresh=result(2,'fresh-report')
  assert fresh['scanned']==2506 and any(x['path'].endswith('fresh-report.txt') for x in fresh['results'])
  (p/'fresh-report.txt').unlink()
  two=result(2,'Rpt')
  assert [pathlib.Path(x['path']).name for x in two['results']]==['Report.txt']
  three=result(3,'日本')
  assert [pathlib.Path(x['path']).name for x in three['results']]==['日本語.txt']
  assert result(4,'zzzzzz')['results']==[]
  globs=result(5,'*.txt')
  assert {pathlib.Path(x['path']).name for x in globs['results']}=={'report.txt','Report.txt','日本語.txt'}
  wildcard=result(6,'r?port.txt')
  assert {pathlib.Path(x['path']).name for x in wildcard['results']}=={'report.txt','Report.txt'}
  for i in range(7,107):
   proc.stdin.write(json.dumps({'id':i,'q':'item' if i%2 else 'zzzzzz'})+'\n')
  proc.stdin.flush()
  until=time.monotonic()+10
  while time.monotonic()<until:
   if select.select([proc.stdout],[],[],1)[0]:
    response=json.loads(proc.stdout.readline())
    if response.get('id')==106:
     assert response['results']==[]
     break
  else:raise AssertionError('latest query was not answered')
  assert proc.poll() is None
  print('On-demand Skim search: fresh filesystem scan, ranking, smart case, Unicode, globs passed')
 finally:
  proc.terminate();proc.wait(timeout=3)
