"""Actual Qt blank viewport context menus on owned empty Trash, MTP and usage routes."""
from qa_bundle import install_gui
import json,os,pathlib,shutil,subprocess,tempfile,urllib.parse
from ui_mtp_rw_mock import prepare, GUI, CORE, ROOT
(ROOT/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='blank-route-menu-') as tmp:
 parent=pathlib.Path(tmp)
 for mode in ('trash','mtp','usage'):
  work=parent/mode
  if mode=='mtp':
   fixture,audit,env=prepare(work,{'MYFM_MTP_READONLY_EMPTY':'1'});route='mtp:/99/1'
  else:
   work.mkdir(mode=0o700)
   for name in ('home','runtime','config','state','data','cache','build'):(work/name).mkdir(mode=0o700)
   (work/'target/release').mkdir(parents=True)
   install_gui(GUI,work/'build/myfm')
   worker=work/'target/release/myfm-core';worker.write_text('#!/bin/sh\n[ "$1" = --core ] || exit 92; shift\ncase "$1" in devices|mtp*) printf \'[]\\n\'; exit 0;; esac\nexec '+__import__('shlex').quote(str(CORE))+' --core "$@"\n');worker.chmod(0o700)
   env=dict(os.environ,QT_QPA_PLATFORM='offscreen',HOME=str(work/'home'),XDG_RUNTIME_DIR=str(work/'runtime'),XDG_CONFIG_HOME=str(work/'config'),XDG_DATA_HOME=str(work/'data'),XDG_STATE_HOME=str(work/'state'),XDG_CACHE_HOME=str(work/'cache'),DBUS_SESSION_BUS_ADDRESS='unix:path='+str(work/'runtime/no-bus'),MYFM_TEST_TRASH_HOME_ONLY='1')
   if mode=='trash':
    route='trash:/';folder=work/'data/Trash/files/empty';folder.mkdir(parents=True);info=work/'data/Trash/info';info.mkdir();origin=work/'original/empty';(info/'empty.trashinfo').write_text('[Trash Info]\nPath='+urllib.parse.quote(str(origin))+'\nDeletionDate=2026-12-24T00:00:00\n')
   else:
    folder=work/'empty';folder.mkdir();route=str(folder)
  env.update(QT_QPA_PLATFORM='offscreen',MYFM_BLANK_MENU_ROOT=str(work),MYFM_BLANK_MENU_MODE=mode)
  for key in ('DISPLAY','WAYLAND_DISPLAY','WAYLAND_SOCKET','QT_QPA_PLATFORMTHEME','QT_STYLE_OVERRIDE'):env.pop(key,None)
  run=subprocess.run([work/'build/myfm',route,'--blank-route-context-test'],env=env,capture_output=True,text=True,timeout=20)
  assert run.returncode==0 and 'BLANK_ROUTE_CONTEXT PASS '+mode in run.stderr,(mode,run.returncode,run.stdout,run.stderr)
  if mode=='mtp':
   events=[json.loads(line) for line in audit.read_text().splitlines()];assert not any(e['op'] in ('put','mkdir','rename','delete','put-tree','delete-tree','get','unexpected-stateless','unexpected-external-open') for e in events),events
  else:assert folder.is_dir() and not any(folder.iterdir())
  print(next(line for line in run.stderr.splitlines() if 'BLANK_ROUTE_CONTEXT PASS' in line),flush=True)
