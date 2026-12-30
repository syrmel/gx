#!/bin/sh
# usage: tests/nightly.sh   (make nightly; DAY=, SEEDS=, OPTIN=)
# The long runs, once a day: the fuzzers on fresh seeds, the random
# schedules and the real-program checks. Everything goes into
# nightly/YYYY-MM-DD/: a log per job, the failures the job left in
# fuzz-failures/ (moved), and SUMMARY. Exits 1 if any job failed.
#   DAY=n      the seeds: day n since 1970 (default today). The fuzzers
#              take seeds from DAY * 1000000 up, so each day's are new and a
#              failure replays with FROM= (its seed is in its log and name).
#   SEEDS=n    the seeds each budgeted fuzzer runs (default: fuzz 290000,
#              growfuzz 245000, difffuzz 46500, difffuzz-lang 70000,
#              crashfuzz 224000, constfuzz 10300; what 2400 s covered on
#              2026-11-29): batches of BATCH (500) seeds (constfuzz 100, run
#              side by side) until all are done. The time is what it takes;
#              GUARD=s (default 3600) kills a fuzzer that takes longer.
#   FETCH=0    the nightly passes FETCH=1 (default) to its targets: check-syslog-compare
#              downloads Vector and otelcol once into ~/.cache/gx-syslog (pinned,
#              sha256-checked); FETCH=0 leaves them to the cache or ALLOW_SKIP=.
#   OPTIN=     the opt-in targets to run (default below). Here a missing
#              tool (python3, go...) is a failure, not a skip, unless
#              ALLOW_SKIP= names it (tests/skip.sh; the skips that were
#              allowed are counted in SUMMARY); docker is
#              the exception: without a daemon check-musl is skipped (and
#              said so in SUMMARY), as a machine may not run one.
#   JOBTIME=s  seconds each job may run (default 1800; a fuzzer GUARD):
#              one that hangs (a server that never stops, a program
#              that loops) is killed and fails, and the night goes on.
# Every night also runs make compare (C, G and Go side by side, the C10k
# chat included): its table in compare.md, the figures in compare.tsv;
# it fails if G got more than 30% slower against C in a run and in its rerun
# (tests/gate.sh).
# And make irbench (instructions, G and C): its table is appended to
# compare.md, its counts are in irbench.tsv.
# mutate.sh with FUZZ= reports rules stricter than run time needs; that
# exits 1 by design, so it is logged but doesn't fail the night. Any other
# status (2: a harm missed or a list stale or the fuzz programs broken;
# killed) does.
# The night runs on a commit, not on the working tree (where edits and
# builds go on meanwhile): a detached git worktree of HEAD in a temporary
# directory, its own gxc built there; the results go to this tree's
# nightly/DATE/, COMMIT names what was tested (and says if the working
# tree had changes that weren't), and the worktree is removed at the end.
set -u
if [ -z "${NIGHTLY_HOME:-}" ]; then
	# the tree is the script's own (tests/..), not the caller's cwd: cron
	# starts in $HOME, and a run from nightly/ nested nightly/nightly/DATE
	home=$(cd "$(dirname "$0")/.." && pwd) || { echo "nightly: no tree for $0"; exit 1; }
	[ -f "$home/tests/nightly.sh" ] || { echo "nightly: $home is not the g tree"; exit 1; }
	cd "$home" || exit 1
	rev=$(git rev-parse --verify HEAD) || { echo "nightly: not a git checkout"; exit 1; }
	snap=$(mktemp -d) || { echo "nightly: mktemp failed"; exit 1; }
	t=${TMPDIR:-/tmp} # macOS ends it in /
	case $snap in /tmp/*|"${t%/}"/*) ;; *) echo "nightly: odd mktemp dir $snap"; exit 1 ;; esac
	trap 'git -C "$home" worktree remove --force "$snap/g" 2> /dev/null; rm -rf "$snap"' EXIT
	trap 'exit 1' HUP INT TERM
	git worktree add -q --detach "$snap/g" "$rev" || { echo "nightly: git worktree add failed"; exit 1; }
	dirty=$(git status --porcelain --untracked-files=no | head -n 1)
	(cd "$snap/g" && NIGHTLY_HOME=$home NIGHTLY_REV=$rev NIGHTLY_DIRTY=${dirty:+1} sh tests/nightly.sh "$@")
	exit $?
fi
day=${DAY:-$(($(date +%s) / 86400))}
batch=${BATCH:-500}
jobtime=${JOBTIME:-1800}
guard=${GUARD:-3600}
# the seeds of a fuzzer: SEEDS, else its default
seeds() { echo "${SEEDS:-$1}"; }
command -v timeout > /dev/null || { echo "nightly: needs timeout"; exit 1; }
optin=${OPTIN:-check-sched check-httpd check-hostile check-decimal check-udp check-net-valgrind check-syslog check-syslog-bench check-syslog-compare check-syslog-ref check-syslog-langs check-csv check-regex check-gzip check-markdown check-coreutils check-chat check-fanout check-book check-sqlite check-bind check-selfhost check-musl check-latency check-concepts check-core-long check-core-pairs}
base=$((day * 1000000))

# --seeds COUNT SCRIPT: batches of seeds until COUNT are done; fails if one did
# (a mode of this script, not a function, so that timeout can run it)
if [ "${1:-}" = --seeds ]; then
	count=$2
	last=$((base + count))
	from=$base st=0
	t=$(mktemp -d) || { echo "nightly: mktemp failed"; exit 1; }
	trap 'rm -f "$t/last" "$t/failed"; rmdir "$t"' EXIT
	while [ "$from" -lt "$last" ]; do
		n=$batch
		[ $((last - from)) -ge "$n" ] || n=$((last - from))
		echo "== seeds $from..$((from + n - 1))"
		# (through tee, so a batch killed half way is in the log; its status by a file)
		{ N=$n FROM=$from sh "$3" 2>&1 || : > "$t/failed"; } | tee "$t/last"
		[ ! -e "$t/failed" ] || st=1
		from=$((from + n))
	done
	# the last batch's own summary, so SUMMARY shows what was examined
	echo "$3: seeds $base..$((from - 1)), $([ $st = 0 ] && echo ok || echo FAILURES above); last batch: $(tail -n 1 "$t/last")"
	exit $st
fi
# --seeds-n COUNT N CMD...: the same for a fuzzer taking -n and --from (constfuzz), batches of N
# run side by side ($JOBS, default one per CPU), their output printed in seed order
if [ "${1:-}" = --seeds-n ]; then
	count=$2 n=$3
	shift 3
	t=$(mktemp -d) || { echo "nightly: mktemp failed"; exit 1; }
	trap 'rm -rf "$t"' EXIT
	starts=$(seq "$base" "$n" $((base + count - 1)))
	echo "$starts" | xargs -P "${JOBS:-$(nproc 2> /dev/null || echo 4)}" -I'{}' \
		sh "$0" --seeds-n-one "$t" "$n" '{}' "$@" || :
	st=0
	for f in $starts; do
		echo "== seeds $f..$((f + n - 1))"
		cat "$t/$f.log" 2> /dev/null
		[ "$(cat "$t/$f.st" 2> /dev/null)" = 0 ] || st=1
	done
	echo "$*: seeds $base..$((base + count - 1)), $([ $st = 0 ] && echo ok || echo FAILURES above)"
	exit $st
fi
if [ "${1:-}" = --seeds-n-one ]; then
	t=$2 n=$3 f=$4
	shift 4
	"$@" -n "$n" --from "$f" > "$t/$f.log" 2>&1
	echo $? > "$t/$f.st"
	exit 0
fi

# Before anything runs: enough open files for compare's chat and every
# server check chosen
# (the soft limit raised to the hard one if needed, and inherited), so a
# low ulimit -n stops the night now rather than failing jobs hours in.
. tests/lib.sh
files=$(chat_files "${CONNS:-10000}" "${THREADS:-8}") what=" compare"
for t in $optin; do
	case $t in
	check-chat) n=$(chat_files "${CONNS:-10000}" "${THREADS:-8}") ;;
	check-fanout) n=$(fanout_files "${CLIENTS:-1000}") ;;
	check-hostile) n=$hostile_files ;;
	*) continue ;;
	esac
	what="$what $t"
	[ "$n" -le "$files" ] || files=$n
done
need_files "$files" "nightly ($what )"

out=$NIGHTLY_HOME/nightly/$(date -u -d "@$((day * 86400))" +%F 2>/dev/null || date -u +%F)
mkdir -p "$out/failures" fuzz-failures
{
	echo "$NIGHTLY_REV"
	git log -1 --format='%h %ci %s' "$NIGHTLY_REV"
	[ -z "${NIGHTLY_DIRTY:-}" ] || echo "(the working tree had uncommitted changes: not tested)"
} > "$out/COMMIT"
make -s gxc gxc-tcc > "$out/build.log" 2>&1 || { echo "nightly: build failed ($out/build.log)"; exit 1; }
failed=0
export SKIPLOG="$out/skips.log"
: > "$SKIPLOG"
note() { echo "$*" | tee -a "$out/SUMMARY"; }
note "nightly $out: DAY=$day (seeds from $base)"
note "commit $(sed -n 2p "$out/COMMIT")${NIGHTLY_DIRTY:+ (uncommitted changes in the working tree not tested)}"

# run NAME CMD...: CMD's output into NAME.log, the failures it leaves moved
run() {
	name=$1
	shift
	mkdir -p fuzz-failures # (fuzz.sh removes it if empty)
	ls fuzz-failures > "$out/.before"
	t0=$(date +%s)
	if "$@" > "$out/$name.log" 2>&1; then st=ok; else st=FAIL; fi
	rm -f "$out/.mvfail"
	ls fuzz-failures 2> /dev/null | grep -vxF -f "$out/.before" | while read -r f; do
		mv "fuzz-failures/$f" "$out/failures/" || echo "$f" >> "$out/.mvfail" # (a subshell: a flag file)
	done
	if [ -e "$out/.mvfail" ]; then
		note "FAIL $name: could not move to $out/failures: $(tr '\n' ' ' < "$out/.mvfail")"
		st=FAIL
	fi
	note "$st $name ($(($(date +%s) - t0))s): $(tail -n 1 "$out/$name.log")"
	[ $st = ok ] || failed=$((failed + 1))
}

# timed SECS CMD...: CMD, killed after SECS (a failure, and said so)
timed() {
	lim=$1 t1=$(date +%s)
	shift
	timeout "$lim" "$@" && return 0
	st=$?
	[ $(($(date +%s) - t1)) -lt "$lim" ] || echo "nightly: killed after ${lim}s"
	return $st
}

sf() { # name script seeds [VAR=value...]: a fuzzer for its seeds, GUARD seconds at most
	name=$1 script=$2 n=$3
	shift 3
	run "$name" timed "$guard" env DAY="$day" BATCH="$batch" "$@" sh "$0" --seeds "$(seeds "$n")" "tests/$script.sh"
}
sf fuzz fuzz 290000
sf growfuzz growfuzz 245000
sf difffuzz difffuzz 46500
sf difffuzz-lang difffuzz 70000 GEN=lang
sf crashfuzz crashfuzz 224000
run fmtfuzz timed $jobtime env ROUNDS=20 sh tests/fmtfuzz.sh
bn() { # name seeds batch cmd...: a fuzzer taking -n and --from
	name=$1 count=$2 n=$3
	shift 3
	run "$name" timed "$guard" env DAY="$day" sh "$0" --seeds-n "$(seeds "$count")" "$n" "$@"
}
bn constfuzz-marks 10300 100 python3 -I tests/constfuzz.py --keep fuzz-failures --mutant each
run marksmut sh tests/marksmut.sh
run check-checks-slow make -s check-checks-slow
run reverts sh tests/reverts.sh # the cases of the last two days' commits must fail without their fixes
run check-longnames sh tests/longnames.sh
run edgefuzz timed $jobtime env SEED="$day" FUZZ=200 PER=60 sh tests/edgefuzz.sh
run check-analyze sh tests/analyze.sh
run check-emut python3 -I tests/emut.py
run faults timed $jobtime env MAXK=200 sh tests/faults.sh
run check-analyze-gcc env ANALYZER=gcc sh tests/analyze.sh
run check-san timed $jobtime make -s check-san
run check-gxc-san timed $jobtime make -s check-gxc-san
run check-gxc-msan timed $jobtime make -s check-gxc-msan
run libfuzz timed "$guard" env TIME="${LIBTIME:-600}" sh tests/libfuzz.sh
run sched timed $jobtime env SEEDS=200 sh tests/sched.sh
for t in $optin; do
	if [ "$t" = check-musl ] && ! docker version > /dev/null 2>&1; then
		note "skip check-musl: no docker daemon (docker version)"
		continue
	fi
	run "$t" timed "$jobtime" env DAY="$day" FETCH="${FETCH:-1}" make -s "$t" # (DAY: check-core-long takes new seeds and parts each night; FETCH: check-syslog-compare downloads Vector and otelcol once, pinned and sha256-checked, into the cache)
done
# weekly, on the Saturday morning run (KILLTABLE=1 forces it): the core model's kill table, every rule of the
# calculus switched off in turn, which the search alone must kill, or a case or REDUNDANT must say why not
# (TESTING.md; about two hours, one process: the search stops at the first fault, the survivors run whole)
if [ "$(date +%u)" = 6 ] || [ -n "${KILLTABLE:-}" ]; then
	run check-core-kill timed "${KILLTIME:-10800}" python3 -u -I tests/core/core.py enum --kill-table --arity 1 --b1 2 --per-sig 1
else
	note "check-core-kill: not tonight (Saturdays; KILLTABLE=1 forces it)"
fi
run bench timed $jobtime make -s bench SAVE="$out/bench.tsv"
# the table on stdout, the progress lines (and a failure's reason) in the log
# and fails if G got more than 30% slower against C than over the last 5 nights
# (the last five non-empty ones: regress.sh refuses an empty file, and a failed night leaves one)
cbase=$(ls -d "$NIGHTLY_HOME"/nightly/*/compare.tsv 2>/dev/null | grep -v "^$out/" | while read -r f; do [ -s "$f" ] && echo "$f"; done | tail -n 5 | tr '\n' ' ')
[ -n "$cbase" ] || note "compare: no earlier compare.tsv: the speed regression gate does not run tonight"
run compare timed $jobtime env BASE="$cbase" sh -c 'make -s compare SAVE="$1.tsv" > "$1.md"' compare "$out/compare"
# instructions, G beside C (valgrind: the same count every night on one
# compiler, so a change in G's code shows even where times are noise): fails
# on a G row more than 2% up on tests/irbench.tsv; the table joins compare.md
run irbench timed $jobtime env IRTSV="$out/irbench.tsv" IRMD="$out/irbench.md" sh tests/irbench.sh
if [ -s "$out/irbench.md" ]; then
	{ echo; cat "$out/irbench.md"; } >> "$out/compare.md"
fi
# status 1 is a report (see above), anything else but 0 a failure
mst=0
timed $jobtime env FUZZ=500 FROM=$base sh tests/mutate.sh all > "$out/mutate-fuzz.log" 2>&1 || mst=$?
case $mst in
0 | 1) mw=info ;;
*) mw=FAIL failed=$((failed + 1)) ;;
esac
note "$mw mutate FUZZ=500 (status $mst): $(grep '^fuzz: ' "$out/mutate-fuzz.log"); $(tail -n 1 "$out/mutate-fuzz.log" | sed 's/; ran clean:.*/; some ran clean (mutate-fuzz.log)/')"

rm -f "$out/.before"
rmdir "$out/failures" 2>/dev/null || true
if [ -s "$SKIPLOG" ]; then
	note "skips allowed by ALLOW_SKIP=${ALLOW_SKIP:-}: $(cut -f1 "$SKIPLOG" | sort | uniq -c | awk '{ printf "%s%s x%s", (NR > 1 ? ", " : ""), $2, $1 }') (skips.log): what they did not check is NOT tested"
else
	note "skips: none"
fi
note "nightly: $failed failed"
[ "$failed" = 0 ]
