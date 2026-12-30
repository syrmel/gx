#!/bin/sh
# Builds every utility in coreutils/ into coreutils/bin, optimized.
set -eu
here=$(dirname "$0")
mkdir -p "$here/bin"
for src in "$here"/*.gx; do
	name=$(basename "$src" .gx)
	grep -q '^fn main()' "$src" || continue # a module (common, digest)
	sh "$here/../tools/gx" -o "$here/bin/$name" "$src"
done
