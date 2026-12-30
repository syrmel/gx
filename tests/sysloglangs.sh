#!/bin/sh
# make check-syslog-langs [N=500000] [SIZES="100 1000"] [MODES="udp unix tcp"]:
# the same collector core in G (examples/gsyslog), Go and Rust (tests/syslog/ref,
# standard library only), proved to give the same output by tests/syslog/refcheck.sh
# (run first here, with N=2000). Then, what the languages cost:
#   - size: lines of code (not blank, not a comment) per file, the build time and
#     the binary's size, from a clean build;
#   - speed: tests/syslogcompare.sh with the three, and each pinned to one core
#     (taskset -c 0; GOMAXPROCS=1 for Go): messages a second, CPU time a message,
#     peak and growing memory, the malformed corpus.
# The G program has features the references leave out (filters, rotation, a sink
# that is opened again, a receive buffer, a periodic counters line): its line
# count is shown whole and without the functions that carry them. G runs here
# with -b 0 (the system's receive buffer), as the references have no option.
# A measurement, not a verdict; the references were written after the G program,
# from it, by the same author (see tests/syslog/ref/README.md).
set -eu
export GXC=${GXC:-$(pwd)/gxc}
command -v go > /dev/null || exec sh tests/skip.sh go "check-syslog-langs needs go"
command -v cargo > /dev/null || exec sh tests/skip.sh cargo "check-syslog-langs needs cargo"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: check-syslog-langs: $*" >&2; exit 1; }

N=2000 sh tests/syslog/refcheck.sh > "$tmp/refcheck.out" 2>&1 || { cat "$tmp/refcheck.out" >&2; fail "the three do not agree: the speed comparison would compare different programs"; }
echo "same output in all three: $(grep -c agree "$tmp/refcheck.out") checks pass (tests/syslog/refcheck.sh)"
echo

cs() { awk '{ printf "%d", $1 * 100 }' /proc/uptime; }
# loc FILES...: lines that are not blank and not only a comment
loc() { cat "$@" | awk '!/^[ \t]*$/ && !/^[ \t]*\/\// { n++ } END { print n + 0 }'; }
# fnloc FILE FUNCTION...: the lines of G functions (from "fn NAME" to the closing brace at column 0)
fnloc() {
	f=$1
	shift
	for fn in "$@"; do
		awk -v fn="$fn" '$0 ~ "^fn (\\([^)]*\\) )?" fn "\\(" { on = 1 } on && !/^[ \t]*$/ && !/^[ \t]*\/\// { n++ } on && /^}/ { on = 0 } END { print n + 0 }' "$f"
	done | awk '{ s += $1 } END { print s + 0 }'
}

gall=$(loc examples/gsyslog/syslog.gx examples/gsyslog/gsyslog.gx)
gextra=$(fnloc examples/gsyslog/gsyslog.gx filter rotate_files receive_buffer ticker try_open fail flush put)
gcore=$((gall - gextra))
golines=$(loc tests/syslog/ref/go/*.go)
rslines=$(loc tests/syslog/ref/rust/src/*.rs)
gparse=$(loc examples/gsyslog/syslog.gx)
goparse=$(loc tests/syslog/ref/go/syslog.go)
rsparse=$(loc tests/syslog/ref/rust/src/syslog.rs)

t0=$(cs)
GX_CACHE="$tmp/gxcache" sh tools/gx -o "$tmp/g" examples/gsyslog/gsyslog.gx 2> /dev/null || fail "gsyslog did not build" # an empty cache: a clean build
t1=$(cs)
(cd tests/syslog/ref/go && GOCACHE="$tmp/gocache" go build -o "$tmp/go" .) || fail "go build failed"
t2=$(cs)
(cd tests/syslog/ref/rust && cargo build --release --offline --quiet --target-dir "$tmp/rt" 2> /dev/null) || fail "cargo build failed"
t3=$(cs)
cp "$tmp/rt/release/gsyslogref" "$tmp/rs"
size() { awk -v n="$(wc -c < "$1")" 'BEGIN { printf "%d", n / 1024 }'; }

printf '%-8s %9s %14s %9s %10s %s\n' language "code lines" "parser lines" "build s" "binary KB" "notes"
printf '%-8s %9s %14s %9s %10s %s\n' G "$gall" "$gparse" "$(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.1f", (b - a) / 100 }')" "$(size "$tmp/g")" "whole; $gcore without filters, rotation, a sink that reopens, -b, -i; gxc then cc, dynamic, empty gx cache"
printf '%-8s %9s %14s %9s %10s %s\n' Go "$golines" "$goparse" "$(awk -v a="$t1" -v b="$t2" 'BEGIN { printf "%.1f", (b - a) / 100 }')" "$(size "$tmp/go")" "static, own runtime and GC; build cache empty"
printf '%-8s %9s %14s %9s %10s %s\n' Rust "$rslines" "$rsparse" "$(awk -v a="$t2" -v b="$t3" 'BEGIN { printf "%.1f", (b - a) / 100 }')" "$(size "$tmp/rs")" "release, std only (no crates), dynamic glibc"
echo

# the speed comparison, G with the system's receive buffer
GSYSLOG_OPTS="-b 0" COLLECTORS="gsyslog gsyslog-go gsyslog-rs gsyslog1 gsyslog-go1 gsyslog-rs1" sh tests/syslogcompare.sh
