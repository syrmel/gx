#!/bin/sh
# make compare: the same programs in C, G, Go and Rust, timed side by side,
# with a summary table at the end (Markdown, so it pastes into the docs).
#
#   make compare [RUNS=3] [ONLY="trees nbody ..."] [THREADS=8] [SAVE=file]
#   LANGS="C G"  only those sides (default: C G Gf Go Rust), so that go or
#             cargo is not needed; for trees nbody fannkuch spectral
#             wordfreq 1brc book (tests/provrace.sh)
#   BASE="file..."  earlier SAVE files: fail if G got more than 30% worse
#                   against C than their median (tests/regress.sh, LIMIT=),
#                   twice (tests/gate.sh, RERUN_DELAY=60)
#
# Benchmarks (each written plainly in each language, one thread unless said;
# every output must equal C's, or the run fails; Rust where a program exists:
# tests/race/rust, tests/corpus/rust; "-" elsewhere):
#   trees     binary trees of DEPTH (18): allocation. All three give each
#             tree a region freed in one step (C and Go: a bump allocator
#             whose chunks are kept for the next tree; G: a pool); Go's
#             collector (which may use other cores) has little left to do.
#   nbody     five planets, NBODY (20,000,000) steps: floating point
#   fannkuch  fannkuch-redux of FANNKUCH (11): small integer arrays
#   spectral  spectral norm of SPECTRAL (5500): floating point, calls
#   wordfreq  word counts over WORDS (20,000,000) generated words: a
#             string-keyed hash table of 175k entries, then a sort
#   1brc      the One Billion Row Challenge on ROWS (20,000,000) rows, on 1
#             worker and on JOBS (all cores) (C: tests/compare/1brc.c on
#             pthreads; G: examples/g1brct.gx; Go: goroutines)
#   (wordfreq and 1brc hash string keys: their G programs also run built
#   with #maphash fast, the "G fast" column; elsewhere it is "-")
#   book      an order book (tests/book) over ORDERS (10,000,000) generated
#             orders, about 30,000 alive at a time: a long-lived graph
#             that changes all the time. C: tests/compare/book.c (arrays
#             linked by index, free lists, strdup'd owners); G:
#             tests/book/slab.gx (slab[T], handles); Go: tests/book/book.go
#             (pointers and the collector)
#   json, json_map  JROWS (20,000) generated records parsed, queried and
#             written NJSON (30) times: G (lib/json) against Rust with
#             bumpalo, objects as pair slices (json) and as hash maps
#             (json_map, the like-for-like one); no C, so G is the
#             reference. See tests/race/README.md.
#   nl, fold, paste  the corpus's filters (tests/corpus) over TEXT
#             (3,000,000) generated lines: nl -ba -nrz, fold -s -w 40,
#             paste -d , FILE FILE. C: tests/corpus/ref/*_ref.c (the
#             originals' logic on stdio); no Go.
#   inih      the corpus's INI parser: a file of INILINES (200,000) lines
#             parsed ININ (20) times, the handler only counting. C: the
#             original, fetched by tests/corpus/fetch.sh (a skip, allowed or not, without).
#   jsmn      the corpus's JSON tokenizer: an array of JSMNROWS (200)
#             objects parsed JSMNN (3,000) times into the same tokens (the
#             original is quadratic without parent links: keep it small). C: the
#             original, likewise.
#   tinyexpr  the corpus's expression evaluator: EXPRS (20,000) generated
#             expressions, each compiled to a tree, evaluated 20 times and
#             let go (C: malloc and free; G: a pool; Rust: an arena), EXPRN
#             (10) times over. C: the original, likewise.
#   pico      the corpus's HTTP parser: HTTPN (20,000) generated requests,
#             responses and chunked bodies, parsed PICON (100) times. C: the
#             original, likewise, built without -msse4.2 (the ports have only
#             its byte loops).
#   (The corpus's C sides do not all do the same work: fold's decodes with
#   the C library's mbrtowc where the ports decode inline, so its C column
#   is slow and G against Rust is the comparison there; paste's allocates
#   each line, inih's copies it and measures strings the ports know the
#   length of.)
#   lru       the corpus's cache: LRUOPS (10,000,000) generated operations on
#             a cache of 10,000 entries over 20,000 keys, values up to 256
#             bytes, one in 64 up to 8 kB. The original (golang/groupcache,
#             fetched by tests/corpus/fetch.sh), G and Rust; no C.
#   microtar  the corpus's tar library: an archive of TARFILES (20,000) files
#             of 100 bytes written (padding goes out a byte at a time), and
#             one read TARN (20) times, each file's header and data. C: the
#             original (fetched by tests/corpus/fetch.sh), whose stdio
#             buffers; G's File and Rust's do not. No Go.
#   outyet    the corpus's service: REQS (500,000) requests for its page over
#             64 kept-alive connections, by tests/corpus/outyet/load.go on the
#             same machine, while it polls every millisecond. The original
#             (golang/example, fetched by tests/corpus/fetch.sh), G (one
#             thread) and Rust (a thread per connection), on all cores and
#             held to one (taskset). Time of all requests and peak memory; the
#             p99 and the memory after a tenth and at the end go to the
#             progress lines. Mostly a measure of each side's HTTP library.
#   chat      C10k: CONNS (10,000) connections in rooms of 100, each sending
#             a line a second for SECS (10) s, every line delivered to the
#             whole room (1M deliveries a second), by tests/chat/load.go on
#             the same machine. Servers: tests/compare/chat.c (epoll),
#             examples/gchat.gx, tests/chat/server.go, tests/race/rust (chat.rs,
#             built as the C is); each on 1 thread and
#             on THREADS (Go: GOMAXPROCS). Reported: the p99 latency of a
#             client's own lines, and the server's peak memory. Needs
#             CONNS + a few open files per process (ulimit -n).
#   scheme    examples/gscheme, a Scheme interpreter written in G, against
#             Chez Scheme and CPython on tests/compare/scheme (fib, tak,
#             lists): what a G program of that kind costs against a
#             compiler and a bytecode interpreter in C. A table of its own
#             (gscheme, Chez, CPython; outputs must agree), not part of
#             BASE's check. Each of chez-scheme and python3 that is
#             missing is left out.
#
# Times are the best of RUNS wall-clock runs (the three languages take
# turns, and the progress lines show the worst run too: on a shared machine
# the spread can be large), memory the peak resident set of the best run (for 1brc it includes the mapped file's pages). Compiled with
# CC -O2 (C and G, as tools/gx does), go build and cargo build --release
# (opt-level 3, fat LTO, one codegen unit; no target-cpu=native, as C and G
# get no -march either). Needs cc; go and cargo for the rows that have them.
set -eu
runs=${RUNS:-3}
only=${ONLY:-trees nbody fannkuch spectral wordfreq 1brc book json json_map nl fold paste inih jsmn tinyexpr pico lru microtar outyet chat scheme}
threads=${THREADS:-8}
all_langs="C G Gf Go Rust"
sides=${LANGS:-$all_langs}
jobs=${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
depth=${DEPTH:-18}
nbody=${NBODY:-20000000}
fannkuch=${FANNKUCH:-11}
spectral=${SPECTRAL:-5500}
words=${WORDS:-20000000}
rows=${ROWS:-20000000}
orders=${ORDERS:-10000000}
conns=${CONNS:-10000}
secs=${SECS:-10}
jrows=${JROWS:-20000}
njson=${NJSON:-30}
textn=${TEXT:-3000000}
inilines=${INILINES:-200000}
inin=${ININ:-20}
jsmnrows=${JSMNROWS:-200}
jsmnn=${JSMNN:-3000}
lruops=${LRUOPS:-10000000}
tarfiles=${TARFILES:-20000}
tarn=${TARN:-20}
exprs=${EXPRS:-20000}
exprn=${EXPRN:-10}
httpn=${HTTPN:-20000}
picon=${PICON:-100}
reqs=${REQS:-500000}
cc=${CC:-cc}
export GXC=${GXC:-$(pwd)/gxc}
cflags="-O2 -Wall -Wextra -Werror"
dir=tests/compare
tmp=$(mktemp -d)
trap 'for p in "$tmp"/*.pid; do [ -e "$p" ] && kill "$(cat "$p")" 2>/dev/null; done; rm -rf "$tmp"' EXIT
: > "$tmp/results"
: > "$tmp/interp"
fail() { echo "FAIL: compare: $*" >&2; exit 1; }
say() { echo "compare: $*" >&2; }
# 20000000 -> 20M, 5500 -> 5500
short() { awk -v n="$1" 'BEGIN { print n % 1000000 == 0 ? n / 1000000 "M" : n % 1000 == 0 && n >= 10000 ? n / 1000 "k" : n }'; }
want() { case " $only " in *" $1 "*) return 0 ;; esac; return 1; }
side() { case " $sides " in *" $1 "*) return 0 ;; esac; return 1; }
if [ "$sides" != "$all_langs" ]; then
	for b in $only; do
		case $b in trees | nbody | fannkuch | spectral | wordfreq | 1brc | book) ;;
		*) fail "LANGS= is not supported for $b" ;;
		esac
	done
	for b in C G; do side "$b" || fail "LANGS= must name C and G"; done
fi
for b in trees nbody fannkuch spectral wordfreq 1brc book lru outyet chat; do
	! side Go || ! want "$b" || { command -v go > /dev/null || fail "needs go"; break; }
done
. tests/lib.sh
for b in trees nbody fannkuch spectral wordfreq 1brc book chat json json_map nl fold paste inih jsmn tinyexpr pico lru microtar outyet; do
	! side Rust || ! want "$b" || { command -v cargo > /dev/null || fail "needs cargo"; break; }
done
# C10k: refuse before the first benchmark, not after half an hour of them
want chat && need_files "$(chat_files "$conns" "$threads")" "compare chat ($conns connections, $threads threads)"

# fast SRC OUT: SRC built with #maphash fast (SRC imports only G's library,
# so a copy elsewhere builds the same)
fast() {
	side Gf || return 0
	{ echo '#maphash fast'; cat "$1"; } > "$tmp/fast.gx"
	sh tools/gx -o "$2" "$tmp/fast.gx" 2> "$tmp/gx.err" || { cat "$tmp/gx.err" >&2; exit 1; }
}

# build NAME: C, G and Go programs NAME_c NAME_g NAME_go from tests/compare
build() {
	$cc $cflags -o "$tmp/$1_c" "$dir/$1.c" -lm -lpthread
	sh tools/gx -o "$tmp/$1_g" "$dir/$1.gx" 2> "$tmp/gx.err" || { cat "$tmp/gx.err" >&2; exit 1; }
	! side Go || (cd "$dir" && go build -o "$tmp/$1_go" "$1.go")
}

# trio LABEL NAME ARG...: those of NAME_c, NAME_g, NAME_gf, NAME_go and
# NAME_rust that were built, RUNS times each, taking turns (C G Go Rust C G
# ...) so that a slower moment of the machine hits all alike; the best run of
# each counts. All must print what C does (G, where there is no C).
# Each run reads $input (default: nothing) on stdin.
input=/dev/null
suffix() { case $1 in C) echo c ;; G) echo g ;; Gf) echo gf ;; Go) echo go ;; Rust) echo rust ;; esac; }
trio() {
	label=$1 name=$2
	shift 2
	langs= ref=
	for lang in C G Gf Go Rust; do # Gf: G fast, #maphash fast
		[ ! -x "$tmp/${name}_$(suffix "$lang")" ] || {
			langs="$langs $lang"
			ref=${ref:-$lang}
		}
	done
	rm -f "$tmp"/m.*
	i=0
	while [ "$i" -lt "$runs" ]; do
		for lang in $langs; do
			prog=$tmp/${name}_$(suffix "$lang")
			"$tmp/measure" "$tmp/m.$lang" "$prog" "$@" < "$input" > "$tmp/$lang.out" ||
				fail "$label: $lang exited with status $?"
			[ -s "$tmp/$ref.out" ] || fail "$label: $ref printed nothing: an empty output equals an empty output"
			[ "$lang" = "$ref" ] || cmp -s "$tmp/$ref.out" "$tmp/$lang.out" ||
				fail "$label: $lang's output differs from $ref's"
		done
		i=$((i + 1))
	done
	for lang in $langs; do
		sort -n "$tmp/m.$lang" | awk -v b="$label" -v l="$lang" '
			NR == 1 { best = $1; kb = $2 } { worst = $1 }
			END {
				printf "%s\t%s\t%s\t%s\t\n", b, l, best, kb
				printf "compare: %-34s %-3s %d ms (worst %d), %d MB\n", b, l, best, worst, kb / 1024 > "/dev/stderr"
			}' >> "$tmp/results"
	done
}

# settle FILE: FILE written out and in the page cache, before it is timed
settle() {
	sync
	cat "$1" > /dev/null
}

# gbuild OUT SRC: a G program
gbuild() { sh tools/gx -o "$1" "$2" 2> "$tmp/gx.err" || { cat "$tmp/gx.err" >&2; exit 1; }; }

# crate DIR: its programs built by cargo into $tmp/target_NAME, once
crate() {
	[ -d "$tmp/target_$(basename "${1%/rust}")" ] || {
		say "cargo build --release ($1)"
		CARGO_TARGET_DIR="$tmp/target_$(basename "${1%/rust}")" cargo build --release --quiet --locked \
			--manifest-path "$1/Cargo.toml" || fail "cargo build ($1)"
	}
}
# rust NAME CRATE BIN: NAME_rust is CRATE's program BIN (CRATE: race or corpus)
rust() {
	side Rust || return 0
	crate "tests/$2/rust"
	cp "$tmp/target_$2/release/$3" "$tmp/$1_rust"
}

$cc -O2 -o "$tmp/measure" "$dir/measure.c"
say "$($cc --version | head -n 1); $(go version 2> /dev/null || echo 'no go'); $(rustc --version 2> /dev/null || echo 'no rustc'); gxc $(git rev-parse --short HEAD 2>/dev/null || echo '?'); $(getconf _NPROCESSORS_ONLN) cores"

if want trees; then
	build trees
	rust trees race trees
	trio "binary trees, depth $depth" trees "$depth"
fi
if want nbody; then
	build nbody
	rust nbody race nbody
	trio "n-body, $(short "$nbody") steps" nbody "$nbody"
fi
if want fannkuch; then
	build fannkuch
	rust fannkuch race fannkuch
	trio "fannkuch-redux, n=$fannkuch" fannkuch "$fannkuch"
fi
if want spectral; then
	build spectral
	rust spectral race spectral
	trio "spectral norm, n=$spectral" spectral "$spectral"
fi
if want wordfreq; then
	build wordfreq
	rust wordfreq race wordfreq
	fast "$dir/wordfreq.gx" "$tmp/wordfreq_gf"
	$cc $cflags -o "$tmp/wordgen" "$dir/wordgen.c"
	"$tmp/wordgen" "$words" > "$tmp/words.txt"
	settle "$tmp/words.txt"
	trio "word counts, $(short "$words") words" wordfreq "$tmp/words.txt"
fi
if want 1brc; then
	$cc $cflags -o "$tmp/1brc_c" "$dir/1brc.c" -lpthread
	sh tools/gx -o "$tmp/1brc_g" examples/g1brct.gx
	fast examples/g1brct.gx "$tmp/1brc_gf"
	! side Go || (cd "$dir" && go build -o "$tmp/1brc_go" 1brc.go)
	sh tools/gx -o "$tmp/gen" examples/g1brcgen.gx 2> /dev/null
	rust 1brc race 1brc
	say "generating $rows rows"
	"$tmp/gen" "$rows" > "$tmp/rows.txt"
	settle "$tmp/rows.txt"
	trio "1brc, $(short "$rows") rows, 1 thread" 1brc -j 1 "$tmp/rows.txt"
	trio "1brc, $(short "$rows") rows, $jobs threads" 1brc -j "$jobs" "$tmp/rows.txt"
fi

if want book; then
	$cc $cflags -o "$tmp/book_c" "$dir/book.c"
	sh tools/gx -o "$tmp/book_g" tests/book/slab.gx
	! side Go || (cd tests/book && go build -o "$tmp/book_go" book.go)
	sh tools/gx -o "$tmp/bookgen" tests/book/gen.gx
	say "generating $orders orders"
	rust book race book
	"$tmp/bookgen" "$orders" > "$tmp/orders.txt"
	settle "$tmp/orders.txt"
	input=$tmp/orders.txt
	trio "order book, $(short "$orders") orders" book -q
	input=/dev/null
fi

if want json || want json_map; then
	command -v python3 > /dev/null || fail "json: needs python3"
	gbuild "$tmp/json_g" tests/race/json.gx
	python3 -I tests/race/jsongen.py "$jrows" > "$tmp/doc.json"
	settle "$tmp/doc.json"
	if want json; then
		rust json race json
		trio "json, $(short "$jrows") records x $njson, pairs" json "$tmp/doc.json" "$njson"
	fi
	if want json_map; then
		cp "$tmp/json_g" "$tmp/json_map_g"
		rust json_map race json_map
		trio "json, $(short "$jrows") records x $njson, maps" json_map "$tmp/doc.json" "$njson"
	fi
fi

# the corpus (tests/corpus): the filters against the C of the originals' logic
if want nl || want fold || want paste || want inih || want jsmn || want tinyexpr || want pico; then
	$cc $cflags -o "$tmp/corpusgen" "$dir/corpusgen.c"
fi
if want nl || want fold || want paste; then
	say "generating $textn lines"
	"$tmp/corpusgen" text "$textn" > "$tmp/text.txt"
	settle "$tmp/text.txt"
	for p in nl fold paste; do
		want "$p" || continue
		$cc -O2 -o "$tmp/${p}_c" "tests/corpus/ref/${p}_ref.c"
		gbuild "$tmp/${p}_g" "tests/corpus/$p.gx"
		rust "$p" corpus "$p"
		case $p in
		nl) trio "nl -ba -nrz, $(short "$textn") lines" nl -ba -nrz "$tmp/text.txt" ;;
		fold) trio "fold -s -w 40, $(short "$textn") lines" fold -s -w 40 "$tmp/text.txt" ;;
		paste) trio "paste, 2 x $(short "$textn") lines" paste -d , "$tmp/text.txt" "$tmp/text.txt" ;;
		esac
	done
fi
# inih, jsmn, tinyexpr and pico: the C side is the original, fetched once
if want inih || want jsmn || want tinyexpr || want pico; then
	orig=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
	sh tests/corpus/fetch.sh "$orig" > "$tmp/fetch.out" 2>&1 || {
		rc=$?
		cat "$tmp/fetch.out" >&2
		[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
		sh tests/skip.sh network "compare: inih, jsmn, tinyexpr, pico (the originals are not available: tests/corpus/fetch.sh needs the network once)" >&2 || exit 1
		orig=
	}
	if [ -n "$orig" ] && want inih; then
		$cc -O2 -w -I"$orig/inih" -o "$tmp/inih_c" tests/corpus/ref/ini_dump.c "$orig/inih/ini.c"
		gbuild "$tmp/inih_g" tests/corpus/inih/unittest.gx
		rust inih corpus ini_unittest
		"$tmp/corpusgen" ini "$inilines" > "$tmp/big.ini"
		settle "$tmp/big.ini"
		trio "inih, $(short "$inilines") lines x $inin" inih bench "$inin" "$tmp/big.ini"
	fi
	if [ -n "$orig" ] && want jsmn; then
		$cc -O2 -w -I"$orig/jsmn" -o "$tmp/jsmn_c" tests/corpus/ref/jsmn_dump.c
		gbuild "$tmp/jsmn_g" tests/corpus/jsmn/dump.gx
		rust jsmn corpus jsmn_dump
		"$tmp/corpusgen" json "$jsmnrows" > "$tmp/big.json"
		settle "$tmp/big.json"
		trio "jsmn, $(short "$jsmnrows") objects x $jsmnn" jsmn bench "$jsmnn" "$tmp/big.json"
	fi
	if [ -n "$orig" ] && want tinyexpr; then
		# no fused multiply-add: G's float operations have none, and the sums must agree
		$cc -O2 -w -ffp-contract=off -I"$orig/tinyexpr" -o "$tmp/tinyexpr_c" tests/corpus/ref/te_dump.c -lm
		gbuild "$tmp/tinyexpr_g" tests/corpus/tinyexpr/dump.gx
		rust tinyexpr corpus te_dump
		"$tmp/corpusgen" expr "$exprs" > "$tmp/exprs.txt"
		settle "$tmp/exprs.txt"
		trio "tinyexpr, $(short "$exprs") expressions x $exprn" tinyexpr bench "$exprn" "$tmp/exprs.txt"
	fi
	if [ -n "$orig" ] && want pico; then
		$cc -O2 -w -I"$orig/picohttpparser" -o "$tmp/pico_c" tests/corpus/ref/pico_dump.c "$orig/picohttpparser/picohttpparser.c"
		gbuild "$tmp/pico_g" tests/corpus/picohttpparser/dump.gx
		rust pico corpus pico_dump
		"$tmp/corpusgen" http "$httpn" > "$tmp/http.rec"
		settle "$tmp/http.rec"
		trio "picohttpparser, $(short "$httpn") messages x $picon" pico bench "$picon" "$tmp/http.rec"
	fi
fi

# serve LABEL LANG PORT CMD...: the chat server CMD under the load client
serve() {
	label=$1 lang=$2 port=$3
	shift 3
	"$@" 2> "$tmp/server.err" &
	echo $! > "$tmp/server.pid"
	sleep 0.5
	"$tmp/load" -addr "127.0.0.1:$port" -conns "$conns" -room 100 -secs "$secs" \
		-pid "$(cat "$tmp/server.pid")" > "$tmp/load.out" 2>&1 || {
		cat "$tmp/load.out" "$tmp/server.err" >&2
		fail "$label: $lang: the load client failed"
	}
	wait "$(cat "$tmp/server.pid")" 2> /dev/null || true
	rm -f "$tmp/server.pid"
	# Go durations (1.5ms, 2.2s, 950µs, 1m2s) in ms; memory: VmHWM at the end
	awk -v b="$label" -v l="$lang" '
		function ms(d,   t, n) {
			t = 0
			while (match(d, /^[0-9.]+(h|ms|µs|us|ns|m|s)/)) {
				n = substr(d, 1, RLENGTH); d = substr(d, RLENGTH + 1)
				if (n ~ /ms$/) t += n + 0
				else if (n ~ /(µs|us)$/) t += (n + 0) / 1000
				else if (n ~ /ns$/) t += (n + 0) / 1e6
				else if (n ~ /h$/) t += (n + 0) * 3600000
				else if (n ~ /m$/) t += (n + 0) * 60000
				else t += (n + 0) * 1000
			}
			return t
		}
		/^sent / { got = $4 + 0; gsub(/[^0-9]/, "", $6); want = $6 + 0; seen_sent = 1 }
		/latency:/ { p99 = ms($8); seen_lat = 1 }
		/server memory:/ { for (i = 1; i <= NF; i++) if ($i == "VmHWM:") hwm = $(i + 1) }
		END {
			if (!seen_sent || !seen_lat || want <= 0 || !hwm) { # unparsed fields would print as 0.0 ms
				print "compare: " b " " l ": the load client'"'"'s output has no sent, latency or memory line (or sent nothing)" > "/dev/stderr"
				exit 1
			}
			note = (want > 0 && got < 0.99 * want) ? sprintf("lost %d%%", 100 - int(100 * got / want)) : ""
			printf "%s\t%s\t%.1f\t%d\t%s\n", b, l, p99, hwm, note
			printf "compare: %-34s %-3s p99 %.1f ms, %d MB %s\n", b, l, p99, hwm / 1024, note > "/dev/stderr"
		}' "$tmp/load.out" >> "$tmp/results" || fail "$label: $lang: could not read the load client's output (above)"
}

# polled LABEL LANG CMD...: the outyet server CMD under its load client
polled() {
	label=$1 lang=$2
	shift 2
	rm -f "$tmp"/m.outyet
	i=0
	while [ "$i" -lt "$runs" ]; do
		"$@" -http 127.0.0.1:7080 -url http://127.0.0.1:7081/ -poll 1ms 2> /dev/null &
		echo $! > "$tmp/server.pid"
		sleep 0.5
		"$tmp/outyet_load" -n "$reqs" -pid "$(cat "$tmp/server.pid")" > "$tmp/load.out" 2>&1 || {
			cat "$tmp/load.out" >&2
			fail "$label: $lang: the load client failed"
		}
		kill "$(cat "$tmp/server.pid")"
		wait "$(cat "$tmp/server.pid")" 2> /dev/null || true
		rm -f "$tmp/server.pid"
		cat "$tmp/load.out" >> "$tmp/m.outyet"
		i=$((i + 1))
	done
	sort -k2n "$tmp/m.outyet" | awk -v b="$label" -v l="$lang" '
		NR == 1 { best = $2; p99 = $4; polls = $6; early = $8; end = $10; peak = $12 }
		END {
			printf "%s\t%s\t%s\t%s\t\n", b, l, best, peak
			printf "compare: %-34s %-4s %d ms, p99 %.1f ms, %d polls, memory %d kB at a tenth, %d at the end, %d at the peak\n", b, l, best, p99 / 1000, polls, early, end, peak > "/dev/stderr"
		}' >> "$tmp/results"
}

if want lru; then
	orig=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
	if sh tests/corpus/fetch.sh "$orig" > "$tmp/fetch.out" 2>&1; then
		mkdir "$tmp/lru_src" "$tmp/lru_src/lru"
		printf 'module corpus\n\ngo 1.21\n' > "$tmp/lru_src/go.mod"
		cp "$orig/lru/lru/lru.go" "$tmp/lru_src/lru/"
		cp tests/corpus/ref/lru_dump.go "$tmp/lru_src/main.go"
		(cd "$tmp/lru_src" && GOTOOLCHAIN=local GOPROXY=off GOFLAGS=-mod=mod go build -o "$tmp/lru_go" .)
		gbuild "$tmp/lru_g" tests/corpus/lru/dump.gx
		rust lru corpus lru_dump
		trio "lru, $(short "$lruops") operations" lru bench "$lruops" 10000 20000
	else
		rc=$?
		cat "$tmp/fetch.out" >&2
		[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
		sh tests/skip.sh network "compare: lru (the original is not available: tests/corpus/fetch.sh needs the network once)" >&2 || exit 1
	fi
fi

if want microtar; then
	orig=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
	if sh tests/corpus/fetch.sh "$orig" > "$tmp/fetch.out" 2>&1; then
		$cc -O2 -w -I"$orig/microtar/src" -o "$tmp/microtar_c" tests/corpus/ref/microtar_dump.c "$orig/microtar/src/microtar.c"
		gbuild "$tmp/microtar_g" tests/corpus/microtar/dump.gx
		rust microtar corpus microtar_dump
		trio "microtar, write $(short "$tarfiles") files" microtar bench write "$tmp/out.tar" "$tarfiles"
		"$tmp/microtar_c" bench write "$tmp/big.tar" "$tarfiles" > /dev/null
		settle "$tmp/big.tar"
		trio "microtar, read $(short "$tarfiles") files x $tarn" microtar bench list "$tmp/big.tar" "$tarn"
	else
		rc=$?
		cat "$tmp/fetch.out" >&2
		[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
		sh tests/skip.sh network "compare: microtar (the original is not available: tests/corpus/fetch.sh needs the network once)" >&2 || exit 1
	fi
fi

if want outyet; then
	orig=${CORPUS_DIR:-${TMPDIR:-/tmp}/corpus-src}
	if sh tests/corpus/fetch.sh "$orig" > "$tmp/fetch.out" 2>&1; then
		mkdir "$tmp/outyet_src"
		sh tests/corpus/gooutyet.sh "$orig/outyet/outyet/main.go" "$tmp/outyet_src/main.go"
		printf 'module outyet\n\ngo 1.21\n' > "$tmp/outyet_src/go.mod"
		(cd "$tmp/outyet_src" && GOTOOLCHAIN=local GOPROXY=off go build -o "$tmp/outyet_go" .)
		(cd tests/corpus/outyet && go build -o "$tmp/outyet_load" load.go)
		gbuild "$tmp/outyet_g" tests/corpus/outyet/outyet.gx
		rust outyet corpus outyet
		# every server on all cores (G has one thread whatever it is given),
		# then every server held to one core
		o="outyet, $(short "$reqs") requests"
		polled "$o, all cores" G "$tmp/outyet_g"
		polled "$o, all cores" Go "$tmp/outyet_go"
		polled "$o, all cores" Rust "$tmp/outyet_rust"
		if command -v taskset > /dev/null; then
			polled "$o, 1 core" G taskset -c 0 "$tmp/outyet_g"
			polled "$o, 1 core" Go taskset -c 0 "$tmp/outyet_go"
			polled "$o, 1 core" Rust taskset -c 0 "$tmp/outyet_rust"
		fi
	else
		rc=$?
		cat "$tmp/fetch.out" >&2
		[ "$rc" = 3 ] || exit 1 # a changed pinned file is a failure; only no network is a skip
		sh tests/skip.sh network "compare: outyet (the original is not available: tests/corpus/fetch.sh needs the network once)" >&2 || exit 1
	fi
fi

if want chat; then
	$cc $cflags -o "$tmp/chat_c" "$dir/chat.c" -lpthread
	sh tools/gx -o "$tmp/chat_g" examples/gchat.gx
	(cd tests/chat && go build -o "$tmp/load" load.go && go build -o "$tmp/chat_go" server.go)
	rust chat race chat
	for t in 1 "$threads"; do
		label="chat p99, $(short "$conns") conns, $t thread$([ "$t" = 1 ] || echo s)"
		serve "$label" C 7072 "$tmp/chat_c" -t "$t" 7072
		serve "$label" G 7070 "$tmp/chat_g" -t "$t" 7070
		serve "$label" Go 7071 env GOMAXPROCS="$t" "$tmp/chat_go" -port 7071
		serve "$label" Rust 7073 "$tmp/chat_rust" -t "$t" 7073
	done
fi

if want scheme; then
	sh tools/gx -o "$tmp/gscheme" examples/gscheme/gscheme.gx
	impls=gscheme
	! command -v chez-scheme > /dev/null || impls="$impls chez"
	! command -v python3 > /dev/null || impls="$impls python"
	for b in fib tak lists; do
		label=$(sed -n '1s/^; make compare scheme: //p' "$dir/scheme/$b.scm")
		rm -f "$tmp"/m.*
		i=0
		while [ "$i" -lt "$runs" ]; do
			for impl in $impls; do
				case $impl in
				gscheme) set -- "$tmp/gscheme" "$dir/scheme/$b.scm" ;;
				chez) set -- "$(command -v chez-scheme)" --script "$dir/scheme/$b.scm" ;;
				python) set -- "$(command -v python3)" -I "$dir/scheme/$b.py" ;;
				esac
				"$tmp/measure" "$tmp/m.$impl" "$@" < /dev/null > "$tmp/$impl.out" ||
					fail "scheme $b: $impl exited with status $?"
				[ "$impl" = gscheme ] || cmp -s "$tmp/gscheme.out" "$tmp/$impl.out" ||
					fail "scheme $b: $impl's output differs from gscheme's"
			done
			i=$((i + 1))
		done
		for impl in $impls; do
			sort -n "$tmp/m.$impl" | awk -v b="$label" -v l="$impl" '
				NR == 1 { best = $1; kb = $2 } { worst = $1 }
				END {
					printf "%s\t%s\t%s\t%s\n", b, l, best, kb
					printf "compare: %-34s %-7s %d ms (worst %d), %d MB\n", b, l, best, worst, kb / 1024 > "/dev/stderr"
				}' >> "$tmp/interp"
		done
	done
fi

[ -n "${SAVE:-}" ] && cp "$tmp/results" "$SAVE" && say "saved to $SAVE"

if [ -s "$tmp/results" ]; then
# the table: a row per benchmark, time (or p99) and peak memory per language,
# and each time relative to C's (below 1.00: faster than C)
awk -F '\t' '
	function t(ms) { return ms == "" ? "-" : ms >= 10000 ? sprintf("%.1f s", ms / 1000) : ms >= 1000 ? sprintf("%.2f s", ms / 1000) : ms >= 100 || ms == int(ms) ? sprintf("%d ms", ms) : sprintf("%.1f ms", ms) }
	function mb(kb) { return kb == "" ? "-" : kb >= 10240 ? sprintf("%d MB", kb / 1024) : sprintf("%.1f MB", kb / 1024) }
	function x(a, b) { return (a == "" || b == "" || b == 0) ? "-" : sprintf("%.2fx", a / b) }
	function cell(b, l) { return t(ms[b, l]) (note[b, l] != "" ? " (" note[b, l] ")" : "") }
	{
		if (!($1 in seen)) { seen[$1] = 1; order[n++] = $1 }
		ms[$1, $2] = $3; kb[$1, $2] = $4; note[$1, $2] = $5
	}
	END {
		nc = split("Benchmark|C|G|G fast|Go|Rust|G/C|G fast/C|Go/C|Rust/C|G/Rust|C mem|G mem|Go mem|Rust mem", head, "|")
		for (i = 0; i < n; i++) {
			b = order[i]
			r[i, 0] = b; r[i, 1] = cell(b, "C"); r[i, 2] = cell(b, "G"); r[i, 3] = cell(b, "Gf"); r[i, 4] = cell(b, "Go"); r[i, 5] = cell(b, "Rust")
			r[i, 6] = x(ms[b, "G"], ms[b, "C"]); r[i, 7] = x(ms[b, "Gf"], ms[b, "C"]); r[i, 8] = x(ms[b, "Go"], ms[b, "C"])
			r[i, 9] = x(ms[b, "Rust"], ms[b, "C"]); r[i, 10] = x(ms[b, "G"], ms[b, "Rust"])
			r[i, 11] = mb(kb[b, "C"]); r[i, 12] = mb(kb[b, "G"]); r[i, 13] = mb(kb[b, "Go"]); r[i, 14] = mb(kb[b, "Rust"])
		}
		for (j = 0; j < nc; j++) {
			h[j] = head[j + 1]
			w[j] = length(h[j])
			for (i = 0; i < n; i++) if (length(r[i, j]) > w[j]) w[j] = length(r[i, j])
		}
		line = "|"; sep = "|"
		for (j = 0; j < nc; j++) {
			line = line sprintf(j ? " %" w[j] "s |" : " %-" w[j] "s |", h[j])
			d = ""; for (k = 0; k < w[j]; k++) d = d "-"
			sep = sep (j ? "-" d ":|" : "-" d "-|")
		}
		print ""; print line; print sep
		for (i = 0; i < n; i++) {
			line = "|"
			for (j = 0; j < nc; j++) line = line sprintf(j ? " %" w[j] "s |" : " %-" w[j] "s |", r[i, j])
			print line
		}
	}' "$tmp/results"
fi
if [ -s "$tmp/interp" ]; then
	# the interpreters: a row per program, time and peak memory per implementation
	awk -F '\t' '
		function t(ms) { return ms == "" ? "-" : ms >= 10000 ? sprintf("%.1f s", ms / 1000) : ms >= 1000 ? sprintf("%.2f s", ms / 1000) : sprintf("%d ms", ms) }
		function mb(kb) { return kb == "" ? "-" : kb >= 10240 ? sprintf("%d MB", kb / 1024) : sprintf("%.1f MB", kb / 1024) }
		function x(a, b) { return (a == "" || b == "" || b == 0) ? "-" : sprintf("%.0fx", a / b) }
		{
			if (!($1 in seen)) { seen[$1] = 1; order[n++] = $1 }
			ms[$1, $2] = $3; kb[$1, $2] = $4
		}
		END {
			print ""
			print "| Scheme program | gscheme (G) | Chez | CPython | gscheme/Chez | gscheme/CPython | gscheme mem | Chez mem | CPython mem |"
			print "|---|---:|---:|---:|---:|---:|---:|---:|---:|"
			for (i = 0; i < n; i++) {
				b = order[i]
				printf "| %s | %s | %s | %s | %s | %s | %s | %s | %s |\n", b, t(ms[b, "gscheme"]), t(ms[b, "chez"]),
					t(ms[b, "python"]), x(ms[b, "gscheme"], ms[b, "chez"]), x(ms[b, "gscheme"], ms[b, "python"]),
					mb(kb[b, "gscheme"]), mb(kb[b, "chez"]), mb(kb[b, "python"])
			}
		}' "$tmp/interp"
fi
echo
echo "Best of $runs runs, wall clock; mem = peak resident set."
if [ -s "$tmp/results" ]; then
	echo "G/C, Go/C, Rust/C: time over C's (below 1: faster). G/Rust: G's time over Rust's."
	echo "Rust: provisional, no Rust programmer has reviewed these programs (tests/corpus/README.md); \"-\": no Rust program."
	! grep -q "^jsmn" "$tmp/results" || echo "jsmn's times depend on code layout: under different loop alignments one Rust source ran 0.46 to 1.15 s and one G source 0.53 to 0.67 s (C 0.46 to 0.51); don't read its G/Rust ratio."
	echo "G fast: the G program built with #maphash fast (only where it hashes string keys); G: the default, #maphash adaptive (the fast hash until a map is attacked)."
	echo "Fast runs fewer instructions than adaptive (wordfreq: 2% fewer, same cache misses), so a G fast time above G's, or a gap under about 10%, is code layout, not hashing: -falign-functions/-loops/-jumps=16, 32 and 64 flip the order (wordfreq: 533/474/482 ms adaptive, 467/538/455 fast)."
	echo "chat rows (C10k): p99 latency of each client's own lines; \"lost\" = lines not delivered within the run."
fi
[ ! -s "$tmp/interp" ] || echo "Scheme table: the same program in examples/gscheme, Chez Scheme (--script) and CPython (tests/compare/scheme); times include start-up (Chez about 35 ms, CPython about 10)."
# last, so that a regression still leaves the table and SAVE behind
if [ -n "${BASE:-}" ]; then
	# shellcheck disable=SC2086 # BASE: a list of files
	sh tests/gate.sh "$tmp/results" $BASE >&2 || fail "G got slower (above)"
else
	say "no BASE: the speed regression gate did not run (BASE= earlier compare.tsv files)"
fi
