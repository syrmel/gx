#!/bin/sh
# make libfuzz [TIME=60] [T=name]: coverage-guided fuzzing (clang's
# libFuzzer, with AddressSanitizer and UBSan) of library functions that read
# untrusted input. Each tests/libfuzz/NAME.gx has fn target(data string),
# called in-process with every input; harness.c includes the program's C. A
# crash, memory error, panic (GX_ABORT), hang over 5 s or 2 GB is a find,
# kept in fuzz-failures/libfuzz-NAME-*. The targets run side by side, TIME each. The corpus grows in
# fuzz-corpus/NAME across runs, from tests/libfuzz/NAME.seeds. Needs clang
# with libFuzzer. A find replays with: fuzz-corpus/bin/libfuzz-NAME FILE.
set -u
time=${TIME:-60}
bin=${GXC:-$(pwd)/gxc}
command -v clang > /dev/null || { echo "libfuzz: needs clang" >&2; exit 1; }
mkdir -p fuzz-corpus/bin fuzz-failures
# The targets run side by side (each is one process), their reports printed in
# the order of the targets once all are done: $tmp/NAME.out, status in NAME.st.
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "libfuzz: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
target() { # src: build and fuzz one target; the report on stdout, FAIL lines counted by the caller
	src=$1
	name=$(basename "$src" .gx)
	c=fuzz-corpus/bin/libfuzz-$name.c
	exe=fuzz-corpus/bin/libfuzz-$name
	"$bin" "$src" > "$c" || { echo "FAIL $name: gxc"; return 1; }
	libs=$(sed -n '1s/^\/\* gx-link: \(.*\) \*\/$/\1/p' "$c")
	# shellcheck disable=SC2086
	if ! clang -std=c11 -w -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
		-DGX_C="\"$(pwd)/$c\"" -o "$exe" tests/libfuzz/harness.c -lm $libs; then
		echo "FAIL $name: build"
		return 1
	fi
	mkdir -p "fuzz-corpus/$name"
	TZ=America/New_York "$exe" -max_total_time="$time" -max_len=4096 -timeout=5 -rss_limit_mb=2048 \
		-artifact_prefix="fuzz-failures/libfuzz-$name-" -print_final_stats=1 \
		"fuzz-corpus/$name" "tests/libfuzz/$name.seeds" > "fuzz-corpus/bin/libfuzz-$name.log" 2>&1
	st=$?
	runs=$(sed -n 's/^stat::number_of_executed_units: *//p' "fuzz-corpus/bin/libfuzz-$name.log")
	if [ $st = 0 ]; then
		echo "ok $name: ${runs:-?} inputs in ${time}s, corpus $(ls "fuzz-corpus/$name" | wc -l)"
	else
		echo "FAIL $name: $(grep -m1 -E 'ERROR|panic|deadly|timeout|out-of-memory' "fuzz-corpus/bin/libfuzz-$name.log")"
		grep -E 'panic:|^    #[0-9]' "fuzz-corpus/bin/libfuzz-$name.log" | head -12
		ls -t fuzz-failures/libfuzz-"$name"-* 2>/dev/null | head -1 | sed 's/^/  kept: /'
		return 1
	fi
}
names=
for src in tests/libfuzz/*.gx; do
	name=$(basename "$src" .gx)
	[ -n "${T:-}" ] && [ "$T" != "$name" ] && continue
	names="$names $name"
	(target "$src" > "$tmp/$name.out" 2>&1; echo $? > "$tmp/$name.st") &
done
wait
[ -n "$names" ] || { echo "FAIL: libfuzz: no target${T:+ named $T} in tests/libfuzz" >&2; exit 1; }
bad=0
for name in $names; do
	cat "$tmp/$name.out"
	[ "$(cat "$tmp/$name.st" 2> /dev/null)" = 0 ] || bad=$((bad + 1))
done
rmdir fuzz-failures 2>/dev/null
echo "libfuzz: $bad failed"
[ $bad = 0 ]
