"""Pure mocked topology/action checks: never addresses a real block device."""
import json,os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/release/myfm-core'
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='device-actions-') as tmp:
 p=pathlib.Path(tmp);bin=p/'bin';bin.mkdir();log=p/'calls'
 for name,body in {
  'lsblk': '''case " $* " in *" --tree "*) ;; *) exit 90;; esac
printf '%s' "$MYFM_FAKE_LSBLK"''',
  'udisksctl': 'printf "udisksctl %s\\n" "$*" >> "$MYFM_FAKE_CALLS"',
  'eject': 'printf "eject %s\\n" "$*" >> "$MYFM_FAKE_CALLS"',
 }.items():
  f=bin/name;f.write_text('#!/bin/sh\n'+body+'\n');f.chmod(0o700)
 def part(path,mount=None):
  return dict(path=path,type='part',fstype='ext4',label=path.rsplit('/',1)[1],size='1G',mountpoints=[mount] if mount else [],rm=True,tran=None,rota=False)
 def disk(children):
  return dict(path='/dev/myfm-fixture-usb',type='disk',fstype=None,label=None,size='2G',mountpoints=[],rm=True,tran='usb',rota=False,children=children)
 def optical(mounted=False):
  return dict(path='/dev/myfm-fixture-optical',type='rom',fstype='iso9660',label='Optical',size='1G',mountpoints=['/media/fixture'] if mounted else [],rm=True,tran='sata',rota=False)
 def env(blocks):
  return dict(os.environ,PATH=str(bin),HOME=str(p/'home'),MYFM_FAKE_LSBLK=json.dumps({'blockdevices':blocks}),MYFM_FAKE_CALLS=str(log))
 a,b='/dev/myfm-fixture-usb1','/dev/myfm-fixture-usb2'
 blocked=env([disk([part(a),part(b,'/media/fixture')]),optical(True)])
 rows=json.loads(subprocess.check_output([core,'devices'],env=blocked));by={r['path']:r for r in rows}
 assert by[a]['eject_kind']=='usb' and not by[a]['eject_ready'] and by[a]['eject_target']=='/dev/myfm-fixture-usb'
 for target in (a,'/dev/myfm-fixture-optical','/dev/myfm-fixture-unknown'):
  r=subprocess.run([core,'eject',target],env=blocked,capture_output=True);assert r.returncode!=0,target
 assert not log.exists()
 ready=env([disk([part(a),part(b)]),optical(False)])
 rows=json.loads(subprocess.check_output([core,'devices'],env=ready));by={r['path']:r for r in rows}
 assert by[a]['eject_ready'] and by[b]['eject_ready'] and by['/dev/myfm-fixture-optical']['eject_ready']
 subprocess.run([core,'eject',a],env=ready,check=True)
 subprocess.run([core,'eject','/dev/myfm-fixture-optical'],env=ready,check=True)
 assert log.read_text().splitlines()==['udisksctl power-off -b /dev/myfm-fixture-usb','eject --no-unmount --no-partitions-unmount --cdrom /dev/myfm-fixture-optical']
 log.unlink()
 sysdev=env([disk([part(a,'/'),part(b)])])
 for op,target in (('unmount',a),('mount',a),('unmount',b),('mount','/dev/myfm-fixture-unknown'),('eject',b)):
  assert subprocess.run([core,op,target],env=sysdev,capture_output=True).returncode!=0
 assert not log.exists()
 print('Mock partition tree, mount/unmount guards and USB/optical removal plan passed; no real device accessed')
