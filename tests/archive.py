"""Archive virtual directory, nested streaming, safe extraction/compression."""
import gzip, io, os, pathlib, struct, subprocess, tarfile, tempfile, urllib.parse, zipfile, time
root=pathlib.Path(__file__).resolve().parents[1]
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/qa/myfm'))
def enc(s):return urllib.parse.quote(str(s),safe='')
def uri(p,member=''):return 'archive:/'+enc(p)+'!/'+enc(member)
def command(*args,check=True):return subprocess.run([core,"--core",*map(str,args)],capture_output=True,check=check)
def scan(p):
 data=command('scan',p).stdout
 count,=struct.unpack_from('<I',data); names=data[4+32*count:]; rows={}
 for i in range(count):
  size,mtime,offset,length,flags,reserved=struct.unpack_from('<QqIIII',data,4+32*i)
  rows[names[offset:offset+length].decode()]=(bool(flags&1),size)
 return rows
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='archive-') as tmp:
 d=pathlib.Path(tmp); inner=io.BytesIO()
 with zipfile.ZipFile(inner,'w',compression=zipfile.ZIP_DEFLATED) as z:
  z.writestr('deep/nested.txt','nested hello')
 outer=d/'spaced ! archive.zip'
 with zipfile.ZipFile(outer,'w',compression=zipfile.ZIP_DEFLATED) as z:
  z.writestr('dir/inner.zip',inner.getvalue());z.writestr('dir/日本語.txt','日本語');z.writestr('readme.txt','hello');z.writestr('empty/','');z.writestr('../escape','bad');z.writestr('/absolute','bad')
 assert set(scan(uri(outer)))=={'dir','empty','readme.txt'}
 assert scan(uri(outer,'empty'))=={}
 assert set(scan(uri(outer,'dir')))=={'inner.zip','日本語.txt'}
 nested=uri(outer,'dir/inner.zip')+'!/'
 assert scan(nested)=={'deep':(True,0)}
 assert scan(nested+enc('deep'))=={'nested.txt':(False,12)}
 # Resolve slash-edited paths by the actual member kind, not extension.
 assert command('archive-locate',uri(outer),'dir/inner.zip/deep').stdout.decode()==nested+enc('deep')
 assert command('archive-locate',uri(outer),'dir/inner.zip').stdout.decode()==nested
 assert command('archive-locate',uri(outer),'empty').stdout.decode()==uri(outer,'empty')
 assert command('archive-locate',uri(outer),'readme.txt/unknown',check=False).returncode!=0
 assert command('archive-locate',uri(outer),'../escape',check=False).returncode!=0
 path_types=d/'path types % !.zip'
 typed_inner=io.BytesIO()
 with zipfile.ZipFile(typed_inner,'w') as z:z.writestr('space % ! 日本語/nested.txt','ok')
 with zipfile.ZipFile(path_types,'w') as z:
  z.writestr('folder.zip/sub/file.txt','directory, not an archive')
  z.writestr('folder.zip/inner ! %.zip',typed_inner.getvalue())
 typed=uri(path_types,'folder.zip/inner ! %.zip')+'!/'+enc('space % ! 日本語')
 assert command('archive-locate',uri(path_types),'folder.zip/sub').stdout.decode()==uri(path_types,'folder.zip/sub')
 assert command('archive-locate',uri(path_types),'folder.zip/inner ! %.zip/space % ! 日本語').stdout.decode()==typed
 assert scan(typed)=={'nested.txt':(False,2)}

 out=d/'member.txt';command('archive-member',nested+enc('deep/nested.txt'),out);assert out.read_text()=='nested hello'
 assert command('archive-member',nested+enc('deep/nested.txt'),out,check=False).returncode!=0 and out.read_text()=='nested hello'
 assert command('archive-extract',uri(outer),d/'unsafe',check=False).returncode!=0 and not (d/'unsafe').exists() and not (d/'escape').exists()
 safe=d/'safe.zip'
 with zipfile.ZipFile(safe,'w') as z:z.writestr('dir/日本語.txt','日本語');z.writestr('empty/','')
 extracted=d/'extracted';command('archive-extract',uri(safe),extracted);assert (extracted/'dir'/'日本語.txt').read_text()=='日本語';assert (extracted/'empty').is_dir()
 assert command('archive-member',uri(outer,'../escape'),d/'bad',check=False).returncode!=0
 assert command('scan',uri(outer,'absent'),check=False).returncode!=0
 empty=d/'empty.zip'
 with zipfile.ZipFile(empty,'w'):pass
 assert scan(uri(empty))=={}
 # Archive admission must never open a special inode for I/O. Existing
 # regular-file symlinks remain browsable. Bound each check so a blocking
 # FIFO open is caught even when SIGTERM's cooperative cancellation cannot
 # interrupt it.
 fifo=d/'blocked.zip';os.mkfifo(fifo,0o600)
 fifo_link=d/'blocked-link.zip';fifo_link.symlink_to(fifo)
 for special in (fifo,fifo_link):
  for args in (('scan',uri(special)),('archive-member',uri(special,'x'),d/'fifo-member'),('archive-extract',uri(special),d/'fifo-extract')):
   run=subprocess.run([core,"--core",*map(str,args)],capture_output=True,timeout=2)
   assert run.returncode!=0 and b'not a regular file' in run.stderr, (args,run.stderr)
 assert not (d/'fifo-member').exists() and not (d/'fifo-extract').exists()
 regular_link=d/'regular-link.zip';regular_link.symlink_to(safe)
 assert scan(uri(regular_link))==scan(uri(safe))
 # A raw bidder accepts any bytes; a compression suffix alone is not
 # evidence of a recognized compressed stream. Reject fake local and
 # nested archives before listing, preview or edited-location resolution.
 for suffix in ('.gz','.xz','.bz2','.zst'):
  fake=d/('fake'+suffix);fake.write_bytes(b'ordinary uncompressed text')
  for args in (('scan',uri(fake)),('archive-locate',uri(fake),''),('archive-member',uri(fake,'fake'),d/('fake-out'+suffix))):
   assert command(*args,check=False).returncode!=0,args
  assert not (d/('fake-out'+suffix)).exists()
 empty_fake=d/'empty-fake.gz';empty_fake.write_bytes(b'')
 assert command('scan',uri(empty_fake),check=False).returncode!=0
 fake_nested=d/'raw-bids.zip'
 with zipfile.ZipFile(fake_nested,'w') as z:
  z.writestr('fake.gz','ordinary uncompressed text')
  z.writestr('real.gz',gzip.compress(b'legitimate nested stream'))
 for locator in ('fake.gz','fake.gz/fake'):
  assert command('archive-locate',uri(fake_nested),locator,check=False).returncode!=0
 assert command('scan',uri(fake_nested,'fake.gz')+'!/',check=False).returncode!=0
 real_nested=uri(fake_nested,'real.gz')+'!/'
 assert command('archive-locate',uri(fake_nested),'real.gz').stdout.decode()==real_nested
 assert set(scan(real_nested))=={'real'}
 out=d/'real-nested';command('archive-member',real_nested+enc('real'),out);assert out.read_bytes()==b'legitimate nested stream'
 # Duplicate explicit directories are invalid at an edited destination,
 # not only when a subsequent scan attempts to show that directory.
 dup_dir=d/'duplicate-directory.zip'
 with zipfile.ZipFile(dup_dir,'w') as z:z.writestr('folder/','');z.writestr('folder/','')
 assert command('archive-locate',uri(dup_dir),'folder',check=False).returncode!=0
 # A plain compressed stream's synthesized name must be a safe ordinary
 # child, and actual tar metadata must not depend on filename extension.
 for name in ('.gz','..gz','...gz'):
  raw=d/name;raw.write_bytes(gzip.compress(b'raw'))
  assert set(scan(uri(raw)))=={'data'}
  out=d/('decoded-'+name);command('archive-member',uri(raw,'data'),out);assert out.read_bytes()==b'raw'
 disguised=d/'compressed-tar.gz'
 with tarfile.open(disguised,'w:gz') as f:
  info=tarfile.TarInfo('data');info.size=4;f.addfile(info,io.BytesIO(b'tar!'))
 assert scan(uri(disguised))=={'data':(False,4)}
 out=d/'tar-data';command('archive-member',uri(disguised,'data'),out);assert out.read_bytes()==b'tar!'
 duplicate=d/'duplicate.zip'
 with zipfile.ZipFile(duplicate,'w') as z:
  z.writestr('same','one');z.writestr('same','two')
 assert command('scan',uri(duplicate),check=False).returncode!=0
 assert command('archive-member',uri(duplicate,'same'),d/'dup-result',check=False).returncode!=0 and not (d/'dup-result').exists()
 assert command('archive-extract',uri(duplicate),d/'dup-dir',check=False).returncode!=0 and not (d/'dup-dir').exists()
 # A file and its own descendant cannot coexist as one virtual directory
 # entry. Reject both metadata orderings and every direct/nested path.
 for reverse in (False,True):
  conflict=d/f'conflict-{reverse}.zip'
  records=[('file','file'),('file/inside','child')]
  if reverse:records.reverse()
  with zipfile.ZipFile(conflict,'w') as z:
   for name,content in records:z.writestr(name,content)
  nested_conflict=d/f'nested-conflict-{reverse}.zip'
  with zipfile.ZipFile(nested_conflict,'w') as z:z.write(conflict,'conflict.zip')
  for virtual in (uri(conflict),uri(nested_conflict,'conflict.zip')+'!/'):
   for suffix in ('','file'):
    assert command('scan',virtual+enc(suffix),check=False).returncode!=0
   for suffix in ('file','file/inside'):
    out=d/f'conflict-preview-{reverse}'
    assert command('archive-member',virtual+enc(suffix),out,check=False).returncode!=0 and not out.exists()
   out=d/f'conflict-extract-{reverse}'
   assert command('archive-extract',virtual+enc('file'),out,check=False).returncode!=0 and not out.exists()
 # Valid component prefixes remain distinct; an explicit directory after
 # an implicit one is legal, and its own file is still readable.
 normal=d/'prefix-ok.zip'
 with zipfile.ZipFile(normal,'w') as z:
  z.writestr('alpha/child','ok');z.writestr('alpha/','');z.writestr('alphabet','separate')
 assert scan(uri(normal))=={'alpha':(True,0),'alphabet':(False,8)}
 out=d/'prefix-member';command('archive-member',uri(normal,'alpha/child'),out);assert out.read_bytes()==b'ok'
 # Corrupt compressed payload fails without publishing partial data.
 corrupt=d/'corrupt.zip'
 with zipfile.ZipFile(corrupt,'w',compression=zipfile.ZIP_STORED) as z:z.writestr('corrupt.txt','unique-content-crc')
 data=corrupt.read_bytes().replace(b'unique-content-crc',b'broken-content-crc')
 corrupt.write_bytes(data)
 assert command('archive-member',uri(corrupt,'corrupt.txt'),d/'crc',check=False).returncode!=0 and not (d/'crc').exists()
 # Fresh private staging excludes symlinks and avoids existing destination.
 linktar=d/'links.tar'
 with tarfile.open(linktar,'w') as f:
  link=tarfile.TarInfo('link');link.type=tarfile.SYMTYPE;link.linkname=str(d);f.addfile(link)
  info=tarfile.TarInfo('link/inside');info.size=4;f.addfile(info,io.BytesIO(b'safe'))
 assert command('archive-extract',uri(linktar),d/'links',check=False).returncode!=0 and not (d/'links').exists() and not (d/'inside').exists()
 # Native tar reader and nested ZIP embedded in compressed tar.
 tar=d/'fixture.tar.xz'
 with tarfile.open(tar,'w:xz') as f:
  info=tarfile.TarInfo('payload.zip');info.size=len(inner.getvalue());f.addfile(info,io.BytesIO(inner.getvalue()))
 assert 'payload.zip' in scan(uri(tar));assert 'deep' in scan(uri(tar,'payload.zip')+'!/')
 # Drag export uses aggregate caller budgets and never publishes incomplete members.
 dragroot=d/'drag';dragroot.mkdir()
 def stamp(path):
  st=path.stat()
  return ':'.join(map(str,(st.st_dev,st.st_ino,st.st_ctime_ns//10**9,st.st_ctime_ns%10**9,st.st_size,st.st_mtime_ns//10**9,st.st_mtime_ns%10**9)))
 selected_stamp=stamp(outer)
 f=dragroot/'nested.txt'
 assert command('archive-export',nested+enc('deep/nested.txt'),f,'file',12,1,selected_stamp).stdout.strip()==b'12 1'
 assert f.read_bytes()==b'nested hello'
 assert command('archive-export',nested+enc('deep/nested.txt'),dragroot/'too-small','file',11,1,selected_stamp,check=False).returncode!=0
 assert not (dragroot/'too-small').exists()
 folder=dragroot/'deep'
 assert command('archive-export',nested+enc('deep'),folder,'directory',12,2,selected_stamp).stdout.strip()==b'12 2'
 assert (folder/'nested.txt').read_bytes()==b'nested hello'
 assert command('archive-export',nested+enc('deep'),dragroot/'nodes','directory',12,1,selected_stamp,check=False).returncode!=0
 assert not (dragroot/'nodes').exists()
 assert command('archive-export',nested+enc('deep'),dragroot/'bytes','directory',11,10,selected_stamp,check=False).returncode!=0
 assert not (dragroot/'bytes').exists()
 # A replacement archive at the same path cannot satisfy the selected stamp.
 chosen=d/'chosen.zip'
 chosen.write_bytes(outer.read_bytes())
 old_stamp=stamp(chosen)
 replacement=d/'replacement.zip';replacement.write_bytes(outer.read_bytes());replacement.replace(chosen)
 selected_nested=uri(chosen,'dir/inner.zip')+'!/'
 for member,kind in [('deep/nested.txt','file'),('deep','directory')]:
  target=dragroot/('stale-'+kind)
  result=command('archive-export',selected_nested+enc(member),target,kind,100,10,old_stamp,check=False)
  assert result.returncode!=0 and b'changed' in result.stderr and not target.exists()
  assert command('archive-export',selected_nested+enc(member),target,kind,100,10,stamp(chosen)).returncode==0

 # Compression output format and no-overwrite publication.
 src=d/'src';src.mkdir();(src/'file.txt').write_text('abc')
 for suffix in ('.zip','.tar.gz','.tar.xz','.tar','.tar.zst','.tar.bz2','.xz'):
  target=d/('new'+suffix);command('archive',target,src,'file.txt');rows=scan(uri(target));assert rows, suffix
  assert command('archive',target,src,'file.txt',check=False).returncode!=0
  name=next(iter(rows));dest=d/('result'+suffix);command('archive-member',uri(target,name),dest);assert dest.read_text()=='abc',suffix
 sev=d/'seven.7z';subprocess.run(['bsdtar','-c','--format=7zip','-f',str(sev),'-C',str(src),'file.txt'],check=True);assert scan(uri(sev))['file.txt']==(False,3)
 # Cancel while private staging exists, not before the handler is installed.
 long=d/'long.zip'
 with zipfile.ZipFile(long,'w',compression=zipfile.ZIP_DEFLATED) as z:
  with z.open('large.bin','w') as f:
   block=b'\0'*(1024*1024)
   for _ in range(128):f.write(block)
 dest=d/'cancelled'
 proc=subprocess.Popen([core,"--core",'archive-extract',uri(long),dest],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
 deadline=time.monotonic()+3
 while not list(d.glob('.myfm-extract-*')) and proc.poll() is None and time.monotonic()<deadline:time.sleep(.001)
 assert list(d.glob('.myfm-extract-*')), 'operation completed before cancellation fixture could observe staging'
 proc.terminate();proc.communicate(timeout=5)
 assert proc.returncode!=0 and not dest.exists() and not list(d.glob('.myfm-extract-*'))
 print('Native archive scan/nested ZIP+tar, Unicode, traversal rejection, safe extraction, 7 compression formats passed')
