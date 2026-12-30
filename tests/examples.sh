#!/bin/sh
# Builds the example programs with tools/gx and checks their behaviour.
# Honours GXC and CC (e.g. CC=tcc).
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}

sh tools/gx -o "$tmp/gcron" examples/gcron.gx
"$tmp/gcron" -s 1767225600 -n 151 examples/crontab > "$tmp/out"
diff -u examples/crontab.out "$tmp/out"
if "$tmp/gcron" -s 0 -n 1 examples/bad.crontab 2> "$tmp/err"; then
	echo "FAIL: gcron accepted examples/bad.crontab" >&2
	exit 1
fi
diff -u examples/bad.crontab.err "$tmp/err"
"$tmp/gcron" -s 1767225600 -n 3 examples/seconds.crontab > "$tmp/out"
diff -u examples/seconds.crontab.out "$tmp/out"
printf '61 * * * * * job\n' > "$tmp/bad"
if "$tmp/gcron" -s 0 -n 1 "$tmp/bad" 2> "$tmp/err" ||
	! grep -q 'line 1: second: 61 is out of range 0-59' "$tmp/err"; then
	echo "FAIL: gcron and a bad second field" >&2
	exit 1
fi
echo "examples: gcron ok"

sh tools/gx -o "$tmp/gjq" examples/gjq.gx
{
	"$tmp/gjq" examples/sample.json
	"$tmp/gjq" -c .authors[1] examples/sample.json
	"$tmp/gjq" .milestones.note < examples/sample.json
	for bad in .authors[5] .name.x .nope '.tags[x]'; do
		"$tmp/gjq" "$bad" examples/sample.json 2>&1 || echo "exit $?"
	done
	echo '{"a": [1, 2,]}' | "$tmp/gjq" 2>&1 || echo "exit $?"
} > "$tmp/gjq.out"
diff -u examples/gjq.out "$tmp/gjq.out"
echo "examples: gjq ok"

sh tools/gx -o "$tmp/gsyslog" examples/gsyslog/gsyslog.gx
"$tmp/gsyslog" -o "$tmp/sample.log" -F examples/gsyslog/sample.log -T 2026-11-30T12:00:00Z 2> "$tmp/gsyslog.err"
diff -u examples/gsyslog/sample.out "$tmp/sample.log"
grep -q '^gsyslog: received=8 unparsed=2 filtered=0 written=8 ' "$tmp/gsyslog.err" || {
	echo "FAIL: gsyslog's counters: $(cat "$tmp/gsyslog.err")" >&2
	exit 1
}
echo "examples: gsyslog ok"

sh tools/gx -o "$tmp/g1brc" examples/g1brc.gx
for j in 1 4 64; do # more workers than some shares have lines: empty shares
	"$tmp/g1brc" -j $j examples/1brc.txt > "$tmp/1brc.out"
	diff -u examples/1brc.out "$tmp/1brc.out"
done
"$tmp/g1brc" -j 3 /dev/stdin < examples/1brc.txt | diff -u examples/1brc.out - # read, not mapped
if "$tmp/g1brc" examples/no-such-file 2> "$tmp/err"; then
	echo "FAIL: g1brc read a missing file" >&2
	exit 1
fi
grep -q 'cannot open examples/no-such-file' "$tmp/err"
sh tools/gx -o "$tmp/g1brcgen" examples/g1brcgen.gx
"$tmp/g1brcgen" 5000 > "$tmp/gen.txt"
[ "$(wc -l < "$tmp/gen.txt")" -eq 5000 ]
[ "$("$tmp/g1brc" -j 1 "$tmp/gen.txt")" = "$("$tmp/g1brc" -j 5 "$tmp/gen.txt")" ]
echo "examples: g1brc ok"

[ ! -f private/tests/private.sh ] || sh private/tests/private.sh

sh tests/gscheme.sh

case ${CC:-cc} in
*tcc*) echo "examples: g1brct skipped (threads: not with tcc)" ;;
*)
	sh tools/gx -o "$tmp/g1brct" examples/g1brct.gx
	for j in 1 4 16; do
		"$tmp/g1brct" -j $j examples/1brc.txt | diff -u examples/1brc.out -
	done
	[ "$("$tmp/g1brct" -j 7 "$tmp/gen.txt")" = "$("$tmp/g1brc" -j 1 "$tmp/gen.txt")" ]
	echo "examples: g1brct ok" ;;
esac
