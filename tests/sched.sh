#!/bin/sh
# usage: tests/sched.sh   (make check-sched; SEEDS=n, default 20)
# Randomized task scheduling: every tests/run program that uses tasks is run
# once as usual (FIFO), then with GX_SCHED_SEED=1..n, where the scheduler
# runs a random ready task and tasks yield at random after channel sends,
# receives and spawns. Each run must exit as the FIFO run did and print the
# same lines, in any order (what tasks print interleaves; nothing may be lost,
# repeated, deadlock or crash). A seed that fails replays: GX_SCHED_SEED=n.
# tests/run/NAME.sched, if there, holds sed expressions that blank out what
# legitimately depends on the order (which worker took a job, a count read
# while others still run), for the runs being compared. Built with nowait's
# backstop (-DGXR_CHECK_NOWAIT): a task switch inside a nowait function or
# block panics, and the end checks it does on one built past the checker.
# A program that names tasks and doesn't build fails the run, as does a run
# with no task program.
# Programs run $JOBS at a time (default: one per CPU). (sched.sh --one SRC is
# a worker: it reports into $SCHED_TMP.)
set -u
bin=${GXC:-./gxc}
seeds=${SEEDS:-20}
. tests/lib.sh

# a program that names tasks must build: skipped, it would pass unlooked at
nobuild() { # src errors: the worker's report
	if grep -q -E 'spawn|taskgroup|parallel\(' "$1"; then
		echo "FAIL: $1 doesn't build: $(head -1 "$2")"
		echo "0 1"
	fi
}

one() { # src: prints "runs failures" last, nothing if it has no tasks
	src=$1
	name=$(basename "$src" .gx)
	t=$tmp/$name
	mkdir "$t"
	"$bin" "$src" > "$t/p.c" 2> "$t/err" || { nobuild "$src" "$t/err"; return; }
	grep -q 'gxr_spawn(' "$t/p.c" || return
	libs=$(head -1 "$t/p.c" | sed -n 's,^/\* gx-link: *\(.*\) \*/$,\1,p')
	# shellcheck disable=SC2086
	cc -std=c11 -w -g -DGXR_CHECK_NOWAIT -o "$t/p" "$t/p.c" $libs -lm -lpthread 2> "$t/err" ||
		{ nobuild "$src" "$t/err"; return; }
	args=""
	[ -f "tests/run/$name.args" ] && args=$(cat "tests/run/$name.args")
	run() { # into $1: the sorted lines and the exit status
		# shellcheck disable=SC2086
		timeout $((20 * ${LIMIT_SCALE:-1})) "$t/p" $args < /dev/null > "$t/raw" 2>&1
		echo "exit $?" >> "$t/raw"
		sed 's,/tmp/[^ :]*,TMP,g' "$t/raw" > "$t/norm"
		if [ -f "tests/run/$name.sched" ]; then
			sed -f "tests/run/$name.sched" "$t/norm" | sort > "$1"
		else
			sort "$t/norm" > "$1"
		fi
	}
	run "$t/want"
	runs=0 bad=0
	s=1
	while [ "$s" -le "$seeds" ]; do
		GX_SCHED_SEED=$s run "$t/got"
		runs=$((runs + 1))
		if ! cmp -s "$t/want" "$t/got"; then
			echo "FAIL: $src with GX_SCHED_SEED=$s: $(diff "$t/want" "$t/got" | grep '^[<>]' | head -2 | tr '\n' ' ')"
			bad=1
			break
		fi
		s=$((s + 1))
	done
	echo "$runs $bad"
}

if [ "${1:-}" = --one ]; then
	tmp=$SCHED_TMP
	one "$2" > "$tmp/$(basename "$2" .gx).log" 2>&1
	rm -rf "${tmp:?}/$(basename "$2" .gx)"
	exit 0
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export SCHED_TMP="$tmp" SEEDS="$seeds"
for src in tests/run/*.gx; do echo "$src"; done | xargs -P "$(njobs)" -n 1 sh "$0" --one || true
progs=0 runs=0 bad=0
for src in tests/run/*.gx; do
	log=$tmp/$(basename "$src" .gx).log
	[ -s "$log" ] || continue # no tasks (or it didn't build: e2e's job)
	sed '$d' "$log"
	read -r r b <<EOF
$(tail -n 1 "$log")
EOF
	case "$r $b" in
	*[!0-9\ ]* | " "*) echo "FAIL: $src (the worker died)"; r=0 b=1 ;;
	esac
	progs=$((progs + 1)) runs=$((runs + r)) bad=$((bad + b))
done
if [ "$progs" -eq 0 ]; then
	echo "FAIL: sched: no program with tasks ran" >&2
	exit 1
fi
# nowait's backstop, tripped on purpose: a nowait function that yields, let
# past the checker (GXC_MUTATE_MARKS=nowait), must panic when built with it
cat > "$tmp/trip.gx" <<'P'
nowait fn bad() {
	yield() // another task is ready: the scheduler switches
}

fn other() {
	println("other")
}

fn main() {
	taskgroup {
		spawn other()
		bad()
	}
	println("not reached")
}
P
GXC_MUTATE_MARKS=nowait "$bin" "$tmp/trip.gx" > "$tmp/trip.c" 2> /dev/null &&
	cc -std=c11 -w -DGXR_CHECK_NOWAIT -o "$tmp/trip" "$tmp/trip.c" -lm 2> /dev/null || {
	echo "FAIL: sched: the nowait backstop's trip doesn't build" >&2
	exit 1
}
if "$tmp/trip" > "$tmp/trip.out" 2>&1 || ! grep -q 'nowait: a task switch inside a nowait function or block' "$tmp/trip.out"; then
	echo "FAIL: sched: the nowait backstop didn't trip: $(cat "$tmp/trip.out")" >&2
	exit 1
fi
echo "sched: $progs programs, $runs runs, $bad failed"
[ "$bad" = 0 ]
