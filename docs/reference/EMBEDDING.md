# Embedding EigenScript in a C/C++ host

EigenScript runs as a CLI by default (`src/main.c` wires up `EigsState`
and feeds it a script). The same runtime is also embeddable: the public
C API in `src/eigs_embed.h` lets a host application open an interpreter
instance, eval source, exchange values, and register host functions
that script code can call.

This document is the reference. The minimum working example is
[`src/embed_smoke.c`](https://github.com/InauguralSystems/EigenScript/blob/main/src/embed_smoke.c), built and run by
`make embed-smoke`.

## Drop-in: the two-file amalgamation

The fastest path to embedded — no build system, no source list. From the repo:

```
make amalgamation      # writes build/eigenscript_all.c + build/eigs_embed.h
```

Copy those **two files** into your project and compile them with your host —
`cc` alone, no `-I`, no `-D`, no dependency beyond libm/libpthread:

```c
/* host.c */
#include <stdio.h>
#include "eigs_embed.h"

int main(void) {
    EigsState *st = eigs_open();
    eigs_eval_string("print of (6 * 7)\n");    /* prints 42 */
    if (eigs_has_error()) { printf("%s\n", eigs_last_error_message()); return 1; }
    eigs_close(st);
    return 0;
}
```

```
cc -O2 host.c eigenscript_all.c -lm -lpthread -o host
```

`eigenscript_all.c` inlines every runtime source and header into one
self-contained translation unit; the optional extensions (HTTP, net, DB, gfx)
default **off**, so the drop-in is the minimal zero-dependency build. Everything
below — multi-state, value handles, the abort flag, and the trace-sink /
record-replay seam — is available through the same `eigs_embed.h`.

Prefer a static library? `make lib` produces `libeigenscript.a`; link it with
`-Isrc` (for `eigs_embed.h`, which lives in `src/`) and `-lm -lpthread`. (The
single-file amalgamation is the other route — `make amalgamation` writes a
self-contained `build/eigenscript_all.c` plus `build/eigs_embed.h`.)

## Overview

A host application talks to the runtime through three opaque types:

| type | what it represents |
|---|---|
| `EigsState` | One interpreter instance: global env, JIT cache, module cache, observer thresholds, handle table. |
| `EigsThread` | The execution context for one OS thread attached to a state: error state, VM, freelists. |
| `EigsValue` | A ref-counted runtime value (number, string, list, dict, etc.). Same underlying object as the script's values. |

The runtime is **multi-state**. A single process can hold multiple
`EigsState` instances concurrently; each one is independent. That
independence is tested, not just asserted — `make embed-concurrent`
(#885) runs two states on two OS threads and checks that observer
thresholds, global bindings and the error flag each stay with their own
state. It carries its own control row: a deliberately shared file-scope
global that MUST show cross-talk under the same harness, so a green run
cannot mean "the threads never actually raced". Under ThreadSanitizer
(`tests/test_tsan.sh`) that run fails on any report outside the control,
and a separate mode (`EMBED_CONCURRENT_ONLY=first-use`) opens several
states and runs their FIRST lex, compile and eval on barrier-released
workers in a fresh process, so a table the runtime fills lazily on first
use cannot hide behind an earlier single-threaded warm-up (#1334). Inside a
state, multiple OS threads can attach (one `EigsThread` each) and share
the state's global env, but only one of them executes script code at a
time per state (the VM is not internally re-entrant per state).

### Floating-point environment

EigenScript code always runs in the IEEE 754 default environment: round to
nearest (ties to even), gradual underflow (no FTZ/DAZ), and masked exceptions.
Embedding calls that execute code or convert number text save the host
environment, install the default, and restore every control and sticky
exception flag on return, including error returns. Each call saves its own
caller environment. Thus, an API call made re-entrantly by a host callback
runs in the default environment even if that callback temporarily changed its
rounding mode, and the callback's mode is back when the inner call returns.

The exact float-to-int conversion in `eigs_value_as_int` also saves and
restores this environment, so a host's DAZ setting cannot turn a nonzero
subnormal into a successful integer zero conversion. `eigs_value_new_int`
and `eigs_value_is_int` do no floating-point work and need no environment
swap. These are the R1.8 additions to the public-boundary census; the
existing code-running and number-text entry points keep their boundaries.

Host callbacks execute in EigenScript's default environment; the runtime does
not swap around them. A callback that needs a different mode must save, set,
and restore it itself before returning to EigenScript. Re-entrant API calls do
not inherit that temporary mode. Runtime-created worker threads are created
while the default environment is installed and therefore inherit that
environment.

## Lifecycle

The one-shot form covers the common case — single state, single thread:

```c
#include "eigs_embed.h"

int main(void) {
    EigsState *st = eigs_open();   /* state + attach + register builtins */
    if (!st) return 1;

    EigsValue *r = eigs_eval_string("1 + 2 * 3");
    /* r is a counted ref; release when done */
    eigs_value_release(r);

    eigs_close(st);                /* detach + destroy */
    return 0;
}
```

The finer-grained form is for hosts that need to attach more than one OS
thread to the same state, or build the state in stages:

```c
EigsState *st = eigs_state_new();
eigs_thread_attach(st);
eigs_state_init_runtime(st);       /* register builtins; idempotent */
/* ...use the state... */
eigs_thread_detach();
eigs_state_destroy(st);
```

`eigs_thread_attach` is called once per OS thread that needs to enter
the state; `eigs_thread_detach` is called from the same thread before
the state is destroyed or the thread exits.

### The hash key (#3112)

Dictionaries, module namespaces and environments hash string keys with
SipHash under one 128-bit key per process, so a program's input cannot pick
keys that collide. Hosted builds draw the key from `/dev/urandom` at the
first `eigs_open` or `eigs_state_new`. A host with its own entropy source can
supply the key first:

```c
unsigned char key[16];
fill_from_host_entropy(key, sizeof key);   /* the host's own source */
if (eigs_set_hash_key(key) != 0) { /* a key is already fixed */ }
EigsState *st = eigs_open();
```

`eigs_set_hash_key` returns 0 when it sets the key and -1 when `key` is NULL
or a key is already fixed; the key never changes during a process. The
freestanding profile has no OS entropy, so its host must make this call
before the first state. When no key can be fixed (the OS source failed, or a
freestanding host supplied none), `eigs_open` and `eigs_state_new` return
NULL; the runtime never aborts the host for it. `EIGS_EMBED_HASH_KEY` is
defined when the header has the call.

### Diagnostic builds

At creation, each state in an inline-cache hit-count build samples
`EIGS_IC_HELPER_ONLY` for both VM dispatch and JIT emission. Borrow-guard
builds sample `EIGS_BORROW_GUARD_PLANT` and `EIGS_VM_VIEW_GUARD_PLANT`
at the same point. Presence enables each control, including an empty value
or `0`. All threads attached to the state use those settings for its
lifetime. Creating another state samples the environment again.

### Per-state strict mode

When a state is created, it reads `EIGS_STRICT` once for the opt-in IEEE
arithmetic trap. Argument type guards always raise and cannot be disabled.
`eigs_state_set_strict_guards` has been removed. Both remaining setters,
`eigs_state_set_strict` and `eigs_state_set_strict_arithmetic`, change only
arithmetic traps: zero disables them and any nonzero value enables them.
The unset default is equivalent to `eigs_state_set_strict(st, 0)`.
Each call is valid after either `eigs_state_new` or `eigs_open`, but must be
called before that state's first evaluation. It is null-safe. Strictness is
plain state-local configuration, not a synchronized runtime control: never
call a setter concurrently with evaluation of that state. Changing one state
does not affect any other state or the process environment.

## Source eval

```c
EigsValue *eigs_eval_string(const char *src);
EigsValue *eigs_eval_file(const char *path);
```

Both forms tokenize, parse, compile, and execute in the attached state's
global env, REPL-style: top-level names land in the global env so they
accumulate across calls and are visible to `eigs_get_global`.
Each call runs its top-level code as cooperative task 0. A successful
call can run outstanding workers before returning. An uncaught main error
retires live cooperative tasks without running them. To wait for a worker,
explicitly join it before propagating the error. The next call starts as
task 0.

Returns a counted ref to the script's last expression value, or `NULL`
on parse / runtime error. On error, `eigs_last_error_message()` returns
the most recent message. `eigs_eval_file` compiles with the named file's
canonical containing directory.
The override ends before execution; each helper, including a helper that calls
`eval`, retains its own defining file's directory. Subsequent `eigs_eval_string`
calls without a file use the working directory when no script frame is
executing, and can call previously loaded functions without changing those functions' provenance. The shared search chain
is documented in [SPEC, Modules](SPEC.md#modules).

```c
EigsValue *r = eigs_eval_string("greeting is \"hi\"\n3 * 14");
if (!r) {
    fprintf(stderr, "eval failed: %s\n", eigs_last_error_message());
    eigs_clear_error();
}
```

## Observer contract (#1038 / #1028)

A newly opened state records observer updates by default. This also applies to
`eigs_state_new` plus attach/init: a native or assembled-code host that never
calls `compile_ast` has a live observer. Calling `eigs_obs_enable()` at startup
is **no longer required**. The call remains idempotent and can pin the current
unit open before compilation; an explicit host call also pins the next embed
eval that reaches compilation, including an isolated eval. Embed initialization
pins recording open because
a subsequently compiled module cannot classify its surrounding native caller.
The explicit eval opt-in below renews permission to choose a compile verdict.
Only a compile verdict proving no observer reads
may close the gate; recording stays monotonic within that execution unit.
The CLI's read-free programs still compile as `unobserved`.

A raw host using `compile_ast` before runtime initialization must serialize
the first compilation against worker arming and execution: no worker may call
`eigs_obs_enable()` until that compile returns. Atomic flag accesses do not
make the compiler's check-then-clear decision a transaction. Subsequent arming
and flag reads may be concurrent within the established execution unit;
isolated eval boundaries still require exclusive state access.

By default, `eigs_eval_string` and `eigs_eval_file` keep recording across calls.
A later unit may interrogate a binding an earlier unit assigned, with its full
history available. Hosts can explicitly opt in to compile-time gating:

```c
EigsState *st = eigs_open();
eigs_set_eval_observer_isolated(1);
/* Each eval unit obeys the promise below. */
```

**The host promises: no eval unit interrogates a binding assigned by an earlier
unit, directly or through called code.** This covers observer predicates,
reports and temporal queries. The setting belongs to the attached `EigsState`,
applies to both string and file evals, and defaults off on every new state.
Call the setter only between evals while the host has exclusive use of the
state, as required for eval itself. Globals still accumulate normally.
This promise covers eval-unit cross-reads; a host calling predicates directly
between isolated units must arrange recording before the relevant assignments
(`eigs_obs_enable()` before the eval that makes those assignments, or
`EIGS_OBS_FORCE=1` before the first eval), because direct predicate calls bypass
the eval guard and arming after
the assignments cannot recover their missing history.
An explicit arm is consumed at one eval compilation boundary; call it again
before each unit whose assignments the host will interrogate directly. Arming
by a source scan or by internal runtime code does not create that host request.

**The gap flag is truthful immediately (#1114).** When an isolated unit
executes with the gate closed, `obs_history_gap` is set before that
`eigs_eval_string`/`eigs_eval_file` call returns -- not at the next eval
boundary. A host that consults the flag as a secondary trust check around a
direct `observer_predicate_at` call between units is therefore never told
"history complete" for a unit that ran unrecorded. The predicate *answer*
itself is still computed from whatever window was recorded (direct reads
bypass the eval guard, as above); the flag, not the answer, is the host's
signal to distrust it. The armed recipe is unchanged: an explicitly armed unit
records, and the flag stays 0 after it.

```c
eigs_set_eval_observer_isolated(1);
eigs_obs_enable();
EigsValue *r = eigs_eval_string(assignments); /* this unit stays observed */
eigs_value_release(r);
/* Direct observer_predicate_at calls can now read this unit's history. */
```

| API | Contract |
|---|---|
| `eigs_set_eval_observer_isolated(int enabled)` | Nonzero opts in to the promise above; zero restores recording for subsequent work. |
| `eigs_obs_enable(void)` | Idempotently arms the current unit and pins the next eval compilation boundary open; does not reconstruct missing history. |

An opted-in eval starts a new unit and may choose a new verdict unless the
host explicitly armed it. Use default eval mode or `EIGS_OBS_FORCE=1` to keep
all subsequent units observed.

With the opt-in, a read-free unit can run `unobserved`, visible through
`EIGS_OBS_GATE_STATS=1`. The existing source scan supplies each verdict. Functions
can escape through globals, module exports, containers and callbacks, so once
any functions have been compiled the state conservatively retains its accumulated
gate verdict across later evals; a later call site cannot rescan their source.
Registered C callbacks have no scannable source at all, so
`eigs_register_function` pins subsequent evals open, even if the host enables
the opt-in after registration. Registering a callback after a history gap causes
subsequent evals to raise conservatively before entering opaque host code.

**Missing history is a sticky error, never a rest-value answer.** After an
unobserved unit executes, a subsequent unit whose scan reads observer state is
rejected before execution, with an error naming `EIGS_OBS_FORCE=1`. This is
conservative, like `load_file`: it can reject a unit even if that unit would
observe only independent bindings. Catching/clearing the error, calling
`eigs_obs_enable`, or disabling the opt-in does not restore the missing history.
Restart the state with `EIGS_OBS_FORCE=1` set **before the first eval**, or restart
without the opt-in, when cross-unit observation is needed. Force-on preserves
correct cross-unit queries even with the opt-in enabled.

The regression instrument is `bash tests/test_embed_observer.sh`: native slot
updates and assembled bytecode without compilation, default cross-unit history,
isolated read-free units, a rejected cross-unit read, retained functions and the
force-on recovery path, plus C callback observation and late registration, and
the immediate gap flag at a direct read after a closed unit (#1114). It uses the same build variant as `src/eigenscript`,
including ASan, and is enrolled in the full suite.
The [validation record](../internals/EMBED_OBSERVER_VALIDATION.md) contains the baseline
reproducer, planted-fault output and measurement setup.

## Error retrieval

Set `EIGS_MAX_HEAP` to a decimal byte count before the first runtime
allocation. The setting is process-wide and defaults to zero (off).
All states share this soft limit on tracked live requests. A crossing
surfaces as a catchable `limit` error. What one evaluation holds while it
compiles can refuse another host thread only when that thread evaluates a
source that needs more than 512 KiB (about 10 KB of code), or when its growth
would take the process past the limit plus 16 MiB. An evaluation refused at
the cap, while it compiles or while it runs, returns `NULL` with a `limit`
error. Use `sandbox_run` for a separate per-call cumulative allowance.
Account separately for host memory, stacks and untracked allocations. A real checked allocation failure terminates
the process with status 71, and so does a request past limit + 8 MiB
made outside evaluation; during evaluation it raises `limit` unless it
would pass limit + 16 MiB. A source provider that is asked while the importer
compiles is exempt from both bounds, on that thread and in the importer's
state: only what it keeps counts. When the import runs, the bounds apply to
it as well. See [Core limits](SPEC.md#core-limits).

```c
const char *eigs_last_error_message(void);  /* NULL when no error */
int         eigs_has_error(void);
void        eigs_clear_error(void);
/* #406 structured errors: kind from the closed vocabulary in
 * docs/reference/DIAGNOSTICS.md ("user" for `throw`), NULL when no error;
 * 1-based line, 0 when unknown. */
const char *eigs_last_error_kind(void);
int         eigs_last_error_line(void);
```

The returned message pointer is owned by the thread state — copy it if
you need to keep it past the next API call. (The kind string itself is
static.)

## Aborting a running eval

```c
void eigs_set_abort_flag(volatile int *flag);   /* NULL unregisters */
```

`eigs_eval_string` is synchronous, so a runaway `loop while 1:` would
otherwise own the thread. Register a flag once; setting it from an
interrupt/signal context (a SIGINT handler, a timeout timer, a keyboard
IRQ on bare metal) makes the interpreter raise an ordinary runtime error
(`aborted`) at the next loop back-edge. The flag is consumed when
honored — one set aborts exactly one eval — and the state stays usable
afterward. The host side is async-signal-safe by construction: it is a
plain store into the host's own `int`; the runtime only reads it.
Every tier polls: interpreter back-edges and JIT/OSR-native back-edges
alike (#410), so a hard timeout holds at full speed — no `EIGS_JIT_OFF`
required. One caveat: the error is catchable like any runtime error (a
`try` around the loop observes it — set the flag again if needed).

## Globals

```c
int        eigs_set_global(const char *name, EigsValue *val);
EigsValue *eigs_get_global(const char *name);  /* counted ref or NULL */
```

`eigs_set_global` retains its own reference to `val`; the caller's ref
is left untouched. Both `eigs_set_global` and `eigs_register_function`
return 0 on success or -1 on failure. A NULL name, value or function pointer
leaves bindings unchanged and sets a pending `type_mismatch` naming the
function and argument. On an attached state awaiting runtime initialization,
a binding attempt with valid arguments leaves a pending `value` error.
Without an attached state both return -1 alone.
A common pattern:

```c
EigsValue *forty = eigs_value_new_num(40.0);
eigs_set_global("z", forty);
eigs_value_release(forty);          /* drop caller's ref; the global keeps its own */
```

`eigs_get_global` returns a counted ref the caller must release; `NULL`
if the name is unbound or the read is refused. A refusal sets an error.

**Globals and imported modules (#1388, #2180).** Values injected by the host
with `eigs_set_global` and the host-registration
APIs are visible in every module like builtins, while bindings made by program
code are not visible to imported modules. A host assignment using a builtin
name remains host-only, so modules retain the pristine builtin (#1388).

A name containing `#` is reserved for the runtime (for example `_#fstr`, the
binding f-strings convert through, #1322). No source can spell one, and the
embed API refuses it too: `eigs_set_global`, `eigs_get_global` and
`eigs_register_function` bind nothing, `eigs_get_global` returns `NULL`, and a
`value` error is left pending (`eigs_has_error`, `eigs_last_error_message`).

## Value handles

`EigsValue` is opaque. Construction:

```c
EigsValue *eigs_value_new_num(double n);
EigsValue *eigs_value_new_int(int64_t n);
EigsValue *eigs_value_new_string_len(const char *s, size_t len);
EigsValue *eigs_value_new_string(const char *s);
EigsValue *eigs_value_new_null(void);
EigsValue *eigs_value_new_bool(int b);           /* true/false (#1637) */
EigsValue *eigs_value_new_list(int capacity);
EigsValue *eigs_value_new_dict(int capacity);
EigsValue *eigs_value_new_buffer(int count);   /* zeroed, 1-D; the binary carrier */
```

Ref-count management — every value the host owns must eventually be
released:

```c
void eigs_value_retain(EigsValue *v);
void eigs_value_release(EigsValue *v);
```

Inspection:

```c
EigsValueType eigs_value_type(EigsValue *v);   /* EIGS_TYPE_NUM, _STR, _LIST, _DICT, _NULL, _FN, _BUFFER, _OTHER, _BOOL */
double        eigs_value_as_num(EigsValue *v);     /* wrong type: sentinel + error; bool sentinel is NaN */
int64_t       eigs_value_as_int(EigsValue *v, int *ok); /* ok may be NULL */
int           eigs_value_is_int(EigsValue *v);     /* stored int kind on an accessible value */
int           eigs_value_as_bool(EigsValue *v);    /* wrong type: 0 + error */
const char   *eigs_value_as_string_len(EigsValue *v, size_t *len);
const char   *eigs_value_as_string(EigsValue *v);  /* NULL if wrong type; borrowed pointer */
int           eigs_value_list_len(EigsValue *v);   /* wrong type: 0 + error */
EigsValue    *eigs_value_list_get(EigsValue *v, int i);    /* counted ref */
int           eigs_value_list_append(EigsValue *v, EigsValue *item);
EigsValue    *eigs_value_dict_get(EigsValue *v, const char *k);
int           eigs_value_dict_set(EigsValue *v, const char *k, EigsValue *val);
int           eigs_value_buffer_len(EigsValue *v);          /* wrong type: 0 + error */
double        eigs_value_buffer_get(EigsValue *v, int i);   /* OOB: 0.0 + error */
int           eigs_value_buffer_set(EigsValue *v, int i, double x); /* OOB: -1 + index_range */
```

`EIGS_TYPE_NUM` covers signed int64 and float, like Lua's `LUA_TNUMBER`.
`eigs_value_new_int` constructs an exact signed int64, like `lua_pushinteger`;
`eigs_value_new_num` constructs a float, like `lua_pushnumber`.
Both take their box from the calling thread's freelist, so both must be
called on a thread that is attached to a state; called with no state
attached, either one crashes (#2433 brought the integer constructor in
line with the float one, which already required it).
R2.4 canonicalizes every NaN at the C double boundary to
`0x7ff8000000000000`, on both input and output; finite values, infinities
and signed zeros keep their bits. `eigs_value_as_num` converts either kind to `double`,
like `lua_tonumber`; an int above 2^53 can lose precision in that conversion.
Use `eigs_value_as_int` for an exact integer result, like `lua_tointegerx`:

| input | result | `*ok` | new error |
|---|---:|---:|---|
| int, including `9007199254740993` | exact int64 | 1 | none |
| integral float in [-2^63, 2^63), including `3.0` and -2^63 | exact int64 | 1 | none |
| fractional or out-of-range number, including `1.5` and float 2^63 | 0 | 0 | none |
| non-number, including `NULL` | 0 | 0 | `type_mismatch` |

These conversion rules assume the calling thread can access the value.
For a foreign container the owner error takes precedence over conversion
errors (see [Host-held pointers and threads](#host-held-pointers-and-threads)).

The success pointer may be `NULL`. The accessor never clears a pending
error, and a numeric refusal does not replace it. `eigs_value_is_int`, like
`lua_isinteger`, tests the stored kind: it returns false for `3.0`, and
returns false without setting an error for any accessible non-number. All four numeric
operations leave ownership unchanged; each constructed value still needs
`eigs_value_release`.

The numeric and boolean conversions, list-length and buffer accessors leave a pending
`type_mismatch` error when `v` has the wrong type (including `NULL`); buffer
`get` and `set` leave `index_range` for a negative or past-the-end index. Their
read sentinels include NaN when a bool is read as a number. Use
`eigs_has_error`, `eigs_last_error_kind`, and `eigs_last_error_message` to
inspect the error, then `eigs_clear_error` when it has been handled. On a thread
with no attached state there is no error channel (`eigs_has_error` answers 0
there), so the sentinel is all such a caller gets.

`eigs_value_list_append`, `eigs_value_dict_set`, and `eigs_value_buffer_set`
return 0 on success or -1 on failure. A wrong-type target or a NULL target,
item, key, or value leaves a pending `type_mismatch` naming the function
and what it expected. A failed setter leaves the container unchanged. With
no attached state the setters return -1 alone.

`_list_get` / `_dict_get` return counted refs (caller releases). `_list_append`
/ `_dict_set` retain their own ref on `item`/`val`, so the caller still
owns the ref it passed in (release it after the call if it was freshly
constructed).

`eigs_value_new_buffer(count)` accepts 0 through 10,000,000 elements,
inclusive. A negative count returns `NULL` with a pending `value` error, and
a count above the cap returns `NULL` with a pending `limit` error. Inspect the
error on the attached state with `eigs_last_error_kind()`.

`eigs_value_new_string_len` copies exactly `len` bytes, including NUL.
A null pointer is valid only for zero length. `eigs_value_as_string_len`
borrows the bytes while the value is alive and stores their count in
`*len` if supplied. A non-string returns NULL and length zero.
`eigs_value_as_string` returns NULL for a string containing NUL.
The original constructor accepts a C string.

Buffers offer shared mutable storage. A host moving raw
bytes stores 0..255 per element. There is no copy at the boundary: pass a
host-built buffer to script (`eigs_set_global`) and the script's
`buf_set` mutations are visible back through `eigs_value_buffer_get` —
it is the same object. This is the seam a block-device embedder (EigenOS
M10) moves sectors through.

## Trace tape: record and replay without a filesystem

Hosted, the replay tape is `EIGS_TRACE`/`EIGS_REPLAY` files. The embed
API reaches the same machinery as bytes, so a freestanding embedder
(EigenOS M11's machine journal) can record and replay with no files:

```c
typedef void (*EigsTraceSink)(const char *bytes, size_t len, void *ud);
void eigs_set_trace_sink(EigsTraceSink cb, void *ud);  /* non-NULL enables recording */
int  eigs_trace_bind_stream(const char *key); /* current host attachment; copied */
int  eigs_set_replay_tape(const char *bytes, size_t len, int strict); /* copied; NULL clears */
int  eigs_replay_advance_session(void); /* explicit quiescent host boundary */
int  eigs_replay_take(const char *name, EigsValue **out);   /* 1 = served from tape */
void eigs_trace_record_nondet(const char *name, EigsValue *v);
#define EIGS_KIND(t) (1u << (unsigned)(t))
int  eigs_trace_declare_kind(const char *name, unsigned kinds);  /* 0 = refused */
```

The sink receives ONE complete newline-terminated record per call,
whatever its length and whatever else was staged in the same emit window
(#1142 — before that an oversized record arrived in ordered chunks, and a
record staged behind a scope transition rode along in
the same call). One call is one record, so a host may map calls to
journal entries directly. It fires from inside
evaluation — do not re-enter the runtime from it; buffer the bytes and
act between evals. While a replay tape is set, nondet builtins return
the recorded `N` values in order instead of consulting their live
sources. Exhaustion raises instead of falling back to a live source.
A record that replay cannot serve raises too: an `N` value that does not
parse, one of a kind the taking builtin cannot return, a non-finite
number for a builtin that never returns one, or a corrupt record met while
reading ahead. The first such record refuses the whole tape, and every
later take raises the same `EK_IO` error until the host installs another
tape or clears it. The file readers (`EIGS_REPLAY`, `--step`, DAP) exit 3
on the same records instead.

The first call a freshly installed sink receives is always its own `V`
header: the callback pointer and the header are published in the same
critical section, so a sibling state recording at that instant cannot
get a record in ahead of it.

**Replaying a sink journal.** Pass the complete records to `eigs_set_replay_tape`.
The runtime sends no `E` end record to a sink, even on normal shutdown.
The file readers (`EIGS_REPLAY`, `--step` and DAP) require one per session
and refuse a sink journal. Memory replay accepts a file tape with its end
records or a sink journal without them. A torn last record missing its
newline fails installation and leaves the previous tape in place. If the
host lost whole records at the end, replay can serve the remaining prefix
and raises when a call asks for a missing value. See
[File sessions and recording failures](TRACE.md#file-sessions-and-recording-failures).

**The runtime buffers nothing on your behalf.** Each record reaches the
sink from inside the call that emitted it, before that call returns.
Two consequences, both gated in `src/embed_concurrent.c` rather than
argued:

- **No tail is lost at exit.** A host that never calls `eigs_close` or
  `eigs_trace_shutdown` — it crashed, it is a freestanding kernel, it
  simply fell out of `main()` — has already received every byte
  (`exit-tail`: two forked children run the identical program through
  the identical sink, one tearing down properly and one exiting cold,
  and their streams must be byte-identical). The `atexit` handler inside
  `src/trace.c` is the CLI's flush of the `EIGS_TRACE` **file** tape;
  no embed entry point reaches it, and `EIGS_TRACE` opens no file for an
  embedded host.
- **The tape costs memory proportional to one RECORD, not to the
  journal.** With no file tape open, the record staging area rewinds
  after every hand-off (`sink-only-bounded`: the staging capacity is
  unchanged — 64 KiB — across 12 MB of sink bytes; 16 MB without the
  rewind). This is what makes the sink usable as EigenOS M11's journal
  on a machine with no filesystem to spill to.

**Per-state resources are released at `eigs_state_destroy`** (#739). The
HTTP server's route table and the libpq connection are owned by the
state that created them and torn down with it
(`ext_http_state_destroy`, `ext_db_state_destroy`). Sandbox budgets,
the `stream_open` file handle, the JIT's OSR threshold, and the
cooperative task scheduler are per-**thread** and released at
`eigs_thread_detach`. Two co-located states therefore do not share a
sandbox budget, close each other's stream, or freeze each other's JIT
tuning — all of which they did while those lived in process globals.
If an unclosed stream has a prior write failure or its final close fails,
thread detach (including during `eigs_close`) prints its path and the first
system error to stderr.
The trace tape and sink remain per-process by design (below).
Recording identity is attachment-local: `eigs_thread_switch` preserves it
when parking and restoring a state, while `eigs_thread_detach` releases the
binding. A later attachment on that OS thread gets a new lifetime. Each
attachment's stream separately announces its
line events and native/frame scope; a new tape session resets the emitted
caches. Native callbacks record through this binding even before their first
line event. Cooperative tasks keep their attachment's stream.

A sink installed while unattached belongs to a session-owned native opener;
other recording producers must attach. An attachment created later does not
inherit that native opener's stream zero. Recording lifetime tokens are internal;
independent hosts establish replay correspondence with `eigs_trace_bind_stream`.
Call it once before the attachment's first event/take, outside evaluation, with
a stable nonempty key of at most 1024 bytes. The bytes are copied. Active-session
duplicates, rebinding and late binding return zero without replacing the prior
identity. A key survives A/B/A switching and is released at detach. A key set
before a tape is active is checked when it binds to the session. Script-spawned
workers instead inherit causal parent/occurrence metadata automatically.


**A script's `exit` belongs to its evaluation** (#739, #1149). Each outer
`eigs_eval_string` or `eigs_eval_file` starts a fresh stop scope; a nested eval
from a host callback shares the active scope. `exit of N` is uncatchable and
stops the caller plus workers spawned in that scope. The first request keeps
its status. Workers retain their scope, including a worker that first starts
or spawns a child after a later host eval begins. A later eval neither erases
an old worker's stop request nor imports an old worker's late `exit`.

Returning from an eval does **not** mean every worker has finished. Runtime
channel, sleep and join waits wake on that scope's stop, but arbitrary native
I/O or a host callback is not asynchronously cancelled. Its worker observes
the request when it returns to the VM. An interrupted `thread_join` consumes
its handle and leaves the worker owned by the state for later reaping; it
does not return the target's result. `eigs_close` still waits for all workers,
including those in native I/O, before releasing handles, closures or state.
A host must finish or unblock its outstanding I/O before closing. Later evals
can run while those workers finish; the existing shared-value concurrency
rules still apply. A host reads an exit status before starting the next eval.

**The sink and the tape are per-PROCESS, not per-state** (#739, #1142,
#1143). With several states co-located, one sink serves them all.
Records are atomic (a process-wide tape mutex is held for each whole
record and each replay take). `eigs_close` shuts the tape **only when
it is closing the last live `EigsState`** — closing state A while B is
still evaluating used to drop B's records with no error. The teardown
that drops the sink while other states remain belongs to whoever owns
the process: call `eigs_trace_shutdown()`. A per-request or per-task
state must not call it; `eigs_close` of a non-last state does not.

"Am I the last state?" is answered ONLY by the return value of
`eigs_process_state_release(st)`, which unregisters, decides, and decrements in one step
under `src/state.c`'s attached-state lock. There is deliberately no
close-path count read to pair with it: reading the count and *then*
releasing is a time-of-check/time-of-use window in which two concurrent
`eigs_close` calls both see "2 live", neither believes it is last, and
the process tape outlives every state. That window is a few instructions
wide and proved unobservable from any harness on the dev box (0 kills in
2000 barrier-synchronised double-closes, on the fixed tree and on the
planted bug alike), so the class is closed **by construction** and gated
structurally rather than behaviourally: `tests/test_trace_mt.sh`'s
`close-count-toctou` rows fail if `eigs_close` reads a live-state count
at all, or if the bare counter (`eigs_process_state_count`, whose one
caller is `trace_shutdown`) gains a second caller. The mutation train's
`close-toctou` mutant reintroduces the bug and dies on those rows 10/10.

A worker that wants to release its own temporal history calls
`trace_thread_release()`, which `eigs_thread_detach` already does for
every thread. The per-name history behind `prev of x` / `at` /
`state_at` is per-thread and never shared.

Replay maps independently created host attachments by their keys, and script
children by their bound parent's spawn occurrence. Registration and first-event
order can differ from recording. A missing/duplicate binding or inconsistent
state grouping raises instead of taking another stream's value. A take holds
the same process-wide tape mutex a record emission holds, so it can never
interleave with one — `eigs_replay_take` will BLOCK for as long as a
concurrent sink callback runs, which is one more reason not to do slow
work inside the callback.

Ordinary takes stop at a later session header. At a host boundary, after parking
or joining every participating producer, call `eigs_replay_advance_session()`.
It returns one when it installs the next session, or zero if any current-session
N remains, there is no next session/source, or the caller is still evaluating.
Refusal preserves unread sibling outcomes. The host establishes quiescence;
holding the tape mutex alone is not evidence that other threads are between
evaluations. Continuing keyed and causal attachments resolve the new namespace
through lifetime metadata, never through repeated numeric IDs.

An installed memory tape suspends the file replay context as a whole. Clearing
memory restores the file's cursor, queued values, parser buffer, bindings and
strictness; it neither rewinds nor takes data from the memory source. A refused
memory replacement leaves the active context untouched and reports the reason
through `eigs_last_error_message()` on the attached state. The current tape grammar
and older-format refusal rule are documented in `docs/reference/TRACE.md`.

A function registered with `eigs_register_function` records one N record
under its registration name for each outer call. A raise occupies the
same position as a return. Its `!` marker precedes the error kind, message
and saved catch value (or `null`) in a list. Synchronous
nested inputs run live during capture and share the outer record. Replay returns the recorded value
or raises the recorded error without invoking the callback. Nested errors
retain their original line and message. Opaque fields of thrown values replay
as [placeholders](TRACE.md#format-versioning-411). When recording or replaying,
catch sees `null` for cycle back-edges, weak references and runtime handles,
including numeric task IDs and sockets. The host retains responsibility for closing its resources.
Remove manual take/record pairs from
these callbacks. Declare the possible result kinds before replay. A function
or other unsupported value anywhere in the result raises while recording. Register pure calculations,
output-only callbacks and tape controls with `eigs_register_function_live`
to run them during replay without recording their results.

```c
static EigsValue *my_sensor(EigsValue *arg) {
    (void)arg;
    return eigs_value_new_num(read_hw());
}

/* at registration: the kinds a recorded my_sensor value can have */
eigs_register_function("my_sensor", my_sensor);
eigs_trace_declare_kind("my_sensor", EIGS_KIND(EIGS_TYPE_NUM));
```

Replay checks every recorded value against its name's declared kinds and
refuses a record of another kind (a tape from `eigs_set_replay_tape`
raises, a file tape exits 3) -- a hand-edited
`my_sensor=true` never reaches code that reads a number -- and a host name
that was never declared. The runtime's own taped builtins are declared by
the runtime; `eigs_trace_declare_kind` refuses their names, an empty name,
`EIGS_TYPE_FN`/`EIGS_TYPE_OTHER` and an empty kind set (returns 0).

## FFI: calling host functions from script

A hard allocation failure in the runtime’s checked allocator prints
`eigenscript: out of memory` and terminates the hosted process with status
71. This skips exit handlers and cannot be caught by `try`. A freestanding
host supplies the exit hook. Sandbox budget refusals remain catchable.

```c
typedef EigsValue *(*EigsHostFn)(EigsValue *arg);
int eigs_register_function(const char *name, EigsHostFn fn);
int eigs_register_function_live(const char *name, EigsHostFn fn);
```

Default registration records results and skips the callback on replay.
Declare the result kinds with `eigs_trace_declare_kind`. Use the live form
when the callback must run on every call, including during replay.
Neither form records changes to buffers passed as arguments.

Registration follows the status and error rules for `eigs_set_global` above.

The argument shape mirrors EigenScript's built-in calling convention:

- 1-arg call (`host_fn of x`): `arg` is the raw value.
- N-arg call (`host_fn of [a, b, c]`): `arg` is a `VAL_LIST` of length N.
- 0-arg call (`host_fn of null`): `arg` is `null`.

The return value's reference is **adopted** by the runtime — return a
fresh `eigs_value_new_*` (or any other `make_*`-equivalent), and do
**not** release it yourself.

By name, code in `sandbox_run` can call only a host function that is
registered under the name of a builtin the sandbox allows, such as `print`. It
can also call any function that such a host function gives it.

What a host function runs on the same thread during the call counts against the
limits of that run. The exception is a `sandbox_run` of its own, which has its
own limits each time. The host function cannot `import` during the call, so load
the modules it needs before the run. That refusal, or a limit that runs out,
fails the run even if the host function clears the error.

A host function can keep a list, dictionary or function that it gets, and use
it after the run has ended. A function from there, also one inside a list or
dictionary, is still untrusted code. After the run it has no limits and can
import modules, which can read and write files, so call it only where you would
`eval` its text.

### Host-held pointers and threads

A list, dict, byte buffer, numeric buffer or text builder belongs to the
thread that created it (`docs/reference/CONCURRENCY.md`). A pointer the host
keeps does not change that. If a script calls a host function from a
`spawn` worker, the callback runs on the worker, and these rules hold
(#3109):

- A result that is another thread's container raises `value` ("list belongs
  to owner thread 0, accessed by thread 1") in the worker instead of reaching
  it. This holds for the live and the recorded form; the recorded form
  checks before the result reaches the tape, so the tape never holds the
  other thread's container. A resource handle or module namespace
  returns as the worker's own view, as a binding read gives.
- `eigs_value_list_len`, `eigs_value_list_get`, `eigs_value_list_append`,
  `eigs_value_dict_get`, `eigs_value_dict_set`, `eigs_value_buffer_len`,
  `eigs_value_buffer_get` and `eigs_value_buffer_set` refuse another
  thread's container with the same error and their failure sentinel. So do
  `eigs_value_list_append` and `eigs_value_dict_set` for an item or value that is another
  thread's container.
- `eigs_set_global` refuses another thread's container with `-1` and the
  owner error before changing either the global or module-visible binding.
  A worker may publish its **own** list by reference. It can read the same
  list back, but main's read raises the owner error even after join.
  Publication and join both preserve ownership. Main can replace the binding.
- `eigs_trace_record_nondet` raises the owner error even with the sink
  off. While recording, the tape holds the raise in place of the value.
  Declare the name's return kind as usual. `eigs_replay_take` serves the
  raise with status `1`, a counted null and the error pending. Inside a
  recorded callback the outer call alone records its outcome.
- `eigs_value_type` returns `EIGS_TYPE_NULL` with the owner error.
  `eigs_value_is_int` and the numeric and boolean conversions return
  zero, and both string queries return `NULL`, with the same error.
  Output lengths and success flags are zero. `eigs_value_retain` and
  `eigs_value_release` manage references without granting access.
- `eigs_value_list_get` and `eigs_value_dict_get` check ownership before
  container type. A foreign dict passed to the list getter or a foreign
  list passed to the dict getter returns `NULL` with the owner error.
  A wrong-type local container still returns `NULL` without a new error.
- `eigs_get_global` reads a binding like a script does, so a worker gets
  `NULL` and the owner error for another thread's ordinary container,
  even with an error already pending. A successful read of script `null`
  returns a counted value and preserves the pending error.

For a channel, thread or store handle or a module namespace, a binding read or callback
return builds the worker's own view. Passing the original host pointer
directly to `eigs_value_type`, `eigs_set_global` or
`eigs_trace_record_nondet` still raises the dict owner error. These calls
operate on the supplied dictionary, whose fields belong to its creator.
Even the type query follows this rule so classifying a pointer never
implies that its contents are available to the worker.

The check compares the container's owner with the calling thread's worker
id. Only `spawn` gives a thread its own id. Every thread attached with
`eigs_thread_attach` has id 0, the main thread's, so the runtime does not
separate host threads from each other: a host that shares a container
between its own threads must serialize that access itself. A thread with
no attached state has no error channel, and the accessors keep their
earlier behaviour there.

The check covers the container the host passes in or returns, not
containers nested inside it. The runtime keeps nesting safe by refusing a
foreign item at `_list_append` and `_dict_set`, so a list the host builds
through the API on a worker cannot hold another thread's container.

```c
static EigsValue *host_add(EigsValue *arg) {
    if (eigs_value_type(arg) != EIGS_TYPE_LIST) return eigs_value_new_null();
    if (eigs_value_list_len(arg) != 2)          return eigs_value_new_null();
    EigsValue *a = eigs_value_list_get(arg, 0);
    EigsValue *b = eigs_value_list_get(arg, 1);
    /* Check the types: eigs_value_as_num answers NaN for a bool and 0.0 for
     * other non-numbers, so an unchecked read turns `host_add of [true, 1]`
     * into a wrong number. */
    EigsValue *r = (eigs_value_type(a) == EIGS_TYPE_NUM && eigs_value_type(b) == EIGS_TYPE_NUM)
        ? eigs_value_new_num(eigs_value_as_num(a) + eigs_value_as_num(b))
        : eigs_value_new_null();
    eigs_value_release(a);
    eigs_value_release(b);
    return r;
}

eigs_register_function_live("host_add", host_add);
```

After registration, the script side calls it the same way as any
builtin: `host_add of [3, 4]`. Check argument types with `eigs_value_type`
before reading them: `eigs_value_as_num` answers NaN for a bool -- so a bool
read as a number poisons the host's arithmetic visibly instead of passing for
0 -- and 0.0 for any other non-number. Read a bool with `eigs_value_as_bool`.

A registered function joins the state's builtin layer as well as its global
scope (#1388): imported module code sees it, and a later host rebinding of
the name (`host_add is 0`) changes it for host code only, exactly as for a
runtime builtin.

## Linking

The embedding API is part of the standard runtime build — no separate
library. A host links against the runtime sources minus `main.c` (the
same set `make lsp` and `make fuzz` use). The Makefile target
`embed-smoke` is the worked example:

```make
EMBED_SOURCES := $(filter-out $(SRC_DIR)/main.c,$(SOURCES))
embed-smoke:
	$(CC) $(CFLAGS) -o /tmp/embed_smoke $(SRC_DIR)/embed_smoke.c $(EMBED_SOURCES) \
	    -DEIGENSCRIPT_EXT_HTTP=0 -DEIGENSCRIPT_EXT_DB=0 \
	    -DEIGENSCRIPT_VERSION='"$(VERSION)"' \
	    -lm -lpthread
	/tmp/embed_smoke
```

A host application copies that source set into its own build and
includes `src/eigs_embed.h`. Public headers needed at build time:
`src/eigs_embed.h` is sufficient — the internal `eigenscript.h`,
`vm.h`, etc. are *not* part of the embedding contract and may change
between minor releases.

## Threading and re-entrancy

- Inside one attachment, a host function the VM called may call
  `eigs_eval_string` again. The nested eval belongs to the evaluation that
  called the host function and shares its stop scope (#1149).
- One `EigsState` used from several OS threads: each thread calls
  `eigs_thread_attach`, and the host serializes eval calls on that state (a
  mutex around `eigs_eval_string` per state is enough). The global env and
  module cache belong to the state and are visible to every attached thread.
  Workers started by `spawn` follow docs/reference/CONCURRENCY.md instead.
- Separate `EigsState` instances have separate VM heaps and execution state.
  A host running states concurrently must still allow for these process-wide
  surfaces:
  - Trace tape, sink and replay state: one per process (#739). Each record
    and each replay take is **locked** by one process-wide tape mutex (#1142),
    and a sink installs atomically with its header. Installing a replay tape
    (`eigs_set_replay_tape`), `eigs_replay_advance_session` and
    `eigs_trace_shutdown` are **shared: the host must serialize** them against
    every state's evaluation (#1143).
  - Observer history behind `prev`, `state_at` and the temporal queries is
    **per-thread** (#739). The process-wide arming sets that decide which
    names it records are **locked** (#1145).
  - `g_trace_current_line` is **per-thread**: each attached `EigsThread` keeps
    its own diagnostic line, which neither a worker nor another state's thread
    overwrites (#1435). Unattached tooling uses a process-global fallback.
  - `g_source_provider` and its userdata are one process-wide registration:
    **shared: the host must serialize** `eigs_set_source_provider` against
    every state's evaluation (#1152). States importing on different threads
    can call the provider concurrently.
  - The module-namespace table behind `M.field` reads is process-wide and
    **locked**: writers take one leaf mutex, readers load an atomically
    published table that removal tombstones rather than rehashes, and a
    replaced table is retired while any thread could still be reading it
    (#1144).
  - `g_random_seeded` and the PRNG (one drand48 stream) behind `random`,
    `random_int`, `random_normal`, `audio_noise` and `seed_random` are
    **locked** (#1150). `seed_random` in one state reseeds the stream every
    state draws from, and thread scheduling decides the order of draws.
  - The process's SIGPIPE disposition is **shared: the host must serialize**
    any change it makes to it. The runtime never changes it (#1151).
  - The flag pointer that `eigs_set_abort_flag` installs is one process-wide
    abort source (#410): **shared: the host must serialize** registration
    against every state's evaluation. A set flag is consumed by whichever
    evaluation polls it, in any state; it cannot target one state.

### SIGPIPE

SIGPIPE belongs to the host. The runtime never changes the process's SIGPIPE
disposition, and no runtime code blocks, waits for or consumes SIGPIPE: the
host's handler, each thread's signal mask and any pending SIGPIPE stay as the
host left them, in every state and on every thread (#1151). The standalone
CLI installs no handler either; it runs under the disposition it inherited.

- **Socket sends** suppress SIGPIPE per call with `MSG_NOSIGNAL`. The HTTP
  server writes every response through `eigs_send_no_sigpipe`
  (`src/fsutil.c`, called from `src/ext_http.c`), and `net_send` makes its
  own `send` call with the flag (`src/ext_net.c`). A send to a closed or
  reset peer returns its error instead: `net_send` returns `-1`, and the HTTP
  server stops writing that response. `http_fetch` and `http_post` use libcurl
  with `CURLOPT_NOSIGNAL` set, so libcurl does not change the disposition
  either; SIGPIPE on those connections, and on the database extension's
  libpq connection (`src/ext_db.c`), is handled by that library.
- **`print`, `write` and `flush`** use stdio on stdout. When the host
  ignores or handles SIGPIPE, the call detecting a failure raises `io`
  with its name and the system reason. Buffered `write` output can first
  fail when flushed. Under the default disposition the
  write delivers SIGPIPE and the process ends, as a C program writing to a
  closed pipe does.
- **`eprint`** (#1636) flushes stdio's stderr buffer, then writes its line and
  newline together with `writev` on fd 2, continuing after a partial write.
  A lock spans the entire write, so lines from concurrent `eprint` calls
  stay whole even beyond `PIPE_BUF`. A blocked `eprint` does not hold up
  parsing, even at the open-file limit. `try_parse`, the source compile in
  `sandbox_run` and `--json` parses suppress only their own front-end text
  diagnostics. Other threads' reports and fatal errors still reach stderr.
  The lock does not cover runtime reports or `print`, so with `2>&1` a
  `print` line and an `eprint` line from different threads can still
  interleave past `PIPE_BUF`. When the host
  ignores or handles SIGPIPE, a failed write raises an `io` error,
  `eprint: stderr write failed: <reason>`; under the default disposition the
  write delivers SIGPIPE.
- **`exec_capture`** resets SIGPIPE to `SIG_DFL` in the forked child only,
  before `execvp` (`src/builtins_host.c`), so the captured command keeps the
  conventional broken-pipe behavior when the host ignores SIGPIPE. The parent
  never writes to the child: it reads the child's stdout, and the child's
  stdin is `/dev/null`.

The runtime has no parent subprocess-pipe-write path, and it is not a signal
router. It makes no promise about the origin or the count of a SIGPIPE that
arrives asynchronously while an evaluation runs, whether the host, another
thread or another process sends it: that signal is delivered under the host's
disposition and mask, and the runtime neither consumes nor attributes it. A
future runtime path that writes to a pipe brings its own measured requirement
and states its contract here (#1607). Section [0f2] checks that this
subsection names every `src/` file that controls SIGPIPE.

### File size limits

The embedding host owns the SIGXFSZ disposition. The standalone CLI
ignores it so writes past the process file size limit report EFBIG.
`exec_capture` restores the default disposition in the forked child
before running the command. The parent's disposition stays unchanged.

## Stability

The embedding API is stable in shape — names, signatures, and ownership
semantics in `eigs_embed.h` will not change incompatibly without a
CHANGELOG entry. The opaque types (`EigsState`, `EigsThread`,
`EigsValue`) intentionally hide their layout: those structs change
between releases and the only safe way to touch them is through the
documented accessors.

### Stored non-finite buffer data

`eigs_value_buffer_get` returns a canonical NaN for every stored NaN payload,
without rewriting the raw buffer cell. Every non-NaN bit, including infinities
and negative zero, is preserved. `eigs_value_buffer_set` canonicalizes an
incoming NaN before storing it. This is R2.4's explicit amendment of the
earlier R1.6z-D1 raw-NaN getter contract. Neither operation writes math flags
or raises for valid non-finite data. C callers can use `isfinite()` when their
application needs finite values. Exact NaN payload access inside a program
uses the signed-int `buf_get_bits` / `buf_set_bits` interface; those integers
are not passed through a floating-point conversion.
Wrong-type and out-of-range reports and their sentinels keep the API contract
above. Pure representation transport does not opt into strict arithmetic
trapping. The canonicalization policy is the same single double writer used
for variables and container slots (R2.4/N12; design §5 and §8).

### Generic operator exports

`EIGS_NUMBER_MODEL` is `2`: exact signed 64-bit integers beside IEEE 754
doubles, as specified by [the number-model design](../design/phase2-numbers.md).
Native runtimes can invoke the VM's complete generic operator behavior through
`eigs_op_binary` and `eigs_op_unary`, using the `EigsOperator` members declared
in `eigenscript.h`. Inputs are borrowed; the returned `EigsSlot` is a new
reference and must be released with `slot_decref`. A rejected operation leaves
the same error kind, message, and active source line as the corresponding VM
opcode; inspect it with the embedding error API.

These two calls are for compiled code that is already running as EigenScript.
The calling thread must be attached to a state, and must be in the IEEE 754
default floating-point environment: unlike the embedding entry points, they do
not save or install it.

```c
EigsSlot answer = eigs_op_binary(EIGS_OP_ADD, slot_from_int(20),
                                 slot_from_int(22));
/* use answer */
slot_decref(answer);
```
