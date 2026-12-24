"""Real CLI extraction destination policy, safe failures, and explicit trash."""
import gzip
import io
import os
import pathlib
import subprocess
import tarfile
import tempfile
import urllib.parse
import zipfile

root = pathlib.Path(__file__).resolve().parents[1]
core = pathlib.Path(os.environ.get('MYFM_CORE', root/'target/release/myfm-core'))
def uri(path, member=''):
    return 'archive:/'+urllib.parse.quote(str(path), safe='')+'!/'+urllib.parse.quote(member, safe='')

with tempfile.TemporaryDirectory(dir=root/'.tmp', prefix='extract-here-') as tmp:
    p = pathlib.Path(tmp)
    env = dict(os.environ, HOME=str(p/'home'), XDG_DATA_HOME=str(p/'data'), MYFM_TEST_TRASH_HOME_ONLY='1', GIO_USE_VFS='local')
    (p/'home').mkdir()
    (p/'data').mkdir()
    for directory in [p/'data/Trash',p/'data/Trash/files',p/'data/Trash/info']:directory.mkdir(mode=0o700)
    dest = p/'destination'; dest.mkdir()
    def archive(name, entries):
        source = p/name
        with zipfile.ZipFile(source, 'w', compression=zipfile.ZIP_DEFLATED) as z:
            for n, data in entries: z.writestr(n, data)
        return source
    def extract(source, target=dest, *, trash=False, good=True, expected=None):
        route = source if isinstance(source, str) else uri(source)
        args=[core, 'archive-extract-here', route, target, 'trash' if trash else 'keep']
        if expected is not None:args.append(expected)
        r = subprocess.run(args, env=env, capture_output=True, timeout=15)
        assert (r.returncode == 0) == good, (route, r.stdout, r.stderr)
        assert not list(target.glob('.myfm-extract-*'))
        if good:
            return pathlib.Path(os.fsdecode(r.stdout).rstrip('\n'))
        assert r.stderr
    one = archive('single.zip', [('solo.txt', b'solo')])
    assert extract(one) == dest/'solo.txt'
    assert (dest/'solo.txt').read_bytes() == b'solo' and one.exists()
    folder = archive('folder.zip', [('tree/one', b'a'), ('tree/deep/two', b'b')])
    assert extract(folder) == dest/'tree'
    assert (dest/'tree/deep/two').read_bytes() == b'b'
    multi = archive('many.zip', [('alpha', b'a'), ('two/beta', b'b')])
    assert extract(multi) == dest/'many'
    assert (dest/'many/alpha').read_bytes() == b'a' and (dest/'many/two/beta').read_bytes() == b'b'
    # A common tar root "." is harmless; compound suffix is stripped.
    tar = p/'compound.tar.gz'
    with tarfile.open(tar, 'w:gz') as t:
        d = tarfile.TarInfo('.'); d.type = tarfile.DIRTYPE; t.addfile(d)
        for name in ('./left', './right'):
            data = name.encode(); entry = tarfile.TarInfo(name); entry.size = len(data); t.addfile(entry, io.BytesIO(data))
    assert extract(tar) == dest/'compound'
    assert (dest/'compound/left').read_bytes() == b'./left'
    raw = p/'payload.gz'; raw.write_bytes(gzip.compress(b'raw'))
    assert extract(raw) == dest/'payload' and (dest/'payload').read_bytes() == b'raw'
    inner = io.BytesIO()
    with zipfile.ZipFile(inner, 'w') as z: z.writestr('embedded.txt', 'nested')
    outer = archive('outer.zip', [('inner.zip', inner.getvalue())])
    assert extract(uri(outer,'inner.zip')+'!/') == dest/'embedded.txt'
    # Collision, traversal, empty archive, symlink and nested source cannot trash.
    assert not extract(one, trash=True, good=False)
    assert (dest/'solo.txt').read_bytes() == b'solo' and one.exists()
    assert not extract(multi, trash=True, good=False) and multi.exists()
    unsafe = archive('unsafe.zip', [('ok.txt', 'good'), ('../escape', 'bad')])
    assert not extract(unsafe, trash=True, good=False)
    assert unsafe.exists() and not (dest/'ok.txt').exists() and not (p/'escape').exists()
    empty = archive('empty.zip', [])
    assert not extract(empty, trash=True, good=False) and empty.exists()
    link = p/'link.zip'; link.symlink_to(one)
    assert not extract(link, trash=True, good=False) and link.is_symlink()
    assert not extract(uri(outer,'inner.zip')+'!/', trash=True, good=False) and outer.exists()
    # A dangling symlink counts as an existing destination (must not follow).
    dangling = dest/'dangling'; dangling.symlink_to(p/'missing')
    collide = archive('collide.zip', [('dangling', 'never overwrite')])
    assert not extract(collide, trash=True, good=False)
    assert dangling.is_symlink() and collide.exists() and not (p/'missing').exists()
    stale=archive('changed.zip',[('changed-item','original')]);meta=stale.lstat();expected=':'.join(map(str,[meta.st_dev,meta.st_ino,meta.st_ctime_ns//10**9,meta.st_ctime_ns%10**9,meta.st_size,meta.st_mode]));stale.rename(p/'held-original.zip');archive('changed.zip',[('changed-item','replacement')]);assert not extract(stale,trash=True,good=False,expected=expected);assert stale.exists() and not (dest/'changed-item').exists()
    successful = archive('trash-me.zip', [('trashed-payload', 'keep output')])
    assert extract(successful, trash=True) == dest/'trashed-payload'
    assert not successful.exists() and (dest/'trashed-payload').read_text() == 'keep output'
    assert (p/'data/Trash/files/trash-me.zip').is_file()
    # Default right-click destination is the original archive's own parent.
    here = archive('here.zip', [('first.txt', 'same folder')])
    assert extract(here,p) == p/'first.txt' and here.exists()
    assert (p/'first.txt').read_text() == 'same folder'
print('Smart archive extraction: destination shapes, stream types, safety, explicit trash')
