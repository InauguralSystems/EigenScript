/* ================================================================
 * EigenScript Trace — Phase 1: line/assignment event recorder
 * ================================================================
 * Off by default. Enabled by setting EIGS_TRACE=<path> in the env.
 * Output is a text tape — name-keyed assignment deltas + line events —
 * intended to back temporal interrogatives (`what of x at line 42`,
 * `where of y`, etc.) in later phases.
 *
 * Hot-path cost when disabled: one predicted-not-taken branch on the
 * extern int g_trace_enabled at each hook site.
 */
#ifndef EIGENSCRIPT_TRACE_H
#define EIGENSCRIPT_TRACE_H

#include "int_narrow.h"
#include <stdint.h>
#include <stddef.h>

/* EigsSlot is defined in eigenscript.h. For the trace API surface we
 * only need the union shape, so guard with the same sentinel that
 * eigenscript.h uses, to avoid a re-typedef (#2640). */
#ifndef EIGENSCRIPT_EIGSSLOT_UNION_DEFINED
#define EIGENSCRIPT_EIGSSLOT_UNION_DEFINED
typedef union { double d_; uint64_t u; } EigsSlot;   /* d_: read via SLOT_F64_RAW (#1637) */
#endif

/* Tape format version (#411). Every tape's first line is a header record:
 *   V <format> <runtime-version> <dict-key>
 * Bump this integer on ANY change to the tape encoding — record kinds,
 * value serialization, escaping, truncation markers, the header itself.
 * Readers accept the base and capped formats with a matching runtime.
 * Older readers must refuse the capped format before serving a listing
 * in construction order (docs/reference/TRACE.md). */
#define TRACE_FORMAT_VERSION 16  /* mandatory dictionary key in the session header */
#define TRACE_CAPPED_FORMAT_VERSION 18  /* construction order and refusal schedule */
#define TRACE_STREAM_KEY_MAX 1024

/* Parse one v10 float token (finite decimal, inf, -inf, nan). Advances only
 * on success; also shared by the non-executing step/DAP reader. */
int trace_parse_float_token(const char **cursor, double *out);

/* B payload parser shared with the non-executing tape reader. key_hex points
 * into the caller's NUL-terminated payload; it is borrowed, never freed here. */
typedef struct {
    uint64_t lifetime, state, spawn_base, parent, occurrence;
    char kind;                 /* r=root, h=host, c=child, l=local */
    const char *key_hex;
} TraceAssociation;
int trace_parse_association(const char *payload, TraceAssociation *out);

/* A record inside a session. Offsets refer to the input line; the
 * stepper splits the name from its fields only after validation. */
typedef struct {
    uint64_t id;
    size_t payload, separator;
    int number;          /* line or scope depth */
    uint32_t serial;
} TraceRecord;
int trace_parse_record(const char *line, TraceRecord *row, const char *reader);

typedef struct { char text[512]; } TraceRefusal;

/* #2487: validate every session before replay or stepping. Call once
 * per line (excluding the newline), then with line == NULL at EOF.
 * Sinks may omit E. A present E always closes the session. */
typedef struct {
    TraceRefusal *refusal;
    const char *reader;
    int require_end;
    size_t session_index;
    int ended;
    uint64_t continuation_id;
    size_t remaining;    /* encoded bytes still owed by a framed N */
    int gap;             /* bytes left for a character that did not fit */
} TraceSessions;
int trace_session_check(TraceSessions *sessions, const char *line, size_t len,
                        int newline);

/* Reserve an id for an external producer (for example a future GPU stream).
 * CPU and embedded streams use the same allocator lazily. UINT64_MAX means
 * there is no active tape session. */
uint64_t trace_external_stream_acquire(void);

/* Internal attachment lifecycle. No runtime-owned pointer is retained by
 * the tape; recording bindings are attachment-owned and freed at detach.
 * A state switch parks the existing token/binding without resetting it. */
struct EigsThread;
struct EigsState;
struct TraceSpawnBinding;
void trace_state_init(struct EigsState *state);
void trace_attachment_init(struct EigsThread *thread);
void trace_attachment_destroy(struct EigsThread *thread);
int trace_bind_stream(const char *key);
int trace_spawn_prepare(struct TraceSpawnBinding **out);
void trace_spawn_attach(struct TraceSpawnBinding *binding);
void trace_spawn_release(struct TraceSpawnBinding *binding);

/* 1 when EIGS_TRACE was set and a tape was successfully opened.
 * Hook sites in vm.c gate on this directly so the disabled case
 * costs one load + one branch. */
/* ATOMIC ACQUIRE load — shutdown stores RELEASE. An assignment through this
 * name fails to compile so write sites stay enumerable (same idiom as
 * g_trace_hist). The JIT does not bake this address. */
extern int g_trace_enabled_storage;
#define g_trace_enabled __atomic_load_n(&g_trace_enabled_storage, __ATOMIC_ACQUIRE)
#define trace_enabled_store(v) __atomic_store_n(&g_trace_enabled_storage, (v), __ATOMIC_RELEASE)

/* Stores enter the shared hooks when a live observer, tape, temporal query
 * or replay under a heap cap needs them. A tape emits every assignment and a
 * live dump can inspect the store, but neither should keep unqueried weak
 * targets alive.
 * The compiler separately arms history for names reached by temporal
 * queries, or all names for a query such as state_at. */
/* ATOMIC, relaxed — same idiom and same reason as the per-state obs flags in
 * eigenscript.h (round 17): a worker's sandbox_run/vm_run_bytecode reaches
 * chunk_arm_temporal, which stores these PROCESS globals while every other
 * thread reads them at per-assignment safepoints (CASE(SET_NAME), and
 * eigs_obs_gate_open's second operand — the branch made g_trace_obs_hist
 * load-bearing for the gate verdict). TSan: 2 warnings, 3/3, same repro shape
 * as the obs-flag race; the INSTANCE pre-exists on main (verified there, same
 * 2 warnings), but the flags became verdict-carrying here. The macros are
 * LOADS; writes must use trace_flag_store, so the write sites stay
 * enumerable by the compiler. The separate arm NAME SETS (g_arm_*, g_occ_*)
 * are race-free since #1145: g_arm_mu covers every reader, writer, and
 * shutdown free, exercised by spawn and two-state TSan witnesses. */
extern int g_trace_hist_storage;
#define g_trace_hist __atomic_load_n(&g_trace_hist_storage, __ATOMIC_RELAXED)

/* #827: turn history recording on.
 *
 * trace_arm_history_name(n) — narrow: record only assignments to `n` (plus
 * any other armed name). Use when the query's target is a compile-time
 * identifier, which is every form that actually reads the history
 * (`prev of x`, `<kw> is x at L` — both compile to a NAMED opcode).
 *
 * trace_arm_history_all() — wildcard: record every name. Required by
 * `state_at` (it queries all names) and by anything that
 * turns recording on without naming a name (the REPL, `record_history of 1`).
 * Retained history is a strong root. The arming set can only grow within
 * a session because earlier assignments cannot be recovered later.
 *
 * trace_history_disable() — the `record_history of 0` opt-out; stops retaining
 * history, while an open tape or replay keeps the assignment hooks armed.
 *
 * trace_arm_history_all_mt() — widen to the wildcard WITHOUT enabling
 * recording. `spawn` calls this as its last single-threaded act: the armed-name
 * set is process-global and the compiler grows it, so a worker running
 * eval/load_file would realloc it under another worker reading it (a UAF, not
 * a torn read). After widening, the filter reads only two ints and the name
 * array is never touched again. A program with no temporal query must not
 * start recording just because it made a thread, hence the separate entry
 * point. The narrowing is a per-assign CPU optimization for the
 * single-threaded long-running programs #827 was about; the history is
 * bounded either way. */
/* Diagnostic-only compilation must not arm process-wide history.  Suppression
 * is per-thread and nestable: unlike snapshot/restore it cannot narrow arming
 * performed concurrently by another embedded state. */
void trace_arm_suppress_begin(void);
void trace_arm_suppress_end(void);
void trace_arm_observer_history(void);

/* Enter the interpreter and native store hooks for tape output, live diagnostics
 * or a replay under a heap cap, without selecting any additional names for
 * temporal history. */
void trace_arm_assignment_hooks(void);
void trace_arm_history_all(void);
void trace_arm_history_all_mt(void);
void trace_arm_history_name(const char *name);
void trace_history_disable(void);
int trace_history_requested(void);

/* #868: arm the OCCURRENCE RING for `name` — a third, strictly narrower tier
 * than the two above.
 *
 * The line-keyed history (#827) retains only the strict suffix minima of the
 * line sequence, so a loop body that assigns one name N times keeps exactly ONE
 * live entry: every iteration but the last is unaddressable. That pruning is
 * what bounds the history by program TEXT, and it is not negotiable — so
 * per-iteration addressing needs its own storage with its own bound.
 *
 * The ring keeps the last `trace_occ_window()` recorded assignments to an armed
 * name, addressable by 1-based ordinal. Bounded by WINDOW * armed names, so it
 * cannot reintroduce #827's unbounded growth.
 *
 * Armed ONLY by a `when`-qualified query naming a compile-time identifier.
 * Deliberately NOT armed by `state_at`, by an open tape, or by the `at` forms:
 * all of those are line-keyed and answer fine from the pruned history, and
 * arming them would put a ring on every name in the program — exactly the
 * whole-program over-arming #827 was filed about. */
void trace_arm_occurrences_name(const char *name);

/* Wildcard occurrence arming — ring every name. INTERACTIVE REPL ONLY.
 *
 * The REPL compiles line by line, so `x is 1` is already compiled and run
 * before the later `what is x when 1` can arm anything: without this, every
 * `when` query in a session answers null for assignments made on earlier
 * lines. `repl_interactive` has the same problem for the line history and
 * solves it the same way (trace_arm_history_all).
 *
 * Deliberately not reachable from a script: a compiled program knows its
 * `when` targets at compile time, so it never needs the wildcard, and giving
 * it one would put a ring on every binding — the over-arming #827 fixed. The
 * piped/non-interactive path does not call this either (byte-identical output
 * is its contract). */
void trace_arm_occurrences_all(void);

/* Retained-window size, in assignments per armed name. Defaults to
 * TRACE_OCC_WINDOW_DEFAULT; overridden by EIGS_OCC_WINDOW (clamped). Read once
 * per process on first use. */
int trace_occ_window(void);
#define TRACE_OCC_WINDOW_DEFAULT 256
#define TRACE_OCC_WINDOW_MAX     (1 << 20)

/* Source line currently being executed. Written by OP_LINE, read by
 * trace_assign and by native/AOT error fallback. It lives on EigsThread:
 * #1435's worker must never overwrite the parent's line. The accessor keeps
 * the historical lvalue spelling used by linked native code and gives the JIT
 * a flat address to bake into code. JIT code cannot migrate to another thread:
 * entering multithreaded mode gates both compilation and thunk dispatch. */
int *trace_current_line_addr(void);
#define g_trace_current_line (*trace_current_line_addr())
#define trace_current_line_store(v) \
    __atomic_store_n(&g_trace_current_line, EIGS_NARROW(int, v), __ATOMIC_RELAXED)
#define trace_current_line_load() \
    __atomic_load_n(&g_trace_current_line, __ATOMIC_RELAXED)

/* 1 when the compiler has seen a `where`/`why`/`how ... at <line>`
 * interrogative anywhere in the program. Gates observer-state capture
 * in the assignment history: stamping entropy/dH per assign forces
 * entropy refresh (defeating the lazy-entropy optimization), so
 * programs that never ask historical observer questions pay nothing.
 * Set during compile, before execution; code compiled later (eval,
 * load_file, REPL lines) enables capture from that point on. */
extern int g_trace_obs_hist_storage;
#define g_trace_obs_hist __atomic_load_n(&g_trace_obs_hist_storage, __ATOMIC_RELAXED)
#define trace_flag_store(storage, v) __atomic_store_n(&(storage), (v), __ATOMIC_RELAXED)

/* CLI only, once before state creation. Return a diagnostic on failure.
 * Preflight any replay now, but assign attachment ownership in trace_init. */
const char *trace_cli_prepare_hash(const char *fixed, int allow_replay);

/* Called once from main() during startup. Reads EIGS_TRACE; if set,
 * opens the path for writing and flips g_trace_enabled. Safe to call
 * multiple times — second and later calls no-op. */
void trace_init(void);

/* Called at process exit to flush and close the tape. PROCESS-WIDE: it closes
 * the one tape, drops the embed sink, and shuts down the replay reader. A
 * per-connection or per-task worker must NOT call this — see #739, where every
 * ext_http worker did and the tape died after the first request. */
void trace_shutdown(void);
/* CLI only, after shutdown: a failed recording supersedes the script status. */
int trace_recording_failed(void);

/* #739: release the CURRENT thread's prev-table (`prev of x` / `at` /
 * `state_at` history) without touching the process tape. Idempotent; a no-op
 * with no thread attached. Called by eigs_thread_detach for every thread, and
 * by trace_shutdown for the process owner's own thread (which must run before
 * the global env dies — the slots it drops can reach the env). */
void trace_thread_release(void);

/* ---- Embed tape seam (the freestanding tape path; see eigs_embed.h).
 * trace_set_sink installs a byte sink for tape records and enables
 * recording — the sink receives ONE complete newline-terminated record
 * per call, whatever its length and whatever else was staged in the same
 * emit window (#1142; before that an oversized record arrived in ordered
 * chunks, and a record staged behind a scope transition rode along in the same call). NULL
 * uninstalls and stops recording (unless EIGS_TRACE also opened a
 * file). trace_set_replay_mem installs a whole tape as the replay
 * source (bytes are COPIED in); NULL clears it. Returns 0 on allocation or validation
 * failure. The caller supplies a fallback message for allocation failure. */
void trace_set_sink(void (*cb)(const char *bytes, size_t len, void *ud),
                    void *ud);
int  trace_set_replay_mem(const char *bytes, size_t len, int strict, TraceRefusal *reason);
/* Host-only, between evaluations with all participating producers quiescent.
 * Refuses while any current-session N remains; never discards sibling data. */
int  trace_replay_advance_session(void);

/* #1142 round 5 — the tape's staging-buffer CAPACITY in bytes, read under
 * the tape lock. Read-only, and it exists for one reason: to give the
 * sink-only DROP in sink_flush a witness.
 *
 * A sink-only embedder (the freestanding profile — EigenOS M11's journal —
 * has no filesystem and no FILE tape) rewinds the staging buffer after every
 * hand-off, because the sink already owns those bytes. Delete that one line
 * and the buffer grows with the tape: unbounded memory on exactly the
 * profile that cannot spill. Nothing else in the tree can see it — every
 * record is still whole, every byte still reaches the sink, the tape still
 * replays — so a bound on this number is the only available check
 * (src/embed_concurrent.c's `sink-only-bounded` case; mutant
 * `sink-only-no-drop`). It is NOT an embedding API: it reports an
 * implementation detail and may disappear with it. */
size_t trace_out_capacity(void);

/* Record a source-line event. Emitted by OP_LINE. */
void trace_line(int line);

/* Record a name-keyed assignment. The slot is captured by value
 * (NaN-boxed union, POD), so this is safe to call from any opcode
 * handler immediately before or after the store. Phase 1 records
 * numbers verbatim; non-numerics get a type marker only.
 *
 * trace_assign and trace_assign_at_line are explicit producer requests
 * (including AOT and embedder calls). They need no arming. VM stores
 * require temporal demand, and only compiler-scanned chunks may narrow
 * retention to armed names. The filtered twins assume such a chunk. */
/* All assignment entry points suppress shared history retention while the
 * attached thread is executing a sandbox. Tape A emission remains enabled.
 * trace_record_obs observes the same boundary for existing host snapshots. */
void trace_assign(const char *name, EigsSlot value);
void trace_assign_filtered(const char *name, EigsSlot value);
/* Supply the executing thread's line instead of the AOT/embed trace stamp. */
void trace_assign_vm_at_line(const char *name, EigsSlot value, int line, int scanned);
void trace_assign_at_line(const char *name, EigsSlot value, int line);
void trace_assign_filtered_at_line(const char *name, EigsSlot value, int line);
/* #1063: A record on the tape, NO prev-table entry -- for a slot write whose
 * name the owning chunk does not interrogate (EigsChunk.local_traced). */
void trace_assign_tape_only(const char *name, EigsSlot value);

/* The observer snapshot is a by-value numeric triple plus running
 * best/patience state, or the non-numeric entropy channel. No retained refs.
 * OBSERVE_NAME_POST patches the most recent assignment under g_trace_obs_hist.
 * Full definition: eigenscript.h. */
struct ObsSnapshot;
void trace_record_obs(const char *name, struct ObsSnapshot snapshot);

/* Forward decl; Value is fully defined in eigenscript.h. */
struct Value;

/* Record a nondeterministic builtin return value (random*, time, env_get,
 * etc.). The order of these records on the tape is the replay-determinism
 * substrate: on Phase 3 replay, each nondet call returns the recorded
 * value instead of re-invoking the underlying source. */
/* A taped callback is one input, and so is a source provider's text. Their
 * synchronous nested calls execute live during capture and cannot consume
 * or emit independent inputs. */
extern __thread unsigned trace_host_depth;
/* Host takes accept callback raises. Ordinary builtin takes accept only
 * a heap refusal from a producer that records container construction. */
int trace_replay_host(const char *fn, struct Value **out);
void trace_host_raise(const char *fn);
void trace_nondet_value(const char *fn, struct Value *v);
/* Encode generated samples as they are drawn, before a refused append
 * can discard them. A NULL name closes a nested row. */
typedef struct {
    char *data;
    size_t len, cap;
} TraceSamples;
void trace_samples_open(TraceSamples *buf);
void trace_samples_add(TraceSamples *buf, double sample);
void trace_samples_close(TraceSamples *buf, const char *name);
void trace_nondet_byte_list(const unsigned char *bytes, size_t len);
/* Borrowed for the synchronous write. Recorder metadata never needs a
 * runtime list, string or boxed integer. */
void trace_nondet_string(const char *fn, const char *text);
void trace_nondet_integer(const char *fn, int64_t number);
void trace_nondet_pair(const char *fn, int64_t first, int64_t second);
void trace_nondet_error(const char *fn, const char *kind, const char *message);
/* Module sources are split into bounded string records so even a source whose
 * escaped spelling exceeds the per-record budget remains replayable. */
/* Returns 0 when recording raised (currently, an over-cap source). */
int trace_source_record(const char *kind, const char *source, size_t size,
                        const char *identity, const char *error);
/* 0 = replay disabled, 1 = complete source or recorded source error,
 * -1 = malformed/truncated tape (the replay error has already been raised). */
int trace_source_replay(const char *kind, char **source, long *size,
                        char **identity, char **error);

/* Phase 3.0a — `prev of x` query.
 *
 * Returns 1 and fills *out when the name has had at least two distinct
 * assignments recorded. Returns 0 when the name is unknown or has only
 * ever been assigned once. The map is fed by trace_assign and lives
 * independently of g_trace_enabled — `prev` is a language-level
 * interrogative, not a debug-tape feature.
 *
 * `name` can be any copy of the name, here and in the queries below. The
 * thread's interned one is found by its address, others by their text. */
int trace_query_prev(const char *interned_name, EigsSlot *out);

/* Phase 3.1 — `<kw> is x at <line>` and `prev of x at <line>`.
 *
 * Walks the per-name history (line, value) backward and returns the
 * value last bound to `name` at or before `line`. Returns 1 + fills
 * *out on hit, 0 on miss.
 *
 * TEMPORAL-BACKWARD, not line-keyed: assign at line 12, then at line 5,
 * then query at L=15 — the answer is the line-5 value, because it is the
 * most recent assignment whose line is <= 15. A line-keyed map would
 * wrongly answer with the line-12 value. #827's pruning preserves this
 * exactly (see the HistoryEntry comment in trace.c).
 *
 * `kind` mirrors the interrogative encoding:
 *   0 (what), 6 (prev)  → return historical slot
 *   2 (when)             → return exact int assignment count (SMI or owned box)
 *   1 (who)              → return binding name (string)
 *   3/4/5 (where/why/how)→ observer snapshot captured at that assign
 *                          (requires g_trace_obs_hist; miss returns 0)
 */
int trace_query_at(int kind, const char *interned_name, int line, EigsSlot *out);

/* #868 — `<kw> is x when <N>`: the state at the Nth RECORDED assignment to
 * `name`, ordinals 1-based and ascending in execution order.
 *
 * The ordinal space is the history's own recorded-assignment counter, NOT
 * `env->assign_counts` (what the unqualified `when is x` reports). The two
 * disagree by the number of assignments made inside `unobserved:` blocks —
 * see #908; this form indexes what was actually recorded, because that is the
 * only counter that can address a stored entry.
 *
 * `kind` mirrors trace_query_at, resolved against the occurrence instead of a
 * line: 0 (what) the value; 6 (prev) the value at ordinal N-1; 2 (when) N
 * itself; 1 (who) the binding name; 3/4/5 (where/why/how) the observer snapshot
 * captured at that assignment.
 *
 * Return value distinguishes the two ways to miss, because conflating them is
 * a wrong answer: an ordinal that aged out of the window is a fact the runtime
 * HAD and dropped, and must not read as "never happened".
 *   TRACE_WHEN_HIT     — *out filled (caller owns the ref)
 *   TRACE_WHEN_MISS    — N < 1, or N > total: that assignment has not happened
 *   TRACE_WHEN_EVICTED — 1 <= N <= total but older than the retained window
 * On MISS/EVICTED, *total and *oldest report the recorded count and the oldest
 * still-retained ordinal (oldest is 0 when nothing is retained) so the caller
 * can raise a message that says which it was. */
#define TRACE_WHEN_HIT      1
#define TRACE_WHEN_MISS     0
#define TRACE_WHEN_EVICTED (-1)
int trace_query_when(int kind, const char *interned_name, long long ordinal,
                     EigsSlot *out, long long *total, long long *oldest);

/* Phase 4 — `state_at(line)` whole-program backward query.
 *
 * Walks every name tracked by the prev-table and returns the value each
 * one held at or before `line`. Names that hadn't been assigned by then
 * are omitted. Result is a fresh VAL_DICT owned by the caller; returns
 * NULL only on allocation failure.
 *
 * Cost is O(N · log D) where N = distinct names and D = the number of
 * distinct source lines that assign a given name: #827 prunes each name's
 * history down to the entries a backward query can actually reach, leaving
 * a line-sorted array that binary-searches. D is a property of the program
 * TEXT, so neither the cost nor the memory grows with how long the program
 * runs — a loop that reassigns one name a billion times keeps one entry. */
struct Value *trace_state_at(int line);

/* #736: 1 for a runtime-internal binding name (the `__name__` form the
 * observed-loop machinery injects) — filtered out of user-visible dumps. */
int trace_name_is_internal(const char *name);

/* Phase 3 — replay.
 *
 * When EIGS_REPLAY=<path> is set at startup, the named tape is opened
 * read-only and g_replay_enabled flips on. Hook sites in nondet builtins
 * call trace_replay_take(fn, &out): if the next N record on the tape can
 * be parsed into a Value, *out is set (caller owns the ref) and the
 * function returns 1 — the builtin then short-circuits to that recorded
 * value instead of invoking its underlying nondet source.
 *
 * Name mismatches are logged to stderr but the recorded value is used
 * anyway (Phase 3.0 lenient policy — strict ordering is the contract,
 * names are for human-readable debug). Set EIGS_REPLAY_STRICT=1 to make
 * a mismatch fatal instead: the process reports the divergence and exits
 * with status 3. Missing correspondence, exhaustion and later V boundaries
 * also exit 3 in strict file replay. Otherwise they raise without consulting
 * a live source. Strict file shutdown also refuses unconsumed stream
 * declarations, outcomes and continuations. Only explicit non-replayable value markers return 0. */
extern int g_replay_enabled_storage;
#define g_replay_enabled __atomic_load_n(&g_replay_enabled_storage, __ATOMIC_ACQUIRE)
#define replay_enabled_store(v) __atomic_store_n(&g_replay_enabled_storage, (v), __ATOMIC_RELEASE)
int trace_replay_take(const char *fn, struct Value **out);
/* Append one recorded list to a borrowed prefix. The caller owns *out
 * even when it aliases prefix. A short chunk terminates the logical list. */
int trace_replay_list_chunk(const char *fn, struct Value **out, int chunk, struct Value *prefix, int *taken);
/* Legacy diagnostic query: whether the caller has the replay opener's exact
 * attachment lifetime. Other callers may take using host/causal bindings. */
int trace_replay_off_owner_thread(void);
/* Compatibility hook for hand-rolled TAKE sites. Binding validation now belongs
 * to trace_replay_take itself; this hook does not impose a pthread restriction. */
int trace_replay_refuse_off_owner(const char *fn);

/* Centralized nondet-return macro for builtins.
 *
 * Expansion order:
 *   1. If replay is active and the next N record produces a value,
 *      return it (skip the real source entirely).
 *   2. Otherwise evaluate the source expression once.
 *   3. If tracing is enabled, record the produced value on the tape.
 *   4. Return.
 *
 * Hot-path cost when both disabled: two predicted-not-taken loads + branches.
 * Each call site must have `Value` defined (i.e. include eigenscript.h
 * before trace.h). */
/* #1637: declare the return kinds (a ValType bit set, 1u << VAL_X) of a
 * host-recorded nondet name; replay refuses a record of another kind, and a
 * name declared nowhere. 0 = refused (empty name, no kinds, a core name). */
/* True when a runtime builtin has a return-kind row in k_tape_kinds. */
int trace_core_kind_declared(const char *name);
int trace_declare_kind(const char *name, unsigned kinds);

#define TRACE_NONDET_RET(name, expr) do {                            \
    Value *_tr_v;                                                    \
    if (__builtin_expect(g_replay_enabled, 0)) {                     \
        /* Legacy hook stays compatible; TAKE resolves the caller's \
         * key/causal stream and fails on missing correspondence. */ \
        if (trace_replay_refuse_off_owner((name)))                   \
            return make_null();                                      \
        if (trace_replay_take((name), &_tr_v))                       \
            return _tr_v;                                            \
    }                                                                \
    _tr_v = (expr);                                                  \
    if (__builtin_expect(g_trace_enabled, 0))                        \
        trace_nondet_value((name), _tr_v);                           \
    return _tr_v;                                                    \
} while (0)

/* Early-take / record-only pair, for builtins whose live path does real
 * work (file reads, network requests, bulk value construction) before
 * the return value exists. TRACE_NONDET_RET alone is wrong there: under
 * replay the live work still runs — wasted I/O, real side effects, and
 * an abandoned (leaked) live value.
 *
 * Usage: TRACE_NONDET_TAKE(name) as the function's first statement,
 * then TRACE_NONDET_RECORD(name, expr) at every return. TAKE consumes
 * this call's N record and short-circuits; RECORD never takes, so the
 * record cannot be consumed twice. Exactly one record per call either
 * way, preserving the strict-ordering contract. */
#define TRACE_NONDET_TAKE(name) do {                                 \
    Value *_tr_take;                                                 \
    if (__builtin_expect(g_replay_enabled, 0)) {                     \
        if (trace_replay_refuse_off_owner((name)))                   \
            return make_null();                                      \
        if (trace_replay_take((name), &_tr_take))                    \
            return _tr_take;                                         \
    }                                                                \
} while (0)

#define TRACE_NONDET_RECORD(name, expr) do {                         \
    Value *_tr_v = (expr);                                           \
    if (__builtin_expect(g_trace_enabled, 0))                        \
        trace_nondet_value((name), _tr_v);                           \
    return _tr_v;                                                    \
} while (0)

#endif /* EIGENSCRIPT_TRACE_H */
