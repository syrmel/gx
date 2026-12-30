#!/bin/sh
# make check-grammar: tools/grammar.ebnf against the parser, both ways.
#   N=sentences (default 400)  FROM=first seed
# 1. every production names a function that is in src/parse.c (@parse)
# 2. the token stream (gxc -t) of each program in tests/grammar.corpus is in the grammar (the
#    files of the repository that parse; the report says how many the grammar covers)
# 3. N sentences made from the grammar are accepted by gxc -p: the grammar is not wider
#    than the language
# 4. N/2 mutated sentences (a token deleted, doubled, swapped or replaced) that the grammar
#    still accepts are accepted by gxc -p: the grammar is not looser than the parser (but for
#    an import of a file that is not there, and a name `into` or `keep` where a mark may
#    stand: the parser reads it as the mark; both are counted)
# 5. docs/GRAMMAR.md is what tools/grammar.sh prints
# 6. a ratchet, at the default N and FROM: the mutants the grammar refuses and the parser
#    accepts (valid G outside the grammar: a directive line without its separator, parser
#    leniencies, forms the grammar leaves out) are no more than tests/grammar.floor says;
#    the floor only goes down (extend the grammar, or tighten the parser), and the script
#    fails when it can be lowered. Other N or FROM: reported, not held. Needs python3.
set -u
update=0
[ "${1:-}" = -u ] && update=1 # rewrite tests/grammar.corpus: the files the grammar covers now
bin=${GXC:-./gxc}
if ! command -v python3 > /dev/null; then
	exec sh tests/skip.sh python3 'grammar needs python3'
fi
g="python3 -I tools/grammar.py"
n=${N:-400}
from=${FROM:-1}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail=0
bad() { echo "FAIL: grammar: $*"; fail=1; }

for fn in $($g parsefns); do
	grep -qE "^(static )?[a-z_ ]+ \**$fn\(" src/parse.c || bad "@parse $fn: no such function in src/parse.c"
done

for f in tests/core/g/*.gx $(cat tests/grammar.corpus); do
	"$bin" -t "$f" > "$tmp/t" 2>&1 || { bad "$f: gxc -t fails"; continue; }
	out=$($g check "$tmp/t") || bad "$f: $out"
done
echo 'fn imp() {}' > "$tmp/imp.gx"
all=0; inside=0
for f in tests/parse/*.gx tests/run/*.gx lib/*.gx coreutils/*.gx examples/*.gx; do
	case $f in *_fail.gx) continue ;; esac
	"$bin" -p "$f" > /dev/null 2>&1 || continue
	all=$((all + 1))
	"$bin" -t "$f" > "$tmp/t" 2> /dev/null && $g check "$tmp/t" > /dev/null 2>&1 && { inside=$((inside + 1)); echo "$f" >> "$tmp/cover"; }
done
[ $update = 1 ] && { cp "$tmp/cover" tests/grammar.corpus; echo "blessed: tests/grammar.corpus"; }
[ "$inside" -eq "$all" ] || bad "$((all - inside)) files of the repository parse but are not in the grammar (the grammar covers the whole language)"
[ "$inside" -ge "$(wc -l < tests/grammar.corpus)" ] || bad "tests/grammar.corpus lists files the grammar no longer covers"
[ "$inside" -gt "$(wc -l < tests/grammar.corpus)" ] && echo "note: the grammar now covers files not in tests/grammar.corpus: $inside, listed $(wc -l < tests/grammar.corpus) (sh tests/grammar.sh -u)" 

split() { awk -v d="$tmp" -v p="$1" '/^=== /{f=d"/"p$2".gx"; next} {print > f}'; }
$g gen "$n" "$from" | split s
for f in "$tmp"/s*.gx; do
	"$bin" -p "$f" > /dev/null 2> "$tmp/err" || { bad "generated sentence $(basename "$f") is refused: $(head -1 "$tmp/err" | cut -d' ' -f2- | cut -c1-100): $(cut -c1-120 "$f")"; break; }
done
$g mutants $((n / 2)) "$from" | split m
corner=0
for f in "$tmp"/m*.gx; do
	"$bin" -p "$f" > /dev/null 2> "$tmp/err" && continue
	if grep -q 'cannot import' "$tmp/err" || grep -qwE 'into|keep' "$f"; then corner=$((corner + 1)); continue; fi
	bad "mutant $(basename "$f") is in the grammar but refused: $(head -1 "$tmp/err" | cut -d' ' -f2- | cut -c1-100): $(cut -c1-120 "$f")"
	break
done

sh tools/grammar.sh | diff -u docs/GRAMMAR.md - > /dev/null || bad "docs/GRAMMAR.md is stale: sh tools/grammar.sh > docs/GRAMMAR.md"

$g rejected $((n * 3)) "$from" | split r
open=0; sample=
for f in "$tmp"/r*.gx; do
	"$bin" -p "$f" > /dev/null 2>&1 || continue
	open=$((open + 1))
	[ -n "$sample" ] || sample=$(cut -c1-160 "$f" | head -n 3)
done
if [ "$n" = 400 ] && [ "$from" = 1 ]; then
	floor=$(cat tests/grammar.floor)
	[ "$open" -le "$floor" ] || bad "$open refused mutants are valid G, the floor is $floor: extend tools/grammar.ebnf or tighten the parser; one of them: $sample"
	[ "$open" -ge "$floor" ] || bad "only $open refused mutants are valid G: lower tests/grammar.floor to $open"
fi
[ $fail = 0 ] && echo "grammar: ok ($(ls "$tmp"/s*.gx | wc -l) sentences, $(ls "$tmp"/m*.gx | wc -l) mutants ($corner in the corners above); $inside of $all files of the repository are in the grammar; $open of $(ls "$tmp"/r*.gx | wc -l) refused mutants are valid G outside it)"
exit $fail
