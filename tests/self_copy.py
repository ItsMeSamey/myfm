"""Same-folder copies choose unique names, preserve exact effects and never clobber.

Uses only synthetic files inside the checkout's disposable .tmp directory.
The optional executable argument allows testing the exact packaged core.
"""
import json
import os
import pathlib
import subprocess
import sys
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
core = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root / 'target/qa/myfm'


def run(*args, env=None):
    return subprocess.run([core,"--core", *map(str, args)], text=True, capture_output=True, env=env, timeout=15)


def records(result, prefix):
    return [json.loads(line[len(prefix):]) for line in result.stdout.splitlines() if line.startswith(prefix)]


with tempfile.TemporaryDirectory(dir=root / '.tmp', prefix='self-copy-') as d:
    p = pathlib.Path(d).resolve()
    source = p / 'source'
    other = p / 'other'
    source.mkdir()
    other.mkdir()
    file = source / 'report.final.txt'
    file.write_text('original content')
    # Repeating a source in the batch must publish distinct targets and
    # report the actual names to both undo and live usage invalidation.
    r = run('batch-progress', 'copy', source, file, file)
    assert r.returncode == 0, r.stderr
    targets = [source/'report.final (copy).txt', source/'report.final (copy 2).txt']
    assert [pathlib.Path(o['from']) for o in records(r, 'undo-copy ')] == targets, r.stdout
    assert [pathlib.Path(o['path']) for o in records(r, 'changed ')] == targets, r.stdout
    assert all(t.read_text() == file.read_text() for t in targets)
    assert file.read_text() == 'original content'
    # A copy of a numbered copy continues the suffix rather than stacking it.
    r = run('batch', 'copy', source, targets[0])
    assert r.returncode == 0 and (source/'report.final (copy 3).txt').read_text() == file.read_text()

    # Same-parent identity, not spelling: the destination may be an alias.
    alias = p/'alias'
    alias.symlink_to(source, target_is_directory=True)
    r = run('batch-progress', 'copy', alias, file)
    assert r.returncode == 0, r.stderr
    assert (source/'report.final (copy 4).txt').read_text() == file.read_text()
    assert records(r,'undo-copy ')[0]['from'] == str(alias/'report.final (copy 4).txt')

    # Dotfiles, ordinary multi-dot names, conventional compound archive
    # extensions, dotted directory names and dangling links stay recognizable.
    fixtures = [
        ('.env', '.env (copy)'),
        ('.config.json', '.config (copy).json'),
        ('archive.tar.gz', 'archive (copy).tar.gz'),
        ('archive.tar.zst', 'archive (copy).tar.zst'),
        ('file.', 'file. (copy)'),
    ]
    for old,new in fixtures:
        (source/old).write_text(old)
        r=run('copy',source/old,source/old)
        assert r.returncode==0 and (source/new).read_text()==old,(old,r.stderr)
    folder=source/'project.v1'
    folder.mkdir()
    (folder/'nested').mkdir()
    (folder/'nested'/'file').write_text('nested contents')
    (folder/'link').symlink_to('nested/file')
    r=run('batch-progress','copy',source,folder)
    copied=source/'project.v1 (copy)'
    assert r.returncode==0,r.stderr
    assert (copied/'nested'/'file').read_text()=='nested contents'
    assert (copied/'link').is_symlink() and os.readlink(copied/'link')=='nested/file'
    assert records(r,'undo-copy ')==[], 'existing folder undo restriction must remain'
    assert pathlib.Path(records(r,'changed ')[0]['path'])==copied
    link=source/'dangling.link'
    link.symlink_to('absent')
    r=run('copy',link,link)
    assert r.returncode==0,r.stderr
    assert os.readlink(source/'dangling (copy).link')=='absent'
    # Keep a long multibyte stem valid while preserving the extension and
    # suffix within this filesystem's NAME_MAX.
    long='é'*125+'.txt'
    if len(long.encode())<=os.pathconf(source,'PC_NAME_MAX'):
        (source/long).write_text('long')
        r=run('batch-progress','copy',source,source/long)
        assert r.returncode==0,r.stderr
        new=pathlib.Path(records(r,'undo-copy ')[0]['from'])
        assert new.name.endswith(' (copy).txt') and new.read_text()=='long'

    # Auto-numbering is only for an exact same directory entry. Ordinary
    # destination conflicts and cuts to their existing source remain errors.
    (other/file.name).write_text('independent')
    assert run('batch','copy',other,file).returncode!=0
    assert (other/file.name).read_text()=='independent'
    assert not (other/'report.final (copy).txt').exists()
    assert run('batch','move',source,file).returncode!=0
    assert file.read_text()=='original content'
    same_inode=source/'hardlink.txt'
    os.link(file,same_inode)
    assert run('copy',file,same_inode).returncode!=0 and same_inode.read_text()=='original content'

    # Late collisions, displaced/nonprivate stage, callback-unwind child
    # retirement and mutable tree payload are deterministic Rust tests
    # using the private duplicate_with seam (fixed production coreutils).

    # Two concurrent processes also choose distinct names without relying on
    # a vulnerable pre-stat check or modifying the original item.
    concurrent=source/'concurrent.txt'
    concurrent.write_text('shared data')
    ps=[subprocess.Popen([core,"--core",'batch','copy',source,concurrent],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        for _ in range(2)]
    for child in ps:
        out,err=child.communicate(timeout=10)
        assert child.returncode==0,(out,err)
    assert (source/'concurrent (copy).txt').read_text()==concurrent.read_text()
    assert (source/'concurrent (copy 2).txt').read_text()==concurrent.read_text()
    assert not list(source.glob('.myfm-copy-*')), 'private stages were not cleaned'
print('Same-entry file/folder copies, suffix semantics, exact records and atomic concurrent collision protection passed')
