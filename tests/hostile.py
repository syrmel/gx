"""Clients that hold a server's connections, against lib/http's timeouts and
limits.

  python3 -I tests/hostile.py GKV

gkv runs under a 1,024-descriptor limit (a common service default). Each
attack runs on its own, and while it does a legitimate request must be
answered within a second:

- slowloris: 1,100 connections send half a request's headers, then a byte
  every two seconds; once the header timeout (10 s) has passed, none is
  still open;
- idle: 1,100 connections make a request each, then stay open, idle;
- bodies: 100 connections each announce a 60 MB body and send most of it,
  then stall; the server's memory must stay under 400 MB (it held 2.4 GB
  for 40 such before the limits).
"""
import resource, socket, subprocess, sys, threading, time

import os
N = int(os.environ.get("HOSTILE_N", "1100"))  # (a hook for tests/breakchecks.sh: 0 must fail)
soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
resource.setrlimit(resource.RLIMIT_NOFILE, (hard, hard))  # this client's own


def limit():
    resource.setrlimit(resource.RLIMIT_NOFILE, (1024, 1024))


srv = subprocess.Popen([sys.argv[1], "-p", "0"], stderr=subprocess.PIPE, preexec_fn=limit)
line = srv.stderr.readline().decode()
port = int(line.rsplit(" ", 1)[1])
failed = []


def fail(msg):
    failed.append(msg)
    print("FAIL: " + msg, file=sys.stderr)


def rss_mb():
    st = open(f"/proc/{srv.pid}/status").read()
    return int(st.split("VmRSS:")[1].split()[0]) // 1024


def legit(what):
    """a whole request, answered within a second"""
    t = time.time()
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=1)
        s.sendall(b"GET /kv HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
        d = b""
        while True:
            k = s.recv(65536)
            if not k:
                break
            d += k
        s.close()
        ok = d.startswith(b"HTTP/1.1 200")
    except OSError as e:
        ok, d = False, str(e).encode()
    took = time.time() - t
    if not ok or took > 1:
        fail(f"{what}: a legitimate request took {took:.2f} s: {d[:60]!r}")
    return took


def connect_many(n, what):
    """n connections; fewer than nine tenths of them (or none) is a failure: an attack that
    was not made proves nothing about the server"""
    conns = []
    for _ in range(n):
        try:
            conns.append(socket.create_connection(("127.0.0.1", port), timeout=5))
        except OSError:
            break
    if len(conns) < max(1, n * 9 // 10):
        fail(f"{what}: only {len(conns)} of {n} connections were made")
    return conns


def is_closed(s):
    s.setblocking(False)
    try:
        return s.recv(65536) == b""
    except BlockingIOError:
        return False
    except OSError:
        return True


def slowloris():
    conns = connect_many(N, "slowloris")
    for s in conns:
        try:
            s.sendall(b"GET /kv HTTP/1.1\r\nHost: x\r\n")
        except OSError:
            pass
    worst = 0.0
    start = time.time()
    while time.time() - start < 12:
        worst = max(worst, legit("slowloris"))
        for s in conns:
            try:
                s.send(b"X")
            except OSError:
                pass
        time.sleep(2)
    time.sleep(1)
    open_ = sum(1 for s in conns if not is_closed(s))
    for s in conns:
        s.close()
    if open_:
        fail(f"slowloris: {open_} of {len(conns)} connections still open past the header timeout")
    return f"slowloris: {len(conns)} connections, worst legitimate request {worst:.3f} s, {open_} open at 13 s"


def idle():
    conns = connect_many(N, "idle")
    for s in conns:
        try:
            s.sendall(b"GET /kv HTTP/1.1\r\nHost: x\r\n\r\n")
        except OSError:
            pass
    worst = max(legit("idle") for _ in range(5))
    for s in conns:
        s.close()
    return f"idle: {len(conns)} keep-alive connections, worst legitimate request {worst:.3f} s"


def bodies():
    big = 60 << 20
    part = b"x" * (big - (4 << 20))
    stop = threading.Event()
    conns = connect_many(min(100, N), "bodies")
    refused = []  # sends the server cut off (a reset or a close): the attack was not made on those

    def push(s):
        try:
            s.sendall(f"PUT /kv/b HTTP/1.1\r\nHost: x\r\nContent-Length: {big}\r\n\r\n".encode() + part)
        except OSError:
            refused.append(1)
        stop.wait()

    ts = [threading.Thread(target=push, args=(s,)) for s in conns]
    for t in ts:
        t.start()
    time.sleep(3)
    worst = max(legit("bodies") for _ in range(3))
    peak = rss_mb()
    stop.set()
    for s in conns:
        s.close()
    for t in ts:
        t.join()
    pushed = len(conns) - len(refused)
    # the server sheds most of them (2026-11-30: it held 4 of 100, 229 MB), as it should; but if it
    # held none, "under 400 MB" says nothing: some of the bodies must have been taken
    if pushed < 1 or peak < 56:
        fail(f"bodies: the server took {pushed} bodies and holds {peak} MB: the attack was not made")
    if peak > 400:
        fail(f"bodies: the server holds {peak} MB")
    return f"bodies: {len(conns)} announced 60 MB bodies, {len(refused)} cut off by the server, {pushed} held, server at {peak} MB, worst legitimate request {worst:.3f} s"


try:
    legit("before")
    for attack in (slowloris, idle, bodies):
        print("check-hostile: " + attack())
    legit("after")
finally:
    srv.terminate()
    srv.wait()
sys.exit(1 if failed else 0)
