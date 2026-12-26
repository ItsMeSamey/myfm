"""Restore only the exact tracked source archive and verify its Git blob tree."""
import hashlib as H, pathlib as P, re, stat, tarfile, os, sys
root=P.Path(sys.argv[1]); inp=P.Path('/input')
assert root.is_dir() and not any(root.iterdir())
expected={}
for row in (inp/'source.git-tree').read_text().splitlines():
 meta,name=row.split('\t',1);mode,kind,oid=meta.split();p=P.PurePosixPath(name)
 assert mode in ('100644','100755') and kind=='blob' and re.fullmatch('[0-9a-f]{40}',oid)
 assert not p.is_absolute() and str(p)==name and all(x not in ('','.','..','.git') for x in p.parts) and name not in expected
 expected[name]=(mode,oid)
assert 1<=len(expected)<=10000
dirs={str(d) for n in expected for d in P.PurePosixPath(n).parents if str(d)!='.'}
assert not dirs.intersection(expected)
seen=set();seen_dirs=set();total=0;members=0
with tarfile.open(inp/'source.tar','r:') as t:
 for e in t:
  members+=1;assert members<=20000
  if e.isdir():
   assert e.name in dirs and e.name not in seen_dirs and e.size==0
   seen_dirs.add(e.name);continue
  assert e.type in (tarfile.REGTYPE,tarfile.AREGTYPE) and not e.issparse() and e.name in expected and e.name not in seen and 0<=e.size<=16*1024*1024
  data=t.extractfile(e).read();mode,oid=expected[e.name]
  assert len(data)==e.size and bool(e.mode&0o111)==(mode=='100755')
  assert H.sha1(f'blob {len(data)}\0'.encode()+data).hexdigest()==oid
  total+=len(data);assert total<=64*1024*1024
  f=root/e.name;f.parent.mkdir(parents=True,exist_ok=True)
  with f.open('xb') as out:out.write(data)
  f.chmod(0o755 if mode=='100755' else 0o644)
  seen.add(e.name)
assert seen==expected.keys() and seen_dirs==dirs
for name in ('myfm-arch-qualification.sh','verify-source.py','arch-package-closure.txt','ui-selection.pin'):
 assert (root/'ci'/name).read_bytes()==(inp/name).read_bytes()
print(f'EXACT_TRACKED_SOURCE_PASS files={len(seen)} bytes={total}')
