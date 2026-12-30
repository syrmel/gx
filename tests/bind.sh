#!/bin/sh
# make check-bind: generate bindings with tools/gx bind (needs clang), import
# them into a program, build it strictly and run it. Bindings are platform
# dependent, so this checks behaviour, not text. Honours GXC and CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-$(pwd)/gxc}
export GX_BIND_BIN=$tmp/bind
if ! command -v clang >/dev/null; then
	echo "check-bind: needs clang" >&2
	exit 1
fi
sh tools/gx bind '<time.h>' tm time gmtime strftime > "$tmp/ctime.gx"
sh tools/gx bind '<stdlib.h>' div div_t strtol getenv 'EXIT_*' > "$tmp/cstdlib.gx"
sh tools/gx bind '<string.h>' strlen strchr memcmp > "$tmp/cstring.gx"
if sh tools/gx bind '<stdio.h>' nonexistent_thing > /dev/null 2> "$tmp/err"; then
	echo "FAIL: gx bind accepted an unknown name" >&2
	exit 1
fi
grep -q 'nothing named nonexistent_thing' "$tmp/err"
cat > "$tmp/main.gx" <<'P'
import "ctime.gx"
import "cstdlib.gx"
import "cstring.gx"

fn main() int {
	mut t := i64(86400 * 365 + 86400 * 31 + 3600 * 5)
	tm := C.gmtime(&t) or { return 1 }
	mut buf := []u8.zero(64)
	n := C.strftime(buf.cptr(), 64, "%Y-%m-%d %H:%M", tm)
	println("${tm.tm_year + 1900} ${n} ${string(buf[..n])}")
	q := C.div(17, 5)
	mut end := ?&C.char(none)
	v := C.strtol("123abc", &end, 10)
	rest := string(end or { return 1 })
	println("${q.quot} ${q.rem} ${v} ${rest} ${C.strlen("hello")} ${C.strchr("hello", 'l') != none}")
	return int(C.EXIT_SUCCESS)
}
P
sh tools/gx -o "$tmp/prog" "$tmp/main.gx"
"$tmp/prog" > "$tmp/out"
printf '1971 16 1971-02-01 05:00\n3 2 123 abc 5 true\n' | diff -u - "$tmp/out"

if pkg-config --exists sqlite3 2>/dev/null || [ -f /usr/include/sqlite3.h ]; then
	sh tools/gx bind -l sqlite3 '<sqlite3.h>' sqlite3_open sqlite3_close sqlite3_prepare_v2 sqlite3_step \
		sqlite3_finalize sqlite3_column_int64 sqlite3_column_text SQLITE_OK SQLITE_ROW > "$tmp/sqlite.gx"
	cat > "$tmp/db.gx" <<'P'
import "sqlite.gx"

fn main() int {
	mut db := ?&C.sqlite3(none)
	if C.sqlite3_open(":memory:", &db) != C.SQLITE_OK {
		return 1
	}
	d := db or { return 1 }
	defer C.sqlite3_close(d)
	mut st := ?&C.sqlite3_stmt(none)
	mut tail := ?&C.char(none)
	if C.sqlite3_prepare_v2(d, "select 6 * 7, 'hi'", -1, &st, &tail) != C.SQLITE_OK {
		return 1
	}
	s := st or { return 1 }
	defer C.sqlite3_finalize(s)
	for C.sqlite3_step(s) == C.SQLITE_ROW {
		println("${C.sqlite3_column_int64(s, 0)} ${string(C.sqlite3_column_text(s, 1) or { "".cstr() })}")
	}
	return 0
}
P
	sh tools/gx -o "$tmp/db" "$tmp/db.gx"
	[ "$("$tmp/db")" = "42 hi" ]
else
	sh tests/skip.sh sqlite-h "check-bind: no sqlite3 header: the sqlite bindings are not checked" || exit 1
fi
# function pointer typedefs become callback types; C calls back into G
cat > "$tmp/cb.h" <<'H'
typedef int (*visit_fn)(void *ctx, const char *name, unsigned long n);
static inline int visit_all(visit_fn f, void *ctx)
{
	return f(ctx, "a", 1) + f(ctx, "bb", 2);
}
H
sh tools/gx bind "$tmp/cb.h" visit_all > "$tmp/cb.gx"
grep -q '^type C.visit_fn fn(?&void, ?&C.char, u64) i32$' "$tmp/cb.gx"
cat > "$tmp/cbmain.gx" <<'P'
import "cb.gx"

struct Seen { names list[string] }

fn C.strlen(s &C.char) usize

fn C.visit(into ctx ?&void, name ?&C.char, n u64) i32 {
	mut s := ?&Seen(ctx) or { return 0 }
	p := name or { return 0 }
	s.names.push(string(p, C.strlen(p)))
	return i32(n)
}

fn main() {
	mut s := &Seen{names: list[string]{}} // written through by C.visit, so mut
	println("${C.visit_all(C.visit, s)} ${s.names.join(",")}")
}
P
sh tools/gx -o "$tmp/cbprog" "$tmp/cbmain.gx"
[ "$("$tmp/cbprog")" = "3 a,bb" ]

if [ -f /usr/include/microhttpd.h ]; then # bindings that type-check against the real header
	sh tools/gx bind -l microhttpd '<microhttpd.h>' MHD_start_daemon MHD_stop_daemon MHD_create_response_from_buffer_copy \
		MHD_queue_response MHD_destroy_response MHD_USE_NO_LISTEN_SOCKET MHD_OPTION_END MHD_YES > "$tmp/mhd.gx"
	cat > "$tmp/mhdmain.gx" <<'P'
import "mhd.gx"

fn C.handle(cls ?&void, c ?&C.MHD_Connection, url ?&C.char, method ?&C.char, version ?&C.char,
	data ?&C.char, size ?&usize, con_cls ?&?&void) i32 {
	return C.MHD_YES
}

fn main() int {
	d := C.MHD_start_daemon(u32(C.MHD_USE_NO_LISTEN_SOCKET), 0, none, none, C.handle, none, C.MHD_OPTION_END) or {
		return 1
	}
	C.MHD_stop_daemon(d)
	println("mhd ok")
	return 0
}
P
	sh tools/gx -o "$tmp/mhd" "$tmp/mhdmain.gx"
	[ "$("$tmp/mhd")" = "mhd ok" ]
else
	sh tests/skip.sh microhttpd-h "check-bind: no microhttpd header: its bindings are not checked" || exit 1
fi

# bind --check: a file's fn C. declarations against its headers
cat > "$tmp/drift.gx" <<'P'
#include <string.h>
#include <stdlib.h>
fn C.strlen(s &C.char) i32
fn C.abs(x i64) i64
fn C.strchr(s &C.char, c i32) ?&C.char
fn main() {}
P
st=0
sh tools/gx bind --check "$tmp/drift.gx" > "$tmp/check" 2>&1 || st=$?
[ $st = 1 ] || { echo "FAIL: bind --check: status $st on drifted declarations" >&2; cat "$tmp/check" >&2; exit 1; }
grep -q 'drift.gx:3: C.strlen: declared (&C.char) i32, the header says (&C.char) u64' "$tmp/check" &&
	grep -q 'drift.gx:4: C.abs: declared (i64) i64, the header says (i32) i32' "$tmp/check" &&
	! grep -q 'C.strchr' "$tmp/check" || { echo "FAIL: bind --check: what it said" >&2; cat "$tmp/check" >&2; exit 1; }
# the tree's own declarations, as the headers say
for f in lib/os.gx lib/proc.gx lib/time.gx examples/gstore.gx; do
	sh tools/gx bind --check "$f" > "$tmp/check" 2>&1 || { echo "FAIL: bind --check $f" >&2; cat "$tmp/check" >&2; exit 1; }
done
echo "check-bind: ok"
