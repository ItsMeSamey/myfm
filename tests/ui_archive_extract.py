"""Trigger actual context actions, including clicked-but-not-current row."""
import os
import pathlib
import subprocess
import tempfile
import zipfile

root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get('MYFM_GUI', root/'build/qa/myfm'))
with tempfile.TemporaryDirectory(dir=root/'.tmp', prefix='ui-extract-') as tmp:
    p = pathlib.Path(tmp); fixture = p/'fixture'; fixture.mkdir()
    for name, entries in [('single.zip', {'solo.txt':'correct'}), ('other.zip', {'wrong.txt':'wrong'}), ('many.zip', {'one':'first','two':'second'})]:
        with zipfile.ZipFile(fixture/name, 'w') as z:
            for member, contents in entries.items(): z.writestr(member, contents)
    home = p/'home'; home.mkdir()
    data = p/'data'; data.mkdir()
    for directory in [data/'Trash',data/'Trash/files',data/'Trash/info']:directory.mkdir(mode=0o700)
    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(p/'config'), XDG_STATE_HOME=str(p/'state'), XDG_CACHE_HOME=str(p/'cache'), XDG_DATA_HOME=str(data), MYFM_TEST_TRASH_HOME_ONLY='1', GIO_USE_VFS='local', QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM', 'offscreen'))
    r = subprocess.run([gui, fixture, '--archive-extract-ui-test'], env=env, capture_output=True, timeout=20)
    assert r.returncode == 0, (r.returncode, r.stderr)
    assert (fixture/'single.zip').is_file() and (fixture/'solo.txt').read_text() == 'correct'
    assert (fixture/'other.zip').is_file() and not (fixture/'wrong.txt').exists()
    assert (fixture/'many/one').read_text() == 'first' and (fixture/'many/two').read_text() == 'second'
    assert not (fixture/'many.zip').exists() and (data/'Trash/files/many.zip').is_file()
print('Native context extraction targets clicked row, keeps/trashes source explicitly')
