#!/bin/sh
# usage: tests/e2e.sh [-u]
# Compiles tests/run/*.gx (or $E2E_DIR/*.gx; gxc gets $GXCFLAGS) to C, builds with $CC (and $TCC, $CLANG if set) linking the
# program's #link libraries, runs the binary with the words of NAME.args (if
# present) as arguments.
# Normal tests: exit 0, stdout must match .out.
# *_panic.gx: exit status must be exactly 2, stderr must match .err.
# E2E_PRE="cmd args" runs every program under that command (valgrind).
# E2E_STD=c99 builds with that -std (default c11).
# E2E_SKIP="name ..." leaves those programs out (a sanitizer takes SIGSEGV for
# itself, so the stack overflow tests can't run under one).
# E2E_KNOWN=file: programs expected to fail (tests/known.macos, the default on
# macOS): reported, not counted; one that passes is a failure.
# Fails if no program ran (an empty directory, or E2E_SKIP leaving none).
# Programs run $JOBS at a time (default: one per CPU); the report comes out in
# file order. (tests/e2e.sh --one SRC is a worker: it reports into $E2E_TMP.)
set -eu
bin=${GXC:-./gxc}
cc=${CC:-cc}
tcc=${TCC:-}
clang=${CLANG:-}
gxcflags=${GXCFLAGS:-}
dir=${E2E_DIR:-tests/run}
update=0
if [ "${1:-}" = -u ]; then update=1; fi
pass=0
fail=0
known=0
list=${E2E_KNOWN-}
[ -n "${E2E_KNOWN+set}" ] || [ "$(uname)" != Darwin ] || list=tests/known.macos
. tests/lib.sh
# "// e2e: a network namespace of its own" in a test: run it under unshare -rn
# (loopback up) where that is allowed. cores.gx: many short loopback
# connections; where the namespace tracks them, runs close together fill the
# conntrack table and new SYNs are dropped. A fresh namespace tracks nothing
netns=0
if command -v unshare > /dev/null && command -v ip > /dev/null &&
	unshare -rn sh -c 'ip link set lo up' 2> /dev/null; then
	netns=1
fi

run_one() { # src exe
	args=
	if [ -f "${1%.gx}.args" ]; then args=$(cat "${1%.gx}.args"); fi
	pre=${E2E_PRE:-} # (split on purpose: a command and its arguments, or nothing)
	if [ $netns = 1 ] && grep -q '^// e2e: a network namespace of its own' "$1"; then
		pre="unshare -rn sh tests/netns.sh $pre"
	fi
	input=${1%.gx}.in
	[ -f "$input" ] || input=/dev/null
	case $1 in
	*_panic.gx)
		# shellcheck disable=SC2086
		if got=$(lim $pre "$2" $args < "$input" 2>&1 >/dev/null); then st=0; else st=$?; fi
		if [ "$st" -eq 124 ]; then
			echo "FAIL (time limit, ${LIMIT:-60} s): $1"
			fail=$((fail + 1))
		elif [ "$st" -ne 2 ]; then
			echo "FAIL (expected panic exit status 2, got $st): $1"
			fail=$((fail + 1))
		else
			check "$1" "${1%.gx}.err" "$got"
		fi ;;
	*)
		# shellcheck disable=SC2086
		if got=$(lim $pre "$2" $args < "$input"); then st=0; else st=$?; fi
		if [ "$st" -eq 0 ]; then
			check "$1" "${1%.gx}.out" "$got"
		elif [ "$st" -eq 124 ]; then
			echo "FAIL (time limit, ${LIMIT:-60} s): $1"
			fail=$((fail + 1))
		else
			echo "FAIL (exit status $st): $1"
			fail=$((fail + 1))
		fi ;;
	esac
}

one() { # src: compile, build and run one program
	src=$1
	name=$(basename "$src" .gx)
	case " ${E2E_SKIP:-} " in *" $name "*)
		echo "skip (E2E_SKIP): $src"
		return ;;
	esac
	# shellcheck disable=SC2086
	if ! "$bin" $gxcflags "$src" > "$tmp/$name.c"; then
		echo "FAIL (gxc): $src"
		fail=$((fail + 1))
		return
	fi
	if ! head -n 1 "$tmp/$name.c" | grep -q '^/\* gx-link:.* \*/$'; then
		echo "FAIL (no gx-link line): $src"
		fail=$((fail + 1))
		return
	fi
	libs=$(sed -n '1s|^/\* gx-link:\(.*\) \*/$|\1|p' "$tmp/$name.c")
	case $cc in *tcc*) # tcc: no threads
		if grep -q '^#define GXR_THREADS 1' "$tmp/$name.c"; then
			echo "skip (threads: not with tcc): $src"
			return
		fi
		if grep -q '^// e2e: needs the pool of blocks' "$src"; then # tcc runs it in place: tests/blocking.sh
			echo "skip (blocks: tcc runs the calls in place): $src"
			return
		fi
	esac
	# shellcheck disable=SC2086
	if ! $cc -std=${E2E_STD:-c11} -pedantic -Wall -Wextra -Werror -o "$tmp/$name" "$tmp/$name.c" $libs; then
		echo "FAIL (cc rejected generated C: a gxc bug): $src"
		fail=$((fail + 1))
		return
	fi
	run_one "$src" "$tmp/$name"
	if [ -n "$tcc" ] && ! grep -q '^#define GXR_THREADS 1' "$tmp/$name.c" && ! grep -q '^// e2e: needs the pool of blocks' "$src"; then # tcc: no threads, and blocks runs in place (tests/blocking.sh)
		# shellcheck disable=SC2086
		if ! $tcc -Wall -Werror -o "$tmp/$name.tcc" "$tmp/$name.c" $libs; then
			echo "FAIL (tcc rejected generated C): $src"
			fail=$((fail + 1))
			return
		fi
		run_one "$src" "$tmp/$name.tcc"
	fi
	if [ -n "$clang" ]; then
		# shellcheck disable=SC2086
		if ! $clang -std=${E2E_STD:-c11} -pedantic -Wall -Wextra -Werror -o "$tmp/$name.clang" "$tmp/$name.c" $libs; then
			echo "FAIL (clang rejected generated C): $src"
			fail=$((fail + 1))
			return
		fi
		run_one "$src" "$tmp/$name.clang"
	fi
}

if [ "${1:-}" = --one ]; then
	tmp=$E2E_TMP update=$E2E_UPDATE
	name=$(basename "$2" .gx)
	one "$2" > "$tmp/$name.log" 2>&1
	echo "$pass $fail" > "$tmp/$name.n"
	exit 0
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export E2E_TMP="$tmp" E2E_UPDATE="$update"
for src in "$dir"/*.gx; do
	[ -e "$src" ] && echo "$src"
done | xargs -P "$(njobs)" -n 1 sh "$0" --one || true # a worker that died: below
for src in "$dir"/*.gx; do
	[ -e "$src" ] || continue
	name=$(basename "$src" .gx)
	listed=0
	[ -z "$list" ] || ! grep -q "^$name	" "$list" || listed=1
	if [ $listed = 1 ]; then
		sed 's/^FAIL/known failure/' "$tmp/$name.log" 2>/dev/null || true
	else
		cat "$tmp/$name.log" 2>/dev/null || true
	fi
	if [ -f "$tmp/$name.n" ]; then
		read -r p f < "$tmp/$name.n"
		if [ $listed = 1 ] && [ "$f" -gt 0 ]; then
			known=$((known + 1))
		elif [ $listed = 1 ] && [ "$p" -gt 0 ]; then
			echo "FAIL (passes, but is listed in $list): $src"
			fail=$((fail + 1))
		else
			pass=$((pass + p)) fail=$((fail + f))
		fi
	else
		echo "FAIL (worker died): $src"
		fail=$((fail + 1))
	fi
done
echo "e2e: pass=$pass fail=$fail$([ $known = 0 ] || echo " known=$known")"
if [ "$update" = 0 ] && [ $((pass + fail)) -eq 0 ]; then
	echo "FAIL: e2e: no program ran from $dir" >&2
	exit 1
fi
[ "$fail" -eq 0 ]
