#!/bin/sh
# C with one arena against G (LOG-carena.md): the alternative a C programmer
# already has. Three parts:
# (1) the originals with their allocations in one arena (carena/te_arena.h,
#     ini_dump_arena.c) print what the originals print, under ASan and UBSan,
#     with the arena freeing, poisoning and plain;
# (2) eight lifetime slips (carena/te_bugs.c and ini_bugs.c, -DBUG=1..4),
#     each tried with gcc -fanalyzer, with the sanitizers in each arena mode,
#     and unsanitized against the correct build's output: a table, printed and
#     not asserted (it depends on the C compiler); the correct builds must be
#     clean and agree;
# (3) the G form of each slip (carena/g/): gxc refuses it at the marked line
#     with the code listed here and, with its escape errors off, -P panics;
#     the one it accepts prints stale data.
# SKIPPED without the originals (fetch.sh) or without a C compiler with ASan.
# Honours GXC; CC (the analyzer, the unsanitized builds, the G forms), SANCC
# (the sanitized builds: clang if there is one, else CC); N (generated
# expressions, 3000), TEXTS (INI texts, 200) and SEED.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}
cc=${CC:-cc}
sancc=${SANCC:-$(command -v clang || echo "$cc")}
fail() { echo "FAIL: corpus carena: $*" >&2; exit 1; }
here=tests/corpus/carena

# (3) first: it needs only gxc and cc
ng=0
while read -r name code; do
	f=$here/g/$name.gx
	[ -f "$f" ] || fail "no $f"
	if [ "$code" = accepted ]; then
		"$GXC" "$f" > "$tmp/g.c" 2> "$tmp/err" || fail "$name: refused: $(head -n 1 "$tmp/err")"
		$cc -std=c11 -w -o "$tmp/g" "$tmp/g.c" -lm -lpthread || fail "$name: C"
		"$tmp/g" > "$tmp/out" || fail "$name: status $?"
		[ "$(cat "$tmp/out")" = "[aa]" ] || fail "$name: expected only the first header (stale data), got: $(cat "$tmp/out")"
	else
		! "$GXC" "$f" > /dev/null 2> "$tmp/err" || fail "$name: accepted"
		line=$(grep -n '// BUG' "$f" | cut -d: -f1)
		head -n 1 "$tmp/err" | grep -q "$name.gx:$line:.*\[$code\]" ||
			fail "$name: expected $code at line $line, got: $(head -n 1 "$tmp/err")"
		GXC_MUTATE=all "$GXC" -P "$f" > "$tmp/g.c" 2> /dev/null || fail "$name: refused by more than an escape rule"
		$cc -std=c11 -w -o "$tmp/g" "$tmp/g.c" -lm -lpthread || fail "$name: C"
		! GX_POOL_DEBUG=1 "$tmp/g" > /dev/null 2> "$tmp/err" || fail "$name: ran clean with escape errors off"
		grep -q ': panic: provenance: ' "$tmp/err" || fail "$name: no provenance panic: $(head -n 1 "$tmp/err")"
	fi
	ng=$((ng + 1))
done <<'G'
te1_tree_kept E2004
te2_table_in_pool E2005
te3_local_address E2035
te4_name_view E2005
ini1_section_view accepted
ini2_value_kept E2013
ini3_pool_per_section E2005
ini4_scratch_prev E2005
G

src=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
sh tests/corpus/fetch.sh "$src" > "$tmp/fetch.out" 2>&1 || {
	rc=$?
	cat "$tmp/fetch.out" >&2
	[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
	exec sh tests/skip.sh network "corpus carena, C (the originals are not available: tests/corpus/fetch.sh needs the network once); $ng G forms ok"
}
san='-g -fsanitize=address,undefined -fno-sanitize-recover=all'
echo 'int main(void) { return 0; }' > "$tmp/t.c"
# shellcheck disable=SC2086
if ! $sancc $san -o "$tmp/t" "$tmp/t.c" 2> /dev/null || ! "$tmp/t"; then
	exec sh tests/skip.sh asan "corpus carena, C ($sancc has no AddressSanitizer); $ng G forms ok"
fi
te=$src/tinyexpr
ini=$src/inih
# modes: the arena's reset (arena.h)
modes='free poison plain'
flag() { case $1 in free) echo -DARENA_FREE ;; poison) ;; plain) echo -DARENA_PLAIN ;; esac; }
# the stack check on whichever compiler: clang has it on already, gcc not
export ASAN_OPTIONS=detect_stack_use_after_return=1:detect_leaks=0

python3 -I tests/corpus/ref/tegen.py "$te/smoke.c" "${SEED:-1}" "${N:-3000}" "$tmp/exprs"
mkdir "$tmp/t.d"
python3 -I tests/corpus/ref/inigen.py "${SEED:-1}" "${TEXTS:-200}" "$tmp/t.d"

# (1) the arena versions against the originals
n1=0
while read -r flags; do
	# shellcheck disable=SC2086
	$cc -O1 -w -ffp-contract=off $flags -I"$te" -o "$tmp/orig" tests/corpus/ref/te_dump.c -lm || fail "te_dump ($flags)"
	"$tmp/orig" "$tmp/exprs" > "$tmp/c.out" || fail "te_dump: status $?"
	for m in $modes; do
		# shellcheck disable=SC2046,SC2086
		$sancc -O1 -w $san -ffp-contract=off -DTE_ARENA $flags $(flag "$m") -I"$te" -I"$here" -o "$tmp/arena" tests/corpus/ref/te_dump.c -lm || fail "te arena build ($m $flags)"
		"$tmp/arena" "$tmp/exprs" > "$tmp/a.out" 2> "$tmp/err" || fail "te arena ($m $flags): $(grep -m 1 ERROR "$tmp/err")"
		cmp -s "$tmp/c.out" "$tmp/a.out" || fail "te arena ($m $flags) differs from tinyexpr"
		n1=$((n1 + 1))
	done
done <<'CONFIGS'

-DTE_POW_FROM_RIGHT
-DTE_NAT_LOG
CONFIGS
for flags in '' -DINI_USE_STACK=0 -DINI_HANDLER_LINENO=1 -DINI_CALL_HANDLER_ON_NEW_SECTION=1 -DINI_ALLOW_NO_VALUE=1; do
	# shellcheck disable=SC2086
	$cc -O1 -w $flags -I"$ini" -o "$tmp/orig" tests/corpus/ref/ini_dump.c "$ini/ini.c" || fail "ini_dump ($flags)"
	for m in $modes; do
		# shellcheck disable=SC2046,SC2086
		$sancc -O1 -w $san $flags $(flag "$m") -I"$ini" -I"$here" -o "$tmp/arena" "$here/ini_dump_arena.c" "$ini/ini.c" || fail "ini arena build ($m $flags)"
		for f in "$tmp"/t.d/*.ini; do
			"$tmp/orig" "$f" > "$tmp/c.out"
			"$tmp/arena" "$f" > "$tmp/a.out" 2> "$tmp/err" || fail "ini arena ($m $flags) $(basename "$f"): $(grep -m 1 ERROR "$tmp/err")"
			cmp -s "$tmp/c.out" "$tmp/a.out" || fail "ini arena ($m $flags) on $(basename "$f") differs from inih"
		done
		n1=$((n1 + 1))
	done
done

# (2) the slips
# build NAME BUG CONFIG OUT FLAGS...
build() {
	b_name=$1 b_bug=$2 b_config=$3 b_out=$4
	shift 4
	b_cc=$cc
	case "$*" in *-fsanitize*) b_cc=$sancc ;; esac
	if [ "$b_name" = te ]; then
		# shellcheck disable=SC2086
		$b_cc -w -ffp-contract=off -DBUG="$b_bug" "$@" -I"$te" -I"$here" -o "$b_out" "$here/te_bugs.c" -lm
	else
		# shellcheck disable=SC2086
		$b_cc -w -DBUG="$b_bug" $b_config "$@" -I"$ini" -I"$here" -o "$b_out" "$here/ini_bugs.c" "$ini/ini.c"
	fi
}
# run NAME PROGRAM: its output on every input, in turn; fails with the first that fails
run() {
	if [ "$1" = te ]; then
		timeout 20 "$2" "$tmp/exprs"
	else
		for r_f in "$tmp"/t.d/*.ini; do
			timeout 20 "$2" "$r_f" || return
		done
	fi
}
# sanitized NAME PROGRAM: what the sanitizers say of it
sanitized() {
	s_st=0
	run "$1" "$2" > /dev/null 2> "$tmp/err" || s_st=$?
	[ $s_st != 0 ] || { echo -; return; }
	[ $s_st != 124 ] || { echo hangs; return; }
	k=$(sed -n 's/.*ERROR: AddressSanitizer: \([a-zA-Z0-9_-]*\).*/\1/p' "$tmp/err" | head -n 1)
	[ -n "$k" ] || ! grep -q 'runtime error' "$tmp/err" || k=UBSan
	echo "${k:-failed}"
}
# analyzed NAME BUG CONFIG: the warnings of gcc -Wall -Wextra -fanalyzer, without places
analyzed() {
	if [ "$1" = te ]; then
		a_src=$here/te_bugs.c a_i=$te
	else
		a_src=$here/ini_bugs.c a_i=$ini
	fi
	# shellcheck disable=SC2086
	$cc -std=gnu11 -O1 -Wall -Wextra -fanalyzer -DBUG="$2" $3 -I"$a_i" -I"$here" -c -o "$tmp/an.o" "$a_src" 2> "$tmp/an.err" || return 1
	sed -n 's/^[^ ]*:[0-9]*:[0-9]*: warning: //p' "$tmp/an.err" | sort
}
analyzer=1
analyzed te 0 '' > /dev/null 2>&1 || analyzer=0

printf '%-8s %-6s %-9s %-24s %-24s %-24s %s\n' bug config analyzer free poison plain output
n2=0
while read -r name config flags; do
	build "$name" 0 "$flags" "$tmp/ok" -O2 -DARENA_PLAIN || fail "$name correct build ($config)"
	run "$name" "$tmp/ok" > "$tmp/ok.out" || fail "$name correct ($config): status $?"
	for m in $modes; do
		# shellcheck disable=SC2046,SC2086
		build "$name" 0 "$flags" "$tmp/s" -O1 $san $(flag "$m") || fail "$name correct sanitized build ($config, $m)"
		run "$name" "$tmp/s" > "$tmp/s.out" 2> "$tmp/err" || fail "$name correct ($config, $m): $(grep -m 1 ERROR "$tmp/err")"
		cmp -s "$tmp/ok.out" "$tmp/s.out" || fail "$name correct ($config, $m): output differs"
	done
	[ $analyzer = 0 ] || analyzed "$name" 0 "$flags" > "$tmp/an.base"
	for bug in 1 2 3 4; do
		an=skipped
		if [ $analyzer = 1 ]; then
			analyzed "$name" "$bug" "$flags" > "$tmp/an.bug" || fail "$name $bug: analyzer build"
			an=$(comm -13 "$tmp/an.base" "$tmp/an.bug" | sed -n 's/.*\[-W\([^]]*\)\]$/\1/p' | sort -u | paste -s -d , -)
			[ -n "$an" ] || an=-
		fi
		row=
		for m in $modes; do
			# shellcheck disable=SC2046,SC2086
			build "$name" "$bug" "$flags" "$tmp/s" -O1 $san $(flag "$m") || fail "$name $bug build ($config, $m)"
			row="$row $(sanitized "$name" "$tmp/s")"
		done
		build "$name" "$bug" "$flags" "$tmp/b" -O2 -DARENA_PLAIN || fail "$name $bug build ($config)"
		st=0
		run "$name" "$tmp/b" > "$tmp/b.out" 2> /dev/null || st=$?
		if [ $st = 124 ]; then
			out=hangs
		elif [ $st != 0 ]; then
			out="status $st"
		elif cmp -s "$tmp/ok.out" "$tmp/b.out"; then
			out=right
		else
			out=wrong
		fi
		# shellcheck disable=SC2086
		set -- $row
		printf '%-8s %-6s %-9s %-24s %-24s %-24s %s\n' "$name$bug" "$config" "$an" "$1" "$2" "$3" "$out"
		n2=$((n2 + 1))
	done
done <<'RUNS'
te -
ini stack
ini heap -DINI_USE_STACK=0
RUNS
echo "corpus carena: ok ($ng G forms, $n1 arena builds against the originals, $n2 rows of slips)"
