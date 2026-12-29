#!/usr/bin/env python3
"""Exercise the real splitter with an isolated large directory; compare exact output binaries."""
import os
from pathlib import Path
import subprocess
import tempfile
import sys

root=Path(__file__).resolve().parents[1]
(root/'.tmp').mkdir(exist_ok=True)
binary=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else root/'build/qa/myfm'
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='sidebar-resize-') as temp:
    tmp=Path(temp);fixture=tmp/'fixture';fixture.mkdir()
    for i in range(10000):
        leaf=(f'{i:05d}-short' if i%4==0 else
              f'{i:05d}-a moderately long filename with varied word boundaries' if i%4==1 else
              f'{i:05d}-long_unbroken_filename_'+'x'*(60+i%90) if i%4==2 else
              f'{i:05d}-unicode filename with Ελληνικά and 日本語 words')+'.txt'
        (fixture/leaf).touch()
    conf=tmp/'config';conf.mkdir()
    env={**os.environ,'XDG_CONFIG_HOME':str(conf),'XDG_DATA_HOME':str(tmp/'data'),
         'XDG_CACHE_HOME':str(tmp/'cache'),'XDG_STATE_HOME':str(tmp/'state'),
         'QT_QPA_PLATFORM':os.environ.get('MYFM_TEST_PLATFORM','offscreen')}
    r=subprocess.run([str(binary),str(fixture),'--sidebar-resize-cadence-test'],
                     env=env,capture_output=True,text=True,timeout=90)
    print(r.stdout+r.stderr,end='')
    if r.returncode or 'SIDEBAR_RESIZE PASS' not in r.stderr:
        raise SystemExit(r.returncode or 1)
