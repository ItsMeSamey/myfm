"""Private same-user launcher IPC opens an analysis tab in the existing window."""
import os,pathlib,socket,subprocess,tempfile,time
root=pathlib.Path(__file__).resolve().parents[1]
def exercise(long_runtime=False):
 with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='usage-ipc-') as d:
  p=pathlib.Path(d);runtime=(p/('long-'+'x'*96)/'runtime') if long_runtime else p/'runtime';runtime.mkdir(parents=True,mode=0o700);folder=p/'owned';folder.mkdir();(folder/'sample.bin').write_bytes(b'owned fixture')
  env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_RUNTIME_DIR=str(runtime),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',DBUS_SESSION_BUS_ADDRESS='unix:path='+str(runtime/'no-bus'))
  # In a private Wayland test preserve the compositor runtime rather than replacing it.
  if env['QT_QPA_PLATFORM']=='wayland':env['XDG_RUNTIME_DIR']=os.environ['XDG_RUNTIME_DIR'];runtime=pathlib.Path(env['XDG_RUNTIME_DIR'])
  proc=subprocess.Popen([root/'build/qa/myfm',folder,'--usage-ipc-test'],env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
  try:
   end=time.monotonic()+5
   while not (runtime/'myfm-usage.sock').exists() and proc.poll() is None and time.monotonic()<end:time.sleep(.025)
   assert (runtime/'myfm-usage.sock').exists(),'private usage IPC not listening'
   # Oversized same-user request must be disconnected, not buffer arbitrary
   # data or poison the subsequent legitimate launcher connection.
   fd=os.open(runtime,os.O_RDONLY|os.O_DIRECTORY|os.O_CLOEXEC)
   try:
    with socket.socket(socket.AF_UNIX) as bad:
     bad.settimeout(3);bad.connect(f'/proc/self/fd/{fd}/myfm-usage.sock')
     try:bad.sendall(b'x'*8192);assert bad.recv(1)==b''
     except (BrokenPipeError,ConnectionResetError):pass
   finally:os.close(fd)
   forwarded=subprocess.run([root/'build/qa/myfm','--usage',folder],env=env,capture_output=True,timeout=5);assert forwarded.returncode==0,forwarded.stderr
   out,err=proc.communicate(timeout=12);assert proc.returncode==0,(proc.returncode,err)
  finally:
   if proc.poll() is None:proc.kill();proc.wait()
exercise()
if os.environ.get('MYFM_TEST_PLATFORM','offscreen')!='wayland':exercise(True)
print('Usage launcher forwarded to existing private main-window analysis tabs, including long runtime paths')
