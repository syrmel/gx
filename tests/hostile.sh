#!/bin/sh
# make check-hostile: examples/gkv against clients that hold its
# connections (tests/hostile.py: slowloris, idle keep-alive, stalled large
# bodies) under a 1,024-descriptor limit. Needs python3; about 20 s.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
export GXC=${GXC:-$(pwd)/gxc}
command -v python3 >/dev/null || { echo "check-hostile: needs python3" >&2; exit 1; }
sh tools/gx -o "$tmp/gkv" examples/gkv.gx
python3 -I tests/hostile.py "$tmp/gkv"
