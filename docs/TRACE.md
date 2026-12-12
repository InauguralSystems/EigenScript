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
round identically in the last bit; see [FREESTANDING.md](FREESTANDING.md#mini-libclibm-exists-since-2026-07-02)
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
| `V <format> <runtime>` | Version header — always the first record (e.g. `V 11 <version>`). Here `<version>` is the version of the binary writing the tape. Stamped once per tape-open; a journal appended across sessions carries one per session. See [Format Versioning](#format-versioning-411). |
| `B <stream_id> <lifetime> <state> <spawn_base> <origin>` | Stream association, before that stream's events. Describes state grouping and host/causal correspondence; folded as metadata by stepping, never a source-line stop. See below. |
| `L <stream_id> <line>` | Source-line event (from `OP_LINE`, and when native code that ran EigenScript — a builtin's callback, an embedder's eval — gets control back: the line it entered with, so an assignment it makes next is filed under the same line on the tape as in live history, #1434; v5 carries the stream ID shown here). Duplicate lines within the same stream with no intervening `A`/`N` in that stream are deduped — the compiler emits per-statement LINEs and bare repeats are noise. |
| `S <stream_id> <fn> <depth> <serial>` | Scope transition (#539 v2): the `A` records that follow belong to this frame instance — `<fn>` is the chunk name (`<module>`, `<lambda>`, or the function name), `<depth>` the 0-based frame depth, `<serial>` a per-thread monotonically increasing frame-instance id stamped at frame push. Emitted lazily with the same dedup discipline as `L`: only when the frame owning the next assignment differs from the last `S`, so the byte cost lands at call boundaries that actually assign. Two invocations of the same function carry different serials — their local streams never merge. Skipped on replay; folded by `--step`. |
| `A <stream_id> <name>=<value>` | Assignment delta: a binding changed. Fires at **every scope** — function locals included — and is scope-qualified by the preceding `S` record, so a function-local `i` and the top-level `i` are separate streams (`--step` resolves names innermost-first along the reconstructed call chain, with shadowing). |
| `N <stream_id> <fn>=<value>` | Nondeterministic builtin return — the replay-determinism substrate. |
| `C <stream_id> <bytes>` | Immediate continuation of an oversized `N` value (v9). See [Value serialization](#value-serialization). |
| `O <stream_id> cfg <dh_zero> <dh_small> <window> <scale>` | Observer configuration in force (v3). Written whenever the state's observer knobs differ from what this stream last announced, before its next `L`/`A`/`N`/`O win` record. See [Observer Configuration](#observer-configuration-10441045). |
| `E` | End of one complete file session (v11). No stream ID or payload. The embedding sink omits this record. |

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

Line/dirty, frame/native scope and last-emitted observer configuration belong
to one recording stream/session binding. Each `V` resets those caches as well
as the numeric namespace. Direct native `N` records resolve that same binding
and announce configuration/scope even without a preceding `LINE`. Native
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

Format **v11** retains v10's exact `inf`, `-inf` and `nan` float tokens. The `nan`
token reconstructs the canonical bits `0x7FF8000000000000`. The spelling is
case-sensitive; `Infinity`, signed/payload NaNs, and decimal overflow such as
`1e400` are malformed tape numbers. Decimal finite values keep their existing
kind markers and exact int digits.

Raw buffer cells have an additional **buffer-only** token,
`bits(<signed-int64>)`, for a noncanonical NaN payload. The integer carries
the cell's exact two's-complement bits, just like `buf_get_bits`; for example
`b[bits(9218868437227405313), nan, inf]`. This token is invalid for a scalar,
for a finite cell or for canonical NaN (which uses `nan`). Lists/dicts may
contain such buffers recursively. Ordinary buffer float reads retain N13's
refusal; recording a raw cell is serialization, not a float read.

The replay reader and the step/DAP reader share the float-token grammar.
Malformed-value and return-kind mismatch diagnostics include the offending
token. Readers refuse every earlier format, including v10, before reading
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
  larger answer, the value starts `@<total_encoded_bytes>:` and its first
  64 KiB follows in the `N` record; consecutive `C` records with the same
  stream ID carry successive chunks of at most 64 KiB. Replay concatenates
  exactly the declared number of bytes before parsing the value. A missing,
  empty, wrong-stream, oversized, or orphan continuation is a malformed tape:
  replay refuses it with exit 3 and never runs the builtin live. Thus the
  framing applies uniformly to every nondeterministic builtin rather than
  imposing a maximum answer size. Builtins such as `audio_noise` may still use
  their semantic multi-`N` protocol described below; each such `N` value is
  framed independently.

## Derived, Not Recorded: The Scheduler Trace (#846)

docs/CONCURRENCY.md) is **not** an `N` record. The interleaving is a pure
function of program order and `task_sched_seed`, so a replayed run
re-derives the identical history from the same schedule; recording it would
create a second source of truth that could disagree with the first.
That `N`-record-count invariant is currently untested; restoration of the
scheduler-trace/observer-configuration machinery is tracked by #1688.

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
| File queries | `file_exists`, `is_dir` (#576), `is_file` (#1058), `ls`, `getcwd`, `exe_path` |
| File writes | `mkdir` (#585), `write_text`, `write_bytes`, `rename`, `remove_file`, `file_sync`, `dir_sync` (#2186) |
| Tensor files | `tensor_load` (#1393) |
| Module sources | `import_source`, `import_source_chunk`, `load_file_source`, `load_file_source_chunk`, `import_warning` |
| Observer gate sources | `observer_source`, `observer_source_chunk` (#915) |
| HTTP extension | `http_fetch`, `http_post`, `http_request_body`, `http_session_id`, `http_request_header`, `http_request_headers` |
| Network extension | `net_listen`, `net_port`, `net_accept`, `net_dial`, `net_recv`, `net_send` (#414) |
| Graphics extension | `gfx_font_open`, `gfx_read` (#823), `gfx_ticks` |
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
  as bits, without performing an ordinary N13 buffer read.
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
  without reading the manifest.
- **Observer gate sources:** the observer gate reads the modules a program
  loads by literal path before it runs, to decide whether the observer can
  stay off (docs/OBSERVER.md). Each module source it reads is recorded as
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
  See [the table format](../tests/builtin_errors/README.md).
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
- **HTTP extension:** `http_fetch` records one `N` value: its complete
  `{status, headers, body}` dict on success, or `[kind, message]` on an
  attempted exchange's error (`kind` is `"io"`, `"limit"` or `"value"`). A
  malformed `EIGS_HTTP_FETCH_MAX_BODY` is a recorded `"value"` error: the
  configuration is checked after the replay seam, so replay raises the recorded
  error even when the variable is now unset or valid. `http_post` records its
  body string, or the same error-list shape with its own message prefix. Both
  calls record `["value", message]` for a NUL byte in a complete response body
  within the limits. Neither successful result can be confused with an error list.
  Large values use the existing `C` continuations; the format version does
  not change. Argument-only refusals precede the tape seam and write no
  record; replay raises them again from the arguments. `http_post`'s two
  legacy early returns (invalid outer shape and non-HTTP URL prefix) still
  record `""`. Replay returns a recorded answer or raises the recorded
  kind and whole message before library loading, sockets or file creation;
  an unservable record raises and never falls back to live I/O.
  `http_respond` reads only program values and sets the current response;
  it writes no tape record. On the answering thread, `http_request_body`
  records the body string (with `C` continuations for large bodies). If the
  body contains a NUL byte, the call writes one `N` record containing
  `["value", "http_request_body: the body holds a NUL byte, which text cannot carry"]`.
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

## Observer Configuration (#1044/#1045)

A trajectory verdict — `report of x`, the six predicates, the trajectory
labels `--step` and the DAP server print — is a function of the
**assignments** and of the **observer configuration**: two step thresholds,
the window (state and per binding), and the characteristic scale. The
non-numeric entropy threshold `h_low = 0.1` is a compiled-in constant;
`get_observer_thresholds` still returns `[dh_zero, dh_small, h_low]`.
Historically the tape omitted configuration, so a recorded run stepped
back classified at the *state defaults* and printed a verdict the live
run never gave:

```
u is 0.0
loop while t < 200:  u is 272.4 + 10.0 * (cos of (6.28318 * t / 46.9)) …
print of (report of u)                  # live: oscillating
```
```
$ eigenscript --step u.tape u.eigs      # before: [diverging]  ← never happened
```

A debugger that confidently prints the wrong verdict is exactly the
fail-soft shape this language refuses, so the configuration rides the tape:

- **`O cfg`** carries the four state-level scalars: `dh_zero dh_small window scale`. It is emitted **by
  diff**: the writer compares the state's live
  configuration against what **that stream last emitted** and emits a record
  when they differ, before its next `L`, `A`, `N` or `O win` record. A
  default-config state writes no `O cfg` (single-threaded tapes stay
  byte-identical). Sibling attachments of one state each announce its nondefault knobs;
  co-located states with different thresholds likewise emit at first use — not a torn ping-pong against a process-
  global last-emitted (#1142). The observer setter builtins were removed in v0.46.0 (#1687); neither
  programs nor the supported embed API can move these knobs, so current live
  runs emit no `O cfg` records. The writer and reader remain for the tape
  machinery (#2198). R3.2 removed `h_low` from the record during development
  of format 10.
- **`O win`** carries the per-binding window override. No live run has written
  one since v0.46.0 (#1687). `--step` still applies one when a tape holds it;
  `EIGS_REPLAY` skips it. Its removal is tracked in #2198.
- Both are recorded **as events, in place**, not stamped into the header.
  That is the whole point: a program that changes a knob **mid-run** — one
  phase `moving`, the next `converged` — steps back correctly at both
  stops, which a header snapshot could only have refused.
- `tape_read.c` is the one reader (`--step` and the DAP server share it):
  it installs the compiled-in defaults, then applies every `O` record that
  precedes the assign it is folding, and restores the caller's own
  configuration when the fold ends. A reader never leaks a tape's knobs
  into its own state.
- **The configuration is folded to the STOP, not to the last assign.** The
  knobs split by when the runtime consumes them: the window and the scale are
  read while a value is being *recorded*, the two step thresholds (and the window
  again, for the full-window certifications) while a verdict is being
  *reported*. So a knob moved after a binding's last assign and before the
  stop still changes what `report of x` says there — and folding only up to
  the last assign printed `stable` where the live run printed `converged`:

  ```
  x is 1000.0 / d is 5.0 … loop 30x: x is x + d ; d is d * 0.99
  print of (report of x)                    # live: converged
  ```
  ```
  $ eigenscript --step after.tape after.eigs      # `p x`
  x = 1130.1498133058592  [stable]     ← before: the record was on the tape,
                                          in force at the stop, and skipped
  ```

  `tape_traj_settle` walks the configuration cursor on to the stop position
  and re-reads the label, so `p`/the DAP binding cell answer "what would
  `report of x` say **here**". The `t` view's rows stay per-moment by
  construction — a row is the label after *that* assign — so when the settled
  label differs, it gets a line of its own ("observer configuration changed
  after the last assign — at this stop: [converged]") rather than letting the
  last row speak for the present; the DAP shows the same as a `#now` row.
- **A `cfg` record must have exactly four whitespace-delimited fields.**
  Before parsing or installing any configuration, the reader refuses every
  other count with exit 3 and
  `tape observer-configuration record has N fields, expected 4: <record>`.
  This includes an empty record, a legacy five-field record and nonnumeric
  extra fields. The four fields must also satisfy the value restrictions below.
- **A corrupt `O` record is refused, not installed.** The reader puts these
  values into its own observer state, so `O cfg … 0 …` divides by zero sizing
  the value ring and a negative or 4e9 window asks `calloc` for 2^64−1 bytes.
  At parse time the reader requires a window in `[4, 64]` (plus the
  `O win <name> 0` clear form), positive thresholds with
  `dh_zero < dh_small`, and a positive finite scale no greater than `1e300`.
  A record outside these bounds refuses the tape with exit 3 (`tape observer-configuration
  record is not one this runtime could have written …`). Tapes travel in #413
  attached-tape bundles, so this is the torn-archive rule applied to the
  configuration. Clamping was rejected: a clamped window is a configuration
  the recording run never had, so the label would still be a confident lie,
  just a different one.
- **Observer replay has an aggregate work limit.** Each binding's trajectory
  folds the configuration records from the start of the tape. A tape whose
  number of bindings multiplied by its number of `O` records exceeds
  1,000,000 is therefore refused with exit 3, rather than allowing one
  unfiltered stepper display or DAP locals request to monopolize the reader.

**Replay is unaffected**, and deliberately so: `EIGS_REPLAY` re-executes the
program, so the program's own knob calls run again in the same order. The
`O` records are for readers that reconstruct state *without* executing —
the stepper, the DAP server, and anything else that folds `A` records into
an `ObserverSlot`.

**`O win` names a BINDING, not a name.** The live call resolved the binding
innermost-first from its own frame; the reader resolves it the same way from
the frame instance the record was written in (the tape's `S` records give the
chain) and applies the override to that history **by identity** — never by
name equality. This matters because one name is routinely several bindings on
one tape: two invocations of a function are two frame instances, and a
function-local can share a name with a module-level global. Matching by name
made `--step` print `oscillating` for a binding whose live run said
`diverging`, which is the same fail-soft shape the `O` records exist to
remove. These four replay shapes are currently untested pending restoration of the
observer-configuration machinery in #1688.

**Residual — a name the call chain cannot reach.** The reader walks the
frame's `S`-record parents, which is the *call* chain; a closure's
environment parent is its definition site instead, so an override set on a
captured name may resolve to nothing. When it does, the reader applies the
record only if exactly one history on the whole tape carries that name (then
it can only mean that binding); otherwise it drops the override, and the
stepped verdict is the default-window one. It never sprays the override
across same-named bindings — losing a knob shows a *different* label than the
live run, applying it to the wrong binding shows a *confident wrong* one, and
only the second is the shape this design refuses to ship.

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
docs/TRACE.md)"`, where `<boundary>` is `subprocess/concurrency`, `store`, or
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
worker fails the run (docs/SPEC.md "Concurrency"). A signal exit under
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
- **Loud exhaustion.** A missing next value or later `V` boundary raises;
  it never switches a bound caller to a live source.
- **Malformed records** are refused. An explicit non-replayable value marker
  retains its documented live fallback; malformed ordinary values do not.

All value shapes round-trip: numbers, null, booleans, strings, lists,
dicts, and buffers (including nested containers).

Regression coverage: `tests/test_replay.sh` — each case mutates the
underlying source (e.g. rewrites the file `read_bytes` read) between
record and replay to prove the value comes from the tape.

## Every Failure is a Tape (`--test --trace-on-fail`)

Dynamic typing surfaces errors at runtime; deterministic replay converts that
weakness into a capability no incumbent ships — every failing test arrives as a
byte-identical reproducer.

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
`state_at`, and the `--step` tape-stepper ([DEBUGGING.md](DEBUGGING.md)) — so
you inspect the trajectory that actually failed, not a fresh one that might
not. The stepper reads the tape directly (no replay needed): step
forward/back over its L records, reconstruct bindings from its A records,
and watch each binding's observer-trajectory label at any point.

Under `--json`, each result carries a `"tape"` field for CI to archive as an
artifact; the human form prints the replay line.

**Same-version enforcement.** A tape is a reproducer for the EigenScript
version that recorded it, and since #411 the runtime enforces that
mechanically: replaying an archived tape after a version bump refuses loudly
instead of silently diverging (see [Format Versioning](#format-versioning-411)).
Archiving jobs need only keep the tape — it names its own version on line 1.
`EIGS_REPLAY_STRICT=1` additionally turns any record/replay *name* mismatch
into a loud abort.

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
  the whole of every record emission (`L`/`A`/`N`/`S`/`O cfg`/`O win`, the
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
- **`O cfg` is per recording stream/session.** Each attachment compares the
  current state's knobs with its own last-emitted cache, including on direct
  native `N` calls. Record grammar is unchanged. State ownership remains
  separate metadata; sharing a state never merges recording identities.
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
  gaining a second caller. A host that used the fine-grained `state_new` /
  `state_destroy` API, or that wants the tape closed while states remain,
  calls `eigs_trace_shutdown` (docs/EMBEDDING.md).
- **One record per sink call.** `sink_flush` splits the emit window at
  every newline, under the tape lock, so an embedder's callback receives
  exactly one complete newline-terminated record per call even when the
  record was staged behind a scope transition or an `O cfg` diff. The
  byte stream over all calls is unchanged; only the call boundaries are
  (`src/eigs_embed.h`, docs/EMBEDDING.md).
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
  tearing down and one falling out of `main()`, byte-identical streams).
  The `atexit(trace_shutdown)` in `trace_init` is the **CLI's** flush of
  the FILE tape's staging buffer and nothing else; `trace_init` has one
  caller in the tree, `src/main.c`, so no embedder ever reaches it.

Coverage: `tests/test_trace_mt.sh` (worker-tape parse, replay-workers:
two worker streams replay from one tape and a malformed stream tag refuses
with exit 3, single-worker control, parser `--selftest`), `make
embed-concurrent` (sink byte accounting, per-state `O cfg`, close-while-
other-runs, concurrent close, owner-only take, shutdown-while-sibling,
serialized take, take-under-lock, set-sink header, sink-only memory bound,
exit-tail), `tests/test_tsan.sh` (worker-tape with `EIGS_TRACE`,
replay-workers, embed-concurrent), `tools/mutants.sh` (`bash tools/mutants.sh trace_mt`; fourteen
mutants, each killed 10/10). The sink and `O cfg` cases force the two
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

The tape is a persisted artifact — CI archives failure tapes, bundles may
carry one, embedders journal them — so it names its own provenance. **The
decision: version-stamped tapes, refuse-on-mismatch. There is no
compatibility promise, ever** — a tape is valid for exactly the format
*and* runtime version that recorded it, matching the no-backcompat policy
everywhere else in the runtime (version-and-reject, never migrate).

- Every tape's first record is `V <format> <runtime>`. The format integer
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
  [file session](#file-sessions-and-recording-failures). Replay, stepping
  and DAP refuse v10 and every older format.
  Within a current-format tape, replay also refuses a recorded value of a kind its builtin cannot
  return, with exit 3 and a message naming the record, the builtin, the kinds
  it returns and the tape version. Every taped builtin declares its return
  kinds in one table (`k_tape_kinds` in `src/trace.c`; for example
  `random_normal` returns a list or null, so `random_normal=true` is refused),
  and `tools/tape_kinds_check.sh` fails when a taped builtin has no row. A
  name a host records through the embedding API declares its kinds with
  `eigs_trace_declare_kind` when it registers the function; replay refuses
  a record of an undeclared kind and a name declared nowhere
  (docs/EMBEDDING.md; suite sections [0fb] and [0f5]).
  A v2 tape cannot say what its knobs were — the calls simply are not on it
  — so the compat decision for the bump is the standing one, and it is the
  loud half: a v2 tape is **refused** by `--step`, by the DAP server and by
  `EIGS_REPLAY` with exit 3, never classified at the defaults and presented
  as the recorded run. This pre-`O` compatibility case is currently untested pending #1688.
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
it (docs/TRACE.md)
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
and require the exit-3 refusal. Refusal of a real pre-v3 tape by both `--step`
and `EIGS_REPLAY` is currently untested pending #1688. That refusal remains the
deliberate answer to
"an old tape should still step": a v2 tape carries no `O` records, so stepping
it would classify at the defaults and print a verdict the recorded run never
gave. The knobs are exactly what the format bump exists for, so a tape that
predates them is re-recorded, not reinterpreted.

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
  `state_at` (and `EIGS_TRACE` enables it unconditionally). Programs
  with no temporal queries pay nothing per assign — profiling showed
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
  ever calls from taxing every assignment in the program. Three things
  force the wildcard instead, because they can reach a name the compiler
  cannot enumerate: `state_at` (it queries every tracked name), an open
  tape (`EIGS_TRACE` or an embed sink), and turning recording on without
  naming a name (the REPL, `record_history of 1`). Arming only ever widens
  within a session — a name armed mid-run by `eval` starts recording from
  that point, the same edge the whole-program gate already had.
- **Arming is an optimization, and it applies only to the bytecode
  compiler's own chunks** (#830). The narrowing above is sound because a
  compile-time scan enumerated the names; nothing else in the process can
  populate that set. The bytecode compiler is *not* the only producer of
  EigenScript programs, though — the AOT (sibling `ouroboros` repo) emits C
  that calls `trace_assign` directly, an embedder can drive the same seam,
  and trusted `vm_run_bytecode` calls assemble a chunk from a descriptor.
  v0.35.1 filtered those producers on a set they never fed, so their
  assignments recorded nothing and every `prev of` / `at`-qualified read
  answered `null` — a silent wrong answer, in a public release, that the
  whole suite missed because no test exercised a non-compiler producer.
  The rule now follows the chunk's provenance:

  - `trace_assign(name, slot)` is the producer-facing entry point and
    **records without an arming filter outside sandbox execution**. Any new
    trusted producer gets correct temporal reads by calling it; there is no arming ritual to
    remember, and no way to be silently wrong by forgetting one.
  - `trace_assign_filtered(name, slot)` is the narrowed twin, used only by
    the VM/JIT assignment hooks and only when the running chunk carries
    `EigsChunk.compiler_scanned` — i.e. the compiler produced it and armed
    its names. A descriptor-assembled chunk does not carry it, so it
    records every name.

  Retention is bounded by the pruning below in either case, so nothing here
  can bring back the unbounded growth #827 fixed: this filter has only ever
  been a per-assign CPU saving. Coverage lives in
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
  as before, and an open tape arms every name anyway. Tapes recorded
  before and after #827 are byte-identical, so no format-version bump
  (#411) — this was a retention bug, not a format one.
- Backward queries (`at`, `state_at`) are therefore a binary search over
  a line-sorted array — `O(log D)` where `D` is the number of distinct
  assigning lines. This replaced the periodic line-floor segment index,
  which existed only to make scanning an unbounded array survivable.
- **`when <n>` addresses an occurrence, and needs its own storage** (#868).
  The pruning above is exactly what makes a loop body unaddressable: the
  surviving entry for a line assigned N times is the Nth, so `what is x at
  <body line>` answers the last iteration and the other N-1 are gone. That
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
  line-history arming there is no wildcard: `state_at`, an open tape, and
  `spawn` all widen the history to every name, and letting them widen this
  too would put a ring on every binding in the program — the whole-program
  over-arming #827 was filed about, reintroduced by the back door. Those
  forms are all line-keyed and answer fine from the pruned history.
- Per-assign cost of the history: one cache line + a pointer compare,
  plus the pop-while that retires the entries the new assignment kills
  (amortized O(1) — an entry is pushed once and popped once).
- **The history is per-thread; the tape is per-process** (#739). The
  history table is keyed by *interned name pointer*, and the intern
  table lives on `EigsThread`, so two threads' `x` were never the same
  key — per-thread is the only scope on which the table is coherent,
  and it needs no lock because only its owning thread touches it. It is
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

Language-level syntax and examples: [SYNTAX.md](SYNTAX.md),
[GRAMMAR.md](GRAMMAR.md).

## Debugger Step-Back

The graphical debugger (`examples/debugger.eigs`) offers F8/F11
history navigation while paused. That layer does **not** read the
trace tape: the tape tracks host-VM globals, and the meta-circular
interpreter has its own env dict — so the debug hook captures its own
`(line, env-snapshot)` pairs per statement, FIFO-capped at 10 000
steps.
