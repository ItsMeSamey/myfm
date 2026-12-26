"""Actual cooperating abstract AF_UNIX handshake subprocess fixture.

Pass a prebuilt tests/mtp_drag_capability.cpp executable. No compilation,
device enumeration, filesystem socket, user state, or media is touched.
The test drives synthetic native Copy/Ignore receipts; integration with
the real Qt DnD event owners is a separate requirement.
"""
import os
import pathlib
import selectors
import subprocess
import sys
import time

binary = pathlib.Path(sys.argv[1]).resolve(strict=True)
assert len(sys.argv) == 2
subprocess.run([binary, "--pure"], check=True, timeout=4)


class Child:
    def __init__(self, *args):
        self.proc = subprocess.Popen([binary, *args], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.buffer = bytearray()
        self.select = selectors.DefaultSelector()
        self.select.register(self.proc.stdout, selectors.EVENT_READ)

    def line(self, seconds=6):
        deadline = time.monotonic() + seconds
        while True:
            if b"\n" in self.buffer:
                a, _, b = self.buffer.partition(b"\n")
                self.buffer = bytearray(b)
                return bytes(a)
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not self.select.select(remaining):
                return None
            b = os.read(self.proc.stdout.fileno(), 4096)
            if not b:
                return None
            self.buffer.extend(b)
            assert len(self.buffer) <= 32768

    def send(self, command):
        data = command + b"\n"
        assert self.proc.stdin.write(data) == len(data), "short fixture command"

    def finish(self):
        rc = self.proc.wait(timeout=7)
        assert rc == 0, (rc, self.proc.stderr.read())

    def close(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=2)
        self.select.close()
        # A rejected peer can terminate between poll() and a command. Only
        # that expected owned stdin EPIPE is harmless; don't mask receipt
        # assertions or leave the other child alive during cleanup.
        try:
            self.proc.stdin.close()
        except BrokenPipeError:
            pass
        self.proc.stdout.close()
        self.proc.stderr.close()


def exchange(mode, action, early=False):
    src = Child("--source")
    target = None
    try:
        offer_line = src.line()
        assert offer_line and offer_line.startswith(b"OFFER "), offer_line
        offer = offer_line.split(b" ", 1)[1]
        if early:
            src.send(action)
            assert src.line(.15) is None, "native Copy alone admitted no recipient"
        target = Child("--target", offer, mode)
        start = target.line()
        if mode == "badsource":
            assert start == b"TARGET_REJECTED MTP source identity changed", start
        else:
            assert start == b"CONNECTED", start
        if mode in ("valid", "disconnect") and not early:
            assert src.line() == b"STAGED", "source never staged the exact request"
            assert src.line(.2) is None, "recipient request alone started transfer"
        if mode in ("valid", "ignore"):
            if not early:
                src.send(action)
        elif mode == "disconnect":
            target.send(b"DISCONNECT")
        elif mode == "badsource":
            # Kernel peer PID mismatch at receiver; source can only time out
            # or observe that disconnected, never admit any request.
            if src.proc.poll() is None:
                try:
                    src.send(action)
                except BrokenPipeError:
                    pass
        else:
            # Wrong nonce or disconnect, before native Copy: pure rejection.
            pass
        outcome = src.line()
        if outcome == b"STAGED":
            outcome = src.line()
        if mode == "valid":
            assert outcome == b"ADMITTED " + str(target.proc.pid).encode(), outcome
            assert target.line() == b"DONE"
        elif mode in ("silent", "partial"):
            assert outcome == b"REJECTED MTP drag handshake expired", outcome
            assert target.line() == b"DISCONNECTED", "expired peer was not disconnected"
        elif mode == "disconnect":
            assert outcome in (b"REJECTED MTP drag receiver disconnected",
                               b"REJECTED MTP drag receiver failed"), outcome
        elif mode == "ignore":
            assert outcome == b"REJECTED Native MTP drag did not finish as Copy", outcome
        elif mode == "badnonce":
            assert outcome == b"REJECTED MTP drag capability refused", outcome
        else:
            assert outcome and outcome.startswith(b"REJECTED"), outcome
        src.finish()
        target.finish()
        print("MTP_HANDSHAKE_CASE", mode, "copy-first" if early else "request-first",
              outcome.decode("ascii", errors="replace"), flush=True)
    finally:
        try:
            if target:
                target.close()
        finally:
            src.close()


exchange("valid", b"COPY")
exchange("valid", b"COPY", early=True)
exchange("ignore", b"IGNORE")
exchange("badnonce", b"COPY")
exchange("disconnect", b"COPY")
exchange("badsource", b"COPY")
exchange("silent", b"COPY")
exchange("partial", b"COPY")
print("MTP_DRAG_ABSTRACT_HANDSHAKE_PASS request-before-copy copy-before-request ignore wrong-nonce staged-disconnect peer-pid silent-expiry partial-expiry")


def task_exchange(mode, expected_source, expected_target):
    src = Child("--task-source", mode)
    target = None
    try:
        line = src.line()
        assert line and line.startswith(b"OFFER "), line
        target = Child("--task-target", line.split(b" ", 1)[1], mode)
        for wanted in expected_target:
            observed = target.line()
            assert observed == wanted, (mode, wanted, observed)
            if mode == "source-retire" and observed == b"TASK_PROGRESS 1":
                src.send(b"RETIRE")
        if expected_source:
            observed = src.line()
            assert observed == expected_source, (mode, observed)
        src.finish()
        target.finish()
        print("MTP_TASK_CASE", mode, "PASS", flush=True)
    finally:
        try:
            if target:
                target.close()
        finally:
            src.close()


task_exchange("success", b"TASK_SOURCE_COMPLETED 2", [
    b"TASK_ACCEPTED", b"TASK_PROGRESS 1", b"TASK_PROGRESS 2", b"TASK_FINISHED_SUCCESS 2"])
task_exchange("cancel", b"TASK_SOURCE_CANCELLED 1", [
    b"TASK_ACCEPTED", b"TASK_PROGRESS 1", b"TASK_FINISHED_CANCELLED 1"])
task_exchange("refuse", b"TASK_SOURCE_REFUSED 0", [b"TASK_FINISHED_REFUSED 0"])
task_exchange("lost", b"TASK_SOURCE_COMPLETED_AFTER_LOSS 2", [
    b"TASK_ACCEPTED", b"TASK_PROGRESS 1",
    b"TASK_LOST 1 MTP copy result unavailable; verify destination before retrying"])
task_exchange("error-cap", b"TASK_SOURCE_REFUSED 0", [b"TASK_FINISHED_REFUSED 0"])
for mode in ("reenter-loss", "source-retire", "target-retire"):
    task_exchange(mode, b"TASK_SOURCE_COMPLETED_AFTER_LOSS 2", [
        b"TASK_ACCEPTED", b"TASK_PROGRESS 1",
        b"TASK_LOST 1 MTP copy result unavailable; verify destination before retrying"])
task_exchange("badcancel", b"TASK_SOURCE_COMPLETED_AFTER_LOSS 2", [
    b"TASK_ACCEPTED", b"TASK_PROGRESS 1",
    b"TASK_LOST 1 MTP copy result unavailable; verify destination before retrying"])

def bad_receipt():
    src = Child("--task-source", "badreceipt")
    target = None
    try:
        line = src.line()
        assert line and line.startswith(b"OFFER "), line
        target = Child("--task-target", line.split(b" ", 1)[1], "badreceipt")
        observed = target.line()
        # The source can coalesce the invalid frame with Accepted, or
        # Accepted may have been processed in a separate event.
        if observed == b"TASK_ACCEPTED":
            observed = target.line()
        assert observed == b"TASK_LOST 0 Invalid MTP copy receipt; verify destination before retrying", observed
        src.finish()
        target.finish()
        print("MTP_TASK_CASE badreceipt PASS", flush=True)
    finally:
        try:
            if target:
                target.close()
        finally:
            src.close()


bad_receipt()
task_exchange("noack", None, [
    b"TASK_LOST 0 MTP source did not acknowledge the drop; verify destination before retrying"])
print("MTP_DRAG_TASK_CHANNEL_PASS exact progress cancellation refusal source continues after receiver loss malformed cancel/receipt reentrant loss destroyed owners escaped error admission expiry", flush=True)
