# G language reference

G is a small language that aims to be memory-safe (checked by the compiler and
fuzzed; no outside review yet) and compiles to one C11
translation unit. This document describes the language as it is; the changes
that break programs are in [CHANGES.md](project/CHANGES.md), and a tutorial
is in [GUIDE.md](GUIDE.md), with the [idioms](GUIDE.md#idioms) of G code.

Contents: 1 Source files · 2 Declarations and modules · 3 Types ·
4 Bindings and constants · 5 Expressions · 6 Statements · 7 Errors and
options · 8 Functions and methods · 9 Memory · 10 Built-in library ·
11 C interop · 12 Concurrency · 13 Library modules · 14 Tools ·
15 Code generation · 16 Non-goals and limits

## 1. Source files

- A program is a main file plus the files it imports; files are `.gx`,
  UTF-8. A file is a module (section 2).
- **Statements end at a newline** by Go's rule: a newline ends the
  statement if the line's last token could end one (a name, literal,
  `)`, `]`, `}`, `++`, `--`, `return`, `break`, `continue`, `true`,
  `false`, `none`, a postfix `?`, a `!`, which may end a result type). So
  `{` stays on the line that opens the block, `else` follows `}` on the same
  line, and a line ending in any other operator continues on the next. `;`
  separates statements on one line.
- **Comments**: `// to the end of the line`, `/* block */` (a block comment
  spanning lines counts as a newline).
- **Literals**: decimal integers (no leading zeros), `0x` hex, `0o`
  octal (`0o755`, emitted as C's `0755`), `0b` binary; floats need digits on both sides of `.` (`1.0`, `2.5e-3`);
  strings `"..."` (one line) with escapes `\n \t \r \0 \\ \" \' \xHH \$`;
  `${expr}` interpolates (5.6); raw strings `` `...` `` may span lines and
  have no escapes and no interpolation (they can't contain a backtick;
  `\r` is dropped); char literals `'a'` are single bytes (`u8`).
- **Names** (identifiers) are at most 255 bytes; a longer one is an error
  (E0086).
- **Keywords**: `break chan const continue defer else enum false fn for
  if import in interface map match mut none or pool pub return select spawn struct
  taskgroup true type` (`after` and `default` only mean something at the start of a
  `select` arm; `nowait` only right before `fn` or `{`, section 12;
  `noalloc` only right before `fn` or `nowait fn`, section 9.7 (all four: section 9.11);
  `blocks` only right before `fn C.`, and so `waits`, section 12). `C` is
  reserved (`C.name`, `C { }`). Builtin function and type names (sections 3,
  10) can't be redeclared.
- **Lines starting with `#`**: only `#include ...` (copied to the C output),
  `#link NAME` (a library to link), the program's settings `#stdout
  full|line|none` (section 10), `#taskstack SIZE` (section 12) and `#maphash
  adaptive|sip|fast` (section 10), `#signals cancel|default` (section 12),
  each at most once and in the main file only. A `#` line is a setting of the
  program, or a claim about C's linkage that gxc cannot check (`#link`,
  `#include`). A declaration about a function is a qualifier before `fn`:
  a promise about a G function that gxc does check (`nowait`, `noalloc`),
  or a claim about what a `fn C.` does to the scheduler, which gxc trusts
  (`blocks`, `waits`; section 12). `#blocking` and `#waits`, the earlier
  forms, are refused.
- **Nesting** is limited to 256 levels: nested expressions, blocks and
  types, unary operators, `else if`s, and the operators and postfixes of
  one chain (`a + b + c`, `x.f.g`, `f()()`) each count one, an
  interpolation inside an interpolation five. Past it gxc stops with
  "nested too deeply". The limit keeps gxc within its stack and the C
  compilers within theirs (clang crashes past about 375 operators in a
  row, tcc runs out of its value stack past 505 nested calls).
- Errors are reported as `file:line:col: error: message`; up to 20 syntax
  errors and then up to 20 type errors per run (lexical errors stop at
  the first). gxc exits with status 1 if there were any. An error about
  what a called function stores is followed by `file:line:col: note:
  message` lines: where it stores, through each call down to the store.

## 2. Declarations and modules

- Top-level declarations: `fn`, `struct`, `enum`, `const`, `import`,
  `test`, C declarations (`fn C.`, `const C.`, `struct C.`, `type C.`;
  section 11), `#include`, `#link`, and `C { }` blocks. Order doesn't
  matter: every name is visible in the whole module.
- **Tests**: `test "name" { body }` declares a test: a function returning
  `!` (so `?` and `return error(...)` fail it) with no name to call it by,
  which sees everything in its module. Tests are checked like any code;
  only `gxc -T` emits them, as a program whose `main` lists the main
  file's tests (`N<TAB>test "name"` lines) or, given N, runs test N:
  exit 0 if it passed, 1 if it returned an error (`file:line: test
  failed: msg`, the test's line), 2 on a panic. `gx test` runs each in
  a process of its own. `test` is not a keyword: only at the top level,
  before a string, does it declare a test.
- `fn main()` or `fn main() int` in the main file is the program; its
  result is the exit status.
- **Modules**: each file is one. `import "lib/shapes.gx"` binds the name
  `shapes` (the base name, which must then be an identifier);
  `import sh "lib/shapes.gx"` binds `sh`. Paths are relative to the
  importing file (or absolute); a relative path not starting with `./` or
  `../` that names no file there is looked up under G's root instead (so
  `import "lib/io.gx"` reaches G's library from anywhere). The root is
  `GX_ROOT`; else the directory of `gxc` (as invoked) if it has
  `lib/io.gx` (a checkout), or `../share/gx` from it (an install);
  else the place `make install` compiled in. A path found in neither place
  is looked up under each directory of `GX_PATH` (colon-separated), in
  order; G's library comes first, so no directory there replaces
  `lib/io.gx`. The error for a missing module names every place it
  looked. Each file is loaded once
  however it is spelled; imports may form cycles. A module sees its own
  names and the builtins; another module's are written qualified: `shapes.area(x)`,
  `shapes.Shape`, `shapes.Point{...}`, `shapes.Shape.Circle{...}`,
  `shapes.PI`.
- **Visibility**: a module's functions, structs, enums, constants and
  methods are its own unless declared `pub` (`pub fn`, `pub struct`,
  `pub enum`, `pub const`, `pub fn (r T) m()`); other modules can name or
  call only `pub` ones. A struct's fields and an enum's variants go with
  it. A `pub` function may use a private type (its values can be used, the
  type can't be named). C declarations are always visible to importers
  (`pub` on them is an error).
- Methods are found through their type, so they need no qualification;
  they must be declared in their type's module.
- C declarations of a module are visible to the files that import it (a
  module of bindings is meant to be imported); `#include`, `#link` and C
  blocks apply to the whole program.

## 3. Types

| Type | Meaning |
|---|---|
| `int` (64-bit: the same type as `i64`), `i8` `i16` `i32` `i64`, `u8` `u16` `u32` `u64`, `usize` (C's `size_t`) | integers |
| `f32`, `f64` | floats |
| `decimal` | an exact decimal number: 28 digits, up to 28 places (section 5.8) |
| `bool` | `true`, `false` |
| `string` | immutable bytes: a pointer and a length, passed by value; views share bytes |
| `&T` | a pointer, never null |
| `?&T` | a nullable pointer (`none` is NULL) |
| `[]T` | a slice, a view of elements: copies share them; it doesn't grow (section 9.3) |
| `list[T]` | a growable list; a reference (copies share it, its elements and its growth; section 9.3) |
| `map[K]V` | a hash map, K an integer type, `string`, `bool`, `decimal`, an `id[T]` or a pointer `&T` (by address); a reference (copies share it) |
| `cell[T]` | an owning cell: one value the cell keeps its own copy of (section 9.5); a reference |
| `slab[T]` | entries named by handles, owned as a map's (section 9.8); a reference |
| `id[T]` | a handle to an entry of a `slab[T]`: compares with `==`, a map key, sent on channels, printed as its number; no arithmetic (section 9.8) |
| `chan[T]` | a channel between tasks (section 12); T made of numbers, bools, strings, slices, structs, enums and options (no pointers, maps or channels); a reference |
| `?T` | an option: a T or `none` |
| `!T`, `!` | a result: a T (nothing for `!`) or an error message; function results only |
| `struct S { ... }` | a record, by value |
| `S[T, U]` | an instance of a generic struct (section 8.1) |
| `enum E { V { ... } W }` | a sum type (tagged union), by value |
| `fn(T, U) R` | a function value: a function, or one bound to the value of its first parameter (section 8) |
| `C.name` | a C type (usually behind `&`) |
| `&void` | C's `void *` (`&C.void` is the same type) |

- **Structs**: `struct Point { x int; y int }` (fields separated by
  newlines or `;`; at least one). A struct can't contain itself by value
  or through `?S` (use `?&S`). Literals name every field once:
  `Point{x: 1, y: 2}` (in an `if`/`for` header, parenthesize the literal).
  `p.f` works on a struct or a pointer to one (one level of auto-deref).
- **Enums**: `enum Shape { Circle { r f64 } Square { side f64 } Dot }`.
  Values: `Shape.Circle{r: 1.0}`, `Shape.Dot`; `&Shape.Circle{...}`
  allocates one (recursive types go through pointers). Used with `match`.
- **Equality** `==`/`!=`: numbers, bools, strings (bytes), pointers (by
  address), `?&T` and `?id[T]` (also against `none`, and against a `&T` /
  an `id[T]`), handles `id[T]`, options against `none`, function
  values, and structs and enums whose fields all compare (field by field;
  slices and maps don't compare, nor do structs holding them).
- **Ordering** `< <= > >=`: numbers (decimals by value: `1.0 == 1.00`), and strings (bytewise).
- **Conversions** are explicit: `T(x)` between numeric types (float to
  integer panics on NaN or out of range; integer to integer panics when
  the value doesn't fit the new type, and `T%(x)` keeps its low bits
  instead (section 5.2); to and from `decimal`: section 5.8);
  `string(...)` (section 10); `?T(x)` makes an option, `?&T(none)` a typed
  null; pointer conversions are in section 11. Implicitly, a `T` or `none`
  becomes a `?T` where one is expected, `&T` becomes `?&T`, and any pointer
  becomes `&void`.

## 4. Bindings and constants

- `x := e` declares an immutable binding, `mut x := e` a mutable one;
  `x = e`, `x op= e`, `x++` and calls of `mut &T` methods on x need
  `mut`; `&x` of an immutable x is a read-only pointer (section 9.9). Parameters are immutable unless declared `mut` (`fn f(mut xs []int)`), except
  those of a type copied whole (a number, string, enum, plain struct), which the body may always change
  and which take no `mut` (section 9.10): with `mut`, the body may change the binding and, through it, a slice's elements
  (which the caller shares); reassigning it changes only the binding. Assigning through a pointer, into a
  map, or into a slice's elements (and a slice's `sort`) needs only the
  path to be writable (section 9.9): its root `mut`, a writable parameter,
  or a second name of one (`ys := xs` of a `mut xs` writes xs's elements;
  `mut` on ys says so and draws no warning).
- **No shadowing**: a name may not be declared again in an enclosing scope.
- **Constants**: `const N = 10`, `const NAME T = expr` at the top level;
  the expression (literals, other constants, operators, `+` on strings) is
  folded at compile time with overflow and division checks (the wrapping
  operators `+% -% *%` are not allowed: a constant has no width). An untyped
  constant adapts to its context like a literal; a typed one has its type.
  A `decimal` constant is a literal (or a negative one), taken exactly:
  `const VAT decimal = 0.19` (the folding is binary floating point).
- **Constant tables**: `const K = [u32(0x428a2f98), 0x71374491]`,
  `const NAMES = ["nul", "soh"]`, `const ROWS = [[u8(1), 2], []u8{}]`, or
  typed `const K []u32 = [...]`: a slice literal whose elements are
  literals, named constants, `T(literal)`, nested tables, enum variants
  without fields (`Op.Add`) or struct literals of such values
  (`Svc{name: "http", port: 80, op: Op.Add}`, every field named), of numbers,
  bools, strings, enums and structs of those; a struct with a slice field
  can't be one (the slice would be writable), nor can a variant with fields
  (`E.V{...}`) yet. Its type is `[]T`, read-only (section 9.9); it is static,
  read-only data, made once, shared by every thread; `m.K` from another
  module when `pub`. A table can't name another table.
- **Literal typing**: an integer literal takes the integer type the
  context wants if it fits, else `int`; float literals default to `f64`.
  Where a `decimal` is wanted, an integer or float literal is one, exactly
  as written (never through a binary float).

## 5. Expressions

### 5.1 Operators

Tightest first: unary (`- -% ! ~ & *`), then `* *% / % << >> &`, then
`+ +% - -% | ^`, then comparisons, then `&&`, then `||`. Operands of binary
operators must have the same type (a literal adopts the other side's).
Conditions must be `bool`. `&&` and `||` short-circuit.

### 5.2 Integer semantics

`+ - *`, unary `-`, `++`, `--` and `op=` of them are checked: a result
that doesn't fit the type panics (`integer overflow`), on every integer
type, signed or unsigned. So does `T(x)` from an integer that `T` can't
hold (`integer conversion out of range`; a constant that doesn't fit is a
compile error). Unary `-` on an unsigned type is a compile error. Where
two's complement wrapping is the point (hashes, checksums, random number
generators), it is written out: `+% -% *%`, unary `-%`, `+%= -%= *%=`
wrap, and `T%(x)` (no space before `(`, `T` a built-in integer type) keeps
x's low bits, two's complement: `u8%(300)` is 44, `u64%(-1)` the largest
u64. They take integers only. `~`, `& | ^` and the bits `<<` and `>>`
shift out never panic; `/`, `%`, `<<`, `>>` panic on division by zero,
`MIN / -1`, and negative or too-large shift counts. There is no undefined
behaviour. Lengths are `int`
(`.len`, `index()`, `for i, x in xs`), so `xs.len - 1` of an empty slice is
`-1`, not a huge number; an index or slice bound may be any integer type
(section 5.4), and a negative one panics like one past the end (a
negative constant is an error). `usize` is for C sizes.

Floats are IEEE binary64 (`f64`) and binary32 (`f32`), and each operation
rounds on its own: `a * b + c` is never fused into one multiply-add, so a
program prints the same whatever the C compiler and its target flags.

### 5.3 Evaluation order

Left to right: operands, call arguments, index and slice parts,
interpolation parts. A method call evaluates the receiver first. Panics
are effects: in `f(s[10], g())` the index panics before `g` runs.

An assignment evaluates the target's operands (indexes, and the pointers
it goes through), then the value, and then locates the target and writes
it; `x op= y` reads x (locating it) before y. So a value that grows the
list its target lies in is written into the list as it is now: in `a[i].f
= g()`, `a[i].f += g()` and `a[i].xs.push(g())`, where g pushes onto the
list `a`, the write lands in `a`'s new elements. The bounds check is part of
locating: `a[5] = g()` runs g before it panics, as a missing key in
`m[k].f = g()` does (section 9.4).

### 5.4 Indexing and slicing

`s[i]` (a `u8` for strings), `s[a..b]`, `s[a..]`, `s[..b]` on strings and
slices are bounds-checked and panic when out of range; the index and bounds
may be of any integer type (`table[b]` with `b` a `u8`), and a negative
one is out of range (a negative constant is a compile error); through a
`&[]T`, `list[T]` or `&string`, `p[i]` and `p[a..b]` look through the pointer, as
`p.len` does; slicing makes a
view. `m[k]` reads a map (a missing key panics; `m.get(k)` is an option).
`&a[i]` is allowed only as a call argument (section 9.2); `&s.f` is not
allowed.

### 5.5 If expressions

`if c { a } else { b }` where a value is expected is an expression; each
branch is one expression, `else` is required, `else if` chains; only the
chosen branch is evaluated; the branches have one type (`none` and `&T`
fit `?&T`; one `none` branch makes the type `?T`, or keeps it if the other
branch is one).

`match x { arms }` where a value is expected is an expression too: each
arm one expression in braces (one arm per line, or `;` between them),
patterns and bindings as in the statement (section 6), exhaustive as the
statement is; only the chosen arm is evaluated; the arms have one type
(literals adapt to the others and to what the context wants; a `none` arm
makes the type `?T`). `return match ...` whose arms give the function's
own `!T`/`?T` passes it on, as `return f()` does.

**Arms that leave**: a branch of an if expression or an arm of a match
expression may be `return [value]`, `break`, `continue`, `panic(...)` or
`exit(...)` instead of a value. Its type is "never": it fits any type and
is left out when the arms' types are unified, so the other arms decide
(at least one must give a value). It leaves as the statement does: defers
run, pools are left (a returned string copied out), a borrow of a map
entry ends; the escape rules check it as that statement.

    n := match s {
        "a" { 1 }
        "b" { 2 }
        else { return error("bad: ${s}") }
    }
    v := if x < 0 { x } else { continue }

An if expression whose value branch is `none` needs the option type from
its context (`if c { none } else { panic("...") }` alone has none).

### 5.6 Interpolation and format specifiers

`"a ${expr} b"` builds a string from integers, floats, bools and strings
(floats print the shortest form that round-trips; NaN and infinities as
`NaN`, `+Inf`, `-Inf`). `${expr:spec}` formats with
`spec = [-][0][width][.prec][verb]`: width pads (left, or right with `-`;
counted in UTF-8 characters), `0` pads numbers with zeros, verbs `d x X o b`
for integers (sign and magnitude), `f` / `e` / `.prec` for floats. Strings
and bools take only a width.

### 5.7 Literals

`[a, b, c]` and `[]T{...}` (slices), `map[K]V{k: v, ...}`, struct and
enum literals (section 3), `&T{...}` (allocation, section 9). A trailing
comma is allowed, and needed when the closing bracket is on its own line.

### 5.8 Decimals

`decimal` is C#'s decimal: a 96-bit coefficient, a scale (places after the
point) of 0 to 28 and a sign, by value, like the integers.

- **Literals** take their exact value where a decimal is wanted:
  `price := decimal(19.90)`, `total + 0.05`, `[decimal(1.5), 2, 0.25]`,
  up to 28 digits and 28 places (else a compile error).
- `+ - *` are exact and keep the scale (`1.20 + 1` is `2.20`, `1.20 * 1.5`
  is `1.800`) as long as the result fits 96 bits; beyond that its last
  places are rounded off half-up, and a result too large at scale 0 panics
  (`decimal overflow`): decimals never wrap.
- `a / b` gives 28 significant digits (at most 28 places), rounded half-up,
  without trailing zeros: `decimal(1) / 3` is
  `0.3333333333333333333333333333`, `decimal(10.00) / 4` is `2.5`.
  `a.div(b, n)` gives n places, rounded half-up, where the business rule
  fixes them. Division by zero panics. No `%`, no bitwise operators.
- `== != < <= > >=` compare values (`1.0 == 1.00`); decimals are map keys
  (equal values are the same key) and satisfy `comparable`, `ordered`
  and `number`, so generic code works on them. They don't satisfy `key`: a
  `[K: key]` type parameter can't be a `decimal`.
- Methods: `d.round(n)` (half-up), `d.round_even(n)` (half-even),
  `d.trunc(n)` (towards zero) to n places (a scale already at most n
  stays), `d.div(b, n)`, `d.scale() int`, `d.abs()`; unary `-`.
- Conversions: `decimal(i)` from integers (exact), `decimal(f)` from floats
  (the float's shortest round-trip text: `decimal(f64(0.1))` is `0.1`;
  NaN or beyond 1e30 panics), `f64(d)` (the nearest float), `i64(d)`,
  `int(d)`, `u8(d)`... (the integer part, towards zero; out of the type's
  range panics). `s.parse_decimal() !decimal` (`-12.50`, `1.5e3`).
- Formatting: `${d}` exactly, with its scale (`12.50`); `${d:.2}` rounded
  half-up to two places, padded with zeros; widths and `-` as for numbers.
- They can't cross into C (as structs can't); a channel can carry them.

## 6. Statements

- Expression statements must be calls (or `or`/`?` uses of calls).
- `if c { } else if d { } else { }`.
- `if v := opt { } else { }`: opt is an option (`?T`), evaluated once; when
  it holds a value, v is that value (a T) in the first block, and exists
  nowhere else (it is a new name: no shadowing); otherwise the `else`
  runs. In an `else if` chain each binding is evaluated only if the ones
  before it failed. A result (`!T`) is handled first (`if v := f() or {
  ... }` is refused: `or` gives a T). Statements only (not an if
  expression).
- `for { }`, `for cond { }`, `for i in lo..hi { }`, `for x in xs { }`,
  `for i, x in xs { }` (slices and strings; `i` is an `int`; the collection
  is evaluated once and its length fixed), `for k in m { }`,
  `for k, v in m { }` (maps: the entries present at the start, in
  insertion order; the body may change the map). `for mut x in xs { }`,
  `for i, mut x in xs { }` (slices): x names the element in place, each
  use of it `xs[i]`, so `x.n = 1` changes `xs[i]`; xs is a variable or a
  field of one (anything else is held in a hidden `mut` local for the
  loop), and the body doesn't change its length. A plain loop's element
  is read-only, whatever it holds: to change it, or write through it,
  loop with `for mut`. `break`,
  `continue`.
- `match x { arms }`: on an enum, arms name variants (`Circle(c) { }`
  binds the payload; all variants must be covered or an `else` arm
  given); on integers, strings and bools, arms are constants (an `else`
  arm is required unless a bool match has both values). One arm per line:
  `Pat, Pat { block }`. As an expression: section 5.5.
- `defer stmt` / `defer { }`: runs when the enclosing block is left (by
  falling off, `return`, `break`/`continue`, `?`), newest first; it can't
  leave itself. `return v` evaluates v before the defers. `panic` and
  `exit` bypass defers.
- `pool { }`: section 9. `taskgroup { }`, `spawn f(args)`, `select { }`: section 12.
- A non-void function must end in a terminating statement (`return`, an
  `if`/`else` or `match` whose branches all terminate, `for {}` without
  `break`, `panic`/`exit`).

## 7. Errors and options

- A function returning `!T` produces `return v` or `return error(msg)`
  (also `error(kind, msg)`, `error(kind, code, msg)` and `error(e)`, below);
  in a `!?T` function, `none` and a `?T` are values too (`return none`);
  `!` (no value) may fall off its end. A `?T` function returns a value or
  `none`.
- A result must be handled where it is produced: `f() or { block }` runs
  the block on failure, with `err` (an `Error`, below) in scope; `f() or e {
  block }` names it `e` instead. The error exists only if the block uses
  it, so an `or` inside another needs a name only when both blocks use
  their error (an error), and a name that isn't used is an error; the block ends
  in a value of type T or leaves (`return`, `break`, `continue`,
  `panic(...)`). `f()?` propagates the failure to the caller (which must
  return the same kind). `return f()` passes a result of the same type on.
  An `if` expression whose branches are calls giving the same `!T` (or
  `?T`) is handled the same way, in those three places only:
  `(if follow { stat(p) } else { lstat(p) }) or { ... }`, `(...)?`,
  `return if c { f() } else { g() }`. Only the branch taken runs.
- **Errors** are values of the built-in `struct Error { kind ErrorKind,
  code int, msg string }`: `err.msg` is the message (an `Error` is not a
  string: interpolating or passing one needs `.msg`), `err.kind` what kind
  of failure it is, `err.code` a number that goes with it. `enum
  ErrorKind` is fixed: `Other`, `Custom`, `System`, `NotFound`, `Exists`,
  `Denied`, `NotDir`, `IsDir`, `NotEmpty`, `Invalid`, `Interrupted`,
  `WouldBlock`, `Broken`, `TooLarge`, `Cancelled`, `TimedOut` (the last
  two from waits, section 12). `error(msg)` is `Other` with code 0;
  `error(kind, msg)` and `error(kind, code, msg)` (code any integer type)
  set them. `Custom`'s code is the program's own. A system error's code is
  its errno: `error(ErrorKind.System, errno, msg)` takes its kind from the
  errno (`ENOENT` is `NotFound`, `EEXIST` `Exists`, `EACCES`/`EPERM`
  `Denied`, ...; one none fits stays `System`) and keeps the errno in
  `code` whatever the kind, so `err.code == C.ENOSPC` works for any of
  them. Adding context keeps both: `return error(err.kind, err.code,
  "${path}: ${err.msg}")`. `error(...)` fails only when it is the value
  of a `return` in a `!T` function (in a `!Error` function too: `return e`
  is then the success). Anywhere else it makes an `Error` value, so a
  helper can build one (`fn invalid(s string) Error { return
  error(ErrorKind.Invalid, "invalid date '${s}'") }`) and `return
  error(e)` fails with an `Error` already made: `return error(invalid(s))`.
  An `Error` holds its message, so the pool rules apply to it as to any
  struct holding a string. `error(...)` as a statement, its value unused,
  is an error. The built-in failures have kinds too (`io.read_file`:
  the system's; `parse_int`, `parse_float`: `Invalid`, or `TooLarge` out of
  range).
- `?T` is a value type (variables, fields, elements, map values). Use one
  with `o or { default }`, `o?`, `o == none`, or `if v := o { }` (section
  6). There is no flow typing: `o != none` doesn't unwrap o. `x or { none }` where a `?T` is expected turns a
  result into an option.
- `panic(msg)` prints `file:line: panic: msg` to stderr and exits with
  status 2 (`GX_ABORT=1`: abort, for a core dump). **A panic ends the
  program**, from any task or thread; there is no recovering from one:
  panics are for bugs, failures that a program
  expects are `!T`. Tasks share data without locks because nothing runs
  between two waits, so a panic recovered halfway through an update would
  leave it half done with nothing to say so. Defers don't run; stdout is
  flushed, as `exit` does. The first panic reports; one in another thread at
  the same time waits for it to end the program, so there is one message.
  A panic in a task adds a second line, `in the task spawned at file:line`.
  Out-of-range indexes, failed asserts, `GX_MAX_MEMORY` and the other
  run-time checks are panics too. Servers that must outlive a bug run
  several processes, `proc.supervise` keeping them.
- **Stack overflow** is a panic without a line: `prog.gx: panic: stack
  overflow in main (recursion too deep?)` (or `in a task`, `in a parallel
  worker`), status 2. A handler on a stack of its own recognises a fault
  in the stack's guard region; what stdout still holds is lost (it runs as
  a signal handler). Any other fault (in C code) keeps its default
  action. Not with `-s` (it needs POSIX), nor under AddressSanitizer or
  ThreadSanitizer (they report it themselves); `GX_ABORT=1`: the default
  action.

## 8. Functions and methods

- `fn name(a T, b U) R { }`; parameters are immutable (a number, string, enum or plain struct is the function's own copy and may be changed; section 9.10). Trailing commas are
  allowed in parameter and argument lists.
- **Methods**: `fn (r T) name(...)`, `fn (r &T) name(...)` (reads only)
  or `fn (mut r &T) name(...)` (writes its receiver) on a struct or enum
  of the module. `x.m()` passes the receiver as declared (taking `&x` for
  a `&T` method, which for a `mut` one needs a mutable place; copying
  `*x` for a `T` method). Through a read-only value (section 9.9) only
  methods that don't write their receiver are called, and `T` methods when
  a copy of a T has nothing writable in it. A method may not share a field's name; `x.m` without a call
  is a method value (below).
- **Function values**: a top-level function (`f`, `m.f`, `f[T]`) is a
  value of type `fn(T, U) R`; calls go through any expression of function
  type (a variable, a field without a method of that name, an element, a
  call result).
- **Bound values**: `bind(f, x)`, f a function's name, is f with its first
  parameter fixed to x, a value of the type of the rest:

      fn by(o &Opts, a int, b int) bool { ... }
      xs.sort(bind(by, &opts))            // a fn(int, int) bool
      collections.filter(words, bind(longer, 3))   // longer(n int, s string) bool

  A pointer x (`&T`, `?&T`) is held as it is; any other value is copied
  into the current arena when bind runs, so later changes to the variable
  aren't seen. One value, the first parameter: functions take their
  context first, as methods take their receiver; several values go in a
  struct.
- **Function literals**: `fn(a T, b U) R { body }` where an expression is
  expected is a function of its own, written in place:
  `xs.sort(fn(a int, b int) bool { return a > b })`. It captures nothing:
  the locals and parameters of the function around it aren't visible in
  its body (bind what it needs: `bind(fn(o &Opts, a int, b int) bool {
  ... }, &opts)`), nor are the type parameters of a generic function
  around it. It is a plain function value; in C, `gxl_<module>_<line>_<column>`.
- **Method values**: `x.m`, m a method of x's type, is m bound to its
  receiver, passed as a call would pass it: a `&T` method binds `&x` (a
  mutable place) or the pointer x, a `T` method a copy of x (or of `*x`).
- A function value is two words, code and context. Making one costs
  nothing but bind's copy of a value that isn't a pointer. They compare
  with `==`: the same function with the same context (the same pointer;
  two copies made by bind are different contexts). What a bound value
  holds falls under the escape rules (section 9.2).

### 8.1 Generics

<!-- gx:auto -->
```
fn max[T: ordered](a T, b T) T { return if a > b { a } else { b } }
struct Stack[T] { items list[T] }
fn (mut s &Stack[T]) push(keep x T) { s.items.push(x) }

n := max(3, 7)                                  // T = int, from the arguments
mut s := &Stack[string]{items: list[string]{}}  // struct types name their arguments
```

- Functions and structs take type parameters: `fn f[T, U: key](...)`,
  `struct S[K: key, V] {...}`. Methods of a generic struct use its
  parameters (`fn (s &Stack[T]) m(...)`; the receiver names them) and have
  none of their own. Enums are not generic.
- **Constraints**: none (any value type: copy, store, pass),
  `comparable` (`==`, `!=`), `ordered` (also `<` ... `>=`, `sort()`),
  `number` (also arithmetic; literals adapt to T; `T(x)` converts), `key`
  (usable as a map key: integers, strings, bools, pointers; implies
  comparable), or an interface (8.2: `[W: Writer]`, T has its methods, so
  a `&T` can call them). `number` implies `ordered`
  implies `comparable`. Anything else is done through a function parameter
  (`fn(T, T) bool`), bound to what it needs (`xs.sort(bind(less, &opts))`).
- **Inference**: a call's type arguments come from its arguments' types,
  matched against the parameter types (through `[]T`, `&T`, `?T`, maps,
  function types and generic structs); literals and `none` are typed after
  the others. A type parameter neither given nor decided is an error.
- **Explicit type arguments**: `make[int]()`, `pair[string, []int](k, v)`,
  `m.max[i64](a, b)`; a prefix may be given and the rest inferred
  (`pair[string](k, 7)`). `f[T]` with every argument given is a function
  value (`apply(xs, first[int])`). Brackets after a generic function's
  name hold types: `f[x]` is an index only when f isn't generic.
- A struct literal or type names all arguments: `Stack[int]{...}`,
  `m.Stack[int]`, `?&Node[T]`.
- **Checking**: a generic body is checked once, with each parameter as an
  opaque type allowing only what its constraint allows; errors are found
  without any use. Each distinct set of type arguments makes an
  **instance**: a copy of the declaration checked with the concrete types,
  and escape-analysed on its own (`put[int]` may be called where
  `put[string]` would let pool data escape). Instances are emitted as
  separate C functions and structs (`gx_NAME__gN`, `gxs_gN_NAME`).
  Instantiation deeper than 64 levels is an error.
- `C` (reserved) and builtin names can't be type parameter names.

### 8.2 Interfaces

<!-- gx:auto -->
```
interface Writer {
	fn (mut) write(s string) !            // (mut): the method writes its receiver
}

struct Counter { n int }
fn (mut c &Counter) write(s string) ! { c.n += s.len }

fn greet(w Writer, who string) ! { w.write("hello, ${who}\n")? }

mut c := Counter{n: 0}
greet(&c, "ann") or {}                  // &Counter fits Writer: nothing to declare
sinks := [Writer(&Counter{n: 0}), Writer(&Counter{n: 1})]
fn fill[W: Writer](mut w &W) ! { w.write("x")? }   // the same interface as a constraint
```

- `interface I { fn m(params) R ... }` at the top level (`pub` to export
  it), at least one method, each named once; no bodies, no type
  parameters, no other interfaces inside (not yet).
- A `&T` **fits** I when T (a struct or enum, generic instances included)
  has a method of each of I's names with the same parameter and result
  types, declared on `T` or `&T`, and visible where the conversion is
  (`pub`, or in the same module). Nothing names the interfaces a type
  fits.
- **Conversion**: a `&T` that fits I converts to I (and to `?I`) wherever
  a value is expected: arguments, assignments, returns, fields, elements;
  `I(&x)` writes it out (`[I(&a), I(&b)]`). A `T` itself converts too,
  **copied into the interface value**, when every method I asks for is
  declared on `T` (not `&T`: a copy is then never observed) and T is at
  most two words of numbers, bools and slab handles (structs of them),
  as handles are: `io.Writer(io.stdout())`, `Sink(conn)`. Nothing is
  allocated. Otherwise the error says to pass `&x`. One interface doesn't
  convert to another.
- A value of I holds the pointer, or the small T itself, and T's table of
  I's methods (three words). It is never null (`?I` for none: unwrap it
  first). `w.m(args)` calls T's method through the table, its receiver the
  pointer (a `T` method gets `*p`) or the copy inside. No `==` (not yet), no type switch (a closed set
  of kinds is an enum), no method values (`w.m` must be called), not in
  channels or `lift()` (it holds a pointer), not a map key.
- **Memory**: a value of I is the pointer it holds (section 9.2): it can't
  outlive the memory it points to, so a local's address converts only for
  a call (`greet(&c, ...)`); one stored in a field or element points to
  allocated memory (`&T{...}`). A call through it is checked against that
  method of every type that becomes I anywhere in the program (as a call
  through a function value is against every function bound with its type):
  a correct call can be rejected because another type's method keeps what
  it is given. A function generic over `[W: I]` is checked per type
  instead, and its calls are direct. Cost of a call through a value of I,
  measured on a merge sort's comparator (tests/bench/iface.gx): +17%
  against a constraint, +30% if the program makes I from both pointers and
  values (each call then asks the table which it holds).
- C: `struct gxs_I { union { void *p; uint64_t w[2]; } d; const struct
  gxv_I *vt; }`, a table `gxv_I_T` per type that becomes I as a pointer
  and `gxv_I_T_v` as a value (its methods' bound thunks, and `byval`),
  calls `gxi_I_m(w, args)`.

## 9. Memory

G has no garbage collector and no manual `free`: memory lives in
arenas, and the compiler checks that nothing outlives its arena.

### 9.1 Arenas and pools

- Strings, slices, struct allocations (`&T{...}`) and map headers are
  allocated in the **current arena**: the global arena (freed at exit), or
  the innermost `pool { }` running. A pool's arena is freed when the block
  is left by any path (after its defers). Pools are dynamic: functions
  called inside a pool allocate in it. A pool's chunks go back to a small
  cache of its thread (up to four 4 KB and two 64 KB chunks) for the next
  pool, so a pool per loop iteration costs no malloc or free; kept chunks
  are not counted by `GX_MAX_MEMORY`. An arena's first chunk is 4 KB in a
  pool and 1 KB in a task's or the program's (an idle task that allocated
  a little holds little), its later ones 64 KB.
- `for <head> pool { }` is `for <head> { pool { } }`: each iteration's body
  is a pool, and the head (condition, collection, range bounds) runs outside
  it. `for pool { }` is the infinite loop. `break`, `continue` and `return`
  leave the pool like any block.
- `lift(x)` deep-copies a string, slice, map, option, or struct or enum
  holding them, into the arena under the innermost pool. It can't copy
  pointers to structs or function values (which may be bound to one).
- `return v` and `?` from inside pools copy the returned value or message
  into the arena the function was entered with.
- `GX_MAX_MEMORY=n` makes a program panic when its arenas and owners would
  hold more than n; `GX_STATS=1` reports at exit what they held;
  `GX_POOL_DEBUG=1` poisons freed pool memory, so a use after free shows;
  `GX_BORROW_TRAP=1` stops a program when a map changes while a loop reads it
  in place (section 9.10, exclusivity). Each in full: [gx.1](gx.1), ENVIRONMENT.
- A **warning** marks a loop in `main` or in a spawned function that
  allocates outside every pool on every iteration: that arena is freed only
  at exit (when the task ends). It counts loops without a bound (`for { }`,
  `for cond { }`, a range to neither a constant nor a `.len`), and any loop
  inside one (it repeats with it); the warning is at the innermost that
  counts. It counts concatenation, interpolation, literals that allocate,
  map reads that copy, and calls to functions or builtins that allocate
  (through a function value: any function of its type used as a value);
  not what the loop pushes or extends onto a list (directly, or through a
  variable), nor an interpolation passed straight to `print`, `println`,
  `eprint` or `eprintln` (its parts still count).
  What is made on the way out of a loop doesn't count toward it: in a block
  whose last statement is a `return`, `panic(...)` or `exit(...)`, or a
  `break` (which leaves only the innermost loop), with no other `break` or
  `continue` out of the block; and the message of `return error(...)`,
  `panic(...)` and `assert`. A function's allocations made only on the way
  to `return error(...)` count in a caller where the failure is handled
  without leaving the loop (`f() or { continue }`, `f() or { 0 }`), and
  not where it leaves (`f() or { break }`, `f()?`, `return f()`). A loop
  to a constant counts too where it calls a function that allocates in
  its caller's arena in a loop of its own, or calls one that does (the
  call "grows": how much it makes depends on its input, so `for i in 0..200
  { t += sum(m) }` makes 200 times what m's size decides); over a
  collection or to a length it still doesn't. The fix is a `pool { }`
  around the loop's body.
- A slice literal of constants (number, char, bool and string literals,
  `T(literal)`) bound to an immutable local that is only read (indexed,
  `.len`, `clone()`, looped over, interpolated, passed for a read-only `[]T`
  parameter) is static data, as a constant table is: nothing is
  allocated, in a loop or out of one, and it doesn't count toward the
  warning above. Any other use (passed for a `[]T`, assigned, stored,
  sliced, returned) makes it the array made on every evaluation it was.
- `print("...${x}...")` (and `println`, `eprint`, `eprintln`) computes
  the parts where it is, left to right as always, then formats them and
  joins the line in a scratch arena of the thread's that the next such
  print reuses: printing in a loop doesn't grow the arena it runs in.

### 9.2 Escape rules

The checker is meant to reject every program in which a value could outlive
the arena it lives in (a small formal core of these rules, with a hand proof and an
executable model: [CORE.md](project/CORE.md)):

- Inside a pool, a value made in the pool (by a call, concatenation,
  interpolation, `string(b)`, `string(p, n)`, a literal that allocates, a
  map read; or `string(p)`/`cview` of a pool string's `cstr()` or a pool
  slice's `cptr()`) can't be stored where it outlives the pool (an outer
  variable or its fields, an outer slice, memory behind a pointer) unless
  wrapped in `lift()`. A pointer allocated inside a pool can't be stored
  outside it, returned from inside it, kept, or converted to `&void`.
- A call that returns `!T` is a call that gives a `T`: what `?` or `or`
  takes out of it falls under these rules as any call's result does.
- What a function may store through a parameter is in its signature
  (section 9.10): `into` on one it stores data it makes itself through,
  `keep` on one it keeps past the call (stores, or stores the data of
  through another parameter); its body is held to them. Inside a pool,
  memory from outside the pool may be given for an `into` parameter not
  at all (the data made there is the pool's), and what is given for a
  `keep` one must live as long as the memory it may be stored in (a
  static value, a value made outside the pool, or `lift(x)`; for a
  pointer, memory allocated outside the pool). So `add(outer, lift(s))`,
  where `fn add(mut b &Box, keep s string)` does `b.items.push(s)`, is
  accepted; a helper that stores a string it builds into outer memory
  isn't (give it memory of the pool, or keep the string in a `cell`).
- **Local addresses**: `&x` points at the stack, so it may live only in
  local variables and call arguments: it can't be returned, assigned, put
  in a literal, pushed, stored through a pointer, or passed to a parameter
  the callee keeps. A call's result is as local as the arguments it may
  return.
- **Element addresses**: `&a[i]` (and `&a[i].f`) points into a slice's
  (or list's) elements, which replacing the slice (or a push onto the
  list) would leave behind. It may only be a call's argument
  (of a G or C function or a function value; not `spawn`, `defer`,
  builtins), for a parameter the callee neither keeps nor returns. `a` must
  be a `mut` local variable (or a field of one, not through a pointer or
  another slice) whose own address isn't taken (`&a`, a `&T` method on
  it): then nothing the call does can replace `a`, so the pointer can't be
  left at the old elements. For a local list `l`, `&l[i]` is given the
  same way, unless the call may change `l` (section 9.3). `x.m()` on an element (`a[i].m()`, `p.xs[i].m()`)
  passes the element's address the same way.
- **Bound values** (section 8) hold their context as a struct holds a
  pointer: bound to a local's address (`bind(f, &x)`, or `x.m` for a `&T`
  method on a local x) a value may live only in locals and arguments;
  bound to memory of a pool, or copied there by bind, it can't be stored
  outside the pool. A call through a function value may store its
  arguments' data into what the value is bound to: inside a pool, it is
  given pool data only if what it is bound to is the pool's too (`f :=
  bind(g, p)`, p a fresh `&S{...}` of the pool, or a variable holding
  one), or no function of that type that is bound or used as a value
  stores through its parameters.
- **Threads** (section 12): in `parallel(n, work)`, work may not write
  through what it is bound to (a writes summary per function and
  parameter, through calls and function values).
- **Tasks** (section 12): `spawn f(args)` is checked as `pool { f(args) }`
  placed where its taskgroup is. What the task can reach through its arguments
  must outlive the taskgroup: no value made in a pool opened inside the taskgroup
  (`lift()` it), no address of a variable declared inside the taskgroup, no
  other pointer to a local variable; and f may not store through a
  parameter it is given anything for (the task's data dies with it); maps
  copy the strings and slices stored in them, so tasks can fill a shared map
  (pointers stored in a map are not copied, and count as stores).
- The rules are conservative (some safe programs are rejected: do such
  work outside the pool). They are fuzzed: `make fuzz` (section 14),
  with `gxc -P` checking each store G code makes (not C's) as it runs; and
  their tests are
  tested: `GXC_MUTATE=n` (or `all`) turns escape error n off, and `make
  mutate` checks that each `tests/check` program it then lets by is
  caught at run time (by `-P`, AddressSanitizer or ThreadSanitizer). Why
  each rule is enough, and what it is stricter than needed in:
  [INVARIANTS.md](project/INVARIANTS.md).

### 9.3 Slices and lists

A slice `[]T` is a view of elements: a pointer and a length. Its elements
can be read, written (where the slice isn't read-only, section 9.9),
sliced, sorted and looped over; copies of a slice share its elements, so
a write through one is seen through every other. A slice can't grow:
`push` and `extend` on a `[]T` are refused, with a note at the
declaration to make a list instead. A subslice `xs[a..b]` is a view of
the same elements. `xs.clone()` is a writable copy of any slice (in the
current arena); `[]T.zero(n)` makes n zero elements.

A list `list[T]` grows. It is a reference, as a map is: copying it (an
assignment, a struct copy, an argument) shares the list, its elements and
its growth, so a push through any copy is seen through all. It lives in
the arena it was made in (header and storage); growth doubles there, also
when a helper pushes onto it from a pool, so the memory goes with that
arena. `list[T]{a, b}` makes one; `list(xs)` makes one of a slice's
elements (a copy).

- `l.push(x)`, `l.extend(xs)` (a slice, a list, or for a `list[u8]` a
  string), `l.insert(i, x)` (panics past the end), `l.pop() ?T` (none when
  empty), `l.clear()`, `l.sort()`, `l[i]`, `l.get(i) ?T` (none out of
  range; a slice's too), `l.len`, `for x in l`.
- `l.take()` gives the elements as a slice of their own and leaves the
  list empty (later pushes start new storage); `l.clone()` copies them
  into a slice.
- A list given where a `[]T` is wanted, `l[a..b]`, and `*l` are views of
  its storage. A push that moves the storage would leave such a view on
  the old elements, so a view of a list is a borrow: while one bound to a
  local is still used (to its last use; a use in a loop the view is made
  outside of lasts to the loop's end), the list doesn't change length
  (`push`, `extend`, `insert`, `pop`, `clear`, `take`, or the list given to
  a callee that may write it), and a loop over a list doesn't change it in
  its body (section 9.10, exclusivity). A view of a list is second-class:
  it lives in locals and arguments; stored (a field, an element, a
  literal, a push), kept by a callee, bound, spawned, or returned (unless
  the list is a parameter's, whose callers then borrow it), it is refused.
  A call's result that may view a list or a view given borrows it too.
  Through memory another path also reaches, a list isn't followed: such a
  stale view loses writes, never memory (arenas don't free on growth).
- `&l[i]` of a local list may be a call's argument, as `&a[i]` of a local
  slice may, unless the call may change the list.
- A list can't be a map's, cell's or slab's value (directly or in what
  they hold) yet; hold a `&T` to what holds the list. It has no zero value
  (a struct holding one has none, as one holding a map hasn't), and
  `lift()` doesn't copy it (it is a pointer): extend a list made outside
  the pool instead.
- `string(l)` and `print(l)` of a `list[u8]` read its bytes.

A slice or list that is only read is taken without `mut` (section 9.9):
reading, `len`, slicing, `for in`, `clone()`, `extend` from it, `string(b)`
and `print(b)` all work through a read-only one. `s.bytes()` is a
string's own bytes, read-only, no copy; a `[]u8` becomes a string only by
copying (`string(b)`), since the slice could still change it.

### 9.4 Maps own their entries

- `m[k] = v` copies a new string key and v's strings and slices (through
  structs, enums, options, slice elements) into storage of the entry's
  own; overwriting frees the value's old copy, `remove` the entry's.
  Pointers and maps inside v are stored as they are (references, under the
  escape rules). So storing pool data into an outer map needs no `lift`.
  A pointer key is a reference too: a pointer into a pool can't become a
  key of a map outliving it, a local's address can't be a key, and `lift`
  can't copy a map with pointer keys.
- **Reads copy what they take out, and only that**, into the current
  arena; the rest is read in place. `m[k]` as a whole and `m.get(k)` copy
  the value's strings and slices; a path through an entry copies only what
  it ends at: `m[k].n`, `m[k].name.len`, `m[k].tags[i].len` copy nothing,
  `m[k].name` copies the name, `m[k].tags` the slice (with its strings).
  An index or bound with a call in it (`m[k].tags[f()]`) copies at the
  last part before it (the slice), since the call could change m.
  `m.keys()` copies every key. What is copied is a value made in the
  current pool. Numbers, bools and pointers aren't copied (pointers are
  references the escape rules already follow).
- **`for k, v in m` reads each entry in place**: k and v are the entry,
  not copies. Each use takes out what it ends at, as a path through `m[k]`
  does (`v.n` and `v.tags.len` copy nothing, `x := v.name` copies the
  name, `r := v` the whole value, each time it runs), except where the
  value is only read on the spot: an interpolation's part, an operand of a
  comparison or a string concatenation, a map key, a value stored into a
  map (which copies it anyway), and print's argument read the entry itself.
  The loop keeps what the body overwrites or deletes alive to the end of
  the iteration, so k and v hold the entry as it was when the iteration
  began, whatever the body does to m; the old copies are freed then. A
  use inside a pool in the loop's body is the pool's (store `lift(...)` outside it), as `m[k]`
  there would be.
- **`x := m[k]` names the entry** the same way, x immutable (also `x :=
  m[k].tags`, `x := c[]` of a cell, and `x := v.tags` from a loop's
  entry): nothing is copied when x is bound; each use of x takes out what
  it ends at, as a loop's v does. The entry stays readable through x to
  the end of x's block, whatever happens to m meanwhile (overwritten or
  deleted, its old copy is freed when the block ends); other entries'
  old copies are freed at once, so x holds at most its own entry. `mut x
  := m[k]` is a copy, as before.
- `m[k].f = v`, `m[k].f op= v`, `m[k].f++` change a field in place when the
  map doesn't own it (numbers, bools, pointers): m and k, then v, then the
  lookup (a missing key panics) and the write; no pointer into the table
  is held while v runs. Fields the map owns, `m[k].sort()` and `mut &T`
  methods on `m[k]` are errors: copy out, change, store back.
- Order is insertion order everywhere; rewriting a key keeps its place.
  Map tables are freed with the arena the map was made in.

### 9.5 Cells

A `cell[T]` holds one value of any value type, owned the way a map owns
its entries (9.4): it is a map with one slot.

- `c := cell(v)` (T from v) or `cell[T](v)` makes one, in the current
  arena; `cell[?T](none)` for an empty start.
- `c[] = v` copies v's strings and slices into the cell's own storage and
  frees the copy it replaces: storing a value made in a pool into an outer
  cell needs no `lift()`, and memory stays bounded however often it is
  replaced. Pointers and maps inside v are stored as they are (the escape
  rules apply, as for maps). The cell is written, so its binding says
  `mut`, as a map's does.
- `c[]` copies the value out into the current arena; `c[].n` and `x :=
  c[]` read it in place, as `m[k]` does (section 9.4). The empty index is
  a cell's key: list, map, slab and cell are read and written the same way
  (`xs[i]`, `m[k]`, `s[h]`, `c[]`).
- A cell is a reference: copies share it. It has no `len`, key or
  iteration.

It is how state outlives the pools of a loop: the previous line of a file,
a counter, the current best (coreutils' `uniq` and `comm`).

### 9.6 What allocates

Every allocation goes to the **current arena** (the innermost `pool`
running, else the program's or the task's), except where the table says
otherwise. A function allocates in its caller's arena unless it opens a
pool of its own; `gxc -a` lists where (section 9.7).

| Construct | Allocates | Where, and until when |
|---|---|---|
| numbers, bools, struct and enum values, `x := y` | nothing | by value (a struct's slices, maps and pointers are shared, not copied) |
| `"literal"`, constant tables | nothing | static |
| `s[a..b]`, `s.trim()`, pieces of `split` / `fields`, `s.bytes()`, `s.cstr()`, `xs[a..b]` | nothing | views of what they come from |
| `"a${x}b"`, `a + b`, `s += t` | the new string | current arena |
| `print("...${x}...")` (and `println`, `eprint`, `eprintln`) | the line | the thread's scratch arena, reused by the next print: nothing grows |
| `s.split(sep)`, `s.fields()`, `s.replace(a, b)`, `xs.join(sep)`, `string(b)`, `string(p, n)`, `xs.clone()`, `[]T.zero(n)`, `io.read_line()`, `io.read_file(p)` | the result | current arena |
| `string(p)` of a `&C.char` | nothing | wraps C memory |
| `[a, b]`, `[]T{...}` | the elements' array (`[]T{}`: nothing) | current arena |
| `list[T]{...}`, `list(xs)` | the list's header and storage | current arena |
| `l.push(x)`, `l.extend(ys)`, `l.insert(i, x)` | a doubled array when full | the list's own arena (where it was made), not the current one; the outgrown array stays until that arena is freed |
| `&T{...}`, `&E.V{...}` | the struct | current arena |
| `map[K]V{}`, `cell(v)`, `chan[T](n)` | the header | current arena; entries, the cell's value and queued values are owned (below) |
| `m[k] = v`, `c[] = v`, `ch.send(v)` | a copy of v's strings and slices (and of a new string key) | owned by the map, cell or channel; freed when overwritten, deleted or received, the rest with the arena of the map. A map or slab copies a key's or value's strings and slices into one block, sized first; a block given back (overwrite, delete, remove) is kept for the next entry (blocks of 16 B to 4 KB, at most one per live entry, plus 8; larger blocks are freed) |
| `m[k]`, `m.get(k)`, `c[]`, `ch.recv()` | a copy of the value's strings and slices | current arena (nothing for numbers and pointers) |
| `m[k].f`, `m[k].xs[i]`, `m[k].s.len` | only what the path ends at | current arena (section 9.4) |
| `for k, v in m`, `x := m[k]`, `x := c[]` | nothing; a use copies what it takes out | current arena (section 9.4); `mut x := m[k]` copies the value |
| `m[k].clone()`, `m[k].f.clone()`, `s[h].clone()`, `c[].clone()` | a copy of what the path ends at (strings and slices) | current arena; the value is its own, where `x := m[k]` is a borrow of the entry and `mut x := m[k]` a writable copy (gxc warns of a `mut` nothing writes, and says to write `.clone()`) |
| `m.keys()` | the slice and a copy of every key | current arena |
| `slab[T]()`, `s.add(v)`, `s[h] = v`, `s.remove(h)` | the header; a copy of v's strings and slices | owned by the slab as a map's entries (freed by `remove` and replacing); its slot table and entries outside the arenas, freed with the slab's arena |
| `s[h]`, `s[h].f`, `for h, v in s`, `x := s[h]` | as the same reads of a map | section 9.4 |
| `lift(x)` | a deep copy | the arena under the innermost pool |
| `return v`, `?` from inside a pool | a copy of v (or the message) | the arena the function was entered with |
| `error("literal")` | nothing | static; `error("...${x}")` makes its message (on the way out) |
| `bind(f, p)`, `x.m` (a `&T` method), function literals | nothing | a pointer is held as it is; literals capture nothing |
| `bind(f, v)` (v not a pointer), `x.m` (a `T` method) | a copy of v | current arena |
| `defer`, `match`, `if`, calls, `?`, `or { }` | nothing of their own | defers are inlined; options and results are values |
| `spawn f(x)` | the task | its stack (reused from a free list) and an arena of its own, freed when it ends |

**What frees memory**: leaving a `pool` (its whole arena), the end of a
task (its arena), the program's exit (its arena), and the owners: a map
entry overwritten or deleted, a cell set again, a value received from a
channel (a map's or slab's blocks are kept for its next entries, up to
the bound above, and freed with the map). Nothing else frees anything; there is no garbage collector and
no `free`.

### 9.7 Seeing it: `gxc -a` and `noalloc`

- `gxc -a FILE` (`gx allocs FILE`) prints, for each function of FILE,
  whether it allocates in its caller's arena (main: the program's), and
  every place it does: what (an interpolation, `label()`, a copy of
  `.name` out of a map entry, ...), and whether it is only on the way to
  a failure, kept (pushed onto a list), or in a loop. What a function
  makes in its own pools isn't listed: it is freed before it returns.
  The language server's hover on a function says the same in one line.
- `noalloc fn f(...)` (also `pub noalloc fn`, and `noalloc nowait fn` in
  either order) promises that it
  allocates nothing in its caller's arena, failures included: the checker
  rejects the program at the first place it does (`width allocates in its
  caller's arena (label()), but is declared noalloc`). Pools inside it are
  allowed, so a function can do any work and still promise it; error
  messages must then be literals. A `noalloc` function can be called in
  any loop without growing anything. `noalloc` is a word only right
  before `fn` (or `nowait fn`), a name elsewhere, and goes before a
  function with a body: not a `fn C.` declaration, a test, or an
  interface method. It is the memory counterpart of `nowait` (section
  12): both are qualifiers before `fn`, checked from what gxc infers for
  every function, and they combine (`noalloc nowait fn`, either order).

### 9.8 Slabs

A `slab[T]` holds entries of type T named by handles (`id[T]`) instead of
keys: the answer to a graph that changes over a long run (an order book's
orders and price levels), where pointers would keep everything ever
allocated (section 9.1) and maps would hash on every link followed.

    orders := slab[Order]()
    h := orders.add(Order{owner: "ann", qty: 5, next: none})   // an id[Order]
    orders[h].qty -= 2                     // in place: a field the slab doesn't own
    o := orders[h]                         // names the entry (section 9.4)
    orders.remove(h)                       // its strings freed; h is stale from now on
    orders.get(h) == none                  // true; orders[h] would panic

- `slab[T]()` makes an empty one (in the current arena, like a map; its
  table and entries live outside the arenas and are freed with it). A
  slab is a reference: copies share it.
- `s.add(v)` copies v in as `m[k] = v` does (strings and slices; pointers
  and maps inside are kept as they are, under the escape rules: a pointer
  into a pool can't go into a slab that outlives it) and returns a new
  handle. `s[h] = v` replaces the entry (the old copy freed).
- `s[h]` reads the entry as a map read does (section 9.4: paths in place,
  copying only what they end at; `x := s[h]` names the entry); `s[h].f =
  v`, `op=` and `++` change a field the slab doesn't own in place. A
  stale or foreign handle panics (`stale or foreign id`); `s.get(h) ?T`
  and `s.has(h)` don't. `s.remove(h)` frees the entry and returns whether
  h named one. `s.len`; `for h, v in s` and `for h in s` go through the
  entries in slot order (a new entry may take the slot of a removed one,
  so this isn't the order they were added in), read in place as a loop
  over a map does; an entry added during the loop is visited if it takes a
  free slot the loop hasn't reached. Entries never move: a handle is
  checked and followed with one load.
- **Handles**: `id[T]` is one word, a slot and a generation. Removing an
  entry gives its slot a new generation, so an old handle is stale and
  never names the slot's next entry. Each slab starts its generations at a
  number of its own (the count of slabs made so far, scrambled), so a
  handle of another `slab[T]` is foreign and caught too, but for about 1
  in 4 billion. Nothing is random: a program run on the same input makes
  the same handles (except slabs made by `parallel` workers in several
  threads, which may be numbered in another order). A handle compares
  with `==`, is a map key (`map[id[T]]V`), goes through channels, prints
  as its number (`${h}`, `u64(h)`); it has no arithmetic, no order, and
  only `add()` makes one (`id` is a type name only: `id[T]`, never a
  value). A `?id[T]` (a link: `none` for none) is one word, as a `?&T`
  is (no generation is 0, so 0 is none), and compares with an `id[T]`
  directly: `o.next == h` (as `p == q` for a `?&T` and a `&T`).
- `lift()` can't copy a slab (its handles name its slots); returning one
  from inside a pool copies it with the same slots and generations, so
  its handles still name its entries.
- `id` is free as a name for variables and fields; `slab` is a builtin.


### 9.9 Read-only

What isn't `mut` is read-only (section 9.10): a parameter, receiver or
local without `mut`, and what is read through it (a parameter or receiver
of a type copied whole is its own copy, not read-only: section 9.10). Nothing is written
through a read-only value. There is no spelling for it in a type: it is
a view a name has, of the same representation (`const` in a type is an
error that says to drop it; `gx fix` does).

- Refused through one: assignment, `++`, `*p = v`, a method that writes
  its receiver, a slice's `sort` and `cptr()`, a list's `push`, `extend`,
  `insert`, `pop`, `clear` and `take`, a map's `remove` (a slab's `add`,
  `remove`), a store into a map, slab or cell (`m[k] = v`, `c[] = v`),
  any channel operation, an element's address
  (`&a[i]`), and a call of a function or interface value that writes what
  it holds when read out of one (`p.f()`, `ws[0].m()`).
- It is deep: what is read through it is read-only too (a slice field, a
  pointer field, a `?&U`, an element); numbers, strings, enums and
  structs of such things are copied out as they are.
- What would give a writable copy (a map, channel, function or interface
  value, a struct holding a slice or pointer, an enum whose variants do)
  is read only in place: `p.m[k]`, `p.m.len`, `p.inner.xs[0]`, or bound in
  place (`x := p.inner`, `for row in p.rows`, `if v := p.opt`, a
  `match *p` arm's binding), the binding read-only itself. `==` and `!=`
  compare in place too. A map's `get` through one gives the value
  read-only; a value without a read-only form is refused.
- `&x` of an immutable binding is read-only. `&x` of a binding that names
  a map entry in place (`x := m[k]`, a map loop's `v`) is refused: the
  map may move the entry.
- Owners (a map, slab, cell, list or channel) are references and follow
  the same rule: a local one that is written says `mut` (`mut m :=
  map[string]int{}`, `mut c := cell(0)`), as a parameter does (`fn add(mut
  m map[string]int)`). Unwritten, an owner is a read-only view: a function
  taking `m map[string]int` only reads it, which its callers know from the
  signature, and it is what `parallel` workers may share (section 12).
- A writable value is given where a read-only one is taken, for free;
  nothing goes the other way (C can, as it can anything).
- Methods that don't write their receiver (`fn (r &T) m()`), and `T` ones
  when a copy of a T has nothing writable in it, are called through one.
  An interface value holds a read-only `&T` when every method it asks for
  is one of those.
- It is about writes, not lifetimes: the escape rules (section 9.2) apply
  as to any `&T`. It means "not written through this": another name for
  the same memory may still change it, where exclusivity (section 9.10)
  allows.

### 9.10 The marks

(The grammar of `mut`, `into` and `keep` in signatures and function types is in
[GRAMMAR.md](GRAMMAR.md).)

A function says in its signature what it does with what it is given, and
the checker holds its body and its callers to that: the escape rules
(section 9.2) are checked from signatures, not inferred across functions.
The rules are four sentences, and every error names the one it falls
under:

1. Every value has a home (the arena it was made in).
2. Nothing points at a home that dies sooner.
3. Borrows don't outlive the call or scope that made them.
4. While you change something, nothing else touches it (exclusivity,
   below).

**The judgment in one place.** A pool has an arena of its own, and a value
made in it has that depth; `lift` copies a value out one pool; a local's
address (`&x`) is a slot of its block, which dies before any arena inside
the block does. The first three sentences come to five checks, each with the
marks of the signature as its only input (the calculus is
[CORE.md](project/CORE.md) 3.5 to 3.7, with a hand proof and an executable
model):

- *into*: an argument for an `into` parameter whose type can hold a
  pointer is no older than the caller's current arena (inside a pool,
  nothing from outside it), because what the callee makes is stored in that
  arena.
- *keep*: what is given for a `keep` parameter lives as long as the memory
  of every parameter the callee stores through (its `mut` and `into`
  parameters that can hold a pointer); a local's address is refused.
- *how old a place may reach*: `into` and `keep` are judged against the
  oldest memory the place can hold. A local of the pool made there from
  nothing older (a literal bound to a name, or a
  function's result when it gives back only memory it made) holds only memory
  of its pool, the lists and slices in its fields and elements among it: the
  pool's own data may be pushed into them, until something older is stored
  where the local reaches. Any other place is taken to reach memory as old as
  the outermost arena.
- *results*: as young as the youngest argument it may come from, and a
  local's address if any of them is one.
- *return*: a value no younger than the arena the function was entered
  with.

A parameter passed on needs the same mark. Everything below is these checks
at length, and the exceptions and warnings around them.

What isn't `mut` is read-only: a parameter or receiver
not marked `mut` is read in the body read-only (section 9.9), or, if it
has no read-only form, read only in place; callers may pass it a
read-only value. `mut` on a
parameter or receiver (`fn f(mut c &Cfg)`, `fn (mut r &T) m()`) means
it is written through (its caller sees the change), or kept where it can
be written. A parameter or receiver of a type that is copied whole (a
number, a string, an enum or a struct whose fields are all such, an option
of one) is the function's own: it may be reassigned and its fields changed
without a mark, no caller sees it, and `mut` on it is an error (`fn f(mut n
int)`: take a pointer, `mut n &int`, to change the caller's; `gx fix`
drops it). A pointer, slice, list, map, channel,
function or interface parameter isn't reassigned (its caller wouldn't
see it: copy it into a local, `mut cur := p`), and neither is a struct that
holds one; a slice doesn't grow at
all (section 9.3), a `mut l list[T]` does, and its caller sees it;
`xs.sort()` and `xs[i] = v` are seen too.

**Locals.** A new value bound without `mut` (a call's
result, a literal, `&T{...}`) is read-only; a name for part of something
(`x := q`, `x := p.f`, `x := xs[i]`, `x := m[k]`, `x := &y`) has the view
of what it names, as `for x in xs`, `if x := ...` and a match's bindings
do; so `mut` is written where a value is made or received, and renaming
gains no write access.

**Function types and interfaces.** They carry the marks:
`fn(mut &Cfg, int) int` writes through its first parameter,
`fn (mut)(int) int` what it is bound to (`bind(f, x)` with f's first
parameter mut, a method value of a mut receiver), and in an interface
`fn (mut) write(s string) !` its receiver (where a declaration puts its
receiver, without name and type); unmarked, they only read. A reader
stands in for a writer, never the other way: a function fits a function
type, and a type an interface, only if it writes no more than the type
allows. A function or interface value that writes what it holds can't
be taken out of something read-only (a field, an element, a loop's
element of it); held in a parameter or local of its own, it is called
without `mut`, its type saying what the call writes, and a parameter of
such a type counts, at the call giving it, as one that may change what
its argument holds (exclusivity, below).
A `mut` local of function type takes the join of the marks of every
value given to it in its function (`mut f := bind(put, b); f = bind(mput,
b)` with mput `into`: f is `fn (into)(keep string)`), and is checked so
from its declaration on, a call before the assignment (in a loop)
included; a slice literal's function elements and an `if`'s or `match`'s
function values take the join of theirs. A type
written out (a parameter, a result, a field, a map's values) is what it
says.
**Exceptions.** A function type in `type C.name fn(...)` is C's: unmarked, and so is a
C function's own type (`fn C.visit(ctx &void, ...)`, whose G body is
checked under the marks as any other). Channels, `&C.T` and `&void` are
left as they are: always writable, so only what is writable becomes a
`&void` (a read-only `&T` doesn't), and `&T(p)` of one is writable. gxc warns of a `mut` nothing in
the function needs (not in generic functions, where an instance may, nor
on a function used as a value, whose marks are its type's). These
warnings (of `mut`, `into` and `keep`) are printed only when the program
has no errors: next to one, a mark may look unneeded only because the
error's fix is missing.

**`into`.** A stronger `mut`: the function may store data it
makes (in its caller's current arena) through that parameter or receiver
(`fn note(into l &Log, s string)`, `fn (into l &Log) add(s string)`),
which only `into` allows, checked in the function itself; and a caller
may not give it memory older than its current arena, which it learns
from the signature: inside a pool, nothing from outside it. Function
types and interface methods carry it as they carry `mut`: `fn(into
&Log, string)`, `fn (into)(string)` (bind of a function whose first
parameter is into), `fn (into) add(s string)`; a writer stands in for
nothing that stores, and `into` for both. Passing a parameter on to an
`into` one needs `into` on it too; one read-only under the marks can't
be stored through, so it never needs it. `into` is a mark only there
(before a parameter's name, a function type's parameter, or alone in
`fn (into)`); everywhere else it is a name. gxc warns of an `into` whose
function stores nothing it makes through it (`mut` is enough).

**`keep`.** It says the function may keep the parameter past the call
(store it, or its data through another parameter): `fn add(mut t &Tree,
keep mut n &Node)`. It goes before `mut` or `into`, on parameters and receivers
of the types it matters on (those that may point into an arena, and
pointers), on a function type's parameters (`fn(mut &Log, keep
string)`) and an interface method's; checked in the function itself. A
caller reads it from the signature: a local's address or an element's
(`&x`, `&a[i]`) is refused for it, and what it is given may be stored
through any parameter the callee stores through, so it must live as
long as their memory (inside a pool, made outside it, or `lift`ed);
a call's result may hold any argument's data, marked or not. A
parameter given to a `keep` one is kept too. A `keep mut` argument kept in younger
memory is allowed: the two then share what they hold, and any later store
through the younger one is checked like every store through a loaded
reference (E2037 and the rules before it). And inside a pool, an argument made in
that pool whose memory holds references (a pointer to a struct with a
pointer, list, slice or map in it; a list, slice or map of pointers) may
not be given where the callee stores what it makes (`into`) or what it
keeps of a value made in the pool: the callee may store through what
the argument holds, which may be memory from outside the pool (E2037). Not an argument that is a local of the pool made there from nothing
older: a literal (`&Log{lines: list[string]{}}`) whose parts are literals too, and
that no other name, argument of a call or stored value has reached. A literal
written as the argument itself does not count, `note(&Log{lines: list[string]{}})`: no name stands for it that a call could mark when it stores an older
`keep` argument in it, so bind it first. A function
called from the pool has one arena and may do it.
A variable bound to a call's result (`c := new_counter()`, not reassigned)
counts as made where it is declared when the function gives back only
memory it made itself and none of its parameters' types could be the
result's; any other result is taken for possibly older memory. Storing into what copies
it in, a map's, slab's or cell's entry, a channel, the elements
`extend` copies, keeps only what the value holds by reference (pointers,
maps, channels, function and interface values): strings and slices of
plain data are copied, so `fn put(mut m map[int]string, s string) { m[0]
= s }` takes no `keep`. A literal (`T{f: s}`, `[s]`), or a list
or copy the function made and pushes s onto, keeps s only where it is
itself stored. A function that keeps
fits a function type, or an interface, only if it says so. As `into`,
`keep` is a mark only there and a name elsewhere; gxc warns of a `keep`
nothing needs (not on a function used as a value).

**Results.** Returning needs no mark (a result is what you gave it, as you gave
it); so does each branch of a returned `if` or `match`
expression (`return match v { Obj(o) { o.fields } else { none } }`),
though read on its own, a branch like that is an error. A result's *sources* are the parameters (and the
receiver; for a function value, what it is bound to) whose type can hold
a pointer, slice, map or channel the result's type may hold, through
fields, elements and pointers, read-only or not; function,
interface, `&void` and C pointer types, and type parameters, may hold
any. At a call the result is as local as its source arguments (`same(&x)`
may be read, not stored), and read-only where any of them is: its
read-only form, or, if it has none, read only in place (a path's base, a
binding without `mut`, an argument for a read-only parameter, or
returned); `mut p := first(ro)` is allowed, `p` read-only. So
`fn first(xs []&N) &N { return xs[0] }` gives a writable `&N` to a caller
with a writable slice, and a read-only one otherwise. In the body, a
value read-only only through a name's view (a parameter or local not
`mut`, a part of one, a result read-only because an argument was) may be
returned as the writable result type; one read-only by nature (a constant
table, `s.bytes()`) may not. A fresh result beside a source
(`fn make(c &Cfg) &N` returning `&N{}` while `Cfg` holds a `&N`) is
taken as coming from it: conservative. Writing through a result, or a
local bound to one, writes its source arguments (their `mut` is needed).
A slice literal given for a read-only slice may hold read-only elements
(`total([n])`). Borrows are second-class: a closure (`bind`) or
interface value made from a parameter that isn't `keep`, or from a
local's address, can't be stored; returned, it is as local as its
source. An escape error ends with the
sentence it falls under (2: nothing points at a home
that dies sooner; 3: borrows don't outlive the call or scope that made
them; 4: while you change something, nothing else touches it).

**Exclusivity** (sentence 4): while a call may change something
(a `mut` or `into` argument), no other argument of it names an
overlapping part: `f(b, b)`, `compress(h, h.block)` and `g(&xs, &xs[0])`
are refused, `compress(h.st, h.block)` (two fields apart) is not. A loop
over a map or slice read in place doesn't change it in its body:
inserting, overwriting or deleting entries of the map, pushing to or
popping from the list, sorting or assigning the slice, or giving it (or what holds it) to a
callee that may change it; changing an element in place (`xs[i] = v`,
`m[k].f = v`) is fine. A part is named by what is written: a variable,
then fields and elements (any index is the same element), through
names for parts (`x := v.f`, a loop's element, `p := &c`); what is
reached through a pointer read from memory isn't named, and the
run-time borrow records stay for it.

### 9.11 Qualifiers before `fn`

Four words go before `fn`, in any order where they may combine. Two are
promises about a G function's body, which gxc checks against what it infers
for every function; two are claims about a `fn C.`, which it trusts.

| Qualifier | Kind | Says | Where | Combines with |
|---|---|---|---|---|
| `nowait` | promise (upper bound) | never lets another task of its thread run (section 12) | a G `fn`, a block `nowait { }`, a function type, an interface method | `noalloc` |
| `noalloc` | promise (upper bound) | allocates nothing in its caller's arena (section 9.7) | a G `fn` with a body | `nowait` |
| `blocks` | declaration | the C call may block, so a thread of the pool makes it (section 12) | `fn C.` only | none |
| `waits` | declaration | the C call lets other tasks run, as G's own library does (section 12) | `fn C.` only | none |

A promise is refused when the inferred fact says otherwise, with the chain to
the first place (E2015, E2016, E2022). A declaration is believed, because gxc
cannot see into C, and spreads to callers: a function that calls a `waits`
function waits. Every word is a name anywhere but right before `fn` (or
`{`, for `nowait`). A call through a function or interface value is assumed
to wait unless its type says `nowait`, while for allocation gxc takes every
function of that type used as a value: so `nowait` has a form on types and
interface methods, and `noalloc` has none.

## 10. Built-in library

What is built in is what the compiler must know (a checker or escape rule
no library function could state: `panic`, `assert`, `error`, `lift`, `cell`,
`slab`, `bind`, `cview`, `parallel`; the scheduler's `yield`, `sleep` and
`wait_*`) and the program's own output (`print` and its kin, `flush`,
`exit`). Everything else, files, stdin, the command line, is a library
module (section 13: `io.read_file`, `io.read_line`, `os.args`).

| Function | |
|---|---|
| `print(s)`, `println(s)`, `eprint(s)`, `eprintln(s)` | write to stdout / stderr (a failed write to stdout is reported at exit, `PROG: write error: REASON` and status 1, as GNU's utilities do; `flush()` below gives it to the program; stderr writes flush stdout first, so a prompt from `eprint` follows what was printed); s is a string, a `[]u8` (its bytes, not copied), or a number or `bool` (`println(n)` is `println("${n}")`) |
| `flush() !` | write out what stdout has buffered, and give the first write error (print, println or the flush itself) since `flush()` last did, clearing it, as C's `ferror` is read and `clearerr` called; a program that cares calls `flush()?` where it matters. The exit message still reports it |
| `yield()` | let the other ready tasks run (section 12) |
| `sleep(ms)` | this task waits ms milliseconds (`i64`; ≤ 0: yield) while others run |
| `parallel(n, work) []T` | work(i, n) on n threads, results in order (section 12) |
| `wait_read(fd)`, `wait_write(fd)` | this task waits until file descriptor fd (non-blocking) is readable / writable (section 12) |
| `wait_read_for(fd, ms)`, `wait_write_for(fd, ms)` | the same, for at most ms milliseconds: fails with `ErrorKind.TimedOut` after (section 12) |
| `panic(msg)`, `exit(code)` | stop (exit flushes stdout) |
| `assert(cond)`, `assert(cond, msg)` | panic with `assertion failed[: msg]` unless cond; msg is made only then |
| `assert_eq(got, want)` | panic with `assert_eq: got G, want W` unless equal; numbers, bools, strings, decimals; each evaluated once |
| `error(msg)`, `error(kind, msg)`, `error(kind, code, msg)`, `error(e)` | a failure in `return error(...)`; elsewhere an `Error` value (section 7) |
| `lift(x)` | section 9.1 |
| `bind(f, x)` | f with its first parameter fixed to x (section 8) |
| `cview(p, n) string` | section 11 |

**stdout buffering** is the program's: `#stdout line` (the default: each
line reaches the file, pipe or terminal when it is printed, as in Rust),
`#stdout full` (C's buffering for files and pipes: fastest for bulk output;
about 0.4 s less per million lines) or `#stdout none` (every print is a
write). The directive is allowed once, in the main file only (a module that
needs its output out calls `flush() or {}`); it takes effect before `main` runs.
stderr is unbuffered. `println` and `eprintln` write a line and its newline
at once, so lines printed by several threads never mix.

**The map hash** is the program's: `#maphash adaptive` (the default, also
what no `#maphash` means), `sip` or `fast`. `fast` is a keyed hash of
wyhash's design: several times faster on short string keys, about 16% off a
word count, weaker against chosen collisions. `sip` is keyed SipHash-1-3, so
clients can't choose keys that collide. `adaptive` starts every map on `fast`
and switches a map, for good, to SipHash under a key of its own when one
insert's probe passes `32 + 4 * log2(slots)` steps (72 at 1,024 slots, 112
at a million; honest keys at the map's load of at most a half should do that in
about 2 to 4 of 10,000 maps, by estimate), by rehashing its entries; only inserts can
switch a map, and the order of iteration is not touched. `sip` is always
SipHash and `fast` never switches to it; the default may get faster, never
weaker. The directive applies to every string-hashed key of the program
(strings, decimals); integer and pointer keys use a keyed mix of their own
under every setting (a switched map gets a new key). `GX_STATS` reports how
many maps switched. Once, main file only.

Conversions to string: `string(b []u8)`, `string(c u8)` (one byte) and
`string(p, n)` copy; `string(p &C.char)` wraps a NUL-terminated C string
(NULL panics).

`[]T.zero(n)` makes a slice of n (an `int`; negative panics) zero values: `0`, `false`,
`""`, empty slices, `none`, and structs of these. Pointers, lists, maps,
channels, function values and enums have no zero value (push them onto a
list).

| On | Methods and properties |
|---|---|
| `string` | `.len`, `trim()`, `fields()`, `split(sep)`, `index(sub) ?int`, `last_index(sub) ?int`, `contains(sub)`, `starts_with(p)`, `ends_with(p)`, `replace(old, new)`, `parse_int() !i64`, `parse_float() !f64`, `parse_decimal() !decimal`, `cstr()`, `bytes() []u8` (read-only, no copy) |
| `decimal` | `round(n)`, `round_even(n)`, `trunc(n)`, `div(b, n)`, `scale() int`, `abs()` (section 5.8) |
| `[]T` | `.len`, `get(i) ?T` (none out of range, as `m.get(k)`), `sort()` / `sort(less)` (stable, in place), `join(sep)` on `[]string`, `cptr()` on a slice of numbers (section 11), `clone()` (a writable copy); read-only: `.len`, `get(i)`, `clone()`, `join(sep)` |
| `list[T]` | what `[]T` has, and `push(x)`, `extend(ys)` (a `list[u8]` also takes a string), `insert(i, x)`, `pop() ?T`, `clear()`, `take() []T` (section 9.3); `list(xs)` makes one of a slice's elements |
| `map[K]V` | `.len`, `get(k) ?V`, `has(k)`, `remove(k) bool`, `keys() []K` |
| `cell[T]` | `cell(v)` / `cell[T](v)` makes one; `c[]` reads it, `c[] = v` writes it (section 9.5) |
| `slab[T]` | `slab[T]()` makes one; `.len`, `add(v) id[T]`, `s[h]`, `get(h) ?T`, `has(h)`, `remove(h) bool` (section 9.8) |
| `chan[T]` | `chan[T](cap)` makes one (0: unbuffered); `.len` (values waiting), `send(v) !`, `recv() !?T`, `send_for(v, ms) !`, `recv_for(ms) !?T` (fail with `TimedOut` after ms), `close()` |

Pieces returned by `trim`, `split`, `fields` and slicing are views. `split`
and `replace` with an empty separator panic. A list's `push`, `extend`,
`insert` and `clear`, and `sort`, are statements.

## 11. C interop

- `#include <x.h>` lines pass through; `#link NAME` links `-lNAME`
  (line 1 of the C output lists them, `/* gx-link: -lNAME ... */`;
  `gx` links them).
- **Declarations** (the program's claims about C, which gxc can't
  verify):
  - `fn C.name(a T, ...) R`: a C function (variadic with `...`; variadic
    arguments must be numbers, bools, pointers or string literals). Its
    result is cast to R.
  - C's `int` is `i32` (and `long` `i64`, `size_t` `usize`): G's
    `int` is 64-bit, so `int` written in a C declaration (`fn C.`,
    `const C.`, `struct C.`, `type C.`) gets a warning, as does an `int`
    variable passed to a variadic C function (`%d` reads 32 bits; a
    literal is fine). By value C converts at the call; through `&int` or
    a callback type the widths would silently disagree.
  - `const C.NAME T`: a C constant or macro, a scalar or pointer.
  - `struct C.name { fields }` (C's `struct name`) and
    `type C.name struct { fields }` (a typedef): C types and the fields
    G may read (read-only; array fields may be declared as pointers).
    The C compiler checks each declared field against C's: that it
    exists, a number's size, signedness (4 bytes and more) and integer
    or floating point, a C type held by value; a mismatch is a compile
    error at the field's line (`_Static_assert`). Pointer fields are
    checked only to exist, offsets not at all.
  - `type C.name fn(T, U) R`: a C function-pointer typedef.
  - **What gxc checks of a call to a `fn C.`, and what it trusts**
    (and not going to change). It checks what it can
    see at the call: a pointer parameter (`&T`, `&void`) takes only a
    writable pointer, since the C may write through it (read-only data is
    refused: `mut` where it comes from), and a pointer into a pool can't
    be passed, since C could keep it after the pool frees it. The rest it
    trusts, because it can't read the C: that the C stays inside the
    memory it is given, that it keeps no pointer to a local, or to
    anything else that dies before the C stops using it (and hands none
    to another thread or task), and that the declaration matches the C.
    Nothing refuses a call that breaks those: a kept pointer to a local
    is a use after return, a write past a buffer is undefined behaviour.
    No mark on a C parameter is required, now or at 1.0: an unmarked
    parameter is accepted under these rules. Optional marks (`keep`, as
    for a G function) that gxc would check at each call are planned; a
    program that writes none is as safe as before, no safer. Where a mark
    is absent the guarantee is the author's, and `gx cboundary` lists
    every declaration so a reviewer can read it.
- A string literal passes directly to a `&C.char` parameter; other strings
  need `s.cstr()` (no copy if a NUL follows the bytes, else a copy).
  `b.cptr()` gives a slice's first element to C, to fill (or read): a
  `&C.char` for a `[]u8`, a `&T` for a `[]T` of another number type (an
  empty slice panics). Like any C pointer, where it is stored is the
  program's claim; a `parallel` worker can't call it on what it shares. From C:
  `string(p)` (wrap a NUL-terminated string, no copy), `string(p, n)`
  (copy n bytes; n any integer type, negative panics), `cview(p, n)`
  (view n bytes, no copy; `p[n]` must be
  readable, since `cstr()` looks there). What C memory G views must
  outlive the strings.
- **Pointers**: any writable pointer converts to `&void` implicitly; `&T(p)`
  converts a `&void` back (and `?&T(p)` a `?&void`; `&C.a(p)` between C
  types). Nothing checks these: they are the language's one unchecked
  operation. Pointer-to-pointer arguments are passed as `void *`.
- **C calling G**: `fn C.name(params) R { body }` defines the C
  function `name` (external linkage; its prototype precedes the C blocks).
  Parameters and result must mean the same in C: numbers, bool, `&void`,
  pointers to C types or numbers. It runs in the global arena (C may call
  it while a pool is open). `C.f` (declared or defined) is a value only
  where a `type C.` callback type is expected, with exactly that
  signature; `none` passes a NULL callback.
- `C { ... }` blocks hold raw C, at the top level only: in a function body
  one is an error, since C there could name and write any local
  without the checker seeing it. Put the C in a top-level block and call
  it through a `fn C.` declaration, where the checks above apply.
- G structs, slices, maps, strings and options don't cross into C by
  value.
- **Listing the claims**: `gxc -u FILE` (`gx cboundary FILE`) prints
  every crossing into C, one per line as `file:line:col: kind: what`, in
  source order, for FILE and every module it imports (keep a file's lines
  with grep): `include`, `link`, `C block` (its length and first line),
  `declaration` (`fn C.`, `const C.`, `struct C.`, `type C.`), `C calls G`
  (`fn C.name(...) { }`), `C call`, `C callback` (a C function as a
  value), `conversion` (`&T(p)`, `?&T(p)`, between C types; not a
  pointer becoming `&void`, which is safe), `C memory` (`string(p)`,
  `string(p, n)`, `cview`), `to C` (`cstr()`, `cptr()`). A generic
  function is listed once, as checked. No marker in the source:
  the list is how a reviewer finds them.

## 12. Concurrency

**Tasks** are coroutines on one thread, each with its own stack:

```
taskgroup {
	for name in names {
		spawn fetch(name, results)   // results: a map older than the taskgroup
	}
	println("all started")
}                                    // waits for every task spawned in it
```

- `taskgroup { }` is a block; `taskgroup(timeout, grace) { }` gives it
  options, in milliseconds (0: none): a timeout and a grace (both below).
  Falling off its end waits for the tasks
  spawned in it, then runs its defers. **Leaving it early** (`return`,
  `break`, `continue`, `?` out of its body) first cancels them, then waits
  for them, then runs its defers. Taskgroups nest, and tasks may open
  taskgroups of their own.
- **Tasks that may fail**: a taskgroup that spawns a function returning `!`
  is a result, and must be handled: `taskgroup { ... } or { ... }`, `or e
  { }`, or `?` after it. The first task to fail cancels the rest of the
  group (its tasks, the groups they opened, and the group's own body);
  once they have all ended, the taskgroup fails with that error. Failures
  after the first are dropped. The error's message is copied into the
  arena current where the taskgroup opened (made in the failing task's
  pool, it outlives the task), so the escape rules treat it as a call's
  error made there. A taskgroup whose tasks can't fail takes no `or`.

      taskgroup {
          for u in urls {
              spawn fetch(u, results)   // fn fetch(...) !
          }
      } or e {
          eprintln("fetching failed: ${e.msg}")
      }

- **Cancellation** shows as failing waits. A task is cancelled when its
  taskgroup is, or any taskgroup around that one (cancellation goes down
  the tree: the taskgroups its tasks opened are cancelled too). The body
  of a cancelled taskgroup, run by the task that opened it, is cancelled
  as well while it runs. In a
  cancelled task every wait fails at once with `ErrorKind.Cancelled`, the
  one it is in and every later one: `sleep(ms) !`, `wait_read(fd) !`,
  `wait_write(fd) !`, `ch.send(v) !` (the value not sent), `ch.recv() !?T`;
  lib/net's `accept()` and `connect()` fail too, and a connection's reads
  end as at the end of the input. The task leaves through `?` or
  `or { return }`, its defers running as on any return. `yield()` doesn't
  wait and doesn't fail. The end of a taskgroup in a cancelled task is a
  join, not a failure: it cancels that group's tasks, waits for them, and
  the task stays cancelled, so its next wait fails. A blocking C call
  can't be cancelled (`blocks`: the task waits for it to return). `main`, in no taskgroup, is never cancelled (its
  waits still return `!`). A send whose value is already in the channel,
  waiting to be taken, counts as sent.
- **Timeouts.** Each wait has a form with a limit in milliseconds that
  fails with `ErrorKind.TimedOut` when the time runs out first:
  `wait_read_for(fd, ms) !`, `wait_write_for(fd, ms) !`,
  `ch.recv_for(ms) !?T`, `ch.send_for(v, ms) !` (the value not sent; as
  with cancellation, one already in an unbuffered channel counts as sent).
  `ms ≤ 0` fails at once unless no wait is needed. Cancellation wins over
  a timeout that comes at the same time. A taskgroup with a timeout,
  `taskgroup(ms) { }`, is cancelled when the time runs out: its body's
  waits and its tasks' fail with `Cancelled` (the one kind a task needs to
  check), and once they have ended the taskgroup fails with `TimedOut`. So
  a taskgroup whose timeout is anything but the literal `0` is a result,
  handled as one (`or`, `?`). A task's failure before the time runs out is
  the group's error instead. With a grace, `taskgroup(ms, grace) { }`, the
  timeout is a cancellation from outside: the body stops at once, the
  tasks have the grace.

      taskgroup(5000) {
          spawn fetch(a, results)
          spawn fetch(b, results)
      } or e {
          eprintln("too slow: ${e.msg}")   // e.kind == ErrorKind.TimedOut
      }

      taskgroup {
          spawn worker(jobs)
          line := io.read_line() or { return }  // leaving: worker's waits fail
      }

      fn worker(jobs chan[Job]) {
          for {
              j := jobs.recv() or { return } or { return }  // cancelled, or closed
              sleep(j.ms) or { return }
          }
      }
- **select** waits on several channel operations at once and runs the
  arm of the first that can go on:

      select {
          v := jobs.recv() { ... }   // v: a ?T, none once jobs is closed
          ch.recv() { ... }          // the value dropped
          out.send(x) { ... }        // x evaluated before waiting, copied in only if sent
          after 1000 { ... }         // nothing could go on for 1000 ms
          default { ... }            // nothing can go on now: don't wait
      } or { return }

  Arms are tried when the statement is reached, in an order that turns
  with each run of that `select` (per thread), so an arm that is always
  ready doesn't starve the others and a run repeats; if none can go on,
  the task waits until one can (or the `after` time passes), then tries
  them again. Every channel and value is evaluated first, once, in order.
  A receive is ready when a value is waiting or the channel is closed (`v`
  is then `none`); a send when the channel has room, or for an unbuffered
  one when a receiver waits (the send doesn't wait for the handoff); a
  send to a closed channel panics, as `send` does. A `select` waits, so it
  fails with `Cancelled` when the task is cancelled, and is a result (`or`,
  `?`); one with a `default` never waits, never fails, and isn't. At most
  one `after` and one `default`, not both; at least one channel arm or an
  `after`. `break` and `continue` in an arm leave the loop around the
  `select`.
- `spawn f(args)` is a statement directly inside a taskgroup (not in a
  deferred statement): f is a G function or method returning nothing or
  `!` (no value: `!T` is not spawned), generic ones included. The spawner evaluates the
  arguments, in order, then goes on; the task runs when the scheduler
  reaches it. Arguments are passed by value, as in a call; what they refer
  to is shared (section 9.2 for what may be passed).
- **Scheduling**: one task runs at a time, until it waits: `yield()`,
  `sleep(ms)`, `wait_read(fd)` / `wait_write(fd)`, a channel send or
  receive that can't go on, or the end of a taskgroup with unfinished
  tasks. Ready tasks run
  in the order they became ready; sleeping tasks wake in deadline order. So
  between two waits a task's statements run with nothing else in between:
  tasks can share maps, slices and structs without locks. `main` is a task
  too (its waits let the others run). `GX_SCHED_SEED=n` (testing) runs a
  random ready task instead, and lets a task yield at random after a
  channel send, a receive or a spawn, the same way for the same n: a
  program whose result depends on the FIFO order shows it (`make
  check-sched`). A panic in any task ends the program (section 7); so does
  `exit`.
- **Channels**: `ch := chan[T](cap)` holds up to cap values (0: an
  unbuffered channel, whose sender waits until its value is received).
  `ch.send(v) !` waits while the channel is full and copies v (its strings
  and slices) into storage the channel owns; `ch.recv() !?T` waits while it is
  empty and copies the value out into the receiver's current arena (like a
  map read); `none` once the channel is closed and empty; both fail when
  the task is cancelled (`v := ch.recv() or { return } or { break }`: the
  first `or` takes the failure, the second the end). `ch.close()`:
  no more sends (a send on a closed channel panics); receivers get what is
  left first. Senders and receivers are served in the order they waited.
  Because values are copied whole, T holds no pointers, maps or channels.
  A channel lives in the arena it was made in, like a map: given to a
  task, it must outlive the taskgroup. If every task waits and nothing can
  wake them (no timer, no descriptor), the program panics: `every task is
  waiting: deadlock`.
- **Memory**: a task allocates (outside pools) in an arena of its own,
  freed when it ends; pools inside it work as anywhere.
- **File descriptors**: `wait_read(fd)` / `wait_write(fd)` wait for a
  non-blocking descriptor; the scheduler asks the kernel (epoll on Linux,
  `poll()` elsewhere and with tcc, which lays out epoll's packed event
  struct wrongly) when no task is ready, and every 64 switches when
  some are. `lib/net.gx` (TCP) is built on them. Its writes go through a
  buffer per descriptor in the runtime: what several tasks write to one
  connection never interleaves, the buffers are written out in one system
  call per descriptor per round (before the scheduler waits, and every 64
  switches), and a writer waits only while 1 MB is queued.
- A C call never waits: a blocking one blocks every task, unless its
  declaration says `blocks`. (The exception is C that calls the
  scheduler, as G's own library does: such a `fn C.` declaration says
  `waits`, as `lib/net`'s send and close do.) `blocks` and `waits` are
  qualifiers of a `fn C.` declaration only (an error on a G function,
  whose waits gxc infers), they can't be combined, and not with `nowait`
  or `noalloc`.
- **`blocks fn C.f(...)`** (C that may block: a database client's query,
  `getaddrinfo`, a long computation): the calling task waits while a thread
  of a pool makes the call, and the other tasks of its thread go on. The
  pool starts at the first call: `GX_BLOCKING_THREADS` threads (default 4,
  1 to 256) taking calls from one queue. The arguments and the result are
  C values (a `&C.char` into the task's memory is read or written by that
  thread meanwhile: don't pass memory another task changes), so the call
  must not call back into G: a `blocks` declaration takes no callback
  and can't be `waits` too. errno comes back to the task. A call is a wait
  for `nowait`. A cancelled or timed out task waits for the call to return,
  since the worker may be writing into its memory, and sees `Cancelled` or
  `TimedOut` at its next wait. With no other task alive the call runs in
  place; with tcc (no threads) it always does, so it blocks the thread as a
  plain C call does. The program is linked with `-lpthread`.
- **May wait**: a function may wait when it reaches a place where other
  tasks of its thread may run before it goes on: `yield`, `sleep`,
  `wait_read`/`wait_write` and their `_for` forms, a channel operation
  (buffered or not), a `select` without `default`, `spawn`, the end of a
  taskgroup, a `waits` or `blocks` C function, a call through a function or interface
  value, or a call of a function that may wait. `parallel` doesn't: it
  holds its thread without switching tasks. gxc infers it for every
  function (bottom-up, recursion included); `gxc -w FILE` lists it with the
  chain to the first wait. Between two waits a task runs alone on its
  thread, which is why data shared by its tasks needs no lock.
- **`nowait`** makes that a checked promise. `nowait fn f(...)` (also
  `pub nowait fn`) never waits: gxc refuses one that may, naming the chain
  ("chained is nowait, but it may wait here: it calls send_x (line 14),
  which calls write (line 10), ..."); its callers may rely on it, as a
  library's may. `nowait { ... }` is the same check over a block, in any
  function; leaving it by `return`, `?`, `break` or `continue` is fine.
  What a nowait function or block does to data its tasks share, no other
  task of the thread sees half done: a map and its index updated together
  stay together without a lock. `nowait` is a word only right before `fn`
  or `{`, a name elsewhere. A function type may say it too, `nowait
  fn(int) int`: a `nowait` function fits it and converts to the plain type
  `fn(int) int`, never the other way; a call through a `nowait` value
  never waits, a call through a plain one may. An interface method may
  be declared `nowait fn m()`: a type fits the interface only if its
  method is `nowait` too, and a call through the interface's method never
  waits. `bind` of a `nowait` function gives a `nowait` value. `nowait`
  may stand with `noalloc` before `fn` (section 9.7), in either order.
  Built with `-DGXR_CHECK_NOWAIT` (`gx -g`, `make check-sched`), the
  runtime also counts the `nowait` functions and blocks a task is inside,
  skips `GX_SCHED_SEED`'s random yields there, and panics if the task
  switches anyway (`nowait: a task switch inside a nowait function or
  block`): a gxc bug, since it was checked not to. Other builds emit
  nothing for it.
- Stacks are 256 KB (mapped; only the pages used cost memory), with a
  guard region below: overflowing one is a panic, `stack overflow in a
  task` (section 7). `#taskstack SIZE` in the main file (bytes, or a number
  and `K`, `M` or `G`; 64K to 1G; once) sets every task's stack, for
  deep recursion; a stack reused from the free list keeps the pages it
  touched.
- Tasks need POSIX (`mmap`, `clock_gettime`): not with `-s`.
- **Signals** (`#signals cancel`, the default, in programs with
  taskgroups): the first SIGINT or SIGTERM while a taskgroup is open
  cancels every taskgroup on every thread, and those opened after it start
  cancelled: a graceful shutdown, after which `main` goes on and returns
  its own status. A second signal, or one while no taskgroup is open, has
  the system's action, so a program with nothing to cancel dies as before
  and a stuck one dies at the second Ctrl-C. `#signals default` in the
  main file leaves both signals to the system. A blocking C call goes on
  (`SA_RESTART`); the task sees the cancellation at its next wait. A
  program's own handler (lib/proc's `catch`, a `C { }` block) replaces the
  runtime's for that signal.
- **Grace** (`taskgroup(0, ms) { }`): a cancellation from outside the
  group (a signal, or a group around it cancelled) reaches its tasks only
  after ms milliseconds, giving them time to finish; then they are
  cancelled. The group's own body is cancelled at once, so a server whose
  accept loop is the body stops accepting while its connections drain
  (lib/http's `serve`, with `srv.grace`, 10 s). Leaving the group early,
  or a failing task, cancels it at once.

**Threads**: `parallel(n, work) []T` runs `work(i, n)` for i in 0..n,
each on a thread of its own, and returns the n results in order once all
have (the caller waits). What the workers share, work is bound to:

```
fn count(data string, i int, n int) map[string]int { ... its share ... }

parts := parallel(16, bind(count, text))   // []map[string]int
```

- work is a function value `fn(i int, n int) T` returning a value.
- The workers read what work is bound to (and what that refers to) at
  once, in place, so **work may not write through it**: no assignment,
  `push`, `sort`, map write or `remove`, channel operation or `&T` method
  on memory reached from it, directly or through the functions it calls
  (a summary per function and parameter, computed like the escape rules';
  strings can't be written, so they don't count). C functions are trusted
  not to.
- Each worker allocates in arenas of its own and runs tasks with a
  scheduler of its own (the runtime's state is per thread). When all are
  done, the caller's current arena adopts what they allocated, so results
  may hold anything, pointers and maps included, without copies.
- A panic in a worker ends the program. `parallel` nests.
- Each worker's stack is 8 MB (mapped as used), whatever the C library's
  default (glibc's is 8 MB, musl's 128 KB), or `#taskstack`'s size if that is
  larger.
- A scheduler per core: workers that each listen on one port with
  `listen_shared` serve it together, sharing nothing (`examples/gfan.gx -t N`).
  Threads that must talk do it through pipes for now, a task waiting on
  each (`examples/gchat.gx -t N`).
- Programs using `parallel` need gcc or clang (thread-local storage; tcc
  has none: the generated C says so with `#error`) and POSIX threads
  (the `gx-link` line adds `-lpthread`); not with `-s`.

Parallel work can also use processes: `lib/proc.gx` forks workers that
share the caller's memory copy-on-write and send back strings (section
13). C must not call G from a thread G didn't start.

## 13. Library modules

**Status.** Each module is `stable` or `experimental`. The 1.0 promise
(programs that compile keep compiling) covers the language and the stable
modules: their functions, methods, constants and the fields named below.
A struct's other fields are visible (section 2) but are not part of the
promise; a struct programs build by literal (`flag.Opt`, `os.Time`) keeps
its field set, since a literal names every field. An experimental module may
still change; until 1.0 every breaking change, in either kind, comes with a
[CHANGES.md](project/CHANGES.md) entry.

| Module | Status | |
|---|---|---|
| `lib/json.gx` | experimental | `json.parse(s) !&Json`, `json.encode(v, pretty)`, `json.get`, `json.elements`, `json.str`, `json.num`, `json.dec` (a number exactly as written, `?decimal`), `json.boolean`, `json.quote(s)` |
| `lib/mmap.gx` | stable | `mmap.file(path) !string`: a file mapped read-only, a NUL after it (pipes and devices are read instead) |
| `lib/io.gx` | stable | Files by descriptor: `io.read_file(path) !string` (a whole file; the failures are `cannot open PATH: REASON` and `cannot read PATH: REASON`, with the system's kind and errno), `io.read_line() ?string` (a line of stdin without its newline, a copy; none at the end; a read error panics; stdio's stdin, so not to be mixed with `io.reader(io.stdin())`), `io.open(path) !File`, `io.create(path) !File` (emptied, made if missing), `io.append(path) !File`, `io.create_mode(path, mode) !File`, `io.create_new(path, mode) !File` (fails if it exists), `io.stdin()`, `io.stdout()`, `f.write(s) !`, `f.close() !`. (`os.stat`, `os.fstat(fd)` and `os.unlink` are in `lib/os.gx`.) `r := io.reader(f)`: `r.chunk() ?string`, `r.line() ?string` (with its newline), `r.until(sep) ?string`, all copies in the current arena, so a pool per line or chunk; `r.line_max(n) ?string` and `r.until_max(sep, n) ?string` are the same but stop at a piece of more than `n` bytes (with its terminator): none, and `r.error()` says `TooLarge`, after reading about `n` bytes of it, not all; `r.error() ?Error` once reading stopped (the system's `Error`, kind and errno as C gave it). A Reader holds only numbers and a buffer it extends, so its methods can be called inside pools. `io.temp(dir, prefix) !TempFile` (`file`, `path`; mkstemp; remove it with `os.unlink`), `f.seek(pos) !` (the next read or write at `pos` bytes from the start; past the end is allowed, negative or a pipe fails), `f.rewind() !` (`seek(0)`); `io.Writer`, an interface (`fn write(s string) !`): a `File` (by value), a `&BufWriter`, a `net.Conn`, a `&strings.Builder`, a `&hash.Hasher` fit it. `w := io.writer(f)`, a `BufWriter`: `w.write(s) !` buffered (inside pools too; once a write fails every later one fails with that error), `w.flush() !`, `w.error() ?Error`. `f.read(mut buf) !int` (0 at the end) and `f.write_bytes(b) !`, for copying through one buffer; `r.ahead(n)` (the next n bytes of a Reader, not taken: a copy, fewer at the end); `io.read_all(f) !string`, all of f from where it is (a read error fails it) |
| `lib/strings.gx` | stable | `strings.chars(s)` (UTF-8 characters), `pad_left(s, w)` / `pad_right(s, w)` (by characters, as `${x:w}`), `pad_left_bytes` / `pad_right_bytes` (by bytes, as C's `%5s`), `pad_left_with(s, w, c)`, `repeat(s, n)`, `ascii_upper(s)` / `ascii_lower(s)` and `_byte` forms (ASCII letters only), `hex_value(c) int` (-1: not a digit), `hex_digit(v, upper)`, `hex(bytes)`; `b := strings.builder()`, a `Builder`: `b.write(s) !` (a `&Builder` is an `io.Writer`), `b.str()`, `b.len()`, `b.reset()` |
| `lib/fmt.gx` | stable | printf's conversions one value at a time: `fmt.spec("%-08.3f") !Spec` (flags `- + space # 0`, width, `.precision`, verb; or set a `Spec`'s fields, `fmt.plain(verb)`), `fmt.signed(v i64, sp)` (d i, or o u x X of its bits), `fmt.unsigned(v u64, sp)`, `fmt.float(v f64, sp)` (f F e E g G a A), `fmt.str(s, sp)` (s c); `fmt.write_signed(w io.Writer, v, sp) !` and the same for the others. C's results in the C locale (widths count bytes); floats by C's `snprintf` from the Spec, no format text reaching C |
| `lib/os.gx` | stable | `os.args() []string` (the command line, program name first), files and directories by name: `os.stat(path) !Stat` / `os.lstat` / `os.fstat(fd) !Stat` (`mode`, `nlink`, `uid`, `gid`, `size`, `blocks`, `ino`, `dev`, `rdev`, `atime`/`mtime`/`ctime` as `Time{sec, nsec}`; `is_dir()`, `is_link()`, `is_reg()`, `kind()`, `perm()`), `os.read_dir(path) ![]string` (the system's order, copies), `mkdir`, `rmdir`, `unlink`, `rename`, `symlink`, `link(from, to, follow)`, `readlink`, `chmod`, `lchown`, `create` (made if missing, not truncated), `utimens(path, atime, mtime, follow)` with `os.NOW` / `os.OMIT`, `umask()`, `writable(path)`; `cpus() int` (the CPUs this program may use: its affinity, as `nproc` counts them, else the online ones; a cgroup quota isn't seen); `user_name(uid) ?string`, `group_name(gid)`; `now() Time`, `format_time(fmt, sec)` (strftime, local), `local_time(y, m, d, h, mi, s) ?int`; `dir_of`, `base_of`, `join`. Errors are the system's: strerror's text, the errno in `err.code`, its kind in `err.kind` (`ErrorKind.NotFound`, `Exists`, `NotDir`, ...); the environment: `os.getenv(name) ?string` (a copy), `setenv(name, value) !`, `unsetenv`, `putenv("NAME=VALUE")`, `clearenv()`, `environ() []string`; `os.chdir(path) !` |
| `lib/hash.gx` | stable | Streamed checksums and digests: `h := hash.new(hash.Algo.Sha256)` (`Crc` (POSIX cksum), `Bsd`, `Sysv`, `Md5`, `Sha1`, `Sha224`, `Sha256`, `Sha384`, `Sha512`), `h.update(s)` (inside pools too; `h.write(s) !` the same, so a `&Hasher` is an `io.Writer`), `h.sum() []u8`, `h.hex()`; `hash.to_hex(b)` |
| `lib/bigint.gx` | experimental | Integers of any size: `bigint.parse(s) ?Int` (optional `-`, digits), `bigint.of(i64)`, `add`, `sub`, `mul`, `divmod(a, b) QR` (`q`, `r`; truncating, as C), `cmp`, `negate`, `x.str()`, `x.is_zero()` |
| `lib/csv.gx` | stable | CSV as RFC 4180 writes it and Python's `csv` and Go's `encoding/csv` read it: `r := csv.reader(io.reader(f))`, `r.next() ?[]string` (none at the end or after an error; `r.error() ?string` names the record and line), `csv.parse(text) ![][]string`, `csv.write(w, fields) !` (quotes only where needed: the delimiter, the quote, CR or LF, a lone empty field, a leading byte order mark). `Dialect{delim, quote, lazy, fixed, crlf, max_record}` (`csv.default()`, `reader_with`, `parse_with`, `write_with`). A quoted field holds delimiters, doubled quotes and line breaks as written; records end at LF or CRLF; a bare CR is data; a byte order mark is skipped; blank lines at the end are dropped and one between records is a record of no fields; records may differ in length unless `fixed`. A quote in an unquoted field, text after a closing quote, a quote open at the end of the input and a record over `max_record` bytes are errors that end reading (`lazy`: data, as Go's LazyQuotes; an open quote ends with the input). The Reader keeps numbers and byte lists, so `next()` is called inside a pool, one record per pool |
| `lib/math.gx` | stable | `f64` functions written in G after msun (as musl has it), so results are the same bits on every C library and target (no fused multiply-add, SPEC 5.2); the one C call is `sqrt`, correctly rounded by IEEE 754. Domain errors are NaN (`is_nan`), overflow an infinity, the sign of zero kept (C99 Annex F). `PI TAU E LN2 LN10 SQRT2`; `inf() nan() is_nan is_inf is_finite signbit abs copysign`; `bits(x) u64`, `from_bits(u)`; `trunc floor ceil round` (halves away from zero); `frexp(x) Frexp{frac, exp}`, `ldexp(x, n)`, `modf(x) Modf{whole, frac}`, `fmod`; `sqrt cbrt hypot pow`; `exp expm1 log log2 log10 log1p`; `exp2` (`pow(2, x)`); `sin cos tan asin acos atan atan2` in radians, `sinh cosh tanh asinh acosh atanh`, `sin_cos(x) SinCos{sin, cos}` (the argument reduced once; huge arguments exactly, by Payne-Hanek) (msun's algorithms, under 1 ulp); on `u64`: `gcd lcm isqrt`. Checked bit for bit against the C code it is ported from (`make check-math`; NaN payloads may differ), under gcc, clang and tcc |
| `lib/deflate.gx` | stable | RFC 1951 compression and expansion, streamed. Compression: `c := deflate.deflater(src, out, level)` (level 1 to 9), `c.run() !` (reads the source to its end, writes one stream: LZ77 with hash chains and lazy matching, blocks stored, fixed or dynamic, whichever is smallest; within 0.2% of gzip's size at -6 and -9), `c.crc()`, `c.total`; `deflate.compress(data, level) !string`. Expansion: `z := deflate.new(src, out)` (a `Source`, anything with `read(mut buf []u8) !int`, an `io.File` fits; and an `io.Writer`), `z.run() !` (one deflate stream through a 32 KB window, so memory doesn't depend on the size), `z.crc()` (CRC-32), `z.total`, `z.limit` (output cap: `E_LIMIT`), `z.byte() !int` and `z.byte_or_end() !?int` (read on past the stream, for a framing layer; the second is none at the end of the input), `z.reset()`; `deflate.inflate(data, limit) !string`, `deflate.crc32(s) u32`, `deflate.Bytes` (a Source over a string). Malformed input is `ErrorKind.Invalid` with `E_TRUNC` or `E_FORMAT` and gzip's wording, never a panic |
| `lib/gzip.gx` | stable | RFC 1952 members over lib/deflate.gx: `gzip.compress(src, out, level, name, mtime) !` writes one member, `gzip.gzip(data, level) !string`; reading: `gzip.member(z, first) !?Header` (header, stream, CRC-32 and length checked; none at the end of the input; `Header{name, comment, mtime, xfl, os}`), `gzip.gunzip(data, limit) !string` (all members joined); errors `E_MAGIC`, `E_METHOD`, `E_CRC`, `E_LEN`, `E_GARBAGE` (bytes after the last member: gzip warns and goes on) |
| `lib/markdown.gx` | experimental | CommonMark's core to HTML: `markdown.to_html(text) string`, `markdown.to_text(text) string` (the words and code, no markup), `markdown.parse(text) &Node`, `markdown.walk(doc, r)` with a `Renderer` interface (`block(n, entering)`, `inline(ins, i, entering)`; `HtmlOut` and `TextOut` are two) (the block tree: `Node{kind, kids, parent, text, level, info, ...}`, `Kind` Document, Paragraph, Heading, Code, Rule, Quote, List, Item). Paragraphs, ATX and setext headings, thematic breaks, indented and fenced code, block quotes, bullet and ordered lists (tight and loose), then the inlines of lib/markdown_inline.gx. The spec's own 652 examples: all pass but the 148 that need raw HTML or link reference definitions, which are not built (tests/markdown.known). Memory and time are linear (a 1 MB line, 20,000 nested brackets: milliseconds) |
| `lib/html_entities.gx` | experimental | the 2,125 named character references of HTML5 that end in a semicolon, a constant table of structs sorted by name: `ent.lookup("amp") string` (`""` if none), a binary search |
| `lib/markdown_inline.gx` | experimental | the inlines of a paragraph or heading: `inl.parse(text) list[In]` (an arena: each `In` names its first and last child, next and previous sibling and parent by index, `ins[0]` the root; `IKind` Text, Soft, Hard, Code, Emph, Strong, Link, Image), `inl.html_into(ins, node, mut buf)`, `inl.unescape(s)`. Emphasis by the spec's delimiter-stack algorithm, links and images (inline form only), autolinks, code spans, hard and soft breaks, backslash escapes, numeric entities and a short table of named ones; Unicode punctuation and white space by the common ranges, not full tables |
| `lib/regex.gx` | experimental | POSIX regular expressions, basic and extended, with GNU's additions: `re := regex.compile(pat, regex.ERE)?` (flags `ERE`, `BRE`, `ICASE`, or-ed; the errors are GNU's messages: `Unmatched ( or \(`, `Invalid range end`, ...), `re.matches(s) bool`, `re.find(s, from) ?Match` (`Match{start, end}`: the leftmost match at or after `from`, and the longest of those that start there, as POSIX says), `re.cost()` (threads stepped: a number that doesn't depend on the machine), `regex.compile_many(patterns, flags)` (one program for several patterns, each parsed on its own: `grep -e A -e B`), `regex.compile_fixed(patterns, flags)` (fixed strings), flags `WORD` and `LINE` (a match may not touch a word byte; must be the whole text: `grep -w`, `-x`), `re.warnings()` (what GNU grep warns of: `stray \ before a`, `* at start of expression`). The rules are GNU grep's, found by running it: a lone `)` in an ERE is a literal; an operator with nothing to repeat is ignored (with a warning); a `{` that doesn't start an interval is a brace; in a BRE `\{`, `\+` and `\?` with nothing before them are literals. ERE: `. [] () * + ? {m,n} \| ^ $`; BRE: `\( \) \{ \} \\| \+ \?`, with `*` literal at the start of an expression and `^`, `$` anchors only at its ends; GNU's `\w \W \s \S \b \B \< \>`; brackets with ranges, `[:class:]`, `[=c=]`, `[.c.]`. Bytes, as in the C locale (`.` is any one byte, a newline too; `^` and `$` match at the ends of the text only); no back-references (refused). A Pike VM that skips to a byte a match can begin with: time is the text's length times the program's size at most, however the pattern nests (`(a*)*b` included), and about glibc's `regexec` on typical text (100 to 900 MB/s); a pattern that would pass `MAX_INS` (100,000) instructions is refused. A Regex is numbers and lists of numbers and `find` and `matches` are `noalloc`, so one serves a loop with a pool per line |
| `lib/flag.gx` | stable | Command-line options by GNU getopt_long's rules: `flag.parse(specs []Opt, args()) !Parsed` (`opts` in order, each a `Found{name, value, has_value}`, and `args`); `Opt{short, long, arg}` with `flag.NONE`, `REQUIRED`, `OPTIONAL`; clusters, `--name=value`, unique prefixes, `--`, operands mixed with options; GNU's messages. `flag.count(s) !u64` with GNU's suffixes (`b K M G`... `KB`, `KiB`); `flag.parse_posix` stops at the first operand (getopt's "+", for a command and its options) |
| `lib/proc.gx` | experimental | `proc.run(n, work) ![]string`: worker i computes `work(i, n)` in a forked process (work bound to what it needs: `proc.run(n, bind(f, data))`); results in order; a worker that fails makes run fail. `proc.supervise(n, policy, work) !` runs n workers `work(i)` and starts a crashed one again (a panic, a signal, any status but 0) after a delay that doubles with each crash in a row, jittered, up to `policy.max_backoff`; a worker that returns is done; more than `policy.restarts` crashes within `policy.within` ms make it stop the others and fail; SIGTERM and SIGINT go on to the workers, which have `policy.grace` ms before SIGKILL (`proc.defaults()` has the usual values). Commands: `proc.exec(argv) !` (execvp; returns only the error), `proc.start(argv, group) !int` (fork and exec: the pid, or exec's error from the child; group: a process group of its own), `proc.wait(pid) !Status` (`exited`, `code`, `signal`), `proc.wait_for(pid, ms) !Waited` (`Ended{status}`, `TimeUp`, or `Signal{n}` for a signal `proc.watch(sig)` listens for: a SIGCHLD self-pipe and `poll()`), `proc.kill(pid, sig) !` (0: the group), `ignore(sig)`, `new_group()`, `die_by(sig)`, `proc.signal(name) ?int` ("TERM", "SIGTERM", "15") and `signal_name(n)` |
| `lib/time.gx` | experimental | Dates as GNU date reads and writes them, in the local time zone (TZ): `time.format(fmt, t os.Time) string` (strftime's conversions in the C locale and GNU's: `%N` (`%3N`), `%:z` `%::z` `%:::z`, `%q`, `%P`, `%s`; flags `_ - 0 ^ # +` and a width), `time.parse(s, now) !os.Time` (a subset of GNU's date strings: `@SECONDS[.FRAC]`, `YYYY-MM-DD[THH:MM[:SS[.F]]]`, `M/D[/Y]`, `YYYYMMDD`, month names, am/pm, zones (`UTC`, `Z`, `+hh[:mm]`, `EST`...), weekdays with next/last/this, now/today/yesterday/tomorrow, relative items with `ago`); `time.local(sec)` / `time.utc(sec)` give a `Tm` (the parts, `off`, `zone`); `time.days_from_civil(y, m, d)` |
| `lib/collections.gx` | experimental | `min`, `max`, `min_of`, `max_of`, `sum`, `index_of`, `contains`, `reverse`, `dedup`, `map_to`, `filter` (a test that needs more binds it: `filter(xs, bind(longer, 3))`), `fold`, `lower_bound`; `Set[T: key]` (`set_of(xs)`, add, remove, has, len, items); `Heap[T]` (`heap_of(less)`, push, pop, peek, len) |
| `lib/net.gx` | experimental | TCP and datagrams for tasks: `ln := net.listen(port)?` (0: any; `ln.port`), `net.listen_shared(port)?` (`SO_REUSEPORT`: a listener per thread on one port, the kernel spreading connections among them), `c := ln.accept()?` (out of descriptors or memory it waits and retries, 5 ms doubling to 1 s; a connection lost before it was accepted is skipped; so it fails only when the listener is closed, the task cancelled, or on a real error), `net.connect(host, port)?`, `net.connect_for(host, port, ms)?` (fails with `TimedOut` if the peer hasn't answered in ms; both fail with `Invalid` on a control character in the host), `c.write(s)?` (buffered; never interleaved), `c.close()` (writes what is queued first), `c.open()`; `c.line() ?string` (up to 1 MB; `c.line_max(n)`: none past n bytes, the CR of a CRLF counted, a negative n is 0; the line stays in the connection; `c.skip_line() bool` consumes through the next newline, keeping nothing, to go on after a line was refused; `c.buffered() int` is what has been read and not taken), `c.bytes(n) ?string`, `c.rest() string` (copies in the current arena; input is read into one buffer per thread, and only what a call leaves unconsumed (a partial line, pipelined lines) stays in C memory of the connection, so an idle connection holds none; freed by close); `c.ready() bool` (waits until input is buffered). `c.timeouts(read_ms, write_ms)` (0: none, the default): a read waits at most read_ms between reads, then ends as the input would (and stays ended) with `c.timed_out()` true; a write waits at most write_ms for the peer to take what is queued, then fails with `ErrorKind.TimedOut` (as every later one does) and `close()` drops what is left. A `Conn` is a value (it can go through a channel, as a pool of idle connections); a copy of a closed one fails cleanly (its generation), even when the kernel reuses the descriptor. Datagrams: `d := net.listen_udp(port)?` (0: any; `d.port`), `net.listen_udp_shared(port)?`, `net.dial_udp(host, port)?` (connected), `net.listen_unixgram(path)?`, `net.dial_unixgram(path)?`; Unix stream sockets: `l := net.listen_unix(path)?` (a `Listener`: `l.accept()`, `l.close()` as for TCP, `l.port` 0; the socket-file rules of `listen_unixgram`), `net.connect_unix(path)?` and `net.connect_unix_for(path, ms)?` (a `Conn`; a server whose queue is full is retried, 5 ms doubling to 1 s, until `ms` passes: `TimedOut`); `p := d.recv()?` and `d.recv_max(n)?` (a `Packet{data, from}`: a datagram whole, a copy in the current arena; one over the limit, 65535 by default, is taken off the socket and fails with `TooLarge`), `d.send(s)?` (connected), `d.send_to(addr, s)?`, `d.set_recv_buffer(bytes)?` (asks the kernel for a receive buffer; returns what it gave: the request, the most `net.core.rmem_max` allows, or the least the kernel keeps; over 1 GiB is taken as 1 GiB; `Invalid` under 1) and `d.recv_buffer()` (the size, 0 when closed), `d.timeouts(read_ms, write_ms)` (called again, it clears a read timeout: unlike a `Conn`'s, a datagram socket's can be tried again), `d.timed_out()`, `d.close()` (a Unix listener's file is removed if it is still the one this made), `d.open()`. A stale socket file (one nobody listens on) at a `listen_unixgram` path is replaced; a live server there fails with "Address already in use" (errno `EADDRINUSE`), anything else with `Exists`; a path is at most 107 bytes on Linux. A port outside 0 to 65535 fails with `Invalid` in `listen`, `listen_shared`, `connect`, `connect_for`, `listen_udp`, `listen_udp_shared`, `dial_udp` and `send_to`. `Addr{ip, port, path}` (ip `""`: a Unix path), `a.string()` (`1.2.3.4:53`, `[::1]:53`, `unix:/dev/log`), `net.addr(s)?` (numeric addresses only; `Invalid` otherwise) |
| `lib/http.gx` | experimental | HTTP/1.1 on tasks, in G: `srv := http.listen(port)?` (0: any; `srv.port`), `http.listen_shared(port)?` (a server per thread on one port), `http.serve(srv, handler)` (a task per connection; `handler(req)`, a `fn(&http.Request)`, for every request, in a pool of its own; bind it to the server's state: `http.serve(srv, bind(handle, &state))`; returns after SIGINT, SIGTERM or `srv.stop()`, once requests in progress finish; a signal stops the servers of every thread). `req.method`, `.path` (decoded), `.query_string`, `.body`, `.version`, `.headers`, `req.header(name)`, `req.query(name)`, `req.reply(status, content_type, body)`, `req.reply_with(status, headers, body)`. Keep-alive, Content-Length or chunked bodies, `Expect: 100-continue`; an unanswered request gets a 500, a second reply panics. Against clients that hold connections, `Server` fields (ms, bytes; 0: none): `idle_timeout` (60000) between requests, `header_timeout` (10000) for a request line and headers in total, `body_timeout` (30000) between body reads, `write_timeout` (30000) for the client to take a response, `max_conns` (3/4 of the descriptor limit; past it the oldest idle connection, or one still sending headers, is closed to make room, else a 503), `max_body` (64 MB) and `max_bodies` (256 MB being read at once; past either a 413). Client: `http.request(c, method, host, path, body) !Response` on an open `net.Conn` (kept alive), `http.get(host, port, path)`. They fail with `ErrorKind.Invalid`, sending nothing, on a method that is not a token, a path that is empty or has a space or control character, or a host with a control character; `reply_with` leaves out a header whose name is not a token. `r.status`, `.headers`, `.body`, `r.header(name)` |

## 14. Tools

`gxc` compiles one program to C; `gx` builds, runs, tests, formats, vets and
explains, and serves editors (`gx lsp`; `editors/vscode`). Every mode,
subcommand, option, environment variable and exit status is in the manual,
[gx.1](gx.1) (`man gx` or `man gxc` once installed; `tests/manpage.sh` keeps
it in step with the tools). `tools/fuzz.gx` writes a random program for the
escape rules.

How G is tested, and the `make` targets (`make test`, `make check`, the
fuzzers, sanitizers, mutation and schedule testing, the checks against real
programs): [TESTING.md](project/TESTING.md).

**The formatter** keeps lines as written, re-indents with tabs by bracket
nesting (plus one level for a continued expression), normalizes spacing
where the grammar decides it and keeps the source's choice where it can't
(`xs []int` vs `xs[0]`), aligns trailing comments, and keeps comments,
strings and C blocks verbatim. Formatting never changes the program (`make
test` checks every file in the tree).

## 15. Code generation

- The output is one C11 file that compiles with `-std=c11 -pedantic -Wall
  -Wextra -Werror` on gcc, clang and tcc; any C error is a gxc bug. It
  defines `_POSIX_C_SOURCE 200809L` (unless `-s`) and avoids
  `_Generic`, `<threads.h>`, `_Atomic` and `_Thread_local`.
- Names: functions `gx_NAME` (other modules `gx_<k>_NAME`), methods
  `gxm_<len><Type>_NAME`, structs `gxs_NAME`, enum tags
  `gxk_<len><Enum>_VARIANT`, fields `f_NAME`, locals `v_NAME`, temporaries
  `gxt_*`, runtime `gxr_*`; C functions defined in G keep their name
  (their body is `gxb_NAME`).
- Linkage: G functions are `static` (one translation unit); only
  `main`, `gxr_arena_free` and C functions defined in G are external.
- The C reads like the source: one statement becomes a few, locals keep
  their names, literals are written as in C (`'-'`, `0xff`, a type's
  exact spelling only where the value needs it, or where an operand's
  type decides the operation: `(uint64_t)1 << 40`), `+ - *` call checked
  helpers (`gxr_ovf_add_i64`), `+% -% *%` are plain C on `u32` and `u64`
  and go through unsigned otherwise, to wrap, and a match
  on an enum is a `switch` on its tag (a `break` in an arm reaches the loop
  through a `goto` to a label after it).
- Expressions are parenthesized by C precedence, plus where gcc and
  clang ask for it (`-Wparentheses`). Shifts by a literal count in range
  are C shifts (others call a checked helper). Assignments write the
  target directly when its address can't change during the statement
  (`v_p->f_n += 1` where C's arithmetic is the language's: `+%=` on
  `u64`, floats, bitwise operators), else through a pointer taken first. A runtime call's source location
  is the line in the main file and `GXR_AT(file, line)` in another.
- Tasks: a spawned function f gets `struct gxj_F` (its arguments) and
  `gxj_F` (which calls it); `gxr_spawn` copies the struct to the top of the
  new task's stack. Stacks switch in assembly (`gxr_switch`) on x86-64 and
  aarch64, through `ucontext` elsewhere or with `-DGXR_UCONTEXT`; the
  switches are announced to AddressSanitizer. Programs with tasks define
  `_DEFAULT_SOURCE` (and `_DARWIN_C_SOURCE`) for `MAP_ANONYMOUS`.
- `#line` directives map the C back to the G source, so gdb and
  compiler messages point at `.gx` lines; one is written only where the
  line it names isn't the one the compiler would count to anyway.
- The output holds only what the program can reach: static functions and
  data of the runtime and of every module that nothing reachable names are
  left out (`src/tidy.c`, like a linker's `--gc-sections`).
- Maps share one core (`gxr_map_*`); each map type adds a description
  (`gxr_mk_K_V`: sizes, hash, equality, what it owns) and typed wrappers.
  Hashes are keyed per process (a wyhash-style multiply-and-fold,
  `gxr_mum`, whose 128-bit product is split by hand without `__int128`,
  for strings until a map switches to SipHash-1-3, or always with
  `#maphash sip`; a keyed mix for integers and pointers), so keys can't be
  chosen to collide; iteration
  follows insertion order, so output never depends on the key.
  `GX_HASH_SEED=n` (testing) fixes the key, so that counts of instructions
  repeat; a value that isn't a number stops the program with status 2.
- Assumed (and `_Static_assert`ed): a 32-bit C `int` (G's `i32`), arithmetic right shift.
- `gxr_arena_free()` frees the global arena, for C hosts embedding G.

## 16. Non-goals and limits

- **Non-goals**: garbage collection, exceptions, capturing closures,
  operator overloading, inheritance.
- **Generics are deliberately small**: the only user-defined constraints
  are interfaces (8.2), no type parameters on methods, no generic enums.
- **Not yet**: tasks or channels shared across threads, `select` over a
  slice of channels or on descriptors, spawning a function that returns a value, constant tables of
  decimals or options (deferred until a program needs them),
  packages beyond `GX_PATH`, HTTPS, reclaiming a
  graph of plain pointers (memory allocated outside pools lives until
  exit; `slab[T]`, section 9.8, is the form for graphs that change),
  interfaces inside interfaces, `==` on interface values, optional chaining,
  self-hosting.
- A name is at most 255 bytes (section 1).
- The C boundary is trusted: declarations, `&T(p)`, `cview` and
  `string(p)` are the program's claims.
