#!/bin/sh
# inih.gx against inih itself, two ways: (1) inih's own tests: the port's
# unittest.gx, for every configuration the original's tests/unittest.sh
# builds, prints what the baseline_*.txt of the original's repository holds
# (not the two that test the C allocator hooks and a FILE error, which have no
# port); (2) a differential test: generated INI texts (ref/inigen.py) through
# the original built from ini.c and ini.h (ref/ini_dump.c, with each
# configuration's -D flags) and through the port, outputs and error numbers
# equal. The originals are fetched by tests/corpus/fetch.sh into
# $CORPUS_DIR (default $TMPDIR/corpus-src); with no network and no copy this
# says SKIPPED. Honours GXC and CC; N (texts per configuration, 200) and SEED.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
cc=${CC:-cc}
fail() { echo "FAIL: corpus inih: $*" >&2; exit 1; }
src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	exec sh tests/skip.sh network "corpus inih: the originals are not available (tests/corpus/fetch.sh needs the network once)"
}
orig=$src/inih
sh tools/gx -o "$tmp/unittest" tests/corpus/inih/unittest.gx || fail "build"
. tests/corpus/rustlib.sh
ports=$tmp/unittest
[ -z "$rustbin" ] || ports="$ports $rustbin/ini_unittest"

# (1) the original's own tests
n1=0
for v in multi multi_max_line single disallow_inline_comments stop_on_first_error handler_lineno string heap heap_max_line \
	heap_realloc heap_realloc_max_line heap_string call_handler_on_new_section allow_no_value; do
	for p in $ports; do
		"$p" "$v" "$orig/tests" > "$tmp/out" 2>&1 || fail "$(basename "$p") $v: status $?"
		cmp -s "$tmp/out" "$orig/tests/baseline_$v.txt" || {
			diff "$tmp/out" "$orig/tests/baseline_$v.txt" | head -n 10 >&2
			fail "$(basename "$p") $v differs from baseline_$v.txt"
		}
		n1=$((n1 + 1))
	done
done

# (2) differential: configuration (the port's name, the original's flags)
mkdir "$tmp/t"
python3 tests/corpus/ref/inigen.py "${SEED:-1}" "${N:-200}" "$tmp/t"
n2=0
while read -r v flags; do
	$cc -O1 -w $flags -I"$orig" -o "$tmp/ini_dump" tests/corpus/ref/ini_dump.c "$orig/ini.c" || fail "oracle build ($flags)"
	for f in "$tmp"/t/*.ini; do
		"$tmp/ini_dump" "$f" > "$tmp/c.out"
		for p in $ports; do
			"$p" dump "$v" "$f" > "$tmp/g.out" 2>&1 || fail "$(basename "$p") ($v) on $(basename "$f"): $(head -n 3 "$tmp/g.out")"
			cmp -s "$tmp/c.out" "$tmp/g.out" || {
				diff "$tmp/c.out" "$tmp/g.out" | head -n 10 >&2
				fail "$(basename "$p"), $v ($flags) on $(basename "$f") (SEED=${SEED:-1}) differs from inih"
			}
			n2=$((n2 + 1))
		done
	done
done <<'CONFIGS'
multi
multi_max_line -DINI_MAX_LINE=20
single -DINI_ALLOW_MULTILINE=0
disallow_inline_comments -DINI_ALLOW_INLINE_COMMENTS=0
stop_on_first_error -DINI_STOP_ON_FIRST_ERROR=1
handler_lineno -DINI_HANDLER_LINENO=1
heap -DINI_USE_STACK=0
heap_max_line -DINI_USE_STACK=0 -DINI_MAX_LINE=20 -DINI_INITIAL_ALLOC=20
heap_realloc -DINI_USE_STACK=0 -DINI_ALLOW_REALLOC=1 -DINI_INITIAL_ALLOC=5
heap_realloc_max_line -DINI_USE_STACK=0 -DINI_MAX_LINE=20 -DINI_ALLOW_REALLOC=1 -DINI_INITIAL_ALLOC=5
call_handler_on_new_section -DINI_CALL_HANDLER_ON_NEW_SECTION=1
allow_no_value -DINI_ALLOW_NO_VALUE=1
CONFIGS
# (3) the benchmark mode, on all the texts as one
cat "$tmp"/t/*.ini > "$tmp/all.ini"
$cc -O1 -w -I"$orig" -o "$tmp/ini_dump" tests/corpus/ref/ini_dump.c "$orig/ini.c" || fail "oracle build"
"$tmp/ini_dump" bench 3 "$tmp/all.ini" > "$tmp/c.out"
for p in $ports; do
	"$p" bench 3 "$tmp/all.ini" > "$tmp/g.out" || fail "$(basename "$p") bench: status $?"
	cmp -s "$tmp/c.out" "$tmp/g.out" || fail "$(basename "$p") bench: $(cat "$tmp/g.out") against $(cat "$tmp/c.out")"
done
echo "corpus inih: ok ($n1 baselines, $n2 differential runs)"
