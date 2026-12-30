# G: why the memory rules are enough

G has no garbage collector and no `free`. This document says what "memory
safe" means for G, which mechanism guarantees each part of it, and, for
each escape rule of the checker, the invariant it keeps, why that is
enough, where it is stricter than needed, and which tests show that
removing it does harm. It is the argument that SPEC 9.2 states as rules
and TESTING section 3 tests; it is not yet reviewed by anyone who didn't
write the checker (the request for a review is REVIEW-ASK.md).

`tests/invariants.sh` (in `make test`) keeps it honest: every escape
error in src/escape.c and src/esc_*.c has a section here and every section an error, and
each section's test list is exactly the `tests/check` programs whose
errors change when that rule is switched off (`GXC_MUTATE=n`); and every
error code of the escape pass is a row of section 8, classified as a case
of one judgment.

## 1. What is promised

A program gxc accepts, without `C { }` blocks, `fn C.` declarations and
the conversions `gxc -u` lists (SPEC 11), never:

1. reads or writes memory of an arena (a pool's, a task's) after the
   arena is freed;
2. reads or writes a local variable's stack slot after its function
   returned, or a list's element storage after `push` moved it;
3. has two `parallel` workers write the same memory, or one write what
   another reads (tasks on one thread run one at a time and never move
   between threads);
4. reads out of bounds, follows a stale or foreign slab handle, or reads
   a map entry freed while it is borrowed.

Not promised: what C does; arithmetic beyond its rules (SPEC 5.2:
checked, or wrapping where written); running out of memory or stack (both are clean panics). A panic
ends the program (SPEC 7) and is not a safety failure.

## 2. The model

- **Arenas.** Everything G allocates goes to the current arena: the
  program's (freed at exit), a task's (freed when it ends) or the
  innermost `pool`'s (freed when the block is left by any path). Arenas
  nest; a pool's lifetime is contained in the one around it.
- **Depths.** The escape analysis (src/escape.c) gives every value the
  depth of the arena its data may live in: -1 static or unknown-old, 0 the
  arena the function was entered with, k the k-th pool around the point.
  Every place gets the depth of the arena it lives in. **The invariant:
  memory at depth d only ever holds values of depth <= d.** A store of v
  into p is accepted only if `vdepth(v) <= storage_depth(p)`. Because of
  the invariant, a value read out of memory is no deeper than that
  memory, so the depth of a read is known without tracking each cell.
- **Signatures and summaries.** Calls are checked against the callee's
  signature, not by inlining: its marks (SPEC 9.10) say which parameters
  it writes through (`mut`), stores data it makes through (`into`) and
  keeps (`keep`), and its result's type says what the result may come
  from. Each function's body is checked against its own marks. Summaries
  (per function and parameter: whether it may store through it, what,
  whether it writes through it) are still computed to a fixpoint over all
  functions, for what the marks don't say: C functions, `parallel`'s
  writes, and the notes; then a second walk reports errors. A call through a function
  value takes the union of every function of that type used as a value or
  bound (`fsum_type`): whichever is called, the summary covers it. Except
  through an immutable local made from one function (`f := g`) or one
  type's conversion (`w := I(&x)`): it holds that value at every call, so
  that function's summary alone covers it (`known_callee`).
- **Owners.** Maps, slabs, cells and channels copy the strings and slices
  stored into them into memory they own (one block per entry), so storing
  a pool value into an outer map is safe without `lift()`; what they own
  is freed when overwritten, deleted, received or when the owner's arena
  is freed. Pointers stored in them are not copied, and count as stores.
  The core models a map of strings (CORE.md 3.20).
- **Borrows.** Reading a map or slab entry in place (`for k, v in m`,
  `x := m[k]`) registers a borrow; an entry deleted or overwritten while
  borrowed is only marked, and freed when the last borrow lets go.
- **Local addresses.** `&x` points at the stack; such a pointer may live
  only in locals and call arguments, never in memory or a result.
- **Element addresses.** `&a[i]` may only be an argument for a parameter
  the callee neither keeps nor returns, of a slice nothing in the call can
  replace or a list nothing in the call can grow.
- **Results.** `y := f(...)`, y never reassigned and its address never
  taken, is memory made where y is when every return of f gives memory
  that call made itself (`&T{...}`, a literal, a local holding one, a call
  of such a function; `sym->rmade`, computed with the summaries) and no
  parameter's type could be the result's (`src_bits`). Any other result
  is of unknown age (C's memory through a conversion, a parameter's).
- **Lists.** A `list[T]` is a pointer to a slice header in the arena it
  was made in; growth stays in that arena. A view of a list is a borrow
  (src/borrow.c): while it is used the list doesn't change length, and it
  isn't stored (SPEC 9.3).

## 3. The escape rules

Each rule is one error site in src/escape.c or src/esc_*.c, `ecerr(n, ...)`. "Tests" are
the `tests/check/*_fail.gx` programs (without `_fail.gx`) that reach it.
"At run time" is what catches the harm when the rule is switched off
(`make mutate`): `-P` (provenance checks), AddressSanitizer, or
ThreadSanitizer.

Each rule falls under one of the four sentences (CONCEPTS section 4: 1
every value has a home, 2 nothing points at a home that dies sooner, 3
borrows don't outlive the call or scope that made them, 4 while you
change something, nothing else touches it), and its error names it:

| Rule | Sentence | | Rule | Sentence |
|---|---|---|---|---|
| 1 | 1-2: a bound value's home is the pool | | 12 | 3, and `keep` |
| 2 | 1-2 | | 13 | 2, the taskgroup as a pool |
| 3 | 1-2: `lift()` copies to an older home | | 14 | 3 |
| 4 | 1-2: `lift()` copies one home out | | 16 | 4 (what pointers reach) |
| 5 | 3 | | 17 | 1-2 |
| 6 | 2: `into` in the signature | | 18 | 1-2 |
| 7 | 2: `keep` in the signature | | 19 | 3 |
| 8 | 2: `keep`, as 7 | | 20 | 1-2 |
| 9 | 2: `keep`, as 7 | | 21 | 3 |
| 10 | 4: a worker's bound value isn't `mut` | | 23 | 2: `into` and `keep`, through what the argument holds |
| 11 | 2: `keep` on the function type | |  |  |

(Rules 22 and 15 were retired, 2026-11-10; numbers are not reused.)

### Rule 1: a function value bound to pool memory, stored outside

- **Invariant**: a function value is a struct holding its context: the
  depth invariant applies to it as to a pointer.
- **Why enough**: `bind(f, p)` gives the value p's depth; every store of
  a value goes through the same `vdepth <= storage_depth` test, so a value
  bound to pool memory can't reach a place older than the pool.
- **Conservative**: a value bound to a pool pointer is treated as the
  pool's even when the function never uses its context.
- **Tests**: `bindesc`, `runbind`
- **At run time**: `-P` (the stored value's context points into a freed pool).

An interface value (SPEC 8.2) is the pointer it holds, with its type's
table: the conversion `&T` to `I` passes the pointer's depth and its
local-address mark through (a value of I is a region value, as a pointer
is), so rules 2, 5 and 21 apply to it unchanged; a call through it is a
call through a bound function value of the method's type (rule 8: every
method that became an interface is bound, and the call is checked against
all bound functions of that type). A small value held inside (SPEC 8.2)
is a copy made only of numbers and bools: it refers to no arena and no
local, so it is as safe as an int wherever it goes; its methods take the
value, so what they store through their receiver is nothing.

### Rule 2: a pointer into a pool, stored outside it

- **Invariant**: memory at depth d holds no pointer to memory deeper than d.
- **Why enough**: `&S{...}`, for a struct or an enum S, allocates in the
  current arena, so its depth is the pool's; a pointer's depth only grows through reads (a read is no
  deeper than the memory read), and every store is checked.
- **Conservative**: a pointer that will be overwritten before the pool
  ends is still rejected.
- **Tests**: `cellptr`, `enumptr_pool`, `enumptr_push`, `ifaceesc`, `list_pool`, `mapptrpool`, `mutparam_ret`, `poolptr`, `runpoolptr`, `slab_escape`
- **At run time**: `-P`, AddressSanitizer.

### Rule 3: a value made in a pool, stored outside it without lift()

- **Invariant**: as rule 2, for strings, slices and structs holding them.
- **Why enough**: everything that allocates (calls, concatenation,
  interpolation, conversions, literals, map reads that copy) gives its
  result the current depth; `lift(x)` is the only way out of a pool and
  copies one level up. A failed task's error is copied into the arena
  current where its taskgroup opened, so `or e { }` after the group sees
  it at that depth, as a call's error. A call that returns `!T` is
  classified as its T by every question about its type (does it point into
  an arena, hold a reference, hold a pointer: `res_value`), so a result
  taken with `?` or `or` is the call's data like any other.
- **Conservative**: a call's result counts as made in the pool even when
  the callee returns its argument's (older) data.
- **Tests**: `cptrpool`, `derefpool`, `error_pool`, `escassign`, `escfield`, `escpush`, `extendpool`, `keepmutaddr`, `mapborrow`, `matchsrc`, `multiesc`, `mutparam_pool`, `reach_listcopy`, `reach_listelem`, `reach_listfield`, `reach_ptrfield`, `reach_result`, `reach_sliceelem`, `runpoolstr`, `slab_escape`, `strcopy`, `taskfailesc`
- **At run time**: `-P`, AddressSanitizer.

### Rule 4: lift() only copies one pool out

- **Invariant**: `lift(x)` has the depth of the pool around the
  innermost one; a value from two pools in is still too deep.
- **Why enough**: the depth after `lift` is computed, not assumed; the
  store is then checked as any other.
- **Conservative**: none known.
- **Tests**: `esckeep2`, `runkeepone`
- **At run time**: `-P`.

### Rule 5: a local's address where it could outlive the local

- **Invariant**: a pointer to a local lives only in locals and arguments.
- **Why enough**: `&x` is marked local; the mark follows assignments
  between locals and through call results (a call's result is as local as
  the arguments it may return, from the `rets` summary); every other
  place a pointer can go (a field, an element, a literal, a push, a store
  through a pointer, a kept parameter) is checked.
- **Conservative**: a local address in a local that outlives the first
  local (local-to-local, by scope) is not distinguished: all locals of a
  function are treated alike (see section 5).
- **The marks**: a local's address given for a
  parameter is refused if the callee marks it `keep` (from the
  signature).
- **Tests**: `bindesc`, `fnkeeps`, `ifaceesc`, `keepmutaddr`, `keepsarg`, `litlocal`, `litptr`, `mapptrkey`, `marks_keep`, `matchsrc`, `pushlocal`
- **At run time**: `-P` (a local's address stored anywhere but a local).

### Rule 6: a callee stores data it makes through a parameter given outer memory

- **Invariant**: inside a pool, outer memory is never given for a
  parameter the callee stores its own data through (that data is the
  pool's: the callee runs in the caller's current arena).
- **Why enough**: `sfresh` is computed per parameter through every call
  chain to a fixpoint; the call is the only way for the callee's data to
  reach the caller's memory.
- **Conservative**: a callee that makes data only in its own pools and
  stores lift()s still counts as storing fresh data unless the analysis
  sees the keep.
- **The marks**: a parameter data the function
  makes is stored through is marked `into`, checked in the function
  itself (sentence 2); the call reads `into` from the signature, or a
  function or interface value's type, instead of `sfresh`.
- **Tests**: `cptrpool`, `held_bind`, `held_iface`, `keepstore`, `litintoarg`, `litintoarg2`, `litkeep`, `marks_into_store`, `marks_join_esc`, `older_loop`, `older_result`, `reach_intobind`, `reach_intocell`, `reach_intoenum`, `reach_intofield`, `reach_intoloop`, `reach_intomap`, `reach_intoopt`, `reach_intoresult`, `spawn_store`, `storealias2`, `storeparam`
- **At run time**: `-P`.

### Rule 7: a callee stores a pointer argument through a parameter given outer memory

- **Invariant**: what a callee stores through parameter i (the data of
  parameters j, from `ssrc`) must outlive the memory given for i; for a
  pointer, its memory must be allocated outside the pool.
- **Why enough**: each argument j whose data flows to i is checked
  against the depth of argument i (`esc_arg`), with summaries through
  calls; calls through function values (and sort's implicit calls of its
  comparator, `less(xs[i], xs[j])`) take the union of what any function
  of that type stores, including into what a bound value is bound to.
- **Conservative**: a parameter stored through on one path counts on all.
- **The marks**: what the callee may store through a
  `mut` parameter is what it marks `keep`, from the signature:
  any keep argument through any parameter it stores through.
  A store into what copies it in (a map or slab entry, a channel,
  `extend`'s elements) keeps only the references in the value
  (`has_ref`: pointers, maps, channels, function and interface values):
  its strings and slices of plain data become the owner's own copy, so
  nothing the caller gave is held past the call. A literal's fields count
  where the literal is stored, not where it is written (0.22.0; before,
  every field of a literal counted as kept, and 44 of the tree's 188
  `keep` marks were for nothing). A store into a fresh local (a list the
  function made, a clone) keeps nothing either: its contents are followed
  where the local goes, and storing them anywhere lasting needs `into`. Held by tests/run/ownercopy.gx and
  tests/check/ownerptr_fail.gx, errors of the marks rather than of this
  rule's mutant (tests/marksmut.sh switches the marks off).
- **Tests**: `keepstore`, `mapkeyhelper`, `marks_keep`, `runlinkptr`
- **At run time**: `-P`, AddressSanitizer.

### Rule 8: a callee stores an argument made inside the pool through outer memory

- **Invariant**: as rule 7, for strings and slices made in this pool.
- **Why enough**: as rule 7.
- **Conservative**: as rule 7.
- **Tests**: `bindesc`, `carrier`, `escptr`, `genericpool`, `ifaceesc`, `keepmutaddr`, `keepstore`, `poolnested`, `reach_keeparg`, `maderesult`, `storealias`, `storealias2`
- **At run time**: `-P`.

### Rule 9: a callee stores an argument from a deeper pool through outer memory

- **Invariant**: as rule 7, for values one lift() can't bring out.
- **Why enough**: as rule 7, with the argument's own depth.
- **Conservative**: as rule 7.
- **Tests**: `keepstore`, `runkeepcall`
- **At run time**: `-P`.

### Rule 10: a parallel worker writes through what all workers share

- **Invariant**: in `parallel(n, work)`, workers only read what `work`
  is bound to; each writes only memory of its own (its arenas, its
  results).
- **Why enough**: a `writes` summary per function and parameter (any
  assignment, push, map or channel operation, sort, through calls, the
  tasks it spawns and function values) is computed to a fixpoint; workers start after the
  bound value is complete and the caller waits for all of them.
- **Conservative**: a write to a part only one worker uses (its index i)
  is still rejected; workers return results instead.
- **Tests**: `bindesc`, `cptrwrite`, `matchsrc`, `parallel`, `parallel_spawn`, `parallelelem`, `parmut`
- **At run time**: ThreadSanitizer.

### Rule 11: sort inside a pool with a comparator that stores its arguments

- **Invariant**: sort's implicit calls of the comparator must not store
  pool data where it outlives the pool.
- **Why enough**: inside a pool any storing comparator is rejected; in a
  function at depth 0 the stores are recorded in its summary (into the
  elements, and into what the comparator is bound to), so callers are
  checked by rules 6 to 9.
- **Conservative**: a comparator that stores only into pool memory is
  rejected inside a pool (do the sort in a helper, which is checked by
  summary).
- **Tests**: `runsortless`
- **At run time**: `-P`.

### Rule 12: an element's address for a parameter the callee keeps or returns

- **Invariant**: `&a[i]` never outlives the call it is passed to.
- **Why enough**: `keeps` and `rets` summaries say which pointer
  parameters a callee may store or return; only the others may get an
  element's address.
- **Conservative**: the arena keeps outgrown arrays until it is freed, so
  a kept element address points at stale but valid memory: the harm is
  lost writes, not a use after free.
- **The marks**: the callee keeps or returns what it
  marks `keep`; plain `keep` doesn't tell the two apart.
- **Tests**: `elemaddresc`, `elemret_pool`, `keepmutaddr`, `marks_keep`
- **At run time**: not visible (no memory error: stale data). Listed as
  safe in tests/mutate.sh.

### Rule 13: a task given a value made in a pool inside its taskgroup

- **Invariant**: what a task can reach outlives the taskgroup.
- **Why enough**: `spawn f(args)` is checked as `pool { f(args) }` placed
  where its taskgroup is; values from pools opened inside the taskgroup
  are deeper than that and rejected.
- **Conservative**: a pool that outlives the task in practice is still
  rejected.
- **Tests**: `chan_spawn`, `spawn_pool`
- **At run time**: `-P`, AddressSanitizer.

### Rule 14: a task given a pointer to a local

- **Invariant**: only `&x` of a variable declared outside the taskgroup
  reaches a task (the group waits for its tasks before the variable dies).
- **Why enough**: local addresses are tracked as in rule 5; the
  taskgroup's wait bounds the task's life.
- **Conservative**: a pointer to another local that outlives the group
  is rejected.
- **Tests**: `spawn_localptr`, `spawn_looplocal`
- **At run time**: not visible (the group waits, so the local outlives
  the task). Listed as safe in tests/mutate.sh.

### Rule 16: an element's address of a slice whose address is taken elsewhere

- **Invariant**: nothing the call does can grow the slice `&a[i]` points into.
- **Why enough**: a must be a `mut` local (or a field of one, not through
  a pointer or another slice) whose own address isn't taken (`&a`, a `&T`
  method): then only this function can push to it, and it doesn't during
  the call.
- **Conservative**: as rule 12: the arena keeps outgrown arrays, so the
  harm is lost writes, not a use after free.
- **The marks** (sentence 4): no two arguments
  of a call name overlapping parts of one variable where the callee may
  change one, and a loop over a map or slice read in place doesn't
  change it (followed through names for parts). This rule stays: what is
  reached through pointers can't be named.
- **Tests**: `elemaddresc`
- **At run time**: not visible (stale, valid memory). Listed as safe in
  tests/mutate.sh.

### Rule 17: a pointer into a pool converted to &void

- **Invariant**: C never holds a pointer into a pool (C could keep it).
- **Why enough**: every implicit conversion to `&void` of a pointer
  deeper than the current function's arena is rejected; `cptr()` and
  `cstr()` record which pool their pointer may come from (`cpool`).
- **Conservative**: a C function that doesn't keep the pointer is still
  refused it inside a pool.
- **Tests**: `runvoidpool`, `voidpool`
- **At run time**: AddressSanitizer.

### Rule 18: a map that outlives the pool gets a pointer key into the pool

- **Invariant**: maps copy strings and slices, not pointers; a pointer
  key must outlive the map.
- **Why enough**: `m[p] = v` with p a pointer is checked as a store of p
  into m's memory; in a function at depth 0 it is recorded in the summary
  (rule 7 checks callers).
- **Conservative**: a key deleted before the pool ends is still rejected.
- **Tests**: `mapptrkey`, `runmapkey`
- **At run time**: `-P`, AddressSanitizer.

### Rule 19: a pointer to a local assigned to a place or stored in a slab

- **Invariant**: as rule 5, for assignments and slab entries.
- **Why enough**: as rule 5. Two sites share the number: an assignment,
  and `s.add(v)` / `s[h] = v` of a value holding a local's address.
- **Conservative**: as rule 5.
- **The marks**: borrows are second-class (sentence 3):
  a closure or interface value made from a local's address, or from a
  parameter that isn't `keep`, is refused where it is stored;
  returned, it is as local as the argument its type says it may come
  from (a result is what you gave it). That holds
  for each branch of a returned `if` or `match` expression too (check.c
  `is_ret`: the branch's node is marked `retarm`): the branch is read
  where the value would be, and the caller sees the result read-only
  through the call as before; read anywhere else (`m := match ...`), a
  read-only map or slice is still refused.
- **Tests**: `assignlocal`, `maplocal`, `marks_borrow`, `marks_result_esc`, `matchsrc`, `slab_escape`, `storelocal`
- **At run time**: `-P`, AddressSanitizer.

### Rule 20: returning a pointer into a pool

- **Invariant**: a function's result is no deeper than the arena it was
  entered with.
- **Why enough**: `return` inside pools copies strings and slices out
  (SPEC 9.6); a pointer can't be copied (its identity matters), so one
  deeper than depth 0 is rejected. A `return` that is an arm of an `if`
  or `match` expression is walked as the statement it is.
- **Conservative**: none known.
- **Tests**: `leavepool`, `poolfor`, `poolret`, `resulthole`, `runpoolret`
- **At run time**: `-P`, AddressSanitizer.

### Rule 21: returning a pointer to a local

- **Invariant**: as rule 5, for results.
- **Why enough**: `rets` says which pointer parameters a result may come
  from; a local address, directly or through a call's result, is rejected.
- **Conservative**: as rule 5.
- **Tests**: `bindesc`, `ifaceesc`, `leavelocal`, `matchsrc`, `multiesc`, `retlocal`, `retlocal2`, `runretlocal`
- **At run time**: `-P`, AddressSanitizer (stack use after return).

### Rule 23: a callee stores through what an argument made in the pool holds

- **Invariant**: where a callee may store a value v (data it makes, `into`;
  an argument it keeps, `keep`) through an argument a, every piece of
  memory it can reach through a lives at least as long as v. Rules 6 to 9
  check a's own memory. This one covers the rest: an a made in the pool
  whose memory holds references (a pointer to a struct with a pointer,
  list, slice or map in it; a list, slice or map of such; a function or
  interface value bound to one) is refused, since those may refer to
  memory from outside the pool.
- **Why enough**: memory at depth d holds values of depth <= d (section
  2), so what a reaches is as old as a or older, never younger. The callee
  is checked against its signature only, and `into` or `keep` lets it
  store at any distance from the parameter (`w.n.name = s`). If a's
  memory holds no references, a's own depth is the depth of all it
  reaches, and rules 6 to 9 decide. If it does, nothing bounds what it
  reaches from below, and the call is refused. In a function's own arena
  (depth 0) nothing is refused: what the local holds is the function's
  own or a parameter's, and the summaries pass the store on to that
  parameter (`into` or `keep` is then required of it, and its caller is
  checked).
- **The finer rule** (0.33.x): an argument that is a local of the
  pool (`ident`, bound by `let`, `for`, `match`) whose memory is its own is
  judged by the depth of its own memory (rules 6 to 9), not refused.
  "Its own" is `!older` (a per-local mark, `sym->older`, set by
  `older_of` in escape.c; `oknown` is set where the walk saw its
  binding). `older_of(e)` says whether the value e, going into storage,
  may refer to memory not made new for it: a variable that holds
  references (any: it is reachable from two places now, so it is marked
  older too, which is the alias rule), a call's result unless the
  function makes it from arguments without references (`made_call`), and
  a kind of value the walk doesn't follow (then `fn->oblind`: no local of
  the function is clean). Literals are as old as their parts. Marked at:
  the binding, an assignment `place = v` (the place's root local), a call
  of a builtin, C function or function value (every argument against
  every other), and a call of a G function (what its summary says it
  stores through the argument, `ssrc`). A place that starts at no local
  (a literal, a call's result, an `if`: `set(if c { h } else { h }, v)`)
  marks every local it reaches (`place_vars`, hole 11), and those locals
  hold what is stored. The marks are monotone and per function, not
  ordered, so an older store after the call counts.
  The accepted shape is `tests/run/poolclean`.
- **Conservative**: a local that was ever copied into another name, or
  had a reference given with it to a call that stores, or was built from
  a call's result, is as refused as before (`mut log := &Log{...}`,
  `v := log`, `note(log, s)`: the last is accepted, the second refuses
  it from then on). The same code in a function called from the pool is
  accepted. Not tracked: a pointer to the local's inner memory kept in
  another place without a copy of the local itself that the walk can see
  (every read of a part into a name counts as a copy of the local).
- **Tests**: `carrier`, `held_assigned`, `held_into`, `held_keep`, `held_list`, `held_map`, `held_method`, `held_nested`, `held_option`, `held_slice`, `keepmutouter`, `keepmutouter2`, `keepmutouter3`, `older_alias`, `older_call`, `older_chain`, `older_cond`, `older_field`, `older_late`, `older_method`, `older_star`, `sortbound`
- **At run time**: `-P`, AddressSanitizer.

## 4. Guarantees that are not escape rules

| Promise | Mechanism | Tested by |
|---|---|---|
| no out-of-bounds access | every index, slice and string access is checked (panics); `cptr()` of an empty slice panics | tests/run `*_panic.gx`; `make check-ubsan` |
| no stale or foreign slab handle | 32-bit slot and generation, generation 0 never valid, a slot retires before its generation wraps; a mismatch panics | tests/run/slab.gx, slab_panic.gx |
| no use of a map entry freed while borrowed | borrow records hold an entry's block until the last borrow lets go | tests/run/mapborrow.gx, mapstore.gx; `make mutate` (ASan) |
| entries' blocks sized right | `gxr_osize_T` and `gxr_place_T` come from one emitter function; a mismatch panics at the store | tests/run/mapstore.gx |
| nothing written through a read-only view (SPEC 9.3, 9.9) | the checker's write, builtin, receiver, conversion and call rules on read-only places | tests/check/const*_fail.gx; `make constfuzz` (an oracle of the graph before and after; `MUTANT=each`: the switch `view` off is noticed) |
| no stack overflow into memory | guard regions on every task stack; a fault there is a panic | tests/run/overflow{main,task,worker}_panic.gx |
| no unbounded growth unnoticed | `GX_MAX_MEMORY` panics at the allocating line; the growth warning | tests/maxmem.sh, `make growfuzz` |
| no task switch inside a `nowait` function or block (SPEC 12) | a may-wait bit per function in the escape summaries' fixpoint (src/esc_wait.c `call_waits`), from the roots (`yield`, `sleep`, `wait_*`, channel operations, `select` without `default`, `spawn`, the end of a taskgroup, a `waits` C function) and every call; a call through a function or interface value waits unless its type says `nowait` (`fn_fits` and `iface_fits` refuse a plain function there). Conservative: a value of plain type may wait though it doesn't. Backstop: `-DGXR_CHECK_NOWAIT` counts the depth per task and panics at a switch | tests/check/nowait_fail, nowaittype_fail, nowaitiface_fail; tests/wait; `make check-nowaitmeta` (all `gxc -w` says never waits, marked, accepted, same output); `make check-sched` (seeds under the backstop, and a forced trip); marksmut `nowait`, `nowaitfit`, `nowaitcall` |
| no recycled memory hiding a bug from the tools | the chunk cache and map spare blocks are off under `GX_POOL_DEBUG` and sanitizers | tests/mutate.sh |

## 5. Known gaps and unreachable code

- **A verdict dropped**: for `xs.sort(less)` outside any pool, J's answer on
  what `less` stores into what it is bound to is ignored (`SF_IGNORE`); only
  what it passes up is used. Open: why may a refusal there be dropped? Sort
  in a pool is refused whole (rule 11), so none is known to arise.
- **Local-to-local by scope**: one local's address in another local that
  outlives it is rejected by the checker but not distinguished by `-P`
  (all locals look alike at run time).
- **`parallel` workers' arenas** read as unknown to `-P`; races there
  are ThreadSanitizer's.
- **Rules 12, 14 and 16** do no harm run time can see (section 3): their
  tests can't prove the rule necessary, only that it is applied.
- **Unreachable paths** in src/escape.c (in `cov/uncovered.txt`): where
  `&p.f` or `&(*p).f` points (`vsrc_addr`, `ptr_src`, `arg_depth`); the
  checker forbids taking those addresses before escape analysis runs, so
  the paths are defensive. Kept: they make the analysis right if the
  language ever allows them.
- **Fuzzing** does not generate sort with bound comparators; the hole
  found on 2026-11-01 (REVIEW-ASK.md, hole 1) was found
  by reading coverage.
- **Not yet done**: an adversarial review of src/escape.c and
  src/check.c by someone who didn't write them (the request is
  docs/project/REVIEW-ASK.md).

## 6. One judgment, and the rules as its cases

(The judgment J is stated as a calculus, with a proof and an executable model, in
[CORE.md](CORE.md); K is not.)

Written 2026-11-10, after two holes in two days were each closed by a new
rule (22, 23). The rules of section 3 are a list; a list can't be seen to
be complete. This section states the one thing every escape rule checks,
derives each rule from it, and names the few places where the checker
claims to know something the judgment needs. Those places are what a
review has to read; everything else is conservative by construction.

### The judgment

Homes are ordered by how long they live: static and C memory (written
-1), the arena a function was entered with (0), each pool inside it (1,
2, ...), and last a function's own frame (its locals: younger than any
arena it can name). A reference r (a pointer, slice, list, map, a
function or interface value's context; a string as a value) refers to
memory in one home. The checker never knows which; it knows an interval:

- hi(r), the *youngest* home r's memory may be in (`vdepth`);
- lo(r), the *oldest* home it may be in (`own_depth`, `backing_depth`,
  `storage_depth`; -1 when nothing is known).

**J: a store of v into memory reached through p is accepted only if hi(v)
<= lo(p).** What is stored may not be younger than the oldest memory it
could land in. The invariant of section 2 follows (memory at depth d
holds only references to depth <= d), and from it the one asymmetry
everything turns on:

- reading through r gives a reference r' with **hi(r') <= hi(r)**: the
  value side is inherited, for free, across any number of loads;
- but **lo(r') = -1**: memory may hold what is older than itself, so
  nothing bounds a loaded reference from below.

The notes of the errors of rules 1-4, 6-9, 13 and 23 print the two quantities,
hi of the value and lo of the place, as levels (`home_note`; for 23 the place's own memory and what it holds are told apart; a depth of
-1 reads "memory that may be older than any pool here"), so a reader sees
the comparison J makes.

A place has a known lo only where the checker can name the memory itself,
not a reference loaded from somewhere. Both holes were a known lo used
for memory that was only reached through a load.

One load is excepted. For a local of a pool that is not `older` (rule 23's
finer rule, `ref_depth`), everything it reaches was made in its pool, so a
list or slice reached through its fields and elements has the local's depth
as lo (`held_depth`, src/aval.c; 0.40.1). This rests wholly on `older` being
complete: it is set by every store, through any local of the ring that may
name the same memory, of a value not made for it (holes 10 and 11 were two
ways in that it missed), and no local counts once the walk has met a value it
can't say that of (`oblind`). A place that can't hold a reference gains
nothing older (`older_into`): `rec.tags.push(t)` is also recorded as a store
into `t`. CORE.md has no lists and says nothing about this.

### What a local reaches

J needs, for a place, which parameters' memory a store there may land in
(the targets a function's summary records), and a local's answer must grow
with what is put into it, not only with what it is bound to (hole 10). Where a
value with a reference goes into the memory a local refers to (a field,
element, entry, key, push, a callee storing through an argument), the locals on
both sides are linked in a ring (`share`, src/escape.c), as are `y` and what
`y` is bound to. Each local of a ring on the place's side then reaches what the
value does, and each holds the data stored through any of them. The ring is
flow-insensitive and not told apart by field: it may ask for a mark that isn't
needed, never the other way.

### The rules as cases of J

| Rules | Case of J |
|---|---|
| 1, 2, 3, 4, 6, 7, 8, 9, 23 | one decision, `judge` and `store_refuse` in src/esc_store.c, in the matrix below: what is stored against how |
| 18 | the same, the place a map's key (keys aren't copied when they are pointers) |
| 17 | the same, the place C: lo = -1, since C may keep it |
| 20 | `return v`: a store into the caller's arena, lo = 0 (strings and slices are copied there, so only pointers are asked) |
| 11 | sort's calls of its comparator: 6 to 9 with the elements as arguments |
| 13 | a task is a call inside a pool placed at its taskgroup: `judge` with lo = the taskgroup's depth |
| 5, 19, 21 | v is `&x`: hi is the frame, younger than every arena, so J refuses every place but another local and an argument that isn't kept (5, 19), and the result (21) |
| 14 | the same for a task: its frame's home is the taskgroup, so only locals declared outside it are old enough |

**The matrix of 1-4, 6-9 and 23.** A store is *direct* (`place = v`,
`push`: hi from where v was allocated, `lift` is hi - 1, lo from the
place's own memory), or made by a *call*, which is the stores its callee
may do: through parameter i, which the callee marks `keep` (v is
argument j) or `into` (v is what the callee makes, hi = the current
arena). The place of a call is anything reached through argument i. A task is
a call inside a pool placed at its taskgroup (depth gd + 1): its stores
through an argument are the call columns, with what it makes living at
gd + 1, so dying when it ends (`esc_arg` with that `made_depth`; rule 15,
which refused every such store, was retired 2026-11-10). A
direct place reached through a loaded reference (`w.n.name`, `w.xs.push`)
has lo = -1 already: `storage_depth` gives a depth only for a name's own
memory. A refusal says what v is, and how it was stored:

| What is stored | Direct | Call, `keep` | Call, `into` |
|---|---|---|---|
| a function value bound to the pool | E2003 (rule 1) | | |
| a pointer into the pool | E2004 (2) | E2012 (7) | E2011 (6) |
| a value made in this pool | E2005 (3) | E2013 (8) | E2011 (6) |
| a value from a deeper pool | E2006 (4) | E2014 (9) | |
| through what the place holds | | E2037 (23) | E2037 (23) |

The last row is the call's own: argument i's own memory has a known lo,
what it holds was loaded, so lo = -1. The place's lo is then lo(a) if a's
memory holds no references, else -1; rule 23 is the case where a's own
memory is old enough and what it holds may not be. A direct store through
a loaded reference is refused by the first three rows already. Under
`into` the value is always what the callee makes, in the current pool, so
the pointer and made-here cases are not told apart: one rule (6). The function
`judge` is J itself (accept, or pass up where lo is unknown and the value
is no younger than the function's own arena, or refuse), used by both the
direct and the call form; `store_refuse` is the matrix.

### Stores

Every value the pass sees put into memory, or given to what may put it
there, goes through one function, `do_store` (src/esc_store.c), as a
`struct store` that says how. It has three duties, and a kind that is
excused from one says so in a switch with no `default:`, or by a flag where
the store is made:

- **holds**: what the locals reached now hold (the rings of hole 10, their
  data's sources, a name's own facts for `x = v`). The locals are the one
  the place starts at, or, where it starts at none, all it reaches
  (`place_vars`);
- **J**: the comparison above, then `store_refuse`;
- **local**: no local's address where it may outlive the local (rules 5, 14,
  19), and what is kept of the parameters.

| How | Made by | Holds | J | Local |
|---|---|---|---|---|
| assign | `x = v`, `o.f = v`, `a[i] = v`, `m[k] = v` | yes | yes | E2033 |
| key | a pointer as a map's key | yes | E2032 | E2010 |
| push, extend | `push`, `insert`, `extend` | yes | yes | E2010 |
| slab | a slab's `add` | yes | yes | E2017 |
| into, keep | what a callee stores through an argument (`hold` records it first) | - | yes | the callee's `keep`: kept |
| kept | an argument a callee keeps | - | - | E2010 |
| sort | what `sort`'s less stores into what it is bound to | - | passed up, verdict dropped | - |
| task | what a task is given | - | E2027 | E2028 |
| lit | a literal's field or element | - | - (judged where the literal goes) | E2010 |
| hold | an argument that may come to hold another (a callee's store, a builtin's) | yes | - | - |

Not stores, since they refuse without anything being put anywhere: rules 10
(`parallel`), 11 (`sort` in a pool), 12 (`&a[i]` to a keeping callee), 16 and
17. Not through `do_store` either: a binding (`y := e`, `esc_bind`), what is
written (`mark_writes`) and `err` in an `or` block.

`gxc -j FILE` lists the main file's stores as the report walk makes them
(gx(1)); tests/store holds them for each how.

Inside a function (depth 0) J often can't be decided: lo(p) is a
parameter's, unknown. The store is then not refused but passed up: the
parameter must be marked (`into`, `keep`), and the caller, who knows more,
meets the same judgment at its call. The chain ends where a pool is, or
at `main`, where everything is depth 0 and nothing is younger.

**Not cases of J**: rules 10, 12 and 16 are about memory that changes
under a reference *in time* (a list that grows while `&a[i]` is held, a
worker writing what another reads), which a nesting of homes can't
express. They belong to a second judgment, exclusivity, stated in
section 7, with the borrow pass of src/borrow.c and the other checks of
sentence 4 that have no rule number. 18 rules are J; 3 are that.

### What the checker claims to know

Every acceptance that isn't hi(v) = -1 (static data, or an owner's own
copy) rests on a lo that is not -1. There are four sources of one, and a
review of the escape rules is a review of these:

1. **A variable's own slot** (`storage_depth` of a name: `sym->pool`).
   True by construction: a local is declared in the block it is in.
2. **A fresh allocation bound once** (`is_fresh`: `x := &T{...}`, a
   slice, list or map literal, `.list()`, `.clone()`; never reassigned,
   address never taken). Claims x's *own* memory is in the arena current
   at the declaration. Sound for x's own fields and elements; says
   nothing of what they hold, which is what rule 23 was missing.
3. **A result a function made** (`made_var`, 2026-11-10): as 2, for `x :=
   f(...)` where every return of f is such an allocation. Rests on
   `rmade` being recomputed with the summaries and on a direct call.
4. **`&x` of a local that holds no references** (`own_depth`): x's slot.

   A fifth source, what a function or interface value is bound to
   (`ctx_depth`: `f := bind(g, p)`, `w := I(p)` with p fresh), was removed
   2026-11-10. Every source is a claim a review must believe, and this one
   bought nothing: of 322 corpus programs (lib, coreutils, examples,
   tests) none was accepted only because of it. The cost: such a context
   now gives lo = -1, so a call through it that stores through it from a
   pool is refused by rule 6 ("may be from outside the pool") where it
   used to be judged exactly (rule 23). Tests `held_bind` and
   `held_iface` show it. If a real program needs the precision, restore
   it as a dataflow fact, not as a pattern.
   docs/ERRORS.md E2011 tells the user.

Everything else gives -1. So the question "is the escape check sound"
becomes: is each of these four true wherever it is used, and is hi never
underestimated (`vdepth`; its default for anything computed is the
current arena, the youngest it could be, and a parameter's is taken from
the caller's side of the call).

### What the derivation found

- **Rule 22 was implied, and is retired.** It refused the call that
  makes an older `keep mut` argument and younger memory share what they
  hold. Switched off (`GXC_MUTATE=22`), each of its four tests was still
  refused, by rules 3 and 23 at the later store, and so was the fuzz
  program that found it (seed 20767023355) and 3,000 others (`FUZZ=3000
  FROM=771000 sh tests/mutate.sh 22`: "no test runs it"). It also refused
  a sharing nothing stores through afterwards (`link(inner, outer)` in
  `keepmutouter_fail`). Removed 2026-11-10; the numbers 22 and E2036 are
  not reused. Sharing an older reference into younger memory is allowed
  by J (older into younger); the harm is the later store through the
  shared reference, which is a store through a loaded reference: refused
  directly (rule 3) or at the call that does it (rule 23). The tests
  `keepmutouter`, `keepmutouter2` and `keepmutouter3` now show rule 23
  (and 7) doing it.
- **Calls and direct stores disagreed.** A direct store through a loaded
  reference always had lo = -1 (`w.xs.push(s)` in a pool is refused even
  when `w.xs` was made there); a call storing through the same reference
  used lo(w). Rule 23 makes the call agree with the store. Both are
  blunt in the same way, and one refinement would serve both: carry, per
  local, "everything stored into this was made no earlier than it", and
  let a load from such a local keep its lo.
- **The value side has no known gap of this kind**, because it is the
  inherited one: an error there would have to be an allocation given a
  hi older than the arena it is made in. The places that do that on
  purpose are `lift` (rule 4), `return` out of a pool (copies), owners
  (copy in, copy out) and C conversions (-1, trusted: SPEC 11).
- **Exclusivity has its own derivation**: rules 10, 12, 16 and the
  borrow pass are derived from one judgment in section 7.

## 7. The second judgment: exclusivity

Written 2026-11-10 as the companion of section 6. J orders *homes in
space*: how long memory lives. This orders *accesses in time*: who may
change something while someone reads it in place. It is CONCEPTS sentence
4, "while you change something, nothing else touches it", and until now it
was a list too: rules 10, 12 and 16 (numbered, in `escape.c`) and five
errors with no rule number (E2001, E2002 in `borrow.c`; E2007, E2008,
E2009, "stage E", in `esc_excl.c`). The rule-number check of
`tests/invariants.sh` doesn't see the five; the table of section 8 does.

### What it protects

| Harm | What happens | Caught by | Safety? |
|---|---|---|---|
| a list or slice grows while a view of it, `&a[i]` or a loop reads it in place | the reader is left on the old array, and writes through it are lost to the list; or, after `clear`, `pop` or in `insert`, sees elements overwritten in place by others of their type. No array is freed (the arena keeps it, SPEC 9.3, section 3 rules 12 and 16) | this judgment | **no**: valid memory, a wrong result |
| a map or slab entry is freed or replaced while borrowed | a use after free | run-time borrow records (section 4), not this judgment | yes, and handled elsewhere |
| two `parallel` workers write the same memory, or one writes what another reads | a data race | this judgment (rule 10), ThreadSanitizer behind it | yes (promise 3) |

So this judgment is a *correctness* check everywhere except `parallel`.
Section 1's promise 2 ("a list's element storage after `push` moved it")
holds because that storage is never freed, not because of this section;
what this section prevents there is lost writes. It follows that a gap in
it is a wrong answer, not a memory error, except in rule 10.

### The judgment

A **path** is a variable followed by `.f` and `[]` steps: the part of a
variable an expression names (`path_of`; through pointers alike, so `x.f[].g`).
Two paths **overlap** if one is a prefix of the other (`path_within`). A
reference is **held** when something reads through it across more than
one operation: a call's arguments for the call, a loop's collection for
its body, a view of a list from its binding to its last use.

**K: while a path p is held, no change of a path that overlaps p.**
A *change* is what could move or replace what p names: a push, insert,
delete, pop, clear, take, an assignment to the collection itself, a call
that may write it (`mut`, `into`, or a function or interface value whose
type writes what it holds, `holds_writer`). Changing an *element* in
place (`xs[i] = v`, `m[k].f = v`) leaves the collection as it was and is
not one.

| Held | Span | Refused | Error |
|---|---|---|---|
| two arguments of one call, one of which the callee may change | the call | arguments whose paths overlap (`f(h, h.block)`, `f(x, x)`) | E2007 |
| a loop's map, slice or list, read in place | the loop's body | a change of the collection, or of what holds it, by name or through a call | E2008, E2009 |
| a view of a list (`l[a..b]`, `*l`, a call's result that may point into it) | its binding to its last use, to the loop's end if the loop is around the binding | a change of the list's length, or the list given to a writer | E2002 |
| `&a[i]` given to a call | the call | the call growing `a` | rule 16 |
| what a `parallel`'s `work` is bound to | the call | a write by any worker: every worker is the changer, every other the reader | rule 10 |

The rows are one judgment with different spans. Rule 10 is the same
overlap with many actors: a path written by one worker overlaps itself in
the others, which is why a write to "the part only worker i uses" is still
refused (its *Conservative* line).

### What K needs, and where the checker supplies it

K is a comparison of paths at a program point. It is sound only if two
things hold, and each has one home in the checker:

1. **A held reference has a lexical span** (K1, "second-class"). A view,
   an element's address, a loop's collection lives only in locals and
   arguments: never stored in memory, kept by a callee, returned, bound
   to a task or function value. Then its span is one of the rows above
   and nothing outside the function can extend it. Rule 12 (`&a[i]` only
   for a parameter the callee neither keeps nor returns) and the second
   half of `borrow.c` (E2001: a view is refused in a field, an element, a
   push, `keep`, a return) are this. It has the same shape as rules 5,
   14, 19 and 21 for a local's address, for a different reason: there the
   home dies, here the reference stops meaning what it did.
2. **Every name of the held part is seen** (K2). K compares the paths the
   function can write down. It sees a variable, its fields and elements,
   what a `let`, `for` or `match` binding names (`alias`, `xroot`,
   `xpath`), and a callee's changes through its marks. It doesn't see a
   pointer read from memory and followed (`path_of` gives up), a call's
   result, or two different pointers to one object. Rule 16 is where the
   judgment forces this: `&a[i]` is accepted only when `a`'s address is
   never taken, so that nothing in the call has another name for `a`.
   Where names can't be shown complete, the other rows don't claim to
   know.

### What K doesn't claim

- **Aliasing through memory.** `both(p.a, p.b)` where both fields point to
  one `Box`, with `a` written and `b` read in a loop in `both`, is
  accepted. `q := p; both(p, q)` is refused, because a `let` is followed.
  This is the K2 limit. It is not refused on purpose: any two pointers of
  one type reached through memory (`link(nodes[i], nodes[j])`) look the
  same, so a static refusal would turn away most of the programs that
  use pointers, and a run-time check would panic on harmless ones. It is
  correctness, not safety, outside `parallel`, and that was tested rather
  than assumed (2026-11-10): `tests/run/alias_inplace.gx` clears and
  pushes a list, removes map entries and removes slab entries through the
  alias while loops read them in place, and runs clean under
  AddressSanitizer and UBSan (`make check-san` runs it, and the answer
  is the same for every `GX_HASH_SEED`): map and slab entries are freed
  when the last borrow lets go, and a list's outgrown array stays until
  its arena is freed.
- **Rules 10 and 16 are conservative in opposite directions.** 10 refuses
  every write by a worker; 16 refuses `&a[i]` for any slice whose address
  is taken elsewhere, even if the call never grows it.
- **No run-time check.** Neither `-P` nor a sanitizer sees a lost write
  (rules 12 and 16 are listed as safe in tests/mutate.sh); only
  ThreadSanitizer sees rule 10. The tests that show these rules applied
  are `tests/check/{marks_excl,list_borrow_*,elemaddr*,parallel*,parmut}_fail.gx`;
  `make marksmut` switches `excl`, `exclalias` and `exclloop` off.

### What the formal core says of K

[CORE.md](CORE.md) 3.14 to 3.17 state four rows of K as checks with an executable model behind them (the model keeps
memory faults and breaks of K apart): `parallel` (rule 10, the one row that is memory safety: a race oracle, and
ThreadSanitizer in the differential test against gxc), two arguments that overlap (E2007), a loop over a collection
(E2008, E2009) and a view of a list used after the list moved (E2002). For the last three the model counts the
programs it accepts that break K through two names whose paths do not overlap, the K2 limit above, instead of
claiming there are none: every break of K it has found in an accepted program is of that kind. Rules 12 and 16 (`&a[i]`)
are not modelled.

### What the derivation found

- **Rule 12 is not exclusivity.** It was listed with 10 and 16, but it
  says a reference doesn't outlive its call: K1, the precondition that
  makes the spans lexical. Rule 16 is K2's forcing case, and rule 10 is K
  with many actors. The five unnumbered errors are K's other rows.
- **The count was wrong in kind.** Of the checker's escape errors, 21 are
  numbered rules and 18 of them are J. The exclusivity judgment has 3
  numbered rules and 5 unnumbered errors; section 3's tests list cannot
  say whether it is complete. A row of the table above is the unit to
  check instead.
- **Decided**: the unnumbered errors stay unnumbered, and the table of
  section 8 is the guard: every error code of the escape pass is a row
  with its judgment, and `invariants.sh` fails on a missing or stale one.

## 8. Every error of the escape pass, by judgment

Each error of src/escape.c, src/esc_*.c and src/borrow.c is a case of one judgment
(sections 6 and 7) or says it isn't. `tests/invariants.sh` fails if an
error code is raised there and is not a row here, if a row names a code
the source no longer raises, or if its rule number isn't the one the code
is raised under. A new error is therefore classified when it is added: as
a case of J, of K, or as `other`, which must say why it is neither.

The files of the pass follow the table, and the test checks that too: a
case of J is raised in `esc_store.c`, `escape.c` or `esc_call.c`, a case of K in `esc_excl.c`,
`borrow.c` or (rules 10, 12 and 16, which sit at the calls they judge)
`escape.c` or `esc_call.c`, and `other` only in `esc_wait.c` or `esc_grow.c`. `esc_sum.c`
raises none: it is what a call may do, read from marks or computed to a
fixpoint, for the others to judge; nor does `esc_pure.c`, which computes
what has effects (`gxc -e`).

- **J**: a store of v into memory reached through p, `hi(v) <= lo(p)`.
- **J-up**: the same, where the function in hand can't decide it (`lo(p)`
  is a parameter's): the parameter's mark is missing, the caller decides.
- **K**: while a path is held, no change of an overlapping path.
- **K1**, **K2**: the preconditions of K (a held reference has a lexical
  span; every name of the held part is seen).
- **other**: not about memory or exclusivity (a wait, an allocation, a limit).

| Code | Rule | Judgment | Case |
|---|---|---|---|
| E2001 | - | K1 | a view of a list stored, kept, returned or bound: it must stay in locals and arguments |
| E2002 | - | K | a list changes length while a view of it is still used |
| E2003 | 1 | J | a function value bound to pool memory, stored outside the pool |
| E2004 | 2 | J | a pointer into a pool, stored outside it |
| E2005 | 3 | J | a value made in a pool, stored outside it without `lift()` |
| E2006 | 4 | J | `lift()` copies only one pool out |
| E2007 | - | K | two arguments of one call overlap and the callee may change one |
| E2008 | - | K | a loop's collection, or what holds it, changes in the body (by a path that differs) |
| E2009 | - | K | a loop's collection changes in the body |
| E2010 | 5 | J | a local's address where it could outlive the local |
| E2011 | 6 | J | a callee stores what it makes (`into`) through a parameter given outer memory |
| E2012 | 7 | J | a callee keeps a pointer argument through outer memory |
| E2013 | 8 | J | a callee keeps an argument made in the pool through outer memory |
| E2014 | 9 | J | a callee keeps an argument from a deeper pool through outer memory |
| E2015 | - | other | a `nowait` function may wait (effects, not memory) |
| E2016 | - | other | a `nowait` block may wait (effects, not memory) |
| E2017 | 19 | J | a local's address stored in a slab |
| E2018 | 10 | K | a `parallel` worker writes through what all workers share |
| E2019 | 11 | J | a comparator of `sort` stores its arguments, in a pool |
| E2020 | 12 | K1 | an element's address for a parameter the callee keeps or returns |
| E2021 | - | other | loops nested deeper than the checker's table (a limit) |
| E2022 | - | other | a `noalloc` function allocates in its caller's arena (effects, not memory) |
| E2023 | - | J-up | `into` missing: the body stores what it makes through a parameter, into a callee's `into` |
| E2024 | - | J-up | `into` missing: as E2023, through a function value's type |
| E2025 | - | J-up | `into` missing: the body stores what it makes through a parameter |
| E2026 | - | J-up | `keep` missing: the body keeps or stores a parameter's data |
| E2027 | 13 | J | a task given a value made in a pool inside its taskgroup |
| E2028 | 14 | J | a task given a pointer to a local |
| E2030 | 16 | K2 | an element's address of a slice whose address is taken elsewhere |
| E2031 | 17 | J | a pointer into a pool converted to `&void` |
| E2032 | 18 | J | a map that outlives the pool gets a pointer key into the pool |
| E2033 | 19 | J | a local's address assigned to a place |
| E2034 | 20 | J | returning a pointer into a pool |
| E2035 | 21 | J | returning a pointer to a local |
| E2037 | 23 | J | a callee stores through what an argument made in the pool holds |

`E2036` (rule 22) and `E2029` (rule 15) are retired and not reused.

### Where the questions disagree (src/aval.c)

What the pass knows of an expression is one walk, `aval()`, with one arm
per kind and one field per question: hi (`vdepth`), lo (`storage_depth`),
cd (`cdepth`), pm, pmw, src (`vsrc_of`), ptr (`ptr_src`) and older
(`older_of`). An arm starts from the answers that refuse, and every kinder
one is written in it. Where a kind's fields don't follow one another the
line says `quirk:`; these kept the verdicts of the walks it replaced. "Toward
refusal" is imprecision; "toward acceptance" is where a hole could be.

| Kind | Field | What it answers | Leans toward |
|---|---|---|---|
| `or`, `match`, `?`/`!`, `[...]`, `map{}`, scalars, text | hi | the current pool, not its parts joined | refusal |
| `match`, concatenation | older | not followed: no local of the function counts as new | refusal |
| `if` | older | both branches, one that leaves too | refusal |
| `or` | all but hi | a value that leaves is joined too | refusal |
| `if`, both branches leaving | pm, pmw | nothing, where hi, cd, src and ptr take the `else` | nothing: no value |
| `C.x`, `Enum.V` | hi, src | made here, though pm and older say no memory | refusal |
| `&T(p)`, as an interface | src | fresh, with pm's parameters, not the operand's src | refusal |
| `&T(p)` from `&void` | hi | static: C memory (rule 17 judges the way in) | acceptance, by design |
| struct literal | src | not fresh by itself: its fields say | neither |
| field, index, slice | ptr, cd | no local address, C memory: stores of such into memory are refused or the program's claim | acceptance, by design |
