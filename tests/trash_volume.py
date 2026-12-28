"""Private Trash only. Check failure safety, directory totals and same-mount rename."""
import json, os, subprocess, tempfile
from pathlib import Path

repo = Path(__file__).resolve().parents[1]
core = Path(os.environ.get('MYFM_CORE', repo/'target/release/myfm-core'))
with tempfile.TemporaryDirectory(dir=repo/'target') as base:
    root = Path(base)
    data = root/'.local/share'
    trash = data/'Trash'
    env = dict(os.environ, HOME=str(root), XDG_DATA_HOME=str(data), MYFM_TEST_TRASH_HOME_ONLY='1')

    def run(*args, ok=True):
        result = subprocess.run([core,*args],env=env,capture_output=True,timeout=20)
        assert (result.returncode==0)==ok, result.stderr
        return result.stdout

    folder = root/'folder'
    folder.mkdir()
    payload = folder/'nested'
    payload.write_bytes(b'x'*20000)
    before = folder.stat()
    data.parent.mkdir(mode=0o700)
    data.mkdir()
    data.chmod(0o755)
    outside = root/'outside'
    outside.mkdir()
    trash.symlink_to(outside)
    run('trash',folder,ok=False)
    assert payload.exists() and not list(outside.iterdir())
    trash.unlink()
    trash.mkdir()
    trash.chmod(0o777)
    run('trash',folder,ok=False)
    assert payload.exists()
    trash.chmod(0o755)
    for name in ('files','info'):
        (trash/name).mkdir()
        (trash/name).chmod(0o777)
        run('trash',folder,ok=False)
        assert payload.exists()
        (trash/name).chmod(0o755)
    data.chmod(0o777)
    run('trash',folder,ok=False)
    assert payload.exists()
    data.chmod(0o755)
    run('trash',folder)
    row, = json.loads(run('trash-list','--sizes'))
    assert row['volume'] and root.is_relative_to(row['volume'])
    after = Path(row['file']).stat()
    assert (after.st_dev,after.st_ino)==(before.st_dev,before.st_ino)
    assert not row['incomplete'] and row['size']==after.st_size+20000
    run('restore',row['file'])
    assert payload.read_bytes()==b'x'*20000
    if Path('/dev/shm').is_dir() and os.access('/dev/shm',os.W_OK) and Path('/dev/shm').stat().st_dev!=before.st_dev:
        with tempfile.TemporaryDirectory(dir='/dev/shm') as other:
            source = Path(other)/'source'
            source.write_bytes(b'unchanged')
            run('trash',source,ok=False)
            assert source.read_bytes()==b'unchanged' and json.loads(run('trash-list'))==[]
    print('Trash volumes passed')
