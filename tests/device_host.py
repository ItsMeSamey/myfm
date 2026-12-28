"""Synthetic temporary trees. No account or mount needed."""
import base64, json, os, runpy, struct, subprocess, tempfile, unittest, zlib
from unittest.mock import patch
from pathlib import Path

host = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'scripts/myfm-devices'))
DIR = host['DIR']


class Shares(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name)
        self.path, self.other = self.base/'Data', self.base/'External'
        for path in (self.path, self.other):
            path.mkdir()
        self.share = host['DeviceHost']('a'*64)
        self.share.config = self.base/'config.json'
        self.grants = [dict(host['describe'](str(p)), writable=True) for p in (self.path, self.other)]
        self.save()
        self.root, self.external = self.query('roots')

    def save(self):
        self.share.config.write_text(json.dumps(self.grants))
        self.share.config.chmod(0o600)

    def query(self, op, node=None, **args):
        result = self.share.query(dict(op=op, id=node['id'] if node else None, **args))
        return [r for r in result if r['id']!='trash'] if op=='roots' else result

    def test_thumbnail_capability_requires_host_worker(self):
        (self.path/'sample.png').write_bytes(b'fixture')
        with patch.object(os,'access',return_value=False):
            file,=self.query('list',self.root)
            self.assertNotIn('thumbnailVersion',file)

    def test_remote_thumbnail_authorized_versioned_fd(self):
        # This test exercises the protocol admission and pinned FD, not Qt.
        with patch.object(os,'access',return_value=True):
            self._test_remote_thumbnail_authorized_versioned_fd()

    def _test_remote_thumbnail_authorized_versioned_fd(self):
        path=self.path/'sample.png'
        path.write_bytes(b'fixture original')
        file,=self.query('list',self.root)
        version=file['thumbnailVersion']
        self.assertRegex(version,'^[0-9a-f]{64}$')
        def chunk(tag,payload):
            return struct.pack('>I',len(payload))+tag+payload+struct.pack('>I',zlib.crc32(tag+payload))
        png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',1,1,8,2,0,0,0))+chunk(b'IDAT',zlib.compress(b'\x00\xff\x00\x00'))+chunk(b'IEND',b'')
        def decode(args,**kw):
            fd,=kw['pass_fds']
            self.assertEqual(args,['/usr/bin/myfm','--host-thumbnail',str(fd)])
            self.assertEqual(os.fstat(fd).st_ino,path.stat().st_ino)
            self.assertEqual(os.pread(fd,100,0),b'fixture original')
            return subprocess.CompletedProcess(args,0,png)
        with patch.object(subprocess,'run',side_effect=decode) as worker:
            self.grants[0]['writable']=False
            self.save()
            self.assertEqual(self.query('thumbnail',file,edge=128,version=version),dict(version=version,png=base64.b64encode(png).decode("ascii")))
            for args in [dict(edge=129,version=version),dict(edge=128,version='0'*64),dict(edge=128,version=version,path='/private')]:
                with self.assertRaises(PermissionError): self.query('thumbnail',file,**args)
            self.assertEqual(worker.call_count,1)
            # Same-sized rewrite invalidates the old receipt, not only names.
            path.write_bytes(b'changed original')
            self.assertNotEqual(self.query('stat',file)['thumbnailVersion'],version)
            with self.assertRaises(PermissionError): self.query('thumbnail',file,edge=128,version=version)
            self.assertEqual(worker.call_count,1)
            self.grants.clear();self.save()
            with self.assertRaises((KeyError,PermissionError)): self.query('thumbnail',file,edge=128,version=version)

    @unittest.skipUnless(os.access('/usr/bin/ffmpeg',os.X_OK),'optional video decoder unavailable')
    def test_remote_video_thumbnail_real_host_decoder(self):
        path=self.path/'synthetic.mp4'
        subprocess.run(['/usr/bin/ffmpeg','-v','error','-nostdin','-f','lavfi','-i',
            'color=c=red:s=320x180:d=0.2','-frames:v','1','-threads','1','-c:v','mpeg4',str(path)],check=True,timeout=8)
        file,=self.query('list',self.root)
        result=self.query('thumbnail',file,edge=128,version=file['thumbnailVersion'])
        png=base64.b64decode(result['png'],validate=True)
        self.assertEqual(png[:8],b'\x89PNG\r\n\x1a\n')
        self.assertEqual(struct.unpack('>II',png[16:24]),(128,72))
        self.assertLessEqual(len(png),96*1024)

    def test_host_digest_exact_grant_version_and_identity(self):
        path=self.path/'digest.bin'; path.write_bytes(b'digest fixture')
        row,=self.query('list',self.root)
        self.assertNotIn('digestVersion',row)
        row=self.query('stat',row)
        version=row['digestVersion']
        import hashlib
        self.assertEqual(self.query('digest',row,size=14,version=version),
            dict(id=row['id'],size=14,version=version,sha256=hashlib.sha256(b'digest fixture').hexdigest()))
        for args in [dict(size=True,version=version),dict(size=13,version=version),
                     dict(size=256*1024*1024+1,version=version),dict(size=14,version='0'*64),
                     dict(size=14,version=version,path='/private')]:
            with self.assertRaises(PermissionError): self.query('digest',row,**args)
        # Same-sized rewrite and inode replacement invalidate the advertised version.
        path.write_bytes(b'changed source')
        with self.assertRaises(PermissionError): self.query('digest',row,size=14,version=version)
        current=self.query('stat',row)
        # Revalidation is performed after the worker, not only before it.
        def revoke(*args, **kw):
            self.assertEqual(os.fstat(kw['stdin']).st_ino,path.stat().st_ino)
            self.grants.clear();self.save()
            return subprocess.CompletedProcess(args,0,hashlib.sha256(b'changed source').hexdigest().encode()+b'\n')
        with patch.object(subprocess,'run',side_effect=revoke):
            with self.assertRaises((KeyError,PermissionError)):
                self.query('digest',row,size=14,version=current['digestVersion'])
        with self.assertRaises((KeyError,PermissionError)):
            self.query('digest',row,size=14,version=current['digestVersion'])

    def test_digest_worker_rejects_growth_and_accepts_empty_file(self):
        import hashlib
        empty=self.path/'empty.bin';empty.write_bytes(b'')
        row,=self.query('list',self.root)
        row=self.query('stat',row)
        self.assertEqual(self.query('digest',row,size=0,version=row['digestVersion'])['sha256'],
            hashlib.sha256(b'').hexdigest())
        path=self.path/'growing.bin';path.write_bytes(b'one')
        row=self.query('stat',next(x for x in self.query('list',self.root) if x['name']=='growing.bin'))
        actual=subprocess.run
        def grow(*args, **kw):
            with path.open('ab') as output:output.write(b' more')
            return actual(*args, **kw)
        with patch.object(subprocess,'run',side_effect=grow):
            with self.assertRaises(PermissionError):
                self.query('digest',row,size=3,version=row['digestVersion'])

    def test_digest_size_limit_and_optional_worker(self):
        path=self.path/'large.bin'
        with path.open('wb') as output:output.truncate(256*1024*1024+1)
        row,=self.query('list',self.root)
        row=self.query('stat',row)
        self.assertNotIn('digestVersion',row)
        with patch.object(subprocess,'run') as worker:
            with self.assertRaises(PermissionError):
                self.query('digest',row,size=256*1024*1024+1,version='0'*64)
            self.assertEqual(worker.call_count,0)
        path.unlink();path.write_bytes(b'small')
        with patch.object(os,'access',return_value=False):
            row,=self.query('list',self.root)
            self.assertNotIn('digestVersion',self.query('stat',row))

    def test_digest_worker_timeout_and_replacement(self):
        path=self.path/'one.bin'; path.write_bytes(b'one')
        row,=self.query('list',self.root)
        row=self.query('stat',row)
        version=row['digestVersion']
        with patch.object(subprocess,'run',side_effect=subprocess.TimeoutExpired('bounded digest',8)):
            with self.assertRaises(PermissionError): self.query('digest',row,size=3,version=version)
        import hashlib
        def replace(*args, **kw):
            old_inode=os.fstat(kw['stdin']).st_ino
            moved=self.path/'previous'; path.rename(moved); path.write_bytes(b'one')
            self.assertNotEqual(path.stat().st_ino,old_inode)
            return subprocess.CompletedProcess(args,0,hashlib.sha256(b'one').hexdigest().encode()+b'\n')
        with patch.object(subprocess,'run',side_effect=replace):
            with self.assertRaises(PermissionError): self.query('digest',row,size=3,version=version)

    def test_operations(self):
        self.assertFalse(self.root['delete'])
        folder = self.query('create', self.root, name='Sub', mime=DIR)
        file = self.query('create', self.root, name='data.txt', mime='text/plain')
        self.assertTrue(file['rename'] and file['move'] and file['delete'])
        self.assertEqual(self.query('write', file, offset=3, hex='616263'), {'written': 3})
        self.assertEqual(self.query('stat', file)['size'], 6)
        self.assertEqual(self.query('read', file, offset=1, length=6)['hex'], '0000616263')
        self.query('truncate', file, size=4)
        moved = self.query('rename', file, parent=folder['id'], name='moved.txt')
        self.assertEqual((self.path/'Sub/moved.txt').read_bytes(), b'\0\0\0a')
        with self.assertRaises(OSError):
            self.query('delete', folder)
        with self.assertRaises(OSError):
            self.query('rename', moved, parent=self.external['id'], name='moved.txt')
        self.query('delete', moved)
        self.query('delete', folder)
        self.assertEqual(self.query('list', self.root), [])

    def test_grant_and_mount_changes(self):
        item = self.query('create', self.root, name='one', mime='text/plain')
        self.grants[0]['writable'] = False
        self.save()
        self.assertFalse(self.query('stat',item)['writable'])
        for op, args in [('write',dict(offset=0,hex='01')), ('truncate',dict(size=0)),
                         ('rename',dict(name='two')), ('delete',{})]:
            with self.assertRaises(PermissionError):
                self.query(op, item, **args)
        self.grants[0]['binding'] += '9'
        self.save()
        self.assertEqual(self.query('roots'), [self.external])
        with self.assertRaises(PermissionError):
            self.query('read',item,offset=0,length=1)
        self.grants.clear()
        self.save()
        self.assertEqual(self.query('roots'), [])

    def test_boundaries(self):
        (self.other/'secret').write_bytes(b'fixture')
        (self.path/'symlink').symlink_to(self.other)
        (self.path/'hardlink').hardlink_to(self.other/'secret')
        (self.path/'.hidden').touch()
        os.mkfifo(self.path/'pipe')
        self.assertEqual(self.query('list',self.root), [])
        for name in ('..','/','../secret','MySync','.hidden','extra.mypass','symlink','hardlink'):
            with self.assertRaises(OSError):
                self.query('create', self.root, name=name, mime='text/plain')
        folder = self.query('create', self.root, name='folder', mime=DIR)
        (self.path/'folder').rmdir()
        (self.path/'folder').symlink_to(self.other)
        with self.assertRaises(OSError):
            self.query('create', folder, name='outside', mime='text/plain')
        self.assertFalse((self.other/'outside').exists())
        with self.assertRaises(PermissionError):
            self.query('delete', self.root)

    def test_grant_controls(self):
        cfg = self.base/'private'/('b'*64+'.json')
        self.share.config = cfg
        self.assertEqual(self.query('roots'), [])
        self.share.update('grant-read', str(self.path))
        self.assertEqual(cfg.stat().st_mode & 0o777, 0o600)
        root, = self.query('roots')
        self.assertFalse(root['writable'])
        with self.assertRaises(PermissionError):
            self.query('create', root, name='denied', mime='text/plain')
        self.share.update('grant-write', str(self.path))
        doc = self.query('create', root, name='allowed', mime='text/plain')
        self.share.update('revoke', str(self.path))
        self.assertEqual(self.query('roots'), [])
        with self.assertRaises(KeyError):
            self.query('read',doc,offset=0,length=1)
        self.assertTrue((self.path/'allowed').exists())
        with self.assertRaises(PermissionError):
            self.share.update('grant-read',str(Path.home()))
        with self.assertRaises(PermissionError):
            self.share.update('grant-write',str(self.path.parent/'..'))

    def test_volume_survives_remount_but_not_replacement(self):
        from unittest.mock import patch
        import io
        row = dict(target=str(self.path),uuid='test-uuid',id=int(self.grants[0]['binding'].split(':')[-1]))
        def mounts(*args,**kwargs):
            return json.dumps(dict(filesystems=[row])).encode()
        with patch.object(subprocess,'check_output',mounts):
            with patch.dict(host['volumes'].__globals__,HOME=self.path):
                volume=host['volumes']()[str(self.path)]
            volume['binding']='previous-boot'
            self.grants=[dict(volume,writable=True)]
            self.save()
            self.share.watch = io.StringIO()
            self.share.inventory = {str(self.path):dict(volume,binding=host['describe'](str(self.path))['binding'])}
            with patch('select.select',return_value=([],[],[])):
                root, = self.query('roots')
                self.assertEqual(root['name'],volume['name'])
                self.assertTrue(root['writable'])
                self.share.inventory[str(self.path)]['volume']=['other',1]
                self.assertEqual(self.query('roots'),[])
                with self.assertRaises(KeyError):
                    self.query('list',root)

    def test_account_volume_defaults(self):
        from unittest.mock import patch
        self.grants.clear()
        self.save()
        root = str(self.path)
        inventory = {root:dict(host['describe'](root),volume=['disk',1],name='Home')}
        self.share.automatic = True
        with patch.dict(host['volumes'].__globals__,volumes=lambda:inventory):
            try:
                row, = self.query('roots')
                self.assertEqual(row['name'],'Home')
                self.assertTrue(row['writable'])
                self.share.update('revoke',root)
                self.assertEqual(self.query('roots'),[])
                with self.assertRaises(KeyError):
                    self.query('list',row)
            finally:
                self.share.watch.close()

    def test_partition_mount_and_nested_downloads(self):
        from unittest.mock import patch
        self.grants.clear()
        self.save()
        self.share.automatic = self.share.hardware = True
        downloads = self.path/'Downloads'
        downloads.mkdir()
        (self.path/'.notes').touch()
        for name in ['.env','.ssh','.config','private.key','.Trash','.Trash-1000']:
            (self.path/name).touch()
        mounted = False
        binding = int(host['describe'](str(downloads))['binding'].split(':')[-1])
        def output(cmd, **kwargs):
            target = str(downloads) if mounted else ''
            if cmd[0].endswith('findmnt'):
                rows = [dict(target=str(self.path),uuid='home',id=binding)]
                if mounted:
                    rows.append(dict(target=target,uuid='test',id=binding,label='My Disk'))
                data = dict(filesystems=rows)
            elif cmd[0].endswith('lsblk'):
                data = dict(blockdevices=[dict(path='/dev/test',type='part',uuid='test',
                    ro=False,size=4000,mountpoints=[target or None],**{'maj:min':'9:2'})])
            else:
                self.assertEqual(cmd,['/usr/lib/myfm/myfm-core','devices'])
                data = [dict(path='/dev/test',label='My Disk',filesystem='ext4',mount=target,protected=False)]
            return json.dumps(data).encode()
        def action(cmd, **kwargs):
            nonlocal mounted
            self.assertEqual(cmd,['/usr/lib/myfm/myfm-core','unmount' if mounted else 'mount','/dev/test'])
            mounted = not mounted
            return subprocess.CompletedProcess(cmd,0)
        with patch.object(subprocess,'check_output',output), patch.object(subprocess,'run',action), \
                patch.dict(host['volumes'].__globals__,HOME=self.path):
            home, disk = self.query('roots')
            self.addCleanup(self.share.watch.close)
            self.assertFalse(disk['partition']['mounted'])
            self.assertFalse(self.query('mount',dict(id='untrusted'))['ok'])
            self.assertTrue(self.query('mount',disk)['ok'])
            home, disk = self.query('roots')
            self.assertTrue(disk['partition']['canUnmount'])
            self.assertEqual(self.query('stat',disk)['name'],'My Disk')
            items = {r['name']:r for r in self.query('list',home)}
            self.assertEqual(set(items),{'Downloads','.notes'})
            self.assertEqual(self.query('stat',items['Downloads'])['name'],'Downloads')
            self.assertNotEqual(items['Downloads']['id'],disk['id'])
            self.assertTrue(self.query('unmount',disk)['ok'])
            self.assertFalse(mounted)
            self.share.update('revoke',str(downloads))
            self.assertEqual([e['name'] for e in self.query('list',home)],['.notes'])

    def test_boot_read_only(self):
        from unittest.mock import patch
        from contextlib import contextmanager
        @contextmanager
        def opening(root, **kwargs):
            self.assertEqual(root,'/boot')
            yield 0,self.path.stat(),'1:1:8'
        data=json.dumps(dict(filesystems=[dict(target='/boot',uuid='boot',id=8,label='EFI')])).encode()
        with patch.dict(host['volumes'].__globals__,opened=opening),patch.object(subprocess,'check_output',return_value=data):
            boot = host['volumes']()['/boot']
            self.assertTrue(boot['ro'])
            self.assertEqual(boot['name'],'EFI')
            with self.assertRaises(PermissionError):
                self.share.update('grant-write','/boot',boot)

    def test_permissions_and_replacement(self):
        self.share.config.chmod(0o644)
        with self.assertRaises(PermissionError):
            self.query('roots')
        self.share.config.chmod(0o600)
        self.path.rename(self.base/'old')
        self.path.mkdir()
        self.assertEqual(self.query('roots'),[self.external])


    def test_review_never_deletes(self):
        from unittest.mock import patch
        file = self.query("create",self.root,name="review",mime="text/plain")
        with patch.object(self.share,"desktop_review",return_value=True):
            for op in ("trash","delete"):
                self.assertEqual(self.query(op,file),dict(ok=False,error="desktop_review"))
                self.assertTrue((self.path/"review").is_file())

    def test_trash(self):
        from unittest.mock import patch
        core = Path(os.getenv('MYFM_CORE',Path(__file__).resolve().parents[1]/'target/release/myfm-core'))
        if not core.is_file():
            self.skipTest('Build myfm-core or set MYFM_CORE for the Trash integration test')
        env = dict(HOME=str(self.base),XDG_DATA_HOME=str(self.base/'data'),MYFM_TEST_TRASH_HOME_ONLY='1')
        trash = self.share.query(dict(op='roots'))[-1]
        self.assertEqual(trash['id'],'trash')
        self.assertFalse(trash['writable'])
        with patch.dict(os.environ,env), patch.dict(host['volumes'].__globals__, CORE=str(core)):
            folder = self.query('create',self.root,name='folder',mime=DIR)
            self.assertTrue(folder['trash'])
            path = self.path/'folder'
            secret = path/'.ssh'
            secret.mkdir()
            self.assertFalse(self.query('trash',folder)['ok'])
            secret.rmdir()
            (path/'file').write_text('safe')
            self.assertTrue(self.query('trash',folder)['ok'])
            self.assertFalse(path.exists())
            item, = self.query('list',trash)
            self.assertTrue(item['trashed'] and item['trashedAt'] and item['delete'])
            self.assertEqual(item['originalName'],'folder')
            self.assertEqual(self.query('stat',item),item)
            self.assertFalse(self.query('list',item)['ok'])
            self.grants.append(dict(path=str(path/'nested'),off=True))
            self.save()
            self.assertEqual(self.query('list',trash),[])
            self.grants.pop()
            self.grants[0]['writable'] = False
            self.save()
            self.assertFalse(self.query('delete',item)['ok'])
            self.assertEqual(self.query('list',trash),[])
            self.grants[0]['writable'] = True
            self.save()
            path.mkdir()
            self.assertFalse(self.query('restore',item)['ok'])
            path.rmdir()
            self.assertTrue(self.query('restore',item)['ok'])
            self.assertEqual((path/'file').read_text(),'safe')
            fresh, = self.query('list',self.root)
            self.assertTrue(self.query('trash',fresh)['ok'])
            again, = self.query('list',trash)
            self.assertFalse(self.query('delete',item)['ok'])
            self.assertTrue(self.query('delete',again)['ok'])
            self.assertEqual(self.query('list',trash),[])
            self.assertFalse(path.exists())
            for file in [self.base/'outside',self.path/'.env',self.path/'public']:
                file.write_text('data')
                subprocess.run([core,'trash',file],check=True)
            item, = self.query('list',trash)
            self.assertEqual(item['originalName'],'public')
            stored = self.base/'data/Trash/files/public'
            stored.write_text('replacement')
            self.assertFalse(self.query('delete',item)['ok'])
            self.assertTrue(stored.exists())

    def test_cli_and_service_protocol(self):
        # Replace only absolute helper paths in a private copy. No live identity or service.
        identity = self.base/'account'
        identity.write_text("#!/bin/sh\nprintf '%064d\\n' 0\n")
        peer = self.base/'folders'
        peer.write_text("""#!/usr/bin/python3 -I
import json, sys
assert sys.argv[1:] == ['--serve', '0'*64]
def ask(**request):
    print(json.dumps(request), flush=True)
    return json.loads(input())
roots = ask(op='roots')
if roots:
    root, trash = roots
    assert trash['id']=='trash'
    assert root['name']=='Data' and root['writable']
    item = ask(op='create', id=root['id'], name='test.txt', mime='text/plain')
    assert ask(op='write', id=item['id'], offset=0, hex='6162') == {'written':2}
    assert ask(op='read', id=item['id'], offset=0, length=2) == {'hex':'6162'}
""")
        identity.chmod(0o700)
        peer.chmod(0o700)
        source = Path(__file__).resolve().parents[1]/'scripts/myfm-devices'
        disks = self.base/'findmnt'
        disks.write_text("#!/bin/sh\necho '{\"filesystems\":[]}'\n")
        disks.chmod(0o700)
        cli = self.base/'myfm-devices'
        cli.write_text(source.read_text().replace('/usr/bin/findmnt',str(disks)).replace('hardware=True','hardware=False')
                       .replace('/usr/bin/centeral-passwords',str(identity))
                       .replace('/usr/bin/centeral-folders',str(peer)))
        cli.chmod(0o700)
        def run(*args):
            return subprocess.check_output([cli,*args], env=dict(HOME=str(self.base)), timeout=5)
        self.assertEqual(json.loads(run('list')), [])
        run('grant-write',self.path)
        self.assertEqual(json.loads(run('list')),[dict(path=str(self.path),writable=True)])
        run('serve')
        self.assertEqual((self.path/'test.txt').read_bytes(),b'ab')
        run('revoke',self.path)
        self.assertEqual(json.loads(run('list')), [])
        run('serve')


if __name__ == '__main__':
    unittest.main()
