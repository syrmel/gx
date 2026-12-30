#!/bin/sh
# make check-sqlite: the gcron | gstore pipeline against a real SQLite database.
# Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}
cc=${CC:-cc}

printf '#include <sqlite3.h>\nint main(void) { return sqlite3_libversion_number() > 0 ? 0 : 1; }\n' > "$tmp/probe.c"
if ! $cc -o "$tmp/probe" "$tmp/probe.c" -lsqlite3 2>/dev/null; then
	echo "check-sqlite: cannot compile and link against SQLite; install sqlite-dev (Alpine: apk add sqlite-dev)" >&2
	exit 1
fi

sh tools/gx -o "$tmp/gcron" examples/gcron.gx
sh tools/gx -o "$tmp/gstore" examples/gstore.gx
# (a pipe keeps only the last status: gcron's goes through a file)
"$tmp/gcron" -s 1767225600 -n 151 examples/crontab > "$tmp/sched.lines" || { echo "FAIL: gcron: status $?" >&2; exit 1; }
[ -s "$tmp/sched.lines" ] || { echo "FAIL: gcron printed no schedule line" >&2; exit 1; }
"$tmp/gstore" "$tmp/sched.db" < "$tmp/sched.lines"
"$tmp/gstore" -s "$tmp/sched.db" > "$tmp/out"
diff -u examples/gstore.out "$tmp/out"

printf '2026-01-01T00:00 ok\ngarbage\n' > "$tmp/bad"
if "$tmp/gstore" "$tmp/bad.db" < "$tmp/bad" 2> "$tmp/err"; then
	echo "FAIL: gstore accepted a malformed line" >&2
	exit 1
fi
diff -u examples/gstore.err "$tmp/err"
echo "check-sqlite: ok"
