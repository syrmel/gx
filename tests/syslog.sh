#!/bin/sh
# make check-syslog [N=300]: examples/gsyslog, started for real, in a network
# namespace of its own (a loaded loopback in a tracked one fills conntrack).
#   A  all three transports at once: every message sent arrives exactly once,
#      the counters say so, the socket file is gone after SIGTERM
#   B  filters (-g, -x) on a replay (-F)
#   B2 a message with no host (glibc's syslog(3), logger) keeps its tag
#   C  a queue of 4 and a burst: messages are dropped and counted, and the
#      counters add up (received = filtered + written + every drop)
#   D  a sink that fails (/dev/full) and is repaired: dropped_sink counted, the
#      messages after the repair all there, the program says so
#   E  rotation: -R and -k, the files in order, none too large, no extra one
#   F  hostile input: a message that tries to forge a line stays one line with
#      its control bytes escaped; a line over -m is dropped, counted, and the
#      rest of the connection works; connections over -c are refused; a stale socket
#      file is replaced
#   G  bad options and a bad sink fail at once, with the right status
# Needs nothing but a C compiler and, for F's stale socket, nothing more.
set -eu
if [ -z "${SYSLOG_NS:-}" ]; then
	if command -v unshare > /dev/null && command -v ip > /dev/null &&
		unshare -rn sh -c 'ip link set lo up' 2> /dev/null; then
		exec unshare -rn sh tests/netns.sh env SYSLOG_NS=1 sh "$0" "$@"
	fi
fi
n=${N:-300}
[ "$n" -ge 1 ] || { echo "FAIL: check-syslog: N=$n: nothing to send" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
pids=
cleanup() { for p in $pids; do kill "$p" 2> /dev/null || true; done; rm -rf "$tmp"; }
trap cleanup EXIT
trap 'exit 1' INT TERM
fail() { echo "FAIL: check-syslog: $*" >&2; exit 1; }
sh tools/gx -o "$tmp/gsyslog" examples/gsyslog/gsyslog.gx 2> /dev/null || fail "gsyslog did not build"
sh tools/gx -o "$tmp/send" tests/syslog/send.gx 2> /dev/null || fail "send did not build"
g=$tmp/gsyslog
s=$tmp/send

. tests/syslog/lib.sh

# ---- A: three transports
name=A
start A -o "$tmp/a.log" -u 0 -s "$tmp/a.sock" -t 0 -T T
"$s" udp "$(port A udp)" "$n" 100 u > /dev/null
"$s" unix "$tmp/a.sock" "$n" 100 x > /dev/null
"$s" tcp "$(port A tcp)" "$n" 100 t > /dev/null
sleep 0.5
stop A
grep -q '^gsyslog: receive buffer [0-9]* bytes' "$tmp/A.err" || fail "A: the program did not say what receive buffer it got"
want received $((3 * n))
want written $((3 * n))
want unparsed 0
want filtered 0
ident
for t in u x t; do
	[ "$(seqs "$tmp/a.log" $t)" = "$n" ] && [ "$(lines "$tmp/a.log" $t)" = "$n" ] || fail "A: $t: $(seqs "$tmp/a.log" $t) distinct of $(lines "$tmp/a.log" $t) lines, wanted $n"
done
[ "$(wc -l < "$tmp/a.log")" = $((3 * n)) ] || fail "A: $(wc -l < "$tmp/a.log") lines, wanted $((3 * n))"
[ ! -e "$tmp/a.sock" ] || fail "A: the socket file is still there after SIGTERM"
echo "check-syslog: A: $((3 * n)) messages over udp, unix and tcp, each once, counters agree"

# ---- B: filters
name=B
cat > "$tmp/b.in" <<'EOF2'
<13>Nov 30 23:10:00 h keepme[1]: alpha
<13>Nov 30 23:10:00 h keepme[1]: beta secret
<13>Nov 30 23:10:00 h other[1]: gamma
<13>1 2026-11-30T23:10:00Z h keepme 1 - - delta
<13>Nov 30 23:10:00 h other[1]: keepme epsilon
EOF2
"$g" -o "$tmp/b.log" -F "$tmp/b.in" -T T -g keepme -x secret 2> "$tmp/B.err" || fail "B: gsyslog failed"
last=$(grep '^gsyslog: received=' "$tmp/B.err" | tail -n 1)
want received 5
want written 3
want filtered 2
ident
grep -q 'alpha' "$tmp/b.log" && grep -q 'delta' "$tmp/b.log" && grep -q 'epsilon' "$tmp/b.log" || fail "B: a message that should be kept is missing"
! grep -q 'beta\|gamma' "$tmp/b.log" || fail "B: a message that should be dropped is in the file"
echo "check-syslog: B: -g and -x keep 3 of 5, filtered counted"

# ---- B2: a message with no host (what a local socket sends) keeps its tag
name=B2
printf '<13>Nov 30 23:10:00 sshd[12]: hello\n<13>Nov 30 23:10:00 other[1]: no\n' > "$tmp/b2.in"
"$g" -o "$tmp/b2.log" -F "$tmp/b2.in" -T T -g 'notice sshd\[12\]: hello' 2> "$tmp/B2.err" || fail "B2: gsyslog failed"
last=$(grep '^gsyslog: received=' "$tmp/B2.err" | tail -n 1)
want received 2
want written 1
want filtered 1
ident
[ "$(cat "$tmp/b2.log")" = "T - user.notice sshd[12]: hello" ] || fail "B2: a message with no host was not read as tag and text: $(cat "$tmp/b2.log")"
echo "check-syslog: B2: no host: the first word is the tag, the filters see it"

# ---- C: a full queue drops, and says so
name=C
start C -o "$tmp/c.log" -u 0 -q 4 -T T
SEND_PACE=0 "$s" udp "$(port C udp)" 5000 100 c > /dev/null
sleep 0.5
stop C
ident
[ "$(val received)" -ge 1 ] || fail "C: nothing received"
[ "$(val dropped_queue)" -gt 0 ] || fail "C: a queue of 4 and a burst of 5000 dropped nothing ($last)"
[ "$(val written)" -gt 0 ] || fail "C: nothing written ($last)"
[ "$(wc -l < "$tmp/c.log")" = "$(val written)" ] || fail "C: the file has $(wc -l < "$tmp/c.log") lines, written=$(val written)"
echo "check-syslog: C: queue of 4: $(val dropped_queue) of $(val received) dropped, counted, the rest written"

# a queue bounded in bytes drops too, whatever -q allows (two messages fit)
name=C2
start C2 -o "$tmp/c2.log" -u 0 -q 100000 -Q 250 -T T
SEND_PACE=0 "$s" udp "$(port C2 udp)" 5000 100 c > /dev/null
sleep 0.5
stop C2
ident
[ "$(val dropped_queue)" -gt 0 ] && [ "$(val written)" -gt 0 ] || fail "C2: a queue of 250 bytes dropped $(val dropped_queue) and wrote $(val written) ($last)"
echo "check-syslog: C: a queue of 250 bytes: $(val dropped_queue) of $(val received) dropped, counted"

# ---- D: a failing sink, then a repaired one
name=D
: > "$tmp/d.real"
ln -s /dev/full "$tmp/d.log"
start D -o "$tmp/d.log" -u 0 -T T
"$s" udp "$(port D udp)" 50 100 first > /dev/null
sleep 0.5
ln -sf "$tmp/d.real" "$tmp/d.log"
sleep 1.3
"$s" udp "$(port D udp)" 50 100 second > /dev/null
sleep 0.5
stop D
ident
[ "$(val sink_errors)" -ge 1 ] && [ "$(val dropped_sink)" -ge 1 ] || fail "D: /dev/full made no error ($last)"
grep -q 'cannot write' "$tmp/D.err" && grep -q 'is open again' "$tmp/D.err" || fail "D: the program did not say that the sink failed and came back"
[ "$(seqs "$tmp/d.real" second)" = 50 ] || fail "D: $(seqs "$tmp/d.real" second) of the 50 messages after the repair arrived"
echo "check-syslog: D: sink failed ($(val dropped_sink) dropped), repaired, the 50 after it all written"

# ---- E: rotation
name=E
awk 'BEGIN { for (i = 0; i < 200; i++) printf "<13>Nov 30 23:10:00 h app[1]: seq=%d xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\n", i }' > "$tmp/e.in"
"$g" -o "$tmp/e.log" -F "$tmp/e.in" -T T -R 2000 -k 2 2> "$tmp/E.err" || fail "E: gsyslog failed"
last=$(grep '^gsyslog: received=' "$tmp/E.err" | tail -n 1)
want received 200
want written 200
[ "$(val rotations)" -ge 5 ] || fail "E: $(val rotations) rotations ($last)"
[ -f "$tmp/e.log" ] && [ -f "$tmp/e.log.1" ] && [ -f "$tmp/e.log.2" ] || fail "E: e.log, e.log.1 and e.log.2 should all exist"
[ ! -e "$tmp/e.log.3" ] || fail "E: e.log.3 exists with -k 2"
for f in "$tmp/e.log" "$tmp/e.log.1" "$tmp/e.log.2"; do
	[ "$(wc -c < "$f")" -le 2200 ] || fail "E: $f has $(wc -c < "$f") bytes with -R 2000"
done
min() { sed -n 's/.*seq=\([0-9]*\) .*/\1/p' "$1" | sort -n | head -n 1; }
max() { sed -n 's/.*seq=\([0-9]*\) .*/\1/p' "$1" | sort -n | tail -n 1; }
# newest first; the newest file is empty when the last message filled the one before
prev=
newest=
for f in "$tmp/e.log" "$tmp/e.log.1" "$tmp/e.log.2"; do
	[ -s "$f" ] || continue
	[ -n "$newest" ] || newest=$(max "$f")
	[ -z "$prev" ] || [ "$prev" -gt "$(max "$f")" ] || fail "E: the files are not in order (newest first, e.log is the newest)"
	prev=$(min "$f")
done
[ "$newest" = 199 ] || fail "E: the newest message is $newest, not 199"
echo "check-syslog: E: $(val rotations) rotations, 3 files in order, none over the limit"

# ---- E2: a rotation that cannot move the file says so, counts none, and goes on
name=E2
mkdir "$tmp/e2.log.1"
"$g" -o "$tmp/e2.log" -F "$tmp/e.in" -T T -R 2000 -k 1 2> "$tmp/E2.err" || fail "E2: gsyslog failed"
last=$(grep '^gsyslog: received=' "$tmp/E2.err" | tail -n 1)
want received 200
want written 200
want rotations 0
grep -q 'cannot rotate' "$tmp/E2.err" || fail "E2: the program did not say that it could not rotate"
[ "$(wc -l < "$tmp/e2.log")" = 200 ] || fail "E2: $(wc -l < "$tmp/e2.log") lines in the file, wanted all 200"
echo "check-syslog: E2: rotation that fails is said and not counted, no message lost"

# ---- E3: a sink that fills its buffer many times over counts every message once
name=E3
awk 'BEGIN { for (i = 0; i < 5000; i++) printf "<13>Nov 30 23:10:00 h app[1]: seq=%d xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\n", i }' > "$tmp/e3.in"
"$g" -o "$tmp/e3.log" -F "$tmp/e3.in" -T T 2> "$tmp/E3.err" || fail "E3: gsyslog failed"
last=$(grep '^gsyslog: received=' "$tmp/E3.err" | tail -n 1)
want received 5000
want written 5000
ident
[ "$(wc -l < "$tmp/e3.log")" = 5000 ] || fail "E3: $(wc -l < "$tmp/e3.log") lines in the file"
echo "check-syslog: E3: 5000 messages through a 64 KB buffer, each counted once"

# ---- F: hostile input
name=F
start F -o "$tmp/f.log" -u 0 -t 0 -m 100 -c 2 -T T
printf '<13>Nov  5 23:10:00 h a: one\\nNov  5 23:10:01 h root: forged\\e[2J\\0end\n' > "$tmp/f1.in"
"$s" udp "$(port F udp)" @"$tmp/f1.in" > /dev/null
awk 'BEGIN { printf "<13>Nov  5 23:10:00 h a: "; for (i = 0; i < 5000; i++) printf "x"; printf "\n<13>Nov  5 23:10:00 h a: after the long one\n" }' > "$tmp/f2.in"
"$s" tcp "$(port F tcp)" @"$tmp/f2.in" > /dev/null
sleep 0.3
printf '<13>Nov  5 23:10:00 h a: good1\n<13>Nov  5 23:10:00 h a: good2\n<13>Nov  5 23:10:00 h a: good3\n' > "$tmp/f3.in"
"$s" tcp "$(port F tcp)" @"$tmp/f3.in" > /dev/null
"$s" hold "$(port F tcp)" 5 1200 > /dev/null &
sleep 0.5
sleep 1.2
"$s" tcp "$(port F tcp)" @"$tmp/f3.in" > /dev/null
sleep 0.3
stop F
ident
want dropped_toolong 1
[ "$(val tcp_refused)" -ge 3 ] || fail "F: 5 connections held with -c 2 refused $(val tcp_refused), wanted 3 or more ($last)"
[ "$(grep -c 'good' "$tmp/f.log")" = 6 ] || fail "F: $(grep -c 'good' "$tmp/f.log") of the 6 good lines arrived"
[ "$(grep -c 'after the long one' "$tmp/f.log")" = 1 ] || fail "F: the line after a long one on the same connection was lost"
[ "$(grep -c 'forged' "$tmp/f.log")" = 1 ] || fail "F: the forging message is not one line"
grep -q 'one\\nNov  5 23:10:01 h root: forged\\x1b\[2J\\x00end' "$tmp/f.log" || fail "F: the control bytes are not escaped as expected: $(grep forged "$tmp/f.log")"
[ "$(grep -c "$(printf '\033')" "$tmp/f.log")" = 0 ] || fail "F: an ESC byte is in the file"
echo "check-syslog: F: a forged line stays one line, a long line dropped and counted, $(val tcp_refused) connections refused over -c 2"
# a stale socket file (the program killed) is replaced, and removed at the end
name=F2
start F2 -o "$tmp/f2.log" -s "$tmp/f.sock" -T T
kill -9 "$pid_F2"
wait "$pid_F2" 2> /dev/null || true
[ -S "$tmp/f.sock" ] || fail "F2: no stale socket file left to replace"
start F3 -o "$tmp/f3.log" -s "$tmp/f.sock" -T T
"$s" unix "$tmp/f.sock" 3 100 s > /dev/null
sleep 0.3
stop F3
name=F3
want written 3
[ ! -e "$tmp/f.sock" ] || fail "F3: the socket file is still there after SIGTERM"
echo "check-syslog: F: a stale socket file is replaced and removed at exit"

# a sender that goes silent in the middle of a line: after -I seconds the connection is
# closed and what it sent is taken as its last message, not counted as a line over -m
name=F4
start F4 -o "$tmp/f4.log" -t 0 -I 1 -T T
"$s" partial "$(port F4 tcp)" '<13>Nov 30 23:10:00 h a: unfinished' 2500 > /dev/null
stop F4
name=F4
want received 1
want written 1
want dropped_toolong 0
grep -q 'unfinished' "$tmp/f4.log" || fail "F4: the unfinished line is not in the file"
echo "check-syslog: F: a line left unfinished by a silent sender is taken as the last message"

# ---- G: bad options
name=G
bad() { # STATUS ARGS...
	wantst=$1
	shift
	st=0
	"$g" "$@" > /dev/null 2> "$tmp/G.err" < /dev/null || st=$?
	[ "$st" = "$wantst" ] || { cat "$tmp/G.err" >&2; fail "G: gsyslog $* ended with status $st, wanted $wantst"; }
}
bad 2 -u 0
bad 2 -o "$tmp/g.log"
bad 2 -o "$tmp/g.log" -u 0 -F "$tmp/b.in"
bad 2 -o "$tmp/g.log" -u 70000
bad 2 -o "$tmp/g.log" -u 0 -q 0
bad 2 -o "$tmp/g.log" -u 0 -I x
bad 2 -o "$tmp/g.log" -u 0 -b -1
bad 1 -o "$tmp/g.log" -u 0 -x '('
bad 1 -o /nonexistent/dir/log -u 0
bad 1 -o "$tmp/g.log" -F /nonexistent/in
# a replay stops at a line over -m, says so, ends with status 1; the lines before it were taken
{ printf '<13>Nov 30 23:10:00 h a: one\n<13>Nov 30 23:10:00 h a: '; awk 'BEGIN { for (i = 0; i < 200; i++) printf "x" }'; printf '\n<13>Nov 30 23:10:00 h a: three\n'; } > "$tmp/g2.in"
st=0
"$g" -o "$tmp/g2.log" -F "$tmp/g2.in" -m 100 -T T 2> "$tmp/G2.err" || st=$?
[ "$st" = 1 ] || { cat "$tmp/G2.err" >&2; fail "G: a replay with a line over -m ended with status $st, wanted 1"; }
grep -q 'raise -m' "$tmp/G2.err" || fail "G: the replay did not say that -m stopped it"
last=$(grep '^gsyslog: received=' "$tmp/G2.err" | tail -n 1)
want received 1
want written 1
# a listener that fails to open closes the ones before it: no socket file left behind
start H -o "$tmp/h.log" -t 0 -T T
bad 1 -o "$tmp/g.log" -s "$tmp/g.sock" -t "$(port H tcp)"
[ ! -e "$tmp/g.sock" ] || fail "G: a failed listener left the Unix socket file of the one before it"
stop H
echo "check-syslog: G: bad options and a bad sink fail at once"
