# The EigenScript Language Contract

This is the list of semantic promises EigenScript makes — the decisions
every language must make, stated explicitly so they're chosen on purpose
rather than discovered by surprise. Each promise has a **status**:

- **Enforced** — the implementation guarantees it and a test locks it.
- **Planned** — the intended contract; the implementation doesn't fully
  enforce it yet (noted so the gap is visible, not hidden).

When you add a feature, add its row here *first*. Writing the promise down
is what forces you to notice the decisions you haven't made.

---

## Equality — `==` / `!=`

**Promise:** Structural for collections, by-value for scalars, by-identity
for functions. No cross-type coercion: operands of different types are
never equal (and it is never an error to compare them, except bool vs number, below).

- Numbers, strings, null: by value (`3 == 3.0`, `"a" == "a"`).
- Lists: equal iff same length and elementwise-equal (recursive).
- Dicts: equal iff same keys with equal values (order-independent).
- Buffers / text-builders: by contents.
- Functions, builtins: by identity.
- Mixed types: `"3" == 3` is `false`, never an error.
- The one exception: `bool` vs number raises at any depth, e.g. `true == 1` and `[true] == [1]` (#1637). A bool
  is never numerically equal to anything, and the raise keeps `(pred of x) == 1` from silently going false.

**Status:** Enforced — `tests/test_equality.eigs`, `values_equal()` in
`eigenscript.c`.

## Ordering — `<` `>` `<=` `>=`

**Promise:** Both operands must be the same comparable type — number/number
or string/string (lexicographic). Comparing mixed or uncomparable types
**raises** a runtime error (it does not silently return false).

**Status:** Enforced — `tests/test_coercion.eigs`.

## Coercion

**Promise:** None. EigenScript does not implicitly convert between types.
`+` adds two numbers or concatenates two strings; a mixed operand raises.
To build text from mixed types, use an f-string (`f"n={count}"`) or
`str of` / `num of`.

**Status:** Enforced — `tests/test_coercion.eigs`.

## Errors

**Promise:** A runtime error (undefined variable, bad index, calling a
non-function, type-mismatched operator, bad builtin argument, stack
overflow) is recoverable with `try`/`catch`. If uncaught, it is **fatal**:
execution stops, the process exits non-zero, and a stack trace (every
frame from the failure to the top level, innermost first) is printed to
stderr after the error line. Programs never continue past an
unrecovered error or report success on failure. IEEE float division by zero
produces signed infinity or NaN by default (R2.2); `EIGS_STRICT=1` traps the
non-finite result. Exact integer `// 0` and `% 0` remain value errors.

Argument type errors raise `type_mismatch` before mutation, I/O or tape effects,
in every `EIGS_STRICT` state. `EIGS_STRICT` controls only the opt-in IEEE
arithmetic/domain trap; unset and `0` retain IEEE results.

See [Argument guards and arithmetic traps](SPEC.md#argument-guards-and-arithmetic-traps) for the three `EIGS_STRICT` states.

**What `catch` binds (#406):** a **built-in** runtime error binds a small
dict `{kind, message, file, line}` — `kind` is drawn from a closed vocabulary
(see `docs/DIAGNOSTICS.md`), `message` is the error text without the
`Error path:N:` frame, `file` is the source identity, and `line` is the
1-based source line. A `throw`n
value binds **unchanged** — `throw of {"kind": ...}` gives the handler that
dict, and a thrown string stays a string. Re-throwing a structured value
preserves it; a built-in error raised while a structured value is in flight
supersedes it.

**Status:** Enforced — `run_all_tests.sh` EM14–EM18,
`tests/test_trycatch.eigs` (incl. structured-throw checks),
`examples/errors/uncaught_with_trace.eigs`. (Before #406, a built-in error
bound only its message string.)

## Modules

**Promise:** `import name` executes the module once and binds its
top-level definitions as a **dict named `name`** — nothing enters the
importing scope besides that one binding, and module names starting
with `_` are private (omitted from the dict). That dict is a **live
view** of the module's bindings, not a snapshot (#1057): `name.x`
reads the module's current binding and `name.x is v` writes it, for a
number or string exactly as for a dict or list. Values read *out* of a
namespace are ordinary values, not aliases. Boxing module state in a
container is therefore a style choice, not a correctness requirement. Import tries `name.eigs`
before `lib/name.eigs`, warns on a project/stdlib collision, and chooses
the project file. `load_file of "path.eigs"` is the
non-namespaced form: it executes the file directly in the current
scope. **Module functions never write the loader's bindings** (issue
#373): a module function's bare assignment to a name that isn't its
own local/captured/module-top-level state creates a fresh local — it
does not depend on what existed in the loader's scope at load time
(it used to: a global declared before the load was silently
write-through, one declared after was not). Reads and calls resolve
only inside the module, its imports and the stdlib. Importer program globals
are not ambient, but values injected through embedding host-registration APIs
are visible in every module like builtins. `load_file`
continues to share its caller's scope. A **parse error** in a loaded file (via `import`, `load_file`, or
`eval`) raises a catchable runtime error rather than silently executing a
partial AST — consistent with the **Errors** promise.

**One file, three roads (main / import / load_file, #1056):**

- Resolution belongs to the file containing the call, including nested loads
  and `eval` inside functions, even when called during another module's
  import, load, or `eigs_eval_file`. The defining file remains the base. The shared chain is: absolute
  path as-is; containing directory; the `eigs_modules` walk; project root
  (nearest ancestor, including that directory, with `eigs.json`); executable
  and HOME stdlib locations. There is no process cwd search or one-parent
  fallback. The REPL (including piped input) and the embed API without a file
  path use their working directory as the containing directory. The full ordered
  stdlib chain and error contract are in [SPEC, Modules](SPEC.md#modules).
- A `for` binder is loop-scoped everywhere and never writes a same-named
  outer binding. A `for` body's plain `is` updates the nearest existing
  binding, including a loop-local; otherwise it creates in the enclosing scope
  like `if`, `loop while`, and `try`, on every road. An imported module's
  search stops at its boundary, so fresh names appear in its namespace and
  never write through to the importer. No function write boundary changes.
- A top-level `return value` ends the current file and yields its value,
  skipping later statements. `load_file` returns it to the caller, who
  continues; import finishes the module; the main program discards the value
  and exits successfully.

There is no function-scope exception (#1105): a binder with no prior binding
inside a function is loop-scoped like any other, and reading it after the loop
raises `undefined variable` on every road. A pre-existing parameter, `local`
or module binding is restored. See the scope notes below.

**Status:** Enforced — `tools/road_diff.py` and `tests/roads/`, `tests/test_import.eigs`,
`tests/test_import_errors.eigs` (parse-error surfacing for `import` /
`load_file` / `eval`) (stdlib + user modules,
namespacing, `_` privacy, missing-module error),
`tests/test_module_live_view.eigs` (#1057: live-view reads and writes,
container state unchanged, privacy, enumeration, module cache, nested
imports, load_file/eval roads unchanged), docs/SPEC.md Modules
examples (executed by the suite).

## Numbers

**Promise:**
- One surface type, `num`, with exact signed int64 and IEEE-754 double
  kinds. `num_type of` gives `"int"` or `"float"`, or null for a non-number.
  Decimal integer literals within int64 are ints. A point or exponent
  produces a float, as does decimal overflow. Hex literals below 2^64
  give signed two's-complement ints. At 2^64 and above, a hex literal is
  a parse error and `num of` raises `value` for the same text.
  Int `+ - *` raise `value` on overflow; unary minus and `abs` raise at
  INT64_MIN. Mixed arithmetic converts to float; cross-kind comparison is exact.
  Float integer exactness ends at 2^53.
- Float results follow IEEE 754 by default: overflow gives infinity;
  `1 / 0` gives `inf`, `0.0 / 0` and float `% 0` give NaN, `sqrt of -1`
  and out-of-domain `asin`/`acos` give NaN, `log of 0` and `log1p of -1` give `-inf`,
  and `log1p` below -1 gives NaN.
  There is no `1e308` clamp. Int `// 0` and `% 0` still raise `value`.
  See [Argument guards and arithmetic traps](SPEC.md#argument-guards-and-arithmetic-traps) for the three `EIGS_STRICT` states.
- **Arithmetic status is sticky.** `math_flags of null` reports `overflow`
  when an arithmetic result is infinite and `invalid` when it is NaN.
  These flags remain set for the state's lifetime; later finite arithmetic
  does not clear them.

  ```eigenscript fragment risky='(vs) => vs[0]' xs=[1,2]
  result is risky of xs
  if (math_flags of null).overflow:
      print of "an infinite arithmetic result occurred"
  ```

  Buffer kernels such as `matmul` may retain raw non-finite work data.
  Scalar buffer extraction and reductions keep their declared finite-only
  readers and refuse stored non-finite cells with `value` in every strict
  mode (R1.6z-D1). Structural equality, including observer snapshots,
  compares stored IEEE values: NaN is unequal to itself, also through
  container structure, without mutation, errors or math-flag writes.
- **Floating arithmetic is not associative.** `(1e300 * 1e300) / 1e300`
  gives `inf`; `1e300 * (1e300 / 1e300)` gives `1e300`. The first overflow
  remains visible in both the result and the sticky `overflow` flag.
- Ints print exact decimal digits. For floats, `str of` produces the shortest
  round-trip representation, including `.0` for integral floats and signed
  zero. `num of` and JSON decoders preserve integer text within int64 exactly;
  a decimal point or exponent selects a float (N10, N14).
- **Every producer of number text obeys that same rule** — `str of`,
  `json_encode`, `json_build`, `json_path`, and the SIGUSR1 observer dump
  all share one implementation (`eigs_num_text`), so a JSON round-trip
  returns the same double and `json_encode of x` equals `str of x` for
  every finite float; a non-finite float raises `value` (N13) (#875).
- `%` uses floor modulo: a nonzero remainder follows the divisor's sign
  (`-7 % 3 == 2`). `//` is floor division; `/` always returns a float (N4).

**Status:** Enforced — `tests/test_number_format.eigs`,
`tests/test_numeric_guard.eigs` (NG20–NG30 cover the flags),
`tests/test_json_roundtrip.eigs`.

## Strings

**Promise:** A string is a sequence of **bytes**, not Unicode codepoints.
- `len` returns the **byte** count (`len of "café"` is 5, not 4).
- Indexing `s[i]` returns the one-byte string at byte offset `i`; all string
  builtins (`split`, `index_of`, `substr`, `contains`, `upper`/`lower`, …)
  operate bytewise. A multi-byte UTF-8 sequence is therefore split by
  byte-offset operations — this is the documented consequence of the byte
  model, not a bug.
- Strings are immutable; comparison (`==`, `<`) is bytewise.
- String literals and f-strings recognize `\n`, `\t`, `\r`, `\\` and `\"`.
  `\xNN` inserts one byte from two hexadecimal digits. `\u{X...}` inserts
  the UTF-8 encoding of a Unicode scalar value written in hexadecimal.
  Malformed escapes, surrogates (U+D800 through U+DFFF) and values above
  U+10FFFF are lex errors. Strings cannot hold a NUL byte, so `\0`, `\x00`
  and `\u{0}` are lex errors too. F-strings also recognize `\{` and `\}`
  for literal braces. Unknown escapes are lex errors.

Unicode-correct length, indexing, and iteration are intentionally **out of
core scope**: they are an O(n) walk or a per-string index cache, a poor trade
for the runtime's targets. They may be added later as **opt-in helpers**
(e.g. `utf8_len`, `utf8_chars`) — purely additive, so this promise does not
foreclose them.

**Status:** Enforced — `builtin_len` (byte count) and the string index paths
in `builtins.c` / `vm.c`.

## Bitwise — `&` `|` `^` `<<` `>>` `~`

**Promise:** Bitwise operators (and the `bit_and` / `bit_or` / `bit_xor` /
`bit_not` / `bit_shl` / `bit_shr` builtins) operate on **64-bit** two's-complement
integers. Every operand, the shift count included, must be an **exact integer in
`[-2^63, 2^63)`**; a fractional operand (`1.5 | 0`, `1 << 0.5`) or one outside
that range (`1e30 | 0`, `9223372036854775808 | 0`) raises a catchable `value` error ("number
has no integer representation"). This is Lua 5.4's rule (reference manual
§3.4.3); operand conversion never truncates or wraps. Results are exact ints.
`-9223372036854775808 | 0` is valid. Shifts follow Lua 5.4: a count outside
`(-64,64)` gives zero, a negative count shifts in the opposite direction,
and right shifts zero-fill (`1 << 64` is `0`; `-1 >> 1` is `9223372036854775807`). The
infix operators and the `bit_*` builtins agree bit-for-bit on the same operands —
they were once a divergent `int32` implementation (`0xEDB88320`, CRC-32's
polynomial, was the first casualty). Non-numeric operands **raise** a runtime
error — they are not silently treated as `0`. This is the same strict error model
the arithmetic operators use; it makes the **Errors** promise ("type-mismatched
operator … raises") hold for *every* operator with no exceptions.

**Status:** Enforced — `tests/test_bitwise.eigs` (builtin == infix parity across
the high-bit range and out-of-range shift counts; a `value` raise for every
non-integer operand form, including hot functions and loops),
`num_to_i64_exact` in `eigenscript.h`, `INT_BINOP_R` / `CASE(BNOT)` in `vm.c`,
`bit_*` builtins in `builtins.c`, and `eigs_bit_shift` in `eigenscript.h`.
The JIT scanner and leaf evaluator refuse bitwise opcodes during round 1;
the interpreter executes them with these same rules.

## Truthiness

**Promise:** Falsy values are `0`, `false`, `""`, `[]`, `{}`, `null`, an empty
buffer and an empty text builder. Everything else is truthy (including
functions).

**Status:** Enforced — `tests/test_coverage_v2.eigs` (CV2-87/88).

## Scope & binding

**Promise:**
- Lexical scope. Functions capture their defining environment (closures).
- For-loop variables are block-scoped — they do not leak after the loop,
  and each iteration binds a fresh variable (so closures created in a loop
  capture distinct values). Inside a function, a binder whose name was
  already bound (a parameter, a `local`, an earlier assignment) has that
  earlier value again after the loop (#1064). A binder whose name had NO
  prior binding is loop-scoped in a function exactly as at module scope:
  reading it after the loop is an `undefined variable` error (#1105), and a
  later plain assignment to the name creates a fresh binding. One rule,
  every scope, every road (main, `load_file`, `import`).
- Name resolution walks the scope chain; an unresolved name is a fatal
  runtime error.
- Functions resolve referenced names at call time (late binding), so
  mutual recursion works regardless of definition order; but a *top-level*
  call must follow the definition in source order.

**Status:** Enforced — `tests/test_closures.eigs`,
`tests/test_scope_semantics.eigs`.

## Evaluation

**Promise:** `and` / `or` short-circuit and return the deciding operand
(`5 and 3 == 3`, `0 or 7 == 7`).

**Status:** Enforced.

## Mutability & aliasing

**Promise:** Assignment binds a reference, it does not copy. Lists and
dicts are reference types: after `b is a`, mutating `b` (e.g. `b[0] is 9`)
also changes `a`. Numbers and strings are immutable, so sharing them is
unobservable. To get an independent copy, copy explicitly.

**Status:** Enforced (behavior) — `tests/test_call_semantics.eigs`.

## Function calls & argument unpacking

**Promise (#405):** brackets after `of` are an **argument list**;
parentheses are **one argument**. A bare literal list `[...]` after `of`
is the call's argument list at *every* count — its elements bind to the
callee's parameters in order:
- `f of []` — **zero** arguments (every default fires).
- `f of [x]` — **one** argument: the *element* `x`, not the list `[x]`.
  So `one of [7]` binds `a = 7`.
- `f of [a, b]` — **two** arguments. So `momentum of [2, 3]` passes
  `m = 2, v = 3`.
- **Extra elements raise (#974):** on a callee with 2+ parameters, passing
  more elements than it has parameters is a runtime error, not a silent
  truncation — `two of [1, 2, 99]` against `define two(a, b)` raises a
  catchable `value`-kind error at the call site (`call passes 3 arguments
  but the callee takes 2`), in the interpreter and the JIT alike, and
  across module boundaries. Lint `W022` flags the same-file case earlier,
  at `--lint` time.
- Parameters with no matching element take their default, else `null`.
  Under-arity stays silent; #974 changed the over-arity half only.
- **Arity-1 carve-out:** the elements-bind-in-order rule above assumes
  a callee with 2+ parameters. A 1-parameter, non-defaulted callee has
  only one slot, so a 2+-element list doesn't distribute into it — and it
  neither raises nor binds just the first element, because the over-arity
  rule above is scoped to callees with 2+ parameters. The whole list
  re-collects and binds to that one parameter: for `define one(a)`,
  `one of [3, 4]` binds
  `a = [3, 4]`, not `a = 3`. This is what keeps `len of [1, 2]`
  returning `2` and `print of [1, 2]` printing the list. The `f of []`
  half of this same exception — an empty list still binds `a = []`
  rather than firing a zero-arg default — is covered under Default
  parameter values below.
- **Parentheses always mean one argument** (issue #355). To pass a literal
  list *whole*, parenthesise it: `f of ([a, b])` binds the list `[a, b]`
  to the first parameter, and `f of ([7])` binds the one-element list
  `[7]`. `f of (x)` is likewise always a one-argument call binding `x` to
  the first parameter (later params take defaults or `null`); `f of x` is
  the same one-argument form when `x` isn't a bare list literal.
- A list held in a **variable** never spreads: `xs is [1,2,3]; f of xs`
  binds the whole list to the first parameter (only a *literal* bracket at
  the call site is an argument list). So `mean of [1,2,3,4]` passes the
  four elements to a 4-param `mean`, while `mean of xs` passes the list
  whole — pass `(...)` or a variable when you mean "one list argument."

Lint **W017** flags the bare 1-element form `f of [x]` as ambiguous-looking
(pre-#405 it bound the list; now it binds the element) — write `f of (x)`
for one scalar arg or `f of ([x])` for one list arg.

**Status:** Enforced — `tests/test_call_semantics.eigs`. (This is the #405
model; before #405 a length-1 literal list bound as the whole list and
`f of []`/`f of [x, y]` were the only spreading forms — see the CHANGELOG
for #405/#153.)

## Default parameter values (0.13.0)

**Promise:** A parameter may carry a default expression: `define f(a, b is expr) as: ...`.
- Defaults are **trailing-only** — once a parameter has a default, every
  following parameter must also have one. `define f(a is 1, b)` is a
  parse error.
- The default expression is **re-evaluated on every call** that omits
  the argument (no shared mutable-default footgun).
- A default expression can reference any earlier parameter in the same
  signature, as well as any name visible in the enclosing scope at
  call time. Earlier-param references resolve against the values just
  bound for *this* call.
- `null` passed explicitly is a real argument — defaults **do not**
  fire for it. To request the default, call with fewer arguments. For
  a single-parameter function with a default, write `f of []` to call
  with zero args (since `f of null` would bind `null`).
- Lambdas (`(x) => expr`) do **not** support defaults.
- **Resolved footgun (issue #153, fixed by #405):** a bare `f of [x]`
  now binds the *element* `x` as one argument (see the argument-unpacking
  section above), so bracketed recursion on a defaulted function works:
  `define fib(n, memo is 0)` with `fib of [n - 1]` binds `n = n - 1` and
  lets `memo` default — no "compare list and num". Before #405 the
  length-1 literal bound the whole list `[x]`, which surprised such calls;
  lint **W017** still flags the bare 1-element form as ambiguous-looking,
  so prefer `f of (x)` for one scalar arg.
- **Behavior change in 0.13.0 (issue #154):** `f of []` now lowers to
  a **zero-arg call** for every callee arity. On a multi-param
  function `g(a, b)` it binds `a = null, b = null` (matches the
  contract's "missing parameters are `null`"); on `g(a, b is 100)`
  the `b`-default fires and it binds `a = null, b = 100` (per #158,
  see below). Prior to 0.13.0 the empty-list literal was treated like
  any other single list argument and bound `a = [], b = null`.
  Single-param non-defaulted callees are preserved by a compile-time
  special case (`one of []` still binds `a = []` there) so existing
  code that did `f of []` to pass an empty list to a 1-arg function
  keeps working.
- **Defaults fire whenever the slot is unsupplied (issue #158):**
  An underfed call binds every supplied positional slot, then fires
  the default expression for any defaulted slot the caller skipped —
  even when `argc < first_default`. So `define f(a, b, c is 1); f of
  5` binds `a = 5, b = null, c = 1`; `f of []` binds `a = null, b =
  null, c = 1`. Prior to the fix, defaults only fired when `argc >=
  first_default`, so an underfed call below that threshold silently
  left the defaulted tail `null`.

**Status:** Enforced — `tests/test_default_params.eigs`.

## Destructuring assignment (0.13.0)

**Promise:** `[a, b, c] is rhs` evaluates `rhs` once, requires it to be
a list of length exactly 3, and binds `a` `b` `c` to its elements in
order.
- **Length is strict:** mismatch raises a runtime error. No
  truncation, no padding with `null`, no clamping. Matches the same
  decision as out-of-range indexing.
- **Type is strict:** the RHS must be a list. A non-list (number,
  string, dict, buffer, null) raises. To convert, do it explicitly
  before the destructure.
- **RHS evaluated exactly once:** side effects fire once and the
  result is unpacked. So `[a, b] is mkpair of null` calls `mkpair`
  once even though two names are bound.
- **Swap works:** `[a, b] is [b, a]` builds the RHS list first, then
  unpacks — so the two reads happen before either write.
- **Plain identifiers only (v1):** the LHS is `[ IDENT (, IDENT)* ]`.
  Nested patterns (`[a, [b, c]] is ...`), index/field targets
  (`[items[0], obj.field] is ...`), and rest patterns (`[a, *rest]`)
  are not supported yet; ambient-list-literal expressions still
  parse as expressions (lookahead requires the trailing `]` to be
  followed by `is`).

**Status:** Enforced — `tests/test_destructuring.eigs`.

## Streaming subprocess I/O (removed in #1677)

The former streaming child-process surface was removed in #1677 because no
ecosystem consumer used it. `exec_capture` remains the supported all-at-once
subprocess interface; the removed streaming contract has no executable test.

## Operator precedence

From lowest (binds loosest) to highest (binds tightest):

| Level | Operators | Notes |
|------:|-----------|-------|
| 1 | `\|>` | pipe |
| 2 | `or` | |
| 3 | `and` | |
| 4 | `not` | prefix logical negation; right-associative |
| 5 | `==` `!=` `<` `>` `<=` `>=` | comparison |
| 6 | `\|` | bitwise OR |
| 7 | `^` | bitwise XOR |
| 8 | `&` | bitwise AND |
| 9 | `<<` `>>` | shift |
| 10 | `+` `-` | |
| 11 | `*` `/` `%` | |
| 12 | `-` `~` | unary (prefix) |
| 13 | `of` | function application |
| 14 | `[]` `.` `( )` | indexing, field access, grouping |

Three consequences worth knowing:
- **Comparisons bind tighter than `not`.** `not 1 < 2` is `not (1 < 2)`.
  Arithmetic unary `-` and bitwise unary `~` bind tightly; `not` is below `of`,
  so `f of not x` is a parse error and must be written `f of (not x)`.
- **Bitwise binds tighter than comparison** (unlike C). `x & mask == 0`
  parses as `(x & mask) == 0` — the intended reading, avoiding C's classic
  footgun.
- **`of` binds tighter than arithmetic.** `len of xs - 1` is
  `(len of xs) - 1`; `sqrt of x + 1` is `(sqrt of x) + 1`. Parenthesize
  the argument when it's an expression: `sqrt of (x + 1)`.

**Status:** Enforced (parser). Binary operators are left-associative;
unary and `of` are right-associative.

## Indexing — `[ ]`

**Promise (decision):** An index must be an integer in `[-length, length)`.
- Negative indices count from the end: `a[-1]` is the last element,
  `a[-len of a]` is the first. Resolution is `i + len` *before* the
  bounds check, matching Python and Ruby.
- Out-of-range indices (including too-negative, e.g. `a[-(len+1)]`)
  raise a runtime error.
- A non-integer index **raises** (`a[1.5]` → error). Integer-valued doubles
  are accepted (`a[2.0]` works), since ints and floats share the numeric surface type;
  but a fractional value is never silently truncated. Because `/` always
  yields a double, a division-derived index that may be fractional must be collapsed explicitly —
  `a[floor of ((lo + hi) / 2)]` — which keeps the rounding decision in the
  programmer's hands. A value that is fractional only through float drift
  (`2.9999998`) also raises, surfacing the sloppy arithmetic rather than
  mis-indexing.
- An exact int64 subscript or dispatch key outside the runtime's C `int`
  index representation raises `index_range`, like other out-of-bounds indices;
  it is not misdiagnosed as fractional. A float must first satisfy Phase 2's
  exact int64 conversion rule. Slice-bound and trace-line readers retain their
  explicit representability checks: an int outside their C `int` domain raises
  `value` before any narrowing.

**Status:** Enforced — `tests/test_trycatch.eigs`; `vm_index_is_int` guards
every dynamic index site in `OP_INDEX_GET`/`OP_INDEX_SET` and
`jit_helper_index_get` in `vm.c`.

**Slicing — `a[start:end]`, half-open with defaults and negatives.**
- **Slices** are half-open `a[start:end)`, with defaults `a[start:]`
  (end = len), `a[:end]` (start = 0), `a[:]` (the whole sequence).
- **Slice bounds are positions between elements**, so the valid range is
  `0 <= start <= end <= len` (note `<=` on the upper end): `a[len:]` and
  `a[len:len]` are legal and yield an empty slice — even though the bare
  index `a[len]` raises.
- **Out-of-range slice bounds raise** (they do not clamp), consistent with
  the single-index rule and with Rust/Go; only the coercion-happy languages
  (Python/JS) clamp. Write `min of [end, len of a]` for explicit clamping.
- Negatives resolve to absolute positions first (same rule as single
  indexing), then the `0 <= start <= end <= len` check applies.
- **The slice is an independent copy** — mutating the slice does not
  alias the source (and vice versa). Applies to lists, strings (which
  are immutable anyway), and buffers.

**Status:** Enforced — `tests/test_slicing.eigs`; `OP_SLICE_GET` in
`vm.c` for `VAL_LIST` / `VAL_STR` / `VAL_BUFFER`.

**Dict access — missing key returns `null` (deliberate, not an error).**
A missing dict key (`d["k"]`) or field (`d.k`) evaluates to `null`, on
purpose: a missing key is a *lookup miss*, not a logic error. This is
distinct from out-of-range **list** indexing, which raises — an out-of-range
list index is a logic error. Both forms of dict access (`d.k` and `d["k"]`)
agree. Use `has_key of [d, "k"]` to test membership when `null` is itself a
valid stored value.

That rationale covers a **dict**. It does not cover `null`, which is not a
dict — so `null.k` and `null["k"]` **raise**, like field access on any other
non-dict (#872). This is what keeps a typo'd path from propagating: `d.mising`
is `null` at the miss, and walking through it (`d.mising.deeper`) fails
*there* rather than yielding `null` through arbitrary depth and surfacing
somewhere unrelated, or nowhere.

**Status:** Enforced — `tests/test_dict.eigs` (incl. the null-receiver
cases), `OP_DOT_GET` / `OP_INDEX_GET` in `vm.c`.

## Statistics convention (library)

**Promise:** `variance` / `std_dev` are **population** statistics (÷N).
`variance_sample` / `std_dev_sample` are the sample estimators with
Bessel's correction (÷N−1).

**Status:** Enforced — `tests/test_stem_accuracy.eigs`, `lib/stats.eigs`.

## Capabilities declined for the core

- **Proper tail calls.** EigenLua programs that rely on unbounded tail
  recursion can reach EigenScript's call-frame limit. Of Lua, Python, Node.js,
  Go and Rust, only Lua guarantees proper tail calls. EigenScript keeps
  ordinary call frames even in tail position. A loop uses constant stack
  space. [VM frame limit (#1635)](https://github.com/InauguralSystems/EigenScript/issues/1635)
- **Error handlers on the failing stack.** EigenScript unwinds to `catch`
  before running the handler, as Python and Node.js do. Lua's `xpcall`
  message handler and Go's deferred `recover` can inspect the failing stack.
  A stack overflow can leave too little room to run such a handler. EigenLua
  can use the caught runtime error's `kind`, `message`, `file` and `line`
  after unwinding. [Errors](#errors)
- **Fast Fourier transform (FFT).** For phugoid's spectral analysis, an FFT
  belongs in a numerical package over the tensor builtins. Python, Go, Rust,
  Lua and Node.js all leave FFTs to packages. NumPy, Gonum and RustFFT are
  examples.
- **ZIP archive reader.** Python and Go ship ZIP readers in their standard
  libraries. Lua, Rust and Node.js leave them to packages. EigenScript keeps
  archive parsing in EigenScript to avoid adding a hand-written C parser
  for untrusted input. For XLSX, eigen-sheet's `_unzip` reads the archive
  and calls `inflate` for DEFLATE compression (`make zlib`). A reusable
  ZIP package can follow the [eigs-package-template](https://github.com/InauguralSystems/eigs-package-template).

---

## How to use this document

1. Before implementing a feature, write its promise here and pick its
   answer deliberately — borrow the conventional answer unless you have a
   reason not to.
2. Write the contract test (`tests/test_*.eigs`) that pins the promise,
   then make the implementation satisfy it.
3. Keep the **status** honest. A row marked Enforced must have a passing
   test; a gap is marked Planned, never hidden.

The point isn't to memorize language theory — it's that writing the
contract down forces you to notice the decisions you haven't made yet.
