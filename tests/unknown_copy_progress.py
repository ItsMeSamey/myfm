#!/usr/bin/env python3
"""Actual native multi-copy item scopes, held cp, partial receipts; private fixtures only."""
import fcntl
import json
import os
import pathlib
import queue
import signal
import subprocess
import sys
import tempfile
import threading
import time

CORE = pathlib.Path(sys.argv[1]).resolve()
ROOT = pathlib.Path(__file__).resolve().parents[1] / '.tmp'
ROOT.mkdir(exist_ok=True)
# The actual GNU cp blocks opening our synthetic leased file. No PATH
# wrapper or timing assumption; the controlled child is the copy itself.
signal.pthread_sigmask(signal.SIG_BLOCK, {signal.SIGIO})
signal.alarm(120)


def records(lines, prefix):
    return [json.loads(x[len(prefix):]) for x in lines if x.startswith(prefix)]


def exercise(root, src, payload, head, first, tail, mode, unknown):
    dest = root / f'dest-{src.name}-{mode}'
    dest.mkdir()
    failed = mode == 'failed-then-cancel'
    cancel = mode != 'resume'
    if failed:
        (dest / head.name).write_bytes(b'independent head collision')
    selected = [head, first, src, tail]
    prior = len(head.read_bytes()) + len((first / 'item').read_bytes())
    known_total = prior + len(payload.read_bytes()) + len(tail.read_bytes())
    # Discard any old synthetic lease-break notification before admitting
    # this exact child's held file.
    while signal.sigtimedwait({signal.SIGIO}, 0) is not None:
        pass
    with payload.open('r+b') as held:
        fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_WRLCK)
        lease_active = True
        worker = subprocess.Popen([str(CORE),"--core", 'batch-task', 'copy', str(dest), *map(str, selected)],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True, start_new_session=True)
        received = []
        lines = queue.Queue()

        def drain():
            for line in worker.stdout:
                line = line.rstrip('\n')
                received.append(line)
                lines.put(line)
            lines.put(None)

        reader = threading.Thread(target=drain, daemon=True)
        reader.start()

        def await_line(predicate, seconds=12):
            deadline = time.monotonic() + seconds
            while True:
                remaining = deadline - time.monotonic()
                assert remaining > 0, received
                value = lines.get(timeout=remaining)
                assert value is not None, received
                if predicate(value):
                    return value

        def send(command):
            worker.stdin.write(command + '\n')
            worker.stdin.flush()

        try:
            assert signal.sigtimedwait({signal.SIGIO}, 10), 'actual cp did not open held selected item'
            # The first tiny item and earlier staged directory have
            # finished before the held second directory/third item begins.
            await_line(lambda v: v == '2 4')
            await_line(lambda v: v == 'task-scope item-boundary')
            await_line(lambda v: v == ('task-phase copy-unknown' if unknown else 'task-phase copy-known'))
            await_line(lambda v: v == 'task-scope current-copy')
            if unknown:
                wire = await_line(lambda v: v.startswith('task-io '))
                fields = wire.split()
                assert len(fields) == 3 and all(v.isdecimal() for v in fields[1:]), wire
            assert received.count('task-scope current-copy') == 2
            assert (dest / first.name / 'item').read_bytes() == b'earlier staged bytes'
            assert not (dest / src.name).exists() and not (dest / tail.name).exists()
            assert (dest / head.name).read_bytes() == (b'independent head collision' if failed else b'first small bytes')
            send('pause 1')
            await_line(lambda v: v == 'task-state paused 1')
            assert not (dest / src.name).exists(), 'stopped current copy was published'
            fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_UNLCK)
            lease_active = False
            send(('cancel' if cancel else 'resume') + ' 2')
            result = worker.wait(timeout=25)
            reader.join(timeout=3)
            assert not reader.is_alive()
            error = worker.stderr.read()
            assert (result != 0) == failed, (result, error, received)
            if failed:
                assert 'Destination exists' in error
            else:
                assert not error, error
            assert not list(dest.glob('.myfm-copy-*'))
            assert received.count('task-scope current-copy') == 2
            assert 'task-phase preparing' in received
            assert received.count('task-scope item-boundary') == (2 if cancel else 3)
            expected_undo = [] if failed else [str(dest / head.name)]
            if cancel:
                assert 'task-state cancelled 2' in received
                assert 'task-phase retiring-copy' in received
                assert received.index('task-phase retiring-copy') < received.index('task-state cancelled 2')
                assert '3 4' not in received and '4 4' not in received
                assert 'task-scope final-item' not in received
                assert not (dest / src.name).exists() and not (dest / tail.name).exists()
                changed = records(received, 'changed ')
                expected_changed = ([] if failed else [dict(path=str(dest / head.name), recursive=True)])
                expected_changed += [dict(path=str(dest / first.name), recursive=True), dict(path=str(dest), recursive=True)]
                assert changed == expected_changed, changed
                if not unknown:
                    expected_prior = prior - (len(head.read_bytes()) if failed else 0)
                    assert [v for v in received if v.startswith('bytes ')][-1] == f'bytes {expected_prior} {known_total}'
            else:
                assert 'task-state running 2' in received and '4 4' in received
                assert received.count('task-scope final-item') == 1
                copied = dest / src.name
                assert len(list(copied.iterdir())) == (8203 if unknown else 1)
                assert (copied / 'actual').read_bytes() == payload.read_bytes()
                if unknown:
                    assert (copied / 'actual').samefile(copied / 'hardlink')
                    assert not (copied / 'actual').samefile(payload)
                    assert os.readlink(copied / 'symlink') == 'actual'
                assert (dest / tail.name).read_bytes() == b'later exact'
                expected_undo.append(str(dest / tail.name))
                changed = records(received, 'changed ')
                assert changed == [dict(path=str(dest / item.name), recursive=True) for item in selected], changed
                assert received.index('4 4') < received.index('task-scope final-item')
            assert [x['from'] for x in records(received, 'undo-copy ')] == expected_undo
            if unknown:
                assert not any(x.startswith('bytes ') for x in received)
            assert (first / 'item').read_bytes() == b'earlier staged bytes'
            assert head.read_bytes() == b'first small bytes' and tail.read_bytes() == b'later exact'
            print(f'MULTI_CONTROLLED_COPY {mode} unknown={unknown} PASS', flush=True)
        finally:
            if lease_active:
                fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_UNLCK)
            if worker.poll() is None:
                worker.stdin.close()
                try:
                    worker.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    # Only this owned synthetic process group.
                    if worker.poll() is None and os.getpgid(worker.pid) == worker.pid:
                        os.killpg(worker.pid, signal.SIGKILL)
                    worker.wait(timeout=5)
            if not worker.stdin.closed:
                worker.stdin.close()
            reader.join(timeout=3)


def late_cancel_at_direct_boundary(root, first, tail):
    """Earlier staged commit retained; tiny direct cp still stops at boundary."""
    dest = root / 'late-cancel-dest'; dest.mkdir()
    tiny = root / 'tiny-direct'; tiny.write_bytes(b'tiny direct bytes')
    while signal.sigtimedwait({signal.SIGIO}, 0) is not None:
        pass
    with tiny.open('r+b') as held:
        fcntl.fcntl(held, fcntl.F_SETLEASE, fcntl.F_WRLCK)
        lease_active = True
        worker = subprocess.Popen([str(CORE),"--core", 'batch-task', 'copy', str(dest), str(first), str(tiny), str(tail)],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  text=True, start_new_session=True)
        received=[]; lines=queue.Queue()
        def drain():
            for line in worker.stdout:
                value=line.rstrip('\n');received.append(value);lines.put(value)
            lines.put(None)
        reader=threading.Thread(target=drain,daemon=True);reader.start()
        def await_line(exact):
            deadline=time.monotonic()+10
            while True:
                rem=deadline-time.monotonic();assert rem>0,received
                value=lines.get(timeout=rem);assert value is not None,received
                if value==exact:return
        try:
            assert signal.sigtimedwait({signal.SIGIO},10), 'tiny direct cp did not block on owned file'
            await_line('1 3');await_line('task-scope item-boundary');await_line('task-phase copy-known')
            assert received.count('task-scope current-copy')==1
            assert (dest/first.name/'item').read_bytes()==b'earlier staged bytes'
            worker.stdin.write('cancel 1\n');worker.stdin.flush();await_line('task-command cancel 1')
            assert 'task-state cancelled 1' not in received,received
            fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_UNLCK);lease_active=False
            assert worker.wait(timeout=10)==0,worker.stderr.read()
            reader.join(timeout=3);assert not reader.is_alive()
            assert '2 3' in received and '3 3' not in received
            assert received.count('task-scope item-boundary')==2
            assert received.index('2 3')<received.index('task-state cancelled 1')
            assert 'task-scope final-item' not in received and received.count('task-scope current-copy')==1
            assert records(received,'changed ')==[dict(path=str(dest/first.name),recursive=True),dict(path=str(dest/tiny.name),recursive=True)]
            assert [x['from'] for x in records(received,'undo-copy ')]==[str(dest/tiny.name)]
            assert (dest/first.name/'item').read_bytes()==b'earlier staged bytes'
            assert (dest/tiny.name).read_bytes()==b'tiny direct bytes' and not (dest/tail.name).exists()
            assert not list(dest.glob('.myfm-copy-*'))
            print('MULTI_CONTROLLED_COPY late-cancel-direct-boundary PASS',flush=True)
        finally:
            if lease_active:fcntl.fcntl(held,fcntl.F_SETLEASE,fcntl.F_UNLCK)
            if worker.poll() is None:
                worker.stdin.close()
                try:worker.wait(timeout=8)
                except subprocess.TimeoutExpired:
                    if worker.poll() is None and os.getpgid(worker.pid)==worker.pid:os.killpg(worker.pid,signal.SIGKILL)
                    worker.wait(timeout=5)
            if not worker.stdin.closed:worker.stdin.close()
            reader.join(timeout=3)


with tempfile.TemporaryDirectory(prefix='multi-copy-progress-', dir=ROOT) as tmp:
    root = pathlib.Path(tmp)
    head = root / 'head'; head.write_bytes(b'first small bytes')
    first = root / 'earlier-tree'; first.mkdir(); (first / 'item').write_bytes(b'earlier staged bytes')
    tail = root / 'later'; tail.write_bytes(b'later exact')
    large = root / 'large-directory'; large.mkdir()
    # The existing shared 8192-entry limit is exceeded once, not repeatedly.
    for i in range(8200):
        (large / f'entry-{i:05d}').touch()
    payload = large / 'actual'; payload.write_bytes(b'actual directory copy bytes')
    os.link(payload, large / 'hardlink'); (large / 'symlink').symlink_to('actual')
    for mode in ('resume', 'cancel', 'failed-then-cancel'):
        exercise(root, large, payload, head, first, tail, mode, True)
    known = root / 'known-directory'; known.mkdir()
    payload = known / 'actual'; payload.write_bytes(b'known exact bytes')
    exercise(root, known, payload, head, first, tail, 'cancel', False)
    late_cancel_at_direct_boundary(root, first, tail)
print('CONTROLLED_MULTI_COPY_PASS exact per-item scopes, prior committed items, real pause/resume/cancel, failure and known/unknown progress', flush=True)
