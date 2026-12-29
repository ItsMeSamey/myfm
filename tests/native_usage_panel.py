#!/usr/bin/env python3
"""Private MyWM physical pointer and key regression for the exact UsagePanel."""
import argparse,json,os,pathlib,time
from native_myfm_dnd import Desktop,wait

def read(path):
    try:return json.loads(path.read_text())
    except (FileNotFoundError,json.JSONDecodeError):return None

def main():
    p=argparse.ArgumentParser();p.add_argument('work',type=pathlib.Path);p.add_argument('panel');p.add_argument('core');p.add_argument('wm');p.add_argument('weston');p.add_argument('--baseline',action='store_true');a=p.parse_args()
    root=a.work/'fixture';root.mkdir();browse=root/'browse';browse.mkdir()
    for i in range(90):
        folder=browse/f'dir-{i:02}';folder.mkdir();(folder/'owned').write_bytes(b'x'*(i+1)*1024)
    (browse/'ordinary-file').write_bytes(b'owned file');denied=browse/'denied';denied.mkdir();(denied/'unseen').write_bytes(b'private test');denied.chmod(0)
    state=a.work/'panel.json';d=Desktop(a.work,a.wm,a.weston,os.environ['MYFM_TEST_PARENT_PID_NS'],os.environ['MYFM_TEST_PARENT_MNT_NS'],use_portal=False)
    try:
        old=set(d.windows());proc=d.launch([a.panel,a.core,str(browse),str(state)],d.env,'usage-panel');ident=wait(lambda:next(iter(set(d.windows())-old),None),'fixture actual surface')
        def current():
            if proc.poll() is not None:raise AssertionError(('fixture exited',proc.returncode))
            return read(state)
        def aligned():
            s=current();w=d.windows().get(ident)
            return s if s and w and w['rect'][2:]==[s['width'],s['height']] else None
        def settled(location,minimum=1):return wait(lambda:s if (s:=aligned()) and s['location']==str(location) and len(s['rows'])>=minimum and 'Scanning' not in s['summary'] else None,'settled usage '+str(location),30)
        def pos(pt):
            s=wait(aligned,'actual Wayland client/compositor geometry');w=d.windows()[ident]
            return w['rect'][0]+pt[0],w['rect'][1]+pt[1]
        def move(pt):
            x,y=pos(pt);d.ipc('pointer',x=x,y=y)
        def button(on):d.ipc('button',code=272,pressed=on)
        def key(code):d.ipc('key',code=code,pressed=True);d.ipc('key',code=code,pressed=False)
        def click(row):move(row['item']);button(True);button(False)
        def select(expected):return wait(lambda:s if (s:=current()) and set(s['selected'])==set(expected) else None,'selection '+str(expected),3)
        def sample(points):
            output=pathlib.Path(str(state)+'.pixels');output.unlink(missing_ok=True);pathlib.Path(str(state)+'.sample').write_text(json.dumps(points));return wait(lambda:read(output),'actual painted pixels')
        s=settled(browse,8);d.ipc('focus',id=ident);rows=s['rows'];assert all(r['gutterBlank'] and r['gutter2Blank'] for r in rows[:8]),rows[:8]
        print('ROOT SUMMARY',s['summary'],s['tooltip'],flush=True)
        if not a.baseline:
            assert 'skipped' in s['summary'].lower() and '≥' in s['summary'] and 'os error 13' in s['tooltip'],s
        start,end=rows[5],rows[2];expected=[r['name'] for r in rows[2:6]]
        middle=[(start['gutter'][0]+end['gutter2'][0])//2,(start['gutter'][1]+end['gutter2'][1])//2];outside=rows[0]['gutter']
        before=sample([middle,outside]);move(start['gutter']);button(True);move(end['gutter2']);time.sleep(.3);during=sample([middle,outside]);actual=current()['selected'];button(False);time.sleep(.2);after=sample([middle,outside]);print('GUTTER UP',expected,actual,'PIXELS',before,during,after,flush=True)
        if a.baseline:
            assert set(actual)!=set(expected),'original physical gutter failure no longer reproduces'
            row=next(r for r in current()['rows'] if r['name'].startswith('dir-'));click(row);select([row['name']]);key(28);key(106);time.sleep(.25);assert current()['navigation']==[],current();print('BASELINE NATIVE ENTER RIGHT NO NAVIGATION',flush=True);return
        assert set(actual)==set(expected),(expected,actual)
        assert before[0]!=during[0] and before[1]==during[1]==after[1] and before[0]==after[0],(before,during,after)
        # Reverse direction and return through the same anchor without any
        # bottom-row/current-index leakage.
        move(rows[1]['gutter2']);button(True);move(rows[5]['gutter']);select([r['name'] for r in rows[1:6]]);move(rows[3]['gutter']);select([r['name'] for r in rows[1:4]]);button(False)
        expected=[r['name'] for r in rows[1:4]];select(expected)
        # Multi-selection cannot navigate or activate a file.
        key(28);key(106);time.sleep(.2);assert current()['navigation']==[],current()
        # Ctrl gutter toggles only its overlapping range; Escape cancels the
        # next gesture, restoring the exact pre-press selection.
        d.ipc('key',code=29,pressed=True);move(rows[2]['gutter']);button(True);move(rows[4]['gutter2']);expected={rows[1]['name'],rows[4]['name']};select(expected);button(False);d.ipc('key',code=29,pressed=False)
        move(rows[4]['gutter']);button(True);move(rows[6]['gutter2']);select([r['name'] for r in rows[4:7]]);key(1);button(False);select(expected)
        print('GUTTER DOWN REVERSE CTRL ESC MULTI PASS',flush=True)
        # A genuine selected directory opens with Return and Right, Left is
        # a parent transition; no callback is injected by the driver.
        row=next(r for r in current()['rows'] if r['name'].startswith('dir-'));dest=browse/row['name'];click(row);select([row['name']]);key(28);settled(dest);key(105);settled(browse,8)
        row=next(r for r in current()['rows'] if r['name'].startswith('dir-'));dest2=browse/row['name'];click(row);select([row['name']]);key(106);settled(dest2);key(105);settled(browse,8)
        assert current()['navigation']==[str(dest),str(browse),str(dest2),str(browse)],current()
        print('NATIVE ENTER RIGHT LEFT PASS',flush=True)
        # Autoscroll while retaining original gutter row anchor.
        s=current();rows=s['rows'];assert s['scrollMax']>0,'fixture must overflow viewport';anchor=rows[2]['name'];move(rows[2]['gutter']);button(True);move(rows[-1]['gutter2']);time.sleep(.2)
        w=d.windows()[ident]['rect'];d.ipc('pointer',x=w[0]+rows[-1]['gutter2'][0],y=w[1]+current()['height']-3)
        wait(lambda:current()['scroll']>0,'gutter autoscroll',5)
        s=wait(lambda:s if (s:=current()) and s['scroll']==s['scrollMax'] else None,'gutter to final scroll position',8);button(False)
        expected=s['allRows'][s['allRows'].index(anchor):];select(expected)
        print('NATIVE GUTTER AUTOSCROLL PASS',len(expected),flush=True)
        s=current();file=next(r for r in s['rows'] if r['name']=='ordinary-file');deniedrow=next(r for r in s['rows'] if r['name']=='denied');assert '≥' in deniedrow['size'] and 'os error 13' in deniedrow['tooltip'] and deniedrow['errors']=='1',deniedrow
        click(file);select(['ordinary-file']);nav=list(current()['navigation']);key(28);key(106);time.sleep(.2);assert current()['navigation']==nav,current()
        print('NATIVE FILE NO ACTIVATION AND ROW DIAGNOSTIC PASS',flush=True)
    finally:
        d.close();denied.chmod(0o700)
if __name__=='__main__':main()
