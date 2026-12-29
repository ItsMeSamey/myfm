"""Actual Qt hide/expose, coalesced watcher refresh and continuing usage worker."""
from qa_bundle import install_gui
import os, pathlib, shutil, struct, subprocess, sys, tempfile, zlib

root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='hidden-ui-') as d:
 p=pathlib.Path(d)
 for name in ('build','target/release','.tmp','home','runtime','config','data','state','cache','owned','usage'):
  (p/name).mkdir(parents=True,exist_ok=True,mode=0o700)
 owned=p/'owned';usage=p/'usage';(owned/'keep.txt').write_text('owned keep')
 def chunk(tag,data):return struct.pack('>I',len(data))+tag+data+struct.pack('>I',zlib.crc32(tag+data)&0xffffffff)
 png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>2I5B',2,2,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(b'\x00\xff\x00\x00\x00\xff\x00'*2))+chunk(b'IEND',b'')
 for i in range(48):(owned/f'image-{i:02}.png').write_bytes(png)
 for i in range(2200):(usage/f'row-{i:04}.txt').touch()
 install_gui(root/'build/qa/myfm',p/'build/myfm')
 core=p/'target/release/myfm-core';log=p/'scan.log'
 core.write_text('#!'+sys.executable+'\n'+f'import os,sys\nreal={str(root/"target/qa/myfm")!r}\nassert sys.argv[1]=="--core";sys.argv.pop(1)\nif len(sys.argv)==3 and sys.argv[1]=="scan":\n with open({str(log)!r},"a") as f:f.write(sys.argv[2]+"\\n")\nos.execv(real,[real,"--core",*sys.argv[1:]])\n')
 core.chmod(0o700)
 env=dict(os.environ,HOME=str(p/'home'),XDG_RUNTIME_DIR=str(p/'runtime'),XDG_CONFIG_HOME=str(p/'config'),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),DBUS_SESSION_BUS_ADDRESS='unix:path='+str(p/'runtime/no-bus'))
 if env['QT_QPA_PLATFORM']=='wayland':env['XDG_RUNTIME_DIR']=os.environ['XDG_RUNTIME_DIR']
 r=subprocess.run([p/'build/myfm',owned,usage,log,'--hidden-ui-test'],env=env,capture_output=True,text=True,timeout=25)
 assert r.returncode==0 and 'HIDDEN_UI PASS' in r.stderr,(r.returncode,r.stderr)
 assert (owned/'keep.txt').read_text()=='owned keep'
 print('Actual hidden/resume: no hidden scans or model decoration changes, one resumed refresh, selection and hidden usage scan retained')
