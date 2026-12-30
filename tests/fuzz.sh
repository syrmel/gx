#!/bin/sh
# make fuzz [N=2000] [FROM=1]: tools/fuzz.gx programs for seeds FROM..FROM+N-1.
# Every program gxc accepts is built with clang's AddressSanitizer and run;
# any memory error is an escape the checker missed: the program is kept in
# fuzz-failures/ and the run fails. Needs clang with sanitizer runtimes.
# gxc gets $GXCFLAGS, by default -P: a store that outlives its pool panics
# where it happens (fuzz-failures/seed-N.prov), even if nothing reads it
# later; GXCFLAGS= turns that off. Pools are really freed (no
# GX_POOL_DEBUG), so ASan still sees reads of freed pools.
# A run of 10 programs or more fails if under MINOK percent (default 3) are
# accepted: it would be checking nothing. It also fails if the verdicts don't
# add up to the programs asked for (a worker died). Needs python3 (tests/markup.sh).
set -eu
command -v python3 > /dev/null || { echo "fuzz: needs python3 (tests/markup.sh)" >&2; exit 1; }
n=${N:-2000}
from=${FROM:-1}
export GXC=${GXC:-$(pwd)/gxc}
export GXCFLAGS="${GXCFLAGS--P}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sh tools/gx -o "$tmp/fuzz" tools/fuzz.gx
mkdir -p fuzz-failures
cat > "$tmp/one.sh" <<'W'
# one.sh TMP SEED: generate, check, and if accepted build with ASan and run
tmp=$1
d=$tmp/$2
mkdir "$d"
trap 'rm -rf "$d"' EXIT # keep /tmp small: only verdicts (and fuzz-failures/) stay
if ! "$tmp/fuzz" "$2" > "$d/p.gx"; then
	echo "generator failed: seed $2"
	echo bad >> "$tmp/verdicts"
	exit 0
fi
GXC=$GXC sh tests/markup.sh "$d/p.gx" # the generator writes no marks: the checker's notes give them
# shellcheck disable=SC2086
if ! "$GXC" $GXCFLAGS "$d/p.gx" > "$d/p.c" 2> "$d/err"; then
	if ! grep -q ': error: ' "$d/err"; then
		cp "$d/p.gx" "fuzz-failures/crash-$2.gx"
		echo "gxc crashed: seed $2"
		echo bad >> "$tmp/verdicts"
	else
		echo rejected >> "$tmp/verdicts"
	fi
	exit 0
fi
if ! clang -std=c11 -w -g -fsanitize=address,undefined -fno-sanitize-recover=all -o "$d/p" "$d/p.c" 2> "$d/cc"; then
	cp "$d/p.gx" "fuzz-failures/cc-$2.gx"
	echo "C compile failed: seed $2"
	echo bad >> "$tmp/verdicts"
	exit 0
fi
. tests/lib.sh
if ! ASAN_OPTIONS=detect_leaks=0 lim "$d/p" > "$d/out" 2> "$d/run"; then
	cp "$d/p.gx" "fuzz-failures/seed-$2.gx"
	if grep -q '^TIME LIMIT' "$d/run"; then
		echo "HANG: seed $2 (fuzz-failures/seed-$2.gx)"
		echo bad >> "$tmp/verdicts"
		exit 0
	fi
	if grep -q ': panic: provenance: ' "$d/run"; then # gxc -P caught the store
		cp "$d/run" "fuzz-failures/seed-$2.prov"
		echo "ESCAPE (provenance): seed $2 (fuzz-failures/seed-$2.gx)"
		echo bad >> "$tmp/verdicts"
		exit 0
	fi
	cp "$d/run" "fuzz-failures/seed-$2.asan"
	echo "MEMORY ERROR: seed $2 (fuzz-failures/seed-$2.gx)"
	echo bad >> "$tmp/verdicts"
	exit 0
fi
echo ok >> "$tmp/verdicts"
W
: > "$tmp/verdicts"
export GXC
seq "$from" $((from + n - 1)) | xargs -P "$(nproc 2>/dev/null || echo 4)" -n 1 sh "$tmp/one.sh" "$tmp"
ok=$(grep -c '^ok$' "$tmp/verdicts" || true)
rejected=$(grep -c '^rejected$' "$tmp/verdicts" || true)
bad=$(grep -c '^bad$' "$tmp/verdicts" || true)
echo "fuzz: $n programs: $ok accepted and memory-safe, $rejected rejected by gxc, $bad failures"
rmdir fuzz-failures 2>/dev/null || true
if [ $((ok + rejected + bad)) -ne "$n" ]; then
	echo "FAIL: fuzz: $((ok + rejected + bad)) verdicts for $n programs: a worker died"
	exit 1
fi
if [ "$n" -ge 10 ] && [ $((ok * 100)) -lt $((n * ${MINOK:-3})) ]; then
	echo "FAIL: fuzz: only $ok of $n programs accepted (under ${MINOK:-3}%): the generator, markup.sh or gxc broke"
	exit 1
fi
[ "$bad" -eq 0 ]
