# G guide

G is a small, statically typed language that compiles to one readable
C11 file. It borrows V's surface (`:=`, `mut`, `or { }`, `${}`) and Go's
discipline (explicit conversions, five precedence levels), and stays
attached to C: you include C headers, declare C functions, and drop raw C
into a program whenever you need it.

New to G? [CONCEPTS.md](CONCEPTS.md) first: the few ideas the rest
follows from (values and references, arenas and pools, the one rule the
compiler checks, owners, failure, tasks), in an hour.

The name: G is the same shape as C, with a few additions. It is called
gx where one letter isn't enough (the `gx` command, `GX_`
variables), its files end in `.gx`, and its compiler is `gxc`.

What you get over writing C directly:

- No undefined behaviour from the language itself: integer overflow,
  division by zero, bad shifts, failed conversions and out-of-range
  indexing panic with `file:line` and exit status 2; wrapping is written
  out (`+%`, `u8%(x)`).
- Defined evaluation order: left to right, everywhere.
- Real strings, string interpolation, results/options with `or { }` and `?`,
  structs with literals, no null pointers, no implicit conversions.
- Immutability by default, enforced twice: by the checker, and by `const`
  in the generated C.

## How to read this guide

Four levels. Each stands on the one before; you can stop after any of them,
and a program that needs only a level never meets the later ones.

1. **Write a program**: build and run, the language, data, the built-in
   library, modules, tools. Enough for command-line programs. Memory takes
   care of itself; the one habit is `for pool { }` for a loop
   that runs long.
2. **Own your memory**: pools and the one rule the compiler checks, cells,
   pointers and slabs, the marks.
3. **Reach out**: C code and libraries, threads, worker processes.
4. **Serve**: tasks, channels, sockets, an HTTP server, single binaries
   for containers. Skip this until you write a server: nothing in levels
   1 to 3 uses it.

After them: How it works, [Idioms](#idioms) (how G code is written), and
Examples (programs to read, by level).

## Level 1: Write a program

Everything you need to write a command-line program: build it, the language, its
data, the library, modules and the tools around it.

### Building and running

The short version: build the compiler once (`make`), then
`tools/gx run prog.gx` compiles and runs a program.

#### Building gxc

Requirements: a C11 compiler and POSIX make, on Linux with glibc or musl
(`make check-musl` runs the tests in Alpine). tcc is optional and used for
fast builds and as a second test compiler.

    make            # builds ./gxc
    make test       # the tests
    make install    # gxc and gx into /usr/local/bin, the library
                    # into /usr/local/share/gx (PREFIX=, DESTDIR= as usual)

The other targets, for working on G itself, are in
[TESTING.md](project/TESTING.md).

Installed or not, `gx` (and `gxc`) find G's library by themselves, so
`import "lib/io.gx"` works in a program anywhere. From a checkout, put its
`tools/` on your PATH, or call `tools/gx` by its path.

#### Running a program with gx

    tools/gx prog.gx              # -> ./prog, optimized
    tools/gx -o /tmp/p prog.gx
    tools/gx -g prog.gx           # a debug build (-O0 -g), for gdb
    tools/gx -static prog.gx      # statically linked and stripped
    tools/gx run prog.gx a b      # compile and run with arguments a b
    tools/gx run -O prog.gx       # the same, optimized

`gx run` compiles with tcc when it is installed (milliseconds; a program
using threads gets `cc -O0 -g` instead) and caches the executable, so
running an unchanged program again doesn't compile it. `gx run` exits with
the program's own status. Every option, and the environment variables `gx` reads, are
in the manual: `man gx` ([gx.1](gx.1)).

#### Compiling by hand with gxc

`gx` calls `gxc`, which reads one `.gx` file and writes C to stdout. To do it
by hand, compile the result with any C11 compiler:

    ./gxc hello.gx > hello.c
    cc -std=c11 -O2 -o hello hello.c
    ./hello

For quick iteration, tcc compiles about as fast as you can type:

    ./gxc hello.gx > hello.c && tcc -run hello.c

The generated C is meant to compile cleanly with
`-std=c11 -pedantic -Wall -Wextra -Werror`. If it doesn't, that is a gxc
bug; please report it with the source that triggered it.

Other modes, useful for learning and debugging:

    ./gxc -t file.gx   # token stream
    ./gxc -p file.gx   # syntax tree
    ./gxc -c file.gx   # syntax tree with types (after checking)

`FILE` may be `-` for stdin.



### A first program

    struct Stats {
    	digits int
    	others int
    	sum int
    }

    fn digit(c u8) ?int {
    	if c < '0' || c > '9' {
    		return none
    	}
    	return int(c - '0')
    }

    fn scan(s string) Stats {
    	mut st := Stats{digits: 0, others: 0, sum: 0}
    	for i in 0..s.len {
    		d := digit(s[i]) or {
    			st.others++
    			continue
    		}
    		st.digits++
    		st.sum += d
    	}
    	return st
    }

    fn main() {
    	st := scan("h4p73n 2026")
    	println("digits=${st.digits} others=${st.others} sum=${st.sum}")
    }

Output: `digits=7 others=4 sum=24`. (This program is part of the test
suite as `tests/run/guide.gx`.)

The same program on every line of its input. G has no garbage collector and
no `free`: what a program allocates goes into an *arena*, freed all at once.
A `pool { }` is a fresh arena that ends at the closing brace. A program that
reads a long input makes the body of its loop one, with `for pool { }`: what the body allocates
(the line, any string built from it) is freed at the closing brace, on every
iteration, so memory stays flat however long the input is:

<!-- gx:more -->

    import "lib/io.gx"

    fn main() {
    	mut lines := 0
    	for pool {
    		line := io.read_line() or { break }
    		st := scan(line)
    		println("${line}: digits=${st.digits} sum=${st.sum}")
    		lines++
    	}
    	println("${lines} lines")
    }

Without the pool the program is still correct; it just keeps every line
until it exits, which is fine for a short input and wrong for a log. That is
all of memory you need for now. The rule behind the pool (nothing made inside
may be kept outside) is what Level 2 is about, and the compiler enforces it:
a program that breaks it doesn't compile.


### Coming from C, Go, Rust or V

What will surprise you first, by language. Each is a rule of the language,
checked by the compiler; the tour below has the details.

**From C.** There is no `->`: `.` follows a pointer too. `&T` is never null
(`?&T` is the nullable one), and there is no pointer arithmetic, `sizeof`,
union, header file or ternary (`if` is an expression: `x := if c { a } else { b }`).
`int` is 64 bits; C's `int` is `i32`. Nothing converts implicitly between
numeric types, overflow panics, and `if` takes only a `bool`. `for` has
no `init; cond; step` form (`for i in 0..n`), and `match` has no fallthrough.
Strings are immutable bytes with a length, not NUL-terminated. There are no
global variables, only top-level `const`. You never `free`: memory is arenas
and pools (Level 2). C libraries come in with `#include` and `fn C.name(...)`
(Level 3), so you keep them.

**From Go.** There is no garbage collector: memory is arenas, and a long loop
wraps its body in `pool { }`. There are no multiple return values (return a
struct) and no `(T, error)`: a function returns `!T`, handled with `or { }` or
`?`, and a result can't be stored in a variable. Names never shadow, and
`defer` runs at the end of its block, not of the function (so in a loop body,
every iteration). A function literal captures nothing (`bind(f, x)` fixes a
first argument), and a struct literal names every field. A slice never grows
(a `list[T]` does). Tasks run one at a time until one waits; they are
`spawn`ed inside a `taskgroup` (Level 4). Interfaces are structural, as in Go.

**From Rust.** There are no lifetime annotations: three words on a parameter,
`mut`, `into` and `keep`, say what a function does with it, and the compiler
checks the body and every call against them (Level 2 has a Rust/Go table).
Values are read-only unless marked `mut`, as in Rust; what you are given
is shared, not moved. There is no `Result` value and no trait: interfaces are
structural, and a generic type parameter is bounded by `comparable`,
`ordered`, `number`, `key` or an interface. Overflow panics in every build,
not only in debug ones.

**From V.** The surface is V's: `:=`, `mut`, `or { }`, `${}`, `?T` with
`none`. What G does differently: memory is arenas and pools, not a collector
or autofree; a struct literal names every field; there are no multiple
return values; a result can't be stored; nothing converts implicitly between
numeric types, and overflow panics; a function literal captures nothing.

### Language tour


#### Layout

A newline ends a statement (Go's rule), so an opening `{` stays on the
same line, and `else` follows `}` on the same line. Comments are `//` and
`/* */`. When a call, literal or parameter list spans lines, end each line
with a comma, including the last one.

#### Bindings

<!-- gx:wrap -->

    x := 10          // immutable
    mut n := 0       // mutable
    n += x

Names never shadow: declaring a name that is already visible, including in
an outer block, is an error. There are no global variables; a top-level
`const` is the only thing outside a function. Parameters are immutable unless declared
`mut` ([Changing what you are given](#changing-what-you-are-given-read-only-data)).

#### Types

| Type | Notes |
|---|---|
| `int` | 64-bit signed (the same type as `i64`); lengths and indexes are `int` |
| `i8 i16 i32 i64`, `u8 u16 u32 u64` | fixed width; C's `int` is `i32` |
| `usize` | C's `size_t`, for C calls |
| `f32 f64` | |
| `decimal` | exact decimal numbers ([Decimals](#decimals)) |
| `bool` | `true`, `false` |
| `string` | immutable bytes, with a length |
| `&T` | pointer; never null |
| `C.Name` | a C type, e.g. `&C.FILE`, `&C.char` |
| `Name` | a struct you declared |
| `!T`, `?T` | result (a function result only) / option ([any type](#optional-values)) |

There are no implicit conversions between numeric types. Convert
explicitly: `i64(x)`, `u8(n)`, `f64(i)`. Integer literals take whatever
integer type the context needs, as long as the value fits:

<!-- gx:skip -->

    b := u8(250)      // ok
    c := u8(300)      // error: constant 300 overflows u8
    mut total := u64(0)
    total += 1        // 1 is a u64 here

Literals: `42`, `0x2a`, `0o755`, `0b101` (no leading zeros: `010` is an
error, because C would read it as octal), `1.5`, `2e10`, `'a'` (a `u8`), and
strings with the escapes `\n \t \r \0 \\ \" \' \xHH \$`.

#### Operators

Precedence, tightest first: `* *% / % << >> &`, then `+ +% - -% | ^`, then
comparisons, then `&&`, then `||`. So `x & 1 == 0` means `(x & 1) == 0`,
unlike C. Both operands must have the same type.

- `+ - *`, unary `-` and `++ --` panic on overflow (`integer overflow`),
  signed or unsigned: `u8(0) - 1` is a bug, not 255. Unary `-` on an
  unsigned type is a compile error.
- Where wrapping is what you want (hashes, checksums, random numbers),
  say so: `+% -% *%`, unary `-%`, `+%= -%= *%=` wrap (two's complement).
- `T(x)` from an integer panics if the value doesn't fit T; `T%(x)` keeps
  the low bits: `u8%(300)` is 44, `u64%(-1)` is the largest u64.
- `/` and `%` panic on division by zero and on `MIN / -1`.
- `<<` and `>>` panic on a negative or too-large shift count.
- Float-to-integer conversion panics if the value doesn't fit or is NaN.

#### Control flow

    sign := if n < 0 { "-" } else if n == 0 { "0" } else { "+" }   // an if expression

    if a > b {
    	...
    } else if a == b {
    	...
    } else {
    	...
    }

    for { ... }                 // forever (until break)
    for n < 10 { ... }          // while
    for i in 0..n { ... }       // i = 0, 1, ..., n-1; n is evaluated once

Conditions must be `bool`. `break` and `continue` work in all loops.

#### Loops over collections, constants

    const SEP = ", "
    const HOUR = 60 * 60          // untyped: works as int, u64, ...

    for x in xs { ... }           // elements of a slice
    for mut r in rows { r.n++ }   // each element in place: rows[i].n++
    for i, c in "text" { ... }    // index and byte of a string

Constants are computed by the compiler; overflow or division by zero in
them is a compile error.

#### Functions

<!-- gx:check -->

    fn add(a int, b int) int {
    	return a + b
    }

A function returns one value (a struct, if you need several, or an `!T` or
`?T`). Functions can be called before they are defined. A function with a return
type must end in a `return` (or in an `if`/`else` whose branches both
return, or in `for {}` without `break`). `main` takes no parameters and
returns nothing or `int` (the exit status).

#### defer

<!-- gx:given
import "lib/io.gx"
-->

    fn copy(src string, dst string) ! {
    	from := io.open(src)?
    	defer from.close() or {}   // runs however the function is left
    	to := io.create(dst)?
    	defer to.close() or {}     // runs before from.close(): newest first
    	to.write(io.read_all(from)?)?
    }

`defer` belongs to the block it is written in: inside a loop body it runs
at the end of every iteration. `return v` computes `v` first, then runs the
deferred code.

#### Strings

<!-- gx:wrap -->

    s := "hello, " + "world"
    n := s.len            // int
    c := s[0]             // u8; any integer type indexes
    last := s[s.len - 1]  // an empty s: s.len - 1 is -1, and the index panics
    t := s[7..]           // "world": a view, no copy
    u := s[..5]           // "hello"
    same := t == "world"  // byte comparison
    mut acc := ""
    acc += "x"

Out-of-range indexes and slices panic. Strings are immutable: build new
ones instead of changing old ones.

Interpolation formats integers, floats, bools and strings:

<!-- gx:given
n := 5
s := "x"
-->

    println("n=${n} ok=${n > 3} pi=${3.14159} name=${s}")

Floats print the shortest text that reads back as the same number (`0.1`,
`3`, `1e+20`). Write `\$` for a literal dollar sign.

`print(s)` and `println(s)` write to stdout; a number or a `bool` is
printed as `"${n}"` would be (`println(count)`).

Strings have methods; the usual ones:

<!-- gx:wrap -->

    s := "  key = value, other = x  "
    t := s.trim()                        // "key = value, other = x": a view, no copy
    if t.contains("=") && t.starts_with("key") {
        pairs := t.split(",")            // ["key = value", " other = x"]: views
        for p in pairs {
            kv := p.split("=")
            println("${kv[0].trim()} -> ${kv[1].trim()}")
        }
    }
    path := "a/b/c".replace("/", ".")    // "a.b.c": a new string
    dot := path.index(".") or { -1 }     // ?int: where it is, or none
    println("${path} ${dot}")             // a.b.c 1
    parts := path.split(".")
    println(parts.join("-"))              // a-b-c

#### Format specifiers

<!-- gx:given
n := 42
f := 3.14159
name := "Ada"
-->

    println("${n:5}|${n:-5}|${n:05}")      //    42|42   |00042
    println("${n:x} ${n:X} ${n:o} ${n:b}")  // 2a 2A 52 101010
    println("${f:.2} ${f:8.3} ${f:e}")      // 3.14    3.142 3.141590e+00
    println("[${name:-10}]")               // [Ada       ]

The spec after `:` is `[-][0][width][.prec][verb]`: `-` left-aligns,
`0` pads numbers with zeros, `.prec` is decimals for floats, and verbs are
`d x X o b` for integers, `f e` for floats. Widths count characters, not
bytes. A mismatch, such as `${n:.2}` on an integer, is a compile error.

When the format is only known at run time (a user's `-f` option, a
column layout read from a file), `lib/fmt` applies C's printf conversions
one value at a time:

    sp := fmt.spec(user_spec)?             // "%-8.3f", "%#x", "%+06d", ...
    println(fmt.float(price, sp))
    fmt.write_signed(io.stdout(), n, fmt.spec("%5d")?)?   // to any io.Writer

`fmt.signed`, `fmt.unsigned`, `fmt.float` and `fmt.str` give exactly what
C's printf gives in the C locale (widths count bytes there). A format with
several conversions is split by the caller, a `Spec` each, as
coreutils' printf does; a `Spec`'s fields can also be set directly.
`lib/strings` has the small helpers: `pad_left`/`pad_right` (characters)
and their `_bytes` forms, `ascii_upper`/`ascii_lower`, `hex_value`, `hex`,
and `strings.Builder`, which collects what is written to it:

<!-- gx:given !
import "lib/strings.gx"
import "lib/io.gx"
fn report(w io.Writer) ! { }
-->

    mut b := strings.builder()
    report(&b)?                            // fn report(w io.Writer) !
    text := b.str()

#### Errors: results and options

A function can return `!T` (a value or an error message) or `?T` (a value
or nothing):

<!-- gx:check -->

    fn parse_uint(s string) !int {
    	if s.len == 0 {
    		return error("empty")
    	}
    	mut n := 0
    	for i in 0..s.len {
    		c := s[i]
    		if c < '0' || c > '9' {
    			return error("bad digit in '${s}'")
    		}
    		n = n * 10 + int(c - '0')
    	}
    	return n
    }

    fn find(s string, ch u8) ?int {
    	for i in 0..s.len {
    		if s[i] == ch {
    			return i
    		}
    	}
    	return none
    }

A bare `!` means "may fail, returns nothing"; such a function succeeds by
reaching its end.

Every call to such a function must be handled. There are two ways:

<!-- gx:given !
fn parse_uint(s string) !u64 { return 0 }
text := "12"
-->

    n := parse_uint(text) or { 0 }               // fallback value
    m := parse_uint(text) or {
    	println("bad input: " + err.msg)           // err: the Error; .msg its message
    	return
    }
    k := parse_uint(text)?                       // pass the failure to my caller

`err` is an `Error`: `err.msg` is the message, `err.kind` says what went
wrong (an `ErrorKind`: `NotFound`, `Exists`, `Denied`, `Invalid`,
`TooLarge`, ...) and `err.code` is a number to go with it (the errno of a
system error). Make one with `error(msg)`, `error(kind, msg)` or
`error(kind, code, msg)`; to add context and keep what kind it is:
`return error(err.kind, err.code, "${path}: ${err.msg}")`. Returned from a
`!T` function, `error(...)` fails; anywhere else it is just an `Error`
value, so a helper can build the ones you make often, and `error(e)` fails
with one:

    fn invalid(s string) Error {
    	return error(ErrorKind.Invalid, "invalid date '${s}'")
    }
    ...
    	return error(invalid(s))

`err` exists only in a block that uses it, so an `or` inside another just
works (`f.close() or {}` in an error path). When both blocks need their
error, name one: `g() or e { println("${err.msg}, then ${e.msg}") }`.

A choice between two such calls is handled the same way:
`(if follow { os.stat(p) } else { os.lstat(p) }) or { ... }`, or
`return if f { a() } else { b() }`. A result can't be stored in a variable
or passed on in other ways: it is handled where it is made.

The block after `or` either ends with a value of the success type or
leaves (`return`, `break`, `continue`, `panic(...)`). Used as a statement,
`f() or { ... }` just runs the block on failure. `?` needs the enclosing
function to return the same kind (`!` for `!`, `?` for `?`).

`panic(msg)` stops the program with `file:line: panic: msg` and exit
status 2. Use it for "cannot happen" situations, not for expected errors.
A panic ends the whole program, whichever task or thread it is in, and
can't be caught: defers don't run. Out-of-range indexes and the other
run-time checks are panics, and so is a stack overflow (`panic: stack
overflow in main`, no line). A panic in a task adds a line naming where the
task was spawned. A server that must outlive a bug runs as several
processes under a supervisor: `proc.supervise` (`lib/proc.gx`, below) or
whatever the system has (runit, s6, OpenRC's `supervise-daemon`, systemd).

#### Structs

<!-- gx:auto -->

    struct Point {
    	x int
    	y int
    }

    p := Point{x: 1, y: 2}          // every field, exactly once
    mut q := p                      // a copy
    q.x = 10                        // p.x is still 1
    r := &q
    r.y = 20                        // through a pointer: q.y is now 20

Structs are values: assignment and argument passing copy them. A field of
a pointer is accessed with the same `.` (one level of automatic
dereference). Writing a field needs the root binding to be `mut`, unless
the path goes through a pointer.

Inside an `if` or `for` header, parenthesize a literal:
`if (Point{x: 1, y: 1}).x == p.x { ... }`.


### Data


#### Slices and lists

    mut xs := [1, 2, 3]
    xs[0] = 10
    tail := xs[1..]          // a view: shares the elements, no copy
    empty := []string{}
    for i in 0..xs.len { ... }

    mut names := list[string]{}
    names.push("ann")        // a list grows
    names.push("bob")
    last := names.pop() or { "" }
    second := names.get(1) or { "" } // none past the end, where names[1] panics
    all := names.take()      // its elements as a slice; names is empty again

A slice is a view of elements: copying it shares them, and it doesn't
grow. What grows is a list, `list[T]`, a reference like a map: copies
share it, its elements and its growth, so a push through one is seen
through all. A list is given wherever a slice is wanted (as a view of
it), and `list(xs)` makes a list of a slice's elements. While a view of
a list is still used, the list doesn't change length: the compiler says
where, and `take()` or `clone()` gives elements of their own.
Out-of-range indexes panic.

<!-- gx:wrap -->

    mut names := list[string]{}
    names.push("bob")
    names.insert(0, "ann")      // at an index; the rest move up
    mine := names.clone()       // a copy with elements of its own
    names.clear()               // empty, still the same list
    println("${mine.len} ${names.len}")   // 2 0

#### Methods

<!-- gx:auto -->

    struct Counter {
    	n int
    }

    fn (c Counter) report() string { return "${c.n} events" }  // gets a copy
    fn (mut c &Counter) add(k int) {                          // can change it
    	c.n += k
    }

    mut c := Counter{n: 0}
    c.add(2)                   // passes &c: c must be mut
    println(c.report())

A method's receiver comes before its name. With a `&T` receiver, calling
it on a value takes the value's address, so the value must be `mut` (or
reached through a pointer); with a `T` receiver, calling it through a
pointer copies the struct. Methods live with their struct: `area` can be
a method of several structs and a plain function at the same time.

#### Comparing structs

`==` and `!=` work on structs field by field, as long as every field can
be compared (numbers, bools, strings, pointers, nested such structs).
Structs with slice fields can't be compared.

#### Optional values

    struct Token {
    	text string
    	value ?i64                 // may be absent
    }

    t := Token{text: w, value: w.parse_int() or { none }}
    n := t.value or { 0 }
    if t.value == none { ... }

`?T` works anywhere a type does. A plain value or `none` turns into a
`?T` where one is expected; get the value out with `or { }` or `?`, or
branch on it:

<!-- gx:given
struct Token {
	text string
	value ?i64
}
t := Token{text: "w", value: none}
-->

    if v := t.value {
    	println("a number: ${v}")      // v is an i64 here, and only here
    } else {
    	println("a word: ${t.text}")
    }

#### Maps

<!-- gx:given
text := "a b a"
-->

    mut counts := map[string]int{}
    for w in text.fields() {
    	counts[w] = (counts.get(w) or { 0 }) + 1
    }
    for w, n in counts {                  // insertion order
    	println("${w:-10} ${n:3}")
    }
    if counts.has("the") { counts.remove("the") }
    words := counts.keys()                // a []string, in insertion order

`m[k]` panics on a missing key; `m.get(k)` gives an option. Maps are
shared references like Go's: passing one to a function lets it insert.

A map owns what it stores: `m[k] = v` copies v's strings and slices in, so
you can store values made inside a `pool { }` without `lift()`. How reading
copies, and the loop that keeps state in a map across pools, are in Level 2
([Maps own their entries](#maps-own-their-entries)).

Numbers, bools and pointers in a value can be changed in place
(`m[k].hits++`, `m[k].total += n`); a string or slice field can't: copy the
value out, change it, and store it back.

#### Enums and match

<!-- gx:auto -->

    enum Shape {
    	Circle { r f64 }
    	Rect { w f64; h f64 }
    	Empty
    }

    fn area(s Shape) f64 {
    	match s {
    		Circle(c) { return 3.14159 * c.r * c.r }  // c holds the fields
    		Rect(r) { return r.w * r.h }
    		Empty { return 0.0 }
    	}
    }

    shapes := [Shape.Circle{r: 1.0}, Shape.Rect{w: 2.0, h: 3.0}, Shape.Empty]

A match on an enum must handle every variant (or end with `else { }`), so
adding a variant makes the compiler point at every place that needs it.
`match` also replaces long if/else chains on integers, strings and bools:

<!-- gx:given
cmd := "get"
path := "/"
fn serve(p string) { }
fn store(p string) { }
-->

    match cmd {
    	"get", "head" { serve(path) }
    	"put" { store(path) }
    	else { eprintln("unknown command ${cmd}") }
    }

Where a value is wanted, `match` is an expression, as `if` is: each arm
one expression, all of one type. An arm may leave instead
(`Nil { return error("empty") }`, `break`, `continue`): it gives no value.

<!-- gx:given
enum Shape {
	Circle { r f64 }
	Rect { w f64; h f64 }
	Empty
}
-->

    fn area(s Shape) f64 {
    	return match s {
    		Circle(c) { 3.14159 * c.r * c.r }
    		Rect(r) { r.w * r.h }
    		Empty { 0.0 }
    	}
    }

Enums without fields are plain C-style enums (`enum Color { Red; Green }`,
`Color.Red`, `c == Color.Red`). For recursive data, put pointers in the
payload and allocate the variants: `&Expr.Num{v: 1.0}`.

#### Function values and sorting

<!-- gx:given
struct Person {
	name string
	age int
}
fn load() []Person { return []Person{} }
fn inc(x int) int { return x + 1 }
fn square(x int) int { return x * x }
-->

    fn by_age(a Person, b Person) bool { return a.age < b.age }

    mut people := load()
    people.sort(by_age)            // stable
    mut names := ["cy", "al"]
    names.sort()                   // numbers and strings sort without a function

    struct Op {
    	name string
    	run fn(int) int            // a field of function type
    }
    ops := [Op{name: "inc", run: inc}, Op{name: "sq", run: square}]
    println("${ops[1].run(7)}")

Functions are values of type `fn(params) result`, so you can store them,
pass them and return them.

#### Binding a function to what it needs

A comparison that depends on options, a handler that needs the server's
state: `bind(f, x)` fixes f's first parameter to x and gives a function of
the rest. There is no capturing closure; what the value holds is written
at the call.

<!-- gx:given
import "lib/collections.gx"
struct Person {
	name string
	age int
}
mut people := []Person{}
mut opts := Opts{desc: false}
words := ["a"]
-->

    struct Opts { desc bool }

    fn by_age_in(o &Opts, a Person, b Person) bool {
    	return if o.desc { a.age > b.age } else { a.age < b.age }
    }

    people.sort(bind(by_age_in, &opts))      // a fn(Person, Person) bool
    fn longer(min int, s string) bool { return s.len > min }
    long := collections.filter(words, bind(longer, 3))

A pointer (`&opts`) is held as it is, so the function sees later changes;
any other value (the 3) is copied when bind runs. Write functions with
their context first, as a method has its receiver; several values go in a
struct.

A function used once can be written where it is used, as a literal:

<!-- gx:given
struct Person {
	name string
	age int
}
struct Opts {
	desc bool
}
mut people := []Person{}
mut opts := Opts{desc: false}
-->

    people.sort(fn(a Person, b Person) bool { return a.name < b.name })
    people.sort(bind(fn(o &Opts, a Person, b Person) bool {
    	return if o.desc { a.age > b.age } else { a.age < b.age }
    }, &opts))

A literal captures nothing either: the variables around it aren't visible
inside, so what it needs comes in through bind, as for any function.

A method without a call is bound to its receiver the same way: `c.add`,
for `fn (c &Counter) add(k int) int`, is a `fn(int) int` that adds to `c`
(a `T` method binds a copy instead).

<!-- gx:given
struct Counter {
	n int
}
fn (mut c &Counter) add(k int) int {
	c.n += k
	return c.n
}
-->

    mut c := Counter{n: 0}
    inc := c.add
    inc(1)
    inc(2)                                   // c.n is 3

What a bound value holds follows the memory rules, as a pointer in a
struct does: bound to a local variable, it may be passed down but not
stored or returned; bound to memory of a pool, it stays in the pool.

#### Generics

<!-- gx:auto -->

    fn max[T: ordered](a T, b T) T {
    	return if a > b { a } else { b }
    }

    struct Stack[T] {
    	items list[T]
    }

    fn (mut s &Stack[T]) push(keep x T) {
    	s.items.push(x)
    }

    n := max(3, 7)                      // T is int: the arguments decide
    w := max("pear", "fig")
    mut s := &Stack[string]{items: list[string]{}}
    s.push("a")

When no argument decides a type parameter, give it: `make[int]()`,
`collections.max[i64](a, b)`. With its type arguments, a generic function
is also a value: `apply(rows, first[int])`.

A type parameter can be constrained: `comparable` (==), `ordered` (<),
`number` (arithmetic), `key` (a map key). Without one, a T can only be
stored, copied and passed on; for anything else, take a function:
`fn sort_by[T](xs []T, less fn(T, T) bool)`. A generic body is checked
once, so mistakes show up without calling it.

`lib/collections.gx` has the usual helpers (`min`, `max`, `contains`,
`index_of`, `reverse`, `dedup`, `filter`, `map_to`, `fold`, ...), a `Set`
and a `Heap`; a predicate that needs more than the element is bound to it
(`collections.filter(words, bind(longer, 3))`).

#### Interfaces

An interface names methods; any type that has them fits, with nothing to
declare:

<!-- gx:given !
import "lib/io.gx"
-->

    interface Sink {
    	fn (mut) write(s string) !
    }

    struct Counter {
    	n int
    }

    fn (mut c &Counter) write(s string) ! {
    	c.n += s.len
    }

    fn greet(w Sink, who string) ! {
    	w.write("hello, ${who}\n")?
    }

    mut c := Counter{n: 0}
    greet(&c, "ann")?        // a &Counter becomes a Sink: write changes it
    greet(io.stdout(), "bob")?  // an io.File itself: File's write takes a File

Two kinds of types become interfaces. Small values whose methods take the
value, as handles do (`io.File`, `net.Conn`: a number or two), are copied
into the interface value, with nothing allocated. Types whose methods take
a pointer, because they change what they point to, become interfaces as
that pointer: `&x` (with `mut x`) for a call, and for a value stored for
later (in a field, a slice), allocated memory, as any stored pointer must
be:

<!-- gx:given ! more
line := "x"
-->

    mut sinks := [Sink(io.stdout()), Sink(&Counter{n: 0})]   // any types that fit, mixed
    for mut s in sinks {
    	s.write(line)?
    }

A missing method is named in the error (`&Half doesn't fit Sink: it has no
method flush`), as is a method of another type. `?Sink` is a sink or
none. There is no `==` on interface values and no switch on what is
inside: when the kinds are a fixed set, an enum says so.

The same interface constrains a generic function, which is then compiled
for each type, with direct calls:

<!-- gx:more -->

    fn fill[W: Sink](w &W, lines []string) ! {
    	for l in lines {
    		w.write(l)?
    	}
    }

Choose the value (`w Sink`) by default: one copy of the code, any mix of
types, chosen at run time. Choose the constraint where it is hot (a call
through a value costs about a fifth more on a comparator, nothing next to
a write), or where the compiler rejects a call through a value inside a
pool because some other type's method keeps what it is given: it checks a
call through a `Sink` parameter against every type that became a `Sink`,
a call through a local made from one type (`w := Sink(&c)`) against that
type, and a constrained function against its own type only.

#### Changing what you are given, read-only data

A parameter declared `mut` can be changed, and a slice's elements written
through it (the caller shares them):

<!-- gx:check -->

    fn reverse(mut xs []int) {
    	mut i := 0
    	mut j := xs.len - 1
    	for i < j {
    		t := xs[i]
    		xs[i] = xs[j]
    		xs[j] = t
    		i++
    		j--
    	}
    }

A parameter (or binding) without `mut` is read-only: what it reaches can
be read, sliced and iterated, but not written, pushed or handed to C to
fill. That is the default, so a function that only reads says nothing.
Constant tables are static read-only data, built once by the compiler:

<!-- gx:check -->

    const DAYS = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"]
    const ROUND = [u32(0x428a2f98), 0x71374491, 0xb5c0fbcf]

    fn day(i int) string {
    	return DAYS[i % 7]
    }

`s.bytes()` gives a string's own bytes, read-only, without copying
(lib/hash reads strings this way); `xs.clone()` copies any slice into a
writable one. Any integer type indexes a slice or string (`table[b]` with
`b` a `u8`), and a negative index panics like one past the end.
`print`, `println`, `eprint` and `eprintln` take a `[]u8` as well as a string.

A pointer works the same way: a function that only looks at a big struct
takes `&T` without `mut`, and `&x` of an immutable `x` can be given to it;
a method that only reads takes its receiver without `mut`:

<!-- gx:given
struct Config {
	name string
	port int
	tags []string
}
-->

    fn (c &Config) show() string {
    	return "${c.name}:${c.port}"
    }

    fn total(c &Config) int {
    	mut n := c.port
    	for t in c.tags { // read-only too: read through c
    		n += t.len
    	}
    	return n
    }

    cfg := Config{name: "a", port: 1, tags: []string{"x"}}
    println("${cfg.show()} ${total(&cfg)}")

It is deep: what is read through a read-only value is read-only as well
(a slice field, a pointer field), so a read-only `&Expr` can be walked
with `match *e` without anything in the tree changing. What would give a
writable copy (a map, a struct holding a slice) is read in place,
`c.m[k]`, `c.inner.xs[0]`, or bound in place by `x := c.inner`. The same
goes for the elements of a read-only `[]T`, of any type. Through a
read-only value, only methods that don't mark their receiver `mut` are
called.

#### Decimals

For money and quantities, `decimal` is exact where floats aren't:

<!-- gx:given
lines := []Line{}
-->

    struct Line {
        item string
        qty int
        price decimal
    }

    const VAT decimal = 0.19

    mut net := decimal(0)
    for l in lines {
        net += decimal(l.qty) * l.price
    }
    tax := (net * VAT).round(2)
    println("${net} + ${tax} = ${net + tax}")   // 11.80 + 2.24 = 14.04

    println("${decimal(0.1) + 0.2 == 0.3}")      // true (with f64: false)

Literals are taken as written, never through a binary float, and keep
their places: `decimal(12.50)` prints `12.50`. Adding and multiplying are
exact; dividing gives 28 significant digits, or as many places as you say:

    share := total.div(3, 2)     // two places, rounded half-up
    third := total / 3           // 28 digits, then round when you print it
    println("${third:.2}")

Decimals don't mix with ints or floats without a conversion
(`decimal(n)`, `f64(d)`), they never wrap (a result too large panics), and
`s.parse_decimal()` reads one from text (`json.dec` from JSON, exactly).


### Built-in library


#### Built-ins

No import needed: `print`, `println`, `eprint`, `eprintln` (stderr), `panic`,
`assert` and `assert_eq` ([Testing](#testing)) and `exit`. The command line,
files and stdin are in the libraries, `lib/os.gx` and `lib/io.gx`:

<!-- gx:auto -->

    import "lib/io.gx"
    import "lib/os.gx"

    fn main() {
    	args := os.args()                // the command line, program name first
    	if args.len < 2 {
    		eprintln("usage: ${args[0]} FILE")
    		exit(2)
    	}
    	text := io.read_file(args[1]) or {    // a whole file
    		eprintln(err.msg)                 // cannot open x: No such file or directory
    		exit(1)
    	}
    	println("${text.len} bytes")
    	line := io.read_line() or { "" }      // one line of stdin; none at the end
    	println("first line of stdin: ${line}")
    }

Strings have methods: `trim`, `fields`, `split`, `index`, `contains`, `starts_with`,
`replace`, `parse_int` and the rest. Each, with its type and what it does on
failure: [SPEC.md](SPEC.md) section 10.

The pieces returned by `trim`, `split` and `fields` are views into the
original string, not copies.

#### Output buffering

stdout is line-buffered: whatever a program prints reaches the terminal,
the file or the pipe line by line, even when a supervisor or another
program reads it. For a prompt without a newline, call `flush()`:

<!-- gx:auto -->

    import "lib/io.gx"

    print("name? ")
    flush() or {}
    name := io.read_line() or { "" }

`eprint` and `eprintln` write to stderr, which is unbuffered, and flush
stdout first, so a prompt sent to stderr needs no `flush()` and stays in
order with the output before it:

<!-- gx:wrap -->

    println("first")
    eprint("working... ")
    eprintln("done")

A program writing a lot of output (a million lines and more) can ask for
C's full buffering, or none at all, once, at the top of its main file:

<!-- gx:check -->

    #stdout full      // or: #stdout line (the default), #stdout none

(Building the output in a `[]u8` and printing it once is faster still.)

A failed write to stdout (a full disk, a closed pipe) is reported at exit with
status 1; a program that must know sooner calls `flush()?`, and `flush() or {}`
just pushes the output out (SPEC section 10).

#### Settings in the main file

A few lines at the top of the main file set something for the whole program,
each at most once (`#stdout` is above):

<!-- gx:check -->

    #taskstack 1M      // every task's stack: 256K by default; for deep recursion
    #maphash fast      // never switch to SipHash; adaptive (the default) does when attacked
    #signals default   // leave SIGINT and SIGTERM alone instead of cancelling taskgroups

By default a map hashes with a fast keyed hash and switches itself to SipHash
if keys are chosen to collide; `#maphash sip` is SipHash from the start, and
`#maphash fast` never switches (for programs whose keys don't come from
strangers). See
[Failure and cancellation](#failure-and-cancellation) for `#signals`.

#### Bytes and builders

<!-- gx:given
headers := map[string]string{}
body_bytes := []u8{}
-->

    mut b := list[u8]{}
    for k, v in headers {
    	b.extend("${k}: ${v}\r\n")         // a []u8 takes strings too
    }
    b.extend(body_bytes)                 // or another []u8
    text := string(b)                    // a copy

    usage := `usage: tool [-v] FILE
    	-v  say more`                    // a raw string: lines, tabs, quotes as written

Bytes that C owns, and a file mapped whole:

<!-- gx:skip -->

    chunk := string(data, n)             // n bytes from C, no NUL needed
    view := cview(data, n)               // the same bytes, not copied: C keeps them alive

    import "lib/mmap.gx"
    text := mmap.file("big.csv")?        // a whole file, mapped, not read


### Modules and libraries


#### Modules

<!-- gx:skip -->

    // main.gx
    import "geom/shapes.gx"        // binds `shapes`
    import u "geom/util.gx"        // binds `u`

    fn main() {
    	s := shapes.Shape.Circle{r: 1.0}
    	println("${s.area():.2} ${u.sq(3.0)} ${u.PI}")
    }

    // geom/shapes.gx
    import "util.gx"               // relative to geom/
    pub enum Shape { Circle { r f64 }; Dot }
    pub fn (s Shape) area() f64 {
    	match s {
    		Circle(c) { return util.PI * util.sq(c.r) }
    		Dot { return 0.0 }
    	}
    }

Every file is a module with its own names, so two modules can both have a
`Node` or a `helper`. Use another module's names through the name its
import binds; methods work on values directly (`s.area()`). A module
shares only what it declares `pub` (`pub fn`, `pub struct`, `pub enum`,
`pub const`, and `pub fn (s Shape) area()` for a method); the rest is its
own, free to change. A struct's fields go with it. Compile the
main file as usual (`gx main.gx`); errors and panics name the file
they come from, and the checker reports every error it finds (up to 20).

An import path is relative to the importing file, else looked up in G's own
directory (so `import "lib/io.gx"` finds the library from any program), else
in the directories of `GX_PATH`, for modules of your own that live elsewhere
(the order in full: [SPEC.md](SPEC.md) section 2).

#### The libraries

Beyond the built-ins, `lib/` has modules written in G (C helpers inside some
of them), imported by path: files and the OS (`lib/io.gx`, `lib/os.gx`), text
(`lib/strings.gx`, `lib/fmt.gx`, `lib/regex.gx`, `lib/csv.gx`,
`lib/json.gx`), servers (`lib/net.gx`, `lib/http.gx`) and more. Every module,
its functions and whether it is stable: [SPEC.md](SPEC.md) section 13.

Errors from `io` and `os` are the system's: the message ("No such file or
directory"), the errno in `err.code`, and what it means in `err.kind`:

<!-- gx:check -->

    import "lib/os.gx"

    fn ensure_dir(path string) ! {
    	os.mkdir(path, 0o755) or {
    		if err.kind == ErrorKind.Exists {
    			return
    		}
    		return error(err.kind, err.code, "${path}: ${err.msg}")
    	}
    }

Every module's functions are in [SPEC.md](SPEC.md) section 13 (the built-ins: section 10).


### Tools


#### Debugging

- Compiler errors point at `file:line:col`; up to 20 are reported. An
  error about a pool and a function call has `note:` lines after it,
  pointing at where that function stores the value. A few things are
  warnings (`int` in C declarations, a loop that grows an arena never
  freed): reported, but the program compiles.
- The generated C carries `#line` directives, so C compiler messages and
  gdb refer to your `.gx` file.
- A running program reads `GX_ABORT=1` (a panic dumps core, or stops in
  gdb), `GX_SCHED_SEED=n` (tasks in a random but repeatable order, to flush
  out a result that depends on the usual one) and `GX_HASH_SEED=n` (maps hash
  the same on every run, for measuring). All of them:
  [gx.1](gx.1), ENVIRONMENT.
- `gx run -san prog.gx` (and `gx -san`, `gx test -san`) builds with
  AddressSanitizer and UBSan, for C blocks and C libraries: a C overrun
  from one buffer into the next, even inside one arena chunk, stops the
  program with a report. Needs gcc (with libasan) or clang, not tcc.

#### Testing

Tests sit in the file they test, next to the code, and see everything in
it, private functions included:

    fn parse_size(s string) !int { ... }

    test "sizes with suffixes" {
    	assert_eq(parse_size("2K")?, 2048)
    	assert_eq(parse_size("10")?, 10)
    	parse_size("1Q") or { return }        // an error is what we want
    	assert(false, "1Q was accepted")
    }

    $ gx test                     # every test under the current directory
    $ gx test lib/flag.gx         # one file's
    $ gx test -v -r sizes .       # those named *sizes*, showing their output
    $ gx test -t 5 .              # a test that runs over 5 s fails (default 60)
    $ gx test -san .              # under AddressSanitizer and UBSan
    ok    lib/flag.gx (4 tests)
    FAIL  size.gx: sizes with suffixes
          size.gx:4: panic: assert_eq: got 2000, want 2048
    gx test: 4 passed, 1 failed

A test body is a function returning `!`: `?` and `return error(...)` fail
it, with the message. `assert(ok)` and `assert(ok, msg)` panic unless `ok`
(the message is only made when it fails); `assert_eq(got, want)` panics
showing both values. Each test runs in a process of its own, so a panic,
an index out of range or a crash fails that test and the others still run.
Tests are type-checked in every build, so they can't fall behind the code,
but only `gx test` compiles them into a program. `lib/flag.gx` and
`lib/collections.gx` have tests to copy from.

#### Formatting

    $ gxc -f prog.gx            # print it formatted
    $ tools/gx fmt prog.gx lib/*.gx # rewrite in place
    $ tools/gx fmt -l *.gx          # which files need it (exit 1 if any)

There are no options: one layout for all G source. The formatter only
re-indents and re-spaces; it never moves code between lines, so you decide
where lines break.

#### Style findings

    $ tools/gx vet prog.gx lib   # files, and the .gx files under directories

`gx vet` (`gxc -v`) reads the parsed program and prints, one per line, the
shapes of code that the language has since gained a better way to say
(`FILE:LINE:COL: vet RULE: advice`); it exits 1 if it found any. It is not
the type checker's warnings, and not a formatter: it finds nothing it can't
rewrite for you in a sentence. The rules:

- `value-if`, `value-match`: every branch of an `if`, every arm of a `match`
  only assigns the same place (`x = if c { a } else { b }`, `x = match ...`),
  or only returns (`return match ...`).
- `chain`: three or more `if` / `else if` comparing one value with `==`
  against constants: a `match`.
- `bind`: `if x != none { ... x or { 0 } ... }`: `if v := x { ... v ... }`
  gives the value, narrowed.
- `guard`: `if x == none { return }` and later `x or { }`: `v := x or {
  return }` says it once.
- `get`: `if m.has(k) { ... m[k] ... }`: `if v := m.get(k) { ... v ... }`
  looks once.

A finding is advice; where the old shape is better, leave it. The tree's own
count per rule is held in `tests/vet.floor` (`make test`), so code written in
an old shape after the new one landed shows up.

#### Editor support

`tools/gx lsp` is a language server: point your editor's LSP client at it
(it speaks LSP on stdin/stdout) for errors as you type, formatting, hover
types, go to definition and an outline. Hovering over a function also
shows what it does with its parameters as far as pools are concerned
(`// stores s into b`, `// keeps the pointer p`). It marks the names that
can be written through (semantic tokens, modifier `mutable`): the `mut`
ones and a second name of something writable (`ys := xs` of a `mut xs`);
`editors/vscode` is a VS Code extension that starts it and underlines them. Under the hood it uses two gxc modes you can
use directly: `gxc -i FILE` (an index of names and types, JSON) and
`gxc -n NAME -c FILE` (check FILE as if it were NAME).

### Try it

Read `coreutils/seq.gx` and `coreutils/head.gx`, then write your own
`tail -n 1`: print the last line of standard input. Then read
`coreutils/tail.gx` to see what a real one has to handle.

## Level 2: Own your memory

This level is how to work with G's memory rule and how to keep long-lived
data. The model itself (arenas, the one rule, owners) is explained in
[CONCEPTS.md](CONCEPTS.md) sections 3 to 5, and stated in
[SPEC.md](SPEC.md) section 9; read those first if "arena" is new. If you
read one thing here, read [Pools](#pools), and its advice to put the pool
around a call.

### Memory

Outside any pool, what a program allocates stays until it ends. That is
simple and safe, and suits command-line tools. A loop that keeps building
strings grows memory until the program ends: make it `for pool { }`,
and keep state that changes from one iteration to the next in a cell or a
map (both below). Printing needs no pool: `println("${i}: ${name}")`
formats the line in memory that the next print reuses.

To check that a long run stays bounded, `GX_MAX_MEMORY=64M ./prog` panics,
naming the line, past that much, and `gx run -m prog.gx` says at exit how much
the arenas and owners held at most: run it on an input ten times larger, and a
peak that stays put is memory that stays flat ([gx.1](gx.1), ENVIRONMENT).

What allocates and what doesn't is the table in SPEC 9.6. To see it for a
program:

    struct Item {
    	name string
    	count int
    }

    fn label(i int) string {
    	return "item ${i}"
    }

    fn total(m map[string]Item) int {
    	mut t := 0
    	for _, v in m {
    		t += v.count + v.name.len
    	}
    	return t
    }

    fn main() {
    	mut m := map[string]Item{}
    	for i in 0..3 {
    		m[label(i)] = Item{name: label(i), count: i}
    	}
    	println("${total(m)}")
    }

    $ gx allocs prog.gx
    prog.gx:6: label: allocates in its caller's arena
    prog.gx:7:9:	an interpolation
    prog.gx:10: total: allocates nothing in its caller's arena
    prog.gx:18: main: allocates in the program's arena
    prog.gx:19:11:	a map literal
    prog.gx:21:28:	label(), in a loop
    prog.gx:21:5:	label(), in a loop

The editor's hover on a function says the same in one line. To make it a
promise the compiler keeps, write `noalloc` before `fn`:

<!-- gx:auto -->

    noalloc fn total(xs []int) int {
        mut sum := 0
        for x in xs {
            sum += x
        }
        return sum
    }

    println("${total([1, 2, 3])}")

A `noalloc` function may allocate only in pools of its own, so it can be
called in any loop without growing anything. A change that makes it allocate
in its caller's arena (an interpolation, a list that is returned) is a
compile error that names the line and what allocates. It is the sibling of
`nowait` (Level 3): both are words before `fn`, checked promises, and they
combine, `pub noalloc nowait fn f`. `noalloc` needs a function with a body
and has no function-type or interface form.

#### Pools

<!-- gx:given
import "lib/io.gx"
fn process(s string) { }
-->

    for pool {                         // everything allocated in the body...
    	line := io.read_line() or { break }
    	process(line)
    }                              // ...is freed at its end, every iteration

`for pool { }` makes each iteration's body a pool, which keeps a long-running
loop's memory flat; `for line in lines pool { }` is the same with a header
(the header runs outside the pool), and both mean `for ... { pool { ... } }`.
A `pool { }` also stands alone, around any block. To
take a value out of a pool, `lift` it: `result = lift(s)`. Returning from inside a pool copies
the returned value out automatically.

**Put the pool around a call.** The shape to reach for first is a pool
whose body is one call, as above: `pool { process(line) }`, `pool {
handle(req) }`. Inside `process` there is one arena, the pool's, so
everything it builds (a tree, a list of structs, a parser's state) may
point at everything else it builds and no rule about pools applies; only
what the call is given from outside is older. Code written straight into
the pool's block sits between two arenas, and that is where the compiler
asks questions (E2037: is what this struct holds older than the pool?).
When it does, moving the block's body into a function is usually the
whole fix.

The compiler checks that nothing made inside a pool is stored where it
would outlive it: `outer = s` inside a pool is an error ("'outer' outlives
this pool, but the value was made inside it; store lift(...) instead, a copy
in the arena under the pool, kept until that is freed"). Collecting results
works with `results.push(lift(x))`.

The same holds through functions, by what their signatures say (the
marks, below): `add(b, s)`, where `fn add(mut b &Box, keep s string)`
pushes `s` onto `b.items`, is fine in a pool when `s` lives at least as
long as `b` (made outside the pool, a literal, or `lift(s)`), and an
error when `s` was made in it ("add may store s through b (keep), and 'b'
outlives this pool, ..."). A function that stores something it builds
itself into its caller's memory (`into`) can't be called from a pool
with outer memory at all; keep such state in a cell (below).

#### State across pools: cells

A loop that runs each iteration in a pool often has to remember something
from one iteration to the next: the previous line, the longest one so far.
`lift()` would copy it out of the pool, but every copy stays in the outer
arena, so memory grows with the input. A cell holds one value and frees the
old copy when you set a new one:

<!-- gx:given
import "lib/io.gx"
-->

    mut best := cell("")                   // a cell[string]
    for pool {
    	line := io.read_line() or { break }
    	if line.len > best[].len {
    		best[] = line                  // copied into the cell; the old copy freed
    	}
    }
    println(best[])

`cell(v)` or `cell[T](v)` makes one (`cell[?T](none)` to start empty);
`c[]` copies the value out into the current arena; `c[] = v` needs no
`lift()` (the cell is written, so its binding says `mut`, as a map's
does: `mut best := cell("")`): a cell is a reference, like a map (a map is
the same thing with many slots, `m[k]`; a cell's one slot needs no key,
`c[]`). Pointers stored in a cell follow the usual
pool rules. coreutils' `uniq`, `comm` and `cp` keep their state this way.

#### The marks: what a function does with what it is given

Every rule above is checked from signatures: a function says what it does
with what it is given, the compiler holds its body to that, and checks
each call against the signature alone. So every refusal is explained by
the function in hand and the signatures it calls, never by a body
several calls away.

An error about memory names one of four sentences, which is all there is to
learn; the rest of this section is how a function's signature says which of
them it needs:

1. Every value has a home (the arena it was made in).
2. Nothing points at a home that dies sooner.
3. Borrows don't outlive the call or scope that made them.
4. While you change something, nothing else touches it.

The fourth: no two arguments of a call may name overlapping parts of one
variable where the callee may change one, and a loop over a map, slice or
list read in place doesn't change it:

<!-- gx:skip -->

    compress(h, h.block)     // error: 'h' and 'h.block' overlap, and compress
                             // may change one (mut) while it uses the other
    compress(h.st, h.block)  // fine: two parts apart

    for k, v in m {
    	m.remove(k)          // error: 'm' may change here while the loop
    }                        // reads it in place: collect the changes,
                             // make them after the loop

Changing an element in place (`xs[i] = v`) in such a loop is fine.

#### The marks next to Go, Rust and JS

| G | Go | Rust | JS / TypeScript |
|---|---|---|---|
| unmarked: read-only, deep | nothing says: any pointer, slice or map argument may be written | `&T` | `Readonly<T>` / `readonly` (types only; `const` is the binding, not the object) |
| `mut p &T`, `mut l list[T]`, `mut xs []T` | nothing in the signature (a convention, or a comment) | `&mut T` | nothing |
| a value parameter (`k int`): free to change, the caller never sees; `mut k int` is an error | the same: an ordinary parameter, always a copy | `mut k: i32` is needed to change the copy (G needs no mark: the copy affects nobody) | the same: numbers are copied, objects are shared |
| `mut x := ...` (a local) | any local can be written | `let mut x` | `let` against `const` (but `const` still lets the object's fields change) |
| `keep` | escape analysis decides, invisibly, and moves the value to the heap | a lifetime parameter tying the argument to its container (`fn add<'a>(t: &mut Tree<'a>, n: &'a Node)`) | the garbage collector keeps whatever is still reachable; nothing to say |
| `into` | none: with a collector, who made a value does not matter | an arena's lifetime (`&'bump`), written by hand | none |
| `pool { }` and `lift(x)` | none (the collector) | a scope's lifetime, and a clone to move something out | none |

What carries over. From **Rust**: read-only by default and exclusivity
(sentence 4 is `&mut` without the aliasing, checked inside a function);
`mut` on a binding means the binding is writable, as `let mut` does. What
differs: G has no lifetime syntax, the signature's marks stand in for it,
and an error names the mark to add (`gx fix` writes it). From **Go**:
pointers, slices and maps are shared references, so a write through one
is the caller's write; what Go leaves unsaid in the signature, G
says, and a value that Go would move to the heap, G keeps in its arena
and checks you don't let it outlive it. From **JS**: objects are shared,
too, but where `const o = {}` is only a fixed name and the object stays
writable, a G name bound without `mut` is deeply read-only: the opposite
default.

#### The marks in detail

What you are given is read-only unless you mark it (a number or
string is copied, so it is yours to change), and
three marks say what a function does with a parameter:

- `mut`: it writes through it, and its caller sees the change (a push
  onto a `mut l list[T]` too). A pointer, list or other reference
  parameter isn't reassigned, which its caller wouldn't see: copy it into
  a local (`mut cur := n`). A number, string, enum or plain struct (no
  slice, list, map or pointer inside) is copied into the function, which
  may change its copy freely and needs no mark; `mut` on one is an error,
  since no caller sees the change. To change the caller's number, take a
  pointer, `mut k &int`, write `*k = *k * 2` and call `f(&x)` (or
  `f(&xs[i])`).
- `into`: a stronger `mut`: it also stores there data it makes itself.
- `keep`: it keeps it past the call (stores it, or its data through
  another parameter). It goes before `mut` or `into`. Storing into an
  owner (a map, slab, cell or channel) copies strings and slices in, so
  it keeps only the pointers in what is stored.
- In a pool's own block, a local made there that holds references can't be
  given where the callee may store through it with something younger (E2037),
  unless it was built from literals only and not shared (SPEC 9.10 has the
  rule). Put the pool around a call instead: `pool {
  handle(req) }`, and build and fill inside `handle`. A function's body
  is one arena, so nothing there is refused for this.

Returning needs no mark: a function gives back what you gave it, as you
gave it. `fn first(xs []&Node) &Node { return xs[0] }` gives a writable
node to a caller whose slice is writable and a read-only one otherwise,
and `first([&x])` may be read but not stored, as `&x` itself.

```
struct Node { n int; next ?&Node }
struct List { head ?&Node; names list[string] }

fn count(l &List) int {                    // reads only: no mark
	mut n := 0
	for name in l.names {
		n += name.len
	}
	return n
}

fn clear(mut l &List) {                    // writes through l
	l.names.clear()
}

fn note(into l &List, what string) {       // stores what it makes into l
	l.names.push("note: ${what}")
}

fn add(mut l &List, keep s string) {       // keeps s past the call
	l.names.push(s)
}

fn link(mut l &List, keep mut n &Node) {   // keeps n (a pointer that can be written through)
	l.head = n
}
```

**The marks together: a tree.** A function that builds a node and hangs it
on another needs all three, and the compiler asks for them one at a time. The
finished function:

<!-- gx:auto -->

    struct Node {
        label string
        kids list[&Node]
    }

    fn add_child(into parent &Node, keep label string) &Node {
        mut child := &Node{label: label, kids: list[&Node]{}}
        parent.kids.push(child)
        return child
    }

    fn count(n &Node) int {
        mut total := 1
        for k in n.kids {
            total += count(k)
        }
        return total
    }

    mut root := &Node{label: "r", kids: list[&Node]{}}
    mut a := add_child(root, "a")
    add_child(root, "b")
    add_child(a, "c")
    println("${count(root)}")

and why each word is there, in the order the errors come:

1. `mut child := &Node{...}`: a new value is read-only until it is bound
   `mut`, even a pointer you just made; pushing it onto a list writes it.
   The same goes for `mut root` and `mut a` in the caller, because `a` is
   handed to a function that writes through it.
2. `parent` is `into`, not `mut`: the function writes through it (`push`)
   and what it pushes, `child`, it made itself. `mut` is for writing what
   already exists; `into` adds what the function makes, which lives in the
   caller's current arena, so a caller inside a `pool` may not give it a
   `parent` made outside the pool.
3. `label` is `keep`: it is stored in the new node, so it must outlive the
   call. A string made in a pool must be `lift(name)`ed first when the node
   is older than the pool.

`count` needs nothing: it only reads. Which container to reach for first:
a list of nodes (above) when order matters and the nodes are pointers; a
`map` when you look things up by key, since a map copies the strings you put
in, so a `keep` string stored in one needs no `lift`. `gx fix` writes the
marks themselves: leave them off, compile, and it adds `into` and `keep`
where the errors ask.

A loop's element is read-only too, whatever it holds (a pointer, a
slice): `for mut r in rows` names each element in place, `rows[i]`, to
change it or write through it. Locals follow the same default: a new
value bound without `mut` (a call's result, a literal, `&T{...}`) is
read-only, and a name for part of
something (`x := p.f`, `x := xs[i]`, a loop's element) can do what the
thing it names allows. A receiver is marked like a parameter, `fn (mut l
&List) put(keep s string)`; a function type or an interface method
carries the marks too, `fn(mut &List, keep string)`, `fn (into)(string)`
for `bind` of a function whose first parameter is `into`, `interface Sink
{ fn (mut) put(keep s string) }`, and a function or method fits it only
if it does no more than the type says.

A local holding a function value takes the marks of every value given to
it in the function: after `mut f := bind(put, b)` and later `f = bind(mput,
b)` (put stores what it is given, mput what it makes, `into`), f is checked
as one that may do either, from its declaration on, so a call of f in a
pool before the assignment (in a loop) is checked against mput too. A
slice literal of function values, and an `if` or `match` giving one, take
their values' marks the same way.

Each mark is checked in the function itself. Without `into`, `note`
is refused where it pushes (here in a small note.gx holding `List`,
`note` and a `main` calling it):

    note.gx:6:2: error: note stores data it makes through 'l' here: that data
    lives in its caller's current arena, and what 'l' reaches may be older
    (sentence 2)
    note.gx:5:13: note: 'l' isn't into: declare it into l if note
    may store what it makes there; ...

and a caller is checked against the signature alone. With `into`, calling
`note` inside a pool with a list from outside it is refused at the call,
because the signature says what `note` does, without reading its body:

<!-- gx:skip -->

    note.gx:13:9: error: note stores data it makes through l (into), and 'l'
    is from outside the pool: that data, made in the pool, would outlive it
    (sentence 2; keep such state in a cell or map, or call it outside the pool,
    which keeps what the pool would have freed)

A `keep` parameter can't be given a local's address (`&x`, `&a[i]`), and
what it is given must live as long as the memory the callee may store it
in. A closure or interface value made from a parameter that isn't `keep`
can't be stored either: borrows don't outlive the call (returned, it is
as local as what it was made from).


gxc tells you which marks are missing, with the declaration as it
should read (`'l' isn't into`, and then: declare it `into l &List`), and
warns of one nothing needs (`mut isn't needed on 'x'`, `into isn't
needed on 'l': ... so mut is enough`, `keep isn't needed on 's'`).
`gx fix prog.gx` writes in what it asks for, round after round until it
asks for nothing (a mark one function needs can make its callers need
one too), and `gx fix -u` also drops what isn't needed:

    $ gx fix -u prog.gx
    gx fix: prog.gx:5: add-into l
    gx fix: prog.gx:8: add-into l
    gx fix: prog.gx:15: drop-mut l
    gx fix: 3 marks written (3 rounds)

It writes only marks, only in files under the current directory, and stops (exit 1)
on an error that isn't a missing mark. It doesn't edit a function type: where one
lacks a mark, the note says what to write. SPEC 9.10 has the rules in full.


### Pointers and owners

#### Maps own their entries

A map owns what it stores: `m[k] = v` copies v's strings and slices into
the map, so you can store values made inside a `pool { }` without
`lift()`, and overwriting or deleting an entry frees the old copy right
away. Reading copies what you take out, and only that, into the current
arena: `m[k]` and `get` copy the value's strings and slices, but
`m[k].count`, `m[k].name.len` and `m[k].tags[0].len` read the entry in
place and copy nothing, and `m[k].name` copies just the name. A loop
`for k, v in m` reads each entry in place the same way: `total += v.count
+ v.tags.len` allocates nothing however large the map is; `x := v.name`
copies the name; printing `"${k}: ${v.name}"` or comparing `k == "the"`
copies nothing. The body may overwrite or delete the entry it is on (k and
v keep showing it as it was). `o := m[k]` names the entry in the same way,
to the end of its block: `o.prev`, `o.next` and `o.owner == name` copy
nothing (`mut o := m[k]` is a copy you can change). A long-running program that keeps state in
maps therefore doesn't grow:

<!-- gx:given
struct Req {
	key string
	body string
}
fn next_request() Req { return Req{key: "k", body: "b"} }
-->

    mut store := map[string]string{}
    for pool {
    	req := next_request()
    	store[req.key] = req.body      // copied in; the old value is freed
    }

Pointers and maps inside a value are not copied: they still refer to
what they did, and the pool rules apply to them.

#### Allocating structs

<!-- gx:auto -->

    struct Node {
    	key int
    	next ?&Node
    }

    mut top := ?&Node(none)
    for i in 0..5 {
    	top = &Node{key: i, next: top}    // a new Node in the arena
    }

`&T{...}` allocates a struct and gives you a pointer to it; use it for
lists, trees and anything shared. `&x` of a local variable is only for
passing it to a function (out-parameters, `&T` methods): gxc rejects
returning it, storing it in a field or slice, or assigning it, because the
variable dies with its block. `&a[i]` gives a function one element of a
slice or list to change in place (`bump(&xs[i])`); it is only for passing
straight to a call, as a later push onto a list may move the elements.
Two elements of one slice can't be given together (`swap(&xs[i],
&xs[j])` is refused: to the compiler i and j may be the same): give the
slice and both indexes. Inside a `pool { }`, `&T{...}` memory is
freed with the pool, and the same escape rules as for strings apply;
build long-lived structures outside pools.

#### Nullable pointers

`&T` is never null. When "no pointer" is a valid state, use `?&T`:

<!-- gx:given
mut head := Node{val: 1, next: none}
-->

    struct Node {
    	val int
    	next ?&Node
    }

    mut cur := ?&Node(&head)
    for {
    	mut n := cur or { break } // unwrap; leave the loop at the end
    	println("${n.val}")
    	cur = n.next
    }

`none` is the empty value (`?&T(none)` when the type isn't known from
context). `p == none` tests it, but to use the pointer you unwrap it with
`or` or `?`. In C, `?&T` is a plain pointer and `none` is `NULL`, so
`&slot` on a `mut slot ?&T` is exactly the `T **` out-parameter many C
APIs expect (`sqlite3_open`, for example).

#### Slabs: entries named by handles

A program that keeps a graph changing over a long run (orders in a book,
sessions, jobs) needs links between entries and memory that comes back
when an entry goes. Pointers made outside a pool are never freed; a map
frees its entries but hashes on every link followed. A slab holds entries
named by handles:

<!-- gx:auto -->

    struct Order {
    	owner string
    	qty int
    	next ?id[Order]                    // a link: a handle, or none
    }

    mut orders := slab[Order]()
    a := orders.add(Order{owner: "ann", qty: 5, next: none})
    b := orders.add(Order{owner: "bob", qty: 3, next: none})
    orders[a].next = b                     // fields that are numbers or handles change in place
    orders[b].qty -= 1
    for h, o in orders {                   // in slot order, read in place
    	println("${o.owner} ${o.qty}")
    }
    orders.remove(a)                       // ann's strings are freed now
    if orders.get(a) == none {             // a is stale: orders[a] would panic
    	println("gone")
    }

The slab owns its entries as a map does (store values made in a pool
without `lift()`). A handle can't outlive what it names unnoticed: once its
entry is removed, using it panics (or `get` gives `none`), even after the
slot holds another entry, and a handle used on the wrong slab panics too.
Handles are plain values: compare them, key maps by them, print them.
tests/book/slab.gx is an order book kept this way.

### Try it

Make your last-line program keep a flat memory on an input of any size: a
`pool { }` per line, and the line so far in a cell. Prove it with
`GX_MAX_MEMORY=64M` on `yes | head -n 100000000`. Then read
`coreutils/uniq.gx`, which keeps its state across pools the same way.

## Level 3: Reach out

Talking to C, and using more than one core. Needs levels 1 and 2.

### Talking to C

    #include <stdlib.h>
    fn C.getenv(name &C.char) &C.char
    fn C.abs(x i32) i32

    fn main() {
    	home := string(C.getenv("HOME"))   // panics if the pointer is NULL
    	println("home=${home} abs=${C.abs(-5)}")
    }

- `#include` lines pass through to the generated C unchanged.
- C's `int` is G's `i32` (G's `int` is 64-bit; C's `long` is
  `i64`, `size_t` is `usize`). gxc warns about `int` in a C declaration,
  and about an `int` variable passed to a variadic function like `printf`,
  whose `%d` reads 32 bits: write `i32`, or pass `i32(x)`.
- `fn C.name(...)` declares a C function; calling an undeclared one is an
  error. Variadic functions end the parameter list with `...`.
- A string literal can be passed directly where C expects `&C.char`. Any
  other string needs `s.cstr()` (no copy if the string is already
  NUL-terminated, otherwise a NUL-terminated copy).
- `string(p)` turns a `&C.char` into a string without copying; the C memory
  must outlive the string.
- C types are written `C.Name`, usually behind a pointer: `&C.FILE`.
  G structs can't appear by value in `fn C.` signatures (pointers to
  them are fine).

Raw C goes in `C { }` blocks:

<!-- gx:check -->

    C {
    	static int twice(int x) { return 2 * x; }
    }
    fn C.twice(x i32) i32

A `C { }` block goes at the top level, after includes and before G
functions, never inside a function (that is an error): the C is reached
through a `fn C.` declaration, which is where gxc checks what it can. C code
calls G through `fn C.name(...) { }` functions
([below](#c-calling-back-into-g)).

Correctness of `fn C.` declarations is your responsibility: gxc cannot
see C headers, so a wrong signature shows up as a C compiler error.
gxc checks at each call what it can see: a pointer parameter takes only a
writable pointer (the C may write through it), and a pointer into a pool is
refused (C could keep it after the pool ends). The rest is yours, because gxc
can't read the C: that it stays inside the memory it is given, and that it
keeps no pointer to a local or to anything that dies before it is done with
it (`sqlite3_bind_text` with `SQLITE_STATIC`, a `setbuf`, a callback's user
data are the usual cases). No mark is needed on a C parameter. Getting it wrong
is undefined behaviour, as in C.
`gxc -u prog.gx` (or `gx cboundary prog.gx`) lists every place a program
crosses into C (includes, C blocks, declarations, conversions from `&void`),
in its modules too, so a reviewer finds them all.

#### C constants and libraries

<!-- gx:check -->

    #link sqlite3
    #include <sqlite3.h>

    const C.SQLITE_OK i32
    fn C.sqlite3_errmsg(db &C.sqlite3) &C.char

`const C.NAME T` makes a C constant or macro usable as `C.NAME`.
`#link NAME` records that the program needs `-lNAME`; `tools/gx` adds it
when linking (line 1 of gxc's C output lists them). Results of C calls are
converted to the type you declared, so `const char *` vs `char *`
differences in C headers don't matter.

Generated C asks for POSIX (`_POSIX_C_SOURCE 200809L`), so functions such
as `sleep` or `localtime_r` are available after their `#include`. For a
strictly ISO C target use `gxc -s` (with gx: `GXCFLAGS=-s`).

#### Reading C structs

<!-- gx:given
fn C.time(t ?&C.time_t) C.time_t
mut t := C.time(none)
-->

    #include <time.h>
    struct C.tm {                 // C's struct tm: list the fields you need
    	tm_year i32               // C's int
    	tm_mon i32
    }
    type C.div_t struct {         // a typedef'd struct
    	quot i32
    	rem i32
    }
    fn C.gmtime(t &C.time_t) &C.tm
    fn C.div(a i32, b i32) C.div_t

    tm := C.gmtime(&t)
    println("${tm.tm_year + 1900}-${tm.tm_mon + 1:02}")
    println("${C.div(17, 5).rem}")

The declaration is your claim about the C layout, like a `fn C.`
signature: gxc casts each read to the declared type, and the C compiler
checks that the field exists. C fields are read-only from G; write
them in a `C { }` block. A `char name[8]` field can be declared as
`name &C.char` and read with `string(x.name)`.

#### Bindings from C headers

    $ tools/gx bind -l sqlite3 sqlite3.h sqlite3_open sqlite3_close 'SQLITE_*' > sqlite.gx

`tools/gx bind` asks clang about a header and writes the `fn C.`, `const C.`
and `struct C.` declarations for the names you list. Put them in a module
of their own and import it: `C.` declarations of an imported module are
visible to the importer. Read the output once: pointer parameters come out
as `&T`, so make one `?&T` where C accepts NULL; what gx bind can't map
(function pointers, mostly) appears as a comment.

To give C a buffer to write into, make one with `[]u8.zero(n)` and pass
`b.cptr()` (any slice of numbers works the same way: a `[]f64` gives C a
`&f64`):

<!-- gx:given
#include <time.h>
fn C.time(t ?&C.time_t) C.time_t
mut t := C.time(none)
struct C.tm {
	tm_year i32
}
fn C.gmtime(t &C.time_t) &C.tm
fn C.strftime(s &C.char, n usize, f &C.char, tm &C.tm) usize
tm := C.gmtime(&t)
-->

    mut buf := []u8.zero(64)
    n := C.strftime(buf.cptr(), usize(buf.len), "%Y-%m-%d", tm)   // size_t is usize
    date := string(buf[..n])

Declarations written by hand, or bound once and edited, can drift from
the headers as a library changes. `gx bind --check FILE` compares
FILE's `fn C.` declarations with what `gx bind` reads from the headers
FILE includes, and names each that differs (`declared (i64) i64, the
header says (i32) i32`): a type of each parameter and the result, with
`?&T` taken as `&T`, `usize` as `u64`, and `&void` as any pointer, which is
how C treats `void *`. Functions of FILE's own C blocks are skipped. It
needs clang, as `gx bind` does.

#### C calling back into G

C libraries call your code back (`qsort`, event loops, a server's
request handler). Write the callback as a C function with a G body,
and declare the C callback type so gxc can check the match:

<!-- gx:auto -->

    C {
    	typedef int (*visit_fn)(void *ctx, int i);
    	static int each(int n, visit_fn f, void *ctx) { ... }
    }
    type C.visit_fn fn(&void, i32) i32
    fn C.each(n i32, f C.visit_fn, ctx &void) i32

    struct Log { lines list[string] }

    fn C.visit(into ctx &void, i i32) i32 {
    	log := &Log(ctx)                  // back from &void: unchecked
    	log.lines.push("visit ${i}")
    	return i * 10
    }

    mut log := &Log{lines: list[string]{}}
    sum := C.each(3, C.visit, log)        // &Log becomes &void by itself

- A callback's types are those C understands: numbers, bool, `&void` and
  pointers to C types. Pass G data through a `&void` context.
- Whatever becomes `&void` may be written through it, so it must be
  writable: `mut log`, not a read-only view.
- `&T(p)` trusts you that p points at a T. Keep these conversions at the
  edge, right where C hands the pointer back.
- While a callback runs, allocations go to the global arena (C may call
  it at any time); open a `pool { }` inside it for per-call garbage.
- C blocks can call `fn C.` functions defined in G by name.
- Run callbacks on the thread that runs G: drive event loops yourself.
- `tools/gx bind` writes the `type C.name fn(...)` declarations for you from
  C's typedefs; their pointer parameters come out as `?&T` (C may pass
  NULL). Pass `none` for an optional callback.


### Threads and worker processes

#### Threads

`parallel(n, work)` runs `work(i, n)` on n threads at once and gives back
their results, in order; bind work to what the threads share:

<!-- gx:given
words := ["a", "b"]
-->

    fn count(words []string, i int, n int) map[string]int {
        lo := words.len * i / n
        hi := words.len * (i + 1) / n
        mut out := map[string]int{}
        for w in words[lo..hi] {
            out[w] = (out.get(w) or { 0 }) + 1
        }
        return out
    }

    parts := parallel(8, bind(count, words))   // eight maps, one per thread

Each thread gets its number i and picks its share. The threads read what
work is bound to at the same time, so work may only read it: a work
function that writes to it (directly or through what it calls) is a
compile error. What a worker makes is its own until it returns; then it is
the caller's, maps and pointers included, without copying. Inside a
worker, tasks and sockets work as anywhere (each thread schedules its
own). `examples/g1brct.gx` is g1brc on threads.

A server can use every core the same way: each worker opens a listener of
its own on the same port with `listen_shared`, and the kernel spreads new
connections among them. Nothing is shared, so nothing needs a lock:

<!-- gx:given
import "lib/http.gx"
fn handle(req &http.Request) { }
-->

    fn serve(port int, i int, n int) string {
        mut srv := http.listen_shared(port) or { return err.msg }
        http.serve(srv, handle)
        return ""
    }

    parallel(8, bind(serve, 8080))   // eight servers, eight schedulers, one port

SIGINT or SIGTERM stops all of them (each server's requests in progress
finish first, within `srv.grace`), and `parallel` returns.
`examples/gfan.gx -t 8` does this.

Threaded programs build with gcc or clang (tcc has no thread-local
storage).

#### Worker processes

Besides threads, parallel work can run in processes:

    import "lib/proc.gx"

    fn count(text string, i int, n int) string {
    	// worker i of n: its share of text
    	...
    	return "${hits}"
    }

    parts := proc.run(8, bind(count, text))?    // []string, in worker order

Each worker is a fork, so it already has `text` (and everything else):
nothing is copied to pass it. Workers send back a string; encode what you
need in it.

A server that must outlive a bug runs in several processes, kept by
`proc.supervise`. Each worker is a fork running `work(i)`; one that crashes (a
panic, a signal, any status but 0) is started again after a delay that doubles
with each crash in a row, with jitter, so a bug on a hot path is not a storm;
one that returns is done. More than `restarts` crashes within `within` ms end
the supervisor with an error, which is for the system's own supervisor, or a
person, to see. SIGTERM and SIGINT stop the workers (SIGKILL after `grace` ms).
The workers share nothing, so state they need to share lives outside them
(a file, a database, one more process):

    mut p := proc.defaults()    // 5 crashes in 10 s end it
    p.restarts = 3
    proc.supervise(4, p, bind(serve, port))?   // serve(port, i): each worker's own listener

Listeners on one port, one per worker, use `net.listen_shared` (SO_REUSEPORT).

### Try it

Read `examples/gstore.gx` (C interop on SQLite) and `examples/g1brct.gx`
(threads), then print your home directory through `C.getenv`, and count the
words of a large file with `parallel`.

## Level 4: Serve

Tasks, channels, sockets and an HTTP server, then shipping one static binary.
You can skip this level until you write a server; tasks are opt-in: nothing
above it uses `taskgroup`, `spawn`, `chan` or `select`.

### Concurrency


#### Tasks

A task is a function call that runs alongside the rest of the program.
Tasks belong to a `taskgroup`, which waits for all of them:

<!-- gx:auto -->

    fn nap(ms int, mut seen map[string]int) {
        sleep(i64(ms)) or { return }   // fails if the task is cancelled
        seen["${ms} ms"] = ms
    }

    mut seen := map[string]int{}
    taskgroup {
        spawn nap(30, seen)
        spawn nap(10, seen)
    }
    // both have finished here; the map holds "10 ms", then "30 ms"

Only one task runs at a time, and it keeps running until it waits:
`sleep(ms)`, `yield()`, or the end of a taskgroup. So tasks can share a map or
a struct without locks, and the output of a program is the same every time
it runs. While a task waits, the others run; a plain C call doesn't wait, so a
slow one holds everyone up ([Blocking C calls](#blocking-c-calls) says how to
declare one that may).

`yield()` lets the other ready tasks run, for a task with a long computation
and no wait of its own:

<!-- gx:auto -->

    fn crunch(name string) {
        for i in 0..3 {
            println("${name} ${i}")
            yield()                    // the others run now
        }
    }

    taskgroup {
        spawn crunch("a")
        spawn crunch("b")
    }                                  // a 0, b 0, a 1, b 1, a 2, b 2

When the "no locks" depends on a function not waiting, say so with
`nowait`, and gxc holds it to that:

<!-- gx:auto -->

    struct Index {
        by_name map[string]int
        count int
    }

    nowait fn add(mut ix Index, name string) {
        ix.by_name[name] = ix.count   // these two lines stay together:
        ix.count += 1                 // no other task runs between them
    }

    mut ix := Index{by_name: map[string]int{}, count: 0}
    add(ix, "first")

If `add` came to call something that waits (a send on a channel, a write to a
socket), gxc would refuse it and name the chain of calls to the wait.
`nowait { ... }` checks a block the same way, and a function type or an
interface method may say `nowait` too. (`noalloc`, Level 2, is the same kind
of promise about memory.) `gxc -w FILE` lists which
functions may wait, and why.

`gxc -e FILE` asks a wider question: which functions are pure, with no I/O,
no C call, no wait and no write through a `mut` parameter of their own,
neither themselves nor in anything they call. A function that builds a local
list and returns it is pure; one that prints, three calls down, is not, and
`gxc -e` names the chain. The editor's hover on a pure function says
`// pure`. It is inferred, not declared: nothing is refused.

What a task is given must outlive its taskgroup, and the task can't store its
own data into what it is given (it is freed when the task ends; maps are
fine, since they copy). The checker says so when it isn't:

<!-- gx:skip -->

    taskgroup {
        pool {
            s := "made in a pool"
            spawn show(s)        // error: the pool could end before the task
            spawn show(lift(s))  // fine
        }
    }

#### Sockets

`lib/net.gx` gives tasks TCP. A server is an accept loop that spawns a
task per connection; each task reads and writes as if it were alone, and
waits (letting the others run) whenever the network does:

    import "lib/net.gx"

    fn serve(c net.Conn) {
        defer c.close()
        for pool {
            line := c.line() or { break }
            c.write("you said: ${line}\n") or { break }
        }
    }

    fn main() {
        ln := net.listen(7000) or { return }
        taskgroup {
            for {
                c := ln.accept() or { break }
                spawn serve(c)
            }
        }
    }

`c.line()` returns a copy made in the current pool, so a pool per line
keeps a connection's memory flat however long it stays open. It reads up to
1 MB; `c.line_max(n)` sets the limit for input you don't trust: a line over
`n` bytes gives `none` and stays in the connection (`c.close()` it). Several
tasks can write to the same connection (a chat room's broadcast,
`examples/gchat.gx`): writes are queued per connection and never mix.

A client connects with `net.connect(host, port)?`, which waits as long as
the network takes (minutes, for a peer that doesn't answer). `net.connect_for(host,
port, ms)?` gives up after `ms` milliseconds, failing with `ErrorKind.TimedOut`.
A connection's reads and writes have limits too: `c.timeouts(read_ms,
write_ms)`.

#### Datagrams

UDP and Unix datagram sockets are in `lib/net.gx` too. A datagram arrives
whole or not at all, so there is no line to read: `d.recv()` waits for the next
one and returns it with the address it came from. A pool per datagram keeps a
long-running server's memory flat, as a pool per line does for TCP:

<!-- gx:auto -->

    import "lib/net.gx"

    fn main() {
        d := net.listen_udp(5353) or { return }
        for pool {
            p := d.recv() or { break }
            println("${p.from.string()}: ${p.data}")
            d.send_to(p.from, p.data) or { break }
        }
    }

A port is 0 to 65535. `net.dial_udp(host, port)?` makes a socket connected
to one peer (`d.send(s)?` goes there), and `net.listen_udp_shared(port)?`
gives each thread its own socket on one port. A datagram over the limit (65535
bytes for `recv`, `n` for `d.recv_max(n)`) fails with `ErrorKind.TooLarge`: it
is never cut short. One that arrives when the kernel's receive buffer is full
is lost; `d.set_recv_buffer(bytes)?` asks for a larger buffer, which absorbs a
burst but does not make a slow reader faster. `d.timeouts(read_ms, write_ms)`
limits the waits.

Unix sockets are files. `net.listen_unixgram(path)?` and
`net.dial_unixgram(path)?` are the datagram server and client (a syslog client
writes to `/dev/log`); `net.listen_unix(path)?` and `net.connect_unix(path)?`
are the stream ones, used as a TCP listener and connection are. A stale socket
file at the path is replaced, a live server's is not. Every function and
failure: [SPEC.md](SPEC.md) section 13.

#### Blocking C calls

A plain C call runs on the thread that runs your tasks, so one that blocks (a
database client's query, `getaddrinfo`, a long computation) holds every task
of that thread. Say so in its declaration, with `blocks`:

<!-- gx:auto -->

    C {
        #include <unistd.h>
        static int slow_square(int x) { usleep(200000); return x * x; }
    }

    blocks fn C.slow_square(x i32) i32

    fn work(i int) {
        println("${i} squared is ${C.slow_square(i32(i))}")
    }

    taskgroup {
        for i in 0..4 {
            spawn work(i)         // four calls at once: about 0.2 s, not 0.8
        }
    }                         // they print as they finish, in any order

The call is written as always. The task waits while a thread of a pool makes
it, and the other tasks go on. The pool starts at the first call, with
`GX_BLOCKING_THREADS` threads (default 4): a fifth call waits in a queue for
a free one.

- The arguments and the result are C values. The thread works on them while
  your other tasks run, so don't pass memory another task changes.
- The C function must not call back into G: a `blocks` declaration takes
  no callback.
- `errno` is the call's, as if it had run in the task.
- A task that is cancelled, or whose taskgroup times out, waits for the call
  to return (the thread may be writing into the task's memory), and then sees
  `Cancelled` or `TimedOut` at its next wait.
- It is a wait for `nowait`: a `nowait` function can't make the call.
- With no other task alive the call runs in place, and with tcc (which has no
  threads here) it always does: it blocks, as a plain C call does.

A C library with a non-blocking mode can do without the pool: set its
descriptor non-blocking and wait for it in G, which lets the other tasks run.
`wait_read(fd)` and `wait_write(fd)` wait until it is readable or writable,
and `wait_read_for(fd, ms)` and `wait_write_for(fd, ms)` fail with
`ErrorKind.TimedOut` after ms milliseconds:

<!-- gx:auto -->

    fn talk(fd int) ! {
        wait_read(fd)?                 // until fd is readable; other tasks run meanwhile
        // read it with the library's non-blocking call, then:
        wait_write_for(fd, 5000)?      // until it is writable, at most 5 s
    }

#### Channels

Tasks hand each other values through channels. A worker pool:

<!-- gx:auto -->

    fn work(jobs chan[string], results chan[string]) {
        for pool {
            j := jobs.recv() or { break } or { break }   // cancelled; none: closed and empty
            results.send("done: ${j}") or { break }
        }
    }

    jobs := chan[string](10)
    results := chan[string](100)
    taskgroup {
        spawn work(jobs, results)
        spawn work(jobs, results)
        for i in 0..20 {
            jobs.send("job ${i}") or { break }
        }
        jobs.close()
    }
    results.close()

A value is copied into the channel when it is sent and out of it when it
is received, so it can be made in a pool and used after the pool ends, by
another task. That is also why a channel can't carry pointers or maps.
`chan[T](0)` is unbuffered: each send waits for its receiver.

#### Failure and cancellation

Waits can fail: `sleep`, `wait_read`, `wait_write` and `send` return `!`,
and `recv` returns `!?T` (hence its two `or`s above: the first for a
failure, the second for the end). They fail, with `ErrorKind.Cancelled`,
when the task is cancelled, and then every later wait of that task fails
too, so it leaves at its next wait, its defers running as usual.

A taskgroup is cancelled when you leave it early (`return`, `break` or `?`
out of its body):

<!-- gx:given
import "lib/io.gx"
fn crawler(q chan[int]) { }
queue := chan[int](1)
-->

    taskgroup {
        spawn crawler(queue)
        spawn crawler(queue)
        line := io.read_line() or { return }   // the crawlers are cancelled, then waited for
    }

A task may fail too: spawn a function that returns `!`. The first failure
cancels the rest of the taskgroup, and the taskgroup fails with that error
once all its tasks have ended, so it is handled like a call's result:

<!-- gx:given
urls := ["a"]
mut pages := map[string]string{}
fn fetch(url string, pages map[string]string) ! { }
-->

    taskgroup {
        for url in urls {
            spawn fetch(url, pages)   // fn fetch(url string, pages map[string]string) !
        }
    } or e {
        eprintln("fetching failed: ${e.msg}")
    }

SIGINT and SIGTERM cancel every taskgroup (the first one; a second one, or
one while no taskgroup is open, ends the program as usual): a server shuts
down cleanly and `main` goes on. `taskgroup(0, 10000) { }` gives the tasks
of a group 10 seconds to finish when that happens, while its body stops at
once; `http.serve` works that way, so a request in progress is finished.
`#signals default` in the main file leaves the signals alone.

#### An HTTP server

    import "lib/http.gx"

    fn count(mut hits map[string]int, mut req &http.Request) {
    	hits[req.path] = (hits.get(req.path) or { 0 }) + 1
    	req.reply(200, "text/plain", "${req.path}: ${hits[req.path]}\n")
    }

    fn main() int {
    	mut srv := http.listen(8080) or {
    		eprintln(err.msg)
    		return 1
    	}
    	http.serve(srv, bind(count, map[string]int{}))   // until Ctrl-C / SIGTERM
    	return 0
    }

`serve` calls your handler for every request; bind it to what it needs
(here the map of hits; a struct pointer holds more). Each connection is a
task of its own, and each request runs in a pool of its own: run it for as
long as you like, per-request memory goes with the request and the map owns
what it keeps. A handler may wait, on another server say (`http.request`),
while the other connections are served. `examples/gkv.gx` is a complete
key-value store; `examples/gfan.gx` asks an upstream server two questions
at once for every request.

A server is safe to face clients you don't trust as it comes: a client
that sends its headers a byte at a time is closed after 10 seconds, an
idle one after 60, one that stops reading its response after 30, and
bodies being read take at most 256 MB together. Past the descriptors the
process may open, the oldest idle connection makes room for a new one.
Each limit is a `Server` field (0: none) to set before `serve`:

<!-- gx:given !
import "lib/http.gx"
-->

    mut srv := http.listen(8080)?
    srv.header_timeout = 5000   // ms
    srv.max_body = 1 << 20      // bytes

Timeouts of your own are a taskgroup's, or a wait's:

<!-- gx:given
@fn handler(mut req &http.Request, a string, b string, answers map[string]string, results chan[string]) !
import "lib/http.gx"
fn ask(a string, out map[string]string) { }
-->

    taskgroup(2000) {           // fails with ErrorKind.TimedOut after 2 s
        spawn ask(a, answers)
        spawn ask(b, answers)
    } or {
        req.reply(504, "text/plain", "upstream too slow\n")
        return
    }
    v := results.recv_for(500) or { return } or { return }  // half a second at most

`select` waits on several channels at once, and runs the arm of whichever
can go on first:

<!-- gx:given
jobs := chan[int](1)
control := chan[string](1)
fn run(j int) { }
-->

    for pool {                                       // what a message holds goes with it
        select {
            job := jobs.recv() {
                j := job or { break }           // none: jobs is closed
                run(j)
            }
            msg := control.recv() {
                if (msg or { "" }) == "stop" { break }
            }
            after 60000 {
                println("idle for a minute")
            }
        } or { return }                          // cancelled
    }

When several are ready the arm tried first turns from one run to the
next, so a busy channel doesn't starve a quiet one.


### Single binaries for containers

`gx build -static` links the program and its C library into one binary
that needs nothing from the system: no shared libraries, no shell. That is
what a `FROM scratch` or distroless container wants.

    tools/gx build -static -o app main.gx    # stripped (-g keeps symbols)

It always compiles with `cc`, not tcc, and its builds are cached
separately from the others.

**Use musl, not glibc.** A static glibc binary still loads glibc's shared
libraries at run time for user, group and host name lookups: the user and
group names in `lib/os.gx` (the linker warns) and host names in
`lib/net.gx` and the HTTP client (it doesn't warn). In a distroless image
these fail. musl reads `/etc/passwd`, `/etc/hosts` and `/etc/resolv.conf`
itself, and its binaries are much smaller: gcron is about 80 KB, against
840 KB with glibc. The simplest musl toolchain is Alpine's, as the build
stage of a Dockerfile (`CC=musl-gcc` works on a glibc system too, for
programs using no other C libraries). Alpine's gcc makes a static-pie
binary, which `file` reports as "static-pie linked": also static.

A Dockerfile for a program `main.gx`, with a G checkout in `g/`:

    FROM alpine:3.24 AS build
    RUN apk add --no-cache build-base
    COPY g /g
    RUN cd /g && rm -f src/*.o gxc && make && make install
    WORKDIR /src
    COPY . .
    RUN gx build -static -o /app main.gx

    FROM gcr.io/distroless/static-debian13:nonroot
    COPY --from=build /app /app
    ENTRYPOINT ["/app"]

The `rm` drops objects a host build left in the checkout, which are for
its C library and which make would take as up to date (G's own
`.dockerignore` keeps them out of the context, too).
`docker/gcron.Dockerfile` is a complete example (Examples, below).

`distroless/static` has CA certificates, time zones (`-e TZ=Europe/London`)
and a `nonroot` user; `FROM scratch` has none of these. In a container:

- **Signals.** The program is PID 1, and the kernel gives PID 1 no default
  action for a signal: without a handler, SIGTERM does nothing and
  `docker stop` waits 10 seconds, then kills it. `http.serve` already
  stops on SIGTERM; any other long-running program needs a handler (gcron
  has one in its C block) or `docker run --init`.
- **Logs.** stdout is line-buffered (Built-in library, "Output buffering"), so
  `docker logs` shows each line as it is printed. With `#stdout full`,
  lines show up only when the buffer fills.
- **Nothing else.** No shell and no utilities: a program that runs other
  commands (`lib/proc.gx`) finds only what the image holds.

`make check-musl` (it needs docker) runs G's tests in Alpine, once linked
normally and once with every program static, and checks gcron's image:
its output, that it has no shell, and that `docker stop` ends it at once.

### Try it

Start `examples/gchat.gx`, connect two terminals with `nc localhost 7070`,
type `JOIN room` in each, and talk. Then find where the rooms are kept and
why no lock is needed: only one task runs at a time (Tasks, above).

## How it works

### Guarantees

- **Evaluation order.** Operands, arguments, struct-literal fields and
  interpolation parts are evaluated left to right. `&&` and `||`
  short-circuit. In `x op= y`, `x` is read before `y` is evaluated. An
  assignment evaluates the target's indexes, then the value, then writes:
  `a[i].f = g()` lands in `a` even if g grows it.
- **No hidden UB.** The generated C contains no signed overflow,
  unchecked division, unchecked shifts or unchecked conversions.
  It assumes a 32-bit C `int` (G's `i32`) and arithmetic right
  shift, and checks both with `_Static_assert`.
- **Exit status** is what `main` returns, or 2 after a panic (every status:
  [gx.1](gx.1)).
- **Nesting** is limited to 256 levels (nested expressions and blocks,
  operators in a row, `else if`s): past it gxc says "nested too deeply".

### The compiler

<!-- gx:skip -->

    source -> lex -> parse -> check -> emit C -> your C compiler

| File | Role |
|---|---|
| `src/lex.c` | tokens, Go-style semicolon insertion, C blocks |
| `src/parse.c` | recursive descent, precedence climbing |
| `src/check.c` | names, types, mutability, results/options, structs |
| `src/escape.c`, `src/esc_*.c` | escape analysis: pools, tasks, local addresses (`escape.c`), every store (`esc_store.c`), what a call does to its arguments (`esc_call.c`), what a call may do (`esc_sum.c`), exclusivity (`esc_excl.c`), what may wait (`esc_wait.c`), what has effects (`esc_pure.c`), the growth warning (`esc_grow.c`) |
| `src/aval.c` | what escape analysis knows of an expression, in one walk |
| `src/tclass.c` | what a value of each type holds: one table |
| `src/borrow.c` | views of a list are borrows |
| `src/cbound.c` | `gxc -u`: the crossings into C |
| `src/emit.c` | evaluation-order lowering, C generation, runtime |
| `src/tidy.c` | drops the runtime a program doesn't use |
| `src/fmt.c`, `src/index.c` | the formatter; names and types for editors |
| `src/vet.c` | `gxc -v`: the style rules, shapes of the parsed tree |
| `src/runtime/` | tasks, threads and decimals, embedded into gxc |
| `src/types.c` | interned types |
| `src/arena.c` | the compiler's allocator |

The generated C is described in [SPEC.md](SPEC.md) section 15 (names,
linkage, what it assumes), how it is tested in
[TESTING.md](project/TESTING.md).

### Current limitations

- No global variables (top-level `const` is supported:
  [constants](#loops-over-collections-constants)).
- The library covers what the examples and coreutils needed
  ([Built-in library](#built-in-library), [The libraries](#the-libraries));
  the rest is C.
- The language's own non-goals and limits: [SPEC.md](SPEC.md) section 16.

## Idioms

How the G in this tree (`lib/`, `examples/`, `coreutils/`, `tools/`) is
written. Tools hold part of it: the compiler warns of a mark or a `mut` that
isn't needed (`gx fix -u` removes such marks), `gx fmt` sets the layout,
and `gx vet` names six older shapes ([Style findings](#style-findings)). The
rest is by hand.

**Iterate, don't index**: `for x in xs`, `for i, x in xs` when the number is
needed, `for mut x in xs` to change the elements, `for x in xs[1..]` for a
tail.

<!-- gx:given
mut xs := [1, 2, 3]
mut total := 0
-->

    for mut x in xs { x *= 2 }
    for x in xs[1..] { total += x }

**Put the pool in the loop head**: `for pool { }` and `for line in lines pool { }`,
not `for { pool { } }`: each iteration's body is a pool, and the loop's
header runs outside it.

<!-- gx:given
import "lib/io.gx"
fn process(s string) { }
-->

    for pool {
    	line := io.read_line() or { break }
    	process(line)
    }

**Pass a failure on with `?`** when the function returns the same kind:
`v := f(x)?`, not `v := f(x) or { return none }`. An option that is the whole
result needs neither: `return m.get(k)`. To add to the message, keep the
kind and code:

<!-- gx:check -->

    import "lib/io.gx"

    fn load(path string) !string {
    	text := io.read_file(path) or {
    		return error(err.kind, err.code, "load: ${err.msg}")
    	}
    	return text
    }

**Bind an option; don't give it a stand-in value** to test it against:

<!-- gx:given
fn failure() ?string { return "no" }
-->

    if msg := failure() { eprintln(msg) }      // not: msg := failure() or { "" }

**A value that may be absent is a `?T`**, not a value beside a `has_` flag.

**Compound assignment**: `x >>= 1`, not `x = x >> 1`. `+% -% *%` only where
wrapping around is what is meant.

**Use the library's helper** (`lib/collections`, `lib/strings`, `lib/flag`
for options) instead of a copy of it. `lib/flag` is not for a command line
like a compiler's, or a single argument.

**Raw C only where no module does it**: `os.unlink` and `os.rmdir`, not
`C.remove`; and no C declaration that nothing uses. Of the two ways from a C
string, `string(p)` wraps C's memory without copying and `string(p, n)`
copies `n` bytes ([SPEC](SPEC.md) section 11).

**`defer` the cleanup right after acquiring** when there is more than one way
out. Close by hand where the close's error matters: a written file.

## Examples

Programs to read, in the order of the levels.

| Level | Read | What it shows |
|---|---|---|
| 1 | `coreutils/` (`seq`, `head`, `wc`, `cat`) | small programs: flags, files, results with `or`, a loop with a pool |
| 1 | `examples/gjq.gx` | the data types: an enum, a map, `match`, a parser with `!T` errors |
| 2 | `coreutils/` (`uniq`, `comm`, `cp`) | state across pools in a cell |
| 2 | `examples/gcron.gx` | a pure core, errors with context, and a thin C block for the clock |
| 2 | `examples/gmd/` | Markdown to HTML or text: a small command over `lib/markdown` |
| 3 | `examples/gstore.gx` | C interop: SQLite |
| 3 | `examples/g1brc.gx`, `examples/g1brct.gx` | a mapped file split among processes (`lib/proc`), or threads (`parallel`) |
| 4 | `examples/gkv.gx`, `examples/gfan.gx`, `examples/gchat.gx` | tasks, an HTTP server, channels, a chat server |
| 4 | `examples/gsql.gx` | `blocks` C calls: an HTTP service over SQLite |
| 4 | `examples/gscheme/` | a long-lived heap: slabs, a collector in G, a compiler to a tree of code, and a machine with no C recursion |
| 4 | `examples/gsyslog/` | a syslog collector: UDP, Unix datagram and TCP in, a bounded queue with counted drops, filters, rotation (`lib/net` datagrams, `lib/regex`) |

Below, the same programs one by one.

### gcron

`examples/gcron.gx` is a small cron that announces jobs instead of running
them, so scheduling and execution stay separate tools:

    tools/gx examples/gcron.gx
    ./examples/gcron examples/crontab | while read -r at job; do run "$job" & done

It shows the usual shape of a G program: a pure core (crontab fields
become `u64` bitmasks; `matches` is a few shifts and ANDs), results composed
with `or { return error(err.kind, err.code, "minute: " + err.msg) }` so
errors carry context
(`line 2: minute: 61 is out of range 0-59`), `lib/time` for the date and
time of day, and a thin C block for the absolute sleep and the signals.
`-s EPOCH -n MINUTES` runs it deterministically in UTC; that is how
`tests/examples.sh` checks it.

A line may start with a sixth field, the second (`*/20 * * * * * poll`;
`examples/seconds.crontab`). Such jobs are announced as
`YYYY-MM-DDTHH:MM:SS`, and gcron then checks every second instead of
every minute. It sleeps with `clock_nanosleep` to an absolute time, so
it wakes at the start of the due second, not somewhere inside it;
`make check-latency` measures how close (a fraction of a millisecond when
idle). A line has six fields when its sixth word is a valid day-of-week
field, so a job whose name starts with one (`3 copies`) needs the
six-field form.

`docker/gcron.Dockerfile` builds it with `gx build -static` against musl
and runs it from `distroless/static`, which has no shell or libc
([Single binaries for containers](#single-binaries-for-containers)):

    docker build -f docker/gcron.Dockerfile -t gcron .
    docker run --rm -e TZ=Europe/London \
        -v "$PWD/my.crontab:/etc/gcron/crontab:ro" gcron

Its SIGTERM handler, a few lines in the C block, makes `docker stop`
immediate. Without a shell in the image, the `while read` executor above
isn't there: in a container gcron's announcements go to `docker logs`,
and acting on them is another program's job.

### gstore

`examples/gstore.gx` stores gcron's output in SQLite, as a separate filter:

    tools/gx examples/gcron.gx && tools/gx examples/gstore.gx
    ./examples/gcron examples/crontab | ./examples/gstore sched.db
    ./examples/gstore -s sched.db

It is a compact tour of C interop: `#link sqlite3`, C constants
(`const C.SQLITE_OK i32`), handles as nullable out-parameters
(`mut db := ?&C.sqlite3(none)` and `&db`), `defer` for `sqlite3_finalize`
and `sqlite3_close`, and one tiny C block for the `SQLITE_TRANSIENT` macro.
`io.read_line()` reads stdin one line at a time (`none` at the end).
`make check-sqlite` runs the pipeline against a real database.

### gsql

`examples/gsql.gx` is a key-value store over HTTP in an SQLite file, and
the program that shows what `blocks` is for ([Blocking C
calls](#blocking-c-calls)):

    tools/gx examples/gsql.gx
    ./examples/gsql -p 8080 kv.db
    curl -X PUT --data-binary hello localhost:8080/kv/a
    curl localhost:8080/kv/a
    curl 'localhost:8080/slow?n=30000000'      # a query of seconds

SQLite's `open`, `prepare`, `step` and `close` are `blocks`, so the server
answers other requests while a query runs: 50 `GET`s take 0.17 s during a
2-second `/slow` query, and 2.0 s with the `blocks` lines taken out. Each
request takes a connection from a channel and gives it back (a channel
can't carry a C pointer, so it carries the connection's number); the
database is in WAL mode, so readers don't wait for the writer.
`make check-sqlsvc` runs it against real SQLite, with that comparison.

### gscheme

`examples/gscheme/` is a Scheme interpreter in about 2,100 lines of G, the
program that shows what a long-lived, changing heap costs in a language
without a collector:

    tools/gx examples/gscheme/gscheme.gx
    ./examples/gscheme/gscheme prog.scm       # a file; with none, a REPL on stdin

Pairs, procedures, frames and continuations are entries of four slabs named
by handles (`id[T]`), and a mark-and-sweep collector written in G (`gc.gx`)
removes what the machine's registers and the globals can't reach. A reader
and `compile.gx` turn each top-level form into a tree of `Code` once (a
variable is a number of frames up and a slot); `eval.gx` runs it as a
machine whose continuations live in the heap, so a recursion a million deep
takes no C stack, and a pool per 10,000 steps keeps the interpreter's own
memory flat. The heap's mutators are `nowait`, so a collection is never half
done where another task could look. `make check-gscheme` runs it on
`tests/gscheme/*.scm` against Chez Scheme.

### gjq

`examples/gjq.gx` is a small JSON query tool, and a tour of the data
types: an `enum` for JSON values (recursive through `&Json`),
a `map[string]&Json` for objects (keys keep their order), a parser struct
with `&Parser` methods and `!T` errors carrying line numbers, `match` on
bytes and on variants, and `[]string.join` for output.

    tools/gx -o gjq examples/gjq.gx
    ./gjq .authors[0].name examples/sample.json     # "gm"
    ./gjq -c . examples/sample.json                 # compact
    curl -s https://... | ./gjq .items[3]

### g1brc

`examples/g1brc.gx` solves the One Billion Row Challenge: lines
`Station;-12.3` in, min/mean/max per station out. It maps the file
(`lib/mmap`), splits it among one worker process per core (`lib/proc`),
and merges their partial stats in a map. Temperatures stay integers (tenths),
so the output is exact. `examples/g1brcgen.gx N` writes test data.

    $ g1brcgen 100000000 > rows.txt      # 1.3 GB
    $ g1brc rows.txt                     # 0.37 s on 24 cores

### coreutils

`coreutils/` reimplements 30 GNU coreutils (`cat head tail wc tr cut uniq
tee seq comm sort od cksum md5sum sha*sum printf expr ls cp rm mkdir du
touch env timeout date sleep nproc`), grep and gzip, with GNU's options,
messages and exit statuses, as a test of the language on outside work:

    make check-coreutils                # every case against /usr/bin, and memory
    make check-coreutils UTILS="ls cp"  # some of them

`coreutils/check.py` runs each case with both programs in fresh
directories and compares output, errors, exit status and, for the file
utilities, the whole directory tree afterwards; then it measures time and
peak memory on small and large inputs (and on trees of 64,000 files), so
memory that grows with the input shows.
