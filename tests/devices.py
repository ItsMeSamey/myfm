"""Partition metadata and real statvfs accounting over owned test directories."""
import json,os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
# The package check is intentionally isolated from actual sysfs and block
# devices. Provide a complete read-only lsblk topology rather than succeeding
# vacuously with zero partitions or binding the host's devices into it.
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='device-metadata-') as tmp:
 p=pathlib.Path(tmp);bin=p/'bin';bin.mkdir();mounted=p/'mounted';mounted.mkdir();home=p/'home';home.mkdir()
 helper=bin/'lsblk';helper.write_text('#!/bin/sh\n[ "$*" = "-J --tree -o PATH,TYPE,FSTYPE,LABEL,SIZE,MOUNTPOINTS,RM,TRAN,ROTA" ] || exit 90\nprintf "%s" "$MYFM_FAKE_LSBLK"\n');helper.chmod(0o700)
 def part(path,label,mount):
  return dict(path=path,type='part',fstype='ext4',label=label,size='1G',mountpoints=[mount] if mount else [],rm=False,tran=None,rota=False)
 names=['/dev/myfm-metadata-root','/dev/myfm-metadata-mounted','/dev/myfm-metadata-unmounted']
 topology=dict(blockdevices=[dict(path='/dev/myfm-metadata-disk',type='disk',fstype=None,label=None,size='3G',mountpoints=[],rm=False,tran='sata',rota=False,children=[part(names[0],None,'/'),part(names[1],'Owned mount',str(mounted)),part(names[2],'Unmounted',None)])])
 env=dict(os.environ,PATH=str(bin),HOME=str(home),MYFM_FAKE_LSBLK=json.dumps(topology))
 rows=json.loads(subprocess.check_output([root/'target/qa/myfm','--core','devices'],env=env));assert {r['path'] for r in rows}==set(names) and len(rows)==3
 for r in rows:
  assert r['path'].startswith('/dev/') and r['label']
  assert min(r['total'],r['used'],r['available'])>=0
  if not r['mount']:assert r['total']==r['used']==r['available']==0
  if r['mount']=='/':assert r['protected'] and r['label']=='Root'
  if r['mount']:
   stat=os.statvfs(r['mount']);assert r['total']==stat.f_frsize*stat.f_blocks>0
 by={r['path']:r for r in rows};assert by[names[1]]['mount']==str(mounted) and by[names[1]]['label']=='Owned mount';assert not by[names[2]]['mount']
 print(f'Synthetic partition topology: {len(rows)} exact entries, actual mounted usage and protected system mount semantics passed')
