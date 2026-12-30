#!/bin/sh
# make check-book [N=2000000]: the order book of tests/book, a long-lived
# graph that changes all the time, in each way G can hold one (ptr: pointers,
# leaking; map: maps keyed by id; idx: slices with free lists; slab:
# slab[T], entries named by handles) and in Go.
# Each must agree with ref.py: every trade on a small stream, the summary on
# N orders. Then the time and peak memory of each on N orders, and the peak
# on 4N: a version other than ptr whose peak grows by more than a quarter
# fails. Needs python3 and go (Go is skipped without it).
set -eu
n=${N:-2000000}
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: book: $*" >&2; exit 1; }
cc -O2 -o "$tmp/peak" coreutils/peak.c
sh tools/gx -o "$tmp/gen" tests/book/gen.gx
versions="ptr map idx slab"
for v in $versions null; do
	sh tools/gx -o "$tmp/$v" "tests/book/$v.gx"
done
if command -v go > /dev/null; then
	(cd tests/book && go build -o "$tmp/go" book.go)
	versions="$versions go"
else
	sh tests/skip.sh go "book: no go: the Go version is not compared" || exit 1
fi
"$tmp/gen" 100000 7 > "$tmp/small"
python3 -I tests/book/ref.py < "$tmp/small" > "$tmp/small.ref"
"$tmp/gen" "$n" > "$tmp/in"
python3 -I tests/book/ref.py -q < "$tmp/in" > "$tmp/ref"
for v in $versions; do
	"$tmp/$v" < "$tmp/small" > "$tmp/v.out" || fail "$v: status on the small input"
	cmp -s "$tmp/v.out" "$tmp/small.ref" || fail "$v: trades differ from ref.py"
	"$tmp/$v" -q < "$tmp/in" > "$tmp/v.out" || fail "$v: status on the input"
	cmp -s "$tmp/v.out" "$tmp/ref" || fail "$v: the summary differs from ref.py"
done
now() { date +%s.%N; }
echo "$n orders, $(wc -l < "$tmp/in") messages; reading and parsing alone (null): \
$(s=$(now); "$tmp/null" < "$tmp/in" > /dev/null; echo "$(now) - $s" | bc) s"
printf '%-6s %8s %12s %12s\n' version seconds "peak KB" "peak KB, 4N"
for v in $versions; do
	s=$(now)
	"$tmp/peak" "$tmp/pk" "$tmp/$v" "$v" -q < "$tmp/in" > /dev/null
	secs=$(echo "$(now) - $s" | bc)
	peak=$(cat "$tmp/pk")
	"$tmp/gen" $((4 * n)) > "$tmp/in4" || fail "gen at 4N: status"
	[ -s "$tmp/in4" ] || fail "gen at 4N printed nothing"
	"$tmp/peak" "$tmp/pk" "$tmp/$v" "$v" -q < "$tmp/in4" > /dev/null || fail "$v at 4N: status"
	peak4=$(cat "$tmp/pk")
	printf '%-6s %8.2f %12d %12d\n' "$v" "$secs" "$peak" "$peak4"
	if [ "$v" != ptr ] && [ "$peak4" -gt $((peak + peak / 4)) ]; then
		fail "$v: peak memory grows with the stream ($peak KB, then $peak4 KB)"
	fi
done
