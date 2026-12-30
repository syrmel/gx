#!/bin/sh
# usage: sh tests/skip.sh CAUSE MESSAGE...
# A check that can't run because something it needs is missing says so here,
# and fails unless the caller allowed that cause: ALLOW_SKIP="clang go" (space
# or comma separated), or ALLOW_SKIP=all. An allowed skip prints
# "SKIPPED (CAUSE): MESSAGE" and exits 0; with $SKIPLOG set it is also
# appended there (CAUSE and MESSAGE), for the nightly's and make's summary.
# A skip that isn't allowed exits 1, so "ok" never means "didn't look".
# Callers: `exec sh tests/skip.sh clang "x needs clang"` ends a script;
# `sh tests/skip.sh ... || fail=1` skips one step.
# Causes: python3 clang gcc (gcc and gcov) tcc cargo go chez docker network
# (the corpus originals; tests/corpus/fetch.sh) asan (no compiler with
# AddressSanitizer) msan glibc (REG_STARTEND) sqlite-h microhttpd-h gxc valgrind rsyslog syslog-ng vector otelcol (the daemons check-syslog-compare runs against) gzip (not GNU gzip) ipv6 (no ::1) git (no git, or a tree
# without .git: the checks that list tracked files) linux (a technique only Linux has).
set -u
[ $# -ge 2 ] || { echo "FAIL: skip.sh: usage: CAUSE MESSAGE..." >&2; exit 2; }
cause=$1
shift
case $cause in
*[!a-z0-9-]* | "") echo "FAIL: skip.sh: odd cause '$cause'" >&2; exit 2 ;;
esac
allow=$(printf '%s' "${ALLOW_SKIP:-}" | tr ',' ' ')
for a in $allow; do
	if [ "$a" = all ] || [ "$a" = "$cause" ]; then
		echo "SKIPPED ($cause): $*"
		[ -z "${SKIPLOG:-}" ] || printf '%s\t%s\n' "$cause" "$*" >> "$SKIPLOG"
		exit 0
	fi
done
echo "FAIL: skipped, and not allowed ($cause): $*; set ALLOW_SKIP=$cause to allow it (ALLOW_SKIP=all: every skip)"
exit 1
