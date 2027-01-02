import json,pathlib,select,subprocess,tempfile,time
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/qa/myfm'
# Deliberately match a directory within the selected search root.
# Its 2,505 children and the directory itself are real ranked matches;
# the fixed selected-root name must never make every child a match.
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ancestor-only-') as d:
 p=pathlib.Path(d)
 nested=p/'rpt';nested.mkdir()
 for n in ['report.txt','Report.txt','unrelated.bin','日本語.txt','plot.csv']: (nested/n).touch()
 for i in range(2500): (nested/f'item-{i:05}.log').touch()
 proc=subprocess.Popen([core,"--core",'search-session',p],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,bufsize=1)
 def result(id,query):
  proc.stdin.write(json.dumps({'id':id,'q':query})+'\n');proc.stdin.flush()
  until=time.monotonic()+10
  while time.monotonic()<until:
   if select.select([proc.stdout],[],[],1)[0]:
    o=json.loads(proc.stdout.readline())
    if o.get('id')==id:return o
  raise AssertionError('session timeout')
 try:
  ancestor=result(0,'ancestor-only')
  assert ancestor['indexed']==ancestor['scanned']==2506 and ancestor['matched']==0 and not ancestor['results'],ancestor
  assert not ancestor['incomplete'] and not ancestor['truncated'] and not ancestor['results_limited'],ancestor
  one=result(1,'rpt')
  assert any(x['path'].endswith('report.txt') for x in one['results'])
  assert one['indexed']==one['scanned']==one['matched']==2506,one
  assert len(one['results'])==500 and one['truncated'] and one['results_limited'] and not one['incomplete']
  assert not one['query_limited'] and not one['ranking_limited'] and one['depth_skipped']==one['errors']==0
  print('SEARCH_SESSION_ROOT_RELATIVE_PASS ancestor matched=0; nested matched=2506; retained top-K=500',flush=True)
  (p/'fresh-report.txt').touch()
  fresh=result(2,'fresh-report')
  assert fresh['scanned']==2507 and any(x['path'].endswith('fresh-report.txt') for x in fresh['results']),fresh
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
  def complete(o,matched):
   assert o['matched']==matched and len(o['results'])==min(500,matched),o
   assert o['results_limited']==(matched>500) and o['truncated']==(matched>500),o
   assert not o['incomplete'] and not o['query_limited'] and not o['ranking_limited']
   assert o['depth_skipped']==o['errors']==o['read_errors']==o['name_errors']==0,o
  complete(result(201,'*.log'),2500)
  # 500 exact matches, then one additional match without increasing the heap.
  for i in range(500): (p/f'boundary-{i:05}.dat').touch()
  complete(result(203,'boundary-*.dat'),500)
  (p/'boundary-extra.dat').touch()
  complete(result(204,'boundary-*.dat'),501)
  # The query-size refusal and traversal cap are different actual causes.
  too_long=result(205,'x'*129)
  assert too_long['query_limited'] and too_long['incomplete'] and too_long['truncated']
  assert too_long['scanned']==too_long['matched']==0 and too_long['results']==[]
  assert not too_long['ranking_limited'] and too_long['depth_skipped']==0
  deep=p
  for _ in range(128): deep=deep/'d';deep.mkdir()
  (deep/'hidden-beyond-depth.txt').touch()
  limited=result(206,'*.txt')
  assert limited['matched']==3 and len(limited['results'])==3
  assert limited['depth_skipped']==1 and limited['incomplete'] and limited['truncated']
  assert not limited['query_limited'] and not limited['ranking_limited'] and not limited['results_limited']
  # Invalid UTF-8 paths are counted only if actually encountered, not as an
  # estimated count of unavailable descendants.
  import os
  bad=os.fsencode(p)+b'/invalid-\xff'
  fd=os.open(bad,os.O_CREAT|os.O_WRONLY|os.O_EXCL,0o600);os.close(fd)
  try:
   partial=result(207,'*.txt')
   assert partial['name_errors']==partial['errors']==1 and partial['read_errors']==0
   assert partial['matched']==3 and partial['incomplete'] and partial['depth_skipped']==1
  finally:os.unlink(bad)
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
