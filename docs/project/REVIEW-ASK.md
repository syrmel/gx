# G: request for an adversarial review

**What I ask:** break G's memory-safety claim. Write a G program that `gxc`
accepts and that, run, touches freed or out-of-bounds memory, or show that
one of the checker's rules is unsound. My tests share my blind spots, so I
want someone who wrote neither the checker nor the tests.

Not asked for: style, performance, language design, or anything in C code
(`C { }` blocks, `fn C.`, the conversions `gxc -u` lists), which is outside
the claim.

## 1. The claim

A program gxc accepts, apart from the C code above, never:

1. reads or writes an arena's memory (a `pool { }`'s, a task's) after the
   arena is freed;
2. reads or writes a local's stack slot after its function returned, or a
   list's elements after `push` moved them;
3. has two `parallel` workers write the same memory, or one write what
   another reads;
4. reads out of bounds, follows a stale or foreign slab handle, or reads a
   map entry freed while it is borrowed.

Also, newer and less tested: nothing is written through what isn't `mut`
(SPEC 9.9, 9.10), deeply; and a view of a `list[T]` is never left on storage
a push moved (SPEC 9.3).

A panic (index, stale handle, out of memory, stack overflow) is a clean
ending, not a failure of the claim.

## 2. What counts as a finding

In order of value:

1. an accepted program that AddressSanitizer, UBSan or `GX_POOL_DEBUG=1`
   reports at run time;
2. an accepted program that writes through a read-only view;
3. a rule in INVARIANTS section 3 that doesn't establish its invariant, even
   with no program to show it;
4. something INVARIANTS or SPEC says that the code doesn't do;
5. a crash or hang of gxc.

A rule that rejects a safe program is not a finding, though notes are
welcome.

## 3. Where I expect the bugs

Don't stop at these: the most useful finding is one I didn't guess.

1. **Which types can hold arena pointers.** The escape rules only look at
   values of those types, and several functions decide it (src/tclass.c,
   `is_sptr` in src/check.c, `refs_of` in src/types.c). Combine type
   constructors: `?&E`, `list[&T]`, `map[K]&T`, `chan[&T]`, function and
   interface values holding pointers, each behind `?` and `!`, and as type
   arguments of generics.
2. **A store the checker doesn't see as one:** `op=`, multiple targets,
   `defer`, `match` and `if` arms that leave, `select`, channels, bound
   functions, interface values, generic instances.
3. **Summaries of calls** (rules 6 to 9): recursion, generics, interface
   dispatch, function and method values.
4. **Age "unknown" read as "old enough":** C results, values read back
   through `&void`, library functions written in C.
5. **Borrows, element addresses and tasks:** delete or grow a container
   while something still reads it, through an alias, a function value or
   another task.

## 4. Where to start

| What | Where |
|---|---|
| The language | [SPEC.md](../SPEC.md): escape rules 9.2, read-only 9.3, 9.9 and 9.10, tasks 12 |
| The rules and why they should be enough | [INVARIANTS.md](INVARIANTS.md), section 6 first |
| The escape analysis | src/escape.c, src/esc_*.c (esc_int.h says which holds what) |
| How it is tested, and what isn't | [TESTING.md](TESTING.md), "Not covered yet" |

With Linux, a C11 compiler and clang for the sanitizers:

    make                              # ./gxc
    ./gxc -P prog.gx > prog.c         # -P: a store into a dying pool panics
    clang -fsanitize=address,undefined -g -o prog prog.c -lpthread
    GX_POOL_DEBUG=1 ./prog            # freed pools kept and poisoned
    make fuzz N=10000 FROM=1          # the escape fuzzer
    make mutate                       # each rule switched off: do the tests notice?

## 5. How to report

One issue per finding: the program, the command, what happened, what you
expected, and the commit of `main` you used. I turn each into a test, fix it,
and add it to section 6 under your name unless you'd rather not. A list of
where you looked and found nothing is useful too.

## 6. Holes found so far

Eleven, all fixed, none found by outside review.

| # | Date | What was accepted | Found by |
|---|---|---|---|
| 1 | 11-01 | a comparator bound for `sort` storing pool data outside the pool | reading the lines no test ran |
| 2 | 11-03 | a write through a read-only view, by an interface or function-value call (not a memory error) | a fuzzer for read-only rules |
| 3 | 11-07 | a pointer to an enum value taken for no memory at all | an ordinary program |
| 4 | 11-10 | a `keep mut` argument stored into younger memory | nightly fuzzer |
| 5 | 11-10 | a callee storing through what its argument holds | by hand |
| 6 | 11-25 | a literal argument taken as made in the pool | search in the formal model |
| 7 | 11-25 | a `!T` result taken to hold nothing | writing a test |
| 8 | 11-25 | a `match` expression taken to hold nothing | differential test against the model |
| 9 | 11-25 | a pointer to no struct, not counted as a reference to a local | a metamorphic test |
| 10 | 11-27 | a store into a local, forgotten by an earlier alias | probing a known disagreement |
| 11 | 11-27 | a store through a value written in place, as in `W{s: h}` | a study of false refusals |

Hole 8 leaves a gap: the exclusivity, loop and list-view rules don't follow a
list or variable named through an `if`, `or`, `match`, call result or literal,
so such a program is accepted and reads stale or overwritten elements. No
probe turned this into a memory error (tests/run/hiddenname.gx): try.

Dates are 2026. Each memory hole was a path the checker missed (an implicit
call, a type, a second level of memory) more than a wrong rule, and each came
from looking at the checker in a new way.
