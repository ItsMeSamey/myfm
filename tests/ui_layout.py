import pathlib,subprocess,tempfile,os
root=pathlib.Path(__file__).resolve().parents[1]
env=dict(os.environ,XDG_RUNTIME_DIR=f'/run/user/{os.getuid()}',WAYLAND_DISPLAY='wayland-1',QT_QPA_PLATFORM='wayland')
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-layout-') as d:
 p=pathlib.Path(d)
 for count in (4,40):
  fixture=p/str(count);fixture.mkdir()
  for n in range(count):(fixture/f'item-{n:03}.txt').touch()
  r=subprocess.run([root/'build/myfm',fixture,'--self-test','--layout-test'],env=env,capture_output=True,text=True,timeout=20)
  assert r.returncode==0,(count,r.returncode,r.stderr)
  print(f'{count} files: grid layout rule passed')
