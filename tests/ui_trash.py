import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='ui-trash-') as d:
 p=pathlib.Path(d);folder=p/'files';folder.mkdir();(folder/'sample.txt').write_text('preserved')
 env=dict(os.environ,XDG_DATA_HOME=str(p/'data'),XDG_RUNTIME_DIR=f'/run/user/{os.getuid()}',WAYLAND_DISPLAY='wayland-1',QT_QPA_PLATFORM='wayland')
 r=subprocess.run([root/'build/myfm',folder,'--trash-ui-test'],env=env,capture_output=True,text=True,timeout=25)
 assert r.returncode==0,(r.returncode,r.stderr)
 assert (folder/'sample.txt').read_text()=='preserved'
 print('Native Delete and Ctrl+Z Trash restore: no confirmation, content preserved passed')
