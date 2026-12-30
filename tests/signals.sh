#!/bin/sh
# #signals (SPEC 12): what tests/run/signals.gx can't show, as each ends
# the process: a second SIGTERM, one while no taskgroup is open, and one
# under #signals default have the system's action (status 143); and the
# first one reaches taskgroups on every thread (parallel's workers, twice:
# a thread's signal pipe passes to the next). Honours GXC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}
fail() { echo "FAIL: signals: $*" >&2; exit 1; }
head='#include <signal.h>
#include <unistd.h>
fn C.kill(pid i32, sig i32) i32
fn C.getpid() i32
const C.SIGTERM i32
'
build() { # name: $tmp/name.gx (head + stdin) built
	{ printf '%s' "$head"; cat; } > "$tmp/$1.gx"
	sh tools/gx -o "$tmp/$1" "$tmp/$1.gx" 2> "$tmp/err" || { cat "$tmp/err" >&2; fail "$1 doesn't build"; }
}
status() { # name: its exit status (a hang is a failure)
	st=0
	timeout $((10 * ${LIMIT_SCALE:-1})) "$tmp/$1" > "$tmp/$1.out" 2>&1 || st=$?
	echo "$st"
}

build twice <<'P'
fn twice() {
	C.kill(C.getpid(), C.SIGTERM)
	C.kill(C.getpid(), C.SIGTERM)
	sleep(60000) or {}
}

fn main() {
	taskgroup {
		spawn twice()
	}
	println("not reached")
}
P
[ "$(status twice)" = 143 ] || fail "a second signal: status $(status twice)"

build nogroup <<'P'
fn nap() {
	sleep(1) or {}
}

fn main() {
	C.kill(C.getpid(), C.SIGTERM) // no taskgroup open yet
	taskgroup {
		spawn nap()
	}
	println("not reached")
}
P
[ "$(status nogroup)" = 143 ] || fail "no taskgroup open: status $(status nogroup)"

build default <<'P'
#signals default

fn signal() {
	C.kill(C.getpid(), C.SIGTERM)
	sleep(60000) or {}
}

fn main() {
	taskgroup {
		spawn signal()
	}
	println("not reached")
}
P
[ "$(status default)" = 143 ] || fail "#signals default: status $(status default)"

build threads <<'P'
fn nap(i int) {
	if i == 0 {
		sleep(20) or { return }
		C.kill(C.getpid(), C.SIGTERM)
	}
	sleep(60000) or { return }
	println("worker ${i} slept 60 s (wrong)")
}

fn work(i int, n int) int {
	taskgroup {
		spawn nap(i)
	}
	return i
}

fn main() {
	a := parallel(4, work)
	b := parallel(4, work) // new threads, born cancelled: the signal came
	println("${a.len + b.len}")
}
P
[ "$(status threads)" = 0 ] || fail "threads: status $(status threads): $(cat "$tmp/threads.out")"
[ "$(cat "$tmp/threads.out")" = 8 ] || fail "threads: $(cat "$tmp/threads.out")"
echo "signals: ok"
