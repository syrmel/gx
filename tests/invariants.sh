#!/bin/sh
# make check-invariants (in make check): docs/project/INVARIANTS.md against the
# compiler. Every escape error of src/escape.c (ecerr(n, ...)) has a
# "### Rule n:" section and every section an error; each section's
# "**Tests**:" list is exactly the tests/check/*_fail.gx programs whose
# errors change when rule n is switched off (GXC_MUTATE=n). Honours GXC.
set -eu
bin=${GXC:-./gxc}
doc=docs/project/INVARIANTS.md
. tests/lib.sh
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: invariants: $*" >&2; exit 1; }

grep -oh 'ecerr([0-9]*,' src/esc*.c | tr -dc '0-9\n' | sort -n -u > "$tmp/code"
sed -n 's/^### Rule \([0-9]*\):.*/\1/p' "$doc" | sort -n -u > "$tmp/doc"
cmp -s "$tmp/code" "$tmp/doc" ||
	fail "rules in src/esc*.c and $doc differ: $(diff "$tmp/code" "$tmp/doc" | grep '^[<>]' | tr '\n' ' ')"

# what each rule's tests are, from the compiler
for f in tests/check/*_fail.gx; do
	"$bin" "$f" > /dev/null 2> "$tmp/$(basename "$f").base" || true
done
rule() { # id: the tests whose errors change without rule id, sorted
	for f in tests/check/*_fail.gx; do
		b=$(basename "$f")
		GXC_MUTATE=$1 "$bin" "$f" > /dev/null 2> "$tmp/$b.$1" || true
		cmp -s "$tmp/$b.base" "$tmp/$b.$1" || echo "${b%_fail.gx}"
	done | sort > "$tmp/got.$1"
}
n=0
for id in $(cat "$tmp/code"); do
	rule "$id" &
	n=$((n + 1))
	[ $((n % $(njobs))) -ne 0 ] || wait
done
wait
bad=0
for id in $(cat "$tmp/code"); do
	awk -v id="$id" '
		$0 ~ "^### Rule " id ":" { on = 1; next }
		/^### / { on = 0 }
		on && /^- \*\*Tests\*\*:/ { s = $0; while (match(s, /`[^`]*`/)) { print substr(s, RSTART + 1, RLENGTH - 2); s = substr(s, RSTART + RLENGTH) } }
	' "$doc" | sort > "$tmp/want.$id"
	if ! cmp -s "$tmp/want.$id" "$tmp/got.$id"; then
		echo "FAIL: invariants: rule $id: $doc lists [$(tr '\n' ' ' < "$tmp/want.$id")], the compiler says [$(tr '\n' ' ' < "$tmp/got.$id")]" >&2
		bad=1
	fi
done
[ $bad = 0 ] || exit 1
# every error of the escape pass is classified (section 8): its code is a row
# of the table, with the rule it is raised under, and a judgment
grep -oh '\bE2[0-9][0-9][0-9]\b' src/esc*.c src/borrow.c | sort -u > "$tmp/ecodes"
# -E: BSD sed (macOS) has no \| in a basic expression
sed -nE 's/^\| (E2[0-9]{3}) \| [^|]* \| (J|J-up|K|K1|K2|other) \| .*/\1/p' "$doc" | sort -u > "$tmp/tcodes"
cmp -s "$tmp/ecodes" "$tmp/tcodes" ||
	fail "error codes in src/esc*.c, src/borrow.c and the table of section 8 of $doc differ: $(diff "$tmp/ecodes" "$tmp/tcodes" | grep '^[<>]' | tr '\n' ' ')"
# the files mirror the table: a case of J is raised where stores are judged (esc_store.c) or in escape.c
# or esc_call.c, a case of K in those, esc_excl.c or borrow.c, the rest in esc_wait.c or esc_grow.c
sed -nE 's/^\| (E2[0-9]{3}) \| [^|]* \| (J|J-up|K|K1|K2|other) \| .*/\1 \2/p' "$doc" | while read -r code j; do
	where=$(grep -lw "$code" src/esc*.c src/borrow.c | tr '\n' ' ')
	case "$j:$where" in
	J:"src/esc_store.c " | J-up:"src/esc_store.c " | K1:"src/esc_store.c " | K2:"src/esc_store.c " | J:"src/escape.c " | J:"src/esc_call.c " | J-up:"src/escape.c " | J-up:"src/esc_call.c " | K:"src/escape.c " | K:"src/esc_call.c " | K:"src/esc_excl.c " | K:"src/borrow.c " | K1:"src/escape.c " | K1:"src/esc_call.c " | K1:"src/borrow.c " | K2:"src/escape.c " | K2:"src/esc_call.c " | other:"src/esc_wait.c " | other:"src/esc_grow.c ") ;;
	*) echo "FAIL: invariants: $code is a case of $j in section 8 of $doc, but is raised in: $where" >&2; exit 1 ;;
	esac
done || exit 1
# a numbered rule's code in the table is the one the source raises it under
cat src/esc*.c | tr '\n' ' ' | grep -o 'ecerr([0-9]*, [^,]*, [^,]*, E2[0-9]*' | sed 's/ecerr(\([0-9]*\),.*, \(E2[0-9]*\)$/\2 \1/' | sort -u > "$tmp/pairs"
sed -n 's/^| \(E2[0-9][0-9][0-9]\) | \([0-9][0-9]*\) | .*/\1 \2/p' "$doc" | sort -u > "$tmp/tpairs"
cmp -s "$tmp/pairs" "$tmp/tpairs" ||
	fail "rule numbers of the error codes differ between src/esc*.c and section 8 of $doc: $(diff "$tmp/pairs" "$tmp/tpairs" | grep '^[<>]' | tr '\n' ' ')"
echo "invariants: $(wc -l < "$tmp/code") rules, $(wc -l < "$tmp/ecodes") errors each classified, each rule documented with its tests"
