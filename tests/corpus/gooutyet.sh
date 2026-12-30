#!/bin/sh
# gooutyet.sh MAIN_GO OUT: the original outyet's main.go with the one change the
# corpus makes to it: the base URL, a constant there, is the flag -url, as in
# the ports. Fails if the lines to change are not there.
set -eu
awk '
	$0 == "const baseChangeURL = \"https://go.googlesource.com/go/+/\"" {
		print "var baseChangeURL = flag.String(\"url\", \"https://go.googlesource.com/go/+/\", \"Base URL\")"
		n++
		next
	}
	sub(/"%sgo%s", baseChangeURL, /, "\"%sgo%s\", *baseChangeURL, ") { n++ }
	{ print }
	END { exit n != 2 }
' "$1" > "$2"
