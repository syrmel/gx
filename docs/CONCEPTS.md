# G concepts

A short read for someone new to G who wants to reason about programs, not
look things up: the handful of ideas everything else follows from, each
with what it lets you predict. [GUIDE.md](GUIDE.md) teaches the language
topic by topic, [SPEC.md](SPEC.md) is the reference; this is the map that
makes both easier to read.

The ideas, in order:

1. A G program is a C program you can read.
2. Values are copied; a few kinds of thing are shared references.
3. Memory lives in arenas; a pool frees one at its closing brace.
4. One rule: nothing outlives its arena. The compiler checks it.
5. Owners (maps, cells, channels, slabs) keep their own copies.
6. Failure is a value; a bug is a panic.
7. Tasks take turns on a thread; threads share only what they only read
   (for servers: skip it until you write one; nothing else here depends on it).
8. You can always see what happens: the tools show it.

## 1. A G program is a C program you can read

`gxc` turns a G program (all its modules) into one C11 file, and a C
compiler makes the executable. There is no virtual machine, no garbage
collector, no hidden threads: the runtime is C written into the same
file, only the parts the program uses.

The C follows the source closely: a G function is a C function, a struct
a struct, a loop a loop, locals keep their names (`x` is `v_x`), `defer`
is code copied to each way out, a `match` on an enum is a `switch`. `#line`
directives point the C compiler and the debugger at your `.gx` lines.

**What it lets you predict.** Cost is what it looks like: a call is a call,
a field is a field. When in doubt, read the C (`gxc prog.gx > prog.c`):
it is meant to be read, and it is the final word on what runs.

## 2. Values and references

Every type is either a **value** (copied when assigned, passed or
returned) or a **reference** (copying it shares the thing it refers to):

| Values | References |
|---|---|
| numbers, `bool`, `decimal` | `&T` pointers (never null; `?&T` may be) |
| structs, enums (tagged unions) | `list[T]`, `map[K]V`, `cell[T]`, `chan[T]`, `slab[T]` |
| options `?T`, results `!T` | function values (code and what they are bound to) |
| `id[T]` handles | |

Two types are in between, and worth knowing exactly:

- **`string`** is a pointer and a length, passed by value; the bytes are
  immutable, so sharing them is invisible. `s[2..5]`, `s.trim()` and the
  pieces of `split` are *views*: no bytes are copied.
- **`[]T`** (a slice) is a view: a pointer and a length. Copies share the
  elements (a write through one is seen through the other), and it
  doesn't grow. What grows is a **`list[T]`**, a reference: copies share
  it, its elements and its growth. A list is given where a slice is
  wanted as a view of its elements; while such a view is used, the list
  doesn't change length.

A struct is a value, but if it holds a slice, a list, a map or a pointer, a copy
of the struct shares what those refer to. That is the whole sharing story:
follow the fields.

```
p := Point{x: 1, y: 2}
mut q := p           // a copy
q.x = 10             // p.x is still 1

mut xs := [1, 2, 3]
ys := xs             // a second name: shares the elements
ys[0] = 9            // xs[0] is 9 too
```

A new value (a literal, a call's result, `&T{...}`) is read-only unless
it is bound with `mut`; a second name for something that already exists
(`q := p`, `x := p.f`, `m := l`) can do what the first name can, no more:
through a second name of a writable pointer, slice, list or map you may
write, so `mut` goes where the value is made; on the second name it may
be written too, to say so (`mut ys := xs`). A struct is a value: its
copy is a new one, written through only if it is `mut` (`mut q := p`,
above). A loop's element is read-only
(`for mut x in xs` names each element to change it), and what you are
given is read-only unless the signature says `mut` (section 4; a number,
string or plain struct is copied in, yours to change). A name
may not hide another (no shadowing), so a name means one thing
throughout a function.
Conversions between types are always written (`i64(n)`, `string(b)`):
nothing changes type behind your back. Integer overflow panics, and so
does converting a number to a type it doesn't fit (`u8(260)`); wrapping
is written out where it is meant (`a +% b`, `u8%(260)` is 4). Indexes and
division are checked and panic too. There is no undefined
behaviour in the language itself.

**What it lets you predict.** Whether a change made here is seen there:
only through a reference. And whether passing something is cheap: values
are copied (a big struct costs its size), references are a word or two.

## 3. Memory lives in arenas

G has no garbage collector and no `free`. Everything a program allocates,
strings, slice storage, `&T{...}`, goes into an **arena**: a region that
is freed all at once. At any moment one arena is *current*:

- the program's own arena, outside any pool: freed when the program ends;
- in a task (section 7), the task's arena: freed when the task ends;
- inside `pool { }`, a fresh arena: freed at the pool's closing brace, by
  whatever path the block is left.

(The examples read input with `io.read_line()` from `lib/io.gx`; the
`import "lib/io.gx"` line is left out.)

```
for pool {                          // a fresh arena, every iteration
	line := io.read_line() or { break }
	words := line.fields()
	total += words.len
}                                   // the line and its words are freed here
```

(`for pool { }` is `for { pool { } }`; any loop head may precede `pool`:
`for line in lines pool { }`.)

A function allocates in the arena current when it runs: its caller's,
unless it opens a pool of its own. So the same function costs nothing
lasting when called inside a pool, and grows the program's arena when
called outside one.

What allocates, in brief: anything new (a string made by interpolation,
`+`, `split`; slices, lists and their growth; `&T{...}`; a value taken out
of a map, cell, channel or slab; `lift`). What doesn't: numbers and struct
values, views (`s[a..b]`, `trim`), calls themselves, printing. SPEC 9.6 is
the table, and `gx allocs` prints it for your program.

**What it lets you predict.** When memory comes back: at the end of the
pool (or task, or program) it was allocated in, never earlier, never
later. A loop that allocates outside any pool keeps every iteration's
garbage until the arena ends; writing `pool` before its `{` is the fix,
and the compiler warns about the loops where it matters.

## 4. One rule: nothing outlives its arena

Arenas would be dangerous if a pointer into a freed pool could survive. G
prevents that with one rule, checked at compile time: **a value may not be
stored where it would outlive the arena its memory lives in.** Every
escape error is that rule applied somewhere:

```
mut longest := ""
for {
	pool {
		line := io.read_line() or { break }
		if line.len > longest.len {
			longest = line          // error: 'longest' outlives this pool,
		}                           // but the value was made inside it
	}
}
```

The fixes are the ways of moving data out of a pool on purpose:

- `lift(x)` copies x into the arena just outside the pool:
  `longest = lift(line)`. (It grows that arena each time; for state that
  changes every iteration, use a cell, section 5.)
- `return v` from inside a pool copies v out to the caller's arena.
- Store it in an **owner** (section 5), which keeps a copy of its own.

The same rule, applied to other places memory can live:

- `&x`, the address of a local, may not outlive the function: it can be
  passed down, not stored or returned.
- `&a[i]`, the address of a slice or list element, may only be passed to
  a call (a push onto a list could move the elements), and only of one in
  a `mut` local (or a field of one), so the compiler can see that nothing
  in the call moves it.
  Reached through a pointer (`&p.items[0]`), copy the element out and
  store it back, or call a `&T` method on it.
- A pointer allocated in a pool can't be stored outside it at all
  (`lift` copies strings and slices, not what pointers point at).
- Through calls: a function's signature says what it does with what it
  is given (below), so `add(outer, s)` inside a pool is checked against
  `add`'s signature, and `add`'s body against the same signature.
- Through what an argument holds: an `into` or `keep` parameter lets the
  function store at any distance from it (`w.n.name = s`), so inside a
  pool, something made there that holds pointers, lists, slices or maps
  counts as possibly older memory for such a call. A function called from
  the pool does the same work without the question: its body is one arena.
- A task (section 7) is checked as a pool placed at its taskgroup.

The rules are conservative: some safe programs are refused, and the aim is
never the other way round (the holes found so far:
[project/REVIEW-ASK.md](project/REVIEW-ASK.md), section 6). They are fuzzed, checked again at run time by `gxc -P`
in testing, and each rule's test is mutation-tested.

**What it lets you predict.** If it compiles (and you haven't stepped into
C), nothing should dangle: that is the aim, not yet confirmed by an outside
review. When the compiler refuses, the message names the
place that outlives and where the value was made, and a note gives both
homes as **levels**: the arena the function was entered with is level 0,
each pool inside it one more (`the value is in this pool (level 1), the
place it is stored in is in the arena this function was entered with
(level 0)`). A place must be at a level no deeper than the value it
holds. The answer is one of the three ways out above.

**The marks: the rule in the signature.** What you are given is
read-only unless the signature says `mut` (written through), `into`
(written, and given data the function makes) or `keep` (kept past the
call). Returning needs none: a function gives back what you gave it, as
you gave it (a result is read-only where an argument it may come from
is, and as local). Each mark is checked in the function that has it; a
call is checked against the signature alone, never against a body you
never opened. The marks are part of a function's type (`fn(mut &Cfg)
int`); all the details are SPEC 9.10. The rule is the same one, said in
four sentences, and every error names its sentence:

1. Every value has a home (the arena it was made in).
2. Nothing points at a home that dies sooner.
3. Borrows don't outlive the call or scope that made them.
4. While you change something, nothing else touches it.

The fourth: a call may not be given two overlapping parts of one thing
where it may change one (`f(h, h.block)`), and a loop over a map, slice
or list doesn't change it as it goes.

*What it lets you predict*: from a signature alone, what a call can do
to its arguments, so a refusal is always about the line it points at or
the signature it calls. GUIDE Level 2 ("The marks") has the examples, SPEC
9.10 the rules.

`mut` is the permission to write, `into` is permission to add what the
function makes, `keep` is a warning that what you hand over will be held
on to. A tree builder that attaches a new child with a given label needs
two of them: `fn add_child(into parent &Node, keep label string)`, since
it stores something it made (the child) and something it was given (the
label).

How the marks sit next to Go, Rust and JS/TypeScript is a table in GUIDE
Level 2 ("The marks next to Go, Rust and JS").

**Five things that trip a newcomer** (found by giving three models the
GUIDE and ten small tasks, tests/cold):

1. `x := &Node{...}` is read-only until written `mut x := &Node{...}`:
   the binding decides, not the pointer's type.
2. A number or string parameter is a copy: changing it is allowed but the
   caller never sees it, and `mut k int` is an error that says so. A
   callback that doubles an element takes `mut k &int` and writes `*k =
   *k * 2`, called with `&xs[i]`.
3. A function that stores something it made needs `into`, and one that
   stores something it was given needs `keep` on that parameter; a
   tree builder needs both.
4. A `keep` parameter given a string made in a pool, for an owner outside
   it, needs `lift(...)` at the call.
5. In a pool's own block, something made there that holds pointers or
   lists can't be handed to an `into` or `keep` parameter: what it holds
   might be older than the pool. Put the pool around a call (`pool {
   handle(req) }`) and build inside `handle`: a function's body is one
   arena, and the question doesn't arise.

## 5. Owners keep their own copies

Some state must outlive the pools it is updated in: a count per word, the
best line so far, a set of open orders. **Owners** hold it: `map[K]V`,
`cell[T]` (one value), `chan[T]` (values in flight), `slab[T]` (entries
named by handles). They all work the same way:

- **Storing copies in.** `m[k] = v`, `c[] = v`, `ch.send(v)`, `s.add(v)`
  copy v's strings and slices into storage the owner keeps for that entry
  (outside the arenas). So a value made in a pool can be stored in an
  outer owner without `lift`.
- **Replacing or removing frees.** Overwriting an entry frees its old
  copy; `remove` and receiving from a channel free theirs. An owner
  stays the size of what it holds now, however often it changes: this is
  how a long-running program keeps state without growing.
- **Reading copies out only what you take.** `m[k]` as a whole value
  copies its strings and slices into the current arena; a path copies only
  what it ends at: `m[k].count` and `m[k].name.len` copy nothing,
  `m[k].name` copies the name.
- **Names and loops read in place.** `for k, v in m` and `x := m[k]` name
  the entry itself instead of copying it; each use takes out only what it
  needs, and a use that only reads (`v.n`, `"${v.name}"`, `k == "x"`)
  copies nothing. The entry stays readable through the name even if the
  map changes meanwhile.
- **Pointers inside an owner are references.** An owner copies strings
  and slices, not what a pointer points at; a pointer stored in it follows
  the rule of section 4.

```
counts := map[string]int{}
best := cell("")
for {
	pool {
		line := io.read_line() or { break }
		for w in line.fields() {
			counts[w] = (counts.get(w) or { 0 }) + 1   // the key copied in once
		}
		if line.len > best[].len {                   // .len: nothing copied
			best[] = line                            // the old best freed
		}
	}
}
```

**Slabs** are the owner for graphs that change over a long run: orders
in a book, sessions, jobs. `s.add(v)` returns an `id[T]`, a one-word
handle (a slot and a generation). Links between entries are handles, not
pointers, so removing an entry frees it at once; a handle to a removed
entry is *stale* and using it panics (`s.get(h)` gives `none`), even after
its slot holds a new entry; a handle used on the wrong slab is caught too.
Which to use for linked data:

| | memory over a long run | links | catches a dangling link |
|---|---|---|---|
| `&T` pointers outside pools | grows with everything ever made | a load | can't dangle (never freed) |
| `&T` pointers inside a pool | freed with the pool | a load | the escape rules |
| `map[K]V`, keys as links | the size of what is held | a hash | missing key: panic or `none` |
| `slab[T]`, handles as links | the size of what is held | a check and a load | stale or foreign handle: panic or `none` |

**What it lets you predict.** What a read costs (only what you take out),
when owned memory comes back (when the entry is replaced or removed), and
that an owner never needs `lift`.

## 6. Failure is a value; a bug is a panic

Two kinds of going wrong, kept apart:

- **Failures** are expected: a file that isn't there, input that doesn't
  parse, a key that isn't in a map. They are values. A function that can
  fail returns `!T` (a T or an `Error`); one that may have nothing to give
  returns `?T` (a T or `none`). The caller must handle a result where it
  gets it: `f() or { ... }` (inside, `err` is the `Error`: `err.kind`,
  `err.code`, `err.msg`), or `f()?` to pass the failure up. An option is
  unwrapped the same ways, or branched on with `if v := opt { }`.
- **Bugs** are panics: an index out of range, a stale handle, an integer
  division by zero, `assert`. A panic prints `file:line: panic: ...` and
  ends the program, every thread of it; it is not caught. (A program that
  must survive a bad request runs requests in a process it can restart, or
  checks inputs so they fail instead.)

```
fn port(s string) !int {
	n := s.parse_int() or { return error(ErrorKind.Invalid, "not a port: ${s}") }
	if n < 1 || n > 65535 {
		return error(ErrorKind.Invalid, "port out of range: ${n}")
	}
	return int(n)
}

p := port(arg) or {
	eprintln(err.msg)
	return 2
}
```

`if` and `match` are expressions where a value is expected, so a choice is
one line, not a variable assigned in every branch:
`kind := match ext { "csv" { Kind.Csv }; else { Kind.Text } }`.

**What it lets you predict.** Every way a call can fail is in its type,
and every failure is handled where it appears: no exceptions arrive from
elsewhere. Anything that panics is a bug to fix, not a case to handle.

## 7. Tasks take turns; threads share only what they read

**Tasks** are G's concurrency for I/O: many tasks on one thread, each with
its own stack, taking turns. A task runs until it *waits* (`yield()`,
`sleep(ms)`, a channel that is full or empty, a socket that isn't ready,
the end of a `taskgroup`), and only then does another run. So between two
waits nothing else touches your data: tasks share maps, slices and
structs without locks.

```
taskgroup {
	for url in urls {
		spawn fetch(url, results)   // results: a map made before the taskgroup
	}
}                                   // waits here for every fetch
```

A `taskgroup` waits for the tasks spawned in it, whatever way it is left,
so a task never outlives the block that started it (and the escape rules
check what it is given as they would for a pool there). Channels copy
values between tasks, as owners do.

That only holds between waits, and a wait can hide in a call. `nowait fn`
and `nowait { }` make it checked: gxc refuses one that may wait, naming
the call chain to the wait, so an update to a map and to its index stay
together. A function type and an interface method may say `nowait` too.

**Cancellation is a failing wait.** Leaving a taskgroup early (`return`,
`break`, `?`) cancels its tasks; so does the first of its tasks to fail
(a spawned `!` function: the taskgroup then fails with that error, and is
handled as a call's result), and so does SIGINT or SIGTERM, for every
taskgroup. A cancelled task isn't stopped from outside: its next wait
fails (`sleep`, `send`, `recv` return `!`), and it leaves the way it
leaves on any error, its defers running. `taskgroup(0, ms) { }` gives a
group's tasks ms to finish when cancellation comes from outside, while its
body stops at once: a server stops accepting and drains.

**Threads** are for computing in parallel: `parallel(n, work)` runs
`work(i, n)` on n threads and returns their results in order. The workers
may *read* what they share and nothing else (checked: a writes summary per
function); each gets its own arenas and its own tasks. A server uses all
cores by running one scheduler per thread, each with its own listener on
one port (`lib/net`'s `listen_shared`).

Two things to know: a C call never yields, so a blocking one (a database
driver, `sleep(3)` from C) stops every task on its thread, and can't be
cancelled; and tasks never leave the thread they were started on (a
promise of the language, decided 2026-11-01: it is what makes locks
unnecessary).

**What it lets you predict.** Where your data can change under you: only
at a wait. Where a race can happen: the checker aims to allow none in G code,
since threads only read what they share. Where a task can be stopped: only at a wait, through
an error you handle.

## 8. You can always see what happens

The design aims at code whose cost you can predict; the tools let you
check the prediction.

- **Where a function allocates**: `gx allocs prog.gx` (`gxc -a`) lists,
  per function, whether it allocates in its caller's arena and every place
  it does: `label: allocates in its caller's arena` / `an interpolation`;
  the editor's hover says the same in one line.
- **A promise**: `noalloc fn` makes "allocates nothing in its caller's
  arena" a compile error to break (its own pools are fine). It is the
  memory twin of `nowait fn` (a promise never to wait): both are words
  before `fn`, checked by the compiler from what it infers for every
  function, and they combine (`noalloc nowait fn`). `nowait` also has a
  block, a function-type and an interface-method form; `noalloc` is for
  functions with a body.
- **Growth**: the compiler warns about a loop in `main` or a task that
  allocates on every iteration outside a pool, and about a loop that keeps
  calling a function whose allocation grows with its input.
- **A memory ceiling**: `GX_MAX_MEMORY=64M ./prog` turns growth past the
  limit into a panic at the allocating line ([gx.1](gx.1), ENVIRONMENT).
- **The rules at run time**: `gxc -P` builds a program that checks each
  store G code makes (not C's) against the arenas as it runs (for testing),
  and `GX_POOL_DEBUG=1` poisons freed pool memory.
- **What runs**: the C (`gxc prog.gx`).

## Where the edges are

- **C.** `C.name(...)`, `C { }` blocks, `&T(p)` from a `&void`, `cview`
  and `string(p)` are claims you make about C; G can't check them. Keep
  them in small modules with G functions around them.
- **Memory outside pools.** What a long-running loop makes outside a pool
  lives until the program (or task) ends. The warnings catch the common
  cases, not all: a loop to a constant that allocates a fixed amount each
  time, and a helper's own loops, aren't warned about.
- **Pointer graphs.** A graph of `&T` built and changed over a long run
  grows; use a slab.
- **One system**: Linux, on x86-64 (glibc and musl); aarch64 has run only
  under emulation (`make check-aarch64`).

## Reading on

[GUIDE.md](GUIDE.md) walks through the language with examples, from a
first program to servers, and says how G code is written
([Idioms](GUIDE.md#idioms)); [SPEC.md](SPEC.md) states every rule, section 9
memory in full.
