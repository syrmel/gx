#!/bin/sh
# usage: sh tests/syslog/fetch.sh vector|otelcol [--cached]
# Prints the path of a pinned release binary of a log collector that
# tests/syslogcompare.sh compares gsyslog with: Vector (Rust, a static musl
# build) or the OpenTelemetry Collector, contrib distribution (Go). Downloaded
# once into ${XDG_CACHE_HOME:-$HOME/.cache}/gx-syslog and checked against the
# SHA-256 below (the publisher's own, copied from its release page on
# 2026-12-01); a file that doesn't match is deleted and fails (status 1). The
# archive is unpacked into a directory of its own and never run from there but
# by its full path. --cached: never download (status 3 if it isn't there).
# Status 3 also when there is no network or no curl: a skip, cause network.
set -eu
what=${1:-}
cached=0
[ "${2:-}" != --cached ] || cached=1
case $what in
vector)
	ver=0.63.0
	url=https://github.com/vectordotdev/vector/releases/download/v$ver/vector-$ver-x86_64-unknown-linux-musl.tar.gz
	sum=f69d412daca83eb4bd7bf561c92202b2ddf29123a8766412866a3d3a9a11f2cf
	rel=vector-x86_64-unknown-linux-musl/bin/vector
	;;
otelcol)
	ver=0.166.0
	url=https://github.com/open-telemetry/opentelemetry-collector-releases/releases/download/v$ver/otelcol-contrib_${ver}_linux_amd64.tar.gz
	sum=928cb39c115d428c53211818b7e33cd8b26810b8896dc74e0bd13b8d1457c391
	rel=otelcol-contrib
	;;
*)
	echo "usage: sh tests/syslog/fetch.sh vector|otelcol [--cached]" >&2
	exit 2
	;;
esac
case $(uname -m) in x86_64) ;; *)
	echo "fetch: the pinned $what build is for x86_64" >&2
	exit 3
	;;
esac
dir=${XDG_CACHE_HOME:-$HOME/.cache}/gx-syslog/$what-$ver
if [ -x "$dir/$rel" ]; then
	echo "$dir/$rel"
	exit 0
fi
[ $cached = 0 ] || exit 3
command -v curl > /dev/null || { echo "fetch: needs curl" >&2; exit 3; }
mkdir -p "$dir"
tgz=$dir.tgz.part
trap 'rm -f "$tgz"' EXIT
curl -sfL --max-time 900 -o "$tgz" "$url" || { echo "fetch: could not download $url" >&2; exit 3; }
got=$(sha256sum "$tgz" | awk '{ print $1 }')
if [ "$got" != "$sum" ]; then
	echo "FAIL: fetch: $what: SHA-256 is $got, pinned $sum" >&2
	exit 1
fi
if tar -tzf "$tgz" | grep -q '^/\|\.\./'; then
	echo "FAIL: fetch: $what: the archive names paths outside its directory" >&2
	exit 1
fi
tar -xzf "$tgz" -C "$dir"
[ -x "$dir/$rel" ] || { echo "FAIL: fetch: $what: no $rel in the archive" >&2; exit 1; }
echo "$dir/$rel"
