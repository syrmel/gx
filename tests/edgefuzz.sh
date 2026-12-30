#!/bin/sh
# make edgefuzz [FILES...]  (env: PER=30 per-file site cap, SEED=1, FUZZ=0)
# Edge testing, after self-organized criticality: a system sits at its
# critical point when one small change can flip it either way, and an
# unsound rule lives where the checker's verdict flips. So test the edge,
# not the interior.
#
# Take programs gxc accepts. Change one safety token at a time: drop a
# `mut`, `into` or `keep`, unwrap a `lift(`. Each site is a probe:
#   flip      gxc now rejects: the mark was needed, the checker saw it.
#   survivor  gxc still accepts: the mark was unneeded, or a rule is too
#             lenient. A survivor is built with -P and run (GX_POOL_DEBUG,
#             then clang's AddressSanitizer): a provenance panic or a
#             memory error is an UNSOUND rule, the mutant is kept in
#             fuzz-failures/edge-*.gx and the run fails.
# The report gives the flip rate per operator: the density of the edge
# (a mark that never flips is a mark nothing checks). FUZZ=n adds n programs
# of tools/fuzz.gx (they carry marks only after tests/markup.sh).
# Skipped: programs that listen, spawn or run threads (time and ports).
# A program that already trips -P or ASan unmutated, or that doesn't build
# here (a library it links is missing), is skipped too, and counted. A mutant
# gxc accepts that -P then refuses or whose C doesn't build fails the run.
# So does a source that gives no usable program: tests/run, and with FUZZ=
# of 50 or more, under 3% of the fuzz programs; a named file that isn't
# there; no probe at all; a surviving mutant that hangs or dies by a signal
# (as a SIGSEGV) with no report; a gxc that dies by a signal on any program
# (a crash is no flip). Without clang the AddressSanitizer layer is absent,
# and the summary says so.
set -eu
bin=${GXC:-$(pwd)/gxc}
per=${PER:-30}
seed=${SEED:-1}
clang=$(command -v clang || true)
[ -x "$bin" ] || { echo "FAIL: edgefuzz: no gxc at $bin" >&2; exit 1; }
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: edgefuzz: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
mkdir -p fuzz-failures

if [ "${FUZZ:-0}" -gt 0 ]; then
	sh tools/gx -o "$tmp/fuzz" tools/fuzz.gx
	mkdir "$tmp/f"
	i=1
	while [ "$i" -le "$FUZZ" ]; do
		"$tmp/fuzz" "$i" > "$tmp/f/fuzz-$i.gx"
		GXC=$bin sh tests/markup.sh "$tmp/f/fuzz-$i.gx" || { echo "FAIL: edgefuzz: markup.sh failed on fuzz program $i" >&2; exit 1; }
		i=$((i + 1))
	done
fi
if [ $# -gt 0 ]; then srcs=$*; else srcs="tests/run/*.gx $tmp/f/*.gx"; fi

# dyn FILE: is the program, built with -P, caught doing something unsafe?
# prints "bad", "ok", or "nobuild" (-P refuses it, or the C doesn't build)
dyn() {
	"$bin" -P "$1" > "$tmp/d.c" 2> /dev/null || { echo nobuild; return; }
	libs=$(sed -n '1s|^/\* gx-link:\(.*\) \*/$|\1|p' "$tmp/d.c")
	# shellcheck disable=SC2086
	if ! cc -std=c11 -w -o "$tmp/d" "$tmp/d.c" $libs -lm -lpthread 2> /dev/null; then echo nobuild; return; fi
	rc=0
	GX_POOL_DEBUG=1 timeout 10 "$tmp/d" > /dev/null 2> "$tmp/derr" < /dev/null || rc=$?
	if grep -q ': panic: provenance: ' "$tmp/derr"; then echo bad; return; fi
	# a hang (124) or a fatal signal but SIGABRT (a gx panic aborts) with no report is no clean run
	case $rc in 124 | 132 | 135 | 136 | 139) echo bad; return ;; esac
	# shellcheck disable=SC2086
	if [ -n "$clang" ] && clang -std=c11 -w -g -fsanitize=address -o "$tmp/da" "$tmp/d.c" $libs -lm -lpthread 2> /dev/null; then
		rc=0
		ASAN_OPTIONS=detect_leaks=0 timeout 10 "$tmp/da" > /dev/null 2> "$tmp/derr" < /dev/null || rc=$?
		if grep -q 'ERROR: AddressSanitizer' "$tmp/derr"; then echo bad; return; fi
		case $rc in 124) echo bad; return ;; esac
	fi
	echo ok
}

# sites FILE: "op line occurrence" for every probe, in source order, then
# thinned to at most $per by a seeded shuffle
sites() {
	awk -v per="$per" -v seed="$seed" '
	function scan(op, re,   s, k, n) {
		s = $0; k = 0
		while (match(s, re)) { k++; n++; print op, NR, k; s = substr(s, RSTART + RLENGTH) }
	}
	/^[ \t]*\/\// { next }
	{ scan("mut", "(^|[ (,])mut [a-z_&\\[]"); scan("into", "(^|[ (,])into [a-z_]"); scan("keep", "(^|[ (,])keep [a-z_&m\\[]"); scan("lift", "lift\\(") }
	' "$1" | awk -v per="$per" -v seed="$seed" 'BEGIN { srand(seed) } { r[NR] = $0 } END {
		for (i = 1; i <= NR; i++) idx[i] = i
		for (i = NR; i > 1; i--) { j = int(rand() * i) + 1; t = idx[i]; idx[i] = idx[j]; idx[j] = t }
		m = NR < per ? NR : per
		for (i = 1; i <= m; i++) print r[idx[i]] }'
}

# mutate FILE OP LINE OCC > mutant
mutate() {
	awk -v op="$2" -v ln="$3" -v occ="$4" '
	NR == ln {
		re = op == "lift" ? "lift\\(" : "(^|[ (,])" op " [a-z_&m\\[]"
		s = $0; out = ""; k = 0
		while (match(s, re)) {
			k++
			if (k == occ) {
				if (op == "lift") m = "("
				else { m = substr(s, RSTART, RLENGTH); sub(op " ", "", m) }
				out = out substr(s, 1, RSTART - 1) m; s = substr(s, RSTART + RLENGTH); break
			}
			out = out substr(s, 1, RSTART + RLENGTH - 1); s = substr(s, RSTART + RLENGTH)
		}
		print out s; next
	}
	{ print }' "$1"
}

: > "$tmp/stats" # op verdict
files=0 nfuzz=0 nskip=0
for f in $srcs; do
	if [ ! -f "$f" ]; then
		[ $# -eq 0 ] || { echo "FAIL: edgefuzz: no file $f" >&2; exit 1; } # (a glob that matched nothing is fine)
		continue
	fi
	grep -q 'listen\|spawn\|parallel\|taskgroup' "$f" && continue
	rc=0
	"$bin" "$f" > /dev/null 2>&1 || rc=$?
	[ "$rc" -lt 124 ] || { echo "FAIL: edgefuzz: gxc died (status $rc) on $f" >&2; exit 1; }
	[ "$rc" -eq 0 ] || continue # the accept side only
	[ "$(dyn "$f")" = ok ] || { nskip=$((nskip + 1)); continue; }
	files=$((files + 1))
	case $f in "$tmp"/f/*) nfuzz=$((nfuzz + 1)) ;; esac
	sites "$f" | while read -r op ln occ; do
		mutate "$f" "$op" "$ln" "$occ" > "$tmp/m.gx"
		cmp -s "$f" "$tmp/m.gx" && continue
		rc=0
		"$bin" "$tmp/m.gx" > /dev/null 2>&1 || rc=$?
		if [ "$rc" -ge 124 ]; then # a crash of gxc is no flip
			cp "$tmp/m.gx" "fuzz-failures/edge-gxccrash-$(basename "$f" .gx)-$op-$ln.gx"
			echo "$op gxccrash" >> "$tmp/stats"
			echo "GXC DIED (status $rc): $f: $op at line $ln (kept in fuzz-failures/)" >&2
			continue
		fi
		if [ "$rc" -ne 0 ]; then
			echo "$op flip" >> "$tmp/stats"
			continue
		fi
		out=fuzz-failures/edge-$(basename "$f" .gx)-$op-$ln.gx
		case $(dyn "$tmp/m.gx") in
		bad)
			cp "$tmp/m.gx" "$out"
			echo "$op unsound" >> "$tmp/stats"
			echo "UNSOUND: $f: $op at line $ln accepted, and unsafe when run (kept: $out)" >&2
			;;
		ok) echo "$op survivor" >> "$tmp/stats" ;;
		*)
			cp "$tmp/m.gx" "$out"
			echo "$op broken" >> "$tmp/stats"
			echo "BROKEN: $f: $op at line $ln accepted, and then -P refuses it or its C doesn't build (kept: $out)" >&2
			;;
		esac
	done
done

echo "edgefuzz: $files programs ($nfuzz of them from the fuzzer, $nskip skipped as unsafe or unbuildable unmutated), per operator (sites, flip rate = the edge's density):"
for op in mut into keep lift; do
	awk -v op="$op" '$1 == op { n++; if ($2 == "flip") f++; if ($2 == "unsound") u++ }
		END { printf "  %-5s %4d sites, %5.1f%% flip, %d survivors run clean, %d unsound\n", op, n, n ? 100 * f / n : 0, n - f - u, u }' "$tmp/stats"
done
if grep -q ' unsound' "$tmp/stats"; then
	echo "FAIL: edgefuzz: an accepted mutant is unsafe: a rule the checker lacks (see above)" >&2
	exit 1
fi
if grep -q ' gxccrash' "$tmp/stats"; then
	echo "FAIL: edgefuzz: gxc died on a mutant (see above)" >&2
	exit 1
fi
if grep -q ' broken' "$tmp/stats"; then
	echo "FAIL: edgefuzz: gxc accepts a mutant and then can't build it (see above)" >&2
	exit 1
fi
if [ $# -gt 0 ]; then
	[ "$files" -gt 0 ] || { echo "FAIL: edgefuzz: no program was usable" >&2; exit 1; }
else
	[ $((files - nfuzz)) -gt 0 ] || { echo "FAIL: edgefuzz: no tests/run program was usable" >&2; exit 1; }
	if [ "${FUZZ:-0}" -gt 0 ]; then
		if [ "$nfuzz" -eq 0 ] || { [ "$FUZZ" -ge 50 ] && [ $((nfuzz * 100)) -lt $((FUZZ * 3)) ]; }; then
			echo "FAIL: edgefuzz: only $nfuzz of $FUZZ fuzz programs were usable: the generator or markup.sh broke" >&2
			exit 1
		fi
	fi
fi
[ -s "$tmp/stats" ] || { echo "FAIL: edgefuzz: no probe ran: no site to mutate in $files programs" >&2; exit 1; }
echo "edgefuzz ok: $files programs, $nfuzz from the fuzzer$([ -n "$clang" ] || echo '; NO AddressSanitizer layer: no clang')"
