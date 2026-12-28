"""Synthetic temporary trees. No account or mount needed."""
import json, os, runpy, subprocess, tempfile, unittest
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
        return self.share.query(dict(op=op, id=node['id'] if node else None, **args))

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

    def test_permissions_and_replacement(self):
        self.share.config.chmod(0o644)
        with self.assertRaises(PermissionError):
            self.query('roots')
        self.share.config.chmod(0o600)
        self.path.rename(self.base/'old')
        self.path.mkdir()
        self.assertEqual(self.query('roots'),[self.external])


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
    root, = roots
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
        cli.write_text(source.read_text().replace('/usr/bin/findmnt',str(disks))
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
