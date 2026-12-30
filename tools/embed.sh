#!/bin/sh
# embed.sh NAME FILE: FILE as C string literals for the emitter: chunks
# NAME0, NAME1, ... (each under the 4095 characters ISO C promises a string
# may have) and NAME[], listing them. The runtime is written as C
# (src/runtime/) and embedded at build time.
set -eu
name=$1
tab=$(printf '\t')
sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e "s/$tab/\\\\t/g" "$2" | awk -v name="$name" '
BEGIN { n = 0; size = 0; printf "static const char %s0[] =\n", name }
{
	if (size + length($0) + 1 > 4000) {
		print ";"
		n++
		printf "static const char %s%d[] =\n", name, n
		size = 0
	}
	printf "\t\"%s\\n\"\n", $0
	size += length($0) + 1
}
END {
	print ";"
	printf "static const char *const %s[] = {", name
	for (i = 0; i <= n; i++)
		printf " %s%d,", name, i
	print " };"
}'
