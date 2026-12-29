#!/usr/bin/env python3
"""Actual wrapped and deliberate slow-click file rename; private Qt clipboard."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
root=Path(__file__).resolve().parents[1]
(root/'.tmp').mkdir(exist_ok=True)
binary=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else root/'build/qa/myfm'
name='A deliberate multiline name with several words and a nonbreaking space.txt'
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='inline-rename-') as work:
    tmp=Path(work);fixture=tmp/'files';fixture.mkdir()
    (fixture/name).write_text('owned\n');(fixture/'other.txt').touch()
    (fixture/'double-click-folder').mkdir();(fixture/'double-click-folder'/'inside.txt').touch()
    env={**os.environ,'QT_QPA_PLATFORM':'offscreen','XDG_CONFIG_HOME':str(tmp/'config'),
         'XDG_DATA_HOME':str(tmp/'data'),'XDG_CACHE_HOME':str(tmp/'cache'),
         'XDG_STATE_HOME':str(tmp/'state')}
    result=subprocess.run([str(binary),str(fixture),name,'--wrapped-inline-rename-test'],
                          env=env,capture_output=True,text=True,timeout=25)
    print(result.stdout+result.stderr,end='')
    if result.returncode or 'WRAPPED_RENAME PASS' not in result.stderr:
        raise SystemExit(result.returncode or 1)
