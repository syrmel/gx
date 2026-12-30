# G: a formal core (λpool)

This is a small calculus for the part of G's memory-safety claim that
INVARIANTS section 6 calls judgment J: pools, homes, `lift`, a local's
address, and the marks `mut`, `into` and `keep` at calls. It states what
the checker decides, and the theorem that deciding it that way keeps the
promises of INVARIANTS section 1 (1: no use of a freed arena, 2: no use of
a dead stack slot). It is written to be attacked: every place where the
core is stricter than gxc, or leaves something out, is listed in
section 7.

Status: **definitions, the theorem and a hand proof with its soft spots
marked (section 8.7); not machine-checked.** `make check-core` (tests/core.sh) tests it three ways:
an executable model of this document, with oracles for the lemmas, that runs the programs the
checker accepts and looks for a dangling reference (cases, random programs, a bounded
exhaustive search with a kill table); the same cases written in G, against gxc; and core
programs emitted as G and checked by gxc, classified against the model's verdict
(tests/core/diff.py). Section 8.8 says what each found.

The core has grown from the first version by extensions, each with its proof case, its model
mutation and its G port: clean locals, the finer rule 23 (3.7), made functions (3.8),
function values of marked types (3.9), constructors (3.10) and collections of pointers (3.11), enums (3.12), tasks (3.13), `parallel` (3.14), reassigned locals, loops and
branches (3.18), strings (3.19) and owners of strings (3.20).

Not in the core, and so not claimed here: exclusivity beyond the arguments of a call and `parallel` (K,
INVARIANTS section 7: it protects correctness, not memory, except in `parallel`; loops over collections and
views of lists are in 3.16 and 3.17, in part), owners other than a map of strings (3.20): slabs, string keys,
`for` over a map, channels, the interleaving
of tasks, interface values and function values held in memory, generics,
`break` and `continue`, reassigned values other than references (3.18), C. Section 7 says what each would add;
[tests/core/COVER.md](../../tests/core/COVER.md) says how many functions of real programs each keeps out.

## 1. Syntax

    T ::= int | &S                       S a struct name
        | str                            a string (3.19; G: string)
        | fn(m1 T1, ..., mn Tn) [R]     a function type: the marks of each parameter are part of it
    R ::= &S | str                       a result
    struct S { f1: T1, ..., fn: Tn }     a *leaf* has only int fields
    fn g(m1 x1: T1, ..., mn xn: Tn) [R] { s* }
    m ::= (nothing) | mut | into | keep | keep mut | keep into
                                         into implies mut; marks on &S only, and keep on str
    e ::= n | nil | x | &x | e.f | new S{f=e, ...} | lift(e) | g(e, ...)
        | "..." | fresh()                a string literal; a new string
        | g                              a function's name, as a value (not followed by `(`)
        | f(e, ...)                      a call through a local or parameter f of function type
    s ::= let x = e                      x : int, &S or str
        | let f T = g                    g taken as the function type T (3.9)
        | let x = S{f=e, ...}            x : S, a *stack struct* in the frame
        | x.f1...fn = e                  a *place*: a root, then fields
        | pool { s* }
        | return e
        | e
        | var x = e                      x : &S or str, a local that may be assigned (3.18)
        | x = e                          x a var in scope
        | loop { s* }                    the body, some number of times
        | if n { s* } else { s* }        n a literal; the checker does not read it

The syntax is the core's own, close to G's. The productions of G's grammar that
it covers are marked `core` in [../GRAMMAR.md](../GRAMMAR.md).

A program is a set of structs and functions and a `main()`. `let` binds
once, and only a `var` is assigned again (as G's `:=` and `mut x :=`; 3.18). `&x` takes the address of a stack struct only. `nil` and
string literals are the static references; `nil` is not a `str`.

## 2. Homes, ranks, dynamics

A *block* is a function body or a `pool`. Running a program keeps a stack
of blocks. Every block has **slots** (its stack structs); a `pool` block
also owns an **arena**. A call does not open an arena: `new` in a callee,
at its own block 0, allocates in the arena current at the call.

Inside one function, with `k` the number of `pool`s open around the point
(0 in the body), a home has a **rank**:

| Home | Rank |
|---|---|
| nil, static | -1 |
| the arena the function was entered with (the caller's current arena) | 0 |
| arena of the k-th open pool | `2k` |
| slots of block k (the body is block 0) | `2k + 1` |

Smaller is older: it lives at least as long. Slots of block k die when it
ends, with the arena of block k (the arena of block 0 is the caller's).
The odd rank puts a block's slots after its arena: nothing in the arena
may point at them, which section 3 enforces by refusing to store a slot's
address in memory at all.

**State.** A heap of objects `ℓ ↦ (S, home, record)`, the stack of blocks,
and each activation's locals. **Steps** are the obvious ones, with:

- `new S{..}`: a fresh object in the current arena.
- `S{..}` bound by `let`: a fresh object in the slots of the current block;
  `&x` of it is the reference to that object.
- leaving a `pool`: the slots and the arena of the block are freed;
  returning: the slots of the body are freed. Freed objects stay in the
  heap, marked dead.
- `lift(e)` in a pool at k >= 1: copies every object reachable from `e`
  whose home is the arena of the current pool into the arena of the pool
  around it (the entry arena if k = 1), preserving sharing and cycles;
  objects with other homes are shared, not copied.
- A string is an object with no fields that is never written. `"..."` is
  static; `fresh()` is a new one in the current arena. `lift` of a `str`
  copies it wherever it is, and `return` of a `str` from inside a pool
  copies it into the arena the function was entered with (3.19).
- **Stuck** (the fault): reading or writing a field of an object marked
  dead, or following a reference to one.

The checker never runs anything; stuck is the harm it exists to prevent.
`tests/core` makes it observable: the model's interpreter raises on it.

## 3. Statics

### 3.1 What is known about a value

For an expression `e` at nesting k, in function `g`:

- **hi(e) = (r, S)**, `r` an integer rank (-1: none) and `S` a set of
  `g`'s parameters. Read: the object `e` refers to is, unless `e` is
  nil, either in a home of rank <= `r` of this activation, or reachable
  from the argument given for one of the parameters in `S`.
  A parameter `p` starts as `(-1, {p})`.
- **lo(e)**, the rank of the home of the object itself, or `?`. Known
  only where the checker can name the memory: it comes from `new` at k
  (`2k`) and `&y` of a stack struct in block b (`2b + 1`), through a
  `let`. Anything else is `?`.

**The one fact about unknown memory** (U): memory reached by a reference
with no parameter in its sources was made in this activation or its
callees, so its rank is >= 0. Hence `lo = ?` and `S = ∅` mean "some rank
in `0..r`", and **the oldest it can be is 0**.

### 3.2 Expressions

| `e` | hi(e) | lo(e) | conditions |
|---|---|---|---|
| `n`, `nil` | (-1, ∅) | | |
| `x` | what its `let` gave | what its `let` gave | |
| `&x` | `(2b+1, ∅)` | `2b+1` | x a stack struct of block b |
| `new S{f=e..}` | `(2k, ∪ Si)` over the ref fields | `2k` | each ref field: `judge((ri, ∅), 2k, ∅)` (3.10) |
| `e.f` | `(down(r), S)` of `e` | `?` | `down(r) = r` if r is even or -1, else `r-1` |
| `lift(e)` | `(min(r, 2k-2), S)` | `?` | k >= 1, `r` even or -1; a `str`: next row |
| `lift(e)`, e a `str` | `(2k-2, ∅)` | `?` | k >= 1 (3.19) |
| `"..."` | (-1, ∅) | | |
| `fresh()` | `(2k, ∅)` | `2k` | |
| `g(a1..an)` | `(join(2k, r1..rn), ∪ Si)` over ref args | `?` | the call rule |

`e.f` is a load: what memory holds is no younger than the memory (the
invariant of section 4), so `r` is inherited, rounded down because memory
never holds a slot's address (3.4); and `lo = ?` because memory may hold
what is older than itself. This asymmetry is the one INVARIANTS section 6
calls "the one asymmetry everything turns on".

A call's result: its sources are all the reference arguments (G refines
this by types: `src_bits`); `2k` stands for "made by the callee, in the
arena current here". The ranks are joined by **`join`**: the younger of
the two, and odd if either is. A plain `max` would hide that a result may be
the address of a slot: in a pool, `lift(id(&y))` would have rank `max(2, 1) = 2`,
look like an arena object, and `lift` would lower it to 0 (found by the
model's oracle, case `c14_join`).

### 3.3 The judgment

A **place** is the memory a store lands in, described by `P = (λ, SP)`:
`λ` the rank of the home of the memory if known, else `?`; `SP` the
parameters it may be the memory of (or reachable from).

    judge(v, λ, SP)   with v = (r, S), accepts iff

      r = -1 and S = ∅                                  (nil)
    or r is even or -1, and
         SP = ∅, S = ∅,  r <= max(λ, 0)                 (numeric)
      or SP ≠ ∅, r <= 0, and
         every p in SP is mut,                          (it writes through p)
         if r = 0:  every p in SP is into,              (made in the entry arena)
         every q in S is keep                           (kept past the call)

The first line of numeric is J of INVARIANTS section 6 with fact U: the
oldest the place can be is `max(λ, 0)`. The second branch is *pass up*:
the store's legality depends on the caller, who knows the homes of the
arguments, and the marks are the contract: the call rule (3.5) makes the
caller establish it. An odd `r` (an address in a frame) is never accepted:
it is only ever bound to a name or given to a parameter.

### 3.4 Statements

- `let x = e` binds x with hi(e) and lo(e).
- `let x = S{f=e..}` in block b: x is a stack struct of rank `2b+1`; each
  ref field, `judge(hi(ei), 2b+1, ∅)`.
- `place = e` with root `x` and `n` field steps. The place is
  `P = (λ, SP)` with `SP = S(x)` and: `λ = lo(x)` if n = 1 and x is a
  reference local or stack struct with a known lo, `?` otherwise.
  (A deeper place goes through a load.) If `e` is a reference: `judge(hi(e),
  λ, SP)`. If `e` is an int: every `p` in `SP` is `mut`. **Whatever is written, nil included, every `p` in
  `SP` is `mut`**: a write through what is read-only is refused (G: E1270). `judge` accepts nil and so says nothing
  of the write, which J does not mind and K does: the model found this first, when two workers of a `parallel`
  raced on `p.g = nil` through a parameter without `mut` (3.14, case c40).
- `pool { s* }`: the body at k + 1.
- `return e`: `e` of reference type needs `r <= 0`: the entry arena or
  older, never a pool's or a slot (rules 20, 21); sources are free. A
  `str` returned from inside a pool (k >= 1) needs nothing: it is copied
  (3.19).
- A call as a statement is checked as in 3.5.

### 3.5 The call rule

For `g(a1..an)` at nesting k with callee marks `keep_i, mut_i, into_i`,
write `Pi` for the place "memory reached through ai":

    Pi = (lo(ai), S(ai))   if ai is a *clean* local (3.7): everything it reaches
                           was made in its own pool, so its own depth is the
                           depth of all of it (the finer rule 23)
    Pi = (lo(ai), S(ai))   if the parameter's struct is *flat*
                           (every ref field points to a leaf): the callee
                           can only store into ai's own memory
    Pi = (?, S(ai))        otherwise (it may store deeper, through loads)

    for every j with keep_j:           r(aj) even or -1, and every q in S(aj) is keep
    for every i with into_i:           judge((2k, ∅), Pi)
    for every i with mut_i and
        every j with keep_j:           judge(hi(aj), Pi)      (j = i too)

A **sink** is a `mut` or `into` parameter whose struct has a reference field: only through a
sink can a pointer be stored. A `mut` parameter of a leaf struct holds only ints (or, for an owner, strings it copies: 3.20), so the last two lines
above run for sinks only (this is what the contract of 8.3 promises: a leaf takes no reference).
The `keep` line runs for every call: what a callee keeps may be in what it returns (3.10), so it matters
although nothing can be stored (case c55).

**What is read-only is not given where it may be written** (G: E1086, E1109): an argument whose sources
include a parameter `q` for a `mut` or `into` parameter of the callee needs `mut` on `q`, the call rule's
last line (case c39: without it a worker passes its read-only parameter on to a writer).

The first line is SPEC 9.10's "a local's address is refused for `keep`" (G: E2010, E2026): no `keep` parameter
ever holds a slot's address, or the data of a parameter that may. `judge`'s parity refuses an odd rank wherever
something is stored; without it a store of `&y` into a younger object would round down on the next load so that it
looks like an arena's, and `lift` would carry a dangling pointer out of its pool
(`tests/core/cases/c56_odd_slot.core`). The
`into` line is "a caller may not give an `into` parameter memory older
than its current arena" (inside a pool: nothing from outside it). The
`keep` line against a sink is "what a `keep` parameter is given must live as long as the memory
the callee stores through". A parameter passed on needs the same mark on
it (`SP`/`S` in `judge`).

### 3.6 Functions

A function is checked once, against its own marks, with each reference
parameter `p` bound to `(-1, {p})`, `lo = ?`, at k = 0. `main` has none.
The program is accepted if every function is.

### 3.7 Clean locals (the finer rule 23)

gxc's escape.c computes, for each function and without regard to order, which
locals are **older** (`older_of`, `older_bind`, `older_into`): a local that holds
or is reached from something that was not made new for it. A local declared in a
pool (`k >= 1`) by `let x = new S{..}`, or by `let x = g(..)` for a made call (3.8) with
no reference-typed argument, and not older, is **clean**. The core
computes the same marks in a pass over the function before checking it
(`Checker.older_pass`):

- `older_of(e)`, for a ref-typed `e`: nil, ints, string literals and `fresh()`: no. A variable `x` or `&y`: yes,
  and `x` is marked older (its memory is now reachable from two places). A load
  `e.f`: `older_of(e)`. `new S{f = e..}`: any `older_of(e)`. A made call (3.8) with no
  reference-typed argument: no. Any other call, and `lift(e)`: yes, and every argument is
  marked.
- `let x = e`: if `older_of(e)`, `x` is older. `place = e`: if `older_of(e)`, the
  root of the place is older.
- a call `g(a..)`: for every sink `i` and every `keep` parameter `j <> i`, if `older_of(aj)`
  then the root of `ai` is older: the callee may store `aj` through `ai`. (`j = i` stores an
  argument in itself, which reaches nothing new.)

Only a local is clean. A literal written as the argument, `g(new S{..}, a)`, is not, although
nothing but the call has it: the call may store an older `keep` argument in it, load that back
and store through it. A local is marked older by that call (the last marking rule above); a
literal has no name to mark. The core and gxc took such a literal as clean for a day, which was
unsound (8.8, case c53, the mutation `call-fresh`).

Not marked: `x` as the argument of a call that stores nothing of it (a `mut`/`into`
place, or an argument of no `keep` parameter), and loads of `int` fields.

**Lemma K (clean).** For a clean `x` declared at nesting `j`, at every point every
object of `Reach(x)` has the key of the arena of that pool, or is a string literal (for a call-bound `x` too: by
Lemma M the callee made all it reaches, in the arena current at the call), and the only reference to
an object of `Reach(x)` from outside it that is not a literal is `x` itself (and, during a call, a
parameter bound to it).
*Proof.* The initial `new` has nil or clean literal parts, all made at nesting `j`.
What can add to `Reach(x)`: (1) a store rooted at `x`: its value is nil or a clean
literal (else `x` is older), made at the current nesting `k >= j`; `judge`'s numeric
branch with `λ = lo(x) = 2j` for a shallow place, and `λ = ?` (so 0) for a deeper
one, accepts only `k = j` and a shallow place; (2) a call with `x` as a `mut` or
`into` argument: the `into` line and the `keep` line both use `P = (2j, ∅)`; the
values stored are made by the callee in the arena current at the call
(`2k <= 2j`, so `k = j`) or are `keep` arguments, which are nil or clean literals
made at nesting `k`, again `k = j`. A reference to `Reach(x)` from elsewhere needs
`x` (or a load from it) as a value, which marks `x` older. ∎

### 3.8 Made functions (`made_var`)

`made(g)` says that every `return` of `g` gives back memory `g` made itself, in the arena it
was called in. It is a summary computed like gxc's `rmade` (escape.c): it starts false for
every function and is recomputed until nothing changes. A `return e` counts (only at the
function's own level, not inside a pool) if `e` is a `new` literal, a local of that level
bound by `new` or by a made call, or a made call. Every dependence is monotone, so the
iteration reaches the least fixpoint, and a recursive function is never made on the
strength of itself. A **made call** is a call of `g` with `made(g)` and with no parameter whose
struct type can hold the result's (`src_free`: gxc's `src_bits == 0`).

`let y = g(..)` of a made call gives `lo(y) = 2k`: its own memory is where `y` was made
(`made_var`); with no reference-typed argument `y` may also be clean (3.7).

**Lemma M (made).** If `made(g)` and `g` is called with no reference-typed argument, every
object reachable from the result was made by the call, in the arena current at the call
(rank `2k` of the caller).
*Proof.* `g` has no reference parameter, so nothing it can name is older than its own
activation. Its `return` has rank `<= 0` (3.4), so every key it reaches is `<= e_g`; the
objects it made are in arenas `>= e_g`; together exactly `e_g`, the arena current at the
call. ∎ (`made_var`'s `lo` alone needs less: only the result's own object.)

### 3.9 Function values

A function type carries the marks of each parameter, as a signature does. A function name `g`
used as a value has the type of its own signature, with its own marks; it refers to no memory
(rank -1, no sources). **Conversion**: a value of type `φ'` may be taken as `φ` (an argument
for a parameter of type `φ`, or `let f φ = g`) only if the two have the same parameter types and
result and, for each parameter, `marks(φ') ⊆ marks(φ)`: the function does no more than the
type lets its callers assume. Anything else is refused (gxc: the type-compatibility test).

A call `f(a1..an)` through a local or parameter `f` of type `φ` is the call rule of 3.5 with
the marks of `φ`, and the result is as for any call (3.2): never a made call (3.8), and
`call(f, ..)` makes every reference argument older (3.7: any argument may be stored through
any other). If `f` is a local bound once by `let f φ = g` (or by a copy of one), the call
is checked with the marks of `g` itself: a **known callee** (gxc: `known_callee`), more precise
and no less sound, since `marks(g) ⊆ marks(φ)`. A parameter has no known callee.

**Lemma F (function values).** If a call through `f : φ` has `Contract_φ(A')` at entry and runs
a function `g` with `marks(g) ⊆ marks(φ)` (position by position), then `Contract_g(A')` holds.
*Proof.* Clause by clause (8.3). (K0): `g` has a `mut` parameter, so `φ` has it, so the
premise holds; every `keep` argument of `g` is one of `φ`'s. (P): the same pairs, a subset.
(B1): the `into` worlds of `g` are among those of `φ`. (B2): `g` has a `keep` argument only if
`φ` does, so `φ`'s band exists; `ε` of `φ` serves for `g`: the keep reach is a subset, the
bounds `ε <=` (reference-holding memory of the worlds) are over fewer worlds, and `ε = e`
where `g` has an `into` since then `φ` has one. (K3): `into` flat places of `g` are among those
of `φ`. ∎ So Lemma C holds for the callee that runs, whatever function the value holds, and a
call through a value needs no new case in the proof of the theorem.

### 3.10 Constructors (E2b)

A `new` literal may have a field whose value comes from a `keep` parameter (`new M{n=p}`,
`new F{l=p.l}`): every `q` in a field's `Si` is `keep` (case c54). A parameter that is not may be the address of
a slot, and a load from the object would take it for an arena's. The numeric rank condition is checked on the field's rank alone, and the
object's sources are the union of its fields': `hi(new) = (2k, ∪ Si)`. What is loaded from it has
those sources, so its `into` stores and its `keep` returns are judged in the pass-up branch, as
data of the parameter's world. Only the literal does this. A store `x.f = e` into a local that
was built so has `S(x) ∋ p`, so is judged as a store through `p`; into a local with `S = ∅` a
parameter-derived value is still refused. A constructor's call result takes all its reference
arguments as sources (3.2), so a caller sees that it holds them.

*Proof, in the invariant.* I1 (a reference points no younger than its holder) holds at
birth: a world object has a key `< e_A <= ` the object's. I2 holds, as every source is `keep` and a `keep`
parameter holds no slot's address (8.6). What the abstraction needs is that no object with `S = ∅` reaches a world
object except through the alias case (U', case (d)): a value with sources enters an object only
by a literal (which passes them on), or a store (refused numerically into `S = ∅`, judged
pass-up otherwise). So the facts used for `S = ∅` places in Lemma C ((B1), (B2), (K3), "its
ref-holding reach is `>= e_A`") are unchanged. ∎ (`new-src`, which drops the sources, lets a
function store what it makes through what it loaded from `p`: case c26.)

Made functions (3.8) with reference arguments now exist: `mk(keep p &Leaf) &F { return new F{l=p} }`
is made, and `src_free` (a Leaf cannot hold an F). A made call with a reference argument gives a
local that is not clean (its object may hold the argument): `made-args`, case c27.

### 3.11 Collections of pointers (E4)

A list of pointers `list[&S]` and a map `map[int]&S` are, to the judgment, one object in an arena
with an unbounded number of reference fields all of type `&S`. The core writes them as the struct
`L_S` (list) and `P_S` (map) with one abstract field `e`, its elements: `e` is element 0, `e3` element
3 (`c[3]` in the model's syntax), and a store to `e+` appends (`c.add(x)`; G's `push`, or a new key). The
literal is `new L_S{e=x}`, a collection of one element (G: `list[?&S]{x}`). So every rule of 3.2 to 3.5 applies as
it stands, with these readings:

- A store `c.add(x)` or `c.e = x` is a store into a place of the collection's own memory, judged as a
  store through a field (3.4): into a collection made in the pool, a value made there is fine; into one
  from outside it, not; through a parameter, the same marks (`mut`, `into`, `keep`) as for a struct.
- `c[i]` is a load of the abstract field: `(down(r), S)` of `c`, `lo = ?`.
- *Flatness* is by the element type, as for a struct with one reference field: `L_Leaf` and `P_Leaf` are flat (a
  list of pointers to leaves), `L_N`, `L_F`... are not.
- A collection made by `new L_S{e=..}` holds its elements' sources (3.10), is clean when its elements are (3.7),
  and `lift` copies all its elements.

**Why this is enough.** Every statement of the lemmas of 8.5 quantifies over the reference fields of an
object, one by one: I1 (a reference points no younger than its holder), I2 (no slot address in memory), the
key of a loaded value, and the contract on the places given for a parameter. None counts the fields of an object,
so one with an unbounded number, written by appends and overwrites, is covered. A weak update is the point: a store
to `e` and an append are checked against the same bound, so the bound holds for every element; reads give the
join over the elements, which is what the abstract field says. What the abstraction leaves out, and the core
does not claim: iteration (`for x in c` binds an element and is a borrow, K), growth while it is read, the
deletion of an entry (the map's owned copy is freed, a pointer to it is a borrow), and plain data and strings,
which an owner copies (INVARIANTS section 2; owners of strings are 3.20).

### 3.12 Enums (E5)

An enum value of G is a tagged union, by value, whose variants have fields (`enum M { V { n &N; x int } }`),
built by a literal and read by a `match` that binds the variant's payload. It is never written: no
assignment reaches a payload field, and a binding is a read-only view. gxc treats an enum as a struct whose
reference fields are those of all its variants (escape.c `holds_refs`, `esc_refs`: `TY_STRUCT` and `TY_ENUM`
together), a pointer to an enum as a pointer to such a struct (`is_sptr`: the hole of 0.26.0 was that it
counted `&Struct` and not `&Enum`), and a pattern binding as a local that names the payload.

So the core needs nothing new: an enum is a struct with the union of its variants' fields, built by `new`
(3.2, and 3.10 for payloads that come from a parameter), read by loads (`let h = e; h.n` for a match's
binding), and never the target of a store, which is a subset of what a struct allows. The tag decides which
fields exist, not where they point, and `J` does not look at it. A claim like this is where a classification
error hides, as the 0.26.0 one did, so the emitter writes the core struct `M` as an enum with one variant
(`tests/core/emit.py`, `ENUMS`) in every program that never stores through it, and the differential test
checks gxc's verdict on it against the model's; case c32 is the hole of `tests/check/reach_intoenum_fail.gx`.

### 3.13 Tasks (E6)

`taskgroup { s* }` is a block at the nesting `k` it is written at, with no arena of its own; write `gd = k` for
its depth. `spawn g(a..)` in it (at any nesting `>= gd`, in pools opened inside it too) starts a task, `g` a function
that returns nothing (G: or `!`). A task is a call in a pool placed at its group: it runs in an arena that is opened
where the group is (depth `gd + 1`) and ends with the task, and the group does not end before its tasks do (SPEC 12,
INVARIANTS rule 13). Its arguments are read at the spawn.

    spawn g(a1..an) at nesting k, in a group of depth gd:
      rule 13   every reference argument has rank <= 2*gd, or is nil, or is a parameter's data (r = -1);
                a slot address (odd rank) is refused, but for  &y  of a variable declared before the
                innermost enclosing group (rule 14)
      the call rule of 3.5 with  k := gd + 1  for what the callee makes (the into line:
                judge((2(gd+1), ∅), Pi)); the keep lines as they are

The first says what a task can reach outlives the group: its arguments are older than the arena the task runs in,
or the same as the group's own. The second makes `into` on a task's parameter refused for any place an argument
names: what the task makes lives in `gd + 1`, younger than every place it may be given. A task may still store
arguments through each other under the keep lines (`mut` and `keep`, as for a call), and write ints.

The model runs a task when its group ends, the latest a scheduler may: the argument values were read at the spawn, so
an argument made in a pool that has ended by then is dead when the task starts (a fault: rule 13), and an object the
task makes and stores in an argument is freed when its arena is, at the end of the task (a latent dangling
reference: the `into` line). Running a task earlier shows nothing the group's end does not. What the model does not
say is what tasks do to each other and to the body while they run together: that is exclusivity (K), not modelled.

### 3.14 `parallel` and data races (E7)

`parallel g(a)` runs `g(a)` on two workers, each in an arena of its own, the caller waiting (G: `parallel(2,
bind(work, a))`, work a function of `(a, i, n)` returning a value; the core drops the result). The workers share what
`a` reaches, in place and at once; G's rule 10 says they may only read it. The core states it with the marks:

    parallel g(a):  g has one reference parameter, and it is neither mut nor into;  then the call rule as 3.5.

Since a write through a parameter needs `mut` (3.4, the read-only rule) and a call that writes passes the need up
(3.5, last line), a worker with no `mut` writes no memory its argument reaches. What each worker makes lives in
its own arena, which the caller adopts at the end; the core's workers return nothing, so nothing adopts. The
statement of the theorem for K-par: **in an accepted program no worker stores to an object reachable from the
shared argument at the start of the parallel.** The model's interpreter checks it (the race oracle: a store by a
worker to one of those objects is a `Fault`), and ThreadSanitizer checks gxc's side of it in the differential test.

gxc's rule reads a summary of what the worker writes (`writes`, per function and parameter, through calls, tasks
and function values), not the marks, so a worker with `mut` that never writes is accepted by gxc and refused by
the core: the core is stricter (deviation 15).

### 3.15 K at a call (E8, first step)

A **path** is a variable followed by `.f` and `[]` steps (a collection's elements are all `[]`): the part of a
variable an expression names. A name bound by `let z = e` where `e` has a path stands for that path, as in
esc_excl.c (`alias`, `xroot`, `xpath`); a literal and a call's result have none. Two paths overlap if they are the
same variable and one is a prefix of the other. For a call `g(a1..an)`:

    for every i < j with ai and aj reference arguments, mut or into on the callee's i-th or j-th parameter:
        path(ai) and path(aj) do not overlap                                   (E2007)

The call's callee may change one of two overlapping arguments while it uses the other. The model's oracle
checks the same on the heap: at a call, two arguments, one of them `mut` or `into`, that reach one object are a
break of K. Whether it is a `FAULT` or a `K2` depends on the paths the checker compares: if they overlap the
checker should have refused (a `FAULT`: a bug in the model, or in this section), otherwise two names reach one
object through memory (`k(v2.g, v2.l)` where `v2.g.l` is `v2.l`; two variables whose `g` fields are one node: case c43) and
it is the limit K2, counted. The statement for this row: **in an accepted program, a break of K at a call is
K2**; the mutation `k-args` (the rule off) turns the cases c41 and c42 into `FAULT`s.

Where gxc differs: it does not follow a name through an `or` (a call argument `(x.g or {..})` has no path), nor a
`match` (an enum's payload read by `match`, which the emitter writes where the core has `v.n`), so a program that
reads a part in those ways is accepted by gxc and refused by the core (deviation 16); the emitter binds a load
argument by `if t := x.g`, which gxc follows. Not in the core yet: rule 12 (`&a[i]` given to a call) and rule 16 (a pointer to an element).

### 3.16 A loop over a collection (E8, second step)

`for p in c { s* }` reads the collection `c` in place; `p` is an element of it (`let p = c.e`) and names the path
`c[]`. While the body runs, nothing may change `c`'s length, or `c` itself, or what holds it (E2008, E2009):

    in the body of a loop over c, for a change at path q:  q is not a prefix of (or the same as) c's path
    a change is  c'.add(x) (an append) at path c', a store into a map (an insert or an overwrite of an entry),
                 and a call whose callee may change an argument (mut or into) at that argument's path

Changing an element in place (`c.e = x` on a list, `p.g = nil`, `touch(p)`: the path `c[]` is longer than `c`) is
not a change of the collection, as INVARIANTS section 7 says. The checker records the path of every loop and of
every append; the oracle runs the loop over the real object and, after each statement of the body, compares the
collection's length (and, for a map, the stores into it) with what they were at the start: a change is a break of
K, a `FAULT` if the paths the checker compared overlap (the checker should have refused) and a `K2` if two names
whose paths do not overlap did it (two parameters that are one list, c47: `d := id(c)` has no path). The mutation
`k-loop` turns cases c44 and c45 into faults.

### 3.17 Views of lists (E8, third step)

A list `list[T]` has a storage array of some capacity; a push that fills it moves the list to a new array (twice
the size, in the list's arena, so the old one stays valid: SPEC 9.3). `view(c)` is a pointer into the current storage
(G: `l[..]`, `l[a..b]`, `*l`). It is **second-class**: a local only, never stored in memory, returned or given to a call
(the core refuses the first two, E2001, and leaves out the third). Its J meaning is that of the list (a view points into the
list's arena), so every rule of 3.2 to 3.5 applies to it as to `c`. K says:

    a change of c's length (c.add, a callee that may change an argument at an overlapping path) at path q is refused
    while a view v of c, bound to a local, is used later: used in a statement after it in an enclosing block, or,
    if the change is in a loop entered after the binding, used anywhere in that loop                      (E2002)

The model keeps the array each view was made from. When a push moves the list the old array is kept as it was; a
write through a view of an array the list has left is lost, and a read of one that shows an element the list has
since changed is stale: both are breaks of K. They are `FAULT` if the change that moved the list is one the checker
compares (the paths overlap) and `K2` if it was made through another name (c52: `d := id(c)` has no path). A read of
a stale view that shows what the list shows is no harm, so it is not a fault (case c50 changes an element first).
The mutation `k-view` turns cases c48 and c50 into faults. A callee `f(mut l)` that does not grow `l` is refused by the
core (a `mut` mark) and accepted by gxc (what the body does), as in deviation 11.

### 3.18 Reassigned locals, loops and branches (E9)

`var x = e` declares a local of type `&S` or `str` that `x = e'` may assign again (G: `mut x := e`). `loop { s* }` runs
its body any number of times (G: a `for`) and `if n { s* } else { s* }` one of its arms; both are blocks with no
arena, so the nesting `k` is unchanged, their names end with them, and the checker reads each body once, not
knowing how often or whether it runs. Because a use may run after an assignment written after it, what the checker
knows of a var cannot depend on position. For a `var x` declared at nesting `k`:

    F(x) = (r, S)   the least fixpoint, over the initialiser and every assignment to x in the function, of
                    r = join r(ei)   (3.5's join: a slot's address stays odd),  S = union S(ei)
    each such ei:   r(ei) even or -1, and r(ei) <= 2k          (it lives as long as x's block; never &y)
    a use of x:     (r, S), lo = ?, never clean, a call-bound value is not made, no known function

Sources are free in an assignment: binding a local is not a store (judge is not asked). A store through `x` is judged
as for a `let`, with `SP = S(x)` and `λ = ?`. `x = e` marks what `e` uses as older (3.7). `return x` does not make
a function made (3.8). The checker walks a body until no `F` grows; every refusal is monotone in the facts (a
younger rank or more sources never turn a refusal into an acceptance), so one raised on the way stands.

Stricter than gxc: `var x = &y` is refused, which gxc accepts (it refuses the assignment `x = &y`, E2033).
Left out: var ints, function values, collections and stack structs, `&x` of a var, `break` and `continue`, and K
for a reassigned name (paths stay by name: 3.15).

The model runs a loop's body three times, ends the names and slots of a body each time, and evaluates Lemma E after
every assignment. Mutations: `var-flow` (facts in text order, no fixpoint; case c57), `var-sources` (c58),
`var-rank` (c59), `var-clean` (c60).

### 3.19 Strings

A `str` (G: `string`) is a reference to bytes that are never written: to every rule of section 3 it is a
reference to a struct with no fields, so a leaf. A struct with a `str` field is therefore not a leaf (a
reference can be stored in it, so a `mut` parameter of it is a sink), and is flat if its other reference fields
point to leaves. A string stored in a struct or a collection is judged as any reference: `judge`, so a parameter's
string needs `keep` (3.3), as does one given to a literal (3.10). A `str` parameter may only be `keep`: there is
nothing to write.

Three expressions make or move one:

- `"..."`: static, (-1, ∅).
- `fresh()`: a new string in the current arena. It stands for every G construct that makes one: concatenation,
  interpolation, `string(b)`, the result of `replace` or `join` (SPEC 9.6). A slice `s[a..b]`, `trim` and the
  pieces of `split` are the same reference as `s`, so they need no construct (what holds the pieces is a slice,
  not in the core).
- `lift(s)`: a copy in the arena under the innermost pool, **whatever `s` is**, so (2k-2, ∅): the copy owes
  nothing to the parameter `s` came from. (A pointer's `lift` keeps its sources: it copies only what the current
  pool owns.)

And one statement differs: `return s` from inside a pool copies `s` into the arena the function was entered with,
so any `s` may be returned there. A function with such a return is not made (3.8): nothing asks, since a string
is never a place.

The model's mutations `str-nocopy-return` and `str-nocopy-lift` take either copy away in the interpreter; cases
c63 and c64 then fault, and the search finds both (8.8). Cases c63 to c68 have G ports.

Not modelled: the bytes (an index, a length and a comparison read them and make ints), `s.bytes()` and a
`string`'s views as slices, `&C.char` wrapped by `string(p)` (C); the owners' copies are 3.20.

### 3.20 Owners (a map of strings)

G's maps, cells and slabs *own* what is stored in them (SPEC 9.4, 9.5; INVARIANTS "Owners"): a string stored
copies into memory of the owner's own, overwriting or deleting frees the old copy, and a read copies out into the
arena current at the read. The checker relies on this for every string in a map, and 3.19 left it out. The core
has one owner, the map collection of 3.11 with `str` elements, written `P_Str` (G: `map[int]string`; a `cell[string]`
is the same with one slot, SPEC 9.5). Its contrast is `L_Str`, a list of strings (`list[string]`), which is an
ordinary collection: `push` keeps the reference, and a string made in a pool cannot be pushed onto a list from
outside it (case c71).

Syntax: `new P_Str{e=s}`, `c.e = s` and `c[i] = s` (overwrite), `c.add(s)` (a new key), `c[i]` (a read),
`let x = c[i]` (a **name** for the entry), and `c.del(i)` (G: `m.remove(k)`).

Statics:

- **A store into an owner judges nothing**: not the rank of `s`, not its sources, not `keep`. The write itself still
  needs `mut` on every parameter the place may be (3.4's "whatever is written"). So `fn put(mut o &P_Str, s str) {
  o.add(s) }` is accepted, where the same with a struct is refused for want of `keep` (c72 against c66); and a
  literal `new P_Str{e=s}` holds nothing of `s`'s sources (3.10 does not apply).
- **An owner takes no pointer**: `P_Str` is a leaf for the call rule (`is_leaf`), so a `mut` or `into` parameter of it is
  no sink (3.5). This is gxc's reading too (INVARIANTS rule 7: a store into what copies keeps only the references),
  and removed most of the programs of the differential test where the core was stricter (item 11 of section 7).
- **A read is a copy**: `c[i]` is `(2k, ∅)` with `lo = 2k`, as `fresh()` (3.19), whatever the owner's home. It may
  be stored where a string made here may.
- **A name for an entry**, `let x = c[i]` (G: `x := m[k]`, SPEC 9.4): reads the owner's copy in place, so nothing is
  copied when x is bound; **each use of x is a copy**, `(2k, ∅)` at the nesting k of the use, not of the binding.
  So a use inside a pool is the pool's: storing it outside is refused as any pool string is (c78), and storing it
  into an owner is accepted, the owner copying it again (c77).
- `for` over an owner is refused (left out, section 7).

Dynamics:

- a store makes a new string object homed with the owner object, and the owner lets go of the one it replaces;
- `c.del(i)` removes the entry and lets go of its copy;
- a copy the owner lets go of is **freed at once, unless a name reads it**: then it waits, and is freed when the last
  name's block ends (a name's block is the block it was bound in, a loop or `if` body included);
- a read, and each use of a name, make a new string object in the arena current there;
- `lift` of an owner is the pointer `lift` of 3.2: its copies have its home, so they are copied with it.

**Invariant I4 (an owner's copy has one holder).** A copy made by a store is referred to by exactly one entry of
one live owner, and otherwise only by names of running blocks; a read or a use of a name yields an object nothing
else refers to. *Proof.* The only steps that make a reference to a copy are a store (which makes a new one and
puts it in one entry), and the binding of a name (which counts it); a read and a use make new objects. A copy
enters no struct or local except through a name, whose uses do not hand it out. ∎

**Lemma J, owner case.** A store into an owner keeps I1 and I2: the copy is homed with the owner object, so
`key(copy) = key(owner)` (I1: no younger), it is in an arena, not slots (the owner is an arena object, as a stack
struct cannot be one), and it is a leaf, so it holds no reference and changes no bound of Contract (8.3). Nothing
is asked of `s`, which is only read. *Free.* By I4 nothing but a name refers to the copy an overwrite or a delete
lets go of, and a name's copy is freed after its block's locals are gone (I3), so no live object or local refers to
a freed one. The model's `scan` checks exactly that after every block end, and a use of a name or a read of a freed
copy is a fault of its own. A read and a use of a name are as `fresh()` (8.6, strings, point 2). ∎

The model's mutations: `owner-nocopy-store` (the owner keeps `s` itself: a pool's string in an outer owner dangles,
108 041 faults in the search), `owner-nopin` (a copy freed under a name, 58 688), `owner-pin-nocopy` (a use of a
name hands out the owner's copy, 2608: found by a loop whose name is out of scope when the owner replaces the copy),
and `owner-nocopy-read` (a read hands out the copy, shown by case c73 only: it needs a call, a store and a use).
Cases c70 to c78 have G ports; the differential test has a source of its own (`--source owners`).

## 4. The invariant and the theorem

At a configuration, for each live object `o` (home of rank rank(o) in the
activation that made it; ranks of different activations are ordered by
the stack: an older activation's homes are older):

- **(I1) older or equal.** Every reference in `o` points to a live object
  whose home dies no sooner than `o`'s (as ranks: `rank(target) <=
  rank(o)`, with slots after the arena of their block) and to an arena
  object, never a slot.
- **(I2) frames hold locals.** The address of a slot occurs only in
  locals and in arguments of the call in progress.
- **(I3) contracts.** Each running call satisfies the contract its callee's
  marks assume of its arguments (3.5).

**Theorem (safety).** If a program is accepted, no step of it is stuck.

**Lemma (pool exit).** If I1-I3 hold and a block ends, no live object
outside it refers to its arena or its slots.

**Lemma (judge).** If `judge(v, λ, SP)` holds and the store is made, I1-I3
hold afterwards, assuming the contract of 3.5 for the activation.

**Lemma (U).** Memory reached without a parameter in its sources has
rank >= 0.

I1 is INVARIANTS section 2's "memory at depth d only ever holds values of
depth <= d". Section 8 has the proof.

## 5. Where the rules of INVARIANTS section 3 sit

| Rules | In the core |
|---|---|
| 1, 2, 3, 4 | `judge`, numeric branch, with `lift` (3.2) the only way down |
| 5, 19, 21 | an odd `r` is never accepted by `judge` (so not as a `keep` argument either) or by `return` |
| 6 | the `into` line of 3.5 |
| 7, 8, 9 | the `keep` line of 3.5 |
| 10 | `parallel`, 3.14 |
| 12, 16 | out: element addresses |
| 13, 14 | tasks, 3.13 |
| 11 | out: sort, function values |
| 17 | out: C |
| 18 | 3.20 for a map of strings (copy in, free on replace, copy out); out: other owners, `for` over a map |
| 20 | `return`, 3.4 |
| 23 | the flat/non-flat split of 3.5: a non-flat argument's `λ` is `?` |

## 6. Examples

Accepted and refused, with the reason. These are the first programs of
`tests/core`.

| Program | Verdict | Why |
|---|---|---|
| `pool { let a = new N{}; outer.next = a }` | refused | `(2, ∅)` into the entry arena: numeric, 2 > 0 |
| the same with `outer.next = lift(a)` | accepted | `lift` gives `(0, ∅)` |
| `fn put(mut o &N, n &N) { o.next = n }` | refused | S = {n}, n not `keep` |
| `fn put(mut o &N, keep n &N) { o.next = n }` | accepted | pass up; the caller proves it |
| `fn mk(into o &N) { o.next = new N{} }` | accepted | `(0, ∅)` into an `into` place |
| `fn mk(mut o &N) { o.next = new N{} }` | refused | r = 0 needs `into` |
| `pool { let t = new N{}; mk(t) }` with `mk` `into` | refused | `into` line: `(2, ∅)` against a place `0` (non-flat) |
| `fn f() &N { let x = N{}; return &x }` | refused | `return` needs `r <= 0`; `r` = 1 |
| `fn g(c &N) { c.next = &y }` | refused | the address of a slot is never stored |
| `put(&y, &m)` with `put(keep q &L, mut p &M)`, y and m stack structs | refused | the `keep` line: `&y` has an odd rank, which `judge` refuses |
| rule 23's hole: `into` through what the argument holds | refused | the non-flat place has `λ = ?`, so `max(?, 0) = 0` |

The same cases are written in G in `tests/core/g/` and run against gxc
by `tests/core_g.sh`: nine of the twelve refused ones are, with gxc's
escape errors off, caught at run time by `-P` or AddressSanitizer; the
others are refused by a rule that is not an escape rule (read-only: E1270)
or by one the switch does not turn off (E2025, E2026).

## 7. Where the core differs from gxc

Each is a place where a reviewer should look first, and `tests/core.sh`
counts them in its differential run.

**Stricter than gxc** (the core refuses what gxc accepts; a gxc
acceptance that goes wrong is a finding, one that runs clean is a count):

- **1.** Clean locals (3.7) are modelled, but only for the
  expression forms of the core: gxc's older marks also follow `.list()`, `.clone()`,
  slices, maps and its `oblind` fallback, and take the type's `holds_refs`
  (recursive) where the core uses one-level flatness.
- **2.** `lo` comes from `new`, `&y` of a stack struct and a made call (3.8), and nowhere else:
  no alias-following (a name for part of something).
- **3.** A result's sources are all reference arguments, not those whose type
  could be the result's.
- **4.** A slot's address is never stored (G allows some local-to-local stores).
- **5.** Flatness is by type, one level, not by the dynamic content.
- **6.** `lift` copies objects here; G's `lift` copies strings and slices, not
  pointers, so the pointer-`lift` exploits of the cases (c03, c06) are
  written without it in G. For a `str` the two agree (3.19); of the strings
  inside a lifted object the core copies only the current pool's, which is
  no less safe and cannot be written in G.
- **7.** A parameter's data may be put into memory a function made only when the object is built
  (`new`, 3.10), and only a `keep` parameter's (gxc lets a literal that stays local hold any parameter): a store into an existing local, and a field of a stack literal
  `let y = S{f=e}`, still refuse a parameter-derived value (`judge`'s numeric branch), where
  gxc accepts both.
- **9.** Function types are always marked, as written, and a call through a value uses the type's marks.
  gxc also has unmarked types, for which a call takes the union of the marks of every function of
  the type whose address is taken in the program (`fsum_type`), and for a marked type it narrows that
  union to what the type says (`type_mask`): the type's marks are an upper bound, the functions
  actually used as values the rest. So `apply(f fn(into &F), p &F) { f(p) }` is refused by the core
  and accepted by gxc when no function that stores is ever used as a value of that type (found by
  the differential test: about 100 programs in 13000 emitted).
  gxc also drops a function the program never reaches, and does not check its body; the emitter
  leaves the same functions out of what the model judges.
- **10.** A call through a value makes every reference argument older (3.7); gxc computes the older
    flags from the same summary (the union), so the two are alike, but the core does not
    look at the marks.
- **11.** The core reads what a function may store from its marks. gxc also looks at the body: an `into`
    that nothing made is stored through (gxc warns, W1007: "mut is enough") is not checked at the
    call, so a caller gives it older memory. Found by the differential test (8.8): about
    one program in 300 of the enumerator's sample is refused by the core and accepted by gxc,
    and these are most of them.
- **12.** gxc is stricter in three places the core is not: a literal argument whose parameter's struct is flat is
    taken by the core at its own depth (`lo`) and by gxc, which asks about every reference the type holds, as of
    unknown age (E2011, E2012); a local bound to a made call with a reference
    argument is older (so a flat `into` place it names is not known to be made here, E2011; the core
    uses `lo` for a flat place, 3.5);
    and exclusivity (E2007, K), which the core does not state.
- **15.** `parallel`'s workers: the core reads `mut`/`into` on the worker's parameter, gxc what the worker writes
    (E2018): a worker with `mut` that writes nothing is refused by the core and accepted by gxc.
- **16.** K's path analysis in gxc stops at an `or` and at a `match`: a part read that way has no path. The core's `v.n`
    on an enum is a path (3.15), and the emitter writes it as a `match`, so gxc misses overlaps there; about 2% of the
    K programs.
- **17.** A var that is never assigned is a `let` to gxc (its `reassigned` flag), so its own memory has a known depth and
    gxc accepts a store through it that the core, which gives a var no `lo` (3.18), refuses.
- **19.** A call's result takes the join of its arguments' ranks (3.2), a `str` too: given `&y`, the result is taken
    as perhaps a slot's address, which a string never is, and storing it is refused. gxc accepts it.

**More precise than gxc** (the core accepts what gxc refuses; sound either way):

- **8.** gxc computes the older flags in the same passes that find the made functions and never resets
  them, so a made function written after its first use does not make the local clean: the
  result depends on the order of the functions (`c19` refused, `c19b` with the functions the other
  way round accepted). The core finds the made functions first.
- **13.** gxc takes a local bound in the pool to a value read from older memory as made where the local is
    declared (`z := tops.n`, a `match` binding `V(h)`), so storing it into memory behind a pointer of unknown
    age is refused (E2004); the core gives a load the rank of its base through the name. The same read written
    as a field access (`tops.n`) is accepted by gxc.
- **18.** gxc takes a var that was a parameter's data and had new data stored through it as holding data made here, so
    giving it on asks for `into` (E2023, E2025); the core keeps the parameter as its source and asks for `keep`.
- **20.** gxc follows `lift(s)` of a `str` parameter back to the parameter, so storing the copy asks for `keep` (E2026);
    the generated C copies the bytes (`gxr_copy_str`), and the core gives the copy no sources (3.19). A false
    refusal, found by the differential test.
- **21.** A string literal read through a local bound in a pool (`a := "s"; v.s = a`) is a value of the pool to gxc
    (E2005), where `v.s = "s"` is accepted; the core keeps it static. As item 13, for a literal.

**What the core leaves out, with what each would add to the proof**

- *`break`, `continue` and a condition's value:* paths the checker already allows for, as it does not read
  conditions or count iterations (3.18). Var ints, function values, collections and stack structs are not in.
- *Slices:* a second name for the elements of an array; the views of 3.17 are the start of it.
- *Owners:* a map of strings is in (3.20). Left out: string keys (a key is copied and compared too), a value
  that is a struct or a slice (the copy would hold references: the copy's pointers are the owner's, as for any
  store), `for k, v in m` (an entry read in place for a whole loop), slabs (a handle names an entry: a stale one
  is a panic, which the core would treat as an index) and channels (a copy plus a move to the receiver, which
  needs the interleaving of tasks).
- *Tasks:* in (3.13), with spawn of a function returning nothing; channels, `select`, cancellation, `parallel`, and
  the interleaving of a task with its body (K) are not.
- *Interface values, bound methods, function values held in memory or returned, unmarked
  function types:* a value in memory has a `hi`, and gxc's call joins over every function of
  the type (`fsum_type`). 3.9 covers values of marked types held only in locals and parameters.
- *Views and iteration over lists and maps:* growth stays in the arena of the list (INVARIANTS section 2); a
  view is a borrow, K. Lists and maps of pointers themselves are in (3.11).
- *C:* `lo = -1`, trusted, as SPEC 11.

**K (exclusivity)** is stated in part (3.14 for `parallel`, 3.15 for calls). INVARIANTS section 7 argues that it
protects correctness except in `parallel`: a break of K is a lost write or a wrong answer, never a use after
free. The model therefore keeps its verdicts apart: `FAULT` is a memory fault or a break of K that the checker
should have refused, `K2` a break of K by two names whose paths do not overlap (the documented limit of section
7, "aliasing through memory"). The rows of K that are not in the core are in the list at the end of 3.15.

## 8. Proof

A hand proof, with the soft spots marked in 8.7. Read it with section 3
open.

### 8.1 Keys

Number the blocks of the running program from the bottom of the stack:
`pos(B)`. A home gets a **key**: `(pos(B), 0)` for the arena of a pool
block B, `(pos(B), 1)` for the slots of any block B; keys are ordered
lexicographically, and a smaller key dies later (equal arena and slots of
one block die together, the slots first). The arena an activation `A` of
`g` was entered with has the key `e_A` of the innermost pool block below
the call (the program arena for `main`). A static rank `r` of `A`
corresponds to a key `κ_A(r)`: `0` to `e_A`, `2k` to the arena of the
k-th pool of `A`, `2k+1` to the slots of block k, `-1` to a key below
all. `κ_A` is strictly increasing, because the blocks of `A` lie above
the block that owns `e_A`. So **`r <= r'` iff `κ_A(r) <= κ_A(r')`**, and
every comparison of section 3 is a comparison of keys.

`Alloc(A)` is every object allocated while `A` runs (by `A`, or by a
callee: a callee's `new` at its block 0 is in the arena current at the
call). Its keys are all `>= e_A`. `Reach(o)` is what `o` reaches by
reference fields now. For a parameter `p`, `α_p` is the argument object
and `W_p = Reach(α_p)`. An object is **ref-holding** if its struct has a
reference field; a struct is **flat** if every reference field points to
a leaf, so the only ref-holding object of `W_p` for a flat `p` is `α_p`.

### 8.2 What holds of every configuration

- **I1** every reference of a live object `o` points to a live object
  `o'` with `key(o') <= key(o)`, and `o'` is in an arena, never in slots.
- **I2** the address of a slot occurs only in locals and arguments.
  (I1's "never a slot", stated for the stack.)
- **I3** a local of block B holds nil or a live object with key at most
  `(pos(B), 1)`; names are scoped to their block.

I1 is closed under reachability: `Reach(o)` has keys `<= key(o)`.

### 8.3 What an activation may assume of its arguments

**Contract(A)**, for the whole run of `A`, **if `A` has a sink** (a `mut` parameter whose struct has a
reference field; otherwise nothing can be stored through a parameter; (K0) and I2 hold of every call):

- **(K0)** each keep argument `α_q` has an arena home, not slots.
- **(P)** (pairs) for a keep `q` and a **flat** `mut` parameter `p`, every
  object of `Reach(α_q)` has key `<= key(α_p)`: a store of a kept value
  can only go into `α_p`'s own fields.
- **(B1)** every ref-holding object of `W_p` for a **non-flat** `into`
  parameter `p` has key `>= e_A`.
- **(B2)** (the *band*) if `A` also has a keep argument (it can connect worlds): there
  is an `ε_A <= e_A` such that every object of `Reach(α_q)` for a keep `q` has key
  `<= ε_A`, and every ref-holding object of those worlds and of `W_p` for the
  non-flat `mut` parameters `p` has key `>= ε_A` (so exactly `ε_A`); and
  `ε_A = e_A` if one of those parameters is `into`.
- **(K3)** for a flat `into` parameter `p` whose struct has a reference field,
  `key(α_p) >= e_A` (a leaf takes no reference: nothing to promise).

The first version of this section asked for the band always; the model's
oracle showed the call rule does not establish it when every `mut` parameter
is flat (nothing can then be stored deeper, and the pairs are enough), and,
after clean locals (3.7), not when there is no keep argument either: with no
keep argument the worlds of two parameters cannot be joined, so (B1) is
per world and (B2) is only for the worlds a keep can connect.
For `main`, there are no parameters and Contract holds trivially.

### 8.4 What the analysis says of a value

A value `ν` satisfies `(r, S)` in `A` iff `ν` is nil, or `ν ∈ Alloc(A)`
and `key(ν) <= κ_A(r)`, or `ν ∈ W_q` for a `q` in `S`. A place `P =
(λ, SP)` is satisfied by memory `m` iff `m ∈ Alloc(A)` and (λ known:
`key(m) >= κ_A(λ)`), or `m ∈ W_p` for a `p` in `SP`. These are claims
about the objects themselves; by I1 they extend to what is reachable.

**Lemma U'.** If `ν ∈ Alloc(A)` then every ref-holding object of
`Reach(ν)` has key `>= e_A`.
*Proof.* Objects of `Alloc(A)` have keys `>= e_A`. The references an
`Alloc(A)` object holds are put there by (a) `new`, (b) a direct store,
(c) a callee's store, (d) a store of `A` through an alias of a parameter
(`z := p.g; z.g = q`, where `z` is in fact in `Alloc(A)`: this is why U'
is not "everything reachable is in `Alloc`"). For (a) and (b) `judge`'s
numeric branch has `S = ∅`, so the value is in `Alloc(A)`. For (c), the
callee's value is made in the entry arena (`Alloc(A)`) or is kept, and
the call rule's numeric branch demands `S = ∅` for a place with `SP = ∅`.
For (d), the pass-up branch lets a keep `q` be stored; the object stored
into is in `Alloc(A)` only if an earlier store put it into a parameter's
world, and storing an `Alloc(A)` object with a reference field into a
world needs an `into` non-flat parameter (the place must have a field of
that object's type), so (B1) and (B2) apply with `ε_A = e_A` and the ref-holding objects of
`W_q` have key `ε_A = e_A`. ∎

### 8.5 The lemmas

**Lemma E (expressions).** If `A`'s locals satisfy the facts the checker
recorded for them and Contract(A) holds, then each expression evaluates to
a value satisfying `hi(e)`, and `lo(e)` bounds its object's key from below
where known.
*Proof.* By cases on `e`; most are one line.
`new`: allocated in the arena of the current block, key `κ(2k)`, in
`Alloc(A)`; its fields satisfy `judge` at initialisation (so I1 holds at
birth, by Lemma J). `&x`: the slot object of x's block, key `κ(2b+1)`.
`e.f`: a load. If the base is in `Alloc(A)`, I1 gives the key `<=` its
key, and I2 that it is not a slot, so `<= down(r)`; the target is in
`Alloc(A)`, or in a world `W_q` of the parameter the base was reached
from, since reachable from it (an `Alloc(A)` object may hold a world's
reference: U', case (d)). `lift`: see 8.6.
Call: the callee returns an object of its own `Alloc` with `r <= 0`
(`return`'s condition, so key `e_callee`, the arena current here, `κ(2k)`),
or one reachable from an argument: by I1 its key is `<=` that argument's,
and it is in that argument's world; the result's `hi` is the join over all
reference arguments, which covers both. ∎

For a var (3.18) the value of `x` is the one the initialiser or the last assignment gave it, some `ei`. By the
induction `ei` evaluated to a value satisfying `hi(ei) = (ri, Si)`; satisfaction of `(r, S)` is monotone in both
(`κ_A` grows with `r`, and `W_q` is among the worlds of a larger `S`), so the value satisfies `F(x)`, the join.
`F(x)` is computed over every assignment of the function, so this holds whichever ran last. `r <= 2k` gives it a
home that outlives x's block. ∎

**Lemma J (a store preserves I1 and the contract).** If `judge(v, λ, SP)`
accepts a store of a value `v` satisfying `(r, S)` into memory `m`
satisfying `(λ, SP)`, then afterwards I1 holds for `m`'s new reference and
Contract(A) still holds.
*Proof.* Nil is trivial. The cases:

*Numeric* (`SP = ∅`, `S = ∅`, even `r <= max(λ, 0)`). `m ∈ Alloc(A)` and
`v ∈ Alloc(A)`. `key(v) <= κ(r) <= κ(max(λ, 0)) <= key(m)`: if λ is
known by the satisfaction of the place, else because `m ∈ Alloc(A)`
has key `>= e_A = κ(0)`. `r` even means `v` has an arena home, so I1
including "no slot" holds. Contract: `v` joins `Reach` of whatever
reaches `m`; its ref-holding objects are `>= e_A` by U'. If a world of a
non-flat `mut` parameter or a keep gains `v`, by (B2) it needs key
`>= ε_A`: it is `>= e_A >= ε_A` ✓; and `<= ε_A` if it is a keep's reach:
it is then reachable only if it was stored into an object of that keep's
world, and `key(v) <= key(that object) <= ε_A` by I1 and (B2) ✓.

*Pass up* (`SP ≠ ∅`, `r <= 0`, each `p` in `SP` is `mut`; `into` if
`r = 0`; each `q` in `S` is keep). `m ∈ W_p`, `p` in `SP`.
- `r = 0`, `v ∈ Alloc(A)`, `key(v) <= e_A`; `p` is `into`: if `p` is
  non-flat, `m` ref-holding means `key(m) >= e_A` by (B1) ✓;
  if `p` is flat, the only ref-holding object of `W_p` is `α_p`, with key
  `>= e_A` by (K3); and a non-ref-holding `m` takes no references.
- `S ≠ ∅`: `v ∈ W_q`, `q` keep: `key(v) <= ε_A` by (B2). If `p` is
  non-flat, `key(m) >= ε_A` by (B2) ✓. If `p` is flat, `m = α_p` (a store
  into a leaf is an int) and its field holds a leaf. If `p` is `into`,
  `key(α_p) >= e_A >= ε_A` by (K3) ✓; if mut-only, by (P): the caller
  proved `key(Reach(α_q)) <= key(α_p)` with the keep line of 3.5 and the flat
  place `(lo(a_p), S_p)`.
Contract is kept: new members of a world are `v`'s, and they are already
in the band (`v` was a keep's or `Alloc(A)` at `e_A`). ∎

**Lemma C (the call rule establishes the callee's contract).** If the
call rule accepts `g(a_1..a_n)` in `A` at nesting `k`, then Contract holds
for the new activation `A'` of `g` at entry, with `e_{A'} = κ_A(2k)`.
*Proof.* Take the three groups of lines.
(K0): the `keep` line makes each keep `r_j` even or `-1`, so an arena home, in
every call.
(P): the keep line against a flat place `(lo(a_i), S_i)`: numeric gives
`key(α_j) <= κ(r_j) <= κ(lo(a_i)) <= key(α_i)` and I1 gives it for `Reach`;
pass-up gives it by (P) or (B2) of `A`.
(B1): the into line for a non-flat place `i`. (a) `a_i` a clean local `x` (3.7):
`Pi = (lo(x), ∅)`; the numeric branch gives `2k <= 2j`, so `k = j`, and by Lemma K every
object of `Reach(x)` has the key `κ(2j) = e_{A'}` ✓. (b) otherwise `Pi = (?, S_i)`. If
`S_i = ∅`: numeric gives `2k <= 0`, `k = 0`, `e_{A'} = e_A`; `α_i ∈ Alloc(A)` and by U' its
ref-holding reach is `>= e_A` ✓. If `S_i ≠ ∅`: pass-up in `A`: every `p` in `S_i` is `into`
(`r = 2k <= 0`, `k = 0`, so `e_{A'} = e_A`), and the argument lies in the world of such a `p`:
by (B1) of `A` ✓.
(B2): the keep lines against a non-flat `mut` place `i`, when the callee has a keep
argument. (a) `a_i` clean `x`: `x` is not older, so every keep argument `a_j` has
`older_of(a_j) = 0`: nil or a literal of such literals made at nesting `k`, rank `2k`, all its
reach at `2k` (a literal's parts are literals); numeric: `2k <= 2j`, so `k = j`, and
`ε_{A'} = e_{A'}` works for every world made at `e_{A'}`. (b) `Pi = (?, S_i)`, `S_i = ∅`: the
numeric branch gives `S_j = ∅` and `r_j <= 0`, so `α_j ∈ Alloc(A)` with key `<= e_A`; by U'
its ref-holding reach has key `>= e_A`: exactly `e_A`, so `ε_{A'} = e_A`, and `α_i ∈ Alloc(A)`
is `>= e_A` ✓. If `S_i ≠ ∅`: pass-up in `A`: the arguments lie in worlds of `A`'s band
(non-flat, as an object of a flat world with a non-flat struct type would be `α_p` itself),
and `ε_{A'} = ε_A`. Mixing (a) and (b) in one call: a keep literal at `2k` against an
older place is refused by `judge` unless `k = 0`, where all coincide.
(K3): the into line for a flat place `i`, `(lo(a_i), S_i)`: numeric gives
`κ(2k) <= max(lo(a_i), 0)`: `key(α_i) >= e_{A'}` ✓; pass-up gives it by
(K3) or (B1) of `A`. ∎

### 8.6 The theorem

**No object holds a slot's address (I2 for memory).** A reference enters an object by `new` or by a store.
In both the value has an even rank or `-1` (`judge`), and each parameter among its sources is `keep` (`judge`'s
pass-up branch; `new`, 3.10; the numeric branch has none). A `keep` parameter holds no slot's address: the call
rule's `keep` line gives it an even rank whose sources are `keep` in the caller, and so on up to `main`, which
has no parameters. An even-ranked value without parameter sources is not a slot: `&y` is odd, a call's result
is odd if any argument is (`join`), a load from a slot or an object yields what memory holds, and `lift` refuses
an odd rank. A stack struct's fields take no parameter's data. ∎

**Pool exit.** Let block B end. By I3, no local survives. By I1 and I2,
an object outside holds a reference to one inside only if its key is no
smaller than the inner one's: but every key of B's arena and slots is the
largest of the running program (its `pos(B)` is the top of the stack when
it ends, apart from callee activations, which are already gone). Objects
outside have a smaller `pos`, and strictly so, so no such reference
exists. Dead objects are never reached again.

**Return.** The result has `r <= 0`: key `<= e_{A'}`, outliving the
activation; slots of the body, which die, are not (`r` odd is refused),
and I3 holds for the caller's local. Objects made in `A'`'s pools never
escape: a pool's value stored with `r >= 2` is refused by `judge`.

**`lift(e)`, k >= 1.** `e` has `r` even or `-1`. The reachable objects
with the key of the current arena `κ(2k)` are copied into the arena of
the pool around it; all others have key `<= κ(2k-2)` (I1, I2: no slot) or
are in a world (`S`), and are shared. The copy is of keys `κ(2k-2)`, and
references among copies and to shared ones go to keys `<= κ(2k-2)`, so I1
holds for the copy; hi `min(r, 2k-2)` ✓.

**Proof of the theorem.** By induction on the length of the execution,
the invariants I1, I2, I3 and Contract(A') for every running `A'` hold.
Steps: `let` (Lemma E, I3), a store (Lemma J), a pool and its exit (above;
Lemma J for what is stored in it), a call (Lemma C, and the callee's body
was accepted under its marks, so Lemma J applies there under Contract),
`return` (above), `lift` (above), an assignment to a var (Lemma E; I2 as `r` is even; I3 and the contracts
concern memory and arguments, which it does not change). `loop` and `if` take a path through statements already
checked, under facts that hold on every path; their names and slots end with the body, and no object holds a
slot's address (I2), so the ending dangles nothing. A step is stuck only if it follows a
reference to a dead object; I1-I3 say there is none. ∎

**Strings (3.19).** A string is an object of a leaf struct, so every case above covers it; four points differ.
(1) A literal is a static object: it satisfies (-1, ∅), its key is below every key, and it is never dead, so I1
holds of any reference to it. Like nil it needs nothing of a contract: a `keep` argument that is one has an
arena-like home (K0) and a reach below every bound (P, B2); it holds no reference, so it is in no
"ref-holding" bound. U concerns memory a store lands in, which a string is not. (2) `fresh()` is `new` for a
struct with no fields. (3) `lift(s)`, k >= 1: a new object in the arena under the current pool, of key
`κ(2k-2)`, which no parameter's world holds: (2k-2, ∅) ✓, and no contract changes. (4) `return s` at k >= 1: the
object returned is a copy of key `e_{A'}`, so `r <= 0` holds of the result, though not of `s`; `A'`'s pools may
then end. The caller's `hi` (the join with the arguments) covers it. ∎

**Owners (3.20).** The proof of 3.20 is a case of the above: a store into an owner makes an object of a leaf struct
homed with the owner (so I1 and I2 hold of it, Lemma J), changes no contract (it holds no reference), and the
frees it adds are of objects only the owner or a name of a running block refers to (I4; pool exit, I3). The model
tests I4's consequence directly, a freed copy followed or left in a live owner or name being a fault.

### 8.7 The soft spots

What a reviewer should read twice (the executable model tests each; 8.8):

1. **Lemma C, the mixed case.** A call with some places numeric and others
   pass-up picks `ε_{A'}` from several bounds. The argument that they
   coincide is a sketch. The model checks Contract(A) on the real heap at
   every call entry; no failure in the runs of 8.8.
2. **U', case (d).** An `Alloc(A)` object can hold a world's reference
   after a pass-up store through an alias (`z := p.g; z.g = q`). U' as
   stated survives only because such stores need an `into` non-flat
   parameter, hence (B1) and (B2) with `ε_A = e_A`. Case `c15` is that program,
   accepted and run clean under the abstraction oracle.
3. **Flatness is by type**, not by what a value holds: sound here because
   a store into a leaf field is an int, but a core with subtyping or
   generics would need it re-proved.
4. **Function values** (3.9, Lemma F) rest on the model finding no contract failure when a
   function is given as a wider type; the subset order of marks is the whole argument.
5. **Termination and recursion** are not assumed: the theorem is about
   every finite prefix of an execution. The checker accepts recursive calls, and the made
   functions of 3.8 are a least fixpoint (case c19); the enumerator generates none, so the model
   has tested recursion only there.
6. **The proof is a sketch for the cases marked "by cases".** A
   counterexample from the model overrides this section.

### 8.8 How the proof is tested, and what that found

`tests/core/core.py` runs the lemmas, not only the theorem. Its interpreter
has two **oracles** next to the fault check: (a) at every call, Contract(A)
(8.3) is evaluated on the real heap; (b) every `let` value must satisfy the
`(r, S, lo)` the checker recorded for it (Lemma E). A failure names the
lemma, instead of showing up later as a dangling pointer. The input is
(i) `tests/core/cases`, (ii) random programs (`fuzz`), (iii) a bounded
exhaustive search (`enum`: every body of up to two statements for every
signature of arity 1, and for the type pairs chosen with `--pairs` of arity 2,
then every scenario main that calls one of them: declarations, then a call or a
store, at the top or inside a pool), with **branch coverage** of the checker and
a **kill table** (every rule switched off in turn: which are caught by the
search alone, which need a hand-written case).

Found by this, in order (each is a test now):
- the generators built `into` without the `mut` it implies, so no random program
  had exercised pass-up through `into` (`passup-r0` was never reached);
- Contract's (K0) and the band were stated for every callee: false when
  nothing can be stored (a `keep` argument may be `&y`), and when every `mut`
  parameter is flat; (K3) is for a struct with a reference field. The proof
  had claimed more than the call rule gives; 8.3 now says what it gives;
- E1 (clean locals, rule 23's exception, 3.7): with it the exhaustive search at once showed
  32 contract failures, none a fault: (B) was too strong again (two worlds that no
  `keep` argument can join need no common band). It is now (B1) per `into` world and
  (B2) for the worlds a keep connects. The rule itself is exercised by `call:clean`;
  the three facts it rests on are cases c16 (a call stores another argument through
  the local), c17 (an older value stored in it) and the clean-local oracle of the
  interpreter, and `clean`, `clean-keep`, `clean-store` are killed by the search alone.
- E2 (made functions, 3.8): the clean rule gains call-bound locals, `lo(y)` for a made call,
  and `made(g)` as a fixpoint. The search kills `made` (a call result taken as made) only with its
  producer-then-consumer phase (a main that binds a call's result and gives it to another function):
  the first runs showed identical counts to the baseline, because no scenario bound a call. One of the
  gxc conditions was not observable in the core and is marked `REDUNDANT`: `src_bits == 0` (with
  no reference argument it holds trivially; for `lo` it is not needed). The other, "a made call with
  reference arguments is older", could not be observed until constructors existed (E2b below).
  Comparing with gxc found an order dependence in gxc (deviation 8).
- E3 (function values, 3.9): the enumerator gains a phase that gives, binds and calls a library
  function through a value of its own, a wider and a narrower type (`hof_programs`). `conv`
  (no conversion check) and `valmarks` (a call through a value checked as unmarked) are killed
  by the search alone; `no-known` (precision only) survives it and is shown by case c24, which
  is accepted and is refused under it. Nothing in the runs broke Lemma F.
- E2b (constructors, 3.10): a `new` literal carries its fields' sources. `made-args` becomes
  observable and is killed by the search alone (clean-local oracle); `new-src` needs a body of
  three statements (a literal from a parameter, a load, a store through it: case c26); the standing bound is
  two, and `--b1 3 --per-sig 1` did not kill it either (it keeps the richest body of each signature), so it is
  listed in `REDUNDANT` as shown by the case only. No fault in the standing run.
- Differential test against gxc (`tests/core/diff.py`, TESTING.md): core programs emitted as G and
  checked by gxc, 163 000 of the enumerator's (every eighth; lift and nil arguments skipped) and 40 000
  fuzz seeds. No program that gxc accepts and the model refuses did harm under `-P` or
  AddressSanitizer. It changed the core in three places, each a precision that
  the model refused and gxc had: a `mut` or `into` parameter of a leaf struct is no sink (3.5), a fresh
  literal argument is clean, and a call does not mark an argument older by storing it in itself (3.7). Each
  was then checked by the enumeration (no fault, 773 000 programs accepted instead of 605 000). It
  also found an imprecision of gxc: `f(&F{..})` was refused for an `into` parameter in a pool where
  `a := &F{..}; f(a)` was accepted (E2011). gxc was changed to treat such a literal argument as made here; that was a hole, in the core and
  in gxc, and both took it back (the last item below). (The same sample found `fn(keep mut) int` accepted with its marks dropped:
  now a parse error.)
- The kill table, run after E8 (31 mutations at the time): every one killed by the search alone at arity 1, except the
  three marked `REDUNDANT` (`made-src`, `new-src`, `no-known`) and `passup-keep`, `clean-keep` and `join`, which were
  run at arity 2 (`--pairs NN`). Those three results meant nothing (see the last item). Rerun on 2026-11-25 on a model
  without faults: `passup-keep` (1425 faults), `clean-keep` (226) and `call-fresh` (9262) are killed there; `join`
  is not (no fault): it is `CASE_ONLY`, shown by case c14. So are `new-keep`, `arg-keep` and, since a `keep`
  argument is checked on its own, `odd` (cases c54 to c56; no fault from the search at arity 1 or 2).
- E8, step 3 (views, 3.17): `view(c)`, the list's capacity and storage generation in the interpreter, the stale-view
  oracle, the checks of 3.17, the mutation `k-view` (1428 faults, killed by the search alone), a phase of 22 000 programs
  (a view, an action, a use of the view, in either order). Cases c48 to c52 and ports (c52 the K2 limit). The differential
  run on all of them: gxc agrees with the model on all 12 336 it accepts, and refuses 2538 by E2002 where the model does;
  of the 54 the model refuses and gxc accepts, all call a `mut` function that does not change the list (a body-based summary).
  Not covered: a view passed to a call, a loop over a view, a map (borrows, not K), rules 12 and 16.
- E8, step 2 (a loop over a collection, 3.16): the `for` statement, the checks of 3.16, the mutation `k-loop` (8894
  faults, killed by the search alone), a phase of 144 000 programs (a loop over a collection of the mains of the
  collection phase, one action in the body: a call of a library function, an append or a store), none a `FAULT`.
  Cases c44 to c47 and ports (c47 the K2 limit). It found at once that a store into a map in a loop over it is a change
  (the core had taken it for an element; gxc refuses it, E2009: now the same). The differential run on 48 000 loop
  programs: gxc refuses 5223 by E2009 where the model does and accepts every other one; the programs the model accepts
  and gxc refuses are all E2004 (deviation 13, the loop's element is a name bound in the pool).
- E8, step 1 (K at a call, 3.15): paths with `let` aliases, the E2007 rule, the oracle with its `FAULT`/`K2` split, the
  mutation `k-args` (6594 faults, killed by the search alone), and a phase of 20 functions of two parameters with
  mains of two or three values some holding others: 310 000 programs, 3708 of them `K2`, none a `FAULT`. Cases c41 to
  c43 and ports (c43 is the K2 limit, accepted by gxc). The differential run on 35 700 emitted programs: gxc refuses
  4116 by E2007 where the model does, accepts none that the model accepts and refuses none; of the 731 the model
  refuses and gxc accepts, all go through an enum read by `match` (deviation 16).
- E7 (`parallel`, 3.14): `parallel g(a)`, a race oracle (a worker's store to an object the workers share is a
  fault), the mutation `par`, and a phase (a worker itself, behind a wrapper with its marks, with none, or
  through a taskgroup that spawns it: 56 000 programs). It found two gaps in the core at once, neither a J
  gap: a store of nil through a parameter without `mut` was accepted (`judge` returns for nil before it looks at
  marks), and a parameter without `mut` could be given to a `mut` one; both are G errors, both are now rules (3.4,
  3.5) with the mutations `readonly` and `passmut`. With them the base run has no fault, and `par`, `readonly` and
  `passmut` are killed by the search alone (9286, 7992 and 999 faults); `passup-mut` now also covers the store
  rule. Cases c37 to c40 and ports: with the escape errors off, ThreadSanitizer catches c37 and c39. The
  differential run on the worker programs: no program that gxc accepts and the model refuses raced.
- E6 (tasks, 3.13): `taskgroup` and `spawn`; the enumerator gains a phase (the group and the spawn at the top, the
  spawn in a pool inside the group, the group in a pool; 11 000 programs) and two mutations, both killed by it:
  `task13` (a task may be given a value made in a pool inside its group: 2524 faults) and `task-into` (a task checked
  as a call made here: 650). Cases c33 to c36 and the G ports show them, with the harm in G: c34 is caught by
  AddressSanitizer, c35 by `-P`. The differential run on the task programs: 2245 accepted by both, no program
  that gxc accepts and the model refuses did harm; gxc was stricter in one class, which it no longer is (since fixed: tests/run/taskaddrpool.gx).
- E5 (enums, 3.12): no change to the calculus or the model; the emitter writes the core struct `M` as a G
  enum in the programs that do not store through it (about a fifth of the sample is skipped for storing),
  and the differential run found one class: gxc is stricter on a pointer read out of an enum, because the
  match's binding is a local of the pool and gxc takes a local as made where it is declared (a loaded value
  through a name, `z := q.n`, is no older than `z`: deviation 13); the same program with a struct is accepted.
- E4 (collections, 3.11): the enumerator gains a phase with a list or a map of pointers as the parameter and in
  the mains (`L_N`, `P_N`, `L_Leaf`; `add` and `c[1]` among the statements and expressions): 585 000
  programs more, no fault. There is no new rule to switch off: a collection is an object whose fields the existing
  rules already judge, so there is no new mutation, and the cases (c28 to c31) show the old ones at work on
  lists, with the harm in G (`c28` and `c29` are caught by `-P` with the escape errors off). About 3000 of the
  differential sample's programs are collections (G `list[?&N]`, `map[int]?&N`, `push`, `c[i]`): gxc agrees with
  the model on acceptance in every class already listed.
- Strings (3.19): cases c63 to c68 and ports, two mutations (`str-nocopy-return`, `str-nocopy-lift`), and an
  enumeration phase of one-parameter functions over a string and a struct holding one. The search runs 3.3 million
  programs, none a `FAULT` (6228 `K2`); with a copy switched off it faults (return: 3810 programs, `lift`: 4164). The
  differential run on 2054 sampled string programs: no program that gxc accepts and the model refuses did harm; two new
  classes where gxc is stricter, neither a hole (7, items 20 and 21): E2026 for a stored `lift(s)` of a string
  parameter (110 programs) and E2005 for a literal read through a local bound in a pool (8). The kill table at arity 1
  kills 33 of the 40 mutations, both string ones among them; the other seven are the expected `CASE_ONLY` and
  `REDUNDANT`. `passup-keep`, `clean-keep` and `call-fresh` are among the 33 (449, 2245 and 1152 faults): the
  two-parameter functions of E9's phase show them, so `KILL=1` no longer runs them at arity 2.
- Owners (3.20): cases c70 to c78 and ports, four mutations (`owner-nocopy-store`, `owner-nopin`, `owner-pin-nocopy`,
  `owner-nocopy-read`), a statement (`c.del(i)`) and a kind of local (a name for an entry), and an enumeration phase
  of two-parameter functions over a map of strings or a list of strings with a string (611 functions) and 1.35 million
  programs, none a `FAULT`. With the copy on a store off it faults in 108 041 programs, with a freed copy under a name
  in 58 688, with a name's use handing out the owner's copy in 2608 (a loop whose name is out of scope when the owner
  replaces the copy: case c75 is that program, and the search found it before the case did); the fourth mutation
  needs three statements (c73). The first run of the differential test showed the core stricter than gxc in 59 of 2245
  sampled programs, nearly all a `mut` or `into` parameter of an owner: the core had taken an owner for a place that can
  hold a pointer. It is a leaf now (3.5, `is_leaf`), 18 remain (item 11, a body that stores only strings), and one
  class not seen before, E2013, is item 12 for a list of strings. No program gxc accepts and the model refuses did
  harm. (A first version of `del` made a later `c.add` name a key already taken, so an append overwrote an entry
  without a fault to show it; the interpreter now picks a free key.)
- E9 (reassigned locals, loops and branches, 3.18): `var`, assignment, `loop` and `if`, the four `var-*` mutations,
  each killed by the search alone, a phase of two-parameter functions with a var in a loop and mains around a var in a
  pool (68 000 programs), cases c57 to c62 and ports. The differential run on all of that phase: no program that gxc
  accepts and the model refuses did harm; four new classes, each a precision on one side (7, items 17 and 18). The
  same extension fixed the model for a `return` inside a pool (case c62). Its random programs found the next item,
  and fixing that led the differential test to a hole in gxc (a `match` expression loses what its value comes from,
  fixed in 0.36.0, REVIEW-ASK hole 8).
- **a hole in the calculus** (2026-11-25, by a random program of the extension to reassigned locals): a literal
  could hold a parameter that was not `keep` (E2b), and nothing was asked of a `keep` argument where nothing can be
  stored. A caller gave `&y`, got back an object holding it (the result's rank odd), loaded the field, which rounds
  the rank down, and stored the slot's address as an arena's. The proof's I2 was false for memory: it said a world
  holds no slot address, which nothing showed. gxc refused it throughout (E2026, E2010), and the differential test had
  recorded those two as "gxc is stricter". The rules are gxc's now (3.5, 3.10; cases c54, c55; mutations
  `new-keep`, `arg-keep`), and the I2 argument is written out (8.6).
- **a hole in the calculus, and in gxc** (2026-11-25, REVIEW-ASK hole 6): the fresh literal argument above. A
  call may store an older `keep` argument in the literal, load it back and store what it makes through it (case
  c53). The search had it all along: the unmodified model at `--arity 2 --pairs NN` faulted (9262 programs), but that
  size was only ever run with a rule switched off, where any fault counted as success. The lemma's proof covered
  a literal given for `keep` and not for the place stored through. The exception is removed from the core and
  gxc; `make check-core-pairs` runs the unmodified model at arity 2 every night, and the kill table does not
  start if the unmodified model faults.
- **a hole in the calculus**: the result of a call took the plain maximum of
  its arguments' ranks, which hides that it may be the address of a slot; in
  a pool `lift(id(&y))` was accepted and stored in an older object (case
  `c14_join`). `join` makes the rank odd if either is.

Related work: Tofte and Talpin (1997) prove the region calculus sound by
a similar invariant over a stack of regions; G drops region variables
(the homes are implicit in where an expression sits) and instead puts the
contract in the marks of a signature. Cyclone (Grossman et al., 2002) has
region variables on pointer types and a soundness proof in the technical
report; G's `lift` copies, where Cyclone's regions outlive by
declaration.
