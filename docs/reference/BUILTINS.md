# EigenScript Builtin Reference

Builtins are organized by module. `eigenscript --api` prints the live index.
The hosted release includes graphics and audio and loads SDL on demand.
Use `make server` for HTTP and TCP, `make server-db` for those plus PostgreSQL,
or `make zlib` for compression. The API index also lists omitted extensions.

**Migration from v0.48.0.** The model extension and its corpus builder
have been removed (#1414). Calls to the former builtins now raise
`undefined_name` unless the program supplies its own definitions.

A builtin with only an `of null` signature takes no argument. Use `null` or
`[]`. Any other value raises `type_mismatch` before the call has any effect.
Builtins with additional signatures accept those forms too. A wrong-typed argument raises
`type_mismatch` in every `EIGS_STRICT` state, except for positions explicitly
documented as accepting any value; the executable census and classifications
are in `tests/type_errors_2509.py`, `tests/type_errors_2509_allowed.tsv` and
`tests/type_errors_2509_other_kind.tsv`.

> **Builtins vs. library.** This file is the **compiled-in** surface —
> functions the binary provides directly. The pure-EigenScript `lib/`
> layer (DataFrames, stats, distributions, matrices, sets, sorting,
> the GUI toolkit, the STEM shelf, ...) lives in
> **[STDLIB.md](STDLIB.md)** — start at its "Finding Things" index if you
> know the task but not the function. In particular **`map`, `filter`,
> and `reduce` are NOT builtins** — they are `lib/list.eigs`
> (`import list` → `list.filter of [xs, fn]`, or
> `load_file of "lib/list.eigs"` for bare names), even though `sort_by`
> IS a builtin (#734). Rule of thumb: **file/process/network,
> tensor math, JSON encode-decode, regex, channels/tasks, and the
> interrogatives are builtins (here); everything you `import` is library
> (there).** To resolve a name mechanically, `eigenscript --api [--json]`
> dumps the full surface — every builtin, extension (by group), and lib
> function with its parameter list — in one call.

> Argument type guards raise `type_mismatch` in every `EIGS_STRICT` state, before mutation, I/O and tape effects. Numeric bool guards scan all list/dictionary depths; declared any-value positions, including a list's stored values and the `write_bytes` append flag, accept bools. Only the IEEE arithmetic/domain trap is opt-in.

```eigenscript
try:
    print of (split of [true, ","])
catch e:
    print of e.kind
```
```output
type_mismatch
```

New since 0.8.1: concurrency (`spawn`, `thread_join`, `channel`, `send`,
`recv`, `try_recv`, `recv_timeout`, `close_channel`, `channel_closed`),
(`nearest_in_range`), hashing (`sha256`, `md5`,
`store_close`, `store_put`, `store_get`, `store_delete`, `store_query`,
`store_count`, `store_update`, `store_collections`, `store_drop` — every one
of which **raises** a catchable `value` error on a handle it cannot resolve:
not a handle, already closed, or stale because its table slot was recycled.
They do **not** answer `null`/`0`/`[]` for a bad handle, which they did before
#1146; see docs/reference/CONCURRENCY.md, "Thread handles"),
audio (`audio_open`, `audio_close`, `audio_pause`, `audio_play`,
`audio_play_loop`, `audio_volume`, `audio_stop`, `audio_queue_size`, `audio_clear`, `audio_sine`,
`audio_saw`, `audio_sweep`,
`audio_square`, `audio_noise`, `audio_mix`, `audio_gain`,
`audio_envelope`, `audio_capture_open`, `audio_capture_read`,
`audio_capture_close`, `audio_stream_open`, `audio_stream_push`,
`audio_stream_queued`, `audio_stream_clear`, `audio_stream_close`), and

N6 prints each float with Python's shortest round-trip spelling: integral
floats retain `.0`, negative zero is `-0.0`, and scientific notation starts
below `1e-4` or at `1e16`. Ints keep their exact decimal digits. `print`,
`write`, `str`, f-strings and JSON share the number writer. The executed
examples are `tests/phase2/rows/N6.float-repr.eigs` and
`tests/phase2/rows/N6.str-fstring.eigs`.


## Writing API entries

Place one JSON object on the line immediately before the registration or
public definition. Use `/* @api {...} */` in C (continue the macro line in
extension tables) or `# @api {...}` in library source. Each field is a
nonempty string. The required fields are `name`, `section` (the region
identifier), `signature` (Markdown call form), `summary` (one line), `args`
(operands), `returns` (result) and `example` (one runnable program with
newlines escaped as JSON). Names must match the following declaration.
Use a function to show a call that needs an external resource or an
application context. The examples run as EigenScript fragments.

Run `python3 tools/api_reference.py` to refresh both references and the builtin
index. The LSP build generates the library index. Edit prose outside the region markers directly.

## Runtime status and control

<!-- api:begin runtime-status-and-control-math_flags -->

| Name | Signature | Description |
|------|-----------|-------------|
| `inflate` | `inflate of bytes` | Input bytes follow N5, then 0..255; output byte values are ints. Decode raw DEFLATE bytes when zlib support is enabled. The documented operation can report `value`. |
| `math_flags` | `math_flags of null` | Return sticky `overflow`, `invalid`, and `underflow` numeric-status booleans. |
| `must_not_yield` | `must_not_yield of fn` | Run a callback while rejecting cooperative suspension. |

**`inflate`** · `bytes` → list

```eigenscript fragment
define example(compressed) as:
    return inflate of compressed
```

**`math_flags`** · `null` → dict

```eigenscript fragment
print of (math_flags of null)
```

**`must_not_yield`** · `fn` → callback result

```eigenscript fragment
print of (must_not_yield of () => 42)
```

<!-- api:end -->

## Core Language

### Type System

<!-- api:begin type-system-print -->

| Name | Signature | Description |
|------|-----------|-------------|
| `assert` | `assert of condition` or `assert of [condition, optional message]` | Read the condition by truthiness, as `if` does. A bare condition and a one-item or two-item argument list are accepted; the message may be any value and is shown as text (N6); an empty list raises `type_mismatch`. Otherwise raise catchable error `"ASSERT FAIL: <msg>"` if the condition is false. |
| `coalesce` | `coalesce of [value, default]` | Return value unless null, else default |
| `eprint` | `eprint of value` | Output value to stderr with newline. The rendering, the newline and the `null` result are `print`'s; the line goes to the already-open stderr stream and is flushed, and no pathname is opened (#1636). A failed write raises `io`, `eprint: stderr write failed: <reason>`. Each call is flushed, as `print` flushes stdout, so with `> log 2>&1` alternating `print`/`eprint` lines keep program order; text from `write` stays buffered until the next `print` or `flush of null`, so flush it before an `eprint` that must follow it. Lines from different threads are ordered only by the program's own synchronization. A line written while another thread is inside `try_parse`, `sandbox_run` or a `--json` parse, which suppress only their own front-end diagnostics, still reaches stderr. Like `print`, it is not recorded on the trace tape: replay runs it again. Not available inside `sandbox_run`. |
| `eval` | `eval of code_string` | Execute EigenScript code, return result. The documented operation can report `undefined_name`. |
| `ewrite` | `ewrite of value` | Render as `write` does and flush the existing stderr stream without adding a newline. Returns `null`, raises `io` on failure and runs live during replay. |
| `exit` | `exit of N` | Terminate the program with a numeric code `N`, or a one-number list. `null`, `[]` and `([])` default to 0. Other types raise catchable `type_mismatch` before any exit request in every `EIGS_STRICT` state. A surplus list raises `type_mismatch` in every `EIGS_STRICT` state. **Uncatchable** — a `try`/`catch` does not intercept it — and unwinds through normal teardown, so it is leak-clean even with live closures. Code after it does not run. The request is scoped to the evaluating thread and cleared at each host eval entry, so under the embedding API a script that calls `exit` does not disable `try`/`catch` for the host's *next* eval (#739). A supplied numeric code follows N5, then the C int range; invalid codes raise catchably before requesting exit. |
| `f64_bits` | `f64_bits of number` | Return IEEE-754 binary64 bits as signed int64 two's complement; `-0.0` gives `-9223372036854775808`. An int input first converts to float (Q2). Accepts infinity and canonical NaN without changing `math_flags`. Non-numbers raise `type_mismatch` in every `EIGS_STRICT` state (N12). |
| `f64_from_bits` | `f64_from_bits of bits` | Reconstruct a float from exact int64 bits (N5 accepts integral floats in int64 range). All NaN payloads canonicalize to `0x7FF8000000000000`; other representations retain their bits. No arithmetic trap or `math_flags` change. Fractions, non-finite inputs and out-of-range floats raise `value`; non-numbers raise `type_mismatch` in every `EIGS_STRICT` state (N12). |
| `identity_key` | `identity_key of object` | Return a replay-stable key assigned on first request in this runtime. |
| `len` | `len of value` | Exact int length of string, list, dict, buffer or text builder |
| `num` | `num of number_or_text` | Numbers retain their kind. Strings must contain complete numeric-literal text (N10), with an optional sign and surrounding ASCII whitespace. Decimal integer text fitting int64 gives an int. A point/exponent or decimal overflow gives a float. Hex values below 2^64 give a two's-complement int64. Hex values of 2^64 or more (before applying the sign), partial/empty text, separators, 0b/0o, hex floats, inf and nan raise `value` in every `EIGS_STRICT` state. Every other kind raises `type_mismatch`. |
| `num_type` | `num_type of value` | Return "int" for an int64, "float" for a binary64, or `null` for any other value. Both numeric kinds still have `type of` "num" (#1758 N7). |
| `print` | `print of value` | Write a line to stdout and flush it. Raises `io` on a write or flush failure. |
| `same_object` | `same_object of [left, right]` | Compare objects by identity and scalars by value. |
| `set_exit_code` | `set_exit_code of N` | Set the status (integer 0..255) used when the process ends gracefully, without ending it. The last call wins. Explicit `exit` and runtime failures retain their own status. Integral floats are accepted; fractions raise `value` (N5). |
| `str` | `str of value` | Convert to string representation |
| `throw` | `throw of message` | Raise catchable error. The documented operation can report `THROWN`. |
| `type` | `type of value` | Return type name: "num", "bool", "str", "list", "dict", "buffer", "text_builder", "weak", "fn", "builtin", "null" (the null value; the type label matches the literal) |
| `weak_get` | `weak_get of handle` | Return the live target or null, collecting cycles if needed. |
| `weak_ref` | `weak_ref of object` | Observe a container or user function without keeping it alive. |

**`assert`** · `condition` → bool

```eigenscript fragment
print of (assert of 1 == 1)
```

**`coalesce`** · `[value, default]` → value

```eigenscript fragment
print of (coalesce of [null, "unknown"])
```

**`eprint`** · `value` → null

```eigenscript fragment
define example() as:
    return eprint of "Invalid input"
```

**`eval`** · `code_string` → program result

```eigenscript fragment
print of (eval of "1 + 2")
```

**`ewrite`** · `value` → null

```eigenscript fragment
define example() as:
    return ewrite of "Invalid input"
```

**`exit`** · `N` → no normal return

```eigenscript fragment
define example() as:
    return exit of 1
```

**`f64_bits`** · `number` → num

```eigenscript fragment
print of (f64_bits of 0.5)
```

**`f64_from_bits`** · `bits` → num

```eigenscript fragment
print of (f64_from_bits of 65)
```

**`identity_key`** · `object` → str

```eigenscript fragment
print of (identity_key of {})
```

**`len`** · `value` → num

```eigenscript fragment
print of (len of "Hello")
```

**`num`** · `number_or_text` → num

```eigenscript fragment
print of (num of "42")
```

**`num_type`** · `value` → str

```eigenscript fragment
print of (num_type of 0.5)
```

**`print`** · `value` → null

```eigenscript fragment
print of (print of 42)
```

**`same_object`** · `[left, right]` → bool

```eigenscript fragment
print of (same_object of [[], []])
```

**`set_exit_code`** · `N` → null

```eigenscript fragment
print of (set_exit_code of 0)
```

**`str`** · `value` → str

```eigenscript fragment
print of (str of 42)
```

**`throw`** · `message` → no normal return

```eigenscript fragment
try:
    throw of "bad input"
catch err:
    print of err
```

**`type`** · `value` → str

```eigenscript fragment
print of (type of "Hello")
```

**`weak_get`** · `handle` → object or null

```eigenscript fragment
print of (weak_get of (weak_ref of {}))
```

**`weak_ref`** · `object` → weak

```eigenscript fragment
print of (weak_ref of {})
```

<!-- api:end -->

**Weak handles.** Each `weak_ref` call creates a fresh handle. With `==`
and `same_object`, a handle equals only itself, even after its target
expires. If `one` and `two` come from separate calls on the same object,
`list_contains of [[one], two]` returns `false`. Comparing handles inside
dicts uses the same rule.

To compare live targets, use `same_object of [weak_get of one, weak_get of two]`.
If both targets are gone, `same_object of [null, null]` also returns `true`.
A successful read keeps its target alive while you hold the result. Keep
the bindings local to a helper so they go out of scope after the check.

```eigenscript
define same_live_target(one, two) as:
    local a is weak_get of one
    local b is weak_get of two
    return a != null and b != null and (same_object of [a, b])

target is {}
one is weak_ref of target
two is weak_ref of target
print of (one == two)
print of (same_live_target of [one, two])
target is null
print of (same_live_target of [one, two])
```

```output
false
true
false
```

Check for `null` explicitly because an empty list or dict is falsy even
while alive. If you already hold the live target, check each handle in a
watch list with `same_object of [weak_get of handle, target]`.

Float arithmetic preserves IEEE NaN and infinity by default, without a
`1e308` clamp. `/` returns float: nonzero divided by zero gives signed
infinity; `0 / 0` and float `% 0` give NaN. Int `// 0` and `% 0` still
raise `value`. Reassignment and `unobserved` use the same arithmetic.
`EIGS_STRICT=1` traps non-finite arithmetic results. Byte and index conversions retain their own checks.

Counts, byte codes and indices (`len`, `ord`, `index_of`, `list_index_of`),
`range` elements, channel/thread handle id and generation fields, `spawn`'s
numeric `done` flag, and task ids (`task_spawn`, `task_self`) are ints.
`task_sched_seed` accepts an exact int64 seed by N5; no double conversion
loses its low bits. `scan_ints` returns exact int64 tokens, skips non-integer
tokens, and raises `value` naming any integer token outside int64.
`abs` preserves its input kind and raises at INT64_MIN. Numeric sorting and
`sort_by` retain exact int64 ordering.

### Lists

<!-- api:begin lists-append -->

| Name | Signature | Description |
|------|-----------|-------------|
| `append` | `append of [list, item]` | Append item to list (mutates list) |
| `concat` | `concat of [a, b]` | Concatenate two lists into new list |
| `copy_into` | `copy_into of [dest, offset, src]` | Infinity and NaN pass through. Copy src elements into dest starting at offset — a list into a list, or a buffer / list of numbers into a buffer. Returns dest. Wrong arity, a non-number offset (the doc used to list `[dest, src, offset]`, the code has always read `[dest, offset, src]`), a bad type, or a non-number element bound for a buffer RAISES (#1069; it silently returned null). Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |
| `dispatch` | `dispatch of [table, key, arg]` | Index list `table` by numeric `key` and call the resulting function with `arg` — a jump table (mirrors the `OP_DISPATCH` fast path). `key` must be a number. An ordinary builtin, not a special form: a user binding of the name wins (#459 — the fast path steps aside for any unit that rebinds `dispatch`, references `eval`, or compiles against an env where it is already rebound), and the parenthesized `dispatch of ([t, k, a])` form is one argument per #355/#405 |
| `fill` | `fill of [count, value]` | Construct a list of repeated values. The count must be an exact int64 under N5, including integral floats. A negative count raises `value`. A count above 10,000,000 raises `limit` before allocation. |
| `get_at` | `get_at of [list, index]` | Get element at index; negative indices count from the end, like `[]`. Also takes a **buffer**: `get_at of [buf, i]`, or `get_at of [shaped_buf, row, col]`. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). Buffer reads preserve IEEE values. |
| `hex` | `hex of n` or `hex of [n, nibbles]` | Exact uppercase hex digits for any non-negative int64. Value and optional nibble count follow N5; fractions raise, integral floats convert. Width clamps to 0..16, never truncating digits. |
| `list_contains` | `list_contains of [list, value]` or `list_contains of [buffer, value]` | `true` if any list element or buffer cell equals `value` under `==`, else `false`. Lists and dictionaries compare by structure. |
| `list_index_of` | `list_index_of of [list, value]` or `list_index_of of [buffer, value]` | First zero-based index matching `value` under `==`, or int -1 when absent. Numeric equality is exact (N2). A shaped buffer uses flat row-major indices. |
| `list_insert_at` | `list_insert_at of [list, index, value]` | Insert value at index, shift tail up (mutates) — dual of `list_remove_at`. `index == len` appends; indices outside [0, length] raise `index_range`. Returns the list. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |
| `list_remove_at` | `list_remove_at of [list, index]` | Remove element at index, shift tail down (mutates). Raises `index_range` outside [0, length). Returns the list. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |
| `list_truncate` | `list_truncate of [list, new_len]` | Shrink list in-place to new_len items. No-op if new_len >= length. Returns the list. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |
| `md5` | `md5 of string` | Return the lowercase hexadecimal MD5 digest of a string. |
| `md5_file` | `md5_file of path` | Return the lowercase hexadecimal MD5 digest of a file; file failures raise `io`. A read error also raises `io`, so a partial digest is never returned. |
| `num_copy` | `num_copy of number` | Create an independent numeric copy, preserving int/float kind and every int64 bit; a non-number raises `type_mismatch`. |
| `range` | `range of n` or `range of [start, end]` | Generate int elements for [0..n), [start..end), or [start..end) by step. Every bound/step follows N5: integral floats convert, fractions raise `value`, then C int bounds and the existing element cap apply. |
| `set_at` | `set_at of [list, index, value]` | Infinity and NaN pass through. Set element at index (mutates list); negative indices count from the end, like `[]`. Also takes a **buffer** in the first position — `set_at of [buf, i, v]`, or `set_at of [shaped_buf, row, col, v]` — where a non-number value is refused (`cannot store str in a buffer`). Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |
| `sha256` | `sha256 of string` | Return the lowercase hexadecimal SHA-256 digest of a string. |
| `sort` | `sort of list` | Stably sort an all-number or all-string list in-place (numeric / lexicographic); equal elements keep their input order on every platform. Mixed or non-scalar elements raise — use `sort_by` for records. Returns the list. |
| `sort_by` | `sort_by of [list, key_fn]` | Return a new list sorted by key_fn, evaluated once per element. Keys must be all numbers or all strings. Equal keys keep their input order on every platform |

**`append`** · `[list, item]` → list

```eigenscript fragment
print of (append of [[1, 2], 1])
```

**`concat`** · `[a, b]` → list

```eigenscript fragment
print of (concat of [[1], [2]])
```

**`copy_into`** · `[dest, offset, src]` → list

```eigenscript fragment
print of (copy_into of [[1, 2], 0, [3, 4]])
```

**`dispatch`** · `[table, key, arg]` → callback result

```eigenscript fragment
print of (dispatch of [[(x) => x + 1], 0, 3])
```

**`fill`** · `[count, value]` → list

```eigenscript fragment
print of (fill of [3, "a"])
```

**`get_at`** · `[list, index]` → element

```eigenscript fragment
print of (get_at of [[1, 2], 1])
```

**`hex`** · `n` → str

```eigenscript fragment
print of (hex of 65)
```

**`list_contains`** · `[list, value]` or `[buffer, value]` → bool

```eigenscript fragment
print of (list_contains of [buf_from_list of [1, 5, -7], 5])
```

**`list_index_of`** · `[list, value]` or `[buffer, value]` → num

```eigenscript fragment
print of (list_index_of of [buf_from_list of [1, 5, -7], 5])
```

**`list_insert_at`** · `[list, index, value]` → list

```eigenscript fragment
print of (list_insert_at of [[1, 3], 1, 2])
```

**`list_remove_at`** · `[list, index]` → list

```eigenscript fragment
print of (list_remove_at of [[1, 2], 1])
```

**`list_truncate`** · `[list, new_len]` → list

```eigenscript fragment
print of (list_truncate of [[1, 2], 1])
```

**`md5`** · `string` → str

```eigenscript fragment
print of (md5 of "Hello")
```

**`md5_file`** · `path` → string

```eigenscript fragment
define example(path) as:
    return md5_file of path
```

**`num_copy`** · `number` → num

```eigenscript fragment
print of (num_copy of 0.5)
```

**`range`** · `n` → list

```eigenscript fragment
print of (range of 4)
```

**`set_at`** · `[list, index, value]` → list

```eigenscript fragment
print of (set_at of [[1, 3], 1, 2])
```

**`sha256`** · `string` → str

```eigenscript fragment
print of (sha256 of "Hello")
```

**`sort`** · `list` → list

```eigenscript fragment
print of (sort of [2, 3, 1])
```

**`sort_by`** · `[list, key_fn]` → list

```eigenscript fragment
print of (sort_by of [[3, 1, 2], (x) => x])
```

<!-- api:end -->

### Strings

Strings preserve all bytes, including NUL. Dictionary keys, paths, environment
names, subprocess arguments, POSIX regex patterns and subjects, and other
C string inputs raise `value` on an embedded NUL.

<!-- api:begin strings-str_lower -->

| Name | Signature | Description |
|------|-----------|-------------|
| `char_at` | `char_at of [s, index]` | Single character at index as string ("" if out of range); negative indices count from the end, like `[]`. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |
| `chr` | `chr of byte`, `chr of [codepoint, "utf8"]` | The byte form writes one raw byte in 0–255. The UTF-8 form encodes one Unicode scalar. Fractions, out-of-range inputs, and UTF-8 surrogates raise `value`. |
| `contains` | `contains of [haystack, needle]` | `true` if haystack contains needle, else `false`. |
| `ends_with` | `ends_with of [s, suffix]` | `true` if s ends with suffix, else `false`. |
| `index_of` | `index_of of [haystack, needle, start=0]` | First absolute byte index at or after start, or -1. Negative starts clamp to zero. An empty needle matches through the end. Integral floats are accepted. |
| `join` | `join of [list, sep]` | Concatenate list elements with separator (C-backed, O(n)). |
| `ord` | `ord of s` | First byte of `s` as an int (0–255); an empty string answers int `-1`. |
| `scan_int_tokens` | `scan_int_tokens of string` or `scan_int_tokens of [string, string comment_marker]` | Token rows `[text, line, col, start, end, is_int, value]`; all numeric fields are ints. Integer text beyond int64 raises `value` naming the token (C3). |
| `scan_ints` | `scan_ints of string` or `scan_ints of [string, string comment_marker]` | Whitespace-delimited signed integer tokens of `s` as exact int64 values; tokens that are not integers are skipped, and so is a line whose first non-whitespace character is the first byte of a non-empty `comment_marker`. An integer token outside int64 raises `value` naming it. |
| `secure_equals` | `secure_equals of [a, b]` | Constant-time string equality (`true`/`false`). Compares every byte regardless of where a mismatch occurs, so comparison time doesn't leak how much of a secret matched. Non-string arguments raise `type_mismatch` (`secure_equals: expected two strings`) in every `EIGS_STRICT` state. |
| `split` | `split of [s, delim]` or `split of s` | Split string by delimiter into list; `split of s` splits on a single space. A non-string subject or delimiter raises `type_mismatch`. |
| `starts_with` | `starts_with of [s, prefix]` | `true` if s starts with prefix, else `false`. |
| `str_lower` | `str_lower of s` | Convert ASCII A–Z to lowercase. Other bytes pass through. Unicode case mapping belongs in a package. |
| `str_replace` | `str_replace of [s, old, new]` | Replace all occurrences of old with new. |
| `str_upper` | `str_upper of s` | Convert ASCII a–z to uppercase. Other bytes pass through. Unicode case mapping belongs in a package. |
| `text_builder_append` | `text_builder_append of [builder, value]` | Append one value as text |
| `text_builder_append_line` | `text_builder_append_line of [builder, value]` | Append one value and a newline |
| `text_builder_new` | `text_builder_new of null` | Create a native growable text builder |
| `text_builder_to_string` | `text_builder_to_string of builder` | Render buffered text. |
| `trim` | `trim of s` | Strip leading/trailing ASCII whitespace: space, tab, newline, carriage return, vertical tab and form feed. Interior whitespace and other bytes are preserved. |

**`char_at`** · `[s, index]` → str

```eigenscript fragment
print of (char_at of ["Hello", 1])
```

**`chr`** · `byte` → str

```eigenscript fragment
print of (chr of 65)
```

**`contains`** · `[haystack, needle]` → bool

```eigenscript fragment
print of (contains of ["abc", "ab"])
```

**`ends_with`** · `[s, suffix]` → bool

```eigenscript fragment
print of (ends_with of ["abc", "ab"])
```

**`index_of`** · `[haystack, needle, start=0]` → num

```eigenscript fragment
print of (index_of of ["abc", "ab"])
```

**`join`** · `[list, sep]` → str

```eigenscript fragment
print of (join of [["a", "b"], ","])
```

**`ord`** · `s` → num

```eigenscript fragment
print of (ord of "Hello")
```

**`scan_int_tokens`** · `string` → list

```eigenscript fragment
print of (scan_int_tokens of "10 20")
```

**`scan_ints`** · `string` → list

```eigenscript fragment
print of (scan_ints of "10 20")
```

**`secure_equals`** · `[a, b]` → bool

```eigenscript fragment
print of (secure_equals of ["a", "b"])
```

**`split`** · `[s, delim]` → list

```eigenscript fragment
print of (split of ["a,b", ","])
```

**`starts_with`** · `[s, prefix]` → bool

```eigenscript fragment
print of (starts_with of ["abc", "ab"])
```

**`str_lower`** · `s` → str

```eigenscript fragment
print of (str_lower of "Hello")
```

**`str_replace`** · `[s, old, new]` → str

```eigenscript fragment
print of (str_replace of ["abc", "a", "x"])
```

**`str_upper`** · `s` → str

```eigenscript fragment
print of (str_upper of "Hello")
```

**`text_builder_append`** · `[builder, value]` → text_builder

```eigenscript fragment
print of (text_builder_append of [text_builder_new of null, "hello"])
```

**`text_builder_append_line`** · `[builder, value]` → text_builder

```eigenscript fragment
print of (text_builder_append_line of [text_builder_new of null, "hello"])
```

**`text_builder_new`** · `null` → text_builder

```eigenscript fragment
print of (text_builder_new of null)
```

**`text_builder_to_string`** · `builder` → str

```eigenscript fragment
print of (text_builder_to_string of text_builder_new of null)
```

**`trim`** · `s` → str

```eigenscript fragment
print of (trim of "Hello")
```

<!-- api:end -->

### Regex

POSIX ERE (extended regular expressions). No lookahead, named groups, or
lazy quantifiers.

<!-- api:begin regex-regex_match -->

| Name | Signature | Description |
|------|-----------|-------------|
| `regex_find` | `regex_find of [s, pattern]` | All matches as `[match1, match2, ...]` |
| `regex_match` | `regex_match of [s, pattern]` | `[full_match, group1, ...]` or `[]` |

**`regex_find`** · `[s, pattern]` → list

```eigenscript fragment
print of (regex_find of ["abc", "a"])
```

**`regex_match`** · `[s, pattern]` → list

```eigenscript fragment
print of (regex_match of ["abc", "a"])
```

<!-- api:end -->

On a successful match, group *n* is always at index *n*, for every group in
the pattern (there is no cap on group count). A capture group that did not
participate in the match — e.g. an unmatched optional `(x)?` — is emitted as
`null`, not as `""`, so a non-participating group is distinguishable from one
that matched the empty string. Example: `regex_match of ["ab", "(x)?(a)(b)"]`
→ `["ab", null, "a", "b"]` (mirrors Python's `(None, 'a', 'b')`). A complete
non-match still returns `[]`.
<!-- api:begin regex-regex_replace -->

| Name | Signature | Description |
|------|-----------|-------------|
| `regex_replace` | `regex_replace of [s, pattern, replacement]` | Replace all matches |

**`regex_replace`** · `[s, pattern, replacement]` → str

```eigenscript fragment
print of (regex_replace of ["abc", "a", "x"])
```

<!-- api:end -->

### Bitwise

Native operators `&`, `|`, `^`, `~`, `<<`, `>>` are preferred. The
`bit_*` functions provide the same operations in call form. Bit counts
accept exact int64 operands, including integral floats. A fractional or
out-of-range number raises `value`, and a non-number raises `type_mismatch`.

<!-- api:begin bitwise-bit_and -->

| Name | Signature | Description |
|------|-----------|-------------|
| `bit_and` | `bit_and of [a, b]` | Bitwise AND (prefer `a & b`) |
| `bit_not` | `bit_not of x` | Bitwise NOT (prefer `~x`) |
| `bit_or` | `bit_or of [a, b]` | Bitwise OR (prefer `a \| b`) |
| `bit_shl` | `bit_shl of [a, b]` | Left shift (prefer `a << b`) |
| `bit_shr` | `bit_shr of [a, b]` | Unsigned right shift (prefer `a >> b`) |
| `bit_xor` | `bit_xor of [a, b]` | Bitwise XOR (prefer `a ^ b`) |
| `clz` | `clz of x` | Number of leading zero bits. The count for zero is 64. |
| `ctz` | `ctz of x` | Number of trailing zero bits. The count for zero is 64. |
| `popcount` | `popcount of x` | Number of set bits in the 64-bit two's-complement representation. The count for −1 is 64. |
| `sign_extend` | `sign_extend of [val, bits]` | Mask `val` to its low `bits` bits, then sign-extend to an exact int64 result. Widths 1..64 are interpreted; widths outside that range return `val` unchanged. Value and width follow N5: integral floats convert, fractions and floats outside int64 raise `value`, and bools, strings, and other non-numbers raise `type_mismatch`. |

**`bit_and`** · `[a, b]` → num

```eigenscript fragment
print of (bit_and of [2, 3])
```

**`bit_not`** · `x` → num

```eigenscript fragment
print of (bit_not of 65)
```

**`bit_or`** · `[a, b]` → num

```eigenscript fragment
print of (bit_or of [2, 3])
```

**`bit_shl`** · `[a, b]` → num

```eigenscript fragment
print of (bit_shl of [2, 3])
```

**`bit_shr`** · `[a, b]` → num

```eigenscript fragment
print of (bit_shr of [2, 3])
```

**`bit_xor`** · `[a, b]` → num

```eigenscript fragment
print of (bit_xor of [2, 3])
```

**`clz`** · `x` → num

```eigenscript fragment
print of (clz of 65)
```

**`ctz`** · `x` → num

```eigenscript fragment
print of (ctz of 65)
```

**`popcount`** · `x` → num

```eigenscript fragment
print of (popcount of 65)
```

**`sign_extend`** · `[val, bits]` → num

```eigenscript fragment
print of (sign_extend of [2, 3])
```

<!-- api:end -->

### Width arithmetic (N9)

Binary width operations take exactly `[a, b]`. Integral floats convert by N5;
fractions, floats outside int64 and operands outside the named type raise
`value`. Wrong shapes and non-number operands raise `type_mismatch` in every
`EIGS_STRICT` state. There is no operand masking. `i64` and `u64` accept every int64;
a `u64` uses its int64 bit pattern (`-1` is unsigned max). Wrapping reduces
modulo the width; checked overflow raises `value` naming the builtin;
saturating clamps to the type range. Width results are ints. Unsigned division
and remainder by zero raise `value` with `division by zero`.

`u64_to_string` and `fround` are unary and accept the usual one-element list
form. `fround` converts an int to double first, then through float32 and back
to double. Float32 overflow produces signed infinity and sets
`math_flags.overflow`; `EIGS_STRICT=1` traps it. Rust std is the numeric oracle.

<!-- api:begin width-arithmetic-n9-i8_wrapping_add -->

| Name | Signature | Description |
|------|-----------|-------------|
| `fround` | `fround of x` | N9: int converts to f64 first; f64 to f32 to f64, returning a float (see [Scalar Math](#scalar-math) for non-finite arguments and result traps). |
| `i16_checked_add` | `i16_checked_add of [a, b]` | N9: i16 checked add; N5 then type range without masking; exact int result (Rust std). |
| `i16_checked_mul` | `i16_checked_mul of [a, b]` | N9: i16 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `i16_checked_sub` | `i16_checked_sub of [a, b]` | N9: i16 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `i16_saturating_add` | `i16_saturating_add of [a, b]` | N9: i16 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `i16_saturating_mul` | `i16_saturating_mul of [a, b]` | N9: i16 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `i16_saturating_sub` | `i16_saturating_sub of [a, b]` | N9: i16 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `i16_wrapping_add` | `i16_wrapping_add of [a, b]` | N9: i16 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `i16_wrapping_mul` | `i16_wrapping_mul of [a, b]` | N9: i16 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `i16_wrapping_sub` | `i16_wrapping_sub of [a, b]` | N9: i16 wrapping sub; N5 then type range without masking; exact int result (Rust std). |
| `i32_checked_add` | `i32_checked_add of [a, b]` | N9: i32 checked add; N5 then type range without masking; exact int result (Rust std). |
| `i32_checked_mul` | `i32_checked_mul of [a, b]` | N9: i32 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `i32_checked_sub` | `i32_checked_sub of [a, b]` | N9: i32 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `i32_saturating_add` | `i32_saturating_add of [a, b]` | N9: i32 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `i32_saturating_mul` | `i32_saturating_mul of [a, b]` | N9: i32 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `i32_saturating_sub` | `i32_saturating_sub of [a, b]` | N9: i32 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `i32_wrapping_add` | `i32_wrapping_add of [a, b]` | N9: i32 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `i32_wrapping_mul` | `i32_wrapping_mul of [a, b]` | N9: i32 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `i32_wrapping_sub` | `i32_wrapping_sub of [a, b]` | N9: i32 wrapping sub; N5 then type range without masking; exact int result (Rust std). |
| `i64_checked_add` | `i64_checked_add of [a, b]` | N9: i64 checked add; N5 then type range without masking; exact int result (Rust std). |
| `i64_checked_mul` | `i64_checked_mul of [a, b]` | N9: i64 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `i64_checked_sub` | `i64_checked_sub of [a, b]` | N9: i64 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `i64_saturating_add` | `i64_saturating_add of [a, b]` | N9: i64 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `i64_saturating_mul` | `i64_saturating_mul of [a, b]` | N9: i64 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `i64_saturating_sub` | `i64_saturating_sub of [a, b]` | N9: i64 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `i64_wrapping_add` | `i64_wrapping_add of [a, b]` | N9: i64 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `i64_wrapping_mul` | `i64_wrapping_mul of [a, b]` | N9: i64 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `i64_wrapping_sub` | `i64_wrapping_sub of [a, b]` | N9: i64 wrapping sub; N5 then type range without masking; exact int result (Rust std). |
| `i8_checked_add` | `i8_checked_add of [a, b]` | N9: i8 checked add; N5 then type range without masking; exact int result (Rust std). |
| `i8_checked_mul` | `i8_checked_mul of [a, b]` | N9: i8 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `i8_checked_sub` | `i8_checked_sub of [a, b]` | N9: i8 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `i8_saturating_add` | `i8_saturating_add of [a, b]` | N9: i8 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `i8_saturating_mul` | `i8_saturating_mul of [a, b]` | N9: i8 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `i8_saturating_sub` | `i8_saturating_sub of [a, b]` | N9: i8 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `i8_wrapping_add` | `i8_wrapping_add of [a, b]` | N9: i8 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `i8_wrapping_mul` | `i8_wrapping_mul of [a, b]` | N9: i8 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `i8_wrapping_sub` | `i8_wrapping_sub of [a, b]` | N9: i8 wrapping sub; N5 then type range without masking; exact int result (Rust std). |
| `u16_checked_add` | `u16_checked_add of [a, b]` | N9: u16 checked add; N5 then type range without masking; exact int result (Rust std). |
| `u16_checked_mul` | `u16_checked_mul of [a, b]` | N9: u16 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `u16_checked_sub` | `u16_checked_sub of [a, b]` | N9: u16 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `u16_saturating_add` | `u16_saturating_add of [a, b]` | N9: u16 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `u16_saturating_mul` | `u16_saturating_mul of [a, b]` | N9: u16 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `u16_saturating_sub` | `u16_saturating_sub of [a, b]` | N9: u16 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `u16_wrapping_add` | `u16_wrapping_add of [a, b]` | N9: u16 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `u16_wrapping_mul` | `u16_wrapping_mul of [a, b]` | N9: u16 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `u16_wrapping_sub` | `u16_wrapping_sub of [a, b]` | N9: u16 wrapping sub; N5 then type range without masking; exact int result (Rust std). |
| `u32_checked_add` | `u32_checked_add of [a, b]` | N9: u32 checked add; N5 then type range without masking; exact int result (Rust std). |
| `u32_checked_mul` | `u32_checked_mul of [a, b]` | N9: u32 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `u32_checked_sub` | `u32_checked_sub of [a, b]` | N9: u32 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `u32_saturating_add` | `u32_saturating_add of [a, b]` | N9: u32 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `u32_saturating_mul` | `u32_saturating_mul of [a, b]` | N9: u32 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `u32_saturating_sub` | `u32_saturating_sub of [a, b]` | N9: u32 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `u32_wrapping_add` | `u32_wrapping_add of [a, b]` | N9: u32 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `u32_wrapping_mul` | `u32_wrapping_mul of [a, b]` | N9: u32 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `u32_wrapping_sub` | `u32_wrapping_sub of [a, b]` | N9: u32 wrapping sub; N5 then type range without masking; exact int result (Rust std). |
| `u64_checked_add` | `u64_checked_add of [a, b]` | N9: u64 checked add; N5 then type range without masking; exact int result (Rust std). |
| `u64_checked_mul` | `u64_checked_mul of [a, b]` | N9: u64 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `u64_checked_sub` | `u64_checked_sub of [a, b]` | N9: u64 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `u64_compare` | `u64_compare of [a, b]` | N9: N5 int64 bit patterns; unsigned order gives int -1, 0 or 1 (Rust std). |
| `u64_div` | `u64_div of [a, b]` | N9: N5 int64 bit patterns; unsigned quotient as int64 bits; zero raises value (Rust std). |
| `u64_rem` | `u64_rem of [a, b]` | N9: N5 int64 bit patterns; unsigned remainder as int64 bits; zero raises value (Rust std). |
| `u64_saturating_add` | `u64_saturating_add of [a, b]` | N9: u64 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `u64_saturating_mul` | `u64_saturating_mul of [a, b]` | N9: u64 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `u64_saturating_sub` | `u64_saturating_sub of [a, b]` | N9: u64 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `u64_to_string` | `u64_to_string of x` | N9: N5 int64 bit pattern to unsigned decimal string (Rust std). |
| `u64_wrapping_add` | `u64_wrapping_add of [a, b]` | N9: u64 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `u64_wrapping_mul` | `u64_wrapping_mul of [a, b]` | N9: u64 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `u64_wrapping_sub` | `u64_wrapping_sub of [a, b]` | N9: u64 wrapping sub; N5 then type range without masking; exact int result (Rust std). |
| `u8_checked_add` | `u8_checked_add of [a, b]` | N9: u8 checked add; N5 then type range without masking; exact int result (Rust std). |
| `u8_checked_mul` | `u8_checked_mul of [a, b]` | N9: u8 checked mul; N5 then type range without masking; exact int result (Rust std). |
| `u8_checked_sub` | `u8_checked_sub of [a, b]` | N9: u8 checked sub; N5 then type range without masking; exact int result (Rust std). |
| `u8_saturating_add` | `u8_saturating_add of [a, b]` | N9: u8 saturating add; N5 then type range without masking; exact int result (Rust std). |
| `u8_saturating_mul` | `u8_saturating_mul of [a, b]` | N9: u8 saturating mul; N5 then type range without masking; exact int result (Rust std). |
| `u8_saturating_sub` | `u8_saturating_sub of [a, b]` | N9: u8 saturating sub; N5 then type range without masking; exact int result (Rust std). |
| `u8_wrapping_add` | `u8_wrapping_add of [a, b]` | N9: u8 wrapping add; N5 then type range without masking; exact int result (Rust std). |
| `u8_wrapping_mul` | `u8_wrapping_mul of [a, b]` | N9: u8 wrapping mul; N5 then type range without masking; exact int result (Rust std). |
| `u8_wrapping_sub` | `u8_wrapping_sub of [a, b]` | N9: u8 wrapping sub; N5 then type range without masking; exact int result (Rust std). |

**`fround`** · `x` → num

```eigenscript fragment
print of (fround of 0.5)
```

**`i16_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (i16_checked_add of [4, 2])
```

**`i16_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i16_checked_mul of [4, 2])
```

**`i16_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i16_checked_sub of [4, 2])
```

**`i16_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (i16_saturating_add of [4, 2])
```

**`i16_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i16_saturating_mul of [4, 2])
```

**`i16_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i16_saturating_sub of [4, 2])
```

**`i16_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (i16_wrapping_add of [4, 2])
```

**`i16_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i16_wrapping_mul of [4, 2])
```

**`i16_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i16_wrapping_sub of [4, 2])
```

**`i32_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (i32_checked_add of [4, 2])
```

**`i32_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i32_checked_mul of [4, 2])
```

**`i32_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i32_checked_sub of [4, 2])
```

**`i32_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (i32_saturating_add of [4, 2])
```

**`i32_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i32_saturating_mul of [4, 2])
```

**`i32_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i32_saturating_sub of [4, 2])
```

**`i32_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (i32_wrapping_add of [4, 2])
```

**`i32_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i32_wrapping_mul of [4, 2])
```

**`i32_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i32_wrapping_sub of [4, 2])
```

**`i64_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (i64_checked_add of [4, 2])
```

**`i64_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i64_checked_mul of [4, 2])
```

**`i64_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i64_checked_sub of [4, 2])
```

**`i64_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (i64_saturating_add of [4, 2])
```

**`i64_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i64_saturating_mul of [4, 2])
```

**`i64_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i64_saturating_sub of [4, 2])
```

**`i64_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (i64_wrapping_add of [4, 2])
```

**`i64_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i64_wrapping_mul of [4, 2])
```

**`i64_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i64_wrapping_sub of [4, 2])
```

**`i8_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (i8_checked_add of [4, 2])
```

**`i8_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i8_checked_mul of [4, 2])
```

**`i8_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i8_checked_sub of [4, 2])
```

**`i8_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (i8_saturating_add of [4, 2])
```

**`i8_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i8_saturating_mul of [4, 2])
```

**`i8_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i8_saturating_sub of [4, 2])
```

**`i8_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (i8_wrapping_add of [4, 2])
```

**`i8_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (i8_wrapping_mul of [4, 2])
```

**`i8_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (i8_wrapping_sub of [4, 2])
```

**`u16_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (u16_checked_add of [4, 2])
```

**`u16_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u16_checked_mul of [4, 2])
```

**`u16_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u16_checked_sub of [4, 2])
```

**`u16_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (u16_saturating_add of [4, 2])
```

**`u16_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u16_saturating_mul of [4, 2])
```

**`u16_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u16_saturating_sub of [4, 2])
```

**`u16_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (u16_wrapping_add of [4, 2])
```

**`u16_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u16_wrapping_mul of [4, 2])
```

**`u16_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u16_wrapping_sub of [4, 2])
```

**`u32_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (u32_checked_add of [4, 2])
```

**`u32_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u32_checked_mul of [4, 2])
```

**`u32_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u32_checked_sub of [4, 2])
```

**`u32_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (u32_saturating_add of [4, 2])
```

**`u32_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u32_saturating_mul of [4, 2])
```

**`u32_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u32_saturating_sub of [4, 2])
```

**`u32_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (u32_wrapping_add of [4, 2])
```

**`u32_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u32_wrapping_mul of [4, 2])
```

**`u32_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u32_wrapping_sub of [4, 2])
```

**`u64_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (u64_checked_add of [4, 2])
```

**`u64_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u64_checked_mul of [4, 2])
```

**`u64_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u64_checked_sub of [4, 2])
```

**`u64_compare`** · `[a, b]` → num

```eigenscript fragment
print of (u64_compare of [5, 2])
```

**`u64_div`** · `[a, b]` → num

```eigenscript fragment
print of (u64_div of [5, 2])
```

**`u64_rem`** · `[a, b]` → num

```eigenscript fragment
print of (u64_rem of [5, 2])
```

**`u64_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (u64_saturating_add of [4, 2])
```

**`u64_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u64_saturating_mul of [4, 2])
```

**`u64_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u64_saturating_sub of [4, 2])
```

**`u64_to_string`** · `x` → str

```eigenscript fragment
print of (u64_to_string of 42)
```

**`u64_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (u64_wrapping_add of [4, 2])
```

**`u64_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u64_wrapping_mul of [4, 2])
```

**`u64_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u64_wrapping_sub of [4, 2])
```

**`u8_checked_add`** · `[a, b]` → num

```eigenscript fragment
print of (u8_checked_add of [4, 2])
```

**`u8_checked_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u8_checked_mul of [4, 2])
```

**`u8_checked_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u8_checked_sub of [4, 2])
```

**`u8_saturating_add`** · `[a, b]` → num

```eigenscript fragment
print of (u8_saturating_add of [4, 2])
```

**`u8_saturating_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u8_saturating_mul of [4, 2])
```

**`u8_saturating_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u8_saturating_sub of [4, 2])
```

**`u8_wrapping_add`** · `[a, b]` → num

```eigenscript fragment
print of (u8_wrapping_add of [4, 2])
```

**`u8_wrapping_mul`** · `[a, b]` → num

```eigenscript fragment
print of (u8_wrapping_mul of [4, 2])
```

**`u8_wrapping_sub`** · `[a, b]` → num

```eigenscript fragment
print of (u8_wrapping_sub of [4, 2])
```

<!-- api:end -->

### Buffers

Compact typed arrays of doubles with O(1) indexed access. Iterable with
`for x in buf:` and list comprehensions.

<!-- api:begin buffers-byte_buffer -->

| Name | Signature | Description |
|------|-----------|-------------|
| `buf_copy` | `buf_copy of [src, src_off, dst, dst_off, count]` | Offsets/counts follow N5; fractions raise `value`. Bulk copy between buffers (`memmove`, overlap-safe). Out-of-range windows / negative count raise (`index_range`/`value`); count 0 is a no-op |
| `buf_deinterleave` | `buf_deinterleave of [src, channel, nch, count?]` | Channel/count arguments follow N5. Every `nch`-th sample starting at index `channel` into a NEW buffer (interleaved channel split). `count` is optional by omission and then defaults to the full available tail; a `count` that is given must be a number, so an explicit `null` raises `type_mismatch` like a string or list (#2467). Bad `channel`/`nch` raise `value`, count overrun raises `index_range` (#602) |
| `buf_dot` | `buf_dot of [a, b, a_off, b_off, count]` | IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. Windowed dot product: sum of `a[a_off+i] * b[b_off+i]` (YIN autocorrelation). Like `dot`, summation order/association is **unspecified** (backends may reassociate). Bad windows raise |
| `buf_fill` | `buf_fill of [b, off, count, value]` | Infinity and NaN pass through. Offsets/counts follow N5; fractions raise `value`. Bulk store over a window: `b[off+i] = value`. Bad windows raise |
| `buf_from_list` | `buf_from_list of list` | Infinity and NaN pass through. Integer cells convert to float storage (Q2). Convert numeric list to buffer. A non-list argument (a number, string, `null`, dict or bool) raises `type_mismatch` in every `EIGS_STRICT` state, as does a non-number element; `buf_from_list of [1]` passes the number 1, so write `buf_from_list of ([1])` for a one-element list (#2467) |
| `buf_from_pcm16le` | `buf_from_pcm16le of [bytes, byte_off, count]` | Input bytes follow N5, then 0..255. Offsets/counts follow N5. Decode `count` little-endian signed 16-bit PCM samples starting at `byte_off` into a NEW float buffer: `v = b0 + 256*b1`, two's-complement fold at 32768, `v / 32767` — bit-identical to the interpreted per-sample loop it replaces (#602, the WAV-import kernel). Bad windows raise |
| `buf_get` | `buf_get of [buf, index]` | Infinity and NaN pass through. The index follows N5; the returned element is float. Out-of-range raises `index_range` (#502 — folding to 0 was indistinguishable from a real stored 0), matching the `buf[i]` operator. |
| `buf_get_bits` | `buf_get_bits of [buf, index]` | Return a cell's raw IEEE bits as signed int64, preserving every NaN payload. Index validation mirrors `buf_get`: N5, then `index_range` for negative/out-of-range indices. Wrong types or missing arguments raise `type_mismatch` in every `EIGS_STRICT` state (N12, R24-1). |
| `buf_len` | `buf_len of buf` | Returns an integer count. Return buffer element count. |
| `buf_mix` | `buf_mix of [dst, src, dst_off, src_off, count, gain]` | IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. In-place mix: `dst[dst_off+i] += src[src_off+i] * gain` over the window — the audio mix-down kernel (#597). VM-identical arithmetic (byte-equal to the interpreted loop); same-buffer overlap runs forward in index order. Bad windows raise |
| `buf_peak` | `buf_peak of [b, off, count]` | IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. Max absolute value over a window (normalize/meter scans); 0 for an empty window. Bad windows raise |
| `buf_resample_linear` | `buf_resample_linear of [src, dst_len]` | Destination length follows N5. Endpoint-inclusive **linear** resample into a NEW buffer: `pos = i*(n-1)/(dst_len-1)`, lerp between the floor/ceil neighbors — bit-identical to DeslanStudio's interpreted `ab_resample_linear` (#603). The kernel is linear interpolation, **not** Fourier/sinc resampling (the consumer-documented divergence from `scipy.signal.resample`; no anti-aliasing). `dst_len` 0 → empty buffer; empty `src` with `dst_len > 0` raises `value` |
| `buf_scale_range` | `buf_scale_range of [b, off, count, gain]` | IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. In-place multiply over a window: `b[off+i] *= gain` (fades, normalize). Bad windows raise |
| `buf_set` | `buf_set of [buf, index, value]` | Infinity and NaN pass through. The index follows N5; stored values convert to float (Q2). Write element and return `null`. |
| `buf_set_bits` | `buf_set_bits of [buf, index, bits]` | Store exact int64 bits verbatim and return `null`. Index and bits follow N5 (integral floats in int64 range accepted; fractions, non-finite inputs and out-of-range floats raise `value`). Index validation mirrors `buf_set`; negative/out-of-range indices raise `index_range`. Wrong types or missing arguments raise `type_mismatch` in every `EIGS_STRICT` state (N12, R24-1). |
| `buf_to_pcm16le` | `buf_to_pcm16le of [floats, off, count]` | Offsets/counts follow N5. Encode `count` samples into a NEW byte buffer (2 bytes/sample, LE): clamp to [-1, 1], `round(x*32767)`, two's complement via +65536 — bit-identical to the interpreted write loop (#602). Bad windows raise |
| `buffer` | `buffer of count` | Create a zero-filled buffer of the given size, or use `buffer of [rows, cols]` for a shaped buffer. The count and dimensions must be exact int64 values under N5. A negative count or dimension raises `value`. A requested total above 10,000,000 elements raises `limit` before allocation. For a zero-element shape, a dimension above the C `int` maximum raises `value` because the buffer stores each dimension as a C `int`. |
| `byte_buffer` | `byte_buffer of count` | Allocate zeroed, mutable bytes. A string or list argument copies raw bytes or checked byte values. Index reads yield ints. Stores accept exact integers in 0..255, including whole floats. Invalid numbers raise `value` and other types raise `type_mismatch`. |
| `dir_sync` | `dir_sync of path` | Flush directory-entry changes with `fsync(2)`. A missing path or non-directory raises `io`. Trace-recorded; replay returns the recorded result without opening or syncing the path. |
| `dot` | `dot of [a, b]` | IEEE arithmetic applies to cells, including NaN propagation. Dot product of float buffers, returning a float; summation association is unspecified. IEEE values are accepted. |
| `file_sync` | `file_sync of path` | Flush a regular file's data and metadata with `fsync(2)`. A missing path or non-file raises `io`. Trace-recorded; replay returns the recorded result without opening or syncing the path. |
| `read_bytes_buf` | `read_bytes_buf of path` / `read_bytes_buf of [path, max_bytes]` | Read binary file as a buffer. The default cap is 10 MiB; `max_bytes` raises it up to the shared 512 MiB hard ceiling. An over-cap `io` error names the size, active cap, and `[path, max_bytes]` escape. (A buffer stores one double per byte, so the ceiling bounds worst-case amplification.) Missing, unreadable, and directory paths raise `io` with the path and OS reason; an empty file returns an empty buffer. The cap follows N5: integral floats convert; fractions raise `value`. Byte data remains float buffer storage (Q2). A failed read raises `io` and discards any bytes read before the error. |
| `remove_file` | `remove_file of path` | Delete a file. Returns `true`; I/O failure raises `io` with the path and OS reason. Trace-recorded result. |
| `rename` | `rename of [old, new]` | Rename/replace a file. Atomic on POSIX (`rename(2)`) — a crash leaves either the old or the new file whole, never a mix; basis for crash-safe swaps. Returns `true`; I/O failure raises `io` with both paths and the OS reason. Trace-recorded result. |
| `write_bytes` | `write_bytes of [path, <list\|buffer\|byte_buffer> {, append}]` | Write raw bytes to a file. Binary-clean (NUL written verbatim, as in `write_text`). `append` (default 0): 0 truncates, nonzero appends. Returns bytes written; I/O failure raises `io` with the path and OS reason. Trace-recorded result. Every byte follows N5 then 0..255; fractions and out-of-range bytes raise `value` before I/O or replay. The written count is an int. |

**`buf_copy`** · `[src, src_off, dst, dst_off, count]` → null

```eigenscript fragment
print of (buf_copy of [buffer of 2, 0, buffer of 2, 0, 2])
```

**`buf_deinterleave`** · `[src, channel, nch, count?]` → buffer

```eigenscript fragment
print of (buf_deinterleave of [buffer of 4, 0, 2])
```

**`buf_dot`** · `[a, b, a_off, b_off, count]` → num

```eigenscript fragment
print of (buf_dot of [buffer of 2, buffer of 2, 0, 0, 2])
```

**`buf_fill`** · `[b, off, count, value]` → null

```eigenscript fragment
print of (buf_fill of [buffer of 2, 0, 2, 1])
```

**`buf_from_list`** · `list` → buffer

```eigenscript fragment
print of (buf_from_list of [1, 2])
```

**`buf_from_pcm16le`** · `[bytes, byte_off, count]` → buffer

```eigenscript fragment
print of (buf_from_pcm16le of [buffer of 4, 0, 2])
```

**`buf_get`** · `[buf, index]` → num

```eigenscript fragment
print of (buf_get of [buffer of 2, 0])
```

**`buf_get_bits`** · `[buf, index]` → num

```eigenscript fragment
print of (buf_get_bits of [buffer of 2, 0])
```

**`buf_len`** · `buf` → num

```eigenscript fragment
print of (buf_len of buffer of 2)
```

**`buf_mix`** · `[dst, src, dst_off, src_off, count, gain]` → null

```eigenscript fragment
print of (buf_mix of [buffer of 2, buffer of 2, 0, 0, 2, 1])
```

**`buf_peak`** · `[b, off, count]` → num

```eigenscript fragment
print of (buf_peak of [buffer of 2, 0, 2])
```

**`buf_resample_linear`** · `[src, dst_len]` → buffer

```eigenscript fragment
print of (buf_resample_linear of [buffer of 2, 4])
```

**`buf_scale_range`** · `[b, off, count, gain]` → null

```eigenscript fragment
print of (buf_scale_range of [buffer of 2, 0, 2, 1])
```

**`buf_set`** · `[buf, index, value]` → null

```eigenscript fragment
print of (buf_set of [buffer of 2, 0, 1])
```

**`buf_set_bits`** · `[buf, index, bits]` → null

```eigenscript fragment
print of (buf_set_bits of [buffer of 2, 0, 1])
```

**`buf_to_pcm16le`** · `[floats, off, count]` → buffer

```eigenscript fragment
print of (buf_to_pcm16le of [buffer of 2, 0, 2])
```

**`buffer`** · `count` → buffer

```eigenscript fragment
print of (buffer of 4)
```

**`byte_buffer`** · `count` → byte_buffer

```eigenscript fragment
print of (byte_buffer of 4)
```

**`dir_sync`** · `path` → boolean

```eigenscript fragment
define example(path) as:
    return dir_sync of path
```

**`dot`** · `[a, b]` → num

```eigenscript fragment
print of (dot of [buffer of 2, buffer of 2])
```

**`file_sync`** · `path` → boolean

```eigenscript fragment
define example(path) as:
    return file_sync of path
```

**`read_bytes_buf`** · `path` → buffer

```eigenscript fragment
define example(path) as:
    return read_bytes_buf of path
```

**`remove_file`** · `path` → boolean

```eigenscript fragment
define example(path) as:
    return remove_file of path
```

**`rename`** · `[old, new]` → boolean

```eigenscript fragment
define example(path) as:
    return rename of [path, "archive.txt"]
```

**`write_bytes`** · `[path, <list\|buffer\|byte_buffer> {, append}]` → number

```eigenscript fragment
define example(path) as:
    return write_bytes of [path, [65, 66]]
```

<!-- api:end -->

The complete durable atomic-save recipe syncs both sides of the rename:

```eigenscript fragment atomic_dir="/tmp"
tmp is atomic_dir + "/eigenscript-atomic-save.tmp"
target is atomic_dir + "/eigenscript-atomic-save.txt"
write_text of [tmp, "complete contents\n"]
file_sync of tmp
rename of [tmp, target]
dir_sync of atomic_dir
remove_file of target
```

Hosted builds implement both primitives with `fsync(2)`. The freestanding /
EigenOS profile registers no filesystem builtins, so these names are absent,
like `write_text`, `rename`, and `remove_file`; a future filesystem HAL can
provide them when that profile gains filesystem support.

### Self-hosting

<!-- api:begin self-hosting-vm_run_bytecode -->

| Name | Signature | Description |
|------|-----------|-------------|
| `record_history` | `record_history of flag` | Enable (nonzero) / disable (0) per-assignment history recording that `prev of x` and `<kw> is x at <line>` temporal queries read (sets both value- and observer-state history). The C compiler auto-enables it when compiling a temporal query; a self-hosted compiler calls this. The flag must be a number — a non-numeric flag raises (it is not silently treated as disable). Returns the previous setting as an int; fractional numeric flags retain nonzero truthiness. |
| `sandbox_run` | `sandbox_run of [descriptor_or_source, max_iterations?, max_bytes?, max_work?]` | Run an ABI-stamped descriptor, or compile a source string with the C compiler and run it, in the same sealed-root allowlist. Returns `{ok:true,result:...}` or `{ok:false,error:{kind,message,line,file}}`; A refused descriptor (including a non-list or stale ABI) gives `value`, a source front-end failure gives `parse`, and a policy denial, exhausted sandbox budget or refused result gives `sandbox`. The first policy refusal survives a guest catch. Otherwise an uncaught guest error keeps its runtime kind: `user` (throw), `assert` (failed assertion), `undefined_name` (missing binding), `type_mismatch` (wrong type), `value` (invalid value), `index_range` (bad index or slice), `parse` (compilation failure), `limit` (engine resource cap), `interrupt` (host abort), `internal` (broken VM invariant), `io` (external operation failed) or `deadlock` (all cooperative tasks blocked). This vocabulary does not grant access to host operations or tasks. Invalid host limit arguments raise to the caller outside this result. Budgets are deterministic and cumulative for the whole call: loop back edges default to **1,000,000**, allocation/output bytes default to **256 MiB**, and executed VM instructions (including function-call entry/dispatch and callback re-entry) default to **10,000,000**. Source preparation additionally has a deterministic compile-phase sub-budget under `max_bytes`: **1 MiB + 128 bytes per source byte** is the initial admission check. The front end also counts allocation requests, including whole replacement buffers, and refuses exhausted runs at safe checkpoints before execution. Execution has its own allowance. The optional process-wide `EIGS_MAX_HEAP` live-byte limit also applies and raises `limit`. Source diagnostics include line and column. This is deliberately not a wall-clock deadline; native blocking calls are excluded, preserving replay determinism. Iteration, byte and work limits require exact integers (N5); fractions raise `value`. Error line numbers are ints. |
| `vm_run_bytecode` | `vm_run_bytecode of <descriptor>` | Assemble a chunk from a descriptor and run it on the C VM, returning the result. Descriptor: `[abi, code, constants, functions?, param_count?, name?, local_names?, first_default?]` — `abi` is the **bytecode ABI revision** the producer was built against (currently `1`; see below); `code` is a list of byte ints (opcodes + little-endian operands, 16-bit except `OP_LINE`'s, which is 32-bit since #630); `constants` is the pool; `functions` is a list of nested descriptors referenced by `OP_CLOSURE` (nested descriptors carry **no** `abi` element); `local_names` (slot order) sizes the call frame and names parameters. For a nested function with trailing defaults, `first_default` is the zero-based index of the first optional parameter (an integer from 0 through `param_count`, inclusive). Omitting the field means `param_count`. The VM uses it for the call arity check. The producer must still emit `OP_DEFAULT_PARAM` and the initializer for each default. An explicit `null` counts as supplied. The minimal `[abi, code, constants]` form is a flat module chunk. The bridge for an EigenScript-written compiler: emit bytecode as data, execute it on the same VM (and JIT) the C compiler's output uses. Caller supplies a well-formed chunk ending in `OP_RETURN`. **The chunk must also be stack-balanced**. `vm_run_bytecode` rejects an invalid chunk by raising a catchable `value` error whose diagnostic names the malformed field or stack-verification failure; `sandbox_run` returns its structured rejection `{ok: false, error: {kind: "value", message: "invalid chunk descriptor", line: 0}}` instead. No instruction may be reached with fewer operands on the stack than it consumes, and the stack depth must be the same on every path into a given instruction — the JVM/Wasm rule, which keeps verification linear. So an `if`/`else` whose two arms leave different depths is rejected, as is a `CALL` that cannot see its own callee; the depth an instruction runs at is measured from the chunk's own frame base, and consuming below it would reach the caller's operands. This is the shape the C compiler already emits — a conditional's arms each push their value before the join — so a producer that mirrors compiler output needs no change. **A descriptor whose `abi` is missing or does not match the runtime raises (kind `value`) rather than executing** — #704: opcode numbers *and* operand widths are the bytecode ABI, and before the stamp a producer built against an older revision ran misaligned garbage at exit 0 with no error. Producers must hardcode the revision as a literal; a producer that reads the runtime's current value back would always agree and the check would be decoration. A non-list descriptor also raises (it silently returned `null` before #704). ABI and parameter counts follow N5 and the C int range; code bytes follow N5 and 0..255, without truncation or wrapping. |

**`record_history`** · `flag` → num

```eigenscript fragment
print of (record_history of 1)
```

**`sandbox_run`** · `[descriptor_or_source, max_iterations?, max_bytes?, max_work?]` → dict

```eigenscript fragment
print of (sandbox_run of ["1 + 2", 1000, 10000])
```

**`vm_run_bytecode`** · `<descriptor>` → program result

```eigenscript fragment
define example(descriptor) as:
    return vm_run_bytecode of descriptor
```

<!-- api:end -->

### Bytes ↔ values

For serialization: reconstruct strings/floats from raw bytes (the inverse of an
`ord` loop / manual bit-packing), covering cases 32-bit bitwise can't.

<!-- api:begin bytes-values-str_from_bytes -->

| Name | Signature | Description |
|------|-----------|-------------|
| `f64_from_bytes` | `f64_from_bytes of <list\|buffer>` | Input bytes follow N5, then 0..255; fractions/out-of-range bytes raise `value`. Decode a double from the first 8 big-endian IEEE-754 bytes; the input must contain at least 8 bytes. Inverse of `f64_to_bytes`. A `NaN` bit pattern produces canonical NaN and sets `math_flags.invalid`; `EIGS_STRICT=1` raises a `value` error (#971, R2.2). |
| `f64_to_bytes` | `f64_to_bytes of x` | An integer input first converts to nearest f64 (Q2). List of 8 ints: the big-endian IEEE-754 encoding of double `x` (network byte order, portable across host endianness). |
| `str_from_bytes` | `str_from_bytes of <list\|buffer\|byte_buffer>` | Input bytes follow N5, then 0..255; fractions/out-of-range bytes raise `value`. Build a string from raw byte values (0–255) — the list form of `chr` (`chr of n` == `str_from_bytes of ([n])` for 0–255), inverting an `ord`-over-bytes loop. Conversion preserves all bytes including zero. |

**`f64_from_bytes`** · `<list\|buffer>` → num

```eigenscript fragment
print of (f64_from_bytes of [0,0,0,0,0,0,0,0])
```

**`f64_to_bytes`** · `x` → list

```eigenscript fragment
print of (f64_to_bytes of 1.25)
```

**`str_from_bytes`** · `<list\|buffer\|byte_buffer>` → str

```eigenscript fragment
print of (str_from_bytes of [65, 66])
```

<!-- api:end -->

Buffers also support direct indexing (`buf[i]`, `buf[i] is val`) and
compound assignment (`buf[i] += val`).
Ordinary reads return the stored float with canonical NaNs (R24-2). The buffer bits
accessors retain `buf_get`/`buf_set` strict surplus-argument validation.

### Compression

DEFLATE codecs (#684), thin wrappers over the system zlib. Byte
representation mirrors `read_bytes`/`write_bytes`: input is a list of
ints 0–255 (values taken mod 256) or a buffer; output is always a fresh
list of ints 0–255. Corrupt or truncated input raises a catchable
`value` error; decompressed output is capped at 256 MiB (`limit`,
zip-bomb bound).

Requires the `zlib` build (`make zlib`, `-DEIGENSCRIPT_EXT_ZLIB=1
-lz`) — the hosted release does not link libz. The zlib names listed by
`eigenscript --api` are still registered there (so `type of inflate` is
`builtin` and the sandbox allowlist can name them) but every call raises `value`:
"compiled without zlib support". Feature-detect with try/catch.

| Name | Signature | Description |
|------|-----------|-------------|

### JSON

<!-- api:begin json-json_encode -->

| Name | Signature | Description |
|------|-----------|-------------|
| `json_build` | `json_build of [k1, v1, k2, v2, ...]` | Build JSON object from key-value pairs. `json_build of null` is `{}`. |
| `json_decode` | `json_decode of s` | Parse JSON string to value. Integer text fitting int64 decodes exactly as int; decimal overflow, a point or exponent produces float (N14). Uses the same 200-level nesting limit as `json_encode`. `\uXXXX` surrogate pairs are combined into one code point; unpaired surrogates, NUL in keys, and malformed `\u` escapes raise. The documented operation can report `value`. |
| `json_encode` | `json_encode of value` | Serialize value to JSON string. Malformed UTF-8 in a string value or object key raises `value`. Raises on a value nested deeper than 200 levels — which includes any **cyclic** value (`dict_set of [d, "self", d]`, `append of [a, a]`), since a cycle has no depth. Catchable. |
| `json_path` | `json_path of [json string, path string]` | Extract nested values as text, with exact int64 digits (N14). A document that `json_decode` rejects raises a catchable `value` error naming the position in every `EIGS_STRICT` state. Missing paths and JSON null return null. |

**`json_build`** · `[k1, v1, k2, v2, ...]` → str

```eigenscript fragment
print of (json_build of ["a", 1])
```

**`json_decode`** · `s` → value

```eigenscript fragment
print of (json_decode of "[1, 2]")
```

**`json_encode`** · `value` → str

```eigenscript fragment
print of (json_encode of {"a": 1})
```

**`json_path`** · `[json string, path string]` → value

```eigenscript fragment
print of (json_path of ["[1]", "[0]"])
```

<!-- api:end -->

## Dictionaries

<!-- api:begin dictionaries-keys -->

| Name | Signature | Description |
|------|-----------|-------------|
| `dict_remove` | `dict_remove of [dict, "key"]` | Remove key from dict (mutates), return dict. A non-string key raises `type_mismatch`, just like indexed dictionary assignment. An absent string key returns the dictionary unchanged. |
| `dict_set` | `dict_set of [dict, "key", value]` | Set key in dict (mutates), return dict. A non-string key raises `type_mismatch`, just like indexed dictionary assignment. |
| `has_key` | `has_key of [dict, "key"]` | `true` or `false`. |
| `keys` | `keys of dict` | List of keys |
| `values` | `values of dict` | List of values |

**`dict_remove`** · `[dict, "key"]` → dict

```eigenscript fragment
print of (dict_remove of [{"a": 1}, "a"])
```

**`dict_set`** · `[dict, "key", value]` → dict

```eigenscript fragment
print of (dict_set of [{}, "a", 1])
```

**`has_key`** · `[dict, "key"]` → bool

```eigenscript fragment
print of (has_key of [{"a": 1}, "a"])
```

**`keys`** · `dict` → list

```eigenscript fragment
print of (keys of {"a": 1})
```

**`values`** · `dict` → list

```eigenscript fragment
print of (values of {"a": 1})
```

<!-- api:end -->

## Interrogatives

Six keywords for querying a value's observer state. Asking is cheap — the
state is already there — but note that maintaining it is not free: every
assignment outside `unobserved:` is sampled whether or not you ever ask, and
inside one a scalar still pays the O(1) value-window sample (#1049). See
[OBSERVER.md](../explanation/OBSERVER.md#cost).

| Name | Syntax | Returns |
|------|--------|---------|
| `what` | `what is x` | Current value (scalar), or length (list/string) |
| `who` | `who is x` | Variable name as string |
| `when` | `when is x` | Observation age (number of assignments) |
| `where` | `where is x` | Numeric current value (exact ints preserved); entropy for non-numeric bindings |
| `why` | `why is x` | Numeric last displacement Δv, null before a step; non-numeric entropy change dH |
| `how` | `how is x` | Numeric `dh_zero / (dh_zero + abs(r))`, null before a step; non-numeric entropy-step settledness. See OBSERVER.md for non-finite cases |

### Temporal

Query a binding's assignment history. Always on for top-level bindings;
`null` on a miss. See [SYNTAX.md](../explanation/SYNTAX.md) and [TRACE.md](TRACE.md).

| Name | Syntax | Returns |
|------|--------|---------|
| `prev` | `prev of x` | Value of `x` just before its most recent assignment |
| `at` | `what is x at L` | State at or before line `L` — works with all six interrogatives and `prev` |
<!-- api:begin temporal-state_at -->

| Name | Signature | Description |
|------|-----------|-------------|
| `state_at` | `state_at of line` | Dict of every tracked binding's value at or before `line`. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |

**`state_at`** · `line` → dict

```eigenscript fragment
print of (state_at of 1)
```

<!-- api:end -->

## Observer

<!-- api:begin observer-observe -->

| Name | Signature | Description |
|------|-----------|-------------|
| `classify` | `classify of t` or `classify of [t, "entropy"]` | Classify a trajectory snapshot (from `trajectory of x`, #421): value-channel label by default; `"entropy"` selects a non-numeric entropy snapshot and raises `value` on a numeric snapshot. A non-snapshot raises `type_mismatch` |
| `get_observer_thresholds` | `get_observer_thresholds of null` | Return the floats `[dh_zero, dh_small, h_low]`. |
| `observe` | `observe of value` | Return `[band, where, why, previous why]`: numeric value/displacements, non-numeric entropy/dH |
| `report` | `report of variable` | Report the observer classification of a named variable. Source uses the reserved form. The registry entry supports bytecode. |

**`classify`** · `t` → str

```eigenscript fragment
x is 1
x is 2
print of (classify of (trajectory of x))
```

**`get_observer_thresholds`** · `null` → list

```eigenscript fragment
print of (get_observer_thresholds of null)
```

**`observe`** · `value` → list

```eigenscript fragment
print of (observe of 42)
```

**`report`** · `variable` → str

```eigenscript fragment
x is 42
print of (report of x)
```

<!-- api:end -->

**`report` and `report_value` are reserved** (#1102). They cannot be bound or
used as first-class values. Non-identifier operands, including `report of 5`
and `report_value of (x + 0.0)`, are compile-time `E005` errors; assign the
expression to a variable first. Dict keys such as `d.report` remain legal.
See [OBSERVER.md](../explanation/OBSERVER.md) for their trajectory classifications.

The VM retains the old `report` registry entry for bytecode compatibility:
`vm_run_bytecode` can still resolve the string `"report"` with `GET_NAME`
and `CALL` it, returning `"equilibrium"` for data or `"opaque"` for a callable.
This entry is absent from the source builtin table and LSP Function completions;
it does not make `report` a callable name in source. `report_value` has no
runtime builtin registration.

**`report`, `report_value`, `observe`, and `trajectory` on a plain variable
are observer special forms** (decided in #459): like the predicates and
interrogatives, `report of x` / `report_value of x` / `observe of x` /
`trajectory of x` are resolved by the compiler to the named *binding's* slot
trajectory — an operation on the name, not the value. The report words are
reserved; a user rebinding of `observe` or `trajectory` does not change their
name-keyed forms (`--lint` W013 warns on those shadowing attempts). `trajectory of x` (#421) snapshots the slot's observer windows into
a plain dict that survives a call
boundary, for `classify` to read on the other side — the binding slot itself
is binding-identity and a passed value arrives with no history. The non-ident
forms of `observe` / `trajectory` (`observe of expr`) are ordinary calls to the
value-path builtins. `dispatch` is deliberately NOT in this set — it is a
plain builtin and a user rebinding wins (see Lists above).

Numeric trajectory snapshots carry `rel`, `raw`, `exact`, `best`, `since`,
and an exact `last_value`; `dh` is empty and `entropy`, `dH`, and
`last_entropy` are null. `classify` rebuilds those fields, preserving the
exact-int window rule and D2 running-best state. Numeric `at L` / `when N`
history snapshots carry the interrogation triple and `best`/`since` too.

### Predicates

Boolean keywords that check the most recently observed value:

| Name | True when |
|------|-----------|
| `converged` | Numeric full finite window of ten relative steps each under `0.001`, no raw runaway or swing; non-numeric detached snapshots stay equal |
| `stable` | Numeric full finite window of ten relative steps each under `0.01`, no strong consecutive sign flip, no raw runaway or swing; non-numeric equality rule with the bounded NaN-snapshot entropy exception |
| `improving` | Numeric D2 significant lower running best within ten steps, finite window, reference boundedness approximation; non-numeric entropy trend rule |
| `oscillating` | Incumbent relative/raw oscillation or folding; current infinity with opposite-sign infinity in the window |
| `diverging` | Incumbent non-vanishing same-sign raw steps; current infinity without opposite-sign infinity in the window |
| `equilibrium` | Incumbent near-zero relative-step mean/variance with raw trend/oscillation exclusions; non-numeric entropy rest rule |

All six are false at a current numeric NaN (`report` is `undefined`).
An all-exact int64 window uses zero raw noise floor. See [PREDICATES.md](PREDICATES.md) for citations, complete
conditions, and residuals. `get_observer_thresholds` retains the three
floats `[0.001, 0.01, 0.1]`; the last is the compiled-in non-numeric
`h_low` constant, independent of tape configuration.

## File I/O

<!-- api:begin file-i-o-load_file -->

| Name | Signature | Description |
|------|-----------|-------------|
| `env_get` | `env_get of "VAR_NAME"` | Get environment variable (null if unset, empty string if set empty). |
| `exe_path` | `exe_path of null` | Absolute path of the running interpreter binary. Lets a script re-invoke the same interpreter (e.g. `exec_capture of [exe_path of null, file]`) without assuming `eigenscript` is on PATH. Trace-recorded, so replay is deterministic (#585) |
| `exec_capture` | `exec_capture of ["cmd", "arg1", ...]` | Run a command directly with stdin from /dev/null. The result is a list `[exit_code, stdout_text]`. An exec failure such as a missing program gives `[127, ""]`. Failure to start a child gives `[-1, ""]`. A signal gives `-1` with any captured output. Use `exec_capture of [[cmd, ...], seconds]` for a timeout (`[-2, partial_stdout]`). Seconds convert to milliseconds rounded half away from zero. An interval outside C int range raises `value` before launch (Q7 magnitude). Exactly 10 MiB of stdout is allowed by default. One byte more kills and reaps the child and raises `io` naming the cap. Set `exec_capture of [[cmd, ...], seconds, max_bytes]` for an exact integer limit from 1 to 536870912 bytes (512 MiB, N5). In this form `null` for seconds means no deadline. |
| `file_exists` | `file_exists of "path"` | `true` if the path exists (any kind: file, directory, device, fifo), `false` otherwise. A `stat` probe — never blocks (#1070: the old `fopen` probe hung on a reader-less fifo). Trace-recorded, so replay is deterministic (#585). |
| `flush` | `flush of null` | Flush buffered stdout. Raises `io` if the flush fails. |
| `getcwd` | `getcwd of null` | Current working directory as string. Trace-recorded, so replay is deterministic (#585) |
| `is_dir` | `is_dir of "path"` | `true` if the path names a directory, `false` for a plain file / missing path (#576 — replaces the `file_exists of "path/."` probe). Trace-recorded, so replay is deterministic. |
| `is_file` | `is_file of "path"` | `true` iff the path names a REGULAR file (`S_ISREG`); `false` for a directory, a device/fifo/socket or a missing path. `read_file_util` admits only regular files, so this is the probe a driver uses to match that contract (#1058). Trace-recorded, so replay is deterministic. |
| `load_file` | `load_file of "path.eigs"` | Execute a file in the current scope, yielding its top-level return value. Uses the same file-based resolution chain as `import` (below). A missing/unreadable path raises a catchable `io` error naming the roots tried; a parse/compile failure raises `parse`. |
| `ls` | `ls of "path"` | List non-hidden directory entries as bytewise-sorted strings (the order of `LC_ALL=C ls -1`). I/O failure raises `io` with the path and OS reason. Trace-recorded, so replay is deterministic (#585). |
| `mkdir` | `mkdir of "path"` | Create directory (and parents). `true` on success; I/O failure raises `io` with the path and OS reason. Trace-recorded: replay serves the recorded result and does not re-create the directory (#585). |
| `mktemp` | `mktemp of null` | Create a temporary file in `TMPDIR` (or `/tmp` if unset or empty) and return its path. Failure raises a catchable `io` error with the directory and OS reason. Under `EIGS_REPLAY`, raises a filesystem-boundary error before creating a file. |
| `random_hex` | `random_hex of n` | Generate n random hex characters from /dev/urandom (`""` for `n <= 0` or `n > 256`). The count follows N5, then the C int range: integral floats convert; fractions raise `value` before replay or randomness. |
| `read_bytes` | `read_bytes of path` / `read_bytes of [path, max_bytes]` | Read a file's or stream's raw bytes as a list of integers 0–255. The default cap is 10 MiB; `max_bytes` raises it up to the shared 512 MiB hard ceiling. Unseekable streams are read in chunks to EOF. Missing, unreadable, directory, and over-cap paths raise `io`; over-cap errors name the size, active cap, and `[path, max_bytes]` escape. An empty input returns `[]`. Trace-recorded, so replay is deterministic. The cap follows N5: integral floats convert; fractions raise `value`. Returned byte values are ints (N1/Q1). A failed read raises `io` and discards any bytes read before the error. |
| `read_line` | `read_line of null` | Blocking byte-exact line read from **stdin**: the returned string includes its line terminator (`\n`, with a preceding `\r` preserved), or `null` at EOF. Thus a terminated final line differs from an unterminated one, and an empty line is `"\n"`. Pipes and redirected regular files have identical semantics. Trace-recorded, so replay is deterministic. A stdin error raises `io`, even partway through a line. |
| `read_text` | `read_text of path` / `read_text of [path, max_bytes]` | Read file or stream contents as a string. The default cap is 10 MiB; `max_bytes` raises it up to the shared 512 MiB hard ceiling. Unseekable streams (including `/dev/stdin`, pipes, and FIFOs) are read in chunks to EOF. Missing, unreadable, directory, and over-cap paths raise `io`; over-cap errors name the size, active cap, and `[path, max_bytes]` escape. An empty input returns `""`. The cap follows N5: integral floats convert; fractions raise `value`. A failed read raises `io` and discards any bytes read before the error. |
| `realpath` | `realpath of "path"` | Absolute physical path resolving symlinks, dot and parent components. Missing or inaccessible paths raise `io`. Embedded NUL raises `value`. Replay uses the recorded result. |
| `try_parse` | `try_parse of code_string` | `true` if string is valid EigenScript syntax, `false` otherwise. |
| `write` | `write of value` | Write to stdout without adding a newline or forcing a flush. Raises `io` on a detected write failure. Use `flush of null` to catch a deferred error in the program. If the CLI first detects it at shutdown, it prints one line on stderr and exits 1 unless the program requested an explicit exit status. |
| `write_text` | `write_text of ["path", text]` | Write string to file (`true` on success); I/O failure raises `io` with the path and OS reason. Trace-recorded result. It opens the path for writing and truncates it, whatever kind of file it names: `write_text of ["/dev/stderr", s]` empties a log that stdout shares through `2>&1`. Use `eprint` for stderr. |

**`env_get`** · `"VAR_NAME"` → string or null

```eigenscript fragment
print of (env_get of "LANG")
```

**`exe_path`** · `null` → str

```eigenscript fragment
print of (exe_path of null)
```

**`exec_capture`** · `["cmd", "arg1", ...]` → list

```eigenscript fragment
define example() as:
    return exec_capture of ["echo", "hello"]
```

**`file_exists`** · `"path"` → bool

```eigenscript fragment
print of (file_exists of "src/main.eigs")
```

**`flush`** · `null` → null

```eigenscript fragment
print of (flush of null)
```

**`getcwd`** · `null` → str

```eigenscript fragment
print of (getcwd of null)
```

**`is_dir`** · `"path"` → bool

```eigenscript fragment
print of (is_dir of "src/main.eigs")
```

**`is_file`** · `"path"` → bool

```eigenscript fragment
print of (is_file of "src/main.eigs")
```

**`load_file`** · `"path.eigs"` → top-level return value

```eigenscript fragment
define example() as:
    return load_file of "lib/string.eigs"
```

**`ls`** · `"path"` → list

```eigenscript fragment
print of (ls of ".")
```

**`mkdir`** · `"path"` → boolean

```eigenscript fragment
define example(path) as:
    return mkdir of path
```

**`mktemp`** · `null` → string

```eigenscript fragment
define example() as:
    return mktemp of null
```

**`random_hex`** · `n` → str

```eigenscript fragment
print of (random_hex of 4)
```

**`read_bytes`** · `path` → list

```eigenscript fragment
define example(path) as:
    return read_bytes of path
```

**`read_line`** · `null` → string or null

```eigenscript fragment
define example() as:
    return read_line of null
```

**`read_text`** · `path` → string

```eigenscript fragment
define example(path) as:
    return read_text of path
```

**`realpath`** · `"path"` → str

```eigenscript fragment
print of (realpath of ".")
```

**`try_parse`** · `code_string` → bool

```eigenscript fragment
print of (try_parse of "1 + 2")
```

**`write`** · `value` → null

```eigenscript fragment
print of (write of 42)
```

**`write_text`** · `["path", text]` → boolean

```eigenscript fragment
define example(path) as:
    return write_text of [path, "Hello"]
```

<!-- api:end -->

`--test --trace-on-fail` uses `mktemp` for each tape. A failing test keeps
its tape in `TMPDIR` (or `/tmp` if unset or empty) and prints a replay
command. A passing test removes its tape. If the runner cannot create a
tape, it reports the `mktemp` error and stops before running that test.

### Streaming Tensor I/O

Single-handle streaming writer for the tensor binary format. Use when
producing tensors without materialising all values in memory; the file still
has the shared 10,000,000-element limit.

<!-- api:begin streaming-tensor-i-o-stream_open -->

| Name | Signature | Description |
|------|-----------|-------------|
| `stream_close` | `stream_close of null` | Release the stream. Returns `true` on success and raises `value` if no stream is open. A prior write failure or a failed flush or close raises `io` with the path and first system reason. At thread end an unclosed stream closes automatically. A failure prints the path and reason on stderr and gives the CLI status 1 unless the program requested `exit of N`. |
| `stream_open` | `stream_open of ["path", count]` | Open file, write header for an integral `count` from 1 through 10,000,000 float64 values. Fractional counts raise `value` (N5); integral floats convert. Integral counts outside the cap raise a catchable `limit` error naming the path and cap, including under `EIGS_STRICT=0`. Returns `true` on success. Each thread owns one stream. Opening another closes the first before opening the replacement. A file error on the old stream, opening the file, or writing its header raises `io` with the failing path and system reason, leaving no stream open. |
| `stream_write` | `stream_write of value` | Infinity and NaN pass through. Append one float64 to the open stream. Numeric inputs convert to float storage (Q2). Returns `true` on success and raises `value` if no stream is open. A short write raises `io` with the path and system reason. Further writes raise that first failure without writing. |

**`stream_close`** · `null` → boolean

```eigenscript fragment
define example() as:
    return stream_close of null
```

**`stream_open`** · `["path", count]` → boolean

```eigenscript fragment
define example(path) as:
    return stream_open of [path, 1]
```

**`stream_write`** · `value` → boolean

```eigenscript fragment
define example() as:
    return stream_write of 3.5
```

<!-- api:end -->

`load_file` and `import` resolve an absolute path as-is; otherwise they try the
containing file's directory, the `eigs_modules` walk (including sibling packages),
the nearest `eigs.json` project root, then `<exe>/../<path>`,
`<exe>/../lib/eigenscript/<path>` and its leading-`lib/`-stripped form, then
`$HOME/.local/lib/eigenscript/<path>` and its leading-`lib/`-stripped form.
`<exe>` is the executable's directory. There is no process cwd lookup or
one-parent fallback. The REPL (including piped input) and the embed API without
a file path use their working directory as the containing directory. Loaded files
and their functions retain their own directory. Consumers using root-relative
paths from subdirectory files need an `eigs.json` at their root. Errors name
the containing directory, project root (or `no eigs.json above <dir>`), and
stdlib roots. See [Modules](SPEC.md#modules) for import collision handling.

## Path Manipulation

<!-- api:begin path-manipulation-path_join -->

| Name | Signature | Description |
|------|-----------|-------------|
| `path_base` | `path_base of path` | Filename portion ("a/b/c.txt" → "c.txt"). |
| `path_dir` | `path_dir of path` | Directory portion ("a/b/c" → "a/b"). |
| `path_ext` | `path_ext of path` | Extension including dot (".eigs"), or "". |
| `path_join` | `path_join of [a, b]` | Join two path segments with `/`. |

**`path_base`** · `path` → str

```eigenscript fragment
print of (path_base of "src/main.eigs")
```

**`path_dir`** · `path` → str

```eigenscript fragment
print of (path_dir of "src/main.eigs")
```

**`path_ext`** · `path` → str

```eigenscript fragment
print of (path_ext of "src/main.eigs")
```

**`path_join`** · `[a, b]` → str

```eigenscript fragment
print of (path_join of ["src", "main.eigs"])
```

<!-- api:end -->

## Random

<!-- api:begin random-random -->

| Name | Signature | Description |
|------|-----------|-------------|
| `random` | `random of null` | Random float in [0, 1). |
| `random_int` | `random_int of [lo, hi]` | Random int in [lo, hi] inclusive. Bounds follow N5: integral floats convert; fractions and out-of-int64 values raise `value`. The existing span limit is 2^31; a larger span raises `value`. |
| `seed_random` | `seed_random of n` | Seed the RNG from an exact int64 (N5); fractional floats raise. Every one of the seed's 64 bits can change the 48-bit generator state and therefore the stream, but the mapping cannot be injective: distinct int64 seeds are not promised distinct streams. Seeds from 0 through 2^32-1 retain their historical stream byte for byte; negative seeds and seeds at or above 2^32 use the new full-width mapping. `random` is not cryptographic. The `eigenscript` CLI reads `EIGS_SEED_RANDOM=<integer>` at startup and seeds the shared stream with it before the program runs, which makes it predictable for the whole process (for differential testing and reproduction); an unset or empty value does nothing. A nonempty value is accepted when `strtoll` parses the entire value as a representable decimal int64; leading whitespace and a sign (such as `+7`) are accepted, but trailing characters and out-of-range values are startup errors (exit 2). This environment variable is CLI-only: embedders call `seed_random`. Under `EIGS_TRACE` seeded draws are recorded; under `EIGS_REPLAY` recorded values are served and this knob is irrelevant. |

**`random`** · `null` → num

```eigenscript fragment
print of (random of null)
```

**`random_int`** · `[lo, hi]` → num

```eigenscript fragment
print of (random_int of [2, 3])
```

**`seed_random`** · `n` → bool

```eigenscript fragment
print of (seed_random of 42)
```

<!-- api:end -->

## Time

<!-- api:begin time-monotonic_ns -->

| Name | Signature | Description |
|------|-----------|-------------|
| `clock_unix` | `clock_unix of null` | Seconds since the Unix epoch (float, wall clock, tape-captured for replay). |
| `monotonic_ms` | `monotonic_ms of null` | Milliseconds from `CLOCK_MONOTONIC` as a float. |
| `monotonic_ns` | `monotonic_ns of null` | Exact int64 nanoseconds from `CLOCK_MONOTONIC` (jump-free); raises `value` if the nanosecond count overflows int64. |
| `usleep` | `usleep of microseconds` | Pause execution. The continuous duration rounds half away from zero; a result outside the C int range raises `value` (Q7 magnitude). Nonpositive durations return immediately. |

**`clock_unix`** · `null` → num

```eigenscript fragment
print of (clock_unix of null)
```

**`monotonic_ms`** · `null` → num

```eigenscript fragment
print of (monotonic_ms of null)
```

**`monotonic_ns`** · `null` → num

```eigenscript fragment
print of (monotonic_ns of null)
```

**`usleep`** · `microseconds` → null

```eigenscript fragment
print of (usleep of 0)
```

<!-- api:end -->

## Trace & Replay

Nondeterministic builtins (`random*`, `monotonic_*`, `clock_unix`,
`env_get`, `read_*`, HTTP request/response accessors) are recorded to a
tape when `EIGS_TRACE=<path>` is set, and served back from a recorded
tape when `EIGS_REPLAY=<path>` is set — subsequent runs produce
byte-identical output. Full tape format and replay semantics:
[TRACE.md](TRACE.md).

## Terminal

Raw-mode keyboard input and ANSI cursor rendering. Terminal is restored
automatically at exit.

| Name | Signature | Description |
|------|-----------|-------------|

## Command-Line Arguments

<!-- api:begin command-line-arguments-args -->

| Name | Signature | Description |
|------|-----------|-------------|
| `args` | `args of null` | List of arguments after the script name |

**`args`** · `null` → list

```eigenscript fragment
print of (args of null)
```

<!-- api:end -->

## Scalar Math

Scalar arithmetic and its existing list forms accept infinity and NaN. With `EIGS_STRICT` unset or `0`, results follow IEEE 754 and C libm. With `EIGS_STRICT=1`, a non-finite result raises through the existing arithmetic or domain trap, while a finite result answers. `floor`, `ceil` and `round` return a non-finite result as a float when arithmetic traps are off. List `sum`, `mean` and `norm` accumulate doubles from left to right (the squares for `norm`); an all-int `sum` retains checked int64 arithmetic. `min`, `max` and `num_copy` pass values through without arithmetic flags in all three states. Scalar buffer reads preserve IEEE values. Buffer `sum`, `mean` and `norm` follow the arithmetic rule.

<!-- api:begin scalar-math-abs -->

| Name | Signature | Description |
|------|-----------|-------------|
| `abs` | `abs of x` | Absolute value, preserving int or float kind. `abs` of INT64_MIN raises `value` because its positive magnitude does not fit in int64 (#1758 N4b). |
| `acos` | `acos of x` | Inverse cosine; input outside [-1, 1] gives NaN by default and raises `value` under `EIGS_STRICT=1`. Numeric inputs convert to float; numeric results are floats. |
| `asin` | `asin of x` | Inverse sine; input outside [-1, 1] gives NaN by default and raises `value` under `EIGS_STRICT=1`. Numeric inputs convert to float; numeric results are floats. |
| `atan` | `atan of x` | Inverse tangent. Numeric inputs convert to float; numeric results are floats. |
| `atan2` | `atan2 of [y, x]` | Two-argument inverse tangent. Numeric inputs convert to float; numeric results are floats. |
| `ceil` | `ceil of x` | Round up; int inputs remain exact. A float result fitting int64 becomes an int; otherwise it remains float. |
| `cos` | `cos of x` | Cosine (radians). Numeric inputs convert to float; numeric results are floats. |
| `floor` | `floor of x` | Round down; int inputs remain exact. A float result fitting int64 becomes an int; otherwise it remains float. |
| `max` | `max of [n1, n2, ...]` or `max of buffer` | Return the winning number with its int/float kind. A buffer yields a float. Mixed-kind comparisons are exact. NaN propagates in any position. For zero ties, `-0.0` precedes the equivalent class `{0, 0.0}`. The first ordering-equivalent argument wins (R22-1). A non-number element raises an error naming its index and type. Empty input raises `value`, naming the builtin, in both call forms and every `EIGS_STRICT` state (R1.6b-D2). |
| `min` | `min of [n1, n2, ...]` or `min of buffer` | Return the winning number with its int/float kind. A buffer yields a float. Mixed-kind comparisons are exact. NaN propagates in any position. For zero ties, `-0.0` precedes the equivalent class `{0, 0.0}`. The first ordering-equivalent argument wins (R22-1). A non-number element raises an error naming its index and type. Empty input raises `value`, naming the builtin, in both call forms and every `EIGS_STRICT` state (R1.6b-D2). |
| `pi` | `pi of null` | The constant &pi; as a float (3.14159265...). |
| `round` | `round of x` | Round half away from zero; int inputs remain exact. A float result fitting int64 becomes an int; otherwise it remains float. |
| `sin` | `sin of x` | Sine (radians). Numeric inputs convert to float; numeric results are floats. |
| `tan` | `tan of x` | Tangent (radians). Numeric inputs convert to float; numeric results are floats. |
| `to_int` | `to_int of x` | An int or whole float in int64 range becomes that exact int. Other numbers (including infinity and NaN) raise `value` in every mode. Other types raise `type_mismatch`. Use `num` first for text. |

**`abs`** · `x` → num

```eigenscript fragment
print of (abs of 0.5)
```

**`acos`** · `x` → num

```eigenscript fragment
print of (acos of 0.5)
```

**`asin`** · `x` → num

```eigenscript fragment
print of (asin of 0.5)
```

**`atan`** · `x` → num

```eigenscript fragment
print of (atan of 0.5)
```

**`atan2`** · `[y, x]` → num

```eigenscript fragment
print of (atan2 of [2, 3])
```

**`ceil`** · `x` → num

```eigenscript fragment
print of (ceil of 0.5)
```

**`cos`** · `x` → num

```eigenscript fragment
print of (cos of 0.5)
```

**`floor`** · `x` → num

```eigenscript fragment
print of (floor of 0.5)
```

**`max`** · `[n1, n2, ...]` or `buffer` → element

```eigenscript fragment
print of (max of (buf_from_list of [1, 5, -7]))
```

**`min`** · `[n1, n2, ...]` or `buffer` → element

```eigenscript fragment
print of (min of (buf_from_list of [1, 5, -7]))
```

**`pi`** · `null` → num

```eigenscript fragment
print of (pi of null)
```

**`round`** · `x` → num

```eigenscript fragment
print of (round of 0.5)
```

**`sin`** · `x` → num

```eigenscript fragment
print of (sin of 0.5)
```

**`tan`** · `x` → num

```eigenscript fragment
print of (tan of 0.5)
```

**`to_int`** · `x` → num

```eigenscript fragment
print of (to_int of 2.0)
```

<!-- api:end -->

## Tensor Math

The [Scalar Math](#scalar-math) arithmetic rule also applies to element-wise
arithmetic and to `sum`, `mean` and `norm`. Other tensor functions retain
their documented guards.

**Numeric work wants a `buffer`.** A tensor argument (`t`, `a`, `b`, `matrix`)
is any of: a number, a flat list of numbers, a nested list of lists (the 2-D
tensor), or a **`buffer`** — flat `double[]`, one 8-byte element instead of a
boxed `Value` per number, and the container the JIT and the AOT compile
against. Every builtin in this section that accepts a flat numeric list accepts
a buffer in the same position; a 1-D buffer reads as a 1-D tensor and a shaped
buffer (`buffer of [r, c]`, `reshape of [buf, r, c]`) as its `r x c` 2-D
tensor. Buffers store floats; integer list elements stay exact through
`add`, `subtract`, `multiply`, `negative` and all-int `sum`.

For `matmul`, `matmul_at`, `matmul_bt`, `softmax`, `log_softmax`,
`relu` and `leaky_relu`, a 2-D numeric list must have equal row lengths.
A ragged matrix raises `value` in every `EIGS_STRICT` state, including
when the first row is empty and a later row has elements.

**Container of the result**: a builtin that returns a tensor returns a
*buffer* when **every** tensor operand was a buffer, and a *list* otherwise
(so mixing a buffer with a list yields a list). `sum`, `mean` and `norm`
return a number for flat lists, nested lists and buffers. `min` and `max`
accept flat numeric lists and buffers. `shape` always returns a list.

**`zeros of n` returns a buffer** (#1093, breaking — it used to return a list);
`zeros of [rows, cols]` still returns the nested list. Reach for
`zeros of n` / `buffer of n` for numeric vectors and keep lists for
heterogeneous or nested data.

### Tensor limits

The [specification](SPEC.md#buffers) sets a cap of **10,000,000 elements**.
Exceeding it raises `limit` in every `EIGS_STRICT` mode.

- `add`, `subtract`, `multiply`, `divide` and `pow` check the result when
  broadcasting a buffer vector over a buffer matrix. The vector length
  must match the row or column count. For other buffers of unequal
  lengths, the shorter length counts.
- `gather` checks how many elements it selects from a buffer matrix,
  one per row up to the number of indices.
- `matmul`, `matmul_at` and `matmul_bt` check the size of the product.
  If either operand is a list, both operands are copied and each must
  also fit.
- `relu` and `tensor_save` check the input list or buffer. `leaky_relu`,
  `softmax` and `log_softmax` check lists only.
- `zeros` checks the count, each dimension and their product, even when
  one dimension is zero. `tensor_load` checks the tensor in the file.
  See [Persistence](#persistence) for additional limits on reads and writes.

The five binary arithmetic operations have no element cap for two buffer
vectors of equal length or two buffer matrices with the same element count.
The cap also does not apply when one operand is a number or a list. Pairs
of buffers inside lists still follow the buffer rules above.

`mean` and `norm` raise `limit` above **2,147,483,647 elements**. A buffer
that appears repeatedly in a list counts in full each time.

`sqrt`, `exp`, `expm1`, `log`, `log1p`, `log2`, `log10`, `negative`,
`zeros_like` and `sum` have no element cap. Like `mean` and `norm`, they
follow nested lists up to **200 levels** deep and raise `value` beyond
that. The five binary arithmetic operations apply this depth limit to the
**result**. Broadcasting can make it deeper than either input. Truncation
can stop the operation before it reaches a cycle.

### Arithmetic

<!-- api:begin arithmetic-add -->

| Name | Signature | Description |
|------|-----------|-------------|
| `add` | `add of [a, b]` | Element-wise addition; two int scalar or list elements produce an exact int, raising `value` on int64 overflow. Buffer arithmetic stays float. Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`. |
| `divide` | `divide of [a, b]` | Element-wise IEEE division; a zero denominator gives signed infinity for a nonzero numerator and NaN for zero. `EIGS_STRICT=1` raises `divide: division by zero`; overflow gives infinity by default (#971, R2.2). Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`. |
| `multiply` | `multiply of [a, b]` | Element-wise multiplication; two int scalar or list elements produce an exact int, raising `value` on int64 overflow. Buffer arithmetic stays float. Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`. |
| `negative` | `negative of t` | Element-wise negation; scalar and list ints remain exact ints, raising `value` at INT64_MIN. Float and buffer elements remain floats. Lists nested too deeply raise `value`. |
| `pow` | `pow of [base, exp]` | Element-wise exponentiation; overflow gives infinity. A negative base with a fractional exponent gives NaN and sets `math_flags.invalid`; `EIGS_STRICT=1` raises a `value` error naming `pow` (#971, R2.2). Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`. |
| `subtract` | `subtract of [a, b]` | Element-wise subtraction; two int scalar or list elements produce an exact int, raising `value` on int64 overflow. Buffer arithmetic stays float. Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`. |

**`add`** · `[a, b]` → number, list or buffer

```eigenscript fragment
print of (add of [[2, 4], [1, 2]])
```

**`divide`** · `[a, b]` → number, list or buffer

```eigenscript fragment
print of (divide of [[2, 4], [1, 2]])
```

**`multiply`** · `[a, b]` → number, list or buffer

```eigenscript fragment
print of (multiply of [[2, 4], [1, 2]])
```

**`negative`** · `t` → list or buffer

```eigenscript fragment
print of (negative of [-1, 1])
```

**`pow`** · `[base, exp]` → number, list or buffer

```eigenscript fragment
print of (pow of [2, 3])
```

**`subtract`** · `[a, b]` → number, list or buffer

```eigenscript fragment
print of (subtract of [[2, 4], [1, 2]])
```

<!-- api:end -->

The arithmetic builtins listed above take shaped **buffers** wherever they take a flat
numeric list (#1093/#973), through **one** implementation — the same
`tensor_elementwise` shape algebra, container for container, so every rule
below reads the same for buffers and lists: two operands of equal count are
combined elementwise (keeping the first's shape); a `[rows × cols]` operand
with a `[cols]` one broadcasts the vector over every row and with a `[rows]`
one applies it per row, in either operand order (the bias shape
`add of [x @ W, b]`); a number broadcasts over every element; operands of
unequal, non-broadcastable length **truncate to the shorter** as they always
have (the one place the two containers still differ: buffers truncate flat, so
`add of [buf[5×4], buf[3]]` is `[3]` where the same shapes as lists are
`[3, 4]` — neither is a meaningful answer, both are pinned in
`tests/test_autograd.eigs`); a non-numeric partner (a string, a dict) raises
`type_mismatch` by default. Before #1093 only equal-count `add` had a buffer path and
every other buffer case answered a silent `0`. Same arithmetic kernels
for float inputs either way. Integer list arithmetic is exact; storing an int
in a buffer first converts it to float and can round it.

### Functions

<!-- api:begin functions-sqrt -->

| Name | Signature | Description |
|------|-----------|-------------|
| `exp` | `exp of t` | Element-wise e^x; overflow gives infinity by default and raises `value` under `EIGS_STRICT=1`. Lists nested too deeply raise `value`. |
| `expm1` | `expm1 of t` | Element-wise exp(x)-1 via C libm, accurate near zero. Preserves signed zero and tiny inputs; -infinity gives -1.0. Overflow gives infinity by default and raises `value` under `EIGS_STRICT=1`. Lists nested too deeply raise `value`. |
| `leaky_relu` | `leaky_relu of t` | Element-wise `x < 0 ? 0.01 * x : x`, on a scalar, list or buffer (buffers keep their shape). Non-finite elements are arithmetic: `-inf` gives `-inf`, `inf` gives `inf`, and NaN gives NaN. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `leaky_relu` on a non-finite result (#973, #2444). A list over the element cap raises `limit`. Buffers are exempt. |
| `log` | `log of t` | Element-wise natural log. Positive input, however small, is exact (`log of 1e-15` = -34.538…); zero gives `-inf` and sets `overflow`; negative input gives NaN and sets `invalid`. `EIGS_STRICT=1` traps non-finite results (#865, #1041, R2.2). Lists nested too deeply raise `value`. |
| `log10` | `log10 of t` | Element-wise base-10 logarithm via libm. Accepts a number, list or buffer. Zero, negative input and strict mode follow `log`. Lists nested too deeply raise `value`. |
| `log1p` | `log1p of t` | Element-wise ln(1+x) via C libm, accurate near zero. Preserves signed zero and tiny inputs. -1 gives -infinity and sets `overflow`; input below -1 gives NaN and sets `invalid`. `EIGS_STRICT=1` raises `value` for input <= -1 and for non-finite results. Lists nested too deeply raise `value`. |
| `log2` | `log2 of t` | Element-wise base-2 logarithm via libm. Accepts a number, list or buffer. Zero, negative input and strict mode follow `log`. Lists nested too deeply raise `value`. |
| `log_softmax` | `log_softmax of t` | Row-wise `(x[j] - m) - log(s)`, with the same `m` and `s` as `softmax`; no probability floor. Thus `[0, -1000]` gives `[0.0, -1000.0]`. Non-finite elements take part in IEEE arithmetic: `[inf, 0]` gives `[nan, nan]`, and `[-inf, 0]` gives `[-inf, 0.0]`. A scalar is a one-element row: finite input gives `0.0`, non-finite input gives NaN. Buffers keep their shape. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `log_softmax` on a non-finite result. The `[tensor, dim]` form is recognised only as exactly `[list, number]` (#973, #2444). A list over the element cap raises `limit`. Buffers are exempt. |
| `relu` | `relu of t` | Element-wise `x < 0 ? 0.0 : x`, on a scalar, list or buffer (buffers keep their shape). Non-finite elements are arithmetic: `-inf` gives `0.0`, `inf` gives `inf`, and NaN gives NaN. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `relu` on a non-finite result (#2444). A list or buffer over the element cap raises `limit`. |
| `softmax` | `softmax of t` | Row-wise `exp(x[j] - m) / s`, where `m` is the first-maximum scan (`x[j] > m`) and `s = sum(exp(x - m))`; no uniform fallback. Infinity and NaN elements take part in IEEE arithmetic: `[inf, 0]` and `[nan, 0]` give `[nan, nan]`, while `[-inf, 0]` gives `[0.0, 1.0]`. A scalar is a one-element row: finite input gives `1.0`, non-finite input gives NaN. A shaped buffer keeps its shape (a 1-D buffer is one row). With `EIGS_STRICT` unset or `0`, results retain their IEEE values and arithmetic flags; `EIGS_STRICT=1` raises `value` naming `softmax` on a non-finite result (#2444). A list over the element cap raises `limit`. Buffers are exempt. |
| `sqrt` | `sqrt of t` | Element-wise square root; negative input returns NaN and sets `math_flags.invalid` (`EIGS_STRICT=1` raises `value`). Lists nested too deeply raise `value`. |

**`exp`** · `t` → number, list or buffer

```eigenscript fragment
print of (exp of 0.5)
```

**`expm1`** · `t` → number, list or buffer

```eigenscript fragment
print of (expm1 of 0.5)
```

**`leaky_relu`** · `t` → list or buffer

```eigenscript fragment
print of (leaky_relu of [-1, 1])
```

**`log`** · `t` → number, list or buffer

```eigenscript fragment
print of (log of 0.5)
```

**`log10`** · `t` → number, list or buffer

```eigenscript fragment
print of (log10 of 0.5)
```

**`log1p`** · `t` → number, list or buffer

```eigenscript fragment
print of (log1p of 0.5)
```

**`log2`** · `t` → number, list or buffer

```eigenscript fragment
print of (log2 of 0.5)
```

**`log_softmax`** · `t` → list or buffer

```eigenscript fragment
print of (log_softmax of [-1, 1])
```

**`relu`** · `t` → list or buffer

```eigenscript fragment
print of (relu of [-1, 1])
```

**`softmax`** · `t` → list or buffer

```eigenscript fragment
print of (softmax of [-1, 1])
```

**`sqrt`** · `t` → number, list or buffer

```eigenscript fragment
print of (sqrt of 0.5)
```

<!-- api:end -->

### Linear Algebra

<!-- api:begin linear-algebra-matmul -->

| Name | Signature | Description |
|------|-----------|-------------|
| `gather` | `gather of [matrix, indices, dim]` | Infinity and NaN pass through. N5 exact indices (integral floats accepted; fractions raise `value`). Selected list cells retain their numeric kind; buffer elements are floats. Gather one element per row: `out[i] = matrix[i][indices[i]]`. `matrix` may be a nested list or shaped buffer, and `indices` may be a list or buffer; a nested-list `matrix` gives a list and a shaped-buffer `matrix` gives a buffer. A per-row buffer result over the cap raises `limit`. `gather of [vec, i]` on a 1-D tensor returns element `i`. An **out-of-range index raises `index_range`** — in every form, list or buffer (#973/#1093, settled at integration: there is no element there, and `scatter_add` raises on the same index). Per-row selection raises `type_mismatch` with the row index if a selected list element is not a list or the input buffer has only one dimension. An argument that is not a list (`gather of "s"`, a number, `null`, a dict or a bool) raises `type_mismatch` in every state. |
| `matmul` | `matmul of [a, b]` | Matrix multiplication. Two shaped buffers multiply on the flat data and give a buffer; a 1-D left operand gives a 1-D result. Mixed list/buffer operands give a list. Non-finite elements take part in IEEE products and sums (`inf * 0` and an accumulation reaching `inf - inf` give NaN), in the same tiled kernel order with no fused multiply-add. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises a catchable `value` error naming `matmul` on a non-finite result (#971, #2444, R2.2). Kernels may retain raw non-finite values in buffer storage. Indexing and iteration, like `get_at`, refuse stored NaN and infinity with `value` in every `EIGS_STRICT` state (N13). Under `EIGS_STRICT=1` a NaN keeps the first-NaN diagnostic and INVALID flag; the interpreter, JIT and leaf fallback agree on the error source line. A product or copied operand over the cap raises `limit`. |
| `matmul_at` | `matmul_at of [a, b]` | `aᵀ·b` without materialising the transpose: `a` is `(m × k)`, `b` is `(m × n)`, result `(k × n)` — the weight gradient `dW = Xᵀ·dY` of a linear layer. Buffers and nested lists; byte-identical to `matmul` of the explicitly transposed operand (same tiled kernel order, no fused multiply-add). Two 1-D operands give their `(k × n)` outer product. Non-finite elements take part in IEEE products and sums (`inf * 0` gives NaN). With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `arithmetic` on a non-finite result. Shape and type errors follow `matmul` (#973, #2444). A product or copied operand over the cap raises `limit`. |
| `matmul_bt` | `matmul_bt of [a, b]` | `a·bᵀ`: `a` is `(m × k)`, `b` is `(n × k)`, result `(m × n)` — the input gradient `dX = dY·Wᵀ`. A 1-D left operand is a row vector and yields a 1-D result, as for `matmul`. Non-finite elements take part in IEEE products and sums (`inf * 0` gives NaN), in the same tiled kernel order with no fused multiply-add. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `arithmetic` on a non-finite result (#973, #2444). A product or copied operand over the cap raises `limit`. |
| `scatter_add` | `scatter_add of [dst, indices, values]` | IEEE arithmetic applies to cells, including NaN propagation. N5 exact indices (fractions raise `value`). The gradient of `gather`, accumulated **in place** into the buffer `dst` (returned). A shaped `[rows × cols]` dst does `dst[i][indices[i]] += values[i]` per row; a 1-D dst does the flat `dst[indices[j]] += values[j]`. `values` is a buffer, a list of numbers, or one number broadcast to every index; repeats accumulate. Lengths must line up exactly — a non-scalar `values` shorter or longer than `indices`, or a per-row `dst` whose row count differs from the index count, raises `value` rather than truncating (a dropped gradient entry is a silent wrong number). Every index is validated **before** anything is written, so a raise (`index_range`, `value`, or `type_mismatch` for a non-buffer dst / non-numeric index or value) leaves `dst` untouched (#973) |

**`gather`** · `[matrix, indices, dim]` → list or buffer

```eigenscript fragment
print of (gather of [[[1, 2]], [0]])
```

**`matmul`** · `[a, b]` → list or buffer

```eigenscript fragment
print of (matmul of [[[1]], [[2]]])
```

**`matmul_at`** · `[a, b]` → list or buffer

```eigenscript fragment
print of (matmul_at of [[[1]], [[2]]])
```

**`matmul_bt`** · `[a, b]` → list or buffer

```eigenscript fragment
print of (matmul_bt of [[[1]], [[2]]])
```

**`scatter_add`** · `[dst, indices, values]` → buffer

```eigenscript fragment
print of (scatter_add of [buffer of 2, [1], [2.0]])
```

<!-- api:end -->

Buffer arithmetic stops at its first raised kernel result and releases its partial output; later elements are not read (#1417).

### Reductions

`min` and `max` select a value from a flat numeric list or a buffer.
They return a float for a buffer and raise `value` on empty input.
In every mode they can return infinity and propagate NaN from any
position. Neither operation changes `math_flags`.

`list_index_of` returns the first matching zero-based index or `-1`.
`list_contains` returns a bool. Both searches use `==`, so signed zeros
match and NaN never does. All four scan a shaped buffer in flat row-major
order without copying it to a list. As with `sum` and `mean`, passing a
`byte_buffer` raises `type_mismatch`.

<!-- api:begin reductions-mean -->

| Name | Signature | Description |
|------|-----------|-------------|
| `mean` | `mean of t` | IEEE values are accepted. Average of all elements (list, nested list or buffer; an empty buffer or list is `0.0`). A non-number element raises an error naming its zero-based flattened index and type, in either call form; a bool directly in the top-level list raises naming its 1-based position instead (`mean: argument 2 is a bool, which mean does not take there`) (#1649/#2112). Too many elements raise `limit`. Lists nested too deeply raise `value`. |
| `norm` | `norm of t` | IEEE arithmetic applies to cells, including NaN propagation. Euclidean norm of all elements (list, nested list or buffer; an empty buffer or list is `0.0`). A non-number element raises an error naming its flattened index and type. Too many elements raise `limit`. Lists nested too deeply raise `value`. |
| `sum` | `sum of t` | Sum of all elements (list, nested list or buffer). An all-int input returns an exact int and raises `value` on int64 overflow. A float anywhere in a nested input makes the reduction float from the start; buffers produce floats with the same IEEE arithmetic rule as lists. An empty list returns int `0`. A non-number element raises an error naming its zero-based flattened index and type, in either call form; a bool directly in the top-level list raises naming its 1-based position instead (`sum: argument 2 is a bool, which sum does not take there`) (#1649/#2112). Lists nested too deeply raise `value`. |

**`mean`** · `t` → num

```eigenscript fragment
print of (mean of [-1, 1])
```

**`norm`** · `t` → num

```eigenscript fragment
print of (norm of [-1, 1])
```

**`sum`** · `t` → num

```eigenscript fragment
print of (sum of [-1, 1])
```

<!-- api:end -->

### Construction

<!-- api:begin construction-zeros -->

| Name | Signature | Description |
|------|-----------|-------------|
| `random_normal` | `random_normal of [rows, cols, scale]` | Gaussian random float tensor; dimensions follow N5 (integral floats accepted; fractions raise `value`). Dimension refusal precedes the trace-tape boundary |
| `reshape` | `reshape of [buffer, rows, cols]` | Rows/columns follow N5, then the C int range. New numeric buffer with the same data reinterpreted as `rows`×`cols` (requires `rows*cols == count`; `null` otherwise) |
| `shape` | `shape of t` | Return dimensions as a list of exact integers |
| `zeros` | `zeros of n` or `zeros of [rows, cols]` | `zeros of n` returns a **buffer** of `n` zeros (`type of` is `buffer`, `print of` shows `<buffer:n>`); `zeros of [rows, cols]` returns the nested-list 2-D tensor. Breaking change in #1093 — `zeros of n` used to return a list; write `[0 for i in range of n]` if you need that. Counts and dimensions accept exact integers, including integral floats (N5). A negative count or dimension raises `value`. A count, dimension or product above the element cap raises `limit` before allocation, including when the other dimension is zero. Successful allocations charge the sandbox budget. |
| `zeros_like` | `zeros_like of t` | Zero tensor matching `t`'s shape **and container**: a buffer gives a buffer (shape preserved), a list gives a list, a number gives `0.0`. Lists nested too deeply raise `value`. |

**`random_normal`** · `[rows, cols, scale]` → list

```eigenscript fragment
print of (random_normal of [0, 1])
```

**`reshape`** · `[buffer, rows, cols]` → buffer

```eigenscript fragment
print of (reshape of [buffer of 2, 1, 2])
```

**`shape`** · `t` → list

```eigenscript fragment
print of (shape of [-1, 1])
```

**`zeros`** · `n` → list or buffer

```eigenscript fragment
print of (zeros of 4)
```

**`zeros_like`** · `t` → list or buffer

```eigenscript fragment
print of (zeros_like of [-1, 1])
```

<!-- api:end -->

### Persistence

In addition to the [element cap](#tensor-limits), `tensor_save` and
`tensor_load` allow up to 128 MiB of nested-list storage and at most
100,000 rows per matrix, even with zero columns. These limits also apply
to files saved by earlier versions.

<!-- api:begin persistence-tensor_save -->

| Name | Signature | Description |
|------|-----------|-------------|
| `tensor_load` | `tensor_load of "path"` | Infinity and NaN pass through. Load a binary tensor. A zero-column matrix returns one empty list per row. <!-- error-table:tensor_load --><a id="errors-tensor_load"></a>Lines (31 total, 3 states): `io` 9, `limit` 3, `ok` 5, `type_mismatch` 6, `value` 8, nothing written. [Every line](builtin-errors.md#tensor_load).<!-- /error-table --> |
| `tensor_save` | `tensor_save of [tensor, "path"]` | Infinity and NaN pass through. Save a list or buffer tensor to a binary file and answer `true`. Empty tensors round-trip within those limits, including matrices with zero columns. Ragged rows raise `value` before the file is opened. A file that cannot be opened, written or closed raises a catchable `io` error with the system's reason; what was written before the failure is left on disk, as `write_text` leaves it. An over-cap tensor raises a catchable `limit` error before opening the file, including under `EIGS_STRICT=0`. |

**`tensor_load`** · `"path"` → loaded tensor

```eigenscript fragment
define example(path) as:
    return tensor_load of path
```

**`tensor_save`** · `[tensor, "path"]` → boolean

```eigenscript fragment
define example(weights) as:
    return tensor_save of [weights, "weights.bin"]
```

<!-- api:end -->

The values in `scatter_add`, `buf_mix` and `buf_scale_range` are arithmetic
operands. Gains must be finite. Strict mode checks results before writing.
Repeated scatter indices, a values buffer shared with the destination and
overlapping mix windows can read earlier writes. Those writes stand if a
later operation raises. For example, scattering a buffer containing
`[1, 2]` into itself at indices `[1, 0]` produces `[4.0, 3.0]`.

### Gradients & SGD

All three numerical gradient functions accept non-finite parameter cells.
The step and callback loss must be finite. A strict arithmetic trap restores
the perturbed cell before the error reaches the caller.

All three SGD functions update `params` in place and return it. For each
selected pair of cells they compute `p - lr * g` using IEEE arithmetic,
including when either cell holds infinity or NaN. With `EIGS_STRICT` unset
or `0`, they store the result. With `EIGS_STRICT=1`, a non-finite result
raises `value` before any write. The exception is when a later calculation
reads a cell written earlier in the same step. A repeated index, a repeated
row object or a gradient row shared with `params` can then leave a partial
update.

In every mode a boolean learning rate raises `type_mismatch`, a non-finite
rate raises `value`, and `null` selects 0.01. The row and column variants
check the learning rate and indices before computing any updates. They
ignore infinity and NaN outside the selected pairs.

<!-- api:begin gradients-sgd-numerical_grad -->

| Name | Signature | Description |
|------|-----------|-------------|
| `numerical_grad` | `numerical_grad of [loss_fn, params, eps]` | Central finite-difference gradient. `params` is a 1-D/2-D list **or a shaped buffer** (#973: each element is perturbed in place and restored; the gradient comes back with the parameter's shape). O(params) forward passes — the gradient-check oracle for `lib/autograd.eigs`, not a training path. |
| `numerical_grad_cols` | `numerical_grad_cols of [loss_fn, params, cols, eps]` | Gradient for specific columns. Every column index must be in `[0, column_count)`; otherwise raises `index_range` before perturbing any parameter. |
| `numerical_grad_rows` | `numerical_grad_rows of [loss_fn, params, rows, eps]` | Gradient for specific rows. Every row index must be in `[0, row_count)`; otherwise raises `index_range` before perturbing any parameter. |
| `sgd_update` | `sgd_update of [params, grad, lr]` | Update matching list or buffer shapes in place using the SGD rules above. <!-- error-table:sgd_update --><a id="errors-sgd_update"></a>Lines (152 total, 3 states): `type_mismatch` 61, `value` 81, nothing written; `ok` 16, some wrote. [Every line](builtin-errors.md#sgd_update).<!-- /error-table --> |
| `sgd_update_cols` | `sgd_update_cols of [params, grad, cols, lr]` | SGD for specific columns. `params` and `grad` are both lists of rows or both buffers, and a buffer `params` is 2-D. A list with a buffer (either way round), or a 1-D buffer `params`, raises `type_mismatch` naming both kinds (`got a list params and a 2-D buffer grad`), in every strictness state, before the learning rate, the cells or the row shapes are read. A list `params` or `grad` whose elements are not lists raises `type_mismatch` (`expected parameter and gradient matrices with list rows`). `cols` is a list or buffer of indices. A buffer `grad` with too few columns is the index case below. Every column index must exist in both `params` and `grad` (`[0, min(params_cols, grad_cols))`); otherwise raises `index_range` before any update. Apply the SGD arithmetic rules above only to selected columns, across rows present in both matrices. |
| `sgd_update_rows` | `sgd_update_rows of [params, grad, rows, lr]` | SGD for specific rows. `params` and `grad` are both lists of rows or both buffers, and a buffer `params` is 2-D. A list with a buffer (either way round), or a 1-D buffer `params`, raises `type_mismatch` naming both kinds (`got a list params and a 2-D buffer grad`), in every strictness state, before the learning rate, the cells or the row shapes are read. A list `params` or `grad` whose elements are not lists raises `type_mismatch` (`expected parameter and gradient matrices with list rows`). `rows` is a list or buffer of indices. A buffer `grad` with too few rows is the index case below. Every row index must exist in both `params` and `grad` (`[0, min(params_rows, grad_rows))`); otherwise raises `index_range` before any update. Apply the SGD arithmetic rules above only to selected rows, across columns present in both rows. |

**`numerical_grad`** · `[loss_fn, params, eps]` → list or buffer

```eigenscript fragment
p is [1.0]
define loss(_) as:
    return p[0] * p[0]
print of (numerical_grad of [loss, p, 0.001])
```

**`numerical_grad_cols`** · `[loss_fn, params, cols, eps]` → list or buffer

```eigenscript fragment
p is [[1.0]]
define loss(_) as:
    return p[0][0] * p[0][0]
print of (numerical_grad_cols of [loss, p, [0], 0.001])
```

**`numerical_grad_rows`** · `[loss_fn, params, rows, eps]` → list or buffer

```eigenscript fragment
p is [[1.0]]
define loss(_) as:
    return p[0][0] * p[0][0]
print of (numerical_grad_rows of [loss, p, [0], 0.001])
```

**`sgd_update`** · `[params, grad, lr]` → list or buffer

```eigenscript fragment
print of (sgd_update of [[1.0], [0.1], 0.01])
```

**`sgd_update_cols`** · `[params, grad, cols, lr]` → list or buffer

```eigenscript fragment
print of (sgd_update_cols of [[[1.0]], [[0.1]], [0], 0.01])
```

**`sgd_update_rows`** · `[params, grad, rows, lr]` → list or buffer

```eigenscript fragment
print of (sgd_update_rows of [[[1.0]], [[0.1]], [0], 0.01])
```

<!-- api:end -->

## Tokenizer Introspection

<!-- api:begin tokenizer-introspection-token_name -->

| Name | Signature | Description |
|------|-----------|-------------|
| `token_name` | `token_name of id` | Return token type name by ID (`"?"` for an unknown id). Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). |

**`token_name`** · `id` → str

```eigenscript fragment
print of (token_name of 65)
```

<!-- api:end -->

## Optional: Network Extension (TCP sockets)

Requires a `make server` build (`EIGENSCRIPT_EXT_NET=1`; not in the default
release). Raw TCP sockets whose every nondeterministic outcome — accepted
connections, received bytes, bytes-sent counts, dial results,
kernel-assigned ports — rides the trace tape: a session recorded under
`EIGS_TRACE` replays byte-identically under `EIGS_REPLAY` with **no
network present** (the replay run performs zero socket syscalls). See
[TRACE.md](TRACE.md).

<!-- api:begin optional-network-extension-tcp-sockets-net_listen -->

| Name | Signature | Description |
|------|-----------|-------------|
| `net_accept` | `net_accept of listener` / `net_accept of [listener, timeout_ms]` | connection handle, or `null` on timeout |
| `net_close` | `net_close of handle` | `null`; idempotent |
| `net_dial` | `net_dial of [host, port]` / `net_dial of [host, port, timeout_ms]` | connection handle, or `null` (refused / unresolvable / timeout) |
| `net_listen` | `net_listen of port` | listener handle, or `null` (bind failed). Port `0` = kernel-assigned ephemeral port |
| `net_port` | `net_port of listener` | the locally bound port (the kernel's pick for port 0), or `null` |
| `net_recv` | `net_recv of [conn, max_bytes]` / `net_recv of [conn, max_bytes, timeout_ms]` | buffer of byte values (empty buffer = connection over), or `null` on timeout. `max_bytes` is clamped to 8192 per call — loop to drain; decode text with `str_from_bytes` |
| `net_send` | `net_send of [conn, data]` — `data` is a string, buffer, or byte list | bytes sent, or `-1` (peer gone / bad handle) |

**`net_accept`** · `listener` → connection handle or null

```eigenscript fragment
define example(listener) as:
    return net_accept of [listener, 1000]
```

**`net_close`** · `handle` → close status

```eigenscript fragment
define example(connection) as:
    return net_close of connection
```

**`net_dial`** · `[host, port]` → connection handle or null

```eigenscript fragment
define example(host) as:
    return net_dial of [host, 8080, 1000]
```

**`net_listen`** · `port` → listener handle or null

```eigenscript fragment
define example() as:
    return net_listen of 8080
```

**`net_port`** · `listener` → number or null

```eigenscript fragment
define example(listener) as:
    return net_port of listener
```

**`net_recv`** · `[conn, max_bytes]` → buffer or null

```eigenscript fragment
define example(connection) as:
    return net_recv of [connection, 1024, 1000]
```

**`net_send`** · `[conn, data]` → number or null

```eigenscript fragment
define example(connection) as:
    return net_send of [connection, "hello"]
```

<!-- api:end -->

Environment failures are *values* (`null` / `-1` / empty buffer), never
raises, so every outcome lands on the tape and a `catch` cannot desync
replay; argument-shape mistakes (wrong type or arity) raise
deterministically. A single-threaded program can be both ends of a
connection: on loopback, `net_dial` completes against the listen
backlog before `net_accept` runs (see `examples/net_echo.eigs`).
Sockets left open at exit are closed by the runtime's handle-table
drain. UDP is not yet exposed.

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

## Optional: HTTP Extension

A listener keeps `SO_REUSEADDR` for restarts and never requests port sharing.
With `PORT` unset, `http_serve of 0` prints
`EigenScript HTTP server listening on ADDRESS:PORT` with the actual numeric
address and kernel-selected port. After `http_early_bind` the same socket
continues serving and the line reads
`EigenScript HTTP server accepting on pre-bound ADDRESS:PORT`.

The embedded HTTP server is available in both server profiles.

**Choosing a method (#2371).** Both route registrations require an HTTP
method recognized by llhttp, spelled in uppercase. An invalid method raises
`value` and the message names it. The server tries an exact route first,
including an explicit `HEAD` or `OPTIONS` route. Otherwise `HEAD` uses
`GET` and suppresses the body. Only `GET` and `HEAD` can serve static files.
An authenticated route excludes the path from static lookup for every method,
including ASCII case variants. Explicit routes remain case-sensitive. With
only an authenticated `POST` at a file path, `GET` and `HEAD` return 405
and automatic `OPTIONS` lists `OPTIONS, POST`.

For a known path, a method mismatch returns 405 with
`{"error": "method_not_allowed"}` without running auth, route code or file
lookup. Automatic `OPTIONS` returns 204. Both send the same `Allow` header,
listing the exact routes' methods, `GET` for an eligible static prefix, `HEAD`
wherever there is `GET`, and `OPTIONS`, sorted and joined with a comma and
space. A configured CORS preflight uses that list for
`Access-Control-Allow-Methods`. Other responses retain the default
`GET, POST, OPTIONS`. An unknown path returns 404 even for `OPTIONS`.
`OPTIONS *` returns 204 without `Allow`. No `HEAD` response has a body.

**How a request is read (#2370).** The server reads every request through
llhttp (release v9.4.4, the HTTP/1.1 parser of Node's `http`, vendored unchanged
under `src/vendor/llhttp/`) in its strict mode, and serves a request only when
the parser has found it complete. This includes liveness probes during
`http_early_bind`, with a one-second deadline for the complete request.
Capacity shedding and draining pending clients at handoff or shutdown can
return 503 without waiting for a complete message. A route then reads exactly what the parser
framed: `http_request_headers` is the head from the first byte of the request
line through the empty line (CR and LF bytes before the request line are
skipped and are not part of it), `http_request_header` reads its fields, and
`http_request_body` is the body: the bytes a `Content-Length` announced, or the
data of a chunked body's chunks joined, **decoded**: chunk sizes, chunk
extensions and trailer fields are not in it, and a trailer field is not a field
of the head. A `CONNECT` has no body: its route reads an empty one, whatever the
head announces. Bytes after the request are never read as a request; the server
answers one request on a connection and closes it. An upgrade request is served
as an ordinary request; the server never changes protocol.

Request and answer bodies preserve every byte, including NUL.

**What the server refuses.** Before any route, auth source or static file, with
the headers `http_response_header` registered, and the connection closed:

| Status | When |
|---|---|
| `431` | the head's count would pass the head's limit (below) |
| `400` | the parser reports an error: a malformed request line, method, target or version; a line with no colon, whitespace before a colon, a folded line, a lone CR or LF inside a line, a control byte, LF alone as a line end; two `Content-Length` lines, or one that is not a plain number; `Content-Length` with `Transfer-Encoding`; a `Transfer-Encoding` whose last coding is not `chunked`; a malformed chunked body |
| `505` | the opening bytes of HTTP/2; a head the parser accepts whose version is not 1.0 or 1.1 |
| `400` | a head the parser accepts whose protocol's name is not `HTTP` |
| `400` | more than one `Host` field, names ignoring ASCII case: `too many Host headers` |
| `400` | a `Host` value containing a byte outside ASCII letters, digits and `!$%&'()*+,-.:;=[]_~`, after trimming spaces and tabs at its ends: `malformed Host header` |
| `400` | HTTP/1.1 with no `Host` field, except `CONNECT`: `missing required Host header` |
| `501` | a head the parser accepts whose `Transfer-Encoding` lines, joined by commas, cut at the commas and trimmed, are not the one element `chunked` (`gzip, chunked`) |
| `413` | an announced `Content-Length` over `EIGS_HTTP_MAX_BODY`, or chunk sizes announced so far adding up to more than it |
| `400` | the client stops sending before the request is complete |
| `408` | a time limit passes before the request is complete |

When more than one applies, the one whose byte comes first; a refusal is sent
when its byte has been read, without waiting for the rest of the request. A
connection on which nothing is sent gets no answer.

The three `Host` refusals have the reason above as their `text/plain` body.
They follow Go's `net/http`: an empty `Host:` and an HTTP/1.0 request with no
`Host` are accepted. A host value is checked by bytes, not structure, so
`h:99999x` is accepted too. The checks run at the end of the head before any
body is awaited; `Host` fields in trailers do not count as head fields.

**The head's limit** is 65,536 bytes by default; `EIGS_HTTP_MAX_HEAD` sets
another using the numeric HTTP limit rule below: one to ten ASCII decimal
digits from 1 to 2147483647, unset or empty for the default, and `value` for
any other value. One count per request is held against it: every byte of the
head from the first byte the client sent through the empty line (CR and LF before the
request line included), and of a chunked body the chunk extensions whole, the
trailer fields with their line ends, and the hex digits of a size line past its
sixteenth. A body announced with `Content-Length` adds nothing to it. A count of
exactly the limit is served.

**Numeric HTTP limit rule.** `EIGS_HTTP_MAX_BODY`,
`EIGS_HTTP_MAX_BODY_TOTAL`, `EIGS_HTTP_MAX_HEAD`, `EIGS_HTTP_MAX_CONN_PER_IP`,
`EIGS_HTTP_HEADER_TIMEOUT`, `EIGS_HTTP_HEADER_MIN_RATE`,
`EIGS_HTTP_SHARED_MAX_BYTES` and `EIGS_HTTP_FETCH_MAX_BODY` use one rule:
unset or empty uses the default; otherwise the entire value must be one to
ten ASCII decimal digits from 1 to 2147483647. `EIGS_HTTP_MAX_CONN_PER_IP`
and `EIGS_HTTP_HEADER_MIN_RATE` also accept zero to disable their limits.
Signs, whitespace, fractions, exponents, hexadecimal prefixes, units,
overlong text and out-of-range numbers raise `value`, naming the variable and
the rule. `http_early_bind` and `http_serve` check the server limits and shared
store limit before binding a port. Each `shared_*` call also checks
`EIGS_HTTP_SHARED_MAX_BYTES`; each `http_fetch` and `http_post` call checks
`EIGS_HTTP_FETCH_MAX_BODY` after its replay seam, recording an invalid value
as that call's error. Replay raises the recorded error without reading the
live environment.

**Request limits (DoS bounds).** Each request body is capped by
`EIGS_HTTP_MAX_BODY` (default 16 MiB; an over-cap body gets `413`, an over-limit
head `431`). What the server holds for one request is its head and its body;
the bytes of a chunked body that are not data are read and dropped. Because that per-request cap times the concurrent-
connection cap is still a large aggregate, the server also bounds what *all*
connections hold at once with `EIGS_HTTP_MAX_BODY_TOTAL` (default 128 MiB), so
that concurrency × per-request size cannot exhaust host memory. A connection is
charged against it for the room it has taken: the 16,384 bytes it reads into
(charged when the connection starts), a room for its head and a room for its
body. A room starts at 1,024 bytes and doubles whenever the bytes held and one
more byte no longer fit in it; the room for a body is cut at the body's limit
and one byte, and the room for a head at the head's limit and one byte where
that is more than 1,024. If a room would exceed the remaining budget, the server
answers `503`. If even the initial read buffer cannot fit, the worker sends
a bodyless `503` before reading a method or allocating that buffer. After
answering, it releases the head and body before draining any remaining input.
Only the 16,384-byte buffer stays charged through the close.

**Slow-loris bounds.** The server is thread-per-connection with a global cap of
256 workers, so slow clients that each hold a worker are a denial-of-service
axis. Three controls bound it:

- `EIGS_HTTP_MAX_CONN_PER_IP` (default 48) — the maximum concurrent connections
  from a single source IP; further connections from that address get `503`, so
  one source can't hold all 256 slots. **Set to `0` when deploying behind a
  reverse proxy** — every connection then carries the proxy's address, and a
  nonzero cap would throttle the proxy to N; do the per-IP limiting at the proxy
  instead (the recommended posture for a directly-exposed server).
- `EIGS_HTTP_HEADER_TIMEOUT` (default 10s) — a request's headers must arrive
  within this window (separate from, and shorter than, the 30s total-request
  deadline that must accommodate a large body); otherwise `408`. A request that
  is not complete when 5 seconds pass without a byte, or 30 seconds in all, is
  also answered `408`.
- `EIGS_HTTP_HEADER_MIN_RATE` (default 256 bytes/sec, `0` disables) — after a
  short grace period the header phase must sustain at least this byte rate, so a
  byte-per-second trickle is dropped (`408`) in a couple of seconds instead of
  holding a worker until the deadline.

<!-- api:begin optional-http-extension-http_route -->

| Name | Signature | Description |
|------|-----------|-------------|
| `http_cors` | `http_cors of origin` | Set the allowed origin. Pass null to disable cross-origin access. |
| `http_early_bind` | `http_early_bind of port`, `http_early_bind of null`, or `http_early_bind of [port, "/livez"]` | Bind/listen before initialization. `null` defaults to 5000. A nonempty `PORT` environment override wins only when its entire value is one to five ASCII decimal digits from 1 to 65535; unset or empty keeps the script's port, and any other value raises `value` naming `PORT` before binding. During init the same parser checks each request. A complete non-liveness request receives **503 Service Unavailable** with `Retry-After: 1`; never a fake 200 for arbitrary paths. Only an explicitly supplied liveness path answers GET/HEAD with 200, `text/plain`, body `OK` (HEAD has no body), by exact request-target match, including any query string. The path must start with `/` and contain no whitespace, CR, LF or NUL; invalid paths raise. The two scalar spellings configure no liveness path. Init-window capacity is the same number as the serving connection cap (`HTTP_MAX_CONCURRENT_CONNS`, 256): an idle or slow client cannot delay any other in-flight answer, a newcomer past that cap is accepted and answered a bodyless 503 (Content-Length 0, identical on the wire for every method including HEAD) immediately, and an incomplete request gets 408 at the 1 s deadline. Init-window replies (liveness 200, init 503, capacity shed, handoff/teardown drain) are best-effort to a peer that is not reading: the responder never waits on a client. Once `http_serve` takes over, normal routing applies even to that path (404 unless registered) |
| `http_fetch` | `http_fetch of request` | Follow redirects except HTTPS downgrades by default and return `{status, headers, body, url}`. See [Outbound HTTP](#outbound-http) for the request, validation, limits and catchable errors (#2375) |
| `http_post` | `http_post of [url, headers, body]` | POST through the same exchange as `http_fetch`, returning only the body. Pass `""` for no caller headers, or a JSON object or flat alternating array as text. After the compatibility checks on the argument list and URL, non-empty malformed JSON raises `value`. The `http_fetch` header rules apply directly, so CR or LF in a header name or value raises `value`. JSON integer header values within int64 retain every digit (N14, B6). See [Outbound HTTP](#outbound-http) for compatibility and errors |
| `http_request_body` | `http_request_body of null` | Return the complete request body as text (decoded data for a chunked body, empty for `CONNECT`). NUL bytes are preserved. Outside the answering thread, including the main program outside a route and threads spawned by a route, raises `value`: `http_request_body: no request is being answered`. |
| `http_request_header` | `http_request_header of name` | Return a list of this request's values for the whole ASCII case-insensitive header name, in field order, or `[]` when absent. `name` must be a string of 1–64 bytes of RFC 7230 token characters; a non-string raises `type_mismatch`, an invalid name raises `value`. No spelling is reserved. Values lose only spaces and tabs at their ends; their other bytes are kept. Only CR LF ends a line. The server refuses malformed fields and continuations before routing. The request line and body are never fields. Outside the answering thread, including a thread spawned by a route, raises `value`: `http_request_header: no request is being answered`. Works in called functions, cooperative tasks and route auth source. Each returned list is recorded on the tape (#2373) |
| `http_request_headers` | `http_request_headers of null` | Return the head the parser framed: the request line and header lines through the empty line, without the body, from the first byte of the request line (CR and LF bytes before it are skipped and are not part of it). A request is served only with a complete head (#2370). Outside the answering thread, including the main program outside a route and threads spawned by a route, raises `value`: `http_request_headers: no request is being answered`. |
| `http_respond` | `http_respond of response` | Set this request's optional status, headers and cookies; returns `null`. The body stays the code route's final value. See [Per-worker code routes](#per-worker-code-routes) for validation, merging and response order (#2351) |
| `http_response_header` | `http_response_header of [name, value]` | Register before `http_serve`, including before or after `http_early_bind`; returns `"response header registered"`. Both arguments must be strings. Name: RFC 7230 token, **1–64 bytes**. Value: **0–1024 bytes**, visible ASCII, space or tab only; **no CR/LF/NUL**. Runtime-owned and runtime-emitted names (`Content-Length`, `Content-Type`, `Transfer-Encoding`, `Connection`, `Cache-Control`, `Retry-After`, `Allow`, `Access-Control-Allow-Origin`, `Access-Control-Allow-Methods`, `Access-Control-Allow-Headers`) are refused case-insensitively. An existing name is **replaced case-insensitively**, including at capacity; at most **16** distinct headers. Every violation raises a loud error naming the builtin and rule; a rejected registration prevents `http_serve` from starting even if caught. Registered headers accompany **every** response: routes (string/file/code/authed), static files, HEAD, OPTIONS, errors, load shedding, init 503s and optional liveness 200s. Registration leaves Content-Type, Content-Length, status and body bytes unchanged. A code route may replace a registered header's value for its own response with `http_respond`; the registered spelling and position stay fixed. Registration is deterministic configuration and adds no tape records |
| `http_route` | `http_route of [method, path, body]` or `[method, path, "code", source]` | Register a route. Paths must be nonempty and begin with `/`, without `?`, `#`, a byte at or below 0x20, or 0x7F. Empty segments (`//`) and complete dot segments (`.`, `..`, or their case-insensitive `%2e` spellings) raise `value`, naming the path and reason; a refused call registers nothing. Segments split only at `/`. `/` and one trailing slash stay legal: `/a` and `/a/` are distinct routes. Matching drops the query and compares path bytes literally, including dot and empty segments, without percent-decoding or redirecting to a cleaned path. `body` is a literal response body, **not** a callback — passing a function raises (#877); use the `code` form for per-request logic. Register before `http_serve`: once serving it raises, including from a `code` route (#1140). The documented operation can report `value`. |
| `http_route_authed` | `http_route_authed of [method, path, body]` or `[method, path, "code", source]` | Register authenticated route. Paths must be nonempty and begin with `/`, without `?`, `#`, a byte at or below 0x20, or 0x7F. Empty segments (`//`) and complete dot segments (`.`, `..`, or their case-insensitive `%2e` spellings) raise `value`, naming the path and reason; a refused call registers nothing. Segments split only at `/`. `/` and one trailing slash stay legal: `/a` and `/a/` are distinct routes. Matching drops the query and compares path bytes literally, including dot and empty segments, without percent-decoding or redirecting to a cleaned path. Auth source published via `shared_set of ["require_auth", "<source>"]`. Register before `http_serve`: once serving it raises, including from a `code` route (#1140). The documented operation can report `value`. |
| `http_serve` | `http_serve of port` | Start blocking HTTP server on an exact integer port in 0..65535 (integral floats convert). |
| `http_session_id` | `http_session_id of null` | Get current session ID. Outside the answering thread, including the main program outside a route and threads spawned by a route, raises `value`: `http_session_id: no request is being answered`. |
| `http_static` | `http_static of [prefix, directory]` | Add a static folder, confined to `directory` by opening each component relative to its parent descriptor. A `.` or `..` segment or a symlink below the root returns 404. A prefix begins with `/` and names one or more path segments; trailing slashes are dropped. Empty, root-only or relative prefixes raise `value`. `http_static` raises `value` for any prefix containing a byte outside printable ASCII, a space, `?`, `#`, a backslash, a double quote, an angle bracket, a caret, a backtick or a brace. Use the spelling the client sends, such as `/caf%C3%A9` for `/café`. After trailing slashes are dropped, empty segments (`//`) and complete dot segments (`.`, `..`, or their case-insensitive `%2e` spellings) also raise `value`, naming the prefix and segment; a refused call registers nothing. Segments split only at `/`; other dotted names such as `/a.b`, `/..a`, `/a..` and `/...` remain legal. Matching drops the query and compares the prefix with the path bytes as received, including dot and empty segments, without percent-decoding or redirecting to a cleaned path. Authenticated routes block static fallback for all methods and ASCII case variants. For eligible paths, file lookup resolves the suffix under its directory. At most 16 prefixes; a duplicate after normalization raises `value`, the 17th raises `limit`. The longest prefix matching at a segment boundary serves the path, with no fallback on a missing file. Register before `http_serve`: once serving it raises, including from a `code` route (#1140) |

**`http_cors`** · `origin` → string

```eigenscript fragment
define example() as:
    return http_cors of "https://example.org"
```

**`http_early_bind`** · `port` → string

```eigenscript fragment
define example() as:
    return http_early_bind of [8080, "/livez"]
```

**`http_fetch`** · `request` → dictionary

```eigenscript fragment
define example(url) as:
    return http_fetch of {"url": url}
```

**`http_post`** · `[url, headers, body]` → response body

```eigenscript fragment
define example(url) as:
    return http_post of [url, "{}", "{}"]
```

**`http_request_body`** · `null` → string

```eigenscript fragment
define example() as:
    return http_request_body of null
```

**`http_request_header`** · `name` → string or null

```eigenscript fragment
define example() as:
    return http_request_header of "Content-Type"
```

**`http_request_headers`** · `null` → string

```eigenscript fragment
define example() as:
    return http_request_headers of null
```

**`http_respond`** · `response` → response

```eigenscript fragment
define example() as:
    return http_respond of {"status": 201}
```

**`http_response_header`** · `[name, value]` → string

```eigenscript fragment
define example() as:
    return http_response_header of ["Content-Type", "text/plain"]
```

**`http_route`** · `[method, path, body]` → route

```eigenscript fragment
define example() as:
    return http_route of ["GET", "/ready", "ready"]
```

**`http_route_authed`** · `[method, path, body]` → route

```eigenscript fragment
define example() as:
    return http_route_authed of ["GET", "/ready", "ready"]
```

**`http_serve`** · `port` → server status

```eigenscript fragment
define example() as:
    return http_serve of 8080
```

**`http_session_id`** · `null` → string

```eigenscript fragment
define example() as:
    return http_session_id of null
```

**`http_static`** · `[prefix, directory]` → string

```eigenscript fragment
define example() as:
    return http_static of ["/assets", "public"]
```

<!-- api:end -->

### Outbound HTTP

`http_fetch of request` takes a dict with only these keys. An explicit `null`
is a wrong type, even for an optional key.

| Key | Type | Default and rule |
|-----|------|------------------|
| `url` | String | Required; lower-case `http://` or `https://`, with every byte visible ASCII (`0x21`–`0x7E`) |
| `method` | String | `"GET"`; exactly `GET`, `HEAD`, `POST`, `PUT`, `PATCH` or `DELETE` |
| `headers` | Dict of string values | `{}`; names, values and total size follow the rules below |
| `body` | String | `""`; sent unchanged; a nonempty body with GET or HEAD raises `value` |
| `redirect` | String | `"follow"` (default), `"follow-insecure"`, `"manual"` or `"error"` |
| `timeout` | Int or float | `15` seconds; finite and in `0.001`–`300`, inclusive |

The URL authority runs from the scheme to the next `/`, `?` or `#`, or the
end. It must be nonempty and contain only ASCII letters, digits, `.`, `-`,
`_`, `:`, `[` and `]`. Credentials and backslashes in the authority are
refused. The path and query are sent byte for byte, including dot segments,
braces, brackets and percent signs. A target that begins with a query or is
empty gets a leading `/`; the fragment is omitted.

Both clients follow 301, 302, 303, 307 and 308 by default.
An HTTPS to HTTP redirect raises `io` before the cleartext hop unless
`http_fetch` explicitly enables it with `"redirect": "follow-insecure"`
or returns the first response in manual mode.
The opt-in can send the body and custom headers in cleartext.
Other statuses,
including 300 and 304 with `Location`, are answers in every mode.
`"manual"` returns the first response. `"error"` raises `io` for any of
the five statuses, even without `Location`. In either follow mode a missing
`Location` leaves the response as the answer. The library resolves relative
locations against the current URL. The same URL rules apply at every hop.
Multiple locations are ambiguous and refused. The client follows at most
20 redirects. Each hop has its own body and header limits.

A 301 or 302 after POST, or a 303 after any method except HEAD, sends GET
with an empty body and drops `Content-Type`, `Content-Encoding`,
`Content-Language` and `Content-Location`. Otherwise the method, body and
content headers stay unchanged. From the first change of scheme, host or
port, the client omits `Authorization`, `Proxy-Authorization`, `Cookie` and
a caller's `Host` for the rest of the call, even on return to the original
origin. Each subsequent Host comes from its URL. Other caller headers go
to every destination. Use `"manual"` to check each destination first.

A header name is an RFC 7230 token of 1–64 bytes. A value contains visible
ASCII, spaces and tabs, with no leading or trailing space or tab; it may
be empty. Names that differ only in ASCII case raise `value`.
`Content-Length`, `Transfer-Encoding` and `Expect` are reserved, in any
case: the exchange frames the body itself. `Connection`, `Keep-Alive`,
`Proxy-Connection`, `TE` and `Upgrade` are reserved too, in any case and with
any value, because the connection is the runtime's: it makes one connection
for each hop, closes it when the hop ends, and writes the `Connection` line
itself. A name that only begins or ends with a reserved name, such as
`Connection-Id` or `X-Connection`, is an ordinary header. Each caller line counts `name length + value length + 4`, even for
an empty value. The total may be at most 65,536 bytes. Names and values are
never shortened. Redirects omit only the fields described above.

Caller headers retain their spelling and dict order, except that a caller's
Host is the first line. When the caller did not give that name, the exchange
adds Host from the URL, `User-Agent: EigenScript/<version>` and `Accept: */*`.
It adds Content-Length for POST, PUT and PATCH (including `0` for an empty
body), and for DELETE only with a nonempty body. GET and HEAD have none.
Every request carries `Connection: close` exactly once (RFC 9112, section
9.3). The exchange hands that line to the library as the last of its lines,
and where it stands is the library's (from release 8.16.0 the library writes
that line itself); with curl 8.5.0, 8.14.1 and 8.18.0 it arrives as the last
header line. For a direct request there is no implicit Content-Type, Expect,
Authorization or Cookie. No compression is requested or undone. Chunked
transfer framing is removed, while the body's other bytes remain unchanged.

The result has exactly four keys:

| Key | Value |
|-----|-------|
| `url` | String giving the URL that produced the final answer |
| `status` | Int: the final response's status; 4xx and 5xx are ordinary answers |
| `headers` | Dict of lower-case names in their first-arrival order; values lose only surrounding spaces/tabs; repeated values join with `", "` in arrival order |
| `body` | String: the complete body; empty for HEAD and final status 204 or 304, regardless of announced length |

Interim-response headers and chunked trailers are excluded from the result.
`Set-Cookie` values join like other headers, so they cannot be split again
reliably. HTTP violations not named here follow the loaded library's result
or error. An answer is complete only after the empty line ending a final
response's header block, and which block is final is the library's: at that
empty line it reports the block's status (`CURLINFO_RESPONSE_CODE`), and a
block at 200 or more is the final one. An interim response, a 101 and a
proxy's answer to `CONNECT` (for which the library reports 0) are not. The
first line of each block up to the final one is that block's status line, and
the status it says is read from it as well: the line begins with the bytes
`HTTP/`, and the first run of spaces or tabs in it is followed by three digits
and no fourth. A final block whose status line does not say the status the
library reports raises `the answer ended early`, whatever arrives after it, so
the status of an answer is always one its status line says. (The library
alone reports 200 for `http/1.1 404 Not Found` and for `HTTP/2.0 404 Not
Found`; both raise.) Every line after the final block is a trailer line,
whatever it begins with. A truncated block and a 101 upgrade raise; no call
returns part of an answer.

Every error is catchable by `try`. Argument-only errors happen before the
tape or library is consulted and before a request is sent. Their messages
begin `http_fetch: ` and name the broken rule. All other messages are exact:

| Failure | Kind | Message |
|---------|------|---------|
| Wrong argument/key value type | `type_mismatch` | Names the required type |
| Unknown key, missing URL, invalid URL/method/header/body/timeout/redirect rule | `value` | Names the rule; NaN and infinity are invalid timeouts |
| Request headers exceed 65,536 bytes | `limit` | Names the request-header limit |
| Malformed `EIGS_HTTP_FETCH_MAX_BODY` | `value` | `http_fetch: EIGS_HTTP_FETCH_MAX_BODY must be 1 to 10 decimal digits from 1 to 2147483647` |
| Library or a required function cannot be loaded | `io` | `http_fetch: could not load the curl library` |
| Host lookup failed | `io` | `http_fetch: could not resolve the host (curl error 6)` |
| Connection failed | `io` | `http_fetch: could not connect (curl error 7)` |
| More than 20 redirects | `limit` | `http_fetch: more than 20 redirects` |
| Redirect in error mode | `io` | `http_fetch: the answer is a redirect and redirect is "error"` |
| Invalid redirect target | `io` | `http_fetch: a redirect leads to a URL this call cannot fetch` |
| Whole-call time limit expired | `io` | `http_fetch: timed out (curl error 28)` |
| Early end (curl 18, 52 or 56, or success without a complete final header block, or a final status line that does not say the library's status) | `io` | `http_fetch: the answer ended early` |
| Another library failure, including a refused option | `io` | `http_fetch: curl failed (curl error N)` |
| Answer headers exceed their limit | `limit` | `http_fetch: the answer's headers are longer than 65536 bytes` |
| Answer has more header lines than its limit | `limit` | `http_fetch: the answer has more than 4096 header lines` |
| Answer body exceeds its limit | `limit` | `http_fetch: the answer's body is longer than N bytes (EIGS_HTTP_FETCH_MAX_BODY)` |


Here N is the library's error number or the configured body limit, as
appropriate. Examples of other library errors include an invalid port (3),
a NUL in a response header (8 with curl 8), an unsupported option (48), an
untrusted certificate (60) and an unusable certificate file (77). Messages
contain no URL, request-header value or body. Every option's return code is
checked; a refused option raises before sending anything.

The limits are:

- **Time:** the supplied seconds round up to whole milliseconds for the
  entire chain, including name lookup, connect, send and read at each hop. A library
  built with a synchronous name resolver cannot interrupt that lookup at
  the limit; major distribution libraries resolve on a separate thread.
- **Answer body:** 16,777,216 bytes by default, counted after chunk framing
  is removed. `EIGS_HTTP_FETCH_MAX_BODY` follows the numeric HTTP limit rule:
  unset or empty uses the default; otherwise its entire value must be one to
  ten ASCII decimal digits from 1 to 2147483647. A signed, spaced, overlong
  or out-of-range value raises `value`, naming the variable and rule, on each
  `http_fetch` or `http_post` call. This environment error is recorded on the
  tape and replay raises it without reading the current variable. The first
  byte beyond the limit raises immediately, even if the stream never ends.
  Announced lengths alone do not count, including for HEAD. The setting is
  sampled once safely from any thread; a cached invalid setting raises on
  every call.
- **Answer headers:** 65,536 bytes per hop, including interim
  fields and trailers. Each complete header line counts its CR LF; status
  lines and empty block-ending lines do not count. A never-ended line is
  left to the library's early-end, timeout or line-size error. The first
  line that exceeds the total raises.
- **Answer header lines:** 4,096 lines across the same responses (interim
  responses, the final one, trailers, and a proxy's answer to `CONNECT`);
  status lines and empty lines do not count. The 4,097th line raises. When
  one line takes both header counts past their limits, the byte limit is
  the one reported. A status line is the first line the library hands over
  for a block (the exchange's first line, or the line after an empty line),
  up to the final response's block; any other line, whatever it begins with,
  is a header line and counts against both limits. The lines after the final
  block are trailer lines: they count, and they are never in the result.
- **Request headers:** 65,536 bytes, counted as described above.

An earlier library error wins over a limit not yet crossed.

The curl library has limits of its own on an answer's headers. From release
8.3.0 it allows 300 KB of header bytes in one transfer, and it counts status
lines, which the runtime's 65,536 bytes do not; an exchange whose status
lines reach that size ends with curl error 56, reported as
`http_fetch: the answer ended early`. From release 8.14.0 it refuses a
transfer with more than 5,000 header lines (curl error 100), counted over the
same responses with no status line, no empty line and no folded continuation
line. The runtime's 4,096 lines stand below that, so for an answer without
folded lines the number of header lines decides the same way on every
release. A folded continuation line (which a server must not send) is a line
of its own to the runtime up to release 8.17; from 8.18.0 the library joins it
to the line before it and hands over one line, so an answer that passes the
limit only by its folded lines is refused by the older releases and returned
by the newer.

Both builtins load the curl shared library once, safely from any thread,
and share the same exchange. No curl program is started, and one worker's
exchange does not serialize other workers' exchanges. The call opens no
file for writing except the library's key log when `SSLKEYLOGFILE` asks
for one, as described below.
Linux tries `libcurl.so.4`, then `libcurl.so`; macOS tries `libcurl.4.dylib`,
then `libcurl.dylib`. There is no build-time header or link dependency.
The **nightly / macos-latest full suite** job builds the HTTP profile, runs
its socket and client tests and prints the loaded release as **HTTP_FETCH_LIBCURL**.
The oldest curl release providing every function and option used is 7.42.0
(`CURLOPT_PATH_AS_IS`). A missing library/function raises the load error;
an option refused by the loaded library raises its curl error before sending.
No curl configuration file or `.netrc` is read, wherever HOME, CURL_HOME or
XDG_CONFIG_HOME points. Certificates and host names are always verified.

Certificate environment settings are read once, safely across threads.
Nonempty `CURL_CA_BUNDLE` selects the CA file and suppresses the other two
settings. Otherwise nonempty `SSL_CERT_FILE` selects the file and nonempty
`SSL_CERT_DIR` selects the CA folder; both may be passed together. With no
setting, the library's trust store applies. The library decides which file
or folder certificates it uses. Its proxy environment behavior also applies:
with curl 8.5.0, `http_proxy`, `all_proxy` and `ALL_PROXY` apply to an HTTP
URL; `HTTP_PROXY` does not. The library's `CURLOPT_PROXY` documentation
describes its other scheme/proxy and `no_proxy` settings. Through an HTTP
proxy, the library sends an absolute HTTP URL and adds
`Proxy-Connection: Keep-Alive` alongside the runtime's `Connection: close`.
The runtime still closes the connection after the hop.

The library and its TLS library also read `SSLKEYLOGFILE` and `OPENSSL_CONF`;
the runtime neither sets nor clears them. With curl 8.5.0 and OpenSSL 3.0.13,
a nonempty `SSLKEYLOGFILE` naming an openable file causes initialization to
open it for appending, creating it if absent, and TLS connections write their
secrets there. An unset or empty value, or a path that cannot be opened,
creates nothing and does not affect the call. `OPENSSL_CONF` names the TLS
library's configuration file, read when that library first initializes.
Neither setting is an option of a call. Replay loads no curl library and
therefore does not create a key log.

Those libraries read other environment variables of their own. On this
machine these include `OPENSSL_FORCE_FIPS_MODE`,
`OPENSSL_FIPS_MODE_SWITCH_PATH`, `OPENSSL_ia32cap`, names beginning with
`GNUTLS_`, `NETTLE_` and `P11_KIT_`, and the C library's `HOSTALIASES`,
`LOCALDOMAIN` and `RES_OPTIONS`. Some can make a call fail or send it to
another host. `GNUTLS_DEBUG_LEVEL`, `NETTLE_FAT_VERBOSE` and `P11_KIT_DEBUG`
can have those libraries write diagnostics to the process's standard error.
The runtime leaves all these variables untouched; none is an option of a
call. HOME, CURL_HOME, XDG_CONFIG_HOME and TMPDIR do not select an HTTP
request configuration or a request-body file.

`http_post of [url, headers, body]` starts with POST, refuses HTTPS downgrades and has a
15-second timeout, returning only the body whatever the status. Its header
argument accepts the empty string `""` for no caller headers. Otherwise it
must be text that decodes to a JSON object or a flat alternating array.
Non-empty text that fails to parse as JSON raises `value`, including
whitespace-only text and trailing junk after a JSON value. Names and values
are converted with `str` (keeping exact int64 digits) and validated by the
same rules as `http_fetch`. A CR or LF in either raises `value` before any
request or tape record. Duplicate JSON object keys keep the
first place and last value. A flat array with an odd number of items raises
`value`; another parsed shape or a non-string header/body argument raises
`type_mismatch`. Absent a caller Content-Type, each POST adds
`Content-Type: application/x-www-form-urlencoded`.

For compatibility, a non-list argument or a list shorter than three items
returns and records `""`. So does a URL that is not a string beginning
`http://` or `https://`; these checks happen before header/body validation.
Additional list items raise `type_mismatch` in every `EIGS_STRICT` state.
Other URL/header/type refusals write no record.
Attempt errors use the same kinds and messages with `http_post: ` in place
of `http_fetch: `, including errors raised while decoding its JSON headers text.

An attempted call records one answer or error for the entire chain. Replay
returns the answer or raises the same kind/message before loading the
library, opening a socket or creating a file. See [Trace & Replay](TRACE.md).

### Per-worker code routes

A route declared as `[method, path, "code", source]` evaluates `source`
in a fresh worker `EigsState` on every request — stdlib + the
request-scoped HTTP builtins (`http_request_body`, `http_session_id`,
`http_request_header`, `http_request_headers`, `http_fetch`, `http_post`, `http_respond`, and the `shared_*` family below)
are available; **startup-scope globals are not**. The final
expression's value is sent as the response body; an uncaught error
answers **500** with the generic body `{"error": "internal error"}`
instead of a 200 (#1140). The message itself goes only to the server's
stderr, since it can carry paths or values a client must not see. An
`exit` inside the route is not an error and does not produce a 500. Per-worker isolation
means concurrent requests don't race on script state and mutations
don't leak across requests; cross-worker state goes through the
shared store. With the database extension, a successful startup `db_connect`
also lets each worker borrow that state’s idle PostgreSQL session for one call.
Calling `db_connect` in a route creates a private worker session instead.

The same 500 rule covers cooperative tasks started by the route: a task whose
uncaught error is re-raised by `task_join`, a detached task that fails, and a
joinable task that finishes with an uncaught error but is never joined all
fail the request. Catching the error raised by `task_join` observes it, so a
route that recovers may still succeed. A failing request discards status,
headers, and cookies previously set by `http_respond`, including settings made
by the task (#2366).
An explicit `exit` in the route retains precedence over any such retained task
error and answers exactly as the same route would without that task.

Before sending a code-route response, the request drains all unjoined `spawn`
workers as at program exit. A running worker delays the response. A worker that
dies with an uncaught error answers the generic 500 and discards
`http_respond` state; catching its `thread_join` error observes it. Explicit
`exit` retains precedence (#2622).

`http_respond of response` sets only the response currently being answered
on this thread. `response` is a dict with only these optional keys:

| Key | Value |
|-----|-------|
| `status` | Number representing an exact integer from 200 through 599; integral floats such as `404.0` convert as ports do |
| `headers` | Dict of header names to string values |
| `cookies` | List of strings, each sent after `Set-Cookie: ` |

A name is an RFC 7230 token of 1–64 bytes. A value may be empty and contains
only visible ASCII, spaces and tabs, with no space or tab at either end.
Cookies follow that value rule and must be nonempty. There is no separate
per-value size cap. `Content-Length`, `Transfer-Encoding`, `Connection` and
`Set-Cookie` are refused as header names, ignoring case; cookies use the list.
Two names in one call that differ only in case are refused. Wrong types,
including explicit `null` for a key, raise `type_mismatch`; other broken rules
raise `value`. A failed call changes nothing. The headers and cookies currently
set, including lines suppressed for 204/304, may total at most 65,536 bytes,
counting each `name: value` and its CR LF. Passing this limit raises `limit`
and also changes nothing.

Several calls merge: the last status wins; a header replaces its previous
value case-insensitively while keeping its first spelling and position; and
cookies append in call order. Calls in functions and cooperative tasks on the
route's thread count until evaluation ends. Calls in the main program or a
spawned thread raise `value` with exactly
`http_respond: no request is being answered`.

A successful code route writes its status (default 200), Content-Type and
Content-Length, Cache-Control, the configured CORS lines, Connection, registered
headers, additional route headers, then cookies, in that order. Route values
replace matching default, CORS and registered header values without duplicating
the lines. A registered name retains its registered spelling. Content-Type
defaults to `application/json` for bodies beginning with `{` or `[` and
`text/plain` otherwise; Cache-Control defaults to `no-cache`. Additional route
headers keep the order and spelling of their first call. The status line
carries the standard reason phrase for 200, 201, 202, 204, 301, 302, 303, 304,
307, 308, 400, 401, 403, 404, 405, 408, 409, 410, 413, 415, 422, 429, 431, 500,
502, 503 and 504. Any other status has an empty phrase, and the space after
the status number stays (`HTTP/1.1 299 `).

HEAD has the GET status and headers with no body. With 204 or 304 there is no
body, Content-Type or Content-Length. A route's 204 uses the usual route CORS
methods (`GET, POST, OPTIONS`) and adds no automatic Allow line. A route can
set its own Allow header. An uncaught raise drops everything set and answers
the existing generic 500; `exit` keeps what was set. Auth-source settings are
dropped before an auth refusal (the existing 401) or the route's evaluation.
Response settings never cross requests. A route that makes no call, fixed-body
and file routes, static files, OPTIONS and errors before route evaluation keep
their existing bytes. `http_respond` reads no external input and writes no tape
record. It is unavailable inside `sandbox_run`, as other HTTP builtins are.

### Shared store: cross-worker key/value primitive

JSON-serialized map living on the `EigsHttpServer`, mutex-guarded.
Values cross worker boundaries by being encoded on write and re-parsed
on read into a value owned by the caller's state. Function values
can't be stored (encoded as `null` per `json_encode`). A cyclic or
over-deep value can't be stored either — `shared_set` rejects it and
`json_encode` raises, rather than the crash that used to take the whole
server down with it. Total bytes are bounded by
`EIGS_HTTP_SHARED_MAX_BYTES` (default 64 MiB). It follows the numeric HTTP
limit rule: unset or empty uses the default; otherwise its entire value must
be one to ten ASCII decimal digits from 1 to 2147483647. Every `shared_*`
call raises `value`, naming the variable and rule, if the setting sampled
once at first use is invalid. Sampling is safe from any thread, and every
caller receives its own error.
`shared_set` and `shared_incr` also raise catchable `value` errors if a write
would exceed the cap. The error names the builtin, the cap in bytes, and the
total bytes the store would hold after the write. These refusals leave both
the entries and byte accounting unchanged.

The server's main thread, request threads, cooperative `task_spawn` tasks,
and OS threads made by `spawn` all reach the same store. A spawned OS thread
inherits the store reached by the thread that spawned it, including when a
route starts the thread and returns without joining it. HTTP builds initialize
the store for top-level scripts even before a listener exists. Spawn inherits
only this store: `http_route`, `http_route_authed`, `http_static`, `http_cors`,
`http_response_header`, `http_early_bind` and `http_serve` raise catchable
`value` errors for valid arguments in spawned OS threads before accessing
server configuration.
Request-local request and response state is not inherited. `http_request_body`,
`http_session_id`, `http_request_headers` and `http_request_header` raise
catchable `value` errors when no request is being answered on the calling
thread. Called functions, cooperative tasks and route auth source on the
answering thread see its request; outbound HTTP remains available in spawned threads.

Argument checks precede store access. An internal no-store guard raises `value`
for HTTP-enabled C hosts that register only request builtins on an attached
thread without wiring its store context. This is a defensive host boundary;
ordinary scripts always have a store and do not reach that guard.

<!-- api:begin shared-store-cross-worker-key-value-primitive-shared_set -->

| Name | Signature | Description |
|------|-----------|-------------|
| `shared_clear` | `shared_clear of null` | Drop all entries. An unexpected argument raises `type_mismatch` without clearing the store. |
| `shared_delete` | `shared_delete of key` | Remove key; return integer `1` if removed, `0` if absent. |
| `shared_get` | `shared_get of key` | Return stored value (re-parsed) or `null` if absent. |
| `shared_has` | `shared_has of key` | Return `true` if key present, else `false`. |
| `shared_incr` | `shared_incr of [key, delta]` | Atomic single-lock read-modify-write. Missing key treated as int `0`. Two ints produce an exact int; a float operand produces a float. Int64 overflow raises `value` without changing the counter. Returns the new value. An existing non-numeric value raises `type_mismatch`; exceeding the byte cap raises `value`. Both leave the store unchanged. |
| `shared_keys` | `shared_keys of null` | Return list of keys. |
| `shared_set` | `shared_set of [key, value]` | Store `value` (JSON-encoded); return `null` on success. Over byte cap raises `value` without mutation. |
| `shared_size` | `shared_size of null` | Return current integer key count. An unexpected argument raises `type_mismatch`. |

**`shared_clear`** · `null` → null

```eigenscript fragment
define example() as:
    return shared_clear of null
```

**`shared_delete`** · `key` → number

```eigenscript fragment
define example() as:
    return shared_delete of "key"
```

**`shared_get`** · `key` → stored value or null

```eigenscript fragment
define example() as:
    return shared_get of "key"
```

**`shared_has`** · `key` → boolean

```eigenscript fragment
define example() as:
    return shared_has of "key"
```

**`shared_incr`** · `[key, delta]` → number

```eigenscript fragment
define example() as:
    return shared_incr of ["key", 1]
```

**`shared_keys`** · `null` → list

```eigenscript fragment
define example() as:
    return shared_keys of null
```

**`shared_set`** · `[key, value]` → null

```eigenscript fragment
define example() as:
    return shared_set of ["key", 1]
```

**`shared_size`** · `null` → number

```eigenscript fragment
define example() as:
    return shared_size of null
```

<!-- api:end -->

Individual op atomicity is guaranteed by the mutex. For
read-modify-write atomicity use `shared_incr`; `shared_get`+`shared_set`
sequences can lose updates under concurrent writers.

### Authenticated routes (`http_route_authed`)

The auth source resolves from `shared_get of "require_auth"` first.
When that key holds a string, the worker tokenizes/parses/compiles/
executes it on every authed request in a fresh env layered on the
worker global. Empty `value_to_string` result allows the request; any
non-empty result becomes the `401 Unauthorized` response body
verbatim. Hosts publish a session table or token-validity flag via
`shared_set` and write the auth check as a small script that consults
it. Re-evaluation happens per request, so flipping the shared state
takes effect immediately.

If the `require_auth` key is absent, the worker falls back to a
`require_auth` *function* in the global env (legacy path; default
worker envs don't populate it).

## Graphics (SDL2) Extension

Compiled into the hosted release (`make`). It dynamically loads libSDL2 at
first use, so no SDL2 headers or link-time SDL dependency are needed.

<!-- api:begin graphics-sdl2-extension-gfx_open -->

| Name | Signature | Description |
|------|-----------|-------------|
| `gfx_blend_mode` | `gfx_blend_mode of "add"` | Set the mode for subsequent primitive and texture draws. Each window opens in `"alpha"` mode (source-over). `"add"` adds the source colour scaled by alpha to the destination, clamping at 255. `"none"` copies the source. An unknown mode raises `value`. |
| `gfx_circle` | `gfx_circle of [cx, cy, radius, r, g, b]` or `[..., a]` | Filled circle; clip continuous spans to visible rows and columns before rounding, so a huge radius does work bounded by the drawable area |
| `gfx_clear` | `gfx_clear of [r, g, b]` / `gfx_clear of null` | Clear backbuffer to color; channels clamp to 0..255, then round half away from zero. `null` clears to black |
| `gfx_clip` | `gfx_clip of [x, y, w, h]` / `gfx_clip of null` | Intersect the continuous clip rectangle with the drawable area, then round; `null` clears it |
| `gfx_close` | `gfx_close of null` | Destroy window and quit SDL |
| `gfx_delay` | `gfx_delay of ms` | Sleep for continuous milliseconds, rounded half away from zero. A rounded delay outside 0..4294967295 raises `value`. |
| `gfx_driver` | `gfx_driver of null` | Return the SDL video driver name for the current window, such as "x11", "wayland", "dummy" or "offscreen". Return `null` without an open window or if SDL cannot report a name. Replay returns the recorded result. |
| `gfx_fb` | `gfx_fb of [buf, w, h, x, y, scale]` | Blit a palette buffer; `w` and `h` require exact integers in the C `int` range. The continuous destination is clipped before rounding and retains the original source-pixel mapping |
| `gfx_font_close` | `gfx_font_close of font` | Release a font and its bytes. Returns `null`. A closed handle raises `value` on use, including another close. |
| `gfx_font_open` | `gfx_font_open of [path, pixels]` | Open a TrueType file at an exact integer size of 1 to 65535 pixels per em. Returns an opaque string handle. An unreadable file or missing SDL2_ttf raises `io`. Invalid font data or a size outside the allowed integers raises `value`. |
| `gfx_image_capture` | `gfx_image_capture of [x, y, width, height]` | Copy a rectangle of the current back buffer before present into a new texture. The entire integer rectangle must be inside the drawable. |
| `gfx_image_draw` | `gfx_image_draw of [image, x, y, width, height, alpha, degrees]` | Scale to the destination and rotate clockwise around its centre. Integer x and y are in −65536..65536. Alpha rounds and clamps to 0..255 and modulates per-pixel alpha. Uses the active blend mode. |
| `gfx_image_free` | `gfx_image_free of image` | Release the texture. Reusing a closed handle raises `value`. |
| `gfx_image_load` | `gfx_image_load of path` | Load a PNG from traced bytes using dynamically loaded libpng 1.6. Returns an opaque texture handle. A missing decoder or unreadable file raises `io`. Invalid PNG data or dimensions above 4096 raise `value`. |
| `gfx_image_size` | `gfx_image_size of image` | Return integer pixel dimensions `[width, height]`. |
| `gfx_line` | `gfx_line of [x1, y1, x2, y2, r, g, b]` or `[..., a]` | Line segment; clip with Liang-Barsky in float space, then round |
| `gfx_open` | `gfx_open of [number width, number height, string title]` | Returns `true` when SDL creates a window and renderer, even if no display is reachable. Check `gfx_driver of null` for "dummy" or "offscreen" before waiting for user input. Returns `false` if libSDL2 is unavailable or setup fails. Continuous sizes round half away from zero. A rounded size outside the C int range raises `value`. A non-numeric size raises in every `EIGS_STRICT` state. |
| `gfx_point` | `gfx_point of [x, y, r, g, b]` or `[..., a]` | Single pixel; an outside point draws nothing, and a surviving coordinate rounds half away from zero |
| `gfx_poll` | `gfx_poll of null` | Return next event as dict (`quit`, `keydown`, `keyup`, `mousemove`, `mousedown`, `mouseup`, `wheel`, `resize`), or null. Key, mouse, and wheel events carry `shift`/`ctrl`/`alt` (bools); event coordinates, dimensions, scancodes and button codes are ints. Wheel `x`/`y` are scroll deltas |
| `gfx_polygon` | `gfx_polygon of [vertices, r, g, b]` or `[..., a]` | Fill a path of finite `[x, y]` pairs. The last vertex connects to the first. Concave and self-intersecting paths use the even–odd rule. Fewer than three vertices draw nothing. Alpha defaults to 255. Drawing requires `SDL_RenderGeometry` (SDL 2.0.18 or later). A missing symbol raises `io`. |
| `gfx_present` | `gfx_present of null` | Flip backbuffer to screen |
| `gfx_read` | `gfx_read of [x, y]` | Read back one rendered pixel as integer channels `[r, g, b]`; coordinates round half away from zero and an outside point returns null — the render-decode oracle primitive (#823). Reads the current back buffer: call after drawing, **before** `gfx_present`. Null with no window or a failed read. Nondeterministic input (font raster, driver), so it records/replays on the trace tape |
| `gfx_rect` | `gfx_rect of [x, y, w, h, r, g, b]` or `[..., a]` | Filled rectangle; intersect the whole rectangle with the drawable area in float space, then round |
| `gfx_rrect` | `gfx_rrect of [x, y, w, h, radius, r, g, b]` or `[..., a]` | Filled rounded rectangle; clip continuous spans to the drawable area, then round. Radius clamps to half the smaller dimension; `radius 0` = plain rect |
| `gfx_text` | `gfx_text of [x, y, text, r, g, b]` or `[..., scale]` or `[..., font]` | Text. Proportional antialiased TTF when libSDL2_ttf + a font are available (#593); the 5x7 bitmap font otherwise — see the font note below the table |
| `gfx_text_height` | `gfx_text_height of scale?` or `of font` | Integer pixel line height under the active text renderer: TTF font height when active, `7 * scale` in bitmap mode. Scale rounds half away from zero; a rounded scale outside the C int range raises `value`. |
| `gfx_text_ink` | `gfx_text_ink of "text"`, `gfx_text_ink of [text, scale]`, or `gfx_text_ink of [text, scale, x, y]` (a font handle can replace either scale) | Pixel bounds `[left, top, right, bottom]` for nonzero glyph coverage before colour blending, at drawing origin `(x, y)`. The right and bottom edges are exclusive. The default origin is `(0, 0)`. Scale defaults to 1 and values below 1 use 1. Text with no ink, including an empty string, returns `[0, 0, 0, 0]` at any origin. An edge outside the int64 range raises `value`. |
| `gfx_text_width` | `gfx_text_width of [text, scale?]`, `of [text, font]` or `of "text"` | Integer pixel width under the active text renderer: TTF metrics when active, `len * 6 * scale` in bitmap mode. Scale rounds half away from zero; a rounded scale outside the C int range raises `value`. Works before `gfx_open`. |
| `gfx_ticks` | `gfx_ticks of null` | Milliseconds since `SDL_Init`, as an int; int `0` before SDL is loaded |
| `gfx_title` | `gfx_title of "text"` | Update window title |
| `ppu_render_frame` | `ppu_render_frame of [mem_buf, fb_buf]` | Render Game Boy backgrounds, windows and sprites from a `byte_buffer` or numeric `buffer` of at least 65536 exact bytes into a numeric `buffer` of at least 23040 pixels |

**`gfx_blend_mode`** · `"add"` → null

```eigenscript fragment
define example() as:
    return gfx_blend_mode of "add"
```

**`gfx_circle`** · `[cx, cy, radius, r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_circle of [30, 30, 10, 255, 0, 0]
```

**`gfx_clear`** · `[r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_clear of null
```

**`gfx_clip`** · `[x, y, w, h]` → null

```eigenscript fragment
define example() as:
    return gfx_clip of null
```

**`gfx_close`** · `null` → null

```eigenscript fragment
define example() as:
    return gfx_close of null
```

**`gfx_delay`** · `ms` → null

```eigenscript fragment
define example() as:
    return gfx_delay of 16
```

**`gfx_driver`** · `null` → string or null

```eigenscript fragment
print of (gfx_driver of null)
```

**`gfx_fb`** · `[buf, w, h, x, y, scale]` → null

```eigenscript fragment
define example(pixels) as:
    return gfx_fb of [pixels, 16, 16, 0, 0, 2]
```

**`gfx_font_close`** · `font` → null

```eigenscript fragment
define example(font) as:
    return gfx_font_close of font
```

**`gfx_font_open`** · `[path, pixels]` → font handle

```eigenscript fragment
define example(path) as:
    return gfx_font_open of [path, 16]
```

**`gfx_image_capture`** · `[x, y, width, height]` → image handle

```eigenscript fragment
define example() as:
    return gfx_image_capture of [0, 0, 32, 32]
```

**`gfx_image_draw`** · `[image, x, y, width, height, alpha, degrees]` → null

```eigenscript fragment
define example(image) as:
    return gfx_image_draw of [image, 0, 0, 32, 32, 255, 0]
```

**`gfx_image_free`** · `image` → null

```eigenscript fragment
define example(image) as:
    return gfx_image_free of image
```

**`gfx_image_load`** · `path` → image handle

```eigenscript fragment
define example(path) as:
    return gfx_image_load of path
```

**`gfx_image_size`** · `image` → width and height

```eigenscript fragment
define example(image) as:
    return gfx_image_size of image
```

**`gfx_line`** · `[x1, y1, x2, y2, r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_line of [0, 0, 30, 30, 255, 0, 0]
```

**`gfx_open`** · `[number width, number height, string title]` → boolean

```eigenscript fragment
define example() as:
    return gfx_open of [640, 480, "Example"]
```

**`gfx_point`** · `[x, y, r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_point of [5, 5, 255, 255, 255]
```

**`gfx_poll`** · `null` → event or null

```eigenscript fragment
define example() as:
    return gfx_poll of null
```

**`gfx_polygon`** · `[vertices, r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_polygon of [[[0, 0], [10, 0], [5, 5]], 255, 0, 0]
```

**`gfx_present`** · `null` → null

```eigenscript fragment
define example() as:
    return gfx_present of null
```

**`gfx_read`** · `[x, y]` → list

```eigenscript fragment
define example() as:
    return gfx_read of [5, 5]
```

**`gfx_rect`** · `[x, y, w, h, r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_rect of [0, 0, 30, 30, 255, 0, 0]
```

**`gfx_rrect`** · `[x, y, w, h, radius, r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_rrect of [0, 0, 30, 30, 5, 255, 0, 0]
```

**`gfx_text`** · `[x, y, text, r, g, b]` → null

```eigenscript fragment
define example() as:
    return gfx_text of [4, 4, "Hello", 255, 255, 255]
```

**`gfx_text_height`** · `scale?` → num

```eigenscript fragment
print of (gfx_text_height of 1)
```

**`gfx_text_ink`** · `"text"` → list

```eigenscript fragment
print of (gfx_text_ink of ["Hello", 1, 0, 0])
```

**`gfx_text_width`** · `[text, scale?]` → num

```eigenscript fragment
print of (gfx_text_width of ["Hello", 1])
```

**`gfx_ticks`** · `null` → num

```eigenscript fragment
print of (gfx_ticks of null)
```

**`gfx_title`** · `"text"` → null

```eigenscript fragment
define example() as:
    return gfx_title of "Example"
```

**`ppu_render_frame`** · `[mem_buf, fb_buf]` → null

```eigenscript fragment
define example(memory, pixels) as:
    return ppu_render_frame of [memory, pixels]
```

<!-- api:end -->

**Continuous geometry and colour (Q7).** Drawing coordinates, dimensions,
scale and colour channels accept ints or floats. Shapes are clipped as a whole
against the drawable area in float space before half-away-from-zero rounding;
an empty intersection draws nothing. Colour channels clamp to 0..255 before
rounding. The optional alpha channel follows the same rule and defaults to 255.
Nonfinite numeric inputs raise `value` in every `EIGS_STRICT` state. Bitmap text
clips each glyph cell, including scales too large for the TTF integer size API. Fractional drawing scales also use this continuous bitmap-cell path.

**Wrong-typed and wrong-arity arguments (#1007).** Argument guards raise
`type_mismatch` with `EIGS_STRICT` unset, `EIGS_STRICT=0` or
`EIGS_STRICT=1`, before mutation, I/O or tape records. Numeric conversion
failures retain their separate `value` errors.
Fixed-shape lists reject surplus outer elements. Scalar overloads, genuinely
variadic arguments and documented defaults retain their meanings. A builtin
that takes no argument, such as `gfx_close`, accepts only `null` or `[]`
and raises `type_mismatch` for every other value.

`tools/strict_shape_contract.py` inventories fixed-shape and exempt surfaces.
Its reviewed body pins cover whole-argument helpers as well as wrappers.
A valid call with no open window or unavailable device keeps its documented
answer; absence of a device is separate from an argument type error.

**Explicit fonts.** Open a handle before or after `gfx_open`. It selects the
same face and pixel size for measurement and drawing, independent of
`EIGS_GFX_FONT`. For example, measure with `gfx_text_width of ["Hi", font]`,
then draw with `gfx_text of [x, y, "Hi", 255, 255, 255, font]`. Multiple
handles can be open at once. `gfx_close` releases all open fonts.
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

`gfx_font_open` uses the traced `read_bytes_buf` reader and its default
file size limit. Replay uses the recorded bytes even if the file has been
deleted. Rendering and measurement still require the SDL2_ttf runtime.

**Default text rendering and fonts (#593).** `gfx_text` lazily loads
`libSDL2_ttf-2.0.so.0` on first use and renders proportional antialiased
text (`TTF_RenderUTF8_Blended`) when both the library and a font file are
present and the drawing scale is an integer supported by its size API. Font selection: the `EIGS_GFX_FONT` environment variable
(absolute path to a `.ttf`) wins; when it is set but unreadable the
runtime warns once and stays on the bitmap font (a nonexistent path is
the deterministic off-switch). Otherwise a short list of common system
fonts is probed (DejaVu Sans, Liberation Sans, Noto Sans under
`/usr/share/fonts/truetype/`). Without SDL2_ttf or a font, `gfx_text`
renders through the built-in 5x7 bitmap font exactly as before — the
fallback is load-bearing (CI containers may have neither). Layout code
uses `gfx_text_width` for the advance and `gfx_text_height` for line spacing.
Use `gfx_text_ink of [text, scale, x, y]` to test a clip at the drawing
position. For example, if the returned `bottom` is 14, the last painted row
is 13 and a clip ending at pixel edge 14 preserves that row. Supplying
the numeric origin coordinates together lets the runtime round each edge
as it does when drawing, including for a fractional bitmap scale or
position. Measurement works before `gfx_open` and includes ink outside the
window and current clip. Drawing and measuring with the default font raise
`io` during replay because font discovery reads host files. Use an explicit
handle for replayable text.

## EigenStore

EigenStore stores record dicts in named collections. A nonempty string `_id`
field supplies an explicit record key; otherwise `store_put` generates one.

<!-- api:begin eigenstore-store_open -->

| Name | Signature | Description |
|------|-----------|-------------|
| `store_close` | `store_close of handle` | Flush and release the handle. Return `null` on success, raise `io` on failure or `value` for an invalid or closed handle. |
| `store_collections` | `store_collections of handle` | Return collection names for the exact handle. The documented operation can report `value`. |
| `store_count` | `store_count of [handle, collection]` | Return the integer live-record count (zero for an unknown collection). The documented operation can report `value`. |
| `store_delete` | `store_delete of [handle, collection, key]` | Delete the record and return `true`, or `false` when absent. Numeric keys follow the same rule as `store_get`. Raises `value` for an invalid handle and `io` on a write or flush failure. |
| `store_drop` | `store_drop of [handle, collection]` | Drop a collection; return whether it existed. Raises `value` for an invalid handle and `io` on a write or flush failure. |
| `store_get` | `store_get of [handle, collection, key]` | Return the record dict, or `null` for an absent key. Numeric keys convert exactly to int64 and use their full decimal digits. The documented operation can report `value`. |
| `store_open` | `store_open of path` | Open or create a store and return a handle dict with integer id/generation fields. An open or initialization failure raises `io`. |
| `store_put` | `store_put of [handle, collection, record]` | Write a record dict, add its `_id` field, and return the string key. Int64 fields are stored exactly. Raises `value` for an invalid handle or a non-string collection name and `io` on a write or flush failure. |
| `store_query` | `store_query of [handle, collection]` | Return the collection's records as a list of dicts. The documented operation can report `value`. |
| `store_update` | `store_update of [handle, collection, key, record]` | Replace the record and return `true`, or `false` when absent. Numeric keys follow the same rule as `store_get`. An oversized or non-dict replacement leaves the old record intact. Raises `value` for an invalid handle and `io` on a write or flush failure. |

**`store_close`** · `handle` → null

```eigenscript fragment
define example(db) as:
    return store_close of db
```

**`store_collections`** · `handle` → list

```eigenscript fragment
define example(db) as:
    return store_collections of db
```

**`store_count`** · `[handle, collection]` → number

```eigenscript fragment
define example(db) as:
    return store_count of [db, "notes"]
```

**`store_delete`** · `[handle, collection, key]` → boolean

```eigenscript fragment
define example(db) as:
    return store_delete of [db, "notes", "a"]
```

**`store_drop`** · `[handle, collection]` → boolean

```eigenscript fragment
define example(db) as:
    return store_drop of [db, "notes"]
```

**`store_get`** · `[handle, collection, key]` → record or null

```eigenscript fragment
define example(db) as:
    return store_get of [db, "notes", "a"]
```

**`store_open`** · `path` → dictionary

```eigenscript fragment
define example(path) as:
    return store_open of path
```

**`store_put`** · `[handle, collection, record]` → string

```eigenscript fragment
define example(db) as:
    return store_put of [db, "notes", {"title": "Hello"}]
```

**`store_query`** · `[handle, collection]` → list

```eigenscript fragment
define example(db) as:
    return store_query of [db, "notes"]
```

**`store_update`** · `[handle, collection, key, record]` → boolean

```eigenscript fragment
define example(db) as:
    return store_update of [db, "notes", "a", {"title": "Revised"}]
```

<!-- api:end -->

Store handles carry integer `_store_id` and `_store_gen` fields. Every store operation requires exact, in-range integer handle fields; integral floats convert, while fractional, non-finite or out-of-range numeric fields raise `value` before store access (R1.6f-D1). `store_count` returns an integer.

A failed store write, flush or close raises `io` with the path and system
error. Another process can reopen the store and read the state from the last
successful call. Later writes and `store_close` on that handle raise the first
error again. Even a failed `store_close` releases the handle, so closing it
again raises `value`. If the runtime closes a store at exit and the close
fails, it prints one line to stderr. The CLI exits 1 unless the program
requested a status with `exit of N`.

Use one writer at a time. If the file size has changed since a handle last
read or committed its page count, the next mutation raises `io` before
writing. Reopen the store to load the current catalog. Rollback covers a
reported I/O failure while the process is running. Power loss or a second
failure during restoration can still leave the file damaged.

`store_get`, `store_delete`, and `store_update` accept string keys or exact
int64 numeric keys. Integral floats convert; fractional or out-of-range floats
raise `value` before lookup or mutation. Numeric keys retain all int64 digits.
Stored decimal integer text within int64 decodes as an int; a decimal point or
exponent selects a float. Buffer payloads remain floats. The writer preserves the decimal point
for integral floats, so `3.0` reads back as a float even after reopening the store.

An invalid, closed, or stale store handle raises `value`. For a complete
example, see [stored records](SPEC.md#stored-records).

## Optional: Database Extension

A successful `db_connect` owns one connection per interpreter state until
replacement or teardown. An HTTP worker without its own connection borrows
the startup state’s connection for each query or command under an exclusive
lock. A loan raises `io` while the owner has an open or failed transaction.
Before each loan, `DISCARD ALL` clears session state and checks the
connection. A failed check gets one reconnect attempt. If the database
remains unavailable the call raises `io`. A statement already sent is never
retried because it may have committed. Open transactions are rolled back
on return, then `DISCARD ALL` clears settings such as `SET ROLE` before
the owner can use the session. Use a private worker connection for transactions spanning calls
or to keep session settings. Replay refuses all database operations.

The PostgreSQL client requires the server-db profile and libpq.

<!-- api:begin optional-database-extension-db_connect -->

| Name | Signature | Description |
|------|-----------|-------------|
| `db_connect` | `db_connect of null` | Connect via `DATABASE_URL`. The returned JSON reports the connection status, including any connection error. |
| `db_execute` | `db_execute of sql` or `db_execute of [sql, p1, p2]` | Execute command with optional params; returns `"ok"` |
| `db_query_json` | `db_query_json of sql` or `db_query_json of [sql, p1, p2]` | Execute query, return all rows as a JSON array of objects, each value typed by its SQL type; integer columns retain exact int64 digits |
| `db_query_value` | `db_query_value of sql` or `db_query_value of [sql, p1, p2]` | Execute query, return row 0 col 0 typed by its SQL type: exact int64 for integer columns, float for finite real columns; `null` for SQL NULL, `""` for no rows |

**`db_connect`** · `null` → string

```eigenscript fragment
define example() as:
    return db_connect of null
```

**`db_execute`** · `sql` → string

```eigenscript fragment
define example() as:
    return db_execute of "CREATE TABLE notes (id INTEGER)"
```

**`db_query_json`** · `sql` → string

```eigenscript fragment
define example() as:
    return db_query_json of "SELECT 1"
```

**`db_query_value`** · `sql` → string

```eigenscript fragment
define example() as:
    return db_query_value of "SELECT 1"
```

<!-- api:end -->

`DATABASE_URL` accepts libpq connection URIs (`postgresql://` or `postgres://`)
and keyword/value strings such as `host=/tmp/pg dbname=app`. libpq parses the
string without a fixed-length copy. `connect_timeout=3` is supplied only when
the string has no `connect_timeout`; an explicit value is preserved in either
form. Invalid connection syntax returns the `error` status with libpq's message,
as a refused connection does.

### Failures raise (#888)

`db_connect` is the only one that reports by return value — it hands back
`{"status": ...}` so a program can probe for a database without a `try`.
Every other db builtin **raises** a catchable `io` error when the statement
fails or there is no connection, carrying libpq's own first line
(`ERROR:  relation "orders" does not exist`). A genuinely empty result is
still `[]` / `""`, and only that.

They used to return `[]` / `""` for a syntax error, a missing table, a
revoked permission *and* an empty table alike, so a reporting script kept
printing "0 rows" forever after a schema change and a migration that did
nothing looked healthy in CI.

The release build (`make build`) omits db bindings, so resolving the db name
below raises a catchable `value` error naming the database capability
and the server-db profile before evaluating call arguments. The db build (`make server-db`) raises a catchable
`io` error when there is no connection (`db: not connected — call db_connect
first`). Both paths are a failure of the query, so the executed example
prints only the prefix — `e.message` depends on the compiled profile,
depending on which binary you run it on, and pinning either one here would
document the other build's absence.

```eigenscript
try:
    rows is json_decode of (db_query_json of "SELECT * FROM orders")
catch e:
    print of "query failed"
```
```output
query failed
```

### SQL types survive the trip (#887)

Values carry their column's SQL type rather than arriving as strings:

| SQL type | Arrives as | Note |
|---|---|---|
| NULL (any column type) | `null` | Distinct from `""` — checked before the type |
| `boolean` | `true` / `false` → `true` / `false` (bool) | `if row.is_admin:` means what it reads as |
| `smallint`, `integer`, `bigint`, `oid` | int | Exact across the full SQL type's range, including `bigint` beyond 2^53 |
| `real`, `double precision` | number | `NaN`/`Infinity` arrive as strings; JSON has no literal for them |
| `numeric` | **string** | Deliberate — see below |
| everything else | string | text, date, uuid, json, … unchanged |

The mapping is a function of the column's SQL type alone, never of the
row's value: a column that decoded as a number for row 1 and a string for
row 100 would break `row.n + 1` on data rather than on schema.

**`numeric` stays a string.** It is PostgreSQL's arbitrary-precision decimal
— the money type — and neither int64 nor binary float can hold every
`numeric(38,10)` value exactly. Preserving the digits
is the safe default; `SELECT amount::float8` is the one-token opt-in to a
number when approximate is fine. Note `avg()` and `sum(numeric)` return
`numeric`, so those want the cast; `count(*)` and `sum(integer)` return
`bigint` and arrive as ints.

**Integer columns preserve every int64 digit.** `db_query_value` returns an
int directly, and `db_query_json` writes the exact decimal digits so that
`json_decode` returns an int. This includes both int64 boundaries and values
such as `9007199254740993`; no cast to text is needed to preserve an integer
key. Numeric parameters also bind ints as exact digits.

Before this, every value was a string: SQL `false` arrived as `"f"`, which
is a non-empty string and therefore **truthy**, so `if row.is_admin:` passed
for a non-admin; NULL and `''` were both `""`; and `9 > 10` was true because
`'9' > '1'`.

## Concurrency

<!-- api:begin concurrency-spawn -->

| Name | Signature | Description |
|------|-----------|-------------|
| `channel` | `channel of capacity` | Create a bounded FIFO channel. A non-negative integer selects the exact capacity, with `0` making a synchronous rendezvous channel; `null` selects the default capacity 64. Returns a channel handle dict. Numeric capacity follows N5 and the C int range; fractional or out-of-range values raise `value`. |
| `channel_closed` | `channel_closed of channel` | Returns `true` if closed, `false` otherwise. An unknown or reclaimed channel is closed (`true`). Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5). |
| `close_channel` | `close_channel of channel` | Close the channel. Wakes all blocked senders/receivers. Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5). |
| `recv` | `recv of channel` | Return [true, value] for a delivery, including null, or [false, null] when closed and drained. **Blocks** until a value is available or the channel is closed. Requires a tagged handle from `channel`. A dictionary rebuilt from its fields raises `type_mismatch`. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5). |
| `recv_timeout` | `recv_timeout of [channel, ms]` | Bounded-wait receive. Requires a tagged channel. Return [true, value] on delivery or [false, null] on timeout or drained close. Negative `ms` degenerates to a `try_recv`. The timeout rounds half away from zero to milliseconds (Q7 magnitude); values outside the C long range raise `value`. The previous one-year cap is removed. |
| `send` | `send of [channel, value]` | Send a value to the channel. Blocks if full. Sending to a **closed** channel raises a catchable `value` error (rather than silently dropping the value); `recv` on a closed empty channel returns [false, null]. Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5). |
| `spawn` | `spawn of fn` or `spawn of [fn, arg1, ...]` | Spawn a thread running `fn`. Bare-fn form passes no args; list form passes `arg1...` positionally. Missing trailing params bind to `null`. Extra args follow the direct-call rule (docs/reference/SPEC.md, Functions): a callee of 2+ parameters raises `call passes 3 arguments but the callee takes 2` at the spawn site (`spawn of [two, 1, 2, 99]`), and a 1-parameter callee receives the whole list (`spawn of [one, 5, 6]` binds `[5, 6]`). Arguments are copied as for channel sends. Returns a thread handle dict. A code route drains unjoined workers before responding: it waits for them, and an uncaught worker error answers the generic 500 unless an explicit `exit` takes precedence (#2622). |
| `task_alive` | `task_alive of id` | Returns `true` while the task is runnable or suspended, `false` once it has finished (or for an unknown id). Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`. |
| `task_detach` | `task_detach of id` | Mark task `id` **fire-and-forget** (the pthread-detach precedent, #530): it is reaped the moment it finishes — or immediately if already finished — releasing its handle slot for reuse, so task-per-message workloads are bounded by *concurrent* tasks, not lifetime spawns. No join can ever see a detached task's failure, so its uncaught death prints its trace and **stops the program** (exit 1) at main's next scheduling point; detaching a task that already died of an uncaught error nothing joined stops the program at this call instead of discarding the error. Neither stop is catchable (#1736, [CONCURRENCY.md](CONCURRENCY.md#when-a-task-dies-of-an-uncaught-error-1736)). A reaped id reads as unknown afterwards (`task_join` null, `task_alive` `false`). A task may detach itself: `task_detach of (task_self of null)`. Returns 1, or 0 for main/unknown. Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`. |
| `task_join` | `task_join of id` | Block until task `id` finishes, then return its deep-copied result — or re-raise its uncaught error (as the same `{kind, message, line}` it died with). Joining an already-finished task returns immediately; an unknown id (or self) returns null. All tasks blocked with none runnable is a `deadlock` error, not a hang — catchable by a `try`/`catch` around the join on the main task (`e.kind == "deadlock"`); terminal only if unhandled. Requires a tagged task handle from `task_spawn` or `task_self`. Arithmetic produces an ordinary number and raises `type_mismatch` when passed to `task_join`. |
| `task_kill` | `task_kill of id` | Tear down task `id`: drop its mailbox, mark it dead, wake any joiner with an `interrupt` error. Returns `true` if killed, `false` for a finished/unknown/self target. Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`. |
| `task_recv` | `task_recv of null` | Return the next message from this task's mailbox, or block cooperatively until one arrives. Raises deadlock if no sender is possible. Forbidden inside a nested evaluation (raises `value`). |
| `task_sched_seed` | `task_sched_seed of n` | Install a scheduling **seed**: the scheduler switches from FIFO round-robin to picking the next ready task from a seeded, platform-independent PRNG. Same seed ⇒ same interleaving (byte-identical run + replay, zero tape nondeterminism); a different seed explores a different ordering — the lever a deterministic simulation tester uses to search interleavings. No seed ⇒ unchanged FIFO. Typically called once at program start. Returns null. |
| `task_self` | `task_self of null` | The **running task's own id** (a number, in the same integer space `task_spawn` returns; the main task is 0, including before any task has been spawned). Lets a worker hand out its own id as a reply address — the message-link pattern a mailbox otherwise cannot express (#526). Deterministic — reads scheduler state, records no nondeterminism. |
| `task_send` | `task_send of [id, value]` | Append a deep-copied message to task `id`'s unbounded FIFO mailbox, waking it if it waits in `task_recv`. Returns `true` if delivered, `false` if `id` is finished/unknown (a silent drop — send-to-dead is never an error). Never blocks. Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`. |
| `task_sleep` | `task_sleep of ticks` | Suspend this task until the **virtual clock** advances by `ticks`. The clock is logical (discrete-event): it only jumps forward — to the earliest sleeper — when nothing else is runnable, so sleeping stays deterministic, not wall-clock. A negative sleep is treated as 0. A no-op when no task has been spawned. |
| `task_spawn` | `task_spawn of fn` or `task_spawn of [fn, arg1, ...]` | Create a cooperative task (#408) running `fn` on the single OS thread — deterministic by construction, unlike `spawn`'s OS thread. Args are deep-COPIED (share-nothing, like channel sends), not shared by reference. Returns a numeric task id. A ready task can run when the current task explicitly yields, suspends in a blocking scheduler operation, or finishes. |
| `task_yield` | `task_yield of null` | Cooperatively hand control to the next ready task; this task resumes round-robin. A no-op when no task has been spawned. Forbidden inside a nested evaluation (raises `value`). |
| `thread_join` | `thread_join of handle` | Block until the thread completes. Returns the thread function's copied return value, or re-raises a worker's uncaught error with the same kind and message. Catching that raise observes the worker failure, matching `task_join`; in a code route, an observed failure does not trigger the unjoined-worker generic 500. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5). |
| `try_recv` | `try_recv of channel` | Non-blocking receive. Return [true, value] for a delivery or [false, null] when empty. Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5). |

**`channel`** · `capacity` → dict

```eigenscript fragment
print of (channel of 1)
```

**`channel_closed`** · `channel` → bool

```eigenscript fragment
print of (channel_closed of channel of 1)
```

**`close_channel`** · `channel` → null

```eigenscript fragment
print of (close_channel of channel of 1)
```

**`recv`** · `channel` → [ok, value]

```eigenscript fragment
c is channel of 1
send of [c, 1]
print of (recv of c)
```

**`recv_timeout`** · `[channel, ms]` → [ok, value]

```eigenscript fragment
print of (recv_timeout of [channel of 1, 0])
```

**`send`** · `[channel, value]` → null

```eigenscript fragment
print of (send of [channel of 1, 42])
```

**`spawn`** · `fn` → worker handle

```eigenscript fragment
worker is spawn of (() => 42)
print of (thread_join of worker)
```

**`task_alive`** · `id` → boolean

```eigenscript fragment
define example(worker) as:
    return task_alive of worker
```

**`task_detach`** · `id` → number

```eigenscript fragment
define example(worker) as:
    return task_detach of worker
```

**`task_join`** · `id` → callback result

```eigenscript fragment
worker is task_spawn of (() => 42)
print of (task_join of worker)
```

**`task_kill`** · `id` → boolean

```eigenscript fragment
define example(worker) as:
    return task_kill of worker
```

**`task_recv`** · `null` → received message

```eigenscript fragment
define example() as:
    return task_recv of null
```

**`task_sched_seed`** · `n` → null

```eigenscript fragment
print of (task_sched_seed of 0)
```

**`task_self`** · `null` → num

```eigenscript fragment
print of (task_self of null)
```

**`task_send`** · `[id, value]` → boolean

```eigenscript fragment
define example(worker) as:
    return task_send of [worker, 42]
```

**`task_sleep`** · `ticks` → null

```eigenscript fragment
print of (task_sleep of 0)
```

**`task_spawn`** · `fn` → task ID

```eigenscript fragment
worker is task_spawn of (() => 42)
print of (task_join of worker)
```

**`task_yield`** · `null` → null

```eigenscript fragment
print of (task_yield of null)
```

**`thread_join`** · `handle` → callback result

```eigenscript fragment
worker is spawn of (() => 42)
print of (thread_join of worker)
```

**`try_recv`** · `channel` → [ok, value]

```eigenscript fragment
print of (try_recv of channel of 1)
```

<!-- api:end -->

**Thread safety** — Spawn arguments, messages, returned values and
thrown payloads cross OS threads by copy. Handles name the same resource.
Closures retain bindings, but a foreign container access raises `value`.
A transfer that would share mutable storage beyond the depth limit also
raises. See [Concurrency](CONCURRENCY.md) for the ownership rules.

## Spatial Queries

<!-- api:begin spatial-queries-nearest_in_range -->

| Name | Signature | Description |
|------|-----------|-------------|
| `nearest_in_range` | `nearest_in_range of [entities, x, y, range, world_w, world_h]` | Position query: find the nearest active entity to `(x, y)` within `range` using torus (wrapping) distance. Because the query has no entity identity, no candidate is implicitly excluded. Returns `{"index", "dist", "dx", "dy"}` or `null`. Optional extra args: custom key names `[..., px_key, py_key, active_key]`. The index field is an int; distance and displacements are floats. |
| `nearest_in_range_all` | `nearest_in_range_all of [entities, range, world_w, world_h]` | For every entity `i`, return its nearest **other** active entity within `range` using torus distance, or `null`; entity `i` is never its own candidate. The result list has one entry per input entity. Optional trailing custom key names `[..., px_key, py_key, active_key]`. The index field is an int; distance and displacements are floats. |

**`nearest_in_range`** · `[entities, x, y, range, world_w, world_h]` → match or null

```eigenscript fragment
print of (nearest_in_range of [[], 2, 3, 5, 10, 10])
```

**`nearest_in_range_all`** · `[entities, range, world_w, world_h]` → list

```eigenscript fragment
print of (nearest_in_range_all of [[], 5, 10, 10])
```

<!-- api:end -->

The per-entity result and self-exclusion are executable here:

```eigenscript
entities is [{"px": 1, "py": 1, "active": true}, {"px": 5, "py": 5, "active": true}, {"px": 90, "py": 90, "active": true}]
neighbors is nearest_in_range_all of [entities, 10, 100, 100]
print of [neighbors[0].index, neighbors[1].index, neighbors[2]]
```
```output
[1, 0, null]
```

## Audio (additional)

<!-- api:begin audio-additional-audio_open -->

| Name | Signature | Description |
|------|-----------|-------------|
| `audio_capture_close` | `audio_capture_close of null` | Stop and close the recording device, dropping undrained samples. Safe to call twice or with no device open. |
| `audio_capture_open` | `audio_capture_open of [freq, channels]` | Open the recording (microphone) device and start capturing (#579). Defaults `[44100, 1]`; SDL converts to exactly the requested format. `freq` follows N5 and the C int range; `channels` follows N5 and the domain `1..255` (R1.6e-D1). Integral floats are accepted; fractions and out-of-domain values raise `value` before device access or trace recording. Device ids and the unavailable result are ints. Returns the device id, or `0` when SDL/capture is unavailable. Non-numeric `freq`/`channels` raise in every `EIGS_STRICT` state. |
| `audio_capture_read` | `audio_capture_read of null` | Drain samples accumulated since the last read as a **buffer** of floats in `[-1, 1]` (interleaved when `channels > 1`). At most 2048 samples per call — loop until the returned buffer is empty to drain fully (keeps each trace record replayable). Empty buffer = nothing new yet; `null` = no capture device open. Trace-recorded — replay serves the recorded samples, never a live microphone. |
| `audio_clear` | `audio_clear of ignored` | Clear queued playback audio. |
| `audio_close` | `audio_close of ignored` | Close the mixer playback device. |
| `audio_envelope` | `audio_envelope of [samples, attack, decay, sustain_level, release]` | Return float samples with an ADSR envelope. Attack, decay and release times are continuous seconds: their sample counts round half away from zero and raise `value` outside the C int range. |
| `audio_gain` | `audio_gain of [samples, volume]` | Multiply a list of finite numeric samples by a finite numeric gain and clamp to `[-1, 1]`. Returns float samples; int inputs convert to float. |
| `audio_mix` | `audio_mix of [samples_a, samples_b]` | Add two lists of finite numeric samples, padding the shorter list with zeros, and clamp to `[-1, 1]`. Returns float samples; int inputs convert to float. |
| `audio_music_play` | `audio_music_play of [path, loops]` | Play a music file through SDL_mixer. `-1` loops forever, `0` plays once, and `N` plays `N+1` times. <!-- error-table:audio_music_play --><a id="errors-audio_music_play"></a>Lines (21 total, 3 states): `io` 3, `ok` 4, `type_mismatch` 12, `value` 3, nothing written. [Every line](builtin-errors.md#audio_music_play).<!-- /error-table --> |
| `audio_music_stop` | `audio_music_stop of ignored` | Halt music playback. |
| `audio_music_volume` | `audio_music_volume of volume` | Set music volume from 0 to 128. |
| `audio_noise` | `audio_noise of [duration, amplitude]` | Generate a white-noise list of float samples. `seed_random` pins the samples; trace replay serves the recorded samples (#1803). Duration is limited to 30 seconds; a longer duration raises `value` and records nothing. |
| `audio_open` | `audio_open of [freq, channels]` or `of null` | Open the mixer playback device. Defaults `[44100, 1]`. `freq` follows N5 and the C int range. Rates above **71,582,788 Hz** raise `value`: at every accepted rate, a generator's 30-second maximum has an `int`-sized sample count (#1821). `channels` follows N5 and the domain `1..255` (R1.6e-D1). Integral floats are accepted; fractions and out-of-domain values raise `value` before device access or trace recording. Device ids and the unavailable result are ints. Returns the device id (`>= 2`), or `0` when SDL/audio is unavailable. Non-numeric `freq`/`channels` raise in every `EIGS_STRICT` state. |
| `audio_pause` | `audio_pause of flag` or `of null` | Pause (`1`) or unpause (`0`) the mixer device. The flag follows N5 and the C int range; an integral float is accepted, while a fraction or unrepresentable value raises `value` even when no device is open. `null` defaults to pause. Returns null. |
| `audio_play` | `audio_play of samples` | Play a clip once on a free mixer channel (oldest finite channel recycled when all 16 are busy). Returns the channel id, or `0` for a closed device, `null`, an empty clip or a clip over 64 MiB of PCM. A nonnumeric list element or a non-null argument other than a list or buffer raises `type_mismatch` with the device open or closed in every `EIGS_STRICT` state. Numeric channel answers are ints. Samples cross the finite data boundary, clamp to [-1,1], then round half away from zero to PCM16; stored lenient NaN and every infinity raise `value` (N13). |
| `audio_play_loop` | `audio_play_loop of [samples, loops]` | Play `samples` `loops` times on one mixer channel; `loops == -1` loops forever (the mixer rewinds — no memory multiplication). Returns the channel id, or `0` for a closed device. Invalid argument shapes raise `type_mismatch`. `loops` must be a number equal to `-1` or in `1..10000`; anything else raises in every `EIGS_STRICT` state. |
| `audio_queue_size` | `audio_queue_size of null` | Return the exact int count of unplayed bytes across finite mixer channels; channels looping forever are excluded. Returns int `0` when no device is open. |
| `audio_saw` | `audio_saw of [freq, duration, amplitude]` | Generate a sawtooth-wave list of float samples. Duration is limited to 30 seconds; a longer duration raises `value`. |
| `audio_sine` | `audio_sine of [freq, duration, amplitude]` | Generate a sine-wave list of float samples. Duration is limited to 30 seconds; a longer duration raises `value`. |
| `audio_square` | `audio_square of [freq, duration, amplitude]` | Generate a square-wave list of float samples. Duration is limited to 30 seconds; a longer duration raises `value`. |
| `audio_stop` | `audio_stop of channel` | Stop one mixer channel. Returns int `1`, or int `0` on an inactive channel. `channel` follows N5 and the C int range: integral floats are accepted; a fraction or unrepresentable value raises `value` before the device is consulted. A non-numeric `channel` raises in every `EIGS_STRICT` state. |
| `audio_stream_clear` | `audio_stream_clear of null` | Drop any buffered audio on the live stream (flush for a panic / all-notes-off). Safe with no device. |
| `audio_stream_close` | `audio_stream_close of null` | Stop and close the live stream device, dropping buffered audio. Safe to call twice or with no device open. |
| `audio_stream_open` | `audio_stream_open of [freq, channels]` | Open the live streaming playback device (queue mode, F-DS-17 — for on-the-fly synthesis like musical typing). Coexists with the `audio_open` mixer device. Defaults `[44100, 1]`. `freq` follows N5 and the C int range; `channels` follows N5 and the domain `1..255` (R1.6e-D1). Integral floats are accepted; fractions and out-of-domain values raise `value` before device access or trace recording. Device ids and the unavailable result are ints. Returns the device id (`>= 2`), or `0` when SDL/audio is unavailable. Non-numeric `freq`/`channels` raise in every `EIGS_STRICT` state. |
| `audio_stream_push` | `audio_stream_push of samples` | Queue a block of float samples `[-1, 1]` (**list** or **buffer**) onto the live stream. Same size cap / clamp as `audio_play`. Pure output sink (not trace-recorded). Returns `true` on success and `false` for a closed device, `null`, an empty or oversized block, or a queue error. A nonnumeric list element or a non-null argument other than a list or buffer raises `type_mismatch` with the device open or closed in every `EIGS_STRICT` state. |
| `audio_stream_queued` | `audio_stream_queued of null` | Int sample count still buffered (not yet played) on the live stream — the refill pump pushes another block only while this stays under its latency target. Returns int `0` when no stream is open. Trace-recorded (a live, timing-dependent value) — replay serves the recorded depth, keeping the session deterministic. |
| `audio_sweep` | `audio_sweep of [freq_start, freq_end, duration, amplitude, waveform]` | Generate a frequency sweep as float samples with continuous phase. The waveform selector follows N5: zero selects sine; any other exact integer selects sawtooth. Duration is limited to 30 seconds; a longer duration raises `value`. |
| `audio_volume` | `audio_volume of [channel, vol]` | Live per-channel volume, `0.0`–`4.0`. Returns `1`, or `0` on a bad/inactive channel. A non-numeric `channel` or `vol` raises in every `EIGS_STRICT` state. |

**`audio_capture_close`** · `null` → null

```eigenscript fragment
define example() as:
    return audio_capture_close of null
```

**`audio_capture_open`** · `[freq, channels]` → number

```eigenscript fragment
define example() as:
    return audio_capture_open of [44100, 1]
```

**`audio_capture_read`** · `null` → buffer

```eigenscript fragment
define example() as:
    return audio_capture_read of null
```

**`audio_clear`** · Any value (ignored) → null

```eigenscript fragment
define example() as:
    return audio_clear of null
```

**`audio_close`** · Any value (ignored) → null

```eigenscript fragment
define example() as:
    return audio_close of null
```

**`audio_envelope`** · `[samples, attack, decay, sustain_level, release]` → list

```eigenscript fragment
print of (audio_envelope of [[0.1, 0.2], 0, 0, 1, 0])
```

**`audio_gain`** · `[samples, volume]` → list

```eigenscript fragment
print of (audio_gain of [[0.1, 0.2], 0.5])
```

**`audio_mix`** · `[samples_a, samples_b]` → list

```eigenscript fragment
print of (audio_mix of [[0.1], [0.2]])
```

**`audio_music_play`** · `[path, loops]` → boolean

```eigenscript fragment
define example(path) as:
    return audio_music_play of [path, 0]
```

**`audio_music_stop`** · Any value (ignored) → null

```eigenscript fragment
define example() as:
    return audio_music_stop of null
```

**`audio_music_volume`** · `volume` → null

```eigenscript fragment
define example() as:
    return audio_music_volume of 64
```

**`audio_noise`** · `[duration, amplitude]` → list

```eigenscript fragment
print of (audio_noise of [0.01, 0.2])
```

**`audio_open`** · `[freq, channels]` → number

```eigenscript fragment
define example() as:
    return audio_open of [44100, 1]
```

**`audio_pause`** · `flag` → null

```eigenscript fragment
define example() as:
    return audio_pause of true
```

**`audio_play`** · `samples` → number

```eigenscript fragment
define example(samples) as:
    return audio_play of samples
```

**`audio_play_loop`** · `[samples, loops]` → number

```eigenscript fragment
define example(samples) as:
    return audio_play_loop of [samples, 2]
```

**`audio_queue_size`** · `null` → number

```eigenscript fragment
define example() as:
    return audio_queue_size of null
```

**`audio_saw`** · `[freq, duration, amplitude]` → list

```eigenscript fragment
print of (audio_saw of [440, 0.01, 0.2])
```

**`audio_sine`** · `[freq, duration, amplitude]` → list

```eigenscript fragment
print of (audio_sine of [440, 0.01, 0.2])
```

**`audio_square`** · `[freq, duration, amplitude]` → list

```eigenscript fragment
print of (audio_square of [440, 0.01, 0.2])
```

**`audio_stop`** · `channel` → number

```eigenscript fragment
define example(channel_id) as:
    return audio_stop of channel_id
```

**`audio_stream_clear`** · `null` → null

```eigenscript fragment
define example() as:
    return audio_stream_clear of null
```

**`audio_stream_close`** · `null` → null

```eigenscript fragment
define example() as:
    return audio_stream_close of null
```

**`audio_stream_open`** · `[freq, channels]` → number

```eigenscript fragment
define example() as:
    return audio_stream_open of [44100, 1]
```

**`audio_stream_push`** · `samples` → boolean

```eigenscript fragment
define example(samples) as:
    return audio_stream_push of samples
```

**`audio_stream_queued`** · `null` → number

```eigenscript fragment
define example() as:
    return audio_stream_queued of null
```

**`audio_sweep`** · `[freq_start, freq_end, duration, amplitude, waveform]` → list

```eigenscript fragment
print of (audio_sweep of [220, 440, 0.01, 0.2, 0])
```

**`audio_volume`** · `[channel, vol]` → number

```eigenscript fragment
define example(channel_id) as:
    return audio_volume of [channel_id, 0.5]
```

<!-- api:end -->

The sine, saw, square, noise and sweep generators reject non-finite durations
and rounded sample counts outside the C int range. Their validated counts round half away from zero: at 44100 Hz, 0.00101 seconds produces 45 samples.

## Internal (sanitizer builds only)

| Name | Signature | Description |
|------|-----------|-------------|

Buffer sizes, indices, offsets and counts follow N5. Byte inputs to
`str_from_bytes`, `f64_from_bytes`, `inflate` and `buf_from_pcm16le` must be
exact integers in 0..255; fractions and out-of-range bytes raise `value`.
`buf_len`, `f64_to_bytes` and `inflate` return integer counts or bytes;
buffer storage and scalar buffer reads are floats.

Buffer construction and `reshape` check dimensions before narrowing to C integers.
`buf_copy`, `buf_fill`, `buf_mix`, `buf_scale_range`, `buf_peak`, `buf_dot`,
`buf_deinterleave` and `buf_resample_linear` use exact N5 windows/counts.
`buf_set`, `buf_fill` and `buf_from_list` convert stored integers to float (Q2).
`buf_to_pcm16le` retains its clamp and half-away-from-zero rounding.

Byte and PCM codecs refuse non-finite cells in every mode (N13).

`gfx_fb` palette values and `ppu_render_frame` memory bytes use the Q1 byte
reader: exact integers in 0..255. Fractions and out-of-range values raise
`value`; a stored NaN or infinity raises at the data boundary in every `EIGS_STRICT` state, without normalising the stored payload again.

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

N14 record and SQL writers use the same N6 float text and exact int64 digits.
The executed cases are `tests/phase2/rows/N14.store-exact-digits.sh` and
`tests/test_db_params.c` (#1762).

## Keyboard key conversion

Keyboard names are converted to US-layout printable characters by the pure
standard-library helper `keys.key_to_char`; see [STDLIB.md](STDLIB.md#libkeyseigs).
