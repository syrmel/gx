#!/usr/bin/env python3
"""outyet_check.py SEED N NAME=PROGRAM...: the differential test of outyet.
This script is the repository outyet polls (a fake whose answers it controls
and whose requests it records) and the client of each PROGRAM's server. Every
scenario runs against each PROGRAM; what it observes must equal what the first
one (the original) shows: status, Content-Type, page bytes, the requests made
upstream and the four exported variables (of pollError only whether it is
empty: the texts are each library's own)."""
import http.client, json, random, socket, subprocess, sys, threading, time, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

seed, n = int(sys.argv[1]), int(sys.argv[2])
programs = [a.split("=", 1) for a in sys.argv[3:]]
lock = threading.Lock()
routes = {}  # path -> (status, location); "*" for any other
seen = []


class Upstream(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_HEAD(self):
        with lock:
            # the path decoded: Go's client percent-encodes what may not stand
            # in a request line, G's and the Rust port's send it as given
            path = urllib.parse.unquote_to_bytes(self.path.encode("latin-1"))
            seen.append("%s %r host=%s" % (self.command, path, self.headers.get("Host")))
            status, location = routes.get(self.path, routes.get("*", (404, None)))
        self.send_response(status)
        if location:
            self.send_header("Location", location)
        self.send_header("Content-Length", "0")
        self.send_header("Connection", "close")
        self.end_headers()

    do_GET = do_HEAD

    def log_message(self, *a):
        pass


def listener():
    s = ThreadingHTTPServer(("127.0.0.1", 0), Upstream)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    return s


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def garbage():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    s.listen(64)

    def run():
        while True:
            c, _ = s.accept()
            c.recv(4096)
            c.sendall(b"this is not HTTP\r\n\r\n")
            c.close()

    threading.Thread(target=run, daemon=True).start()
    return s.getsockname()[1]


class Fail(Exception):
    pass


def until(what, f):
    end = time.monotonic() + 10
    while time.monotonic() < end:
        v = f()
        if v:
            return v
        time.sleep(0.005)
    raise Fail("timed out waiting for " + what)


class Outyet:
    def __init__(self, path, args):
        self.port = free_port()
        self.p = subprocess.Popen([path, "-http", "127.0.0.1:%d" % self.port] + args, stderr=subprocess.DEVNULL)

        def up():
            if self.p.poll() is not None:
                raise Fail("exited with status %d" % self.p.returncode)
            try:
                socket.create_connection(("127.0.0.1", self.port), 1).close()
                return True
            except OSError:
                return False

        until("the server", up)

    def get(self, path="/", method="GET", body=None):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        c.request(method, path, body)
        r = c.getresponse()
        data = r.read()
        c.close()
        return (r.status, r.getheader("Content-Type"), data)

    def vars(self):
        status, ctype, data = self.get("/debug/vars")
        v = json.loads(data)
        return {"status": status, "type": ctype, "hit": v["hitCount"], "poll": v["pollCount"],
                "error": bool(v["pollError"]), "errors": v["pollErrorCount"]}

    def close(self):
        alive = self.p.poll() is None
        self.p.kill()
        self.p.wait()
        if not alive:
            raise Fail("the server died with status %d" % self.p.returncode)


up = listener()
UP = up.server_address[1]
BASE = "http://127.0.0.1:%d/go/+/" % UP
bad_port = garbage()


def reset(r):
    """new answers and an empty record, once the last program's polls, which
    may still be on their way when it is killed, have all arrived"""
    end = time.monotonic() + 10
    while True:
        with lock:
            routes.clear()
            routes.update(r)
            seen.clear()
        time.sleep(0.05)
        with lock:
            if not seen:
                return
        if time.monotonic() > end:
            raise Fail("a killed server's polls go on")


def requests():
    with lock:
        return list(seen)


def tagged(prog, version, r, extra=()):
    """404 until the page has been seen once, then the answers r"""
    reset({})
    o = Outyet(prog, ["-poll", "2ms", "-version", version, "-url", BASE] + list(extra))
    try:
        until("a poll", lambda: o.vars()["poll"] >= 2)
        no = o.get()
        before = o.vars()
        with lock:
            routes.update(r)
        until("YES", lambda: b"YES!" in o.get()[2])
        yes = o.get()
        a = o.vars()
        time.sleep(0.05)
        b = o.vars()
        if a["poll"] != b["poll"]:
            raise Fail("the poller went on after it saw 200")
        log = requests()
        # the chain of the last, successful poll
        tail = []
        for line in reversed(log):
            tail.insert(0, line)
            if line.split()[1] == repr((urllib.parse.urlsplit(BASE).path + "go" + version).encode()):
                break
        return [no, (before["errors"], before["error"]), yes, sorted(set(log)), tail, a["errors"]]
    finally:
        o.close()


def failing(prog, base, r):
    """polls that fail: counted, and the page still says no"""
    reset(r)
    o = Outyet(prog, ["-poll", "2ms", "-version", "1.4", "-url", base])
    try:
        v = until("errors", lambda: (lambda v: v if v["errors"] >= 3 else None)(o.vars()))
        page = o.get()
        log = requests()
        per = None
        if log:
            first = log[0]
            idx = [i for i, x in enumerate(log) if x == first]
            per = log[idx[0]:idx[1]] if len(idx) > 1 else None
        return [page, v["error"], v["status"], v["type"], per]
    finally:
        o.close()


def pages(prog, version):
    reset({})
    o = Outyet(prog, ["-poll", "1h", "-version", version, "-url", BASE])
    try:
        return o.get()
    finally:
        o.close()


def methods(prog):
    reset({})
    o = Outyet(prog, ["-poll", "1h", "-url", BASE])
    try:
        until("the first poll", lambda: o.vars()["poll"] == 1)
        out = [o.get("/", "HEAD"), o.get("/", "POST", b"x=1"), o.get("/other/path"), o.get("/?q=1"), o.get("/debug/vars2")]
        # several requests on one connection
        c = http.client.HTTPConnection("127.0.0.1", o.port, timeout=10)
        for p in ("/", "/debug/vars", "/a"):
            c.request("GET", p)
            r = c.getresponse()
            body = r.read()
            if p != "/debug/vars":
                out.append((r.status, body))
        c.close()
        v = o.vars()
        return out + [v["hit"], v["poll"], v["errors"], v["error"], v["type"]]
    finally:
        o.close()


rnd = random.Random(seed)
SAFE = "abcXYZ019._-+"
ODD = SAFE + "!$&'()*,/:;=@[]<>\"^`{|}~\\é☃"


def word(alphabet):
    return "".join(rnd.choice(alphabet) for _ in range(rnd.randint(1, 10)))


p = urllib.parse.urlsplit(BASE).path
scenarios = []
# the original's two tests: 404 gives no, 200 gives yes, and the poller stops
scenarios.append(("tagged", lambda g: tagged(g, "1.x", {"*": (200, None)})))
scenarios.append(("redirects", lambda g: tagged(g, "1.4", {
    p + "go1.4": (301, "/a"), "/a": (302, "http://127.0.0.1:%d/b" % UP), "/b": (303, "/c"), "/c": (307, "/d"),
    "/d": (308, "/e"), "/e": (200, None)})))
scenarios.append(("other statuses", lambda g: tagged(g, "2", {"*": (200, None)}, ["--poll=1ms"])))
scenarios.append(("redirect without a location", lambda g: failing(g, "ftp://nowhere/", {})))
scenarios.append(("a redirect loop", lambda g: failing(g, BASE, {"*": (302, "/loop")})))
scenarios.append(("refused", lambda g: failing(g, "http://127.0.0.1:%d/" % free_port(), {})))
scenarios.append(("garbage", lambda g: failing(g, "http://127.0.0.1:%d/" % bad_port, {})))
scenarios.append(("methods and paths", methods))
for i in range(n):
    v = word(ODD) if i else "1.4\"><script>alert('x')</script> & more + %zz"
    scenarios.append(("page %r" % v, lambda g, v=v: pages(g, v)))
for i in range(max(n // 4, 1)):
    v = word(SAFE) if i % 2 else word(SAFE) + "'()*<>\"é"
    scenarios.append(("yes page %r" % v, lambda g, v=v: tagged(g, v, {"*": (200, None)})))

for name, run in scenarios:
    want = None
    for who, prog in programs:
        try:
            got = run(prog)
        except (Fail, OSError, ValueError, http.client.HTTPException) as e:
            sys.exit("%s: %s: %s: %s" % (name, who, type(e).__name__, e))
        if want is None:
            want, ref = got, who
        elif got != want:
            sys.exit("%s: %s differs from %s\n %s: %r\n %s: %r" % (name, who, ref, ref, want, who, got))
print(len(scenarios), "scenarios,", len(programs), "programs")
