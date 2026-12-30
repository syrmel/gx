#!/bin/sh
# usage: tests/regress.sh NEW OLD...   (LIMIT=1.30)
# Fails if a benchmark got more than LIMIT times worse: NEW and OLD are
# compare.tsv files (make compare SAVE=), and each of G's rows (G, Gf;
# Go's are not ours to keep) is taken as its time over C's in the same
# run, which cancels a slower machine. The baseline is a row's median ratio over the OLD files, so one
# noisy night doesn't set it, and a regression keeps failing until most of
# them have it too. Rows missing on either side are skipped.
set -eu
[ $# -ge 2 ] || { echo "usage: regress.sh NEW OLD..." >&2; exit 2; }
# an empty file has no record for awk to count as a file: it would shift NEW and OLD
for f; do [ -r "$f" ] && [ -s "$f" ] || { echo "FAIL: regress: can't read $f, or it is empty" >&2; exit 2; }; done
awk -F'\t' -v limit="${LIMIT:-1.30}" '
	FILENAME != prev { file++; prev = FILENAME; if (file == 1) FILENAME_NEW = FILENAME } # (not FNR == 1: an empty file has no first line)
	$2 == "C" { c[file, $1] = $3; next }
	$2 != "G" && $2 != "Gf" { next }
	{ t[file, $1, $2] = $3; if (file == 1) rows[++n] = $1 SUBSEP $2 }
	function ratio(f, k,   p) {
		split(k, p, SUBSEP)
		return (f, p[1]) in c && c[f, p[1]] > 0 && (f, k) in t ? t[f, k] / c[f, p[1]] : -1
	}
	END {
		bad = 0
		for (i = 1; i <= n; i++) {
			k = rows[i]
			if ((now = ratio(1, k)) < 0)
				continue
			m = 0
			for (f = 2; f <= file; f++)
				if ((r = ratio(f, k)) >= 0)
					v[++m] = r
			if (!m)
				continue
			for (a = 2; a <= m; a++) # insertion sort: a handful of nights
				for (b = a; b > 1 && v[b - 1] > v[b]; b--) {
					x = v[b]; v[b] = v[b - 1]; v[b - 1] = x
				}
			med = m % 2 ? v[(m + 1) / 2] : (v[m / 2] + v[m / 2 + 1]) / 2
			split(k, p, SUBSEP)
			if (now > med * limit) {
				printf "regress: %s %s: %.2fx C, was %.2fx (median of %d): %.0f%% worse\n",
				       p[1], p[2], now, med, m, 100 * (now / med - 1)
				bad++
			}
		}
		if (bad)
			exit 1
		if (!n) {
			print "FAIL: regress: no G row in " FILENAME_NEW ": nothing was compared"
			exit 1
		}
		printf "regress: ok (%d rows within %.0f%% of the median of %d earlier runs)\n",
		       n, 100 * (limit - 1), file - 1
	}' "$@"
