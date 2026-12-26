#!/usr/bin/python3
"""Trusted host-only continuation verifier. Raw archive, no automatic extraction."""
import hashlib as H, pathlib as P, os, sys, stat, re, zipfile, json
base=P.Path(sys.argv[1]);uid=os.getuid()
def owned_dir(name,parent=None):
 fd=os.open(name,os.O_RDONLY|os.O_DIRECTORY|os.O_NOFOLLOW,dir_fd=parent)
 st=os.fstat(fd);assert stat.S_ISDIR(st.st_mode) and st.st_uid==uid and not st.st_mode&0o077
 return fd
root=owned_dir(base);download=owned_dir('prior-download',root);inputs=owned_dir('input',root)
names=os.listdir(download);assert len(names)==1
name=names[0];assert re.fullmatch(r'[A-Za-z0-9_.-]{1,160}\.zip',name)
before=os.stat(name,dir_fd=download,follow_symlinks=False)
def ident(s):return (s.st_dev,s.st_ino,s.st_uid,s.st_nlink,s.st_mode,s.st_size,s.st_mtime_ns,s.st_ctime_ns)
assert stat.S_ISREG(before.st_mode) and before.st_uid==uid and before.st_nlink==1 and stat.S_IMODE(before.st_mode) in (0o600,0o644) and before.st_size==26179830
fd=os.open(name,os.O_RDONLY|os.O_NOFOLLOW|os.O_NONBLOCK,dir_fd=download)
with os.fdopen(fd,'rb') as f:
 assert ident(os.fstat(f.fileno()))==ident(before)
 assert H.file_digest(f,'sha256').hexdigest()=='1fc0daf50c445050b1711381b8e3722b8a1f6c1e96db4cee8579ad3129943a7e'
 f.seek(0)
 with zipfile.ZipFile(f) as z:
  expected=set("""actual.SRCINFO cargo-fetch.log container.log container.status controlled_directory.log controlled_directory.status controlled_regular_copy.log controlled_regular_copy.status copy_child_wait_tests.log copy_child_wait_tests.status core-static-build.log core-static.sha256 core-test-build.log core-test.jsonl delete-tests.log delete-tests.status image-digests.log input.sha256 operation_tasks.log operation_tasks.status pkg-db.log pkg-db.sha256.log pkg-install.log resource.log retained-libmyfm_ui.a retained-myfm-core self_copy-controlled_tests.log self_copy-controlled_tests.status self_copy.log self_copy.status source-verify.log source.commit source.tree stage-ui.log toolchain-closure.log tools.log ui-archive.log ui-module.digest""".split())
  assert len(expected)==38
  items=z.infolist();assert len(items)==39
  seen={};total=0
  for i in items:
   assert i.filename in expected|{'HOST_SHA256SUMS'} and i.filename not in seen and not i.is_dir() and stat.S_IFMT(i.external_attr>>16) in (0,stat.S_IFREG) and not(i.flag_bits&1)
   assert 0<=i.file_size<=(32 if i.filename.startswith('retained-') else 8)*1024*1024
   total+=i.file_size;assert total<=128*1024*1024
   seen[i.filename]=i
  assert set(seen)==expected|{'HOST_SHA256SUMS'}
  manifest=z.read('HOST_SHA256SUMS');assert H.sha256(manifest).hexdigest()=='aeefcee829838ee4a48947ea39763354fdb6784a66b7bb489d39fd86da60fe68'
  rows={}
  for line in manifest.decode('ascii').splitlines():
   m=re.fullmatch(r'([a-f0-9]{64})  ([a-zA-Z0-9_.-]+)',line);assert m
   h,n=m.groups();assert n in expected and n not in rows;rows[n]=h
  assert set(rows)==expected
  for n,h in rows.items():assert H.sha256(z.read(n)).hexdigest()==h
  assert z.read('source.commit')==b'e5367f50a7e4d6706c47c670edbb4517c800075c\n'
  assert z.read('source.tree')==b'aa1bf1f31983de480e5990eb40ad5c7c142284d6\n'
  assert rows['input.sha256']=='20ad501b46c97638c609854ef625e811a13974ba05196c2c25445933fd80ab7e'
  assert z.read('container.status')==b'1\n' and z.read('controlled_directory.status')==b'1\n'
  assert b'Private copy payload moved or missing; cleanup unverified' in z.read('controlled_directory.log')
  for t in ('self_copy-controlled_tests','delete-tests','copy_child_wait_tests','self_copy','operation_tasks','controlled_regular_copy'):
   assert z.read(t+'.status')==b'0\n'
  for t,c in (('self_copy-controlled_tests',13),('delete-tests',6),('copy_child_wait_tests',3)):
   assert re.search(rb'^test result: ok\. '+str(c).encode()+rb' passed; 0 failed; 0 ignored;',z.read(t+'.log'),re.M)
  assert z.read('ui-module.digest')==b'127cea5709238d9c414c69024d08cff48e7dd9d4c6eba1f7f42beaa9beea1364\n'
  for n,h in {'toolchain-closure.log':'12f7586c9ec0e0d3e0a509698402c836053cf71149f6ad61e104152695de8b7b','tools.log':'c1e4e324fbc0755f85ee42fee68d7250cd4c8e3260472562027f1f2c144076ab','actual.SRCINFO':'e6e6fdfe4e357fdd2d9a8f66d4b7fed074ad5424fc42cc6db7bcb0d82cfc6af8','stage-ui.log':'eb4311fd49adf51b96e1775e7e75396d798ba555e17dfc0589846ee889ad551c'}.items():assert rows[n]==h
  approved={'retained-myfm-core':(2074096,'5722d26ff64cad0bade4c559546e9994c4dd7d0071938f033519e945ec235349'),'retained-libmyfm_ui.a':(24030176,'f55e6d106c501e0e18b3653a22f33cfcd3fa3afaafcb3988017ab8b697bdf43e')}
  retained={}
  for n,(size,h) in approved.items():
   data=z.read(n);assert len(data)==size and rows[n]==h and H.sha256(data).hexdigest()==h
   retained[n]=data
 assert ident(os.fstat(f.fileno()))==ident(before) and ident(os.stat(name,dir_fd=download,follow_symlinks=False))==ident(before)
# Only two exact approved members are copied after all archive checks. No
# extraction of scripts, paths, modes or arbitrary executables; fresh 0400 data.
for n,data in retained.items():
 fd=os.open(n,os.O_WRONLY|os.O_CREAT|os.O_EXCL|os.O_NOFOLLOW,0o400,dir_fd=inputs)
 with os.fdopen(fd,'wb') as f:f.write(data)
print('MYFM_PRIOR_RAW_ARCHIVE_AND_ALL38_MEMBERS_EXACT_PASS')
print(json.dumps({'run':51992719467,'attempt':1,'artifact':17929726714,'zip_sha256':'1fc0daf50c445050b1711381b8e3722b8a1f6c1e96db4cee8579ad3129943a7e','size':26179830,'manifest_sha256':'aeefcee829838ee4a48947ea39763354fdb6784a66b7bb489d39fd86da60fe68','selected':approved},sort_keys=True))
