---
name: write-eigenscript
description: Use when writing or generating EigenScript (.eigs) source code — in any repo of the ecosystem (EigenScript itself, ouroboros, or a consumer project like a port/lab). Captures the call syntax, the single-element-list spread trap, reserved/soft keywords, the outward-mutable scope model and when to use `local`, and the observer/temporal idioms. These are the mistakes that produce silent-wrong or undefined-variable bugs, and they are NOT loaded outside the EigenScript repo itself.
---

# Writing EigenScript (.eigs)

Use [the sole language specification](../../../docs/reference/SPEC.md) to resolve any ambiguity in this guide.

The error-prone parts of the language. Most are not surfaced when working in a consumer repo (the EigenScript runtime's CLAUDE.md isn't loaded there).

## One statement per line
- Leftover tokens after a complete statement are a **parse error** ("one
  statement per line"); the case it catches is the typo `throw "boom"`
  (missing `of`). **Raising is `throw of value`** (`throw` is a builtin,
  not a keyword).
- `break`/`continue` with no enclosing loop are **compile errors**. A
  module-level `return` ends the program (exit 0, value discarded).

## Calls — `of`, never `f(x)`
- Apply with `of`: `print of x`, `sqrt of x`, `len of xs`.
- Multi-arg passes a list: `f of [a, b]` spreads to `f(a, b)` — on a callee
  with 2+ parameters. **The receiving side is arity-sensitive:** a 1-parameter
  callee re-collects a 2+-element list WHOLE (`define one(a)`: `one of [5, 6]`
  binds `a = [5, 6]`; `one of []` binds `a = []`), which is what makes
  `len of [1, 2]` return 2. On a 2+-parameter callee, over-arity RAISES
  (`call passes 3 arguments but the callee takes 2`; lint W022) and
  missing required arguments raise too (lint W026). Give optional parameters defaults.
- **A bare literal list after `of` is ALWAYS the argument list, at every count** — `f of [x]` is ONE argument (x itself, not a 1-element list), so `fib of [n - 1]` just works, defaulted params and all. To pass a literal 1-element list whole, parenthesize: `f of ([x])`. Lint W017 flags the bare 1-element form.
- **Parentheses always mean one argument**: `f of ([a, b])` binds the literal list whole — any additional parameters must have defaults. `f of ([])` is a one-argument empty-list call; bare `f of []` is the zero-arg form.
- `of` binds tighter than infix arithmetic: `sqrt of x + 1` is `(sqrt of x) + 1`; `len of xs - 1` is `(len of xs) - 1`. Parenthesize when you mean otherwise: `sqrt of (x + 1)`.

## Reserved and soft keywords
- `in` is reserved — never a variable name.
- `prev`, `at`, and the six question words (`what who when where why how`) are **soft**: usable as ordinary identifiers (assignment, `local`, params, loop vars, catch names, compound assign) — EXCEPT a bare `what is e` is the interrogative form, so you can never bind a question word with plain `is` (`local how is 7` does bind it) (`how is 7` is an interrogative, not an assignment: as a statement anywhere but the last line of its block it is a compile error, E004, and `--lint` flags it as W019 everywhere — besides `local`, question-word variables come into existence as params/loop vars/catch names; `what += 1` on an existing one is fine). `prev of x` and `what is x [at line]` are the special forms. The identifier fallbacks take full postfix (`prev[0]`, `at.k`).
- Observer predicates (`converged stable improving diverging oscillating equilibrium chaotic`) are **reserved** bare keywords — not usable as identifiers.
- Still: prefer not naming variables after any keyword.

## Scope — outward-mutable; use `local` in library functions
- `name is expr` **updates an existing OUTER binding** if one exists up the scope chain (it mutates the caller's variable), and only creates a new binding if none exists. **Inside a library/helper function, use `local name is expr`** so you don't clobber a caller's same-named variable. `local` is order-sensitive: it binds from its declaration onward.
- **Imported modules never read or write the importer's globals**: pass configuration as a parameter or through an exported setter. `load_file` deliberately shares its caller's scope. A module function's bare assignment to a non-local name creates a fresh local. Two `local` traps a mechanical pass misses: **sibling if-branches** (a `local x` in one branch never executes when a sibling branch runs — each branch's first assignment needs its own `local`), and first-assignments inside a `loop while` body.
- `if`, `loop while`, `try` and `for` bodies do NOT create a scope for plain `is`: a name first assigned inside a `for` body is created in the enclosing scope and is readable after the loop. Only the `for` **binder** is loop-scoped (it never writes a same-named outer binding, and is undefined after the loop). Use `local` in the body for a loop-local name. A comprehension binder and a `catch` name are lexical locals; an outer binding of the same name is unchanged. The checked-out `docs/reference/SPEC.md` `for`-scope paragraph is normative.
- The outward mutation is also a deliberate **idiom**: a module-private helper `define` can update several of its caller's module bindings in one call by plain `name is expr` (no return-and-reassign needed) — e.g. a UI helper that sets its caller's focus/drag/offset state. Fine when the helper is module-private and the mutation is its documented job; use `local` for everything else in its body.
- A no-argument `define f as:` has an implicit parameter `n` — a body reference to `n` is that param, not an outer `n`. So do `define f() as:` (empty parens) and a zero-parameter lambda `() => expr`.

## Observer & temporal idioms
- Bare predicates read the **last-observed** binding; an intervening assignment repoints that alias, so `report`/a bare predicate after unrelated work may read the wrong variable — prefer the named form (`converged of x`). Observer state belongs to the **binding** (its env slot), not the value: a temp-built iterate (`t is f of x` then `x is t`) keeps its trajectory, but one binding rebound across several entities in a loop interleaves their trajectories and manufactures verdicts (lint W024). Give each tracked entity its own binding — a closure per entity is the recommended form (docs/reference/PREDICATES.md, "What carries a trajectory").
- `unobserved:` keeps scratch assignments from moving the bare last-observed alias, so a counter inside a `loop while not converged` body does not change what the predicate reads. It also skips the non-numeric entropy/comparison bookkeeping, a large speedup for non-numeric rebinding in a hot loop, and writes no line-qualified observer-history snapshot at an elided line. Numeric samples, running-best state and live interrogatives stay complete, so expect little speedup on numeric code. A predicate asked inside the block, callees included, raises.
- Temporal reads: `prev of x` (value before the most recent assignment), `what is x at L` / `state_at of L` (past-line state; **bare `x at L` is a parse error** — `at` only qualifies an interrogative or `prev of`), interrogatives `what/who/when/where/why/how is x`. An interrogative prints nothing by itself; `print of (what is x)` to see it. As a bare statement, a question word with `is` is compile error E004 unless it is the last line of its block.
- Predicates classify a binding's recent relative steps over a window (default 10 samples): `converged` means every step in a full window is under the deadband — a stopping criterion, not a proof, and a held constant converges at any magnitude. Below the characteristic scale the deadband turns absolute. Pick the predicate from docs/reference/PREDICATES.md's band table at the checked-out revision, not from intuition.

## Values
- `+` concatenates **strings only** — list concat is `append of [xs, v]` (in place) or a comprehension; `xs + ys` is a runtime error.
- Numbers are exact 64-bit integers beside IEEE 754 doubles. Int overflow raises. By default non-finite scalar float arithmetic yields the IEEE value (`sqrt of -1` is `nan`, `1e308 * 10` is `inf`); under `EIGS_STRICT=1` it raises `value`. Argument guards do not depend on `EIGS_STRICT`: most wrong-typed builtin arguments raise `type_mismatch`, and a malformed `json_path` document raises `value`. Indices, counts and bytes refuse non-finite values in every mode. Lists, dicts and buffers preserve non-finite values. Scalar reads canonicalize NaNs without changing stored bits (docs/reference/SPEC.md, "Argument guards and arithmetic traps", "Stored buffer data boundary").
- **Hex integer literals** (`0xFF`, `0X10`; digits only, ends at the first non-hex char) are a real lexed form; hex-FLOAT forms (`0x1p4`, `0xA.8`) are loud parse errors. No modulo keyword — the operator is `%` (`mod` is a parse error).

## Python/JS habits that fail
`while` (write `loop while`), `else if` (`elif`), `x = 1` (`x is 1`), `**`
(`pow of [a, b]`), `//` (`floor of (a / b)`), `&&`/`||`/`!` (`and`/`or`/`not`),
`a if c else b` (no conditional expression), `x in xs` (`list_contains of [xs, x]`,
`has_key of [d, k]`), `{x:.2f}` format specs (`format.fmt_num of [x, 2]`),
`True`/`None` (`true`/`null`). A missing dict key or module member reads as
`null`, not an error. docs/llms.txt has the full list.

## Strings
- f-strings interpolate: `f"step {i}: {report of x}"`. `\n`, `\t`, `\r`, `\\`, `\"`, `\{`, `\}` are escapes. Whitespace inside `{ ... }` and braces inside nested string literals are fine.

## Before hand-rolling a helper
The runtime's builtins and `lib/` modules cover more than you think: list
them with `eigenscript --api` (or `--api --json`), never from a remembered
count. **Start at the task-oriented "I need X" index shipped with
docs/reference/STDLIB.md** (statistics -> lib/stats, tables/CSV/group-by -> lib/data,
distributions -> lib/probability, matrices -> linalg/tensor, locks ->
lib/sync, sorting/dedup -> sort/set...). Builtins:
`ord`/`chr`/`str_lower`/`str_upper`/`char_at`/`index_of`/`hex of [n, nibbles]`
all exist (there is NO bare `lower` — it's `str_lower`); lib has
`string.pad_left`, `format.fmt_*`, `checksum.crc32/adler32`, and datetime's
pure civil-date math (`days_from_civil`/`epoch_from_civil` — no host clock
needed). Check the index, then `grep define lib/<area>.eigs` and builtins.c's
pure-names list before writing a helper. The hand-roll hall of shame — each
written downstream while sitting in the stdlib: hex formatting (twice),
zero-padding (twice), and **median/mean** (a consumer's piano-roll UI, while
`lib/stats.eigs` shipped both). If you catch yourself defining `mean`,
`clamp`, `median`, a log base, or a checksum: stop and look first. Note
`lib/datetime.eigs` is two halves — the clock functions shell out to
`date` (host-only); the civil-math half runs on every profile.

## Before trusting generated .eigs
Run it: `eigenscript prog.eigs`. The common failure signatures are **"undefined variable"** (a `local` you forgot, or a soft-keyword/scope surprise), **"unexpected X after statement"** (two statements landed on one line — check generated joins), and **silently wrong numbers** (run with `EIGS_STRICT=1` to make non-finite scalar arithmetic raise). For library code, parse-check with `--lint`.

## Old pins
Every ecosystem consumer pins a current release. These apply only to a checkout pinned at or before the named version:
- **≤ v0.48.0:** numbers are finite by construction: there is no separate int, overflow saturates at ±1e308, and strict mode is the default since #1361 (the domain clamps, a NaN result and wrong-typed builtin arguments raise; `EIGS_STRICT=0` restores the finite stand-ins, `sqrt of -1` is `0`). On a pin before #1361, run with `EIGS_STRICT=1` to turn the clamps into errors. `unobserved:` there also skips the entropy walk of numeric assignments (a large speedup on hot numeric loops), and `why`/`how` do not update inside it.
- **≤ v0.26.0:** a bare `f of [x]` binds the whole list to the first parameter — use `f of (x)` for one argument (`f of ([x])` means the same under both rules). A silently wrong number on such a pin is often this.
- **≤ v0.24.0:** hex is a strtod accident — it works hosted (hex floats too), but the freestanding profile lexes `0xFF` as `0` + identifier `xFF`.
- **≤ v0.23.0:** leftover tokens after a statement silently run as a second statement (the `throw "boom"` typo silently disabled error handling); `break`/`continue` outside a loop are silent no-ops; `f of ([a, b])` still spreads (bind to a variable first); a loaded module's bare assignment can clobber a caller global declared before the load (the `local` discipline is the defense on every pin); f-string brace/whitespace edge cases and identifier postfix on soft keywords differ.
