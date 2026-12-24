"""Targeted local transfer regressions; all files are synthetic scratch data."""
import json
import os
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
core = pathlib.Path(os.environ.get('MYFM_CORE', root / 'target/release/myfm-core'))
with tempfile.TemporaryDirectory(dir=root / '.tmp', prefix='fileops-') as d:
    p = pathlib.Path(d).resolve()
    src, dst = p / 'source', p / 'destination'
    src.mkdir()
    dst.mkdir()

    def run(*args, success=True):
        r = subprocess.run([core, *map(str, args)], capture_output=True, text=True, timeout=20)
        assert (r.returncode == 0) == success, (args, r.stderr)
        return r.stdout

    # A link pointing at an ancestor of the destination is not a recursive
    # copy. Moving and undoing that link must not traverse its target.
    link = src / 'ancestor'
    link.symlink_to(p, target_is_directory=True)
    run('copy', link, dst / 'direct-link')
    assert (dst / 'direct-link').is_symlink()
    assert os.readlink(dst / 'direct-link') == str(p)
    run('batch', 'copy', dst, link)
    assert (dst / 'ancestor').is_symlink()
    run('batch', 'move', dst, link, success=False)
    assert link.is_symlink()  # no overwrite of pre-existing destination
    (dst / 'ancestor').unlink()
    output = run('batch-progress', 'move', dst, link)
    assert 'move-consumed 0' in output.splitlines()
    undo = [json.loads(line[5:]) for line in output.splitlines() if line.startswith('undo ')]
    assert len(undo) == 1
    assert not link.is_symlink() and (dst / 'ancestor').is_symlink()
    assert os.readlink(dst / 'ancestor') == str(p)
    run('undo-move', undo[0]['from'], undo[0]['to'], undo[0]['identity'])
    assert link.is_symlink() and not (dst / 'ancestor').is_symlink()

    # Genuine directory self-recursion through a symlinked destination
    # parent is still refused, and direct copy preserves hardlink metadata.
    folder = src / 'tree'
    folder.mkdir()
    alias = p / 'dir-alias'
    alias.symlink_to(folder, target_is_directory=True)
    run('copy', folder, alias / 'nested', success=False)
    run('batch', 'copy', alias, folder, success=False)
    assert not (folder / 'nested').exists() and not (folder / 'tree').exists()
    (folder / 'one').write_bytes(b'bytes')
    os.link(folder / 'one', folder / 'two')
    os.utime(folder / 'one', ns=(1234567890000000000, 1234567890000000000))
    run('copy', folder, dst / 'tree')
    assert (dst / 'tree' / 'one').stat().st_ino == (dst / 'tree' / 'two').stat().st_ino
    assert (dst / 'tree' / 'one').stat().st_mtime_ns == (folder / 'one').stat().st_mtime_ns

    # Report only successfully consumed move indices even on partial success.
    (src / 'first').write_text('A')
    (src / 'second').write_text('B')
    (dst / 'second').write_text('existing')
    output = run('batch-progress', 'move', dst, src / 'first', src / 'second', success=False)
    assert [line for line in output.splitlines() if line.startswith('move-consumed ')] == ['move-consumed 0']
    assert (src / 'second').read_text() == 'B'
    assert (dst / 'second').read_text() == 'existing'
    assert (dst / 'first').read_text() == 'A'
print('Local symlink transfer, directory recursion protection, metadata and partial move consumption passed')
