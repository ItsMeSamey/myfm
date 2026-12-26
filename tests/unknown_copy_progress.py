#!/usr/bin/env python3
"""Actual large directory cp and exact unknown-total task protocol; private fixtures only."""
import errno, os, pathlib, queue, signal, subprocess, sys, tempfile, threading, time

CORE=pathlib.Path(sys.argv[1]).resolve()
ROOT=pathlib.Path(__file__).resolve().parents[1]/".tmp"
ROOT.mkdir(exist_ok=True)

def wait_for(pred,seconds=10):
    deadline=time.monotonic()+seconds
    while not pred():
        if time.monotonic()>=deadline:raise AssertionError("fixture timeout")
        time.sleep(.01)

with tempfile.TemporaryDirectory(prefix="unknown-copy-progress-",dir=ROOT) as tmp:
    root=pathlib.Path(tmp);src=root/"large-directory";src.mkdir()
    # Exceed the production shared 8192-entry progress budget without
    # making a huge data fixture. Only private test metadata is created.
    for i in range(8200):(src/f"entry-{i:05d}").touch()
    data=b"actual directory copy bytes"
    (src/"actual").write_bytes(data)
    os.link(src/"actual",src/"hardlink")
    (src/"symlink").symlink_to("actual")
    tail=root/"later";tail.write_bytes(b"later exact")
    bins=root/"bin";bins.mkdir()
    cp=bins/"cp"
    cp.write_text("""#!/bin/sh
for arg do if [ "$arg" = "$TASK_SOURCE" ]; then
  : > "$TASK_READY"
  read line < "$TASK_GATE"
  break
fi; done
exec /usr/bin/cp "$@"
""")
    cp.chmod(0o700)

    def run(cancel):
        dest=root/("cancel" if cancel else "pause");dest.mkdir()
        ready=dest/"held";gate=dest/"gate";os.mkfifo(gate)
        env=dict(os.environ,PATH=f"{bins}:/usr/bin",TASK_SOURCE=str(src),TASK_READY=str(ready),TASK_GATE=str(gate))
        worker=subprocess.Popen([str(CORE),"batch-task","copy",str(dest),str(src),str(tail)],
          stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,env=env,start_new_session=True)
        received=[];lines=queue.Queue()
        def drain():
            for line in worker.stdout:
                line=line.rstrip("\n");received.append(line);lines.put(line)
        reader=threading.Thread(target=drain,daemon=True);reader.start()
        def await_line(pred):
            deadline=time.monotonic()+12
            while True:
                value=lines.get(timeout=max(.01,deadline-time.monotonic()))
                if pred(value):return value
        def command(text):
            worker.stdin.write(text+"\n");worker.stdin.flush()
        def release():
            def open_gate():
                try:return os.open(gate,os.O_WRONLY|os.O_NONBLOCK)
                except OSError as e:
                    if e.errno==errno.ENXIO:return None
                    raise
            fd=None
            def admit():
                nonlocal fd
                fd=open_gate();return fd is not None
            wait_for(admit)
            try:assert os.write(fd,b"continue\n")==9
            finally:os.close(fd)
        try:
            wait_for(ready.exists)
            assert await_line(lambda v:v=="task-phase preparing")
            assert await_line(lambda v:v=="task-phase copy-unknown")
            # The held direct child is a real owned process, later execs
            # genuine coreutils cp. Kernel counters are not file bytes.
            wire=await_line(lambda v:v.startswith("task-io "))
            fields=wire.split();assert len(fields)==3 and all(v.isdecimal() for v in fields[1:]),wire
            control="cancel" if cancel else "pause"
            command(control+" 1")
            await_line(lambda v:v=="task-command "+control+" 1")
            # Directory interruption remains deliberately a safe item
            # boundary in this progress-only release. No false pause ACK.
            assert not any(v.startswith("task-state ") for v in received)
            release()
            await_line(lambda v:v=="1 2")
            await_line(lambda v:v=="task-state "+("cancelled" if cancel else "paused")+" 1")
            result=dest/src.name
            assert len(list(result.iterdir()))==8203 and all((result/f"entry-{i:05d}").stat().st_size==0 for i in (0,8199))
            assert (result/"actual").read_bytes()==data and (result/"hardlink").stat().st_ino==(result/"actual").stat().st_ino
            assert (result/"symlink").is_symlink() and (result/"symlink").readlink()==pathlib.Path("actual")
            assert (src/"actual").read_bytes()==data and not (dest/tail.name).exists()
            if not cancel:
                command("resume 2")
                await_line(lambda v:v=="task-state running 2")
                await_line(lambda v:v=="2 2")
            assert worker.wait(timeout=12)==0,worker.stderr.read()
            reader.join(timeout=2);assert not reader.is_alive()
            assert (dest/tail.name).exists()!=cancel
            if not cancel:assert (dest/tail.name).read_bytes()==tail.read_bytes()
            assert not any(v.startswith("bytes ") for v in received),received
            assert "task-phase finalizing" in received
        finally:
            if worker.poll() is None:
                os.killpg(worker.pid,signal.SIGKILL);worker.wait(timeout=5)
            reader.join(timeout=2)
    run(False)
    run(True)
print("UNKNOWN_DIRECTORY_PROGRESS_PASS actual >8192 entries, unknown totals/process I/O, boundary pause/resume/cancel and exact copy")
