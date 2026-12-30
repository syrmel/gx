#!/bin/sh
# limit.sh SECONDS CMD [ARG...]: CMD in a process group of its own, killed
# with everything it started (servers, clients, the programs it built)
# once SECONDS pass, with a message naming it and status 124. So a
# harness that hangs fails the gate instead of stalling it. lim
# (tests/lib.sh) bounds one command inside a harness; this bounds a whole
# harness, and kills what it left running. POSIX sh, and setsid (util-linux,
# BusyBox) or else the shell's job control. LIMIT_SCALE (default 1) multiplies SECONDS, for emulation.
set -u
[ $# -ge 2 ] || { echo "usage: limit.sh SECONDS CMD [ARG...]" >&2; exit 2; }
secs=$(($1 * ${LIMIT_SCALE:-1})) # LIMIT_SCALE: under emulation (tests/aarch64.sh)
shift
mark=$(mktemp)
rm -f "$mark"
# a background job of a non-interactive shell isn't a group leader, so
# setsid makes the new session without forking: its pid is the group's
if command -v setsid > /dev/null; then
	setsid "$@" &
	pid=$!
else # macOS: job control gives the background job a group of its own
	set -m
	"$@" &
	pid=$!
	set +m
fi
sh -c 'sleep "$1" && : > "$2" && kill -KILL -"$3"' limit "$secs" "$mark" "$pid" > /dev/null 2>&1 &
watch=$!
# its own session doesn't get the terminal's ^C: pass an interruption on
trap 'kill -KILL -"$pid" 2> /dev/null; kill "$watch" 2> /dev/null; exit 130' INT TERM HUP
st=0
wait "$pid" || st=$?
kill "$watch" 2> /dev/null
if [ -e "$mark" ]; then
	rm -f "$mark"
	echo "FAIL: TIME LIMIT ($secs s): killed $* and what it started" >&2
	exit 124
fi
kill -KILL -"$pid" 2> /dev/null # what it left running (a server it forgot)
exit "$st"
