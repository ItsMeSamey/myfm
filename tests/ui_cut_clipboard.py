"""Only these three local-cut clipboard cases; no real user clipboard/files."""
import os
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get('MYFM_GUI', root / 'build/qa/myfm'))
for mode in ('full', 'partial', 'newer'):
    with tempfile.TemporaryDirectory(dir=root / '.tmp', prefix='ui-cut-') as d:
        p = pathlib.Path(d)
        src, dst = p / 'source', p / 'destination'
        src.mkdir()
        dst.mkdir()
        (src / 'a.txt').write_text('alpha')
        (src / 'b.txt').write_text('beta')
        if mode == 'partial':
            (dst / 'b.txt').write_text('collision')
        env = dict(os.environ, QT_QPA_PLATFORM='offscreen',
                   XDG_DATA_HOME=str(p / 'data'), XDG_CONFIG_HOME=str(p / 'config'))
        r = subprocess.run([gui, src, '--cut-clipboard-test', dst, '--' + mode],
                           env=env, capture_output=True, text=True, timeout=20)
        assert r.returncode == 0, (mode, r.returncode, r.stderr)
        assert (dst / 'a.txt').read_text() == 'alpha'
        assert (dst / 'b.txt').read_text() == ('collision' if mode == 'partial' else 'beta')
        assert not (src / 'a.txt').exists()
        assert (src / 'b.txt').exists() == (mode == 'partial')
print('Offscreen cut clipboard full/partial consumption and newer clipboard preservation passed')
