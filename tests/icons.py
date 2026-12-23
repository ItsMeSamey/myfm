import pathlib,struct,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp') as d:
 p=pathlib.Path(d)
 (p/'Test.desktop').write_text('[Desktop Entry]\nType=Application\nName=Example\nIcon=applications-system\n')
 (p/'Regular.txt').write_text('plain text')
 (p/'Subdir').mkdir();(p/'Subdir'/'.directory').write_text('[Desktop Entry]\nIcon=folder-blue\n')
 (p/'Link.desktop').symlink_to('Test.desktop')
 raw=subprocess.check_output([core,'scan',p])
 count,=struct.unpack_from('<I',raw)
 pool=raw[4+count*32:];rows={}
 for n in range(count):
  size,mtime,off,length,flags,unused=struct.unpack_from('<QqIIII',raw,4+n*32)
  rows[pool[off:off+length].decode()]=(flags,pool[off+length:off+length+(flags>>8)].decode())
 assert rows['Test.desktop'][1]=='applications-system'
 assert rows['Subdir'][1]=='folder-blue'
 assert rows['Regular.txt'][1]==''
 assert rows['Link.desktop'][1]==''
 print('Rust desktop and folder custom MIME icons, symlink guard passed')
