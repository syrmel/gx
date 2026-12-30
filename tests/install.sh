#!/bin/sh
# make install into a temporary PREFIX, then G from a directory that has
# nothing to do with the checkout: imports from G's library, gx
# (build, run, fmt, lsp), the installed gxc found on PATH (it knows its
# library), and make uninstall. Honours CC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: install: $*" >&2; exit 1; }
prefix=$tmp/prefix
make -s install PREFIX="$prefix" > /dev/null
unset GXC GX_ROOT
export GX_CACHE="$tmp/cache"
mkdir "$tmp/work"
cd "$tmp/work"
cat > prog.gx <<'P'
import "lib/collections.gx"
import "lib/io.gx"

fn main() {
	println("${collections.max(3, 7)} ${io.stdin().fd >= 0}")
}
P
[ "$("$prefix/bin/gx" run prog.gx)" = "7 true" ] || fail "gx run"
"$prefix/bin/gx" -o prog prog.gx && [ "$(./prog)" = "7 true" ] || fail "gx build"
[ "$(PATH="$prefix/bin:$PATH" gxc prog.gx | head -n 1)" = "/* gx-link: */" ] || fail "gxc on PATH finds its library"
"$prefix/bin/gx" fmt -l prog.gx || fail "fmt"
printf 'Content-Length: 58\r\n\r\n{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}' |
	"$prefix/bin/gx" lsp 2> /dev/null | grep -q '"hoverProvider":true' || fail "lsp"
[ -f "$prefix/share/man/man1/gx.1" ] && [ "$(cat "$prefix/share/man/man1/gxc.1")" = ".so man1/gx.1" ] || fail "man pages"
cd - > /dev/null
make -s uninstall PREFIX="$prefix"
[ -z "$(find "$prefix" -type f)" ] || fail "uninstall left $(find "$prefix" -type f | head -n 1)"
echo "install: ok"
