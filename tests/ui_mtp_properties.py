"""Actual Qt MTP Properties scheduler with one synthetic transport worker."""
import json
import pathlib
import subprocess
import tempfile

from ui_mtp_rw_mock import ROOT, prepare

def exercise(work,mode):
    fixture,audit,env=prepare(work,{"MYFM_MTP_TREE_UI_TEST":"1","MYFM_MTP_PROPERTIES_MODE":mode})
    result=subprocess.run([work/"build/myfm","mtp:/99/1","--mtp-properties-ui-test"],env=env,
                          capture_output=True,text=True,timeout=35)
    assert result.returncode==0 and f"MTP_PROPERTIES_UI_PASS {mode}" in result.stderr,(result.returncode,result.stdout,result.stderr)
    events=[json.loads(line) for line in audit.read_text().splitlines()]
    assert sum(e["op"]=="open" for e in events)==1
    assert not any(e["op"] in ("put","put-tree","delete","delete-tree","rename","mkdir","unexpected-stateless") for e in events),events
    begins=[i for i,e in enumerate(events) if e["op"]=="properties-begin"]
    held=[i for i,e in enumerate(events) if e["op"]=="properties-held"]
    steps=[i for i,e in enumerate(events) if e["op"]=="properties-step"]
    drops=[i for i,e in enumerate(events) if e["op"]=="properties-drop"]
    if mode=="begin-reject":
        assert len(begins)==1 and events[begins[0]]["result"]=="rejected" and not (held or steps or drops),events
        print("MTP_PROPERTIES_UI_SCHEDULER_PASS",mode,flush=True);return
    assert len(begins)==len(held)==1 and begins[0]<held[0]<steps[0],events
    original=events[begins[0]]["issued"]
    assert all(events[i]["ticket"]==original and events[i]["uri"]==events[begins[0]]["uri"] for i in steps+drops),events
    foreground=next(i for i,e in enumerate(events) if i>steps[0] and e["op"]=="scan" and e["uri"]=="mtp:/99/1/3")
    if mode=="close":assert len(steps)==1 and len(drops)==1 and foreground<drops[0],events
    elif mode=="reject":
        assert len(steps)==2 and len(drops)==1 and foreground<steps[1]<drops[0],events
        assert events[steps[1]]["result"]=="rejected" and events[drops[0]]["result"]=="ok",events
    elif mode=="lost":
        assert len(steps)==2 and not drops and foreground<steps[1],events
        assert events[steps[1]]["result"]=="lost",events
    else:assert len(steps)==2 and not drops and foreground<steps[1],events
    print("MTP_PROPERTIES_UI_SCHEDULER_PASS",mode,flush=True)

(ROOT/".tmp").mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=ROOT/".tmp",prefix="mtp-properties-ui-") as directory:
    for mode in ("priority","close","one-close","reject","lost","begin-reject"):
        exercise(pathlib.Path(directory)/mode,mode)
