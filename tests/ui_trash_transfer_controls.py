"""Actual Qt Paste safe-boundary Pause/Resume/Cancel on owned Trash fixture."""
import fcntl,json,os,pathlib,signal,subprocess,tempfile,time,urllib.parse
ROOT=pathlib.Path(__file__).resolve().parents[1];GUI=pathlib.Path(os.environ.get('MYFM_GUI',ROOT/'build/qa/myfm'));CORE=pathlib.Path(os.environ.get('MYFM_CORE',ROOT/'target/qa/myfm'))
(ROOT/'.tmp').mkdir(exist_ok=True)
def wait(pred,proc,timeout=10):
 end=time.monotonic()+timeout
 while time.monotonic()<end:
  if pred():return
  if proc.poll() is not None:raise AssertionError(('early Qt terminal',proc.returncode,proc.stderr.read()))
  time.sleep(.02)
 raise AssertionError('timed out waiting for real worker/control')
for mode in ('pause','cancel','move'):
 with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='trash-control-ui-') as d:
  p=pathlib.Path(d);home=p/'home';home.mkdir();runtime=p/'runtime';runtime.mkdir(mode=0o700);data=p/'data';files=data/'Trash/files';info=data/'Trash/info';files.mkdir(parents=True);info.mkdir();dest=p/'dest';dest.mkdir();original=p/'original';original.mkdir()
  env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(p/'config'),XDG_CACHE_HOME=str(p/'cache'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(data),XDG_RUNTIME_DIR=str(runtime),QT_QPA_PLATFORM='offscreen',MYFM_TEST_TRASH_HOME_ONLY='1',MYFM_TRASH_CONTROL_UI_FIXTURE=str(p),MYFM_TRASH_CONTROL_UI_MODE=mode,DBUS_SESSION_BUS_ADDRESS='unix:path='+str(runtime/'no-bus'),DBUS_SYSTEM_BUS_ADDRESS='unix:path='+str(runtime/'no-system'))
  for name in ('first','second','third'):
   (files/name).write_text(name);(info/(name+'.trashinfo')).write_text('[Trash Info]\nPath='+urllib.parse.quote(str(original/name))+'\nDeletionDate=2026-12-28T00:00:00\n')
  rows={pathlib.Path(r['file']).name:r for r in json.loads(subprocess.check_output([CORE,"--core",'trash-list'],env=env,timeout=8))}
  args=[]
  for name in ('first','second','third'):
   r=rows[name];args += [r['file'],r['identity'],'',r['identity'],r['info_identity']]
  selection=subprocess.check_output([CORE,"--core",'trash-transfer-describe-checked',*args],env=env,timeout=8);(p/'selection.json').write_bytes(selection)
  sig={signal.SIGIO};previous=signal.pthread_sigmask(signal.SIG_BLOCK,sig)
  proc=None;leased=False
  with (files/'first').open('r+b') as held:
   try:
    if mode!='move':fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_WRLCK);leased=True
    proc=subprocess.Popen([GUI,dest,'--trash-transfer-controls-ui-test'],env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,start_new_session=True)
    if leased:
     # Only actual core's attempt to open the owned held file sends SIGIO.
     assert signal.sigtimedwait(sig,10) is not None,('no actual copy open',proc.poll())
     (p/'worker-held').touch();wait(lambda:(p/'control-sent').exists(),proc)
     fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_UNLCK);leased=False
    out,err=proc.communicate(timeout=15)
    assert proc.returncode==0 and 'TRASH_CONTROL_UI_PASS '+mode in err,(proc.returncode,err)
    expected=('first',) if mode=='cancel' else ('first','second','third')
    assert {f.name for f in dest.iterdir()}==set(expected)
    assert all((dest/n).read_text()==n for n in expected)
    for n in ('first','second','third'):
     assert (files/n).exists()==(mode!='move') and (info/(n+'.trashinfo')).exists()==(mode!='move')
    assert not list(original.iterdir());print('TRASH_CONTROL_UI_PASS',mode,flush=True)
   finally:
    if leased:fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_UNLCK)
    if proc is not None and proc.poll() is None:
     # Only this newly generated private process group; no live user app.
     os.killpg(proc.pid,signal.SIGTERM)
     try:proc.wait(timeout=5)
     except subprocess.TimeoutExpired:os.killpg(proc.pid,signal.SIGKILL);proc.wait()
    while signal.sigpending().intersection(sig):signal.sigtimedwait(sig,0)
    signal.pthread_sigmask(signal.SIG_SETMASK,previous)
