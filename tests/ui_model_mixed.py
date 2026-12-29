import pathlib,subprocess,tempfile,os
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-mixed-') as d:
 p=pathlib.Path(d)
 for name in ('a.txt','b.txt','c.txt','d.txt','e.txt'):(p/name).write_text(name)
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'))
 r=subprocess.run([root/'build/qa/myfm',p,'--model-mixed-test'],env=env,capture_output=True,text=True,timeout=20)
 assert r.returncode==0,(r.returncode,r.stderr)
 assert {x.name for x in p.iterdir()}=={'a.txt','bb.txt','c.txt','dd.txt','e.txt'}
 print('Native model: disjoint inserts/removals, no reset, selected file retained passed')
