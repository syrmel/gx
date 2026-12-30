# The grammar of G

Generated from `tools/grammar.ebnf` by `tools/grammar.sh`; do not edit. The
productions are checked against the parser both ways by `tests/grammar.sh`
(`make check-grammar`): the token stream of every file of the repository that parses is
recognised, and every sentence made from the grammar is parsed by `gxc -p`.

```
The grammar of G, the single source (docs/GRAMMAR.md is made from it by
tools/grammar.sh). The terminals are the tokens `gxc -t` prints, after
semicolon insertion:
  IDENT INT FLOAT STRING CHAR SEMI SETTING PATH INCLUDE LINK CBLOCK   token classes (PATH is a STRING
                                        that names a file; SEMI is ';' or an inserted newline; SETTING,
                                        INCLUDE and LINK are a whole directive line, #stdout line,
                                        #include <stdio.h>, #link m; CBLOCK is a C { } block)
  "text"                                a keyword or punctuation, by its text
  'word'                                a soft word: an IDENT with that text (keep, into)
Operators:  A B  sequence,  A | B  choice,  [A]  optional,  {A}  zero or more,
            (A)  grouping,  A+  one or more.
Annotations, on the lines before a production:
  @parse parse_if   the function of src/parse.c that implements it
  @core             inside the formal core (docs/project/CORE.md, section 1)
  @nolit            has a variant X~ for the header of if, for and match: no composite literal
                    (the parser sets no_composite there: `Name {` begins the block, and the
                    statements of an `or` block in a header inherit that); inside parentheses,
                    brackets and the arms of an if or match expression the full form is back,
                    written X!

Corners the grammar does not model, because the parser decides them by lookahead on names: a
type or parameter called `into` or `keep` where a mark may stand is read as the mark.

The grammar covers the whole language at the parse level. A struct or a function called `C` is read by the parser as the C boundary, and the
grammar takes it as a name.
```

Each production names the function of `src/parse.c` that implements it
(`@parse`) and is marked `core` if the formal core (docs/project/CORE.md,
section 1) covers it.

### File

```
File = { SEMI } [ TopDecl { SEMI+ TopDecl } ] { SEMI } ;
```

parser: `parse_file()` · core

### TopDecl

pub: visible to importers, only before fn, struct, enum, interface and const (the C declarations
are visible already). nowait and noalloc are soft words before fn, in either order (twice is an
error); on a function with a body, not on a fn C.

```
TopDecl = "pub" PubDecl | PubDecl | CDecl | ImportDecl | TestDecl | Directive ;
```

parser: `parse_decl()` · core

### PubDecl

```
PubDecl = [ GQuals ] FnDecl | StructDecl | EnumDecl | InterfaceDecl | ConstDecl ;
```

parser: `parse_decl()` · core

### GQuals

```
GQuals = 'nowait' [ 'noalloc' ] | 'noalloc' [ 'nowait' ] ;
```

parser: `parse_quals()`

### ImportDecl

import "path.gx" or import name "path.gx": a file that exists (PATH is a string token)

```
ImportDecl = "import" [ IDENT ] PATH ;
```

parser: `parse_decl()`

### ConstDecl

const NAME [type] = expr

```
ConstDecl = "const" IDENT [ Type ] "=" Expr ;
```

parser: `parse_cconst()`

### TestDecl

```
TestDecl = 'test' STRING Block ;
```

parser: `parse_test()`

### Directive

a directive is one token: the whole line (#stdout line, #maphash sip, ...)

```
Directive = SETTING ;
```

parser: `parse_setting()`

### StructDecl

struct Name[T, U: ordered] { ... }: a generic struct

```
StructDecl = "struct" IDENT [ TParams ] Fields ;
```

parser: `parse_struct()` · core

### TParams

[T, U: ordered]: type parameters, each with an optional constraint (comparable, ordered, number,
key or an interface)

```
TParams = "[" TParam { "," TParam } [ "," ] "]" ;
```

parser: `parse_tparams()`

### TParam

```
TParam = IDENT [ ":" IDENT ] ;
```

parser: `parse_tparams()`

### Fields

(a struct needs at least one field: E0031; an enum variant may have none)

```
Fields = "{" { SEMI } Field { SEMI+ Field } { SEMI } "}" ;
```

parser: `parse_fields()` · core

### Field

```
Field = IDENT Type ;
```

parser: `parse_fields()` · core

### EnumDecl

```
EnumDecl = "enum" IDENT "{" { SEMI } Variant { SEMI+ Variant } { SEMI } "}" ;
```

parser: `parse_enum()`

### Variant

```
Variant = IDENT [ "{" { SEMI } [ Field { SEMI+ Field } ] { SEMI } "}" ] ;
```

parser: `parse_enum()`

### FnDecl

a method has a receiver before its name: fn (r &T) name(...); it has no type parameters of its own
(it uses its struct's); a function has them after its name: fn name[T](...)

```
FnDecl = "fn" ( "(" Param ")" IDENT | IDENT [ TParams ] ) "(" [ Param { "," Param } [ "," ] ] ")" [ Type ] Block ;
```

parser: `parse_fn()` · core

### InterfaceDecl

interface Name { fn m(params) R ... }: the methods a type fits it with, no bodies. fn (mut) m() may
write its receiver, fn (into) m() store in it; nowait: every implementation promises it. A type after
a bare `!` must be on its line: no separator is made after a `!` at a line's end, so the recogniser
reads the line break there as a SEMI (the next method may start the next line).

```
InterfaceDecl = "interface" IDENT "{" { SEMI } IMethod { SEMI+ IMethod } { SEMI } "}" ;
```

parser: `parse_interface()`

### IMethod

```
IMethod = [ 'nowait' ] "fn" [ "(" ( "mut" | 'into' ) ")" ] IDENT "(" [ Param { "," Param } [ "," ] ] ")" [ Type ] ;
```

parser: `parse_interface()`

### CDecl

the C boundary: #include and #link lines, C { } blocks (top level only), fn C.name(...) with
or without a body, struct C.name { }, type C.name struct { } or fn(...), const C.NAME type

```
CDecl = INCLUDE | LINK | CBLOCK | CFnDecl | CStructDecl | CTypeDecl | CConstDecl ;
```

parser: `parse_decl()`

### CFnDecl

without a body: blocks (a thread of a pool makes the call) or waits (it calls the scheduler), and a
trailing ... for a variadic; with a body (a C function written in G): neither

```
CFnDecl = [ 'blocks' | 'waits' ] "fn" 'C' "." IDENT "(" [ CParams ] ")" [ Type ] | "fn" 'C' "." IDENT "(" [ Param { "," Param } [ "," ] ] ")" [ Type ] Block ;
```

parser: `parse_fn()`

### CParams

```
CParams = "..." | Param { "," Param } [ "," [ "..." ] ] ;
```

parser: `parse_fn_rest()`

### CStructDecl

C's `struct name`, with the fields G may read (none is fine)

```
CStructDecl = "struct" 'C' "." IDENT CFields ;
```

parser: `parse_struct()`

### CTypeDecl

```
CTypeDecl = "type" 'C' "." IDENT ( "struct" CFields | FnCore ) ;
```

parser: `parse_struct()`

### CFields

```
CFields = "{" { SEMI } [ Field { SEMI+ Field } ] { SEMI } "}" ;
```

parser: `parse_fields()`

### CConstDecl

```
CConstDecl = "const" 'C' "." IDENT Type ;
```

parser: `parse_cconst()`

### Param

the marks: keep goes before mut or into; into implies mut

```
Param = [ 'keep' ] [ 'into' | "mut" ] IDENT Type ;
```

parser: `parse_fn_rest()` · core

### Type

```
Type = "&" Type | "?" Type | "[" "]" Type | NamedType | PtrPtr | ErrType | MapType | ChanType | FnType ;
```

parser: `parse_type_()` · core

### NamedType

Name, module.Name, Name[T, U] (a generic's instance), module.Name[T]

```
NamedType = IDENT [ "." IDENT ] [ "[" Type { "," Type } "]" ] ;
```

parser: `parse_type_()` · core

### MapType

```
MapType = "map" "[" Type "]" Type ;
```

parser: `parse_type_()`

### ChanType

```
ChanType = "chan" "[" Type "]" ;
```

parser: `parse_type_()`

### FnType

fn(T, U) R; the marks of a parameter go before its type (fn(mut T), fn(keep T), fn(into T));
fn (mut)(T) R: it may write what it is bound to

```
FnType = [ 'nowait' ] FnCore ;
```

parser: `parse_type_()`

### FnCore

```
FnCore = "fn" [ "(" ( "mut" | 'into' ) ")" ] "(" [ FnTypeParam { "," FnTypeParam } [ "," ] ] ")" [ Type ] ;
```

parser: `parse_type_()`

### FnTypeParam

```
FnTypeParam = [ 'keep' ] [ 'into' | "mut" ] Type ;
```

parser: `parse_type_()`

### PtrPtr

"&&T" is one token: a pointer to a pointer

```
PtrPtr = "&&" Type ;
```

parser: `parse_type_()`

### ErrType

!T, a result that may be an error; a bare ! is !void

```
ErrType = "!" [ Type ] ;
```

parser: `parse_type_()`

### Block

```
Block = "{" { SEMI } [ Stmt { SEMI+ Stmt } ] { SEMI } "}" ;
```

parser: `parse_block()` · core, nolit variant

### Stmt

```
Stmt = LetStmt | AssignStmt | IncDecStmt | PoolStmt | TaskgroupStmt | SpawnStmt | SelectStmt | IfStmt | ForStmt | MatchStmt | ReturnStmt | BreakStmt | ContinueStmt | DeferStmt | NowaitBlock | ExprStmt | Block ;
```

parser: `parse_stmt()` · core, nolit variant

### LetStmt

mut goes before the name: the binding may be written through

```
LetStmt = [ "mut" ] IDENT ":=" Expr ;
```

parser: `parse_simple()` · core, nolit variant

### AssignStmt

```
AssignStmt = Lvalue AssignOp Expr ;
```

parser: `parse_simple()` · core, nolit variant

### AssignOp

```
AssignOp = "=" | "+=" | "-=" | "*=" | "/=" | "%=" | "&=" | "|=" | "^=" | "<<=" | ">>=" | "+%=" | "-%=" | "*%=" ;
```

parser: `parse_simple()`

### IncDecStmt

```
IncDecStmt = Lvalue ( "++" | "--" ) ;
```

parser: `parse_simple()` · nolit variant

### Lvalue

the top node of the left side is a name, a field, an index or a dereference (is_lvalue);
a[] is a cell's value

```
Lvalue = IDENT | "*" Unary | StmtPrimary { Suffix | "?" | OrSuffix } LvalueSuffix ;
```

parser: `parse_simple()` · core, nolit variant

### LvalueSuffix

```
LvalueSuffix = "." IDENT | "[" IndexExpr "]" | "[" "]" ;
```

parser: `parse_simple()` · core

### PoolStmt

```
PoolStmt = "pool" Block ;
```

parser: `parse_stmt()` · core, nolit variant

### TaskgroupStmt

taskgroup { }, taskgroup(timeout[, grace]) { }: its tasks end before it does; its first failure is
its result (`?` or an or block); spawn starts a task

```
TaskgroupStmt = "taskgroup" [ "(" Expr [ "," Expr ] ")" ] Block [ ResultTail ] ;
```

parser: `parse_stmt()` · nolit variant

### ResultTail

```
ResultTail = "?" | OrSuffix ;
```

parser: `parse_result_tail()` · nolit variant

### SpawnStmt

```
SpawnStmt = "spawn" Expr ;
```

parser: `parse_stmt()` · nolit variant

### SelectStmt

select { v := ch.recv() { } ch.send(x) { } after ms { } default { } }

```
SelectStmt = "select" "{" { SEMI } [ SelArm { SEMI+ SelArm } ] { SEMI } "}" [ ResultTail ] ;
```

parser: `parse_select()` · nolit variant

### SelArm

```
SelArm = ( IDENT ":=" Expr~ | 'after' Expr~ | Expr~ ) Block ;
```

parser: `parse_select()`

### NowaitBlock

nowait { }: no other task runs while it does

```
NowaitBlock = 'nowait' Block ;
```

parser: `parse_stmt()` · nolit variant

### DeferStmt

```
DeferStmt = "defer" Stmt ;
```

parser: `parse_stmt()` · nolit variant

### BreakStmt

```
BreakStmt = "break" ;
```

parser: `parse_stmt()`

### ContinueStmt

```
ContinueStmt = "continue" ;
```

parser: `parse_stmt()`

### IfStmt

if x := opt { }: x is the value of opt in the first block

```
IfStmt = "if" [ IDENT ":=" ] Expr~ Block [ "else" ( IfStmt | Block ) ] ;
```

parser: `parse_if()` · core, nolit variant

### ForStmt

for { } | for cond { } | for x in coll { } | for i, x in xs { } | for i in lo..hi { }
(a range has one variable, E0042; mut goes on the element, E0041)
Each may end in `pool` before the `{`: for x in xs pool { } is for x in xs { pool { } }

```
ForStmt = "for" [ ForHead ] [ "pool" ] Block ;
```

parser: `parse_for()` · nolit variant

### ForHead

```
ForHead = Expr~ | [ "mut" ] IDENT "in" Expr~ [ ".." Expr~ ] | IDENT "," [ "mut" ] IDENT "in" Expr~ ;
```

parser: `parse_for()`

### MatchStmt

match x { pat, pat { ... } else { ... } }

```
MatchStmt = "match" Expr~ "{" { SEMI } [ Arm { SEMI+ Arm } ] { SEMI } "}" ;
```

parser: `parse_match()` · nolit variant

### Arm

```
Arm = ( "else" | Expr~ { "," Expr~ } ) Block ;
```

parser: `parse_match()`

### ReturnStmt

```
ReturnStmt = "return" [ Expr ] ;
```

parser: `parse_stmt()` · core, nolit variant

### ExprStmt

an expression statement is a call, a `?` or an `or` expression (E0038)

```
ExprStmt = StmtPrimary { Suffix | "?" | OrSuffix } LastSuffix | ParenStmt | ChanExpr | NullPtr ;
```

parser: `parse_simple()` · core, nolit variant

### ParenStmt

a parenthesised call is a call: (f()); chan[T](n) and ?&T(x) are calls too

```
ParenStmt = "(" ( Primary! { Suffix | "?" | OrSuffix! } LastSuffix | ChanExpr | NullPtr | ParenStmt ) ")" ;
```

parser: `parse_simple()`

### StmtPrimary

a statement that starts with if or match is the statement form: not these primaries

```
StmtPrimary = INT | FLOAT | STRING | CHAR | "true" | "false" | "none" | IDENT | GenName | "(" Expr! ")" | CompositeLit | ListLit | ArrayLit | MapLit | FnLit | ChanExpr | NullPtr ;
```

parser: `parse_simple()` · core, nolit variant

### LastSuffix

```
LastSuffix = CallSuffix | "?" | OrSuffix ;
```

parser: `parse_postfix()` · core

### Expr

```
Expr = Binary ;
```

parser: `parse_expr()` · core, nolit variant

### Binary

```
Binary = Unary { BinOp Unary } ;
```

parser: `parse_binary()` · core, nolit variant

### BinOp

the five levels of binary_prec (parse.c), tightest first, separated here by semicolons:
* / % << >> & *% ;  + - | ^ +% -% ;  comparisons ;  && ;  ||

```
BinOp = "*" | "/" | "%" | "<<" | ">>" | "&" | "*%" | "+" | "-" | "|" | "^" | "+%" | "-%" | "==" | "!=" | "<" | "<=" | ">" | ">=" | "&&" | "||" ;
```

parser: `parse_binary()`

### Unary

```
Unary = ( "-" | "-%" | "!" | "~" | "&" | "*" ) Unary | Postfix ;
```

parser: `parse_unary()` · core, nolit variant

### Postfix

```
Postfix = Primary { Suffix | "?" | OrSuffix } ;
```

parser: `parse_postfix()` · core, nolit variant

### Suffix

```
Suffix = "." IDENT | CallSuffix | "[" IndexExpr "]" | Slice ;
```

parser: `parse_postfix()` · core

### Slice

a[lo..hi], a[..hi], a[lo..], a[..]; a[] is a cell's value

```
Slice = "[" [ IndexExpr ] ".." [ Expr ] "]" | "[" "]" ;
```

parser: `parse_postfix()`

### OrSuffix

e or { } | e or err { }: the error named err; the last statement of the block may be a value

```
OrSuffix = "or" [ IDENT ] OrBlock ;
```

parser: `parse_postfix()` · nolit variant

### OrBlock

```
OrBlock = "{" { SEMI } [ { Stmt SEMI+ } ( Stmt | StmtExpr ) ] { SEMI } "}" ;
```

parser: `parse_or_block()` · nolit variant

### StmtExpr

the value at the end of an or block is read as a statement first: it cannot start with if or match

```
StmtExpr = StmtUnary { BinOp Unary } ;
```

parser: `parse_or_block()` · nolit variant

### StmtUnary

```
StmtUnary = ( "-" | "-%" | "!" | "~" | "&" | "*" ) Unary | StmtPrimary { Suffix | "?" | OrSuffix } ;
```

parser: `parse_or_block()` · nolit variant

### CallSuffix

```
CallSuffix = "(" [ Expr { "," Expr } [ "," ] ] ")" ;
```

parser: `parse_postfix()` · core

### IndexExpr

An index cannot begin with `!`, `?`, `[`, `&&`, map, chan or fn: after a name, `[` followed
by one of these is read as the type arguments of a generic (targs_ahead, parse.c), so
`a[!b]` is an error; write `a[(!b)]`. The parser does this only after a bare name or
name.field; this grammar is stricter and refuses it after any base.

```
IndexExpr = IndexUnary { BinOp Unary } ;
```

parser: `targs_ahead()` · core

### IndexUnary

```
IndexUnary = ( "-" | "-%" | "~" | "&" | "*" ) Unary | IndexPrimary { Suffix | "?" | OrSuffix } ;
```

parser: `parse_unary()` · core

### IndexPrimary

```
IndexPrimary = INT | FLOAT | STRING | CHAR | "true" | "false" | "none" | IDENT | GenName | "(" Expr! ")" | CompositeLit | ListLit | IfExpr | MatchExpr ;
```

parser: `parse_primary()` · core

### Primary

```
Primary = INT | FLOAT | STRING | CHAR | "true" | "false" | "none" | IDENT | GenName | "(" Expr! ")" | CompositeLit | ListLit | ArrayLit | MapLit | FnLit | IfExpr | MatchExpr | ChanExpr | NullPtr ;
```

parser: `parse_primary()` · core, nolit variant

### GenName

type arguments of a generic function: f[int, string](x), mod.f[T](x); only after a bare name or
name.field. The parser (targs_ahead) takes the brackets for type arguments when they hold a comma
at the top or begin with [ ? map chan fn ! or &&; a lone f[x] is an index (the checker reads it as
a type argument if f is generic), so `f[nowait fn()]` is an error: write `f[nowait fn(), T]`.

```
GenName = IDENT [ "." IDENT ] "[" ( TypeLead { "," Type } [ "," ] | Type "," [ Type { "," Type } [ "," ] ] ) "]" ;
```

parser: `targs_ahead()`

### TypeLead

```
TypeLead = "[" "]" Type | "?" Type | MapType | ChanType | FnCore | ErrType | PtrPtr ;
```

parser: `targs_ahead()`

### CompositeLit

a literal: Name { field: value, ... }, Enum.Variant { ... }, module.Name { ... }, Name[T] { ... },
and list[T] { ... } below (none of these in the header of an if, for or match)

```
CompositeLit = IDENT [ "." IDENT [ "." IDENT ] ] [ "[" Type { "," Type } "]" ] "{" [ FieldInit { "," FieldInit } [ "," ] ] "}" ;
```

parser: `parse_primary()` · core

### FieldInit

```
FieldInit = IDENT ":" Expr ;
```

parser: `parse_primary()` · core

### ListLit

list[T]{ a, b }

```
ListLit = 'list' "[" Type "]" "{" [ Expr { "," Expr } [ "," ] ] "}" ;
```

parser: `parse_list_lit()`

### ArrayLit

[a, b, c] and []T{ a, b }

```
ArrayLit = "[" Expr { "," Expr } [ "," ] "]" | "[" "]" Type "{" [ Expr { "," Expr } [ "," ] ] "}" | "[" "]" ZeroType "(" Expr ")" | "[" "]" DotType "." IDENT ;
```

parser: `parse_array_lit()`

### DotType

[]T.zero(n), and a field of a slice type, []T.name (the dot after the type makes it a value; a type
that ends in a bare name would take the dot as its own module qualifier, so DotType does not): the parser reads T.zero as a qualified name, and takes it for the literal when what
surrounds it is only pointers, options, slices and maps (zero_leaf)

```
DotType = ( "&" | "&&" | "?" | "[" "]" ) DotType | ChanType | IDENT "." IDENT [ TArgs ] | IDENT TArgs ;
```

parser: `parse_array_lit()`

### TArgs

```
TArgs = "[" Type { "," Type } [ "," ] "]" ;
```

parser: `parse_targs()`

### ZeroType

```
ZeroType = ( "&" | "?" | "[" "]" | "map" "[" Type "]" ) ZeroType | IDENT "." 'zero' ;
```

parser: `parse_array_lit()`

### MapLit

```
MapLit = "map" "[" Type "]" Type "{" [ Expr ":" Expr { "," Expr ":" Expr } [ "," ] ] "}" ;
```

parser: `parse_map_lit()`

### FnLit

a function value: it captures nothing; only inside a function

```
FnLit = "fn" "(" [ Param { "," Param } [ "," ] ] ")" [ Type ] Block ;
```

parser: `parse_fn_lit()`

### IfExpr

if c { a } else { b } as an expression: one expression a branch (or a return, break, continue)

```
IfExpr = "if" Expr~ "{" ValueArm [ SEMI ] "}" "else" ( IfExpr | "{" ValueArm [ SEMI ] "}" ) ;
```

parser: `parse_cond()`

### ValueArm

```
ValueArm = Expr | ReturnStmt | BreakStmt | ContinueStmt ;
```

parser: `parse_value_arm()`

### MatchExpr

```
MatchExpr = "match" Expr~ "{" { SEMI } [ ValueCase { SEMI+ ValueCase } ] { SEMI } "}" ;
```

parser: `parse_match()`

### ValueCase

```
ValueCase = ( "else" | Expr~ { "," Expr~ } ) "{" ValueArm [ SEMI ] "}" ;
```

parser: `parse_match()`

### ChanExpr

chan[T](capacity)

```
ChanExpr = "chan" "[" Type "]" "(" Expr ")" ;
```

parser: `parse_primary()`

### NullPtr

?&T(x): a typed nullable pointer

```
NullPtr = "?" Type "(" Expr ")" ;
```

parser: `parse_primary()`

## Coverage by the formal core

96 productions in this grammar; 34 are inside the core, 62 are not.

Outside the core: `GQuals`, `ImportDecl`, `ConstDecl`, `TestDecl`, `Directive`, `TParams`, `TParam`, `EnumDecl`, `Variant`, `InterfaceDecl`, `IMethod`, `CDecl`, `CFnDecl`, `CParams`, `CStructDecl`, `CTypeDecl`, `CFields`, `CConstDecl`, `MapType`, `ChanType`, `FnType`, `FnCore`, `FnTypeParam`, `PtrPtr`, `ErrType`, `AssignOp`, `IncDecStmt`, `TaskgroupStmt`, `ResultTail`, `SpawnStmt`, `SelectStmt`, `SelArm`, `NowaitBlock`, `DeferStmt`, `BreakStmt`, `ContinueStmt`, `ForStmt`, `ForHead`, `MatchStmt`, `Arm`, `ParenStmt`, `BinOp`, `Slice`, `OrSuffix`, `OrBlock`, `StmtExpr`, `StmtUnary`, `GenName`, `TypeLead`, `ListLit`, `ArrayLit`, `DotType`, `TArgs`, `ZeroType`, `MapLit`, `FnLit`, `IfExpr`, `ValueArm`, `MatchExpr`, `ValueCase`, `ChanExpr`, `NullPtr`.
