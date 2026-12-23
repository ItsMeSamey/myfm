"""Permanent deletion only on explicitly owned disposable fixture paths."""
import json,os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='usage-delete-') as d:
 p=pathlib.Path(d);target=p/'selected';target.mkdir();outside=p/'outside.txt';outside.write_text('retained')
 (target/'child.txt').write_text('remove');(target/'link').symlink_to(outside)
 r=subprocess.run([root/'target/release/myfm-core','batch-progress','delete','',target],capture_output=True,text=True,timeout=10)
 assert r.returncode==0,r.stderr
 changed=[json.loads(x[8:]) for x in r.stdout.splitlines() if x.startswith('changed ')]
 assert changed==[{'path':str(target),'recursive':True}],changed
 assert not target.exists() and outside.read_text()=='retained'
 print('Explicit permanent delete removed only owned selection, retained symlink target, emitted exact cache invalidation')
