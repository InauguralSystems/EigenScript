/*
 * eigs_embed.h — public embedding API for EigenScript (Phase 10).
 *
 * The minimal surface a C/C++ host needs to embed the runtime:
 *
 *   - lifecycle (open/close, or finer-grained state_new/thread_attach)
 *   - eval source strings / files
 *   - read + write global bindings
 *   - construct, inspect, and release values
 *   - register C functions callable from EigenScript
 *
 * Multi-state (Phases 1-9) means the host can keep several interpreters
 * alive concurrently; eigs_thread_attach binds the calling OS thread to
 * one of them. All API calls operate on the attached state implicitly via
 * the eigs_current TLS pointer — pass NULL/no state argument to value or
 * eval calls and they target whichever state the calling thread is on.
 *
 * Ownership: every API that returns an EigsValue* returns a counted ref
 * the caller owns and must release with eigs_value_release. APIs that
 * accept an EigsValue* either store it (consuming the caller's ref) or
 * leave the caller's ref untouched — the comment on each prototype says
 * which.
 *
 * Signal contract: the runtime does not change any signal disposition
 * process-wide. CLI-only signal handlers installed by src/main.c are not
 * reached through this embedding API.
 */
#ifndef EIGS_EMBED_H
#define EIGS_EMBED_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct EigsState  EigsState;
typedef struct EigsThread EigsThread;
/* EigsValue is the internal `Value` — kept opaque for embedders, so the
 * field layout can change without breaking the API. */
typedef struct Value      EigsValue;

/* ---- Lifecycle ---------------------------------------------------- */

/* #3112: dictionaries, module namespaces and environments hash their string
 * keys with SipHash under one 128-bit process key, so input that a program
 * stores as keys cannot force colliding chains. Hosted builds draw the key
 * from the OS at the first eigs_open / eigs_state_new. A host may supply its
 * own 16 bytes of entropy first; the freestanding profile has no OS source
 * and REQUIRES this call before its first state. Returns 0 when the key is
 * set, -1 when key is NULL or a key is already fixed (the first state or a
 * previous call fixed it; it never changes during a process). Keep the bytes
 * secret: anyone who knows the key can build colliding input.
 * EIGS_EMBED_HASH_KEY lets a host test for this call at compile time. */
#define EIGS_EMBED_HASH_KEY 1
int         eigs_set_hash_key(const unsigned char key[16]);

/* One-shot: state_new + thread_attach + register builtins. Returns NULL on
 * failure (already attached, OOM, no hash key: OS entropy unavailable or, in
 * the freestanding profile, none supplied by eigs_set_hash_key). The returned state must be closed with
 * eigs_close from the same OS thread.
 *
 * #1143: eigs_close tears down THIS state. It shuts the process-wide trace
 * tape / embed sink / replay reader only when it is closing the last live
 * EigsState. A host that wants the tape closed while other states remain
 * (or that used the fine-grained state_new/destroy API) calls
 * eigs_trace_shutdown. */
EigsState  *eigs_open(void);
void        eigs_close(EigsState *st);
void        eigs_trace_shutdown(void);

/* Finer-grained lifecycle for hosts that need to attach multiple threads
 * to the same state, or build the state in stages. eigs_state_new returns
 * NULL when no hash key can be fixed, exactly as eigs_open does. */
EigsState  *eigs_state_new(void);
void        eigs_state_destroy(EigsState *st);
EigsThread *eigs_thread_attach(EigsState *st);

/* A state reads EIGS_STRICT once for the arithmetic trap when created.
 * Argument guards always raise and have no configurable property. Both
 * calls below change only arithmetic traps. Zero disables the trap and
 * every nonzero value enables it. Each call is valid after eigs_state_new
 * or eigs_open, but must precede that state's first evaluation. Each is
 * null-safe. Never call a setter concurrently with evaluation of its
 * state. */
/* Configure the simultaneous frame limit before execution. Returns 1
 * on success, 0 for invalid limits or a state that has started running. */
int         eigs_state_set_max_call_depth(EigsState *st, int depth);
void        eigs_state_set_strict(EigsState *st, int enabled);
void        eigs_state_set_strict_arithmetic(EigsState *st, int enabled);

/* Single-thread multi-state switching: park the calling thread's current
 * attachment (nothing is torn down) and activate its attachment to `st`,
 * creating one on first use. Returns the (possibly new) EigsThread, or
 * NULL on failure. After a switch, eigs_eval_string / globals / values
 * operate on `st`. Rules: (1) a value belongs to the state that created
 * it — never carry EigsValue pointers across a switch; copy numbers out.
 * (2) eigs_close(st) must be called while attached to st (switch first)
 * and leaves the thread detached — switch to another state afterwards.
 * This is the cooperative-scheduler seam (EigenOS M9: task = state). */
EigsThread *eigs_thread_switch(EigsState *st);
void        eigs_thread_detach(void);
/* Set up the global env + register stdlib builtins on the calling thread's
 * state, pinning default observer recording open for native callers. Idempotent: returns 0 if already initialized. -1 if not attached. */
int         eigs_state_init_runtime(EigsState *st);

/* ---- Eval --------------------------------------------------------- */

/* Tokenize, parse, compile, and execute `src` in the attached state's
 * global env. Returns the script's last expression value (a counted ref
 * the caller must release) or NULL on parse/runtime error — call
 * eigs_last_error_message() for details. */
EigsValue *eigs_eval_string(const char *src);
/* Read `path` and eval its contents. Sets script_dir for `import`/
 * `load_file` resolution to the file's directory. */
EigsValue *eigs_eval_file(const char *path);

/* Opt in (enabled != 0) to per-unit observer gating on this attached state.
 * Host promise: no eval unit interrogates a binding assigned by an earlier
 * unit, directly or through called code. Default off: evals record all units.
 * Call only between evals, with exclusive state access. Applies to string and
 * file evals. Missing history is sticky: subsequent observer-reading units
 * conservatively fail with an error naming EIGS_OBS_FORCE=1, even if their
 * bindings are independent. Restart with FORCE set before the first eval to
 * recover. Retained compiled functions keep their accumulated gate verdict.
 * Registered C callbacks pin evals open; registering after a history gap
 * makes subsequent evals fail before entering opaque host code.
 * Disabling the opt-in records future work; it cannot repair missing history. */
void eigs_set_eval_observer_isolated(int enabled);
/* Recording starts open. Explicit host arming pins the current unit and the
 * next eval that reaches compilation open, including an isolated eval. The
 * next-boundary request is consumed once; arm before each unit whose writes
 * a direct host predicate needs. Idempotent; never repairs missing history. */
void eigs_obs_enable(void);

/* ---- Errors ------------------------------------------------------- */

/* Error message from the most recent eval/runtime failure on this thread,
 * or NULL when no error is pending. The returned pointer is owned by the
 * thread state — copy it if you need to keep it past the next API call. */
const char *eigs_last_error_message(void);
int         eigs_has_error(void);
void        eigs_clear_error(void);

/* #406: kind of the pending error, from the closed vocabulary documented
 * in docs/reference/DIAGNOSTICS.md ("undefined_name", "type_mismatch", "value",
 * "index_range", "parse", "io", "limit", "sandbox", "interrupt",
 * "assert", "internal"; "user" for `throw`). NULL when no error is
 * pending. Same lifetime rules as eigs_last_error_message (the kind
 * string itself is static). eigs_last_error_line is 1-based, 0 when
 * unknown. */
const char *eigs_last_error_kind(void);
int         eigs_last_error_line(void);

/* ---- Globals ------------------------------------------------------ */

/* Bind `val` into the global env under `name`. The store retains its own
 * reference; the caller's ref on `val` is left untouched (release it if
 * the value was freshly constructed).
 * set_global refuses a foreign container before updating either binding.
 * Publishing the caller's own container preserves its owner, even after join.
 * Both set_global and register_function return 0 on success or -1 on
 * failure. A NULL argument leaves a type_mismatch error naming the
 * function and argument. Valid arguments before runtime initialization
 * leave a "value" error. Without an attached state they return -1 alone.
 * A reserved runtime name (one containing `#`, e.g. the f-string conversion
 * `_#fstr`, #1322) is refused by eigs_set_global, eigs_get_global and
 * eigs_register_function: nothing is bound, get returns NULL, and a "value"
 * error is left pending (eigs_has_error / eigs_last_error_message). */
int         eigs_set_global(const char *name, EigsValue *val);
/* Look up `name` in the global env. Returns a counted ref (caller releases)
 * or NULL if unbound or refused, even with an error already pending. */
EigsValue  *eigs_get_global(const char *name);

/* ---- Values ------------------------------------------------------- */

typedef enum {
    EIGS_TYPE_NULL = 0,
    EIGS_TYPE_NUM,      /* int and float, like Lua's LUA_TNUMBER */
    EIGS_TYPE_STR,
    EIGS_TYPE_LIST,
    EIGS_TYPE_DICT,
    EIGS_TYPE_FN,
    EIGS_TYPE_BUFFER,
    EIGS_TYPE_OTHER,
    EIGS_TYPE_BOOL      /* #1637; appended so the earlier values keep their numbers */
} EigsValueType;

/* R2.4: each public double input/output maps every NaN payload to canonical
 * 0x7ff8000000000000. All non-NaN bits, including infinities and signed zero,
 * are preserved. This is a representation boundary, not a strict-mode trap. */
EigsValue     *eigs_value_new_num(double n);
EigsValue     *eigs_value_new_int(int64_t n);      /* exact signed int64 */
EigsValue     *eigs_value_new_string_len(const char *s, size_t len);
EigsValue     *eigs_value_new_string(const char *s);
EigsValue     *eigs_value_new_null(void);
EigsValue     *eigs_value_new_bool(int b);         /* #1637: the true/false value */
EigsValue     *eigs_value_new_list(int capacity);
EigsValue     *eigs_value_new_dict(int capacity);
void           eigs_value_retain(EigsValue *v);
void           eigs_value_release(EigsValue *v);

/* On a spawn worker, inspecting another thread's container leaves a
 * value error. Type returns EIGS_TYPE_NULL, numeric and boolean queries
 * return zero and string queries return NULL. Retain/release only manage
 * references and do not confer access to the container. */
EigsValueType  eigs_value_type(EigsValue *v);
double         eigs_value_as_num(EigsValue *v);     /* wrong type: sentinel + error; bool sentinel is NaN */
/* Like lua_tointegerx: exact int64 from int or integral float. Numeric
 * refusal returns 0 with *ok=0 and sets no error; an accessible non-number also sets a
 * type error. ok may be NULL. Existing pending errors are never cleared. */
int64_t        eigs_value_as_int(EigsValue *v, int *ok);
int            eigs_value_is_int(EigsValue *v);    /* like lua_isinteger for accessible values */
int            eigs_value_as_bool(EigsValue *v);    /* wrong type: 0 + error */
const char    *eigs_value_as_string_len(EigsValue *v, size_t *len);
const char    *eigs_value_as_string(EigsValue *v);  /* Borrowed. NULL for non-strings or strings containing NUL. */

int            eigs_value_list_len(EigsValue *v);   /* wrong type: 0 + error */
EigsValue     *eigs_value_list_get(EigsValue *v, int i);   /* counted ref */
/* Appends `item` to `v`. The list retains its own ref; the caller's ref on
 * `item` is left untouched. list_append, dict_set and buffer_set return 0
 * on success or -1 on failure. A wrong target type or NULL argument leaves
 * a type_mismatch error. Failure leaves the container unchanged. Without
 * an attached state these setters return -1 alone. */
int            eigs_value_list_append(EigsValue *v, EigsValue *item);

/* Counted ref on hit; NULL on miss or wrong type. */
EigsValue     *eigs_value_dict_get(EigsValue *v, const char *k);
/* Same status, error and ownership rules as list_append. */
int            eigs_value_dict_set(EigsValue *v, const char *k, EigsValue *val);

/* ---- Buffers -------------------------------------------------------
 * The script-side `buffer of n` value: a flat mutable array of nums,
 * NUL-safe end to end — the natural carrier for binary data across the
 * host boundary (a bytes-in-a-string round trip is not; strings are
 * C-terminated). Elements are doubles, same as in-language; a host
 * moving raw bytes stores 0..255 per element. Script sees the same
 * object through buf_get/buf_set/len — no copy at the boundary. */
/* Zeroed 1-D buffer, 0 through 10,000,000 elements inclusive. Returns NULL
 * for an invalid count. An attached state receives value for a negative
 * count, or limit for a count above the cap. */
EigsValue     *eigs_value_new_buffer(int count);
/* Wrong-type inputs (including NULL) leave a pending type_mismatch error.
 * Out-of-range get/set leave index_range. buffer_set returns 0 on success
 * or -1 on failure and only writes on success. A thread
 * with no attached state has no error channel and gets the sentinel alone. */
int            eigs_value_buffer_len(EigsValue *v);          /* wrong type: 0 + error */
/* R2.4: valid reads return a canonical NaN or preserve all non-NaN bits,
 * including infinities and signed zero. The getter does not rewrite the raw
 * buffer cell. The setter canonicalizes its incoming double before storing.
 * Neither writes math flags or raises for a valid element. Raw payload access
 * in programs uses buf_get_bits/buf_set_bits, whose values are signed ints. */
double         eigs_value_buffer_get(EigsValue *v, int i);   /* OOB: 0.0 + error */
int            eigs_value_buffer_set(EigsValue *v, int i, double x); /* OOB: -1 + index_range */

/* ---- Trace tape (record + replay) ----------------------------------
 * The runtime's replay tape (hosted: EIGS_TRACE / EIGS_REPLAY files),
 * reachable without a filesystem. Install a sink and every tape record
 * (V/L/A/N lines) streams to it as bytes — the sink receives ONE
 * complete newline-terminated record per call, whatever its length and
 * whatever else was staged in the same emit window (#1142; before that
 * an oversized record arrived in chunks, and a record staged behind a
 * scope transition rode along in the same call).
 * Installing a sink ENABLES recording — the first bytes are the
 * version header (`V <format> <runtime>`, #411); a journal appended
 * across several installs carries one header per session. Passing NULL
 * stops recording. The sink fires from inside evaluation — do not
 * re-enter the runtime from it; buffer the bytes and act between evals.
 * The sink and the tape are per-PROCESS (#739/#1142/#1143): one sink
 * serves every co-located EigsState, each record is emitted under a
 * process-wide tape mutex, and eigs_close shuts the tape only when it
 * closes the last live state. Call eigs_trace_shutdown to drop the
 * sink/tape/replay reader explicitly. The exact opener lifetime owns stream
 * zero; independent hosts bind stable keys and script children inherit
 * parent/occurrence correspondence. Missing correspondence raises rather than
 * selecting a stream by OS thread, state address or first-event order.
 *
 * NOTHING IS BUFFERED FOR YOU, and that is a promise, not an accident:
 * each record reaches the sink from inside the call that emitted it,
 * before that call returns. A host that exits without eigs_close or
 * eigs_trace_shutdown therefore loses no tail — there is no tail. (The
 * `atexit` flush in src/trace.c belongs to the CLI's FILE tape; no embed
 * entry point reaches it, and EIGS_TRACE opens no file for an embedded
 * host.) The same property bounds the tape's MEMORY: with no file tape
 * open, the staging buffer rewinds after every hand-off, so the runtime
 * holds at most one record's worth of tape however long the journal
 * grows. Both are gated — `exit-tail` and `sink-only-bounded` in
 * src/embed_concurrent.c.
 *
 * The header is atomic with the install: the first call a freshly
 * installed sink receives is always its own `V` record, even if another
 * EigsState is recording at that moment.
 *
 * eigs_set_replay_tape hands the whole tape back as the replay source
 * (bytes are copied; NULL restores a suspended file source, if any).
 * Every record must end in a newline. File tapes end each session with
 * an E record. Memory installation accepts that record but does not
 * require it, since the sink never emits it.
 * File and memory sources own separate cursors, pending values, parser state,
 * bindings and strictness; suspension does not rewind or discard any of them.
 * The replay source is process-wide, so installation is refused while ANY
 * live EigsState in the process owns a live runtime/OS handle (stores,
 * sockets, files, threads, channels, tasks, gfx, audio, database, or HTTP):
 * it returns 0, leaves the prior source untouched, and reports an error
 * naming every open handle kind and whether another state holds one. Close
 * the handles first; closed channels and finished, joined or detached
 * tasks and threads do not count. The check reads every state's resources,
 * so call it only while no other state is evaluating (as for
 * eigs_replay_advance_session). Returns 0 on OOM or when the tape is
 * REFUSED: a tape whose version headers are missing, torn, or don't
 * match this runtime (format and version both) is never installed —
 * version-and-reject, no migration (#411, docs/reference/TRACE.md; reason goes to
 * stderr and eigs_last_error_message() on the attached state).
 * Every session header in a concatenated journal is validated
 * at install time, so refusal always happens here, not mid-eval. The
 * call is atomic: on any 0 return the previously installed tape (and
 * its strict mode) survives untouched. An empty journal is refused —
 * a fresh store has nothing to replay; install nothing instead. Store
 * tape bytes verbatim. Unknown kinds, NUL bytes and malformed record
 * fields are refused at install. Keep host events outside the tape.
 * While replay is active, nondet builtins return the tape's recorded N
 * values in order instead of consulting their live sources. `strict`
 * makes a tape/program name mismatch fatal instead of
 * logged-and-tolerated. A record the take cannot serve (a value that does
 * not parse, the wrong kind, a non-finite number, a corrupt record) refuses
 * the tape: that take and every later one raise an EK_IO error, and the host
 * goes on (#3004).
 *
 * Registered functions record the outer return or raise, including the effect of
 * synchronous nested inputs. Replay returns or raises without calling the host. Successful
 * returns must be encodable. Opaque leaves of thrown payloads replay as
 * placeholders with the original error line and message. Recording and replay
 * expose cycle back-edges, weak references and runtime handles (including task IDs)
 * as null in caught values. Declare accepted kinds before replay:
 *   eigs_register_function("my_sensor", my_sensor);
 *   eigs_trace_declare_kind("my_sensor", EIGS_KIND(EIGS_TYPE_NUM));
 * Use eigs_register_function_live for callbacks that must always run.
 */
typedef void (*EigsTraceSink)(const char *bytes, size_t len, void *ud);
void eigs_set_trace_sink(EigsTraceSink cb, void *ud);
/* Bind the current host attachment to a stable replay key. Call once before
 * its first recording event/replay take, outside evaluation. The nonempty
 * NUL-terminated key is copied (at most 1024 bytes). Keys must be unique per
 * session; a refused duplicate/late binding returns 0 without changing the
 * previous identity. Script-spawned workers bind by their parent/occurrence
 * automatically and cannot be rebound. The opener needs no key. */
int  eigs_trace_bind_stream(const char *key);
int  eigs_set_replay_tape(const char *bytes, size_t len, int strict);
/* Advance the active source to its next V namespace. Call only between
 * evaluations after parking/joining every participating producer. Returns 0
 * while any current-session N is unconsumed, at EOF, without a source, or
 * from inside the caller's VM/native evaluation. A refusal preserves queued
 * values; a successful advance preserves continuing lifetime correspondence.
 * This is an explicit host action: ordinary TAKE never crosses V. */
int  eigs_replay_advance_session(void);
/* Recording a foreign container raises an owner error. A take of that
 * recorded raise returns 1 with a counted null and the error pending. */
int  eigs_replay_take(const char *name, EigsValue **out);   /* 1 = served */
void eigs_trace_record_nondet(const char *name, EigsValue *v);
/* #1637: declare, when registering a host nondet function, the kinds its
 * recorded value can have: EIGS_KIND(EIGS_TYPE_NUM) | EIGS_KIND(EIGS_TYPE_NULL).
 * Replay refuses a record of any other kind, and a host name that was never
 * declared (a memory tape raises, a file tape exits 3; #3004) -- a
 * hand-edited `my_sensor=true` cannot replay as a
 * bool into code that reads a number. Returns 0 (nothing changed) for an
 * empty name, no kinds, a FN/OTHER kind, or a runtime builtin's name (those
 * are declared by the runtime). Declaring again replaces the kinds. */
#define EIGS_KIND(t) (1u << (t))
int  eigs_trace_declare_kind(const char *name, unsigned kinds);

/* ---- Async abort -----------------------------------------------------
 * Register a flag the host may set from an interrupt/signal context (a
 * ctrl-c handler, a timeout timer, an OS keyboard IRQ). The interpreter
 * polls it on every loop back-edge; when set, the running eval raises an
 * ordinary runtime error ("aborted") and the flag is CONSUMED — one set
 * aborts exactly one eval, and the state stays usable for the next eval.
 * The host side is async-signal-safe by construction: setting the flag is
 * a plain store into the host's own int (register it once; pass NULL to
 * unregister). Process-global, not per-state: the semantic is "abort
 * whatever is evaluating."
 *
 * Every tier polls the flag — interpreter back-edges and JIT/OSR-native
 * back-edges alike (#410) — so a hard timeout holds at full speed. One
 * documented caveat: the error is catchable like any runtime error — a
 * `try` around the loop observes it (set the flag again if the program
 * keeps looping). */
void eigs_set_abort_flag(volatile int *flag);

/* ---- FFI ---------------------------------------------------------- */

/* Host function signature mirrors the internal BuiltinFn: `arg` is the
 * raw single argument when the script called with one arg, a VAL_LIST of
 * args for multi-arg calls, or NULL for zero-arg calls. The returned
 * value's ref is adopted by the runtime — return a fresh make_*-style
 * EigsValue and don't release it yourself. */
typedef EigsValue *(*EigsHostFn)(EigsValue *arg);
/* Same status and NULL or reserved-name errors as eigs_set_global. */
int eigs_register_function(const char *name, EigsHostFn fn);
/* Pure, output-only and tape-control functions run even during replay
 * and produce no automatic N record. */
int eigs_register_function_live(const char *name, EigsHostFn fn);

/* ---- Source provider (the module seam) ------------------------------
 *
 * `import name` consults the registered provider FIRST, in every build
 * profile; the filesystem chain is the fallback (hosted) or absent
 * (freestanding — where the provider is the ONLY module source, e.g.
 * EigenOS's ROM bundle of stdlib + programs baked into the kernel
 * image). Return the module's source text for `name` ("math", not
 * "lib/math.eigs"), or NULL if the provider doesn't carry it. The
 * returned pointer must stay valid for the duration of the import call
 * (the runtime copies it immediately); static or caller-backed strings are
 * ideal. Provider-served modules are cached like file modules — a
 * second `import name` binds the same module dict. The provider is
 * asked when an import runs, except in a replay. An isolated evaluation
 * can also ask it earlier, while the importer compiles, so do not count
 * the calls. sandbox_run never asks it, as an import there is refused.
 * The provider may evaluate source itself. Clear an error that this
 * leaves (eigs_clear_error): it fails the import or, while the importer
 * compiles, the whole evaluation. If evaluations are isolated, call
 * eigs_obs_enable before each one here, or observer recording can end for
 * the importer (#3259). In a recorded run, start no task or worker here: a
 * replay gives what those read to the program (#3260). Pass fn=NULL to
 * unregister. */
typedef const char *(*EigsSourceProvider)(const char *name, void *userdata);
void eigs_set_source_provider(EigsSourceProvider fn, void *userdata);

#ifdef __cplusplus
}
#endif

#endif /* EIGS_EMBED_H */
