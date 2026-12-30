"""An idle keep-alive connection keeps no large read buffer.

  python3 -I tests/httpd_idle.py HKV

Five connections each PUT 40 MB to one key, then stay open and idle: the
server's memory must follow the store (one 40 MB value), not hold a 40 MB
buffer per connection (it held 241 MB before lib/net released them).
"""
import socket, subprocess, sys, time

srv = subprocess.Popen([sys.argv[1], "-p", "0"], stderr=subprocess.PIPE)
line = srv.stderr.readline().decode()
port = int(line.rsplit(" ", 1)[1])


def rss_mb():
    st = open(f"/proc/{srv.pid}/status").read()
    return int(st.split("VmRSS:")[1].split()[0]) // 1024


def fail(msg):
    srv.terminate()
    print("FAIL: " + msg, file=sys.stderr)
    sys.exit(1)


def put(s, n):
    s.sendall(f"PUT /kv/k HTTP/1.1\r\nHost: x\r\nContent-Length: {n}\r\n\r\n".encode() + b"x" * n)
    d = b""
    while b"\r\n\r\n" not in d:
        k = s.recv(65536)
        if not k:
            fail("the server closed the connection during a PUT")
        d += k
    if not d.startswith((b"HTTP/1.1 201", b"HTTP/1.1 200")):
        fail("a PUT was not stored: " + d[:40].decode(errors="replace"))


conns = []
for _ in range(5):
    s = socket.create_connection(("127.0.0.1", port))
    put(s, 40 << 20)
    conns.append(s)
time.sleep(0.3)
rss = rss_mb()
srv.terminate()
srv.wait()
if rss > 40 + 30:
    print(f"FAIL: 5 idle connections, 40 MB stored: server RSS {rss} MB", file=sys.stderr)
    sys.exit(1)
print(f"check-httpd: idle connections hold no large buffers ({rss} MB for 40 MB stored)")
