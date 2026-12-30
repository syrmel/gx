#!/bin/sh
# make check-csv [N=2000] [SEED=1]: lib/csv against Python's csv module:
# valid and damaged tables read the same way, the writer's bytes the same,
# and the reader agrees when its input arrives a few bytes at a time (what
# each check is: the top of tests/csv/diff.py). Needs python3.
set -eu
command -v python3 > /dev/null || { echo "check-csv: needs python3" >&2; exit 1; }
export GXC=${GXC:-$(pwd)/gxc}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sh tools/gx -o "$tmp/tool" tests/csv/tool.gx
[ "${N:-2000}" -ge 1 ] || { echo "FAIL: check-csv: N=$N: nothing to compare" >&2; exit 1; }
python3 -I tests/csv/diff.py "${SEED:-1}" "${N:-2000}" "$tmp" "$tmp/tool"

# memory: one record per pool keeps it flat however long the input, and a quote
# that never closes costs a bounded amount (max_record, 16 MiB, not the input)
sh tools/gx -o "$tmp/count" tests/csv/count.gx
bytes() { # "644.2 KB" -> bytes
	awk -v v="$1" -v u="$2" 'BEGIN { m = (u == "KB") ? 1024 : (u == "MB") ? 1048576 : (u == "GB") ? 1073741824 : 1; printf "%d\n", v * m }'
}
peak() { # peak of the arenas and owners, in bytes, from GX_STATS' line
	set -- $(sed -n 's/^gx: memory: peak \([0-9.]*\) \([A-Za-z]*\) in arenas.*/\1 \2/p' "$1")
	[ $# -eq 2 ] || { echo "FAIL: check-csv: no GX_STATS memory line: the memory checks would look at nothing" >&2; exit 1; }
	bytes "$1" "$2"
}
peaks=
for rows in 20000 400000; do
	awk -v n=$rows 'BEGIN { for (i = 0; i < n; i++) printf "%d,\"name \"\"%d\"\"\",x\n", i, i }' > "$tmp/rows.csv"
	GX_STATS=1 "$tmp/count" < "$tmp/rows.csv" > "$tmp/out" 2> "$tmp/stats"
	grep -q "^$rows records, $((rows * 3)) fields\$" "$tmp/out" || { echo "FAIL: check-csv: $rows rows: $(cat "$tmp/out")" >&2; exit 1; }
	peaks="$peaks $(peak "$tmp/stats")"
done
set -- $peaks
[ "$2" -le $(($1 + $1 / 4 + 65536)) ] || { echo "FAIL: check-csv: memory grows with the input: $1 bytes at 20000 records, $2 at 400000" >&2; exit 1; }
{ echo '"start'; yes 'abcdefghij,klmnopqrst' | head -c 60000000; } > "$tmp/open.csv"
st=0
GX_STATS=1 "$tmp/count" < "$tmp/open.csv" > "$tmp/out" 2> "$tmp/stats" || st=$?
[ $st -eq 1 ] && grep -q '^error: record 1 (line 1): longer than 16777216 bytes$' "$tmp/out" ||
	{ echo "FAIL: check-csv: a quote left open: status $st, $(cat "$tmp/out")" >&2; exit 1; }
p=$(peak "$tmp/stats")
[ "$p" -le 134217728 ] || { echo "FAIL: check-csv: a quote left open held $p bytes (limit 128 MiB for max_record 16 MiB)" >&2; exit 1; }
echo "check-csv: memory flat ($1 and $2 bytes at 20000 and 400000 records); a quote left open stopped at $((p / 1048576)) MiB"
