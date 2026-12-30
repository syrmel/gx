#!/bin/sh
# tests/diag.sh (make test): the codes of gxc's errors and warnings are kept
# honest.
#   - src/diag.h and docs/ERRORS.md name the same codes (diag.h is generated
#     from the doc by tools/errcat.py);
#   - every code a source file names is in the registry and not marked (gone);
#   - the codes no golden shows are no more than tests/diag.floor says; the
#     floor only goes down (a new message comes with a test), and the script
#     fails when it could be lowered;
#   - with python3: errcat's output is what is checked in.
set -eu
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "diag: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT

sed -n 's/^#define \([EW][0-9][0-9][0-9][0-9]\) .*/\1/p' src/diag.h | sort > "$tmp/header"
sed -n 's/^### \([EW][0-9][0-9][0-9][0-9]\) .*/\1/p' docs/ERRORS.md | sort > "$tmp/doc"
sed -n 's/^### \([EW][0-9][0-9][0-9][0-9]\) (gone) .*/\1/p' docs/ERRORS.md | sort > "$tmp/gone"
cat src/*.c | grep -o '\b[EW][0-9][0-9][0-9][0-9]\b' | sort -u > "$tmp/used"

cmp -s "$tmp/header" "$tmp/doc" || {
	echo "diag: FAIL: src/diag.h and docs/ERRORS.md differ in codes: run tools/errcat.py" >&2
	diff "$tmp/header" "$tmp/doc" | head -5 >&2
	exit 1
}
bad=$(comm -23 "$tmp/used" "$tmp/doc"; comm -12 "$tmp/used" "$tmp/gone")
[ -z "$bad" ] || { echo "diag: FAIL: used in src but not live in docs/ERRORS.md: $bad" >&2; exit 1; }

# codes some golden shows: "... [E1042]" at the end of a diagnostic line
# (find, not grep --include: BusyBox's grep has none)
find tests \( -name '*.err' -o -name out -o -name '*.out' -o -name expected \) -type f -exec cat {} + |
	grep -oE ' \[[EW][0-9]{4}\]$' | tr -d ' []' | sort -u > "$tmp/shown"
comm -23 "$tmp/doc" "$tmp/gone" > "$tmp/live"
comm -23 "$tmp/live" "$tmp/shown" > "$tmp/unshown"
n=$(wc -l < "$tmp/unshown" | tr -d ' ')
floor=$(cat tests/diag.floor)
[ "$n" -le "$floor" ] || {
	echo "diag: FAIL: $n codes have no golden, the floor is $floor; add a test for:" >&2
	head -20 "$tmp/unshown" >&2
	exit 1
}
[ "$n" -ge "$floor" ] || { echo "diag: FAIL: only $n codes have no golden: lower tests/diag.floor to $n" >&2; exit 1; }

if command -v python3 > /dev/null; then
	python3 -I tools/errcat.py --check || exit 1
else
	sh tests/skip.sh python3 "diag's errcat check needs python3" || exit 1
fi
# gx explain: a code's entry, and a refusal of one that doesn't exist
sh tools/gx explain E1105 | grep -q '^### E1105 ' || { echo "diag: FAIL: gx explain E1105" >&2; exit 1; }
if sh tools/gx explain E9999 > /dev/null 2>&1; then echo "diag: FAIL: gx explain E9999 should fail" >&2; exit 1; fi
# gx check: status only; a good file is silent, a bad one fails, any bad one fails all
printf 'fn main() {\n\tprint("a")\n}\n' > "$tmp/ok.gx"
printf 'fn main() { x }\n' > "$tmp/bad.gx"
[ -z "$(sh tools/gx check "$tmp/ok.gx" 2>&1)" ] || { echo "diag: FAIL: gx check of a good file wrote output" >&2; exit 1; }
if sh tools/gx check "$tmp/ok.gx" "$tmp/bad.gx" > /dev/null 2>&1; then echo "diag: FAIL: gx check should fail on a bad file" >&2; exit 1; fi
# gx run: the C compiler's error names the G file where it is (an absolute #line)
printf 'fn C.nope(x f64) f64\nfn main() {\n\tprint(C.nope(2.0))\n}\n' > "$tmp/c.gx"
here=$(pwd)
real=$(cd "$tmp" && pwd)
(cd "$tmp" && GX_CACHE="$tmp/cache" GXC="$here/gxc" sh "$here/tools/gx" run -g c.gx 2>&1 || true) > "$tmp/cerr"
grep -q "^$real/c.gx:" "$tmp/cerr" || { cat "$tmp/cerr" >&2; echo "diag: FAIL: the C compiler's error doesn't name $real/c.gx" >&2; exit 1; }
# a misspelt library module: the nearest file in G's library
printf 'import "lib/strngs.gx"\nfn main() {}\n' > "$tmp/im.gx"
./gxc "$tmp/im.gx" 2>&1 | grep -q 'did you mean "lib/strings.gx"?' || { echo "diag: FAIL: E3002 gives no did-you-mean for lib/strngs.gx" >&2; exit 1; }
echo "diag: ok ($(wc -l < "$tmp/live" | tr -d ' ') codes, $n without a golden)"
