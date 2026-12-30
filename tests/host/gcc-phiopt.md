# GCC 14.2: wrong code at -O1, a `_Bool` union member read speculatively

**Not to be filed:** already reported as GCC PR 116098 and fixed in 14.3
(checked 2026-11-26; PR 127401, related, was open). The text below is the
draft made before that was known, with what G did about it. Found 2026-11-07 by gscheme
(examples/gscheme), whose `(and 10 20 30)` gave 10 instead of 30.

## Reproducer

[gcc-phiopt.c](gcc-phiopt.c), 50 lines, no undefined behaviour: the `bool`
member of the union is read only on the path where the tag says it is the
active member.

    $ gcc -std=c11 -O1 gcc-phiopt.c && ./a.out
    stop at 10
    10

Expected (gcc `-O0`, `-O2`, `-O3`, `-O1 -fno-ssa-phiopt`, clang `-O2`):

    -1

Seen with `gcc (GCC) 14.2.1 20250405` on x86_64 Linux (Void). Not yet
tried on GCC 15 or trunk: check on Compiler Explorer before filing, and
say which versions fail.

## What goes wrong

```c
static inline bool truthy(struct V v)
{
	bool r = 0;
	switch (v.tag) {
	case TAG_B: { bool b = v.u.b; r = b; break; }
	default: r = true; break;
	}
	return r;
}
...
		if (truthy(v) != want) { ...
```

At `-O1`, `first()` compiles to (x86_64):

```
	movl	(%rdi), %ecx        ; v.tag
	movzbl	8(%rdi), %edx       ; the union's first byte, loaded unconditionally
	...
	testl	%ecx, %ecx
	setne	%al                 ; tag != TAG_B
	orl	%edx, %eax          ; ... | byte
	cmpb	%al, %r10b          ; != want
```

`tag == TAG_B ? v.u.b : true` became `(tag != TAG_B) | v.u.b`, with
`v.u.b` loaded on every path and treated as a `_Bool`, 0 or 1. For an
element whose active member is the `int64_t` 10, the byte is 10, the
"bool" is 11, and `11 != 1` is true: the loop stops at the first element.
`-fno-ssa-phiopt` makes it go away, so the transformation is ssa-phiopt's
(bisected over the passes `-O1` enables). The speculated load is legal at
the machine level; using its value as if it had `_Bool`'s range is not,
since the abstract machine never reads it.

## What G does

gxc 0.22.0 emits every `bool` that can share bytes with another variant
(in an enum's payload, and in structs and options held there by value) as
`uint8_t`. Each use converts back to `bool`, and that conversion (`!= 0`)
normalises whatever byte is loaded. tests/run/enumbool.gx; `make check` now also builds e2e
at `-O1` and `-O2` (check-opt), which no gate did before.
