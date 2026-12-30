#!/bin/sh
# Checks tools/gx: build, run with arguments and exit status, the cache,
# the compiler chosen per mode, and a compile error.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc} GX_CACHE="$tmp/cache"
unset CC CFLAGS LDLIBS
fail() { echo "FAIL: gx: $*" >&2; exit 1; }

cat > "$tmp/echo.gx" <<'EOF'
import "lib/os.gx"

fn main() int {
	a := os.args()
	println("${a.len - 1}: ${a[1..].join(" ")}")
	return if a.len > 2 { 3 } else { 0 }
}
EOF

sh tools/gx -o "$tmp/echo" "$tmp/echo.gx"
test "$("$tmp/echo" x)" = "1: x" || fail "build"
test "$(sh tools/gx run "$tmp/echo.gx" 'a b')" = "1: a b" || fail "run passes arguments"
st=0
sh tools/gx run "$tmp/echo.gx" x y > /dev/null || st=$?
test $st -eq 3 || fail "run gives the program's exit status (got $st)"
test "$(sh tools/gx run -O "$tmp/echo.gx" -v)" = "1: -v" || fail "run -O, and options after the file are the program's"
# -san: AddressSanitizer and UBSan (where a compiler here builds with them)
if sh tools/gx run -san "$tmp/echo.gx" x > "$tmp/out" 2> "$tmp/san.err"; then
	test "$(cat "$tmp/out")" = "1: x" || fail "run -san: output"
	st=0
	sh tools/gx run -san tests/asan/overrun_asan.gx > /dev/null 2> "$tmp/san.err" || st=$?
	[ $st != 0 ] && grep -q 'ERROR: AddressSanitizer' "$tmp/san.err" || fail "run -san: an overrun ran through"
	test "$(sh tools/gx run "$tmp/echo.gx" -san)" = "1: -san" || fail "run: a -san after the file is the program's"
else
	grep -q 'gx: -san: no compiler here builds' "$tmp/san.err" || fail "run -san: $(cat "$tmp/san.err")"
	echo "gx: -san not checked (no compiler here builds with the sanitizers)"
fi
st=0
CC=tcc sh tools/gx run -san "$tmp/echo.gx" 2> "$tmp/san.err" || st=$?
[ $st = 2 ] && grep -q 'tcc has no sanitizers' "$tmp/san.err" || fail "-san with tcc: status $st"
st=0
sh tools/gx -san -static -o "$tmp/x" "$tmp/echo.gx" 2> "$tmp/san.err" || st=$?
[ $st = 2 ] && grep -q "don't go together" "$tmp/san.err" || fail "-san -static: status $st"
for v in CC="cc -static" CFLAGS=-static LDLIBS=-static; do
	st=0
	env "$v" sh tools/gx -san -o "$tmp/x" "$tmp/echo.gx" 2> "$tmp/san.err" || st=$?
	[ $st = 2 ] && grep -q "don't go together" "$tmp/san.err" || fail "-san with $v: status $st"
done
# GX_STATS=1, gx run -m: the memory report at exit, on stderr only
sh tools/gx run -m "$tmp/echo.gx" x 2> "$tmp/stats" > "$tmp/out"
grep -q '^gx: memory: peak .* in arenas and owners, .* at exit; peak RSS ' "$tmp/stats" || fail "gx run -m reports memory"
test "$(cat "$tmp/out")" = "1: x" || fail "gx run -m: the program's output unchanged"
test "$(sh tools/gx run "$tmp/echo.gx" x 2>&1)" = "1: x" || fail "no report without -m"

# gx allocs: gxc -a
sh tools/gx allocs "$tmp/echo.gx" | grep -q '^.*echo.gx:3: main: allocates in the program.s arena$' || fail "allocs"
# GX_PATH: bare imports found under its directories, in order, after G's
# library (a directory there can't replace lib/io.gx); the error names it
mkdir -p "$tmp/p1/util" "$tmp/p2/util" "$tmp/p2/lib" "$tmp/prog"
printf 'pub fn who() string {\n\treturn "p1"\n}\n' > "$tmp/p1/util/m.gx"
printf 'pub fn who() string {\n\treturn "p2"\n}\n' > "$tmp/p2/util/m.gx"
printf 'this is not G\n' > "$tmp/p2/lib/io.gx"
printf 'import "util/m.gx"\nimport "lib/io.gx"\n\nfn main() {\n\tprintln(m.who())\n}\n' > "$tmp/prog/main.gx"
test "$(GX_PATH="$tmp/p1:$tmp/p2" sh tools/gx run "$tmp/prog/main.gx")" = p1 || fail "GX_PATH order (p1 first)"
test "$(GX_PATH="$tmp/nowhere::$tmp/p2:$tmp/p1" sh tools/gx run "$tmp/prog/main.gx")" = p2 || fail "GX_PATH order (p2 first)"
if GX_PATH= sh tools/gx run "$tmp/prog/main.gx" > /dev/null 2>&1; then fail "import without GX_PATH"; fi
GX_PATH="$tmp/nowhere" sh tools/gx run "$tmp/prog/main.gx" 2>&1 | grep -q "and in GX_PATH: $tmp/nowhere)" ||
	fail "GX_PATH in the error"
# gx version: gxc -V
sh tools/gx version | grep -q '^gxc [0-9]' || fail "version"
# gx cboundary: gxc -u
printf 'fn C.abs(x i32) i32\nfn main() {\n\tprintln("${C.abs(-1)}")\n}\n' > "$tmp/c.gx"
sh tools/gx cboundary "$tmp/c.gx" | grep -q 'c.gx:3:13: C call: C.abs$' || fail "cboundary"

# one build per mode, reused while the C is the same
n=$(ls "$tmp/cache" | wc -l)
sh tools/gx run "$tmp/echo.gx" > /dev/null
sh tools/gx -o "$tmp/echo2" "$tmp/echo.gx"
test "$(ls "$tmp/cache" | wc -l)" -eq "$n" || fail "unchanged program compiled again"
sed 's/{ 3 }/{ 4 }/' "$tmp/echo.gx" > "$tmp/e.gx" && mv "$tmp/e.gx" "$tmp/echo.gx"
sh tools/gx run "$tmp/echo.gx" > /dev/null
test "$(ls "$tmp/cache" | wc -l)" -gt "$n" || fail "changed program not compiled"

# a quick run uses tcc when there is one, but not for threads
if command -v tcc > /dev/null; then
	CC= sh -x tools/gx run tests/run/parallel.gx 2>&1 > /dev/null | grep -q '^+ cc ' || fail "threads quick run not with cc"
fi
sh tools/gx run tests/run/parallel.gx | diff -u tests/run/parallel.out - || fail "threads"

# -static: a binary that runs without the shared libraries (when the C
# library has static archives: Fedora, e.g., needs glibc-static)
printf 'int main(void) { return 0; }\n' > "$tmp/s.c"
if cc -static -o "$tmp/s" "$tmp/s.c" 2> /dev/null; then
	sh tools/gx build -static -o "$tmp/gcron" examples/gcron.gx
	if command -v file > /dev/null; then
		# static-pie (Alpine's gcc) is static too: no program interpreter
		file "$tmp/gcron" | grep -q -e 'statically linked' -e 'static-pie linked' ||
			fail "-static: $(file "$tmp/gcron")"
	fi
	env -i "$tmp/gcron" -s 1767225600 -n 151 examples/crontab | diff -u examples/crontab.out - ||
		fail "-static gcron"
	if sh tools/gx run -static tests/run/hello.gx > /dev/null 2>&1; then fail "run took -static"; fi
	# glibc: -static with a lookup that dlopens libnss warns; gcron has none
	sh tools/gx build -static -o "$tmp/gcron" examples/gcron.gx 2> "$tmp/nss.err"
	if grep -q 'gx: warning: -static' "$tmp/nss.err"; then fail "-static warned for gcron"; fi
	if printf '#include <features.h>\n#ifdef __GLIBC__\nglibc\n#endif\n' | cc -E -x c - | grep -qx glibc; then
		sh tools/gx build -static -o "$tmp/net" tests/run/net.gx 2> "$tmp/nss.err" > /dev/null
		grep -q 'gx: warning: -static with glibc: getaddrinfo ' "$tmp/nss.err" || fail "-static with glibc: no libnss warning"
		# the warning follows what is linked: a program that imports lib/os but
		# never asks for a user's name has no getpwuid in it; one that does has
		printf 'import "lib/os.gx"\nfn main() int {\n\treturn if os.cpus() > 0 { 0 } else { 1 }\n}\n' > "$tmp/cpus.gx"
		sh tools/gx build -static -o "$tmp/cpus" "$tmp/cpus.gx" 2> "$tmp/nss.err"
		if grep -q 'gx: warning: -static' "$tmp/nss.err"; then fail "-static warned for a program that only imports lib/os"; fi
		printf 'import "lib/os.gx"\nfn main() int {\n\tprintln(os.user_name(0) or { "?" })\n\treturn 0\n}\n' > "$tmp/user.gx"
		sh tools/gx build -static -o "$tmp/user" "$tmp/user.gx" 2> "$tmp/nss.err"
		grep -q 'gx: warning: -static with glibc: getpwuid ' "$tmp/nss.err" || fail "-static with glibc: no warning for getpwuid"
		sh tools/gx build -static -o "$tmp/user" "$tmp/user.gx" 2> "$tmp/nss.err" # cached: said again
		grep -q 'gx: warning: -static with glibc: getpwuid ' "$tmp/nss.err" || fail "-static with glibc: no warning from the cache"
	fi
	n=$(ls "$tmp/cache" | wc -l)
	sh tools/gx build -o "$tmp/gcron" examples/gcron.gx
	test "$(ls "$tmp/cache" | wc -l)" -gt "$n" || fail "-static and dynamic builds share a cache entry"
fi

printf 'fn main() {\n\tx := 1 +\n}\n' > "$tmp/bad.gx"
if sh tools/gx run "$tmp/bad.gx" 2> "$tmp/err"; then fail "ran a program with errors"; fi
grep -q 'bad.gx:3' "$tmp/err" || fail "error not reported: $(cat "$tmp/err")"
echo "gx: ok"
