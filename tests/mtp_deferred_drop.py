#!/usr/bin/env python3
"""Real separate-process AF_UNIX transport qualification; no device or user state."""
import os, select, subprocess, sys, time

class Peer:
    def __init__(self,*args):
        self.p=subprocess.Popen([sys.argv[1],*args],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,bufsize=0)
        self.buffer=b""
    def line(self,timeout=6):
        end=time.monotonic()+timeout
        while b"\n" not in self.buffer:
            left=end-time.monotonic()
            if left<=0 or not select.select([self.p.stdout],[],[],left)[0]:
                raise AssertionError("Timed out waiting peer; buffered="+repr(self.buffer))
            data=os.read(self.p.stdout.fileno(),4096)
            if not data:raise AssertionError("Unexpected peer EOF; error="+repr(self.p.stderr.read()))
            self.buffer+=data
        row,self.buffer=self.buffer.split(b"\n",1)
        return row
    def quiet(self,seconds):
        assert b"\n" not in self.buffer and not select.select([self.p.stdout],[],[],seconds)[0],self.buffer
    def write(self,raw):
        self.p.stdin.write(raw);self.p.stdin.flush()
    def stop(self):
        if self.p.poll() is None:self.p.kill()
        self.p.wait(timeout=5)
    def done(self):
        assert self.p.wait(timeout=6)==0,self.p.stderr.read()

def case(mode,action=b"COPY\n",delay=0):
    source=Peer("--source")
    target=None
    try:
        offer=source.line();assert offer.startswith(b"OFFER ")
        if mode=="no-reserve":
            source.write(action);assert source.line().startswith(b"REJECTED ");source.done();return
        target=Peer("--target",offer.split()[1].decode(),mode)
        if mode.startswith("bad-"):
            assert target.line()==b"RESERVATION_FAILED";target.done()
            assert source.line().startswith(b"REJECTED ");source.done();return
        assert source.line()==b"RESERVED";assert target.line()==b"HELD"
        if mode in ("cancel","eof"):
            assert source.line().startswith(b"REJECTED ");source.done();target.done();return
        source.write(action)
        if action==b"IGNORE\n":
            assert source.line().startswith(b"REJECTED ")
            assert target.line()==b"REVOKED";source.done();target.done();return
        source.quiet(delay or .15);target.quiet(.1)
        target.write(b"COPY\n")
        assert source.line()==b"ADMITTED";assert target.line()==b"DONE"
        source.done();target.done()
    finally:
        source.stop()
        if target:target.stop()

case("copy",delay=4.2) # actual longer than initial handshake timeout
case("cancel");case("eof");case("wait",b"IGNORE\n");case("no-reserve");case("bad-nonce");case("bad-source")
print("DEFERRED_CROSS_PROCESS_PASS actual distinct PID reserve/decision, retained hold, reject/EOF, native Ignore, no late reservation, bad source/nonce")
