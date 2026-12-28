"""Actual Qt MTP preview task with pinned synthetic worker and private recorder."""
import json,os,pathlib,subprocess,tempfile,shlex
from ui_mtp_rw_mock import ROOT,prepare
(ROOT/'.tmp').mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/'.tmp',prefix='mtp-preview-ui-') as tmp:
 parent=pathlib.Path(tmp)
 for mode in ('good','unknown','zero','bad','stale'):
  work=parent/mode;fixture,audit,env=prepare(work,{'MYFM_MTP_PREVIEW_MODE':mode});(fixture/'tmp').mkdir(mode=0o700)
  receipt=fixture/'opened.json';recorder=fixture/'recorder';recorder.write_text('#!/usr/bin/python3\nimport pathlib,sys,json\np=pathlib.Path(sys.argv[1]);pathlib.Path('+repr(str(receipt))+').write_text(json.dumps({"name":p.name,"bytes":p.read_bytes().hex(),"private":p.is_relative_to(pathlib.Path('+repr(str(fixture/'tmp'))+'))}))\n');recorder.chmod(0o700)
  apps=work/'data/applications';apps.mkdir();(work/'data/mime').symlink_to('/usr/share/mime',target_is_directory=True)
  (apps/'recorder.desktop').write_text('[Desktop Entry]\nType=Application\nName=Preview fixture\nExec='+str(recorder)+' %F\nMimeType=text/plain;application/x-zerosize;\n');(apps/'mimeinfo.cache').write_text('[MIME Cache]\ntext/plain=recorder.desktop;\napplication/x-zerosize=recorder.desktop;\n');(work/'config/mimeapps.list').write_text('[Default Applications]\ntext/plain=recorder.desktop;\napplication/x-zerosize=recorder.desktop;\n')
  env.update(TMPDIR=str(fixture/'tmp'),XDG_DATA_DIRS=str(work/'no-system-data'),XDG_CONFIG_DIRS=str(work/'no-system-config'),MYFM_MTP_PREVIEW_OPENED=str(receipt),QT_QPA_PLATFORM='offscreen')
  run=subprocess.run([work/'build/myfm','mtp:/99/1','--mtp-preview-ui-test'],env=env,capture_output=True,text=True,timeout=20)
  assert run.returncode==0 and 'MTP_PREVIEW_UI_PASS '+mode in run.stderr,(mode,run.returncode,run.stdout,run.stderr)
  events=[json.loads(line) for line in audit.read_text().splitlines()];gets=[e for e in events if e.get('op')=='preview-get' and e.get('result')=='ok'];assert len(gets)==1 and gets[0]['object']==41,events
  assert sum(e['op']=='open' for e in events)==1 and not any(e['op'] in ('unexpected-stateless','unexpected-external-open','delete','delete-tree','put','rename') for e in events),events
  assert any(e['op']=='pin' and e.get('uri','').endswith('/41') and str(e.get('issued'))==str(gets[0].get('ticket')) for e in events),events
  if mode in ('good','unknown','zero'):assert json.loads(receipt.read_text())=={'name':'alpha.txt','bytes':(b'' if mode=='zero' else b'alpha').hex(),'private':True}
  else:assert not receipt.exists(),events
  if mode=='stale':assert not list((fixture/'tmp').rglob('alpha.txt')),'superseded private preview retained'
  print(next(line for line in run.stderr.splitlines() if 'MTP_PREVIEW_UI_PASS' in line),flush=True)
