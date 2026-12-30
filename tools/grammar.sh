#!/bin/sh
# usage: sh tools/grammar.sh > docs/GRAMMAR.md
# The grammar document, made from tools/grammar.ebnf (the single source).
# tests/grammar.sh fails when docs/GRAMMAR.md is not what this prints.
set -eu
exec python3 -I "$(dirname "$0")/grammar.py" render
