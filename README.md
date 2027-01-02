<p align="center">
  <img src="logo.png" alt="EigenScript" width="300">
</p>

[Start with the tutorial](docs/guide/tutorial.md) to run your first program and inspect its history.

These examples describe the development version on `main`, which can be newer
than the version installed from the latest release. The
[built docs and playground](https://inauguralsystems.github.io/EigenScript/#eigenscript-build-version)
identify their exact source commit. For an installed release, use the
[latest release's documentation](https://inauguralsystems.github.io/EigenScript/release-docs.html);
that link's destination is generated at build time from the release tag.


Width arithmetic uses explicit wrapping, checked and saturating builtins.
N5 converts integral floats, then checks the named type range without masking.
Width results are ints; checked overflow raises `value`. `u64` uses int64 bit
patterns. `fround` returns a float after double-to-float32-to-double conversion
(ints convert to double first). See [the width builtins](docs/reference/BUILTINS.md#width-arithmetic-n9).

```eigenscript
print of [i64_wrapping_add of [9223372036854775807, 1], u8_wrapping_add of [255, 1]]
print of (fround of 0.1)
```
```output
[-9223372036854775808, 0]
0.10000000149011612
```

<p align="center">
  <a href="https://github.com/InauguralSystems/EigenScript/actions/workflows/ci.yml"><img src="https://github.com/InauguralSystems/EigenScript/actions/workflows/ci.yml/badge.svg?branch=main&event=push" alt="CI"></a>
  <a href="https://github.com/InauguralSystems/EigenScript/releases/latest"><img src="https://img.shields.io/github/v/release/InauguralSystems/EigenScript" alt="Release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-green" alt="License: MIT"></a>
  <a href="https://github.com/InauguralSystems/EigenScript/stargazers"><img src="https://img.shields.io/github/stars/InauguralSystems/EigenScript?cacheSeconds=3600" alt="Stars"></a>
  <a href="https://www.bestpractices.dev/projects/13187"><img src="https://www.bestpractices.dev/projects/13187/badge" alt="OpenSSF Best Practices"></a>
  <a href="https://codspeed.io/InauguralSystems/EigenScript"><img src="https://img.shields.io/endpoint?url=https://codspeed.io/badge.json" alt="CodSpeed"></a>
  <a href="https://github.com/InauguralSystems/EigenScript/actions/workflows/codeql.yml"><img src="https://github.com/InauguralSystems/EigenScript/actions/workflows/codeql.yml/badge.svg" alt="CodeQL"></a>
  <a href="https://securityscorecards.dev/viewer/?uri=github.com/InauguralSystems/EigenScript"><img src="https://api.securityscorecards.dev/projects/github.com/InauguralSystems/EigenScript/badge" alt="OpenSSF Scorecard"></a>
  <a href="https://codespaces.new/InauguralSystems/EigenScript"><img src="https://github.com/codespaces/badge.svg" alt="Open in GitHub Codespaces" height="20"></a>
</p>

# EigenScript

`http_fetch of {"url": "https://example.org/", "method": "GET"}` returns
the final status as an int, response headers, complete body and final `url`.
Both `http_fetch` and `http_post` follow up to 20 redirects by default.
Both clients refuse HTTPS to HTTP redirects by default. Only `http_fetch`
can opt in with `"redirect": "follow-insecure"`, which can send bodies and
custom headers in cleartext.
Use `"redirect": "manual"` with `http_fetch` to inspect the first response
before contacting another destination. The client uses the
curl library at runtime, validates before sending and raises catchable errors
for failed exchanges. `http_post` shares that exchange and returns its body.
A short list or a URL without an `http://` or `https://` prefix returns `""` before
header validation. Validation raises `value` if non-empty header text is invalid JSON or
a header name or value contains CR or LF.
See [outbound HTTP](docs/reference/BUILTINS.md#outbound-http) for limits, certificate
settings and replay.

Code routes can set their own status, headers and cookies with `http_respond`;
the route's final value stays the body. Failed calls change nothing, and an
uncaught route error drops its settings before the generic 500. The same is
true of an unobserved error in a cooperative task or `spawn` worker. A route
waits for every unjoined worker before responding; an explicit `exit` retains
precedence and is not a 500.
See [the response rules](docs/reference/BUILTINS.md#per-worker-code-routes).

`http_request_header of "origin"` returns every matching request-header value
in order. `http_request_headers` returns the request head without its body.
The request readers `http_request_body`, `http_session_id`,
`http_request_headers` and `http_request_header` raise catchable `value`
errors outside the answering thread, including the main program outside a
route and threads spawned by a route. Called functions, cooperative tasks
and route auth source on the answering thread share its request.
`http_request_body`, `http_fetch` and `http_post` preserve all body bytes, including NUL.
See [the HTTP builtins](docs/reference/BUILTINS.md#optional-http-extension).

Before routes, auth or static files, the HTTP server answers `400` to missing
HTTP/1.1 `Host` fields (except `CONNECT`), duplicate fields, or invalid host
bytes. It follows Go's host byte set; empty values and HTTP/1.0 without
`Host` remain valid. See the HTTP refusal table in [BUILTINS.md](docs/reference/BUILTINS.md#optional-http-extension).

Spawned threads inherit their parent's HTTP shared store, before serving
starts as well as from code routes. Joined and detached workers use the same
store, with atomic individual `shared_*` operations. A listening server is
not required. Spawn inherits only the store; valid server configuration calls raise
catchable `value` errors there. `shared_set` and `shared_incr` raise `value`
for over-cap writes or a malformed `EIGS_HTTP_SHARED_MAX_BYTES`; every
`shared_*` call raises while that variable breaks the numeric HTTP limit rule.
Incrementing a non-numeric stored value raises `type_mismatch`. These refusals
leave the store unchanged. See
[the shared store](docs/reference/BUILTINS.md#shared-store-cross-worker-keyvalue-primitive).

The HTTP server can register multiple static folders; the longest matching
path-segment prefix selects the folder.
Exact routes take precedence over static files. Static prefixes serve only
`GET` and `HEAD`. File lookup refuses `.` and `..` segments and symlinks at
every depth with the same 404 as a missing file. A known path with an unsupported
method returns 405 with a sorted `Allow` list. Automatic `OPTIONS` returns
204 with the same list, or 404 for an unknown path. Both `http_route` and
`http_route_authed` raise `value` for an unknown or lowercase HTTP method.
Static prefixes drop trailing
slashes, then refuse an empty segment (`//`) or a complete dot segment
(`.`, `..`, or their case-insensitive `%2e` spellings), raising `value`
and registering nothing. Segments split only at `/`; other dotted names
remain legal.
`http_static` raises `value` for any prefix containing a byte outside printable ASCII,
a space, `?`, `#`, a backslash, a double quote, an angle bracket, a caret,
a backtick or a brace. Use the spelling the client sends, such as
`/caf%C3%A9` for `/café`.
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

PostgreSQL connections accept libpq
URIs and keyword/value strings, preserving an explicit connection timeout.
See [builtins](docs/reference/BUILTINS.md) for registration limits and connection details.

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
and 48-bit-state collision limit are specified in [the builtin reference](docs/reference/BUILTINS.md).

See [Argument guards and arithmetic traps](docs/reference/SPEC.md#argument-guards-and-arithmetic-traps) for the three `EIGS_STRICT` states; wrong-typed builtin arguments raise `type_mismatch` in all three.

A complete, standalone programming language with native observer semantics,
OS-thread concurrency (`spawn`/`channel`/`thread_join`), a cooperative task
layer whose numeric task IDs are opaque generation-checked handles, and a
memory model documented in [docs/reference/CONCURRENCY.md](docs/reference/CONCURRENCY.md) —
*values* copy through a channel, including mutable buffers and text builders,
while closure environments and resource handles stay shared by reference,
a task's unjoined uncaught error fails the run on main or a spawned worker,
a GUI toolkit, embedded database, tensor math,
and a standard library with STEM modules — all in a single zero-dependency C binary.

`exit` accepts a numeric code (N5, then the C int range), or a one-number list. `null`, `[]` and `([])` mean no argument and code 0. Other types raise a catchable `type_mismatch` naming `exit` before any stop request, in every `EIGS_STRICT` state. A surplus list raises `type_mismatch` in every `EIGS_STRICT` state.

`exit of N` is state-wide even when a spawned worker calls it: VM threads stop,
blocked concurrency calls wake, and the process exits with status `N` after
worker teardown. Native I/O must return before teardown completes. Embedded
evaluations have separate stop scopes (see `docs/reference/EMBEDDING.md`).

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
The VM binds omitted parameters to `null` before evaluating defaults from
left to right. A default therefore reads `null` for its own or a later parameter.

The positions and counts of `char_at`, slice bounds, `get_at`, `set_at`,
`copy_into`, `fill` and the `list_*` mutation builtins use exact conversion
(N5). So do handle fields, bytecode ABI/counts/bytes, sandbox limits and numeric
exit codes. Integral floats are accepted; fractions and values outside the
receiving C type raise `value` before indexing or effects.
`null` alone denotes absence. `coalesce` keeps empty strings, and
`env_get` distinguishes an unset name from an empty value. Channel
receives return `[ok, value]`, including `[true, null]` for a sent null.
Use copied spawn arguments, messages or join results to transfer mutable
containers. Access from a different thread raises a `value` error.
A captured resource handle exposes its resource fields in a fresh worker
view. Reading a missing field on that view raises `value`, even if the
owner added the field to its own dictionary.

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

## Try it in your browser

**[inauguralsystems.github.io/EigenScript/playground](https://inauguralsystems.github.io/EigenScript/playground/)** —
WASM build of the interpreter; no install, runs entirely client-side.
JIT/networking/subprocess are compiled out, everything else is the
same runtime that ships in the CLI.

## Install

```bash
git clone https://github.com/InauguralSystems/EigenScript.git
cd EigenScript
./install.sh
```

This builds the hosted release (including lazily loaded graphics) and installs it to `~/.local/bin/eigenscript`.

Requires only `gcc` — no external dependencies.
Run `./install.sh server` to also build the HTTP + raw-TCP profile
(`eigenscript-server`), or `./install.sh server-db` to add PostgreSQL; the
latter path requires PostgreSQL development headers.

In VM/native-JIT evaluation, an unresolved omitted HTTP, network or database
builtin name raises a catchable `value` error at its first reference,
naming the unavailable capability and required profile. This occurs before
call arguments are evaluated. Local, captured and host bindings take precedence,
including a binding to null; other unknown names retain `undefined_name` errors.
`--api`, lint and token-vocabulary discovery describe the language surface,
not callable availability. Direct host global lookup returns actual absence.
Direct AOT adoption, capability imports and host grants remain separate work.

**Homebrew** (macOS + Linux):

```bash
brew install InauguralSystems/eigenscript/eigenscript
```

**Docker** (linux/amd64):

```bash
docker run --rm -v "$PWD:/work" ghcr.io/inauguralsystems/eigenscript:latest program.eigs
```

Image tags: `:latest`, `:X.Y.Z`, `:X.Y`, `:X` for releases; `:edge` tracks `main`.

## Runtime type labels

`type of null` is `"null"`; the absence value and its type label use the same spelling.

Use `same_object of [a, b]` to distinguish equal but separate lists, dicts,
buffers and functions. Scalars compare by value. Strings have no identity.
`identity_key of a` returns a replay-stable string for a dict key.
`weak_ref of a` observes a container or user function without retaining it.
`weak_get of handle` returns the live target or null, collecting cycles if needed.
Keys and weak operations require single-threaded execution. Cooperative
tasks can share weak handles.

## Run

```bash
eigenscript program.eigs    # run a script
eigenscript                 # interactive REPL (history, arrow keys, tab completion)
eigenscript --version
```

Set `EIGS_MAX_HEAP=67108864` for a 64 MiB soft limit on tracked live
allocations, excluding tape bookkeeping such as N-record encoding. See [Core limits](docs/reference/SPEC.md#core-limits) for
coverage and how to catch a `limit` error. A handler gets 128 KiB of
recovery room, up to 512 KiB across nested raises. Live requests stay
within the limit plus 8 MiB; a native operation that passes it finishes
within the limit plus 16 MiB and then raises `limit`. Compilation and
teardown are the exceptions: one very large statement, many threads that
each compile a small source, or the final cleanup of a large graph can take
the process past both. What a thread holds while it compiles source can
refuse another thread only when that thread compiles a source that needs
more than 512 KiB (about 10 KB of code), or when its growth would take the
process past the limit plus 16 MiB.
The runtime checks the combined size of `regex_match` captures and the
input and output of `read_bytes_buf` before copying them.

In `regex_find` and `regex_replace`, `^` matches only the start of the
original text. Replacing `^a` with “b” in “aaa” gives “baa”.
If the regex library runs out of memory, these functions and `regex_match`
raise `limit` and discard any partial result.

With `EIGS_REPLAY_STRICT=1`, file replay exits 3 and identifies the first
unread stream declaration (`B`), result (`N`) or continuation (`C`) when
the run ends early. Lenient replay permits a shorter run.

`--bundle` refuses to overwrite its script or optional tape, even through
a link. A bundle reserves a leading `--replay` and forwards all other
arguments to the script in order.

## The Language

A skipped branch creates no binding. At module scope and inside functions,
reading the name raises `undefined variable` unless it was already bound.
An assignment of `null` creates a binding when it runs.

Each parameter name must be unique within a `define` or lambda.
Functions with two or more parameters raise a catchable `value` error
if a required argument is missing. Declare optional parameters with a
default, for example `define add(a, b is 0) as:`.

`index_of of [s, needle, start]` searches from byte `start` (default zero)
and returns the absolute byte index of the first match or -1.
Negative starts clamp to zero. A start past the end misses even for an
empty needle, which otherwise matches at the start position. A start
inside a UTF-8 sequence is a valid byte offset. Integral floats are
accepted. Fractions and numbers outside int64 raise `value`. Non-string
operands or a nonnumeric start raise `type_mismatch` in every mode.

`trim of s` removes surrounding ASCII spaces, tabs, newlines, carriage returns,
vertical tabs and form feeds. Interior whitespace and other bytes are preserved.

Strings and f-strings accept `\n`, `\t`, `\r`, `\\` and `\"`. Use `\xNN`
for one byte or `\u{X...}` for a Unicode scalar encoded as UTF-8.
For example, `"\x48\u{20AC}"` is `"H€"`. Strings hold all bytes. `\0`, `\x00` and `\u{0}` each produce one zero byte. In f-strings, `\{` and `\}` produce literal braces.

```eigenscript check
# Variables
x is 42
name is "hello"

# Functions with named parameters (comma-separated; `add(a b)` is a parse error)
define add(a, b) as:
    return a + b

print of (add of [3, 4])

# String interpolation
print of f"Hello {name}, x is {x}"

# Loops
for i in range of 10:
    print of i

# Lists
items is [1, 2, 3, 4, 5]
print of (len of items)

# Conditionals
if x > 0:
    print of "positive"

# Dictionaries
person is {"name": "Alice", "age": 30}
print of person.name

# Closures
define make_adder(n) as:
    define inner(x) as:
        return x + n
    return inner

add5 is make_adder of 5
print of (add5 of 10)

# Error handling
try:
    result is risky_operation of data
catch e:
    print of {"kind": e.kind, "message": e.message, "line": e.line}
```

Comprehension variables are lexical to the comprehension (after its iterable
is evaluated), and `catch` names are lexical to their handlers. Neither binder
overwrites or creates an enclosing name, including when evaluation raises.
```output
7
Hello hello, x is 42
0
1
2
3
4
5
6
7
8
9
5
positive
Alice
15
{"kind": "undefined_name", "message": "undefined variable 'risky_operation'", "line": 41}
```

Comparisons, `not` and predicates return `true`/`false`, a `bool`. A bool is
not a number: `true + 1` and `(x > 0) == 1` raise, so test a bool directly
(`if x > 0:`). See [docs/reference/SPEC.md](docs/reference/SPEC.md#booleans-comparison-and-logic).

`print` writes a line to stdout; `eprint` writes the same line to stderr and
returns `null`, as `print` does. It writes to the stderr the program already
has, so `eigenscript prog.eigs > out.log 2>&1` keeps one thread's `print`
and `eprint` lines in program order, and a failed write raises `io`. The
output block below is stdout only; the `eprint` line went to stderr.

For partial output, `ewrite of x` renders the same bytes as `write of x` to
the open stderr stream and flushes it without adding a newline. It returns
`null`, raises `io` on failure and runs live during replay.

```eigenscript
print of "result: 42"
r is eprint of "note: this line goes to stderr"
print of (r == null)
```
```output
result: 42
true
```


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

### Rethrowing a caught error

`throw of e` preserves the original `e.frames` in innermost-first order.
Each frame has a `function`, `file` and `line`. To add context, use
`throw of {"kind": "service", "message": "request failed", "cause": e}`.
The wrapper gets its own frames. A handler can read `err.cause.frames`,
and uncaught text shows the oldest cause first. Malformed or cyclic
chains and chains longer than 32 errors raise `value`.

### Ask Your Code

Observation is opt-in by asking. A named question such as `what is x`,
`report of x` or `converged of x` selects x from its first assignment,
even if the question occurs later or in a closure. A bare predicate such
as `converged` selects every possible last binding in the unit. It reads
the most recently observed binding at runtime. Scratch writes inside
`unobserved:` leave that choice alone.

Each function call gives its parameters a fresh history. Before the first
observation of `x`, `trajectory of x` reports `observed` as `false`, `since`
as `null` and `entropy` as `0.0`, the same value as `where is x`.

A dynamic descriptor such as `vm_run_bytecode` cannot select a name
retroactively. Reading a binding's observer state without recorded samples
raises a `value` error, even if compiled code observes another name.
This includes `observe of x`. A descriptor must assign and observe its own
local slots before reading their trajectories, even with `EIGS_OBS_FORCE=1`.
Six questions, in plain English:

At the REPL, where an interrogative displays its answer:

```
$ eigenscript
eigs> signal is 10
eigs> signal is 14
eigs> signal is 15

eigs> what is signal     => 15        — the value now
eigs> who is signal      => signal    — the name you gave it
eigs> when is signal     => 3         — how many times it has been set
eigs> where is signal    => 15        — the current numeric value
eigs> why is signal      => 1         — its last exact displacement
eigs> how is signal      => 0.014778… — settledness of that relative step
```

In a script an interrogative is an expression, so use it where a value
goes — `print of (what is signal)`, `if (when is signal) > 2:`. A bare
`what is signal` as a statement is refused (`E004`) wherever its answer
would be **discarded** — which is everywhere except the last statement of
its block, the one position nothing pops. Don't lean on that position:
`--lint` flags the bare form (`W019`) in both:

```eigenscript check
signal is 10
signal is 14
signal is 15
print of (what is signal)
print of (when is signal)
```
```output
15
3
```

(`how` is the sixth interrogative; see the observer guide for its current
semantics.)

The runtime also classifies each value's trajectory, so a value can tell
you when it has settled instead of you writing epsilon checks by hand:

```eigenscript check
loss is 50.0
steps is 0
loop while not converged:     # exits on its own once loss settles
    loss is loss * 0.5
    unobserved:
        steps is steps + 1    # unobserved, so the bare predicate keeps reading loss
print of (report of loss)
print of steps
print of loss
```

```output
improving
35
1.4551915228366852e-09
```

```eigenscript
reading is 5.0
reading is 2.0
reading is 5.0
reading is 2.0
reading is 5.0
reading is 2.0
print of (report of reading)
```
```output
oscillating
```

Trajectory states: `converged`, `stable`, `equilibrium`, `oscillating`,
`improving`, `diverging` — handy for convergence detection, instability
alerts, or debugging without writing logging code. For noisy measurements,
test `converged of x` directly. A signal within tolerance can still read
`oscillating` in a report. Same-sign drift can veto settlement even within
that tolerance if the observer cannot resolve a decaying envelope.

The reserved predicate `chaotic of x` (bare `chaotic` for the last
observed binding) refines `oscillating`. It requires 17 finite numeric
samples, oscillation and no convergence. It returns true when no period
from 1 through 8 repeats across that history. Each lagged pair must agree
within the same relative deadband as `converged`. Confirming period k
takes about 2k steps. Longer cycles can look chaotic, so this is a
finite-window test, not proof of chaos. The detector leaves `report`
unchanged. See `examples/logistic.eigs` for the executed sweep.

The everyday payoff before any theory: `loop while not converged` supplies a
fixed 0.1%-relative step test over the last ten steps and remembers the trajectory. It is not a
drop-in replacement for a caller-chosen epsilon and guard: the registered
#1990 pre-R3.1 population found a 0.47% wrong-exit rate for the bare form and a 2.29x
median iteration ratio to its matched Python loop; the named form still needs
an explicit cap. These figures, and the decision-rule failure, are reproduced
by `python3 reports/convergence_loops/report1990.py`. See
[docs/guide/COMPARISON.md → Convergence loops](docs/guide/COMPARISON.md#convergence-loops-a-built-in-fixed-tolerance).

> **What `improving` and the rest actually mean.** For numbers the
> trajectory words read the value's own motion (#861): `converged` needs
> each of the last ten steps under 0.1% of the value, and `stable` each
> under 1% with no strong back-and-forth; neither holds while the raw steps
> run away or swing. `improving` uses
> Keras' loss convention: a significant lower running best within ten
> steps, subject to the finite-window and boundedness approximation. A
> recent improvement can remain true while the next value rises, or while
> `converged` also becomes true; `report` keeps its existing priority. For
> non-numeric values, `converged` and ordinarily `stable` compare bounded,
> detached assignment snapshots; the other predicates and `report` read
> entropy. A bounded snapshot containing a NaN float or buffer cannot converge;
> `stable` instead uses the entropy-window rule after a full bounded
> comparison window (S10-D1). Refusal clears that eligibility, preserving
> `false` / `true` / `false` for the matmul scenario's equality, stability
> and convergence. Finite mutation checks and oversized-snapshot refusals
> remain. The full model is in
> [docs/explanation/OBSERVER.md](docs/explanation/OBSERVER.md); the precise predicate semantics
> (what `converged` requires, how it differs from `equilibrium`, the
> N-step window) are in [docs/reference/PREDICATES.md](docs/reference/PREDICATES.md).

### Don't Ask — `unobserved`

Selected bindings maintain history before a query.
`unobserved:` elides non-numeric entropy/comparison work while keeping numeric
samples complete:

```eigenscript fragment i=0 n=3 acc=0 weights=[1,2,3] xs=[1,1,1]
unobserved:
    loop while i < n:
        acc is acc + weights[i] * xs[i]
        i is i + 1
```

Numeric relative/raw steps, exact flags, running-best state and live
interrogatives still update inside the block; line-qualified observer-history
snapshots at an elided line are not written. Numeric `report`, predicates and
`where`/`why`/`how` after the block give the same answers as the observed
version. Non-numeric entropy and comparison samples are elided. Programs
with no observer/history reader can skip bookkeeping automatically through
the observer gate; historical speedups from removing numeric entropy walks
do not describe R3.1's numeric path.

The block only helps **plain variables** — `x is ...`. A dict field or
list element (`d.k is ...`, `xs[i] is ...`) is never observed in the
first place, and is already mutated in place, so wrapping one buys
nothing; `--lint` flags a block with no plain-variable assignments as
W020. Note the depth is global rather than lexical: a function *called*
inside the block runs unobserved too.

Because the depth is dynamic, **an observer predicate raises inside an
`unobserved:` block** (#871):

```
Error observer.eigs:4: converged: the observer is off inside an 'unobserved:'
block, so this predicate has no trajectory to classify — the block's
depth is dynamic, so it also covers functions called from inside it
```

That is what keeps the annotation a *performance* knob: it cannot
silently change an answer. Before it raised, wrapping a call in
`unobserved:` made a settle loop return `-1` instead of `22`, and a bare
`loop while not converged` inside one never terminated at all — the
predicate could not become true, and the stall backstop that would have
ended the loop is gated on the same depth.

### Generated source

List and dict literals accept up to 100000 elements or entries. Grouping
parentheses nest up to 200 deep. Flat conditional chains can contain
1024 arms. Pass a large list as one value with parentheses, as in
`len of ([1, 2])`.

### Tensor Math

```eigenscript fragment input='zeros of [1, 8]'
w is random_normal of [8, 32, 0.1]
h is matmul of [input, w]
h is leaky_relu of h
probs is softmax of h
```

Builtins: `matmul`, `add`, `subtract`, `multiply`, `divide`, `softmax`,
`log_softmax`, `relu`, `leaky_relu`, `zeros`, `random_normal`, `shape`,
`numerical_grad`, `sgd_update`, `tensor_save`, `tensor_load`.
`tensor_save` answers `true` once the file is written; a path it cannot open, a write that comes back short, or a close that fails raises a catchable `io` error naming the path and the system's reason, and the partial file is left where the write stopped, as `write_text` leaves it.
See [tensor file limits](docs/reference/BUILTINS.md#persistence) for the row and memory caps that apply to both `tensor_save` and `tensor_load`.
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

For error behaviour, see [`tensor_load`](docs/reference/BUILTINS.md#errors-tensor_load), [`sgd_update`](docs/reference/BUILTINS.md#errors-sgd_update), [`audio_music_play`](docs/reference/BUILTINS.md#errors-audio_music_play).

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

File reads follow Python's exception model: `read_text`, `read_bytes`, and
`read_bytes_buf` raise a catchable `io` error naming the path and the operating
system reason when a path is missing, unreadable, or a directory. Empty files
remain successful empty values.
If a read fails after returning some bytes, these readers and `md5_file`
raise `io` and discard the partial result. `read_line` also raises `io` on
stdin errors and returns `null` at clean EOF.

Those of them that take a tensor take a nested list, a flat list, or a flat
numeric **`buffer`**. `matmul`, `add`, `subtract`, `multiply`, `divide`,
`softmax`, `log_softmax`, `relu`, `leaky_relu`, `numerical_grad` and
`sgd_update` return a buffer when every tensor operand was one; `shape`
returns a list. `zeros of n` returns a
buffer (`zeros of [rows, cols]` still returns the nested list) — numeric work
wants the flat container, and that is the name it reaches for.
`buffer`, `zeros` and `fill` raise `value` for negative counts or dimensions
and `limit` when the converted sizes request more than 10,000,000 elements.
Several tensor results have the same cap. Builtins such as `add`, `sqrt`
and `sum` follow a nested list 200 levels deep and raise `value` past that. [SPEC](docs/reference/SPEC.md#buffers) lists what each limit covers.

`softmax`, `log_softmax`, `relu`, `leaky_relu`, `matmul`, `matmul_at` and
`matmul_bt` accept infinity and NaN elements as IEEE arithmetic in all their
container forms. For a 2-D numeric list,
these builtins raise `value` if row lengths differ.
With `EIGS_STRICT` unset or `0`, IEEE results and their
arithmetic flags are retained; `EIGS_STRICT=1` raises only when a result is
non-finite. `relu` of `-inf` still answers `0.0`. `softmax` uses
`exp(x[j] - m) / s`; `log_softmax` uses `(x[j] - m) - log(s)`, with the
first-maximum scan `m` and `s = sum(exp(x - m))`, without a fallback or
probability floor. Thus `log_softmax` of `[0, -1000]` is `[0.0, -1000.0]`.
Scalar `softmax` / `log_softmax` are the one-element row: finite input gives
`1.0` / `0.0`, non-finite input gives NaN. `tensor_save` and `tensor_load` preserve
infinities and NaNs in all modes (#2444).

EigenScript has exact signed int64 values and IEEE-754 float64 numbers.
Decimal integer literals fitting int64 are exact; a point, exponent or
out-of-range decimal literal gives a float. Hex literals below 2^64 give
signed two's-complement ints (`0xFFFFFFFFFFFFFFFF` is -1). At 2^64 and
above, a hex literal is a parse error and `num of` raises `value` for the
same text. `type of` returns `"num"` for both kinds, and `num_type of`
distinguishes `"int"` from `"float"` (null for a non-number). Int `+ - *`
raise `value` on overflow. Unary minus and `abs` raise on INT64_MIN. Comparisons between
ints and floats are exact, including beyond 2^53; mixed arithmetic converts
ints to floats. Float overflow gives infinity, without a `1e308` clamp.
`/` returns float: a nonzero number divided by zero gives signed infinity;
`0 / 0` and float `% 0` give NaN. `sqrt of -1` and `asin`/`acos` outside
`[-1, 1]` give NaN; `log of 0` gives `-inf`. Int `// 0` and `% 0` still
raise `value`. Argument guards raise in every state. Set `EIGS_STRICT=1` to opt into
non-finite arithmetic traps; unset and `0` retain IEEE arithmetic values.

`log2` and `log10` compute base-2 and base-10 logarithms with the platform
math library. Like `log`, both map over lists and buffers and return floats.

`log1p of x` and `expm1 of x` use the C library’s accurate near-zero forms of
ln(1+x) and exp(x)-1, preserving signed zero and tiny inputs. Both map over
lists and buffers. `log1p of -1` gives `-inf`, smaller inputs give NaN, and
`expm1` overflow gives `inf`; `EIGS_STRICT=1` traps these non-finite results.


```eigenscript
not_a_number is 0.0 / 0
print of [1 / 0, -1.0 / 0, 1e308 * 10]
print of [not_a_number == not_a_number, num_type of not_a_number]
print of (log of 0)
```
```output
[inf, -inf, inf]
[false, "float"]
-inf
```

NaN is unequal to everything, including itself and through lists, dicts and
buffers. Numeric comparisons never raise or change math flags. Arithmetic
on buffers and mixed list/buffer operands follows the scalar arithmetic rule.
`write_bytes` requires exact bytes in 0..255
(N5/Q1). A raised read stops subsequent work. Byte consumers raise `type_mismatch` for a nonnumeric element in every
`EIGS_STRICT` state. `str_from_bytes` validates and preserves every byte, including zero.

A builtin documented only as `name of null` accepts `null` or `[]`. Other values raise `type_mismatch` before any I/O, state change or tape record.

Fixed- or optional-shape builtin argument lists reject surplus outer elements with a catchable `type_mismatch` error naming the builtin and maximum width, in every `EIGS_STRICT` state. Every argument guard raises before the call's mutation, I/O and tape effects. Scalar overloads, lists used as data and genuinely variadic arguments keep their documented meaning.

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

The [C embedding API](docs/reference/EMBEDDING.md#value-handles) follows Lua’s numeric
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

See the [stored-record example](docs/reference/SPEC.md#stored-records).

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

Builtin `sort` sorts a list in place. `sort_by` returns a new list.
Its keys must be all numbers or all strings. Strings compare as they do in `sort`.
Both are stable on every platform: ordering-equivalent elements or keys keep
their input order. Float values and float keys use IEEE 754 `totalOrder`:
`-0.0` precedes the equivalent class `{0, 0.0}`, and the canonical NaN comes
after `inf` (R22-1). Nonzero mixed int/float comparisons remain exact.
Equality still treats every signed or integer zero as equal. `min` and `max`
propagate a NaN in any argument position and use the same order for zeros.

## Standard Library

`list_remove_at` requires an existing zero-based position. `list_insert_at` also accepts the length to append. Negative or excessive positions raise `index_range` before mutation.

The machine-checkable EigenCore-0 reference frontend lives in [`spec/lean/`](spec/lean/).

Pure EigenScript libraries under `lib/`:

| Module | Description |
|--------|-------------|
| `lib/math.eigs` | `abs`, `max_val`, `min_val`, `clamp`, `lerp`, `dot` |
| `lib/list.eigs` | `map`, `filter`, `reduce`, `reverse`, `zip`, `flatten` |
| `lib/string.eigs` | `join`, `repeat`, `pad_left` |
| `lib/text_builder.eigs` | `text_builder_new`, `text_builder_append`, `text_builder_append_line`, `text_builder_to_string` |
| `lib/int_vector.eigs` | `int_vector_new`, `int_vector_filled`, `int_vector_from_list`, `int_vector_copy` |
| `lib/tensor.eigs` | `xavier_init`, `he_init`, `linear`, `mse_loss`, `cross_entropy_loss`, `accuracy` |
| `lib/test.eigs` | `assert_eq`, `assert_near`, `assert_true`, `test_summary` |
| `lib/format.eigs` | `fmt_num`, `fmt_percent`, `fmt_bar`, `fmt_table`, `fmt_padded` |
| `lib/args.eigs` | `parse_args`, `get_flag`, `get_opt`, `get_positional`, `require_opt` |
| `lib/datetime.eigs` | `now`, `today`, `timestamp`, `elapsed`, `timer_start`, `sleep_ms` |
| `lib/validate.eigs` | `is_number`, `is_email`, `in_range`, `is_one_of`, `validate_all` |
| `lib/http.eigs` | `route_get`, `route_post`, `json_response` |
| `lib/auth.eigs` | `auth_login`, `auth_check`, `auth_logout`, `require_auth` |
| `lib/data.eigs` | `df_from_csv`, `df_select`, `df_where`, `df_sort_by`, `df_join`, `df_group_by` |
| `lib/stats.eigs` | `mean`, `median`, `std_dev`, `variance`, `histogram`, `correlation`, `describe` |
| `lib/sync.eigs` | `lock_new`, `lock_acquire`, `lock_release`, `with_lock` |
| `lib/store.eigs` | `open`, `put`, `get`, `find`, `upsert`, `bulk_put`, `to_dataframe` |
| `lib/ui.eigs` | GUI toolkit (buttons, sliders, tables, charts, trees, etc.) |
| `lib/physics.eigs` | Kinematics, forces, waves, thermodynamics, EM, optics, relativity, quantum |
| `lib/chemistry.eigs` | Periodic table, molecular weight, stoichiometry, gas laws, pH, Gibbs |
| `lib/biology.eigs` | Population dynamics, genetics, DNA/RNA/codons, enzyme kinetics, ecology |
| `lib/engineering.eigs` | Unit conversion, DFT/signal processing, PID, structural, electrical |
| `lib/earth_science.eigs` | Atmosphere, seismology, oceanography, astronomy, climate |
| `lib/linalg.eigs` | Matrices, vectors, determinant, inverse, linear solve, eigenvalues |
| `lib/calculus.eigs` | Derivatives, integrals, root finding, ODEs (Euler, RK4), Taylor series |
| `lib/probability.eigs` | Binomial, Poisson, normal, exponential distributions, Bayesian inference |
| `lib/optimize.eigs` | Observer-aware gradient descent, simulated annealing, genetic algorithm |
| `lib/simulation.eigs` | Observer-aware spring-mass, Lotka-Volterra, heat equation, equilibrium detection |
| `lib/numerics.eigs` | Jacobi/Gauss-Seidel solvers, power iteration — observer convergence |
| `lib/experiment.eigs` | Measurement stability, entropy spike detection, regime classification |
| `lib/geometry.eigs` | Points, vectors, triangles, polygons, convex hull, circles, transforms |
| `lib/lab.eigs` | Experiment management, data collection with observer feedback, CSV export |
| `lib/audio.eigs` | `play_note`, `note_freq`, `play_chord`, drum synthesis |
| `lib/harness.eigs` | Count-and-continue test scaffolding with grep-able pass markers |
| `lib/complex.eigs` | Complex numbers as `[re, im]` — arithmetic, polar form, polynomial roots |
| `lib/autograd.eigs` | Reverse-mode autograd (Wengert tape) over the f64 tensor builtins |
| `lib/test_runner.eigs` | Multi-file suite runner — per-file and total tallies |
| `lib/utf8.eigs` | Codepoints over byte strings, strict RFC 3629 validation, and scalar encoding that raises on unencodable input |
| `lib/pkg.eigs` | `--pkg` runtime half (eigs.json, SHA-pinned lockfiles) |

The table names importable modules. The `lib/ui_*.eigs` files are
**fragments of `lib/ui.eigs`**, composed by it rather than imported directly,
so they have no row of their own. Inspect `lib/` for the current module set.

`tests/eigen.eigs` snapshots the host values used by its tokenizer, parser, evaluator, import helpers, and fresh meta environments when it loads (#1386). Later host builtin rebinding does not change those dependencies, including entropy's `log`/`divide` calls. For `load_file`, the snapshots use values visible during initialization; loaded code shares the calling module's global scope, or the host's for host code. String conversion still uses the pristine reserved f-string bridge. Explicit custom environments, debug hooks, and rebinding the interpreter's own helper names remain caller-controlled; captured caller-defined functions retain their own binding behavior.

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

An imported module's builtin names are the builtins: rebinding `len` or `str`
in your program changes them for your code, never inside a module you import
([SPEC, Modules](docs/reference/SPEC.md#modules), #1388).
If an imported module raises while running its body, retrying the import runs
the body again. The failed, incomplete namespace is not cached.
Imported modules are otherwise isolated too: they resolve only their own
bindings, their own imports, and the standard library, never the importing
program's incidental globals. Pass configuration as a function argument or
through an exported setter; use `load_file` to share the calling module's global scope, or the host's for host code
([SPEC, Modules](docs/reference/SPEC.md#modules), #2180).

```eigenscript
load_file of "lib/list.eigs"
define double as:                        # functions take one argument, n
    return n * 2
doubled is map of [[1, 2, 3], double]
print of doubled
```
```output
[2, 4, 6]
```

File loading is relative to the containing file, then the `eigs_modules` walk,
then the nearest `eigs.json` project root, then stdlib locations; absolute paths
are used as-is. There is no process cwd search. The REPL (including piped input)
and the embed API without a file path use their working directory as the base.
Source-tree binaries under `build/<variant>/` also find the repository `lib/`
through their executable path, so they can be invoked directly from any directory.
Add `eigs.json` at the root
when subdirectory files use root-relative paths. See the exact
[shared import/load_file resolution chain](docs/reference/SPEC.md#modules).


See [docs/reference/STDLIB.md](docs/reference/STDLIB.md) for the full library guide — start at
its **"Finding Things"** index ("I need to..." → module) so you reach for
`stats.median` or `data.df_group_by` instead of hand-rolling it.

## Packages

The built-in package manager installs packages from Git repositories.
Try the example library and the headless graphics test kit in an empty
project directory.

```bash
eigenscript --pkg add InauguralSystems/mypkg https://github.com/InauguralSystems/eigs-package-template
eigenscript --pkg add --dev InauguralSystems/gfx_testkit https://github.com/InauguralSystems/eigs-gfx-testkit
eigenscript --pkg install      # include transitive and test dependencies
eigenscript --pkg verify       # check the installed trees against the lockfile
```

Use `<owner>/<name>` on the command line and just the leaf name in code.
For the library above, write `import mypkg`. The test kit provides global
stubs, so tests load it with `load_file of "gfx_testkit.eigs"`.

`--pkg add` clones the repo into `eigs_modules/<name>/` and records
the resolved commit in `eigs.lock.json`. Installation runs no dependency
code. The lockfile pins the commit even if a tag moves, and `verify`
detects changes to the installed files.

`--pkg install` follows each package's dependencies and puts them in the
same flat `eigs_modules/` directory so installed packages can import one
another. Each package name gets one commit. If two packages require
different commits, installation fails and identifies both requests.

Use `--pkg add --dev` for tools needed only in development or tests.
The project records them in [`dev_deps`](docs/reference/PACKAGE_SPEC.md#dependency-resolution).
For a production build, run `--pkg install --no-dev` and
`--pkg verify --no-dev`. A dependency's own test tools stay out of your
installation in both modes.

A package can declare `"requires": ["http"]` in its own `eigs.json` or
combine a [runtime version range and required extensions](docs/reference/PACKAGE_SPEC.md#runtime-requirements).
`--pkg install` checks each dependency before replacing the installed tree.
`--pkg verify` checks the current installation. If the running binary lacks
HTTP support, `import` raises a catchable `io` error before the package runs
and suggests `make server`.

- **[eigs-package-template](https://github.com/InauguralSystems/eigs-package-template)** —
  forkable starting point for a new package
- **[awesome-eigenscript](https://github.com/InauguralSystems/awesome-eigenscript)** —
  curated index of community packages (a list, not a registry)
- **[docs/explanation/PACKAGE_DESIGN.md](docs/explanation/PACKAGE_DESIGN.md)** — design intent;
  **[CONTRIBUTING.md](CONTRIBUTING.md#publishing-a-package)** —
  naming + semver guidance for publishers

## Embedding

The default limit is 4096 live VM frames, including the module, callback
entries and bridges that push a frame. Frameless operations do not count.
Hosted native builds accept `--max-call-depth N` before the script or
`eigs_state_set_max_call_depth(state, N)` before first evaluation, from
1 through 32768. Freestanding and WebAssembly builds allow up to 4096.
Recursion through builtin callbacks also uses the thread's native stack.
Its effective depth can be lower than `--max-call-depth`, especially in
workers. Either limit raises a catchable `limit` error. Sandbox work and byte
limits apply independently.

EigenScript can be embedded in a C/C++ host. The public API is in
`src/eigs_embed.h` — opaque handles for the interpreter and per-thread
context, REPL-style source eval, error retrieval, ref-counted value
handles, and FFI registration for calling host functions from script:

```c
#include "eigs_embed.h"

static EigsValue *host_add(EigsValue *arg) {
    EigsValue *a = eigs_value_list_get(arg, 0);
    EigsValue *b = eigs_value_list_get(arg, 1);
    double sum = eigs_value_as_num(a) + eigs_value_as_num(b);
    eigs_value_release(a);
    eigs_value_release(b);
    return eigs_value_new_num(sum);
}

int main(void) {
    EigsState *st = eigs_open();
    eigs_register_function("host_add", host_add);

    EigsValue *r = eigs_eval_string("host_add of [3, 4]");
    printf("%g\n", eigs_value_as_num(r));   /* 7 */
    eigs_value_release(r);

    eigs_close(st);
}
```

The runtime is multi-state: a single process can host multiple `EigsState`
instances concurrently, each with its own global env, JIT cache, module
cache, and observer thresholds. The contract test in `src/embed_smoke.c`
(run with `make embed-smoke`) is the worked example.

## Examples

Ordered as a learning path:

```bash
eigenscript examples/hello.eigs       # printing
eigenscript examples/basics.eigs      # variables, functions, loops, strings
eigenscript examples/fizzbuzz.eigs    # conditionals and modular arithmetic
eigenscript examples/fibonacci.eigs   # recursion
eigenscript examples/sort.eigs        # algorithms with list mutation
eigenscript examples/json_config.eigs # JSON data processing
eigenscript examples/stdlib_demo.eigs  # standard library (map, filter, reduce)
eigenscript examples/data_pipeline.eigs # combining libraries for real work
eigenscript examples/observer.eigs    # observer semantics (entropy, dH)
eigenscript examples/tensors.eigs     # tensor math, gradients, SGD

# STEM simulations
eigenscript examples/stem/orbital_mechanics.eigs   # Kepler orbits via RK4
eigenscript examples/stem/climate_model.eigs       # energy balance, CO2 sensitivity
eigenscript examples/stem/genetic_drift.eigs       # Wright-Fisher population genetics
eigenscript examples/stem/signal_analysis.eigs     # DFT frequency detection
eigenscript examples/stem/greenhouse_controller.eigs # closed-loop STEM controller
```

## Test Suite

```bash
cd tests
./run_all_tests.sh    # the hosted suite (server-db adds HTTP, TCP and database coverage)
```

### Writing your own tests

For your own projects, the `--test` runner is the convention. Write
`test_*.eigs` files that use the assertion library and end with
`test_summary`:

```eigs
load_file of "lib/test.eigs"
assert_eq of [2 + 2, 4, "arith"]
assert_true of [1 < 2, "ordering"]
test_summary of null
```

```bash
eigenscript --test                 # run every test_*.eigs in ./tests (or cwd)
eigenscript --test path/to/dir     # run a specific directory
eigenscript --test a.eigs b.eigs   # run specific files
eigenscript --test --json          # machine-readable results (for CI)
```

Each file runs in its own interpreter process with isolated assertion
state. A file passes if it exits 0 and the runner captures its output.
If stdout exceeds 10 MiB, the runner reports the limit as a failure for
that file and continues. It exits nonzero if any file failed.

## Documentation

Full map: **[docs/README.md](docs/README.md)**. Highlights:

- [docs/reference/SPEC.md](docs/reference/SPEC.md) — **canonical, executable spec**: every
  construct with a runnable example and exact output, verified by the
  test suite on every commit (the spec cannot drift from the
  implementation)
- [docs/llms.txt](docs/llms.txt) — **the whole language in one file for an
  LLM**: syntax, the `of`/spread rule, the outward-scope model, observer
  idioms, the trap list, and a generate-then-validate loop. Hand it to a model
  (or read it yourself) before generating `.eigs`
- [docs/guide/COMPARISON.md](docs/guide/COMPARISON.md) — EigenScript next to
  Python/JS/Rust/Lisp, with a porting checklist (also suite-verified)
- [docs/explanation/PERFORMANCE.md](docs/explanation/PERFORMANCE.md) — benchmarks as a regression-gated
  fact: deterministic instruction counts for CI
- [docs/explanation/SYNTAX.md](docs/explanation/SYNTAX.md) — tutorial-style language guide
- [docs/reference/BUILTINS.md](docs/reference/BUILTINS.md) — builtin functions; `eigenscript --api` prints the live index
- [docs/reference/STDLIB.md](docs/reference/STDLIB.md) — standard library guide
- [docs/reference/DIAGNOSTICS.md](docs/reference/DIAGNOSTICS.md) — error format and exit codes
  (runtime headers, caught errors, and every traceback frame identify the
  compiled source as `file:line`)
- [docs/reference/TRACE.md](docs/reference/TRACE.md) — execution trace, deterministic replay, temporal interrogatives
- [docs/guide/DEBUGGING.md](docs/guide/DEBUGGING.md) — the debugging loop and the `--step` tape-stepper (time travel + trajectories)
- [docs/internals/ARCHITECTURE.md](docs/internals/ARCHITECTURE.md) — lexer → parser → bytecode VM → JIT internals
- [docs/reference/EMBEDDING.md](docs/reference/EMBEDDING.md) — C embedding API reference (`eigs_embed.h`)
- [examples/errors/](examples/errors/) — programs that fail on purpose,
  each with its expected error message (suite-verified)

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

Embedded trace replay uses stable host-provided stream keys and parent-local
spawn occurrences to match workers. Tape associations carry state grouping;
event order does not choose replay identity. Hosts explicitly advance replay
sessions between evaluations; unread sibling outcomes prevent advance. See [docs/reference/TRACE.md](docs/reference/TRACE.md)
and [docs/reference/EMBEDDING.md](docs/reference/EMBEDDING.md) for the binding and version contract.
The writer uses v16 by default and v18 with a heap cap. Both formats end
each file session with `E` and preserve integer/float kinds, chunked module
sources and length-framed oversized builtin answers. Protect tapes because
they contain the dictionary hash key. Re-record older tapes with this binary.

The CLI exits 3 on recording failure (before execution if `EIGS_TRACE`
cannot be opened, after execution if a write fails), and `EIGS_REPLAY`,
`--step` and the DAP server reject a file tape with any incomplete session
at load time.

Replay also refuses side-effecting boundaries the tape cannot reconstruct:
in particular, `mktemp` raises before creating a temporary file.
Recorded builtins validate arguments before their tape boundary, so a call
that raises during recording raises identically during strict replay instead
of returning a recorded stand-in.

## Stability

EigenScript is pre-1.0. Within 0.x, patch releases never change documented
behavior. Minor releases may break it, and [CHANGELOG.md](CHANGELOG.md)
lists each break under the release that made it.

At the **1.0 tag**, semantic versioning applies to the executable examples
in [SPEC.md](docs/reference/SPEC.md) and the core signatures in
[BUILTINS.md](docs/reference/BUILTINS.md) and [STDLIB.md](docs/reference/STDLIB.md).

- **Language changes.** Breaking changes to syntax or evaluation require a
  new [edition](docs/reference/SPEC.md#editions). Each edition lists its
  breaks and migration steps in the changelog. Every published edition works
  throughout its major version. Changes to the shared value model require a
  new major version.
- **Builtins and standard library.** Deprecation ships in a minor release.
  The runtime warns on stderr once per process per deprecated name and names
  the replacement. `--lint` gives a hint with a stable code. The reference
  marks the name **Deprecated**, and the changelog records it. Removal must
  wait until the next major release and requires at least two minor releases
  carrying the warning. To change a documented result, add a new name and
  deprecate the old one under these same rules.
- **Exceptions.** Security or soundness fixes may break compatibility
  immediately and must appear in the changelog. Behavior that contradicts
  the documented contract is a bug to fix in a minor release.

The first deprecation at or after 1.0 will introduce a shared registry for
warnings, lint hints and documentation. There is no deprecation machinery in 0.x.

**Trace tapes** have a [separate guarantee](docs/reference/TRACE.md#format-versioning-411)
from 1.0. Today replay requires an exact format and runtime match. Starting
with the frozen format, later runtimes must read older tapes and serve their
recorded values. Only additive format changes are allowed. Readers reject
newer formats and any unknown record kind even in a known format. The
recording runtime version becomes provenance only. Program output across
releases depends on language compatibility.

Observer internals, bytecode layout, the opcode ABI, bundle archive `fmt`,
JIT behavior and extension builtins (`http`/`net`/`db`/`gfx`) may change in
any release.

## Contributing

EigenScript is solo-maintained today and unpaid. See
[CONTRIBUTING.md](CONTRIBUTING.md) for the build/test gates and how
to file PRs, and [GOVERNANCE.md](GOVERNANCE.md) for how decisions
get made and how contributors can earn commit access over time.

## Editor Support

- **VS Code**: [`editors/vscode/`](editors/vscode/) — syntax
  highlighting, f-string interpolation, bracket/indent rules, **and** a
  bundled client that auto-launches the `eigenlsp` language server
  (`./install.sh` puts it on your `PATH`). Symlink it into
  `~/.vscode/extensions/` or package with `vsce`.
- **Vim / Neovim**: [`editors/vim/`](editors/vim/) — copy into
  `~/.vim/` or `~/.config/nvim/`.
- **Any LSP client**: `make lsp` builds `src/eigenlsp` (lint + syntax
  diagnostics, completion, hover, go-to-definition, find-references,
  document & workspace symbols, formatting, rename, code actions, and
  semantic tokens over stdio).
- On github.com, `.eigs` files render with Python highlighting (closest
  match) until a Linguist grammar is upstreamed.

## Build from Source

```bash
make                  # hosted release with gfx -> build/release/eigenscript
make asan             # ASan+UBSan with gfx -> build/asan/eigenscript
make test             # build and run the full suite
make server           # build with HTTP + raw TCP sockets
make server-db        # server profile plus PostgreSQL
make zlib             # release profile plus DEFLATE codecs (links libz)
make install          # install to ~/.local/bin
make clean            # remove build artifacts
```

The `tools/consumer_acceptance.sh` helper takes the release binary as its
positional input, with separate server and database-capable binaries when
needed. See [Consumer acceptance wave](docs/internals/CI.md#consumer-acceptance-wave)
for its profile options and recorded binary identities.

The Makefile's `SRC_V_*`, `FLAGS_*` and target prerequisites define each
profile's features and artifact location. Graphics in the hosted release and
ASan profiles is lazy-loaded: using it still requires SDL2 at runtime.
Make also hard-links the selected runtime
to `src/eigenscript`.

Or use the shell scripts directly: `./build.sh` and `./install.sh`.
`build.sh` writes `src/eigenscript` directly, rather than a Make variant
directory. It builds the hosted release by default, or accepts `server`
and `server-db`. `build.sh lsp` instead writes the
minimal, graphics-disabled `src/eigenlsp`. Sanitizer and zlib profiles are
Make targets, not `build.sh` options.

The builds with the HTTP extension (`make server`, `make server-db`, their
sanitizer profiles, and `./build.sh server` or `server-db`) compile llhttp, the
HTTP/1.1 parser the server reads every request through, from
`src/vendor/llhttp/`; its licence is `src/vendor/llhttp/LICENSE-MIT`. Nothing is
loaded at run time, and the other builds do not compile it.

The minimal binary is a single C program with no runtime dependencies.

For toroidal simulations, `nearest_in_range_all` returns one nearest other
active entity per input entity and never selects that entity itself; the
position-querying `nearest_in_range` does not implicitly exclude a candidate.

### Develop in a container

A [devcontainer](.devcontainer/) provides the full toolchain (gcc, clang,
`libpq-dev`, a PostgreSQL sidecar for the `ext_db` tests) with one click —
**Code ▸ Codespaces ▸ Create**, or the badge above. It pins `linux/amd64` so
the x86-64 JIT is exercised, not silently skipped. The same image backs CI's
Linux legs (`ci.yml` runs them `container:`-side), so a green build in a
Codespace and a green CI run can't drift.

> Launching a Codespace bills to *your* account's free monthly hours — you can
> open this org repo from a personal account without org Codespaces billing.

Tensor sizes and indices follow N5: an integral float is accepted and a
fraction raises `value`. With an index vector, `gather` raises `type_mismatch` at
the first selected position that has no matrix row. `gather` keeps the selected list cell's int/float
kind, and `add`, `subtract`, `multiply`, `negative` and all-int `sum` keep ints on all-int lists; buffer elements and other numeric tensor calculations are floats. `shape`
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
[`buf_deinterleave`](docs/reference/BUILTINS.md) (#2467).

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

Graphics and audio magnitudes round half away from zero and raise `value`
when the result exceeds the C call's range. This refusal happens even before
SDL is loaded:

```eigenscript
try:
    gfx_delay of 1e300
catch e:
    print of e.kind
```
```output
value
```

### IEEE bits and canonical NaNs

`f64_bits` returns a number's IEEE bits as signed int64 (an int input first
converts to float); `f64_from_bits` reconstructs a float. `buf_get_bits`
and `buf_set_bits` preserve a buffer cell's raw payload, and the setter
returns `null` (R24-1). Bits inputs and indices accept exact int64s and
integral floats in range (N5): fractions, non-finite inputs and floats
outside int64 raise `value`; wrong types raise `type_mismatch` and bad
indices raise `index_range`.

Float NaNs, including [embedded host doubles](docs/reference/EMBEDDING.md),
canonicalize to `0x7FF8000000000000`. Bit inspection and reconstruction
leave `math_flags` unchanged and do not trap non-finite representations.
Ordinary reads preserve IEEE values and canonicalize NaNs (R24-2).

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

Argument type errors raise `type_mismatch` before mutation, I/O or tape effects,
in every `EIGS_STRICT` state. `EIGS_STRICT` controls only the opt-in IEEE
arithmetic/domain trap; unset and `0` retain IEEE results.

UI widget flags use `true`/`false`: for example, `button.visible is false` hides a button and `button.enabled is true` permits interaction. Checkbox, toggle, and toggle-button `value` fields are also booleans; numeric values and selection indices remain numeric. See [`docs/reference/UI.md`](docs/reference/UI.md).

Field and index assignments accept a name or a parenthesized expression
followed by one or more accesses. Both `(f of obj).n is 5` and
`(f of xs)[0] += 1` evaluate the call once and mutate the returned container.
