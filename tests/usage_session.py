"""Exercise the persistent worker through its actual JSONL process boundary."""
import json, os, pathlib, queue, subprocess, tempfile, threading, time

root = pathlib.Path(__file__).resolve().parents[1]
binary = pathlib.Path(os.environ.get("MYFM_CORE", root / "target/qa/myfm"))
(root / ".tmp").mkdir(exist_ok=True)

class Session:
    def __init__(self):
        self.p = subprocess.Popen([binary,"--core", "usage-session"], stdin=subprocess.PIPE,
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


# Keep two overlapping real subscriptions warm in ONE persistent usage
# worker, then send exactly the recursive receipt emitted by the actual
# controlled deletion worker. Never force a new subscribe or refresh;
# both original views must settle to real survivors while the task fails.
with tempfile.TemporaryDirectory(dir=root / ".tmp", prefix="usage-partial-delete-") as directory:
    parent = pathlib.Path(directory) / "parent"
    partial = parent / "partial"
    partial.mkdir(parents=True)
    (partial / "one").mkdir()
    (partial / "two").mkdir()
    # Actual native enumeration order, never assume alphabetical order.
    order = list(partial.iterdir())
    assert len(order) == 2
    removed, blocked = order
    vanished = removed / "vanished.bin"
    survivor = blocked / "survivor.bin"
    vanished.write_bytes(b"x" * 8192)
    survivor.write_bytes(b"retained exact contents")
    blocked.chmod(0o500)
    assert list(partial.iterdir()) == order

    def identity(path):
        m = path.lstat()
        return f"{m.st_dev}:{m.st_ino}:{m.st_ctime_ns//1_000_000_000}:{m.st_ctime_ns%1_000_000_000}:{m.st_size}:{m.st_mode}"

    def totals(paths):
        stats = [path.lstat() for path in paths]
        return sum(m.st_size for m in stats), sum(m.st_blocks * 512 for m in stats), len(stats)

    def row_totals(row):
        return row["apparent"], row["allocated"], row["items"]

    s = Session()
    try:
        s.subscribe(1, parent, 1)
        s.subscribe(2, partial, 2)
        s.wait(lambda: s.states.get(1) == "complete" and s.states.get(2) == "complete")
        assert set(s.named(1)) == {"partial"}
        assert set(s.named(2)) == {removed.name, blocked.name}
        prior = totals([partial, removed, vanished, blocked, survivor])
        assert row_totals(s.named(1)["partial"]) == prior
        assert row_totals(s.named(2)[removed.name]) == totals([removed, vanished])
        assert row_totals(s.named(2)[blocked.name]) == totals([blocked, survivor])
        requests = dict(s.requests)

        worker = subprocess.Popen([binary, "--core", "mutation-batch-task"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            receipt = dict(op="delete", paths=[str(partial)], identities=[identity(partial)])
            worker.stdin.write(json.dumps(receipt, separators=(",", ":")) + "\n")
            worker.stdin.flush()  # retain original owner pipe through terminal
            code = worker.wait(timeout=20)
            lines = worker.stdout.read().splitlines()
            error = worker.stderr.read()
        finally:
            if worker.poll() is None:
                worker.kill()
                worker.wait()
            worker.stdin.close()
            worker.stdout.close()
            worker.stderr.close()
        assert code != 0 and "os error 13" in error and survivor.name in error, error
        counts = [tuple(map(int, line.split()[1:])) for line in lines if line.startswith("delete-progress ")]
        assert counts and counts[-1] == (5, 2, 1), counts
        assert not removed.exists() and not vanished.exists()
        assert partial.is_dir() and blocked.is_dir() and survivor.read_bytes() == b"retained exact contents"
        changes = [json.loads(line[8:]) for line in lines if line.startswith("changed ")]
        assert changes == [{"path": str(partial), "recursive": True}], changes
        # The production Qt readProgress handler forwards this exact
        # recursive changed receipt to UsageSession::invalidate. Exercise
        # the real worker JSONL route without a new GUI QA hook or Qt build.
        for change in changes:
            s.send(op="invalidate", **change)
        expected = totals([partial, blocked, survivor])
        survivor_totals = totals([blocked, survivor])
        s.wait(lambda: s.states.get(1) == "complete" and s.states.get(2) == "complete"
               and set(s.named(1)) == {"partial"} and set(s.named(2)) == {blocked.name}
               and row_totals(s.named(1)["partial"]) == expected
               and row_totals(s.named(2)[blocked.name]) == survivor_totals)
        assert s.requests == requests  # no resubscribe or forced scan
        assert s.named(1)["partial"]["items"] == s.named(2)[blocked.name]["items"] + 1
        assert s.named(1)["partial"]["errors"] == s.named(2)[blocked.name]["errors"] == 0
        assert prior[2] - expected[2] == 2
        print("WARM_PARENT_CHILD_PARTIAL_DELETE_EXACT_SURVIVORS_PASS",
              "before", prior, "after", expected, "task_counts", counts[-1], flush=True)
    finally:
        s.close()
        blocked.chmod(0o700)
