"""Focused contextual disk-usage/file-manager toolbar toggle, private paths."""
import os, pathlib, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp', prefix='usage-toolbar-') as d:
    p = pathlib.Path(d)
    owned = p/'owned'; child = owned/'child'; child.mkdir(parents=True)
    (child/'child-file.txt').write_text('synthetic child')
    home = p/'home'; home.mkdir(); (home/'home-file.txt').write_text('synthetic home')
    env = dict(os.environ, HOME=str(home), QT_QPA_PLATFORM=os.environ.get('MYFM_TEST_PLATFORM','offscreen'),
               XDG_CONFIG_HOME=str(p/'config'), XDG_DATA_HOME=str(p/'data'), XDG_STATE_HOME=str(p/'state'),
               XDG_CACHE_HOME=str(p/'cache'), MYFM_TEST_TRASH_HOME_ONLY='1')
    binary = pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
    r = subprocess.run([binary, owned, '--usage-toolbar-toggle-test'], env=env,
                       capture_output=True, text=True, timeout=15)
    assert r.returncode == 0 and 'USAGE_TOOL PASS' in r.stderr, (r.returncode,r.stderr)
    print(r.stderr.strip().splitlines()[-1])
    (owned/'example.txt').write_text('synthetic search result')
    # Qt's actual tip popup and native help-event geometry at fractional scale.
    env['QT_SCALE_FACTOR'] = '1.25'
    r = subprocess.run([binary, owned, '--tooltip-palette-test'], env=env,
                       capture_output=True, text=True, timeout=15)
    assert r.returncode == 0 and 'TOOLTIP PALETTE PASS' in r.stderr, (r.returncode,r.stderr)
    print(r.stderr.strip().splitlines()[-1])
