#!/bin/sh
# usage: [CASES_FROM=COMMIT] tests/reverts.sh [COMMIT...]
# Who checks the checks: for each commit, the cases it added to
# tests/breakchecks.sh must FAIL when that commit's own fix is reverted. A
# case that passes without its fix tests nothing. Default COMMITs: those of
# the last two days that touched tests/breakchecks.sh (the nightly runs it so).
# CASES_FROM=X: take the cases from commit X, when a case came after its fix.
#
# For a commit C: the current tree, with every file C modified (but
# tests/breakchecks.sh and src/) put back as it was before C, and gxc as built;
# then both tiers of the current breakchecks.sh run in it. Each case C added
# (a `broken "NAME"` line) must appear as a FAIL line: "passed" (the check
# said nothing: the fix is what the case tests) or "failed, but not with ..."
# (the old script fails, differently: reported, not an error).
#
# tests/reverts.known: cases that pass without their fix for a stated reason
# (the guard came in an earlier commit; the file is new). Each is a claim a
# reader can check; "known" lines are shown, not hidden.
#
# Limits (TESTING.md): only `broken` cases are looked at, not the inline ones;
# a fix in src/ is not reverted (gxc stays as built); a file C added or deleted
# stays as it is; a commit that fixes a check without adding a case is not seen
# (the rule: a fix comes with its case); this script is not itself reverted:
# it is the end of the chain, small enough to read.
set -u
gxc=${GXC:-$(pwd)/gxc}
[ -x "$gxc" ] || { echo "FAIL: reverts: no gxc at $gxc" >&2; exit 1; }
git rev-parse --git-dir > /dev/null 2>&1 || { echo "FAIL: reverts: not a git tree" >&2; exit 1; }
if [ $# -gt 0 ]; then
	commits=$*
else
	commits=$(git log --since='2 days ago' --format=%h --reverse -- tests/breakchecks.sh)
fi
if [ -z "$commits" ]; then
	echo "reverts: no commit to look at"
	exit 0
fi
tmp=$(mktemp -d) && [ -d "$tmp" ] || { echo "FAIL: reverts: mktemp failed" >&2; exit 1; }
trap 'rm -rf "$tmp"' EXIT
bad=0 looked=0
for c in $commits; do
	p=$(git rev-parse --verify -q "$c^") || { echo "reverts: $c: no parent: skipped"; continue; }
	git show "${CASES_FROM:-$c}" -- tests/breakchecks.sh | sed -n 's/^+[[:space:]]*broken "\([^"]*\)".*/\1/p' > "$tmp/cases"
	if [ ! -s "$tmp/cases" ]; then
		echo "reverts: $c: adds no broken case: nothing to revert against"
		continue
	fi
	t=$tmp/$c
	mkdir "$t"
	git archive HEAD | tar -x -C "$t"
	cp "$gxc" "$t/gxc"
	n=0
	for f in $(git diff --name-only --diff-filter=M "$p" "$c" | grep -v '^tests/breakchecks.sh$' | grep -v '^src/'); do
		[ -d "$(dirname "$t/$f")" ] || continue # (private/ is export-ignored: not in the archive)
		git show "$p:$f" > "$t/$f" && n=$((n + 1))
	done
	(cd "$t" && GXC="$t/gxc" sh tests/breakchecks.sh > "$tmp/fast.out" 2>&1)
	cp "$tmp/fast.out" "$tmp/all.out"
	missing=0
	while IFS= read -r name; do
		grep -qF "FAIL: breakchecks: $name:" "$tmp/fast.out" || missing=1
	done < "$tmp/cases"
	if [ $missing = 1 ]; then # the rest may be in the slow tier
		(cd "$t" && GXC="$t/gxc" sh tests/breakchecks.sh --slow > "$tmp/slow.out" 2>&1)
		cat "$tmp/slow.out" >> "$tmp/all.out"
	fi
	while IFS= read -r name; do
		looked=$((looked + 1))
		line=$(grep -F "FAIL: breakchecks: $name:" "$tmp/all.out" | head -n 1)
		case $line in
		*": passed") echo "ok         $c: $name: fails with the fix reverted" ;;
		*"failed, but not with"*) echo "ok         $c: $name: the old script fails differently" ;;
		"") why=$(awk -F'\t' -v n="$name" '$1 == n { print $2; exit }' tests/reverts.known 2> /dev/null)
			if [ -n "$why" ]; then echo "known      $c: $name: passes without its fix: $why"; else echo "NOT FAILED $c: $name: passes with $n files put back: its fix is in another commit (CASES_FROM=), in a file $c added, or the case guards behaviour that was already right (then add it, with the reason, to tests/reverts.known)"; bad=$((bad + 1)); fi ;;
		esac
	done < "$tmp/cases"
	rm -rf "$t"
done
echo "reverts: $looked cases of $(echo "$commits" | wc -w) commits, $bad that pass without their fix"
[ "$bad" = 0 ]
