"""Exercise real local file context actions and explicit GIO MIME default change.
The entire desktop registry, config and launcher receipts are disposable.
"""
import configparser, os, pathlib, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
gui = pathlib.Path(os.environ.get('MYFM_GUI',root/'build/qa/myfm'))
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='default-open-') as tmp:
    p=pathlib.Path(tmp);data=p/'data';apps=data/'applications';apps.mkdir(parents=True)
    config=p/'config';config.mkdir();files=p/'files';files.mkdir()
    (files/'space name.txt').write_text('synthetic text')
    (files/'unknown.bin').write_bytes(bytes(range(256))*2)
    (data/'mime').symlink_to('/usr/share/mime',target_is_directory=True)
    received=p/'received.json'
    recorder=p/'recorder'
    recorder.write_text('#!/usr/bin/python3\nimport json,sys,pathlib\npathlib.Path(sys.argv[1]).write_text(json.dumps(sys.argv[2:]))\n')
    recorder.chmod(0o700)
    for stem in ('default','alternate'):
        (apps/f'myfm-test-{stem}.desktop').write_text(
            f'[Desktop Entry]\nType=Application\nName=Fixture {stem}\nExec="{recorder}" "{received}" {stem} %F\nMimeType=text/plain;\n')
    mimeapps=config/'mimeapps.list'
    mimeapps.write_text('[Default Applications]\ntext/plain=myfm-test-default.desktop;\n[Added Associations]\ntext/plain=myfm-test-default.desktop;myfm-test-alternate.desktop;\n')
    (apps/'mimeinfo.cache').write_text('[MIME Cache]\ntext/plain=myfm-test-default.desktop;myfm-test-alternate.desktop;\n')
    env=dict(os.environ,QT_QPA_PLATFORM='offscreen',XDG_CONFIG_HOME=str(config),XDG_DATA_HOME=str(data),
             XDG_DATA_DIRS=str(p/'no-system-data'),XDG_CONFIG_DIRS=str(p/'no-system-config'),
             XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),MYFM_TEST_TRASH_HOME_ONLY='1',
             MYFM_DEFAULT_OPEN_RECORD=str(received))
    for key in ['DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','XDG_CURRENT_DESKTOP']:env.pop(key,None)
    def configured_default():
        registry=configparser.ConfigParser(interpolation=None)
        registry.read(mimeapps)
        # GLib writes a single ID without a trailing semicolon; both forms
        # are valid MIME Apps List syntax. Compare the preferred ID.
        return registry["Default Applications"]["text/plain"].split(";",1)[0]
    r=subprocess.run([gui,files,'--default-open-test'],env=env,capture_output=True,text=True,timeout=15)
    assert r.returncode==0 and 'DEFAULT_OPEN PASS' in r.stderr,(r.returncode,r.stderr)
    assert configured_default()=='myfm-test-alternate.desktop'
    assert not received.exists(),'default association chooser unexpectedly launched an application'
    print(r.stderr.strip().splitlines()[-1])
    r=subprocess.run([gui,files,'--properties-default-test'],env=env,capture_output=True,text=True,timeout=15)
    assert r.returncode==0 and 'PROPERTIES_DEFAULT' in r.stderr and 'PASS' in r.stderr,(r.returncode,r.stderr)
    assert configured_default()=='myfm-test-default.desktop'
    assert not received.exists(),'Properties default association unexpectedly launched an application'
    print(r.stderr.strip().splitlines()[-1])
