# EigenScript compared to Python, JavaScript, Rust, and Lisp

`trim of s` removes surrounding ASCII spaces, tabs, newlines, carriage returns,
vertical tabs and form feeds. It preserves other bytes, including Unicode
nonbreaking spaces, rather than applying Python's Unicode whitespace rules.

Use `same_object of [a, b]` to distinguish equal but separate lists, dicts,
buffers and functions. Scalars compare by value. Strings have no identity.
`identity_key of a` returns a replay-stable string for a dict key.
`weak_ref of a` observes a container or user function without retaining it.
`weak_get of handle` returns the live target or null, collecting cycles if needed.
Keys and weak operations require single-threaded execution. Cooperative
tasks can share weak handles.

EigenScript can raise a catchable `limit` error for tracked heap growth.
Set [`EIGS_MAX_HEAP`](../reference/SPEC.md#core-limits) in decimal bytes.
A refusal first releases values the program no longer holds; cycle scans
run on the first refusal and then at most once per 4 MiB of allocation.
The handler gets 128 KiB of room past the limit, up to 512 KiB across
nested raises. Live requests stay within the limit plus 8 MiB; a native
operation that passes it finishes within the limit plus 16 MiB and then
raises `limit`. What a thread holds while it compiles source can refuse
another thread only when that thread compiles a source that needs more than
512 KiB (about 10 KB of code), or when its growth would take the process
past the limit plus 16 MiB. The runtime checks the combined
size of `regex_match` captures and the input and output of `read_bytes_buf`
before copying them. Compilation and teardown are the exceptions.
Tape bookkeeping, including the buffer for large recorded values, does not count toward the cap.
An actual allocator failure still terminates the process.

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
and 48-bit-state collision limit are specified in [BUILTINS.md](../reference/BUILTINS.md).

See [Argument guards and arithmetic traps](../reference/SPEC.md#argument-guards-and-arithmetic-traps) for the three `EIGS_STRICT` states; wrong-typed builtin arguments raise `type_mismatch` in all three.


Width arithmetic uses explicit wrapping, checked and saturating builtins.
N5 converts integral floats, then checks the named type range without masking.
Width results are ints; checked overflow raises `value`. `u64` uses int64 bit
patterns. `fround` returns a float after double-to-float32-to-double conversion
(ints convert to double first). See [the width builtins](../reference/BUILTINS.md#width-arithmetic-n9).

```eigenscript
print of [i64_wrapping_add of [9223372036854775807, 1], u8_wrapping_add of [255, 1]]
print of (fround of 0.1)
```
```output
[-9223372036854775808, 0]
0.10000000149011612
```

A translation guide: each section shows the same program in a language
you already know, then in EigenScript. Every EigenScript block followed
by an `output` block is executed by the test suite
(`tests/test_doc_examples.py`) and must produce exactly that output.
The other languages' blocks are illustrative only.

The one-paragraph summary: EigenScript reads like Python (indentation
blocks, dynamic types), applies functions with a keyword like a
concatenative language (`f of x`), is a Lisp-like single-value-kind
world underneath (everything is one of a fixed set of runtime types that `type of` names, code runs
top to bottom, no static pass), and differs from all of them in one
fundamental way: **observation is opt-in by asking**. Named questions select
a binding from its first assignment. Bare predicates select all possible
last bindings and read the most recently observed one. The language has
first-class constructs (`converged`, `what is x`, `prev of x`) for
asking the running program about its own state and history.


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

Like indexed nearest-neighbour APIs in Python's scientific ecosystem,
EigenScript's batched `nearest_in_range_all` does not count each query entity
as its own neighbour. Its scalar `nearest_in_range` takes an explicit position,
so it has no query-entity identity to exclude.

EigenScript names its absence value consistently: `type of null` returns `"null"`.

## At a glance

| | Python | JavaScript | Rust | Lisp | EigenScript |
|---|---|---|---|---|---|
| typing | dynamic | dynamic | static | dynamic | dynamic |
| numbers | int + float | float | many | many | int64 + float64 |
| assignment | `x = 1` | `let x = 1` | `let x = 1;` | `(define x 1)` | `x is 1` |
| call | `f(x)` | `f(x)` | `f(x)` | `(f x)` | `f of x` |
| blocks | indentation | braces | braces | parens | indentation |
| booleans | `True/False` | `true/false` | `bool` | `#t/#f` | `true`/`false` (`bool`) |
| null | `None` | `null/undefined` | `Option` | `nil` | `null` |
| line to stderr | `print(x, file=sys.stderr)` | `console.error(x)` | `eprintln!("{x}")` | `(display x (current-error-port))` then `(newline (current-error-port))` | `eprint of x` |
| partial stderr output | `print(x, file=sys.stderr, end="", flush=True)` | `process.stderr.write(String(x))` | `eprint!("{x}")` | `(display x (current-error-port))` | `ewrite of x` |
| errors | exceptions | exceptions | `Result` | conditions | `try`/`catch` |
| self-inspection | none | none | none | macros | interrogatives + observer |

Like Rust, EigenScript checks that `\u{X...}` denotes a Unicode scalar value
and encodes it as UTF-8. EigenScript's `\xNN` writes a single byte
even above ASCII. For example, `"\xff"` has length one and `"\u{ff}"` has
length two. These escapes work in ordinary strings and f-strings.

Like Python, EigenScript's `read_text`, `read_bytes`, and `read_bytes_buf`
raise a catchable `io` error carrying the path and operating-system reason for
missing, unreadable, and directory paths. Empty files return empty values.
If a read fails after returning some bytes, these readers and `md5_file`
raise `io` and discard the partial result. `read_line` also raises `io` on
stdin errors and returns `null` at clean EOF.

`index_of of [s, needle, start]` searches from byte `start` (default zero)
and returns the absolute byte index of the first match or -1.
Negative starts clamp to zero. A start past the end misses even for an
empty needle, which otherwise matches at the start position. A start
inside a UTF-8 sequence is a valid byte offset. Integral floats are
accepted. Fractions and numbers outside int64 raise `value`. Non-string
operands or a nonnumeric start raise `type_mismatch` in every mode.

EigenScript strings count bytes. As with Python's strict UTF-8 decoder,
`utf8.utf8_validate` rejects overlong forms and encoded surrogates.
`utf8.utf8_encode` and `utf8.utf8_from_codepoints` raise `value` on an
unencodable scalar. JSON encoding requires UTF-8 text for values and keys.

Like Rust's `eprintln!`, EigenScript's `eprint` writes `print`'s line to the
stderr stream the process already has, and returns what `print` returns,
`null`. It is flushed per call, as Python's `print(x, file=sys.stderr, flush=True)`
is, so a shell's `> log 2>&1` keeps one thread's `print` and `eprint` lines in
program order. A failed write raises `io` instead of being ignored. Unlike
writing to `/dev/stderr` by path, it opens nothing and truncates nothing.
For partial output, `ewrite of x` uses the same rendering, omits the final
newline, flushes stderr and returns `null`. It preserves embedded zero bytes.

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

`tests/eigen.eigs` snapshots the host values used by its tokenizer, parser, evaluator, import helpers, and fresh meta environments when it loads (#1386). Later host builtin rebinding does not change those dependencies, including entropy's `log`/`divide` calls. For `load_file`, the snapshots use values visible during initialization; loaded code shares the calling module's global scope, or the host's for host code. String conversion still uses the pristine reserved f-string bridge. Explicit custom environments, debug hooks, and rebinding the interpreter's own helper names remain caller-controlled; captured caller-defined functions retain their own binding behavior.

## Variables and arithmetic

In VM/native-JIT evaluation, an unresolved omitted HTTP, network or database
builtin name raises a catchable `value` error at its first reference,
naming the unavailable capability and required profile. This occurs before
call arguments are evaluated. Local, captured and host bindings take precedence,
including a binding to null; other unknown names retain `undefined_name` errors.
`--api`, lint and token-vocabulary discovery describe the language surface,
not callable availability. Direct host global lookup returns actual absence.
Direct AOT adoption, capability imports and host grants remain separate work.

Python:

```python
x = 42
x += 1
print(x)            # 43
print(7 / 2)        # 3.5
print(7 // 2)       # 3   (floor division operator)
```

EigenScript — signed int64 and IEEE-754 float64 share the `num` type;
`num_type of` distinguishes their kind. Decimal integer literals fitting
int64 are exact; a point, exponent or out-of-range decimal literal gives
a float. Hex literals below 2^64 give signed two's-complement ints, so
`0xFFFFFFFFFFFFFFFF` is -1. A hex literal of 2^64 or more is a parse error.
Int `+ - *` raise `value` on overflow. Unary minus and `abs` raise at INT64_MIN.
Mixed arithmetic converts ints to floats, while mixed-kind comparison is
exact, including beyond 2^53. `/` returns a float; `//` floors the quotient.
Float arithmetic produces IEEE results by default: overflow gives infinity,
`1 / 0` gives `inf`, `0.0 / 0` and float `% 0` give NaN, `sqrt of -1` and
out-of-domain `asin`/`acos` give NaN, and `log of 0` gives `-inf`. There is
no `1e308` clamp. Int `// 0` and `% 0` still raise `value`.
`EIGS_STRICT=1` opts into catchable errors for non-finite arithmetic;
wrong-typed builtin arguments already raise when the variable is unset. NaN compares
unequal to everything, including itself and through container structure,
without raising or changing math flags.

`log2` and `log10` compute base-2 and base-10 logarithms with the platform
math library. Like `log`, both map over lists and buffers and return floats.

`log1p of x` and `expm1 of x` use the C library’s accurate near-zero forms of
ln(1+x) and exp(x)-1, preserving signed zero and tiny inputs. Both map over
lists and buffers. `log1p of -1` gives `-inf`, smaller inputs give NaN, and
`expm1` overflow gives `inf`; `EIGS_STRICT=1` traps these non-finite results.


```eigenscript
not_a_number is sqrt of -1
print of [1 / 0, 1e308 * 10, log of 0]
print of [not_a_number == not_a_number, num_type of not_a_number]
```
```output
[inf, inf, -inf]
[false, "float"]
```

The ordinary finite arithmetic has the familiar results:

```eigenscript
x is 42
x += 1
print of x
print of (7 / 2)
print of (7 // 2)
```
```output
43
3.5
3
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

The [C embedding API](../reference/EMBEDDING.md#value-handles) follows Lua’s numeric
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

Python:

```python
def add(a, b):
    return a + b

print(add(3, 4))
```

JavaScript:

```javascript
const add = (a, b) => a + b;
console.log(add(3, 4));
```

EigenScript — a bare literal list after `of` is the argument list, at
every element count: `f of [a, b]` is two arguments, `f of [x]` is one.
(Parentheses always mean one argument: `f of ([x])` passes a literal
1-element list whole.) Functions and lambdas require comma-separated
parameters with distinct names. Both `define add(a b)` and `(a, a) => a`
are parse errors.

```eigenscript
define add(a, b) as:
    return a + b

print of (add of [3, 4])

inc is (x) => x + 1
print of (inc of 41)
```
```output
7
42
```

## Closures: the counter

Python:

```python
def make_counter():
    count = 0
    def step():
        nonlocal count
        count += 1
        return count
    return step
```

JavaScript:

```javascript
function makeCounter() {
    let count = 0;
    return () => ++count;
}
```

EigenScript — no `nonlocal` needed: assignment is outward-mutable, so
inner functions write outer variables directly. Where `name is expr` lands depends only on whether the name exists outside and on `local`: reading the name's history (`prev of x`, `when is x`), mentioning it in an inner function or lambda, or using it as a comprehension or `catch` name elsewhere in the function does not make the write local.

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
```
```output
1
2
```

Builtin `sort` sorts a list in place. `sort_by` returns a new list.
Its keys must be all numbers or all strings. Strings compare as they do in `sort`.
Both are stable on every platform: ordering-equivalent elements or keys keep
their input order. Float values and float keys use IEEE 754 `totalOrder`:
`-0.0` precedes the equivalent class `{0, 0.0}`, and the canonical NaN comes
after `inf` (R22-1). Nonzero mixed int/float comparisons remain exact.
Equality still treats every signed or integer zero as equal. `min` and `max`
propagate a NaN in any argument position and use the same order for zeros.

## Lists: map / filter / comprehension

`list_remove_at` requires an existing zero-based position. `list_insert_at` also accepts the length to append. Negative or excessive positions raise `index_range` before mutation.

List and dict literals accept up to 100000 elements or entries. Grouping
parentheses nest up to 200 deep. Flat conditional chains can contain
1024 arms. Pass a large list as one value with parentheses, as in
`len of ([1, 2])`.

Python:

```python
xs = [1, 2, 3, 4, 5]
print([v * v for v in xs])
print([v for v in xs if v % 2 == 0])
print(list(map(lambda v: v * 10, xs)))
```

EigenScript — same comprehension shape; `map`/`filter` come from the
standard library:

```eigenscript
load_file of "lib/list.eigs"
xs is [1, 2, 3, 4, 5]
print of [v * v for v in xs]
print of [v for v in xs if v % 2 == 0]
print of (map of [xs, (v) => v * 10])
```
```output
[1, 4, 9, 16, 25]
[2, 4]
[10, 20, 30, 40, 50]
```

As in Python 3, a comprehension binder is local: its iterable can read a
same-named outer value, while its filter and result read the local element.
No binder leaks after success, empty input, or an exception. EigenScript catch
binders are also handler-local (unlike Python's post-handler name deletion),
so a same-named outer binding remains untouched.

Like Python's executable-relative prefix lookup, EigenScript's source-tree
runtime finds its standard library from the executable: both `src/eigenscript`
and a directly invoked `build/<variant>/eigenscript` resolve the repository's
`lib/`, independent of the process working directory.

## Numeric arrays: the list is not the fast container

Python separates a `list` of boxed objects from a NumPy array of raw doubles,
and you pick one per use. EigenScript draws the same line between `list` and
`buffer` — and `zeros of n` hands you the flat one, because numeric code
reaches for that name first (#1093).

Python:

```python
import numpy as np
z = np.zeros(4)              # flat float64 array
z[1] = 2.5
print(type(z).__name__, z.sum())
xs = [0] * 4                 # a boxed list, when you want one
print(type(xs).__name__, sum(xs))
```

EigenScript — no import, and every tensor builtin takes either container:

```eigenscript
z is zeros of 4
z[1] is 2.5
print of (type of z)
print of (sum of z)
xs is [0 for i in range of 4]
print of (type of xs)
print of (sum of xs)
```
```output
buffer
2.5
list
0
```

`zeros of [rows, cols]` still builds the nested list (the 2-D tensor form);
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

`buffer of [rows, cols]` and `reshape of [buf, rows, cols]` build the
flat-backed matrix. `matmul`, `softmax`, `sum`, `mean`, `norm` and `gather`
accept either; `matmul`, `softmax`, and `gather` on a shaped-buffer matrix,
hand back a buffer when every tensor operand was one, and `sum`, `mean`,
`norm`, and `gather of [vec, i]` on a 1-D tensor, return a number.
`buffer`, `zeros` and `fill` require nonnegative counts and dimensions. A
negative size raises `value`, and a request above 10,000,000 elements after
integer conversion raises `limit`.
Several tensor results have the same cap. Builtins such as `add`, `sqrt`
and `sum` follow a nested list 200 levels deep and raise `value` past that. [SPEC](../reference/SPEC.md#buffers) lists what each limit covers.
`tensor_save` answers `true` once the file is written; a path it cannot open, a write that comes back short, or a close that fails raises a catchable `io` error naming the path and the system's reason, and the partial file is left where the write stopped, as `write_text` leaves it.
See [tensor file limits](../reference/BUILTINS.md#persistence) for the row and memory caps that apply to both `tensor_save` and `tensor_load`.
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

For error behaviour, see [`tensor_load`](../reference/BUILTINS.md#errors-tensor_load), [`sgd_update`](../reference/BUILTINS.md#errors-sgd_update), [`audio_music_play`](../reference/BUILTINS.md#errors-audio_music_play).
`matmul`, `matmul_at`, and `matmul_bt` round each multiplication to binary64
before adding it to the accumulator, in ascending inner-index order, on both
containers. They do not fuse the multiplication and addition.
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

Buffers retain non-finite values like lists.
Structural buffer equality compares stored doubles with IEEE equality, without
raises or math flags; NaN differs from everything, including itself, infinities
compare by sign, and signed zeros are equal. Arithmetic on buffers and
mixed list/buffer operands follows the scalar arithmetic rule. `write_bytes`, `str_from_bytes`, `f64_from_bytes`, `inflate` and `buf_from_pcm16le` require exact bytes in 0..255 (N5/Q1).
Raw copies, typed serialization and buffer-only work areas preserve their data.
`type_mismatch` error in every `EIGS_STRICT` state. `str_from_bytes` validates and preserves every byte, including zero.

One place EigenScript is louder than NumPy: an out-of-range index in `gather`
**raises** rather than answering a stand-in, on both containers — NumPy's
`np.take` raises too, while a fancy-indexed read with an out-of-range entry is
an `IndexError` there as well, so this matches. It is `gather`'s own history
that changed: the list form used to answer `0.0` (#973/#1093).
With an index vector, `gather` raises `type_mismatch` at the first selected
position that has no matrix row.

A builtin documented only as `name of null` accepts `null` or `[]`. Other values raise `type_mismatch` before any I/O, state change or tape record.

Fixed- or optional-shape builtin argument lists reject surplus outer elements with a catchable `type_mismatch` error naming the builtin and maximum width, in every `EIGS_STRICT` state. Every argument guard raises before the call's mutation, I/O and tape effects. Scalar overloads, lists used as data and genuinely variadic arguments keep their documented meaning.

## Dictionaries / objects

JavaScript:

```javascript
const user = { name: "Ada", year: 1815 };
user.field = "computing";
console.log(user.name, Object.keys(user).length);
```

EigenScript — dot access and bracket access are interchangeable
(keyword-named fields too: `d.loop`, `d.when` — like JavaScript member
access, the position disambiguates); assignment creates keys:

```eigenscript
user is {"name": "Ada", "year": 1815}
user.field is "computing"
print of user.name
print of (len of (keys of user))
```
```output
Ada
3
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

See the [stored-record example](../reference/SPEC.md#stored-records) for an exact key above
2^53 and a fractional-key refusal.

## Pattern matching

Rust:

```rust
match code {
    200 => println!("OK"),
    404 => println!("Not Found"),
    _   => println!("other"),
}
```

EigenScript:

```eigenscript
code is 404
match code:
    case 200:
        print of "OK"
    case 404:
        print of "Not Found"
    case _:
        print of "other"
```
```output
Not Found
```

## Error handling

`throw of e` preserves the original `e.frames` in innermost-first order.
Each frame has a `function`, `file` and `line`. To add context, use
`throw of {"kind": "service", "message": "request failed", "cause": e}`.
The wrapper gets its own frames. A handler can read `err.cause.frames`,
and uncaught text shows the oldest cause first. Malformed or cyclic
chains and chains longer than 32 errors raise `value`.

Python:

```python
try:
    raise ValueError("boom")
except Exception as e:
    print(f"caught: {e}")
```

EigenScript — `throw of` raises, `catch name:` binds. A thrown value
binds unchanged; a built-in runtime error binds a `{kind, message,
file, line}` dict with `kind` from a closed vocabulary. Like Python's
`co_filename`, each compiled unit retains its source identity, so the header
and every traceback frame identify `file:line` (no exception
hierarchy — discriminate on the kind string):

```eigenscript
try:
    throw of "boom"
catch e:
    print of f"caught: {e}"

try:
    x is [1] - 1
catch e:
    print of f"caught: {e.kind} at line {e.line}"
```
```output
caught: boom
caught: type_mismatch at line 7
```

## Pipes (vs Lisp threading / shell pipes)

Clojure:

```clojure
(-> 5 double inc)   ; threading macro
```

EigenScript — `|>` is built in:

```eigenscript
double is (x) => x * 2
inc is (x) => x + 1
print of (5 |> double |> inc)
```
```output
11
```

## Concurrency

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

EigenScript's trace replay identifies script workers by their parent and that
parent's spawn occurrence. Independent embedding threads use host-provided
stable keys; matching does not depend on first-event scheduling. Unbound replay
calls raise instead of borrowing another thread's nondeterministic values.
The tape association contract is documented in `docs/reference/TRACE.md`.
Replay session changes require an explicit quiescent host advance, which refuses
while a sibling has an unread outcome. Memory replay suspends and restores the
file source's cursor, pending outcomes, correspondence and strictness together.

The CLI exits 3 on recording failure (before execution if `EIGS_TRACE`
cannot be opened, after execution if a write fails), and `EIGS_REPLAY`,
`--step` and the DAP server reject a file tape with any incomplete session
at load time.

Replay refuses host effects it cannot reconstruct: `mktemp`, for example,
raises at the filesystem boundary before creating a file, while ordinary calls
retain their create-and-return-path behavior.
Like fail-fast validation in Go and Rust APIs, recorded EigenScript builtins
reject deterministic argument errors before entering the effect boundary.
Strict replay consequently preserves the original error kind and message
rather than turning a raising call into a recorded value.

Python (threads + queue):

```python
import threading, queue
q = queue.Queue()
threading.Thread(target=lambda: q.put(21 * 2)).start()
print(q.get())
```

EigenScript — `spawn` + channels:

```eigenscript
ch is channel of null
spawn of [(v) => send of [ch, v * 2], 21]
print of (recv of ch)
```
```output
[true, 42]
```

Channel messages and joined/task results deep-copy ordinary values, including
buffers and text builders. Closures keep their captured environment by
reference, and resource handles still name shared process state; the executable
kind table and graph-depth limits are in `docs/reference/CONCURRENCY.md`.

One difference in failure: a Python thread's uncaught exception is printed
and the process still exits 0. A `spawn`ed EigenScript worker that dies of
an uncaught error and is never joined fails the whole run (exit status 1) —
the exit status an unjoined cooperative task gets, including one created on
a spawned worker thread (see SPEC.md "Concurrency").
A joined worker hands its error to the joiner instead: `thread_join`
re-raises it, so catching that raise observes the failure and the run exits
0, as with `task_join`; left uncaught, it ends the joiner like any uncaught
error.
A *detached* cooperative task goes further, like a goroutine's panic in Go:
nothing can ever join it, so its uncaught error stops the program at once
(`docs/reference/CONCURRENCY.md`, #1736).
`exit` accepts a numeric code (N5, then the C int range), or a one-number list. `null`, `[]` and `([])` mean no argument and code 0. Other types raise a catchable `type_mismatch` naming `exit` before any stop request, in every `EIGS_STRICT` state. A surplus list raises `type_mismatch` in every `EIGS_STRICT` state.

A worker's `exit of N` requests an uncatchable stop of the whole state:
blocked concurrency calls wake, and VM threads unwind when they observe the
request at a loop back edge or builtin return. The first request sets the
process status. Teardown retains workers until native I/O or host callbacks
return; those calls are not asynchronously cancelled. An embedded worker keeps
the stop scope of its spawning eval, isolated from later outer evals.
Cooperative task IDs are opaque numeric handles: their packed generation
prevents a detached task's recycled slot from naming a later task.

## Convergence loops: a built-in fixed tolerance

Every numeric fixed-point loop needs a stopping rule. EigenScript remembers
the trajectory and offers a fixed tolerance, but the registered #1990
comparison shows that it does not remove every responsibility from the caller:
the named form needs a cap, and a tighter or problem-specific answer still
needs an explicit residual.

```python
# Python: the epsilon, the remembering, and the guard are all yours
def newton_sqrt(n, eps=1e-12, max_iter=1000):
    guess = n / 2 or 1.0
    for _ in range(max_iter):            # max-iter guard, by hand
        nxt = (guess + n / guess) / 2
        if abs(nxt - guess) < eps:       # epsilon threshold, by hand
            return nxt
        guess = nxt                      # remember the last value, by hand
    return guess                         # ...and hope it converged
```

EigenScript can watch a value settle, so for inputs where its fixed tolerance
and bare-loop backstop are suitable the loop can be the convergence test:

```eigenscript
define newton_sqrt as:
    guess is n / 2.0
    if guess == 0:
        guess is 1.0
    loop while not converged:
        guess is (guess + n / guess) / 2.0
    return guess

print of ("sqrt(2) = " + (str of (newton_sqrt of 2)))
```
```output
sqrt(2) = 1.414213562373095
```

`converged` reads the loop's last-assigned binding and asks that each of
its last ten steps be under `0.001·max(abs(v), abs(v_prev), 0.001)`, with no
raw runaway or swing. An ill-conditioned fit or decay too slow to see
in the available history leaves the raw drift test in force. This run exits through the predicate itself in 13
iterations. The tolerance is fixed. This is a finite-window
stopping rule; slow divergence can still fit its band. The named form needs
an explicit cap. The bare observer loop also has a stall backstop that
counts iterations with `abs(r) < dh_zero`; it does not prove a result for
every divergent input. Use a fresh function-local binding for each run.
See [PREDICATES.md](../reference/PREDICATES.md) for the standard test and residuals.

## What has no equivalent elsewhere: the observer

A dynamic descriptor such as `vm_run_bytecode` cannot select a name
retroactively. Reading a binding's observer state without recorded samples
raises a `value` error, even if compiled code observes another name.
This includes `observe of x`. A descriptor must assign and observe its own
local slots before reading their trajectories, even with `EIGS_OBS_FORCE=1`.

The reserved predicate `chaotic of x` (bare `chaotic` for the last
observed binding) refines `oscillating`. It requires 17 finite numeric
samples, oscillation and no convergence. It returns true when no period
from 1 through 8 repeats across that history. Each lagged pair must agree
within the same relative deadband as `converged`. Confirming period k
takes about 2k steps. Longer cycles can look chaotic, so this is a
finite-window test, not proof of chaos. The detector leaves `report`
unchanged. See `examples/logistic.eigs` for the executed sweep.

For non-numeric bindings, `converged` and ordinarily `stable` compare
bounded, detached assignment snapshots; finite in-place mutations are visible
on reassignment. A refused or oversized snapshot leaves both predicates false.
An accepted snapshot containing a NaN float or buffer is unequal to itself under raw
IEEE comparison, so it cannot converge; its `stable` predicate instead uses
the entropy-window rule after a full bounded comparison window (S10-D1).
Refusal clears that eligibility even if the entropy window is already complete.
The matmul scenario's equality / stability /
convergence remains `false` / `true` / `false`, with no equality-driven data
or math-flag changes. The other predicates and non-numeric `report` use entropy.

Numeric assignments update value trajectories, exact-step flags and D2's
running-best state. Numeric `where`, `why`, `how` mean current value, last
displacement, and relative-step settledness. Numeric bindings no longer
compute entropy. Other bindings retain entropy and bounded snapshots;
container entropy walks stop at references (#685). Functions classify as
`opaque` (#708), and a current numeric NaN as `undefined` with all six
predicates false.

`unobserved:` elides non-numeric entropy/comparison bookkeeping. Numeric
samples, live interrogatives and D2 state remain complete; line-qualified
observer-history snapshots at an elided line are not written;
numeric answers after the block agree with the observed version. Assignment
counts and ordinals remain complete too. A predicate asked inside the block
raises; the bare last-observed alias is not moved by elided scratch writes.
You can ask a binding about itself or its past:

```eigenscript
x is 10
x is 20
x is 30
print of (what is x)
print of (who is x)
print of (when is x)
print of (prev of x)

e is 5
loop while not converged:
    e is e * 0.5
print of (e < 0.001)
```
```output
30
x
3
20
true
```

The past is addressable per **assignment**, not just as a single step back —
so a loop's individual iterations stay reachable after it has finished:

```eigenscript
total is 0
for n in [5, 10, 20]:
    total is total + n
print of (what is total when 2)
print of (what is total when 3)
print of (what is total when 4)
```
```output
5
15
35
```

In Python the equivalent is a list you remembered to append to before the fact,
inside a loop you had already decided to instrument. Here the question is asked
afterwards, of a program that was not written to answer it. (Retention is
bounded — the last 256 assignments per queried binding — so this costs a fixed
amount rather than growing with the loop.)

In Python you would write the convergence loop with an explicit
threshold; in EigenScript the loop condition *is* the semantic intent:

```python
# Python: the epsilon is yours to pick, plumb, and tune
while abs(e_prev - e) > 1e-9:
    e_prev, e = e, step(e)
```

```eigenscript fragment e=1.0 step='(v) => v * 0.5'
loop while not converged:    # EigenScript: the runtime watches e
    e is step of e
```

And because the measurement is already paid, a trajectory is a first-class
thing you can hand to another function — `trajectory of x` snapshots the
observer's windows into a plain dict, and `classify` reads it on the other
side of the call (no equivalent exists elsewhere; a debugger watch window
is the closest analogue, and it can't cross a function boundary either):

```eigenscript
define diagnose(t) as:
    return classify of t

r is 1.0
i is 0
loop while i < 40:
    r is r * 2.0
    i is i + 1
print of (diagnose of (trajectory of r))
```
```output
diverging
```

Passing the value alone gives the parameter a fresh history. Before its
first observation, `trajectory of x` has `observed` set to `false`, a
`null` value for `since` and an `entropy` of `0.0`, matching `where is x`.

EigenScript float overflow produces `inf`, and a non-finite trajectory
cannot certify convergence. A finite constant can converge at any magnitude,
including `1e308`; there is no saturation ceiling. Keep the runaway above
going and the verdict holds:

`report` and `report_value` are reserved observer forms: unlike ordinary
functions in Python or JavaScript, they cannot be rebound or passed as values.
Their `of` operand must be a variable name (parentheses allowed); other operands
and all binding attempts fail before the source unit runs with `E005`.

```eigenscript
r is 1.0
i is 0
loop while i < 2000:
    r is r * 2.0
    i is i + 1
print of (report of r)
print of (converged of r)
```
```output
diverging
false
```

A series can also diverge while alternating. EigenScript checks whether
both even and odd samples keep advancing in the same direction. For a
noisy plateau, use the tolerance predicate `converged of x` directly,
since oscillation takes precedence in a report.

## Before / after: porting checklist

Transformations you will apply constantly when porting Python code:

| Python | EigenScript | why |
|---|---|---|
| `x = v` | `x is v` | assignment keyword |
| `f(a)` | `f of a` | application keyword |
| `f(a, b)` | `f of [a, b]` | bare literal list = argument list |
| `f([a])` (pass a 1-element list) | `f of ([a])` | parentheses = one argument |
| `True` / `False` / `None` | `true` / `false` / `null` | `bool` is not a number: `true + 1` and `true == 1` raise |
| `x ** y` | `pow of [x, y]` | `^` is XOR |
| `len(x)` | `len of x` | builtin, same name |
| `xs.append(v)` | `append of [xs, v]` | builtins, not methods |
| `while c:` | `loop while c:` | loop keyword |
| `def f():` body using `nonlocal` | plain `is` | assignment is outward-mutable |
| `d["k"]` / `d.get("k")` | `d.k` or `d["k"]` | dot works on any dict |

A worked port — Python before:

```python
def word_lengths(words):
    out = {}
    for w in words:
        out[w] = len(w)
    return out

print(word_lengths(["ada", "grace"]))
```

EigenScript after:

```eigenscript
define word_lengths(words) as:
    out is {}
    for w in words:
        out[w] is len of w
    return out

print of (word_lengths of (["ada", "grace"]))
```
```output
{"ada": 3, "grace": 5}
```

(Note the `of (["ada", "grace"])` — parenthesised: parentheses always
make the argument a single value, so the literal list arrives whole. A
bare `of ["ada", "grace"]` would also work here — two arguments to a
one-parameter function pack back into a list — but the parenthesised
form says "one list" directly. As in Python, omitting a required
argument of a multi-parameter function raises. For example, calling
`define two(a, b)` with `two of ([1, 2])` raises `value`.)

## File loading and block scope

Unlike a working-directory-based include path, EigenScript resolves imports
and loads from the file containing the call, then the `eigs_modules` walk,
then the nearest `eigs.json` project root, then stdlib locations. Absolute
paths are used as-is. There is no process cwd search; the REPL (including piped
input) and the embed API without a file path use their working directory as the
containing directory. A function retains its defining file's directory through
`eval`, including calls made while another module is being imported or an
embedding host is executing `eigs_eval_file`. The complete chain is in
[SPEC, Modules](../reference/SPEC.md#modules).

An installed package can import sibling packages from the app's flat
`eigs_modules` directory while retaining its own root for relative paths.
When `import` finds a package in the `eigs_modules` walk, it checks the
package's [runtime requirements](../reference/PACKAGE_SPEC.md#runtime-requirements).
An incompatible version or missing extension raises `io` before the
module runs. Direct file loads skip this package check.
An import caches its namespace only after the module body completes. If the
body raises, a later import retries it instead of returning partial bindings.

A skipped branch creates no binding. At module scope and inside functions,
reading the name raises `undefined variable` unless it was already bound.
An assignment of `null` creates a binding when it runs.

Main, import and load_file share these rules: a `for` binder is loop-scoped
and never writes an outer binding. Plain `is` in its body updates the nearest
existing binding, including a loop-local; otherwise it creates a binding in
the enclosing scope, like other blocks. In an imported module this search
stops at the module boundary, preserving the importer's bindings. Top-level `return` ends the file:
load_file yields its value, import finishes its namespace, and main discards
its value.

There is no function-scope exception (#1105): a binder with no prior binding
inside a function is loop-scoped like any other, so reading it after the loop
raises `undefined variable` on every road (Python, by contrast, leaks the
loop variable into the enclosing function). A pre-existing parameter, `local`
or module binding is restored after the loop.

```eigenscript
define probe() as:
    for z in [7, 8]:
        0
    return z
try:
    print of (probe of [])
catch e:
    print of e.message
```
```output
undefined variable 'z'
```

An imported module's namespace is a **live view** of that module's
bindings, the way Python's module objects are — `m.x` reads the current
binding and `m.x is v` writes it, for a number or string exactly as for
a dict. It is not a copy taken at import time, so no "box your module
state in a container or importers go stale" rule exists (#1057):

```eigenscript
write_text of ["cmp_live.eigs", "seen is 0\ndefine tick() as:\n    seen is seen + 1\n"]
import cmp_live
cmp_live.tick of null
print of cmp_live.seen
if file_exists of "cmp_live.eigs":
    remove_file of "cmp_live.eigs"
```
```output
1
```

A namespace supports `keys`, `values` and `len`. Like Python modules,
it reports a miss at the access.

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

Builtin names inside a module are isolated the way Python's are: a Python
module's `len` is unaffected by `__main__` rebinding `len`, and an
EigenScript module's `len`, `str` or `append` is the builtin unless the
module itself rebinds it (#1388). Like Python, Lua and ES modules, a name the
module does not bind or import and that is not a builtin is undefined: an
importer's incidental global is never ambient configuration. Pass the value
as a function parameter or through an exported setter (#2180). `load_file`
shares the calling module's global scope, or the host's for host code.

<!-- Embed contract: #1038/#1028; language-level observer semantics unchanged. -->
The C embedding API starts observer recording open. Source evals retain
cross-unit history by default; hosts may explicitly promise isolated observer
use with `eigs_set_eval_observer_isolated`. Missing history then raises
conservatively instead of answering a rest value. See the
[embedding observer contract](../reference/EMBEDDING.md#observer-contract-1038--1028).

### HTTP startup and response attribution

EigenScript's HTTP `shared_*` store is shared by the parent and its spawned
threads, including before serving starts and for joined or detached workers
spawned from code routes. Individual operations are atomic, like operations
on a mutex-protected map; a sequence of calls is not a transaction. A listening
server is not required. Spawn inherits only the store: valid server configuration
calls raise catchable `value` errors in spawned OS threads. `shared_set` and
`shared_incr` raise `value` for over-cap writes or a malformed
`EIGS_HTTP_SHARED_MAX_BYTES`; every `shared_*` call raises while that variable
breaks the numeric HTTP limit rule. Incrementing a non-numeric stored value
raises `type_mismatch`. These refusals preserve the store. See [the shared-store contract](../reference/BUILTINS.md#shared-store-cross-worker-keyvalue-primitive).

`http_fetch of request` takes a request dict and returns the final status,
headers, complete body and final `url`. Like fetch, it follows up to 20
redirects by default, with `"manual"` and `"error"` modes.
Both clients refuse HTTPS to HTTP redirects by default. Only `http_fetch`
can opt in with `"redirect": "follow-insecure"`, which can send bodies and
custom headers in cleartext. A 301 or 302
rewrites POST to GET but preserves PUT, PATCH and DELETE with their bodies.
Statuses 4xx and 5xx are answers. The default timeout covers the entire
chain for 15 seconds. Compression is neither requested nor undone. URL credentials are refused; duplicate
response header values join with `", "`, including Set-Cookie. `http_post`
uses the same exchange with its existing JSON-header input and body-only
result. It raises `value` before sending if non-empty header text is invalid
JSON or a header name or value contains CR or LF. See [outbound HTTP](../reference/BUILTINS.md#outbound-http)
for validation, limits, errors and replay.

`http_request_header of "origin"` returns a list of all matching request-head
field values in order, like Go's `Header.Values` and Node's `headersDistinct`.
It ignores ASCII name case and trims only surrounding spaces and tabs. The
server refuses malformed fields and continuations before routing. `http_request_headers` returns the request head without its body.
`http_request_body`, `http_session_id`, `http_request_headers` and
`http_request_header` raise catchable `value` errors outside the answering
thread, including the main program outside a route and threads spawned by a
route. Called functions, cooperative tasks and route auth source on the
answering thread share its request.
`http_request_body`, `http_fetch` and `http_post` preserve all body bytes, including NUL.
See [the HTTP builtins](../reference/BUILTINS.md#optional-http-extension).

Before routes, auth or static files, the HTTP server answers `400` to missing
HTTP/1.1 `Host` fields (except `CONNECT`), duplicate fields, or invalid host
bytes. It follows Go's host byte set; empty values and HTTP/1.0 without
`Host` remain valid. See the HTTP refusal table in [BUILTINS.md](../reference/BUILTINS.md#optional-http-extension).

A code route can call `http_respond of {"status": 404, "headers": {"Content-Type": "text/html"}, "cookies": ["sid=x; HttpOnly"]}`
to set its own status, headers and cookies; its final value is still the body.
Settings merge within this request, failed calls change nothing, and an
uncaught raise, including an unobserved uncaught error in a cooperative task
or `spawn` worker, drops them before the generic 500. The route waits for every
unjoined worker before responding. An explicit `exit` retains precedence and
does not produce a 500. See [the response rules](../reference/BUILTINS.md#per-worker-code-routes).

With the HTTP extension, `http_early_bind of port` (or `of null`) listens
while initialization continues, answering 503 with `Retry-After: 1`.
`http_early_bind of [port, "/livez"]` explicitly opts one exact GET/HEAD
request target into liveness 200s; `http_serve` then hands every path to the
normal router. Readiness must check the actual routed resource.
`http_response_header of ["X-Eigen-Release", "build-id"]` before serving
attaches that field to every response, including startup and static files.
Header names/values are validated and a rejected registration prevents server
startup. See [HTTP builtin rules](../reference/BUILTINS.md#optional-http-extension) for the full
limits and reserved names (#1128, #1129).
`http_static` adds folders at absolute path-segment prefixes, normalizing
trailing slashes. The longest matching segment prefix selects the folder.
Exact routes take precedence over static files. Static prefixes serve only
`GET` and `HEAD`. File lookup refuses `.` and `..` segments and symlinks at
every depth with the same 404 as a missing file. A known path with an unsupported
method returns 405 with a sorted `Allow` list. Automatic `OPTIONS` returns
204 with the same list, or 404 for an unknown path. Both `http_route` and
`http_route_authed` raise `value` for an unknown or lowercase HTTP method.
Invalid or duplicate prefixes raise `value`, and exceeding the registration
limit raises `limit`. Invalid prefixes include an empty segment (`//`) or
a complete dot segment (`.`, `..`, or their case-insensitive `%2e` spellings),
checked after trailing slashes are dropped. Segments split only at `/`;
other dotted names remain legal, and a refusal registers nothing.
`http_static` raises `value` for any prefix containing a byte outside printable ASCII,
a space, `?`, `#`, a backslash, a double quote, an angle bracket, a caret,
a backtick or a brace. Use the spelling the client sends, such as
`/caf%C3%A9` for `/café`. See [HTTP builtins](../reference/BUILTINS.md#optional-http-extension).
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

`db_connect` follows libpq's URI and keyword/value connection syntax in
`DATABASE_URL`. It defaults the connection timeout only when absent, preserves
explicit values without a fixed-length copy, and returns parser failures as
the `error` status with libpq's message.

Tensor sizes and indices follow N5: an integral float is accepted and a
fraction raises `value`. `gather` keeps the selected list cell's int/float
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
[`buf_deinterleave`](../reference/BUILTINS.md) (#2467).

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

`f64_bits of number` returns signed int64 two's-complement IEEE bits; an
int input converts to float first (Q2). `f64_from_bits of bits` reconstructs
a float and canonicalizes any NaN to `0x7FF8000000000000`, as does every
double crossing the [C embedding API](../reference/EMBEDDING.md). Signed zero and
infinity retain their representations. Bit inspection and reconstruction
do not trap non-finite float representations or change `math_flags`.

`buf_get_bits of [buffer, index]` preserves raw payloads as an int.
`buf_set_bits of [buffer, index, bits]` stores them verbatim and returns
`null` (R24-1). The indices and bits inputs use N5: integral floats in
int64 range convert, while fractions, non-finite inputs and out-of-range
floats raise `value`. Wrong types or missing buffer arguments raise
`type_mismatch`; out-of-range indices raise `index_range`. Ordinary reads preserve IEEE values and canonicalize NaNs (R24-2).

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

### UI state booleans

Like Python, Lua, Go, and Rust, EigenScript's UI library uses boolean values for two-state widget fields rather than numeric `0`/`1` flags. Unlike permissive legacy conventions, public boolean-valued UI constructor and setter arguments reject numbers.

Field and index assignments accept a name or a parenthesized expression
followed by one or more accesses. Both `(f of obj).n is 5` and
`(f of xs)[0] += 1` evaluate the call once and mutate the returned container.
