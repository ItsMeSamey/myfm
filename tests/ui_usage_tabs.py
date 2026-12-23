"""Private same-user launcher IPC opens an analysis tab in the existing window."""
import os,pathlib,subprocess,tempfile,time
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='usage-ipc-') as d:
 p=pathlib.Path(d);runtime=p/'runtime';runtime.mkdir(mode=0o700);folder=p/'owned';folder.mkdir();(folder/'sample.bin').write_bytes(b'owned fixture')
 env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),XDG_RUNTIME_DIR=str(runtime),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',DBUS_SESSION_BUS_ADDRESS='unix:path='+str(runtime/'no-bus'))
 # In a private Wayland test preserve the compositor runtime rather than replacing it.
 if env['QT_QPA_PLATFORM']=='wayland':env['XDG_RUNTIME_DIR']=os.environ['XDG_RUNTIME_DIR'];runtime=pathlib.Path(env['XDG_RUNTIME_DIR'])
 proc=subprocess.Popen([root/'build/myfm',folder,'--usage-ipc-test'],env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
 try:
  end=time.monotonic()+5
  while not (runtime/'myfm-usage.sock').exists() and proc.poll() is None and time.monotonic()<end:time.sleep(.025)
  assert (runtime/'myfm-usage.sock').exists(),'private usage IPC not listening'
  forwarded=subprocess.run([root/'build/myfm','--usage',folder],env=env,capture_output=True,timeout=5);assert forwarded.returncode==0,forwarded.stderr
  out,err=proc.communicate(timeout=12);assert proc.returncode==0,(proc.returncode,err)
 finally:
  if proc.poll() is None:proc.kill();proc.wait()
print('Usage launcher forwarded to the existing private main-window analysis tab')
