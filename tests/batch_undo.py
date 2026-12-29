import pathlib,subprocess,tempfile,json
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/qa/myfm'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d);src=p/'source';dst=p/'target';src.mkdir();dst.mkdir()
 (src/'good').write_text('preserve');(src/'blocked').write_text('old');(dst/'blocked').write_text('existing')
 r=subprocess.run([core,"--core",'batch-progress','move',dst,src/'good',src/'blocked'],text=True,capture_output=True)
 assert r.returncode!=0 and (dst/'good').read_text()=='preserve' and (src/'blocked').read_text()=='old'
 undo=[json.loads(line[5:]) for line in r.stdout.splitlines() if line.startswith('undo ')]
 assert len(undo)==1 and pathlib.Path(undo[0]['from'])==dst/'good'
 assert undo[0]['to']==str(src/'good') and undo[0]['identity'].count(':')==5
 subprocess.run([core,"--core",'undo-move',undo[0]['from'],undo[0]['to'],undo[0]['identity']],check=True,capture_output=True)
 assert (src/'good').read_text()=='preserve' and not (dst/'good').exists()
 print('Partial move: completed item undo recorded, failed item intact, reverse passed')
