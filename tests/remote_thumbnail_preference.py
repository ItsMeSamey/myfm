import pathlib,subprocess,os,select,time,sys,stat
assert len(sys.argv)==3
exe=pathlib.Path(sys.argv[1]).resolve(strict=True);scratch=pathlib.Path(sys.argv[2]).resolve(strict=True)
assert scratch.is_dir() and scratch.stat().st_uid==os.getuid() and stat.S_IMODE(scratch.stat().st_mode)==0o700 and not any(scratch.iterdir())
root=scratch/'config';root.mkdir(mode=0o700)
env=dict(os.environ,HOME=str(scratch),XDG_CONFIG_HOME=str(root))
procs=[]
def expect(p,*rows):
 for row in rows:
  assert select.select([p.stdout],[],[],3)[0],row
  s=p.stdout.readline();assert s.decode().strip()==row,(row,s)
def start(yes):
 p=subprocess.Popen([exe],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,bufsize=0);procs.append(p);expect(p,'a '+yes,'b '+yes);return p
def send(p,c):p.stdin.write(c.encode());p.stdin.flush()
def pair(p,v):
 got=[]
 for _ in range(2):
  assert select.select([p.stdout],[],[],3)[0]
  got.append(p.stdout.readline().decode().strip())
 assert sorted(got)==['a '+v,'b '+v],got
def no(p):assert not select.select([p.stdout],[],[],.2)[0]
try:
 a=start('1');b=start('1');assert not list(root.rglob('*'))
 send(a,'0');pair(a,'0');pair(b,'0');no(a);no(b)
 f=root/'ItsMeSamey/myfm.conf';assert 'remoteThumbnails=false' in f.read_text();inode=f.stat().st_ino
 c=start('0');send(b,'1');pair(b,'1');pair(a,'1');pair(c,'1');assert f.stat().st_ino!=inode
 send(c,'0');pair(c,'0');pair(a,'0');pair(b,'0');no(a);no(b);no(c)
 # A same-content unrelated QSettings replacement produces no feedback.
 old=f.read_text();tmp=f.with_name('owned-replacement');tmp.write_text(old+'unrelated=true\n');tmp.replace(f);time.sleep(.2);no(a);no(b);no(c)
 # Actual atomic replacement and in-place writes both observed.
 tmp.write_text('[General]\nremoteThumbnails=true\n');tmp.replace(f);pair(a,'1');pair(b,'1');pair(c,'1')
 f.write_text('[General]\nremoteThumbnails=false\n');pair(a,'0');pair(b,'0');pair(c,'0')
 print('PREFERENCE PASS three real processes, two live observers each, no read writes, first creation, repeated atomic replace, in-place, unrelated no feedback')
finally:
 for p in procs:
  if p.poll() is None:send(p,'q')
  p.wait(timeout=3)
