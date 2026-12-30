#!/bin/sh
# make check-httpd: run examples/gkv (needs curl), check its
# HTTP behaviour, soak it with overwrites from parallel clients while watching
# its memory, and stop it with SIGTERM. Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
pid=
trap 'if [ -n "$pid" ]; then kill "$pid" 2>/dev/null || true; fi; rm -rf "$tmp"' EXIT
export GXC=${GXC:-$(pwd)/gxc}
for need in curl; do
	command -v $need >/dev/null || { echo "check-httpd: needs $need" >&2; exit 1; }
done
sh tools/gx -o "$tmp/gkv" examples/gkv.gx
"$tmp/gkv" -p 0 2> "$tmp/log" &
pid=$!
i=0
while ! grep -q 'listening on port' "$tmp/log"; do
	i=$((i + 1))
	[ $i -lt 100 ] || { echo "check-httpd: gkv did not start" >&2; cat "$tmp/log" >&2; exit 1; }
	sleep 0.05
done
port=$(sed -n 's/.*listening on port \([0-9]*\).*/\1/p' "$tmp/log")
u=http://127.0.0.1:$port
fail() { echo "FAIL: $*" >&2; cat "$tmp/log" >&2; exit 1; }
code() { curl -s -o "$tmp/body" -w '%{http_code}' "$@"; }
rss() { awk '/^VmRSS/ { print $2 }' /proc/$pid/status; }

[ "$(code -X PUT --data-binary 'hello' $u/kv/greeting)" = 201 ] || fail "first PUT"
[ "$(code -X PUT --data-binary 'hello, world' $u/kv/greeting)" = 200 ] || fail "replacing PUT"
[ "$(code $u/kv/greeting)" = 200 ] && [ "$(cat "$tmp/body")" = "hello, world" ] || fail "GET"
[ "$(code $u/kv/missing)" = 404 ] || fail "GET missing"
[ "$(code -X POST $u/kv/greeting)" = 405 ] || fail "POST"
[ "$(code $u/elsewhere)" = 404 ] || fail "unknown path"
head -c 5000000 /dev/urandom > "$tmp/big"
[ "$(code -X PUT --data-binary @"$tmp/big" $u/kv/big)" = 201 ] || fail "big PUT"
curl -s $u/kv/big | cmp -s - "$tmp/big" || fail "big GET differs"
[ "$(code -X DELETE $u/kv/big)" = 204 ] || fail "DELETE"
[ "$(code -X DELETE $u/kv/big)" = 404 ] || fail "DELETE twice"
[ "$(curl -s $u/kv)" = greeting ] || fail "key list"

# soak: 3 rounds of 20000 overwrites of 500 keys (1-2 KB values) from 32 parallel clients
round() {
	awk -v u="$u" -v r="$1" 'BEGIN {
		pad = sprintf("%2000s", ""); gsub(/ /, "x", pad)
		for (n = 0; n < 20000; n++)
			printf "url = \"%s/kv/k%d\"\nrequest = \"PUT\"\ndata = \"round %s value %d %s\"\noutput = \"/dev/null\"\nwrite-out = \"%%{http_code}\\n\"\nnext\n",
				u, n % 500, r, n, substr(pad, 1, 1000 + n % 1000)
		printf "url = \"%s/kv/k1\"\noutput = \"/dev/null\"\nwrite-out = \"%%{http_code}\\n\"\n", u
	}' > "$tmp/cfg"
	# every transfer's status is counted: 20001 answers (20000 PUTs, one GET), all 200 or 201
	curl -s --parallel --parallel-max 32 -K "$tmp/cfg" > "$tmp/codes" || fail "soak round $1"
	[ "$(wc -l < "$tmp/codes")" = 20001 ] || fail "soak round $1: $(wc -l < "$tmp/codes") answers, wanted 20001"
	[ "$(grep -c -v '^20[01]$' "$tmp/codes")" = 0 ] || fail "soak round $1: some answers were not 200 or 201: $(grep -v '^20[01]$' "$tmp/codes" | sort | uniq -c | head -n 3 | tr '\n' ';')"
}
round 1
before=$(rss)
round 2
round 3
after=$(rss)
stats=$(curl -s $u/stats)
echo "$stats" | grep -q '"keys": 501[,} ]' || fail "stats after soak: $stats"
echo "check-httpd: 60000 overwrites; rss ${before} KB -> ${after} KB; $stats"
[ $((after - before)) -lt 4096 ] || fail "memory grew by $((after - before)) KB"

kill -TERM "$pid"
st=0
wait "$pid" || st=$?
pid=
[ $st -eq 0 ] || fail "gkv exited with $st after SIGTERM"
grep -q 'stopped after' "$tmp/log" || fail "no clean stop"
# the safety nets: a request left without a reply gets a 500; a second reply panics
cat > "$tmp/nets.gx" <<P
import "$(pwd)/lib/http.gx"

fn handle(mut req &http.Request) {
	if req.path == "/noreply" {
		return
	}
	if req.path == "/redirect" {
		req.reply_with(302, [http.Header{name: "Location", value: req.query("to") or { "/" }}], "")
		return
	}
	req.reply(200, "text/plain", "\${req.body.len}")
	if req.path == "/twice" {
		req.reply(200, "text/plain", "again")
	}
}

fn main() int {
	mut srv := http.listen(0) or { return 1 }
	eprintln("listening on port \${srv.port}")
	http.serve(srv, handle)
	return 0
}
P
sh tools/gx -o "$tmp/nets" "$tmp/nets.gx"
"$tmp/nets" 2> "$tmp/log" &
pid=$!
while ! grep -q 'listening on port' "$tmp/log"; do sleep 0.05; done
port=$(sed -n 's/.*listening on port \([0-9]*\).*/\1/p' "$tmp/log")
u=http://127.0.0.1:$port
[ "$(code $u/noreply)" = 500 ] || fail "unanswered request"
[ "$(code $u/fine)" = 200 ] || fail "after an unanswered request"
# a decoded CR LF in a header value can't start a header of its own
curl -s -D "$tmp/hdr" -o /dev/null "$u/redirect?to=/home%0d%0aSet-Cookie:%20a=b"
grep -qi '^set-cookie' "$tmp/hdr" && fail "response splitting: $(cat "$tmp/hdr")"
grep -q '^Location: /home  Set-Cookie: a=b' "$tmp/hdr" || fail "redirect: $(cat "$tmp/hdr")"
# framing two servers could read differently (request smuggling) is a 400;
# raw() sends REQUEST as is and prints the status
raw() { python3 -I -c 'import socket, sys
s = socket.create_connection(("127.0.0.1", int(sys.argv[1])))
s.sendall(sys.argv[2].encode().decode("unicode_escape").encode("latin-1"))
print(s.recv(4096).split(b" ")[1].decode())' "$port" "$1"; }
for bad in \
	'POST / HTTP/1.1\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n' \
	'POST / HTTP/1.1\r\nTransfer-Encoding: xchunked\r\n\r\n0\r\n\r\n' \
	'POST / HTTP/1.1\r\nTransfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n' \
	'POST / HTTP/1.1\r\nContent-Length: 3\r\nContent-Length: 4\r\n\r\nabcd' \
	'POST / HTTP/1.1\r\nContent-Length: +3\r\n\r\nabc' \
	'POST / HTTP/1.1\r\nContent-Length : 3\r\n\r\nabc' \
	'GET / HTTP/1.1\r\nHost: x\r\n folded\r\n\r\n'; do
	[ "$(raw "$bad")" = 400 ] || fail "not a 400: $bad"
done
[ "$(raw 'POST / HTTP/1.1\r\nContent-Length: 3\r\nContent-Length: 3\r\n\r\nabc')" = 200 ] || fail "a repeated equal Content-Length"
[ "$(raw 'POST / HTTP/1.1\r\nTransfer-Encoding: Chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n')" = 200 ] || fail "chunked"
code $u/twice > /dev/null || true
st=0
wait "$pid" || st=$?
pid=
[ $st -eq 2 ] && grep -q 'panic: http: GET /twice was already answered' "$tmp/log" || fail "double reply: status $st"
sh tools/gx -o "$tmp/gkv" examples/gkv.gx
python3 -I tests/httpd_idle.py "$tmp/gkv" || fail "idle connections keep their buffers"
echo "check-httpd: ok"
