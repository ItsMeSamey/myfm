#!/usr/bin/env python3
"""Verify geometry admissions for 10k/100k model rows without bulk disk I/O."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

root=Path(__file__).resolve().parents[1]
gui=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else root/'build/qa/myfm'
(root/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='large-grid-model-') as temp:
    scratch=Path(temp)
    env=dict(os.environ,QT_QPA_PLATFORM='offscreen',HOME=str(scratch),
             XDG_CONFIG_HOME=str(scratch/'config'),XDG_STATE_HOME=str(scratch/'state'),
             XDG_DATA_HOME=str(scratch/'data'),XDG_CACHE_HOME=str(scratch/'cache'),
             MYFM_PRIVATE_GRID_LAYOUT='1',DBUS_SESSION_BUS_ADDRESS='unix:path=/dev/null/myfm-grid-test')
    for key in ('DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','XAUTHORITY',
                'DBUS_SYSTEM_BUS_ADDRESS','QT_QPA_PLATFORMTHEME'):
        env.pop(key,None)
    for count in (10000,100000):
        result=subprocess.run([str(gui),'--large-grid-layout-test',str(count)],env=env,
                              capture_output=True,text=True,timeout=60)
        print(result.stdout+result.stderr,end='')
        assert result.returncode==0 and f'LARGE_GRID_LAYOUT PASS count={count} admissions=4' in result.stderr,(
            count,result.returncode,result.stderr)
