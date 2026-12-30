#!/bin/sh
# make check-guide: the code in docs/GUIDE.md still compiles.
# The guide's code is indented (4 spaces) paragraphs. A block is checked when
# it holds a whole program (a line "fn main(") or when the line above it is
# a marker comment: <!-- gx:check --> (top-level code: an empty main is
# added), <!-- gx:wrap --> (statements: put in a main), <!-- gx:auto -->
# (declarations stay at the top, the statements go in a main), <!-- gx:more -->
# (continues the program of the block before: its declarations come first;
# its own main, or the wrapped statements, replaces the earlier main), and
# <!-- gx:skip --> (can't stand alone: several files). A comment
# <!-- gx:given ... --> (the lines up to a line "-->") before a block supplies
# what the block assumes (a variable, a function), unseen by the reader; the
# block then compiles as with auto. Words after "given": "!" puts the
# statements in a function that returns a result (for ? and failing calls),
# "more" continues the program of the block before: <!-- gx:given ! more -->.
# A first line "@fn name(params) result" in the comment puts the statements in
# that function instead of main (a handler's req): it is checked, not called. Words combine:
# <!-- gx:more wrap -->. A line starting with "$ " ends a program (what a
# tool printed follows it). Checking is gxc's (types, rules), not cc's: fast,
# and the programs' output is not compared. Unmarked fragments are counted by
# level: those numbers are the guide's unchecked part, and should go down. A
# DOC=docs/SPEC.md FENCE=1 checks the SPEC the same way (its ``` fences too). A
# fragment with a "..." placeholder is a sketch, one that starts with a shell
# command or a Dockerfile line is text: neither is counted as unchecked.
set -eu
GXC=${GXC:-$(pwd)/gxc}
doc=${DOC:-docs/GUIDE.md}
[ -x "$GXC" ] || { echo "FAIL: guide: no gxc at $GXC" >&2; exit 1; }
[ -f "$doc" ] || { echo "FAIL: guide: no $doc" >&2; exit 1; }
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: guide: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
# blocks -> $tmp/bNNN.gx, and one line per block in $tmp/index:
#   NNN first-line-in-doc level kinds   (kinds: main, frag, or marker words joined by +)
awk -v D="$tmp" -v FENCE="${FENCE:-0}" '
BEGIN { lvl = "Intro" }
# FENCE=1 (the SPEC): a ``` fence is a block too, its lines as indented ones
FENCE == 1 && /^```/ { if (inb) { flush(); inb = 0 } fenced = !fenced; prevblank = 0; next }
fenced { if (!inb) { inb = 1; start = NR; n = 0; hasmain = 0; stop = 0; mark = pm; pm = ""; sketch = 0; first = "" }
	line = $0
	if (first == "") first = line
	if (line ~ /(^|[ \t{])\.\.\.([ \t}]|$)/) sketch = 1
	buf[++n] = line; if (line ~ /^fn main\(/) hasmain = 1
	next }
function flush(   f, kind) {
	if (n == 0) return
	k++
	kind = mark != "" ? mark : (hasmain ? "main" : (first ~ /^(make|cc|tcc|cd|export|docker|FROM|RUN|COPY|WORKDIR|ENTRYPOINT|[A-Z_]+=|printf|echo|cat|sh|time|\.\/|tools\/|gxc? |\$ )/ ? "text" : (sketch ? "sketch" : "frag")))
	f = sprintf("%s/b%03d.gx", D, k)
	for (i = 1; i <= n; i++) print buf[i] > f
	close(f)
	printf "%03d %d %s %s\n", k, start, lvl, kind >> (D "/index")
	n = 0; hasmain = 0; stop = 0; mark = ""; sketch = 0; first = ""
}
/^## / { if (inb) { flush(); inb = 0 } lvl = $2 ($2 == "Level" ? "_" $3 : ""); gsub(/:/, "", lvl); pm = ""; prevblank = 0; next }
/^<!-- gx:given( [a-z!]+)*[ \t]*$/ { if (inb) { flush(); inb = 0 } ing = 1; gf = sprintf("%s/b%03d.given", D, k + 1); printf "" > gf; pm = $0; sub(/^<!-- gx:/, "", pm); sub(/[ \t]+$/, "", pm); gsub(/ /, "+", pm); next }
ing && /^-->/ { ing = 0; close(gf); prevblank = 0; next }
ing { print > gf; next }
/^<!-- gx:[a-z ]+ -->[ \t]*$/ {
	if (inb) { flush(); inb = 0 }
	pm = $0; sub(/^<!-- gx:/, "", pm); sub(/ -->[ \t]*$/, "", pm); gsub(/ /, "+", pm)
	prevblank = 0; next
}
/^(    |\t)/ && (inb || prevblank) {
	if (!inb) { inb = 1; start = NR; n = 0; hasmain = 0; stop = 0; mark = pm; pm = ""; sketch = 0; first = "" }
	line = $0; sub(/^(    |\t)/, "", line)
	if (first == "") first = line
	if (line ~ /(^|[ \t{])\.\.\.([ \t}]|$)/) sketch = 1
	if (line ~ /^\$ /) stop = 1
	if (!stop) { buf[++n] = line; if (line ~ /^fn main\(/) hasmain = 1 }
	prevblank = 0; next
}
/^[ \t]*$/ { prevblank = 1; next }
{ if (inb) { flush(); inb = 0 } pm = ""; prevblank = 0 }
END { if (inb) flush() }
' "$doc"
[ -f "$tmp/index" ] || { echo "FAIL: guide: no code blocks found in $doc" >&2; exit 1; }
# split a program into its main ($2) and the rest ($3)
splitmain() {
	: > "$2"
	: > "$3"
	awk -v M="$2" -v R="$3" '
		/^fn main\(/ { inmain = 1 }
		{ if (inmain) print > M; else print > R }
		inmain && /^}/ { inmain = 0 }
	' "$1"
}
: > "$tmp/acc" # the declarations of the program being built
nchecked=0
nskip=0
ntext=0
nsketch=0
while read -r id line lvl kind; do
	case $kind in
	skip) nskip=$((nskip + 1)); continue ;;
	text) ntext=$((ntext + 1)); continue ;;
	sketch) nsketch=$((nsketch + 1)); continue ;;
	frag) echo "$lvl" >> "$tmp/unchecked"; [ -z "${LIST:-}" ] || echo "$doc:$line: unchecked ($lvl)"; continue ;;
	esac
	f=$tmp/b$id.gx
	bang=0
	hdr=
	if [ -f "$tmp/b$id.given" ]; then
		# a first line "@fn NAME(PARAMS) RESULT": the statements go in that function
		# (not called: it is checked), for what needs a parameter, like a handler's req
		if head -1 "$tmp/b$id.given" | grep -q '^@fn '; then
			hdr=$(head -1 "$tmp/b$id.given" | sed 's/^@fn //')
			sed 1d "$tmp/b$id.given" > "$tmp/gcomb"
		else
			cp "$tmp/b$id.given" "$tmp/gcomb"
		fi
		case +$kind+ in *+!+*) bang=1 ;; esac
		cat "$f" >> "$tmp/gcomb"
		f=$tmp/gcomb
		kind=$kind+auto
	fi
	more=0
	case +$kind+ in *+more+*) more=1 ;; esac
	[ "$more" = 1 ] || : > "$tmp/acc"
	splitmain "$f" "$tmp/main" "$tmp/decl"
	case +$kind+ in
	*+auto+*)
		: > "$tmp/stmts"
		: > "$tmp/decl2"
		awk -v M="$tmp/stmts" -v R="$tmp/decl2" '
			function isdecl(x) { return x ~ /^(pub[ \t]+)?((noalloc|nowait|blocks|waits)[ \t]+)*(fn|struct|enum|interface|test)[ \t]/ }
			ind { print > R; if (/^}/) ind = 0; next }
			/^C[ \t]*[{][ \t]*$/ { print > R; ind = 1; next }
			isdecl($0) { print > R; if ($0 ~ /[{][ \t]*(\/\/.*)?$/) ind = 1; next }
			/^type[ \t]/ { print > R; if ($0 ~ /[{][ \t]*(\/\/.*)?$/) ind = 1; next }
			/^(import|const|#)/ { print > R; next }
			{ print > M }
		' "$tmp/decl"
		if [ -n "$hdr" ]; then
			{ echo "fn $hdr {"; sed 's/^/\t/' "$tmp/stmts"; echo '}'; echo 'fn main() {}'; } > "$tmp/main"
		elif [ "$bang" = 1 ]; then
			{ echo 'fn demo() ! {'; sed 's/^/\t/' "$tmp/stmts"; echo '}'; echo 'fn main() { demo() or {} }'; } > "$tmp/main"
		else
			{ echo 'fn main() {'; sed 's/^/\t/' "$tmp/stmts"; echo '}'; } > "$tmp/main"
		fi
		cp "$tmp/decl2" "$tmp/decl" ;;
	*+wrap+*) { echo 'fn main() {'; sed 's/^/\t/' "$tmp/decl"; echo '}'; } > "$tmp/main"; : > "$tmp/decl" ;;
	esac
	[ -s "$tmp/main" ] || echo 'fn main() {}' > "$tmp/main"
	# imports first (in the order they come), then the rest
	cat "$tmp/acc" "$tmp/decl" > "$tmp/all"
	{ grep '^import ' "$tmp/all" | awk '!seen[$0]++' || true; { grep -v '^import ' "$tmp/all" || true; }; cat "$tmp/main"; } > "$tmp/prog.gx"
	nchecked=$((nchecked + 1))
	if ! "$GXC" "$tmp/prog.gx" > /dev/null 2> "$tmp/err"; then
		echo "FAIL: guide: $doc:$line: the block there does not compile (as $kind):" >&2
		sed "s|$tmp/prog.gx:|  program line |" "$tmp/err" | head -5 >&2
		exit 1
	fi
	cp "$tmp/all" "$tmp/acc"
done < "$tmp/index"
[ "$nchecked" -gt 0 ] || { echo "FAIL: guide: no block was checked" >&2; exit 1; }
unchecked=0
perlevel=
if [ -f "$tmp/unchecked" ]; then
	unchecked=$(wc -l < "$tmp/unchecked" | tr -d ' ')
	perlevel=$(sort "$tmp/unchecked" | uniq -c | awk '{printf " %s %s,", $2, $1}' | sed 's/,$//; s/_/ /g')
fi
echo "guide ok: $nchecked blocks compiled; not checked: $unchecked fragments$perlevel, $nsketch sketches (with ...), $nskip skipped, $ntext shell and output"
