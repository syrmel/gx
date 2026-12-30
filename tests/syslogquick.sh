#!/bin/sh
# make check-syslog-quick [N=40] (part of make check, about 20 s, most of it the two builds): the claims of
# examples/gsyslog that matter most, with gsyslog started for real, in a network
# namespace of its own where unshare allows. The whole of them is check-syslog
# (tests/syslog.sh, the nightly); this is the slice that runs on every `make check`:
#   A  three transports at once: every message exactly once, the counters add up
#      (received = filtered + written + every drop), the Unix socket's file gone
#      after SIGTERM
#   B  a message with no host keeps its tag (glibc's syslog(3), logger)
#   C  a queue of 4 and a burst: messages dropped, counted, the identity holds
#   D  a TCP line over -m is one dropped message and the connection goes on
#   E  a replay stops at a line over -m, says so, exits 1
#   F  a listener that fails to open leaves no socket file of the one before it
#   G  C1 controls and U+2028/9 are escaped in the file, valid UTF-8 text is not
# Needs nothing but a C compiler.
set -eu
if [ -z "${SYSLOG_NS:-}" ]; then
	if command -v unshare > /dev/null && command -v ip > /dev/null &&
		unshare -rn sh -c 'ip link set lo up' 2> /dev/null; then
		exec unshare -rn sh tests/netns.sh env SYSLOG_NS=1 sh "$0" "$@"
	fi
fi
n=${N:-40}
[ "$n" -ge 1 ] || { echo "FAIL: check-syslog-quick: N=$n: nothing to send" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
pids=
cleanup() { for p in $pids; do kill "$p" 2> /dev/null || true; done; rm -rf "$tmp"; }
trap cleanup EXIT
trap 'exit 1' INT TERM
fail() { echo "FAIL: check-syslog-quick: $*" >&2; exit 1; }
sh tools/gx -o "$tmp/gsyslog" examples/gsyslog/gsyslog.gx 2> /dev/null || fail "gsyslog did not build"
sh tools/gx -o "$tmp/send" tests/syslog/send.gx 2> /dev/null || fail "send did not build"
g=$tmp/gsyslog
s=$tmp/send
. tests/syslog/lib.sh

# ---- A
name=A
start A -o "$tmp/a.log" -u 0 -s "$tmp/a.sock" -t 0 -T T
"$s" udp "$(port A udp)" "$n" 100 u > /dev/null
"$s" unix "$tmp/a.sock" "$n" 100 x > /dev/null
"$s" tcp "$(port A tcp)" "$n" 100 t > /dev/null
sleep 0.3
stop A
want received $((3 * n))
want written $((3 * n))
want unparsed 0
ident
for t in u x t; do
	[ "$(seqs "$tmp/a.log" $t)" = "$n" ] && [ "$(lines "$tmp/a.log" $t)" = "$n" ] || fail "A: $t: $(seqs "$tmp/a.log" $t) distinct of $(lines "$tmp/a.log" $t) lines, wanted $n"
done
[ ! -e "$tmp/a.sock" ] || fail "A: the socket file is still there after SIGTERM"
echo "check-syslog-quick: A: $((3 * n)) messages over udp, unix and tcp, each once, counters agree"

# ---- B
name=B
printf '<13>Nov 30 23:10:00 sshd[12]: hello\n<13>Nov 30 23:10:00 other[1]: no\n' > "$tmp/b.in"
"$g" -o "$tmp/b.log" -F "$tmp/b.in" -T T -g 'notice sshd\[12\]: hello' 2> "$tmp/B.err" || fail "B: gsyslog failed"
last=$(grep '^gsyslog: received=' "$tmp/B.err" | tail -n 1)
want received 2
want written 1
want filtered 1
ident
[ "$(cat "$tmp/b.log")" = "T - user.notice sshd[12]: hello" ] || fail "B: a message with no host was not read as tag and text: $(cat "$tmp/b.log")"
echo "check-syslog-quick: B: no host: the first word is the tag"

# ---- C
name=C
start C -o "$tmp/c.log" -u 0 -q 4 -T T
SEND_PACE=0 "$s" udp "$(port C udp)" 2000 100 c > /dev/null
sleep 0.3
stop C
ident
[ "$(val dropped_queue)" -gt 0 ] || fail "C: a queue of 4 and a burst of 2000 dropped nothing ($last)"
[ "$(val written)" -gt 0 ] || fail "C: nothing written ($last)"
echo "check-syslog-quick: C: queue of 4: $(val dropped_queue) of $(val received) dropped, counted"

# ---- D
name=D
start D -o "$tmp/d.log" -t 0 -m 100 -T T
{ printf '<13>Nov  5 23:10:00 h a: '; awk 'BEGIN { for (i = 0; i < 300; i++) printf "x" }'; printf '\n<13>Nov  5 23:10:00 h a: after the long one\n'; } > "$tmp/d.in"
"$s" tcp "$(port D tcp)" @"$tmp/d.in" > /dev/null
sleep 0.3
stop D
want received 2
want dropped_toolong 1
want written 1
ident
grep -q 'after the long one' "$tmp/d.log" || fail "D: the line after a long one on the same connection was lost"
echo "check-syslog-quick: D: a long TCP line is one dropped message, the connection goes on"

# ---- E
name=E
st=0
"$g" -o "$tmp/e.log" -F "$tmp/d.in" -m 100 -T T 2> "$tmp/E.err" || st=$?
[ "$st" = 1 ] || { cat "$tmp/E.err" >&2; fail "E: a replay with a line over -m ended with status $st, wanted 1"; }
grep -q 'raise -m' "$tmp/E.err" || fail "E: the replay did not say that -m stopped it"
echo "check-syslog-quick: E: a replay stops at a line over -m, says so, exits 1"

# ---- F
name=F
start F -o "$tmp/f.log" -t 0 -T T
st=0
"$g" -o "$tmp/f2.log" -s "$tmp/f.sock" -t "$(port F tcp)" > /dev/null 2> "$tmp/F2.err" || st=$?
[ "$st" = 1 ] || { cat "$tmp/F2.err" >&2; fail "F: a busy port ended with status $st, wanted 1"; }
[ ! -e "$tmp/f.sock" ] || fail "F: a failed listener left the Unix socket file of the one before it"
stop F
echo "check-syslog-quick: F: a listener that fails to open leaves no socket file"

# ---- G
printf '<13>Nov  5 23:10:00 h a: c1 \302\205 \302\233 ls \342\200\250 ps \342\200\251 lone \233 cut \342\200\n<13>Nov  5 23:10:00 h a: kept \303\251 \342\202\254 \320\237 \344\270\255 \360\237\230\200 stray \251 \377\n' > "$tmp/g.in"
"$g" -o "$tmp/g.log" -F "$tmp/g.in" -T T 2> "$tmp/G.err" || { cat "$tmp/G.err" >&2; fail "G: the replay failed"; }
printf 'T h user.notice a: c1 \\xc2\\x85 \\xc2\\x9b ls \\xe2\\x80\\xa8 ps \\xe2\\x80\\xa9 lone \\x9b cut \342\\x80\nT h user.notice a: kept \303\251 \342\202\254 \320\237 \344\270\255 \360\237\230\200 stray \251 \377\n' > "$tmp/g.want"
cmp -s "$tmp/g.log" "$tmp/g.want" || { diff "$tmp/g.want" "$tmp/g.log" >&2 || true; fail "G: C1 controls and U+2028/9 are not escaped, or valid UTF-8 was"; }
echo "check-syslog-quick: G: C1 controls and U+2028/9 are written as escapes, other UTF-8 is kept"
