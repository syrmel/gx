#!/bin/sh
# fetch.sh [-c] [DIR]: the corpus's originals (README.md), each file at its
# pinned commit from SOURCES, into DIR/NAME/ (default $TMPDIR/corpus-src). A
# file that is there with the right sha256 is left alone (idempotent); one
# that is missing or wrong is fetched and verified, and a hash that does not
# match stops everything. -c only checks: nothing is fetched, a missing or
# wrong file fails. The originals are not part of this tree. Exit status: 0
# ok, 3 no network (no curl, or a download failed), 1 anything else (a pinned
# file that changed, a missing sha256sum).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
check=0
if [ "${1:-}" = -c ]; then
	check=1
	shift
fi
dir=${1:-${TMPDIR:-/tmp}/corpus-src}
sources=${SOURCES:-$here/SOURCES}
fail() { echo "FAIL: corpus: $*" >&2; exit 1; }
# exit 3: no network (no curl, or the download failed): the callers may skip on that and on nothing else
nonet() { echo "corpus: $*" >&2; exit 3; }
command -v sha256sum > /dev/null || fail "needs sha256sum"
[ "$check" = 1 ] || command -v curl > /dev/null || nonet "needs curl"
[ -r "$sources" ] || fail "no $sources"
tab=$(printf '\t')
ok=0
got=0
while IFS=$tab read -r kind name repo commit path dest sha lines lic; do
	case $kind in '#'* | '') continue ;; esac
	f=$dir/$name/$dest
	have=
	[ ! -f "$f" ] || have=$(sha256sum < "$f" | cut -d' ' -f1)
	if [ "$have" = "$sha" ]; then
		ok=$((ok + 1))
		continue
	fi
	if [ "$check" = 1 ]; then
		[ -n "$have" ] || fail "$f: missing"
		fail "$f: sha256 $have, want $sha"
	fi
	mkdir -p "$(dirname "$f")"
	tmp=$(mktemp "$dir/.fetch.XXXXXX")
	curl -fsSL "https://raw.githubusercontent.com/$repo/$commit/$path" -o "$tmp" ||
		{ rm -f "$tmp"; nonet "$repo $commit $path: download failed"; }
	have=$(sha256sum < "$tmp" | cut -d' ' -f1)
	if [ "$have" != "$sha" ]; then
		rm -f "$tmp"
		fail "$repo $commit $path: sha256 $have, want $sha (the pinned file has changed)"
	fi
	mv "$tmp" "$f"
	got=$((got + 1))
done < "$sources"
echo "corpus: $ok files already right, $got fetched, in $dir"
