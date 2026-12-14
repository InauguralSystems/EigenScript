# Error provenance and cause chains (#2166)

## Runtime contract

Built-in errors snapshot frames before the VM unwinds to a handler. Explicit
wrappers are copied before adding frames. The chain limit is 32 errors.
Tape v12 retains size summaries and reconstructs the chain on replay.
JSON uses schema v2 for preserved diagnostics and v1 for live errors.

## Prior art translated to EigenScript

### Python: traceback, `__context__`, and `__cause__`

[Python's exception model](https://docs.python.org/3/reference/simple_stmts.html#the-raise-statement) uses bare `raise`, which preserves a caught exception's traceback. Raising while
handling another exception supplies implicit `__context__`; `raise X from Y`
selects explicit `__cause__` and affects display. EigenScript needs the useful
split—preserve on `throw of e`, explicitly wrap with `cause: e`—but not implicit
context, suppression state, classes, or new bare-raise syntax. Explicit-only
chaining avoids surprising provenance after a handler intentionally recovers.

### Rust: `Error::source`

[Rust's `Error::source`](https://doc.rust-lang.org/std/error/trait.Error.html#method.source) exposes an optional predecessor independently of display.
The direct equivalent is an optional `cause` member: programs traverse
`e.cause`, then `e.cause.cause`, without parsing text. Ordinary dictionaries
and field access replace a new trait or error interface.

### Go: `%w`

[Go's `%w`](https://pkg.go.dev/fmt#Errorf) constructs an error that `Unwrap` can recover, whereas formatting an
error as text loses its identity. A structured dictionary with `cause: e` is
EigenScript's `%w`; interpolating `e` into `message` is only text and creates no
chain. Wrapping is deliberate and preserves the original structured value.

## Error shape

### Where frames live

Keep errors as ordinary dictionaries. When dispatch resumes after a native
raise, it snapshots the diagnostic before unwinding to a handler or returning
a task failure to the scheduler. A built-in error then has this shape.

```json
{
    "kind": "index_range",
    "message": "index 9 out of range (list length 1)",
    "file": "app.eigs",
    "line": 3,
    "frames": [
        {"file": "app.eigs", "line": 3, "function": "origin"},
        {"file": "app.eigs", "line": 6, "function": "boundary"},
        {"file": "app.eigs", "line": 9, "function": "<module>"}
    ]
}
```

`frames` lives on the caught value, not in VM-global or pointer-keyed metadata:
the value can outlive its handler, cross functions, and travel through tasks.
Order is innermost first, matching the human stack and PR #2173's JSON schema.
The top-level location equals the first frame when present. Dictionary/frame
allocation happens on the error path, after native message annotations.

User-thrown strings, lists, numbers, and unrelated dictionaries remain
unchanged. A dictionary is provenance-bearing only if the runtime created it
for a built-in error or `throw` validates a wrapper with string `kind`, string
`message`, optional valid `frames`, and optional provenance-bearing `cause`.
Do not infer provenance from a `cause` key alone. Cycles, malformed chains, and
chains beyond a documented finite limit raise a catchable `value` error.

### Rethrow, attach, and read a cause

* `throw of e` for a caught provenance-bearing value reuses `e.frames`. It does
  not stamp the rethrow site over the origin or make `e` its own cause.
* A new structured dictionary with `cause: e` is the minimal explicit wrapping
  operation. `throw` captures the wrapper's current frames and retains `e` by
  normal value ownership. No grammar or new builtin is necessary.
* A later handler reads the predecessor with normal `e.cause` field access.
  Absence means no cause; `has_key of [e, "cause"]` tests safely.

Validation must snapshot inputs before retaining or normalizing them. Traversal
is read-only: it must not lazily mutate a shared dictionary, preserving the
concurrent-read guarantee.

### Human output

For a chain, print the oldest cause first: its kind/message and stored frames,
then one `Caused by:` line and the next outer error. A bare rethrow prints one
error and the original frames. A caught error remains silent. This ordering
makes the initiating fault visible before package-added context.

## Tape and replay consequences

Throws are deterministic control flow, not nondeterministic inputs, so there is
no new tape event. The existing `L` identifies the throwing statement; handler
entry and catch binding use the existing line/scope/assignment model described
in `docs/reference/TRACE.md`. **Caveat (review, PR #2179):** an `A` (assignment) record
does NOT serialize container contents: `write_value_ptr` in `src/trace.c`
writes only a size summary (`<dict:N>`, `<list:N>`). Full recursive
serialization with container-cycle refusal exists only for `N` records
(`trace_nondet_value_locked`). So binding a caught error records its size, not
its `frames` or `cause`. Replay does not need them (it reconstructs both from
the same compiled frame stack, below), but a tape READER that wants to show the
chain must either be given an explicit encoding (a new assignment-record form,
or an `N`-style payload for caught errors, with a tape-version bump and reader
changes) or re-derive the chain by replaying. The reader uses replay.

Record and replay reconstruct frames independently from the same compiled
frame stack. Interpreter, JIT, and OSR must therefore yield byte-identical
values and diagnostics. Names come from chunks—never addresses, clocks, thread
IDs, or scheduling. Task transfer retains/clones the complete structured error;
`task_join` must not rebuild frames at the join site.

Adding `frames` changes an observable catch value, dictionary key enumeration,
and possibly `A` payloads. The implementation must bump the tape format version
rather than accept a pre-provenance tape silently. It needs no additional trace
hook: all work remains on the error path.

## JSON diagnostic field

PR #2173 defines ordinary-run schema version 1 with `version`, `code`, `kind`,
`message`, `file`, `line`, `column`, `span`, and innermost-first `frames`, and
explicitly defers causes. Provenance bumps it to version 2 and adds optional
`cause`, recursively using the runtime diagnostic shape without another
`version` member:

```json
{
  "version": 2,
  "code": "service", "kind": "runtime", "message": "request failed",
  "file": "app.eigs", "line": 8, "column": 0, "span": 0,
  "frames": [{"file":"app.eigs","line":8,"function":"boundary"}],
  "cause": {
    "code": "index_range", "kind": "runtime",
    "message": "index 9 out of range (list length 1)",
    "file": "app.eigs", "line": 3, "column": 0, "span": 0,
    "frames": [{"file":"app.eigs","line":3,"function":"origin"}]
  }
}
```

Omit `cause` rather than writing `null`. Preserved frames have no columns, so
unavailable cause `column`/`span` are zero. JSON is structurally outermost-first
for natural machine access even though human output renders oldest-first. The
emitter uses the same cycle/depth guard as program traversal.

## Zero cost on the non-error path

The implementation must add no field to `Value`, per-call allocation, frame
copy, reference-count operation, branch in ordinary opcode dispatch or
function entry/return, and no tape record for successful execution. Frame capture runs only on the error path, including failures
that a cooperative task must deliver to a joiner. Cause validation/retention occurs only inside `throw`, already an
error path; uncaught output snapshots only as needed. Thus non-error execution
has **zero additional instructions, allocations, bytes per value, and tape
records**, not merely amortized or predicted-not-taken cost.
