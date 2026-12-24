"""Native chooser with an isolated application registry and exact Exec arguments."""
import json, os, pathlib, subprocess, tempfile, time
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='open-with-') as tmp:
 p=pathlib.Path(tmp);data=p/'data';apps=data/'applications';apps.mkdir(parents=True);config=p/'config';config.mkdir()
 files=p/'files';files.mkdir()
 names=['space name.txt','日本 $(literal).txt']
 for name in names:(files/name).write_text('fixture')
 (data/'mime').symlink_to('/usr/share/mime',target_is_directory=True)
 received=p/'received.json'
 recorder=p/'recorder'
 recorder.write_text('#!/usr/bin/python3\nimport json,sys,pathlib\npathlib.Path(sys.argv[1]).write_text(json.dumps(sys.argv[2:]))\n')
 recorder.chmod(0o700)
 for stem,label,extra in [('default','Fixture Default',''),('alternate','Fixture Alternate',''),('hidden','Fixture Hidden','NoDisplay=true\n')]:
  (apps/f'myfm-test-{stem}.desktop').write_text(f'[Desktop Entry]\nType=Application\nName={label}\nExec="{recorder}" "{received}" %F\nMimeType=text/plain;\n{extra}')
 (config/'mimeapps.list').write_text('[Default Applications]\ntext/plain=myfm-test-default.desktop;\n[Added Associations]\ntext/plain=myfm-test-default.desktop;myfm-test-alternate.desktop;\n')
 # Desktop registry cache built only for the disposable fixture; no system changes.
 (apps/'mimeinfo.cache').write_text('[MIME Cache]\ntext/plain=myfm-test-default.desktop;myfm-test-alternate.desktop;myfm-test-hidden.desktop;\n')
 env=dict(os.environ,QT_QPA_PLATFORM='offscreen',XDG_CONFIG_HOME=str(config),XDG_DATA_HOME=str(data),XDG_DATA_DIRS=str(p/'no-system-data'),XDG_CONFIG_DIRS=str(p/'no-system-config'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1')
 for key in ['DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','XDG_CURRENT_DESKTOP']:env.pop(key,None)
 r=subprocess.run([root/'build/myfm',files,'--open-with-test'],env=env,capture_output=True,text=True,timeout=20)
 assert r.returncode==0,(r.returncode,r.stderr)
 until=time.monotonic()+5
 while not received.exists() and time.monotonic()<until:time.sleep(.02)
 assert json.loads(received.read_text())==[str(files/name) for name in names]
 assert (config/'mimeapps.list').read_text().startswith('[Default Applications]\ntext/plain=myfm-test-default.desktop;')
 print('Native Open With: registered default, alternative, hidden exclusion, filtering and exact multi-file Unicode/space/metacharacter argv PASS')
