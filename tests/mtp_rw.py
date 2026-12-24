"""Actual persistent Rust worker + in-memory libmtp ABI fixture.

No physical device is enumerated or opened: the preloaded fixture intercepts
both discovery and open, records every native mutation, and deliberately
allows duplicate names so admission/no-overwrite is tested in real MyFM code.
"""
import json, os, pathlib, select, struct, subprocess, tempfile, time

ROOT = pathlib.Path(__file__).resolve().parents[1]
CORE = pathlib.Path(os.environ.get("MYFM_CORE", ROOT / "target/release/myfm-core")).resolve()
ENDPOINT = "mtp:/99/2"
STORAGE = ENDPOINT + "/7"
OWNED = STORAGE + "/11"
OTHER = STORAGE + "/12"
RO = ENDPOINT + "/8"


def object_uri(handle, storage=STORAGE):
    return f"{storage}/{handle}"


def decode_rows(data):
    n, = struct.unpack_from("<I", data)
    assert len(data) >= 4 + 32 * n
    arena = data[4 + 32 * n:]
    rows = {}
    for i in range(n):
        size, mtime, off, length, flags, obj = struct.unpack_from("<QqIIII", data, 4 + 32 * i)
        assert off + length <= len(arena)
        name = arena[off:off+length].decode()
        assert name not in rows, ("ambiguous fixture listing", name)
        rows[name] = (size, flags, obj, mtime)
    return rows


class Worker:
    serial = 0

    def __init__(self, work, library, mode="normal", extra_env=None):
        Worker.serial += 1
        self.home = work / f"session-{Worker.serial}"
        self.home.mkdir(mode=0o700)
        self.log = self.home / "native.log"
        self.control = self.home / "external"
        self.id = 0
        self.buffer = bytearray()
        self.proc = subprocess.Popen(
            [CORE, "mtp-session", ENDPOINT], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=dict(os.environ, LD_PRELOAD=str(library),
                     MYFM_MTP_RW_LOG=str(self.log), MYFM_MTP_RW_CONTROL=str(self.control),
                     MYFM_MTP_RW_MODE=mode, **(extra_env or {})),
        )
        try:
            assert self.read() == (0, 0, b"")
        except Exception:
            self.close(failed=True)
            raise

    def __enter__(self):
        return self

    def __exit__(self, typ, value, traceback):
        self.close(failed=typ is not None)

    def exact(self, n, deadline):
        while len(self.buffer) < n:
            timeout = deadline - time.monotonic()
            assert timeout > 0, "MTP framed response deadline"
            fd = self.proc.stdout.fileno()
            ready, _, _ = select.select([fd], [], [], timeout)
            assert ready, "MTP worker stopped responding"
            chunk = os.read(fd, max(4096, n-len(self.buffer)))
            assert chunk, ("MTP response EOF", self.proc.poll())
            self.buffer.extend(chunk)
        data = bytes(self.buffer[:n])
        del self.buffer[:n]
        return data

    def read(self):
        deadline = time.monotonic() + 8
        ident, status, n = struct.unpack("<QII", self.exact(16, deadline))
        assert status <= 4 and n <= 64*1024*1024, (ident, status, n)
        return ident, status, self.exact(n, deadline)

    def send(self, op, uri, **fields):
        self.id += 1
        req = dict(id=self.id, op=op, uri=uri, **fields)
        self.proc.stdin.write((json.dumps(req, ensure_ascii=False) + "\n").encode())
        self.proc.stdin.flush()
        return self.id

    def terminal(self, ident, expected=0):
        progress = []
        while True:
            actual, status, payload = self.read()
            assert actual == ident, (ident, actual, status, payload)
            if status == 3:
                assert len(payload) == 16
                sent, total = struct.unpack("<QQ", payload)
                assert sent <= total
                if progress:
                    assert sent >= progress[-1][0]
                progress.append((sent, total))
                continue
            assert status == expected, (ident, status, expected, payload)
            if expected:
                assert payload, "failed MTP operation gave no error"
            return payload, progress

    def call(self, op, uri, status=0, **fields):
        return self.terminal(self.send(op, uri, **fields), status)[0]

    def visit(self):
        devices = decode_rows(self.call("scan", ENDPOINT))
        assert devices["Fixture writable"][2] == 7 and devices["Fixture read-only"][2] == 8
        assert devices["Fixture read-only"][1] & (128|4) == (128|4), devices
        folders = decode_rows(self.call("scan", STORAGE))
        assert folders["Owned"][2] == 11 and folders["Other"][2] == 12
        return self.owned()

    def owned(self):
        return decode_rows(self.call("scan", OWNED))

    def pin(self, handle, storage=STORAGE):
        token = self.call("pin", object_uri(handle, storage)).decode("ascii")
        assert token.isdecimal() and int(token) > 0, token
        return token

    def audit(self):
        return self.log.read_text().splitlines() if self.log.exists() else []

    def mutation_count(self):
        return sum(line.startswith(("put-attempt", "mkdir-attempt", "rename-attempt", "delete-attempt")) for line in self.audit())

    def reject_without_mutating(self, op, uri, **fields):
        before = self.mutation_count()
        self.call(op, uri, status=1, **fields)
        assert self.mutation_count() == before, (op, uri, self.audit())

    def stage(self, name):
        folder = self.home / (".myfm-mtp-" + name)
        folder.mkdir(mode=0o700)
        return folder / "payload.part"

    def close(self, failed=False):
        if self.proc.poll() is None:
            if failed:
                self.proc.kill()
            else:
                try:
                    self.proc.stdin.close()
                except BrokenPipeError:
                    pass
        try:
            code = self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill(); self.proc.wait()
            raise AssertionError("MTP fixture worker failed to stop")
        if not failed:
            assert code == 0, self.proc.stderr.read()
            log = self.audit()
            assert log.count("open") == 1 and log.count("close") == 1, log
        if not self.proc.stdin.closed:
            try: self.proc.stdin.close()
            except BrokenPipeError: pass
        self.proc.stdout.close()
        self.proc.stderr.close()


def normal(work, library):
    with Worker(work, library) as w:
        # No privileged operation can admit an unvisited object or folder.
        w.reject_without_mutating("mkdir", OWNED, path="not-admitted")
        w.reject_without_mutating("delete", object_uri(43))
        original = w.visit()
        assert original["Existing.bin"][2] == 43 and original["Nested"][2] == 14
        before = w.mutation_count()
        # Device permits duplicate names; collision must be blocked before
        # native mutation, including the case-insensitive Android boundary.
        collision = work / "existing.BIN"; collision.write_bytes(b"must stay local")
        w.reject_without_mutating("put", OWNED, path=str(collision))
        w.owned()
        w.reject_without_mutating("mkdir", OWNED, path="existing.bin")
        for name in ("", ".", "..", "a/b", "bad\0name"):
            w.owned(); w.reject_without_mutating("mkdir", OWNED, path=name)
        w.owned(); w.reject_without_mutating("rename", object_uri(43), path="OTHER.TXT")
        assert w.mutation_count() == before
        assert collision.read_bytes() == b"must stay local"
        w.owned(); w.call("mkdir", OWNED, path="Created-日本語")
        # A successful mutation invalidates the listing receipt, requiring a
        # new scan before next non-ticket mutation.
        upload = work / "upload.bin"; payload = bytes(range(256))*32; upload.write_bytes(payload)
        w.reject_without_mutating("put", OWNED, path=str(upload))
        rows = w.owned(); created = rows["Created-日本語"][2]
        assert rows["Created-日本語"][1] & 1
        w.call("put", OWNED, path=str(upload))
        rows = w.owned(); uploaded = rows["upload.bin"][2]
        assert rows["upload.bin"][0] == len(payload) and upload.read_bytes() == payload
        # Ticket remains bound to one device/session/object through navigation.
        ticket = w.pin(uploaded)
        w.call("scan", STORAGE); w.call("scan", OTHER)
        dest = w.home / "download.bin"; stage = w.stage("ticket")
        receipt = w.call("get", object_uri(uploaded), ticket=ticket, path=str(dest), stage=str(stage))
        assert dest.read_bytes() == payload and not stage.exists()
        local = dest.stat(); sec, ns = divmod(local.st_ctime_ns, 10**9)
        assert tuple(map(int, receipt.decode("ascii").split(":"))) == (local.st_dev, local.st_ino, sec, ns, local.st_size, local.st_mode), receipt
        w.reject_without_mutating("delete", object_uri(52), ticket=ticket)
        w.call("unpin", object_uri(uploaded), ticket=ticket)
        w.reject_without_mutating("delete", object_uri(uploaded), ticket=ticket)
        # Rename and permanent file/empty-folder delete are admitted only from
        # the current listing. Non-empty directory deletion is not recursive.
        w.owned(); w.call("rename", object_uri(43), path="renamed.bin")
        rows = w.owned(); assert rows["renamed.bin"][2] == 43 and "Existing.bin" not in rows
        w.reject_without_mutating("delete", object_uri(14))
        w.owned(); folder_ticket = w.pin(created)
        bad_dest = w.home / "must-not-download-directory"; stage = w.stage("dir-ticket")
        w.call("get", object_uri(created), ticket=folder_ticket, path=str(bad_dest), stage=str(stage), status=1)
        assert not bad_dest.exists() and not stage.exists()
        w.call("delete", object_uri(created), ticket=folder_ticket)
        rows = w.owned(); assert "Created-日本語" not in rows and rows["Nested"][2] == 14
        w.call("delete", object_uri(43)); rows = w.owned(); assert "renamed.bin" not in rows
        w.call("scan", STORAGE); w.call("scan", OTHER)
        assert decode_rows(w.call("scan", OTHER))["outside-keep.bin"][2] == 52
        # Storage capability rejection, not a native optimistic write.
        w.call("scan", ENDPOINT); ro = decode_rows(w.call("scan", RO))
        assert ro["Other storage keep"][2] == 60
        assert ro["Other storage keep"][1] & 4, ro
        w.reject_without_mutating("mkdir", RO, path="forbidden")
        w.call("scan", RO); w.reject_without_mutating("put", RO, path=str(upload))
        w.call("scan", RO); w.reject_without_mutating("rename", object_uri(60, RO), path="forbidden")
        w.call("scan", RO); w.reject_without_mutating("delete", object_uri(60, RO))
        assert upload.read_bytes() == payload
        assert not any(line.startswith(("delete-attempt 14", "delete-attempt 52", "delete-attempt 60")) for line in w.audit())
    print("MTP_RW_SESSION_ADMISSION_CASEFOLD_NO_OVERWRITE_MKDIR_RENAME_DELETE_READONLY_READBACK", flush=True)


def root_parent_contract(work, library):
    # Real libmtp 1.1.23 root contracts differ: Create_Folder takes
    # UINT32_MAX; Send_File_From_File_Descriptor takes zero. The native
    # fixture now rejects either API receiving the other's representation.
    local = work / "root-payload.bin"
    payload = b"synthetic root upload"
    local.write_bytes(payload)
    with Worker(work, library) as w:
        w.call("scan", ENDPOINT)
        before = decode_rows(w.call("scan", STORAGE))
        w.call("mkdir", STORAGE, path="Fixture root folder")
        rows = decode_rows(w.call("scan", STORAGE))
        assert rows["Fixture root folder"][1] & 1
        assert all(rows[name] == row for name, row in before.items())
        assert "mkdir-attempt 7 4294967295 Fixture root folder" in w.audit()
        w.call("put", STORAGE, path=str(local))
        rows = decode_rows(w.call("scan", STORAGE))
        assert rows[local.name][0] == len(payload) and not rows[local.name][1] & 1
        assert "put-attempt 7 0 root-payload.bin" in w.audit()
        uri = object_uri(rows[local.name][2])
        ticket = w.pin(rows[local.name][2])
        dst = w.home / "root-readback.bin"
        w.call("get", uri, ticket=ticket, path=str(dst), stage=str(w.stage("root")))
        assert dst.read_bytes() == payload == local.read_bytes()
    print("MTP_RW_ROOT_MKDIR_UINT32_MAX_UPLOAD_ZERO", flush=True)


def stale(work, library):
    for change in ("replace43", "move43"):
        with Worker(work, library) as w:
            w.visit(); ticket = w.pin(43)
            w.control.write_text(change + "\n")
            w.reject_without_mutating("delete", object_uri(43), ticket=ticket)
            assert f"external {change}" in w.audit()
            assert not any(line.startswith("delete-attempt 43") for line in w.audit())
    # A token without a pin in the current native session may never silently
    # fall back to a newly admitted object at a reused handle.
    with Worker(work, library) as w:
        w.visit(); old = w.pin(43)
    with Worker(work, library) as w:
        w.visit(); w.reject_without_mutating("delete", object_uri(43), ticket=old)
    print("MTP_RW_STALE_TICKET_REPLACEMENT_MOVED_HANDLE_AND_NEW_SESSION_REJECTED", flush=True)


def transfers(work, library):
    local = work / "progress.bin"; payload = bytes(range(256))*32; local.write_bytes(payload)
    with Worker(work, library, "progress-put") as w:
        w.visit(); ident = w.send("put", OWNED, path=str(local), progress=True)
        _, progress = w.terminal(ident)
        assert progress, "slow upload produced no optional progress frame"
        assert all(total == len(payload) for _, total in progress), progress
        assert len(progress) <= 8, progress
        rows = w.owned(); assert rows[local.name][0] == len(payload)
        assert local.read_bytes() == payload
    for mode in ("short-put", "late-collision-put", "metadata-after-put"):
        with Worker(work, library, mode) as w:
            w.visit(); w.call("put", OWNED, path=str(local), status=1)
            log = w.audit()
            assert sum(x.startswith("put-attempt") for x in log) == 1, log
            if mode == "late-collision-put":
                assert "delete-attempt 100" not in log, "independent late collision was deleted"
            if mode == "metadata-after-put":
                assert "put-metadata-failed" in log and "put-committed 100" in log
                assert not any(x.startswith("delete-attempt") for x in log), log
                assert w.owned()[local.name][0] == len(payload)
            assert local.read_bytes() == payload
    with Worker(work, library, "disconnect-put") as w:
        w.visit(); w.call("put", OWNED, path=str(local), status=2)
        assert w.proc.wait(timeout=5) == 0
        log = w.audit(); assert "put-disconnect" in log
        assert sum(x.startswith("put-attempt") for x in log) == 1 and not any(x.startswith("put-committed") for x in log)
        assert local.read_bytes() == payload
    with Worker(work, library, "cancel-put") as w:
        w.visit(); ident = w.send("put", OWNED, path=str(local), progress=True)
        deadline = time.monotonic() + 3
        while not any(x.startswith("put-attempt") for x in w.audit()) and time.monotonic() < deadline:
            time.sleep(.01)
        assert any(x.startswith("put-attempt") for x in w.audit())
        w.proc.terminate(); w.terminal(ident, 2)
        assert w.proc.wait(timeout=5) == 0
        assert "put-cancelled" in w.audit() and not any(x.startswith("put-committed") for x in w.audit())
        assert local.read_bytes() == payload
    print("MTP_RW_PROGRESS_SHORT_OR_AMBIGUOUS_UPLOAD_USB_LOSS_CANCEL_NO_RETRY_LOCAL_SOURCE_SAFE", flush=True)


def main():
    (ROOT / ".tmp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / ".tmp", prefix="mtp-rw-fixture-") as directory:
        work = pathlib.Path(directory)
        library = work / "device.so"
        subprocess.run(["cc", "-shared", "-fPIC", str(ROOT / "tests/fixtures/mtp_rw_mock.c"), "-o", str(library)], check=True)
        normal(work, library)
        root_parent_contract(work, library)
        stale(work, library)
        transfers(work, library)


if __name__ == "__main__":
    main()
