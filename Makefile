.POSIX:
CC     = cc
TCC    = tcc
CFLAGS = -std=c11 -pedantic -Wall -Wextra -Werror -O2 -g
PREFIX = /usr/local
SHARE  = $(PREFIX)/share/gx
MAN    = $(PREFIX)/share/man
LIBOBJ = src/cbound.o src/vet.o src/tidy.o src/fmt.o src/index.o src/lex.o src/util.o src/arena.o src/ast.o src/parse.o src/types.o src/check.o src/escape.o src/aval.o src/esc_call.o src/esc_sum.o src/esc_grow.o src/esc_excl.o src/esc_wait.o src/esc_pure.o src/esc_store.o src/tclass.o src/borrow.o src/emit.o
OBJ    = src/main.o $(LIBOBJ)
SRC    = src/main.c src/cbound.c src/vet.c src/tidy.c src/fmt.c src/index.c src/lex.c src/util.c src/arena.c src/ast.c src/parse.c src/types.c src/check.c src/escape.c src/aval.c src/esc_call.c src/esc_sum.c src/esc_grow.c src/esc_excl.c src/esc_wait.c src/esc_pure.c src/esc_store.c src/tclass.c src/borrow.c src/emit.c
HDR    = src/version.h src/diag.h src/cbound.h src/vet.h src/tidy.h src/arena.h src/ast.h src/check.h src/escape.h src/esc_int.h src/kinds.h src/borrow.h src/emit.h src/fmt.h src/index.h src/lex.h src/parse.h src/types.h src/util.h

gxc: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ)

tests/ast_test: tests/ast_test.o $(LIBOBJ)
	$(CC) $(LDFLAGS) -o $@ tests/ast_test.o $(LIBOBJ)

tests/types_test: tests/types_test.o $(LIBOBJ)
	$(CC) $(LDFLAGS) -o $@ tests/types_test.o $(LIBOBJ)

.c.o:
	$(CC) $(CFLAGS) -Isrc -c -o $@ $<

src/main.o:  src/main.c  $(HDR)
src/vet.o:   src/vet.c   src/vet.h src/ast.h
src/tidy.o:  src/tidy.c  src/tidy.h src/util.h
src/fmt.o:   src/fmt.c   src/fmt.h src/lex.h src/util.h
src/cbound.o: src/cbound.c $(HDR)
src/index.o: src/index.c $(HDR)
src/lex.o:   src/lex.c   src/lex.h src/util.h
src/util.o:  src/util.c  src/util.h
src/arena.o: src/arena.c src/arena.h src/util.h
src/ast.o:   src/ast.c   $(HDR)
src/parse.o: src/parse.c $(HDR)
src/types.o: src/types.c src/types.h src/arena.h
src/check.o: src/check.c $(HDR)
src/escape.o: src/escape.c $(HDR)
src/aval.o: src/aval.c $(HDR)
src/esc_sum.o: src/esc_sum.c $(HDR)
src/esc_call.o: src/esc_call.c $(HDR)
src/esc_grow.o: src/esc_grow.c $(HDR)
src/esc_excl.o: src/esc_excl.c $(HDR)
src/esc_wait.o: src/esc_wait.c $(HDR)
src/esc_pure.o: src/esc_pure.c $(HDR)
src/esc_store.o: src/esc_store.c $(HDR)
src/tclass.o: src/tclass.c $(HDR)
src/borrow.o: src/borrow.c $(HDR)
src/emit.o:  src/emit.c  $(HDR) src/rt_tasks.h src/rt_decimal.h src/rt_threads.h src/rt_blocking.h

src/rt_blocking.h: src/runtime/blocking.c tools/embed.sh
	sh tools/embed.sh runtime_blocking src/runtime/blocking.c > $@

src/rt_threads.h: src/runtime/threads.c tools/embed.sh
	sh tools/embed.sh runtime_threads src/runtime/threads.c > $@

src/rt_decimal.h: src/runtime/decimal.c tools/embed.sh
	sh tools/embed.sh runtime_decimal src/runtime/decimal.c > $@

src/rt_tasks.h: src/runtime/tasks.c tools/embed.sh
	sh tools/embed.sh runtime_task src/runtime/tasks.c > $@
tests/ast_test.o: tests/ast_test.c $(HDR)
tests/types_test.o: tests/types_test.c $(HDR)

# Tiers (docs/project/TESTING.md): make test for every change (~30 s), make check
# before a commit (~3 min: it runs its independent parts with -j8, see below).
# Scripts run programs $JOBS at a time (default: one per CPU).
test: test-compiler test-tools check-prov smoke check-checks

# the checks broken on purpose: each must fail with nothing to look at (tests/breakchecks.sh)
.PHONY: check-checks
check-checks: gxc
	sh tests/limit.sh 300 sh tests/breakchecks.sh

# the slower ones (seconds each; hostile, latency, chat, markdown, a corpus driver): in the nightly
.PHONY: check-checks-slow
check-checks-slow: gxc
	sh tests/limit.sh 900 sh tests/breakchecks.sh --slow

# the stages' goldens, the AST, e2e, the examples, the guide's programs
# (tests/guide.sh), the doc links, the C header
test-compiler: gxc tests/ast_test tests/types_test
	sh tests/run.sh
	sh tests/invariants.sh
	./tests/ast_test | diff -u tests/ast/hand.ast -
	./tests/types_test
	./gxc -p tests/ast/hand.gx | diff -u tests/ast/hand.ast -
	sh tests/e2e.sh
	sh tests/limit.sh 600 sh tests/examples.sh
	sh tests/guide.sh
	DOC=docs/SPEC.md FENCE=1 sh tests/guide.sh
	sh tests/doclinks.sh
	sh tests/licence.sh
	sh tests/manpage.sh
	sh tests/docs.sh
	sh tests/diag.sh
	sh tests/cdecl.sh
	sh tests/hoist.sh
	sh tests/wait.sh
	sh tests/effects.sh
	sh tests/stores.sh
	sh tests/listhome.sh
	./gxc tests/run/hello.gx | grep -q '^#define _POSIX_C_SOURCE 200809L$$'
	! ./gxc -s tests/run/hello.gx | grep -q _POSIX_C_SOURCE
	test "$$(./gxc tests/run/cinterop.gx | head -n 1)" = "/* gx-link: -lm */"
	test "$$(./gxc tests/run/hello.gx | sed -n 2p)" = "/* gx $$(./gxc -V | sed 's/^gxc //') */"
	./gxc -V | grep -q '^gxc [0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*$$'
	./gxc -c tests/run/cell.gx > /dev/null

# gx, the formatter, the language server, gx test, install, the runtime's
# stdout and GX_MAX_MEMORY
test-tools: gxc
	GXC=./gxc sh tools/gx -o tests/gx_hello tests/run/hello.gx
	./tests/gx_hello | diff -u tests/run/hello.out -
	rm -f tests/gx_hello
	sh tests/limit.sh 300 sh tests/gx.sh
	sh tests/fmt.sh
	GXC=./gxc sh tools/gx fmt -l lib/*.gx examples/*.gx examples/*/*.gx tools/*.gx coreutils/*.gx
	sh tests/vet.sh
	sh tests/limit.sh 300 sh tests/lsp.sh
	sh tests/limit.sh 300 sh tests/stdout.sh
	sh tests/limit.sh 300 sh tests/blocking.sh
	sh tests/limit.sh 300 sh tests/maxmem.sh
	sh tests/limit.sh 300 sh tests/mappool.sh
	sh tests/limit.sh 300 sh tests/hashseed.sh
	sh tests/signals.sh
	sh tests/install.sh
	sh tests/limit.sh 300 sh tests/gtest.sh
	sh tests/gxfix.sh
	GXC=./gxc sh tools/gx test lib

# a few fuzz programs, always the same seeds: a failure is a regression,
# never a new find (the fuzz targets below, with FROM=, look for those)
smoke: gxc
	if command -v clang >/dev/null && command -v python3 >/dev/null; then N=50 sh tests/fuzz.sh; \
	else sh tests/skip.sh $$(command -v clang >/dev/null && echo python3 || echo clang) 'fuzz smoke needs clang and python3'; fi
	if command -v python3 >/dev/null; then N=50 sh tests/growfuzz.sh && N=5 sh tests/difffuzz.sh && \
		python3 -I tests/constfuzz.py -n 10 && N=300 sh tests/csv.sh && N=150 sh tests/regex.sh && sh tests/math.sh; \
	else sh tests/skip.sh python3 'growfuzz, difffuzz, constfuzz, csv, regex and math smoke need python3'; fi

bless-ast: tests/ast_test
	./tests/ast_test > tests/ast/hand.ast

gxc-tcc: $(SRC) $(HDR) src/rt_tasks.h src/rt_decimal.h src/rt_threads.h src/rt_blocking.h
	$(TCC) -Wall -Werror -o $@ $(SRC)

# make check runs its parts 8 at a time (~3 min; serial ~12 min; -j16 is
# slower). JOBS= changes the 8; check-all is the same without -j.
.PHONY: check check-all
check:
	$(MAKE) -j$${JOBS:-8} check-all
check-all: test check-corpus check-core check-meta check-grammar check-dx check-tcc check-clang check-san check-faults check-emut check-opt check-maphash check-warnings check-cnames check-mutate check-fuzz check-nowaitmeta check-syslog-quick coverage

# how many of the programs gxc refuses for memory would have run clean
# (tests/falseref.sh, tests/frgen.py; opt-in, a measurement, not a gate: it
# fails only on a program accepted that harms, or one that doesn't build)
.PHONY: falseref
falseref: gxc
	sh tests/falseref.sh frgen $${N:-2000} $${FROM:-1}
	sh tests/falseref.sh plain $${N:-2000} $${FROM:-1}
	sh tests/falseref.sh fuzz $${N:-2000} $${FROM:-1}

# the corpus's ports (tests/corpus/README.md) against their oracles: the C of the
# originals' logic (tests/corpus/ref/), same arguments and inputs
# in three parts, which make -j runs side by side
.PHONY: check-corpus-ports check-corpus-arena check-corpus-prov
check-corpus: check-corpus-ports check-corpus-arena check-corpus-prov
check-corpus-ports: gxc
	sh tests/corpus/nl.sh
	sh tests/corpus/fold.sh
	sh tests/corpus/paste.sh
	sh tests/corpus/inih.sh
	sh tests/corpus/jsmn.sh
	sh tests/corpus/tinyexpr.sh
	sh tests/corpus/picohttpparser.sh
	sh tests/corpus/outyet.sh
	sh tests/corpus/lru.sh
	sh tests/corpus/microtar.sh
check-corpus-arena: gxc
	sh tests/corpus/carena.sh
	sh tests/corpus/rarepath.sh
check-corpus-prov: gxc
	sh tests/provcorpus.sh
	sh tests/provrace.sh

# the fuzzing half of the study of slips on rare paths (tests/corpus/
# LOG-rarepath.md; opt-in: about an hour on 30 cores, on an idle machine)
.PHONY: rarepath
rarepath: gxc
	sh tests/corpus/rarepath.sh fuzz

# gxc built with tcc runs the goldens and e2e; the programs built with tcc
check-tcc: gxc gxc-tcc
	GXC=./gxc-tcc sh tests/run.sh
	GXC=./gxc-tcc TCC=$(TCC) sh tests/e2e.sh
	GXC=./gxc-tcc CC=$(TCC) sh tests/limit.sh 600 sh tests/examples.sh

# gxc itself built with ASan and UBSan (check-san sanitizes the programs it
# makes, not it): the goldens, e2e, -w, -e, and -e/-i over every .gx in the
# tree (the index runs the checker on programs with errors too). Nightly.
GXCSAN = clang -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all
gxc-san: $(SRC) $(HDR) src/rt_tasks.h src/rt_decimal.h src/rt_threads.h src/rt_blocking.h
	$(GXCSAN) -Isrc -o $@ $(SRC)
check-gxc-san: gxc
	@command -v clang >/dev/null || { sh tests/skip.sh clang 'check-gxc-san needs clang'; exit $$?; }; \
	set -e; $(MAKE) -s gxc-san; \
	ASAN_OPTIONS=detect_leaks=0 sh tests/gxcsan.sh gxc-san check-gxc-san

# gxc with MemorySanitizer (uninitialized reads; a gcc build and a clang build
# of the same gxc printed different diagnostics for one), the same runs. Needs a
# clang whose runtime has MSan (x86-64 and aarch64 Linux).
GXCMSAN = clang -std=c11 -O1 -g -fsanitize=memory -fsanitize-memory-track-origins=2 -fno-omit-frame-pointer -fno-sanitize-recover=all
gxc-msan: $(SRC) $(HDR) src/rt_tasks.h src/rt_decimal.h src/rt_threads.h src/rt_blocking.h
	$(GXCMSAN) -Isrc -o $@ $(SRC)
check-gxc-msan: gxc
	@command -v clang >/dev/null || { sh tests/skip.sh clang 'check-gxc-msan needs clang'; exit $$?; }; \
	echo 'int main(void){return 0;}' > gxc-msan.probe.c; \
	if ! clang -fsanitize=memory -o gxc-msan.probe gxc-msan.probe.c > /dev/null 2>&1; then \
		rm -f gxc-msan.probe gxc-msan.probe.c; sh tests/skip.sh msan 'check-gxc-msan: this clang has no MemorySanitizer'; exit $$?; fi; \
	rm -f gxc-msan.probe gxc-msan.probe.c; \
	set -e; $(MAKE) -s gxc-msan; \
	MSAN_OPTIONS=halt_on_error=1 sh tests/gxcsan.sh gxc-msan check-gxc-msan

# e2e built with clang -Werror too, and check-ubsan
check-clang: gxc
	if command -v clang >/dev/null; then CLANG=clang sh tests/e2e.sh && $(MAKE) -s check-ubsan check-asan; \
	else sh tests/skip.sh clang 'check-clang and check-ubsan need clang'; fi

# e2e optimized (-O1, -O2, -O3, -Os, -O2 -flto, -O2 -fno-strict-aliasing): the
# other passes build -O0 or under sanitizers, and a gcc that miscompiled at -O1
# (a bool among another variant's bytes, 0.22.0) went through them all; -O3
# and -Os found a warning each (a false -Wdangling-pointer on a borrow record,
# a -Wmaybe-uninitialized in map_put)
check-opt: gxc
	CC="$${CC:-cc} -O1" sh tests/e2e.sh
	CC="$${CC:-cc} -O2" sh tests/e2e.sh
	CC="$${CC:-cc} -O3" sh tests/e2e.sh
	CC="$${CC:-cc} -Os" sh tests/e2e.sh
	CC="$${CC:-cc} -O2 -flto" sh tests/e2e.sh
	CC="$${CC:-cc} -O2 -fno-strict-aliasing" sh tests/e2e.sh
	E2E_STD=c17 CC="$${CC:-cc} -O2" sh tests/e2e.sh
	E2E_STD=c23 CC="$${CC:-cc} -O2" sh tests/e2e.sh

# what gxc -w says never waits, marked nowait in every tests/run program:
# accepted, and the same output with the backstop (tests/nowaitmeta.sh)
check-nowaitmeta: gxc
	sh tests/nowaitmeta.sh

# every refused escape, presented differently, stays refused (TESTING 3)
check-meta: gxc
	@if command -v python3 >/dev/null; then python3 -I tests/meta.py; else sh tests/skip.sh python3 'meta needs python3'; fi

check-mutate: gxc
	sh tests/mutate.sh all

# every error that names something, with names of 255 bytes (the longest E0086
# allows), through gxc built with ASan and UBSan (PER=, LIMIT=)
check-longnames: gxc
	sh tests/longnames.sh

# edge testing (tests/edgefuzz.sh): one safety mark dropped at a time from
# accepted programs; what the checker still accepts is run under -P and ASan
edgefuzz: gxc
	sh tests/edgefuzz.sh

# the checker's and escape analysis's line and branch coverage, held at
# tests/coverage.floor; cov/uncovered.txt lists what no test runs
coverage: gxc
	SRC="$(SRC)" sh tests/coverage.sh

# fixed seeds, as in smoke
check-fuzz: gxc
	sh tests/fmtfuzz.sh
	if command -v python3 >/dev/null; then N=30 sh tests/difffuzz.sh; else sh tests/skip.sh python3 'difffuzz needs python3'; fi
	KEPT=tests/difffuzz sh tests/difffuzz.sh
	N=100 GEN=lang sh tests/difffuzz.sh
	N=500 sh tests/crashfuzz.sh
	sh tests/longnames.sh
	SEEDS=10 sh tests/sched.sh

# how late gcron wakes for its second, on its own and through the pipe
# (tests/latency.py; N= seconds, default 10; LIMIT= ms, default 50; python3)
check-latency: gxc
	GXC=$${GXC:-./gxc} python3 -I tests/latency.py -n $${N:-10} -l $${LIMIT:-50}

check-sqlite: gxc
	sh tests/limit.sh 300 sh tests/sqlite.sh

check-sqlsvc: gxc
	sh tests/limit.sh 300 sh tests/sqlsvc.sh

check-bind: gxc
	sh tests/limit.sh 300 sh tests/bind.sh

# the concepts quiz's answer key (tests/concepts/README.md); UPDATE=1 rewrites it
check-concepts: gxc
	UPDATE=$(UPDATE) sh tests/limit.sh 300 sh tests/concepts.sh

# the least-surprise suite (tests/dx/README.md); V=1 shows the known differences
check-dx: gxc
	V=$(V) sh tests/dx.sh

# check-httpd, check-coreutils, check-decimal and check-book need python3 (tests only)
check-httpd: gxc
	sh tests/limit.sh 300 sh tests/httpd.sh

# lib/http's timeouts and limits against clients that hold connections
# (needs python3; about 20 s)
check-hostile: gxc
	sh tests/limit.sh 600 sh tests/hostile.sh

# needs docker: the tests under musl (Alpine), also linked -static, and the
# gcron distroless image (tests/musl.sh)
check-musl:
	sh tests/limit.sh 1800 sh tests/musl.sh

# needs docker and an arm64 emulator in the kernel (tests/aarch64.sh says
# how); TARGETS=, SCALE=, SEEDS=
check-aarch64:
	sh tests/limit.sh 7200 sh tests/aarch64.sh

check-chat: gxc
	sh tests/limit.sh 900 sh tests/chat.sh

check-fanout: gxc
	sh tests/limit.sh 900 sh tests/fanout.sh

# lib/net's datagrams under load: a million to sockets sharing a port, memory
# flat (about 10 s; N=)
check-udp: gxc
	sh tests/limit.sh 600 sh tests/udp.sh

# the tests of lib/net's datagrams under valgrind: reads of memory never
# written (about 30 s; needs valgrind)
check-net-valgrind: gxc
	sh tests/limit.sh 600 sh tests/netvalgrind.sh

# the slice of that which runs on every make check (about 20 s)
.PHONY: check-syslog-quick
check-syslog-quick: gxc
	sh tests/limit.sh 120 sh tests/syslogquick.sh

# examples/gsyslog started for real, in a namespace of its own: the three
# transports, filters, a full queue, a failing sink, rotation, hostile input
# (about 40 s; N=)
check-syslog: gxc
	sh tests/limit.sh 600 sh tests/syslog.sh

# gsyslog over udp, unix and tcp, unpaced: messages a second, drops, memory
# (a measurement; about 1 minute; N=, SIZES=, MODES=, BYTES=)
check-syslog-bench: gxc
	sh tests/limit.sh 900 sh tests/syslogbench.sh

# gsyslog against rsyslog and syslog-ng: throughput, CPU, memory, and a corpus of
# malformed messages (a measurement; about 1.5 minutes; needs both installed;
# N=, SIZES=, MODES=, BYTES=, COLLECTORS=)
check-syslog-compare: gxc
	sh tests/limit.sh 1800 sh tests/syslogcompare.sh

# gsyslog and its Go and Rust references (tests/syslog/ref) give the same output on
# the sample, N generated lines, a malformed corpus over three transports and a
# size limit (about 40 s; needs go, cargo, python3; N=)
check-syslog-ref: gxc
	sh tests/limit.sh 600 sh tests/syslog/refcheck.sh

# what the three languages cost: lines, build time, binary size, and speed and
# memory with each on all cores and on one (a measurement; about 3 minutes)
check-syslog-langs: gxc
	sh tests/limit.sh 1800 sh tests/sysloglangs.sh

check-coreutils: gxc
	sh coreutils/build.sh
	python3 -I coreutils/check.py -s $${SIZE:-64} $(UTILS)

check-decimal: gxc
	sh tests/limit.sh 300 sh tests/decimal.sh

check-csv: gxc
	sh tests/limit.sh 300 sh tests/csv.sh

check-math: gxc
	sh tests/limit.sh 300 sh tests/math.sh

check-maphash: gxc
	sh tests/limit.sh 300 sh tests/maphash.sh

check-regex: gxc
	sh tests/limit.sh 600 sh tests/regex.sh

check-gzip: gxc
	sh tests/limit.sh 300 sh tests/gzip.sh

check-markdown: gxc
	sh tests/limit.sh 300 sh tests/markdown.sh

check-book: gxc
	sh tests/limit.sh 600 sh tests/book.sh

# examples/gscheme on tests/gscheme/*.scm, checked against Chez Scheme
# where it is installed (also run by tests/examples.sh)
check-gscheme: gxc
	sh tests/limit.sh 300 sh tests/gscheme.sh

fuzz: gxc
	sh tests/fuzz.sh

growfuzz: gxc
	sh tests/growfuzz.sh

# coverage-guided fuzzing of library parsers on untrusted input (libFuzzer;
# tests/libfuzz/*.gx; TIME= seconds each, T= one target)
libfuzz: gxc
	sh tests/libfuzz.sh

# tasks under random schedules (GX_SCHED_SEED): what they print may only
# interleave differently (tests/sched.sh; SEEDS=)
check-sched: gxc
	SEEDS=50 sh tests/sched.sh
	for s in 1 2 3; do GX_SCHED_SEED=$$s $(MAKE) -s check-fanout check-httpd || exit 1; done

# the generated C, built by every C compiler there (cc -O0/-O2, clang, UBSan,
# tcc), prints the same for random programs (tests/difffuzz.py; N=, FROM=);
# GEN=lang for tools/fuzz.gx's programs instead
difffuzz: gxc
	sh tests/difffuzz.sh

# gxc on mutants of the tree's programs, built with ASan and UBSan, in every mode:
# a diagnostic or a result, never a crash, a hang or a sanitizer report (N=, FROM=)
crashfuzz: gxc
	sh tests/crashfuzz.sh

# nothing is written through a read-only view: generated functions given only
# read-only views of a shared graph; those gxc accepts must leave it as it was
# (tests/constfuzz.py; N=, FROM=; MUTANT=view|each: that switch of
# src/check.c off, GXC_MUTATE_MARKS, must be noticed)
constfuzz: gxc
	python3 -I tests/constfuzz.py -n $${N:-200} --from $${FROM:-1} --keep fuzz-failures $${MUTANT:+--mutant $$MUTANT}

# every rule and mechanism of the marks, switched off, is noticed: by a
# golden or the tree's refusals (tests/marksmut.sh; TESTING 9)
marksmut: gxc
	sh tests/marksmut.sh

# clang's static analyzer over every program's C: the findings are the
# reviewed ones in tests/analyze/expected (tests/analyze.sh; needs clang)
check-analyze: gxc
	sh tests/analyze.sh

# mutation testing of the generated C: each check the runtime makes (if (COND) gxr_panic(...))
# dropped in turn; some tests/run program must notice (tests/emut.py, tests/emut.expected)
check-emut: gxc
	python3 -I tests/emut.py

# fault injection: the K-th write, read, open or malloc of each program fails
# (tests/faults.sh, tests/faults/shim.c): never a crash, never silence
check-faults: gxc
	sh tests/faults.sh

# the same under gcc's -fanalyzer (tests/analyze/expected-gcc; needs gcc 10 or later)
check-analyze-gcc: gxc
	ANALYZER=gcc sh tests/analyze.sh

# the C of every program under gcc's and clang's extra warnings, the findings
# exactly the reviewed ones in tests/warnings/expected (tests/warnings.sh)
check-warnings: gxc
	sh tests/limit.sh 300 sh tests/warnings.sh

# C's own names (keywords, libc, macros, types) used as G names build and run
# (tests/cnames.sh)
check-cnames: gxc
	sh tests/limit.sh 300 sh tests/cnames.sh

# the formatter on untidy input: re-indented, trailing blanks, extra blank
# lines; the result must be what the tidy file formats to (tests/fmtfuzz.sh)
fmtfuzz: gxc
	sh tests/fmtfuzz.sh

# AddressSanitizer with the arena's redzones: a C overrun from one arena
# object into the next is caught; clean programs run clean (tests/asan.sh)
check-asan: gxc
	sh tests/limit.sh 300 sh tests/asan.sh

# the generated C has no undefined behaviour: every e2e program and example
# runs under clang's UBSan (it needs clang)
UBSAN = clang -fsanitize=undefined -fno-sanitize-recover=all -g
check-ubsan: gxc
	CC="$(UBSAN)" sh tests/e2e.sh
	CC="$(UBSAN)" sh tests/limit.sh 600 sh tests/examples.sh

# every e2e program and example under the other sanitizers, optimized:
# UBSan at -O2 (check-ubsan is -O0), ASan with UBSan at -O2, MSan (an
# uninitialized read, arena memory included) and TSan (the threaded runtime).
# The stack overflow tests stay out: a sanitizer handles SIGSEGV itself (and
# TSan's bigger frames overflow stack.gx's 64 MB).
# mappoolchurn: it counts arena chunks, and under a sanitizer nothing is reused (the chunk
# cache is off, entry blocks of a map in a pool are poisoned and kept): tests/mappool.sh runs it
SANSKIP = overflowmain_panic overflowtask_panic overflowworker_panic mappoolchurn
check-san: gxc
	@command -v clang >/dev/null || { sh tests/skip.sh clang 'check-san needs clang'; exit $$?; }; \
	set -e; \
	for c in "-O2 -fsanitize=undefined -fno-sanitize-recover=all" \
	         "-O2 -fsanitize=address,undefined -fno-sanitize-recover=all" \
	         "-O2 -fsanitize=memory -fsanitize-memory-track-origins" \
	         "-O1 -fsanitize=thread"; do \
		echo "check-san: clang $$c"; \
		case "$$c" in *thread*) skip="$(SANSKIP) stack";; *) skip="$(SANSKIP)";; esac; \
		CC="clang $$c -g" E2E_SKIP="$$skip" ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS=halt_on_error=1 sh tests/e2e.sh; \
		CC="clang $$c -g" ASAN_OPTIONS=detect_leaks=0 TSAN_OPTIONS=halt_on_error=1 sh tests/limit.sh 900 sh tests/examples.sh; \
	done

# gxc -P: every e2e program must behave the same with provenance checks,
# and tests/prov must catch what C smuggles past the escape rules
check-prov: gxc
	GXCFLAGS=-P sh tests/e2e.sh
	GXCFLAGS=-P GX_POOL_DEBUG=1 E2E_DIR=tests/prov sh tests/e2e.sh

# the executable model of docs/project/CORE.md: its cases, and a fuzz run of
# the theorem (tests/core.sh)
# tools/grammar.ebnf against the parser, both ways (tests/grammar.sh)
check-grammar: gxc
	sh tests/grammar.sh

check-core: gxc
	sh tests/core.sh

# what of the corpus's functions the core can't express, and why (tests/core/COVER.md; a report;
# FILES= other programs: each with a main of its own)
.PHONY: core-cover
core-cover: gxc
	python3 -I tests/core/cover.py $${FILES:-tests/corpus/nl.gx tests/corpus/fold.gx tests/corpus/paste.gx \
		tests/corpus/inih/unittest.gx tests/corpus/jsmn/dump.gx tests/corpus/tinyexpr/dump.gx \
		tests/corpus/picohttpparser/dump.gx tests/corpus/outyet/outyet.gx}

# the long run of the same (nightly): 100000 random programs from the day's seeds, and every eighth
# program of the enumerator emitted as G and checked by gxc; KILL=1 by hand
check-core-long: gxc
	N=100000 FROM=`expr $${DAY:-0} \* 1000000 + 1` EVERY=8 DIFFN=200000 VEVERY=16 SEVERY=16 sh tests/core.sh

# the model's search over every body with two parameters, no rule off (nightly, about 8 minutes; other runs
# have two parameters only in the phases for K and for reassigned locals)
check-core-pairs:
	python3 -I tests/core/core.py enum --arity 2 --pairs NN --per-sig 1

# tests the tests: each escape rule turned off (GXC_MUTATE), what the check
# tests then let by must be caught by gxc -P or ASan (tests/mutate.sh)
mutate: gxc
	sh tests/mutate.sh

# the daily tier: fuzzers on fresh seeds (SEEDS= each), random
# schedules, the opt-in checks (OPTIN=), bench; into nightly/DATE/
# (tests/nightly.sh; on a worktree of HEAD, the commit in nightly/DATE/COMMIT)
.PHONY: nightly
nightly: # (a target, not the nightly/ directory)
	sh tests/nightly.sh

bench: gxc
	sh tests/bench.sh

# instructions executed by a few programs, against tests/irbench.tsv (SAVE=1 to refresh)
irbench: gxc
	sh tests/irbench.sh

# C, G, Go and Rust side by side (needs go and cargo): see tests/compare.sh
compare: gxc
	sh tests/compare.sh

check-selfhost: gxc gxc-tcc
	sh tests/limit.sh 900 sh tests/selfhost.sh

# gxc and gx into $(PREFIX)/bin, the library and the tools' sources
# into $(SHARE), the manual (gx.1, and gxc.1 pointing at it) into $(MAN); this gxc knows $(SHARE) (GX_ROOT, or a library next to
# gxc, still come first)
install: $(LIBOBJ)
	$(CC) $(CFLAGS) -Isrc '-DGX_DEFAULT_ROOT="$(SHARE)"' -c -o src/main-install.o src/main.c
	$(CC) $(LDFLAGS) -o gxc-install src/main-install.o $(LIBOBJ)
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(SHARE)/lib $(DESTDIR)$(SHARE)/tools
	cp gxc-install $(DESTDIR)$(PREFIX)/bin/gxc
	cp tools/gx $(DESTDIR)$(PREFIX)/bin/
	chmod 755 $(DESTDIR)$(PREFIX)/bin/gxc $(DESTDIR)$(PREFIX)/bin/gx
	cp lib/*.gx $(DESTDIR)$(SHARE)/lib/
	cp tools/lsp.gx tools/bind.gx $(DESTDIR)$(SHARE)/tools/
	cp docs/ERRORS.md $(DESTDIR)$(SHARE)/
	mkdir -p $(DESTDIR)$(MAN)/man1
	cp docs/gx.1 $(DESTDIR)$(MAN)/man1/
	echo '.so man1/gx.1' > $(DESTDIR)$(MAN)/man1/gxc.1
	rm -f src/main-install.o gxc-install

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/gxc $(DESTDIR)$(PREFIX)/bin/gx
	rm -rf $(DESTDIR)$(SHARE)
	rm -f $(DESTDIR)$(SHARE)/ERRORS.md $(DESTDIR)$(MAN)/man1/gx.1 $(DESTDIR)$(MAN)/man1/gxc.1

clean:
	rm -f gxc gxc-tcc gxc-san gxc-install src/main-install.o tests/ast_test tests/ast_test.o tests/types_test tests/types_test.o $(OBJ)

# what is not published (private/, absent from an export): more targets
-include private/Makefile
