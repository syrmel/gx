#!/bin/sh
# make check-selfhost [NEW=compiler] [REF=./gxc] [FUZZ=200]: run two gxc
# binaries on every .gx file in the tree and FUZZ generated programs, in
# every mode (-t -p -c -f -i, C output, -n), and require the same
# stdout, stderr and exit status from both. For a gxc written in G,
# this is the specification: byte-identical behaviour. Until then it checks
# gxc built by different C compilers (NEW defaults to ./gxc-tcc).
set -eu
ref=${REF:-./gxc}
new=${NEW:-./gxc-tcc}
fuzz=${FUZZ:-200}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
[ -x "$ref" ] && [ -x "$new" ] || { echo "check-selfhost: need $ref and $new" >&2; exit 1; }
GXC=$ref sh tools/gx -o "$tmp/fuzzer" tools/fuzz.gx
mkdir "$tmp/fuzz"
i=1
while [ "$i" -le "$fuzz" ]; do
	"$tmp/fuzzer" "$i" > "$tmp/fuzz/f$i.gx"
	i=$((i + 1))
done
find . \( -path ./nightly -o -path ./fuzz-failures \) -prune -o -name '*.gx' -print | sort > "$tmp/files"
ls "$tmp"/fuzz/*.gx >> "$tmp/files" 2>/dev/null || true
runs=0
bad=0
crashed=0
one() { # label args...
	label=$1
	shift
	st=0
	"$ref" "$@" > "$tmp/r.out" 2> "$tmp/r.err" || st=$?
	echo "exit $st" >> "$tmp/r.err"
	rst=$st
	st=0
	"$new" "$@" > "$tmp/n.out" 2> "$tmp/n.err" || st=$?
	echo "exit $st" >> "$tmp/n.err"
	runs=$((runs + 1))
	if [ "$rst" -ge 128 ] || [ "$st" -ge 128 ]; then # a signal: a crash, even if both agree
		crashed=$((crashed + 1))
		if [ "$crashed" -le 5 ]; then echo "CRASHED: $label (exit $rst / $st)"; fi
	fi
	if ! cmp -s "$tmp/r.out" "$tmp/n.out" || ! cmp -s "$tmp/r.err" "$tmp/n.err"; then
		bad=$((bad + 1))
		if [ "$bad" -le 5 ]; then
			echo "DIFFERS: $label"
			diff "$tmp/r.out" "$tmp/n.out" | head -5 || true
			diff "$tmp/r.err" "$tmp/n.err" | head -5 || true
		fi
	fi
}
while read -r f; do
	for m in -t -p -c -f -i; do
		one "$m $f" "$m" "$f"
	done
	one "C $f" "$f"
	one "-n $f" -n /elsewhere/x.gx -i "$f"
done < "$tmp/files"
echo "check-selfhost: $runs runs over $(wc -l < "$tmp/files") files: $bad differ, $crashed crashed ($new vs $ref)"
[ "$bad" -eq 0 ] && [ "$crashed" -eq 0 ]
