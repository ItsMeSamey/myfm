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
import time

root = pathlib.Path(__file__).resolve().parents[1]
core = pathlib.Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else root / 'target/release/myfm-core'


def run(*args, env=None):
    return subprocess.run([core, *map(str, args)], text=True, capture_output=True, env=env, timeout=15)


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

    # Deterministically place an unrelated destination *after* the worker
    # has copied into its private staging directory, before publication.
    # The child wrapper gates only this fixture's cp and logs invocation count.
    wrapper=p/'bin'
    wrapper.mkdir()
    ready,release,count=(p/'copy-ready',p/'copy-release',p/'copy-count')
    cp=wrapper/'cp'
    cp.write_text('''#!/bin/sh
set -eu
/usr/bin/cp "$@"
printf 'copied\\n' >> "$MYFM_COPY_COUNT"
: > "$MYFM_COPY_READY"
n=0
while [ ! -e "$MYFM_COPY_RELEASE" ]; do
 n=$((n+1)); [ "$n" -lt 200 ] || exit 2
 sleep .05
done
exit "${MYFM_COPY_EXIT:-0}"
''')
    cp.chmod(0o700)
    race=source/'race.txt'
    race.write_text('staged data')
    env=dict(os.environ,PATH=str(wrapper)+':'+os.environ.get('PATH','/usr/bin:/bin'),
             MYFM_COPY_READY=str(ready),MYFM_COPY_RELEASE=str(release),MYFM_COPY_COUNT=str(count))
    proc=subprocess.Popen([core,'batch-progress','copy',source,race],env=env,
                          stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    try:
        deadline=time.monotonic()+5
        while not ready.exists() and proc.poll() is None and time.monotonic()<deadline:
            time.sleep(.01)
        assert ready.exists(), 'copy did not reach the private stage'
        independent=source/'race (copy).txt'
        independent.write_text('independent late collision')
        release.touch()
        out,err=proc.communicate(timeout=10)
        assert proc.returncode==0,err
        actual=source/'race (copy 2).txt'
        assert actual.read_text()=='staged data'
        assert independent.read_text()=='independent late collision' and race.read_text()=='staged data'
        assert count.read_text().splitlines()==['copied'], 'collision triggered another data copy'
        assert [json.loads(line[10:])['from'] for line in out.splitlines() if line.startswith('undo-copy ')]==[str(actual)]
    finally:
        release.touch(exist_ok=True)
        if proc.poll() is None:
            proc.terminate()
            proc.communicate(timeout=10)

    # The legacy small same-entry path (not controlled >=16MiB) must
    # refuse both publication and cleanup after its stage loses identity
    # or privacy. Hold the real local cp after it exits, then change only
    # synthetic stage metadata. The displaced/demoted payload and any
    # independent replacement are deliberately retained for inspection.
    for change in ('chmod', 'rename'):
        for exit_code in (0, 9):
            scope=p/f'{change}-{exit_code}'
            scope.mkdir()
            selected=scope/'item.txt'
            selected.write_bytes(b'original fixture')
            for marker in (ready,release,count):
                marker.unlink(missing_ok=True)
            proc=subprocess.Popen([core,'batch-progress','copy',scope,selected],
                                  env=dict(env,MYFM_COPY_EXIT=str(exit_code)),
                                  stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
            try:
                deadline=time.monotonic()+5
                while not ready.exists() and proc.poll() is None and time.monotonic()<deadline:
                    time.sleep(.01)
                assert ready.exists(), 'copy did not reach private stage'
                stages=list(scope.glob('.myfm-copy-*'))
                assert len(stages)==1,stages
                named=stages[0]
                identity=named.stat().st_ino
                assert (named/'payload').read_bytes()==b'original fixture'
                if change=='chmod':
                    named.chmod(0o755)
                    residual=named
                else:
                    residual=scope/'displaced-private-stage'
                    named.rename(residual)
                    named.mkdir(mode=0o700)
                    (named/'payload').write_bytes(b'independent replacement')
                release.touch()
                out,err=proc.communicate(timeout=10)
                assert proc.returncode!=0,(out,err)
                assert 'private stage retained' in err or 'cleanup incomplete' in err,err
                assert not (scope/'item (copy).txt').exists()
                assert selected.read_bytes()==b'original fixture'
                assert residual.stat().st_ino==identity
                assert (residual/'payload').read_bytes()==b'original fixture'
                if change=='rename':
                    assert (named/'payload').read_bytes()==b'independent replacement'
                else:
                    assert residual.stat().st_mode & 0o777==0o755
                assert not any(line.startswith('undo-copy ') for line in out.splitlines()),out
                assert count.read_text().splitlines()==['copied']
                print(f'SELF_COPY_STAGE_FENCE {change} child_exit={exit_code} PASS')
            finally:
                release.touch(exist_ok=True)
                if proc.poll() is None:
                    proc.terminate()
                    proc.communicate(timeout=10)

    # Two concurrent processes also choose distinct names without relying on
    # a vulnerable pre-stat check or modifying the original item.
    concurrent=source/'concurrent.txt'
    concurrent.write_text('shared data')
    ps=[subprocess.Popen([core,'batch','copy',source,concurrent],stdout=subprocess.PIPE,stderr=subprocess.PIPE)
        for _ in range(2)]
    for child in ps:
        out,err=child.communicate(timeout=10)
        assert child.returncode==0,(out,err)
    assert (source/'concurrent (copy).txt').read_text()==concurrent.read_text()
    assert (source/'concurrent (copy 2).txt').read_text()==concurrent.read_text()
    assert not list(source.glob('.myfm-copy-*')), 'private stages were not cleaned'
print('Same-entry file/folder copies, suffix semantics, exact records and atomic late/concurrent collision protection passed')
