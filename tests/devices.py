"""Read-only partition metadata; never mount/unmount/eject a real device."""
import pathlib,subprocess,json
root=pathlib.Path(__file__).resolve().parents[1]
rows=json.loads(subprocess.check_output([root/'target/release/myfm-core','devices']))
for r in rows:
 assert r['path'].startswith('/dev/') and r['label']
 assert min(r['total'],r['used'],r['available'])>=0
 if not r['mount']:assert r['total']==r['used']==r['available']==0
 if r['mount']=='/':assert r['protected']
print(f'Read-only partitions: {len(rows)} entries, mounted usage and protected system mount semantics passed')
