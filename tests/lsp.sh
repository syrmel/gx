#!/bin/sh
# make test: tools/gx lsp in one scripted session (tests/lspclient.gx writes the
# requests and summarizes the responses) on examples/gkv.gx. Honours GXC.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-./gxc}
sh tools/gx -o "$tmp/lsp" tools/lsp.gx
sh tools/gx -o "$tmp/client" tests/lspclient.gx
"$tmp/client" requests examples/gkv.gx > "$tmp/in"
st=0
"$tmp/lsp" < "$tmp/in" > "$tmp/out" || st=$?
[ $st -eq 0 ] || { echo "FAIL: gx lsp exited with $st" >&2; exit 1; }
"$tmp/client" summary examples/gkv.gx < "$tmp/out" > "$tmp/summary"
diff -u tests/lsp.out "$tmp/summary"
# hovers say what is read-only where the type doesn't (read in place
# through a read-only pointer, or bound in place), never "const" (SPEC 9.9)
"$GXC" -i tests/run/constptr.gx > "$tmp/idx"
for h in 'm map[string]int (read-only: through &Cfg)' 'first Row (read-only: through &Table)' \
         'x Row (read-only)' 'a Expr.Add (read-only)'; do
	grep -qF "\"hover\": \"$h\"" "$tmp/idx" || { echo "FAIL: gxc -i: no hover '$h'" >&2; exit 1; }
done
! grep -q '"hover": "[^"]*const [&[]' "$tmp/idx" || { echo "FAIL: gxc -i: const in a hover" >&2; exit 1; }
# a second name of a writable view is writable ("w", the editor's mark), a
# fresh value or parameter without mut isn't (tests/run/secondname.gx)
"$GXC" -i tests/run/secondname.gx > "$tmp/idx"
for h in 'ys []int (writable)", "def": [0, 11, 2], "w": true' 'mut q &P", "def": [0, 29, 2], "w": true' \
         'd []int (writable)'; do
	grep -qF "\"hover\": \"$h" "$tmp/idx" || { echo "FAIL: gxc -i: no hover '$h'" >&2; exit 1; }
done
# a parameter of a copied type is scratch: hover says so, no "w" mark (not underlined)
printf 'fn f(p int) int {\n\tp++\n\treturn p\n}\nfn main() { println(f(1)) }\n' > "$tmp/scratch.gx"
"$GXC" -i "$tmp/scratch.gx" > "$tmp/idx"
grep -qF '"hover": "scratch p int"' "$tmp/idx" || { echo "FAIL: gxc -i: no scratch hover" >&2; exit 1; }
! grep -q '"w": true' "$tmp/idx" || { echo "FAIL: gxc -i: scratch marked writable" >&2; exit 1; }
grep -qF '"hover": "fn f(p int) int\n// pure:' "$tmp/idx" || { echo "FAIL: gxc -i: no pure in a hover" >&2; exit 1; }
# the definition's name hovers like a call, and a // comment right above a
# function (its first 3 lines) is in both
printf '// one\n// two\n// three\n// four\nfn f(p int) int {\n\treturn p\n}\n\n// apart\n\nfn g() int {\n\treturn f(1)\n}\nfn main() { println(g()) }\n' > "$tmp/doc.gx"
"$GXC" -i "$tmp/doc.gx" > "$tmp/idx"
grep -qF '"line": 5, "col": 4, "len": 1, "hover": "fn f(p int) int\n// one\n// two\n// three\n// pure' "$tmp/idx" || { echo "FAIL: gxc -i: no definition hover with comments" >&2; exit 1; }
grep -qF '"line": 12, "col": 9, "len": 1, "hover": "fn f(p int) int\n// one\n// two\n// three\n// pure' "$tmp/idx" || { echo "FAIL: gxc -i: no comments at a call" >&2; exit 1; }
! grep -qF 'apart' "$tmp/idx" || { echo "FAIL: gxc -i: a comment after a blank line is a doc" >&2; exit 1; }
# a pure function's name, declared and called, is marked "p" (the editor's pure colour)
printf 'fn sq(x int) int {\n\treturn x * x\n}\n\nfn main() {\n\tprintln(sq(3))\n}\n' > "$tmp/p.gx"
"$GXC" -i "$tmp/p.gx" > "$tmp/idx"
[ "$(grep -c '"p": true' "$tmp/idx")" = 2 ] || { echo "FAIL: gxc -i: sq not marked pure twice" >&2; exit 1; }
! grep -q '"hover": "fn main.*"p"' "$tmp/idx" || { echo "FAIL: gxc -i: main marked pure" >&2; exit 1; }
echo "lsp: ok"
