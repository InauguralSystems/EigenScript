# EigenScript Trace & Replay

EigenScript can record its own execution to a tape and play it back.
The tape captures every nondeterministic input a run consumed, so a
replayed run produces byte-identical output: the same random sequence,
the same `monotonic_ns` timestamps, the same HTTP responses.

## Filesystem replay model (#1885)

Replay is an **rr-style, side-effect-free execution**. Every filesystem read
reachable from a running program is either served by the tape or refused
before the read. Source read by `import` and `load_file`, ordinary file
readers, hashes, directory queries, and process/network input are taped.
Reads whose payload is not represented in the current tape format—tensor checkpoints,
default font discovery, music assets, HTTP static serving, stores, and databases—are refused;
replay never falls back to a live file. Every replayable
mutation (`mkdir`, `write_text`, `write_bytes`, `rename`, `remove_file`,
`file_sync`, and `dir_sync`) returns or raises its recorded outcome before any
filesystem syscall. In particular, replay of either sync primitive does not
open or sync the recorded path.
Operations whose durable result cannot be represented by the tape remain loud
boundaries: `mktemp`, stream output, corpus generation, and store operations
are refused rather than partially run. The embedding API's initial program
read, CLI/bundle discovery, tape input, JIT/runtime-library loading,
lint/LSP/DAP inspection, and `eigenscript fmt` are host, tool, or runtime input
acquisition—not reads performed by a running EigenScript program—and therefore
remain live. The audited per-site classification, every read and write site with its reason, is in PR #1901's discussion (#1885).

The same boundary applies outside the filesystem: raw TCP and HTTP-client
socket results (including sends) and the script-visible clocks (`clock_unix`,
`monotonic_ns`, `monotonic_ms`, and `gfx_ticks`) are tape-served before their
host calls; subprocess execution and HTTP serving (including
`http_early_bind`) are refused before touching the host. SDL capture input and
generated noise are tape-served. `gfx_font_open` records the selected file
through `read_bytes_buf` and records the handle name on success. During
replay, SDL2_ttf opens the recorded bytes
from memory. Text drawing and measurement with that handle use the local
rasterizer. Use the same library versions to reproduce font metrics.
PNG loads record the file through `read_bytes_buf`. Loads and captures
record successful handle names as `gfx_image_handle`. Decoding, framebuffer
capture and drawing run locally on replay. Use matching libraries and
renderers for identical output. Script-visible `gfx_read` pixels are taped.
Default font discovery and music file loading are refused.
SDL window/playback opening and subsequent drawing/device output are output
boundaries rather than nondeterministic inputs and remain live. Runtime-only scheduler clocks/sleeps and signal
handling are not program-observable host operations. The CLI's `setenv` calls
configure trace/replay before program execution; no EigenScript builtin writes
the process environment. Thus replay performs no program-requested network,
process, signal, or environment-write operation; display/audio output is the
explicit non-filesystem exception. Program sleeps (`usleep`, `gfx_delay`) wait
live under replay. A wait can order spawned workers' observable output: in the
`sleep_orders_spawned_output` regression, a worker waiting 50 ms prints before
one waiting 600 ms. Skipping both waits makes that recorded order depend on the
host scheduler during replay, so the pre-registered fallback requires live
waits. The 550 ms margin is deliberately wide enough for a loaded CI runner to
start both workers before the slower worker becomes eligible to print.

Standard output and standard error are written live too. `print`, `write`
and `eprint` (#1636) are side effects, not recorded values: the tape holds no
stdout or stderr records, and replay runs each call again with the values the
tape serves. On one thread `print` and `eprint` lines therefore come out in
program order in capture and replay alike, whether the two streams go to
separate files or to one (`> log 2>&1`): each call is flushed. `write` text is
not: it stays buffered until the next `print` or `flush of null`, so in a
merged log an `eprint` after an unflushed `write` comes out first, live and in
replay alike. Lines written by different threads are ordered only by
the program's own synchronization (`thread_join`, a channel, a wait as above);
neither capture nor replay promises a total order across threads that do not
synchronize.

Failures on stdout also depend on the live destination. A failed
`write`, `print` or `flush` raises `io` in the call that detects it.
If the final CLI flush fails, it reports the error to stderr even after
an explicit exit. A recording failure still takes precedence with status 3.

For partial output, `ewrite of x` renders the same bytes as `write of x` to
the open stderr stream and flushes it without adding a newline. It returns
`null`, raises `io` on failure and runs live during replay.

Two environment variables control it:

| Variable | Effect |
|----------|--------|
| `EIGS_TRACE=<path>` | Record: open `<path>` for writing and log line, assignment, and nondet events |
| `EIGS_REPLAY=<path>` | Replay: open a previously recorded tape and serve its nondet values to builtins in order |

```
$ EIGS_TRACE=run.tape eigenscript sim.eigs > first.out
$ EIGS_REPLAY=run.tape eigenscript sim.eigs > second.out
$ diff first.out second.out        # identical
```

Both are off by default. The disabled cost at each hook site is one
predicted-not-taken load + branch.

## Math-library boundary (#1853)

Trace does not record pure math results. The transcendental builtins `sin`,
`cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `exp`, `expm1`, `log`, `log1p`, `log2`, `log10`,
and `pow` call the platform libm in hosted builds (including glibc and macOS), while the
freestanding build calls `src/freestanding/mini_libm.c`. These libms need not
round identically in the last bit; see [FREESTANDING.md](../internals/FREESTANDING.md#mini-libclibm-exists-since-2026-07-02)
for the pinned error bounds and trig-reduction range rather than treating a
tape as a cross-platform math oracle. The observer's entropy calculation calls
`log2`, so observer history has the same boundary. [#1854](https://github.com/InauguralSystems/EigenScript/issues/1854)
tracks removing it.

This does **not** affect replay between execution tiers on the same platform:
the interpreter and JIT share those C calls. The #1853 probe recorded a loop of
`sin`, `exp`, and `log`, then replayed it with `EIGS_JIT_OFF=1` and with the JIT
on; both outputs were byte-identical to the recording. AOT was not checked (the
sibling `ouroboros` checkout was unavailable). The measured boundary is
concrete: for `exp(0x1.e6e9e49c2cccp-3)`, glibc returned
`0x1.44b56892052cdp+0` and mini-libm returned `0x1.44b56892052ccp+0`.

## Tape Format

The tape is plain text, one record per line:

| Record | Meaning |
|--------|---------|
| `V <format> <runtime> <dict-key>` | Version header — always the first record (e.g. `V 16 <version> <dict-key>`). Here `<version>` is the version of the binary writing the tape. Stamped once per tape-open; a journal appended across sessions carries one per session. See [Format Versioning](#format-versioning-411). |
| `B <stream_id> <lifetime> <state> <spawn_base> <origin>` | Stream association, before that stream's events. Describes state grouping and host/causal correspondence; folded as metadata by stepping, never a source-line stop. See below. |
| `L <stream_id> <line>` | Source-line event (from `OP_LINE`, and when native code that ran EigenScript — a builtin's callback, an embedder's eval — gets control back: the line it entered with, so an assignment it makes next is filed under the same line on the tape as in live history, #1434; v5 carries the stream ID shown here). Duplicate lines within the same stream with no intervening `A`/`N` in that stream are deduped — the compiler emits per-statement LINEs and bare repeats are noise. |
| `S <stream_id> <fn> <depth> <serial>` | Scope transition (#539 v2): the `A` records that follow belong to this frame instance — `<fn>` is the chunk name (`<module>`, `<lambda>`, or the function name), `<depth>` the 0-based frame depth, `<serial>` a per-thread monotonically increasing frame-instance id stamped at frame push. Emitted lazily with the same dedup discipline as `L`: only when the frame owning the next assignment differs from the last `S`, so the byte cost lands at call boundaries that actually assign. Two invocations of the same function carry different serials — their local streams never merge. Skipped on replay; folded by `--step`. |
| `A <stream_id> <name>=<value>` | Assignment delta: a binding changed. Fires at **every scope** — function locals included — and is scope-qualified by the preceding `S` record, so a function-local `i` and the top-level `i` are separate streams (`--step` resolves names innermost-first along the reconstructed call chain, with shadowing). |
| `N <stream_id> <fn>=<value>` | Nondeterministic builtin return — the replay-determinism substrate. |
| `C <stream_id> <bytes>` | Immediate continuation of an oversized `N` value (v9). See [Value serialization](#value-serialization). |
| `E` | End of one complete file session (v11). No stream ID or payload. The embedding sink omits this record. |

Readers refuse records the writer cannot produce. At load time the readers
check the record kind, stream ID, field separators, line numbers, scope
depths and serials, assignment and return fields, and continuation framing.
Integer metadata uses unsigned decimal with no leading zeros except for
zero itself. An embedded NUL is invalid even at the end of a line.
Replay also checks the serialized value and the builtin's return kind
when the program consumes it.

Bytecode and embedded code can supply names that are not source identifiers.
In scope (`S`) and assignment (`A`) labels, the writer represents an empty
name as `%00` and writes spaces, ASCII control bytes, `=` and `%` as
`%HH` with uppercase hexadecimal digits. Readers reject raw delimiters,
incomplete escapes and alternate spellings such as `%41` for `A`.
The stepper and DAP display these labels as recorded. Ordinary source
identifiers are unchanged.

This writer has no observer configuration records. Any `O` line, including
the former `cfg` and `win` forms, is an unknown record. `--step` and
`EIGS_REPLAY` quote the line and exit 3. The DAP server reports the same
diagnostic on stderr, answers `launch` with `success: false`, and exits 3.
The stepper and DAP use the runtime's fixed thresholds and window when
classifying recorded assignments. Embedded hosts must keep their own
events separate from the journal. `eigs_set_replay_tape` refuses an
unknown kind at installation and leaves the previous source in place.

### File sessions and recording failures

A file session begins with `V` and ends with a line containing just `E`
and a newline. At shutdown the file writer adds `E` only if writing the
session succeeded. Only another `V` or end of file may follow. Concatenating
complete tape files gives a journal with one end record per session.

`EIGS_REPLAY`, `--step` and the DAP server check **every session at load
time**. A missing end record or data after it within that session causes
exit 3 with a diagnostic naming the affected session. DAP also reports a
failed launch. No program runs and no partial history is shown. This
catches a file cut between records just as it catches a torn line, even
in the first session of a longer journal. A signal that kills the process
before shutdown leaves an incomplete tape, which the readers also refuse.

If the CLI cannot open `EIGS_TRACE`, it reports the path and system error
and exits 3 before the program runs. If a write fails during recording,
the recorder stops writing immediately. The program continues without
receiving an exception from the recorder. On a write, flush or close
failure, the CLI prints one line to stderr at shutdown with the path,
system error and byte offset where recording stopped. Every return from
`main` after trace initialization then gives status 3, even after `exit of N`.
Normal exit handlers still run and redirected stdout is flushed. A runtime
path that calls C `exit()` directly keeps its nonzero status and reports
the same diagnostic.

**Embedded journals.** An embedded host opens no `EIGS_TRACE` file.
`eigs_set_trace_sink` delivers each complete record during the call that
produced it. It never sends `E`, so a host that exits without `eigs_close`
has the same journal as one that closes normally. Install this journal
with `eigs_set_replay_tape`. File readers require `E` and refuse a sink
journal. Memory installation accepts `E` at the end of each session but
does not require it. It refuses a torn final record missing its newline.
Loss of whole records at the end of a sink journal is undetectable at
install time. Replay serves the available values and raises if it needs
another. See [Embedding](EMBEDDING.md#trace-tape-record-and-replay-without-a-filesystem).

### Stream identity and correspondence (v5, #1286)

Only `V` and `E` are untagged. Every other record carries an unsigned decimal
`stream_id` immediately after its record kind. ID `0` is reserved for the
attachment that opens the tape session; CPU threads, embedded execution streams,
and future GPU streams draw positive IDs from one tape-local namespace. IDs
range from 0 through `UINT64_MAX - 1`, increase monotonically, are never reused
within a session, and restart when a `V` header begins a new session. State
ownership is metadata associated with that flat ID, never a second record
identity. Because allocation order follows scheduling, IDs identify streams
within one tape and are not stable across recordings. Missing, signed,
overflowed, empty, or concatenated IDs make replay and stepping refuse the
tape loudly; there is no older-format migration or live-run fallback.

A recording attachment has a process-lifetime token that is not a pthread ID,
a state pointer, a malloc address, or a tape-local stream ID. Switching A/B/A
parks and restores the same attachment and its recording caches. Detaching
releases its binding; reattaching on the same OS thread starts a new lifetime
and cannot inherit the original opener's zero. Cooperative tasks use their
existing attachment's stream. No state/thread pointer is retained by the tape.

Line and scope caches belong
to one recording stream/session binding. Each `V` resets those caches as well
as the numeric namespace. Direct native `N` records resolve that same binding
and announce scope even without a preceding `LINE`. Native
serial zero retains its existing module-scope meaning.

Standalone native tooling may open a session while unattached: that session
owns one native-opener binding. Other producers must attach to a state;
unattached non-opener emissions are refused with a diagnostic. Attaching later
on the native opener's OS thread creates a distinct positive stream ID.
The CLI attaches its main thread before opening its tape, so main owns zero.

A `B` record's lifetime and state fields are opaque unsigned lifetime labels,
not pointers or replay registration order. State zero means an unattached
native opener. Repeated state labels group sibling attachments without merging
their streams. A live origin retains its lifetime label across `V` headers;
detaching and attaching again creates a new one. The spawn baseline is the
parent's occurrence count when its declaration is first emitted in the session.
The origin payload has these forms:

| Origin | Meaning |
|--------|---------|
| `root -` or `root <key_hex>` | Exact opener lifetime; only stream zero. |
| `host <key_hex>` | Independently created host attachment with a stable key. |
| `child <parent_stream_id> <occurrence>` | Script spawn, matched to its already-bound parent and that parent's occurrence. |
| `local` | Unkeyed non-opener attachment, recordable for inspection but unable to claim replay values. |

Hosts call `eigs_trace_bind_stream(key)` once, outside evaluation and before
their attachment's first event or take. The runtime copies a nonempty key of
at most 1024 bytes and writes its lowercase hexadecimal bytes without
truncation. An active-session duplicate or late rebinding returns zero and
preserves the previous identity. Keys set before a tape is active are checked
when they bind to that session. A/B/A parking preserves the key; detach releases
it. Script-spawned children cannot be rebound with host keys.

Spawn reserves the child's recording identity and declares its causal origin
before launching the OS thread. Replay resolves the corresponding child before
launch as well. Two parents each have their own occurrence counter; first LINE,
first nondeterministic call, and OS scheduling never choose correspondence.
The descriptor owns only scalar/string metadata and retained parent descriptors,
so a parent's detach does not leave a runtime-object pointer behind. Failed
launches release their ticket and never recycle a reserved numeric ID.

Replay scans association metadata while queuing other streams' nondeterministic
values. State grouping must match the recording. Missing keys, a second claim
of one stream, or missing causal correspondence raise instead of consulting a
live source. A later `V` stops ordinary takes at the current session boundary.
File and memory sources own separate cursors, parser buffers, strictness,
pending outcomes and correspondence tables. Installing a memory tape suspends
the file source. A refused replacement changes neither source; clearing memory
restores the file at its exact cursor with its queued outcomes and bindings.

Call `eigs_replay_advance_session()` between evaluations after parking or joining
all participating producers. It returns one only when the active source has a
next `V` and no unconsumed current-session `N`. Read-ahead may discover a sibling's
value; advance then returns zero and leaves that value available to the sibling.
No source, end of source, or a call from inside the caller's evaluation also
returns zero. The tape mutex serializes the operation but does not establish
other threads' quiescence; arranging that boundary is the host's responsibility.

A successful advance resets the numeric namespace while retaining scalar
lifetime correspondence for continuing attachments and children. Their next
take resolves the new session's association metadata, not an old numeric ID.
Detached claims reserve their ID/key for the remainder of that session and are
released at advance; descendants keep their parent's causal descriptor alive
until the last owner releases it. A new attachment never inherits a retired
attachment token.
Advance does not make its caller the next opener merely by scheduling. A later
opener resolves through its continuing lifetime or its explicit stable host key.

### Line stamps

An `L` record carries a **physical** source line. A newline inside a string
literal, inside f-string text or inside an f-string interpolation counts, and
an AST node takes the line of its own first token (#1251). An assignment whose
value spans lines emits one extra `L <statement line>` just before its `A`, so
the binding is filed under the statement's first line. Take this program:

```
x is [1,
2]
```

Its assignment records read `L 1 L 2 L 1 A x=<list:2>`. Before #1251 the `L` stamps after
a multi-line literal ran one line early per swallowed newline, and a literal
closing on a later line was filed under that closing line.

The same re-stamp comes before every other binding store whose stamp was left
elsewhere (#1381). That includes any assignment, destructuring or parameter
default whose value ends in a call, even on one line: the callee ran its own
lines, so `x is f of y` now reads `L <line> … L <line> A x=…` with one more
`L` than before. It also covers a destructuring assignment spanning lines, each iteration's
`for` loop variable (after the previous iteration's body), a comprehension
variable, a parameter default spanning lines, a `catch` binding (after the
faulting line), an `import` binding (after the module's own code), and the
restore of a function-scope `for` binder's outer value (after the body or a
`break`). Under the interpreter, a `for` loop therefore writes one extra
`L <for line>` record per interpreted iteration. Execution tier does not alter
this stream: the interpreter, the JIT, and an OSR-entered loop emit identical
`L` records for the same execution (#1383). This is an exact tape guarantee,
not only a guarantee that temporal answers agree; stepping and other consumers
of line events therefore see the same program in every tier.

The change moves only `L` stamps. It never moves which values a tape records
or the order of `N` records, so a tape recorded before the change replays
under a binary built after it, and the reverse. Checked with a
`random of []` program containing a multi-line string, f-string text and a
multi-line interpolation:

```
EIGS_TRACE=t.tape <old>/eigenscript prog.eigs > old.out
EIGS_REPLAY=t.tape <new>/eigenscript prog.eigs   # prints old.out
EIGS_TRACE=u.tape <new>/eigenscript prog.eigs > new.out
EIGS_REPLAY=u.tape <old>/eigenscript prog.eigs   # prints new.out
```

The only output that follows the replaying binary is output that reads line
identity: `what is x at N`, `e.line` and error headers.

### Value serialization

Both current formats retain v10's exact `inf`, `-inf` and `nan` float tokens. The `nan`
token reconstructs the canonical bits `0x7FF8000000000000`. The spelling is
case-sensitive; `Infinity`, signed/payload NaNs, and decimal overflow such as
`1e400` are malformed tape numbers. Decimal finite values keep their existing
kind markers and exact int digits.

Raw buffer cells have an additional **buffer-only** token,
`bits(<signed-int64>)`, for a noncanonical NaN payload. The integer carries
the cell's exact two's-complement bits, just like `buf_get_bits`; for example
`b[bits(9218868437227405313), nan, inf]`. This token is invalid for a scalar,
for a finite cell or for canonical NaN (which uses `nan`). Lists/dicts may
contain such buffers recursively. Indexing and `buf_get` return a canonical NaN for
any NaN cell. Recording the raw cell preserves its payload.

The replay reader and the step/DAP reader share the float-token grammar.
Malformed-value and return-kind mismatch diagnostics include the offending
token. Readers refuse formats older than v16 before reading
values. Re-record with this binary. There is no tape migration.

`N` records are written with full fidelity so they can be parsed back
into real values on replay:

- Ints are exact signed decimal digits; floats retain a decimal point or
  exponent (`3.0`, `-0.0`, `1e+300`) so replay preserves the numeric kind
  (format v9, #1758). An out-of-range int digit token is malformed rather
  than rounded through a double. Version 6 tapes are refused by the format
  check; re-record them with this binary. `null` is written verbatim; a bool
  is written `true` or `false` and read back as a bool (#1637).
- Strings are double-quoted; `\"`, `\\`, `\n`, `\r` are escaped, other
  control/non-printable bytes become `\xNN`.
- Lists and dicts are emitted recursively: `[1, 2, 3]`,
  `{"key": value}`.
- Buffers get a leading `b` — `b[1,2,3]` — to disambiguate from lists.
- An encoded answer of at most 64 KiB stays in its ordinary `N` record. For a
  larger answer, the value starts `@<total_encoded_bytes>:` followed by
  the first chunk. Consecutive `C` records with the same stream ID carry
  the remaining chunks. Each non-final chunk fills 64 KiB unless the next
  UTF-8 character would cross that boundary. Both the C and Lean writers
  start the next chunk with that whole character. The C reader also accepts
  full 64 KiB chunks that split a character. Replay concatenates
  exactly the declared number of bytes before parsing the value. A missing,
  empty, wrong-stream, oversized, or orphan continuation is a malformed tape:
  replay refuses it with exit 3 and never runs the builtin live. Thus the
  framing applies uniformly to every nondeterministic builtin rather than
  imposing a maximum answer size. Builtins such as `audio_noise` may still use
  their semantic multi-`N` protocol described below; each such `N` value is
  framed independently.

## Recorded Builtins

Every builtin whose return value is nondeterministic from the script's
perspective lands on the tape as an `N` record. The table below is the
complete catalogue of `N` record names, one per kind. Only the backticked
names in its second column are entries; a name in the notes after it is
not. `tools/tape_kinds_check.sh` (a `make precheck` row) fails when the
source records a name this table leaves out, and when the table names
something nothing records (#2200).

| Family | `N` record names |
|---|---|
| Random | `random`, `random_int`, `random_normal`, `random_hex` |
| Time | `monotonic_ns`, `monotonic_ms`, `clock_unix` (#683) |
| Environment and process | `env_get`, `args` (#471) |
| File reads | `read_text`, `read_bytes`, `read_bytes_buf`, `read_line` (stdin, #558), `md5_file` (#1668) |
| File queries | `realpath`, `file_exists`, `is_dir` (#576), `is_file` (#1058), `ls`, `getcwd`, `exe_path` |
| File writes | `mkdir` (#585), `write_text`, `write_bytes`, `rename`, `remove_file`, `file_sync`, `dir_sync` (#2186) |
| Tensor files | `tensor_load` (#1393) |
| Module sources | `import_source`, `import_source_chunk`, `load_file_source`, `load_file_source_chunk`, `import_warning` |
| Observer gate sources | `observer_source`, `observer_source_chunk` (#915) |
| HTTP extension | `http_fetch`, `http_post`, `http_request_body`, `http_session_id`, `http_request_header`, `http_request_headers` |
| Network extension | `net_listen`, `net_port`, `net_accept`, `net_dial`, `net_recv`, `net_send` (#414) |
| Graphics extension | `gfx_driver`, `gfx_image_handle`, `gfx_font_open`, `gfx_read` (#823), `gfx_ticks` |
| Audio (graphics extension) | `audio_capture_open`, `audio_capture_read` (#579), `audio_stream_queued`, `audio_noise` (#1803) |

Numeric record domains (RULING R25-1) are checked separately from the
token grammar introduced in v10, using the requested consumer's row in `k_tape_kinds`:

- `random`, `random_int`, `monotonic_ns`, `monotonic_ms`, `clock_unix`,
  `gfx_ticks`, `audio_capture_open`, `audio_stream_queued`, `net_listen`,
  `net_accept`, `net_dial`, `net_port`, `net_send` and `write_bytes` have
  finite numeric returns. Replaying a non-finite return exits 3 with
  `trace: NAME: non-finite replay value 'VALUE'; refusing to replay`.
- The numeric cells of `read_bytes`, `read_bytes_buf`, `net_recv`,
  `gfx_read`, `audio_capture_read` and every `audio_noise` chunk are finite,
  with the same named refusal. Raw buffer NaN payload tokens are checked
  as bits, without converting the cell to a scalar float.
- `read_text`, `read_bytes` and `read_bytes_buf` over-cap size records keep
  the reader's existing exact-int check and catchable `io` message:
  `NAME: replay record size is not an exact integer in range; refusing to replay`.
  The source metadata and `tensor_load` verdict retain their typed checks.
- `random_normal` has finite scale and finite Box–Muller factors, so its
  samples may overflow to either infinity but cannot be NaN. Replay keeps
  the infinities and refuses NaN with the named domain diagnostic above.
- Other core records have no live numeric field. Host-declared N sources
  retain their declared IEEE transport domain, including canonical NaN
  and exact raw buffer bits; the host owns any narrower domain contract.

These checks precede publishing or re-recording a served value. This fixes
invalid current-format inputs without changing the value encoding or refusing
any value that the source can genuinely record.

Notes on the families:

- **Files:** the filesystem replay rules are defined once in
  [Filesystem replay model](#filesystem-replay-model-1885). `is_dir` and
  `is_file` are taped like `file_exists`.
- **Module sources:** module acquisition records `import_source` /
  `load_file_source` metadata and bounded `_chunk` records, so source larger
  than one record remains replayable. Each `import` also records
  `import_warning`: the project-shadows-stdlib warning it printed, or an empty
  string. Replay prints the recorded warning instead of resolving the paths
  again. If the package's runtime requirements prevent an import,
  `import_source` records that failure. Replay uses the recorded result
  without reading the manifest. The metadata is `[ok, path or error, bytes]`.
  Under `EIGS_MAX_HEAP` seven integers follow if reading the module did
  something to the garbage collector, and replay does the same at that point:
  how often a refused request made this thread scan for cycles, the bytes that
  it requested since the last of these scans, how often it released the values
  that only the collector still held, its most thorough collection (0 none,
  1 broke the cycles that its candidates reach, 2 broke all cycles), and the
  counts that start the next one: the candidates since the last collection,
  how many of them start one, and how many captured environments do (all three
  0 while workers run, since no collection starts by itself then). A run
  reclaims there when the text or the package's `eigs.json` would not fit. The
  code of a source provider can do any of this. Replay does not ask the
  provider, so what its code reads before it returns is not recorded: the text
  is. The inputs of a task or worker that this code starts are recorded, and
  the replay gives them to other code of the program (#3260), so start none in
  a recorded run. What the provider has kept, released, left in cycles or done
  on other threads does not happen in the replay, which near the cap can then
  refuse later or earlier than the recorded run. An error that the provider
  leaves pending fails the import, but not in the replay.
- **Observer gate sources:** the observer gate reads the modules a program
  loads by literal path before it runs, to decide whether the observer can
  stay off (docs/explanation/OBSERVER.md). Each module source it reads is recorded as
  `observer_source` with bounded `observer_source_chunk` records, and so is
  the reason it stopped reading, so a replayed compile takes the same
  decision from the tape.
- **File I/O failures:** an I/O failure from any file builtin records the
  complete `io` message (builtin, path, and `strerror` reason) in a
  one-string list. Because a successful `ls` can have that shape, its
  error record adds a trailing `null` tag. Replay recognizes these
  otherwise-impossible result shapes and re-raises the
  identical error without live filesystem access. The fixed-cap readers
  `read_text`, `read_bytes`, and `read_bytes_buf` instead record an over-cap
  file's observed size as a `VAL_INT` `N` record and reconstruct the error
  containing both size and active cap. Empty files remain ordinary successful
  empty string/list/buffer records.
  A read failure after a partial transfer records the same one-string
  `io` list as an open failure. This includes `md5_file` and stdin errors
  from `read_line`. A clean stdin EOF is still recorded as `null`.
  Replay raises the recorded error without consulting live stdin.
  Mutating file builtins return their taped success value or re-raise their
  taped `io` message **before** making any live filesystem call. Mutations whose
  payload is not represented on the tape (including `tensor_save`) are refused
  loudly under replay, also before opening their path.
- **Tensor files:** the executed table's `short-header` case records a
  two-string `[kind, message]`, for example with the path `input.tensor`:
  ```text
  N 0 tensor_load=["io", "tensor_load: 'input.tensor': short four-word header"]
  ```
  The error cases are [generated from the executed table](builtin-errors.md#tensor_load)
  and are **not restated here**. Its `tape: true` lines check byte-identical
  error replay. The runner removes existing regular-file or directory inputs
  before replay; `tape pairs` counts only those runs. Missing-path inputs are
  absent during recording too: their replays contribute to `tape replays`,
  but cannot prove that the error came from the tape.
  See [the table format](https://github.com/InauguralSystems/EigenScript/blob/main/tests/builtin_errors/README.md).
  A path that cannot be opened or is a directory records the standard
  one-string file-I/O error record, an over-cap header records `[rows, cols]`,
  and a load that raises nothing records `null`. Replay re-raises a recorded
  open or file error byte-for-byte.
  For every other structurally valid verdict, replay raises the
  same generic `io` file-read-boundary error before filesystem access; an
  over-cap verdict does not reconstruct its recorded `limit` error. Tensor
  payloads are untaped and are never read live during replay. Invalid path
  argument types consume no observation. The following nondeterministic call
  retains its own record.
- **Process:** `args` (command-line arguments — differ across
  invocations, so the recorded list is served on replay regardless of
  the live argv; #471)
- **HTTP extension:** `http_fetch` records one `N` value for the entire redirect
  chain, the final `{status, headers, body, url}` dict on success, or `[kind, message]` on an
  attempted exchange's error (`kind` is `"io"`, `"limit"` or `"value"`). A
  malformed `EIGS_HTTP_FETCH_MAX_BODY` is a recorded `"value"` error: the
  configuration is checked after the replay seam, so replay raises the recorded
  error even when the variable is now unset or valid. `http_post` records its
  body string, or the same error-list shape with its own message prefix. Both
  calls preserve NUL bytes using the existing \x00 escape. The result
  type distinguishes a successful response from an error list. Replay
  requires all four `http_fetch` fields, including the final URL string.
  Re-record older three-field answers before replaying them.
  Large values use the existing `C` continuations; the format version does
  not change. Argument-only refusals precede the tape seam and write no
  record; replay raises them again from the arguments. `http_post`'s two
  legacy early returns (invalid outer shape and non-HTTP URL prefix) still
  record `""`. Replay returns a recorded answer or raises the recorded
  kind and whole message before library loading, sockets or file creation;
  an unservable record raises and never falls back to live I/O.
  `http_respond` reads only program values and sets the current response;
  it writes no tape record. On the answering thread, `http_request_body`
  records the body string (with `C` continuations for large bodies). Embedded zeroes use the same escape.
  Each returning `http_request_header` call records its whole list in one
  `N` record (with `C` continuations for a large list). Argument and request
  context refusals precede the tape seam and write no record (#2373).
- **Network extension (#414):** `net_listen`, `net_port`, `net_accept`,
  `net_dial`, `net_recv`, `net_send`. Every environment outcome is a
  recorded *value* — `null` for failure/timeout, a number or buffer for
  success — never a live-path-only raise, so a `catch` cannot desync
  the record stream (the `read_bytes_buf` lesson). The whole family is
  TAKE/RECORD-wrapped: under `EIGS_REPLAY` the tape is taken **before
  any socket call** — the replay run creates, binds, connects, reads,
  and writes **nothing** (verified by strace: zero socket-family
  syscalls), which is what "replay last night's flaky network failure
  with the network gone" means. `net_recv` caps at 8192 bytes per call
  so every `N` record fits the 64 KiB budget, the same discipline as
  `audio_capture_read`. `net_send` is a *recorded write*, like `mkdir`:
  its observable effect on the program is its result (bytes sent), and
  the peer's future responses are themselves on the tape — so under
  replay the send is **suppressed** (recorded count served, nothing
  written) and the replayed world stays consistent. That is the
  deliberate contrast with the #148 subprocess family below: a
  so suppressing it would be meaningless. (`net_close` is deterministic
  and untraced — under replay no socket exists and it is a natural
  no-op, the `audio_capture_close` shape.)
- **`gfx_driver`** records the SDL video driver name or `null` (#3406).
  Window creation runs live, so replay can return a recorded driver name
  even when `gfx_open` fails on the replay host.
- **Rendered pixels (gfx extension, #823):** `gfx_read`. Renderer output
  depends on the font rasteriser, the driver and the backend, so the pixel
  a render-decode oracle reads back is a device input and takes the
  TAKE/RECORD pair.
- **Graphics clock (gfx extension):** `gfx_ticks` returns the milliseconds
  since SDL started (`0` when SDL is not loaded), a clock reading like
  `monotonic_ms`, so it takes the TAKE/RECORD pair too.
- **Audio stream depth (gfx extension):** `audio_stream_queued` returns how
  many samples are still queued on the live output stream (`0` with no
  stream open). A refill pump steers on it, so the depth is recorded and
  replay serves it, which keeps the pump deterministic under `EIGS_REPLAY`.
- **A REJECTED argument consumes no record** (#1007). `audio_capture_open`,
  `audio_capture_read`'s siblings and `gfx_read` all place their
  argument-type guard *above* `TRACE_NONDET_TAKE`, because an argument's
  type is deterministic and so a rejected call is not a nondeterministic
  input. Placed below the TAKE, the capture run returns before
  `TRACE_NONDET_RECORD` and writes nothing while the replay run's TAKE still
  consumes one — every later record for that name shifts by one and the
  rejected call replays as a real device id or a real pixel, silently, even
  under `EIGS_STRICT=1`. Measured on `audio_capture_open` before the guard
  was hoisted: capture printed `0 2 null`, replay of that same tape printed
  `2 2 null`. Suite section `[133]` pins it.
- **Audio capture (gfx extension, #579):** `audio_capture_open`,
  `audio_capture_read`. Captured audio is a device input, so the whole
  capture chain is TAKE/RECORD-wrapped: under `EIGS_REPLAY` the tape is
  taken *before any SDL call* — replay never opens or reads a real
  microphone; the recorded device id and sample buffers (the `b[…]`
  encoding) are served instead. `audio_capture_read` retains its 2048-sample
  per-call device-read bound; those values fit one `N` record without needing
  v9 continuation records. Drain loops
  ("read until empty") replay faithfully: one record per call, empties
  included. (`audio_capture_close` is deterministic — always `null` —
  and untraced; under replay it is a no-op because no device was
  opened.) The audio *output* device (`audio_open`) is deliberately
  untraced: playback is a side effect that replay re-performs live,
  like `print`. The residual gap — `audio_open`'s
  environment-dependent return (`0` on a machine with no audio) can
  steer a branch differently on replay — is accepted for now; closing
  it would change how existing tapes replay.
- **Audio noise (gfx extension, #1803):** `audio_noise`. Its samples are
  drawn from the shared `drand48` stream behind `random`, so
  `seed_random` pins them, and they are recorded. One call can return
  far more samples than one record holds (about 3,000; a 30-second
  burst is over a million), so a call writes consecutive
  `N audio_noise=[…]` records of at most 2048 samples each. The first
  record shorter than 2048 ends the call: a count that is a multiple of
  2048 ends with an empty record, and an empty call records `[]`. Replay
  serves the recorded samples, and the call's extent, off the tape
  whatever sample rate the device gives (`audio_open` negotiates it). A
  rejected argument consumes no record, as above, and neither does a
  refused duration (#1767: more than 30 seconds, or a sample count that
  does not fit an `int`, raises `value`). Both are refused before the
  tape is read or written, so a replay refuses the call again instead of
  taking the next call's records. `audio_open` refuses rates above
  71,582,788 Hz (#1821), so the sample-count branch cannot reject at any
  accepted device rate and the verdict does not depend on untaped device
  state. Before #1803 the samples came from
  libc `rand()`, seeded from the clock and recorded nowhere, so a replay
  drew new ones at exit 0.

The hook is the `TRACE_NONDET_RET` macro in `src/trace.h`, used at
every nondet return site — adding a new nondet builtin means wrapping
its return in the same macro. A builtin that *builds* its return value
(a list, buffer, or dict) before returning uses the `TRACE_NONDET_TAKE`
/ `TRACE_NONDET_RECORD` pair instead (`args` does): the early `TAKE`
short-circuits under replay before the value is built, so the live
construction is neither run nor leaked.

## Non-Replayable Builtins (issue #148)

Some nondet builtins are *not* wrapped, and **fail loudly** when
called under `EIGS_REPLAY`. They sit on the wrong side of the replay
boundary because the tape's recorded return value does not pin down
the host-side causal structure the call depends on — re-running the
underlying source under replay would re-execute real side effects
that the original tape neither captured nor re-creates:

  Replaying a recorded fd is meaningless — the child process from
  the recorded run does not exist; forking a fresh one would change
  the world a second time.
- **Bulk-output exec:** `exec_capture` — same reason. The tape
  carries the captured stdout, but the child fork would still happen,
  and its real side effects (writes outside the captured pipe, file
  changes, network calls) would re-run.
- **Concurrent channel receive:** `recv`, `try_recv`, `recv_timeout`.
  Channel ordering depends on the live scheduler — replay against a
  tape with a different interleaving would deadlock or silently
  diverge.
- **EigenStore:** the entire `store_*` family. A store handle represents a
  live file and its mutable catalog, so recording the numeric handle cannot
  reconstruct either its lifetime or its contents. Replay refuses
  `store_open` before opening or creating a database; it likewise refuses
  every query, write, close, and catalog operation after validating an
  already-live handle but before any file or catalog access (relevant to embedders that enable replay mid-state).
  Consequently a database may be changed or absent during replay without
  being read, recreated, or modified.
- **PostgreSQL:** the entire `db_*` extension family. A connection and the
  database it addresses are external mutable state absent from the tape;
  replay refuses before connecting, querying, or executing SQL.
- **Temporary-file creation:** `mktemp`. Its fresh pathname is host state and
  the call creates the named file. Replay refuses before creating anything;
  ordinary execution still creates a file that the caller can remove with
  `remove_file`.

These builtins raise a catchable runtime error under
`EIGS_REPLAY`, with the message format
`"<fn>: not replayable under EIGS_REPLAY (<boundary> boundary; see
docs/reference/TRACE.md)"`, where `<boundary>` is `subprocess/concurrency`, `store`, or
`filesystem`.
Programs that need to be replay-safe
must guard these call sites or avoid them entirely.

A boundary refusal is a **clean exit, never a signal**: uncaught, it ends
the program with exit status 1 like any other runtime error; caught, the
program continues. That holds on every thread — a refused `recv` on a
`spawn`ed worker that runs the builtin directly (`spawn of [recv, ch]`)
used to die by SIGSEGV after printing the diagnostic (#1112: the worker
has no VM, and the uncaught-error printer dereferenced it); it now prints
the diagnostic and the process exits 1, because an uncaught death on a
worker fails the run (docs/reference/SPEC.md "Concurrency"). A signal exit under
`EIGS_REPLAY` is a runtime bug, and `tools/replay_diff.sh` — the
same-binary record/replay differential CI runs over the whole corpus —
fails on any signal exit in either arm regardless of what the arm
printed; the diagnostic text never excuses a crash.

Ordinary nondeterministic calls on script workers consume their causally bound
stream; independent embedding threads use stable host keys. An unbound caller
raises instead of mixing taped and live values. The separate `recv`/subprocess
replay boundaries above remain unchanged. See
[Threads and states](#threads-and-states-1142-1143).

## Replay Semantics

With `EIGS_REPLAY` set, each nondet builtin call takes the next `N`
record from the tape instead of invoking its underlying source. The
contract:

- **Replay may be recorded.** Setting `EIGS_REPLAY` and `EIGS_TRACE`
  together writes every successfully served `N` record to the new tape, in
  serve order. A replayed value is the new run's external input, so retaining
  it makes the new tape reproduce that run; for an unchanged single-stream
  program the input and output tapes are byte-identical. Explicit
  non-replayable markers are not served values and are therefore not copied.

- **Strict ordering within each bound stream.** The recorded sequence of
  that stream's nondeterministic calls is the contract; other streams' values
  remain queued when physical tape order differs from execution scheduling.
- **Lenient names.** If the builtin name doesn't match the record's
  name, a warning is logged to stderr but the recorded value is used
  anyway — names are for human-readable debugging. Set
  `EIGS_REPLAY_STRICT=1` to make a mismatch fatal instead: the
  process reports the divergence and exits with status 3. Use it in
  harnesses where tape/program drift should fail loudly rather than
  produce a subtly wrong replay.
- **Loud exhaustion.** A missing next value or later `V` boundary raises
  an I/O error by default. With `EIGS_REPLAY_STRICT=1`, file replay exits
  with status 3 even inside a `try`. Neither mode falls back to a live source.
- **End of run.** Strict file replay reports the first unread `B`, `N` or
  `C` and exits 3, including when another stream caused read-ahead.
  The initial root declaration belongs to the opener even without a call.
  Lenient replay permits a shorter run.
- **Malformed records** are refused. An explicit non-replayable value marker
  retains its documented live fallback; malformed ordinary values do not.

All value shapes round-trip: numbers, null, booleans, strings, lists,
dicts, and buffers (including nested containers).

Regression coverage: `tests/test_replay.sh` — each case mutates the
underlying source (e.g. rewrites the file `read_bytes` read) between
record and replay to prove the value comes from the tape.

## Every Failure is a Tape (`--test --trace-on-fail`)

Record each test as it runs so you can reproduce a failing test with the
same inputs.

```
$ eigenscript --test --trace-on-fail tests/
  FAIL  tests/test_solver.eigs  (exit 1)
        roll: 0.297357521
        replay: EIGS_REPLAY=/tmp/eigen_bNGhgd eigenscript tests/test_solver.eigs
```

`--test --trace-on-fail` records each test into its own tape (`--trace <path>`,
the CLI twin of `EIGS_TRACE`). A passing test discards its tape; a failing one
keeps it and prints the exact `EIGS_REPLAY=<tape> …` invocation. Running that
line re-drives the failure with the *same* recorded nondeterminism — the random
draw, the clock read, the file bytes — so a flake reproduces on the first try.

The canonical loop: **failure → replay → interrogate**. Once you are replaying
the exact run, the temporal interrogatives read its history — `prev of x`,
`state_at`, and the `--step` tape-stepper ([DEBUGGING.md](../guide/DEBUGGING.md)) — so
you inspect the trajectory that actually failed, not a fresh one that might
not. The stepper reads the tape directly (no replay needed): step
forward/back over its L records, reconstruct bindings from its A records,
and watch each binding's observer-trajectory label at any point.

Under `--json`, each result carries a `"tape"` field for CI to archive as an
artifact. The human form prints the replay line.

If a test writes more than 10 MiB to stdout, the runner stops it, discards
the unfinished tape and continues with the next file. A capture failure
reports the reason, sets `exit_code` to -1 and includes `capture_error` in
the JSON result. With `--trace-on-fail` the tape field is empty in this case.

**Same-version enforcement.** A tape is a reproducer for the EigenScript
version that recorded it, and since #411 the runtime enforces that
mechanically: replaying an archived tape after a version bump refuses loudly
instead of silently diverging (see [Format Versioning](#format-versioning-411)).
Archiving jobs need only keep the tape — it names its own version on line 1.
`EIGS_REPLAY_STRICT=1` additionally turns a name mismatch, missing stream value
or unconsumed input into a fatal error.

## Threads and states (#1142, #1143)

The tape is **per-process**, not per-thread and not per-`EigsState`. Two
`spawn` workers, or two embed states, write the same file or the same
sink. That is load-bearing (EigenOS M11's journal, a host that wants one
trace of every connection) and it used to be unsafe: `tp_putc` emitted
byte-by-byte with no mutex, so concurrent recorders tore lines, overflowed
the 4096-byte sink buffer, and mixed taped and live values on replay.

The contract now:

- **A record is an atomic unit.** A process-wide tape mutex is taken once
  in `tape_emit_begin` and released in `tape_emit_end`, so it is held for
  the whole of every record emission (`L`/`A`/`N`/`S`/`B`/`C`, the
  `V` header, the line-stamp/scope-dedup state update, the commit) and for
  the whole of a replay take (read + parse + exhaustion shutdown). It is
  never held across an EigenScript-level call or a blocking builtin.
  Records are formatted directly into ONE process-wide output buffer under
  that mutex, so the sink is handed exactly one complete record per call
  and the tape file sees one `fwrite` per ~32 KiB instead of one stdio call
  per byte. That is what pays for the mutex: on a 613,506-record
  single-threaded tape (n=5 interleaved, CPU-time medians) the mutexed path
  is **3.4% faster** than the pre-#1142 lock-free `fputc` path, and the
  tape bytes are byte-identical.
- **The arm/occurrence generation is published, not raced.** The recorder
  consults `g_arm_all`/`g_arm_gen` in `prev_record_assign` before it takes
  the tape lock, and `trace_shutdown` widens them; those are ACQUIRE loads
  paired with RELEASE stores, and shutdown publishes the wildcard BEFORE
  freeing the name set so an acquiring reader short-circuits instead of
  walking freed names.
- **Replay is stream-local.** Each caller consumes only `N` records carrying its assigned `stream_id`; interleaved records for other streams are queued under the tape mutex. A missing stream or mismatched next record is loud in strict replay rather than borrowing another stream.
- **Who shuts the tape.** `trace_shutdown` / `eigs_trace_shutdown` is
  process-wide. `eigs_close` calls it only when it is closing the last
  live `EigsState` — and *deciding* that is the same atomic step as
  decrementing the count (`eigs_process_state_release`, under
  `src/state.c`'s attached-state lock), so two states closing at once
  cannot both read "2 others live" and leave the tape open with zero
  states. Exactly one closer, the one that takes the count to zero, shuts
  the tape. The answer exists ONLY as that call's return value — there is
  no close-path count read, because read-then-decrement is the TOCTOU
  itself. The window is a few instructions wide and unobservable from any
  harness (0 kills in 2000 barrier'd double-closes, on the fixed tree and
  on the planted bug alike), so the class is closed by construction and
  gated structurally: `tests/test_trace_mt.sh`'s `close-count-toctou`
  rows fail on any count read inside `eigs_close`, or on the bare counter
  gaining a second caller. A host that used the fine-grained `eigs_state_new` /
  `eigs_state_destroy` API, or that wants the tape closed while states remain,
  calls `eigs_trace_shutdown` (docs/reference/EMBEDDING.md).
- **One record per sink call.** `sink_flush` splits the emit window at
  every newline, under the tape lock, so an embedder's callback receives
  exactly one complete newline-terminated record per call even when the
  record was staged behind a scope transition. The
  byte stream over all calls is unchanged; only the call boundaries are
  (`src/eigs_embed.h`, docs/reference/EMBEDDING.md).
- **The session header is emitted under the same lock that publishes the
  sink.** `trace_set_sink` takes the tape mutex, stores the callback and
  its user pointer, and commits the `V` record before releasing — so the
  FIRST call a freshly installed sink ever receives is its own header,
  even when a sibling state is recording flat out at the moment of
  installation. Gated by the `set-sink-header` case in
  `src/embed_concurrent.c` (every install gets a fresh sink context; no
  record may precede its `V`, and no sibling record may overlap the
  header's hand-off), mutant `set-sink-header-unlocked`.
- **A sink-only tape holds no memory.** With no `EIGS_TRACE` file open —
  the freestanding profile, and every embedder — the record staging area
  rewinds after each hand-off, because the sink already owns those bytes.
  The tape's memory footprint is therefore a function of the largest
  RECORD, not of the tape's length: measured flat at 64 KiB across 12 MB
  of sink bytes, against 16 MB for the same run with the rewind removed.
  Gated by `sink-only-bounded` in `src/embed_concurrent.c`, mutant
  `sink-only-no-drop`. It follows that an embedder has **no buffered
  tail**: every record reaches the sink inside the call that emitted it,
  so a host that exits without `eigs_close`/`eigs_trace_shutdown` loses
  nothing (measured by the `exit-tail` case — two forked children, one
  tearing down and one falling out of `main()`, identical streams except
  for their independent dictionary keys).
  The `atexit(trace_shutdown)` in `trace_init` is the **CLI's** flush of
  the FILE tape's staging buffer and nothing else; `trace_init` has one
  caller in the tree, `src/main.c`, so no embedder ever reaches it.

Coverage: `tests/test_trace_mt.sh` (worker-tape parse, replay-workers:
two worker streams replay from one tape and a malformed stream tag refuses
with exit 3, single-worker control, parser `--selftest`), `make
embed-concurrent` (sink byte accounting, close-while-
other-runs, concurrent close, owner-only take, shutdown-while-sibling,
serialized take, take-under-lock, set-sink header, sink-only memory bound,
exit-tail), `tests/test_tsan.sh` (worker-tape with `EIGS_TRACE`,
replay-workers, embed-concurrent), `tools/mutants.sh` (`bash tools/mutants.sh trace_mt`; fourteen
mutants, each killed 10/10). The sink cases force the two
states to overlap with a per-round barrier and FAIL with a named
"no interleaving observed = inconclusive run" verdict rather than passing
vacuously when they did not.

Four properties are gated STRUCTURALLY rather than by hoping a scheduler
window tears — each because the honest kill rate of the timing-based
version was measured and found to be luck:

1. the close decision's SHAPE (see above), because the window itself is
   unobservable (0 kills in 2000 barrier'd double-closes);
2. that the sink callback fires under the tape mutex — one callback per
   thread per round is gated on a bounded rendezvous, so two callbacks
   that overlap prove the flush left the critical section;
3. that `eigs_replay_take` runs under the same mutex — an emitter's sink
   callback blocks for a bounded window while the other thread attempts a
   take, and a take that COMPLETES inside that window is an overlap
   (0 of 80 here, 80 of 80 with the take unlocked). This replaced a
   ThreadSanitizer report that a critic measured surviving 1 train run in
   10;
4. that the `V` header is emitted under the lock that publishes the sink —
   no record may reach a fresh sink before its own header (0 of 24 here,
   24 of 24 unlocked).

The sink-only memory bound is not a timing property at all: it is a
single-threaded reading of the staging buffer's capacity before and after
12 MB of tape.

## Format Versioning (#411)

Format **v16** requires a 32-digit lowercase hexadecimal dictionary key in
each V header. Hosted runs normally draw one 128-bit key per process from the OS. An
embedding host may supply it first with `eigs_set_hash_key`, and the
freestanding profile, which has no OS entropy, requires that (#3112). The
same key places names in environments and module namespaces.
For measurement only, the CLI accepts `EIGS_HASH_KEY` in the same format
as the header. Never set it for services accepting untrusted keys.
The CLI overwrites the value in place and removes the variable from its
environment once it has read it, so the script cannot read the pin with
`env_get`, a child cannot read it back through the parent's
`/proc/<pid>/environ`, and a child process draws its own random key (#3183).
The guarantee covers only the CLI's own environment: a process that
launched it with the variable set (a shell, `make`, a CI step, or a tool
such as Valgrind that hands the program a copy of its environment) still
holds the value, and a child can read that ancestor's environment.
`EIGS_REPLAY` preflights the tape before CLI state creation and takes the
process key from its first header, overriding a valid environment key.
This fixes compiler and name table placement for the life of the process.
Replay restores each session key for newly created dictionaries. Existing
dictionaries keep their indexes across embedded session changes.
The key controls lookup placement only. Iteration, printing and JSON
encoding follow insertion order, so replay is exact under any key.

An `EIGS_TRACE` file is created with mode 0600 whatever the umask, and an
existing regular file is narrowed to 0600 before recording (#3112). While the
program runs, the header's key field holds 32 zeros; `trace_shutdown` (normal
exit, `exit`, or an error exit) writes the real key over them in place. A
program therefore cannot read its live key from its own tape, through a file
builtin or a subprocess. A complete tape written to a pipe or device
replays under the all-zero key. A process killed before shutdown leaves the
placeholder in place. Without an end record, both strict and non-strict
replay reject the cut session with status 3, regardless of the key.
Use a fresh path in a private directory. Narrowing an existing file's mode
cannot revoke access through descriptors already open for reading.
An embedding sink receives the live key
in its header at once: the host owns those bytes. Keep finished tapes private
all the same; they hold everything the program read.

Since v15, the writer records a registered host callback that raises as
`N <stream_id> <name>=!["kind","message",payload,line,"diagnostic"]`. The leading `!`
distinguishes a raise from any returned value. The list uses the usual
value encoding and continuation framing. The payload is the saved catch
value when present and `null` otherwise. The original line and formatted
host diagnostic survive nested calls.

Uncapped tapes use **v16**. With a heap cap the writer uses **v18**,
so a v16-only reader refuses the tape before it can expose an unsorted
listing. Re-recording a v18 input keeps v18 even without a heap cap,
because replay copies encoded records. Install a v18 memory source before
opening the recording sink. An existing v16 sink cannot change its header.
Both readers accept v16 and v18 with a matching runtime version. **v18**
(#3182) added to v17 the refusals and reclaims of `import` and `load_file`.

A heap refusal while building the result
of `ls`, `args`, `gfx_read`, `http_request_header`, `http_fetch` or
`read_bytes_buf`, or before reading the text of a module (`load_file_source`,
`import_source`), extends the five diagnostic fields with four integers:
`pending` (0 or 1), `room` (bytes above the cap, zero when disarmed, at most
eight 64 KiB slices), the cumulative number of full refusal scans and the
bytes of program allocation since the last scan (saturated at 4 MiB). For example,
`!["limit", "heap cap exceeded", null, 10, "heap cap exceeded", 0, 131072, 1, 4096]`.
Replay releases the decoded diagnostic and restores the allocation interval.
It runs cycle collection if the scan count advanced and retires sole pins
otherwise. The refusal of a module ends with the seven integers of its metadata
instead of the last two, and replay does what they say.
The pending bit and recovery allowance apply to the replay process's cap.
Seven-field v16 raises carry only the pending bit and allowance.
The partial result is discarded on live unwind and never built on replay.
Older five-field builtin raises lack this state and retain the single
recovery step as a best effort. Older readers reject the extended raise.
Successful capped `ls` records preserve directory order so growth charges
see the same filename lengths. Live sorts after writing the record.
Replay sorts after decoding it. The program sees sorted names in both modes.

Only raised payloads admit opaque placeholders. `<fn>` and `<builtin>` raise a value error on invocation.
`<bytes>` and `<text>` restore empty byte buffers and text builders. In both recording
and replay, cycle back-edges, weak references and runtime handles become
`null`. The runtime tags channel, thread and store dictionaries and numeric
task and socket handles when it creates them. Matching keys or numbers in
user data do not confer a handle type. These substitutions affect only
the catch value. Replay consumes one input and raises at the callback
site without invoking the host, leaving the next input for the next call.
Only successful returns are checked against the declared return kinds.
Re-record older tapes. Version 14 could expose stale resource IDs.

All task and channel operations require tagged handles from `task_spawn`,
`task_self` or `channel`. Arithmetic results, literal zero and rebuilt
dictionaries raise `type_mismatch` before lookup. To address main, save
its `task_self` result. If the visible channel ID or generation differs
from the handle's private identity, channel operations including
`channel_closed` raise `value` with `stale channel handle`. For a valid
handle to a reclaimed channel, `channel_closed` returns `true`.
An uncaught error in main stops the evaluation without running
outstanding cooperative tasks.

Assignment records still summarize containers by size. Replay rebuilds
frames and explicit causes from execution, so a reader needs replay to
inspect a chain.

**Before 1.0**, replay requires an exact match for both format and runtime
in `V <format> <runtime> <dict-key>`. A mismatch requires recording again. There is no
migration.

**From 1.0**, each runtime reads every format from the one frozen at the
1.0 tag (F1) through its own. The runtime string in `V` identifies the
recorder only. Adding record kinds or trailing fields requires a format
bump. Existing records keep their meaning. Readers refuse newer formats
and report an error for an unknown record kind even within a known format.

The guarantee is to **parse and serve** recorded values correctly. Whether
a program prints identical bytes on a newer runtime depends on
[language stability](../../README.md#stability). For example, the stepper
classifies recorded values with the current observer. The guarantee starts
with a CI gate at the freeze. The latest runtime must replay a committed
golden tape for each format from F1 onward, recorded by the release that
introduced it.

The language edition, tape format, opcode ABI (`EIGS_BYTECODE_ABI`) and
bundle archive `fmt` are independent of each other and of the release
number. The opcode ABI and bundle format remain private and unfrozen.
Their readers continue to reject incompatible versions.

**Current 0.x behavior and format history**

- Every tape's first record is `V <format> <runtime> <dict-key>`. The format integer
  (`TRACE_FORMAT_VERSION` in `src/trace.h`) bumps on **any** change to the
  tape encoding; the runtime string is the recording binary's version.
  History: **v2** (#539) added the scope-transition `S` records; **v3**
  (#1044/#1045 follow-up) added the observer-configuration `O` records.
  **v4** added flat stream IDs; **v5** added the mandatory `B` associations.
  A v4 tape cannot establish host/causal correspondence and is refused by
  replay, stepping and DAP under the same version-and-reject rule.
  **v6** (#1637) gives `true`/`false` their own type: the value encoding
  writes and reads them as bools. A v5 tape recorded a predicate builtin's
  answer (`file_exists`, `is_dir`, `mkdir`, ...) as `1`/`0`, so replaying it
  on a v6 binary would hand a number where the program now gets a bool; it is
  refused instead (covered by the existing replay kind-validation cases in
  `tests/test_replay.sh`). **v7** (#1885) added metadata plus bounded chunk records for `import` and
  `load_file` source, making module acquisition replayable without live reads.
  Main's **v8** (#1816) adds length-framed `N` values and `C` continuation
  records for answers larger than 64 KiB. The Phase 2 bank independently
  used v8 for exact int digit tokens, integral-float `.0` markers (#1758),
  and chunked module-source records (#1885).
  **v9** combines both v8 contracts: exact numeric kinds, replayable module
  sources, and length-framed oversized answers. An old main v8 numeric
  digit token denotes a float, whereas the Phase 2 reader gives it int kind,
  so either old v8 format is refused rather than silently reinterpreted.
  **v10** (#1758 R2.5) added explicit nonfinite float tokens and exact raw-NaN
  buffer bit tokens. **v11** (#2487) adds the required `E` record to each
  [file session](#file-sessions-and-recording-failures). The same v11
  development cycle added escaped scope and assignment labels and aligned
  UTF-8 chunk boundaries with EigenCore (#2334). Replay, stepping
  and DAP refuse tapes older than v16.
  Within a current-format tape, replay also refuses a recorded value of a kind its builtin cannot
  return, with exit 3 and a message naming the record, the builtin, the kinds
  it returns and the tape version. Every taped builtin declares its return
  kinds in one table (`k_tape_kinds` in `src/trace.c`; for example
  `random_normal` returns a list or null, so `random_normal=true` is refused),
  and `tools/tape_kinds_check.sh` fails when a taped builtin has no row. A
  name a host records through the embedding API declares its kinds with
  `eigs_trace_declare_kind` when it registers the function; replay refuses
  a record of an undeclared kind and a name declared nowhere
  (docs/reference/EMBEDDING.md; suite sections [0fb] and [0f5]).
- On replay, a missing header, a malformed (torn) header, a different
  format version, a different runtime version, an empty tape, or an
  unopenable `EIGS_REPLAY` path each refuse loudly — hosted replay exits
  with status 3 (the replay-divergence status), and `eigs_set_replay_tape`
  returns 0 without installing the tape. Replay never falls back to a
  live run: the user asked for a replay, and a plausible-looking live run
  is exactly the silent divergence the header exists to prevent.
- The embedding API refuses to install a replay tape while any live
  `EigsState` in the process owns live handles. The diagnostic names every
  live kind (sockets,
  files, stores, threads, channels, tasks, gfx, audio, database, and HTTP);
  close those handles
  before calling `eigs_set_replay_tape`; it also says when another state owns
  one. Liveness comes from resource state, not retained handle-table entries:
  closed channels, joined threads, completed or detached tasks, and closed
  stores, sockets, streams, windows, or audio devices do not block an install.
  A process whose states have no live handles may install a tape between
  evaluations. This is an install-time rule because a
  handle acquired outside the tape cannot be replayed deterministically, and
  merely suppressing its closer would leak the live resource. `EIGS_REPLAY`
  is installed during CLI startup, before a state can acquire handles, and
  therefore follows the same rule by construction.
- Every `V` in a multi-session journal must match. In a file, each
  subsequent `V` must immediately follow an `E`. The embed API checks all
  headers at install time and refuses a mixed-version journal up front,
  returning 0 and leaving the previous tape installed.

```
$ EIGS_REPLAY=old-v0.26.0.tape eigenscript sim.eigs
trace: tape recorded on EigenScript 0.26.0, this binary is 0.27.0 —
refusing to replay; a tape is valid only for the version that recorded
it (docs/reference/TRACE.md)
$ echo $?
3
```

There is no override flag. The tape is plain text: if you are certain a
tape is valid for this binary (say, two dev builds of the same tree),
editing line 1 is the override — a deliberate, visible act. The residual
honesty gap runs the other way: version *equality* is necessary, not
sufficient. Two different dev builds can share the string `dev` (or an
unreleased version), and the header cannot tell them apart — release
boundaries are enforced; dev builds are on their honor.

Regression coverage: the `version refuse` cases in `tests/test_replay.sh`
plant each mismatch class (format, runtime, missing header, empty file)
and require the exit-3 refusal. The test also checks a handcrafted v2
header under both `--step` and `EIGS_REPLAY`. `tests/test_trace_grammar.py`
checks malformed records in sessions with valid version and end records.

## Temporal Interrogatives and `state_at`

`prev of x`, the `at <line>` qualifier, and `state_at of line` query a
per-name assignment history (line-stamped, append-only) that is fed by
the same assignment hooks. This history is **independent of
`EIGS_TRACE`** — it is language surface, always on, no tape required.
The tape exists for cross-run reproducibility; the history exists for
in-run time travel.

- Outside sandbox execution, history tracks assignments at **every scope**,
  function locals included — the assignments that produce `A` records when
  tracing is on. Entries are keyed by name only (no scope qualifier),
  so `state_at` merges same-named bindings from different scopes into
  one stream, and a query can see a local of a function that has
  already returned.
- Recording is compile-gated: the compiler enables it when the program
  contains `prev of`, any `at <expr>` qualifier, or a reference to
  `state_at`. Programs with no temporal queries pay nothing per assign,
  except under `EIGS_TRACE` or in a replay under `EIGS_MAX_HEAP`, which
  turn on the assignment hook but keep no history — profiling showed
  the previous always-on recording cost roughly a third of a
  dispatch-heavy workload's runtime. Since a program cannot observe
  history without containing a query, the gate is invisible — with one
  edge: code compiled mid-run (`eval`, REPL) that introduces the
  *first* temporal query starts recording at that point, so assigns
  executed earlier are not visible to it. Aliasing `state_at` through
  a dict or eval-built string also hides it from the compiler's scan.
- The gate is **per name**, not whole-program (#827). Both history-reading
  forms — `prev of x` and `<kw> is x at L` — compile to a NAMED opcode
  carrying a compile-time identifier, so the set of names a temporal query
  can ever reach is known exactly, and assignments to any other name record
  nothing. This is what stops a `prev of v` sitting in a function nothing
  ever calls from taxing every assignment in the program. The wildcard
  covers `state_at` and explicit recording without a named target (the REPL,
  `record_history of 1`). Opening a tape enables assignment output without
  retaining extra history, so recording cannot keep weak targets alive. Tape
  output stays armed after `record_history of 0` stops requesting in-memory
  history. Its return value reports only the preceding in-memory request.
  Arming only ever widens within a session — a name armed mid-run by `eval` starts recording from
  that point, the same edge the whole-program gate already had.
- **History demand and name filtering are separate.** The VM and JIT
  check for temporal demand before retaining a store. Opening a tape
  alone emits assignments without retaining values. Compiler-produced
  chunks carry `EigsChunk.compiler_scanned` and filter history by armed
  name. Trusted `vm_run_bytecode` descriptors arm their own temporal
  reads but conservatively record every name when history is requested.
  Explicit `trace_assign` calls from AOT code and embedders request
  history directly and require no arming outside sandbox execution.

  The pruning below bounds history size in both cases. Retained entries
  are strong owners until they are replaced or pruned. Coverage lives in
  `tests/test_temporal_producers.eigs` (suite `[70e]`, the descriptor
  producer) and `src/embed_smoke.c` (`make embed-smoke`, the AOT's exact
  C-level shape, with no source compiled anywhere in the process).
- **Sandbox execution does not contribute to shared temporal history**
  (#1575), matching its existing refusal of shared temporal reads. The history
  writer returns before retaining names or values, allocating table entries,
  or updating assignment/occurrence counts. Its observer-snapshot writer also
  leaves existing host entries untouched. This applies to filtered and
  unfiltered producers even when a host has armed a name or wildcard recording.
  Ordinary `A` records still emit to an open tape; their encoding is unchanged.
  Outside the sandbox, producer history and observer snapshots resume normally.
  `tests/test_trace_history_boundary.c` checks the boundary with fixed immediate
  values and direct producer calls, without executing descriptor programs.
- When the compiled program contains a `where`/`why`/`how ... at`
  query, each history entry also stamps an observer snapshot
  (entropy, dH) at assign time, so the observer-derived
  interrogatives answer historically with exactly what a live query
  at that moment would have returned. The capture is compile-gated:
  no such query in the program, no per-assign cost.
- `state_at of line` walks every tracked name's history backward and
  returns a dict of each binding's value at or before `line`.
- **A backward query is TEMPORAL, not line-keyed.** `<kw> is x at L`
  returns the value from the most recent assignment whose line is `<= L`
  — which is *not* "the value at the greatest line `<= L`". Assign at
  line 12, then at line 5, then ask at L=15: the answer is the line-5
  value, because that assignment happened later. Any representation that
  keys the history by line answers the line-12 value and is wrong.
- **The history is bounded by the program TEXT, not by runtime** (#827).
  It used to be append-only and uncapped, holding a reference to every
  value ever assigned: a program that merely mentioned `prev of` grew
  linearly until the machine died. It is now pruned at append time, with
  no change to any answer, because most entries are provably unreachable:

      entry i is dead  <=>  some later entry j has line[j] <= line[i]

  (any `L` that admits `i` also admits `j`, and `j` wins for being later).
  What survives are the strict suffix minima of the line sequence, so the
  live entries are sorted by line and can never outnumber the distinct
  source lines that assign that name. A loop that reassigns one name a
  billion times keeps ONE entry — and pins one value instead of a billion.
  Two facts that pruning would otherwise lose are carried explicitly, so
  the answers are identical: each live entry stores its own
  execution-order predecessor (`prev of x at L` wants a value that is
  usually pruned), and a per-name `(line -> count)` histogram carries
  `when is x at L`, which counts pruned assignments too.
  **Nothing about the tape changed**: `A` records are written by
  `trace_assign` independently of the history table, one per assignment
  as before. Tapes recorded
  before and after #827 are byte-identical, so no format-version bump
  (#411) — this was a retention bug, not a format one.
- Backward queries (`at`, `state_at`) are therefore a binary search over
  a line-sorted array — `O(log D)` where `D` is the number of distinct
  assigning lines. This replaced the periodic line-floor segment index,
  which existed only to make scanning an unbounded array survivable.
- **`when <n>` addresses an occurrence, and needs its own storage** (#868).
  The pruning above is exactly what makes a loop body unaddressable: the
  surviving entry for a line assigned N times is the Nth, so
  `what is x at <body line>` answers the last iteration and the other N-1 are gone. That
  is correct for a line-keyed question and useless for the question people
  actually ask ("what was `x` on iteration 2"). Source lines are the wrong
  address space for it — not injective over executions, and shifted by any
  edit above the query.

  So `<kw> is x when <n>` indexes the **nth recorded assignment**, and rides
  a separate per-name **ring buffer** that survives the pruning. Its bound is
  a fixed window rather than reachability: the last `EIGS_OCC_WINDOW`
  assignments (default 256) per armed name, so retention is again independent
  of how long the program runs. Memory is `window x armed names`, and the
  ring pins that many values — which is why the arming tier below is the
  narrowest of the three.

  The two empty answers are deliberately different. An ordinal that has not
  happened yet is `null`; one that aged out of the window **raises**. They
  cannot share a representation: the runtime *had* the evicted value and
  dropped it to stay bounded, and reporting that as `null` would be a
  confident wrong answer rather than a missing one.

  The ordinal space is the history's own recorded-assignment counter, and
  the unqualified `when is x` now reports the same number (#908). It did
  not always: `env->assign_counts` skipped assignments made inside an
  `unobserved:` block while the history counted them, so the two disagreed
  by exactly that many and an ordinal computed from `when is x` was short
  by the same amount. Resolving it downward was not open — this form has to
  index what was actually recorded, because that is the only counter that
  can address a stored entry, and dropping unobserved assignments from the
  ordinal space would leave a hole in it: the write happened, its value is
  retained and readable, and it would have had no address. So the count
  came up to the history instead, at both the interpreter and JIT bump
  sites. The two counters are still two (one per-binding in the env, one
  per-name in the history table, and the env's is maintained only on the
  slow write paths the compiler forces interrogated names onto) — they are
  now required to agree.
- **Occurrence arming is the third and narrowest tier** (#868). A name gets a
  ring only if a `when`-qualified query named it at compile time. Unlike the
  line-history arming there is no wildcard. Both `state_at` and
  `spawn` widen the history to every name, and letting them widen this
  too would put a ring on every binding in the program — the whole-program
  over-arming #827 was filed about, reintroduced by the back door. Those
  forms are all line-keyed and answer fine from the pruned history.
- Per-assign cost of the history: one cache line + a pointer compare
  (for the thread's own copy of a name; others are looked up by text),
  plus the pop-while that retires the entries the new assignment kills
  (amortized O(1) — an entry is pushed once and popped once).
- **The history is per-thread; the tape is per-process** (#739). The
  history table is keyed by *interned name pointer*, and the intern
  table lives on `EigsThread`, so two threads' `x` were never the same
  key — per-thread is the only scope on which the table is coherent,
  and it needs no lock because only its owning thread touches it. The
  key is the thread's own copy of a name. A function from another thread,
  or from a finished `sandbox_run`, has other copies, so its names are
  found by their text. The table is
  released by `eigs_thread_detach` (and by `trace_shutdown` for the
  process owner's own thread, which must run before the global env dies
  — the slots it drops can reach the env).
- **`trace_shutdown()` is process-wide and a worker must never call
  it.** It closes the one tape, drops the embed sink, and shuts down
  the replay reader. Every `ext_http` connection worker used to call it
  on finishing a request: the first request served closed the tape, so
  every later request's records were silently dropped (measured: one
  record for four hundred requests), an embedder's sink was
  unregistered by whichever request arrived first, and prev-table slots
  recorded by other still-live threads were decref'd. A worker that
  wants to clean up after itself wants `trace_thread_release()`, which
  touches only its own history. Nothing about the tape *encoding*
  changed here, so no format-version bump: this was an ownership bug,
  not a format one.

Language-level syntax and examples: [SYNTAX.md](../explanation/SYNTAX.md),
[formal grammar](SPEC.md#formal-grammar).

## Debugger Step-Back

The graphical debugger (`examples/debugger.eigs`) offers F8/F11
history navigation while paused. That layer does **not** read the
trace tape: the tape tracks host-VM globals, and the meta-circular
interpreter has its own env dict — so the debug hook captures its own
`(line, env-snapshot)` pairs per statement, FIFO-capped at 10 000
steps.
