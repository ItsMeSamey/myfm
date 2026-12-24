"""Exercise the persistent worker through its actual JSONL process boundary."""
import json, os, pathlib, queue, subprocess, tempfile, threading, time

root = pathlib.Path(__file__).resolve().parents[1]
binary = pathlib.Path(os.environ.get("MYFM_CORE", root / "target/release/myfm-core"))
(root / ".tmp").mkdir(exist_ok=True)

class Session:
    def __init__(self):
        self.p = subprocess.Popen([binary, "usage-session"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.q = queue.Queue()
        self.rows, self.states, self.epochs, self.requests = {}, {}, {}, {}
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            self.q.put(json.loads(line))
        self.q.put(None)

    def send(self, **command):
        if command["op"] == "subscribe":
            self.requests[command["id"]] = command["request"]
            self.states.pop(command["id"], None)
        self.p.stdin.write(json.dumps(command) + "\n")
        self.p.stdin.flush()

    def subscribe(self, view, path, request, cross=False):
        self.send(op="subscribe", version=1, id=view, request=request, path=str(path), cross_mounts=cross)

    def read(self, timeout=8):
        event = self.q.get(timeout=timeout)
        assert event is not None, f"usage-session exited: {self.p.stderr.read()}"
        view, req, epoch = event["id"], event["request"], event["epoch"]
        # A prior navigation may already have queued output.
        if self.requests.get(view) != req:
            return event
        kind = event["type"]
        if kind == "begin":
            assert event["version"] == 1
            self.epochs[view] = epoch
            self.rows[view] = {}
        else:
            assert self.epochs.get(view) == epoch, event
            if kind == "rows":
                assert event["version"]==1 and 1 <= len(event["rows"]) <= 256
                for row in event["rows"]:
                    assert len(row) in (10,11)
                    record=dict(zip(("node","name","dir","allocated","apparent","items","errors","done","safe","excluded","name_hex"),row))
                    self.rows[view][record["node"]]=record
            elif kind == "remove":
                self.rows[view].pop(event["node"], None)
            elif kind == "state":
                self.states[view] = event["status"]
        return event

    def wait(self, predicate, timeout=12):
        until = time.monotonic() + timeout
        while not predicate():
            self.read(max(0.01, until - time.monotonic()))
            assert time.monotonic() < until, self.states

    def named(self, view):
        return {r["name"]: r for r in self.rows[view].values()}

    def counters(self):
        p = self.p.pid
        stat = pathlib.Path(f"/proc/{p}/stat").read_text().rsplit(")", 1)[1].split()
        ticks = int(stat[11]) + int(stat[12])
        voluntary = 0
        for t in pathlib.Path(f"/proc/{p}/task").glob("*/status"):
            for line in t.read_text().splitlines():
                if line.startswith("voluntary_ctxt_switches:"):
                    voluntary += int(line.split()[1])
        io = dict(line.split(": ", 1) for line in pathlib.Path(f"/proc/{p}/io").read_text().splitlines())
        return ticks, voluntary, int(io["write_bytes"])

    def close(self):
        self.p.stdin.close()
        try:
            assert self.p.wait(timeout=3) == 0, self.p.stderr.read()
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            raise

with tempfile.TemporaryDirectory(dir=root / ".tmp") as directory:
    p = pathlib.Path(directory)
    a, b = p / "a", p / "b"
    a.mkdir(); b.mkdir()
    for i in range(750):
        (a / f"file-{i:04}").write_bytes(b"x")
    shared = a / "shared"
    shared.write_bytes(b"y" * 8192)
    os.link(shared, b / "link")
    (b / "sym").symlink_to(shared)
    raw = os.fsencode(b) + b"/raw-\xff"
    with open(raw, "wb") as fp:
        fp.write(b"raw")
    s = Session()
    try:
        s.send(op="subscribe",version=99,id=9,request=9,path=str(a))
        s.wait(lambda:s.states.get(9)=="error")
        assert not s.rows[9]
        s.subscribe(1, a, 1)
        s.subscribe(2, p, 2)
        s.subscribe(3, b, 3, True)
        s.wait(lambda: all(s.states.get(i) == "complete" for i in (1, 2, 3)))
        assert len(s.named(1)) == 751
        assert len(s.named(2)) == 2
        expected = sum(x.lstat().st_blocks * 512 for x in [a, b, shared, b / "sym"])
        expected += sum((a / f"file-{i:04}").lstat().st_blocks * 512 for i in range(750))
        expected += os.lstat(raw).st_blocks * 512
        assert sum(r["allocated"] for r in s.named(2).values()) == expected
        assert s.named(3)["link"]["allocated"] == shared.stat().st_blocks * 512
        raw_row = next(r for r in s.rows[3].values() if not r["safe"])
        assert raw_row["name_hex"] == "7261772dff"

        # External membership changes must not leave a newly opened view
        # falsely complete with the old rows. Existing overlapping views
        # share the same corrected listing, without a new recursive scan.
        external = a / "external-created"
        external.write_bytes(b"external")
        s.subscribe(4, a, 1)
        s.wait(lambda:s.states.get(4)=="complete" and
               "external-created" in s.named(4) and "external-created" in s.named(1))
        renamed = a / "external-renamed"
        external.rename(renamed)
        s.subscribe(4, a, 2)
        s.wait(lambda:s.states.get(4)=="complete" and
               "external-renamed" in s.named(4) and "external-renamed" in s.named(1) and
               "external-created" not in s.named(4) and "external-created" not in s.named(1))
        renamed.unlink()
        s.subscribe(4, a, 3)
        s.wait(lambda:s.states.get(4)=="complete" and
               "external-renamed" not in s.named(4) and "external-renamed" not in s.named(1))
        s.send(op="unsubscribe",id=4,request=3)
        s.wait(lambda:s.states.get(1)=="complete" and s.states.get(2)=="complete")

        # Pause/stop one subscriber while the same backing data remains usable.
        s.send(op="pause", id=1, request=1)
        s.wait(lambda: s.states.get(1) == "paused")
        assert s.states[2] == "complete"
        s.send(op="stop", id=1, request=1)
        s.wait(lambda: s.states.get(1) == "stopped")
        s.send(op="resume", id=1, request=1)
        s.wait(lambda: s.states.get(1) == "complete")
        assert len(s.named(1)) == 751

        # Exact target mutation updates both overlapping views and doesn't
        # turn the surviving hardlink into a zero-byte independent view.
        shared.unlink()
        s.send(op="invalidate", path=str(shared), recursive=True)
        s.wait(lambda: "shared" not in s.named(1) and s.named(2)["a"]["items"] == 751)
        assert s.named(3)["link"]["allocated"] == (b / "link").stat().st_blocks * 512
        updated_expected = sum(x.lstat().st_blocks * 512 for x in [a,b,b/"link",b/"sym"])
        updated_expected += sum((a / f"file-{i:04}").lstat().st_blocks*512 for i in range(750))
        updated_expected += os.lstat(raw).st_blocks*512
        s.wait(lambda: sum(r["allocated"] for r in s.named(2).values()) == updated_expected)
        assert sum(r["allocated"] for r in s.named(2).values()) == updated_expected

        # Rapid path changes must never let the obsolete request win.
        s.subscribe(1, a, 4)
        s.subscribe(1, b, 5)
        s.wait(lambda: s.states.get(1) == "complete")
        assert "link" in s.named(1) and "file-0000" not in s.named(1)

        # Refresh regular file content without a directory membership change.
        # Pause racing root resolution or a cursor, then resume; refresh intent
        # must be honored regardless of the worker's event ordering.
        refreshed = p / "refresh-area"
        (refreshed / "nested").mkdir(parents=True)
        payload = refreshed / "nested" / "payload"
        payload.write_bytes(b"a")
        s.subscribe(5, refreshed, 1)
        s.wait(lambda:s.states.get(5)=="complete")
        prior = s.named(5)["nested"]["apparent"]
        payload.write_bytes(b"z" * 8192)
        s.send(op="subscribe",version=1,id=5,request=2,path=str(refreshed),force=True)
        s.send(op="pause",id=5,request=2)
        s.wait(lambda:s.states.get(5)=="paused")
        s.send(op="resume",id=5,request=2)
        s.wait(lambda:s.states.get(5)=="complete")
        assert s.named(5)["nested"]["apparent"] == prior + 8191

        # Let the last stdout burst settle; the persistent worker must park
        # without a polling timer and never write a cache file to disk.
        time.sleep(0.25)
        before = s.counters()
        time.sleep(0.5)
        after = s.counters()
        assert before == after, (before, after)
        assert after[2] == 0, after
    finally:
        s.close()
print("Shared usage worker: overlapping tabs, hardlinks, pause/stop/resume, exact invalidation, stale requests, raw names and zero idle wakes PASS")
