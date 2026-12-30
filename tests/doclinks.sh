#!/bin/sh
# make check-doclinks: the documents still point at things that exist.
#  1. every relative markdown link [text](path) in README.md and docs/
#     names an existing file (a #anchor is not checked);
#  2. every "docs/...md" path written anywhere in the repo's tracked text
#     files names an existing file.
set -eu
git ls-files > /dev/null 2>&1 || exec sh tests/skip.sh git "doclinks: no git or no git tree: tracked files not listed"
[ -f docs/SPEC.md ] || { echo "FAIL: doclinks: run from the repo root" >&2; exit 1; }
tmp=$(mktemp -d)
t=${TMPDIR:-/tmp} # macOS ends it in /
case $tmp in /tmp/*|"${t%/}"/*) ;; *) echo "FAIL: doclinks: odd mktemp dir $tmp" >&2; exit 1 ;; esac
trap 'rm -rf "$tmp"' EXIT
# 1. links, one "file:target" per line
for f in README.md docs/*.md docs/project/*.md private/docs/project/*.md; do
	[ -f "$f" ] || continue # (private/ is not in an export)
	d=$(dirname "$f")
	grep -oE '\]\([^)[:space:]]+\)' "$f" | sed 's/^](//; s/)$//; s/#.*//' | while read -r t; do
		case $t in http:* | https:* | mailto:*) continue ;; esac
		# only targets that look like files (G code has things like ](v) in it)
		printf '%s\n' "$t" | grep -qE '^[A-Za-z0-9_./-]*[A-Za-z0-9_-]\.[a-z]{1,4}$' || continue
		[ -e "$d/$t" ] || echo "$f: broken link: $t"
	done
done > "$tmp/1"
# 2. docs/ paths in tracked text files
git ls-files | grep -v '\.o$' | while read -r f; do
	[ -f "$f" ] || continue
	grep -IoE '(private/)?docs/[A-Za-z0-9_./-]*[A-Za-z0-9_]\.md' "$f" 2> /dev/null | sort -u | while read -r p; do
		case $p in private/*) continue ;; esac # (named in a public file, absent from an export)
		[ -e "$p" ] || echo "$f: no such document: $p"
	done
done > "$tmp/2"
cat "$tmp/1" "$tmp/2" > "$tmp/all"
if [ -s "$tmp/all" ]; then
	cat "$tmp/all" >&2
	echo "FAIL: doclinks: broken references above" >&2
	exit 1
fi
echo "doclinks ok"
