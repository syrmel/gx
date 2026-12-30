#!/bin/sh
# Row 4 of the kill-criteria draft: annotations a program carries only for
# memory safety, G against Rust. The rule is in tests/race/README.md.
# usage: tests/race/count.sh [NAME:G_ENTRIES:RUST_FILES ...]
#   G_ENTRIES: space-separated; an entry is FILE, or FILE#BEGIN#END to count
#   only from the first line matching BEGIN to the one before the first
#   matching END (awk regexps; no spaces: use a dot), so both sides count the
#   same functions.
#   RUST_FILES: space-separated files.
#   default: the programs of the pilot (json is counted with the hash-map
#   variant, the like-for-like one; json.rs, with pair slices, has the same
#   annotations) and of the corpus (tests/corpus): a port's own program or
#   library file on each side, without the test drivers; what G takes from
#   lib/ (flag, io, regex) and Rust from corpus/rust/src/{cli,cffi}.rs is
#   counted on neither. fold and paste count the UTF-8 decoder on both sides.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
c=$root/tests/corpus
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

[ $# -gt 0 ] || set -- \
	"trees:$root/tests/compare/trees.gx:$here/rust/src/bin/trees.rs" \
	"wordfreq:$root/tests/compare/wordfreq.gx:$here/rust/src/bin/wordfreq.rs" \
	"json_map:$root/lib/json.gx#^struct.Parser#^//.compact $here/json.gx:$here/rust/src/bin/json_map.rs" \
	"book:$root/tests/book/slab.gx $root/tests/book/msg.gx:$here/rust/src/bin/book.rs" \
	"nl:$c/nl.gx:$c/rust/src/bin/nl.rs" \
	"fold:$c/fold.gx:$c/rust/src/bin/fold.rs $c/rust/src/utf8.rs" \
	"paste:$c/paste.gx:$c/rust/src/bin/paste.rs $c/rust/src/utf8.rs" \
	"inih:$c/inih/ini.gx:$c/rust/src/inih.rs" \
	"jsmn:$c/jsmn/jsmn.gx:$c/rust/src/jsmn.rs" \
	"tinyexpr:$c/tinyexpr/te.gx:$c/rust/src/tinyexpr.rs" \
	"pico:$c/picohttpparser/pico.gx:$c/rust/src/pico.rs" \
	"outyet:$c/outyet/outyet.gx:$c/rust/src/outyet.rs $c/rust/src/bin/outyet.rs"

# strip: strings blanked, // comments gone, blank lines gone (stdin to stdout)
strip() {
	sed -e 's/"\([^"\\]\|\\.\)*"/""/g' -e 's://.*$::' | grep -v '^[[:space:]]*$' || true
}

# gsrc ENTRIES: the G source to count, entries joined
gsrc() {
	for e in $1; do
		case $e in
		*#*)
			f=${e%%#*}
			r=${e#*#}
			awk -v b="${r%%#*}" -v e="${r#*#}" '$0 ~ b { on = 1 } on && $0 ~ e { exit } on' "$f" ;;
		*) cat "$e" ;;
		esac
	done
}

# gsigs FILE: the text of G fn signatures (one line each, up to the first '{')
gsigs() { grep -E '^[[:space:]]*(pub[[:space:]]+)?fn[[:space:]]' "$1" | sed 's/{.*//'; }

# rsigs FILE: Rust fn signatures, across lines, up to the first '{' or ';'
rsigs() {
	awk '
		cap { buf = buf " " $0 }
		!cap && $0 ~ /(^|[ \t])fn[ \t]+[A-Za-z_]/ { cap = 1; buf = $0 }
		cap && buf ~ /[{;]/ { sub(/[{;].*/, "", buf); print buf; cap = 0; buf = "" }
	' "$1"
}

count() { grep -oE "$1" "$2" | wc -l; }

printf '| program | lang | lines | annotations | per KLOC | %% of lines | detail |\n'
printf '|---|---|---:|---:|---:|---:|---|\n'
: > "$tmp/view"
for spec; do
	name=${spec%%:*}
	rest=${spec#*:}
	gents=${rest%:*}
	rfile=${rest##*:}

	gsrc "$gents" | strip > "$tmp/g"
	gl=$(wc -l < "$tmp/g")
	gsigs "$tmp/g" > "$tmp/gs"
	gm=$(grep -oE '\b(mut|into|keep)\b' "$tmp/gs" | wc -l)
	gf=$(count '\blift\(' "$tmp/g")
	ga=$((gm + gf))

	# shellcheck disable=SC2086 # a list of files
	cat $rfile | strip > "$tmp/r"
	rl=$(wc -l < "$tmp/r")
	rsigs "$tmp/r" > "$tmp/rs"
	# lifetimes: 'a but not 'static, '_ , a char literal or a label ('x: loop)
	rlt=$(sed -E "s/'[a-z_][a-z0-9_]*:[[:space:]]*(loop|for|while)/ \1/g; s/'static//g; s/'_//g; s/'.'//g" "$tmp/r" |
		grep -oE "'[a-z][a-z0-9_]*" | wc -l)
	rmu=$(grep -oE "&('[a-z_]+ )?mut\b" "$tmp/rs" | wc -l)
	rar=$(grep -oE '\b(Bump|Arena<)' "$tmp/rs" | wc -l)
	rrc=$(count '\b(Rc|RefCell|Cell)<' "$tmp/r")
	# their counterparts between threads: Arc<, Mutex<, RwLock<, and an atomic
	# as the type of a field or parameter (README: added 2026-11-25)
	rth=$(count '\b(Arc|Mutex|RwLock)<|:[[:space:]]*Atomic(Bool|U8|U16|U32|U64|Usize|I8|I16|I32|I64|Isize|Ptr)\b' "$tmp/r")
	run=$(count '\bunsafe\b' "$tmp/r")
	ra=$((rlt + rmu + rar + rrc + rth))

	row() { # LANG LINES ANN DETAIL
		awk -v n="$name" -v l="$1" -v c="$2" -v a="$3" -v d="$4" 'BEGIN {
			printf "| %s | %s | %d | %d | %.1f | %.2f%% | %s |\n", n, l, c, a, a * 1000 / c, a * 100 / c, d }'
	}
	row G "$gl" "$ga" "marks $gm, lift $gf"
	row Rust "$rl" "$ra" "lifetimes $rlt, &mut params $rmu, arena params $rar, Rc/RefCell/Cell $rrc, between threads $rth; unsafe $run (not counted)"
	echo "$name $ga $ra" >> "$tmp/view"
done

# row 4's view: a win is G at most half of Rust's count; equal counts are
# ties, listed apart and left out of the share
awk 'BEGIN { print ""; print "| program | G | Rust | G/Rust | verdict |"; print "|---|---:|---:|---:|---|" }
	{
		g = $2; r = $3
		v = (g == r) ? "tie (excluded)" : (2 * g <= r) ? "win (at most half)" : (g < r) ? "fewer, not half" : "loss (G more)"
		printf "| %s | %d | %d | %s | %s |\n", $1, g, r, (r == 0 ? "-" : sprintf("%.2f", g / r)), v
		if (g != r) { n++; if (2 * g <= r) w++ }
	}
	END { printf "\nof %d programs without a tie, %d wins (%s)\n", n, w, (n ? sprintf("%d%%", 100 * w / n) : "-") }' "$tmp/view"
