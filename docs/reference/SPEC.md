# EigenScript Language Specification

Non-finite float text uses `inf`, `-inf`, and unsigned `nan` in `print`,
`str`, f-strings, and fixed-decimal number formatting. These are output
words, not JSON literals: JSON decoding of `1e400` (including a nested
number) raises `value` in every `EIGS_STRICT` state. Source exponent literals
use binary64 floats, so source `1e400` and default `num of "1e400"` remain
`inf`; JSON applies its separate finite-number rule. Buffer reads preserve non-finite
values. Use the bits APIs to inspect raw NaN payloads. Replay accepts IEEE tape tokens only when the
recorded source can produce them: finite random, clock, byte and sample
domains refuse non-finite values by name; normal samples may overflow to
infinity, while reader sizes retain their exact-integer checks. A float `at`
line or `when` ordinal must be an exact whole number: a fraction, a non-finite
value or a line outside the C `int` range raises `value` instead of being
truncated. Audio generators round `duration * rate` half away from zero to get
their sample count. `audio_play` and `audio_stream_push` raise `type_mismatch`
for a nonnumeric list element even when the audio device is closed.
`seed_random` consumes all 64 bits of an int64 seed; its compatibility range
and 48-bit-state collision limit are specified in [BUILTINS.md](BUILTINS.md).


Width arithmetic uses explicit wrapping, checked and saturating builtins.
N5 converts integral floats, then checks the named type range without masking.
Width results are ints; checked overflow raises `value`. `u64` uses int64 bit
patterns. `fround` returns a float after double-to-float32-to-double conversion
(ints convert to double first). See [the width builtins](BUILTINS.md#width-arithmetic-n9).

```eigenscript
print of [i64_wrapping_add of [9223372036854775807, 1], u8_wrapping_add of [255, 1]]
print of (fround of 0.1)
```
```output
[-9223372036854775808, 0]
0.10000000149011612
```

This is the canonical, executable specification of EigenScript. **Every**
`eigenscript` code block here is EXECUTED by the test suite
(`tests/test_doc_examples.py`, suite section [89]) — the gate is opt-OUT.
A block followed by an `output` block has its stdout compared byte-for-byte;
a block tagged `eigenscript fragment k=v ...` is run with those free names
bound and must finish cleanly; a block tagged `eigenscript nocheck <reason>`
states on its own opening line why it is not executed. An untagged block with
no `output` block fails the suite, so the spec cannot drift from the
implementation and cannot quietly stop being checked.

Companion documents: [SYNTAX.md](../explanation/SYNTAX.md) (tutorial-style guide),
[formal grammar](#formal-grammar), [BUILTINS.md](BUILTINS.md) (built-in functions),
[OBSERVER.md](../explanation/OBSERVER.md) (observer semantics in depth),
[COMPARISON.md](../guide/COMPARISON.md) (EigenScript next to Python/JS/Rust/Lisp).

Spatial batch queries follow the usual nearest-neighbour convention:
`nearest_in_range_all` returns one nearest **other** active entity per input
entity (or `null`), excluding the entity at that input index. The scalar
`nearest_in_range` is instead a position query and excludes nothing implicitly.

## Table of contents

- [Program model](#program-model)
- [Editions](#editions)
- [Lexical structure](#lexical-structure)
- [Values and types](#values-and-types)
- [Variables and assignment](#variables-and-assignment)
- [Numbers and arithmetic](#numbers-and-arithmetic)
- [Strings](#strings)
- [Booleans, comparison, and logic](#booleans-comparison-and-logic)
- [Bitwise operators](#bitwise-operators)
- [Conditionals](#conditionals)
- [Loops](#loops)
- [Lists](#lists)
- [Dictionaries](#dictionaries)
- [Functions](#functions)
- [Closures and lambdas](#closures-and-lambdas)
- [The pipe operator](#the-pipe-operator)
- [Pattern matching](#pattern-matching)
- [Error handling](#error-handling)
- [Modules](#modules)
- [Interrogatives: asking your code](#interrogatives-asking-your-code)
- [Observer semantics and predicates](#observer-semantics-and-predicates)
- [Temporal interrogatives](#temporal-interrogatives)
- [Concurrency](#concurrency)
- [Buffers](#buffers)
- [Evaluation order](#evaluation-order)
- [Evaluation model reference](#evaluation-model-reference)

## Program model

Hosted build profiles determine which extension implementations are compiled
in. In VM/native-JIT evaluation, an unresolved omitted HTTP, network or database
builtin name raises a catchable `value` error at its first reference,
naming the unavailable capability and required profile. This occurs before
call arguments are evaluated. Local, captured and host bindings take precedence,
including a binding to null; other unknown names retain `undefined_name` errors.
`--api`, lint and token-vocabulary discovery describe the language surface,
not callable availability. Direct host global lookup returns actual absence.
Direct AOT adoption, capability imports and host grants remain separate work.

An EigenScript program is a sequence of statements executed top to
bottom. There is no required entry point — the file *is* the program.
Statements are expressions, assignments, definitions, or control
structures. Blocks are delimited by indentation (like Python), and a
statement ends at the end of its line. A `return` at module level ends
the program immediately (exit status 0); the returned value is
discarded.

Function application uses the keyword `of`: `f of x` calls `f` with the
argument `x`. `print` is an ordinary builtin function.

```eigenscript
print of "hello, world"
```
```output
hello, world
```

`eprint of x` writes the line `print of x` would write, rendered and
terminated the same way, to the process's already-open stderr stream, and
returns `null`. It opens no pathname. Each call is flushed before it returns,
as `print` flushes stdout, so within one thread `print` and `eprint` lines keep
program order when both streams go to one file (`> log 2>&1`). A failed write
raises `io` (`eprint: stderr write failed: <reason>`). Neither builtin is
recorded on the trace tape: replay runs each call again. Lines written by
different threads are ordered only by the program's own synchronization. The
output block below shows stdout only.

For partial output, `ewrite of x` renders the same bytes as `write of x` to
the open stderr stream and flushes it without adding a newline. It returns
`null`, raises `io` on failure and runs live during replay.

```eigenscript
print of "to stdout"
r is eprint of "to stderr"
print of [type of r, r == null]
```
```output
to stdout
["null", true]
```

`set_exit_code of N` sets the process status used after graceful completion,
without stopping execution. This follows Node.js `process.exitCode`: `N` must
be an integer from 0 through 255, the last call wins, and an explicit
`exit of N` decides its own status. Uncaught runtime errors and unobserved task
or worker failures remain nonzero rather than being replaced by this setting.

`exit` accepts a numeric code (N5, then the C int range), or a one-number list. `null`, `[]` and `([])` mean no argument and code 0. Other types raise a catchable `type_mismatch` naming `exit` before any stop request, in every `EIGS_STRICT` state. A surplus list raises `type_mismatch` in every `EIGS_STRICT` state.

```eigenscript
set_exit_code of 0
print of "still running"
```
```output
still running
```

### CLI hash key

For reproducible instruction counts on trusted inputs, set `EIGS_HASH_KEY`
to exactly 32 lowercase hexadecimal digits. An invalid value (including
empty) exits 1 before execution. The default is a fresh random key per
process. The CLI overwrites the value and removes the variable from its
environment once read, so `env_get` cannot see it, a child cannot read it back
through the parent's `/proc/<pid>/environ`, and child processes draw their own keys.
The guarantee covers only the CLI's own environment: a process that
launched it with the variable set (a shell, `make`, a CI step, or a tool
such as Valgrind that hands the program a copy of its environment) still
holds the value, and a child can read that ancestor's environment. CLI replay
uses the first recorded key even when a valid override is present. Never set a fixed key for services accepting untrusted keys.

### Core limits

- **Heap budget.** `EIGS_MAX_HEAP` accepts decimal bytes. Unset, empty or
  zero disables it. Invalid counts exit with status 2. The budget counts
  live requested bytes across runtime states and threads using the checked
  allocators, including retained pool storage. Frees and shrinking resizes
  return capacity. It excludes stacks, mappings, the accounting table and
  allocations outside the wrappers. It cannot bound RSS.
  The interpreter checks large growth requests at the same sites as
  `sandbox_run` and delivers other crossings at bytecode dispatch.
  A `try` can catch `limit` with message `heap cap exceeded`. Release
  retained values in the handler. Before refusing growth, the runtime drops
  sole pins on released values and rechecks the charge. In single-threaded
  execution the first refusal also scans for cycles. Further refusal-driven
  scans require another 4 MiB of process allocation. Collection does not
  count, nor does what an import reads besides the module's text.
  The first `spawn` collects before workers start, while a full scan is safe.
  After a cap error the raising thread checks against the limit plus
  128 KiB. Each further raise during unwinding adds 64 KiB up to a total
  of 512 KiB. Entering a new `try` or allocating with live bytes at least
  64 KiB below the limit restores the ordinary limit for that thread.
  All ceilings apply to **process** live bytes. Workers share the room
  in allocation order. A handler has no private reservation and can itself
  raise if other workers have used the room.
  One kind of storage counts only for the thread that holds it: what a
  thread allocates while it prepares source (text read from a file,
  tokens, tree and bytecode). This covers `eval`, `try_parse`,
  `load_file`, `import`, `sandbox_run`, REPL input, an embedding
  evaluation, and an HTTP code route or auth source. Other threads leave it
  out at dispatch, at a charged growth request, when they restore the
  ordinary limit, at the hard bound and at the second 8 MiB. Once the source
  has compiled, the file text, tokens and tree are released. The bytecode,
  which keeps a copy of the source text, must then fit within the limit, or
  within the room of a handler, beside all that counts for every thread. If
  it does, it counts for every thread as well, as does all that the code
  allocates. If it does not, `limit` is raised in the thread that compiled
  it, and none of the code runs. The REPL reports that instead, and its next
  input has the room of a handler: refused lines that together leave more
  than 512 KiB behind end that too. An HTTP route answers 500. Code that is
  rejected for another reason keeps that error. Names and string constants
  stay, also after a refusal, until the thread has ended and no function,
  module or dictionary from there is left. Only `sandbox_run` drops its own
  when it returns, or with the last function that uses them. While a worker
  from `spawn` has not been joined, a name that code assigns stays for the life
  of the process, also from `sandbox_run`, and so does a dictionary key added
  outside `sandbox_run`.
  The keys of a dictionary that code assigns to a name can stay as long
  without a worker. A source string that the program passes always counts.
  Two checks do measure the whole process, so what other threads are
  compiling can refuse either. A source that has taken more than 512 KiB
  stops at the stop level below. Growth that is checked before it is made
  (a request of 4 KiB or more) must leave the process within limit + 16 MiB.
  Between a cap error and the thread's next `try`, or its host's next
  evaluation, only a single request above 512 KiB must, so that a handler
  does not raise again because of what others are compiling.
  Compiling takes many times the size of the text: library code
  reaches 512 KiB at about 10 KB, and a dense list of numbers at 4 to 8 KB.
  Smaller sources, the statement each thread is compiling, smaller values
  and a handler's growth can still take the process past the bounds below
  until the threads that compile finish or stop.
  Native work, compilation and collection can overshoot before dispatch.
  Compiling a script or `load_file`, `import`, `eval`, `try_parse` or
  `sandbox_run` source stops once live bytes would pass the limit by 4 MiB
  and raises `limit` instead (uncaught, the script exits 1). The text of a
  file that `load_file`, `import` or a host's `eigs_eval_file` names is
  checked against this stop level before it is read. If it would take the
  program past the limit, released values are reclaimed first. A package's
  `eigs.json` is held to the same level while it is read and decoded. One
  that passes it is read once more after released values are reclaimed, and
  nothing of it stays. Each copy
  whose size follows the source (a token's text, a growing literal, a string
  literal in the tree or the constant pool, the copy that the bytecode
  keeps) is checked against that stop level before it is made. In source that
  a program loads or evaluates, a copy of 4 KiB or more of a string literal
  must fit within the limit, beside the text, tokens and tree. The source
  text itself (the script file, a file that was read, or the string given
  to `eval` or `sandbox_run`) is already live and counts too. One thread's
  front end therefore peaks at the larger of the stop level and the source
  size, plus the nodes of the statement in progress: an 8.2 MB string
  literal at a 4 MiB limit peaks at 8.4 MB, where its three copies used to
  reach 24.9 MB. One statement's bytecode is checked only between
  statements and can pass the hard bound before the stop. A copy that fits
  is reserved until it is made, so threads that compile at once cannot each
  take the last room under the stop level.
  The hard bound on live requested bytes is **limit + 8 MiB**, including
  all recovery space and in-flight growth. A checked allocation that
  cannot fit there still completes while a bytecode frame is active (or
  while the HTTP server renders a route's result), provided live bytes
  stay within **limit + 16 MiB**: the operation finishes, its later
  charges refuse, and the error is raised as catchable `limit` at the
  next dispatch. That second bound is process-wide, apart from source that
  other threads are preparing, and holds however many requests cross before
  the raise. A request past it, or one made outside
  any frame (startup, a host outside evaluation), takes the out-of-memory
  path (status 71), because the allocator cannot unwind native code
  there. Optional storage declines rather than use the second 8 MiB. Operations whose result grows with their input charge it before
  copying where they can: `join`, `regex_match` (all captures),
  `read_bytes_buf` (input plus double cells), the source copy for `eval`,
  and the copies made by `send`,
  `spawn`, `task_spawn`, `task_send` and a worker's or task's result.
  A worker or task reports its own uncaught heap error once on stderr.
  Its joiner can still catch `limit`.
  Collection declines tables that do not fit: it then frees released
  values that need no scan, and leaves dead cycles for a later one. The
  HTTP server's request buffer declines too (503), and other optional
  storage can decline. Teardown after a caught `limit`
  completes past both bounds: its collection's tables grow with the
  graph the finished program kept. So does what an embedding host's source
  provider requests while the importer compiles, on the thread and in the
  state that compile it: only what it keeps then counts. When the import runs,
  the bounds apply to the provider as well. Compilation may finish the token or
  statement in progress past the bound, then stops and raises `limit` as above.
  Capped execution disables JIT compilation. Tape bookkeeping, including N-record
  encoding and continuation buffers, is excluded from the budget. Values returned to the program by replay still count.
  Recording can use memory above the cap. A string of n bytes can expand to
  4n + 2 bytes with escaping and quotes. The encoder and output staging
  buffer can each hold the whole encoding, each rounded up to a power of
  two. Allow up to about 16 times the input length in extra buffer capacity
  for a large string, plus record headers, continuation framing and any
  staged output. This estimate excludes allocator overhead and transient
  copies during growth. Output capacity persists until shutdown.
  Strict file replay exits 3 if the run leaves a stream declaration,
  nondeterministic result or continuation unread.
  Replay recomputes the check without a new tape event. With the same build,
  heap setting, starting state and sequence of program allocations and
  releases, replay refuses at the same allocation as recording. Concurrent
  allocation order can change which thread crosses first. A recorded run and
  its replay can reach the limit a little before a run without a tape. They
  also keep an environment (about 900 bytes) for each function whose body
  only returns a sum, difference or product of numbers, its parameters and
  their fields or elements, or one of these alone. In a program that loads
  modules, they keep observer state that nothing reads.
  Actual checked allocator failure prints “out of memory” and exits with
  status 71 without unwinding.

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

## Editions

**Status: Planned for 1.0.** Pre-1.0 binaries have no edition. Edition 1
is the language released as v1.0.0. Each module will compile under its own
package's nearest [`eigs.json`](PACKAGE_SPEC.md#reserved-edition-key).
The positive integer `edition` defaults to 1 in an existing manifest.
Without a manifest, a standalone script, REPL or embedded program uses the
binary's newest edition. A malformed manifest is an error. A newer edition
stops execution with status 3 and a diagnostic naming the requested edition
and supported range.

Editions bundle rare compiler changes to syntax, keywords, precedence,
name resolution, the prelude, loop-variable scope and lint defaults.
There are no per-fix switches. Modules share one VM and tape, so editions
cannot change value semantics, builtin results, observer predicates, the
tape format or the opcode ABI. Replay assumes the same program and manifests.

Argument-type errors always raise. `EIGS_STRICT` controls non-finite
arithmetic traps at run time and has no edition or manifest setting.
See [Stability](../../README.md#stability) for migration and support periods.

## Lexical structure

- Comments run from `#` to end of line.
- Blocks open with a `:` at the end of the introducing line and contain
  the following indented lines. Indentation must be consistent within a
  block; any increase opens one nesting level, so different nested blocks do
  not need to use equal-width increases. The formatter normalizes block
  indentation to four spaces per lexer nesting level. It preserves the
  original leading whitespace on continuation lines inside `()`, `[]`, or
  `{}`, while still normalizing operator spacing outside literals. String and
  f-string literal bytes are emitted verbatim, including physical newlines,
  indentation, trailing spaces, escapes, and interpolation text. Standalone
  comments are placed as Black and Ruff place them. A comment directly after
  a block opener takes the indentation of that block's first statement.
  Otherwise it keeps the deepest still-open block whose indentation does not
  exceed the comment's own column, unless the next statement is deeper, in
  which case it takes the next statement's depth. A comment at end of file
  takes depth zero. The formatter never adds or removes lines, because line
  numbers are part of a program's meaning: temporal queries such as
  `at <line>` address source lines, so every statement keeps its original
  line.
- Identifiers are `[a-zA-Z_][a-zA-Z0-9_]*`.
- Keywords include: `is of define as if elif else loop while for in
  return and or not null try catch break continue import match case
  unobserved local what who when where why how converged stable
  improving oscillating diverging equilibrium chaotic`.

```eigenscript
# this is a comment
x is 1   # trailing comments are fine
if x == 1:
    print of "block body is indented"
```
```output
block body is indented
```

## Values and types

EigenScript is dynamically typed. The runtime types are:

| type label | description | literal |
|---|---|---|
| `num` | signed int64 or 64-bit float | `42`, `3.14` |
| `str` | immutable byte string, including NUL | `"text"` |
| `list` | mutable ordered sequence | `[1, 2, 3]` |
| `dict` | mutable string-keyed map | `{"k": 1}` |
| `byte_buffer` | mutable array of unsigned bytes | `byte_buffer of 8` |
| `buffer` | flat mutable array of nums | `buffer of 8`, `zeros of 8` |
| `fn` | user-defined function / closure | `define` / `(x) => x` |
| `builtin` | native function | `print` |
| `null` | the null value | `null` |

`type of v` returns the type label as a string.

```eigenscript
print of (type of 1)
print of (type of "a")
print of (type of [1, 2])
print of (type of {"k": 1})
print of (type of null)
print of (type of print)
```
```output
num
str
list
dict
null
builtin
```

### Absence

`null` is the sole absence value. Its type name is `"null"`.
`coalesce` substitutes the default only for `null`. An untaken branch
creates no binding. An existing binding remains visible, and reading
an otherwise undefined name raises `undefined variable`. An executed
assignment of `null` creates a binding.

Missing dictionary and store keys and missing JSON paths yield `null`.
Use `has_key` on a dictionary (including a decoded JSON object) to
distinguish a missing entry from a stored null. `json_path` returns
`null` for JSON null and `""` for an empty JSON string. Malformed JSON
raises `value`. An unset environment variable yields `null`, while a
set but empty variable yields `""`. Invalid list indices raise
`index_range`. File read failures raise `io` with the OS reason.

`recv`, `try_recv` and `recv_timeout` return `[true, value]` on delivery,
including `[true, null]`. A drained close, empty poll or timeout yields
`[false, null]`. Use `channel_closed` to distinguish close from an empty
open channel. `task_recv` waits for a message and raises `deadlock` when
there is no possible sender.

| Probe | Result |
| --- | --- |
| `index_of` with no match | `-1` |
| `char_at` at end of input | `""` |
| `file_exists` for a missing path | `false` |
| `regex_match` with no matches | `[]` |
| `task_send` to a dead target | `false` |

### Equality

**Promise:** Structural for collections, by-value for scalars, by-identity
for functions and weak handles. Operands of different types are never
coerced. They compare unequal except for bool vs number, which raises.

- Numbers, strings, null: by value (`3 == 3.0`, `"a" == "a"`).
- Lists: equal iff same length and elementwise-equal (recursive).
- Dicts: equal iff same keys with equal values (order-independent).
- Buffers / text-builders: by contents.
- Functions, builtins and weak handles compare by identity.
- Mixed types: `"3" == 3` is `false`, never an error.
- The one exception: `bool` vs number raises at any depth, e.g. `true == 1` and `[true] == [1]` (#1637). A bool
  is never numerically equal to anything, and the raise keeps `(pred of x) == 1` from silently going false.

**Status:** Enforced — `tests/test_equality.eigs`, `tests/test_identity_weak.eigs`,
`values_equal()` in `eigenscript.c`.

### Ordering

**Promise:** Both operands must be the same comparable type — number/number
or string/string (lexicographic). Comparing mixed or uncomparable types
**raises** a runtime error (it does not silently return false).

**Status:** Enforced — `tests/test_coercion.eigs`.

### Coercion

**Promise:** None. EigenScript does not implicitly convert between types.
`+` adds two numbers or concatenates two strings; a mixed operand raises.
To build text from mixed types, use an f-string (`f"n={count}"`) or
`str of` / `num of`.

**Status:** Enforced — `tests/test_coercion.eigs`.

### Aliasing

**Promise:** Assignment binds a reference, it does not copy. Lists and
dicts are reference types: after `b is a`, mutating `b` (e.g. `b[0] is 9`)
also changes `a`. Numbers and strings are immutable, so sharing them is
unobservable. To get an independent copy, copy explicitly.

**Status:** Enforced (behavior) — `tests/test_call_semantics.eigs`.

## Variables and assignment

Assignment uses `is`. It is outward-mutable: if the name exists in an
enclosing scope, that binding is updated; otherwise a new binding is
created in the enclosing scope. `local name is expr` forces the binding
into the current scope even when an outer scope has the same name.
Nothing else decides where a write lands: reading the name's history
(`prev of x`, `when is x`), mentioning it in an inner function or lambda,
or a comprehension or `catch` name of the same name elsewhere in the
function does not make the write local.

This holds at **every** block form. A name first bound inside an `if`
body, a `loop while` body or a `for` body is visible after the block, in
exactly the same way, whether the block is at module level or inside a
function — `local` is the only way to confine a binding to the block.

```eigenscript
x is 42
x is x + 1
print of x

name is "outer"
define demo as:
    local name is "inner"
    return name
print of (demo of null)
print of name
```
```output
43
inner
outer
```


Field and index assignments accept a name or a parenthesized expression
followed by one or more accesses. Both `(f of obj).n is 5` and
`(f of xs)[0] += 1` evaluate the call once and mutate the returned container.

Compound assignment operators update in place: `+= -= *= /= //= %= &= |= ^=
<<= >>=`. They work on plain names, dict fields, and indexed elements.

```eigenscript
total is 10
total += 5
total *= 2
print of total

d is {"hits": 0}
d.hits += 3
print of d.hits

xs is [1, 2, 3]
xs[1] += 10
print of xs
```
```output
30
3
[1, 12, 3]
```

### Binding scope

A skipped branch creates no binding. At module scope and inside functions,
reading the name raises `undefined variable` unless it was already bound.
An assignment of `null` creates a binding when it runs.

```eigenscript
define lookup(enabled) as:
    if enabled:
        result is null
    return result

print of (lookup of true)
try:
    print of (lookup of false)
catch err:
    print of err.kind
```
```output
null
undefined_name
```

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
- Name resolution walks the scope chain; an unresolved name raises a catchable
  `undefined variable` error.
- Functions resolve referenced names at call time (late binding), so
  mutual recursion works regardless of definition order; but a *top-level*
  call must follow the definition in source order.

**Status:** Enforced — `tests/test_closures.eigs`,
`tests/test_scope_semantics.eigs`.

### Destructuring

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

## Numbers and arithmetic

Numbers have two kinds: signed int64 and 64-bit float. `type of` reports
`"num"` for both; `num_type of` reports `"int"` or `"float"`, and null
for a non-number. Decimal integer literals within int64 are exact ints.
A decimal point or exponent makes a float; an out-of-range decimal integer
literal falls back to float. A hex integer literal must have a value below
2^64. Its bits give a signed two's-complement int64, so `0x8000000000000000`
is -9223372036854775808 and `0xFFFFFFFFFFFFFFFF` is -1. Leading zeros do
not count toward the limit. At 2^64 and above, parsing fails with a
diagnostic naming the literal. `--lint` reports it and `try_parse` returns
`false` for the source.

Int `+`, `-` and `*` preserve the int kind and raise `value` on int64 overflow.
Unary minus and `abs` also raise on INT64_MIN. Mixed int/float arithmetic
converts the int to float; comparison across kinds is exact, including
above 2^53. `/` returns float; `//` floors (an int for two ints, a float otherwise).
`%` is floor modulo for both kinds, with the sign of the divisor. Both int
operators are exact, and `INT64_MIN // -1` raises `value` while
`INT64_MIN % -1` is the int 0. Int floor division and int modulo by zero
raise `value`. `/` always uses float arithmetic: a nonzero number divided
by zero gives a signed infinity, and `0 / 0` gives NaN. Float or mixed `% 0`
gives NaN; float or mixed `// 0` follows `floor(x / 0)`. Builtin result kinds
are documented individually; int-preserving
arithmetic and reductions use checked int64 operations.

Floats use Python’s shortest round-trip spelling: integral floats retain
`.0`, negative zero prints as `-0.0`, and ints print their exact decimal
digits. `print`, `write`, `str`, f-strings, JSON and store records share
this number writer. There is no exponent operator; use
`pow of [base, exp]`.


`//` floors the quotient; `%` has the divisor's sign. `//=` applies the same
operation to its assignment target, like `/=`. Zero divisors raise `value`
for int `//` and `%`; float forms follow IEEE arithmetic. Two ints produce an int for
`//` and `%`; a float operand produces a float. `/` always produces a float.
Float and mixed `//` use Python’s `divmod` quotient correction: `1.0 // 0.1`
is `9.0`, and `1e-300 // -1e300` is `-1.0`. `//=` uses the same rule.

```eigenscript
x is -7
x //= 2
print of [x, 7 // -2, -7 % 3, 7 % -3, -7.5 % 2]
print of [num_type of (7 // 2), num_type of (7.0 // 2)]
y is 1.0
y //= 0.1
print of [1.0 // 0.1, 1 // 0.1, 1e-300 // -1e300, y, num_type of y]
```
```output
[-4, -4, 2, -2, 0.5]
["int", "float"]
[9.0, 9.0, -1.0, 9.0, "float"]
```

Numeric literals accept the usual decimal forms plus a leading or
trailing dot and scientific notation: `.5`, `1.`, `1e5`, `1E5` are all
single numbers. Hexadecimal *integer* literals are lexed explicitly:
`0x10`/`0X10` is 16, digits `0-9a-fA-F`, and the literal ends at the
first non-hex-digit character. Hex-float forms (`0x1p4`, `0xA.8`) are
not numbers. A malformed form like `1.2.3` is a parse error.

```eigenscript
print of (7 + 3)
print of (7 - 3)
print of (7 * 3)
print of (7 / 2)
print of (7 % 3)
print of (1 / 3)
print of (pow of [2, 10])
print of (abs of -5)
```
```output
10
4
21
3.5
1
0.3333333333333333
1024.0
5
```

Integer floor division and integer modulo by zero raise a runtime error.
Uncaught it halts with exit 1; caught, the bound error's `kind` is `"value"`.

```eigenscript
try:
    x is 10 // 0
catch e:
    print of e.kind
    print of "still running"
```
```output
value
still running
```

### The numeric model (deliberate position)

The numeric kinds are signed int64 and IEEE-754 f64; there is no
bigint or decimal type. This is a chosen position, not an oversight; the
consequences are contracts you can rely on:

The IEEE 754 default floating-point environment is part of number semantics.

- **Float integer exactness ends at 2^53.** Whole floats up to `9007199254740992`
  are exact; past that the gaps between representable values exceed 1, so
  `+ 1` can be invisible. For exact identifiers, counters, and money-in-cents, keep values in
  the int kind rather than converting them to float. Bitwise operations preserve all int64 bits and return ints; integral float
  operands convert only when they are exactly representable as int64.
- **Float arithmetic follows IEEE 754.** Overflow gives signed infinity;
  there is no `±1e308` clamp. `1.0 / 0` is `inf`, `-1.0 / 0` is `-inf`,
  and `0.0 / 0` and float modulo by zero are NaN. `sqrt of -1` and
  `asin`/`acos` outside `[-1, 1]` return NaN; `log of 0` returns `-inf`.
  NaN is unequal to every value, including itself, even inside a list, dict
  or buffer. Comparing NaN never raises or changes math flags.

`log2` and `log10` compute base-2 and base-10 logarithms with the platform
math library. Like `log`, both map over lists and buffers and return floats.

`log1p of x` and `expm1 of x` use the C library’s accurate near-zero forms of
ln(1+x) and exp(x)-1, preserving signed zero and tiny inputs. Both map over
lists and buffers. `log1p of -1` gives `-inf`, smaller inputs give NaN, and
`expm1` overflow gives `inf`; `EIGS_STRICT=1` traps these non-finite results.

### Argument guards and arithmetic traps

An argument guard rejects a wrong type, a short or surplus argument list, a wrong container, or a non-numeric element; an arithmetic trap rejects a non-finite arithmetic result, including one produced from an already non-finite operand. Argument guards are unconditional; `EIGS_STRICT` controls only the arithmetic trap:

| `EIGS_STRICT` state | argument guards | non-finite arithmetic |
|---|---|---|
| unset or empty (default) | raise | IEEE value |
| `0` | raise | IEEE value |
| `1` | raise | raise |

No answer to a type error depends on `EIGS_STRICT`: an argument that violates
a builtin's documented type contract raises `type_mismatch` in every state.
A builtin documented only as `name of null` accepts `null` or `[]`. Other values raise `type_mismatch` before any I/O, state change or tape record.
The census separately classifies explicitly any-valued positions and valid
values that reach a documented non-type error. Bools rejected by numeric argument
contracts raise at any list or dictionary depth.

Indices, counts, bytes, durations and JSON numbers must be finite. Storage
and ordinary reads preserve IEEE values. List and buffer arithmetic follow
the scalar trap rule.


  ```eigenscript
  print of ((pi of null) == (pi of []))
  try:
      print of (pi of 3)
  catch e:
      print of e.kind
  not_a_number is sqrt of -1
  print of [not_a_number == not_a_number, num_type of not_a_number]
  print of (log of 0)
  print of [(asin of 2) == (asin of 2), (acos of 2) == (acos of 2)]
  ```
  ```output
  true
  type_mismatch
  [false, "float"]
  -inf
  [false, false]
  ```

  With `EIGS_STRICT=1`, each out-of-domain call above instead raises `value`.
  A `false`, `0`, `""` or `null` that is a genuine *answer* is untouched
  in every `EIGS_STRICT` state: `try_parse` of invalid syntax still returns `false`, `task_alive`
  of a finished task returns `false` with its original handle, `char_at` past the end is still `""`,
  and `num` accepts numeric text. A list passed to `num` raises
  `type_mismatch` in every mode.
  A return expression alone does not distinguish a type guard from a
  documented answer. `tools/strict_differential.sh` checks the distinction
  that can be executed: a guard probe must raise in every `EIGS_STRICT` state,
  and a pinned documented answer must not.
  Fixed- or optional-shape builtin argument lists reject surplus outer elements with a catchable `type_mismatch` error naming the builtin and maximum width, in every `EIGS_STRICT` state. Every argument guard raises before the call's mutation, I/O and tape effects. Scalar overloads, lists used as data and genuinely variadic arguments keep their documented meaning.

  Indexing, iteration and `get_at` return stored IEEE values in every mode.

  JSON parse failure in `json_path` raises a catchable `value` error naming
  the position in every state. JSON `false`, `null` and absent keys remain
  answers. Wrong-typed arguments in the sentinel and falsy families raise
  `type_mismatch`; a sentinel for valid-but-absent input is unchanged.
  Int overflow and int `// 0`/`% 0` raise in every `EIGS_STRICT` state.
  Byte consumers such as `str_from_bytes` and the `zlib_*` forms likewise
  reject a nonnumeric list element with a builtin-named `type_mismatch` error in every `EIGS_STRICT` state. `str_from_bytes` validates and preserves every byte, including zero.
- **Integer bitwise ops act on int64, exact past 2^32.** `&` `|` `^` `~` `<<`
  `>>` and their `bit_*` builtin forms interpret operands as 64-bit integers, so
  `1 << 40` is exact where an f64 mantissa alone would not help. An operand that
  is not an exact integer in `[-2^63, 2^63)` raises a `value` error (see
  [Bitwise operators](#bitwise-operators)). This is the
  seam for checksums, hashing, and byte protocols (see docs/reference/BUILTINS.md).

```eigenscript
print of (9007199254740992 + 1)
print of (9007199254740993 == 9007199254740992)
print of (1e308 * 10)
print of (bit_and of [0xFFFFFFFF, 0xFF])     # int64 bitwise
print of (bit_shl of [1, 40])                # exact past 2^32
```
```output
9007199254740993
false
inf
255
1099511627776
```

Ints are exact throughout int64; floats follow IEEE arithmetic. Bigint
and decimal arithmetic remain library needs rather than additional core kinds.

### Numeric guarantees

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
  See [Argument guards and arithmetic traps](#argument-guards-and-arithmetic-traps) for the three `EIGS_STRICT` states.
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
  Indexing and `buf_get` return infinities and canonicalize NaNs without
  changing the stored bits, even with `EIGS_STRICT=1`. Use `buf_get_bits`
  for the payload. Reductions such as `sum` perform IEEE arithmetic and
  trap non-finite results when strict arithmetic is enabled.
  Structural equality, including observer snapshots,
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

`trim of s` removes surrounding ASCII spaces, tabs, newlines, carriage returns,
vertical tabs and form feeds. Interior whitespace and other bytes are preserved.

`index_of of [s, needle, start]` searches from byte `start` (default zero)
and returns the absolute byte index of the first match or -1.
Negative starts clamp to zero. A start past the end misses even for an
empty needle, which otherwise matches at the start position. A start
inside a UTF-8 sequence is a valid byte offset. Integral floats are
accepted. Fractions and numbers outside int64 raise `value`. Non-string
operands or a nonnumeric start raise `type_mismatch` in every mode.

Strings are immutable. `+` concatenates (both operands must be strings
— there is no implicit coercion). `len of s` gives the length. Strings
support indexing, negative indexing, and half-open slicing `s[start:end]`.

```eigenscript
s is "hello"
print of (s + " " + "world")
print of (len of s)
print of s[1]
print of s[-1]
print of s[1:4]
print of s[2:]
print of s[:2]
```
```output
hello world
5
e
o
ell
llo
he
```

In both strings and f-strings, `\n`, `\t`, `\r`, `\\` and `\"` insert a
newline, tab, carriage return, backslash and double quote respectively.
`\xNN` inserts one byte from exactly two hexadecimal digits. `\u{X...}`
encodes a Unicode scalar value as UTF-8 and requires at least one hex
digit. For example, `"\xff"` contains the single byte 255 and `"\u{ff}"`
contains the two UTF-8 bytes of `ÿ`. The lexer rejects surrogate values
(U+D800 through U+DFFF), values above U+10FFFF, malformed escapes and
unknown escapes. `\0`, `\x00` and `\u{0}` each produce the same byte as
`chr of 0`. Strings preserve all byte values. A dictionary key or a C string
argument such as a path, environment name, subprocess argument, POSIX
regular expression or its subject raises `value` on an embedded NUL.

`regex_find` and `regex_replace` search left to right for non-overlapping
matches. The start anchor `^` refers to the beginning of the original
text, including when the preceding match was empty. Word boundary
extensions such as `\b` depend on the host's regular expression library.
If the library reports memory exhaustion during compilation or search,
`regex_match`, `regex_find` and `regex_replace` raise `limit`. Other
reported regex errors raise `value`. A failed search discards any partial
matches or replacements.

F-strings interpolate expressions inside `{}`. Use `\{` and `\}` for
literal braces. For example, `f"\x41da paid \u{20AC}{2}"` renders as
`Ada paid €2`.

```eigenscript
name is "Ada"
year is 1815
print of f"{name} was born in {year}"
print of f"sum = {1 + 2 + 3}"
```
```output
Ada was born in 1815
sum = 6
```

Each `{…}` is converted with the builtin string conversion, the one `str`
names at startup. Rebinding `str`, in any scope, changes only your own
`str of` calls, never an f-string (#1322):

```eigenscript
define str(x) as:
    return "mine"
print of f"<{5}>"
print of (str of 5)
```
```output
<5>
mine
```

Convert explicitly with `str of n` and `num of s`. `num of` accepts
exactly the numeric-literal grammar, with an optional sign and surrounding
ASCII whitespace (N10). Decimal integer text fitting int64 gives an int.
A point/exponent or decimal overflow gives a float. Hex text uses the same
64-bit two's-complement interpretation as a literal. If the hex digits
represent 2^64 or more before applying the sign, `num of` raises `value`
in every `EIGS_STRICT` state. Partial or empty text, `_`, `0b`/`0o`, hex
floats, `inf` and `nan` also raise `value` in every state.

```eigenscript
print of ("value is " + (str of 42))
print of ((num of "10") + 5)
print of (num of "0xFF")
try:
    print of (num of "zebra")
catch e:
    print of e.kind
print of [sum of ([]), mean of ([]), mean of (buffer of 0)]
print of [round of 2.5, round of -2.5, round of -0.0]
print of [str of 0.10000000000000002, str of -0.0]
try:
    print of (num of ([1, 2]))
catch e:
    print of e.kind
```
```output
value is 42
15
255
value
[0, 0.0, 0.0]
[3, -3, 0]
["0.10000000000000002", "-0.0"]
type_mismatch
```


Empty `min`/`max` raises `value` in both call forms (R1.6b-D2); empty
`sum` remains int zero (C2). `sign_extend` sign-extends the low bits of its
value, as its row in BUILTINS.md says.

Counts and indices are ints. `to_int of x` returns an int unchanged or converts
a whole float exactly to int64. Fractions, infinities, NaN and out-of-range
floats raise `value` in every mode. Other types raise `type_mismatch`.
`floor`, `ceil` and half-away-from-zero `round`
return an int when the result fits int64. `min`/`max` return the winning
argument with its kind; the first ordering-equivalent argument wins a tie
(R22-1). Any NaN argument
propagates as NaN. `num` requires a complete numeric-literal string (N10). JSON integer text fitting int64
decodes exactly (N14).

### Numeric edge cases

A required numeric operand must be an int or a float. A bool, a string
containing digits or `null` cannot stand in for one. In particular, a list
reduction must visit and validate its elements even if an earlier NaN has
already determined the result. Skipping an element would silently change
the sample. There is no missing-number sentinel. Filter missing observations
explicitly before reducing them. An optional argument that documents
`null` as omission (for example, the SGD learning rate) selects its
default instead. A container operation such as `len` measures structure
and need not read its elements as numbers.

| Operation | Rule and reason |
| --- | --- |
| Empty reductions | `sum` of an empty list returns int zero, the additive identity. Empty list and buffer `mean` and `norm` return `0.0`. This keeps empty tensor batches usable without evaluating `0 / 0`, even under strict arithmetic. Check the count first if an empty sample must be distinguished from a zero mean. Empty `min` and `max` raise because there is no winning argument to return. |
| NaN and signed zero | Reductions propagate NaN so a bad observation stays visible. Sorting retains it and places it last to give a repeatable order. The order distinguishes zero signs even though numeric equality does not. A dict requires an explicit string key, so key lookup never has to choose an equality rule for NaN. |
| Integer arithmetic | Checked overflow prevents an apparently valid value of the opposite sign. Use an explicit width operation to request wrapping or saturation. Its operands must already fit the width so that narrowing an input cannot silently change the calculation. Bit operations use 64-bit patterns. |
| Float arithmetic | Transcendentals and floating tensor kernels work in binary64. Large integers can lose low bits on entry. Compare integers directly when those bits matter. Default arithmetic returns IEEE results for invalid operations and overflow so a computation can inspect the result and flags. A sum of products starting at positive zero can lose the sign of a negative zero product. The last bits of a library function or a reassociated reduction need not agree with another implementation. |
| Rounding and text | `round` takes halfway cases away from zero for symmetric treatment of positive and negative magnitudes. An int result has only one zero. Finite float text retains enough digits and the float kind to recover the value, including the sign of zero. The display words for non-finite results are outside the numeric literal grammar. |
| Conversions | Exact integer arguments protect indices, byte values, handles and counts from truncation or redirection. A converted value must still satisfy the receiving operation's range and resource limits. Finite controls such as gains and learning rates have a narrower domain than IEEE data cells. Use `f64_bits` for non-finite bit patterns. |

The [C embedding API](EMBEDDING.md#value-handles) follows Lua’s numeric
accessors: `eigs_value_new_int` constructs an exact int64, `eigs_value_is_int`
tests the stored kind (`lua_isinteger`), and `eigs_value_as_int` reports
whether a number converts exactly to int64 (`lua_tointegerx`).
`eigs_value_as_num` converts either kind to double (`lua_tonumber`);
`EIGS_TYPE_NUM` covers both.

LSP hover on a numeric literal reports `int` or `float` from the literal’s
kind: `3.0` remains a float even though its value is integral.

```eigenscript
print of [type of 3, num_type of 3, num_type of 3.0]
print of [9007199254740993, 3.0, -0.0]
print of [num_type of (len of "abc"), num_type of (floor of -2.5)]
print of [num of "9007199254740993", num_type of (num of "3.0")]
print of [num_type of (min of [3, 3.0]), num_type of (min of [3.0, 3])]
print of (json_path of ["{\"n\":9223372036854775807}", "n"])
try:
    min of []
catch e:
    print of [e.kind, (index_of of [e.message, "min"]) >= 0]
try:
    print of (num of "12abc")
catch e:
    print of e.kind
```
```output
["num", "int", "float"]
[9007199254740993, 3.0, -0.0]
["int", "int"]
[9007199254740993, "float"]
["int", "float"]
9223372036854775807
["value", true]
value
```

### Text and Unicode (bytes by definition)

A `str` is a **byte string**, and that is a deliberate, documented position, not
an accident. `len`, `char_at`, `[]` indexing, and slicing all operate on
**bytes**, not characters. Source is UTF-8, so a non-ASCII literal is stored as
its UTF-8 bytes and round-trips exactly through concatenation, f-strings, and
printing — you just don't get character indexing for free.

```eigenscript
print of (len of "hello")
print of (len of "héllo")
euro is "€"
print of (len of euro)
print of (euro == "€")
print of ("price: " + euro)   # f-strings / concat are byte-wise, multibyte-safe
```
```output
5
6
3
true
price: €
```

This is the Lua-shaped choice: it keeps the runtime zero-dependency and the
freestanding profile viable, at the cost of native character semantics. When you
need those — counting codepoints, indexing by character, validating input —
`lib/utf8.eigs` decodes UTF-8 over the byte string (`utf8_len`,
`utf8_codepoints`, `utf8_at`, `utf8_char_at`, `utf8_validate`). Native
UTF-8-by-construction is deliberately **not** adopted: it would ripple through
the VM, JIT, AOT, and every tool, for a bill this scale doesn't need.

`utf8_validate` checks RFC 3629, including shortest forms and the Unicode scalar
range. The scalar and list encoders raise `value` for surrogates and out-of-range
code points. U+0000 encodes as one byte. JSON encoding raises
`value` for invalid UTF-8 in a string or dictionary key.
`chr of [codepoint, "utf8"]` encodes one scalar for the UTF-8 library.
The single-number form of `chr` writes one raw byte in 0–255.

### Byte strings

**Promise:** A string is a sequence of **bytes**, not Unicode codepoints.
- `len` returns the **byte** count (`len of "café"` is 5, not 4).
- Indexing `s[i]` returns the one-byte string at byte offset `i`; all string
  builtins (`split`, `index_of`, `char_at`, `contains`, `upper`/`lower`, …)
  operate bytewise. A multi-byte UTF-8 sequence is therefore split by
  byte-offset operations — this is the documented consequence of the byte
  model, not a bug.
- A NUL in a dict key, path, environment name, subprocess argument or POSIX regex pattern or subject raises `value`.
- Strings are immutable; comparison (`==`, `<`) is bytewise.
- String literals and f-strings recognize `\n`, `\t`, `\r`, `\\` and `\"`.
  `\xNN` inserts one byte from two hexadecimal digits. `\u{X...}` inserts
  the UTF-8 encoding of a Unicode scalar value written in hexadecimal.
  Malformed escapes, surrogates (U+D800 through U+DFFF) and values above
  U+10FFFF are lex errors. All 256 byte values are valid. `\0`, `\x00`
  and `\u{0}` encode a single zero byte. F-strings also recognize `\{` and `\}`
  for literal braces. Unknown escapes are lex errors.

Unicode-correct length, indexing, and iteration are intentionally **out of
core scope**: they are an O(n) walk or a per-string index cache, a poor trade
for the runtime's targets. They may be added later as **opt-in helpers**
(e.g. `utf8_len`, `utf8_chars`) — purely additive, so this promise does not
foreclose them.

**Status:** Enforced — `builtin_len` (byte count) and the string index paths
in `builtins.c` / `vm.c`.

## Booleans, comparison, and logic

`bool` is a type of its own with two values, the keywords `true` and `false`
(#1637). Comparisons (`== != < <= > >=`), `not`, the observer predicates, and
every predicate builtin and `lib/` predicate return a `bool`. `print` and
`str` give `true`/`false`; `json_encode` writes JSON's `true`/`false` and
`json_decode` reads them back as bools. Logical operators are the words `and`,
`or`, `not`; `and`/`or` return one of their operands (not necessarily a bool),
and `not` always returns a bool.

Truthiness is unchanged: `0`, `0.0`, `null`, `""`, `[]`, `{}`, `false`, an
empty buffer and an empty text builder are falsy; every other value,
including `true`, is truthy.

Operator precedence from tighter to looser is: calls/postfix operations;
arithmetic unary `-` and bitwise unary `~`; multiplicative, additive, shift
and bitwise operators; comparisons (`< <= > >= == !=`); `not`; `and`; `or`;
and the pipe operator. Thus `not 1 < 2` means `not (1 < 2)`, while
`(not 1) < 2` explicitly compares a bool and raises. Repeated `not` associates
to the right.

```eigenscript
print of (3 > 2)
print of (3 < 2)
print of (3 == 3)
print of (3 != 3)
print of (3 >= 3)
print of (1 and 0)
print of (1 or 0)
print of (not 0)
print of (type of true)
```
```output
true
false
true
false
true
0
1
true
bool
```

A bool is not a number. Type guards raise in every `EIGS_STRICT` state:

- Arithmetic, ordering (`<`, `sort`), indexing, slice bounds, `range`, an
  `at` line and a `when` ordinal raise on a bool, and so do `==` and `!=`
  between a bool and a number.
- A builtin raises when it is given a bool anywhere it does not take one: as
  its argument, at a position of its argument list, or as an element of a
  list it reads as numbers (`sum of [1, true]`). The
  positions that DO take a bool are few and reviewed: printing and
  conversion (`print`, `write`, `str`, `type of`, `json_encode`), the
  observer, `assert`'s condition, `write_bytes`'s append flag, and the
  element slots of containers and channels (`append`, `set_at`, `dict_set`,
  `fill`, `list_insert_at`, `send`, a `json_build` value). The full list is
  `tests/bool_fuzz_anyvalue.txt`; `tests/test_bool_fuzz.sh` puts `true` and
  `false` into every argument slot of every builtin and checks it.

So a check written against the old `1`/`0` answers fails loudly instead of
quietly flipping: write `if pred of x:` or `(pred of x) == true`. The membership builtins `list_contains` and
`list_index_of` search with the same comparison and raise the same way, so an
old 1/0 membership test cannot quietly flip from found to not-found. Every
other mixed-type pair is simply unequal
(`null == false` is `false`, `"true" == true` is `false`). A bool converts to
a number only explicitly, by branching on it; `num of b` raises.

```eigenscript
try:
    print of (true + 1)
catch e:
    print of e.message
try:
    print of ((1 < 2) == 1)
catch e:
    print of e.message
xs is [10, 20, 30]
try:
    print of xs[(1 < 2):]
catch e:
    print of e.message
try:
    print of (sum of [1, 2 > 1])
catch e:
    print of e.message
print of (null == false)
n is 0
if 2 > 1:
    n is 1
print of n
```
```output
cannot apply '+' to bool and num
cannot compare bool and num with '=='
slice bound must be an integer or null, got bool
sum: argument 2 is a bool, which sum does not take there
false
1
```

Use `same_object of [a, b]` to distinguish equal but separate lists, dicts,
buffers and functions. Scalars compare by value. Strings have no identity.
`identity_key of a` returns a replay-stable string for a dict key.
`weak_ref of a` observes a container or user function without retaining it.
`weak_get of handle` returns the live target or null, collecting cycles if needed.
Keys and weak operations require single-threaded execution. Cooperative
tasks can share weak handles.

Object identity also applies to byte buffers, text builders and registered
builtins. Two different scalar kinds compare false except for numeric
comparisons across int and float. String interning is invisible, so there
is no string address for EigenLua's `%p`. Each runtime assigns positive
decimal keys on first request and never reuses them. Replaying the same
requests in order needs no addresses or additional tape records. Keys
do not retain objects. Scalar arguments to `identity_key` raise a type error.

Each call to `weak_ref` creates a new handle of type `weak`. Under `==`
and `same_object`, a handle equals only itself. Two names for one handle
compare equal. Two handles for one target compare unequal, even after the
target expires. The same rule applies to `list_contains` and to handles
compared as dict values.

For live targets, `same_object of [weak_get of one, weak_get of two]`
tests whether both handles refer to the same object. If both targets have
expired, this compares two `null` values and returns `true` even if the
targets were different. To require a live match, check both results for
`null` before comparing them. A successful read holds a strong reference.
The helper in [BUILTINS.md](BUILTINS.md) keeps both results local so it
releases those references when it returns.

The last strong drop clears an acyclic target unless a collector pin
delays reclamation. Unreachable cycles and objects held only through
such pins clear at collection. A read first looks for a chain of owning
references to its target from an active frame, the global scope, a loaded
module or a suspended task. Each of those holds its references outside the
heap, so a collection would keep the target. The read keeps the chain it found
and follows it again next time, at a cost set by the chain's length. It searches
again only when the chain no longer ends at the target. After a search finds
nothing, the read skips further searches for a doubling number of reads.
Without a chain, the read uses the checks below.
After a full collection the runtime tracks reference
drops. Before promotion it checks whether the objects affected by those
drops are still reachable from outside their graph, excluding collector
pins. For a single affected container, an earlier internal reference
count remains an upper bound while its graph contains only ordinary
containers and no new container edge has been installed. A count above
that bound after subtracting the pin proves external support.
If the check fails, or capture or parallel execution invalidates
the baseline, it collects before reading the target again. These checks use program events and
current owners, independent of elapsed time and tape position.
A successful read creates a strong reference. A cleared handle always reads null.
Suspended frames and retained history count as owners. Sending a handle
to another task preserves its original target even when sending the
container itself would make a copy. The runtime refuses key and weak
operations during native parallel execution or with multiple attached
threads. There are no finalizers.

Equality on lists and dicts is structural (deep). A NaN float is unequal
to itself, including inside a list or dict compared with itself:

```eigenscript
not_a_number is 0.0 / 0
xs is [not_a_number]
d is {"value": not_a_number}
print of [not_a_number == not_a_number, xs == xs, d == d]
```
```output
[false, false, false]
```

Finite values compare by content:

```eigenscript
print of ([1, [2, 3]] == [1, [2, 3]])
print of ({"a": 1} == {"a": 1})
print of ({"a": 1} == {"a": 2})
```
```output
true
true
false
```

A deep comparison walks the pairs in order (lists by index, dicts in the
left operand's key order) and stops at the first unequal pair. A bool/number
pair raises when the walk reaches it, so whether `[x, true] == [y, 1]` raises
depends on the pairs before it: an earlier unequal pair answers `false`
first.

```eigenscript
print of ([1, true] == [2, 1])
try:
    print of ([2, true] == [2, 1])
catch e:
    print of e.message
```
```output
false
cannot compare bool and num with '=='
```

### Truthiness

**Promise:** Falsy values are `0`, `false`, `""`, `[]`, `{}`, `null`, an empty
buffer and an empty text builder. Everything else is truthy (including
functions).

**Status:** Enforced — `tests/test_coverage_v2.eigs` (CV2-87/88).

## Bitwise operators

`& | ^ << >> ~` operate on nums as 64-bit two's-complement integers.
Note `^` is XOR, not exponentiation. The
`bit_and`/`bit_or`/`bit_xor`/`bit_not`/`bit_shl`/`bit_shr` builtins
are the SAME operation in call form — one semantics, two spellings —
so the full unsigned-32-bit range (device registers, CRC polynomials)
works identically through either:

```eigenscript
print of (12 & 10)
print of (12 | 10)
print of (12 ^ 10)
print of (1 << 4)
print of (16 >> 2)
print of (~0 & 255)
print of (0xEDB88320 & 0xFFFFFFFF)
print of (bit_and of [0xEDB88320, 0xFFFFFFFF])
print of (bit_shl of [1, 32])
```
```output
8
14
6
16
4
255
3988292384
3988292384
4294967296
```

Every operand, the shift count included, must be an **exact integer** in
`[-2^63, 2^63)`, Lua 5.4's rule. A fractional operand or one outside int64
has no integer representation, and the operation raises a catchable
`value` error instead of truncating.

Bitwise operators and `bit_*` builtins return ints, including when an
operand is an integral float. They use Lua 5.4's 64-bit shift rules: `>>`
zero-fills; a negative count shifts in the opposite direction; a count of
64 or more, or -64 or less, gives zero. Each operand must be an exact int64;
a fractional or out-of-range float raises `value`.
The same operand rule applies to `popcount`, `ctz` and `clz`. They count set bits,
trailing zeros and leading zeros in the 64-bit representation and return ints.

```eigenscript
print of [1 << 64, 1 << -1, -1 >> 1, 8 >> -1, 1 << 63]
print of [bit_shr of [-1, 1], bit_shl of [8, -1], num_type of (3.0 & 1)]
print of [popcount of -1, ctz of 12, clz of 12, ctz of 0, clz of 0]
```
```output
[0, 0, 9223372036854775807, 16, -9223372036854775808]
[9223372036854775807, 4, "int"]
[64, 2, 60, 64, 64]
```

The operand checks also apply to shift counts:

```eigenscript
print of ((-9223372036854775808 | 0) == -9223372036854775808)
print of (1 << 64)
try:
    print of (1.5 | 0)
catch e:
    print of e.kind
try:
    print of (1 << 0.5)
catch e:
    print of e.message
try:
    print of (bit_and of [1e30, 1])
catch e:
    print of e.kind
```
```output
true
0
value
'<<': number 0.5 has no integer representation
value
```

### Bitwise guarantees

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
The x86-64 JIT can compile integer bitwise operations. The same rules apply
when the interpreter executes them.

## Conditionals

`if` / `elif` / `else`, each introducing an indented block. The
condition is any expression, tested for truthiness.

```eigenscript
x is 15
if x > 20:
    print of "big"
elif x > 10:
    print of "medium"
else:
    print of "small"
```
```output
medium
```

## Loops

`loop while cond:` repeats while the condition is truthy. `for v in
seq:` iterates a list, buffer, or `range of n` (0 to n-1). The iteration
length is **fixed at loop entry**: mutating `seq` inside the body is
well-defined — the loop visits the indices that existed when it started,
reading each element live, so appending does not extend the loop and
removing stops it early (rather than looping forever or reading past the
end). `break` and `continue` behave conventionally and do not escape
function-call boundaries. A `break` or `continue` with no enclosing loop — including
inside a function body that has no loop of its own — is a **compile
error** (`'break' outside a loop`), not a silent no-op.

```eigenscript
i is 0
loop while i < 3:
    print of i
    i is i + 1

for v in [10, 20, 30]:
    print of v

for k in range of 5:
    if k == 1:
        continue
    if k == 3:
        break
    print of k
```
```output
0
1
2
10
20
30
0
2
```

## Lists

`list_remove_at` requires an existing zero-based position. `list_insert_at` also accepts the length to append. Negative or excessive positions raise `index_range` before mutation.

Lists are mutable, heterogeneous, zero-indexed. They support negative
indexing, half-open slicing with optional bounds, `append`, `len`,
element assignment, comprehension, and destructuring.

```eigenscript
xs is [10, 20, 30, 40]
print of xs[0]
print of xs[-1]
print of xs[1:3]
print of xs[2:]
xs[1] is 99
print of xs
append of [xs, 50]
print of (len of xs)
```
```output
10
40
[20, 30]
[30, 40]
[10, 99, 30, 40]
5
```

List comprehensions support an optional filter:

```eigenscript
xs is [1, 2, 3, 4, 5]
print of [v * v for v in xs]
print of [v for v in xs if v % 2 == 0]
```
```output
[1, 4, 9, 16, 25]
[2, 4]
```

The iterable is evaluated in the enclosing scope, but the comprehension
variable has a lexical scope covering only the filter and result expression.
It never creates or overwrites an enclosing binding. This is true for success,
empty input, and every error path (including iterator, filter, and result
errors); explicit side effects performed by the filter or result expression
are not rolled back. A closure made there keeps the local binding alive.

The name after `catch` is likewise local to its handler. Entering or leaving a
handler, normally or by another error, neither creates nor overwrites that name
in the enclosing scope.

Destructuring assignment unpacks a list into names:

```eigenscript
[a, b, c] is [1, 2, 3]
print of (a + b + c)
```
```output
6
```

Out-of-range indexing is a runtime error (catchable with `try`; the
caught value is a `{kind, message, file, line, frames}` dict — see
[Error handling](#error-handling)):

```eigenscript
xs is [1, 2]
try:
    v is xs[10]
catch e:
    print of e.kind
    print of e.message
```
```output
index_range
index 10 out of range (list length 2)
```

### Indexing

**Promise:** An index must be an integer in `[-length, length)`.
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

## Dictionaries

Dicts map string keys to values. Access fields with dot syntax or
`d["key"]`; assign the same way (assignment creates the key if absent).
`keys of d` lists the keys; `len of d` counts entries.

```eigenscript
d is {"name": "Ada", "year": 1815}
print of d.name
print of d["year"]
d.field is "computing"
d["honor"] is "first programmer"
print of (len of d)
print of (keys of d)
```
```output
Ada
1815
4
["name", "year", "field", "honor"]
```

Nested structures compose naturally:

```eigenscript
app is {"config": {"debug": 0}, "users": [{"id": 1}, {"id": 2}]}
app.config.debug is 1
print of app.config.debug
print of app.users[1].id
```
```output
1
2
```

Key names are not restricted by the keyword table: after `.` nothing but
a field name can appear, so any word — including keywords like `loop`,
`in`, or `when` (common in `json_decode` output) — works as a dot key,
read or write, at any chain depth.

```eigenscript
ev is {"when": 3, "loop": 1}
ev.loop is ev.loop + 1
print of ev.when
print of ev.loop
```
```output
3
2
```

### Stored records

Store handles carry integer `_store_id` and `_store_gen` fields. Every store operation requires exact, in-range integer handle fields; integral floats convert, while fractional, non-finite or out-of-range numeric fields raise `value` before store access (R1.6f-D1). `store_count` returns an integer.

A failed store write, flush or close raises `io` with the path and system
error. Another process can reopen the store and read the state from the last
successful call. Later writes and `store_close` on that handle raise the first
error again. Even a failed `store_close` releases the handle, so closing it
again raises `value`. If the runtime closes a store at exit and the close
fails, it prints one line to stderr. The CLI exits 1 unless the program
requested a status with `exit of N`.

`store_get`, `store_delete`, and `store_update` accept string keys or exact
int64 numeric keys. Integral floats convert; fractional or out-of-range floats
raise `value` before lookup or mutation. Numeric keys retain all int64 digits.
Stored decimal integer text within int64 decodes as an int; a decimal point or
exponent selects a float. Buffer payloads remain floats. Store records preserve
int64 digits and use shortest round-trip float text, including `.0` for
integral floats and the sign of `-0.0`, so `3.0` reads back as a float.

```eigenscript
path is "store-numbers-example.db"
if file_exists of path:
    remove_file of path
s is store_open of path
print of [num_type of s["_store_id"], num_type of s["_store_gen"]]
store_put of [s, "c", {"_id": "9007199254740993", "n": 9007199254740993, "f": 3.0}]
r is store_get of [s, "c", 9007199254740993]
print of [r.n, num_type of r.n, num_type of r.f]
try:
    store_delete of [s, "c", 1.5]
catch e:
    print of e.kind
print of ((store_get of [s, "c", 9007199254740993]) != null)
store_close of s
remove_file of path
```
```output
["int", "int"]
[9007199254740993, "int", "float"]
value
true
```

PostgreSQL integer columns (`smallint`, `integer`, `bigint`, `oid`) return
exact int64 values through `db_query_value`; `db_query_json` retains their
exact decimal digits (N14, Q-DB253). A `bigint` beyond 2^53 is an int,
including both int64 boundaries. `numeric` remains text, and finite real
columns returned directly remain floats. Float parameters use N6 shortest round-trip text, preserving `.0` and
signed zero. Store records use the same float writer and exact int64 digits
(N14, #1762). The executable DB examples and boundary assertions
in `tests/test_db.eigs` run on the server-db profile with PostgreSQL.

TCP handles, ports and sent-byte counts are integers. Numeric socket handles, ports, receive counts and outgoing bytes require exact integers (integral floats convert); bytes must be in 0..255. `net_send` validates the entire payload before sending any byte. Poll timeouts are continuous milliseconds rounded to the C int range; an unrepresentable duration raises `value`.

Set `EIGS_HTTP_BIND=127.0.0.1` for a local HTTP server. Both entry points
default to all IPv4 interfaces (`0.0.0.0`), reject invalid IPv4 text with
`value` and raise `io` on a busy listener. Serving workers reserve their
16,384-byte read buffers before allocation or answer 503. In a database
build, code routes can borrow an idle startup PostgreSQL connection one call at a time.
An open startup transaction makes a loan raise `io`. Session settings are
cleared before and after each loan.

`http_early_bind` and `http_serve` require an exact integer port in 0..65535;
integral floats convert and port zero requests an ephemeral port. Fractional or
out-of-range ports, a malformed numeric HTTP server or shared-store limit variable, or a malformed
`PORT` override raise `value` before binding. A nonempty `PORT` must be one to
five ASCII decimal digits from 1 to 65535; unset or empty keeps the script's
port. Numeric HTTP limits require one to ten ASCII decimal digits from 1 to
2147483647, with zero also accepted for `EIGS_HTTP_MAX_CONN_PER_IP` and
`EIGS_HTTP_HEADER_MIN_RATE`; unset or empty uses each limit's default.
`shared_delete` and `shared_size` return integer counts.

N6 prints each float with Python's shortest round-trip spelling: integral
floats retain `.0`, negative zero is `-0.0`, and scientific notation starts
below `1e-4` or at `1e16`. Ints keep their exact decimal digits. `print`,
`write`, `str`, f-strings, JSON and runtime errors that quote a number share
the number writer. The executed
examples are `tests/phase2/rows/N6.float-repr.eigs` and
`tests/phase2/rows/N6.str-fstring.eigs`.

The HTTP shared counter `shared_incr` follows numeric `+`: two int operands
return an exact int and int64 overflow raises `value` without changing the
stored counter (A). A missing counter starts at int zero. A float operand
produces a float. The stored operand is its JSON-decoded value; N6 preserves an
integer-valued float as a float by retaining its `.0`. Executable shared-counter examples in
`tests/test_http.eigs` cover exact values, both overflow directions and the
next operation after a raise.

`http_post` also preserves every digit of JSON integer header values within
int64 before sending them as text (N14, B6). The executed loopback example
is `tests/phase2/builtins/builtins/http_post.eigs`.

## Functions

The default limit is 4096 live VM frames, including the module, callback
entries and bridges that push a frame. Frameless operations do not count.
Hosted native builds accept `--max-call-depth N` before the script or
`eigs_state_set_max_call_depth(state, N)` before first evaluation, from
1 through 32768. Freestanding and WebAssembly builds allow up to 4096.
Recursion through builtin callbacks also uses the thread's native stack.
Its effective depth can be lower than `--max-call-depth`, especially in
workers. Either limit raises a catchable `limit` error. Sandbox work and byte
limits apply independently.

`define name(params) as:` introduces a function. `return` exits with a
value; falling off the end returns `null`. Parameters are separated by
commas, in `define` and in lambdas alike: `define f(a b)` and `(a b) => e`
are parse errors (a trailing comma, `define f(a, b,)`, is accepted).
Parameter names must be distinct within each `define` or lambda.
Repeating a name is a parse error at its second occurrence. In a
`define`, this includes parameters with defaults. A nested function
can reuse an outer parameter name.

Calling conventions:

- `f of x` — one argument.
- `f of [a, b, c]` — a **bare literal** list after `of` is always an
  argument list, at every element count: `f of []` is zero arguments,
  `f of [x]` is one argument (x itself, not a 1-element list),
  `f of [a, b]` is two.
- `f of (x)` — parenthesised single argument. This also works for
  literal lists: `f of ([a, b])` binds the whole list `[a, b]` as the
  single argument — parentheses always mean "one argument", so only a
  *bare* literal list is ever an argument list.
- `f of null` — call with no meaningful argument.

```eigenscript
define add(a, b) as:
    return a + b

define shout(msg) as:
    return msg + "!"

print of (add of [3, 4])
print of (shout of "hey")
```
```output
7
hey!
```

**One rule, one sentence:** brackets after `of` are an argument list;
parentheses are one argument. So `f of [x]` and `f of x` are the same
one-argument call, and `f of ([x])` passes a literal 1-element list
whole. (Before #405, `f of [x]` bound the whole list `[x]` to the
first parameter — lint `W017` flags the historically ambiguous
1-element form and names both unambiguous spellings.)

**Arity-1 carve-out.** "One rule" describes the call site, not what a
1-parameter, non-defaulted callee does with the list it receives. Such
a callee has only one slot, so a 2+-element argument list doesn't
distribute into it — the whole list re-collects and binds to that one
parameter instead: `one of [3, 4]` (with `define one(a)`) binds
`a = [3, 4]`, not `a = 3`. This is what keeps `len of [1, 2]` returning
`2` and `print of [1, 2]` printing the list — removing the carve-out
would break every 1-parameter function that takes a list.

```eigenscript
define one(a) as:
    return a
print of (type of (one of [3, 4]))
```
```output
list
```

```eigenscript
define first(a, b) as:
    return a

print of (first of [10, 20])
try:
    print of (first of [10])
catch err:
    print of err.message
try:
    print of (first of ([10, 20]))
catch err:
    print of err.kind
```
```output
10
call passes 1 argument but the callee takes 2
value
```

**Over-arity raises.** The spread is exact: passing **more** arguments
than the callee's parameter count is a runtime error, not a silent
truncation. With `define two(a, b)`, `two of [1, 2, 99]` raises a
catchable `value`-kind error naming both counts — at the call site, in
the interpreter and the JIT alike, and across module boundaries. (Lint
`W022` still catches the same-file case earlier, at `--lint` time.) The
zero/one-parameter callees above are exempt by design.

**Missing required arguments raise.** A function with two or more
parameters requires one argument for each parameter without a default.
A short call raises a catchable `value` error before entering the function.
For `define f(a, b, c is 3)`, `f of 1` raises
`call passes 1 argument but the callee takes at least 2`.
Lint `W026` checks calls to known functions in the same file.
To make a parameter optional with a default of `null`, declare it
explicitly as `b is null`.

```eigenscript
define two(a, b) as:
    return a - b

try:
    print of (two of [1, 2, 99])
catch e:
    print of e.kind
    print of e.message
```
```output
value
call passes 3 arguments but the callee takes 2
```

This holds wherever a user function is *entered*, not only where it is
written as a call. A function reached as a callback — `sort_by`'s key
function, or the entry point of `spawn` / `task_spawn` — raises the same
`value`-kind error with the same message, so a callback and a direct call
are indistinguishable to the program. For `spawn` and `task_spawn` the
error is raised at the spawn site, before the thread or task starts: the
mismatch is known in advance, and an error raised inside a worker has no
route back to the code that made it.

The arity-1 carve-out travels with it. A 1-parameter callee re-collects
the whole argument list at *every* entry point, so `spawn of [one, 5, 6]`
binds `a = [5, 6]` exactly as `one of [5, 6]` does — it does not bind `5`
and discard `6`. A `dispatch` handler receives exactly one argument,
even when it is a list, so handlers requiring two or more arguments raise.

For `sort_by`'s key function specifically, a **list** element is the
argument list (which is what lets a 2-parameter key destructure a record,
and what makes over-arity on a 3-wide element an error), while a
non-list element is a single argument. A key requiring two arguments
raises on the first scalar element of `[3, 1, 2]`, just as `two of (3)` does.

Default parameter values fire on all of these paths too: `d of 1` on
`define d(a, b is 3)` gives `[1, 3]`, and so do `spawn of [d, 1]`,
`task_spawn of [d, 1]`, and a `sort_by` key reached with one element. An
explicitly supplied argument always wins over a default, on every path.

A key function that raises propagates its own error; `sort_by` does not
report "key function must return a number" on top of it.

```eigenscript
define two(a, b) as:
    return a - b

try:
    print of (sort_by of [[[3, 1, 2]], two])
catch e:
    print of e.kind
    print of e.message
```
```output
value
call passes 3 arguments but the callee takes 2
```

**Syntactic limits.** Functions and lambdas take 16 parameters and a
`match` has up to 64 cases. List and dict constructors allow 100000
elements or entries. A bare argument list after `of` is a call with up
to 65535 arguments. Parenthesize a list to pass it as one value.
Parentheses nest 200 deep. An `if` chain can have 1024 arms including
the first, counting enclosing arms on the same path. The indentation
stack retains 64 levels including the module because nested blocks still
use the host stack on small embedded systems. The parser reports a single
limit error on overflow. Independent parser and compiler recursion guards
of 256 and 128 protect other shapes, including prefix and operator chains.

Default parameter values use `is` in the parameter list; defaults fire
for every unsupplied slot:

```eigenscript
define scaled(x, factor is 2) as:
    return x * factor

print of (scaled of (5))
print of (scaled of [5, 10])
```
```output
10
50
```

A `define` with no parameter list gets one implicit parameter named
`n`:

```eigenscript
define double as:
    return n * 2

print of (double of 21)
```
```output
42
```

Because `n` is a real parameter, it shadows any enclosing `n` — exactly
as a named parameter shadows an outer binding of the same name. Assigning
`n is expr` inside such a function updates the parameter, **not** an
outer `n`; the update-outer scope rule (above) cannot reach a name that
is already bound as a parameter. Give the function an explicit parameter
list when you need `n` to follow the update-outer rule.

```eigenscript
define bump as:
    n is 99
    return n

n is 5
print of (bump of 7)
print of n
```
```output
99
5
```

Recursion works as expected, including the bracketed recursive call
`fib of [m - 1]` (one argument — see the call rule above):

```eigenscript
define fib(m) as:
    if m < 2:
        return m
    return (fib of [m - 1]) + (fib of [m - 2])

print of (fib of 10)
```
```output
55
```

Argument passing is by reference for mutable values: a function that
mutates a list or dict parameter mutates the caller's value.

```eigenscript
define push_two(items) as:
    append of [items, 2]

xs is [1]
push_two of xs
print of xs
```
```output
[1, 2]
```

### Argument unpacking

**Promise:** brackets after `of` are an **argument list**;
parentheses are **one argument**. A bare literal list `[...]` after `of`
is the call's argument list at *every* count — its elements bind to the
callee's parameters in order:
- `f of []` — **zero** arguments.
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
- **Missing required arguments raise (#2423).** A call to a function with
  two or more parameters must provide every argument without a default.
  A short call raises a catchable `value` error at the call site. Lint
  `W026` checks known same-file callees.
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
  the first parameter if all later parameters have defaults. `f of x` is
  the same one-argument form when `x` isn't a bare list literal.
- A list held in a **variable** never spreads: `xs is [1,2,3]; f of xs`
  binds the whole list to the first parameter (only a *literal* bracket at
  the call site is an argument list). So `mean of [1,2,3,4]` passes the
  four elements to a 4-param `mean`, while `mean of xs` passes the list
  whole and raises if `mean` requires more than one argument.

Lint **W017** flags the bare 1-element form `f of [x]` as ambiguous-looking
(pre-#405 it bound the list; now it binds the element) — write `f of (x)`
for one scalar arg or `f of ([x])` for one list arg.

**Status:** Enforced — `tests/test_call_semantics.eigs`. (This is the #405
model; before #405 a length-1 literal list bound as the whole list and
`f of []`/`f of [x, y]` were the only spreading forms — see the CHANGELOG
for #405/#153.)

### Default values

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
- **Zero arguments (#154).** `g of []` raises on `g(a, b)` and
  `g(a, b is 100)`, since both require `a`. With `g(a is 0, b is 100)`
  both defaults fire. A single non-defaulted parameter still receives
  the empty list.
- **Defaults run after the arity check (#2423).** With `define f(a, b, c is 1)`,
  both `f of 5` and `f of []` raise before evaluating any default.
  `f of [5, 6]` binds `a = 5, b = 6, c = 1`.

**Status:** Enforced — `tests/test_default_params.eigs`.

## Closures and lambdas

Functions capture their defining environment by reference: inner
functions can read *and write* outer variables, and the captured state
survives after the outer function returns. Lambda syntax is
`(params) => expr`. A zero-parameter lambda `() => expr` mirrors the
classic no-parameter `define` style: it receives the implicit
parameter `n` (so `h is () => n * 2` then `h of 21` is `42`).

```eigenscript
define make_counter as:
    count is 0
    define step as:
        count is count + 1
        return count
    return step

c is make_counter of null
print of (c of null)
print of (c of null)

add5 is (x) => x + 5
print of (add5 of 1)

apply is (f, v) => f of v
print of (apply of [add5, 10])
```
```output
1
2
6
15
```

`sort` sorts a list in place; `sort_by` returns a new list using numeric keys.
Both are stable on every platform: ordering-equivalent elements or keys keep
their input order. Float values and float keys use IEEE 754 `totalOrder`:
`-0.0` precedes the equivalent class `{0, 0.0}`, and the canonical NaN comes
after `inf` (R22-1). Nonzero mixed int/float comparisons remain exact.
Equality still treats every signed or integer zero as equal. `min` and `max`
propagate a NaN in any argument position and use the same order for zeros.

```eigenscript
not_a_number is 0.0 / 0
xs is [not_a_number, 0.0, -0.0, 1.0 / 0, -1.0 / 0]
print of (sort of xs)
a is min of [1, not_a_number]
b is max of [not_a_number, 1]
print of [a == a, b == b]
```
```output
[-inf, -0.0, 0.0, inf, nan]
[false, false]
```

`sort_by` is a builtin; `map` and `filter` come from the standard
library (`lib/list.eigs`):

```eigenscript
load_file of "lib/list.eigs"
xs is [3, 1, 2]
print of (map of [xs, (v) => v * 10])
print of (filter of [xs, (v) => v > 1])
print of (sort_by of [xs, (v) => v])
```
```output
[30, 10, 20]
[3, 2]
[1, 2, 3]
```

## The pipe operator

`value |> f` is `f of value`; pipes chain left to right.

```eigenscript
double is (x) => x * 2
inc is (x) => x + 1
print of (5 |> double |> inc)
print of (-3 |> abs)
```
```output
11
3
```

## Pattern matching

`match expr:` with `case` arms. Cases compare against literals or
expressions; `_` is the wildcard. Without a matching arm and no
wildcard, no arm runs.

```eigenscript
code is 404
match code:
    case 200:
        print of "OK"
    case 404:
        print of "Not Found"
    case _:
        print of "other"

target is 9
probe is 9
match probe:
    case target:
        print of "expressions match too"
```
```output
Not Found
expressions match too
```

## Error handling

`throw of e` preserves the original `e.frames` in innermost-first order.
Each frame has a `function`, `file` and `line`. To add context, use
`throw of {"kind": "service", "message": "request failed", "cause": e}`.
The wrapper gets its own frames. A handler can read `err.cause.frames`,
and uncaught text shows the oldest cause first. Malformed or cyclic
chains and chains longer than 32 errors raise `value`.
With `--json`, preserved diagnostics use version 2 and nest the predecessor
under `cause`. Stored frames lack columns, so column and span are zero.

A hard allocation failure in the runtime’s checked allocator prints
`eigenscript: out of memory` and terminates the hosted process with status
71. This skips exit handlers and cannot be caught by `try`. A freestanding
host supplies the exit hook. Sandbox budget refusals remain catchable.

`vm_run_bytecode` raises a catchable `value` error naming a rejected chunk descriptor; a valid program may still return `null`. `sandbox_run` reports descriptor rejection in its structured `{ok: false, error: ...}` result. Its optional fourth limit, `max_work`, bounds cumulative bytecode instructions across function calls and callback re-entry (default 10,000,000), independently of loop and allocation limits. This meters VM work, not elapsed time: a blocking native callback must return before the sandbox can stop.

For source text, `sandbox_run` requires `1 MiB + 128 × source bytes` to fit
within `max_bytes` before tokenization. Compilation also counts cumulative
allocation requests, including replacement buffers, against `max_bytes`.
Exhaustion stops compilation at a safe checkpoint with a `sandbox` error.
Execution starts with the full `max_bytes` allowance.

For functions with trailing defaults, bytecode producers append
`first_default` after `local_names` in the nested function descriptor.
This zero-based index gives the number of required arguments. It must be
an integer from 0 through `param_count` and defaults to `param_count`
when omitted. The VM checks arity before running the `OP_DEFAULT_PARAM`
initializers. An explicit `null` counts as supplied and skips its initializer.

The positions and counts of `char_at`, slice bounds, `get_at`, `set_at`,
`copy_into`, `fill` and the `list_*` mutation builtins use exact conversion
(N5). So do handle fields, bytecode ABI/counts/bytes, sandbox limits and numeric
exit codes. Integral floats are accepted; fractions and values outside the
receiving C type raise `value` before indexing or effects.
`recv_timeout` rounds milliseconds half away from zero and raises beyond the
C long range, with no one-year cap. `usleep` rounds microseconds and raises
beyond the C int range. `record_history` returns the previous in-memory history
setting as an int. Nonzero numeric flags enable history. An open tape records
assignments even when history is off and does not affect the return value.
`task_detach` and sandbox error lines return ints.
`read_bytes` produces int bytes; `write_bytes` requires exact bytes in 0..255
and returns an int count. File caps and corpus/stream counts follow N5; an
integral stream count outside its cap still raises `limit`. Subprocess exit
statuses are ints, and timeout seconds round to representable poll milliseconds.

```eigenscript
print of ("hello"[1.0:3.0])
try:
    print of ("hello"[1.5:3])
catch e:
    print of e.kind
print of (num_type of (record_history of 0.5))
print of (usleep of 1.5)
try:
    usleep of 1e300
catch e:
    print of e.kind
path is mktemp of null
written is write_bytes of [path, [65.0, 66.0]]
bytes is read_bytes of path
print of [num_type of written, num_type of bytes[0], str_from_bytes of bytes]
try:
    write_bytes of [path, [65.5]]
catch e:
    print of e.kind
remove_file of path
```
```output
el
value
int
null
value
["int", "int", "AB"]
value
```

Runtime-published counts and indices are exact ints (S9-K1): `__loop_iterations__`, live and historical `when` assignment counts, aggregate `what` lengths, trajectory `window`, error `line`, and task ids.

Sandbox execution does not update shared temporal history: assignment values, names, counts and observer snapshots stay outside that history even when recording is armed. Ordinary tape assignment records still emit. Host and trusted descriptor history recording resumes normally outside the sandbox; sandbox temporal reads remain refused.

`try:` / `catch name:` captures runtime errors. A **built-in** runtime
error binds a small dict `{kind, message, file, line, frames}`: `kind` is drawn from
a closed vocabulary (below), `message` remains the location-free error text,
`file` is the compiled source identity, and `line` is the 1-based source line. `throw of
value` raises a user error and the catch variable binds the thrown
value itself for ordinary payloads. A thrown string stays a string. An *uncaught*
runtime error stops the program with a nonzero exit.

`line` (and the `Error file:line:` header) is the 1-based **physical** line of
the sub-expression that faulted, even when its statement spans several lines
(#1381). The division below sits on the statement's second line:

```eigenscript
total is 0
try:
    total is [1,
        2 // 0]
catch e:
    print of e.line
```
```output
4
```

This deliberately differs from temporal filing. There, the same statement's
assignment is recorded under its **first** line (see "Temporal
interrogatives"): an error points at where the fault is, and history points
at where the statement starts.

A call's own lines never become the caller's: once `zero` returns, the `//`
that faults is on the caller's line 5, not `zero`'s line 3 (#1424):

```eigenscript
define zero(x) as:
    y is x - x
    return y
try:
    z is 1 // (zero of 4)
catch e:
    print of e.line
```
```output
5
```

When the faulting sub-expression is a binary operator (`+`, `-`, `*`, `/`, `//`,
`%`, a comparison, a bitwise operator, or a plain-name compound
assignment such as `x += rhs`) whose operands span lines, the reported line is the
**operator's** line, not the line its right operand ends on (#1425). The `//`
below is on line 3; its operand ends on line 4. The excerpt and caret point at
the operator too, and so does the traceback:

```eigenscript
x is 0
try:
    z is 1 // (
        x)
catch e:
    print of e.line
```
```output
3
```

A successful binary operation restores the line attribution that preceded its
operator stamp, so an enclosing unary operation, index or call keeps its prior
attribution. Compound field/index assignments (`obj.key += rhs`, `xs[i] += rhs`)
keep their prior attribution, as the owner decision on #1425 retained the
current attribution. This rule covers binary operators only. Temporal filing is unchanged (the
statement's first line). Other constructs that span lines (call arguments,
indexing, and the concatenation an f-string is lowered to) are not decided by
it; an operator written inside an f-string interpolation is a binary operator
and follows it.

```eigenscript
try:
    throw of "custom failure"
catch e:
    print of ("caught: " + e)

try:
    x is undefined_name
catch e:
    print of e.kind
    print of e.message
    print of e.line

print of "execution continues"
```
```output
caught: custom failure
undefined_name
undefined variable 'undefined_name'
7
execution continues
```

The kind set is **closed** — the same design instinct as the closed
trajectory vocabulary. Every built-in runtime error carries exactly one
of:

| kind | raised by |
|------|-----------|
| `undefined_name` | reading a name with no binding |
| `type_mismatch` | an operation or builtin argument of the wrong type |
| `value` | right type, unacceptable value (fractional index, `chr of 0`) |
| `index_range` | index or slice outside the target's bounds |
| `parse` | runtime-surfaced parse/compile failure (`eval`, `import`, `load_file`, source-form `sandbox_run`) |
| `io` | the outside world failed: files, stores, sockets, threads |
| `limit` | an engine resource cap: stack overflow, size caps |
| `sandbox` | sandbox policy denial or budget exhaustion |
| `interrupt` | host-requested abort |
| `assert` | `assert` builtin failure |
| `deadlock` | every cooperative task is blocked and none is runnable (#408) |
| `internal` | a VM invariant broke (report it) |

Discriminate on `kind`, not on message text — messages are wording,
kinds are contract:

```eigenscript
xs is [1, 2, 3]
define get(i) as:
    try:
        return xs[i]
    catch e:
        if e.kind == "index_range":
            return null
        throw of e

print of (get of 1)
print of (get of 99)
```
```output
2
null
```

`throw` preserves the thrown *value*: throw a dict (or list) and the
catch variable binds it unchanged, so errors can carry data and be
matched on fields. Thrown strings bind as strings.

```eigenscript
define validate(age) as:
    if age < 0:
        throw of {"kind": "validation", "field": "age", "got": age}
    return age

try:
    v is validate of (0 - 5)
catch e:
    print of (type of e)
    print of e.kind
    print of e.got
```
```output
dict
validation
-5
```

`try` blocks nest up to **8 deep within one function body** (each
function gets its own handler stack, so nesting across a call is not
counted). Going deeper is a compile error rather than a silent
mis-dispatch. Leaving a `try` by `break`, `continue`, or `return`
unregisters its handler, exactly as reaching the end of the block does.

An *uncaught* error prints the error, a one-line source excerpt with a
`^` caret under the offending column, and a stack trace — every frame
between the failure and the top level, innermost first — then exits
with code 1:

```eigenscript nocheck the program deliberately raises UNCAUGHT; the block quotes the resulting stderr trace, which is not stdout
# uncaught: stderr shows
#   Error app.eigs:6: index 99 out of range (list length 2)
#        6 | v is items[99]
#          |           ^
#     at inner (app.eigs:6)
#     at middle (app.eigs:8)
#     at <module> (app.eigs:9)
```

### Errors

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

See [Argument guards and arithmetic traps](#argument-guards-and-arithmetic-traps) for the three `EIGS_STRICT` states.

**What `catch` binds (#406):** a **built-in** runtime error binds a small
dict `{kind, message, file, line}` — `kind` is drawn from a closed vocabulary
(see `docs/reference/DIAGNOSTICS.md`), `message` is the error text without the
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

`import name` loads a module into a **namespace**: it executes
`<name>.eigs` resolved relative to the script (the project) or, failing
that, `lib/<name>.eigs` (the standard library) — and binds the module's
top-level definitions as a dict named `name`. Nothing leaks into the
global scope; names starting with `_` stay private to the module.
The module resolves names only in its own bindings, modules it imports, and
the standard-library builtin layer. It never reads an incidental global from
the importing program. Pass configuration as a function parameter or expose a
module setter. An unresolved read names the module and suggests passing the
value explicitly. `load_file` retains its shared-scope contract below.

Resolution is **project-first** (#821): a `name.eigs` beside the
importing file wins over a stdlib module of the same name. The stdlib
namespace grows over release to release, so the other order would let a
new stdlib module silently capture an existing project's import. When a
name matches **both**, the runtime prints a one-line warning to stderr
(once per name per process) naming the file used and the file shadowed
— rename the project file if the stdlib module is the one you want.

The *project* arm means a file you wrote. An **installed** stdlib
(`<prefix>/lib/eigenscript/`, what `make install` writes) answers the bare
`<name>.eigs` shape as readily as `lib/<name>.eigs`, but it is the stdlib arm
either way: it never counts as a project file, so it neither warns nor
displaces the stdlib shipped alongside the running binary or extracted
from a bundle (#904).

`--bundle` refuses to overwrite its script or optional tape, even through
a link. A bundle reserves a leading `--replay` and forwards all other
arguments to the script in order.

```eigenscript
import math
print of (math.clamp of [15, 0, 10])
print of (type of math)
print of (abs of -10)
```
```output
10
dict
10
```

A user module is just a file next to your script:

```eigenscript
write_text of ["spec_shapes.eigs", "PI is 3.14159\ndefine area(r) as:\n    return PI * r * r\n"]
import spec_shapes
print of spec_shapes.PI
print of (spec_shapes.area of 2)
if file_exists of "spec_shapes.eigs":
    remove_file of "spec_shapes.eigs"
```
```output
3.14159
12.56636
```

(In a project, the idiom is simply `import shapes` with `shapes.eigs`
sitting next to `app.eigs`.)

`import` and `load_file` use one resolution chain. `import name` first
requests `<name>.eigs`, then `lib/<name>.eigs`; a project/stdlib collision warns
and uses the project file. For each request, the order is:

1. An absolute path is used as-is.
2. Relative to the directory of the **file containing the call**, with
   symlinks and `..` canonicalized. This is the loaded file's directory for
   nested loads, and remains the defining file's directory inside a function,
   including `eval` in that function while its caller is running through
   `import`, `load_file`, or an embedding host's `eigs_eval_file` call. The entry
   file's compile directory does not override a helper's runtime `eval`.
3. The `eigs_modules` walk described below.
4. Relative to the **project root**: the nearest ancestor of that containing
   directory with an `eigs.json`, including the containing directory itself.
   If none exists, this step is skipped.
5. The existing stdlib locations, in order: `<exe>/../<path>`; for a source-tree
   `<repo>/build/<variant>/eigenscript`, `<exe>/../../<path>`; then
   `<exe>/../lib/eigenscript/<path>`, the latter again with a leading `lib/`
   stripped, then `$HOME/.local/lib/eigenscript/<path>` and its `lib/`-stripped
   form. Here `<exe>` is the executable's directory.

There is **no process cwd search step**, and no containing-directory-parent
fallback. The REPL (including piped input) and the embed API without a file
path use their working directory as the containing directory; this is the
only way the working directory enters resolution. Files using project-root
paths from subdirectories need an `eigs.json` at their root. Failed resolution
raises an `io` error naming the containing directory, project root (or
`no eigs.json above <dir>`), and stdlib roots tried.

For a bare `<name>.eigs` request, the resolver walks upward from the
containing directory through the nearest directory with `eigs.json`,
checking each level for `eigs_modules/<name>/<name>.eigs`. If that manifest
is `<app>/eigs_modules/<package>/eigs.json` and `<app>/eigs.json` exists,
the resolver also checks `<app>/eigs_modules/<name>/<name>.eigs` once.
This lets installed packages import siblings from the app's flat dependency
tree. The package's own directory remains its root for step 4.

When the walk finds a package, `import name` checks
`eigs_modules/<name>/eigs.json` before executing the module or returning
a cached namespace. The manifest belongs to the package directory even
if the entry file is a symlink. A missing manifest or absent `requires`
field imposes no constraints. An invalid manifest or unmet
[runtime requirement](PACKAGE_SPEC.md#runtime-requirements) raises a
catchable `io` error. This check does not apply to `load_file` or to
imports resolved outside the package walk.

A module's body executes **once** per program. Repeated `import name`s
(directly, or transitively through a diamond like `a → c, b → c`) bind
the same dict and reuse the same module state — top-level side effects
fire on the first import only. The cache is keyed on the canonicalized
absolute path of the resolved file.
If the module body raises, the module is not cached. A later import runs its
body again, so it cannot return a namespace containing only earlier bindings.

```eigenscript
write_text of ["spec_cached.eigs", "print of \"side effect\"\nn is 1\n"]
import spec_cached
import spec_cached
print of spec_cached.n
if file_exists of "spec_cached.eigs":
    remove_file of "spec_cached.eigs"
```
```output
side effect
1
```

**A namespace is a live view, not a snapshot** (#1057). `name.x` reads
the module's *current* binding `x`, and `name.x is v` writes that
binding — the module and its importers see one state, whatever the
value's type:

```eigenscript
write_text of ["spec_live.eigs", "hits is 0\ndefine record() as:\n    hits is hits + 1\ndefine total() as:\n    return hits\n"]
import spec_live
spec_live.record of null
spec_live.record of null
print of spec_live.hits
spec_live.hits is 10
print of (spec_live.total of null)
if file_exists of "spec_live.eigs":
    remove_file of "spec_live.eigs"
```
```output
2
10
```

Before this, the namespace was a *shallow copy* of the module's
bindings taken at import time, so whether an importer saw live state
depended on the value's TYPE: a dict or list was shared by reference
and tracked, a number or string was frozen and went silently stale, and
a write through the namespace reached only the copy. The failure mode
was a wrong number rather than an error. Values read *out* of a
namespace are ordinary values — `n is name.hits` binds the number, not
a live alias.

`_`-private bindings are not part of the namespace and are not
projected. The namespace has type `"dict"` and supports `keys`, `values`
and `len`. A write through `M.len is abs` or `M["len"] is abs` rebinds
`len` inside M, including for M's own functions.

Reading an absent or private module member with `M.name` or `M["name"]`
raises `undefined_name` at the read. Use `has_key` to distinguish absence
from a member bound to `null`. A missing ordinary dict key still reads as `null`.

```eigenscript
import list
try:
    print of list.fliter
catch e:
    print of e.kind
    print of e.message
```
```output
undefined_name
module 'list' has no member 'fliter'
```

`load_file of "path.eigs"` executes the file in the global scope of the
module that defines the caller, including calls after import returns.
Host code loads into the host global scope. Function locals stay local.
The standard
library's helper modules (`lib/test.eigs`'s `assert_eq`, ...) are
conventionally loaded this way.

The same file has the same block and return rules on all three roads (main,
`load_file`, `import`). A `for` binder is loop-scoped and never writes a
same-named outer binding. A `for` body's plain `is` updates the nearest existing
binding, including a `local` in the current or an enclosing loop. Otherwise it
creates a binding in the enclosing scope, like `if`, `loop while`, and `try`.
At an imported module's top level the search stops at the module boundary;
fresh bindings belong to the module and are exported normally, without writing
to the importer.
A top-level `return value` ends the current file, skipping all later statements:
`load_file` yields the value to its caller; import finishes its namespace;
the main program discards the value and exits successfully.

There is no function-scope exception (#1105): a binder with no prior binding
inside a function is loop-scoped like any other, so reading it after the loop
raises `undefined variable` on every road. A pre-existing parameter, `local`
or module binding is restored after the loop; a post-loop plain assignment to
the name creates a fresh binding.

```eigenscript
define probe() as:
    for z in [7, 8]:
        0
    return z
try:
    print of (probe of [])
catch e:
    print of e.message
x is 5
define over_module() as:
    for x in [7, 8]:
        0
    return x
print of (over_module of [])
```
```output
undefined variable 'z'
5
```

**Module boundary.** An imported module's *functions* cannot read or write the
importer's globals. A bare `name is expr` inside a
module function that doesn't refer to a local, a captured name, or the
module's own top-level state creates a fresh local, regardless of what
happens to exist in the loader's scope. The same boundary applies one
level up to an **imported** module's own top-level statements: a bare
`name is expr` at an imported file's top level binds in *that module's
own scope*, never walking through to a same-named binding the importer
happens to already have — `counter is 0` at a module's top level can
never rebind an importer's pre-existing `counter`. `load_file` is the
one exception, per its older, documented contract above: its top-level
statements still execute directly in the current (caller's) scope, so
a same-named top-level assignment there *does* bind through.

`tests/eigen.eigs` snapshots the host values used by its tokenizer, parser, evaluator, import helpers, and fresh meta environments when it loads (#1386). Later host builtin rebinding does not change those dependencies, including entropy's `log`/`divide` calls. For `load_file`, the snapshots use values visible during initialization; loaded code shares the calling module's global scope, or the host's for host code. String conversion still uses the pristine reserved f-string bridge. Explicit custom environments, debug hooks, and rebinding the interpreter's own helper names remain caller-controlled; captured caller-defined functions retain their own binding behavior.

**Builtins in module code (#1388).** An imported module's builtin names
resolve against the runtime's own builtin set, never the importer's
bindings: `len` in module code is the builtin unless the *module* rebinds
it. A program that rebinds a builtin — `define len`, a top-level
`len is ...` or `local len` — before or after the import changes it for its
own code only, and a module's own `define len` stays inside that module.
Names that are neither module bindings nor builtins are undefined; pass such
configuration explicitly as a function parameter or through an exported
setter. The builtin set is sealed: no `is` anywhere writes into it — an
assignment that would reach it (from module code, or an `eval` inside a
module function) creates a binding in the writer's own scope instead.

```eigenscript
write_text of ["scope_mod.eigs", "define refresh(path) as:\n    load_file of path\ndefine size(x) as:\n    return len of x\n"]
write_text of ["scope_part.eigs", "answer is len of [1, 2, 3]\n"]
import scope_mod
len is abs
scope_mod.refresh of "scope_part.eigs"
print of scope_mod.answer
scope_mod["len"] is abs
print of (scope_mod.size of -7)
remove_file of "scope_part.eigs"
remove_file of "scope_mod.eigs"
```
```output
3
7
```

Functions an embedder
registers with `eigs_register_function` belong to the builtin set
([EMBEDDING.md](EMBEDDING.md)).

```eigenscript
write_text of ["spec_iso.eigs", "define count(xs) as:\n    return len of xs\n"]
define len(x) as:
    return -1
import spec_iso
print of (spec_iso.count of ([1, 2, 3]))
print of (len of [1, 2, 3])
if file_exists of "spec_iso.eigs":
    remove_file of "spec_iso.eigs"
```
```output
3
-1
```

Mutable state shared across files can live in a plain top-level binding
— an importer reads and writes it through the live namespace (#1057) —
or in a dict or list whose fields are mutated. Boxing state in a dict
is now a **style** choice, not a correctness requirement; the standard
library's UI toolkit (`lib/ui.eigs`'s `_ui` state dict, shared by 17
sub-modules) remains the reference pattern for grouping related state
under one private name.

```eigenscript nocheck the second line loads mymodule.eigs, a file that exists only in the reader's project
load_file of "lib/test.eigs"     # assert_eq, test_summary, ...
load_file of "mymodule.eigs"     # definitions land in *your* scope
```

### Import guarantees

**Promise:** `import name` executes the module once and binds its
top-level definitions as a **dict named `name`** — nothing enters the
importing scope besides that one binding, and member names starting
with `_` are private (omitted from the dict). That dict is a **live
view** of the module's bindings, not a snapshot (#1057): `name.x`
reads the module's current binding and `name.x is v` writes it, for a
number or string exactly as for a dict or list. Values read *out* of a
namespace are ordinary values, not aliases. Boxing module state in a
container is therefore a style choice, not a correctness requirement. `load_file of "path.eigs"` is the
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
  stdlib chain and error contract are in [SPEC, Modules](#modules).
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
imports, load_file/eval roads unchanged), docs/reference/SPEC.md Modules
examples (executed by the suite).

## Interrogatives: asking your code

Observation is opt-in by asking. A named question such as `what is x`,
`report of x` or `converged of x` selects x from its first assignment,
even if the question occurs later or in a closure. A bare predicate such
as `converged` selects every possible last binding in the unit. It reads
the most recently observed binding at runtime. Scratch writes inside
`unobserved:` leave that choice alone.

A dynamic descriptor such as `vm_run_bytecode` cannot select a name
retroactively. Reading a binding's observer state without recorded samples
raises a `value` error, even if compiled code observes another name.
This includes `observe of x`. A descriptor must assign and observe its own
local slots before reading their trajectories, even with `EIGS_OBS_FORCE=1`.

The compiler shares selected names across nested scopes, so a shadowing
binding of the same name can also incur sampling cost. Observation state
itself belongs to the individual binding. Imports, dynamic code, indirect
readers and hosts that can ask questions later retain the conservative
whole-program gate.

Every variable can be interrogated. `what is x` is its value,
`who is x` its name, `when is x` the number of times it has been
assigned — **every** assignment, including those made inside an
`unobserved:` block, which elides the **entropy** half of observation —
not assignment, and not the O(1) value-window sample that `report`,
`report_value` and the predicates read on a numeric binding
(#908/#1049); [PREDICATES.md](PREDICATES.md#inputs) lists the readers
that can differ. For an observed numeric binding, `where` returns the
current value and `why` the last raw displacement (exact when the int64
difference fits). For a finite relative step, `how` is
`dh_zero / (dh_zero + abs(r))`. Before the first step, `why` and `how`
are null. Non-numeric bindings retain entropy, dH
and entropy-step settledness; see [OBSERVER.md](../explanation/OBSERVER.md) for the full
non-finite case table.

```eigenscript
x is 10
x is 20
x is 30
print of (what is x)
print of (who is x)
print of (when is x)
```
```output
30
x
3
```

```eigenscript fragment x=1
assert of [(where is x) == 1, "where retains the current value"]
assert of [(why is x) == null, "a fresh binding has no displacement"]
assert of [(how is x) == null, "a fresh binding has no relative step"]
```

## Observer semantics and predicates

Numeric assignments update the binding's value trajectory, including inside
`unobserved:`. Numeric bindings do not compute or store entropy. For
non-numeric assignments outside `unobserved:`, the entropy walk **stops at a
reference**: a list or dict computes over its own elements, and an element
that is itself a container contributes only its size term `log2(count+1)`
rather than being entered. This is the rule buffers and text builders
have always followed, so a dict holding a 5-element list measures exactly
as one holding a 5-element buffer. The cost of the entropy walk is
therefore proportional to the value's own size, never to everything it can
reach. Cyclic or shared graphs are well-defined for that measurement because
the entropy walk never enters them. Non-numeric assignment snapshots add the
bounded recursive comparison work described below (see
[OBSERVER.md](../explanation/OBSERVER.md)). Bare predicates query
the most recently observed variable: `converged`, `stable`,
`improving`, `oscillating`, `diverging`, `equilibrium`, `chaotic`. The canonical
use is a self-terminating loop:

```eigenscript
e is 5
loop while not converged:
    e is e * 0.5
print of (e < 0.001)
print of converged
```
```output
true
true
```

For a **numeric** binding, over ten steps (eleven finite values) with
relative steps `r = Δv / max(abs(v), abs(v_prev), 0.001)`, `converged` holds
when every `abs(r) < 0.001` and `stable` when every `abs(r) < 0.01` with no
two steps in a row of opposite sign both above 0.001; neither holds for a
window whose raw steps run away or swing (v0.47.0's tests, kept by the
Round 3 reveal, #2407). `improving` is D2: a significant new running lower best
within ten steps, with relative `min_delta = 0.001·max(abs(best), 0.001)`
and the reference boundedness approximation. The first finite value is the
baseline, never an improvement; non-finite values never become best, and
any non-finite value in the current window suppresses improvement.

Both-int displacements that fit int64 are exact. If every step in a window
is exact, incumbent raw-motion tests use zero noise floor. Otherwise the
floating noise floor applies. The relative steps `r` also serve the
oscillation and equilibrium tests and numeric `how`. Divergence uses
raw steps, including two-step advances on both parities of an alternating
run. A strictly alternating run whose even and odd subsequences both
advance in one direction by non-shrinking two-step steps is `diverging`
and not `oscillating` (#1755). For modulated decay the default window can consult five earlier raw
steps (`prior_raw` in a full numeric trajectory). A near-singular fit or
one without visible decay across that history leaves the raw mean test
in force.

**Jitter near the decay and growth boundary.** For same-sign steps
±A · rᵏ · (1 + m cos(w k + φ)) · (1 + j uₖ), let ρ be the
newer-half sum divided by the older-half sum of the last ten generated
steps. This is also the half-mean ratio. The indeterminate band is
**0.96 < r < 1**. Inside it, `diverging` may change under jitter.

The guarantees below apply to the sampled configurations. The triples
(step count, starting value, signed amplitude) are (10, 0, +1e-4),
(15, 1, −1e-4), (20, 1000, +1e-4), (20, 0, −1e-4) and (10, 1, +1e-5).
The observer sees differences of rounded values. Growth below the
binding's resolution or noise floor can look like settlement.

- **H1.** A window with r ≥ 1 and ρ ≥ 1 never reads `stable` or
  `converged`, at any jitter.
- **H2.** A window with r ≥ 1 and ρ ≥ 1+1e-6 reads `diverging` at every
  jitter level.
- **D.** A window with r ≤ 0.96 and m ≤ 0.85 never reads `diverging`.

The seeded check samples 0.90 ≤ r ≤ 1.5, 0.05 ≤ m ≤ 0.85 and
0.005 ≤ w ≤ 2 with |u_k| ≤ 1 and j in {0, 1e-10, 1e-9, 1e-8}.
It excludes |ρ−1| < 1e-6 from its assertions because the half-mean
test itself can flip there. The m bound matters even below r = 0.96.
With m above about 0.93, deep modulation can cause a jitter flip at
r = 0.9514699217770248.

A numeric binding is
not `oscillating` when its ten-step raw window is a sampled damped
sinusoid (every d[k]² − d[k−1]·d[k+1] > 0, shrinking by one constant
ratio below 1) or a strictly alternating, strictly shrinking run with no
persistent residual swing: such a sequence tends to a limit, at any
sampling rate. `report` then reads `improving`, then `moving` until it
settles within tolerance. For example, x″ = −x − 0.2x′ (ζ = 0.1, about
8 samples per period) reads 1 `equilibrium`, 10 `improving` and 49
`moving` over 60 frames. A full window with at least two reversals above
the deadband and |net| <= 0.35 x path reads `oscillating` (a sampled cycle
spanning a fractional period, #1751). An undamped cycle reads `oscillating` at about 8 samples per period; sampled
more finely (about 16 per period) it reads `moving`, and some frames read
`diverging` (#3180). Below the convergence band, an inexact raw swing
vetoes settlement when its steps have fixed magnitude or repeat within floating-point noise for
at least two cycles. Oscillation can still take priority in a report.
See [PREDICATES.md](PREDICATES.md) for the cited rules and their residuals.

For non-numeric bindings
(strings, containers), `converged` and ordinarily `stable` compare detached
assignment snapshots across a full window, bounded to 4,096 content units per
assignment. Finite in-place mutations remain visible when the binding is
assigned again. A refused or oversized snapshot leaves both predicates false.
For an accepted snapshot containing a NaN float or buffer, directly or nested,
`converged` stays false because raw IEEE equality is non-reflexive, while
`stable` uses the entropy-window criterion only after a full bounded comparison
window (S10-D1). Refusal clears that eligibility, so a fresh full bounded
window is required even if the entropy window is already complete.
The real matmul scenario
in `tests/test_observer_snapshot_fix2.sh` gives `false`, `true`, `false` for
`x == x`, `stable of x`, and `converged of x`, without equality changing data
or math flags. The remaining report predicates and non-numeric `report` use
entropy. For observed bindings, `where is x` returns the value on the numeric
channel and the current entropy otherwise.

**Convergence-halting is opt-in.** A `loop while` is auto-halted on a
quiet observer trajectory (~100 iterations with `abs(r) < dh_zero`
for a numeric binding, or quiet dH for a non-numeric binding) **only when its condition is observer-based** — i.e. references a
predicate, as in `loop while not converged`. A plain loop whose
condition is an ordinary expression (`loop while i < n`,
`loop while not done`) is **never** halted by the observer; it runs until
its own condition is false. An absolute iteration cap exists only under an
explicitly armed sandbox budget (`sandbox_run`'s `max_iter`); ordinary
execution never truncates a loop. This keeps loop termination
compositional: a plain loop can't be cut short by what its body — or a
function it calls — happens to assign to the global observer.
The division of labour (#861): `converged` ends an observer loop when the
value settles at the deadband; `stalled` ends it when 100 counted
iterations pass without certification (a non-finite runaway,
sub-deadband drift or a diverging window). An iteration counts when the
numeric subject's last relative step is quiet (`|r| < dh_zero`), OR its
newest W+1 retained input values (or the available prefix, the same window
the amplitude clause reads) contain any non-finite input, OR its window
reads `diverging`, OR it reads `oscillating` with a non-contracting
amplitude. The oscillation clause never counts a contracting amplitude;
merely not converged never counts. The counter resets otherwise. A retained
non-finite input counts before the finite-amplitude test: every certifying
numeric predicate requires a finite window. An overflowing difference
between finite inputs does not count through the non-finite-input clause,
so a finite contracting alternation keeps its convergence route.
For finite inputs, split the newest W+1 values (or available prefix) into
a recent half of floor(n/2) values and the older remainder; the amplitude
is non-contracting when the recent maximum absolute magnitude is at least
the older maximum. `__loop_exit__` records which exit happened
(RULING R31-7; the alternation count band is 100..112 under R31-5).

`report` and `report_value` are **reserved observer forms**, like the
predicate keywords: neither may be a binding name (including function names,
parameters, `local`, loop/comprehension variables, destructuring targets,
`catch` names, or an `import` module name). They are not first-class values.
Misuse is a compile-time parse error **`E005`**, before any statement in that
source unit executes. The rule also applies to REPL input, `eval`, `load_file`,
`import`, the embedding API, and `--lint`; the CLI accepts source strings with
`eigenscript -e '<source>'`.

Both forms require an **identifier operand**, optionally parenthesized:
`report of x`, `report of (x)`, and `report_value of ((x))` query the same
binding history as before. Literals, arithmetic expressions, calls, indexing,
field access, and literal argument lists (`[]`, `[x]`, `[x, y]`) are rejected
with `E005` and “requires a variable name operand”. Assign an expression to a
variable first; a temporary value has no named assignment history. This also
replaces `report`'s old non-identifier fallback (`equilibrium`, or `opaque` for
a function) and `report_value`'s undefined-name error. `of` precedence is
unchanged: `report of x + "!"` appends to the report of `x`.

As with other keywords, quoted dict keys and dot fields remain legal:
`d.report` and `d.report_value` are data fields, not bindings of reserved names.
`match` cases compare expressions; they do not introduce binders.

**`report of x`** names the most specific band true of the same
trajectory the predicates read (value channel for numerics, entropy
otherwise — #861), resolving `oscillating` → `diverging` → `improving` →
`converged` → `equilibrium` → `stable`. This arrow is report priority, not
an implication lattice: a converged one-direction tail is not `equilibrium`.
For a numeric binding, at a full window it agrees with the
bare predicates by construction: it either names a band whose predicate is
true, or — when a full window matches none of them — returns `moving`; a NaN current value returns `undefined`.
For a non-numeric binding it reports the entropy classification and need not
agree with the snapshot-based `converged` or `stable` test. The
bands are not exhaustive, and `moving` is the honest answer for the gap
(#735); only while the window is still filling may `report` fall back to an
instantaneous label the predicates don't yet confirm. See
[PREDICATES.md](PREDICATES.md).

**For observed non-numeric bindings, entropy is current-state and dH is the
assignment trajectory** (#711). `where is x` — and the entropy every classification surface reads
(`report`, the predicates, `observe`'s band, `trajectory` snapshots) —
is recomputed from the binding's **current value at ask time**, so an
in-place mutation (`dict_set`, `append`, an indexed store) is visible:
two containers with identical contents answer identical entropies, no
matter how each got there. `why is x` (dH) and its windows are a
**trajectory of assignments** — recorded when the binding is assigned,
deliberately untouched by mutation and never perturbed by a query
(asking never writes anything back):

```eigenscript
d is {"k": 1}
dict_set of [d, "k", 999999]
e is {"k": 999999}
print of ((where is d) == (where is e))
print of why is d
```
```output
true
0.0
```

**Function values are `opaque`** (#708). A function has no content the
observer can sample — its entropy is a constant — so a binding whose
current value is a function (or builtin) sits outside what the observer
measures. Rather than reporting a confident `equilibrium` that could
never move, `report`, `report_value`, and `observe`'s band answer
`opaque`, and every predicate is false. This is the same honesty rule
as `moving`: name the gap instead of picking a plausible band. The
entropy *constant* is unchanged — containers holding functions measure
exactly as before; only the direct classification of a function-valued
binding names the gap:

```eigenscript
define a() as:
    return 1
define b(p, q, r) as:
    return p + q + r
f is a
f is b
print of report of f
print of (equilibrium of f)
```
```output
opaque
false
```

The reserved predicate `chaotic of x` (bare `chaotic` for the last
observed binding) refines `oscillating`. It requires 17 finite numeric
samples, oscillation and no convergence. It returns true when no period
from 1 through 8 repeats across that history. Each lagged pair must agree
within the same relative deadband as `converged`. Confirming period k
takes about 2k steps. Longer cycles can look chaotic, so this is a
finite-window test, not proof of chaos. The detector leaves `report`
unchanged. See `examples/logistic.eigs` for the executed sweep.

**Non-finite values are not rest states.** A current NaN makes all
predicates false and `report` return `undefined`. A current infinity is
`diverging` unless the window's eleven values include the opposite-sign
infinity, in which case it is `oscillating`; the remaining predicates
are false. Float overflow produces infinity
rather than a clamped fixed point. A non-finite trajectory cannot certify
`converged`; a finite constant can, including `1e308`. There is no special
ceiling at `±1e308`. The runaway below still does not converge:

```eigenscript
z is 2.0
i is 0
loop while i < 20:
    z is z * z
    i is i + 1
print of report of z
print of (converged of z)
```
```output
diverging
false
```

**The value channel** (`report_value of x`) is the classifier used by
numeric `report` and the predicates. The three standard tests above share
no extra incumbent motion vetoes. Predicates may overlap, and `report`
keeps its priority: oscillating, diverging, improving, converged,
equilibrium, stable, moving. A true `converged` predicate can therefore
coexist with the report `improving`. `converged` is a finite-window stopping
criterion, not proof of a limit; a slow drift can fit the window.

**Trajectories cross call boundaries as snapshots** (#421). A value passed
to a function arrives with fresh binding history. `trajectory of x`
captures the original binding's state in a plain dictionary. Before the
first observation of `x`, both `observed` and `numeric` are `false`, even
for a numeric argument. `since` is `null` and `entropy` is `0.0`, matching
`where is x`. Other bindings and earlier calls have no effect.

Numeric snapshots carry `rel`, `raw`, `exact`, `best`, `since`, and `last_value`
with its exact numeric kind preserved. `exact` flags the corresponding raw
steps; `best`/`since` preserve D2's whole-history state. Their entropy
channel is absent: `dh` is `[]` and `entropy`, `dH`, `last_entropy` are
null. The `at L` and `when N` history snapshots also carry the numeric
interrogation triple and running-best state.

`classify of t` rebuilds a snapshot's value state and uses the same
classifier. `classify of [t, "entropy"]` remains available for a
non-numeric snapshot; on a numeric snapshot it raises `value`. A non-snapshot
argument raises `type_mismatch`. Replay derives observer state from recorded
values, including exact int tokens; the tape does not carry a second copy
of running-best state.

```eigenscript
define judge(t) as:
    return classify of t

x is 400000.0
i is 0
loop while i < 40:
    x is x + 5000.0
    i is i + 1
print of (report_value of x)
print of (judge of (trajectory of x))
```
```output
diverging
diverging
```

`unobserved:` blocks (and `loop` bodies inside them) skip the
**non-numeric entropy/comparison** bookkeeping. Numeric bookkeeping
remains complete, so this block does not remove numeric sampling cost. The
depth is dynamic, so it covers functions called from inside the block; an
observer predicate asked anywhere under one **raises**, because there is
no trajectory for it to classify (a performance annotation must not
change an answer):

```eigenscript
total is 0
unobserved:
    i is 0
    loop while i < 100000:
        total is total + i
        i is i + 1
print of total
```
```output
4999950000
```

What the block suppresses is the **entropy walk**, not assignment. The
writes still happen, still land in the history, and are still counted and
addressed like any other: `when is x` includes them, and each one takes
an ordinal that `<kw> is x when <n>` can address (#908). The same rule
that makes a predicate raise rather than answer from a dead trajectory
is why the counter does not quietly shrink — a performance annotation
must not change an answer.

A scalar assignment inside the block still records the relative and raw
step, exact flag, running-best state, and history snapshot. Numeric
`where`/`why`/`how`, `observe`, `trajectory`, and post-block predicate
verdicts agree with the same assignments outside the block. A predicate
asked inside the block still raises. The bare last-observed alias is not
moved by elided scratch assignments. Non-numeric entropy and comparison
windows do omit those assignments, so their verdicts and diagnostics can
differ. A numeric initializer still counts as a sample; use `null` to
declare a binding without seeding its numeric history.

```eigenscript
x is 9.0
unobserved:
    x is x * 0.5
    x is x * 0.5
print of (report of x)
print of (len of (trajectory of x).rel)
print of (why is x)
```
```output
improving
2
-2.25
```

```eigenscript
c is 0
c is 1
unobserved:
    c is 2
c is 3
print of (when is c)
print of (what is c when 3)
```
```output
4
2
```

The two forms side by side: numeric displacement and D2 state remain
complete across the block, alongside assignment counts and value windows:

```eigenscript check
x is 8.0
x is 4.0
before is (why is x)
unobserved:
    x is x * 0.5
    x is x * 0.5
print of (when is x)
print of before
print of (why is x)
print of (report of x)
```
```output
4
-4.0
-1.0
improving
```

The same program without the block gives the same numeric `when`, `why`,
and `report`:

```eigenscript check
x is 8.0
x is 4.0
x is x * 0.5
x is x * 0.5
print of (when is x)
print of (why is x)
print of (report of x)
```
```output
4
-1.0
improving
```

## Temporal interrogatives

**`when is x` counts the initial binding as one.** For a local this is
the first assignment. For a parameter it is the call-time binding (#1048),
which adds no trajectory sample and writes no tape `A` record. Each later
assignment in the same activation adds one. Thus `when` equals the number
of tape `A` records for that binding in the activation, plus one for a
parameter.

With temporal queries the runtime records assignment history. `prev of
x` is the value x held before its latest assignment. `what is x at <line>` reads the value x had at a source line. (History recording
turns on automatically when a program contains a temporal query.)

`prev of` takes a **variable name** — it looks back through that binding's
history — and binds like any other `of` (tighter than arithmetic, per the
Application rule above): `prev of x + 1` is `(prev of x) + 1`. A non-name
operand (a literal, an index/dot, or a parenthesised expression) has no
trajectory and is a parse error.

```eigenscript
score is 10
score is 25
score is 40
print of (prev of score)
print of score
```
```output
25
40
```

```eigenscript nocheck an at-line query is line-number sensitive, and a fragment prelude would shift the line it names
print of (what is score at 2)   # 25 — line-number qualified history
```

The line is the **physical** source line. A newline inside a string, f-string
text or an f-string interpolation counts, and an assignment whose value spans
several lines (a multi-line list, dict, string or interpolation) is recorded
under the statement's first line (#1251, #1381):

```eigenscript
x is 5
x is [1,
    2]
print of (what is x at 2)
print of (what is x at 1)
```
```output
[1, 2]
5
```

The same holds for every binding a statement makes: a destructured name, a
`for` loop variable (on every iteration), a comprehension variable, a
parameter default, a `catch` binding, and an `import` binding are each filed
under the first line of the statement or clause that binds them.

A runtime error inside such a statement reports a different line on purpose:
the physical line of the faulting sub-expression (see "Error handling").

### Addressing an occurrence: `when <n>`

`at <line>` addresses a **source line**, which is not injective: a line inside
a loop or a repeatedly-called function executes many times, and only the most
recent execution is reachable. `when <n>` addresses the **nth recorded
assignment** to that binding instead — 1-based, in execution order — so every
iteration is individually addressable, and the query does not shift meaning
when a line is inserted above it.

```eigenscript
x is 0
for i in range of 3:
    x is i * 10
print of (what is x when 2)
print of (what is x when 4)
print of (prev of x when 4)
print of (when is x)
```
```output
0
20
10
4
```

Every interrogative takes the qualifier: `who is x when 2`, `where is x when
2`, and `prev of x when n` (the value at assignment `n - 1`).

Retention is **bounded** — the last 256 assignments per queried binding, so a
long-running loop cannot grow without limit. `EIGS_OCC_WINDOW` sets a different
window. The two ways a query can come back empty are kept distinct: an ordinal
that has not happened yet answers `null`, while one that has aged out of the
window **raises**, because reporting a dropped value as `null` would be
indistinguishable from one that was never assigned.

## Concurrency

`spawn of [fn, args...]` runs a function on a new thread and returns a
handle; `thread_join of handle` waits and returns its result. Channels
(`channel of null`, `send`, `recv`, `try_recv`, `recv_timeout`)
communicate between threads.

Trace replay matches a spawned worker by its bound parent and that parent's
spawn occurrence, not by the order workers reach a line or nondeterministic
call. Independently created embedding threads supply stable keys before their
first event/take. Missing correspondence raises rather than borrowing another
stream's value. `docs/reference/TRACE.md` specifies the flat tape IDs, state-association
metadata and tape format compatibility rules.
Replay never crosses a session header on an ordinary take. The embedding host
explicitly advances at a quiescent boundary; an unread sibling outcome prevents
advance. Replacing memory replay preserves a suspended file's complete context.

The CLI exits 3 on recording failure (before execution if `EIGS_TRACE`
cannot be opened, after execution if a write fails), and `EIGS_REPLAY`,
`--step` and the DAP server reject a file tape with any incomplete session
at load time.

When a recorded host callback raises, both recording and replay replace
cycle back-edges, weak references and runtime handles in the caught payload
with `null`. This includes channel, thread and store handles, task IDs and
socket handles. Ordinary numbers and dictionaries with handle-like keys
remain data. Without tracing, the catch receives the original payload.
All task and channel operations require tagged handles from `task_spawn`,
`task_self` or `channel`. Arithmetic results, literal zero and rebuilt
dictionaries raise `type_mismatch` before lookup. To address main, save
its `task_self` result. If the visible channel ID or generation differs
from the handle's private identity, channel operations including
`channel_closed` raise `value` with `stale channel handle`. For a valid
handle to a reclaimed channel, `channel_closed` returns `true`.
An uncaught error in main stops the evaluation without running
outstanding cooperative tasks.

Host effects that the tape cannot reconstruct are replay boundaries. In
particular, `mktemp` raises a catchable filesystem-boundary error before it
creates a file; outside replay it creates a file and returns its fresh path.
Recorded builtins validate deterministic argument refusals before consulting
the tape. A call that raises during recording therefore raises with the same
kind and message during strict replay; it is never replaced by a recorded
return value.

Spawn arguments and values crossing a channel, `thread_join`, or cooperative-task boundary are
copied recursively. This includes buffers (payload and shape) and text builders
(bytes and builder metadata). Closures retain their captured environment by
reference, resource handles remain shared, repeated aliases split into separate
copies. An OS-thread transfer that would share a mutable tail beyond
depth 64 raises `value`. Only the owner thread may access a list, dict,
byte buffer, numeric buffer or text builder. A foreign access raises
`value` naming the kind and owner. That includes a container in the
constant pool of a `vm_run_bytecode` function and one a host function
returns (#3109).
A captured resource handle exposes its resource fields in a fresh worker
view. Reading a missing field on that view raises `value`, even if the
owner added the field to its own dictionary.
The executable kind-by-kind contract is in `docs/reference/CONCURRENCY.md`.

```eigenscript
ch is channel of null
spawn of [(v) => send of [ch, v * 2], 21]
print of (recv of ch)

define work(a, b) as:
    return a + b
h is spawn of [work, 4, 5]
print of (thread_join of h)
```
```output
[true, 42]
9
```

A handle is joined **exactly once**. `thread_join` claims the handle before
it waits, so a second join — sequential, or from another thread at the same
time — raises a catchable `value` error instead of answering `null`; a handle
whose table slot has been recycled by a later `spawn` raises rather than
joining the new thread; and `spawn`/`channel`/`task_spawn`/`store_open` raise
a catchable `limit` error when the 255-slot handle table is full instead of
returning `null` (#1146). Details and the reasoning: docs/reference/CONCURRENCY.md.

```eigenscript
define work(n) as:
    return n * 2
h is spawn of [work, 21]
print of (thread_join of h)
try:
    print of (thread_join of h)
catch e:
    print of f"{e.kind}: {e.message}"
```
```output
42
value: thread_join: thread handle 1 has already been joined
```

A worker that **dies of an uncaught error** prints its trace. If nothing ever
`thread_join`s it, the **process exits non-zero** (status 1), so a
fire-and-forget thread's failure is never swallowed into a success exit.
Joining re-raises the same error kind and message at the join site; catching
that raise observes the failure and permits exit 0, matching cooperative tasks
below (#493).
This covers a builtin spawned directly as well as a function body.
For example, `spawn of [recv, 5]` raises `type_mismatch` on the worker
with the message `recv: expected a tagged channel handle from channel`.
An error
`catch`-ed inside the worker recovers normally (exit 0). A worker's
`exit of N` is instead a state-wide, uncatchable stop request: the first
request decides the process status. VM threads observe it at loop back edges
and builtin returns, and main-thread waits in `recv`, `recv_timeout`,
`thread_join`, or `usleep` are woken so teardown can begin. Once a thread
observes the request, its later script statements do not run (#1149). Native I/O outside these runtime waits is not asynchronously
cancelled: teardown still waits for those workers to return before freeing
state. An interrupted join consumes its handle and defers reaping; it does not
return the target's result. Embedded outer evals have separate stop scopes;
workers retain the scope of their spawning eval (see `docs/reference/EMBEDDING.md`).
The failure is always a clean exit, never a signal (#1112).

## Cooperative tasks

`task_spawn` creates a **cooperative task** on the single interpreter
thread (unlike `spawn`, which uses an OS thread). Tasks are scheduled
round-robin: a task runs until it calls `task_yield of null`, which
hands control to the next ready task; it resumes where it left off.
Because there is one thread and a fixed policy, the interleaving is
**deterministic by construction** — the same program prints identically
on every run, with no threads and no clock. Args and results cross the
task boundary deep-copied (share-nothing, like channel sends).

`task_join of id` blocks until task `id` finishes and returns its
result (or re-raises its uncaught error as the same `{kind, message,
line}` dict — see [Error handling](#error-handling)). `task_alive of id` is `true` until the task finishes.
Keep the tagged handle returned by `task_spawn` or `task_self`. Passing a
plain number raises `type_mismatch`. Once a detached task's slot is reused,
its old handle raises a stale task handle error.

Tasks are scoped to the OS thread that spawned them: each thread has its
own scheduler and its own ready queue, so `task_yield` hands control to
the next task **on this thread** and never disturbs another. Mixing the
two models is therefore well-defined — a `spawn`ed worker runs its own
program while the parent interleaves tasks. (Before #739 the suspend
request was process-wide, so one thread's `task_yield` made every other
thread's next call return `null` mid-evaluation.)

```eigenscript
order is []
define step(tag) as:
    order is append of [order, f"{tag}-1"]
    task_yield of null
    order is append of [order, f"{tag}-2"]
    return tag

a is task_spawn of [step, "a"]
b is task_spawn of [step, "b"]
ra is task_join of a
rb is task_join of b
print of order
print of f"{ra}{rb}"
```
```output
["a-1", "b-1", "a-2", "b-2"]
ab
```

When the main program returns, any tasks still running are torn down
(the program ends). If every task is blocked with none runnable — for
example two tasks each `task_join`-ing the other — that is a `deadlock`
error, reported loudly rather than hanging. The `deadlock` is delivered
as an ordinary **catchable** error at the main task's blocked join/recv
site: a `try`/`catch` there binds `e.kind == "deadlock"` and execution
continues after the block. Only if the main task has no handler is the
deadlock terminal (loud message, non-zero exit) — a handler inside a
*worker* does not catch it, since the deadlock is delivered to main.

A task that **dies of an uncaught error** prints its stack trace, and if
nothing ever `task_join`s it the **process still exits non-zero** — a
fire-and-forget worker's failure is never silently swallowed into a
success exit. This applies to every OS thread's cooperative scheduler: an
unjoined task created inside a `spawn` worker also fails the process.
`task_join`-ing the dead task and `catch`-ing its error
recovers normally (exit 0), exactly as for an inline `try`/`catch`. A
task ended deliberately with `task_kill` is a teardown, not an uncaught
error, and does not by itself fail the process. A **detached** task (below)
can never be joined, so its uncaught error does more: it stops the program.

Tasks communicate through **mailboxes**. `task_send of [id, value]`
appends a deep-copied message to task `id`'s FIFO mailbox (share-
nothing, like channel sends); `task_recv of null` returns the next
is the non-blocking form.

A task learns its **own** id with `task_self of null` — the same
integer space `task_spawn` returns; the main task is 0. That is what
makes a *reply address* expressible: a spawner passes `task_self of
null` down as an argument (or a worker sends its own `task_self` up),
and messages can then flow back to whoever asked — the link pattern
message-based supervision needs.

A task nobody will ever join can be marked **fire-and-forget** with
`task_detach of id` (a task may detach itself via `task_self`). A
detached task releases all its resources the moment it finishes, so a
long-running program can spawn an unbounded stream of short-lived
tasks; an undetached task instead stays joinable until the program
ends. A detached task that dies of an uncaught error prints its trace
and **stops the program** (exit status 1) at main's next scheduling
point — the `task_yield`, or the blocking `task_join`/`task_recv`/
`task_sleep`, during which it ran — or in the exit drain if main never
yields. Detaching a task that has *already* died of an uncaught error
nothing joined stops the program at that `task_detach` call instead of
discarding the error. Neither stop is catchable, and both land at the
same point on every run and under replay. A detached task that must
survive its own errors catches them inside the task; the full rule,
and why `spawn`ed OS threads differ, is in
[CONCURRENCY.md](CONCURRENCY.md#when-a-task-dies-of-an-uncaught-error-1736).

```eigenscript
worker_id is 0
define worker() as:
    a is task_recv of null
    b is task_recv of null
    return a + b

worker_id is task_spawn of worker
task_send of [worker_id, 10]
task_send of [worker_id, 32]
print of (task_join of worker_id)
```
```output
42
```

### Virtual time

`task_sleep of ticks` suspends a task until a **virtual clock** advances by
wall-clock: it starts at 0 and only ever jumps **forward to the earliest
sleeper** when nothing else is runnable. So a program that sleeps runs in
zero real time and — like the rest of the task layer — replays identically,
with no dependence on how fast the machine is. Tasks therefore resume in
virtual-time order regardless of the order they were spawned, and the clock
lands on the last wake time.

```eigenscript
log is []
define nap(tag, ticks) as:
    task_sleep of ticks
    log is append of [log, tag]
    return tag

a is task_spawn of [nap, "a", 30]
b is task_spawn of [nap, "b", 10]
c is task_spawn of [nap, "c", 20]
task_join of a
task_join of b
task_join of c
print of log
```
```output
["b", "c", "a"]
```

### Seeded scheduling

By default the ready tasks run round-robin (FIFO). `task_sched_seed of n`
switches the scheduler to pick the next ready task from a seeded,
platform-independent PRNG. The schedule stays **fully deterministic** — the
same seed produces the same interleaving on every run and replays
byte-identically, recording no tape nondeterminism — but a *different* seed
explores a *different* ordering. This is the lever a deterministic simulation
tester uses to search the space of interleavings while keeping every run
reproducible. Without a seed the scheduler is unchanged, so existing programs
behave exactly as before.

```eigenscript
task_sched_seed of 42
order is []
define step(tag) as:
    order is append of [order, tag]
    task_yield of null
    order is append of [order, tag]
    return tag

a is task_spawn of [step, "a"]
b is task_spawn of [step, "b"]
c is task_spawn of [step, "c"]
task_join of a
task_join of b
task_join of c
print of order
```
```output
["b", "c", "a", "b", "c", "a"]
```

The same program with no seed prints the round-robin order
`["a", "b", "c", "a", "b", "c"]`; a different seed prints a different — but
equally reproducible — permutation.

## Buffers

`byte_buffer of n` allocates n zeroed mutable bytes, one byte per element.
A string argument copies its raw bytes. A list argument copies checked bytes,
so `byte_buffer of (read_bytes of path)` packs file data. Use `str_from_bytes`
or `write_bytes` to export it. Indexing and iteration yield ints from 0 to
255. Stores accept whole numbers in that range and raise `value` for other
numbers or `type_mismatch` for nonnumbers. Slices copy into a new byte
buffer and `len` counts bytes.

`realpath of path` resolves an existing path to an absolute physical path.
Missing paths raise `io`, embedded NUL raises `value`, and replay uses the
taped answer even if symlinks change.

`buffer of count` allocates a flat array of `count` nums (all 0).
Buffers index, slice, and iterate like lists but hold only numbers —
they are the fast path for numeric work and the JIT. Storing anything but
a number into an element is a runtime error (`cannot store str in a
buffer`), the same rule every other numeric context follows; it was the
last one that silently tolerated a non-number (#1061).

```eigenscript
b is buffer of 4
b[0] is 1.5
b[3] is 4
print of b[0]
print of (len of b)
s is 0
for v in b:
    s is s + v
print of s
```
```output
1.5
4
5.5
```

For `buffer`, `zeros` and `fill`, counts and dimensions must be exact integers
under N5. Integral floats are accepted. A negative count or dimension raises
`value`. After conversion, a request for more than 10,000,000 elements raises
`limit` before allocation. For a matrix the element count is rows times
columns. The runtime checks this cap before narrowing a size to a C `int`.
For a zero-element `buffer`, a dimension above the C `int` maximum raises
`value`. For `zeros` each dimension must be at most 10,000,000, even when the
other is zero. These checks apply in every `EIGS_STRICT` state.

The same cap applies to these tensor results, and a larger one raises `limit`:

- `add`, `subtract`, `multiply`, `divide` and `pow` of a buffer matrix and a
  buffer vector as long as its rows or its columns, where the result is a
  matrix;
- the same five on any other two buffers of different lengths, where the result
  has the shorter length;
- `gather` of one element per row of a buffer matrix;
- `matmul`, `matmul_at` and `matmul_bt`.

It also applies to an operand that a builtin copies before it computes: any
operand of `relu` or `tensor_save`, a list given to `leaky_relu`, `softmax` or
`log_softmax`, and both operands of the `matmul` family when either is a list.
Two buffers are multiplied without a copy, so only the size of their product
counts.

The five arithmetic builtins have no cap on two buffer vectors, or two buffer
matrices, of equal length, on a buffer and a number, or when an operand is a
list. `sqrt`, `exp`, `expm1`, `log`, `log1p`, `log2`, `log10`, `negative`,
`zeros_like` and `sum` have none either. Where two buffers meet inside lists
that the arithmetic builtins combine, the rules above apply to them. `mean` and
`norm` raise `limit` only above 2,147,483,647 elements.

A tensor builtin that takes a list of any shape follows it 200 levels deep, the
limit `json_encode` has, and raises `value` past that: the arithmetic ones
(`add`, `subtract`, `multiply`, `divide`, `pow`), `sqrt`, `exp`, `expm1`,
`log`, `log1p`, `log2`, `log10`, `negative`, `zeros_like`, `sum`, `mean` and
`norm`. A list that contains itself exceeds it wherever the builtin follows it
all the way down. For the arithmetic builtins the limit is on the depth of the
result. A broadcast can make that deeper than either operand, and a shorter
operand can end it early: `add of [x, [5.0]]` can answer for a list `x` that
contains itself.

### `zeros of n` is a buffer

`zeros of n` is the same flat container under the name numeric code reaches
for first: it returns a **buffer** of `n` zeros, not a list of `n` boxed
numbers. `zeros of [rows, cols]` is unchanged — that spelling still builds the
nested-list tensor, because 2-D list code indexes rows. `zeros_like of t`
mirrors its argument's container: a buffer in gives a buffer out, a list in
gives a list out.

```eigenscript
z is zeros of 4
print of (type of z)
print of z
z[1] is 2.5
print of (sum of z)
m is zeros of [2, 3]
print of (type of m)
print of m
print of (type of (zeros_like of z))
```
```output
buffer
<buffer:4>
2.5
list
[[0.0, 0.0, 0.0], [0.0, 0.0, 0.0]]
buffer
```

This is a **breaking change** (#1093). Before it, `zeros of n` answered a list:
`type of (zeros of 4)` was `list` and `print of` showed `[0, 0, 0, 0]`. Code
that genuinely needs the list form spells it out — `[0 for i in range of n]` —
and code that only indexes, assigns, iterates, reduces or passes the vector to
a tensor builtin needs no change, because a buffer supports all of those.

### Reductions

`sum of a` returns the total of a buffer's (or tensor's) elements, and
`norm of a` returns the L2 (Euclidean) norm, `sqrt(sum_i a[i]*a[i])`.

`add`, `subtract` and `multiply` preserve exact ints for scalar operands and
for each pair of list elements, with `value` on int64 overflow. `negative`
preserves int scalar and list elements and raises at INT64_MIN. Buffer
arithmetic remains float. A buffer kernel stops at its first raised result,
releases its partial output and does not read later elements (#1417).
An all-int `sum` returns an exact int, while a
float anywhere in a nested input selects float addition for the entire
reduction. A buffer selects float addition too. An empty list's sum is int
zero, in both call forms. On buffers, `sum`, `mean` and `norm` use IEEE
arithmetic. A non-finite arithmetic result raises `value` only with
`EIGS_STRICT=1`.

`min` and `max` select a value from a flat numeric list or a buffer.
They return a float for a buffer and raise `value` on empty input.
In every mode they can return infinity and propagate NaN from any
position. Neither operation changes `math_flags`.

`list_contains` tests membership. `list_index_of` returns the first
matching zero-based index or `-1` if absent. Both searches use `==`.
For a shaped buffer, the index counts cells in row-major order.

```eigenscript
exact is sum of [9007199254740993, 1]
print of [exact, num_type of exact]
mixed is sum of [9223372036854775807, 1, 0.5]
print of [num_type of mixed, mixed == 9223372036854775808.0]
print of [num_type of (sum of []), num_type of (sum of ([]))]
print of (add of [[9007199254740993, 2], [1, 3]])
try:
    negative of (-9223372036854775807 - 1)
catch e:
    print of e.kind
```
```output
[9007199254740994, "int"]
["float", true]
["int", "int"]
[9007199254740994, 5]
value
```

```eigenscript
v is buffer of 4
v[0] is 1
v[1] is 2
v[2] is 3
v[3] is 4
print of (sum of v)
print of (norm of v)
```
```output
10.0
5.477225575051661
```

`dot of [a, b]` returns the sum over `i` of `a[i] * b[i]` for two numeric
buffers (the length is the shorter of the two).

```eigenscript
a is buffer of 4
b is buffer of 4
a[0] is 1
a[1] is 2
a[2] is 3
a[3] is 4
b[0] is 0.5
b[1] is 1.5
b[2] is 2.5
b[3] is 3.5
print of (dot of [a, b])
```
```output
25.0
```

Floating list `sum` and list `mean` accumulate doubles from left to right; list `norm` accumulates squared doubles in that order, then takes the square root.

For the buffer forms of these reductions (`sum`, `norm`, `dot`), the
summation **order (association) is unspecified**: callers must not depend on
the exact low-bit rounding of the result. This is a deliberate opt-in — it licenses an
optimizing backend (such as the AOT native compiler) to reassociate the sum
across SIMD lanes, which a strict left-to-right `loop while` accumulation
forbids. Integer `sum` checks int64 overflow and never silently rounds or
wraps. Floating results may be NaN or infinity. Write the explicit loop when
you need a fixed reduction order.

### Shaped buffers (tensors)

A buffer can carry a 2-D shape, making it a flat-backed matrix. `buffer of
[rows, cols]` allocates a `rows*cols` buffer with that shape, and `reshape of
[buf, rows, cols]` shapes an existing flat buffer (the element count must
match). `shape of buf` returns `[rows, cols]` for a shaped buffer, or `[count]`
when unshaped. Indexing stays flat (`buf[r*cols + c]`).
Reading a cell returns its IEEE value without arithmetic traps. Structural buffer equality compares
stored doubles directly with IEEE equality; list/dict self-equality follows
that rule through nested and cyclic containers, including NaN float elements.
Arithmetic on buffers and mixed list/buffer operands follows the scalar
arithmetic rule. `write_bytes`, `str_from_bytes`, `f64_from_bytes`, `inflate` and `buf_from_pcm16le` require exact bytes in 0..255 (N5/Q1).
Audio samples clamp to their documented sample range.
Raw buffer copies, typed serialization and internal buffer-only kernel work
areas retain their stored representation.

The tensor builtins operate directly on the flat data — no per-call conversion.
`matmul of [a, b]` multiplies two shaped buffers (a 1-D buffer is a row vector,
so `matmul of [vec, mat]` returns a 1-D result); `matmul_at` / `matmul_bt`
multiply with the first / second operand transposed (`aᵀ·b`, `a·bᵀ`) without
materialising the transpose. All three matrix products round each
multiplication to binary64 before adding it to the accumulator, in ascending
inner-index order; multiplication and addition are not fused.
`add`, `subtract`, `multiply`, `divide` are
elementwise, with a `[cols]` buffer broadcast over the rows of a
`[rows × cols]` buffer and a number broadcast over every element; `relu`,
`leaky_relu`, `softmax`, `log_softmax`, `sum`, `mean`, `norm`, `gather`
compute on the shape, and `scatter_add` is `gather`'s in-place dual. The
result for float inputs is identical to the nested-list tensor form. Int
list arithmetic stays exact, while buffer storage converts ints to floats,
so storing integer weights as shaped buffers can change their precision.
Shaped buffers are the substrate the reverse-mode autograd tape in
`lib/autograd.eigs` runs on.

`softmax`, `log_softmax`, `relu`, `leaky_relu`, `matmul`, `matmul_at` and
`matmul_bt` treat infinity and NaN elements as arithmetic in list, scalar
(where supported) and buffer forms. For a 2-D numeric list,
these builtins raise `value` if row lengths differ.
With `EIGS_STRICT` unset or `0`, each
result retains its IEEE value and the arithmetic flags derived from it;
`EIGS_STRICT=1` raises on a non-finite result, while a finite result still
answers (for example, `relu` of `-inf` is `0.0`). A raise returns no result
and leaves the input unchanged. `softmax` uses `exp(x[j] - m) / s` and
`log_softmax` uses `(x[j] - m) - log(s)`, where `m` is the first-maximum
scan (`x[j] > m`) and `s = sum(exp(x - m))`. There is no uniform fallback
or probability floor: `log_softmax` of `[0, -1000]` is `[0.0, -1000.0]`.
A scalar is a one-element row: finite input gives `1.0` / `0.0` for
`softmax` / `log_softmax`, and non-finite input gives NaN. `relu` is
`x < 0 ? 0.0 : x`; `leaky_relu` is `x < 0 ? 0.01 * x : x`, so both
propagate NaN. `tensor_save` and `tensor_load` preserve
infinities and NaNs in all modes (#2444).

### `gather` and an out-of-range index

`gather of [matrix, indices]` selects `matrix[i][indices[i]]` for each row.
An index outside the row **raises** `index_range` — in every form, on a list
tensor and on a shaped buffer alike. There is no element at that index, so an
answer of `0.0` would be a stand-in the caller cannot tell from a real `0`
(a Q-value, a log-probability); `scatter_add`, which is `gather`'s gradient and
takes the same index, raises on it too.

```eigenscript
q is [[1.0, 2.0, 3.0], [4.0, 5.0, 6.0]]
print of (gather of [q, [2, 0]])
try:
    print of (gather of [q, [2, 3]])
catch e:
    print of e["kind"]
    print of e["message"]
```
```output
[3.0, 4.0]
index_range
gather: column index 3 out of range for row 1 (cols 3)
```

Per-row selection raises `type_mismatch` if a selected list element is not a
list or a selected row belongs to a 1-D buffer. The error names `gather`
and the zero-based row index in every `EIGS_STRICT` state. A scalar index
still selects one element from a 1-D list or buffer.

These tensor builtins accept a buffer wherever they accept a flat numeric
list as a tensor operand, and return a buffer when **every** tensor operand
was a buffer:
`add`/`subtract`/`multiply`/`divide`/`pow`, `sqrt`/`exp`/`expm1`/`log`/`log1p`/`log2`/`log10`/`negative`,
`matmul`, `softmax`/`log_softmax`/`relu`/`leaky_relu`, `gather` on a
shaped-buffer matrix,
`zeros_like`, and the `numerical_grad`/`sgd_update` family
(including the `_rows`/`_cols` variants, whose index vector may also be a
buffer). Mixing a buffer with a list in `add`/`subtract`/`multiply`/`divide`/`pow`
or `matmul` yields a list. `shape` accepts a buffer and always returns a list,
`tensor_save` accepts one, and `gather of [vec, i]` on a 1-D tensor returns
element `i`, a number. The reductions
(`sum`, `mean`, `norm`) return a number from either container. A 1-D buffer
reads as a 1-D tensor and a shaped buffer as its `rows x cols` 2-D tensor, so
the numbers agree element for element with the equivalent list.
`tensor_save` answers `true` once the file is written; a path it cannot open, a write that comes back short, or a close that fails raises a catchable `io` error naming the path and the system's reason, and the partial file is left where the write stopped, as `write_text` leaves it.
See [tensor file limits](BUILTINS.md#persistence) for the row and memory caps that apply to both `tensor_save` and `tensor_load`.
The per-thread tensor writers `stream_open`, `stream_write` and `stream_close` raise `io` with the path and system reason on file errors, and a failed write is reported again until the stream closes.
In the CLI, exceeding the process file size limit raises `io` on a file write or flush. This includes `write_text`, `write_bytes` and closing a buffered stream. A partial file can remain.
`write` buffers stdout. `write`, `print` and `flush` raise `io` if they detect an output failure. A failure first detected at the CLI's final flush produces one diagnostic on stderr and status 1. An explicit `exit of N` keeps status N.

`sgd_update`, `sgd_update_rows` and `sgd_update_cols` update parameters in
place. Only selected cells with a corresponding gradient enter the
calculation. For lists and buffers alike, the default and `EIGS_STRICT=0`
store IEEE results, including infinity and NaN. With `EIGS_STRICT=1`, a
non-finite result raises `value` before any write unless a repeated index
or shared row lets a later calculation read an earlier write. The learning
rate must be finite (`null` selects 0.01).

For error behaviour, see [`tensor_load`](BUILTINS.md#errors-tensor_load), [`sgd_update`](BUILTINS.md#errors-sgd_update), [`audio_music_play`](BUILTINS.md#errors-audio_music_play).

`read_text`, `read_bytes`, and `read_bytes_buf` follow Python's exception
model: a missing or unreadable path, or a directory in place of a file, raises
a catchable `io` error whose message contains the path and the operating-system
reason. An empty file is successful and returns the reader's empty value.
If a read fails after returning some bytes, these readers and `md5_file`
raise `io` and discard the partial result. A file that shrinks during the
read can still end cleanly. In that case the readers use the bytes read.
`read_line` also raises `io` on stdin errors, including failures partway
through a line. It returns a final unterminated line before returning
`null` at clean EOF.
When a named path is an unseekable stream (such as `/dev/stdin`, a pipe, or a
FIFO), these readers consume it in chunks through EOF. Their file-size caps
also bound streams; the read stops at cap+1 bytes and raises `io` rather than
buffering an unbounded producer.

```eigenscript
l is [1.0, 4.0, 9.0]
b is buf_from_list of l
print of (sqrt of l)
print of ((sqrt of b)[2])
print of (type of (sqrt of b))
print of (type of (add of [b, l]))
print of (mean of b)
```
```output
[1.0, 2.0, 3.0]
3.0
buffer
list
4.666666666666667
```

```eigenscript
w is buffer of [2, 2]
w[0] is 1
w[1] is 2
w[2] is 3
w[3] is 4
x is buffer of 2
x[0] is 1
x[1] is 1
y is matmul of [x, w]
print of y[0]
print of y[1]
print of (shape of w)
```
```output
4.0
6.0
[2, 2]
```

## Evaluation order

Expressions evaluate in a deterministic left-to-right order. Evaluation is
strict except for the conditional right operand of `and` and `or`:

- A call evaluates its callee first and then its arguments from left to right.
  A chained call completes the inner call before evaluating the outer call's
  arguments.
- An index expression evaluates its target and then its index. An indexed
  assignment evaluates its target, index, and value in that order, and only
  then performs the mutation. A plain binding assignment evaluates its value
  before changing the binding.
- List elements evaluate from left to right. Dictionary entries evaluate in
  source order, with each key immediately followed by its value.
- Interpolated f-string expressions evaluate in their textual left-to-right
  order before the completed string is available.
- An ordinary binary operator evaluates its left operand, then its right
  operand, and then applies the operator.
- `and` evaluates its left operand and evaluates the right operand only when
  the left is truthy. `or` evaluates its right operand only when the left is
  falsy.

If any evaluated callee, argument, target, index, assigned value, literal
member, interpolation, or operand raises, its effects and all earlier effects
remain. No later item in that construct is evaluated, and the call, lookup,
assignment/mutation, literal or f-string construction, or operator application
is not performed. For a chained call, a raise also prevents every enclosing
call that has not yet occurred. A short-circuit operator similarly skips its
right operand when its left operand raises.

This executable example shows the same rule for successful and raising
operands:

```eigenscript
log is []
define note(label, value) as:
    append of [log, label]
    return value
define stop(label) as:
    append of [log, label]
    throw of label

a is [note of ["first", 1], note of ["second", 2]]
print of log
log is []
try:
    b is (note of ["left", 1]) + (stop of "right")
catch e:
    print of log
```
```output
["first", "second"]
["left", "right"]
```

### Evaluation guarantees

**Promise:** `and` / `or` short-circuit and return the deciding operand
(`5 and 3 == 3`, `0 or 7 == 7`).

**Status:** Enforced.

## Evaluation model reference

The facts that govern every program, in one place:

1. **Execution**: statements run top to bottom; the file is the program.
   Source is compiled to bytecode and run on a stack VM; hot code is
   JIT-compiled on x86-64. None of this changes semantics.
2. **Application**: `of` is function application and binds tighter than
   arithmetic: `f of x + 1` is `(f of x) + 1`.
3. **Argument spreading**: a *literal* list argument is an argument list at every count: 2+ elements spread into parameters and a 1-element literal list passes its element; a list passed via a variable never spreads. Exception: a 1-parameter,
   non-defaulted callee has only one parameter to spread into, so a
   2+-element list doesn't spread there either — it re-collects whole
   and binds to that one parameter (`one of [3, 4]` binds `a = [3, 4]`
   for `define one(a)`).
4. **Scope**: `is` updates the nearest enclosing binding or creates a
   local; `local` forces the current scope. Functions see and may
   mutate their defining environment (closure capture by reference).
5. **Values**: numbers are signed int64 or 64-bit floats under the
   shared `num` type; `num_type` distinguishes their kinds. Strings
   are immutable; lists, dicts, and buffers are mutable and passed
   by reference; `==` is structural.
6. **Truthiness**: `0`, `false`, `null`, `""`, `[]`, `{}`, an empty buffer and
   an empty text builder are falsy; everything else is truthy. Comparisons
   yield `true`/`false` (type `bool`).
7. **Errors**: runtime errors unwind to the nearest `try`; uncaught
   they halt the program with exit code 1. Integer floor division and integer
   modulo by zero raise a `value` error; float arithmetic follows IEEE 754.
8. **Observation**: asking opts a binding into observation from its first
   assignment. A bare predicate opts in every possible last binding. Temporal queries
   additionally record history.

<!-- Embed contract: #1038/#1028; language-level observer semantics unchanged. -->
The C embedding API starts observer recording open. Source evals retain
cross-unit history by default; hosts may explicitly promise isolated observer
use with `eigs_set_eval_observer_isolated`. Missing history then raises
conservatively instead of answering a rest value. See the
[embedding observer contract](EMBEDDING.md#observer-contract-1038--1028).

### HTTP startup and response attribution

With the HTTP extension, `spawn` inherits its parent's active HTTP shared
store, including before `http_early_bind` or `http_serve` and from a code
route. Joined and detached workers use the same store; each `shared_*`
operation is atomic, but a sequence of calls is not a transaction.
A listening server is not required: HTTP builds initialize the store for
top-level scripts. Spawn inherits only the store. In a spawned OS thread,
`http_route`, `http_route_authed`, `http_static`, `http_cors`,
`http_response_header`, `http_early_bind` and `http_serve` raise catchable
`value` errors for valid arguments before accessing server configuration.
Request-local request and response state is not inherited; outbound HTTP remains available.

`http_request_body`, `http_session_id`, `http_request_headers` and
`http_request_header` raise catchable `value` errors when the calling thread
is not answering a request, including the main program outside a route and
threads spawned by a route. Called functions, cooperative tasks and route
auth source on the answering thread see the same request.
`http_request_body`, `http_fetch` and `http_post` preserve all body bytes, including NUL.

Before routes, auth or static files, the HTTP server answers `400` to missing
HTTP/1.1 `Host` fields (except `CONNECT`), duplicate fields, or invalid host
bytes. It follows Go's host byte set; empty values and HTTP/1.0 without
`Host` remain valid. See the HTTP refusal table in [BUILTINS.md](BUILTINS.md#optional-http-extension).

`shared_set` and `shared_incr` raise `value` when a write would exceed
`EIGS_HTTP_SHARED_MAX_BYTES` or that variable breaks the numeric HTTP limit
rule. Every `shared_*` call checks the variable and raises while it is invalid.
`shared_incr` on an existing non-numeric value raises `type_mismatch`. These refusals leave entries and byte accounting
unchanged; subsequent operations can proceed. Argument checks run first.
The internal no-store guard protects HTTP-enabled C hosts registering only
request builtins without a store context; ordinary scripts cannot reach it.
See [the shared-store contract](BUILTINS.md#shared-store-cross-worker-keyvalue-primitive).

The valid server configuration call below raises `value` in a spawned thread. Profiles that omit
HTTP also raise `value` when the unavailable builtin is referenced.

```eigenscript
define configure() as:
    try:
        http_route of ["GET", "/worker", "body"]
    catch e:
        return e.kind
    return "accepted"
print of (thread_join of (spawn of configure))
```
```output
value
```

`http_fetch of request` takes a dict with `url` and optional `method`, `headers`,
`body`, `timeout` and `redirect`. Both HTTP clients follow up to 20 redirects
(301, 302, 303, 307, 308) by default with one deadline. `http_fetch` accepts
`"follow"`, `"manual"` to return the redirect or `"error"` to raise `io`.
Both clients refuse HTTPS to HTTP redirects by default. Only `http_fetch`
can opt in with `"redirect": "follow-insecure"`, which can send bodies and
custom headers in cleartext.
It returns exactly `status` (int), `headers` (lower-case names, duplicate
values joined), `body` (complete string) and `url` (final URL). Statuses 4xx/5xx are answers; a failed or incomplete
exchange raises. URL and argument refusals occur before I/O and the tape.
`http_post` shares the exchange, keeping its list/JSON-header interface and
body-only result. A short list or a URL without an `http://` or `https://`
prefix returns `""` before header validation. Empty header text means no caller headers. Non-empty header
text that fails to parse as JSON, or a decoded header name or value containing
CR or LF, raises `value`. See [outbound HTTP](BUILTINS.md#outbound-http) for
the full validation rules, limits, environment and replay behavior.

`http_request_header of name` returns all matching fields of the server-framed
request head, in order, with ASCII case ignored and surrounding spaces and
tabs trimmed. The name is a string of 1–64 token bytes; invalid types and
names raise. The server refuses malformed fields and continuations before
routing. Neither the request line nor body is a field. `http_request_headers`
returns the request line and header lines through the empty line without
the body. See [the HTTP builtins](BUILTINS.md#optional-http-extension).

A code route can call `http_respond of {"status": 404, "headers": {"Content-Type": "text/html"}, "cookies": ["sid=x; HttpOnly"]}`
to set its own status, headers and cookies; its final value is still the body.
Settings merge within this request, failed calls change nothing, and an
uncaught raise, including an unobserved uncaught error in a cooperative task
or `spawn` worker, drops them before the generic 500. The route waits for every
unjoined worker before responding. An explicit `exit` retains precedence and
does not produce a 500. See [the response rules](BUILTINS.md#per-worker-code-routes).

With the HTTP extension, `http_early_bind of port` (or `of null`) listens
while initialization continues, answering 503 with `Retry-After: 1`.
`http_early_bind of [port, "/livez"]` explicitly opts one exact GET/HEAD
request target into liveness 200s; `http_serve` then hands every path to the
normal router. Readiness must check the actual routed resource.
`http_response_header of ["X-Eigen-Release", "build-id"]` before serving
attaches that field to every response, including startup and static files.
Header names/values are validated and a rejected registration prevents server
startup. See [HTTP builtin rules](BUILTINS.md#optional-http-extension) for the full
limits and reserved names (#1128, #1129).
`http_static` adds up to 16 folders at prefixes that begin with `/` and name
path segments. Trailing slashes are dropped; empty, root-only, relative and
duplicate normalized prefixes raise `value`, and the 17th raises `limit`.
`http_static` raises `value` for any prefix containing a byte outside printable ASCII,
a space, `?`, `#`, a backslash, a double quote, an angle bracket, a caret,
a backtick or a brace. Use the spelling the client sends, such as
`/caf%C3%A9` for `/café`. After trailing slashes are dropped, an empty
segment (`//`) or a complete dot segment (`.`, `..`, or their
case-insensitive `%2e` spellings) also raises `value`, naming the prefix
and segment; a refused call registers nothing (#2490). Segments split only
at `/`; other dotted names such as `/a.b`, `/..a`, `/a..` and `/...` remain legal.
The longest matching segment prefix selects the folder without fallback.
Exact routes take precedence over static files. Static prefixes serve only
`GET` and `HEAD`. File lookup refuses `.` and `..` segments and symlinks at
every depth with the same 404 as a missing file. A known path with an unsupported
method returns 405 with a sorted `Allow` list. Automatic `OPTIONS` returns
204 with the same list, or 404 for an unknown path. Both `http_route` and
`http_route_authed` raise `value` for an unknown or lowercase HTTP method.
`http_route` and `http_route_authed` require a nonempty path beginning with
`/`, without `?`, `#`, bytes at or below 0x20, or 0x7F. A path with an empty
segment (`//`) or a complete dot segment (`.`, `..`, or their case-insensitive
`%2e` spellings) raises `value` at registration, naming the path and reason,
and registers nothing. `/` and one trailing slash are legal; `/a` and `/a/`
remain different routes.

The server removes the query and matches routes and static prefixes against
the path bytes as received, including dot and empty segments. It does not
percent-decode, clean the path or redirect to a cleaned spelling. With only
`/b` registered, a literal `GET /a/../b/x` gets 404. Once a
static prefix matches, file lookup resolves the suffix under its directory.
An authenticated route blocks static fallback for every method at that path,
including ASCII case variants. Explicit routes still match byte for byte.

Routes and the static roots are fixed once `http_serve` starts: `http_route`,
`http_route_authed` and `http_static` then raise, including from a `code`
route, and an uncaught error in a `code` route's source answers 500 with a
generic body; the error message goes to the server's stderr only (#1140).

`db_connect` accepts libpq URI or keyword/value `DATABASE_URL` strings.
It uses libpq's parser and supplies `connect_timeout=3` only when absent;
explicit timeouts are preserved and connection strings have no fixed-length copy.
Parser refusals return the `error` status with libpq's message.

Tensor sizes and indices follow N5: an integral float is accepted and a
fraction raises `value`. `gather` keeps the selected list cell's int/float kind, and `add`, `subtract`, `multiply`, `negative` and all-int `sum` keep ints on all-int lists; buffer elements and other numeric tensor calculations are floats. `shape`
returns integer dimension counts. `mean` and `norm` use the same arithmetic
rule on lists and buffers.

```eigenscript
g is gather of [[[1, 2], [3, 4]], [1.0, 0]]
print of [g, num_type of g[0], num_type of (shape of g)[0]]
try:
    gather of [[10, 20], 0.5]
catch e:
    print of e.kind
```
```output
[[2, 3], "int", "int"]
value
```

Buffer sizes, indices, offsets and counts follow N5. Byte inputs to
`str_from_bytes`, `f64_from_bytes`, `inflate` and `buf_from_pcm16le` must be
exact integers in 0..255; fractions and out-of-range bytes raise `value`.
`buf_len`, `f64_to_bytes` and `inflate` return integer counts or bytes;
buffer storage and scalar buffer reads are floats. Byte and PCM codecs
refuse non-finite input cells with `value`.

`buf_deinterleave`'s `count` is optional by omission only: an explicit `null`
count raises `type_mismatch` in every `EIGS_STRICT` state; see
[`buf_deinterleave`](BUILTINS.md) (#2467).

Audio playback (`audio_play`, `audio_play_loop`, `audio_stream_push`) refuses
stored non-finite buffer samples at the scalar boundary in every `EIGS_STRICT` state
(N13). Under `EIGS_STRICT=1` a NaN preserves the first diagnostic and INVALID flag. Finite
samples clamp to [-1,1], then round PCM16 half away from zero (Q7/Q4).
Channel indices and loop counts follow N5; continuous mixer gain stays
fractional after clamping to [0,4].

For a single frame, set `EIGS_GFX_DUMP` to a fresh directory.
`gfx_present` writes the back buffer to `frame.ppm` before presenting.
It refuses to overwrite a file. Sandbox, tape recording and replay skip the write.
Set `EIGS_GFX_READY=one-frame` to leave `ui.app_loop` after that presentation.

Graphics draw calls start in alpha blend mode. Use `gfx_blend_mode of "add"`
for additive drawing, `"none"` to overwrite pixels, or `"alpha"` to restore
alpha blending. The mode applies to primitives and textures. Lines, points
and polygons accept an optional trailing alpha, which defaults to 255.
`gfx_polygon of [vertices, r, g, b, a]` fills a closed path of `[x, y]` pairs
by the even–odd rule. It needs SDL 2.0.18 or later.

With a window open, `gfx_image_load of path` decodes a PNG using optional
libpng 1.6. `gfx_image_capture of [x, y, width, height]` copies a rectangle
inside the back buffer before present. Both return an image handle.
`gfx_image_size of image` returns integer pixel dimensions.
`gfx_image_draw of [image, x, y, width, height, alpha, degrees]` scales
and rotates clockwise around the centre. Pixel coordinates and dimensions
are exact integers. Width and height are 1..4096. Draw coordinates are
−65536..65536 and alpha rounds and clamps to 0..255.
`gfx_image_free of image` releases one handle. `gfx_close` releases all
remaining images. A stale handle raises `value`.

Use `font is gfx_font_open of [path, pixels]` to select a TrueType face
and size. Pass `font` in the scale slot of `gfx_text`, `gfx_text_width`,
`gfx_text_height` or `gfx_text_ink`. A trace records the font bytes for
replay. Release the handle with `gfx_font_close of font` or close the window
with `gfx_close of null`.

Q7 magnitude validation also applies before SDL is loaded:

```eigenscript
try:
    gfx_delay of 1e300
catch e:
    print of e.kind
```
```output
value
```

### IEEE bits and canonical NaNs (N12)

`f64_bits of number` returns the IEEE-754 binary64 representation as a
signed int64 two's-complement bit pattern. An int input first converts to
float (Q2), so this is a representation operation, not an exact integer
conversion. `f64_bits of -0.0` is `-9223372036854775808`.
`f64_from_bits of bits` returns a float. Its input follows N5: an exact
int64 or an integral float in int64 range is accepted; fractions,
non-finite inputs and out-of-range floats raise `value`.

`buf_get_bits of [buffer, index]` returns a cell's raw bits as an int,
preserving every NaN payload. `buf_set_bits of [buffer, index, bits]`
stores those bits verbatim and returns `null` (R24-1). The setter's bits
and both indices follow N5. Negative or out-of-range indices raise
`index_range`; a non-buffer, non-number argument or missing buffer/index/bits
raises `type_mismatch`, in every `EIGS_STRICT` state. The buffer forms retain
`buf_get`/`buf_set` argument validation, including strict surplus-argument
rejection.

Every float NaN becomes `0x7FF8000000000000`, including values constructed
by `f64_from_bits` and doubles crossing the [embedding API](EMBEDDING.md).
Signed zero, infinity and finite representations keep their bits. The bits
APIs accept non-finite float representations without arithmetic traps or
changes to `math_flags`. Ordinary reads preserve IEEE values and canonicalize NaNs (R24-2).

```eigenscript
b is buffer of 1
print of [f64_bits of -0.0, f64_from_bits of 4607182418800017408.0]
print of (buf_set_bits of [b, 0.0, 9218868437227405313])
print of [buf_get_bits of [b, 0], f64_bits of (f64_from_bits of (buf_get_bits of [b, 0]))]
print of (f64_bits of (buf_get of [b, 0]))
try:
    f64_from_bits of 0.5
catch e:
    print of e.kind
```
```output
[-9223372036854775808, 1.0]
null
[9218868437227405313, 9221120237041090560]
9221120237041090560
value
```

### Stored buffer data boundary

A buffer holds any double. Reading or writing a cell, iterating, copying
and saving a tensor preserve infinities and NaNs in every mode. A scalar
read canonicalizes a NaN without changing the stored bits or math flags.
Buffer arithmetic follows the list rule. It returns IEEE results by default
and with `EIGS_STRICT=0`. With `EIGS_STRICT=1`, a non-finite result raises
`value`. Conversions to bytes, indices, PCM samples and JSON still reject
non-finite values in every mode.

```eigenscript
p is buffer of 1
buf_set_bits of [p, 0, 0xFFF0000000000000]
print of p[0]
```
```output
-inf
```

### Buffer equality

Buffers compare their stored doubles with IEEE equality: NaN differs from
everything, even itself; infinities compare by sign; signed zeros are equal.
Equality never raises or changes math flags, in every `EIGS_STRICT` state.

```eigenscript
p is buffer of 1
buf_set_bits of [p, 0, 0xFFF0000000000000]
g is buf_from_list of ([1e308])
print of (p == p)
print of (p == g)
buf_set_bits of [p, 0, 0x7FF8000000000000]
print of (p == p)
```
```output
true
false
false
```

## Non-finite values at encoding boundaries

`json_encode` refuses NaN and either infinity with a `value` error, including
values inside lists, dicts and buffers. Finite buffers keep their existing
JSON `null` representation. Byte-value encoders and integer conversions also
refuse non-finite inputs. These data-boundary refusals apply in every strict
mode, independently of the opt-in arithmetic trap.

JSON and store encoders return failure before their callers commit output.
A refused `shared_set`, overflowing `shared_incr`, `store_put` or
`store_update` leaves the previous state unchanged. Store refusal does not
create a collection, consume an automatic ID, change the caller's record or
write file bytes. Historical stores containing quoted non-finite buffer
sentinels remain readable; new writes of those payloads refuse.

### UI boolean state

The standard UI library represents binary widget state with `true` and `false` and reads it by truthiness. Numeric values, selection indices, bitmasks, and `null` absence sentinels remain distinct. Constructors and setters reject `0` and `1` for a boolean field; a number assigned to a field directly is read by truthiness. See [UI widget state](UI.md).

## Formal grammar

The parser accepts the following EBNF. See [functions](#functions) for argument binding and [modules](#modules) for import resolution.

### Notation

```
=           definition
|           alternation
[ ... ]     optional
{ ... }     zero or more repetitions
( ... )     grouping
'...'       terminal (keyword or symbol)
UPPER       token class (from lexer)
lower       non-terminal (grammar rule)
```

### Lexical Grammar

#### Tokens

```
NUM         = HEX | DEC
DEC         = digit { digit } [ '.' { digit } ] [ exp ]
            | '.' digit { digit } [ exp ]
            ; the decimal form is parsed with strtod: scientific notation
            ; (1e5, 1E5) also lexes as one number and a trailing dot (1.)
            ; is accepted. Malformed forms like 1.2.3 are a parse error
            ; (one statement per line, #326/#315).
HEX         = ( '0x' | '0X' ) hexdigit { hexdigit }
            ; integer-only, lexed explicitly on all profiles (#378).
            ; After leading zeros, at most 16 hex digits fit the 64-bit
            ; two's-complement pattern. Larger values (#2692) and
            ; hex-float forms (0x1p4, 0xA.8) are parse errors.
exp         = ( 'e' | 'E' ) [ '+' | '-' ] digit { digit }
hexdigit    = digit | 'a'..'f' | 'A'..'F'
STR         = '"' { char | escape } '"'
FSTR        = 'f"' { char | escape | '{' expression '}' } '"'
IDENT       = ( letter | '_' ) { letter | digit | '_' }
NEWLINE     = '\n' (emitted when not inside brackets)
INDENT      = increase in leading whitespace
DEDENT      = decrease in leading whitespace
COMMENT     = '#' { any } '\n'

letter      = 'a'..'z' | 'A'..'Z'
digit       = '0'..'9'
escape      = '\n' | '\t' | '\r' | '\\' | '\"'
fstring_escape = escape | '\{' | '\}'
              # every other backslash sequence is a compile-time error
```

#### Keywords

```
is  of  define  as  if  elif  else  loop  while  for  in
return  and  or  not  null  try  catch  break  continue  import
match  case  unobserved  local
```

#### Interrogatives

```
what  who  when  where  why  how
```

#### Temporal Interrogatives (soft keywords)

```
prev  at
```

`prev` and `at` are soft keywords: they act as keywords only in
interrogative position (`prev of x`, `... at <expr>`) and fall back to
ordinary identifiers everywhere else. The six question words above are
soft in the same way — `what` not followed by `is` parses as an
identifier.

#### Reserved Observer Forms

```
report  report_value
```

These words cannot be identifiers or binding names (`E005`). Their expression
form is `('report' | 'report_value') 'of' identifier_operand`, where
`identifier_operand = IDENT | '(' identifier_operand ')'`. Other operand shapes
are `E005` errors; `of` retains normal precedence. Like every word keyword,
these words are allowed as dict keys after a dot.

#### Observer Predicates

```
converged  stable  improving  oscillating  diverging  equilibrium  chaotic
```

#### Operators and Punctuation

```
+  -  *  /  //  %
&  |  ^  <<  >>  ~
<  >  <=  >=  ==  !=
+=  -=  *=  /=  //=  %=  &=  |=  ^=  <<=  >>=
(  )  [  ]  {  }
,  :  .
|>          pipe (left-associative, desugars a |> b to b of a)
=>          lambda arrow
```

#### Whitespace Rules

- Indentation is significant (like Python)
- INDENT/DEDENT tokens are emitted based on leading spaces
- Inside `(...)`, `[...]`, or `{...}`, newlines and indentation are suppressed
  (multiline expressions allowed)
- Comments start with `#` and extend to end of line

### Syntactic Grammar

#### Program

```
program     = { statement NEWLINE }
```

#### Statements

```
statement   = define_stmt
            | if_stmt
            | loop_stmt
            | for_stmt
            | try_stmt
            | match_stmt
            | unobserved_stmt
            | import_stmt
            | return_stmt
            | break_stmt
            | continue_stmt
            | dot_assign_stmt
            | index_assign_stmt
            | destructure_stmt
            | local_assign_stmt
            | assign_stmt
            | expression

; Every statement ends at NEWLINE (or EOF/DEDENT) — leftover tokens on
; the line are a parse error ("one statement per line", #326).
; `break`/`continue` require an enclosing loop (compile error otherwise,
; #337); a module-level `return` ends the program.

define_stmt = 'define' IDENT [ '(' param_list ')' ] [ 'as' ] ':' NEWLINE block

param_list  = param { ',' param }
param       = IDENT [ 'is' expression ]
            ; the optional expression is a default value, evaluated in
            ; the defining scope when the argument is missing

if_stmt     = 'if' expression ':' NEWLINE block
              { 'elif' expression ':' NEWLINE block }
              [ 'else' ':' NEWLINE block ]

loop_stmt   = 'loop' [ 'while' ] expression ':' NEWLINE block

for_stmt    = 'for' IDENT 'in' expression ':' NEWLINE block

try_stmt    = 'try' ':' NEWLINE block
              'catch' [ IDENT ] ':' NEWLINE block

match_stmt  = 'match' expression ':' NEWLINE
              INDENT { 'case' ( expression | '_' ) ':' NEWLINE block } DEDENT

unobserved_stmt = 'unobserved' ':' NEWLINE block

import_stmt = 'import' IDENT

return_stmt = 'return' expression

break_stmt  = 'break'

continue_stmt = 'continue'

dot_assign_stmt   = target_chain '.' IDENT assign_op expression
index_assign_stmt = target_chain '[' expression ']' assign_op expression
target_chain      = ( IDENT | '(' expression ')' ) { '[' expression ']' | '.' IDENT }

destructure_stmt  = '[' IDENT { ',' IDENT } ']' 'is' expression
                  ; the RHS list length must equal the pattern length

local_assign_stmt = 'local' IDENT 'is' expression

assign_stmt = IDENT assign_op expression
assign_op   = 'is' | '+=' | '-=' | '*=' | '/=' | '//=' | '%='
            | '&=' | '|=' | '^=' | '<<=' | '>>='
            ; compound forms desugar: x += e  ==  x is x + e

block       = INDENT { statement NEWLINE } DEDENT
```

#### Expressions

Precedence from lowest to highest:

```
expression  = pipe_expr

pipe_expr   = or_expr { '|>' or_expr }

or_expr     = and_expr { 'or' and_expr }

and_expr    = not_expr { 'and' not_expr }

not_expr    = { 'not' } comparison
            ; repeated 'not' associates right; 'not' binds below comparison

comparison  = bitor_expr [ comp_op bitor_expr ]
comp_op     = '==' | '!=' | '<' | '>' | '<=' | '>='
            ; comparisons do NOT chain: 1 < 2 < 3 is a parse error

bitor_expr  = bitxor_expr { '|' bitxor_expr }

bitxor_expr = bitand_expr { '^' bitand_expr }

bitand_expr = shift_expr { '&' shift_expr }

shift_expr  = addition { ( '<<' | '>>' ) addition }

addition    = multiply { ( '+' | '-' ) multiply }

multiply    = unary { ( '*' | '/' | '//' | '%' ) unary }

unary       = '-' unary
            | '~' unary
            | call

call        = primary [ 'of' unary ]
            ; the 'of' argument is a single unary-or-tighter expression — it
            ; does NOT absorb trailing infix, so `sqrt of x + 1` is
            ; `(sqrt of x) + 1` and `len of xs - 1` is `(len of xs) - 1`.
            ; Right-associative `f of g of x` and `f of -x` still hold.

primary     = NUM
            | STR
            | FSTR
            | 'null'
            | IDENT
            | interrogative
            | predicate
            | list_literal
            | dict_literal
            | lambda
            | '(' expression ')'

lambda      = '(' [ param_list ] ')' '=>' expression
```

#### Postfix Operators

After any primary expression, zero or more postfix operations:

```
postfix     = primary { subscript | '.' word }
word        = IDENT | any keyword                         ; #542
subscript   = '[' expression ']'
            | '[' [ expression ] ':' [ expression ] ']'   ; slice
```

The dot-key position accepts any word, keywords included: nothing but a
field name can appear after `.`, so there is no ambiguity to protect
against, and keys creatable by literal, `dict_set`, and `json_decode`
(`"loop"`, `"in"`, `"when"`, …) stay reachable by dot.

Note: which postfix forms a primary accepts depends on the primary.
IDENT, dict literals, parenthesized expressions, f-strings (which
desugar to parenthesized expressions), and the soft-keyword identifier
fallbacks (`prev`/`at`/question words, #328) accept both subscripts and
dot access. NUM, STR, and list literals accept only subscripts —
`[10, 20].x` is a parse error.

#### Literals

```
list_literal = '[' [ expression { ',' expression } [ ',' ] ] ']'
             | '[' expression 'for' IDENT 'in' expression [ 'if' expression ] ']'

dict_literal = '{' [ dict_entry { ',' dict_entry } [ ',' ] ] '}'
dict_entry   = expression ':' expression
```

#### Interrogatives and Predicates

```
interrogative = ( 'what' | 'who' | 'when' | 'where' | 'why' | 'how' ) 'is' expression [ 'at' expression ]
              | 'prev' 'of' expression [ 'at' expression ]

predicate     = 'converged' | 'stable' | 'improving'
              | 'oscillating' | 'diverging' | 'equilibrium' | 'chaotic'
```

The `at` qualifier pins the query to a source line: the answer is the
last value bound to the name at or before that line. The line operand
is a full expression. `prev of x` returns the value bound to `x` just
before its most recent assignment; it requires a named binding, so only
identifier operands are meaningful. Both temporal forms query the
per-name assignment history (top-level bindings) and evaluate to `null`
on a miss.

### Operator Precedence Table

From lowest to highest precedence:

| Level | Operators | Associativity | Description |
|-------|-----------|---------------|-------------|
| 1 | `\|>` | Left | Pipe (desugars `a \|> b` to `b of a`) |
| 2 | `or` | Left | Logical OR |
| 3 | `and` | Left | Logical AND |
| 4 | `not` | Right | Prefix logical NOT |
| 5 | `==` `!=` `<` `>` `<=` `>=` | None | Comparison (non-chaining) |
| 6 | `\|` | Left | Bitwise OR |
| 7 | `^` | Left | Bitwise XOR |
| 8 | `&` | Left | Bitwise AND |
| 9 | `<<` `>>` | Left | Shifts |
| 10 | `+` `-` | Left | Addition, subtraction |
| 11 | `*` `/` `//` `%` | Left | Multiplication, true/floor division, floor modulo |
| 12 | `-` (unary) `~` | Right | Arithmetic negation, bitwise NOT |
| 13 | `of` | Right | Function call / observation (`f of g of x` = `f of (g of x)`) |
| 14 | `[i]` `[a:b]` `.key` | Left | Index, slice, dot access |
| — | `=>` | — | Lambda (inside parenthesized param list) |
