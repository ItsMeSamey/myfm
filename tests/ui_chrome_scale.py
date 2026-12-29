"""Actual sidebar/toolbar logical geometry and DPR, no repeated native capture."""
import os,pathlib,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(dir=root/'.tmp',prefix='chrome-scale-') as tmp:
 p=pathlib.Path(tmp);home=p/'home';home.mkdir();fixture=home/'Fixture';fixture.mkdir()
 (fixture/'probe.txt').touch()
 homeconfig=home/'.config';homeconfig.mkdir()
 colors=pathlib.Path('/usr/share/color-schemes/BreezeDark.colors')
 if colors.is_file():
  (homeconfig/'kdeglobals').write_text(colors.read_text()+'\n[Icons]\nTheme=breeze-dark\n')
 for scale in ('1','1.25','2'):
  config=p/('config-'+scale)/'ItsMeSamey';config.mkdir(parents=True)
  (config/'myfm.conf').write_text('[General]\nsidebarWidth=185\niconSize=64\n')
  if (homeconfig/'kdeglobals').is_file(): (config.parent/'kdeglobals').write_bytes((homeconfig/'kdeglobals').read_bytes())
  env=dict(os.environ,HOME=str(home),XDG_CONFIG_HOME=str(config.parent),XDG_DATA_HOME=str(p/'data'),XDG_STATE_HOME=str(p/'state'),XDG_CACHE_HOME=str(p/'cache'),QT_QPA_PLATFORM='offscreen',QT_SCALE_FACTOR=scale,MYFM_TEST_TRASH_HOME_ONLY='1')
  env.pop('QT_QPA_PLATFORMTHEME',None)
  if colors.is_file():env.update(QT_STYLE_OVERRIDE='Breeze',KDE_COLOR_SCHEME_PATH=str(colors))
  t=subprocess.run([root/'build/qa/myfm','--thin-scroll-test'],env=env,capture_output=True,text=True,timeout=6);assert t.returncode==0 and 'THIN_SCROLL PASS' in t.stderr,(scale,t.returncode,t.stderr);print(t.stderr)
  # This native fixture deliberately sets QApplication's palette directly.
  # A managed explicit KDE scheme must remain authoritative and would
  # correctly overwrite that synthetic change (tested by system_palette).
  # Exercise the unconfigured live-palette lane separately, without
  # removing the KDE scheme from the actual thin-scroll test above.
  chrome_home=p/('unmanaged-home-'+scale);chrome_home.mkdir()
  chrome_config=p/('unmanaged-config-'+scale)/'ItsMeSamey';chrome_config.mkdir(parents=True)
  (chrome_config/'myfm.conf').write_bytes((config/'myfm.conf').read_bytes())
  chrome_env=dict(env,HOME=str(chrome_home),XDG_CONFIG_HOME=str(chrome_config.parent))
  chrome_env.pop('KDE_COLOR_SCHEME_PATH',None);chrome_env.pop('QT_STYLE_OVERRIDE',None)
  r=subprocess.run([root/'build/qa/myfm',fixture,'--chrome-scale-test'],env=chrome_env,capture_output=True,text=True,timeout=10)
  assert r.returncode==0 and 'CHROME_SCALE PASS' in r.stderr,(scale,r.returncode,r.stderr)
  print(r.stderr)
