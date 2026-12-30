#!/bin/sh
# The docs' single sources (docs/README.md, "Where each fact lives") against
# the tree: every make target is in TESTING.md, every library module in
# SPEC section 13, every document reachable from docs/README.md, and the
# READMEs state no version but gxc's own. Links and code blocks are
# doclinks.sh and guide.sh; the manual is manpage.sh.
set -eu
fail() { echo "FAIL: docs: $*" >&2; exit 1; }
gxc=${GXC:-./gxc}

# make targets that run something other than the build, in TESTING.md
for t in $(grep -oE '^(check-[a-z0-9-]+|bench|irbench|compare|coverage|constfuzz|difffuzz|fmtfuzz|fuzz|growfuzz|libfuzz|marksmut|mutate|smoke|nightly):' Makefile | tr -d :); do
	grep -q -- "$t" docs/project/TESTING.md || fail "make $t is not in docs/project/TESTING.md"
done

# docs/project/CHANGES.md is made from the **Update:** paragraphs of the
# project's history (not in an export, so checked only where it exists)
if [ -f private/docs/project/HISTORY.md ]; then
	sh tools/changes.sh | diff -u docs/project/CHANGES.md - > /dev/null ||
		fail "docs/project/CHANGES.md is stale: sh tools/changes.sh > docs/project/CHANGES.md"
fi

# the lexer's directives and the word nowait, in SPEC section 1
lexsec=$(sed -n '/^- \*\*Lines starting with/,/^- \*\*Nesting/p' docs/SPEC.md)
for d in $(sed -n 's/.*static const char \*const settings\[\] = {\(.*\)};.*/\1/p' src/lex.c | grep -oE '#[a-z]+') '#include' '#link'; do
	printf '%s\n' "$lexsec" | grep -q -- "\`$d" || fail "the directive $d is not in SPEC section 1"
done
grep -q 'nowait. only right before' docs/SPEC.md || fail "nowait is not in SPEC's keyword list"
grep -q 'noalloc.*only right before' docs/SPEC.md || fail "noalloc is not in SPEC's keyword list"
grep -q 'blocks.*only right before' docs/SPEC.md || fail "blocks is not in SPEC's keyword list"
grep -q 'so .waits., section' docs/SPEC.md || fail "waits is not in SPEC's keyword list"

# no public document sends a reader to what the export leaves out
hit=$(grep -snE 'ROADMAP|[Rr]oadmap|HISTORY|(project|the) history' README.md CONTRIBUTING.md docs/*.md \
	docs/project/*.md examples/*/*.md coreutils/*.md tests/*/*.md || true)
[ -z "$hit" ] || fail "a public document names the private roadmap or history: $hit"

# library modules in SPEC section 13
sec=$(sed -n '/^## 13\. Library modules/,/^## 14\./p' docs/SPEC.md)
for f in lib/*.gx; do
	printf '%s\n' "$sec" | grep -q "\`$f\`" || fail "$f is not in SPEC section 13"
	# ... with its status: the second column is stable or experimental
	printf '%s\n' "$sec" | grep -qE "^\| \`$f\` \| (stable|experimental) \| " || fail "$f has no status (stable or experimental) in SPEC section 13"
done

# every document is reachable from docs/README.md (or is the README)
for f in docs/*.md docs/project/*.md; do
	b=$(basename "$f")
	[ "$b" = README.md ] || grep -q -- "$b" docs/README.md || fail "$f is not listed in docs/README.md"
done

# the READMEs name no other version than gxc's
v=$("$gxc" -V | sed 's/^gxc //')
for f in README.md docs/README.md; do
	for w in $(grep -oE '[Vv]ersion [0-9]+\.[0-9]+\.[0-9]+' "$f" | awk '{print $2}'); do
		[ "$w" = "$v" ] || fail "$f says version $w, gxc -V says $v"
	done
done
# the concept budget: how much there is to learn, counted from the source.
# A count that differs from tests/concepts.budget fails: one more keyword,
# builtin, setting, escape rule or diagnostic is a decision, made by editing
# the budget in the same change (and one fewer is a line to be glad to edit).
budget=tests/concepts.budget
[ -f "$budget" ] || fail "no $budget"
count() {
	case $1 in
	keywords) sed -n '/define KEYWORDS/,/^$/p' src/lex.h | grep -o 'X([A-Z_]*,' | wc -l ;;
	builtins) grep -c 'add_global(&c, SYM_BUILTIN' src/check.c ;;
	settings) sed -n 's/.*static const char \*const settings\[\] = {\(.*\)};.*/\1/p' src/lex.c | grep -o '#[a-z]*' | wc -l ;;
	escape-rules) grep -oh 'ecerr([0-9]*,' src/esc*.c | sort -u | wc -l ;;
	errors) grep -c '^#define E[0-9]' src/diag.h ;;
	warnings) grep -c '^#define W[0-9]' src/diag.h ;;
	*) fail "$budget: unknown measure $1" ;;
	esac
}
seen=0
while read -r name want rest; do
	case $name in ''|'#'*) continue ;; esac
	got=$(count "$name")
	got=$((got))
	[ "$got" = "$want" ] || fail "$name: $got in the source, $want in $budget (a decision: change the budget with it)"
	seen=$((seen + 1))
done < "$budget"
[ "$seen" = 6 ] || fail "$budget has $seen measures, 6 wanted"

# every built-in and every method or property of SPEC section 10 is shown in a code
# block of the guide (the 4-space indented paragraphs), unless tests/guide.speconly
# says why not: the guide teaches by examples, and a feature with none is a gap
tmp=$(mktemp -d)
awk '/^    /' docs/GUIDE.md > "$tmp/code"
{
	grep -o 'add_global(&c, SYM_BUILTIN, "[a-z_]*"' src/check.c | sed 's/.*"\(.*\)"/\1/'
	sed -n '/^| On | Methods and properties |/,/^$/p' docs/SPEC.md | sed 1,2d | cut -d'|' -f3 | grep -o '`[^`]*`' |
		tr -d '`' | sed -E 's/^\.//' | grep -oE '^[a-z_]+'
} | awk 'length($0) >= 2' | sort -u > "$tmp/names"
[ -s "$tmp/names" ] || fail "no built-ins or methods found for the guide check"
shown() { awk -v n="$1" 'BEGIN { re = "(^|[^A-Za-z0-9_])" n "([^A-Za-z0-9_]|$)" } $0 ~ re { f = 1; exit } END { exit !f }' "$tmp/code"; }
sed -e '/^#/d' -e '/^$/d' tests/guide.speconly | awk '{print $1}' > "$tmp/only"
for n in $(cat "$tmp/names"); do
	grep -qx -- "$n" "$tmp/only" && continue
	shown "$n" || fail "$n (SPEC section 10) is in no code block of docs/GUIDE.md: show it there, or list it in tests/guide.speconly with the reason"
done
for n in $(cat "$tmp/only"); do
	grep -qx -- "$n" "$tmp/names" || fail "tests/guide.speconly lists $n, which SPEC section 10 does not have"
	! shown "$n" || fail "tests/guide.speconly lists $n, which the guide now shows: remove it from the list"
done
rm -rf "$tmp"
echo docs: ok
