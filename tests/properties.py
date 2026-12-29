"""Identity-bound metadata/permissions and native editable Properties; disposable only."""
import json, os, pathlib, shutil, stat, subprocess, tempfile, time, zipfile
from urllib.parse import quote
root=pathlib.Path(__file__).resolve().parents[1]
core=pathlib.Path(os.environ.get('MYFM_CORE',root/'target/qa/myfm'))
gui=pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
(root/'.tmp').mkdir(exist_ok=True)
def info(p):return json.loads(subprocess.check_output([core,"--core",'properties',p]))
def change(p,i,field,value,success=True):
    r=subprocess.run([core,"--core",'properties-change',p,*[i[k] if i[k] is not None else '' for k in ('dev','ino','mode','uid','gid','ctime_ns','links','birth_ns')],field,value],capture_output=True,text=True)
    assert (r.returncode==0)==success,(field,value,r.returncode,r.stderr)
    return json.loads(r.stdout) if success else r.stderr
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='properties-') as tmp:
    p=pathlib.Path(tmp);file=p/'permission target.txt';file.write_text('unchanged');file.chmod(0o640)
    i=info(file)
    assert i['mode']=='0640' and i['kind']=='File' and i['editable'] and i['size']=='9'
    assert i['uid']==str(os.geteuid()) and i['gid']==str(file.stat().st_gid)
    assert i['ino']==str(file.stat().st_ino) and i['dev']==str(file.stat().st_dev)
    assert i['ctime_ns']==str(file.stat().st_ctime_ns) and i['links']==str(file.stat().st_nlink)
    assert all(k in i for k in ('owner','group','groups','modified','accessed','changed','created','allocated','links'))
    # A pre-upgrade GUI supplies only five identity fields. The new core
    # must reject its incomplete receipt before changing anything.
    old=subprocess.run([core,"--core",'properties-change',file,*[i[k] for k in ('dev','ino','mode','uid','gid')],'mode','0777'],capture_output=True,text=True)
    assert old.returncode!=0 and stat.S_IMODE(file.stat().st_mode)==0o640,old.stderr

    assert any(g['id']==i['gid'] for g in i['groups'])
    j=change(file,i,'mode','0000');assert j['mode']=='0000'
    j=change(file,j,'mode','0640');assert j['mode']=='0640' and file.read_text()=='unchanged'
    assert 'changed since' in change(file,i|{'ino':'0'},'mode','0777',False)
    assert stat.S_IMODE(file.stat().st_mode)==0o640
    assert 'octal' in change(file,j,'mode','8888',False).lower()
    # A new hardlink expands the mutation scope beyond the reviewed warning;
    # the originally selected inode and mode still match, but Apply must stop.
    alias=p/'new-hardlink';os.link(file,alias)
    assert 'changed since' in change(file,j,'mode','0777',False)
    assert stat.S_IMODE(alias.stat().st_mode)==0o640
    # Also reject a stale high-resolution ctime when all other visible
    # identity/ownership/mode/link-count fields are unchanged. Coarse clocks
    # may need a tick; wait only until this private fixture actually differs.
    alias.unlink();j=info(file);deadline=time.monotonic()+2.5
    while True:
        os.utime(file,ns=(file.stat().st_atime_ns,1))
        current=info(file)
        if current['ctime_ns']!=j['ctime_ns']:break
        assert time.monotonic()<deadline,'fixture filesystem ctime did not advance'
        time.sleep(.02)
    assert all(current[k]==j[k] for k in ('dev','ino','mode','uid','gid','links','birth_ns'))
    assert 'changed since' in change(file,j,'mode','0777',False)
    assert stat.S_IMODE(file.stat().st_mode)==0o640
    j=change(file,current,'mode','0600');assert j['mode']=='0600'
    j=change(file,j,'mode','0640');assert j['mode']=='0640'
    if shutil.which('setfacl') and shutil.which('getfacl'):
        aclfile=p/'acl-fixture';aclfile.write_text('acl')
        named_uid=65534 if os.geteuid()!=65534 else 65533
        acl=subprocess.run(['setfacl','-m',f'u:{named_uid}:rw',aclfile],capture_output=True,text=True)
        if acl.returncode==0:
            meta=info(aclfile);j_acl=change(aclfile,meta,'mode','0600')
            assert j_acl['mode']=='0600'
            acl_text=subprocess.check_output(['getfacl','-cpn',aclfile],text=True)
            assert f'user:{named_uid}:rw-' in acl_text and 'mask::---' in acl_text,acl_text
        else: print('ACL fixture unavailable on scratch filesystem:',acl.stderr.strip())
    link=p/'link';link.symlink_to(file.name);l=info(link)
    assert l['kind']=='Symbolic link' and l['link']==file.name and not l['editable']
    change(link,l,'mode','0777',False)
    assert subprocess.run([core,"--core",'chmod',link,'0777'],capture_output=True).returncode!=0
    assert stat.S_IMODE(file.stat().st_mode)==0o640
    folder=p/'folder';folder.mkdir();folder.chmod(0o750)
    f=info(folder);assert f['kind']=='Folder' and f['mode']=='0750'
    f=change(folder,f,'mode','0700');assert f['mode']=='0700'
    child=folder/"keep.txt";child.write_text("unchanged");child.chmod(0o600)
    # Rename the original and create a new inode at its former pathname.
    other=p/'old';file.rename(other);file.write_text('replacement');file.chmod(0o640)
    assert 'changed since' in change(file,j,'mode','0777',False)
    assert file.read_text()=='replacement' and stat.S_IMODE(file.stat().st_mode)==0o640
    # The exact selected file is edited via native Qt checkboxes and refreshed JSON.
    env=dict(os.environ,QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),
        XDG_CONFIG_HOME=str(p/'config'),XDG_STATE_HOME=str(p/'state'),XDG_DATA_HOME=str(p/'data'),
        XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
    r=subprocess.run([gui,p,'--properties-ui-test'],env=env,capture_output=True,text=True,timeout=15)
    assert r.returncode==0 and 'PROPERTIES_UI PASS' in r.stderr,(r.returncode,r.stderr)
    assert stat.S_IMODE(file.stat().st_mode)==0o740 and file.read_text()=='replacement'
    assert stat.S_IMODE(folder.stat().st_mode)==0o1750 and stat.S_IMODE(child.stat().st_mode)==0o600
    archive=p/'fixture.zip'
    with zipfile.ZipFile(archive,'w') as z:z.writestr('member.txt','hello world')
    r=subprocess.run([gui,'archive:/'+quote(str(archive),safe='')+'!/','--properties-virtual-ui-test'],env=env,capture_output=True,text=True,timeout=15)
    assert r.returncode==0 and 'PROPERTIES_VIRTUAL PASS' in r.stderr,(r.returncode,r.stderr)
    r=subprocess.run([gui,'--properties-drafts-test'],env=env,capture_output=True,text=True,timeout=10)
    assert r.returncode==0 and 'PROPERTIES_DRAFTS PASS' in r.stderr,(r.returncode,r.stderr)
print('Properties: exact metadata, mode 000 restore, stale/symlink refusal, folder permission and native Qt apply passed')
