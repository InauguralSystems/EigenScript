# EigenScript Diagnostics

EigenScript reports errors with source line numbers and consistent
formatting. This document defines the error contract. The behaviors
here are enforced by the suite (`run_all_tests.sh` EM1–EM30 and
`examples/errors/`).

## Error Categories

| Category | Format | Exit Code | Behavior |
|----------|--------|-----------|----------|
| Syntax error | `Syntax error line N: ...` | 1 | Tokenizer problem. Accumulates all errors, aborts before execution. |
| Parse error | `Parse error line N: ...` | 1 | Parser problem. Accumulates all errors, aborts before execution. |
| Compile error | `Compile error line N: ...` | 1 | Bytecode-generation problem — a construct that parses but cannot be compiled. Accumulates, aborts before execution (see below). |
| Runtime error (uncaught) | `Error file:N: ...` + stack trace | 1 | Type mismatch, undefined variable, index out of bounds, non-callable, uncaught `throw`. Prints to stderr and **halts** — no statement after the error runs. |
| Runtime error (caught) | `{kind, message, file, line}` dict bound to the `catch` variable | — | Recoverable with `try`/`catch`; execution continues in the handler. `kind` is from the closed set below. |
| Warning | `Warning line N: ...` | 0 | Recoverable diagnostic. Prints to stderr and continues execution; IEEE float results are values, not warnings. |
| Assertion | `Error file:N: ASSERT FAIL: ...` | 1 | `assert` failure — an ordinary runtime error with kind `assert` (catchable). |

Parse errors prevent execution entirely — the program never runs if
parsing fails. Warnings allow execution to continue; **uncaught runtime
errors do not** — they halt with exit 1 so scripts fail loudly for
callers, Makefiles, and CI.

### Compile errors

A compile error is a program that *parses* and still cannot be turned into
bytecode. Like parse errors they abort before anything runs, and the program's
exit line is a count — `N compile error(s) — aborting` — after the individual
diagnostics:

| Message | Cause |
|---|---|
| `'break' outside a loop` / `'continue' outside a loop` | Loop-control statement with no enclosing loop (they used to be silent no-ops). |
| `'try' nested more than N deep` | The per-frame handler stack is bounded. |
| `'when <n>' requires a variable name` | The occurrence qualifier addresses a binding's history, so its operand must be a name. |
| `'<word> is ...' is an interrogative, not an assignment` | A question word cannot be assigned with `is`, and the statement's result is discarded (#869). |
| `constant pool exceeds 65536 entries in one chunk` | The pool index is a u16. Split the unit. |
| `expression nesting too deep to compile (limit N)` | The compiler bounds recursive descent at 128 nodes. Flat conditional chains and successive calls in the last argument of an argument list use iterative emission. **An f-string costs about two levels per interpolation** — the lexer desugars it into a `+` chain — so a long one reaches the limit with nothing nested-looking in the source. Split the expression (#912). |
| `bytecode loop offset too large` | A loop body whose back-edge does not fit a u16 operand. |

Each is reported once per compile even where the underlying guard trips
repeatedly, so the count on the final line can exceed the number of distinct
messages.

`--lint` reaches this stage too (#927): it compiles the unit and throws the
bytecode away, so a file the compiler refuses fails lint as `E004` instead of
reporting `no issues found`. Compiling is not running — `import` and
`load_file` are executed by the VM — so lint still never runs the program.

## Stack traces

An uncaught runtime error (or uncaught `throw`) prints, to stderr: the
error line, a one-line source excerpt with a `^` caret under the
offending column (#407 residual — same format as parse errors), then
the call stack — every frame between the failure and the top level,
innermost first:

```
Error app.eigs:6: index 99 out of range (list length 2)
     6 | v is items[99]
       |           ^
  at inner (lib/items.eigs:6)
  at middle (app.eigs:8)
  at <module> (app.eigs:9)
```

The excerpt block is additive to the source-bearing header and frames. The
caret is suppressed (message + trace only)
when the failing position can't be attributed confidently — e.g. inside
JIT-compiled loops or when the unit's source isn't available.

Caught errors print nothing; the handler decides.

## Machine-readable ordinary-run errors

Ordinary file and `-e` runs opt into machine-readable errors with `--json`,
the same flag spelling used by `--lint --json`. Place it before the program:
`eigenscript --json app.eigs` or `eigenscript --json -e 'source'`. This mode
covers parse, compile and uncaught runtime errors. The runtime writes exactly
one JSON object to stderr, followed by a newline, and the process still exits
with status 1. Lines the program itself writes with `eprint` share stderr with
it: on one thread they come before the object, which is then the last line of
stderr. Without the flag, the human diagnostic is unchanged. Program output
remains on stdout.

Schema version 1 has these fields (the names shared with lint JSON retain the
same meanings):

| field | type | meaning |
|---|---|---|
| `version` | integer | Schema version; currently `1`. |
| `code` | string | Stable diagnostic discriminator: a parse `E` code such as `E002`, the compile code `E004`, or the closed runtime-error kind such as `index_range`. |
| `kind` | string | Diagnostic phase: `parse`, `compile` or `runtime`. |
| `message` | string | Location-free error message. |
| `file` | string | Source identity (`<eval>` for `-e`). |
| `line` | integer | 1-based source line, or 0 when unavailable. |
| `column` | integer | 1-based byte column, or 0 when unavailable. |
| `span` | integer | Source span in bytes, or 0 when unavailable. |
| `frames` | array | Runtime call frames, innermost first; each has `file`, 1-based `line` (or 0), and `function`. Parse and compile errors use an empty array. |

A top-level compile failure reports the first recorded compiler diagnostic.
A failed compile within `eval`, `load_file` or `import` raises a catchable
runtime error at the caller. If uncaught, its object has `kind` equal to
`runtime` and `code` equal to `parse`.

There is deliberately no cause-chain member; a later schema version can add
one without reserving a placeholder. Every string is JSON-escaped through the
same UTF-8-safe chokepoint as lint JSON: quotes and control characters are
escaped, malformed bytes become U+FFFD, and the complete stderr object is
accepted by `python3 -m json.tool`.

For example, this source is an executable documentation fixture:

```eigenscript fragment
try:
    items is [1]
    print of items[9]
catch documented_error:
    documented_error is documented_error
```

Running it with `--json` produces an object of this shape (the path is
illustrative):

```json
{"version":1,"code":"index_range","kind":"runtime","message":"index 9 out of range (list length 1)","file":"app.eigs","line":2,"column":15,"span":1,"frames":[{"file":"app.eigs","line":2,"function":"<module>"}]}
```

An error inside a function includes all live frames:

```eigenscript fragment
define fail() as:
    throw of "bad\" input\nnow"
try:
    fail of null
catch documented_error:
    documented_error is documented_error
```

```json
{"version":1,"code":"user","kind":"runtime","message":"bad\" input\nnow","file":"app.eigs","line":2,"column":11,"span":1,"frames":[{"file":"app.eigs","line":2,"function":"fail"},{"file":"app.eigs","line":3,"function":"<module>"}]}
```

`exit of N` is requested control flow, not an error. With `--json` it exits
with status N and emits no diagnostic JSON (and no stderr output merely due to
the exit).

## What `catch` binds

- A **built-in runtime error** binds a `{kind, message, file, line}` dict
  (#406): `kind` from the closed vocabulary below, `message` without a
  location prefix (`"cannot apply '-' to list and num"`),
  `file` equal to the compiled source identity, and `line` 1-based. File inputs
  retain the loader path; eval, stdin, and unnamed embedding inputs use
  `<eval>`, `<stdin>`, and `<embed>`; sandbox-synthesized errors use
  `<sandbox>`, and the browser playground uses `<playground>`. The message remains byte-compatible with
  earlier releases. Discriminate on `kind`, never on message text —
  messages are wording, kinds are contract.
- A **thrown value** binds unchanged: `throw of {"kind": "validation"}`
  gives the catch variable that dict — match on fields instead of
  substring-searching a message. Thrown strings bind as strings.

## Runtime error kinds (closed set)

Every built-in runtime error carries exactly one kind. The set is
CLOSED by design — the same instinct as the closed trajectory
vocabulary. Extending it is a SPEC + DIAGNOSTICS change, not a
patch-release tweak. (`ErrKind` in `src/eigenscript.h`; the strings
below are the contract.)

| kind | meaning | examples |
|------|---------|----------|
| `undefined_name` | no binding for a name | `undefined variable 'x'` |
| `type_mismatch` | operation/argument of the wrong type | `cannot apply '-' to list and num`, `bit_not expects a number` |
| `value` | right type, unacceptable value | `index must be an integer, got 1.5`, `chr of 0`, `send: invalid channel`, `thread_join: thread handle 1 has already been joined`, `store_get: store handle 1 has already been closed`, `store_get: stale store handle (slot 1 no longer holds the store this handle names)`, `recv: stale channel handle (slot 1 no longer holds the channel this handle names)`, `recv: handle 1 is not a channel handle` |
| `index_range` | index, dispatch key, or slice outside bounds (including an integral number outside the runtime index representation) | `index 10 out of range (list length 3)` |
| `parse` | runtime-surfaced parse/compile failure | `eval: parse error in code string`, `import: parse errors in 'm'` |
| `io` | the outside world failed | `import: cannot read 'm'`, `store_open: 'w.store': Permission denied`, thread-create failure, `db: query failed: ERROR:  relation "orders" does not exist` |
| `limit` | engine resource cap hit | `call stack overflow`, `store_put: record too large`, route table full, `spawn: handle table full (max 255 live threads/channels/tasks/sockets)` |
| `sandbox` | sandbox policy denial or budget | `blocked in sandbox`, `sandbox memory budget exceeded` |
| `interrupt` | host-requested abort (`eigs_abort`) | `aborted` |
| `assert` | `assert` builtin failure | `ASSERT FAIL: ...` |
| `deadlock` | #408 all cooperative tasks blocked, none runnable | `all tasks are blocked — deadlock` |
| `internal` | VM invariant broke — report it | `unknown opcode`, `SET_LOCAL slot out of range` |

`throw` stamps kind `user` for host/embed introspection
(`eigs_last_error_kind`), but a catch never sees it — the thrown value
itself binds. `sandbox_run` reports failures with the same shape: its
result dict gains `"error": {kind, message, file, line}` when `ok` is 0.

## Exit Codes

| Situation | Exit Code |
|-----------|-----------|
| Successful execution | 0 |
| File not found | 1 |
| Syntax / parse errors | 1 |
| Compile errors | 1 |
| Uncaught runtime error or `throw` | 1 |
| Unjoined task dies of an uncaught error (fire-and-forget) | 1 |
| Assertion failure | 1 |
| Errors caught by `try`/`catch` | 0 |
| Warnings only | 0 |

## Examples

### Parse error — aborts before execution
```
$ cat bad.eigs
if x > 0
    print of x

$ eigenscript bad.eigs
Parse error line 1:9: expected ':', got newline
     1 | if x > 0
       |         ^
1 parse error(s) — aborting
$ echo $?
1
```

Column-carrying parse errors print a one-line source excerpt with a caret
under the offending column (#407). The excerpt lines are additive — the
`Parse error line N:C: ...` message itself is byte-unchanged, so tools that
match on it keep working. A deep-nesting cap records the current token's
column for `--lint --json` and the LSP (#1342); the human line still prints
the message only, with no caret. Size-limit errors print the message only.

### Uncaught runtime error — halts with a trace
```
$ cat type_err.eigs
x is [1, 2, 3]
y is x - 5
print of "reached"

$ eigenscript type_err.eigs
Error type_err.eigs:2: cannot apply '-' to list and num
     2 | y is x - 5
       |        ^
  at <module> (type_err.eigs:2)
$ echo $?
1
```
(`"reached"` does **not** print.)

### Caught runtime error — execution continues
```
$ cat caught.eigs
try:
    y is [1] - 5
catch e:
    print of "recovered"
print of "reached"

$ eigenscript caught.eigs
recovered
reached
$ echo $?
0
```

### IEEE float result — continues without a warning
```
$ cat div_zero.eigs
result is 10 / 0
print of result

$ eigenscript div_zero.eigs
inf
$ echo $?
0
```

## Runtime Error Types

| Error | Trigger | Example |
|-------|---------|---------|
| `cannot apply 'OP' to T1 and T2` | Binary operator on incompatible types | `[1,2] - 5` |
| `undefined variable 'NAME'` | Using a name that hasn't been assigned | `print of x` (never defined) |
| `index N out of range (list length M)` | List/string/buffer index outside bounds | `items[10]` on a 3-element list |
| `index must be an integer, got X` | Fractional index (use `floor of`), or a non-finite one, which `X` names as `print of` spells it: `nan`, `inf`, `-inf` | `items[2.5]` |
| `'for' requires a list, got T` | For loop over non-list value | `for i in 42:` |
| `cannot call T (not a function)` | Using `of` with a non-function | `5 of 10` |
| `cannot negate T` | Unary minus on non-number | `-"hello"` |
| `cannot index T` | Indexing a non-list/non-string | `42[0]` |
| `import: module 'M' not found (tried lib/M.eigs and M.eigs)` | Missing stdlib/user module | `import nope` |
| `division by zero` | Integer floor division by zero | `10 // 0` (catchable `value` error) |

Float overflow and invalid math domains produce IEEE infinity or NaN by
default. `EIGS_STRICT=1` makes non-finite arithmetic results catchable `value`
errors. Integer overflow and integer `// 0`/`% 0` still raise in every mode.

## Builtin Errors

Builtin functions report errors without line numbers (the error is in the
builtin's domain, not at a specific source location):

```
Type error: json_decode requires a string, got num
load_file: cannot read 'missing.eigs'
```

## Informational Messages

Diagnostic messages use bracketed prefixes and are not errors. They are
**off by default** (#560 — a shipped CLI must be able to keep stderr clean;
no successful builtin announces itself). Set `EIGS_VERBOSE_LOAD=1` to enable
the `load_file` banner during development:

```
[load_file] Loading lib/math.eigs (1301 bytes)
```

## Diagnostic codes

Every diagnostic has a **stable code** so tools can match on it without
substring-parsing the human message. The code namespace is a contract:
a code's meaning never changes, and retired codes are not reused.

| Code | Severity | Meaning |
|------|----------|---------|
| `E000` | error | File cannot be read (lint). |
| `E001` | error | *Reserved* — tokenizer/syntax error. Not currently emitted: lexer-level failures surface through the parser as `E002`. The code is held so `E002` keeps its meaning if a distinct tokenizer diagnostic is added later. |
| `E002` | error | Parse error (parser). `--lint --json` reports the first one. |
| `E003` | error | Undefined name — **no binding on any path** (#404). A name is read somewhere but bound nowhere: not by any assignment in any scope, not a parameter/binder (function/lambda params, `for`/comprehension variables, `catch` names, list-pattern names, `import` module names), not a builtin, and not a top-level name of a file pulled in by a literal `load_file` (resolved with the runtime's own resolution chain, transitively). The runtime raises `undefined variable` the moment such a path executes; `E003` surfaces it statically, including on cold branches. See "Name resolution (`E003`)" below for the exact model and escapes. |
| `E004` | error | Compile error — the file parses and still cannot be turned into bytecode (`break` outside a loop, an expression past the nesting limit, a constant pool past 65536; the full set is under **Compile errors** above). `--lint` compiles the unit and discards the chunk, so a green lint means *at minimum* that the file builds (#927); `--lint --json` reports the first compile error. Not suppressible, like `E002`: an allow-list applies to lint findings, not to a file the compiler refuses. |
| `E005` | error | Reserved observer form misuse: `report` / `report_value` used as a binding or first-class value, or given a non-identifier operand. Emitted by the parser at the offending word, before any statement in that source unit runs; `--lint --json` and LSP preserve this code and token location. Not suppressible. Use `report of x` / `report_value of x` (parentheses around `x` allowed); assign expressions to a variable first. |
| `E006` | error | Reserved runtime-name binding: a source identifier of the form `__name__` was used in a binding position. Emitted by the parser on the name token; reads of runtime-synthesized names remain legal. |
| `E100` | error | Uncaught runtime error (category code; see note below). |
| `W001` | warning | Unused variable. |
| `W002` | warning | Unused function parameter. |
| `W003` | warning | Unreachable code after `return`. |
| `W004` | warning | Empty `if` block. |
| `W005` | warning | Empty loop block. |
| `W006` | warning | Empty `for` block. |
| `W007` | warning | Empty function body. |
| `W008` | warning | Empty `try` block. |
| `W009` | warning | Empty `catch` block. |
| `W010` | warning | Duplicate dict key. |
| `W011` | warning | `name is ...` used in a condition (likely meant `==`). |
| `W012` | warning | Assignment shadows a builtin. The builtin set is derived from `register_builtins()` itself plus the extension names (`ext_names.h`) — never a hand list (#459: the old hand-copied array was ~120 names behind the binary, so shadowing `dispatch`, `chr`, `eval`, … lint'd clean). |
| `W013` | warning | Function definition shadows a builtin (same registry-derived set as `W012`). For the shadowable observer special forms (`observe`, `trajectory`) this warning is load-bearing: their name-keyed forms are compiler-resolved and a rebinding does NOT change them (#459) — the shadowing function is only reachable through non-ident argument forms. `report` and `report_value` are reserved and instead rejected with `E005`. |
| `W014` | warning | Bare trajectory predicate in a loop condition reads the last-observed binding, but the body assigns two or more bindings — name it (`<predicate> of <var>`). |
| `W015` | warning | A function assigns (without `local`) over a module-level **function** name, clobbering it via mutate-outward so later `<fn> of ...` calls fail — add `local` or rename. (Scoped to function clobbering; benign module-variable reuse is not flagged — W023 checks sibling branches that disagree about `local` (#870). `_`-prefixed names are skipped as intentional module state.) |
| `W016` | warning | Bare trajectory predicate **outside a loop condition** (`if stable:`, `ok is converged`, `return diverging`) reads the last-observed binding — an invisible alias (#247/#262) — write `<predicate> of <var>`. Loop conditions are exempt: the single-assign `loop while not converged` form is the documented idiom, and the ambiguous multi-assign case is `W014`. Any explicit subject counts as named, including `stable of (x + 0.0)`; deliberate bare reads carry `# lint: allow W016`. |
| `W017` | warning | Bare 1-element literal arg list: `f of [x]` passes **one argument** — the element, not the list (#405; the pre-#405 rule meant the opposite, so the form reads ambiguously). Write `f of x` for one argument, or `f of ([x])` (#355) to pass a 1-element list. Doubles as the #405 migration audit: `--lint` over a consumer repo surfaces every behavior-changed call site. |
| `W018` | warning | A `catch`-bound error's `.kind` is compared (`==`/`!=`) against a string that is a **near-miss** of a real kind — a case variant (`"IO"`) or a single-character typo (`"index_rage"`), or a kind renamed out from under the handler — so the branch is dead code that silently never fires (#469). Kinds are a closed set (below). Zero-false-positive by construction: only near-misses of a closed kind fire, and only off a catch-bound variable — an exactly-valid kind, and a genuinely custom `throw {kind: "..."}` value many edits from every builtin, both stay silent. |
| `W019` | warning | An interrogative used as a **bare statement** — `why is "..."`, `what is x`, `prev of y` at statement level — evaluates and **discards** its result (#583). The two spellings now differ at RUNTIME and the lint catches both statically: a **question word with `is`** (`what is x`, `why is "..."`) is a hard **compile error `E004`** — measured, with and without a binding of that name — while the **`of`-form queries** (`prev of y`, `report of x`) remain silent no-ops that exit 0. Question words (`what/who/when/where/why/how`) cannot be assigned with `is` — the "assignment" is the interrogative expression form — so when a same-named binding exists in scope the statement is almost certainly a mistaken assignment (the real hit: a catch handler "reassigning" a `local why` that silently kept its stale value). An interrogative inside an expression (`print of (why is x)`, `r is prev of y`) is never flagged. Extended by #736 to the observer **query** forms over an ident — `report of x`, `report_value of x`, `observe of x`, `trajectory of x` at statement level — which are the same silent no-op through the other door: they print nothing and raise nothing, so silence is indistinguishable from "the observer had nothing to say". Zero false positives by construction: over an ident these are compiler-resolved special forms that never reach a user function (`report` and `report_value` are reserved; the other names retain their special forms even when shadowed, #459). Non-ident operands of `report` / `report_value` are `E005` errors; non-ident operands of `observe` / `trajectory` are ordinary calls this check never sees. |
| `W020` | warning | An `unobserved:` block in which **every** assignment targets a dict field or list element (`d.k is ...`, `xs[i] is ...`) — a provable no-op (#655). Observer bookkeeping is gated on the named env path, so a dict field is never observed and there is nothing to skip; the in-place numeric mutation the block used to enable became unconditional with NaN-boxing B-3a (`dict_set_cached_immediate`), so it costs nothing to drop the block. This shape was true when written and expired silently, which is why it needs a lint — our own README shipped the dead form as its headline example for two months. Conservative by construction: `g_unobserved_depth` is a global, so a **call** inside the block runs the callee unobserved too and suppresses the warning; any plain-variable assignment, or a name-binding form (`for` / listcomp / `catch` / `match`), also suppresses it. Only a provably inert block fires. |
| `W021` | hint | Function definition shadows a **public stdlib function** from a module the file never imported (`define 'median' shadows lib/stats.eigs 'median' (import stats to use it)`) — a discoverability nudge toward `lib/*.eigs` (#591), sibling of `W013` (which covers compiled-in builtins; a name that is both stays `W013`-only). The name table is scraped from the public top-level defines of the same `lib/` directories the import resolver searches; the hint stays silent when the module is imported, and when the linted file *is* the module that ships the name. Name-only matching has false positives (a deliberately-different local `mean`), so this is hint-severity: advisory, **never fails `--lint`** under either `--lint-level`, and suppressible like any other code. |
| `W022` | warning | A bare literal argument list with **more elements than the callee's parameters** — with `define two(a, b)`, `two of [1, 2, 99]` passes 3 arguments to a 2-parameter callee (#733). Since #974 the runtime raises a catchable `value`-kind error at that call site (`call passes 3 arguments but the callee takes 2`); this warning catches the same mistake earlier, statically, without running the program. Conservative by construction, and **same-file only**: it fires only when the callee name provably has one meaning in the file — exactly one `define` of it anywhere and no other binding (assignment, param, lambda param, loop/comprehension var, catch name, list-pattern name, import, or any identifier inside a `match` pattern poisons the name), so a call into an imported module's callee is never checked here — cross-module over-arity reaches the runtime raise instead. One-parameter callees are exempt by the #405 semantics themselves: a 2+-element bare list binds WHOLE to a single parameter — nothing is dropped, and that shape is the deliberate variadic idiom (`sum of [1, 2, 3]`). Parenthesized lists (`f of ([...])`) are a single argument and never fire. |
| `W023` | warning | A direct bare assignment in one `if`/`elif`/`else` sibling branch has a `local` assignment in another branch and may mutate an outer module binding (#870). It fires only when the compiler-shaped model proves a module name and finds no parameter, captured/interrogated/env-bound name, dominating same-environment binder, or enclosing binder; unknown shapes stay silent (including the documented enclosing-`catch` false negative). |
| `W024` | warning | An observer read (`<predicate> of q`, `report` / `report_value` / `observe` / `trajectory of q`) on a binding that the same loop rebinds from a **projection of an element that walks the loop** — `local q is fleet[i][2]`, `q is chans[i].a`, `for ent in fleet: q is ent.v`, `[n, k, v] is fleet[i]`, or a field of a base rebound from such an element (`ch is chans[i]` then `ch.a`) — with the read anywhere in that loop (#1048). The projection may sit under arithmetic with inert operands (`fleet[i][2] + 0.0`, `-fleet[i][2]`, `fleet[i][2] * scale` where the loop never assigns `scale`), which is the spelling the reporting consumer ships; an accumulator (`total is total + fleet[i].v`) is not that shape and stays silent. Observer trajectory lives on an environment slot, never on a Value, so a dict field or list element carries no history and the one binding's window becomes the **round-robin interleave** of every entity it visits: a monotonically decaying entity reads `oscillating`, with no diagnostic (phugoid rung 4 shipped this in every arm). The message names the two working forms — one named binding per entity, or one closure per entity — see [PREDICATES, What carries a trajectory](PREDICATES.md#what-carries-a-trajectory). A **module-level `for`-body `local`** is the opposite failure and gets its own text: the loop env is cleared each iteration, so the slot holds one observation and every read answers `equilibrium` (predicates: false) — that variant fires for any RHS when the `local` is the name's only assignment in the loop; inside a function a `for`-body `local` is a persisting frame slot and is treated like a `loop while` binding (both measured with `when is q`). Conservative by construction, and the residuals are named: a fixed field or element (`game.energy`, `xs[0]`) never fires — that is the documented way to give a field a trajectory; a base rebound from a call (`state is step of state`) never fires; a subscript that is not counter arithmetic (`xs[len of xs - 1]`) never fires; a **flat `xs[i]`** never fires, because subscripting a scalar list by the counter is also how a recorded series is replayed through one binding to classify it (`lib/experiment.eigs`, `lib/simulation.eigs`) — so a per-entity *scalar* list read the same way (`energies[i]`) is the one interleave this rule cannot see; reads outside the loop, interrogatives (`why is q`) and reads of the `for` binder itself are not covered. |
| `W025` | warning | A builtin that takes no argument receives a literal other than `null` or `[]`. Use `name of null` or `name of []`. |
| `W026` | warning | A function with two or more parameters receives fewer arguments than it requires (#2423). The same-file resolution rules of `W022` apply. Only a bare literal list spreads. For `define two(a, b)`, both `two of 7` and `two of ([1, 2])` pass one argument and raise `value`. Use `two of [1, 2]` for two arguments, or give `b` a default if optional. |
| `W027` | warning | A function definition needs a snake_case name. Leading underscores mark private helpers. Use lowercase ASCII words separated by single underscores, with digits allowed after the first letter. |

`W022` names that call. Running it raises, and the warning is the same mistake caught before the program runs:

```eigenscript
define two(a, b) as:
    return a + b
try:
    print of (two of [1, 2, 3])
catch e:
    print of e.kind
    print of e.message
```
```output
value
call passes 3 arguments but the callee takes 2
```

The human linter output carries the code inline:

```
$ eigenscript --lint app.eigs
app.eigs:2: warning[W001]: unused variable 'temp'
```

## Machine-readable output (`--json`)

`eigenscript --lint --json file.eigs` writes a JSON array of diagnostics
to **stdout** (human text and the `--version`-style banner go to stderr,
so `--lint --json 2>/dev/null` is pure JSON). Each element is:

```json
{"code": "W001", "severity": "warning", "line": 2,
 "file": "app.eigs", "message": "unused variable 'temp'"}
```

- A clean file emits `[]` (and still exits 0).
- A file that parses but does not **compile** emits an `E004` element built
  from the first compile error, alongside any warnings the file also has, and
  exits 1 under either `--lint-level`.
- A file that doesn't parse emits a single `E002` element built from the
  first parse error (the same one the LSP surfaces), and exits 1. The `E002`
  element carries a 1-based `"column"` (#407) alongside `"line"`; human parser
  errors show `line:col` too, and the LSP diagnostic range starts at that
  column. (Warning elements are line-only for now — per-warning spans are the
  remaining #407 work.)
- An unreadable file emits `E000` with exit 1. Its decoded JSON `message`
  follows the same 255-byte UTF-8 limit: a long `cannot read file '…'` message
  retains the longest complete character prefix fitting 252 bytes, followed
  by `...` (#1132). The separate `file` field keeps its existing path escaping
  and output-buffer budget; clipping the message does not shorten that field.
- Exit code follows `--lint-level` (see below); the default fails on any
  surviving warning.

- **Every string in the payload is valid UTF-8 — the `message`, the `file`
  path — whatever a rule interpolates and whatever the linted file contains.**
  Two things could break that, and both are handled at a chokepoint rather than
  per rule (#1048):
  - **Length.** Messages are assembled in a fixed 256-byte buffer, so a rule
    that interpolates a long identifier can have its message clipped — but the
    clip lands on a character boundary and is marked with a trailing `...`,
    never inside a multi-byte sequence. Rules that interpolate unbounded text
    are expected to budget it themselves so the actionable half survives:
    `W024` shrinks the identifiers it quotes (middle ellipsis) rather than let
    its remedy be cut.
  - **Source bytes.** A message can quote text the linter did not choose — the
    byte the lexer could not tokenize (`E002`), a duplicate dict key (`W010`),
    a path. A file is a byte string and need not be valid UTF-8, so those
    quotes are sanitized: a byte that is not part of a well-formed character is
    replaced with `U+FFFD` (`duplicate dict key 'k�y'`), an incomplete
    sequence at the end is dropped, and a byte the lexer cannot tokenize is
    spelled rather than echoed — `unexpected character '\xc3'`, not half of an
    `é`. Well-formed characters, multi-byte ones included, pass through
    **byte-for-byte**.

  This is a consumer-visible contract: a byte-level cut produced a payload
  strict decoders reject while `jq` silently substituted U+FFFD, and
  `eigenlsp` publishes the same strings over JSON-RPC.
  `tools/lint_diag_writers.sh` is a textual check of the writers: it fails
  when a one-line copy call (`snprintf`, `strcpy`, `memcpy`, ...) stores a
  diagnostic message outside `eigs_utf8_sanitize` (what `lint_vdiag` copies
  through). Its stated residuals are in its header. For each
  `--lint --json` printf that carries both `severity` and `message`, every
  identifier left after string literals are stripped must be a whole-word
  `lint_json_escape` destination (`esc` does not match inside `pesc`). A
  literal is ignored. The other exceptions are the fixed `.code` / `.level`
  / first-error-code fields and the line and count arguments.
  `tests/test_lint.sh` sweeps the identifier lengths that put each byte of
  the em dash on that clip, including the `...` back-up, and decodes both
  channels with `python3` (`bytes.decode` and `json.loads`, never `jq`).
  The same sanitizing applies to the human `--lint` line and to the
  parse-error source excerpt, where a byte that cannot be decoded prints as
  `?` so the caret below it still lines up. eigenlsp is in the same check
  (#1336): its `json_escape_to` and `lint_json_escape` both call
  `eigs_json_escape_append`, and every `strbuf_append*` call in
  `src/eigenlsp.c` that adds a non-literal string must be a named waiver
  (a pre-built JSON value, a diagnostic code, or a text buffer that reaches
  JSON only through `json_escape_to`).

The `--json` flag may appear before or after the path. Runtime errors are
not part of `--lint` — it compiles the program but never runs it.

## Severity control and suppression

By default `--lint` exits 1 on any warning, which is warnings-as-errors.
Three mechanisms let a project wire `--lint` into CI without that being all
or nothing:

- **Hint-severity codes** (currently only `W021`) are advisory nudges: they
  print (and appear in `--json`, and in the LSP as `Hint`-severity
  squiggles) but never make `--lint` exit 1, under either `--lint-level`.

- **`--lint-level error|warning`** chooses the exit-1 threshold. `warning` (the
  default) fails on any warning; **`error`** makes warnings advisory — they are
  still printed (and still appear in `--json`), but the exit code is 0 unless an
  error-severity diagnostic is present. Use `error` to surface diagnostics in CI
  without breaking the build on style warnings.

- **`# lint: allow <CODE>...`** silences specific codes inline. The comment
  suppresses the listed codes (space- or comma-separated; `all` silences every
  code) on **its own line** and **the line below it**, so it works as a trailing
  comment or on the line above the flagged construct:

  ```eigenscript fragment compute='(v) => v' other='(v) => v' x=1 y=2
  scratch is compute of x   # lint: allow W001
  # lint: allow W001 W014
  next is other of y
  ```

  A suppressed diagnostic is removed from both the human and `--json` output.

- **`# lint: allow-file <CODE>...`** silences the listed codes (or `all`) for
  the **whole file**, in both `--lint` and the LSP. Conventionally the first
  line. It is the blunt escape for a code that a whole file legitimately
  trips — a generated or vendored module, say:

  ```eigenscript fragment
  # lint: allow-file W002 -- generated dispatch table; parameters are positional
  ```

  For the `E003` **fragment** case, do not reach for this — use
  `# lint: loaded-by` (below). `allow-file E003` switches undefined-name
  checking off for the entire file, and a fragment tree is where cold
  branches (per-type dispatch, rarely-hit handlers) are densest, so it
  discards the protection exactly where a typo survives testing longest.
  The 18 `lib/ui*.eigs` fragments carried `allow-file E003` until #874 and
  now all declare `# lint: loaded-by ui.eigs`; the swap cost nothing and
  turned up two real undefined names that had been silenced.

- **`# lint: loaded-by <relpath>`** (#460) declares this file a library
  *fragment* of the named composer. E003 collects the named file's
  **transitive binding set** (its binders, plus everything its literal
  `load_file`s bind, exactly as if linting it as an entry point) and lints
  this file against that context — so the composed-in names stop flagging
  while **a genuine typo in the fragment still fires**. The path resolves
  like a `load_file` target from the fragment's directory. The directive is
  repeatable, works in both `--lint` and the LSP, and covers both
  composition styles:

  ```eigenscript fragment
  # lint: loaded-by ../dmg.eigs        (the entry point that load_files me)
  ```

  ```text
  # lint: loaded-by sibling.eigs       (out-of-language concat: the named
                                        file need not load me — its binders
                                        become context either way)
  ```

  Fail-open like every `E003` edge: a context file the linter cannot
  resolve, read, or parse disables the pass for the fragment (never a false
  positive).

- **Per-file allow-list in `eigs.json`** (#455) silences codes for a whole
  file **without editing the file** — the escape for generated or vendored
  modules a project should not sprinkle `# lint: allow` comments through:

  ```json
  {
    "lint": {
      "allow": {
        "lib/generated_tables.eigs": ["W003", "W015"],
        "vendor/thirdparty.eigs": ["all"]
      }
    }
  }
  ```

  Keys are paths **relative to the project root** (the directory containing
  `eigs.json`); `all` silences every code. Resolution walks up from the
  linted file to that root — the same walk the module resolver uses — so it
  applies regardless of the cwd the linter runs from. A code allowed here is
  filtered exactly like a `# lint: allow-file <code>` in the file. (`--lint`
  only for now; the in-file directives above also cover the LSP.)

## Name resolution (`E003`)

`E003` is the scope-aware name-resolution pass (#404, increments one and
two) — ROADMAP's sanctioned alternative to a type system. Its model:

- **Binding sets are scope-precise, path-insensitive** (increment two).
  The pass models the runtime's actual rules, each pinned empirically
  against the interpreter: a fresh-name `is` (or `local`) inside a
  function is function-local — invisible to siblings and module code;
  closures read enclosing function scopes; module names are
  order-insensitive (a body may read a module name bound after the
  definition); a nested `define` binds its name in the enclosing
  function only; a **`for` loop-scopes its variable at every level** (the
  VM drops a module binder at loop exit and retires a function binder's
  slot, #1105 — a post-loop read is a runtime error either way), while a
  body's plain `is` binds in the enclosing function/module scope (#1056);
  listcomp and `catch` vars bind in the containing scope. Within a
  scope, "bound on some path" still suppresses (sibling-branch first
  assignments stay silent) — path-precise analysis is the remaining
  #404 increment. Over-collecting can only *miss* a bug, never invent
  one — a false positive would break consumer CI, so every
  approximation fails open.
- **Near-miss suggestions.** When an undefined name is edit-distance 1
  from a visible binding, the message appends `(did you mean 'x'?)`.
  Distance 1 only, names ≥ 3 chars — a suggestion is near-certain or
  absent.
- **Builtins come from the runtime's own registry** — the linter calls
  `register_builtins()` on a scratch environment rather than keeping a name
  list that can drift. Extension builtins (`gfx_*`/`audio_*`, `http_*`,
  `db_*`, `net_*`) bind by name regardless of the binary's build flags, from
  the same `ext_names.h` lists their registrars expand: the lint describes
  the language surface, not one build. `report_value` (a compiler special
  form) and the observed-loop bindings `__loop_exit__`/`__loop_iterations__`
  are also known.
- **Literal `load_file` is followed.** `load_file of "path"` resolves with
  the runtime's resolution chain (anchored at the linted file's directory)
  and the loaded file's top-level binders are collected transitively, so an
  entry-point file that assembles its program from parts lints clean.
- **Dynamic escape.** `eval` appearing anywhere, or a `load_file` whose
  argument is not a string literal, can bind names invisible to static
  analysis — the pass disables itself for that file. A `load_file` the
  linter cannot resolve, read, or parse also fails open.
- **Module members are not checked.** `import m` binds `m`; `m.anything` is
  a dict key, outside this pass.
- For a file that is *deliberately* a fragment of a larger program, declare
  its composer with `# lint: loaded-by <relpath>` (above) — it lints the
  fragment against the composer's binding set and keeps typo protection.
  `# lint: allow-file E003` remains the blunt escape (silences the pass
  entirely); for a single host-injected name, a per-line
  `# lint: allow E003` works as usual.

`E100` is the **category code** for an uncaught runtime error. It is
deliberately *not* injected into the `Error file:N: ...` text — the
message half of that string is also the `message` field a `try`/`catch`
binds (see "What `catch` binds"), and in-language error discrimination
goes through the caught dict's `kind`, not through tag-matching text.
Tools map the runtime-error prefix to `E100`; the specific failure is
in the message (see "Runtime Error Types").

## Editor diagnostics

The LSP server (`make lsp` → `src/eigenlsp`) surfaces the first syntax
or parse error of each open document as a
`textDocument/publishDiagnostics` squiggle (`tests/test_lsp.py` pins the
protocol behavior). Ranges are token-precise (#407 residual): parse
errors (E002) and undefined-name errors (E003) squiggle exactly the
offending token (`start`/`end` from the token's column and length);
diagnostics without a tracked position fall back to a whole-line range.
For batch static checks, `eigenscript --lint file.eigs` runs the linter
and `eigenscript --fmt` the formatter.


## Observer numeric diagnostics (R3.1)

`classify of [t, "entropy"]` on a numeric trajectory raises `value`; numeric
snapshots no longer carry entropy. Numeric why/how are null before a step.
A current NaN makes all six predicates false and report `undefined`. See
[OBSERVER.md](../explanation/OBSERVER.md) for the full interrogation case table.
