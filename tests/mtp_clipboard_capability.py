"""Actual abstract AF_UNIX synthetic reusable clipboard capability.

Pass prebuilt tests/mtp_clipboard_capability.cpp binary. No clipboard,
files, device, app or real destination is touched by either process.
"""
import json, os, pathlib, selectors, socket, subprocess, sys, time

assert len(sys.argv)==2
binary=pathlib.Path(sys.argv[1]).resolve(strict=True)
subprocess.run([binary,"--pure"],check=True,timeout=4)

class Child:
    def __init__(self,*args):
        self.p=subprocess.Popen([binary,*args],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,bufsize=0)
        self.selector=selectors.DefaultSelector();self.selector.register(self.p.stdout,selectors.EVENT_READ)
        self.buffer=bytearray();self.lines=[];self.closed=False
    def line(self,seconds=7):
        deadline=time.monotonic()+seconds
        while True:
            at=self.buffer.find(b"\n")
            if at>=0:
                line=bytes(self.buffer[:at]);del self.buffer[:at+1];self.lines.append(line);return line
            remaining=deadline-time.monotonic()
            assert remaining>0 and self.selector.select(remaining),("line timeout",self.lines,self.p.poll())
            chunk=os.read(self.p.stdout.fileno(),4096)
            assert chunk,("unexpected EOF",self.lines,self.p.poll())
            self.buffer.extend(chunk);assert len(self.buffer)<=131072
    def until(self,prefix,seconds=8):
        deadline=time.monotonic()+seconds
        for line in self.lines:
            if line.startswith(prefix):return line
        while time.monotonic()<deadline:
            line=self.line(max(.01,deadline-time.monotonic()))
            if line.startswith(prefix):return line
        raise AssertionError((prefix,self.lines))
    def send(self,cmd):
        raw=cmd+b"\n";assert os.write(self.p.stdin.fileno(),raw)==len(raw)
    def finish(self):
        assert self.p.wait(timeout=8)==0,(self.lines,self.p.stderr.read())
    def close(self):
        if self.closed:return
        self.closed=True
        if self.p.poll() is None:
            self.p.terminate()
            try:self.p.wait(timeout=3)
            except subprocess.TimeoutExpired:self.p.kill();self.p.wait()
        self.selector.close()
        for f in (self.p.stdin,self.p.stdout,self.p.stderr):
            try:f.close()
            except BrokenPipeError:pass

def source(mode="repeat"):
    s=Child("--source",mode)
    raw=s.line();assert raw.startswith(b"OFFER "),raw
    return s,raw[6:]

def target(offer,dest="/synthetic/target"):
    return Child("--target",offer,dest,"1:2")

def success(t):
    assert t.line()==b"TARGET_ACCEPTED"
    assert t.line()==b"TARGET_PROGRESS 1"
    assert t.line()==b"TARGET_PROGRESS 2"
    assert t.line()==b"TARGET_FINISHED 2"
    t.finish()

def rejected(t):
    assert t.line().startswith(b"TARGET_REJECTED ")
    t.finish()

def raw_peer(offer):
    address=json.loads(offer)["address"]
    conn=socket.socket(socket.AF_UNIX,socket.SOCK_STREAM)
    conn.settimeout(7);conn.connect("\0"+address)
    data=bytearray()
    while b"\n" not in data:
        part=conn.recv(128);assert part
        data.extend(part);assert len(data)<=65
    assert len(data)==65 and data[-1:]==b"\n" and all(c in b"0123456789abcdef" for c in data[:-1])
    return conn,bytes(data[:-1])

def request(offer,challenge,receiver):
    return subprocess.check_output([binary,"--request",offer,challenge,str(receiver),"/synthetic/raw"],timeout=3)

def eof(conn):
    try:assert conn.recv(1024)==b""
    except ConnectionResetError:pass

s,offer=source("inert")
try:
    t=target(offer)
    try:rejected(t)
    finally:t.close()
    s.send(b"ACTIVATE");assert s.until(b"ACTIVATED")==b"ACTIVATED"
    assert not any(line.startswith(b"ADMITTED ") for line in s.lines)
    t=target(offer,"/synthetic/after-activation")
    try:
        success(t);assert s.until(b"ADMITTED 1 ")==b"ADMITTED 1 /synthetic/after-activation"
        assert s.until(b"RELEASED 1")==b"RELEASED 1"
    finally:t.close()
    s.send(b"QUIT");s.finish()
    print("MTP_CLIPBOARD_CASE inert_listen_then_activate PASS",flush=True)
finally:s.close()

s,offer=source()
try:
    for lease,dest in ((1,"/synthetic/one"),(2,"/synthetic/two")):
        t=target(offer,dest)
        try:
            success(t);assert s.until(b"ADMITTED "+str(lease).encode()+b" ")==b"ADMITTED "+str(lease).encode()+b" "+dest.encode()
            assert s.until(b"RELEASED "+str(lease).encode())==b"RELEASED "+str(lease).encode()
        finally:t.close()
    print("MTP_CLIPBOARD_CASE repeated_copy PASS",flush=True)
    # Reject one canonical request with wrong peer PID; capture its
    # challenge, then replay it verbatim with correct PID on a *new*
    # connection whose freshly-issued challenge differs.
    conn,old=raw_peer(offer)
    with conn:
        conn.sendall(request(offer,old,os.getpid()+1));eof(conn)
    conn,fresh=raw_peer(offer)
    with conn:
        assert fresh!=old
        conn.sendall(request(offer,old,os.getpid()));eof(conn)
    print("MTP_CLIPBOARD_CASE peer_and_replay PASS",flush=True)
    for label,partial in (("silent_expiry",False),("partial_expiry",True)):
        conn,challenge=raw_peer(offer)
        with conn:
            if partial:conn.sendall(request(offer,challenge,os.getpid())[:10])
            eof(conn)
        print("MTP_CLIPBOARD_CASE "+label+" PASS",flush=True)
    # The offer was not poisoned by any rejected handshake.
    t=target(offer,"/synthetic/three")
    try:
        success(t);assert s.until(b"ADMITTED 3 ")==b"ADMITTED 3 /synthetic/three";s.until(b"RELEASED 3")
    finally:t.close()
    s.send(b"QUIT");s.finish()
finally:s.close()

s,offer=source("hold")
try:
    t=target(offer,"/synthetic/held")
    try:
        assert t.line()==b"TARGET_ACCEPTED";s.until(b"ADMITTED 1 ")
        busy=target(offer)
        try:rejected(busy)
        finally:busy.close()
        s.send(b"REVOKE");assert s.until(b"REVOKED")==b"REVOKED"
        stale=target(offer)
        try:rejected(stale)
        finally:stale.close()
        s.send(b"FINISH")
        assert [t.line(),t.line(),t.line()]==[b"TARGET_PROGRESS 1",b"TARGET_PROGRESS 2",b"TARGET_FINISHED 2"];t.finish()
        s.until(b"RELEASED 1")
        s.send(b"QUIT");s.finish()
        print("MTP_CLIPBOARD_CASE revoke_after_admission PASS",flush=True)
    finally:t.close()
finally:s.close()

s,offer=source()
try:
    conn,_=raw_peer(offer)
    with conn:
        s.send(b"REVOKE");s.until(b"REVOKED");eof(conn)
    stale=target(offer)
    try:rejected(stale)
    finally:stale.close()
    assert not any(line.startswith(b"ADMITTED ") for line in s.lines)
    s.send(b"QUIT");s.finish()
    print("MTP_CLIPBOARD_CASE revoke_pending PASS",flush=True)
finally:s.close()

s,offer=source("hold")
try:
    t=target(offer)
    try:
        assert t.line()==b"TARGET_ACCEPTED";s.until(b"ADMITTED 1 ")
        t.close();s.until(b"RECEIVER_CLOSED 1")
        busy=target(offer)
        try:rejected(busy)
        finally:busy.close()
        s.send(b"FINISH");s.until(b"SOURCE_COMPLETED 1");s.until(b"RELEASED 1")
        t2=target(offer,"/synthetic/after-loss")
        try:
            assert t2.line()==b"TARGET_ACCEPTED";s.until(b"ADMITTED 2 ")
            s.send(b"FINISH")
            assert [t2.line(),t2.line(),t2.line()]==[b"TARGET_PROGRESS 1",b"TARGET_PROGRESS 2",b"TARGET_FINISHED 2"];t2.finish();s.until(b"RELEASED 2")
        finally:t2.close()
        s.send(b"QUIT");s.finish()
        print("MTP_CLIPBOARD_CASE disconnected_source_retains_lease PASS",flush=True)
    finally:t.close()
finally:s.close()

print("MTP_CLIPBOARD_ABSTRACT_TRANSPORT_PASS inert activation repeat replay peer silent partial revoke pending active receiver loss",flush=True)
