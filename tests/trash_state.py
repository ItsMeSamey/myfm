import pathlib,os,subprocess,tempfile,json
root=pathlib.Path(__file__).resolve().parents[1];core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as tmp:
 p=pathlib.Path(tmp);env=dict(os.environ,XDG_DATA_HOME=str(p/'data'));f=p/'state-file.txt';f.write_text('test')
 def run(*args):return subprocess.check_output([core,*map(str,args)],env=env)
 before=json.loads(run('trash-state'))
 run('trash',f);state=json.loads(run('trash-state'));assert state['full'] and str(p/'data'/'Trash'/'files') in state['watch']
 row=next(x for x in json.loads(run('trash-list')) if x['original']==str(f));run('restore',row['file']);assert f.read_text()=='test'
 after=json.loads(run('trash-state'));assert after['full']==before['full']
 print('Event-driven Trash state, watcher paths and restore passed')
