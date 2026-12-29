"""Pure mocked topology/action checks: never addresses a real block device."""
import json,os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
core=root/'target/qa/myfm'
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
 def disk(children,path='/dev/myfm-fixture-usb'):
  return dict(path=path,type='disk',fstype=None,label=None,size='2G',mountpoints=[],rm=True,tran='usb',rota=False,children=children)
 def optical(mounted=False):
  return dict(path='/dev/myfm-fixture-optical',type='rom',fstype='iso9660',label='Optical',size='1G',mountpoints=['/media/fixture'] if mounted else [],rm=True,tran='sata',rota=False)
 def env(blocks):
  return dict(os.environ,PATH=str(bin),HOME=str(p/'home'),MYFM_FAKE_LSBLK=json.dumps({'blockdevices':blocks}),MYFM_FAKE_CALLS=str(log))
 a,b='/dev/myfm-fixture-usb1','/dev/myfm-fixture-usb2'
 blocked=env([disk([part(a),part(b,'/media/fixture')]),optical(True)])
 rows=json.loads(subprocess.check_output([core,"--core",'devices'],env=blocked));by={r['path']:r for r in rows}
 assert by[a]['eject_kind']=='usb' and not by[a]['eject_ready'] and by[a]['eject_target']=='/dev/myfm-fixture-usb'
 for target in (a,'/dev/myfm-fixture-optical','/dev/myfm-fixture-unknown'):
  r=subprocess.run([core,"--core",'eject',target],env=blocked,capture_output=True);assert r.returncode!=0,target
 assert not log.exists()
 ready=env([disk([part(a),part(b)]),optical(False)])
 rows=json.loads(subprocess.check_output([core,"--core",'devices'],env=ready));by={r['path']:r for r in rows}
 assert by[a]['eject_ready'] and by[b]['eject_ready'] and by['/dev/myfm-fixture-optical']['eject_ready']
 subprocess.run([core,"--core",'eject',a],env=ready,check=True)
 subprocess.run([core,"--core",'eject','/dev/myfm-fixture-optical'],env=ready,check=True)
 assert log.read_text().splitlines()==['udisksctl power-off -b /dev/myfm-fixture-usb','eject --no-unmount --no-partitions-unmount --cdrom /dev/myfm-fixture-optical']
 log.unlink()
 sysdev=env([disk([part(a,'/'),part(b)])])
 for op,target in (('unmount',a),('mount',a),('unmount',b),('mount','/dev/myfm-fixture-unknown'),('eject',b)):
  assert subprocess.run([core,"--core",op,target],env=sysdev,capture_output=True).returncode!=0
 assert not log.exists()
 # Legitimate N:M repeats under the same parent identity collapse once.
 swap=dict(part('/dev/myfm-fixture-swap'),fstype='swap',mountpoints=['[SWAP]'])
 same=env([disk([part(a),part(a),part(b)]),swap])
 rows=json.loads(subprocess.check_output([core,"--core",'devices'],env=same));assert len(rows)==2 and all(r['eject_ready'] for r in rows)
 # Menu could have been based on the above snapshot; action re-reads a
 # new topology with an ambiguous shared device. Neither parent may be
 # removed indirectly via a different sibling.
 other='/dev/myfm-fixture-other'
 c='/dev/myfm-fixture-other1'
 ambiguous=env([disk([part(a),part(b)]),disk([part(a),part(c)],other)])
 rows=json.loads(subprocess.check_output([core,"--core",'devices'],env=ambiguous));by={r['path']:r for r in rows}
 assert len(rows)==3 and by[a]['eject_kind']=='' and not any(r['eject_ready'] for r in rows),rows
 for target in (a,b,c):
  assert subprocess.run([core,"--core",'eject',target],env=ambiguous,capture_output=True).returncode!=0
 assert not log.exists()
 # A repeated mounted path may have additional system mounts in another
 # occurrence. Preserve protection even when the primary displayed mount agrees.
 shared=part(a,'/media/fixture')
 protected=dict(shared,mountpoints=['/media/fixture',str(p/'home')])
 protected_env=env([disk([shared,part(b)]),disk([protected,part(c)],other)])
 rows=json.loads(subprocess.check_output([core,"--core",'devices'],env=protected_env));by={r['path']:r for r in rows}
 assert len(rows)==3 and by[a]['protected'] and not any(r['eject_ready'] for r in rows),rows
 assert subprocess.run([core,"--core",'unmount',a],env=protected_env,capture_output=True).returncode!=0
 assert not log.exists()
 # Contradictory identity, malformed tree/paths and stale input are rejected
 # before any fake mutation command, rather than first-match authority.
 contradictory=env([disk([part(a)]),disk([part(a,'/media/fixture')],other)])
 malformed=env([disk([part('/dev/../myfm-fixture-invalid')])])
 for bad in (contradictory,malformed):
  assert subprocess.run([core,"--core",'devices'],env=bad,capture_output=True).returncode!=0
  for op in ('mount','unmount','eject'):
   assert subprocess.run([core,"--core",op,a],env=bad,capture_output=True).returncode!=0
 invalid_tree=dict(ready,MYFM_FAKE_LSBLK='{"blockdevices":null}')
 assert subprocess.run([core,"--core",'devices'],env=invalid_tree,capture_output=True).returncode!=0
 assert subprocess.run([core,"--core",'eject',a],env=invalid_tree,capture_output=True).returncode!=0
 assert subprocess.run([core,"--core",'eject','/dev/../myfm-fixture-invalid'],env=ready,capture_output=True).returncode!=0
 assert not log.exists()
 print('Mock partition tree, mount/unmount guards, N:M ambiguity/protection and stale USB/optical removal plans passed; no real device accessed')
