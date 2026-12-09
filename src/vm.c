/* ================================================================
 * EigenScript Bytecode VM — execution loop
 * ================================================================
 * Stack-based VM with computed-goto dispatch. Every supported compiler
 * defines __GNUC__, so there is no switch-dispatch fallback (#2642).
 */

#include "eigenscript.h"
#include "fsutil.h"
#include "vm.h"
#include "builtins_internal.h"
#include "task.h"
#include "jit.h"
#include "trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* #830: route an assignment to the history through the entry point the
 * running chunk's provenance warrants. A compiler-produced chunk was scanned
 * for temporal queries and its names armed, so #827's armed-name filter is a
 * sound per-assign CPU saving there; a chunk assembled from a descriptor
 * (vm_run_bytecode / sandbox_run) was never scanned, so filtering it drops
 * assignments the chunk's own `prev of` / `at` reads then miss. Both callers
 * are already behind the `g_trace_hist` branch, so this costs the hot path
 * nothing. */
static inline void vm_trace_assign(const EigsChunk *chunk, const char *name,
                                   EigsSlot value) {
    /* g_vm.current_line is per-thread. The process-wide trace stamp is not
     * updated while workers are live (#297), so consulting it here filed
     * main-thread stores under the stale pre-spawn line (#1439). */
    if (chunk->compiler_scanned)
        trace_assign_filtered_at_line(name, value, g_vm.current_line);
    else
        trace_assign_at_line(name, value, g_vm.current_line);
}

/* #262 slot-keyed observer shadow. Off unless EIGS_OBS_SHADOW is set;
 * -1 = not yet probed. When on, every observe site records the binding's
 * trajectory on its env slot (keyed by env+index, independent of the Value
 * object) and the bare predicates read that slot. The per-Value path stays
 * authoritative; a no-op when the flag is unset. The last-observed-slot
 * tracker (g_last_obs_slot_env/idx) lives on EigsThread (eigenscript.h). */
Value* builtin_report(Value *arg);
Value* builtin_observe(Value *arg);

/* Charge bytecode work at the interpreter's one dispatch choke point.  The
 * subtraction form is overflow-safe, and the eigs_current guard preserves
 * formatter/linter and other pre-state entry points.  Exhaustion is a sticky
 * sandbox refusal; callers must halt rather than route it through a catch. */
int vm_sandbox_work_charge(uint64_t amount) {
    if (!eigs_current || !g_sandbox_active || g_sandbox_work_max == 0)
        return 1;
    if (g_sandbox_work_used > g_sandbox_work_max ||
        amount > g_sandbox_work_max - g_sandbox_work_used) {
        g_sandbox_work_used = g_sandbox_work_max;
        rt_error(EK_SANDBOX, vm_current_line(),
                 "execution work budget exhausted (max_work=%llu)",
                 (unsigned long long)g_sandbox_work_max);
        return 0;
    }
    g_sandbox_work_used += amount;
    return 1;
}

/* Arithmetic is defined on IEEE float payloads, unlike finite-required
 * host arguments. Callers prove both values are numeric before promoting. */
static inline double vm_number_f64(const Value *v, const char *who) {
    EigsNum n = { .is_int = 0, .value = { .f64 = 0.0 } };
    if (!eigs_number_read(v, &n, who)) return 0.0;
    return n.is_int ? (double)n.value.i64 : n.value.f64;
}

/* #1758 N4: floor modulo. Avoid a - floor(a/b)*b: a/b can overflow or
 * round across an integer boundary. As in Lua's luai_nummod, correct fmod's
 * truncating remainder to have the divisor's sign. The executor uses only
 * this floor result, never the truncating remainder. */
static double vm_floor_mod(double a, double b) {
    double rem = fmod(a, b);
    if (rem != 0.0 && ((rem < 0.0) != (b < 0.0))) rem += b;
    return rem;
}

/* Magnitudes compare through negative absolute values: INT64_MIN fits,
 * and the standard mixed comparator preserves adjacent int64 magnitudes. */
static int obs_stall_magnitude_cmp(ObserverNumber a, ObserverNumber b) {
    if (a.is_int) { if (a.integer > 0) a.integer = -a.integer; }
    else a.value = -fabs(a.value);
    if (b.is_int) { if (b.integer > 0) b.integer = -b.integer; }
    else b.value = -fabs(b.value);
    if (a.is_int && b.is_int)
        return (a.integer < b.integer) - (a.integer > b.integer);
    if (a.is_int) return -eigs_cmp_int_float(a.integer, b.value);
    if (b.is_int) return eigs_cmp_int_float(b.integer, a.value);
    return (a.value < b.value) - (a.value > b.value);
}

/* R31-4: a finite-window fact, not a prediction of an eventual limit.
 * The recent half's magnitude envelope has not contracted iff its maximum
 * is at least the older half's maximum. Read the newest W+1 inputs, or the
 * available prefix. Non-finite windows cannot establish this finite fact. */
static int obs_stall_amplitude_noncontracting(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s) + 1;
    if (n > full) n = full;
    if (n < 2 || !s->v_values) return 0;
    size_t half = n / 2;
    ObserverNumber recent = { .is_int = 1, .integer = 0 };
    ObserverNumber older = recent;
    for (size_t i = 0; i < n; i++) {
        int idx = (int)s->values_head - 1 - (int)i;
        while (idx < 0) idx += s->values_cap;
        ObserverNumber v = s->v_values[idx];
        if (!v.is_int && !isfinite(v.value)) return 0;
        ObserverNumber *peak = i < half ? &recent : &older;
        if (obs_stall_magnitude_cmp(v, *peak) > 0) *peak = v;
    }
    return obs_stall_magnitude_cmp(recent, older) >= 0;
}

/* R31-7: certification needs a finite input window. Read the same newest
 * W+1 inputs (or available prefix) as the amplitude clause, never a delta:
 * subtraction between finite inputs can overflow. */
static int obs_stall_window_nonfinite(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s) + 1;
    if (n > full) n = full;
    if (!s->v_values) return 0;
    for (size_t i = 0; i < n; i++) {
        int idx = (int)s->values_head - 1 - (int)i;
        while (idx < 0) idx += s->values_cap;
        ObserverNumber v = s->v_values[idx];
        if (!v.is_int && !isfinite(v.value)) return 1;
    }
    return 0;
}

/* R31-4/R31-5/R31-7: one stall reader for interpreter, JIT and exported AOT core.
 * Non-numeric subjects retain the entropy-step rule. */
static inline int obs_stall_quiet(void) {
    const ObserverSlot *s = env_obs_slot(g_last_obs_slot_env, g_last_obs_slot_idx);
    if (!s || !s->used) return 0;
    if (!s->v_last || !s->v_used) return observer_slot_quiet(s);
    if (obs_stall_window_nonfinite(s)) return 1;
    if (observer_slot_quiet(s)) return 1;
    if (observer_slot_diverging(s)) return 1;
    if (observer_slot_oscillating(s))
        return obs_stall_amplitude_noncontracting(s);
    return 0;
}
void vm_obs_slot_dropped(Env *e) {
    if (g_last_obs_slot_env == e) { g_last_obs_slot_env = NULL; g_last_obs_slot_idx = -1; }
}

/* ---- #660: SIGUSR1 live observer dump ----
 * An outside process asks a long-running program whether it is progressing:
 * `kill -USR1 <pid>` prints one row per live binding to stderr:
 *     name | value | when=<assign count> | delta=<last step> | trajectory
 * Non-numeric bindings retain entropy=<H> and dH=<dH>.
 * The signal handler (installed by the CLI in main.c, SA_RESTART) ONLY sets
 * g_eigs_sigusr1_pending — no allocation, no I/O. The dump runs at the next
 * loop safepoint (the OP_LOOP_STALL_CHECK / OP_LOOP_CAP_CHECK per-iteration
 * check and the shared eigs_loop_*_step cores the JIT/AOT call), in normal
 * thread context, on whichever thread sees the flag first. Cost when idle is
 * one flag test per loop iteration, mirroring eigs_loop_cap_step's profile. */
volatile sig_atomic_t g_eigs_sigusr1_pending = 0;

void eigs_sigusr1_handler(int sig) {
    (void)sig;
    g_eigs_sigusr1_pending = 1;
}

/* Render supplied indices with the language's number-to-text contract. */
static void raise_index_range(int line, const char *kind, EigsNum index,
                              const char *length_kind, int length) {
    char text[32];
    if (index.is_int) eigs_int_text(text, sizeof(text), index.value.i64);
    else eigs_num_text(text, sizeof(text), index.value.f64);
    rt_error(EK_INDEX, line, "%s %s out of range (%s %d)",
             kind, text, length_kind, length);
}

static void raise_dispatch_range(int line, EigsNum index) {
    char text[32];
    if (index.is_int) eigs_int_text(text, sizeof(text), index.value.i64);
    else eigs_num_text(text, sizeof(text), index.value.f64);
    rt_error(EK_INDEX, line, "dispatch key %s out of range", text);
}

static void raise_slice_range(int line, EigsNum start, EigsNum end, int length) {
    char start_text[32], end_text[32];
    if (start.is_int) eigs_int_text(start_text, sizeof(start_text), start.value.i64);
    else eigs_num_text(start_text, sizeof(start_text), start.value.f64);
    if (end.is_int) eigs_int_text(end_text, sizeof(end_text), end.value.i64);
    else eigs_num_text(end_text, sizeof(end_text), end.value.f64);
    rt_error(EK_INDEX, line, "slice %s:%s out of range (length %d)",
             start_text, end_text, length);
}

/* #875: the shared number->text rule (eigs_num_text) — this was a fourth
 * hand-copy of it. Allocation-free, as this path requires. */
static void obs_dump_num(double n, char *buf, size_t nbuf) {
    eigs_num_text(buf, nbuf, n);
}

/* Compact, bounded rendering of a slot's value: numbers inline, strings
 * truncated to 100 chars with control characters blanked (one row per
 * binding must stay one line), containers as <type:count> summaries — no
 * deep walks (a 65k-element list must not dump a megabyte, and walking a
 * shared container's items while another thread mutates them is the #607
 * out-of-scope slot-value race class; a summary reads only the header
 * words). No allocation. */
static void obs_dump_value(EigsSlot s, char *buf, size_t nbuf) {
    if (slot_is_f64(s)) { obs_dump_num(SLOT_F64_RAW(s), buf, nbuf); return; }
    if (slot_is_smi(s)) { snprintf(buf, nbuf, "%lld", (long long)slot_smi_val(s)); return; }   /* #1758: exact digits */
    if (slot_is_null(s)) { snprintf(buf, nbuf, "null"); return; }
    if (slot_is_bool(s)) { snprintf(buf, nbuf, "%s", slot_as_bool(s) ? "true" : "false"); return; }
    if (slot_is_ptr(s)) {
        Value *v = slot_as_ptr(s);
        switch (v->type) {
            case VAL_FLOAT: obs_dump_num(VAL_F64_RAW(v), buf, nbuf); break;
            case VAL_INT: eigs_int_text(buf, nbuf, VAL_I64_RAW(v)); break;   /* #1758 R1.2a */
            case VAL_STR: {
                size_t o = 0, i;
                buf[o++] = '"';
                for (i = 0; i < 100 && v->data.str[i] && o + 2 < nbuf; i++) {
                    unsigned char c = (unsigned char)v->data.str[i];
                    buf[o++] = (c >= 32 && c < 127) ? (char)c : ' ';
                }
                if (v->data.str[i] && o + 5 <= nbuf) { memcpy(buf + o, "...", 3); o += 3; }
                if (o + 2 > nbuf) o = nbuf - 2;
                buf[o++] = '"'; buf[o] = 0;
                break;
            }
            case VAL_LIST:   snprintf(buf, nbuf, "<list:%d>", v->data.list.count); break;
            case VAL_DICT:   snprintf(buf, nbuf, "<dict:%d>", v->data.dict.count); break;
            case VAL_FN:     snprintf(buf, nbuf, "<fn %s>", v->data.fn.name); break;
            case VAL_BUILTIN: {
                const char *nn = eigs_native_fn_name(v->data.builtin);   /* #1060 */
                if (nn) snprintf(buf, nbuf, "<fn %s>", nn); else snprintf(buf, nbuf, "<builtin>");
                break;
            }
            case VAL_BUFFER: snprintf(buf, nbuf, "<buffer:%d>", v->data.buffer.count); break;
            case VAL_TEXT_BUILDER:
                snprintf(buf, nbuf, "<text-builder:%zu>", v->data.text_builder.len); break;
            /* No `default:` — -Werror=switch (Makefile CFLAGS) forces a new
             * ValType to choose its observer-dump rendering here. */
            case VAL_NULL:   snprintf(buf, nbuf, "null"); break;
            case VAL_BOOL:   snprintf(buf, nbuf, "%s", v->data.boolean ? "true" : "false"); break;
        }
        return;
    }
    snprintf(buf, nbuf, "?");   /* sentinel / reserved tag — not a binding value */
}

/* One scope's rows. `shared` holds the existing #607 module-env lock for the
 * walk (a no-op single-threaded): only the module env is structurally
 * mutated cross-thread, and only by the main thread; frame/loop envs are
 * thread-local and need no lock. Skips runtime-internal `__*` bindings and
 * builtins (stdlib noise — every registered builtin lives in the module env).
 * `name_chunk` resolves call-env slots reserved by env_reserve_slots, which
 * are addressed purely by slot index and carry NULL names in the env — their
 * names live in the frame chunk's local_names (OP_SET_LOCAL's own name
 * source, e.g. the trace hook). Every row carries its assign count: when=1
 * (a fresh per-call binding) must read differently from a settled long-lived
 * one, and a bare trajectory word with no sample count behind it is the
 * silent-tolerance failure this feature exists to avoid. An observed slot's
 * word comes from the same observer_slot_report `report of` uses; a slot
 * with no observation yet says "unobserved" rather than borrowing a
 * window-less verdict. */
static void obs_dump_scope(const char *scope, Env *e, int shared,
                           const EigsChunk *name_chunk) {
    if (shared) env_dump_lock(e);
    fprintf(stderr, "# scope=%s\n", scope);
    char vbuf[160];
    for (int i = 0; i < e->count; i++) {
        const char *name = e->names[i];
        if (!name && name_chunk && name_chunk->local_names &&
            i < name_chunk->local_count)
            name = name_chunk->local_names[i];
        if (!name || eigs_name_is_reserved(name)) continue;  /* #1322 */
        if (name[0] == '_' && name[1] == '_') continue;
        EigsSlot s = e->values[i];
        if (slot_is_ptr(s)) {
            Value *v = slot_as_ptr(s);
            if (v && v->type == VAL_BUILTIN) continue;
        }
        obs_dump_value(s, vbuf, sizeof(vbuf));
        /* `when` merges the two assignment counters, because neither alone
         * is complete. env->assign_counts is bumped only by the env write
         * paths (env_set*, param binding) — the compiler keeps it consistent
         * for `when is x` by forcing interrogated names onto those paths
         * (compiler.c "interrogated"), but a plain fn-local's SET_LOCAL fast
         * path never touches it (reads 0 after thousands of assignments).
         * The observer slot's obs_age IS bumped once per compiled assignment
         * (OBSERVE_ASSIGN_LOCAL / OBSERVE_NAME_POST), and recycled call envs
         * reset both counters (vm_park_call_env), preserving per-call
         * semantics: max() of the two is the true assignment count. */
        const ObserverSlot *os = env_obs_slot(e, i);
        long when = e->assign_counts ? e->assign_counts[i] : -1;
        if (os && os->used && os->obs_age > when) when = os->obs_age;
        char whenbuf[16];
        if (when >= 0) snprintf(whenbuf, sizeof(whenbuf), "%ld", when);
        else           snprintf(whenbuf, sizeof(whenbuf), "?");
        if (os && os->used) {
            /* #711: show query-time entropy (we already hold the env lock,
             * so refresh inline — observer_entropy_now would self-deadlock).
             * The band classifies the same refreshed view. */
            ObserverSlot qs = *os;
            if (observer_slot_is_numeric(s)) {
                /* O1: numeric bindings have only the value channel. */
            } else if (slot_is_bool(s)) {
                qs.ent_entropy = compute_entropy(make_bool(slot_as_bool(s)));   /* #1637 */
            } else if (slot_is_ptr(s)) {
                Value *sv0 = slot_as_ptr(s);
                if (sv0 && sv0->type != VAL_NULL)
                    qs.ent_entropy = compute_entropy(sv0);
            }
            const char *band = observer_slot_report(&qs);
            if (slot_is_ptr(s)) {
                Value *sv = slot_as_ptr(s);
                if (sv && sv->type == VAL_FN) band = "opaque";   /* #708 */
            }
            if (qs.v_used && qs.v_last) {
                ObsSnapshot snapshot = observer_slot_snapshot(&qs);
                char stepbuf[64];
                if (!snapshot.has_step) snprintf(stepbuf, sizeof(stepbuf), "null");
                else if (snapshot.why.is_int)
                    eigs_int_text(stepbuf, sizeof(stepbuf), snapshot.why.integer);
                else eigs_num_text(stepbuf, sizeof(stepbuf), snapshot.why.value);
                fprintf(stderr, "%s | %s | when=%s | delta=%s | %s\n",
                        name, vbuf, whenbuf, stepbuf, band);
            } else {
                fprintf(stderr, "%s | %s | when=%s | entropy=%.6g | dH=%.6g | %s\n",
                        name, vbuf, whenbuf, qs.ent_entropy, os->ent_dH, band);
            }
        } else {
            fprintf(stderr, "%s | %s | when=%s | entropy=- | dH=- | unobserved\n",
                    name, vbuf, whenbuf);
        }
    }
    if (shared) env_dump_unlock(e);
}

/* Dump module-scope bindings plus the current live call frame's bindings.
 * The module env is the root of the current env chain (post-#373 a worker
 * fn's env still chains back to it); the live frame is the dumping thread's
 * innermost VM frame (fn_env), plus its current loop-child env when that
 * differs. Under MT the module walk holds the existing #607 lock — no new
 * locking scheme; frame/loop envs are this thread's own. */
static void eigs_observer_dump(Env *leaf) {
    if (!leaf) return;
    Env *root = leaf;
    while (root->parent) root = root->parent;
    fprintf(stderr, "# eigenscript observer dump (SIGUSR1) — module scope + dumping thread's live frame\n");
    /* #915: the observer gate can be closed for this program, in which case no
     * assignment ever updated a slot and every binding below would print as
     * "equilibrium" with an empty trajectory. That reads as "everything is
     * settled" when the truth is "nothing was ever measured" — the exact silent
     * lie this gate must not introduce. Say so instead. */
    if (!g_obs_needed && !g_trace_obs_hist) {
        fprintf(stderr,
                "# NOTE: observer gate CLOSED (#915) — nothing in this program can\n"
                "#       interrogate the observer, so no trajectories were recorded\n"
                "#       before this signal. The bands below are absence of data,\n"
                "#       NOT equilibrium.\n"
                "#       Observation is now ON: send SIGUSR1 again for a populated\n"
                "#       dump. (EIGS_OBS_FORCE=1 arms it from process start.)\n");
        /* Arm from here. A SIGUSR1 dump exists to inspect a process that is
         * ALREADY RUNNING — the one situation where re-running under
         * EIGS_OBS_FORCE=1 is not available. Leaving the gate closed would trade
         * a shipped debugging capability (#660) for throughput on exactly the
         * programs most worth debugging. Flipping here is safe: the dump runs at
         * a loop safepoint, not in the signal handler, and g_obs_needed is
         * monotonic so this cannot flicker. */
        eigs_obs_enable_runtime();
    }
    obs_dump_scope("module", root, 1, NULL);
    Env *fn_env = NULL;
    const EigsChunk *fn_chunk = NULL;
    if (eigs_current && eigs_current->vm && g_vm.frame_count > 0) {
        fn_env = g_vm.frames[g_vm.frame_count - 1].fn_env;
        fn_chunk = g_vm.frames[g_vm.frame_count - 1].chunk;
    }
    if (fn_env && fn_env != root)
        obs_dump_scope("frame", fn_env, 0, fn_chunk);
    /* The leaf differs from fn_env when the safepoint caught a loop-child
     * env (LOOP_ENV_FRESH); its bindings are hash-named, no chunk needed. */
    if (leaf != root && leaf != fn_env)
        obs_dump_scope("loop", leaf, 0, NULL);
    fprintf(stderr, "# end dump\n");
    fflush(stderr);
}

/* Safepoint, tested once per loop iteration alongside the loop-cap check.
 * The first thread to see the flag set performs the dump (atomic
 * test-and-clear, so MT dumps exactly once per signal). */
static inline void eigs_observe_safepoint(Env *e) {
    if (__builtin_expect(g_eigs_sigusr1_pending != 0, 0) &&
        __sync_bool_compare_and_swap(&g_eigs_sigusr1_pending, 1, 0))
        eigs_observer_dump(e);
}

/* Classify an observer slot's trajectory by predicate kind (0..5), matching the
 * bare OP_PREDICATE dispatch. Shared by the named OP_PREDICATE_SLOT/NAME ops,
 * which read a SPECIFIC binding's slot instead of the global last-observed one. */
/* #871: a predicate asked inside an `unobserved:` block cannot be answered.
 *
 * The block suppresses observer updates, and its depth is DYNAMIC — it covers
 * every function called from inside it. So a caller adding a performance
 * annotation silently changed a callee's answer (a settle loop returned -1
 * instead of 22), and a bare `loop while not converged` inside one never
 * terminated: the predicate could not become true, and the stall backstop that
 * would have ended the loop is gated on the same depth.
 *
 * Returning `false` forever is the worst available answer — the predicate is
 * being asked a question the runtime structurally cannot answer, so it says
 * so. This is checked in the opcode handlers rather than inside
 * vm_slot_predicate because a binding assigned inside the block has no `used`
 * slot at all, so the classifier is never reached on exactly the path that
 * hangs. Returns 1 when it raised.
 *
 * NOT fixed by ungating the stall backstop instead: that check treats a frozen
 * trajectory as "quiet", so ungating it would exit every legitimate
 * `unobserved:` loop after 100 iterations — including the accumulator loop
 * README.md:189 measures at 2.7x. With the predicate raising, the hang is
 * unreachable and the backstop's gate is no longer load-bearing here. */
static int vm_pred_unobserved(uint16_t kind, int line) {
    if (g_unobserved_depth == 0) return 0;
    rt_error(EK_VALUE, line,
             "%s: the observer is off inside an 'unobserved:' block, so this "
             "predicate has no trajectory to classify — the block's depth is "
             "dynamic, so it also covers functions called from inside it",
             eigs_predicate_name(kind));
    return 1;
}

static int vm_slot_predicate(const ObserverSlot *s, uint16_t kind) {
    switch (kind) {
    case 0: return observer_slot_converged(s);
    case 1: return observer_slot_stable(s);
    case 2: return observer_slot_improving(s);
    case 3: return observer_slot_oscillating(s);
    case 4: return observer_slot_diverging(s);
    case 5: return observer_slot_equilibrium(s);
    }
    return 0;
}

/* #711: a query-time view of a slot — shallow copy with the entropy field
 * swapped for the CURRENT value's entropy, so every classification surface
 * (report, the predicates, observe's band) answers about the value that is
 * there NOW, mutations included. The stored field is never written back: a
 * query must not perturb the recorded trajectory, so dH and its windows
 * keep their assignment-sequence meaning. Falls back to the stored
 * snapshot when the slot holds nothing measurable. */
/* Shallow query-time view. Callers that synchronize a shared binding keep its
 * hold across every use of q because the ring pointers remain borrowed. */
/* The caller holds e's binding/observer lock.  Sampling the binding in this
 * same hold is important: sampling first and then locking the ObserverSlot
 * can combine the value from one record with the windows from another. */
static ObserverSlot vm_slot_query_view_locked(Env *e, int idx,
                                               const ObserverSlot *s) {
    ObserverSlot q = *s;
    if (idx >= 0 && idx < e->count) {
        EigsSlot value = e->values[idx];
        if (slot_is_bool(value)) {
            q.ent_entropy = compute_entropy(make_bool(slot_as_bool(value)));
        } else if (slot_is_ptr(value)) {
            Value *v = slot_as_ptr(value);
            if (v && v->type != VAL_NULL && !val_is_number(v))
                q.ent_entropy = compute_entropy_locked(v);
        }
    }
    return q;
}

/* A module namespace's dict is a projection of its authoritative Env.  Its
 * entropy must therefore be refreshed before the binding/observer hold: the
 * refresh takes the same non-recursive module-env mutex as env_dump_lock().
 *
 * Keep a reference while the hold is dropped, then verify after reacquiring
 * it that the binding still names the projection we refreshed.  A concurrent
 * rebind retries instead of combining a freshly sampled observer slot with a
 * stale namespace mirror.  Returns with e's dump lock held. */
static void vm_slot_query_lock(Env *e, int idx) {
    /* Match env_mt_shared: the ordinary hold is a predicted-false no-op when
     * there is no shared recorder.  Non-namespace values need only that hold;
     * reserve the unlock/sync/relock protocol for module projections. */
    env_dump_lock(e);

    for (;;) {
        Value *ns = NULL;
        if (idx >= 0 && idx < e->count && slot_is_ptr(e->values[idx])) {
            Value *v = slot_as_ptr(e->values[idx]);
            if (v && v->type == VAL_DICT && v->module_ns) {
                ns = v;
                val_incref(ns);
            }
        }
        if (!ns) return;

        env_dump_unlock(e);
        eigs_module_ns_sync(ns);
        env_dump_lock(e);
        int same = idx >= 0 && idx < e->count &&
                   slot_is_ptr(e->values[idx]) &&
                   slot_as_ptr(e->values[idx]) == ns;
        val_decref(ns); /* the binding keeps ns alive while this hold remains */
        if (same) return;
        /* The next iteration samples the replacement binding, so retain the
         * hold reacquired after the namespace sync. */
    }
}

static int vm_slot_value_opaque_locked(Env *e, int idx) {
    if (!e || idx < 0 || idx >= e->count) return 0;
    EigsSlot s = e->values[idx];
    if (!slot_is_ptr(s)) return 0;
    Value *v = slot_as_ptr(s);
    return v && (v->type == VAL_FN || v->type == VAL_BUILTIN);
}

static int vm_slot_used(Env *e, int idx) {
    if (!e || idx < 0) return 0;
    env_dump_lock(e);
    const ObserverSlot *s = env_obs_slot(e, idx);
    int used = s && s->used;
    env_dump_unlock(e);
    return used;
}

/* #708: 1 when the binding's CURRENT value is a function or builtin. A
 * function has no content the observer can sample — its entropy is a
 * constant — so every classification surface (report, report_value, the
 * predicates, observe's band) answers "opaque" / false instead of a
 * confident "equilibrium" that never moves. The entropy constant itself
 * is deliberately unchanged: container averages, tapes, and every
 * numeric trajectory measure byte-identically; only the classification
 * of a binding you ask about DIRECTLY becomes the visible gap. */
static int vm_slot_value_opaque(Env *e, int idx) {
    if (!e || idx < 0) return 0;
    /* The slot read must hold the #607 module-env lock under MT: a worker's
     * env_set_local_pre_interned_slot writes the same word under it, and an
     * unlocked read here is the data race CI TSan caught (test_obs_mt_race).
     * No-op single-threaded (env_mt_shared gate), like the SIGUSR1 dump. */
    env_dump_lock(e);
    int r = vm_slot_value_opaque_locked(e, idx);
    env_dump_unlock(e);
    return r;
}

/* Classify a binding's observer slot exactly as the PREDICATE opcodes do:
 * the #708 opaque band, the #711 query view, and the kind dispatch, in one
 * place. EXPORTED (eigenscript.h) because the AOT compiler's runtime needs
 * the same answer and had been carrying a partial COPY of this logic —
 * ouroboros#119/#122, where a bare predicate inside `unobserved:` returned a
 * confident `1` from generated code while the VM raised. "The VM is the
 * byte-exact oracle" only means something if the compiler CALLS the oracle
 * instead of reimplementing a subset of it.
 *
 * `require_used` is the one place the three opcodes genuinely differ: the
 * bare op does not test `used`, the named ops do. That is preserved here
 * rather than normalised — this commit is a refactor, and changing which
 * slots answer is a separate decision with its own evidence. env_obs_slot
 * bounds-checks but does NOT test `used` (its contract covers range only),
 * so the distinction is load-bearing on an in-range never-assigned slot.
 *
 * The #871 unobserved-depth raise stays in the opcode handlers: it needs the
 * source line, and a binding assigned inside the block has no `used` slot at
 * all, so a classifier-level check is never reached on the path that hangs. */
int observer_predicate_at(Env *e, int idx, int kind, int require_used) {
    if (!e || idx < 0 || vm_slot_value_opaque(e, idx)) return 0;
    /* The classification may inspect eq_last's detached snapshot (S10-D1),
     * whose ownership and window arrays must remain protected against a
     * concurrent shared-binding update.  The current binding's entropy is
     * sampled by vm_slot_query_view_locked in this same hold. */
    vm_slot_query_lock(e, idx);
    const ObserverSlot *s = env_obs_slot(e, idx);
    int result = 0;
    if (s && (!require_used || s->used)) {
        ObserverSlot q = vm_slot_query_view_locked(e, idx, s);
        result = vm_slot_predicate(&q, (uint16_t)kind);
    }
    env_dump_unlock(e);
    return result;
}

/* Phase 5: VM execution state (g_vm), loop-stall accounting
 * (g_loop_stall_count, g_loop_iterations, g_loop_exit_reason),
 * control-flow / error-state globals (g_return_val, g_returning,
 * g_breaking, g_continuing, g_error_msg, g_error_value, g_has_error,
 * g_try_depth), and observer state (g_unobserved_depth, g_last_observer,
 * g_builtin_call_env, g_obs_dh_zero/small) are EigsThread/EigsState
 * fields; the g_* identifiers are macros in eigenscript.h. No extern
 * decls needed here. */

/* #744: this file no longer re-declares ANY cross-TU symbol. The value/env/
 * dict constructors and accessors it calls are declared in eigenscript.h; the
 * copies that used to sit here were free to drift from it. Definitions are
 * now checked against the declarations their callers see. The refcount
 * helpers are static inline in the header.
 * Do not add a new extern here; give the symbol a header. */

/* Inline fast-path for binding a single param into a fresh call env.
 * Caller guarantees `env->count == slot_idx` and `env->capacity > slot_idx`
 * (true for fresh envs from env_new — capacity is ENV_INIT_CAP = 16).
 * Skips capacity check, env_hash_find, env_hash_rebuild. */
static inline void vm_bind_fresh_param(Env *env, int slot_idx,
                                       const char *interned, EnvInternTable *owner,
                                       uint32_t h, EigsSlot s) {
    env_retain_intern_table(env, owner);
    env->names[slot_idx] = (char *)interned;
    slot_incref(s);
    env->values[slot_idx] = s;
    if (env->assign_counts) env->assign_counts[slot_idx] = 1;
    env->count = slot_idx + 1;
    env->binding_version++;
    env_hash_insert(&env->hash, h, slot_idx);
}

/* ---- Stage 5i: per-chunk call-env recycling ----
 *
 * Post-5h profile: with everything else native or cached, the top
 * remaining DMG cost was the per-call env round-trip — env_new, one
 * env_hash_insert per param, binding_version++, env_reserve_slots, and
 * env_decref, once per handler call. A function chunk's env layout is
 * fixed (same param names → same slots → same hashes), so a dead call
 * env can be parked on the chunk and the next call rebinds the param
 * slots in place: no allocation, no hash work, no version bump — which
 * also keeps every EnvIC aimed at the env valid across calls.
 *
 * Park requirements (vm_park_call_env):
 *   - a call env exists: an exactly-fed `leaf_accessor` call is executed
 *     frameless by vm_leaf_accessor_exec, before the generic call path, so it
 *     allocates no Env and consequently has nothing to park;
 *   - single-threaded (chunks are shared across spawn threads);
 *   - frame->env == frame->fn_env (never park a loop-scope child);
 *   - not captured by a closure, env_refcount == 1 (exactly the
 *     frame's own ref — that ref transfers to the chunk);
 *   - count == max(param_count, local_count): a binding created
 *     mid-call (e.g. SET_NAME_LOCAL of a new name, __loop_exit__)
 *     must NOT resolve in the next invocation, so it park-rejects.
 *     (An underfed call, argc < param_count, null-binds its unsent
 *     params by name since #1661, so it parks like a full call.)
 * Parked slots are dropped to slot_null (no value pinning) with
 * assign_counts zeroed; param names/hash/binding_version survive.
 * The parked env keeps its owned parent ref, so the callee's closure
 * env stays pinned (at most one extra retention per chunk) and the
 * take-side parent compare can never see a recycled pointer.
 *
 * Take requirements (at the call sites): cache occupied, parent
 * matches the callee's closure env, and the call fully binds the
 * params (argc >= param_count, or param_count <= 1 where the single
 * slot is always bound). */
static inline void env_rebind_param_slot(Env *env, int slot, EigsSlot s) {
    /* Parked slot holds slot_null — no decref of the old value. Same
     * incref contract as env_bind_fresh_param_slot. */
    slot_incref(s);
    env->values[slot] = s;
    if (env->assign_counts) env->assign_counts[slot] = 1;
}

static inline int vm_park_call_env(EigsChunk *chunk, Env *env) {
#ifdef EIGS_POOL_OFF_CALLENV
    /* #1665: call-env recycling off — the frame's env is env_decref'd (and
     * really free()d) on every return. This is the code path behind #1661. */
    (void)chunk; (void)env;
    return 0;
#else
    if (g_vm_multithreaded) return 0;
    if (chunk->env_cache) return 0;          /* taken (recursion) */
    /* refcount must be exactly the frame's own ref — anything more means
     * a closure, a surviving child env, or a C caller still holds it. */
    if (env->captured || env->env_refcount != 1) return 0;
    int expected = chunk->local_count > chunk->param_count
                 ? chunk->local_count : chunk->param_count;
    if (env->count != expected) return 0;
    /* Every param must be name-bound, or the recycled env would
     * resolve params by slot but not by name. A single-arg OP_DISPATCH
     * to a multi-param fn used to bind only param 0 (slots 1+ came from
     * env_reserve_slots, nameless); every entry null-binds by name since
     * #1661, and this stays as the guard. */
    for (int i = 0; i < chunk->param_count; i++)
        if (!env->names[i]) return 0;
    for (int i = 0; i < env->count; i++) {
        slot_decref(env->values[i]);
        env->values[i] = slot_null();
        if (env->assign_counts) env->assign_counts[i] = 0;
    }
    /* Observer state is part of binding identity. Destroy the inner rings and
     * logically clear every allocated slot, but keep the outer table when it
     * is within the fixed frame shape plus observer_obs_grow's idx+8 slack.
     * One env per chunk can be parked, so retained bytes are bounded by the
     * sum of (fixed frame count + 7) * sizeof(ObserverSlot) over cached chunks.
     * Overflow or an unexpectedly larger table takes the destructive path. */
    int obs_retain_cap = expected <= INT_MAX - 7 ? expected + 7 : -1;
    observer_slot_reset_bounded(env, obs_retain_cap);
    chunk->env_cache = env;
    eigs_env_park_poison(env);   /* ASan: parked until take (eigenscript.h) */
    return 1;
#endif  /* EIGS_POOL_OFF_CALLENV */
}

/* Take side, shared by CASE(CALL), jit_helper_call, and CASE(DISPATCH).
 * Returns the recycled env (param slots null, ready for
 * env_rebind_param_slot) or NULL → caller runs the fresh env_new path. */
static inline Env *vm_take_call_env(EigsChunk *fn_chunk, Env *closure,
                                    int param_count, int argc) {
#ifndef EIGS_POOL_OFF_CALLENV
    Env *e = fn_chunk->env_cache;
    if (e && !g_vm_multithreaded && e->parent == closure &&
        (param_count <= 1 || argc >= param_count)) {
        fn_chunk->env_cache = NULL;
        eigs_env_park_unpoison(e);
        return e;
    }
#else  /* EIGS_POOL_OFF_CALLENV */
    /* #1665: never recycle a call env (nothing is ever parked). */
    (void)fn_chunk; (void)closure; (void)param_count; (void)argc;
#endif
    return NULL;
}

/* ---- CallFrame init / release (#743) ------------------------------------
 * CallFrame rides the task save/restore memcpy as POD (vm.h), but two of
 * its fields carry COUNTED refs — env (only when owns_env) and chunk —
 * and every push must stamp the rest (ip, bp, call_serial, try state,
 * saved loop-stall counters, call_argc). This init used to be open-coded
 * at every frame-push site and the release at every saved-frame teardown
 * loop: a field added to the struct could be missed at one site with no
 * compiler check (saved_stall_count/saved_loop_iter were never stamped
 * at the OP_DISPATCH push, so RETURN restored stale counters there).
 * callframe_init is the single init used by every push site;
 * callframe_release the single release used by the teardown loops. */

/* Push-time init: stamps every field and takes the frame's chunk ref
 * (this chunk_incref pairs with the chunk_decref in callframe_release /
 * the OP_RETURN family). env is ADOPTED, not incref'd: the caller hands
 * over the call-env ref it made (owns_env=1) or lends a borrowed env it
 * does not own (base frames, owns_env=0). try_handlers stay unstamped on
 * purpose — POD garbage guarded by try_count == 0, as before. */
static void callframe_init(CallFrame *f, EigsChunk *chunk, Env *env,
                           Value *closure_val, int owns_env, int call_argc) {
    f->chunk = chunk;
    f->call_serial = ++g_call_serial_next;   /* #539 v2 */
    chunk_incref(chunk);   /* frame's ref — released when this frame pops */
    f->ip = chunk->code;
    f->bp = g_vm.sp;
    f->env = env;
    f->fn_env = env;
    f->closure_val = closure_val;
    f->owns_env = owns_env;
    f->is_try = 0;
    f->try_count = 0;
    /* Scope loop-stall globals per call frame: a callee's loops must not
     * inherit caller's accumulated stall count, or a hot helper (e.g.
     * fmt_num's padding loop) called from a converging outer loop will
     * exit early once the global crosses the threshold. Call sites that
     * grant the callee a fresh budget zero the globals right after this
     * returns; the base frame and OP_DISPATCH keep the incoming values. */
    f->saved_stall_count = g_loop_stall_count;
    f->saved_loop_iter   = g_loop_iterations;
    f->saved_sandbox_loop_iter = g_sandbox_loop_iterations;
    f->call_argc = call_argc;
    f->ret_line = g_vm.current_line;   /* #1424: restored on return */
}

/* Pop/teardown-time release: drop the frame's counted refs — its env iff
 * owned, and its chunk ref. The owned-field set has exactly this one
 * definition. The OP_RETURN family deliberately does NOT use it: Stage
 * 5i parks reusable call envs instead of decref'ing, and the JIT return
 * helpers defer the chunk ref to vm_run's -1 sentinel handler. Declared in
 * vm.h (non-static): builtins.c's task_free is the third saved-frame teardown
 * loop and calls the same helper across the translation unit. */
void callframe_release(CallFrame *f) {
    if (f->owns_env && f->env) env_decref(f->env);
    if (f->chunk) chunk_decref(f->chunk);
}

/* ---- Dict field inline cache ----
 *
 * Stage 5h: 2-way set-associative (64 sets × 2 ways = the same 128
 * entries). Direct mapping had a pathological mode the DMG register
 * file hit dead-on: two hot keys on the SAME dict whose hashes collide
 * mod the set count evict each other on every access ("pc"/"cycles"
 * alternated, costing a full hash walk twice per emulated step). Ways
 * are adjacent entries; insertion shifts way0 → way1 and writes the
 * new entry to way... way1 → way0 order below keeps the most recent
 * insert in way1 and its predecessor in way0, so an alternating pair
 * settles with one key per way and both hit. The JIT's inline probe
 * (emit_dict_cache_probe) checks both ways with no swapping, so a
 * settled pair stays settled. */
#define DICT_CACHE_SETS 64
#define DICT_CACHE_SET_MASK (DICT_CACHE_SETS - 1)
#define DICT_CACHE_WAYS 2

typedef struct {
    Value   *dict;      /* dict identity (pointer) */
    uint32_t hash;      /* field name hash */
    int      index;     /* slot index in dict arrays */
} DictCacheEntry;

static __thread DictCacheEntry g_dict_cache[DICT_CACHE_SETS * DICT_CACHE_WAYS];

#ifdef EIGS_IC_HITCOUNT
unsigned long long eigs_ic_hitcount[EIGS_IC_PATH_COUNT];
__thread int eigs_ic_last_dict_hit;

void eigs_ic_hitcount_dump(void) {
    for (int i = 0; i < EIGS_IC_PATH_COUNT; i++)
        fprintf(stderr, "IC-HITCOUNT IC-%02d %llu\n", i + 1,
                eigs_ic_hitcount[i]);
}
#endif

/* Probe both ways of the set for (dict, hash). Returns the matching
 * entry or NULL. No MRU swapping — see the header comment. */
static inline DictCacheEntry *dict_cache_probe(Value *dict, uint32_t h) {
    int set = ((int)(h ^ (uint32_t)(uintptr_t)dict) & DICT_CACHE_SET_MASK)
              * DICT_CACHE_WAYS;
    DictCacheEntry *ce = &g_dict_cache[set];
    if (ce[0].dict == dict && ce[0].hash == h) return &ce[0];
    if (ce[1].dict == dict && ce[1].hash == h) return &ce[1];
    return NULL;
}

static inline void dict_cache_insert(Value *dict, uint32_t h, int idx) {
    int set = ((int)(h ^ (uint32_t)(uintptr_t)dict) & DICT_CACHE_SET_MASK)
              * DICT_CACHE_WAYS;
    DictCacheEntry *ce = &g_dict_cache[set];
    ce[0] = ce[1];               /* previous insert survives in way0 */
    ce[1].dict = dict; ce[1].hash = h; ce[1].index = idx;
}

/* #2146: a cached index may now name a removal TOMBSTONE (keys[idx] == NULL,
 * #2020's compact-dict deletion). That is a cache miss, never a strcmp. */
static inline __attribute__((always_inline)) int
dict_cached_key_is(const Value *dict, int idx, const char *key) {
    const char *stored = dict->data.dict.keys[idx];
    return stored && (stored == key || strcmp(stored, key) == 0);
}

static inline __attribute__((always_inline)) EigsSlot
vm_dict_slot_cached(Value *dict, const char *key, uint32_t h) {
#ifdef EIGS_IC_HITCOUNT
    eigs_ic_last_dict_hit = 0;
#endif
    /* #1057: a module namespace is a LIVE VIEW of the module env, so its
     * own slots are only a mirror — the inline cache must not answer from
     * them. Route to dict_get_hashed, which projects the current binding.
     * The JIT's inline probe carries the same guard (emit_dict_cache_probe). */
    if (__builtin_expect(dict->module_ns != 0, 0))
    {
        int found;
        return dict_get_hashed_slot(dict, key, h, &found);  /* null when absent */
    }
    DictCacheEntry *ce = dict_cache_probe(dict, h);
    if (ce && ce->index < dict->data.dict.used &&
        dict_cached_key_is(dict, ce->index, key))
#ifdef EIGS_IC_HITCOUNT
    {
        EigsSlot result = dict_value_slot(dict, ce->index);
        EIGS_IC_HIT(30);
        EIGS_IC_HIT(14);
        eigs_ic_last_dict_hit = 1;
        return result;
    }
#else
        return dict_value_slot(dict, ce->index);
#endif
    int idx = env_hash_find_dict(dict, key, h);
    if (idx >= 0) {
        dict_cache_insert(dict, h, idx);
        return dict_value_slot(dict, idx);
    }
    return slot_null();
}

static inline void dict_set_cached(Value *dict, const char *key, uint32_t h, Value *val) {
#ifdef EIGS_IC_HITCOUNT
    eigs_ic_last_dict_hit = 0;
#endif
    if (__builtin_expect(dict->module_ns != 0, 0)) {   /* #1057: write through */
        dict_set_hashed(dict, key, h, val);
        return;
    }
    DictCacheEntry *ce = dict_cache_probe(dict, h);
    if (ce && ce->index < dict->data.dict.used &&
        dict_cached_key_is(dict, ce->index, key)) {
        /* Cache hit — update in place */
        val_incref(val);
        dict_value_set_slot_owned(dict, ce->index, slot_from_heap(val));
#ifdef EIGS_IC_HITCOUNT
        EIGS_IC_HIT(30);
        EIGS_IC_HIT(15);
        eigs_ic_last_dict_hit = 1;
#endif
        return;
    }
    /* Cache miss — full set (populates hash table, cache stays stale until next get) */
    dict_set_hashed(dict, key, h, val);
}

/* Slot-aware dict set: for the DMG register-write hot path. If the dict
 * cache hits and the existing slot is an exclusive untracked VAL_FLOAT,
 * mutate data.num in place — no allocation, no refcount churn. Returns
 * 1 if the in-place fast path fired; 0 means the caller must materialize
 * and call dict_set_cached. */
static inline __attribute__((always_inline)) int
dict_set_cached_immediate(Value *dict, const char *key, uint32_t h, double num) {
#ifdef EIGS_IC_HITCOUNT
    eigs_ic_last_dict_hit = 0;
#endif
    if (__builtin_expect(dict->module_ns != 0, 0))
        return 0;                     /* #1057: never in-place on a mirror */
    DictCacheEntry *ce = dict_cache_probe(dict, h);
    if (ce && ce->index < dict->data.dict.used &&
        dict_cached_key_is(dict, ce->index, key)) {
        /* Slot storage (#1665 arm D B10): a cache hit is a plain
         * slot store of the already-guarded immediate, whatever the
         * field held before (the old occupant is released). */
#ifdef EIGS_IC_HITCOUNT
        int result = dict_value_rewrite_f64(dict, ce->index, num);
        EIGS_IC_HIT(30);
        EIGS_IC_HIT(16);
        eigs_ic_last_dict_hit = 1;
        return result;
#else
        return dict_value_rewrite_f64(dict, ce->index, num);
#endif
    }
    return 0;
}

/* Local-slot target lift: for LOCAL_DOT and LOCAL_IDX superinstructions
 * whose targets must be heap values (list/dict/etc). If the slot holds
 * an immediate, materialize it into a heap Value and stash it back in
 * the env so the next access sees a stable pointer (and so legacy
 * type-name error reporting works — "cannot index num"). Returns NULL
 * for null / out-of-range, otherwise a Value* the env owns a ref to. */
static inline Value *vm_local_lift(Env *e, uint16_t slot) {
    if ((int)slot >= e->count) return NULL;
    EigsSlot s = e->values[slot];
    if (slot_is_ptr(s)) return slot_as_ptr(s);
    if (slot_is_null(s)) return NULL;
    Value *v = slot_to_value(s);
    e->values[slot] = slot_from_heap(v);
    return v;
}

/* vm_local_lift uses C NULL for both an immediate EigenScript null and an
 * invalid slot.  LOCAL_* reads are compiler-generated with valid slots, but
 * their error paths still need to distinguish the language value from the
 * defensive out-of-range case. */
static inline int vm_local_is_null(Env *e, uint16_t slot) {
    return (int)slot < e->count && slot_is_null(e->values[slot]);
}

/* ---- VM helpers ---- */

static void vm_init(void) {
    if (eigs_current->vm == NULL) {
        eigs_current->vm = xcalloc(1, sizeof(VM));
        eigs_current->vm->owner = eigs_current;
        eigs_current->loop_exit_reason = "normal";
    }
}

void vm_thread_destroy(EigsThread *th) {
    if (th && th->vm) {
        free(th->vm);
        th->vm = NULL;
    }
}

/* Phase 9: defined after g_loop_iter_cache below. */
void vm_thread_reset_caches(void);

/* ---- Bridge helpers (Phase B-1) ----
 *
 * The stack stores EigsSlot, but during the Phase B rollout most
 * opcodes still expect to work with Value*. slot_bridge_wrap takes a
 * Value* and produces a slot that NEVER emits an immediate — the
 * pointer is always preserved. slot_bridge_unwrap is the inverse: it
 * always returns the underlying Value*, materializing a fresh one only
 * if an opcode that's already been migrated pushed a true immediate.
 *
 * These are local to vm.c because they're a transient pattern, not
 * part of the slot encoding contract. As opcodes are rewritten in
 * subsequent Phase B sub-steps, the unwrap helpers shrink toward
 * disuse. */
static inline EigsSlot slot_bridge_wrap(Value *v) {
    if (!v) return slot_null();
    if (v->type == VAL_NULL) {
        /* Caller passes an owned ref. Slot-encoded null drops the pointer,
         * so a heap VAL_NULL (rare but possible) must
         * be decref'd here. Singleton nulls no-op the decref. */
        val_decref(v);
        return slot_null();
    }
    /* #1637: a bool is always one of the two immortal singletons, so the
     * pointer can be dropped for the TAG_BOOL immediate with no decref. */
    if (v->type == VAL_BOOL) return slot_from_bool(v->data.boolean);
    /* #262 Step E: nums never carry observer state → never TAG_TRACKED. */
    return slot_from_heap(v);
}

static inline Value *slot_bridge_unwrap(EigsSlot s) {
    if (slot_is_f64(s)) {
        /* Materialize immediate -> fresh Value. Caller owns one ref. */
        return make_float(SLOT_F64_RAW(s));
    }
    if (slot_is_null(s)) {
        return make_null();
    }
    if (slot_is_bool(s)) {
        return make_bool(slot_as_bool(s));
    }
    /* #1758: an int materializes through slot_to_value, the one SMI boxer. */
    if (slot_is_smi(s)) return slot_to_value(s);
    /* Heap or tracked: just unwrap the pointer (ref already in slot). */
    return slot_as_ptr(s);
}

static inline void vm_push(Value *v) {
    if (g_vm.sp >= VM_STACK_MAX) {
        rt_error(EK_LIMIT, 0, "VM stack overflow");
        return;
    }
    g_vm.stack[g_vm.sp++] = slot_bridge_wrap(v);
}

static inline Value *vm_pop(void) {
    if (g_vm.sp <= 0) {
        /* Stack underflow — return null silently.
         * This can happen from POP between statements where a statement
         * didn't push a value (e.g., some control flow paths). */
        return make_null();
    }
    return slot_bridge_unwrap(g_vm.stack[--g_vm.sp]);
}

/* Lift a stack slot: if it holds an immediate (number / null / bool),
 * materialize a heap Value with refcount=1 AND overwrite the slot so the
 * lifted Value becomes the slot's owned reference. Heap/tracked slots
 * are returned as-is.
 *
 * This is the critical primitive that lets immediates flow safely:
 * peek-then-store sequences that previously double-allocated (one fresh
 * Value per peek) now share a single heap Value held by the slot. The
 * slot's eventual pop / decref releases the only reference. */
static inline Value *vm_slot_lift(int idx) {
    EigsSlot s = g_vm.stack[idx];
    if (slot_is_ptr(s)) return slot_as_ptr(s);
    Value *v;
    if (slot_is_f64(s))       v = make_float(SLOT_F64_RAW(s));
    else if (slot_is_null(s)) v = make_null();
    else if (slot_is_bool(s)) v = make_bool(slot_as_bool(s));
    /* #1758: an int is boxed on purpose, like a double (design 2.1); a
     * reserved tag used to become null here, silently. */
    else if (slot_is_smi(s))  v = slot_to_value(s);
    else                      eigs_slot_refuse("vm_slot_lift", s);
    g_vm.stack[idx] = slot_from_heap(v);
    return v;
}

static inline Value *vm_peek(int distance) {
    return vm_slot_lift(g_vm.sp - 1 - distance);
}

/* Direct-stack-access bridge macros. Most opcodes still touch the
 * stack as if it were a Value*[]; STK_AS_VAL routes through
 * vm_slot_lift so any immediate is materialized into the slot itself
 * (not freshly allocated per access). STK_PUT_VAL overwrites the slot
 * with a freshly wrapped Value*. */
#define STK_AS_VAL(i)       vm_slot_lift((i))
#define STK_PUT_VAL(i, v)   (g_vm.stack[i] = slot_bridge_wrap(v))

/* Raw slot push: bypasses slot_bridge_wrap, used by opcodes that emit
 * immediates directly (post-arith, post-cmp, NEG/NOT/BNOT, DUP, etc.). */
static inline void vm_push_slot(EigsSlot s) {
    if (g_vm.sp >= VM_STACK_MAX) {
        rt_error(EK_LIMIT, 0, "VM stack overflow");
        return;
    }
    g_vm.stack[g_vm.sp++] = s;
}

/* Slot-aware truthiness — covers immediate num, null, bool, and falls
 * back to is_truthy() for heap/tracked. #1758: an int is truthy when it is
 * not 0, like a double; a reserved tag aborts instead of being dereferenced. */
static inline int slot_truthy(EigsSlot s) {
    if (slot_is_f64(s)) return SLOT_F64_RAW(s) != 0.0;
    if (slot_is_null(s)) return 0;
    if (slot_is_bool(s)) return slot_as_bool(s);
    if (slot_is_heap(s)) return is_truthy(slot_as_ptr(s));
    if (slot_is_smi(s)) return slot_smi_val(s) != 0;
    eigs_slot_refuse("slot_truthy", s);
}

/* #1758 R1.3: floats keep the existing fast paths. Integer and mixed
 * arithmetic is computed here, outside the JIT/leaf float executors. */
static inline __attribute__((always_inline)) EigsSlot vm_int_arith(int64_t a, int64_t b, char op, int line) {
    int64_t r;
    int overflow;
    if (op == '+') overflow = __builtin_add_overflow(a, b, &r);
    else if (op == '-') overflow = __builtin_sub_overflow(a, b, &r);
    else overflow = __builtin_mul_overflow(a, b, &r);
    if (overflow) {
        rt_error(EK_VALUE, line, "integer overflow in '%c'", op);
        return slot_null();
    }
    return slot_from_int(r);
}

/* A number as an int64 for the bitwise operators (#1740, #1758 N8).
 * An int never round-trips through double; float operands retain the exact
 * integer-representation rule. Return -1 for a type error, 0 for value. */
static int vm_bit_operand(EigsSlot s, int64_t *out) {
    double f;
    if (slot_int_value(s, out)) return 1;
    if (slot_f64_value(s, &f)) return num_to_i64_exact(f, out);
    return -1;
}

/* Exact N2 ordering; 2 means unordered, and 0 return means not numbers. */
static int vm_number_compare(EigsSlot a, EigsSlot b, int *out) {
    int64_t ai, bi;
    double af, bf;
    int ia = slot_int_value(a, &ai), ib = slot_int_value(b, &bi);
    if (ia && ib) { *out = (ai > bi) - (ai < bi); return 1; }
    if (ia && slot_f64_value(b, &bf)) { *out = eigs_cmp_int_float(ai, bf); return 1; }
    if (ib && slot_f64_value(a, &af)) {
        int c = eigs_cmp_int_float(bi, af);
        *out = c == 2 ? 2 : -c;
        return 1;
    }
    return 0;
}

EigsSlot eigs_op_binary(EigsOperator op, EigsSlot a, EigsSlot b);

/* The == / != opcodes' slow path (GENERIC_CMP's equality arms only), out of
 * line: inline in GENERIC_CMP it made vm_run_ex spill on every opcode (+21
 * instructions per trip of an empty loop, #2512 round 5). Exact and float
 * numbers compare here; every other pair, strings included, goes to
 * values_equal_op, the function main's EQ/NE called. A number test or a null
 * test in front of it cost bool == 61 and dict == 148 instructions per
 * operation (#2512 round 6). */
/* Borrows a and b: the caller keeps and releases its references
 * (vm_cmp_rest does, after the call). */
static __attribute__((noinline)) EigsSlot generic_equality(EigsOperator op,
                                                            EigsSlot a, EigsSlot b) {
    int64_t ai, bi;
    double ad = 0.0, bd = 0.0;
    int cmp, ia = slot_int_value(a, &ai), ib = slot_int_value(b, &bi);
    int na = ia || slot_f64_value(a, &ad), nb = ib || slot_f64_value(b, &bd);
    int exact = vm_number_compare(a, b, &cmp);
    if (exact || (na && nb)) {
        if (!exact) {
            if (ia) ad = (double)ai;
            if (ib) bd = (double)bi;
            cmp = (ad > bd) - (ad < bd);
            if (isnan(ad) || isnan(bd)) cmp = 2;
        }
        return slot_from_bool(op == EIGS_OP_EQ ? cmp == 0 : cmp != 0);
    }
    Value *av = slot_to_value(a), *bv = slot_to_value(b);
    int eq = values_equal_op(av, bv, op == EIGS_OP_EQ ? "==" : "!=");
    val_decref(av); val_decref(bv);
    return slot_from_bool(op == EIGS_OP_EQ ? eq : !eq);
}

/* The one slow path for ordered operators.  The export and every ordered
 * GENERIC_CMP pair other than its two-SMI and two-double fast paths come
 * here.  It borrows both operands. */
static const char *slot_type_name(EigsSlot s);
static int op_line(void);

static __attribute__((noinline)) EigsSlot ordered_comparison(EigsOperator op,
                                                              EigsSlot a, EigsSlot b) {
    static const char *names[] = {"<", "<=", ">", ">="};
    int64_t ai = 0, bi = 0;
    double ad = 0.0, bd = 0.0;
    int ia = slot_int_value(a, &ai), ib = slot_int_value(b, &bi);
    int na = ia || slot_f64_value(a, &ad), nb = ib || slot_f64_value(b, &bd);
    int cmp = 0, ok;
    if (slot_is_ptr(a) && slot_is_ptr(b) &&
        slot_as_ptr(a)->type == VAL_STR && slot_as_ptr(b)->type == VAL_STR) {
        int raw = strcmp(slot_as_ptr(a)->data.str ? slot_as_ptr(a)->data.str : "",
                         slot_as_ptr(b)->data.str ? slot_as_ptr(b)->data.str : "");
        cmp = (raw > 0) - (raw < 0);
        ok = 1;
    } else {
        ok = vm_number_compare(a, b, &cmp);
        if (!ok && na && nb) {
            if (ia) ad = (double)ai;
            if (ib) bd = (double)bi;
            cmp = (ad > bd) - (ad < bd);
            if (isnan(ad) || isnan(bd)) cmp = 2;
            ok = 1;
        }
    }
    if (!ok) {
        rt_error(EK_TYPE, op_line(), "cannot compare %s and %s with '%s'",
                 slot_type_name(a), slot_type_name(b), names[op - EIGS_OP_LT]);
        return slot_false();
    }
    if (cmp == 2) return slot_false();
    if (op == EIGS_OP_LT) return slot_from_bool(cmp < 0);
    if (op == EIGS_OP_LE) return slot_from_bool(cmp <= 0);
    if (op == EIGS_OP_GT) return slot_from_bool(cmp > 0);
    return slot_from_bool(cmp >= 0);
}

/* Adopts the stack's references. */
static EigsSlot vm_cmp_rest(EigsOperator op, EigsSlot a, EigsSlot b) {
    EigsSlot r = eigs_op_binary(op, a, b);
    slot_decref(a); slot_decref(b);
    return r;
}

static const char *slot_type_name(EigsSlot s);
static int op_line(void) { return vm_current_line(); }

EigsSlot eigs_op_binary(EigsOperator op, EigsSlot a, EigsSlot b) {
    /* The line is looked up only on a raise: computing it on every call
     * cost string + about 30 instructions a trip (#2512 round 5). */
    int64_t ai = 0, bi = 0, ir;
    double ad = 0.0, bd = 0.0, r;
    int ia, ib, na, nb;
    const char *name = "?";
    if (op < EIGS_OP_ADD || op > EIGS_OP_SHR) {
        rt_error(EK_VALUE, op_line(), "eigs_op_binary: invalid binary operator %d", (int)op);
        return slot_null();
    }
    /* &, |, ^, << and >> accept exact integer representations (phase2 N8). */
    if (op >= EIGS_OP_BAND && op <= EIGS_OP_SHR) {
        static const char *names[] = {"&", "|", "^", "<<", ">>"};
        int64_t av, bv;
        int ak = vm_bit_operand(a, &av), bk = vm_bit_operand(b, &bv);
        if (ak == 1 && bk == 1) {
            if (op == EIGS_OP_BAND) return slot_from_int(av & bv);
            if (op == EIGS_OP_BOR) return slot_from_int(av | bv);
            if (op == EIGS_OP_BXOR) return slot_from_int(av ^ bv);
            return slot_from_int(eigs_bit_shift(av, bv, op == EIGS_OP_SHR));
        }
        name = names[op - EIGS_OP_BAND];
        if (ak < 0 || bk < 0)
            rt_error(EK_TYPE, op_line(), "cannot apply '%s' to %s and %s", name,
                     slot_type_name(a), slot_type_name(b));
        else {
            double bad = 0.0;
            slot_f64_value(ak == 0 ? a : b, &bad);
            rt_error(EK_VALUE, op_line(), EIGS_NO_INT_REP_FMT, name, bad);
        }
        return slot_null();
    }
    /* Keep the overwhelmingly common string-add path ahead of numeric
     * decoding. */
    if (op == EIGS_OP_ADD && slot_is_ptr(a) && slot_is_ptr(b) &&
        slot_as_ptr(a)->type == VAL_STR && slot_as_ptr(b)->type == VAL_STR) {
        Value *av = slot_as_ptr(a), *bv = slot_as_ptr(b);
        /* size_t, not int: an int length truncates past INT_MAX and memcpy
         * then copies a wrong length (main's ADD had the int form). */
        size_t la = val_str_len(av), lb = val_str_len(bv);
        if (!sandbox_charge(la + lb + 1)) return slot_from_value(make_null());
        char *s = xmalloc(la + lb + 1);
        memcpy(s, av->data.str, la); memcpy(s + la, bv->data.str, lb); s[la + lb] = 0;
        return slot_from_value(make_str_owned_len(s, la + lb));
    }
    /* Ordered operators have no export-side test or decode in front of their
     * one shared slow comparison. */
    if (op >= EIGS_OP_LT && op <= EIGS_OP_GE)
        return ordered_comparison(op, a, b);
    ia = slot_int_value(a, &ai); ib = slot_int_value(b, &bi);
    na = ia || slot_f64_value(a, &ad); nb = ib || slot_f64_value(b, &bd);
    if (ia) ad = (double)ai;
    if (ib) bd = (double)bi;
    /* == and != serve every kind using phase2 equality (including mixed numbers). */
    if (op == EIGS_OP_EQ || op == EIGS_OP_NE) {
        return generic_equality(op, a, b);
    }
    /* + concatenates two strings; the phase2 non-number rule rejects other kinds. */
    /* Arithmetic on non-numbers reports the operator-specific phase2 type error. */
    if (!na || !nb) {
        static const char *names[] = {"+", "-", "*", "/", "//", "%"};
        name = names[op];
        if (op == EIGS_OP_ADD && ((slot_is_ptr(a) && slot_as_ptr(a)->type == VAL_STR) !=
                                  (slot_is_ptr(b) && slot_as_ptr(b)->type == VAL_STR)))
            rt_error(EK_TYPE, op_line(), "cannot apply '+' to %s and %s (use an f-string or 'str of' to concatenate)", slot_type_name(a), slot_type_name(b));
        else if (op == EIGS_OP_ADD && ((slot_is_ptr(a) && slot_as_ptr(a)->type == VAL_LIST) ||
                                       (slot_is_ptr(b) && slot_as_ptr(b)->type == VAL_LIST)))
            rt_error(EK_TYPE, op_line(), "cannot apply '+' to %s and %s (use 'append of [xs, v]' to add an element, or 'concat of [a, b]' to join two lists)", slot_type_name(a), slot_type_name(b));
        else rt_error(EK_TYPE, op_line(), "cannot apply '%s' to %s and %s", name, slot_type_name(a), slot_type_name(b));
        if (op == EIGS_OP_ADD) return slot_null();
        if (op == EIGS_OP_IDIV) return slot_from_int(0);
        return slot_from_f64(0.0);
    }
    /* Integer +, - and * preserve int64 and raise on phase2 int64 overflow. */
    if ((op == EIGS_OP_ADD || op == EIGS_OP_SUB || op == EIGS_OP_MUL) && ia && ib) {
        char ch = op == EIGS_OP_ADD ? '+' : op == EIGS_OP_SUB ? '-' : '*';
        return vm_int_arith(ai, bi, ch, op_line());
    }
    /* / always promotes to float and uses the phase2 IEEE result writer. */
    if (op == EIGS_OP_DIV) {
        r = eigs_math_result(ad / bd);
        if (r == 0.0 && ad != 0.0 && isfinite(ad) && isfinite(bd)) g_math_flags |= EIGS_MATH_UNDERFLOW;
        return slot_from_f64(r);
    }
    /* Integer // implements phase2 floor division with int64 overflow checking. */
    if (op == EIGS_OP_IDIV && ia && ib) {
        if (bi == 0) { rt_error(EK_VALUE, op_line(), "division by zero"); return slot_from_int(0); }
        if (ai == INT64_MIN && bi == -1) { rt_error(EK_VALUE, op_line(), "integer overflow in '//'"); return slot_from_int(0); }
        ir = ai / bi; int64_t rem = ai % bi;
        if (rem != 0 && ((rem < 0) != (bi < 0))) ir--;
        return slot_from_int(ir);
    }
    /* Mixed/float // implements phase2 floor division then the IEEE result writer. */
    if (op == EIGS_OP_IDIV) {
        double q;
        if (bd == 0.0 || !isfinite(ad) || !isfinite(bd)) q = floor(ad / bd);
        else { double rem = fmod(ad, bd), div = (ad - rem) / bd;
            if (rem != 0.0 && ((rem < 0.0) != (bd < 0.0))) div -= 1.0;
            if (div != 0.0) { q = floor(div); if (div - q > 0.5) q += 1.0; }
            else q = signbit(ad / bd) ? -0.0 : 0.0; }
        return slot_from_f64(eigs_math_result(q));
    }
    /* Integer % follows the divisor sign, paired with phase2 floor //. */
    if (op == EIGS_OP_MOD && ia && ib) {
        if (bi == 0) { rt_error(EK_VALUE, op_line(), "modulo by zero"); return slot_from_int(0); }
        ir = bi == -1 ? 0 : ai % bi;
        if (ir != 0 && ((ir < 0) != (bi < 0))) ir += bi;
        return slot_from_int(ir);
    }
    /* Mixed/float % uses phase2 floor modulo and the IEEE result writer. */
    if (op == EIGS_OP_MOD) return slot_from_f64(eigs_math_result(vm_floor_mod(ad, bd)));
    /* Mixed +, - and * promote to float and use the phase2 IEEE result writer. */
    r = op == EIGS_OP_ADD ? ad + bd : op == EIGS_OP_SUB ? ad - bd : ad * bd;
    r = eigs_math_result(r);
    if (op == EIGS_OP_MUL && r == 0.0 && ad != 0.0 && bd != 0.0) g_math_flags |= EIGS_MATH_UNDERFLOW;
    return slot_from_f64(r);
}

EigsSlot eigs_op_unary(EigsOperator op, EigsSlot a) {
    if (op != EIGS_OP_NEG && op != EIGS_OP_NOT && op != EIGS_OP_BNOT) {
        rt_error(EK_VALUE, op_line(), "eigs_op_unary: invalid unary operator %d", (int)op);
        return slot_null();
    }
    /* not serves every kind through the language truthiness rule. */
    if (op == EIGS_OP_NOT) return slot_from_bool(!slot_truthy(a));
    int64_t i; double d = 0.0;
    /* Unary ~ accepts exact integer representations under phase2 N8. */
    if (op == EIGS_OP_BNOT) {
        int k = vm_bit_operand(a, &i);
        if (k == 1) return slot_from_int(~i);
        if (k < 0) rt_error(EK_TYPE, op_line(), "cannot apply '~' to %s", slot_type_name(a));
        else {
            slot_f64_value(a, &d);
            rt_error(EK_VALUE, op_line(), EIGS_NO_INT_REP_FMT, "~", d);
        }
        return slot_null();
    }
    /* Unary - on float uses the phase2 IEEE result writer. */
    if (slot_f64_value(a, &d)) return slot_from_f64(eigs_math_result(-d));
    /* Unary - on int preserves int64 and raises on phase2 INT64_MIN overflow. */
    if (slot_int_value(a, &i)) {
        if (i == INT64_MIN) { rt_error(EK_VALUE, op_line(), "integer overflow in unary '-'"); return slot_null(); }
        return slot_from_int(-i);
    }
    rt_error(EK_TYPE, op_line(), "cannot negate %s", slot_type_name(a));
    return slot_from_f64(0.0);
}

/* Iterator state is exact int metadata made by make_iter_state (S9-K1).
 * Raw bytecode may supply floats too. Check the C range BEFORE conversion. */
static int vm_iter_index(EigsSlot s, int *out) {
    int64_t i;
    if (slot_int_value(s, &i)) {
        if (i < INT_MIN || i > INT_MAX) return 0;
        *out = (int)i;
        return 1;
    }
    double f;
    if (slot_f64_value(s, &f)) {
        if (!(f >= INT_MIN && f <= INT_MAX)) return 0;
        *out = (int)f;
        return 1;
    }
    return 0;
}
static int vm_iter_limit(EigsSlot s, int len) {
    int i;
    if (vm_iter_index(s, &i)) return i < len ? (i < 0 ? 0 : i) : len;
    int64_t big;
    if (slot_int_value(s, &big) && big < 0) return 0;
    return len;
}

static inline uint16_t read_u16(uint8_t *ip) {
    return ip[0] | (ip[1] << 8);
}

/* #630: little-endian 32-bit operand read (OP_LINE). */
static inline uint32_t read_u32(uint8_t *ip) {
    return (uint32_t)ip[0] | ((uint32_t)ip[1] << 8) |
           ((uint32_t)ip[2] << 16) | ((uint32_t)ip[3] << 24);
}

/* is_truthy declared in eigenscript.h */

#if !EIGENSCRIPT_FREESTANDING
/* #821: import-collision diagnostic dedup — one warning per module name
 * per process (an import statement re-resolves on every execution, and a
 * collided name imported from several files would otherwise repeat the
 * same line). Process-lifetime by design: still-reachable at exit, which
 * LeakSanitizer does not report. HTTP code routes can import concurrently,
 * so the process-wide cache is protected across lookup, growth and insert. */
static int import_collision_first_report(const char *name) {
    static char **warned = NULL;
    static size_t warned_n = 0, warned_cap = 0;
    static pthread_mutex_t warned_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&warned_lock);
    for (size_t i = 0; i < warned_n; i++) {
        if (strcmp(warned[i], name) == 0) {
            pthread_mutex_unlock(&warned_lock);
            return 0;
        }
    }
    if (warned_n == warned_cap) {
        warned_cap = warned_cap ? warned_cap * 2 : 8;
        warned = xrealloc_array(warned, warned_cap, sizeof(char *));
    }
    warned[warned_n++] = xstrdup(name);
    pthread_mutex_unlock(&warned_lock);
    return 1;
}
#endif

/* Iterator state: stored as a list [iterable, index] */
static Value *make_iter_state(Value *iterable) {
    Value *state = make_list(3);
    list_append(state, iterable);
    Value *idx = make_int(0);
    list_append(state, idx);
    val_decref(idx);
    /* #491: snapshot the length at loop entry (items[2]). ITER_NEXT bounds
     * the iteration by min(snapshot, live length), so appending to the
     * iterable in the body can no longer extend the loop (it used to read
     * the live count every step — an unbounded loop / OOM), while a shrink
     * (remove) still stops at the live length instead of reading a freed
     * slot. `for` over a list mutated in its body is thus well-defined:
     * exactly the indices 0..N-1 that existed at entry, read live. */
    int snap = 0;
    if (iterable && iterable->type == VAL_LIST)        snap = iterable->data.list.count;
    else if (iterable && iterable->type == VAL_BUFFER) snap = iterable->data.buffer.count;
    Value *slen = make_int(snap);
    list_append(state, slen);
    val_decref(slen);
    return state;
}

/* ---- JIT inline-emit layout (Stage 3b) ----
 *
 * vm.c owns g_vm (static __thread), so it is the only TU that can
 * compute the TLS @tpoff for it. The JIT emitter reads this layout
 * once per process and uses it to emit native loads/stores against
 * g_vm fields without indirection through helper functions. */
#include <stddef.h>

/* Sandbox loop-iteration cap (0 = default 100,000,000) and byte budget live on
 * EigsThread — see eigenscript.h. #739: they were process globals on the
 * premise "sandbox_run is synchronous", which holds per-thread and breaks the
 * moment two states run concurrently (ext_http, one state per connection). */

/* Async abort seam (eigs_set_abort_flag): the embedder registers a flag it
 * may set from an interrupt/signal context; the interpreter polls it on
 * every loop back-edge and raises an ordinary runtime error ("aborted")
 * when set, consuming the flag. Deliberately PROCESS-global, not per-state:
 * the semantic is "abort whatever is evaluating" (a ctrl-c / timeout), and
 * the setter side must stay async-signal/IRQ-safe — a plain store into the
 * embedder's own int, no TLS deref, no runtime call. The runtime only ever
 * READS the embedder's flag (and clears it when honoring). The caveat
 * documented in eigs_embed.h: the error is an ordinary catchable runtime
 * error — a `try` around the loop can observe it (the flag can simply be
 * set again).
 *
 * #410: the pointer is NEVER NULL — unregistered points at a static
 * always-zero int (eigs_set_abort_flag maps NULL back to it). That turns
 * the poll into a single unconditional deref on both tiers, which is what
 * lets the JIT poll it too: the loop stencil emits the same
 * movabs/deref/cmpl at every back-edge and bails to the interpreter AT the
 * JUMP_BACK when set (the interpreter re-runs the back-edge, consumes the
 * flag, and raises through the normal error path — no error machinery in
 * native code). Unregistered costs one predicted-not-taken load+test per
 * back-edge, same as before. */
volatile int g_vm_abort_never = 0;
volatile int *g_vm_abort_flag = &g_vm_abort_never;

/* #292: sandbox allocation budget. The loop-iteration cap bounds VM back-edges
 * but NOT memory — an allowlisted allocator (zeros/fill/buffer/range/...) can
 * exhaust RAM in one capped-but-large call, or aggregate across a loop, and the
 * resulting x_oom -> abort() is uncatchable by sandbox_run's g_has_error path.
 * The size-controlled allocators call sandbox_charge() before allocating: while
 * a budgeted sandbox_run is active, a charge that would exceed the budget raises
 * a catchable runtime_error (sandbox_run then returns {ok:0}) instead of letting
 * the allocation reach abort(). Cumulative over the run (snippets are short, so
 * cumulative ~= peak); generous default, overridable via sandbox_run's max_bytes
 * arg. No-op outside a budgeted sandbox (active=0), so normal runs pay nothing.
 * The three counters are per-THREAD (EigsThread fields reached through the
 * g_sandbox_* macros), not the plain process globals this note used to claim:
 * two threads — or two EigsStates — running sandbox_run concurrently keep
 * separate budgets, and nothing here needs a lock. The save/restore around the
 * run is what makes NESTING compose, not what makes it thread-safe.
 *
 * Charged at: zeros, fill, buffer, range, concat, the VM's ADD string path,
 * join, str_replace — the size-controlled list/string/
 * tensor allocators (the issue's vectors) — plus the zlib codecs (inflate/
 * deflate and their zlib_* duals): both the codec's own output buffer and the
 * list of Values built from it. The codecs are the case that breaks the
 * "bounded by loop-iteration cap × per-op size" reasoning the rest of this
 * note relies on: every other allocator makes the caller NAME a size, which is
 * what the charge reads, while a compressed blob names nothing and amplifies
 * ~1000x. Uncharged, a 9 KB input decompressed to ~800 MB of Values inside an
 * 8 MiB sandbox (measured 853 MiB peak RSS vs 13 MiB for the charged `zeros`
 * control). The charge now ALSO lives at the two growth CHOKEPOINTS —
 * strbuf_reserve (JSON encoder, regex_replace, value_to_string) and
 * text_builder_reserve — plus split's counted output: three review rounds
 * each found one more uncharged output-proportional builtin (concat; then
 * join/str_replace; then text_builder/split, the latter reachable from
 * iLambdaAi's generation vocabulary and aborting the grader), which is the
 * whack-a-mole signature that says charge the allocator, not the callers.
 * The Value-TREE/list output class (json_decode, json_build, scan_ints/
 * scan_tokens/scan_int_tokens, tokenize_ids/_with_names) is charged at ITS
 * chokepoints too: list_append/make_list growth and dict growth in
 * eigenscript.c — a 100 KB JSON const amplified ~40x into an uncharged tree
 * before that landed. The matmul waiver was REMOVED: "inputs charged" is
 * false for an outer product (two 3000-element inputs -> a 9M-element
 * output), so the buffer allocators (make_shaped_buffer / make_buffer_like
 * in builtins_tensor.c) now charge like every other class, as do the two
 * raw-xcalloc buffer producers buf_from_list and reshape. Still exempt, with
 * reason: zeros_like (mirrors an already-charged input).
 * The pure string transforms (str_lower/str_upper/trim/
 * substr/str_from_bytes) were the last exempt class: "output <= an
 * already-charged argument" was true PER CALL and false across a loop with a
 * reused input (50 uncharged ~20MB copies of one charged input). #965 closed
 * them at the make_str chokepoint: the copying constructor charges its
 * payload, and producers whose bytes were already charged upstream (the ADD
 * concat above, join/split/str_replace/text_builder_to_string's explicit
 * charges, and the strbuf consumers — json_encode/json_build/json_path/
 * json_decode/regex_replace/value_to_string, charged at strbuf_reserve
 * growth PLUS the payload shortfall strbuf_finish charges at the ownership
 * transfer, so results that never grew past the uncharged initial capacity
 * are covered too) wrap with make_str_owned, the
 * ownership-taking constructor that presumes producer accounting, so no
 * payload is charged twice. OP_SLICE_GET's raw string and buffer copies charge
 * their retained payload before allocation, then transfer ownership through
 * make_str_owned. Host-only raw readers remain outside the armed sandbox
 * allowlist; env name interning is likewise uncharged and permanent (#964). */
int sandbox_charge(size_t bytes) {
    /* strbuf/text_builder/list growth are general utilities used far outside
     * the VM — the standalone `--fmt` formatter, the LSP, the lexer, and any
     * pre-state-init path run with eigs_current == NULL. g_sandbox_active
     * dereferences eigs_current, so guard it here: with no state there is no
     * armed budget, and the allocation is allowed. (Without this, the strbuf
     * charge chokepoint NULL-derefs and SIGSEGVs the formatter — a release
     * crash ASan's differently-initialised state happened to mask, 2026-08-18.) */
    if (!eigs_current) return 1;
    if (!g_sandbox_active || g_sandbox_byte_max == 0) return 1;
    /* Overflow-safe: g_sandbox_bytes_used <= g_sandbox_byte_max is an invariant
     * (we never commit a charge that breaks it), so the subtraction can't wrap. */
    if (bytes > g_sandbox_byte_max - g_sandbox_bytes_used) {
        rt_error(EK_SANDBOX, 0, "sandbox memory budget exceeded (used %zu + %zu > %zu bytes)",
                      g_sandbox_bytes_used, bytes, g_sandbox_byte_max);
        return 0;
    }
    g_sandbox_bytes_used += bytes;
    return 1;
}

/* A module environment is the only environment chain rooted at the sealed
 * builtin layer. Nested function/loop environments retain that ancestry, so
 * this one predicate keeps VM, JIT and OSR diagnostics identical (#2180). */
static const char *vm_missing_module(Env *env, EigsChunk *chunk) {
    for (Env *e = env; e; e = e->parent) {
        if (e == g_builtin_env)
            return chunk->src ? chunk->src->file : chunk->name;
    }
    return NULL;
}

/* JIT Stage 4k: out-of-line helper for OP_GET_NAME.
 *
 * Mirrors CASE(GET_NAME) below exactly — IC fast path then chain-walk
 * slow path with IC populate. Lives in vm.c so it can reach static
 * `g_vm` and the inline `vm_push_slot`. The JIT emits a 6-instruction
 * call site (sp sync + arg setup + aligned call + sp reload) instead
 * of trying to emit ~80 bytes of IC-walk-and-incref inline. The IC
 * itself still does its job — the helper just front-ends it. */
void jit_helper_get_name(EigsChunk *chunk, int idx) {
    EnvIC *ic = &chunk->env_ic[idx];
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *start = frame->env;
    if (__builtin_expect(ic->starting_env == start &&
                         ic->starting_ver == start->binding_version, 1)) {
        Env *target = ic->walk_depth ? start->parent : start;
        if (__builtin_expect(target && target->binding_version == ic->target_ver, 1)) {
            EigsSlot s = target->values[ic->slot_idx];
            slot_incref(s);
            vm_push_slot(s);
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT(01);
#endif
            return;
        }
    }
    const char *name = chunk->const_interns[idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
    if (h == 0) {
        h = env_hash_name(name);
        if (chunk->const_hashes) chunk->const_hashes[idx] = h;
    }
    int slot_idx, depth;
    EigsSlot s;
    /* #1171: counted inside the hold, exactly as CASE(GET_NAME). */
    Env *target = env_resolve_chain_ref(start, name, h, &slot_idx, &depth, &s);
    if (!target) {
        eigs_raise_missing_name(name, g_vm.current_line,
                                vm_missing_module(frame->env, chunk));
        vm_push_slot(slot_null());
        return;
    }
    /* #1171: a thunk entered before the first spawn keeps running after it,
     * so its helpers must not refill a cache under MT any more than the
     * interpreter does (#297): a filled entry is read with no lock. */
    if (!g_vm_multithreaded && depth <= 1) {
        ic->starting_env = start;
        ic->starting_ver = start->binding_version;
        ic->target_ver   = target->binding_version;
        ic->slot_idx     = slot_idx;
        ic->walk_depth   = (uint8_t)depth;
    }
    vm_push_slot(s);
}

/* JIT Stage 4x: out-of-line helpers for the SET name family. These are
 * the interpreter cases verbatim (trace hook, EnvIC fast path, resolve/
 * create slow path) against g_vm state. None of them touch the value
 * stack — the assigned value stays on TOS for the following OP_POP —
 * and none can raise, so the emitter needs no bail or flag handling.
 * These were the wall between per-fragment thunks and whole-loop
 * native coverage: every `x is ...` statement at module scope or on a
 * captured/interrogated name runs one. */
/* #959: where a NEW binding is created when `is` finds the name nowhere.
 *
 * `is` is defined as outward-mutable: it updates an enclosing binding if one
 * exists, and otherwise creates one — `local` is the opt-in for an inner
 * binding. Creating it in the STARTING env broke that inside a `for` body,
 * because the starting env is the per-iteration loop env, so the binding died
 * with the iteration. `if` and `loop while` create no env, so their
 * first-bindings already land in the enclosing scope; `for` was the sole
 * outlier, and ouroboros had to demote a passing parity program to a
 * must-reject canary when it changed under a pin bump.
 *
 * Walking past loop envs restores the documented rule. Nested loops walk
 * through all of them to the nearest real scope, which matches how nested
 * `if` blocks already behave. `local` is unaffected: it compiles to
 * OP_SET_NAME_LOCAL, a different opcode that never reaches here. */
static Env *env_binding_home(Env *start) {
    Env *e = start;
    while (e->is_loop_env && e->parent) e = e->parent;
    return e;
}

/* #1388: the builtin layer is SEALED against outward `is`. A plain store
 * whose name resolves there (module code reaches the layer; the host's own
 * chain never does, its globals hold their own copies) answers "not found",
 * so the caller creates the binding at env_binding_home instead -- a shadow
 * in the writer's scope. Mutating the layer would rebind the builtin for
 * every module in the state. The inline caches are only populated from this
 * function's result, so they can never point into the layer either. */
static inline Env *env_resolve_store(Env *start, const char *name, uint32_t h,
                                     int *slot_idx, int *depth) {
    Env *t = env_resolve_chain(start, name, h, slot_idx, depth);
    return (t && t == g_builtin_env) ? NULL : t;
}

/* #1063/#2016: the ONE implementation of "store TOS into fn-local slot", shared by
 * CASE(SET_LOCAL) and the JIT's out-of-line path (jit_helper_set_local), so
 * the two can never disagree. The in-place branch is load-bearing beyond
 * speed: g_last_observer may alias the exclusive VAL_FLOAT being overwritten,
 * and a swap+decref would free it under the observer. A parameter arrives
 * with assign_counts=1; every user SET_LOCAL advances that same counter, just
 * as a name store does. Runtime bookkeeping stores pass count_assignment=0. */
static inline __attribute__((always_inline)) void vm_store_local_slot(Env *e, int slot, EigsSlot tos,
                                       int count_assignment) {
    if (slot_is_f64(tos)) {
        EigsSlot ex_s = e->values[slot];
        if (slot_is_heap(ex_s)) {
            Value *existing = slot_as_ptr(ex_s);
            if (existing && existing->type == VAL_FLOAT &&
                existing->refcount == 1) {
                VAL_F64_RAW(existing) = SLOT_F64_RAW(tos);
                if (count_assignment && e->assign_counts)
                    e->assign_counts[slot]++;
                return;
            }
        }
    }
    slot_incref(tos);
    slot_decref(e->values[slot]);
    e->values[slot] = tos;
    if (count_assignment && e->assign_counts) e->assign_counts[slot]++;
}

/* #1063: record a slot write on the prev/history tape. The table is keyed by
 * POINTER identity and a query presents chunk->const_interns[idx]; local_names
 * is interned at chunk build (compiler.c) so the two keys coincide -- a
 * strdup'd copy here recorded history no `prev of` could ever present, and an
 * interrogated parameter rebound twice answered null. */
static inline void vm_trace_local_slot(const EigsChunk *chunk, uint16_t slot) {
    if (slot >= (uint16_t)chunk->local_count || !chunk->local_names) return;
    /* Only a slot whose name THIS chunk interrogates records (local_traced);
     * a same-named local in another function must not rewrite the caller's
     * history through the name-keyed table. */
    if (chunk->local_traced && !chunk->local_traced[slot]) {
        /* Still an A record on the tape (the DAP stepper and replay consumers
         * see every assignment, as they did before #1063); just no history. */
        trace_assign_tape_only(chunk->local_names[slot], g_vm.stack[g_vm.sp - 1]);
        return;
    }
    vm_trace_assign(chunk, chunk->local_names[slot], g_vm.stack[g_vm.sp - 1]);
}

/* #1063: the JIT's SET_LOCAL slow path, taken when g_trace_hist is armed --
 * the inline fast path cannot record history, and before this helper existed
 * an interrogated parameter's slot writes silently stopped reaching the tape
 * the moment OSR compiled its loop (prev of t == 4999 at the 5000-iteration
 * threshold, 199999 interpreted). Mirrors CASE(SET_LOCAL) through the shared
 * store; the scan already refuses slot >= local_count, so no error arm. */
void jit_helper_set_local(EigsChunk *chunk, int slot) {
    vm_trace_local_slot(chunk, (uint16_t)slot);
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *e = frame->fn_env;
    if ((int)slot < e->count)
        vm_store_local_slot(e, slot, g_vm.stack[g_vm.sp - 1], 1);
}

void jit_helper_set_name(EigsChunk *chunk, int idx) {
    if (__builtin_expect(g_trace_hist, 0)) {
        vm_trace_assign(chunk, chunk->const_interns[idx], g_vm.stack[g_vm.sp - 1]);
    }
    EnvIC *ic = &chunk->env_ic[idx];
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *start = frame->env;
    EigsSlot s = g_vm.stack[g_vm.sp - 1];
    if (__builtin_expect(ic->starting_env == start &&
                         ic->starting_ver == start->binding_version, 1)) {
        Env *target = ic->walk_depth ? start->parent : start;
        /* GET_NAME and SET_NAME share this per-name IC.  A preceding load can
         * therefore leave a valid cache entry for the sealed builtin layer;
         * never let a store consume that entry. */
        if (__builtin_expect(target && target != g_builtin_env &&
                             target->binding_version == ic->target_ver, 1)) {
            env_store_slot(target, ic->slot_idx, s);   /* + assign_counts */
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT(02);
#endif
            return;
        }
    }
    const char *name = chunk->const_interns[idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
    if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
    int slot_idx, depth;
    Env *target = env_resolve_store(start, name, h, &slot_idx, &depth);
    if (target) {
        env_store_slot(target, slot_idx, s);   /* + assign_counts */
        if (!g_vm_multithreaded && depth <= 1) {   /* #1171: as jit_helper_get_name */
            ic->starting_env = start;
            ic->starting_ver = start->binding_version;
            ic->target_ver   = target->binding_version;
            ic->slot_idx     = slot_idx;
            ic->walk_depth   = (uint8_t)depth;
        }
        return;
    }
    env_set_local_pre_interned_slot(env_binding_home(start), name, chunk->intern_tbl, h, s);
    /* Resolver outputs are initialized only on a successful lookup. */
    Env *t2 = env_resolve_chain(start, name, h, &slot_idx, &depth);
    if (!g_vm_multithreaded && t2 && t2 == start) {   /* #1171 */
        ic->starting_env = start;
        ic->starting_ver = start->binding_version;
        ic->target_ver   = start->binding_version;
        ic->slot_idx     = slot_idx;
        ic->walk_depth   = 0;
    }
}

void jit_helper_set_name_local(EigsChunk *chunk, int idx) {
    if (__builtin_expect(g_trace_hist, 0)) {
        vm_trace_assign(chunk, chunk->const_interns[idx], g_vm.stack[g_vm.sp - 1]);
    }
    EnvIC *ic = &chunk->env_ic[idx];
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *start = frame->env;
    EigsSlot s = g_vm.stack[g_vm.sp - 1];
    if (__builtin_expect(ic->starting_env == start &&
                         ic->starting_ver == start->binding_version &&
                         ic->walk_depth == 0 &&
                         ic->target_ver == start->binding_version, 1)) {
        env_store_slot(start, ic->slot_idx, s);   /* + assign_counts */
#ifdef EIGS_IC_HITCOUNT
        EIGS_IC_HIT(03);
#endif
        return;
    }
    const char *name = chunk->const_interns[idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
    if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
    env_set_local_pre_interned_slot(start, name, chunk->intern_tbl, h, s);
    int slot_idx, depth;
    Env *target = env_resolve_chain(start, name, h, &slot_idx, &depth);
    if (!g_vm_multithreaded && target && target == start) {   /* #1171 */
        ic->starting_env = start;
        ic->starting_ver = start->binding_version;
        ic->target_ver   = start->binding_version;
        ic->slot_idx     = slot_idx;
        ic->walk_depth   = 0;
    }
}

/* Imported entry chunks must respect explicit locals in active loop envs,
 * while never writing through the module boundary into the importer. Compute
 * this before consulting the IC: a newly introduced nearer binding must beat
 * a previously cached module target. Function chunks keep their pinned target.
 * Shared by the interpreter and JIT; the borrowed env needs no ownership edge. */
static Env *fn_name_write_target(EigsChunk *chunk, CallFrame *frame, int idx) {
    Env *home = frame->fn_env;
    if (chunk->module_scope_writes && frame->env != home) {
        const char *name = chunk->const_interns[idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
        if (!h) h = env_hash_name(name);
        int slot_idx, depth;
        Env *found = env_resolve_chain(frame->env, name, h, &slot_idx, &depth);
        for (Env *e = frame->env; e && e != home; e = e->parent)
            if (e == found) return e;
    }
    return home;
}

void jit_helper_set_fn_name_local(EigsChunk *chunk, int idx) {
    if (__builtin_expect(g_trace_hist, 0)) {
        vm_trace_assign(chunk, chunk->const_interns[idx], g_vm.stack[g_vm.sp - 1]);
    }
    EnvIC *ic = &chunk->env_ic[idx];
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *target = fn_name_write_target(chunk, frame, idx);
    EigsSlot s = g_vm.stack[g_vm.sp - 1];
    if (__builtin_expect(ic->starting_env == target &&
                         ic->starting_ver == target->binding_version &&
                         ic->walk_depth == 0 &&
                         ic->target_ver == target->binding_version, 1)) {
        env_store_slot(target, ic->slot_idx, s);   /* + assign_counts */
#ifdef EIGS_IC_HITCOUNT
        EIGS_IC_HIT(04);
#endif
        return;
    }
    const char *name = chunk->const_interns[idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
    if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
    env_set_local_pre_interned_slot(target, name, chunk->intern_tbl, h, s);
    int slot_idx, depth;
    Env *resolved = env_resolve_chain(target, name, h, &slot_idx, &depth);
    if (!g_vm_multithreaded && resolved && resolved == target) {   /* #1171 */
        ic->starting_env = target;
        ic->starting_ver = target->binding_version;
        ic->target_ver   = target->binding_version;
        ic->slot_idx     = slot_idx;
        ic->walk_depth   = 0;
    }
}

/* JIT Stage 4l: out-of-line helper for OP_LOCAL_IDX_GET.
 *
 * Mirrors CASE(LOCAL_IDX_GET) below — buffer / list / string indexing
 * with the same error semantics so try/catch behavior is preserved.
 * No chunk pointer required (unlike GET_NAME): the slot is enough to
 * reach fn_env via g_vm.frames[]. */
int jit_helper_local_idx_get(int slot, int idx) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *e = frame->fn_env;
    Value *target = vm_local_lift(e, (uint16_t)slot);
    if (target) {
        int i = idx;
        if (target->type == VAL_BUFFER) {
            if (i < target->data.buffer.count) {
                vm_push_slot(slot_from_f64(buffer_read_f64(target, i)));
            } else {
                rt_error(EK_INDEX, g_vm.current_line,
                    "buffer index %d out of range (length %d)",
                    i, target->data.buffer.count);
                vm_push_slot(slot_null());
            }
            return g_has_error;
        }
        if (target->type == VAL_LIST) {
            if (i < target->data.list.count) {
                EigsSlot item = slot_read_owned(list_slot(target, i));
                vm_push_slot(item);
            } else {
                rt_error(EK_INDEX, g_vm.current_line,
                    "index %d out of range (list length %d)",
                    i, target->data.list.count);
                vm_push_slot(slot_null());
            }
            return g_has_error;
        }
        if (target->type == VAL_STR) {
            int len = (int)val_str_len(target);
            if (i < len) {
                char buf[2] = { target->data.str[i], 0 };
                vm_push(make_str_len(buf, 1));
            } else {
                rt_error(EK_INDEX, g_vm.current_line,
                    "string index %d out of range (length %d)",
                    i, len);
                vm_push_slot(slot_null());
            }
            return g_has_error;
        }
        {
            rt_error(EK_TYPE, g_vm.current_line,
                "cannot index %s", val_type_name(target->type));
        }
    } else if (vm_local_is_null(e, (uint16_t)slot)) {
        rt_error(EK_TYPE, g_vm.current_line, "cannot index null");
    }
    vm_push_slot(slot_null());
    return g_has_error;
}

/* JIT Stage 4m: out-of-line helper for OP_LOCAL_DOT_GET.
 *
 * Mirrors CASE(LOCAL_DOT_GET) — looks up local[slot], dict-gets the
 * named field, pushes via immediate-num peephole when possible. Needs
 * chunk for const_interns / const_hashes (same as GET_NAME). */
int jit_helper_local_dot_get(EigsChunk *chunk, int slot, int name_idx) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *e = frame->fn_env;
    Value *target = vm_local_lift(e, (uint16_t)slot);
    if (target && target->type == VAL_DICT) {
        const char *key = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) {
            h = env_hash_name(key);
            if (chunk->const_hashes) chunk->const_hashes[name_idx] = h;
        }
        EigsSlot v = slot_read_owned(vm_dict_slot_cached(target, key, h));
        vm_push_slot(v);
#ifdef EIGS_IC_HITCOUNT
        EIGS_IC_HIT_IF_LAST(17);
#endif
        return g_has_error;
    }
    if (target) {
        const char *key = chunk->const_interns[name_idx];
        rt_error(EK_TYPE, g_vm.current_line,
            "cannot access field '%s' on %s",
            key, val_type_name(target->type));
    } else if (vm_local_is_null(e, (uint16_t)slot)) {
        const char *key = chunk->const_interns[name_idx];
        rt_error(EK_TYPE, g_vm.current_line,
            "cannot access field '%s' on null", key);
    }
    vm_push_slot(slot_null());
    return g_has_error;
}

/* JIT Stage 4v: out-of-line helper for OP_LOCAL_IDX_DOT_GET — the #1
 * DMG bailout at 48% of stops, dominating reads of ctx[0].a, ctx[1].pc,
 * etc. on every CPU step. Mirrors CASE(LOCAL_IDX_DOT_GET) in vm.c:
 * push one slot, no sp args needed (helper reads frame from g_vm).
 *
 * On any non-VAL_LIST target or out-of-range index, pushes slot_null()
 * (after runtime_error for the type errors) to match interpreter
 * semantics. The JIT site does not need to sync/reload sp around the
 * call — helper drives g_vm.sp directly via vm_push_*. */
int jit_helper_local_idx_dot_get(EigsChunk *chunk, int slot,
                                 int list_idx, int name_idx) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *e = frame->fn_env;
    Value *target = vm_local_lift(e, (uint16_t)slot);
    int i = list_idx;
    if (target && target->type == VAL_LIST) {
        if (i < target->data.list.count) {
            EIGS_VIEW(dict_view);
            Value *dict = list_get_view(target, i, &dict_view);
            if (dict && dict->type == VAL_DICT) {
                const char *key = chunk->const_interns[name_idx];
                uint32_t h = chunk->const_hashes
                                ? chunk->const_hashes[name_idx] : 0;
                if (h == 0) {
                    h = env_hash_name(key);
                    if (chunk->const_hashes)
                        chunk->const_hashes[name_idx] = h;
                }
                EigsSlot v = slot_read_value(vm_dict_slot_cached(dict, key, h));
                if (!slot_is_null(v)) {
                    slot_incref(v);
                    vm_push_slot(v);
#ifdef EIGS_IC_HITCOUNT
                    EIGS_IC_HIT_IF_LAST(18);
#endif
                    return g_has_error;
                }
            } else if (dict) {
                const char *key = chunk->const_interns[name_idx];
                rt_error(EK_TYPE, g_vm.current_line,
                    "cannot access field '%s' on %s",
                    key, val_type_name(dict->type));
            }
        } else {
            rt_error(EK_INDEX, g_vm.current_line,
                "index %d out of range (list length %d)",
                i, target->data.list.count);
        }
    } else if (target) {
        rt_error(EK_TYPE, g_vm.current_line,
            "cannot index %s", val_type_name(target->type));
    } else if (vm_local_is_null(e, (uint16_t)slot)) {
        rt_error(EK_TYPE, g_vm.current_line, "cannot index null");
    }
    vm_push_slot(slot_null());
    return g_has_error;
}

/* JIT Stage 4q-f: out-of-line helper for OP_DOT_GET.
 *
 * Mirrors CASE(DOT_GET): pops target from g_vm.stack (sp -= 1),
 * pushes target.name (sp += 1) — net sp change zero. Reads chunk for
 * const_interns / const_hashes (lazy hash fill matches the
 * interpreter). The JIT site must sync %ecx → g_vm.sp before the call
 * and reload after; sp is unchanged on return but reload keeps the
 * cache honest in case the helper internals ever change. */
/* Stage 5g: out-of-line helper for OP_DOT_SET. Mirrors CASE(DOT_SET):
 * pops value and target, dict-sets the field, pushes the value back
 * (net sp -1). Non-dict targets raise via runtime_error and the
 * dispatch loop's CHECK_ERROR picks it up after the thunk returns.
 * This was the last unsupported op in bench_dmg_shape's main loop
 * (`ctx.cycles is ...` / `ctx.pc is ...` on a GET_NAME'd dict). */
void jit_helper_dot_set(EigsChunk *chunk, int name_idx) {
    const char *key = chunk->const_interns[name_idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
    if (h == 0) {
        h = env_hash_name(key);
        if (chunk->const_hashes) chunk->const_hashes[name_idx] = h;
    }
    /* Slot fast path (mirrors CASE(LOCAL_DOT_SET)): an immediate-num
     * write into an exclusive untracked num field mutates in place —
     * no make_float, no refcount churn. Was 2 make_float + 1.5 free_value
     * per DMG step via the vm_pop materialization below. */
    EigsSlot val_s = g_vm.stack[g_vm.sp - 1];
    EigsSlot tgt_s = g_vm.stack[g_vm.sp - 2];
    if (slot_is_f64(val_s) && slot_is_ptr(tgt_s)) {
        Value *target = slot_as_ptr(tgt_s);
        if (target->type == VAL_DICT &&
            dict_set_cached_immediate(target, key, h, SLOT_F64_RAW(val_s))) {
            /* Same net stack effect as the slow path: pop val + target,
             * push val (val is immediate — no refcount sides). */
            g_vm.sp -= 1;
            g_vm.stack[g_vm.sp - 1] = val_s;
            slot_decref(tgt_s);
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT_IF_LAST(20);
#endif
            return;
        }
    }
    Value *val = vm_pop(); Value *target = vm_pop();
    if (target->type == VAL_DICT)
        dict_set_cached(target, key, h, val);
    else if (target->type != VAL_NULL)
        rt_error(EK_TYPE, g_vm.current_line, "cannot set field '%s' on %s",
            key, val_type_name(target->type));
    val_decref(target);
    val_incref(val);
    vm_push(val);
    val_decref(val);
}

void jit_helper_dot_get(EigsChunk *chunk, int name_idx) {
    const char *key = chunk->const_interns[name_idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
    if (h == 0) {
        h = env_hash_name(key);
        if (chunk->const_hashes) chunk->const_hashes[name_idx] = h;
    }
    Value *target = vm_pop();
    if (target->type == VAL_DICT) {
        EigsSlot v = slot_read_value(vm_dict_slot_cached(target, key, h));
        if (!slot_is_null(v)) {
            slot_incref(v);
            val_decref(target);
            vm_push_slot(v);
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT_IF_LAST(19);
#endif
            return;
        }
    } else {
        rt_error(EK_TYPE, g_vm.current_line,
            "cannot access field '%s' on %s",
            key, val_type_name(target->type));
    }
    val_decref(target);
    vm_push_slot(slot_null());
}

/* JIT Stage 4q-d: out-of-line helper for OP_LOCAL_DOT_SET.
 *
 * Mirrors CASE(LOCAL_DOT_SET): local[slot].name = TOS, with TOS
 * remaining on the stack (the next OP_POP clears it). The immediate-
 * num fast path uses dict_set_cached_immediate to skip materialization.
 *
 * Helper reads g_vm.stack[g_vm.sp - 1] but does NOT change sp — the
 * JIT emitter must sync %ecx → g_vm.sp before the call but does not
 * need to reload after. */
void jit_helper_local_dot_set(EigsChunk *chunk, int slot, int name_idx) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *e = frame->fn_env;
    Value *target = vm_local_lift(e, (uint16_t)slot);
    if (target && target->type == VAL_DICT) {
        const char *key = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) {
            h = env_hash_name(key);
            if (chunk->const_hashes) chunk->const_hashes[name_idx] = h;
        }
        EigsSlot tos = g_vm.stack[g_vm.sp - 1];
        if (slot_is_f64(tos) &&
            dict_set_cached_immediate(target, key, h, SLOT_F64_RAW(tos))) {
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT_IF_LAST(21);
#endif
            return;
        }
        Value *val = vm_slot_lift(g_vm.sp - 1);
        dict_set_cached(target, key, h, val);
        return;
    }
    if (target && target->type != VAL_NULL) {
        const char *key = chunk->const_interns[name_idx];
        rt_error(EK_TYPE, g_vm.current_line, "cannot set field '%s' on %s",
            key, val_type_name(target->type));
    }
}

/* JIT Stage 4o: out-of-line helpers for OP_OBSERVE_ASSIGN /
 * OP_OBSERVE_ASSIGN_LOCAL. Both mirror their CASE bodies below: read
 * (and possibly promote) g_vm.stack[g_vm.sp - 1], wire observer history
 * from the prior binding, set g_last_observer.
 *
 * Helpers do not push or pop — sp count is unchanged across the call.
 * They DO mutate the top slot when promoting an immediate-num to a
 * tracked Value, so the JIT emitter must sync %ecx → g_vm.sp before
 * the call (the helper reads g_vm.stack[g_vm.sp - 1]). After return
 * the JIT scanner sets last_push_immediate = 0 to mark the slot as
 * possibly-pointer for subsequent peepholes.
 *
 * No runtime_error paths — these helpers never set g_vm.had_error. */
void jit_helper_observe_assign(EigsChunk *chunk, int name_idx) {
    /* #262 Phase-3/E — slot model: a name binding is observed by the
     * OBSERVE_NAME_POST that runs after its SET (when the slot is live), so this
     * pre-SET name hook does nothing. Kept as a no-op because the JIT emitter
     * still emits a call for OP_OBSERVE_ASSIGN. */
    (void)chunk; (void)name_idx;
}

/* Numeric `unobserved:` assignments keep their original slot through the
 * shared recorder, including the exact-int step flag. Shared bindings fold
 * through the public helper under #607. */
/* #1637: the observer sees a bool binding through its immortal singleton
 * (entropy: false 0.0, true 1.0 — compute_entropy's VAL_BOOL band). Callers
 * test obs_slot_observable first: a heap pointer or a bool. Null is the only
 * value still not observed. */
/* Every caller routes numeric slots to the numeric channel first. An SMI
 * reaching this non-numeric classifier would otherwise be silently lost. */
static inline int obs_slot_observable(EigsSlot s) {
    if (slot_is_ptr(s) || slot_is_bool(s)) return 1;
    if (slot_is_null(s) || slot_is_f64(s)) return 0;
    eigs_slot_refuse("obs_slot_observable", s);
}
static inline Value *obs_slot_value(EigsSlot s) {
    return slot_is_bool(s) ? make_bool(slot_as_bool(s)) : slot_as_ptr(s);
}

static inline void jit_sample_num_gated(Env *e, int slot, EigsSlot value) {
    if (__builtin_expect(g_vm_multithreaded, 0) && e->mt_shared) {
        observer_slot_sample_numeric_gated(e, slot, value);
        return;
    }
    ObserverSlot *s = env_obs_slot(e, slot);
    if (!s) {
        observer_slot_sample_numeric_gated(e, slot, value);
        return;
    }
    observer_slot_record_num(s, value);
    s->used = 1;
}

void jit_helper_observe_assign_local(int slot) {
    eigs_obs_count_call();   /* #972: entered — the emitter's inline gate test
                              * is what keeps this at 0 for a read-free program */
    /* #972: the gate first, before the slot is even resolved — mirrors the
     * CASE body. The emitter inlines the same test ahead of the call, so this
     * runs only with the gate open (or when the helper is reached some other
     * way); kept so the helper is correct on its own. */
    if (!eigs_obs_gate_open()) return;
    /* #262 Phase-3/E — slot model: observe the persistent (fn_env, slot)
     * trajectory directly from TOS. No promotion, no Value-side state, no window
     * migration (the slot persists across assigns). */
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    EigsSlot s = g_vm.stack[g_vm.sp - 1];
    Env *e = frame->fn_env;
    if (g_unobserved_depth != 0) {
        /* #1049: elided — value-window sample only (mirrors the CASE body). */
        if (observer_slot_is_numeric(s))  jit_sample_num_gated(e, slot, s);
        else if (obs_slot_observable(s)) observer_slot_sample_gated(e, slot, obs_slot_value(s));
        return;
    }
    if (observer_slot_is_numeric(s)) {
        observer_slot_update_numeric(e, slot, s);
        g_last_obs_slot_env = e; g_last_obs_slot_idx = slot;
    } else if (obs_slot_observable(s)) {
        observer_slot_update(e, slot, obs_slot_value(s));
        g_last_obs_slot_env = e; g_last_obs_slot_idx = slot;
    }
}

/* #262 Phase-3 C.2: JIT helpers for the slot-keyed observer ops, so observer
 * loops still JIT-compile under the default slot model. Mirror the interpreter
 * CASE bodies. Stack contract matches the OBSERVE_ASSIGN helpers: the emitter
 * syncs %ecx->g_vm.sp before the call and reloads after, so a helper that
 * vm_push()es a result is reflected in the reloaded sp cache. */

/* OP_REPORT_SLOT [slot] — pushes the band string for a local binding. A local
 * slot always exists in the frame, so no chunk and no error path. */
void jit_helper_report_slot(int slot) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *e = frame->fn_env;
    Value *result;
    if (vm_slot_value_opaque(e, (int)slot)) {
        result = make_str("opaque");       /* #708 — mirrors CASE(REPORT_SLOT) */
    } else {
        vm_slot_query_lock(e, (int)slot);
        const ObserverSlot *os_r = env_obs_slot(e, (int)slot);
        if (os_r && os_r->used) {
            ObserverSlot q = vm_slot_query_view_locked(e, (int)slot, os_r);
            result = make_str(observer_slot_report(&q));
        } else {
            result = make_str("equilibrium"); /* no recorded trajectory */
        }
        env_dump_unlock(e);
    }
    vm_push(result);
}

/* OP_OBSERVE_NAME_POST [name_idx] — observe a name binding's slot from TOS
 * after its SET. Peeks TOS; no stack change. Mirrors CASE(OBSERVE_NAME_POST). */
void jit_helper_observe_name_post(EigsChunk *chunk, int name_idx) {
    eigs_obs_count_call();   /* #972 — see jit_helper_observe_assign_local */
    /* #972: gate closed -> nothing to record, so skip the name resolution and
     * the slot lookup entirely (they were the measured residual: a read-free
     * program resolved every assigned name only to return at the helper's
     * gate test). #1049: inside `unobserved:` the name is still resolved when
     * the gate IS open, so the elided assignment's sample reaches the value
     * window; only the non-numeric update and bare alias are skipped. */
    if (!eigs_obs_gate_open()) return;
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    EigsSlot s = g_vm.stack[g_vm.sp - 1];
    /* #262 Phase-3 D: TOS may be an immediate num (the default path no longer
     * promotes observed names to tracked Values) or a heap value — observe the
     * slot from whichever (#1637: a bool too). Skip null. */
    int isnum = observer_slot_is_numeric(s);   /* #1758: a float or an int */
    if (!isnum && !obs_slot_observable(s)) return;
    const char *name = chunk->const_interns[name_idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
    if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
    int oidx = -1, odepth = 0;
    Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
    if (oe && oidx >= 0 && g_unobserved_depth != 0) {
        if (isnum) observer_slot_sample_numeric_gated(oe, oidx, s);
        else       observer_slot_sample_gated(oe, oidx, obs_slot_value(s));
        /* Elided samples update numeric state, never trace history (R31-2). */
        return;
    }
    if (oe && oidx >= 0) {
        if (isnum) observer_slot_update_numeric(oe, oidx, s);
        else observer_slot_update(oe, oidx, obs_slot_value(s));
        g_last_obs_slot_env = oe;
        g_last_obs_slot_idx = oidx;
        /* #262 Phase-3 D2: slot-source the temporal snapshot — mirror of the
         * interpreter CASE(OBSERVE_NAME_POST). */
        if (__builtin_expect(g_trace_obs_hist, 0)) {
            env_dump_lock(oe);
            const ObserverSlot *os = env_obs_slot(oe, oidx);
            if (os) trace_record_obs(name, observer_slot_snapshot(os));
            env_dump_unlock(oe);
        }
    }
}

/* JIT Stage 4q-a: out-of-line helper for OP_ITER_NEXT.
 *
 * Mirrors CASE(ITER_NEXT) in vm_run, but without ip mutation — returns
 * 1 if the iterator is exhausted (no element pushed), 0 if it pushed
 * the next element, or 2 if that read raised. The raising path completes
 * the same stack/index work as CASE(ITER_NEXT), then the emitted caller
 * exits to CHECK_ERROR before executing the loop body or exit target.
 *
 * NOTE: NUM_REUSE check inlined here (the macro is defined further
 * down in this TU). */
int jit_helper_iter_next(void) {
    EigsSlot state_slot = g_vm.stack[g_vm.sp - 1];
    if (!slot_is_ptr(state_slot)) return 1;
    Value *state = slot_as_ptr(state_slot);
    if (!state || state->type != VAL_LIST || state->data.list.count < 2)
        return 1;
    /* Iterables are reference values; a numeric facade cannot be iterable. */
    Value *iterable = list_get_ref(state, 0);
    int idx;
    if (!vm_iter_index(list_slot(state, 1), &idx)) return 1;
    if (!iterable) return 1;
    int len = 0;
    if (iterable->type == VAL_LIST)        len = iterable->data.list.count;
    else if (iterable->type == VAL_BUFFER) len = iterable->data.buffer.count;
    else                                   return 1;
    /* #491: cap by the entry-time snapshot (items[2]) — see make_iter_state.
     * Mirrors CASE(ITER_NEXT). */
    if (state->data.list.count >= 3) {
        len = vm_iter_limit(list_slot(state, 2), len);
    }
    if ((unsigned)idx >= (unsigned)len) return 1;
    EigsSlot elem;
    if (iterable->type == VAL_BUFFER) {
        elem = slot_from_f64(buffer_read_f64(iterable, idx));
    } else {
        elem = slot_read_owned(list_slot(iterable, idx));
    }
    /* S9-K1-C: valid C-int positions and idx+1 fit in an SMI. Reuse the
     * immediate slot in place. The raw-state fallback also stores a
     * known canonical SMI and releases the replaced slot; it needs no
     * generic storage normalization (which inhibits unrelated inlining). */
    if (slot_is_smi(list_slot(state, 1)))
        list_bump_smi(state, 1);
    else
        list_set_int(state, 1, (int64_t)idx + 1);
    vm_push_slot(elem);
    return g_has_error ? 2 : 0;
}

/* 0.13.0: resolve negative index against len, then bounds-check.
 * On success, *i is rewritten to the absolute position; on failure
 * *i is left at the original value so error messages report what
 * the user wrote (a[-5] on len 3 says "-5 out of range", not "-2").
 * Negative resolution happens before the bounds check, matching
 * LANGUAGE_CONTRACT.md. */
static inline int vm_index_resolve(int *i, int len) {
    int r = (*i < 0) ? *i + len : *i;
    if (r < 0 || r >= len) return 0;
    *i = r;
    return 1;
}

/* ---- #366: frameless leaf-accessor calls ----
 *
 * A chunk flagged leaf_accessor (chunk_scan_leaf_accessor, chunk.c) is a
 * single pure expression over its params. An exactly-fed call can run it
 * here against the caller's stack: params ARE the arg slots, so there is
 * no env to take/rebind/park, no frame push, no chunk refcount traffic,
 * and no dispatch in/out of the callee — the measured ~200ns/call CALL
 * round-trip drops to the expression itself.
 *
 * Contract: returns 1 with args+fn popped and the result pushed (exactly
 * the generic call's stack effect), or 0 having touched NOTHING — any
 * type surprise, missing field chain, or out-of-range index bails so the
 * generic path re-executes with full semantics (identical runtime_error
 * text, lines, and null-push behavior). Every whitelisted op is side-
 * effect-free, which is what makes the bail-anytime contract sound.
 *
 * Mini-stack slots are BORROWS (no incref) — args stay live on the VM
 * stack until success, and no op here can free or mutate anything. The
 * result is increfed BEFORE the arg pops so a value borrowed from a
 * temporary argument survives (same reason as CASE(CALL)'s direct-
 * borrow heuristic). Mirrors CASE(LOCAL_DOT_GET)/CASE(INDEX_GET)/
 * ARITH_FAST semantics exactly — divergence here is a silent-wrong bug. */
static int vm_leaf_accessor_exec(EigsChunk *c, int argc) {
    EigsSlot mini[8];
    int msp = 0;
    unsigned math_flags = 0;
    const EigsSlot *args = &g_vm.stack[g_vm.sp - argc];
    uint8_t *ip = c->code;
    for (;;) {
        switch (*ip++) {
        case OP_BINARY_LINE_END:
            break;
        case OP_LINE: case OP_BINARY_LINE:
            ip += 4;   /* #630: 32-bit operand */
            break;
        case OP_CONST: {
            uint16_t idx = read_u16(ip); ip += 2;
            /* Scanner guarantees VAL_FLOAT. */
            mini[msp++] = slot_from_f64(VAL_F64_RAW(c->constants[idx]));
            break;
        }
        case OP_NUM_ZERO:
            mini[msp++] = slot_from_f64(0.0);
            break;
        case OP_NUM_ONE:
            mini[msp++] = slot_from_f64(1.0);
            break;
        case OP_GET_LOCAL: {
            uint16_t slot = read_u16(ip); ip += 2;
            mini[msp++] = args[slot];       /* borrow */
            break;
        }
        case OP_LOCAL_DOT_GET: {
            uint16_t slot = read_u16(ip); ip += 2;
            uint16_t name_idx = read_u16(ip); ip += 2;
            EigsSlot ts = args[slot];
            if (!slot_is_ptr(ts)) return 0;
            Value *target = slot_as_ptr(ts);
            if (!target || target->type != VAL_DICT) return 0;
            const char *key = c->const_interns[name_idx];
            uint32_t h = c->const_hashes[name_idx];
            if (h == 0) {
                h = env_hash_name(key);
                c->const_hashes[name_idx] = h;
            }
            EigsSlot v = slot_read_value(vm_dict_slot_cached(target, key, h));
            if (slot_is_null(v)) {
                /* Missing field is null in the interpreter too. NOTE:
                 * slot_from_value would TAKE OWNERSHIP (decref) of a
                 * null/num input — these are borrows, so wrap by hand. */
                mini[msp++] = slot_null();
            } else {
                mini[msp++] = v;    /* borrow, no incref */
            }
            break;
        }
        case OP_INDEX_GET: {
            EigsSlot idx_s = mini[--msp];
            EigsSlot tgt_s = mini[--msp];
            double idx_d;
            /* slot_f64_value: immediate OR boxed VAL_FLOAT index — a for-in
             * loop variable arrives as a heap num, same as ARITH_FAST.
             * #1758: an int index is not a float: bail, and the generic call
             * indexes with it (design 4.5; round 5 adds the SMI index). */
            if (!slot_f64_value(idx_s, &idx_d) || !slot_is_ptr(tgt_s)) return 0;
            Value *target = slot_as_ptr(tgt_s);
            int i;
            if (!vm_index_is_int(idx_d, &i)) return 0;
            if (target->type == VAL_LIST) {
                if (!vm_index_resolve(&i, target->data.list.count)) return 0;
                mini[msp++] = slot_read_value(list_slot(target, i)); /* borrow, no incref */
            } else if (target->type == VAL_BUFFER) {
                if (!vm_index_resolve(&i, target->data.buffer.count)) return 0;
                /* R1.6d-D1: this speculative evaluator has no callee frame
                 * and skips OP_LINE. Every non-finite cell must fall back
                 * before a reader can raise, so the generic call diagnoses
                 * the indexed expression with the same kind/message/line. */
                double raw = target->data.buffer.data[i];
                if (!isfinite(raw)) return 0;
                mini[msp++] = slot_from_f64(buffer_read_f64(target, i));
            } else {
                return 0;
            }
            break;
        }
        case OP_ADD: case OP_SUB: case OP_MUL: {
            double a, b;
            /* #1758: both operands must be floats. An int or mixed operation
             * bails, so the generic path computes it with the caller's line
             * (design 4.5; round 5 adds int arms whose overflow bails). */
            if (!slot_f64_value(mini[msp - 2], &a) ||
                !slot_f64_value(mini[msp - 1], &b))
                return 0;
            double r;
            switch (ip[-1]) {
            case OP_ADD: r = a + b; break;
            case OP_SUB: r = a - b; break;
            default:
                r = a * b;
                /* #1079: the same underflow rule as NUM_BINOP(MUL, ..., 1)
                 * -- this path ran `return x * y` for a leaf callee and
                 * never set the flag (`local p is x * y` in the callee took
                 * the generic path and did). Zero from two nonzero
                 * operands is underflow. Defer status until speculation
                 * succeeds, since a later opcode can still bail. */
                if (r == 0.0 && a != 0.0 && b != 0.0)
                    math_flags |= EIGS_MATH_UNDERFLOW;
                break;
            }
            /* R2.4: default IEEE leaf results use the same single writer.
             * Keep status private until RETURN: a later speculative bail
             * must publish neither flags nor errors. Strict arithmetic
             * still re-executes in the generic callee for its exact line. */
            if (!isfinite(r)) {
                if (g_strict_arithmetic) return 0;
                math_flags |= isnan(r) ? EIGS_MATH_INVALID : EIGS_MATH_OVERFLOW;
            }
            msp--;
            mini[msp - 1] = slot_from_f64(r);
            break;
        }
        case OP_RETURN: {
            g_math_flags |= math_flags;
            EigsSlot res = mini[--msp];
            slot_incref(res);
            for (int i = 0; i < argc; i++)
                slot_decref(g_vm.stack[--g_vm.sp]);
            slot_decref(g_vm.stack[--g_vm.sp]);   /* fn */
            g_vm.stack[g_vm.sp++] = res;
            return 1;
        }
        default:
            /* Unreachable: the scanner admitted only the ops above. */
            return 0;
        }
    }
}

/* Stage 4q-c: out-of-line helper for OP_INDEX_GET.
 *
 * Mirrors CASE(INDEX_GET) below: pops the index and target slots
 * (both from g_vm.stack[sp-1] / sp-2), decrements g_vm.sp by 2,
 * computes the indexed value, pushes the result (or null on error
 * after calling runtime_error to match the interpreter's behavior).
 *
 * The JIT-emitted call site syncs %ecx → g_vm.sp before the call
 * (helper reads sp), then reloads %ecx ← g_vm.sp after (helper
 * mutates sp net -1). */
/* Stage 5c: cached writer for the per-iteration __loop_iterations__
 * update. env_set_local resolves the 19-char name (hash + table walk)
 * and round-trips through make_int/val_decref on every uncached iteration.
 * Cache the resolved slot per (env, binding_version); an SMI count stays
 * an immediate overwrite plus the same assign_counts bump
 * env_set_local_hashed performs. S9-K1 (#1758) makes the published count
 * an exact int; counts beyond the SMI range use the owned-box setter.
 * binding_version moves on new-binding adds (which can realloc values[])
 * and env recycles — exactly the events that could invalidate the index.
 * Mid-loop reads see the current cumulative count, now as an exact int. */
typedef struct {
    Env     *env;
    uint64_t version;   /* #1674 round 2: 64-bit, matches Env.binding_version */
    int      slot;
} LoopIterCache;
static __thread LoopIterCache g_loop_iter_cache;

/* #1674 round 2: the env version token is 64-bit everywhere so the birth
 * counter cannot wrap within any process lifetime (uint32 wrapped at ~2^32
 * births, ~1.7h at the measured allocation rate, reopening the stale-IC ABA). These
 * three fields are compared against each other by the interpreter ICs, the
 * loop-iter cache, and the JIT-emitted sequences (which emit REX.W 64-bit
 * loads/compares of offsetof(Env, binding_version)); narrowing any one back to
 * 32 bits is a silent-wrong truncation, so pin the width at compile time. The
 * matching emitter width has runtime teeth in jit_smoke's wide-start/wide-target
 * rows. */
_Static_assert(sizeof(((Env *)0)->binding_version) == 8,
               "#1674 round 2: Env.binding_version must stay 64-bit");
_Static_assert(sizeof(((EnvIC *)0)->starting_ver) == 8 &&
               sizeof(((EnvIC *)0)->target_ver) == 8,
               "#1674 round 2: EnvIC version fields must stay 64-bit");
_Static_assert(sizeof(((LoopIterCache *)0)->version) == 8,
               "#1674 round 2: loop-iter cache version must stay 64-bit");

/* Phase 9: zero the file-static __thread caches so a state reattach on
 * the same OS thread can't witness a prior state's dict/env pointers.
 * Called from eigs_thread_attach. The arrays stay __thread because the
 * JIT inlines dict_cache via %fs:0+tpoff and the interpreter inlines
 * loop_iter_cache on every iteration — moving onto EigsThread would
 * cost an extra deref in both paths. */
void vm_thread_reset_caches(void) {
    memset(g_dict_cache, 0, sizeof(g_dict_cache));
    memset(&g_loop_iter_cache, 0, sizeof(g_loop_iter_cache));
}

static void loop_iter_store(Env *env, int64_t n) {
    /* #1171: runtime-owned publication can target a shared root or module
     * env even when user code shares no writable binding. Keep the slot
     * replacement and assignment count under the existing env lock. The
     * cache lookup and refill below also read shared arrays/version, so
     * return before either path; a thread-local cache is not a slot lock. */
    if (__builtin_expect(g_vm_multithreaded, 0) &&
        __atomic_load_n(&env->mt_shared, __ATOMIC_RELAXED)) {
        Value *iter_val = make_int(n);
        env_set_local(env, "__loop_iterations__", iter_val);
        val_decref(iter_val);
        return;
    }
    LoopIterCache *c = &g_loop_iter_cache;
    if (c->env == env && c->version == env->binding_version &&
        slot_is_smi(env->values[c->slot]) &&
        n >= SLOT_SMI_MIN && n <= SLOT_SMI_MAX) {
        env->values[c->slot] = slot_from_int(n);
        if (env->assign_counts)
            env->assign_counts[c->slot]++;
#ifdef EIGS_IC_HITCOUNT
        EIGS_IC_HIT(13);
#endif
        return;
    }
    Value *iter_val = make_int(n);
    env_set_local(env, "__loop_iterations__", iter_val);
    val_decref(iter_val);
    int slot_idx, depth;
    Env *target = env_resolve_chain(env, "__loop_iterations__",
                                    env_hash_name("__loop_iterations__"),
                                    &slot_idx, &depth);
    if (target && target == env && depth == 0) {
        c->env = env;
        c->version = env->binding_version;
        c->slot = slot_idx;
    }
}

/* OP_LOOP_ENTER's shared interpreter/JIT implementation.  Keeping the
 * publication here prevents the native emitter from growing a second copy of
 * the environment-slot/cache rules above. */
static EigsSlot *loop_counter_slot(CallFrame *frame, uint16_t depth) {
    int slot = frame->bp + (int)depth;
    if (slot >= frame->bp && slot < g_vm.sp) return &g_vm.stack[slot];
    rt_error(EK_INTERNAL, g_vm.current_line,
             "loop counter depth %u out of range (frame depth %d)",
             (unsigned)depth, g_vm.sp - frame->bp);
    return NULL;
}

static int64_t loop_counter_load(EigsSlot *slot) {
    int64_t n;
    if (slot && slot_int_value(*slot, &n)) return n;
    rt_error(EK_INTERNAL, g_vm.current_line, "private loop counter is not an int");
    return 0;
}

static void loop_counter_store(EigsSlot *slot, int64_t n) {
    /* S9-K1/R1.8: counters remain exact ints; common SMI updates need no
     * generic slot normalization or ownership work. */
    if (slot_is_smi(*slot) && n >= SLOT_SMI_MIN && n <= SLOT_SMI_MAX) {
        *slot = slot_from_int(n);
        return;
    }
    slot_decref(*slot);
    *slot = slot_from_int(n);
}

static void eigs_loop_enter_named(Env *env, CallFrame *frame, uint16_t counter_depth) {
    if (g_vm.sp != frame->bp + (int)counter_depth) {
        rt_error(EK_INTERNAL, g_vm.current_line,
                 "loop counter enter depth %u disagrees with frame depth %d",
                 (unsigned)counter_depth, g_vm.sp - frame->bp);
        return;
    }
    vm_push_slot(slot_from_int(0));
    g_loop_iterations = 0;
    loop_iter_store(env, 0);
}

void eigs_loop_enter(Env *env) {
    g_loop_iterations = 0;
    loop_iter_store(env, 0);
}

/* Stage 4w: out-of-line helper for OP_LOOP_STALL_CHECK. Mirrors the
 * interpreter case minus the jump: returns 1 when the loop should exit
 * (observer stalled 100 iterations, or the absolute iteration cap) so
 * the emitter can conditional-jump to the exit target, ITER_NEXT-style.
 * This was the #1 thunk blocker after INDEX_SET: every observed while
 * loop carries one of these per iteration. */
/* Env-explicit cores: the observed-loop stall/cap step on a given env, with no
 * dependency on the VM frame stack — so the AOT (which has no VM frames) can run
 * the exact same observer-loop halting as the interpreter and JIT. Exported via
 * eigenscript.h. The jit_helper_* wrappers below feed them the current frame's
 * env, so interpreter, JIT, and AOT share one implementation (no drift). */
static int eigs_loop_stall_step_named(Env *e, CallFrame *frame, uint16_t counter_depth) {
    EigsSlot *counter = frame ? loop_counter_slot(frame, counter_depth) : NULL;
    if (frame && !counter) return 1;
    eigs_observe_safepoint(e);   /* #660 */
    if (frame) {
        g_loop_iterations = loop_counter_load(counter) + 1;
        loop_counter_store(counter, g_loop_iterations);
    } else {
        g_loop_iterations++;
    }
    int should_exit = 0;
    if (g_unobserved_depth == 0) {
        /* The shared reader applies the R31-4 numeric stall rule;
         * the non-numeric channel keeps its entropy-step backstop. */
        if (obs_stall_quiet()) {
            g_loop_stall_count++;
            if (g_loop_stall_count >= 100) {
                g_loop_exit_reason = "stalled";
                should_exit = 1;
            }
        } else {
            g_loop_stall_count = 0;
        }
    }
    /* #772: the iteration cap fires ONLY under an explicitly armed sandbox
     * budget (sandbox_run's max_iter). The old unconditional 100M default
     * silently broke the running loop every 1e8 cumulative in-frame
     * iterations of ANY long program — wrong results with exit 0. */
    if (g_sandbox_loop_max && ++g_sandbox_loop_iterations >= g_sandbox_loop_max) {
        g_loop_exit_reason = "limit";
        g_sandbox_cap_hit = 1;   /* a capped run must not report ok (#960-adjacent) */
        should_exit = 1;
    }
    loop_iter_store(e, g_loop_iterations);
    if (should_exit) {
        Value *exit_val = make_str(g_loop_exit_reason);
        env_set_local(e, "__loop_exit__", exit_val);
        val_decref(exit_val);
        g_loop_stall_count = 0;
        g_loop_exit_reason = "normal";
        return 1;
    }
    return 0;
}

static int eigs_loop_cap_step_named(Env *e, CallFrame *frame, uint16_t counter_depth) {
    EigsSlot *counter = frame ? loop_counter_slot(frame, counter_depth) : NULL;
    if (frame && !counter) return 1;
    eigs_observe_safepoint(e);   /* #660 */
    if (frame) {
        g_loop_iterations = loop_counter_load(counter) + 1;
        loop_counter_store(counter, g_loop_iterations);
    } else {
        g_loop_iterations++;
    }
    int should_exit = 0;
    if (g_sandbox_loop_max && ++g_sandbox_loop_iterations >= g_sandbox_loop_max) {
        g_loop_exit_reason = "limit";
        g_sandbox_cap_hit = 1;
        should_exit = 1;
    }
    loop_iter_store(e, g_loop_iterations);
    if (should_exit) {
        Value *exit_val = make_str(g_loop_exit_reason);
        env_set_local(e, "__loop_exit__", exit_val);
        val_decref(exit_val);
        g_loop_stall_count = 0;
        g_loop_exit_reason = "normal";
        return 1;
    }
    return 0;
}

int eigs_loop_stall_step(Env *e) {
    return eigs_loop_stall_step_named(e, NULL, 0);
}

int eigs_loop_cap_step(Env *e) {
    return eigs_loop_cap_step_named(e, NULL, 0);
}

/* Stage 4w out-of-line helpers for OP_LOOP_STALL_CHECK / OP_LOOP_CAP_CHECK:
 * the current frame's env fed to the shared cores above (the JIT emits a call
 * to one of these per observed-loop iteration). */
int jit_helper_loop_stall_check(uint16_t counter_depth) {
    CallFrame *f = &g_vm.frames[g_vm.frame_count - 1];
    return eigs_loop_stall_step_named(f->env, f, counter_depth);
}
int jit_helper_loop_cap_check(uint16_t counter_depth) {
    CallFrame *f = &g_vm.frames[g_vm.frame_count - 1];
    return eigs_loop_cap_step_named(f->env, f, counter_depth);
}
void jit_helper_loop_enter(uint16_t counter_depth) {
    CallFrame *f = &g_vm.frames[g_vm.frame_count - 1];
    eigs_loop_enter_named(f->env, f, counter_depth);
}
void jit_helper_loop_exit(uint16_t counter_depth) {
    CallFrame *f = &g_vm.frames[g_vm.frame_count - 1];
    EigsSlot *counter = loop_counter_slot(f, counter_depth);
    if (!counter) return;
    loop_iter_store(f->env, loop_counter_load(counter));
    while (g_vm.sp > f->bp + (int)counter_depth)
        slot_decref(g_vm.stack[--g_vm.sp]);
}

/* #1758 R1.2: an int subscript is its exact value in the VM's C-index
 * domain. Floats keep the existing integrality test. No int exists yet. */
static inline int vm_value_index_is_int(const Value *v, int *out) {
    if (v->type == VAL_INT) {
        int64_t i = VAL_I64_RAW(v);
        if (i < INT_MIN || i > INT_MAX) return 0;
        *out = (int)i;
        return 1;
    }
    return vm_index_is_int(VAL_F64_RAW(v), out);
}

/* #1849 / Phase2: an exact int subscript outside the C index domain is a
 * range error, just like an exact float. Clamp only the diagnostic-route
 * endpoint; every container's bounds check refuses it before a read/write.
 * Keep vm_value_index_is_int's separate AT/slice C-domain refusal unchanged. */
static inline int vm_subscript_index_is_int(const Value *v, int *out) {
    if (v->type == VAL_INT) {
        int64_t i = VAL_I64_RAW(v);
        if (i < INT_MIN) *out = INT_MIN;
        else if (i > INT_MAX) *out = INT_MAX;
        else *out = (int)i;
        return 1;
    }
    return vm_index_is_int(VAL_F64_RAW(v), out);
}

/* #2600: the one "index must be an integer" refusal for every subscript read
 * and store (interpreter, JIT helpers, immediate and boxed index). A finite
 * non-integer keeps its %g text; a non-finite index is named by the
 * language's number->text rule (eigs_num_text: nan, inf, -inf). The boxed
 * paths used to format eigs_float_arg(idx), which raises its own
 * finite-number error and returns 0 for a non-finite value: they said "got 0"
 * (or, under sandbox_run's first-error latch, "index: expected a finite
 * number"). Only a float reaches here: an int index never fails the test. */
__attribute__((noinline, cold))
static void raise_index_not_int(int line, double d) {
    if (isfinite(d)) {
        rt_error(EK_VALUE, line, "index must be an integer, got %g", d);
        return;
    }
    char text[32];
    eigs_num_text(text, sizeof(text), d);
    rt_error(EK_VALUE, line, "index must be an integer, got %s", text);
}

/* A buffer cell takes a finite number; a refused store leaves it (#2528). */
static inline void buffer_store_f64(Value *buf, int i, double n) {
    if (__builtin_expect(isfinite(n), 1)) buf->data.buffer.data[i] = n;
    else rt_error(EK_VALUE, 0, "buffer store: expected a finite number");
}
static inline void buffer_store_number(Value *buf, int i, const Value *val) {
    if (val->type == VAL_INT) buf->data.buffer.data[i] = (double)VAL_I64_RAW(val);
    else buffer_store_f64(buf, i, VAL_F64_RAW(val));   /* the caller tested val_is_number */
}

/* Stage 4v: out-of-line helper for OP_INDEX_SET. Pops 3 (val, idx,
 * target), pushes val back (net sp -2). Full opcode semantics including
 * the slot fast paths, so the emitter never bails; errors go through
 * runtime_error and are picked up by CHECK_ERROR after the thunk. The
 * EIGS_JIT_STOPS histogram on the DMG-shaped workload showed INDEX_SET
 * as the only remaining bailout opcode. */
void jit_helper_index_set(void) {
    EigsSlot val_s = g_vm.stack[g_vm.sp - 1];
    EigsSlot idx_s = g_vm.stack[g_vm.sp - 2];
    EigsSlot tgt_s = g_vm.stack[g_vm.sp - 3];
    if (slot_is_f64(idx_s) && slot_is_ptr(tgt_s)) {
        Value *target = slot_as_ptr(tgt_s);
        /* #1775: `i` is read only when _ok, but GCC at -O1 cannot see that
         * through vm_index_resolve; this is one of the three sites it flags,
         * and the only initialisations kept (callgrind: none costs Ir). */
        int i = 0, _ok = vm_index_is_int(SLOT_F64_RAW(idx_s), &i);
        if (target->type == VAL_BUFFER && slot_is_f64(val_s)) {
            if (_ok && vm_index_resolve(&i, target->data.buffer.count)) {
                buffer_store_f64(target, i, SLOT_F64_RAW(val_s));
            } else {
                if (!_ok) raise_index_not_int(g_vm.current_line, SLOT_F64_RAW(idx_s));
                else raise_index_range(g_vm.current_line, "buffer index",
                        eigs_slot_number(idx_s, __func__), "length", target->data.buffer.count);
            }
            g_vm.sp -= 2;  /* keep val on TOS */
            g_vm.stack[g_vm.sp - 1] = val_s;
            slot_decref(idx_s);
            slot_decref(tgt_s);
            return;
        }
        if (target->type == VAL_LIST && slot_is_f64(val_s)) {
            if (_ok && vm_index_resolve(&i, target->data.list.count)) {
                double n = SLOT_F64_RAW(val_s); /* already guarded in a slot */
                list_rewrite_f64(target, i, n);
            } else {
                if (!_ok) raise_index_not_int(g_vm.current_line, SLOT_F64_RAW(idx_s));
                else raise_index_range(g_vm.current_line, "index",
                        eigs_slot_number(idx_s, __func__), "list length", target->data.list.count);
            }
            g_vm.sp -= 2;
            g_vm.stack[g_vm.sp - 1] = val_s;
            slot_decref(idx_s);
            slot_decref(tgt_s);
            return;
        }
    }
    Value *val = vm_pop(); Value *idx = vm_pop(); Value *target = vm_pop();
    if (target->type == VAL_LIST && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            raise_index_not_int(g_vm.current_line, VAL_F64_RAW(idx));
        } else if (vm_index_resolve(&i, target->data.list.count)) {
            val_incref(val);
            list_set_slot_owned(target, i, slot_from_heap(val));
        } else {
            raise_index_range(g_vm.current_line, "index", eigs_number_arg(idx, __func__),
                              "list length", target->data.list.count);
        }
    } else if (target->type == VAL_BUFFER && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            raise_index_not_int(g_vm.current_line, VAL_F64_RAW(idx));
        } else if (!vm_index_resolve(&i, target->data.buffer.count)) {
            raise_index_range(g_vm.current_line, "buffer index", eigs_number_arg(idx, __func__),
                              "length", target->data.buffer.count);
        } else if (val_is_number(val)) {
            buffer_store_number(target, i, val);
        } else {
            /* #1061 -- mirror of CASE(INDEX_SET)'s buffer arm. */
            rt_error(EK_TYPE, g_vm.current_line, "cannot store %s in a buffer (buffers hold numbers)",
                     val_type_name(val->type));
        }
    } else if (target->type == VAL_DICT) {
        const char *key = dict_assignment_key(target, idx, g_vm.current_line);
        if (key) dict_set(target, key, val);
    } else {
        rt_error(EK_TYPE, g_vm.current_line, "cannot index %s for assignment", val_type_name(target->type));
    }
    val_decref(target); val_decref(idx);
    vm_push(val);
}

int jit_helper_index_get(void) {
    EigsSlot idx_s = g_vm.stack[g_vm.sp - 1];
    EigsSlot tgt_s = g_vm.stack[g_vm.sp - 2];
    g_vm.sp -= 2;
    if (slot_is_f64(idx_s) && slot_is_ptr(tgt_s)) {
        Value *target = slot_as_ptr(tgt_s);
        int i, _ok = vm_index_is_int(SLOT_F64_RAW(idx_s), &i);
        if (target->type == VAL_LIST) {
            if (_ok && vm_index_resolve(&i, target->data.list.count)) {
                EigsSlot r = slot_read_owned(list_slot(target, i));
                slot_decref(tgt_s);
                vm_push_slot(r);
            } else {
                if (!_ok) raise_index_not_int(g_vm.current_line, SLOT_F64_RAW(idx_s));
                else raise_index_range(g_vm.current_line, "index",
                        eigs_slot_number(idx_s, __func__), "list length", target->data.list.count);
                slot_decref(tgt_s);
                vm_push_slot(slot_null());
            }
            return g_has_error;
        }
        if (target->type == VAL_BUFFER) {
            if (_ok && vm_index_resolve(&i, target->data.buffer.count)) {
                double v = buffer_read_f64(target, i);
                slot_decref(tgt_s);
                vm_push_slot(slot_from_f64(v));
            } else {
                if (!_ok) raise_index_not_int(g_vm.current_line, SLOT_F64_RAW(idx_s));
                else raise_index_range(g_vm.current_line, "buffer index",
                        eigs_slot_number(idx_s, __func__), "length", target->data.buffer.count);
                slot_decref(tgt_s);
                vm_push_slot(slot_null());
            }
            return g_has_error;
        }
    }
    /* Slow path: materialize both via slot_to_value for unified handling. */
    Value *idx = slot_to_value(idx_s);
    slot_decref(idx_s);
    Value *target = slot_to_value(tgt_s);
    slot_decref(tgt_s);
    Value *result = make_null();
    if (target->type == VAL_LIST && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            raise_index_not_int(g_vm.current_line, VAL_F64_RAW(idx));
        } else if (vm_index_resolve(&i, target->data.list.count)) {
            result = list_get_owned(target, i);
        } else {
            raise_index_range(g_vm.current_line, "index", eigs_number_arg(idx, __func__),
                              "list length", target->data.list.count);
        }
    } else if (target->type == VAL_DICT && idx->type == VAL_STR) {
        EigsSlot v = vm_dict_slot_cached(target, idx->data.str,
                                         env_hash_name(idx->data.str));
        if (!slot_is_null(v)) result = eigs_slot_box(v);
    } else if (target->type == VAL_STR && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            raise_index_not_int(g_vm.current_line, VAL_F64_RAW(idx));
        } else if (vm_index_resolve(&i, (int)val_str_len(target))) {
            char buf[2] = { target->data.str[i], 0 };
            result = make_str_len(buf, 1);
        } else {
            raise_index_range(g_vm.current_line, "string index", eigs_number_arg(idx, __func__),
                              "length", (int)val_str_len(target));
        }
    } else if (target->type == VAL_BUFFER && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i))
            raise_index_not_int(g_vm.current_line, VAL_F64_RAW(idx));
        else if (vm_index_resolve(&i, target->data.buffer.count))
            result = make_float(buffer_read_f64(target, i));
        else
            raise_index_range(g_vm.current_line, "buffer index", eigs_number_arg(idx, __func__),
                              "length", target->data.buffer.count);
    } else {
        rt_error(EK_TYPE, g_vm.current_line,
            "cannot index %s", val_type_name(target->type));
    }
    val_decref(target); val_decref(idx);
    vm_push(result);
    return g_has_error;
}

/* Direct-borrow heuristic, shared by the three builtin call sites
 * (CASE(CALL), jit_helper_call, OP_DISPATCH): if a builtin's result is
 * one of arg's top-level items (coalesce/append/dict_set return
 * list_get_view(arg, 0, &view)), incref it so it survives the arg-decref
 * that follows. Builtins returning a fresh allocation never match, so
 * no spurious ref is added; nested borrows (get_at: items[0][idx])
 * must still incref locally — only direct children are scanned.
 *
 * #546: the scan is CAPPED (VM_BORROW_SCAN_CAP, vm.h). A borrowing
 * builtin can only return a child it actually read, and every builtin
 * reads its argument vector at small fixed indices (max arity in the
 * registry is 7), so items past the cap can never be the borrowed
 * result. Without the cap, a single-list-argument call (`len of xs`)
 * scanned the user's entire list after every call — O(len) per call,
 * turning the idiomatic `loop while i < (len of xs):` quadratic.
 * Raise the cap if a builtin with a larger argument vector that
 * RETURNS one of its args is ever added.
 *
 * #548: in sanitizer builds the invariant is machine-checked — see
 * EIGS_BORROW_GUARD in vm.h and the guard block below. A violation
 * aborts naming the builtin instead of surfacing later as a
 * lifetime-dependent use-after-free.
 */
#if EIGS_BORROW_GUARD
/* Name a builtin by its fn pointer for the abort diagnostic: walk the
 * env chain from the call frame to the root scanning bindings. Runs
 * only on the abort path, so the O(bindings) walk costs nothing. */
static const char* vm_builtin_name_for(Env *env, BuiltinFn fn) {
    for (; env; env = env->parent) {
        for (int i = 0; i < env->count; i++) {
            EigsSlot s = env->values[i];
            if (!slot_is_heap(s)) continue;
            Value *v = slot_as_ptr(s);
            if (v && v->type == VAL_BUILTIN && v->data.builtin == fn &&
                !eigs_name_is_reserved(env->names[i]))   /* #1322 */
                return env->names[i];
        }
    }
    return "<unknown builtin>";
}
#endif

static inline void vm_borrow_scan(Value *arg, Value *result,
                                  Value *fn_val, Env *env) {
    (void)fn_val; (void)env;
    /* #1665 arm D: a numeric view is caller stack storage; returning one
     * would hand the VM a dangling Value. Views carry EIGS_VIEW_RC, which no
     * counted Value reaches (the immortal singletons sit at 1e6). */
    if (__builtin_expect(result &&
            __atomic_load_n(&result->refcount, __ATOMIC_RELAXED) >= EIGS_VIEW_RC, 0)) {
        fprintf(stderr, "EigenScript FATAL: builtin returned an escaped numeric view\n");
        abort();
    }
    if (arg && arg->type == VAL_LIST) {
        int n = arg->data.list.count;
        if (n > VM_BORROW_SCAN_CAP) n = VM_BORROW_SCAN_CAP;
#if EIGS_BORROW_GUARD
        /* #548 planted-fault oracle: test builds can force an ordinary direct
         * borrow beyond the effective cap without exposing a builtin. */
        if (getenv("EIGS_BORROW_GUARD_PLANT")) n = 0;
#endif
        for (int i = 0; i < n; i++) {
            EigsSlot item = list_slot(arg, i);
            if (slot_is_heap(item) && slot_as_ptr(item) == result) {
                val_incref(result); return;
            }
        }
#if EIGS_BORROW_GUARD
        /* #548: the capped scan found no borrow — prove there is none
         * past the cap. A match here means a missed compensating
         * incref: the VM would push a result it doesn't own, and the
         * over-release becomes a heisenbug UAF. Fail loudly instead. */
        for (int i = n; i < arg->data.list.count; i++) {
            EigsSlot item = list_slot(arg, i);
            if (slot_is_heap(item) && slot_as_ptr(item) == result) {
                fprintf(stderr,
                    "EigenScript FATAL: borrow-scan guard (#548): builtin "
                    "'%s' returned a borrowed direct child at arg index %d, "
                    "past VM_BORROW_SCAN_CAP=%d (line %d). Raise the cap in "
                    "src/vm.h or incref the child locally in the builtin.\n",
                    fn_val ? vm_builtin_name_for(env, fn_val->data.builtin)
                           : "<unknown builtin>",
                    i, VM_BORROW_SCAN_CAP, g_vm.current_line);
                abort();
            }
        }
#endif
    }
}

/* #720: the one place the builtin-result borrow protocol is written down.
 *
 * A builtin's raw return may BORROW from its argument vector with no
 * compensating incref: `num` returns its argument unchanged for VAL_FLOAT,
 * `sort` returns its arg, and `append` / `dict_set` / `set_at` / `coalesce`
 * return their target — a direct child of the arg vector. Whoever receives
 * that result must compensate, or it over-releases into a use-after-free.
 *
 * The protocol, in two halves:
 *   1. A builtin returning a borrow DEEPER than a direct child increfs it
 *      itself (see builtin_get_at). Only identity and direct-child borrows
 *      are left for the call site — that is what makes the capped scan
 *      above sufficient rather than a guess.
 *   2. Every call site — the three VM sites plus the out-of-VM ones
 *      (call_eigs_fn, builtin_dispatch, thread_entry) — runs THIS function.
 *      They had drifted apart, and the out-of-VM paths returned the raw
 *      result: `sort_by of [xs, num]` freed every element of xs while the
 *      list still pointed at them.
 *
 * caller_owns_arg = 1 — the caller holds a counted ref to `arg` that it
 *   drops right after this returns (the VM sites: `arg` was built or
 *   increfed for the call; thread_entry's bin_arg). `result == arg` is then
 *   a TRANSFER: that ref becomes the result's, so the caller must skip its
 *   decref and nothing is increfed here.
 * caller_owns_arg = 0 — the caller only BORROWS `arg`; the ref belongs to
 *   someone else and outlives the call (sort_by hands call_eigs_fn a list
 *   element it keeps). `result == arg` then needs an incref like any other
 *   borrow.
 *
 */
void vm_borrow_compensate(Value *arg, Value *result, int caller_owns_arg,
                          Value *fn_val, Env *env) {
    if (!result || !arg) return;
    if (result == arg) {
        if (!caller_owns_arg) val_incref(result);
        return;
    }
    vm_borrow_scan(arg, result, fn_val, env);
}

/* JIT Stage 4r/5f: out-of-line helper for OP_CALL.
 *
 * Mirrors the VAL_BUILTIN branch of CASE(CALL), plus (Stage 5f) a
 * native fast path for bytecode VAL_FN callees that already have a
 * compiled thunk: push the frame here and invoke the callee's thunk
 * directly, so a fully-native callee (RETURN sentinel) lets the
 * CALLER's thunk continue without ever touching the dispatch loop.
 * Returns:
 *   0 — call completed (builtin ran, or VAL_FN callee ran natively to
 *       its RETURN): args+fn consumed, result pushed, frame state
 *       exactly as after an interpreted call. Caller thunk continues.
 *   1 — not eligible (non-callable / uncompiled callee / frame or
 *       native-depth limit / sp underflow). Helper has NOT touched the
 *       stack; caller thunk bails with %r13d at the CALL's own offset
 *       so the interpreter re-executes OP_CALL with full semantics.
 *   2 — deep bail: the callee's thunk exited early (guard bail, or a
 *       nested deep bail, or a pending error). The callee's frame is
 *       still live with a consistent ip, and the CALLER frame's ip has
 *       been set to resume_off (the op after the CALL). The caller
 *       thunk must exit with the -2 advance sentinel so vm_run resyncs
 *       to whatever frame is now current and resumes interpreting.
 *
 * Helper reads and writes g_vm.sp directly; the JIT emitter syncs
 * %ecx → g_vm.sp before the call and reloads after. */

/* Stage 5f: each nested native call recurses the C stack (helper +
 * thunk frames), unlike the interpreter's flat frame array. Cap the
 * native depth; deeper recursion runs interpreted via return code 1. */
#define JIT_NATIVE_CALL_DEPTH_MAX 64
/* g_native_call_depth lives on EigsThread (Phase 8); bridge macro from
 * eigenscript.h. */

int jit_helper_call(EigsChunk *caller_chunk, int argc, int resume_off) {
    if (g_vm.sp < argc + 1) return 1;
    Value *fn_val = STK_AS_VAL(g_vm.sp - 1 - argc);
    if (fn_val->type != VAL_BUILTIN) {
        /* Stage 5f: bytecode-fn fast path. Only when the callee already
         * has a from-zero thunk — otherwise the interpreter's
         * CASE(CALL) runs (and does the exec_count accounting + lazy
         * compile that eventually unlocks this path). */
        if (fn_val->type != VAL_FN || fn_val->data.fn.body_count != -1)
            return 1;
        EigsChunk *fn_chunk = (EigsChunk *)fn_val->data.fn.body;
        /* #366: frameless leaf-accessor fast path — same contract as
         * return 0 (args+fn consumed, result pushed). Bail falls through
         * to the thunk path / interpreter re-execution. */
        if (!g_sandbox_active && fn_chunk->leaf_accessor &&
            argc == fn_val->data.fn.param_count &&
            !g_trace_hist && vm_leaf_accessor_exec(fn_chunk, argc))
            return 0;
        if (fn_chunk->jit_state != 2 || !fn_chunk->jit_code) return 1;
        if (g_task_sched) return 1;   /* #533: task code runs interpreted */
        /* #728: a running thunk can flip the flag mid-flight (spawn is a
         * builtin, reachable via the VAL_BUILTIN path below) — after that,
         * don't enter NESTED thunks: their epilogues write the shared
         * chunk->jit_advance and their helpers fill shared ICs, racing
         * against workers interpreting the same chunks. Mirrors the
         * vm_run invocation gates. */
        if (g_vm_multithreaded) return 1;
        if (g_vm.frame_count >= VM_FRAMES_MAX) return 1;
        if (g_native_call_depth >= JIT_NATIVE_CALL_DEPTH_MAX) return 1;

        int caller_idx = g_vm.frame_count - 1;

        /* Frame push — CASE(CALL)'s VAL_FN path verbatim, including
         * the Stage 5i recycled-env fast path. */
        int param_count = fn_val->data.fn.param_count;
        /* #974: over-arity on a multi-param callee silently dropped the
         * surplus stack args; raise a catchable value-kind error instead.
         * The arity-1 re-collect carve-out (param_count == 1 binds the
         * whole list) is deliberate and exempt; under-arity null-fill is
         * unchanged. Mirrors the raise in CASE(CALL) — same kind, same
         * message. The stack is left as if the call completed (null
         * result) and the caller's ip is fixed to resume_off, then the
         * deep-bail code hands the pending error to CHECK_ERROR. */
        if (param_count >= 2 && argc > param_count) {
            rt_error(EK_VALUE, g_vm.current_line,
                     "call passes %d arguments but the callee takes %d",
                     argc, param_count);
            for (int i = 0; i < argc; i++)
                slot_decref(g_vm.stack[--g_vm.sp]);
            slot_decref(g_vm.stack[--g_vm.sp]); /* fn */
            vm_push(make_null());
            g_vm.frames[caller_idx].ip = caller_chunk->code + resume_off;
            return 2;
        }
        Env *call_env = vm_take_call_env(fn_chunk,
                                         fn_val->data.fn.closure,
                                         param_count, argc);
        if (call_env) {
            if (param_count > 1) {
                for (int i = 0; i < param_count; i++)
                    env_rebind_param_slot(call_env, i,
                        g_vm.stack[g_vm.sp - argc + i]);
            } else if (param_count == 1) {
                if (argc == 1) {
                    env_rebind_param_slot(call_env, 0,
                        g_vm.stack[g_vm.sp - 1]);
                } else {
                    Value *arg_list = make_list_heap(argc);  /* #873: bound as a param slot — heap so it cannot dangle (and no deep-promote cost) */
                    for (int i = 0; i < argc; i++)
                        list_append_slot(arg_list, g_vm.stack[g_vm.sp - argc + i]);
                    env_rebind_param_slot(call_env, 0,
                        slot_from_heap(arg_list));
                    val_decref(arg_list);
                }
            }
        } else {
        call_env = env_new(fn_val->data.fn.closure);
        uint32_t *phashes = fn_val->data.fn.param_hashes;
        int can_default = (fn_chunk->first_default < param_count) &&
                          (argc < param_count);
        if (param_count > 1 && argc > 0) {
            int bound = param_count < argc ? param_count : argc;
            for (int i = 0; i < bound; i++) {
                uint32_t ph = phashes ? phashes[i]
                                      : env_hash_name(fn_val->data.fn.params[i]);
                env_bind_fresh_param_slot(call_env,
                    fn_val->data.fn.params[i], fn_val->data.fn.param_intern_tbl, ph,
                    g_vm.stack[g_vm.sp - argc + i]);
            }
        } else if (param_count == 1 && !can_default) {
            uint32_t ph = phashes ? phashes[0]
                                  : env_hash_name(fn_val->data.fn.params[0]);
            if (argc == 1) {
                vm_bind_fresh_param(call_env, 0,
                    fn_val->data.fn.params[0], fn_val->data.fn.param_intern_tbl, ph,
                    g_vm.stack[g_vm.sp - 1]);
            } else {
                Value *arg_list = make_list_heap(argc);  /* #873: bound as a param slot — heap so it cannot dangle (and no deep-promote cost) */
                for (int i = 0; i < argc; i++)
                    list_append_slot(arg_list, g_vm.stack[g_vm.sp - argc + i]);
                vm_bind_fresh_param(call_env, 0,
                    fn_val->data.fn.params[0], fn_val->data.fn.param_intern_tbl, ph,
                    slot_from_heap(arg_list));
                val_decref(arg_list);
            }
        }
        /* #1661: null-fill every unsent param, defaults or not (as CASE(CALL)). */
        for (int i = call_env->count; i < param_count; i++) {
            uint32_t ph = phashes ? phashes[i]
                                  : env_hash_name(fn_val->data.fn.params[i]);
            env_bind_fresh_param_slot(call_env,
                fn_val->data.fn.params[i], fn_val->data.fn.param_intern_tbl, ph, slot_null());
        }
        if (fn_chunk->local_count > param_count)
            env_reserve_slots(call_env, fn_chunk->local_count);
        }
        for (int i = 0; i < argc; i++)
            slot_decref(g_vm.stack[--g_vm.sp]);
        /* #1171: as CASE(CALL), the callee (fn_val, the slot popped here) is
         * released only after the frame holds its chunk; the stack's
         * reference can be the last one. */
        g_vm.sp--;

        /* The caller frame's ip stays at the thunk's entry offset (the
         * jit_advance-relative contract); it is fixed to resume_off
         * only on the deep-bail paths, where the interpreter takes
         * over mid-thunk. */
        CallFrame *frame = &g_vm.frames[g_vm.frame_count++];
        callframe_init(frame, fn_chunk, call_env, fn_val, 1, argc);
        /* slot_decref of a VAL_FN, single-threaded (the multithreaded
         * refusal above): no atomic, no cycle-root note. Spelled out because
         * slot_decref re-reads the MT flag after the call, which measured
         * +3.7% Ir in this helper (+0.31% on bench_dmg_shape). */
        if (--fn_val->refcount <= 0) free_value(fn_val);
        g_loop_stall_count = 0;
        g_loop_iterations  = 0;
        g_sandbox_loop_iterations = 0;
        fn_chunk->exec_count++;

        g_native_call_depth++;
        jit_call(fn_chunk->jit_code);
        g_native_call_depth--;

        int adv = fn_chunk->jit_advance;
        if (adv == -1) {
            /* Callee ran to RETURN: its frame is popped (by
             * jit_helper_return) and the result is on the caller's
             * stack. Drop the popped frame's chunk ref — the same duty
             * vm_run's -1 handler performs when it invoked the thunk. */
            chunk_decref(fn_chunk);
            if (__builtin_expect(g_has_error, 0)) {
                /* Error pending from inside the callee: force a
                 * dispatch now so CHECK_ERROR unwinds promptly instead
                 * of after an arbitrary amount of native caller code.
                 * The call itself completed — resume past it. */
                g_vm.frames[caller_idx].ip = caller_chunk->code + resume_off;
                return 2;
            }
            return 0;
        }
        /* Callee bailed mid-prefix (adv >= 0: callee is the top frame;
         * advance its ip past the natively-run prefix) or deep-bailed
         * itself (adv == -2: a nested helper already left every deeper
         * frame's ip consistent). Either way the interpreter takes
         * over from the current top frame. */
        if (adv != -2)
            g_vm.frames[g_vm.frame_count - 1].ip += adv;
        g_vm.frames[caller_idx].ip = caller_chunk->code + resume_off;
        return 2;
    }

    Value *arg;
    if (argc == 1) {
        arg = STK_AS_VAL(g_vm.sp - 1);
        val_incref(arg);
    } else {
        /* Uncharged VM-internal wrapper (see make_list_heap); val_decref(arg)
         * below releases the list_append increfs on its items. */
        arg = make_list_heap(argc);
        for (int i = 0; i < argc; i++) {
            list_append_slot(arg, g_vm.stack[g_vm.sp - argc + i]);
        }
    }
    for (int i = 0; i < argc; i++)
        slot_decref(g_vm.stack[--g_vm.sp]);
    slot_decref(g_vm.stack[--g_vm.sp]); /* fn */

    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    /* Host-frame line for traces from a chunk the builtin runs, as
     * CASE(CALL) -- but only for the DURATION of the call. A thunk's
     * exit adds its relative jit_advance to the frame ip the interpreter
     * stored at thunk entry (OSR: `frame->ip += advance`); leaving the
     * call site's ip here moved that base, and the interpreter resumed
     * misaligned (test_checksum read constants[-1] after an OSR'd loop
     * called adler32). */
    uint8_t *thunk_entry_ip = frame->ip;
    frame->ip = caller_chunk->code + resume_off;
    Env *saved = g_builtin_call_env;
    g_builtin_call_env = frame->env;
    Value *result = eigs_call_builtin(fn_val->data.builtin, arg);
    g_builtin_call_env = saved;
    frame->ip = thunk_entry_ip;

    if (!result) {
        result = make_null();
    } else {
        /* Borrow protocol (#546/#720) — see vm_borrow_compensate. */
        vm_borrow_compensate(arg, result, 1, fn_val, frame->env);
    }
    if (result != arg) val_decref(arg);
    vm_push(result);
    /* A builtin such as spawn can turn a formerly single-threaded state into
     * a multithreaded one while this thunk is already executing. Import a
     * worker's exit before allowing native execution to continue. */
    if (__builtin_expect(eigs_state_exit_requested(eigs_current->state,
                                                   &g_exit_code), 0)) {
        g_exit_requested = 1;
        g_has_error = 1;
        g_vm.frames[g_vm.frame_count - 1].ip = caller_chunk->code + resume_off;
        return 2;
    }
    return 0;
}

/* JIT Stage 4s: out-of-line helper for OP_RETURN.
 *
 * Mirrors CASE(RETURN)'s non-top-level branch: pops result, drains the
 * frame's stack slice, frees env if owned, restores loop-stall globals,
 * decrements frame_count, and pushes the result onto the (now-current)
 * caller's stack. The JIT-emitted call site pre-sets %r13d = -1 so the
 * thunk's epilogue writes -1 into chunk->jit_advance; vm_run's post-thunk
 * code checks for that sentinel and resyncs frame/ip/chunk (or returns
 * the top-of-stack as a Value* when frame_count <= base_frame).
 *
 * The helper always succeeds (no bail return code) because there is no
 * "non-builtin"-style early exit for RETURN: every well-formed function
 * eventually hits one, and the data movement is unconditional. Top-level
 * detection (base_frame comparison) happens in vm_run because the helper
 * doesn't know base_frame.
 *
 * Try-catch state on the popped frame is silently dropped (matching the
 * interpreter — frame->try_count drops with the CallFrame). g_has_error
 * already propagated by any earlier helper is preserved; CHECK_ERROR
 * fires on the next interpreter DISPATCH if try_depth allows. */
void jit_helper_return(void) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    EigsSlot result_s;
    if (g_vm.sp > frame->bp) {
        result_s = g_vm.stack[--g_vm.sp];
    } else {
        result_s = slot_null();
    }
    while (g_vm.sp > frame->bp)
        slot_decref(g_vm.stack[--g_vm.sp]);
    if (frame->owns_env) {
        /* Stage 5i: park for recycling when eligible. */
        if (frame->env != frame->fn_env ||
            !vm_park_call_env(frame->chunk, frame->env))
            env_decref(frame->env);
    }
    g_loop_stall_count = frame->saved_stall_count;
    g_loop_iterations  = frame->saved_loop_iter;
    g_sandbox_loop_iterations = frame->saved_sandbox_loop_iter;
    g_vm.current_line  = frame->ret_line;   /* #1424: as CASE(RETURN) */
    /* The frame's chunk ref is NOT dropped here: the thunk epilogue still
     * writes chunk->jit_advance after we return. vm_run's -1 sentinel
     * handler drops it. */
    g_vm.frame_count--;
    /* Push result onto whatever is now the current top frame's slice.
     * For a top-level return (frame_count became 0 or fell below
     * vm_run's base_frame), vm_run's post-thunk handler pops this off
     * and converts to Value*. */
    g_vm.stack[g_vm.sp++] = result_s;
}

/* JIT Stage 4t: out-of-line helper for OP_RETURN_NULL. Same shape as
 * jit_helper_return but never reads from the stack — always pushes
 * slot_null() onto the caller. Used by chunks whose final op is the
 * explicit-null return emitted by the compiler when a function falls
 * off the end with no explicit return value. Carries the same
 * jit_advance = -1 sentinel via the emitter's pre-set %r13d. */
void jit_helper_return_null(void) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    while (g_vm.sp > frame->bp)
        slot_decref(g_vm.stack[--g_vm.sp]);
    if (frame->owns_env) {
        /* Stage 5i: park for recycling when eligible. */
        if (frame->env != frame->fn_env ||
            !vm_park_call_env(frame->chunk, frame->env))
            env_decref(frame->env);
    }
    g_loop_stall_count = frame->saved_stall_count;
    g_loop_iterations  = frame->saved_loop_iter;
    g_sandbox_loop_iterations = frame->saved_sandbox_loop_iter;
    g_vm.current_line  = frame->ret_line;   /* #1424: as CASE(RETURN_NULL) */
    /* Chunk ref deferred to vm_run's -1 handler (see jit_helper_return). */
    g_vm.frame_count--;
    g_vm.stack[g_vm.sp++] = slot_null();
}

/* Helper called by the JIT prologue on platforms where the JIT can't
 * encode TLS access directly — Darwin/Mach-O uses TLV descriptors
 * (per-variable callable thunks), not the fixed-offset %fs:tpoff that
 * Linux ELF uses. Returns the *value* of `eigs_current` (the
 * EigsThread* the calling thread is attached to), matching what the
 * Linux prologue gets from a single `mov %fs:tpoff, %rbx`. The C
 * compiler emits the platform-correct TLS sequence around the load.
 * Used on Darwin x86_64; Linux x86_64 keeps inlining the %fs read. */
void *eigs_jit_load_eigs_current(void) {
    return (void *)eigs_current;
}

void eigs_jit_get_layout(EigsJitLayout *out) {
#if EIGS_JIT_ENABLED
    out->off_thread_vm                = (int)offsetof(EigsThread, vm);
    out->off_thread_unobserved_depth  = (int)offsetof(EigsThread, unobserved_depth);
    out->off_vm_owner                 = (int)offsetof(VM, owner);
    out->off_thread_state             = (int)offsetof(EigsThread, state);   /* #972 */
    out->off_state_obs_needed         = (int)offsetof(EigsState, obs_needed);
    out->off_thread_exit_scope        = (int)offsetof(EigsThread, exit_scope);
    out->off_exit_scope_latched       = (int)offsetof(EigsExitScope, latched_storage);
    out->off_sp              = (int)offsetof(VM, sp);
    out->off_stack           = (int)offsetof(VM, stack);
    out->off_frame_count     = (int)offsetof(VM, frame_count);
    out->off_frames          = (int)offsetof(VM, frames);
    out->off_current_line    = (int)offsetof(VM, current_line);
    out->off_binary_prev_line = (int)offsetof(VM, binary_prev_line);
    out->off_binary_prev_trace_line = (int)offsetof(VM, binary_prev_trace_line);
    out->off_callframe_ip    = (int)offsetof(CallFrame, ip);
    out->off_callframe_fn_env= (int)offsetof(CallFrame, fn_env);
    out->sizeof_callframe    = (int)sizeof(CallFrame);
    out->off_env_values      = (int)offsetof(Env, values);
    out->off_env_count       = (int)offsetof(Env, count);
    out->off_dcache_dict     = (int)offsetof(DictCacheEntry, dict);
    out->off_dcache_hash     = (int)offsetof(DictCacheEntry, hash);
    out->off_dcache_index    = (int)offsetof(DictCacheEntry, index);
    out->dcache_mask         = DICT_CACHE_SET_MASK;
#if defined(__APPLE__)
    /* Mach-O __thread access goes through TLV descriptor calls, not a
     * fixed %fs:tpoff offset. The JIT prologue reaches `eigs_current`
     * via `eigs_jit_load_eigs_current` instead of inline %fs read,
     * so the tpoffs aren't needed (and aren't meaningful). The
     * dict-cache inline probe is keyed on a separate TLS global with
     * no relationship to eigs_current; zeroing dcache_ways routes
     * LOCAL_DOT_GET/SET to the slow-path helper, so we don't have to
     * teach the inline probe how to find &g_dict_cache[0] on Mach-O.
     * Net: macOS x86_64 keeps the JIT for everything except the
     * dict-field inline cache. */
    out->eigs_current_tpoff  = 0;
    out->g_dict_cache_tpoff  = 0;
    out->sizeof_dcache_entry = 0;
    out->dcache_ways         = 0;
#else
    {
        void *tp;
        __asm__ __volatile__("mov %%fs:0, %0" : "=r"(tp));
        out->eigs_current_tpoff = (long)((char *)&eigs_current - (char *)tp);
        out->g_dict_cache_tpoff = (long)((char *)&g_dict_cache[0] - (char *)tp);
    }
    out->sizeof_dcache_entry = (int)sizeof(DictCacheEntry);
    out->dcache_ways         = DICT_CACHE_WAYS;
#endif
#else
    (void)out;
#endif
}

/* ---- Main execution loop ---- */

/* True if any frame in [base, top] still has an active try handler. Called
 * only from CHECK_ERROR's slow path (g_has_error already set), so the
 * linear scan is off the hot path. Used to decide whether an uncaught
 * runtime error has any catcher within *this* vm_run invocation; if not,
 * vm_run unwinds and returns with g_has_error still set so the C caller
 * (a re-entrant vm_run, or main) observes the failure. */
/* Catch-binding: if `throw` stashed a structured error value (dict,
 * list, string, ...), the catch variable binds that value — ownership
 * of the stash's ref transfers to the stack. Built-in runtime errors
 * bind a {kind, message, file, line} dict (#406): kind from the closed
 * ErrKind vocabulary, the unchanged location-free message, and line 1-based.
 * Built lazily here so the uncaught path never allocates. */
static Value *vm_take_error_value(void) {
    if (g_error_value) {
        Value *v = g_error_value;
        g_error_value = NULL;
        return v;
    }
    Value *d = make_dict(4);
    dict_set_owned(d, "kind", make_str(err_kind_name((ErrKind)g_error_kind)));
    dict_set_owned(d, "message", make_str(g_error_raw));
    dict_set_owned(d, "line", make_int(g_error_line));
    dict_set_owned(d, "file", make_str(g_error_file));
    return d;
}

/* Live source line for error stamping — rt_error uses this when a raise
 * site (a builtin) has no line of its own. 0 when no VM is running. */
int vm_current_line(void) {
    /* #1082: a builtin raises with line 0 and rt_error asks here for the
     * live line. With no VM attached, or a VM with no live frame (a native
     * AOT binary calling the linked builtins directly), the interpreter's
     * line is meaningless -- answer the trace stamp instead, which the AOT
     * keeps current per statement and which inside the VM is the OP_LINE
     * value anyway. */
    if (!eigs_current || !eigs_current->vm || g_vm.frame_count <= 0)
        return trace_current_line_load();
    return g_vm.current_line;
}

const char *vm_current_file(void) {
    if (!eigs_current || !eigs_current->vm || g_vm.frame_count <= 0)
        return "<native>";
    EigsChunk *chunk = g_vm.frames[g_vm.frame_count - 1].chunk;
    return (chunk && chunk->src && chunk->src->file) ? chunk->src->file
                                                     : "<native>";
}

/* Print the live call stack, innermost frame first. Called by
 * runtime_error/builtin_throw for *uncaught* errors (g_try_depth == 0)
 * so failures show where they happened, not just the innermost line.
 * Frame lines come from the per-offset line table at each frame's
 * saved ip; the innermost frame uses g_vm.current_line, which the
 * dispatch loop keeps fresh. */
/* #1027: a DESCRIPTOR chunk (vm_run_bytecode / sandbox_run; never scanned by
 * the bytecode compiler, so compiler_scanned == 0) reading observer state of
 * a binding that has NO recorded history, in a state whose recording was
 * switched on only after execution began (g_obs_history_gap -- the #915
 * gate was closed for the host program because nothing compiled into it
 * reads the observer). The rest value the reader would answer
 * ("equilibrium" / 0 / an empty trajectory) is then not the truth but the
 * absence of a recording: the host's assignments happened while the gate
 * was closed. Raise instead. A binding the descriptor itself observed has
 * `used` set and never reaches here; a state whose gate was open from the
 * start (a compiled reader exists, EIGS_OBS_FORCE=1, or the AOT's boot
 * arming) has no gap and never reaches here either. */
static int vm_desc_unrecorded(EigsChunk *chunk, int line, const char *what) {
    if (chunk->compiler_scanned || !g_obs_history_gap) return 0;
    rt_error(EK_VALUE, line,
             "observer state of %s is unrecorded: the observer gate was closed while the host program ran (no compiled predicate/report reads it), so a descriptor read has no history to answer from -- read it from compiled code, or run with EIGS_OBS_FORCE=1 (#1027)",
             what);
    return 1;
}

void vm_print_stack_trace(FILE *out) {
    /* #1112: a spawned worker that runs a BUILTIN directly (`spawn of
     * [recv, ch]`) never enters vm_execute, so eigs_current->vm is NULL on
     * that thread; rt_error/builtin_throw print immediately there (no
     * dispatch loop to defer to) and used to dereference g_vm here — the
     * replay refusal of `recv` on such a worker died by SIGSEGV instead of
     * exiting cleanly. No frames means no trace to print. */
    if (!eigs_current || !eigs_current->vm) return;
    if (g_vm.frame_count <= 0) return;
    for (int i = g_vm.frame_count - 1; i >= 0; i--) {
        CallFrame *f = &g_vm.frames[i];
        const char *fname = (f->chunk && f->chunk->name) ? f->chunk->name : "?";
        int line = 0;
        if (i == g_vm.frame_count - 1) {
            line = g_vm.current_line;
        } else if (f->chunk && f->ip) {
            long off = f->ip - f->chunk->code;
            if (off > 0) off--;   /* ip points past the resume opcode */
            if (off >= 0 && off < f->chunk->lines_len)
                line = f->chunk->lines[off];
        }
        const char *file = (f->chunk && f->chunk->src && f->chunk->src->file)
                         ? f->chunk->src->file : "<native>";
        if (line > 0) fprintf(out, "  at %s (%s:%d)\n", fname, file, line);
        else fprintf(out, "  at %s (%s)\n", fname, file);
    }
}

/* The frames in g_vm are exactly the cooperative task (or ordinary
 * evaluation) that is running now.  g_try_depth is an aggregate across
 * suspended task slices, so it cannot answer whether THIS raise is caught. */
int vm_error_has_handler(void) {
    if (!eigs_current || !eigs_current->vm) return 0;
    for (int i = g_vm.frame_count - 1; i >= 0; i--)
        if (g_vm.frames[i].try_count > 0) return 1;
    return 0;
}

/* #407 residual: print a deferred uncaught-error report (message, source
 * excerpt + column caret, stack trace). rt_error/builtin_throw set
 * g_error_print_pending instead of printing while the VM is mid-dispatch;
 * the dispatch loop's CHECK_ERROR calls this with the live ip, which
 * points one opcode past the failing instruction — so ip-1 lands inside
 * the failing instruction's bytes and cols[]/lines[] carry its position.
 * The lines[off] == g_error_line guard suppresses the caret whenever the
 * offset disagrees with the reported line (JIT-advanced ip, builtin line
 * restamps), so a caret only ever prints on the correct source line. */
void vm_print_json_error(FILE *out, int error_col, int error_span) {
    strbuf js;
    strbuf_init(&js);
    strbuf_append(&js, "{\"version\":1,\"code\":\"");
    eigs_json_escape_append(&js, err_kind_name((ErrKind)g_error_kind), SIZE_MAX);
    strbuf_append(&js, "\",\"kind\":\"runtime\",\"message\":\"");
    eigs_json_escape_append(&js, g_error_raw, SIZE_MAX);
    strbuf_append(&js, "\",\"file\":\"");
    eigs_json_escape_append(&js, g_error_file, SIZE_MAX);
    strbuf_append_fmt(&js, "\",\"line\":%d,\"column\":%d,\"span\":%d,\"frames\":[",
                      g_error_line, error_col, error_span);
    if (eigs_current && eigs_current->vm) for (int i = g_vm.frame_count - 1; i >= 0; i--) {
        CallFrame *f = &g_vm.frames[i];
        const char *name = (f->chunk && f->chunk->name) ? f->chunk->name : "?";
        const char *file = (f->chunk && f->chunk->src && f->chunk->src->file)
                         ? f->chunk->src->file : "<native>";
        int line = 0;
        if (i == g_vm.frame_count - 1) line = g_vm.current_line;
        else if (f->chunk && f->ip) {
            long off = f->ip - f->chunk->code;
            if (off > 0) off--;
            if (off >= 0 && off < f->chunk->lines_len) line = f->chunk->lines[off];
        }
        if (i != g_vm.frame_count - 1) strbuf_append_char(&js, ',');
        strbuf_append(&js, "{\"file\":\"");
        eigs_json_escape_append(&js, file, SIZE_MAX);
        strbuf_append_fmt(&js, "\",\"line\":%d,\"function\":\"", line);
        eigs_json_escape_append(&js, name, SIZE_MAX);
        strbuf_append(&js, "\"}");
    }
    strbuf_append(&js, "]}\n");
    fputs(js.data, out);
    strbuf_free(&js);
}

static void vm_error_flush_pending(EigsChunk *chunk, const uint8_t *ip) {
    if (!g_error_print_pending) return;
    g_error_print_pending = 0;
    long error_off = -1;
    int error_col = 0, error_span = 0;
    if (chunk && ip && chunk->cols) {
        error_off = ip - chunk->code - 1;
        if (error_off >= 0 && error_off < chunk->lines_len &&
            chunk->lines[error_off] == g_error_line) {
            error_col = chunk->cols[error_off] + 1;
            error_span = 1;
        }
    }
    if (g_json_diagnostics) {
        vm_print_json_error(stderr, error_col, error_span);
        return;
    }
    fprintf(stderr, "%s\n", g_error_msg);
    if (chunk && ip && chunk->cols && chunk->src && chunk->src->text) {
        long off = ip - chunk->code - 1;
        if (off >= 0 && off < chunk->lines_len &&
            chunk->lines[off] == g_error_line)
            eigs_print_caret_src(stderr, chunk->src->text,
                                 g_error_line, chunk->cols[off]);
    }
    vm_print_stack_trace(stderr);
}

static int vm_handler_in_range(int base) {
    for (int i = g_vm.frame_count - 1; i >= base; i--)
        if (g_vm.frames[i].try_count > 0) return 1;
    return 0;
}

/* Type name for a stack slot, for error diagnostics. Returns a static
 * string (safe to hold across a decref). */
static const char *slot_type_name(EigsSlot s) {
    if (slot_is_null(s)) return "null";
    if (slot_is_ptr(s)) {
        Value *v = slot_as_ptr(s);
        if (!v || v->type == VAL_NULL) return "null";
        return val_type_name(v->type);
    }
    if (slot_is_bool(s)) return "bool";   /* #1637 */
    if (slot_is_f64(s)) return "num";     /* immediate double */
    if (slot_is_smi(s)) return "num";     /* #1758 (B): an int's type is "num" too */
    eigs_slot_refuse("slot_type_name", s);
}

/* #408: forward decls — the copying-stack save/restore and the "who is
 * running" helper live with the scheduler below vm_execute; vm_run_ex's
 * resume/suspend paths call them. */
/* The scheduler-slice hooks this dispatch loop calls are declared in
 * task.h (#744) — task.c owns them. */

/* vm_run_ex: the shared VM dispatch body. `resume` != NULL means resume a
 * suspended #408 task — restore its copying-stack slice onto the (empty) VM
 * and continue from the innermost frame's saved ip, instead of pushing a
 * fresh base frame. vm_run() is the ordinary fresh-entry wrapper. */
static Value *vm_run_ex(EigsChunk *chunk, Env *env, Task *resume,
                        int call_argc) {
    int base_frame;
    CallFrame *frame;
    uint8_t *ip;
    int current_line = 0;
    /* An uncaught error leaves the dispatch loop wherever it was raised, so
     * an `unobserved:` block it unwinds never runs OP_UNOBSERVED_END. A try
     * handler restores the depth it saved (#871); the uncaught halt restores
     * the depth at entry, or a REPL line or embedder eval that raised inside
     * the block leaves every later one unobserved (fuzz invariant harness,
     * 2026-10-12). */
    int entry_unobserved_depth = g_unobserved_depth;

    if (resume) {
        /* Resume: the scheduler only ever resumes a task at the outermost
         * level, so base_frame is 0. Restore frames+stack, then continue
         * from where task_yield/task_join left off (its placeholder result
         * already sits on the restored stack top). */
        base_frame = 0;
        task_restore_slice(resume);
        /* If this task was blocked in task_join / task_recv, fill the
         * placeholder on the stack top with the joinee's result (or re-raise
         * its error) / the delivered message. A task is blocked on at most one
         * of the two, so both are safe to run. */
        task_apply_join_result(resume);
        task_apply_recv_result(resume);
        frame = &g_vm.frames[g_vm.frame_count - 1];
        chunk = frame->chunk;
        ip = frame->ip;
        current_line = g_vm.current_line;
        goto vm_resume_dispatch;
    }

    base_frame = g_vm.frame_count; /* track entry point for re-entrant returns */
    /* Module-level slot promotion (Part B) AND nested entries from builtins
     * (e.g. call_eigs_fn, eval): if the chunk allocated slots past env->count
     * at compile time, reserve them now so OP_SET_LOCAL has a place to write.
     * Slot indices in bytecode are absolute env positions.
     * #1144: `env->count` here is a SHARED module env under MT — a worker's
     * load_file/import enters vm_execute while the main thread appends a
     * binding under g_module_env_lock. Read it through the same lock
     * (env_count_shared is a plain load for every non-root env and every
     * single-threaded state); env_reserve_slots re-checks under its own
     * hold, so this guard is purely the fast path. */
    if (chunk->local_count > env_count_shared(env)) {
        env_reserve_slots(env, chunk->local_count);
    }
    frame = &g_vm.frames[g_vm.frame_count++];
    /* Entry paths via vm_execute (thread_entry, call_eigs_fn, dispatch,
     * HTTP handlers, module-level) have already bound every param in
     * env before getting here. call_argc = param_count marks all slots
     * as caller-supplied so OP_DEFAULT_PARAM doesn't re-fire defaults
     * over them — and so a stale value left by a prior frame at this
     * depth can't clobber explicit args. */
    callframe_init(frame, chunk, env, NULL, 0, call_argc);
    /* #297: JIT hotness bookkeeping is shared per-chunk state and feeds JIT
     * compilation, which is gated off under MT (#296). Skip it while
     * multithreaded — pointless work, and the bare ++ / registry write race
     * with parallel workers running the same chunk. #408: also skip while a
     * cooperative task scheduler is active — task code runs interpreted so a
     * JIT thunk never runs mid-suspend (the "non-JIT suspending code" ruling,
     * coarsened for v1: V8 shipped un-optimized generators for years).
     * #940: nor inside sandbox_run — sandboxed code runs interpreted;
     * JIT-compiling attacker-controlled bytecode is attack surface. */
    if (!g_vm_multithreaded && !g_task_sched && !g_sandbox_active) {
        chunk->exec_count++;
        jit_register_chunk(chunk);
    }

    ip = frame->ip;

    /* Computed goto dispatch table. Every supported compiler (gcc, clang,
     * Apple clang, zig cc) defines __GNUC__; the switch fallback for other
     * compilers never compiled and was removed (#2642). */
    static void *dispatch_table[OP_COUNT] = {
        [OP_CONST] = &&lbl_CONST, [OP_NULL] = &&lbl_NULL,
        [OP_NUM_ZERO] = &&lbl_NUM_ZERO, [OP_NUM_ONE] = &&lbl_NUM_ONE,
        [OP_INT_ZERO] = &&lbl_INT_ZERO, [OP_INT_ONE] = &&lbl_INT_ONE,
        [OP_INT_CONST] = &&lbl_INT_CONST,
        [OP_TRUE] = &&lbl_TRUE, [OP_FALSE] = &&lbl_FALSE,
        [OP_ADD] = &&lbl_ADD, [OP_SUB] = &&lbl_SUB,
        [OP_MUL] = &&lbl_MUL, [OP_DIV] = &&lbl_DIV, [OP_MOD] = &&lbl_MOD,
        [OP_IDIV] = &&lbl_IDIV,
        [OP_BAND] = &&lbl_BAND, [OP_BOR] = &&lbl_BOR, [OP_BXOR] = &&lbl_BXOR,
        [OP_SHL] = &&lbl_SHL, [OP_SHR] = &&lbl_SHR,
        [OP_NEG] = &&lbl_NEG, [OP_NOT] = &&lbl_NOT, [OP_BNOT] = &&lbl_BNOT,
        [OP_EQ] = &&lbl_EQ, [OP_NE] = &&lbl_NE,
        [OP_LT] = &&lbl_LT, [OP_GT] = &&lbl_GT,
        [OP_LE] = &&lbl_LE, [OP_GE] = &&lbl_GE,
        [OP_GET_LOCAL] = &&lbl_GET_LOCAL, [OP_SET_LOCAL] = &&lbl_SET_LOCAL,
        [OP_SET_LOCAL_INTERNAL] = &&lbl_SET_LOCAL_INTERNAL,
        [OP_GET_NAME] = &&lbl_GET_NAME, [OP_SET_NAME] = &&lbl_SET_NAME,
        [OP_SET_NAME_LOCAL] = &&lbl_SET_NAME_LOCAL,
        [OP_SET_FN_NAME_LOCAL] = &&lbl_SET_FN_NAME_LOCAL,
        [OP_JUMP] = &&lbl_JUMP, [OP_JUMP_BACK] = &&lbl_JUMP_BACK,
        [OP_JUMP_IF_FALSE] = &&lbl_JUMP_IF_FALSE,
        [OP_JUMP_IF_TRUE] = &&lbl_JUMP_IF_TRUE,
        [OP_JUMP_IF_FALSE_PEEK] = &&lbl_JUMP_IF_FALSE_PEEK,
        [OP_JUMP_IF_TRUE_PEEK] = &&lbl_JUMP_IF_TRUE_PEEK,
        [OP_POP] = &&lbl_POP, [OP_DUP] = &&lbl_DUP, [OP_DUP2] = &&lbl_DUP2,
        [OP_CLOSURE] = &&lbl_CLOSURE, [OP_CALL] = &&lbl_CALL,
        [OP_RETURN] = &&lbl_RETURN, [OP_RETURN_NULL] = &&lbl_RETURN_NULL,
        [OP_LIST] = &&lbl_LIST, [OP_DICT] = &&lbl_DICT,
        [OP_INDEX_GET] = &&lbl_INDEX_GET, [OP_INDEX_SET] = &&lbl_INDEX_SET,
        [OP_DOT_GET] = &&lbl_DOT_GET, [OP_DOT_SET] = &&lbl_DOT_SET,
        [OP_ITER_SETUP] = &&lbl_ITER_SETUP, [OP_ITER_NEXT] = &&lbl_ITER_NEXT,
        [OP_LOOP_ENV_FRESH] = &&lbl_LOOP_ENV_FRESH,
        [OP_LOOP_ENV_END] = &&lbl_LOOP_ENV_END,
        [OP_LOOP_ENV_CLEAR] = &&lbl_LOOP_ENV_CLEAR,
        [OP_PREDICATE_SLOT] = &&lbl_PREDICATE_SLOT,
        [OP_PREDICATE_NAME] = &&lbl_PREDICATE_NAME,
        [OP_BREAK] = &&lbl_BREAK, [OP_CONTINUE] = &&lbl_CONTINUE,
        [OP_TRY_BEGIN] = &&lbl_TRY_BEGIN, [OP_TRY_END] = &&lbl_TRY_END,
        [OP_OBSERVE_ASSIGN] = &&lbl_OBSERVE_ASSIGN,
        [OP_OBSERVE_ASSIGN_LOCAL] = &&lbl_OBSERVE_ASSIGN_LOCAL,
        [OP_INTERROGATE] = &&lbl_INTERROGATE, [OP_PREDICATE] = &&lbl_PREDICATE,
        [OP_REPORT_SLOT] = &&lbl_REPORT_SLOT,
        [OP_REPORT_NAME] = &&lbl_REPORT_NAME,
        [OP_REPORT_VALUE_SLOT] = &&lbl_REPORT_VALUE_SLOT,
        [OP_REPORT_VALUE_NAME] = &&lbl_REPORT_VALUE_NAME,
        [OP_TRAJECTORY_SLOT] = &&lbl_TRAJECTORY_SLOT,
        [OP_TRAJECTORY_NAME] = &&lbl_TRAJECTORY_NAME,
        [OP_OBSERVE_VALUE_SLOT] = &&lbl_OBSERVE_VALUE_SLOT,
        [OP_OBSERVE_VALUE_NAME] = &&lbl_OBSERVE_VALUE_NAME,
        [OP_OBSERVE_NAME_POST] = &&lbl_OBSERVE_NAME_POST,
        [OP_UNOBSERVED_BEGIN] = &&lbl_UNOBSERVED_BEGIN,
        [OP_UNOBSERVED_END] = &&lbl_UNOBSERVED_END,
        [OP_LOOP_STALL_CHECK] = &&lbl_LOOP_STALL_CHECK,
        [OP_LOOP_CAP_CHECK] = &&lbl_LOOP_CAP_CHECK,
        [OP_LOOP_ENTER] = &&lbl_LOOP_ENTER,
        [OP_LOOP_STALL_NAMED] = &&lbl_LOOP_STALL_NAMED,
        [OP_LOOP_CAP_NAMED] = &&lbl_LOOP_CAP_NAMED,
        [OP_LOOP_ENTER_NAMED] = &&lbl_LOOP_ENTER_NAMED,
        [OP_LOOP_EXIT_NAMED] = &&lbl_LOOP_EXIT_NAMED,
        [OP_IMPORT] = &&lbl_IMPORT, [OP_MATCH] = &&lbl_MATCH,
        [OP_LISTCOMP_BEGIN] = &&lbl_LISTCOMP_BEGIN,
        [OP_LISTCOMP_APPEND] = &&lbl_LISTCOMP_APPEND,
        [OP_BINARY_LINE] = &&lbl_BINARY_LINE,
        [OP_BINARY_LINE_END] = &&lbl_BINARY_LINE_END,
        [OP_LINE] = &&lbl_LINE, [OP_WIDE] = &&lbl_WIDE,
        [OP_DISPATCH] = &&lbl_DISPATCH,
        [OP_LOCAL_DOT_GET] = &&lbl_LOCAL_DOT_GET,
        [OP_LOCAL_DOT_SET] = &&lbl_LOCAL_DOT_SET,
        [OP_LOCAL_IDX_GET] = &&lbl_LOCAL_IDX_GET,
        [OP_LOCAL_IDX_DOT_GET] = &&lbl_LOCAL_IDX_DOT_GET,
        [OP_LOCAL_IDX_DOT_SET] = &&lbl_LOCAL_IDX_DOT_SET,
        [OP_INTERROGATE_NAMED] = &&lbl_INTERROGATE_NAMED,
        [OP_INTERROGATE_NAMED_AT] = &&lbl_INTERROGATE_NAMED_AT,
        [OP_INTERROGATE_NAMED_WHEN] = &&lbl_INTERROGATE_NAMED_WHEN,
        [OP_DEFAULT_PARAM] = &&lbl_DEFAULT_PARAM,
        [OP_DESTRUCTURE_UNPACK] = &&lbl_DESTRUCTURE_UNPACK,
        [OP_SLICE_GET] = &&lbl_SLICE_GET,
    };
    #define CHECK_ERROR() do { \
        while (__builtin_expect(g_has_error, 0)) { \
            vm_error_flush_pending(chunk, ip);   /* #407: uncaught print + caret */ \
            if (frame->try_count > 0 && !g_exit_requested) { \
                g_has_error = 0; \
                g_try_depth--; \
                frame->try_count--; \
                uint8_t *_catch_ip = frame->try_handlers[frame->try_count].catch_ip; \
                int _catch_bp = frame->try_handlers[frame->try_count].catch_bp; \
                Env *_catch_env = frame->try_handlers[frame->try_count].env; \
                g_unobserved_depth = \
                    frame->try_handlers[frame->try_count].unobs_depth;  /* #871 */ \
                frame->is_try = (frame->try_count > 0); \
                while (g_vm.sp > _catch_bp) val_decref(vm_pop()); \
                /* An exception can cross a comprehension, catch, or loop \
                 * lexical environment. Restore the handler's environment \
                 * before its body runs; captured children remain alive. */ \
                while (frame->env != _catch_env) { \
                    Env *_inner = frame->env; \
                    Env *_parent = _inner->parent; \
                    env_incref(_parent); \
                    frame->env = _parent; \
                    env_decref(_inner); \
                } \
                vm_push(vm_take_error_value()); \
                ip = _catch_ip; \
            } else if (g_exit_requested || !vm_handler_in_range(base_frame)) { \
                /* Uncaught: no try anywhere in this vm_run's frames. Stop \
                 * the dispatch loop instead of continuing with null (which \
                 * cascades — see stack-overflow). g_has_error stays set so \
                 * a re-entrant caller, or main, sees the failure. */ \
                goto vm_error_halt; \
            } else { \
                /* #322: error set, no handler in THIS frame, but one exists in \
                 * an OUTER frame. The error must unwind to it — NOT keep running \
                 * this function's remaining statements. Pop this frame (mirror \
                 * vm_error_halt's per-frame drain: drain its stack window, free \
                 * an owned env, restore its loop-stall globals, drop its chunk \
                 * ref), restore the caller as the current frame, and loop to \
                 * re-check there (catch if the caller has a handler, else unwind \
                 * further). vm_handler_in_range being true guarantees a frame \
                 * below the top, so frame_count-1 stays >= base_frame. */ \
                while (g_vm.sp > frame->bp) slot_decref(g_vm.stack[--g_vm.sp]); \
                if (frame->owns_env) env_decref(frame->env); \
                g_loop_stall_count = frame->saved_stall_count; \
                g_loop_iterations  = frame->saved_loop_iter; \
                g_sandbox_loop_iterations = frame->saved_sandbox_loop_iter; \
                chunk_decref(frame->chunk); \
                g_vm.frame_count--; \
                frame = &g_vm.frames[g_vm.frame_count - 1]; \
                ip = frame->ip; \
                chunk = frame->chunk; \
            } \
        } \
    } while(0)
    #define POLL_STATE_EXIT() do { \
        if (__builtin_expect(!g_exit_requested && \
                g_exit_latched, 0)) { \
            int _state_exit_code; \
            if (eigs_state_exit_requested(eigs_current->state, \
                                          &_state_exit_code)) { \
                g_exit_code = _state_exit_code; \
                g_exit_requested = 1; \
                g_has_error = 1; \
            } \
        } \
    } while(0)
    #define DISPATCH() do { \
        CHECK_ERROR(); \
        if (__builtin_expect(g_sandbox_active, 0) && \
            !vm_sandbox_work_charge(1)) goto vm_error_halt; \
        goto *dispatch_table[*ip++]; \
    } while(0)
    #define CASE(op) lbl_##op

vm_resume_dispatch:   /* #408 resume lands here: ip/frame/chunk restored above */
    POLL_STATE_EXIT();
    DISPATCH();

    /* ---- Constants ---- */

    CASE(CONST): {
        uint16_t idx = read_u16(ip); ip += 2;
        Value *v = chunk->constants[idx];
        /* Numeric constants without observer state ship as immediates —
         * skips an incref/decref pair on every push/pop. */
        if (v->type == VAL_FLOAT) {
            vm_push_slot(slot_from_f64(VAL_F64_RAW(v)));
        } else {
            val_incref(v);
            vm_push(v);
        }
        DISPATCH();
    }

    CASE(INT_ZERO): {
        vm_push_slot(slot_from_int(0));
        DISPATCH();
    }
    CASE(INT_ONE): {
        vm_push_slot(slot_from_int(1));
        DISPATCH();
    }
    CASE(INT_CONST): {
        uint16_t idx = read_u16(ip); ip += 2;
        Value *v = chunk->constants[idx];
        int64_t i = VAL_I64_RAW(v);  /* verifier: OP_INT_CONST requires VAL_INT */
        if (i >= SLOT_SMI_MIN && i <= SLOT_SMI_MAX) vm_push_slot(slot_from_int(i));
        else { val_incref(v); vm_push(v); }
        DISPATCH();
    }

    CASE(NULL): {
        vm_push_slot(slot_null());
        DISPATCH();
    }

    CASE(NUM_ZERO): {
        vm_push_slot(slot_from_f64(0.0));
        DISPATCH();
    }

    CASE(NUM_ONE): {
        vm_push_slot(slot_from_f64(1.0));
        DISPATCH();
    }

    CASE(TRUE): {                       /* #1637 */
        vm_push_slot(slot_true());
        DISPATCH();
    }

    CASE(FALSE): {                      /* #1637 */
        vm_push_slot(slot_false());
        DISPATCH();
    }

    /* ---- Arithmetic ---- */

    /* NUM_REUSE — retained for slow-path fallbacks that allocate via
     * make_float then realize they could have mutated in place. The hot
     * arith fast path no longer needs it: immediate doubles have no
     * refcount and heap-num results are emitted as immediates. */
#define NUM_REUSE(v) ((v)->type == VAL_FLOAT && (v)->refcount == 1)

    /* Stack-top fast path: read two slots, extract doubles from either
     * immediate or heap VAL_FLOAT form, compute. Result is wrapped as a
     * heap Value (via make_float or in-place NUM_REUSE). Immediates aren't
     * emitted until B-3 audits every vm_peek caller for immediate-safe
     * refcount handling. */
#define ARITH_FAST(OP, UF) do { \
    EigsSlot _bs = g_vm.stack[g_vm.sp - 1]; \
    EigsSlot _as = g_vm.stack[g_vm.sp - 2]; \
    double _ad, _bd; \
    if (__builtin_expect(slot_f64_value(_as, &_ad) & slot_f64_value(_bs, &_bd), 1)) { \
        double _r = eigs_math_result(_ad OP _bd); \
        if ((UF) && _r == 0.0 && _ad != 0.0 && _bd != 0.0) \
            g_math_flags |= EIGS_MATH_UNDERFLOW; \
        if (slot_is_ptr(_as)) { \
            Value *_a = slot_as_ptr(_as); \
            if (NUM_REUSE(_a)) { \
                VAL_F64_RAW(_a) = _r; \
                slot_decref(_bs); \
                g_vm.sp--; \
                DISPATCH(); \
            } \
        } \
        if (slot_is_ptr(_bs)) { \
            Value *_b = slot_as_ptr(_bs); \
            if (NUM_REUSE(_b)) { \
                VAL_F64_RAW(_b) = _r; \
                g_vm.stack[g_vm.sp - 2] = _bs; \
                slot_decref(_as); \
                g_vm.sp--; \
                DISPATCH(); \
            } \
        } \
        slot_decref(_as); slot_decref(_bs); \
        g_vm.stack[g_vm.sp - 2] = slot_from_f64(_r); \
        g_vm.sp--; \
        DISPATCH(); \
    } \
} while(0)

    /* Float first, then exact integer slots. A small integer result is an
     * SMI; only a result outside the SMI range allocates. This is the basic
     * interpreter producer (§2.1); native JIT/leaf int paths remain R5. */
#define INT_ARITH(OP) do { \
    EigsSlot _as = g_vm.stack[g_vm.sp - 2], _bs = g_vm.stack[g_vm.sp - 1]; \
    int64_t _ai, _bi; \
    if (slot_int_value(_as, &_ai) && slot_int_value(_bs, &_bi)) { \
        EigsSlot _r = vm_int_arith(_ai, _bi, (OP)[0], current_line); \
        slot_decref(_as); slot_decref(_bs); \
        g_vm.stack[g_vm.sp - 2] = _r; \
        g_vm.sp--; \
        DISPATCH(); \
    } \
} while (0)

    CASE(ADD): {
        ARITH_FAST(+, 0); INT_ARITH("+");
        EigsSlot b = g_vm.stack[g_vm.sp - 1], a = g_vm.stack[g_vm.sp - 2];
        EigsSlot r = eigs_op_binary(EIGS_OP_ADD, a, b);
        slot_decref(a); slot_decref(b); g_vm.stack[g_vm.sp - 2] = r; g_vm.sp--; DISPATCH();
    }

#define NUM_BINOP(NAME, OP, OPNAME, UF, PUBLIC_OP) \
    CASE(NAME): { ARITH_FAST(OP, UF); INT_ARITH(OPNAME); \
        EigsSlot _b = g_vm.stack[g_vm.sp - 1], _a = g_vm.stack[g_vm.sp - 2]; \
        EigsSlot _r = eigs_op_binary((PUBLIC_OP), _a, _b); \
        slot_decref(_a); slot_decref(_b); g_vm.stack[g_vm.sp - 2] = _r; g_vm.sp--; DISPATCH(); }

    /* UF selector: only * and / can reach zero from nonzero operands.
     * `5 - 5 == 0` is exact cancellation, so SUB/ADD pass 0 and the
     * check folds away at compile time. Kept as a parameter on the
     * SHARED macro rather than a MUL-only copy: a duplicated
     * expansion drifts from ARITH_FAST the first time anyone edits it,
     * and the perf measurement that might have justified the copy could
     * not resolve an effect this small on this hardware (see PR). */
    NUM_BINOP(SUB, -, "-", 0, EIGS_OP_SUB)
    NUM_BINOP(MUL, *, "*", 1, EIGS_OP_MUL)

    CASE(DIV): {
        EigsSlot b = g_vm.stack[g_vm.sp - 1], a = g_vm.stack[g_vm.sp - 2];
        EigsSlot r = eigs_op_binary(EIGS_OP_DIV, a, b);
        slot_decref(a); slot_decref(b); g_vm.stack[g_vm.sp - 2] = r; g_vm.sp--; DISPATCH();
    }

    CASE(IDIV): {
        EigsSlot b = g_vm.stack[g_vm.sp - 1], a = g_vm.stack[g_vm.sp - 2];
        EigsSlot r = eigs_op_binary(EIGS_OP_IDIV, a, b);
        slot_decref(a); slot_decref(b); g_vm.stack[g_vm.sp - 2] = r; g_vm.sp--; DISPATCH();
    }

    CASE(MOD): {
        EigsSlot b = g_vm.stack[g_vm.sp - 1], a = g_vm.stack[g_vm.sp - 2];
        EigsSlot r = eigs_op_binary(EIGS_OP_MOD, a, b);
        slot_decref(a); slot_decref(b); g_vm.stack[g_vm.sp - 2] = r; g_vm.sp--; DISPATCH();
    }

/* #1758 N8: exact int64 operands (#1740), integer results, Lua shifts.
 * Both popped operands are owned, including boxed ints on raise paths. */
#define INT_BINOP_R(NAME, PUBLIC_OP, EXPR) \
    CASE(NAME): { \
        EigsSlot _bs = g_vm.stack[g_vm.sp - 1]; \
        EigsSlot _as = g_vm.stack[g_vm.sp - 2]; \
        int64_t _ai, _bi; EigsSlot _r; \
        if (slot_int_value(_as, &_ai) && slot_int_value(_bs, &_bi)) \
            _r = slot_from_int(EXPR); \
        else _r = eigs_op_binary((PUBLIC_OP), _as, _bs); \
        slot_decref(_as); slot_decref(_bs); \
        g_vm.stack[g_vm.sp - 2] = _r; \
        g_vm.sp--; \
        DISPATCH(); \
    }

    INT_BINOP_R(BAND, EIGS_OP_BAND, _ai & _bi)
    INT_BINOP_R(BOR, EIGS_OP_BOR, _ai | _bi)
    INT_BINOP_R(BXOR, EIGS_OP_BXOR, _ai ^ _bi)
    INT_BINOP_R(SHL, EIGS_OP_SHL, eigs_bit_shift(_ai, _bi, 0))
    INT_BINOP_R(SHR, EIGS_OP_SHR, eigs_bit_shift(_ai, _bi, 1))

    /* ---- Unary ---- */

    CASE(NEG): {
        /* Fast paths as on main: a double, or an int other than INT64_MIN.
         * Every other operand (INT64_MIN, a non-number) is the export's. */
        EigsSlot s = g_vm.stack[g_vm.sp - 1];
        double d;
        if (__builtin_expect(slot_f64_value(s, &d), 1)) {
            d = eigs_math_result(-d);
            if (slot_is_ptr(s)) {
                Value *v = slot_as_ptr(s);
                if (NUM_REUSE(v)) { VAL_F64_RAW(v) = d; DISPATCH(); }
            }
            slot_decref(s);
            g_vm.stack[g_vm.sp - 1] = slot_from_f64(d);
            DISPATCH();
        }
        int64_t i;
        if (slot_int_value(s, &i) && i != INT64_MIN) {
            slot_decref(s);
            g_vm.stack[g_vm.sp - 1] = slot_from_int(-i);
            DISPATCH();
        }
        EigsSlot r = eigs_op_unary(EIGS_OP_NEG, s); slot_decref(s); g_vm.stack[g_vm.sp - 1] = r; DISPATCH();
    }

    CASE(NOT): {
        /* As on main: truthiness inline; it has no slow path. */
        EigsSlot s = g_vm.stack[g_vm.sp - 1];
        int t = slot_truthy(s);
        slot_decref(s);
        g_vm.stack[g_vm.sp - 1] = slot_from_bool(!t);   /* #1637 */
        DISPATCH();
    }

    CASE(BNOT): {
        EigsSlot s = g_vm.stack[g_vm.sp - 1];
        /* An SMI owns nothing: invert it here, as main's vm_bit_operand path
         * did, instead of paying the export's call and classification
         * (+26 instructions per ~, #2512 round 6). */
        if (slot_is_smi(s)) { g_vm.stack[g_vm.sp - 1] = slot_from_int(~slot_smi_val(s)); DISPATCH(); }
        EigsSlot r = eigs_op_unary(EIGS_OP_BNOT, s);
        slot_decref(s);
        g_vm.stack[g_vm.sp - 1] = r;
        DISPATCH();
    }

    /* ---- Comparison ---- */

/* Fast paths as on main c35118f9: two SMIs (immediates, nothing to release)
 * and two doubles (C's comparison is IEEE: NaN is unequal and unordered).
 * The double test is false for an int, so a mixed or boxed-int pair, a string
 * pair and every error go to the shared out-of-line functions above.
 * Equality was 10-12% slower with the generic int test (which also reads a
 * heap box) plus two releases here. */
#define GENERIC_CMP(NAME, PUBLIC_OP, TEST, RAW_BITS, ORDERED) \
    CASE(NAME): { EigsSlot _b = g_vm.stack[g_vm.sp - 1], _a = g_vm.stack[g_vm.sp - 2]; \
        if (slot_is_smi(_a) && slot_is_smi(_b)) { \
            g_vm.stack[g_vm.sp - 2] = slot_from_bool((RAW_BITS) ? (_a.u TEST _b.u) : \
                                                     (slot_smi_val(_a) TEST slot_smi_val(_b))); \
            g_vm.sp--; DISPATCH(); } \
        double _ad, _bd; \
        if (__builtin_expect(slot_f64_value(_a, &_ad) & slot_f64_value(_b, &_bd), 1)) { \
            slot_decref(_a); slot_decref(_b); g_vm.stack[g_vm.sp - 2] = slot_from_bool(_ad TEST _bd); \
            g_vm.sp--; DISPATCH(); } \
        EigsSlot _r; \
        if (ORDERED) { _r = ordered_comparison((PUBLIC_OP), _a, _b); slot_decref(_a); slot_decref(_b); } \
        else _r = vm_cmp_rest((PUBLIC_OP), _a, _b); /* consumes both */ \
        g_vm.stack[g_vm.sp - 2] = _r; g_vm.sp--; DISPATCH(); }
/* An SMI's encoding is canonical, so == and != compare the raw bits (as on
 * main, RAW_BITS 1); an ordering needs the sign-extended value. */
    GENERIC_CMP(EQ, EIGS_OP_EQ, ==, 1, 0)
    GENERIC_CMP(NE, EIGS_OP_NE, !=, 1, 0)
    GENERIC_CMP(LT, EIGS_OP_LT, <, 0, 1)
    GENERIC_CMP(GT, EIGS_OP_GT, >, 0, 1)
    GENERIC_CMP(LE, EIGS_OP_LE, <=, 0, 1)
    GENERIC_CMP(GE, EIGS_OP_GE, >=, 0, 1)

    /* ---- Variables ---- */

    CASE(GET_LOCAL): {
        uint16_t slot = read_u16(ip); ip += 2;
        /* Read from the function's original env (not loop-fresh child).
         * Slot-direct: an immediate-num binding pushes immediate (no
         * allocation); a heap binding pushes by incref. */
        Env *e = frame->fn_env;
        if ((int)slot < e->count) {
            EigsSlot s = e->values[slot];
            slot_incref(s);
            vm_push_slot(s);
        } else {
            /* Out-of-range read -> null. Until #1661 this was LOAD-BEARING
             * (#348 tried to make it an error and 18 call-semantics checks
             * failed): an underfed call to a defaults-free function bound
             * only argc slots, and a missing parameter read resolved HERE.
             * The JIT's GET_LOCAL has no such bounds check and read a stale
             * freelist slot instead — a use-after-free. Every call entry now
             * null-fills [argc, param_count), so compiler-emitted reads stay
             * in range; this null remains the interpreter's guard for
             * hand-built bytecode. Only SET is a hard error (below). */
            vm_push_slot(slot_null());
        }
        DISPATCH();
    }

    CASE(SET_LOCAL): {
        uint16_t slot = read_u16(ip); ip += 2;
        if (__builtin_expect(g_trace_hist, 0)) vm_trace_local_slot(chunk, slot);
        Env *e = frame->fn_env;
        if ((int)slot < e->count) {
            vm_store_local_slot(e, (int)slot, g_vm.stack[g_vm.sp - 1], 1);
        } else {
            /* #348: an out-of-range slot used to DROP the write silently
             * (the assigned variable simply never existed). Compiler-emitted
             * writes are always backed (body locals size the call env;
             * defaults-bearing chunks get their param slots reserved), so
             * this is hand-built bytecode (vm_run_bytecode descriptors) with
             * a bad or missing local_names table. Loud and catchable.
             * NOTE: the GET side above deliberately stays a silent null —
             * that path is the missing-parameter-reads-null semantics. */
            rt_error(EK_INTERNAL, current_line,
                          "SET_LOCAL slot %d out of range (env has %d slots)",
                          (int)slot, e->count);
        }
        DISPATCH();
    }

    CASE(SET_LOCAL_INTERNAL): {
        uint16_t slot = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        if ((int)slot < e->count) {
            vm_store_local_slot(e, (int)slot, g_vm.stack[g_vm.sp - 1], 0);
        } else {
            rt_error(EK_INTERNAL, current_line,
                     "SET_LOCAL_INTERNAL slot %d out of range (env has %d slots)",
                     (int)slot, e->count);
        }
        DISPATCH();
    }

    CASE(GET_NAME): {
        uint16_t idx = read_u16(ip); ip += 2;
        EnvIC *ic = &chunk->env_ic[idx];
        Env *start = frame->env;
        /* IC fast path: same starting env, both starting and target env
         * binding_version unmoved since cache population. walk_depth ∈ {0,1}. */
        if (__builtin_expect(ic->starting_env == start &&
                             ic->starting_ver == start->binding_version, 1)) {
            Env *target = ic->walk_depth ? start->parent : start;
            if (__builtin_expect(target && target->binding_version == ic->target_ver, 1)) {
                EigsSlot s = target->values[ic->slot_idx];
                slot_incref(s);
                vm_push_slot(s);
#ifdef EIGS_IC_HITCOUNT
                EIGS_IC_HIT(05);
#endif
                DISPATCH();
            }
        }
        /* Slow path: chain walk; populate IC if depth ≤ 1. */
        const char *name = chunk->const_interns[idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
        int slot_idx, depth;
        EigsSlot s;
        /* #1171: the value comes back COUNTED, its reference taken inside
         * the hold that found it. Loading the slot after the hold was
         * released let another thread's rebind free the value between the
         * load and the incref, and this thread then called freed memory. */
        Env *target = env_resolve_chain_ref(start, name, h, &slot_idx, &depth, &s);
        if (!target) {
            eigs_raise_missing_name(name, current_line,
                                    vm_missing_module(frame->env, chunk));
            vm_push_slot(slot_null());
            DISPATCH();
        }
        /* #297: the inline cache is shared per-chunk state; don't populate it
         * while multithreaded (parallel workers would race, and a torn write
         * risks a wrong cache hit when two threads share an env). The fast-path
         * read stays: it just misses under MT, because the hit path reads with
         * no lock and so must never see a shared env another thread can
         * rebind. Entries filled BEFORE the first spawn are made to miss by
         * env_mt_invalidate_shared_caches (#1171). Applies to every IC-write
         * site below too. */
        if (!g_vm_multithreaded && depth <= 1) {
            ic->starting_env = start;
            ic->starting_ver = start->binding_version;
            ic->target_ver   = target->binding_version;
            ic->slot_idx     = slot_idx;
            ic->walk_depth   = (uint8_t)depth;
        }
        vm_push_slot(s);
        DISPATCH();
    }

    CASE(SET_NAME): {
        uint16_t idx = read_u16(ip); ip += 2;
        if (__builtin_expect(g_trace_hist, 0)) {
            vm_trace_assign(chunk, chunk->const_interns[idx], g_vm.stack[g_vm.sp - 1]);
        }
        EnvIC *ic = &chunk->env_ic[idx];
        Env *start = frame->env;
        EigsSlot s = g_vm.stack[g_vm.sp - 1];
        if (__builtin_expect(ic->starting_env == start &&
                             ic->starting_ver == start->binding_version, 1)) {
            Env *target = ic->walk_depth ? start->parent : start;
            /* A GET_NAME cache may target the sealed builtin layer. */
            if (__builtin_expect(target && target != g_builtin_env &&
                                 target->binding_version == ic->target_ver, 1)) {
                env_store_slot(target, ic->slot_idx, s);   /* + assign_counts (#1171) */
#ifdef EIGS_IC_HITCOUNT
                EIGS_IC_HIT(06);
#endif
                DISPATCH();
            }
        }
        const char *name = chunk->const_interns[idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
        int slot_idx, depth;
        Env *target = env_resolve_store(start, name, h, &slot_idx, &depth);
        if (target) {
            env_store_slot(target, slot_idx, s);   /* + assign_counts (#1171) */
            if (!g_vm_multithreaded && depth <= 1) {   /* #297: see above */
                ic->starting_env = start;
                ic->starting_ver = start->binding_version;
                ic->target_ver   = target->binding_version;
                ic->slot_idx     = slot_idx;
                ic->walk_depth   = (uint8_t)depth;
            }
            DISPATCH();
        }
        /* Not found anywhere — create it in the nearest enclosing NON-loop
         * scope (#959), then populate IC. */
        env_set_local_pre_interned_slot(env_binding_home(start), name, chunk->intern_tbl, h, s);
        Env *t2 = env_resolve_chain(start, name, h, &slot_idx, &depth);
        if (!g_vm_multithreaded && t2 && t2 == start) {   /* #297: see above */
            ic->starting_env = start;
            ic->starting_ver = start->binding_version;
            ic->target_ver   = start->binding_version;
            ic->slot_idx     = slot_idx;
            ic->walk_depth   = 0;
        }
        DISPATCH();
    }

    CASE(SET_NAME_LOCAL): {
        uint16_t idx = read_u16(ip); ip += 2;
#ifdef EIGS_IC_HITCOUNT
        if (getenv("EIGS_IC_HELPER_ONLY")) {
            frame->ip = ip;
            jit_helper_set_name_local(chunk, idx);
            DISPATCH();
        }
#endif
        if (__builtin_expect(g_trace_hist, 0)) {
            vm_trace_assign(chunk, chunk->const_interns[idx], g_vm.stack[g_vm.sp - 1]);
        }
        EnvIC *ic = &chunk->env_ic[idx];
        Env *start = frame->env;
        EigsSlot s = g_vm.stack[g_vm.sp - 1];
        if (__builtin_expect(ic->starting_env == start &&
                             ic->starting_ver == start->binding_version &&
                             ic->walk_depth == 0 &&
                             ic->target_ver == start->binding_version, 1)) {
            env_store_slot(start, ic->slot_idx, s);   /* + assign_counts (#1171) */
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT(07);
#endif
            DISPATCH();
        }
        const char *name = chunk->const_interns[idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
        env_set_local_pre_interned_slot(start, name, chunk->intern_tbl, h, s);
        int slot_idx, depth;
        Env *target = env_resolve_chain(start, name, h, &slot_idx, &depth);
        if (!g_vm_multithreaded && target && target == start) {   /* #297: see above */
            ic->starting_env = start;
            ic->starting_ver = start->binding_version;
            ic->target_ver   = start->binding_version;
            ic->slot_idx     = slot_idx;
            ic->walk_depth   = 0;
        }
        DISPATCH();
    }

    CASE(SET_FN_NAME_LOCAL): {
        /* Like SET_NAME_LOCAL but pins the write to frame->fn_env rather than
         * frame->env. The compiler emits this for interrogated/captured/
         * local_only names inside a function so that assignments from nested
         * loop or scope envs still update the function's binding (see #129b:
         * unobserved+for+interrogated accumulator otherwise wrote to the
         * per-iteration loop env and the outer binding never moved).
         * Imported entry chunks instead honor nearer loop-local bindings;
         * their bounded lookup still cannot escape into the importer. */
        uint16_t idx = read_u16(ip); ip += 2;
#ifdef EIGS_IC_HITCOUNT
        if (getenv("EIGS_IC_HELPER_ONLY")) {
            frame->ip = ip;
            jit_helper_set_fn_name_local(chunk, idx);
            DISPATCH();
        }
#endif
        if (__builtin_expect(g_trace_hist, 0)) {
            vm_trace_assign(chunk, chunk->const_interns[idx], g_vm.stack[g_vm.sp - 1]);
        }
        EnvIC *ic = &chunk->env_ic[idx];
        Env *target = fn_name_write_target(chunk, frame, idx);
        EigsSlot s = g_vm.stack[g_vm.sp - 1];
        if (__builtin_expect(ic->starting_env == target &&
                             ic->starting_ver == target->binding_version &&
                             ic->walk_depth == 0 &&
                             ic->target_ver == target->binding_version, 1)) {
            env_store_slot(target, ic->slot_idx, s);   /* + assign_counts (#1171) */
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT(08);
#endif
            DISPATCH();
        }
        const char *name = chunk->const_interns[idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
        env_set_local_pre_interned_slot(target, name, chunk->intern_tbl, h, s);
        int slot_idx, depth;
        Env *resolved = env_resolve_chain(target, name, h, &slot_idx, &depth);
        if (!g_vm_multithreaded && resolved && resolved == target) {   /* #297: see above */
            ic->starting_env = target;
            ic->starting_ver = target->binding_version;
            ic->target_ver   = target->binding_version;
            ic->slot_idx     = slot_idx;
            ic->walk_depth   = 0;
        }
        DISPATCH();
    }

    /* ---- Control flow ---- */

    CASE(JUMP): {
        uint16_t offset = read_u16(ip); ip += 2;
        ip += offset;
        DISPATCH();
    }

    CASE(JUMP_BACK): {
        uint16_t offset = read_u16(ip); ip += 2;
        ip -= offset;
        /* A worker's state-wide exit must stop CPU-bound peers, but polling
         * it from CHECK_ERROR made every opcode pay for an atomic acquire
         * load. Every unbounded bytecode path crosses a back edge, so use the
         * existing loop safepoint instead; blocking builtins are woken by the
         * request itself. This keeps straight-line dispatch at its former
         * cost while retaining prompt interruption of busy loops. */
        if (__builtin_expect(g_vm_multithreaded, 0)) POLL_STATE_EXIT();
        if (__builtin_expect(g_exit_requested, 0)) DISPATCH();
        /* Async abort: poll the embedder's registered flag on the one
         * opcode every loop crosses. Consume the flag (edge, not level)
         * so the abort kills exactly one eval. #410: the pointer is
         * never NULL (sentinel when unregistered), so this is a single
         * deref — the same check the JIT emits at native back-edges. */
        if (__builtin_expect(*g_vm_abort_flag, 0)) {
            *g_vm_abort_flag = 0;
            rt_error(EK_INTERRUPT, current_line, "aborted");
            DISPATCH();
        }
        /* #940: the sandbox loop budget is enforced at the back edge
         * itself, not only at OP_LOOP_CAP_CHECK / OP_LOOP_STALL_CHECK —
         * those are emitted by the compiler, and an ASSEMBLED chunk owes
         * nobody a cap check, so a bare back edge crossed no budget at
         * all and spun past max_iterations forever (DoS). A second
         * counter, not g_loop_iterations: a compiler-emitted loop crosses
         * BOTH a cap check and a back edge per iteration, so one shared
         * counter would halve the documented max_iterations and break
         * #772's semantics. Two counters against one budget, whichever
         * trips first — compiler output trips at the cap check at exactly
         * the documented max; assembled chunks trip here. Armed exactly
         * inside sandbox_run (builtins.c sets g_sandbox_loop_max
         * unconditionally), so outside the sandbox this is a load+test
         * adjacent to the abort poll above. Saved/restored at the sandbox
         * boundary only, never per call frame — or a chunk would reset
         * its own budget by calling a function. There is no graceful exit
         * here: a bare back edge has no compiler-emitted exit offset, so
         * the trip raises like the abort above and unwinds through
         * CHECK_ERROR. */
        if (g_sandbox_loop_max) {
            g_loop_backedge_count++;
            if (g_loop_backedge_count >= g_sandbox_loop_max) {
                g_sandbox_cap_hit = 1;
                rt_error(EK_SANDBOX, current_line,
                         "sandbox loop budget exceeded (%d back-edge iterations)",
                         g_sandbox_loop_max);
                DISPATCH();
            }
        }
        /* Hotness signal: this is the back-edge of every while/for body.
         * Tracking iterations here lets jit_try_compile_chunk gate on
         * "chunk that loops a lot" in addition to "chunk that's called
         * a lot." Wraparound is benign — at threshold-trip granularity
         * the chunk gets JIT'd either way. */
        /* #297: the back-edge hotness counter + OSR machinery is shared
         * per-chunk JIT state. Compilation is already gated off under MT
         * (#296); skip the counter and the OSR slot scan/execute too while
         * multithreaded so parallel workers running the same chunk don't race
         * on back_edge_count / jit_osr (they interpret hot loops instead).
         * #533: ALSO skip while a cooperative task scheduler is active — the
         * #408 ruling is that task code runs interpreted, but only the
         * fresh-entry gate enforced it. A task loop crossing the OSR
         * threshold was JIT'd MID-TASK, and jit_helper_call has no suspend
         * check: a blocking task_recv's placeholder null flowed on as the
         * received message and the leaked suspend flag fired at a random
         * later call site — state corruption after ~OSR-threshold
         * iterations (first seen as liferaft node tasks dying en masse).
         * #940: nor inside sandbox_run — sandboxed code runs interpreted. */
        if (!g_vm_multithreaded && !g_task_sched &&
            !g_sandbox_active) {
        chunk->back_edge_count++;

        /* OSR trigger. For "called once, loops a lot" chunks (the gauntlet
         * top-level being the motivating case) exec_count stays at 1, so
         * the from-zero JIT gate never fires. Once back_edge_count crosses
         * the OSR threshold we attempt a compile starting at the current
         * loop header (the post-jump-back ip). If a thunk is ready for
         * this header, hand off into native: sync ip → frame->ip, run,
         * then re-import the advance.
         *
         * Stage 5g: one slot per loop header (JIT_OSR_SLOTS max), scanned
         * linearly. The old single slot let whichever loop crossed the
         * threshold FIRST own native execution forever — bench_dmg_shape's
         * 65k-iteration setup loop pinned it and the 500k-iteration main
         * loop ran interpreted for good. Failed offsets keep their slot
         * (state 1) so they cannot retry-storm; when all slots are taken,
         * additional loop headers simply stay interpreted. */
        /* #739: read the per-STATE threshold, don't cache it in a function
         * static. The static was filled by whichever state crossed a back edge
         * FIRST and then froze process-wide, defeating the per-state JIT tuning
         * eigenscript.h advertises ("so two co-located embedded states can tune
         * independently") — entry and iter thresholds are per-state; only OSR
         * opted out. g_osr_threshold is a bridge macro, so this is one load off
         * eigs_current, not the getenv the static was avoiding. */
        {
            int t_off = (int)(ip - chunk->code);
            int osr_hit = -1, osr_free = -1;
            for (int k = 0; k < JIT_OSR_SLOTS; k++) {
                uint8_t st = chunk->jit_osr[k].state;
                if (st == 0) { if (osr_free < 0) osr_free = k; continue; }
                if (chunk->jit_osr[k].entry_offset == t_off) {
                    osr_hit = (st == 2) ? k : -2;  /* -2: failed here before */
                    break;
                }
            }
            if (osr_hit == -1 && osr_free >= 0 &&
                chunk->back_edge_count >= (uint32_t)g_osr_threshold) {
                jit_try_compile_chunk_osr(chunk, t_off, osr_free);
                if (chunk->jit_osr[osr_free].state == 2)
                    osr_hit = osr_free;
            }
            if (osr_hit >= 0 && chunk->jit_osr[osr_hit].code) {
            frame->ip = ip;
            jit_call(chunk->jit_osr[osr_hit].code);
            if (chunk->jit_osr[osr_hit].advance == -1) {
                /* Stage 4s: OSR thunk hit OP_RETURN. Same shape as the
                 * OP_CALL hook: result already on caller's stack, frame
                 * popped. Resync, or return to C if below base_frame.
                 * The popped frame's chunk ref is ours to drop (deferred
                 * past the epilogue's jit_osr_advance write). */
                chunk_decref(chunk);
                if (g_vm.frame_count <= base_frame) {
                    EigsSlot result_s = g_vm.stack[--g_vm.sp];
                    /* Transfer the slot's owned ref into a Value*: the one conversion,
                     * with its #1758 int arm (it was spelled out at four sites). */
                    return slot_bridge_unwrap(result_s);
                }
                frame = &g_vm.frames[g_vm.frame_count - 1];
                ip = frame->ip;
                chunk = frame->chunk;
                current_line = g_vm.current_line;
                DISPATCH();
            }
            if (chunk->jit_osr[osr_hit].advance == -2) {
                /* Stage 5f deep bail: a native callee below this thunk
                 * bailed mid-prefix; jit_helper_call already left every
                 * frame's ip consistent (no decref — the frames are all
                 * live). Resync to the current top and interpret on. */
                frame = &g_vm.frames[g_vm.frame_count - 1];
                ip = frame->ip;
                chunk = frame->chunk;
                current_line = g_vm.current_line;
                DISPATCH();
            }
            frame->ip += chunk->jit_osr[osr_hit].advance;
            ip = frame->ip;
            current_line = g_vm.current_line;
            }
        }
        }   /* #297: end if (!g_vm_multithreaded) */
        DISPATCH();
    }

    CASE(JUMP_IF_FALSE): {
        uint16_t offset = read_u16(ip); ip += 2;
        EigsSlot s = g_vm.stack[--g_vm.sp];
        if (!slot_truthy(s)) ip += offset;
        slot_decref(s);
        DISPATCH();
    }

    CASE(JUMP_IF_TRUE): {
        uint16_t offset = read_u16(ip); ip += 2;
        EigsSlot s = g_vm.stack[--g_vm.sp];
        if (slot_truthy(s)) ip += offset;
        slot_decref(s);
        DISPATCH();
    }

    CASE(JUMP_IF_FALSE_PEEK): {
        uint16_t offset = read_u16(ip); ip += 2;
        if (!slot_truthy(g_vm.stack[g_vm.sp - 1])) ip += offset;
        DISPATCH();
    }

    CASE(JUMP_IF_TRUE_PEEK): {
        uint16_t offset = read_u16(ip); ip += 2;
        if (slot_truthy(g_vm.stack[g_vm.sp - 1])) ip += offset;
        DISPATCH();
    }

    /* ---- Stack ---- */

    CASE(POP): {
        slot_decref(g_vm.stack[--g_vm.sp]);
        DISPATCH();
    }

    CASE(DUP): {
        EigsSlot s = g_vm.stack[g_vm.sp - 1];
        slot_incref(s);
        vm_push_slot(s);
        DISPATCH();
    }

    CASE(DUP2): {
        EigsSlot a = g_vm.stack[g_vm.sp - 2];
        EigsSlot b = g_vm.stack[g_vm.sp - 1];
        slot_incref(a); slot_incref(b);
        vm_push_slot(a); vm_push_slot(b);
        DISPATCH();
    }

    /* ---- Functions ---- */

    CASE(CLOSURE): {
        uint16_t fn_idx = read_u16(ip); ip += 2;
        EigsChunk *fn_chunk = chunk->functions[fn_idx];
        /* Create a VAL_FN that holds the compiled chunk and captures current env */
        char **params = NULL;
        if (fn_chunk->param_count > 0) {
            params = xcalloc(fn_chunk->param_count, sizeof(char *));
            for (int i = 0; i < fn_chunk->param_count; i++)
                params[i] = strdup(fn_chunk->local_names ? fn_chunk->local_names[i] : "");
        }
        /* Mark env as captured (registers it with the cycle collector;
         * may trigger a collection — refcounts are consistent here).
         * The fn's ref on the env is taken inside make_fn — do NOT also
         * bump env_refcount here: that second, ownerless ref meant a
         * closure-defining call env could never drop to zero, leaking
         * the env and every heap binding in it on every call that
         * defined a closure. */
        env_mark_captured(frame->env);
        Value *fn = make_fn(fn_chunk->name, params, fn_chunk->param_count,
                            frame->env);
        chunk_incref(fn_chunk);   /* the VAL_FN's ref; dropped in free_val */
        /* make_fn interned its own copies — the temp array and its
         * strdups are ours to free, else every closure creation leaks
         * its param names. */
        if (params) {
            for (int i = 0; i < fn_chunk->param_count; i++)
                free(params[i]);
            free(params);
        }
        /* Store the chunk pointer in the fn — we repurpose body_count as a flag */
        fn->data.fn.body = (ASTNode **)fn_chunk; /* HACK: store chunk ptr */
        fn->data.fn.body_count = -1;             /* sentinel: -1 means bytecode fn */
        vm_push(fn);
        DISPATCH();
    }

    CASE(CALL): {
        uint16_t argc = read_u16(ip); ip += 2;
        if (g_vm.sp < (int)argc + 1) {
            vm_push(make_null());
            DISPATCH();
        }
        Value *fn_val = STK_AS_VAL(g_vm.sp - 1 - argc);

        if (fn_val->type == VAL_BUILTIN) {
            /* Pack args for the builtin.
             * argc=1: pass raw value (matches tree-walker single-arg behavior)
             * argc>1: pack into list (matches tree-walker multi-arg behavior) */
            Value *arg;
            if (argc == 1) {
                arg = STK_AS_VAL(g_vm.sp - 1);
                val_incref(arg);
            } else {
                /* Heap-forced: see jit_helper_call wrapper rationale. */
                arg = make_list_heap(argc);
                for (int i = 0; i < argc; i++) {
                    list_append_slot(arg, g_vm.stack[g_vm.sp - argc + i]);
                }
            }
            /* Pop args + fn from stack (slot-direct). */
            for (int i = 0; i < argc; i++)
                slot_decref(g_vm.stack[--g_vm.sp]);
            slot_decref(g_vm.stack[--g_vm.sp]); /* fn */

            /* Publish the resume ip before the builtin runs: a builtin
             * that executes a chunk (sandbox_run, vm_run_bytecode, eval,
             * dispatch, a sort comparator) pushes frames above this one,
             * and vm_print_stack_trace reads THIS frame's line from its
             * saved ip -- which was whatever the last frame push left,
             * so an uncaught error in the child printed the host frame
             * at a stale line (test_vm_run_bytecode: `at <module> (line
             * 100)` for a sandbox_run on line 106). Same store the
             * suspend path below makes. */
            frame->ip = ip;
            Env *saved = g_builtin_call_env;
            g_builtin_call_env = frame->env;
            Value *result = eigs_call_builtin(fn_val->data.builtin, arg);
            g_builtin_call_env = saved;

            if (!result) {
                result = make_null();
            } else {
                /* Borrow protocol (#546/#720) — see vm_borrow_compensate. */
                vm_borrow_compensate(arg, result, 1, fn_val, frame->env);
            }
            if (result != arg) val_decref(arg);
            /* If result == arg, the arg's refcount transfers to the result */
            vm_push(result);

            /* Check for errors from builtins */
            POLL_STATE_EXIT();
            CHECK_ERROR();
            /* #408: a suspending builtin (task_yield/task_join) sets the
             * request flag and leaves its placeholder result on the stack.
             * Suspension is only legal at the outermost level (base_frame 0);
             * inside a nested evaluation (eval/comparator/import — base_frame
             * > 0) the C stack can't be captured, so raise instead. On a valid
             * suspend, ip already points past this CALL, so the saved frame
             * resumes with the placeholder on top. */
            if (__builtin_expect(g_task_suspend_request, 0)) {
                if (base_frame == 0) { frame->ip = ip; goto vm_suspend_halt; }
                g_task_suspend_request = 0;
                rt_error(EK_VALUE, current_line,
                         "cannot suspend (task_yield/task_join) inside a nested evaluation");
                CHECK_ERROR();
            }
            DISPATCH();
        }

        if (fn_val->type == VAL_FN && fn_val->data.fn.body_count == -1) {
            /* Bytecode function — non-recursive call.
             * Push new frame and continue dispatch loop. */
            EigsChunk *fn_chunk = (EigsChunk *)fn_val->data.fn.body;
            int param_count = fn_val->data.fn.param_count;
            /* #974: over-arity on a multi-param callee silently dropped
             * the surplus stack args (bound = min(param_count, argc)
             * below); raise a catchable value-kind error instead. The
             * arity-1 re-collect carve-out (param_count == 1 binds the
             * whole list) is deliberate and exempt; under-arity null-fill
             * is unchanged. Mirrors the raise in jit_helper_call — same
             * kind, same message. Stack cleanup matches the "cannot call"
             * path below: pop args + fn, push a null placeholder, and let
             * DISPATCH's CHECK_ERROR unwind. */
            if (param_count >= 2 && (int)argc > param_count) {
                rt_error(EK_VALUE, current_line,
                         "call passes %d arguments but the callee takes %d",
                         (int)argc, param_count);
                for (int i = 0; i < argc; i++)
                    slot_decref(g_vm.stack[--g_vm.sp]);
                slot_decref(g_vm.stack[--g_vm.sp]); /* fn */
                vm_push(make_null());
                DISPATCH();
            }
            /* #366: frameless leaf-accessor fast path. Bail (0) falls
             * through to the generic call with the stack untouched. */
            if (!g_sandbox_active && fn_chunk->leaf_accessor &&
                (int)argc == param_count &&
                !g_trace_hist &&
                vm_leaf_accessor_exec(fn_chunk, (int)argc)) {
                DISPATCH();
            }
            /* Stage 5i: recycle the chunk's parked call env when the
             * shape matches; param slots rebind in place. */
            Env *call_env = vm_take_call_env(fn_chunk,
                                             fn_val->data.fn.closure,
                                             param_count, (int)argc);
            if (call_env) {
                if (param_count > 1) {
                    for (int i = 0; i < param_count; i++)
                        env_rebind_param_slot(call_env, i,
                            g_vm.stack[g_vm.sp - argc + i]);
                } else if (param_count == 1) {
                    if (argc == 1) {
                        env_rebind_param_slot(call_env, 0,
                            g_vm.stack[g_vm.sp - 1]);
                    } else {
                        Value *arg_list = make_list_heap(argc);  /* #873: bound as a param slot — heap so it cannot dangle (and no deep-promote cost) */
                        for (int i = 0; i < argc; i++)
                            list_append_slot(arg_list, g_vm.stack[g_vm.sp - argc + i]);
                        env_rebind_param_slot(call_env, 0,
                            slot_from_heap(arg_list));
                        val_decref(arg_list);
                    }
                }
            } else {
            call_env = env_new(fn_val->data.fn.closure);

            uint32_t *phashes = fn_val->data.fn.param_hashes;
            /* An underfed caller leaves [argc, param_count) unsent; the
             * fill after the binds gives every one a null binding, and
             * OP_DEFAULT_PARAM later fills the defaulted ones. */
            int can_default = (fn_chunk->first_default < param_count) &&
                              ((int)argc < param_count);
            if (param_count > 1 && argc > 0) {
                int bound = param_count < (int)argc ? param_count : (int)argc;
                for (int i = 0; i < bound; i++) {
                    uint32_t ph = phashes ? phashes[i] : env_hash_name(fn_val->data.fn.params[i]);
                    env_bind_fresh_param_slot(call_env,
                        fn_val->data.fn.params[i], fn_val->data.fn.param_intern_tbl, ph,
                        g_vm.stack[g_vm.sp - argc + i]);
                }
            } else if (param_count == 1 && !can_default) {
                uint32_t ph = phashes ? phashes[0] : env_hash_name(fn_val->data.fn.params[0]);
                if (argc == 1) {
                    vm_bind_fresh_param(call_env, 0,
                        fn_val->data.fn.params[0], fn_val->data.fn.param_intern_tbl, ph,
                        g_vm.stack[g_vm.sp - 1]);
                } else {
                    Value *arg_list = make_list_heap(argc);  /* #873: bound as a param slot — heap so it cannot dangle (and no deep-promote cost) */
                    for (int i = 0; i < argc; i++)
                        list_append_slot(arg_list, g_vm.stack[g_vm.sp - argc + i]);
                    vm_bind_fresh_param(call_env, 0,
                        fn_val->data.fn.params[0], fn_val->data.fn.param_intern_tbl, ph,
                        slot_from_heap(arg_list));
                    val_decref(arg_list);
                }
            }
            /* #1661: null-fill EVERY unsent param, defaults or not. This
             * fill used to run only `if (can_default)`, so a defaults-free
             * callee left them unbound: env->count stayed below
             * param_count (and below local_count when it equals
             * param_count, so no reserve ran), the JIT's unchecked
             * GET_LOCAL read a stale freelist slot — a heap-use-after-free —
             * and a closure resolved the unsent name in an outer scope. */
            for (int i = call_env->count; i < param_count; i++) {
                uint32_t ph = phashes ? phashes[i]
                                      : env_hash_name(fn_val->data.fn.params[i]);
                env_bind_fresh_param_slot(call_env,
                    fn_val->data.fn.params[i], fn_val->data.fn.param_intern_tbl, ph, slot_null());
            }

            /* Pre-allocate slots for non-captured locals (compiler-assigned slots
             * beyond param_count). OP_SET_LOCAL writes directly into these. */
            if (fn_chunk->local_count > param_count)
                env_reserve_slots(call_env, fn_chunk->local_count);
            }

            /* Pop args + fn from stack (slot-direct; immediates never
             * round-trip through make_float + free_value). #1171: the
             * callee's reference is released only AFTER callframe_init has
             * taken the frame's chunk reference. The stack can hold the
             * function's LAST reference: a rebind of its name (another
             * thread's, or this thread's own argument evaluation reloading
             * the module) drops the binding's. A function from a
             * load_file'd module is the only holder of its chunk, so
             * dropping it first freed the chunk callframe_init then
             * counted and executed (ASan: heap-use-after-free in
             * chunk_incref <- callframe_init). Nothing reads the function
             * value once the frame holds its chunk and env. */
            for (int i = 0; i < argc; i++)
                slot_decref(g_vm.stack[--g_vm.sp]);
            EigsSlot callee_s = g_vm.stack[--g_vm.sp];

            /* Save current frame and push new one */
            frame->ip = ip;
            if (g_vm.frame_count >= VM_FRAMES_MAX) {
                rt_error(EK_LIMIT, current_line, "call stack overflow");
                env_decref(call_env);
                slot_decref(callee_s);
                vm_push(make_null());
                DISPATCH();
            }
            frame = &g_vm.frames[g_vm.frame_count++];
            callframe_init(frame, fn_chunk, call_env, fn_val, 1, (int)argc);
            slot_decref(callee_s);
            g_loop_stall_count = 0;
            g_loop_iterations  = 0;
            g_sandbox_loop_iterations = 0;
            if (!g_vm_multithreaded) fn_chunk->exec_count++;   /* #297: shared, JIT-only */

            /* JIT hook: compile lazily, run native prefix if available.
             * Thunk runs side-effects on g_vm only; caller advances
             * frame->ip by chunk->jit_advance and mirrors current_line
             * into the register-local copy before resuming dispatch.
             *
             * Stage 4s: jit_advance == -1 is a sentinel meaning the
             * thunk executed an OP_RETURN — frame_count already
             * decremented inside the helper, result already pushed on
             * the caller's stack. Resync to the (now-current) caller
             * frame or, if we've fallen below base_frame, hand the
             * result back to C. */
            if (fn_chunk->jit_state == 0 && !g_vm_multithreaded && !g_task_sched &&
                !g_sandbox_active)
                jit_try_compile_chunk(fn_chunk);
            /* #533: never enter a thunk while the task scheduler is active,
             * even one compiled before the first spawn — task code runs
             * interpreted (suspension points exist only in the interpreter
             * loop's builtin-call check).
             * #728: nor while multithreaded — #296 only gates COMPILING
             * (main-compiled code is memory-safe to run from a worker), but
             * every thunk epilogue writes the shared chunk->jit_advance, and
             * in-thunk helpers (jit_helper_get_name/set_name*) fill the
             * shared env_ic/const_hashes caches ungated — the interpreter's
             * twins are #297-gated. Two workers running one warm thunk raced
             * write/write on both (TSan gate: test_spawn_jit_warm.eigs).
             * Workers interpret shared chunks instead, matching the OSR
             * gate at CASE(JUMP_BACK).
             * #940: nor inside sandbox_run — sandboxed code runs
             * interpreted; JIT-compiling attacker-controlled bytecode is
             * attack surface (and removes any "the native tier disagrees
             * with the interpreter's guard on attacker-supplied bytecode"
             * class). */
            if (fn_chunk->jit_code && !g_vm_multithreaded && !g_task_sched &&
                !g_sandbox_active) {
                jit_call(fn_chunk->jit_code);
                if (fn_chunk->jit_advance == -1) {
                    /* jit_helper_return popped fn_chunk's frame but left
                     * its chunk ref to us — the thunk epilogue writes
                     * fn_chunk->jit_advance after the helper returns, so
                     * the helper itself must not free the chunk. */
                    chunk_decref(fn_chunk);
                    if (g_vm.frame_count <= base_frame) {
                        EigsSlot result_s = g_vm.stack[--g_vm.sp];
                        /* Transfer the slot's owned ref into a Value*: the one conversion,
                         * with its #1758 int arm (it was spelled out at four sites). */
                        return slot_bridge_unwrap(result_s);
                    }
                    frame = &g_vm.frames[g_vm.frame_count - 1];
                    ip = frame->ip;
                    chunk = frame->chunk;
                    current_line = g_vm.current_line;
                    DISPATCH();
                }
                if (fn_chunk->jit_advance == -2) {
                    /* Stage 5f deep bail — see the OSR site. All frame
                     * ips are consistent; resync to the current top. */
                    frame = &g_vm.frames[g_vm.frame_count - 1];
                    ip = frame->ip;
                    chunk = frame->chunk;
                    current_line = g_vm.current_line;
                    DISPATCH();
                }
                frame->ip += fn_chunk->jit_advance;
                current_line = g_vm.current_line;
            }

            /* Switch to new frame's bytecode */
            ip = frame->ip;
            chunk = fn_chunk;
            DISPATCH();
        }

        if (fn_val->type == VAL_FN) {
            /* AST-based function — should not happen */
            for (int i = 0; i < argc; i++) val_decref(vm_pop());
            val_decref(vm_pop());
            vm_push(make_null());
            DISPATCH();
        }

        /* Not callable */
        rt_error(EK_TYPE, current_line, "cannot call %s", val_type_name(fn_val->type));
        for (int i = 0; i < argc; i++) val_decref(vm_pop());
        val_decref(vm_pop());
        vm_push(make_null());
        DISPATCH();
    }

    CASE(RETURN): {
        /* Slot-native: avoid make_float/free_value round-trip when a callee
         * returns an immediate. Carry the result slot across the frame
         * switch directly. */
        EigsSlot result_s;
        if (g_vm.sp > frame->bp) {
            result_s = g_vm.stack[--g_vm.sp];
        } else {
            result_s = slot_null();
        }
        while (g_vm.sp > frame->bp)
            slot_decref(g_vm.stack[--g_vm.sp]);
        if (frame->owns_env) {
            /* Stage 5i: park for recycling when eligible (never a
             * loop-scope child env), else free as before. */
            if (frame->env != frame->fn_env ||
                !vm_park_call_env(frame->chunk, frame->env))
                env_decref(frame->env);
        }
        /* Restore loop-stall globals saved on entry (scoped per call frame). */
        g_loop_stall_count = frame->saved_stall_count;
        g_loop_iterations  = frame->saved_loop_iter;
        g_sandbox_loop_iterations = frame->saved_sandbox_loop_iter;
        /* #1424: the caller resumes on ITS line. The callee's OP_LINE stream
         * moved current_line, and the compiler emits no OP_LINE between a
         * CALL and the caller's next op in the same expression (the `/` in
         * `1 / (f of x)`, the builtin CALL in `sqrt of (f of x)`), so a
         * raise there reported the callee's last line. Restored before the
         * return-to-C branch too: a builtin that ran this chunk (a sort
         * comparator, eval) raises on its caller's line afterwards. */
        current_line = g_vm.current_line = frame->ret_line;
        chunk_decref(frame->chunk);   /* frame's ref; this chunk's code is
                                       * not read again below */
        g_vm.frame_count--;
        if (g_vm.frame_count <= base_frame) {
            /* Return to C: transfer slot's owned ref into a Value*.
             * Immediate -> materialize; pointer -> reuse slot's ref. One
             * conversion, with its #1758 int arm (it was spelled out at
             * four sites). */
            return slot_bridge_unwrap(result_s);
        }
        frame = &g_vm.frames[g_vm.frame_count - 1];
        ip = frame->ip;
        chunk = frame->chunk;
        g_vm.stack[g_vm.sp++] = result_s;
        DISPATCH();
    }

    CASE(RETURN_NULL): {
        while (g_vm.sp > frame->bp)
            slot_decref(g_vm.stack[--g_vm.sp]);
        if (frame->owns_env) {
            /* Stage 5i: park for recycling when eligible (never a
             * loop-scope child env), else free as before. */
            if (frame->env != frame->fn_env ||
                !vm_park_call_env(frame->chunk, frame->env))
                env_decref(frame->env);
        }
        g_loop_stall_count = frame->saved_stall_count;
        g_loop_iterations  = frame->saved_loop_iter;
        g_sandbox_loop_iterations = frame->saved_sandbox_loop_iter;
        current_line = g_vm.current_line = frame->ret_line;   /* #1424: as CASE(RETURN) */
        chunk_decref(frame->chunk);   /* frame's ref */
        g_vm.frame_count--;
        if (g_vm.frame_count <= base_frame) return make_null();
        frame = &g_vm.frames[g_vm.frame_count - 1];
        ip = frame->ip;
        chunk = frame->chunk;
        g_vm.stack[g_vm.sp++] = slot_null();
        DISPATCH();
    }

    /* ---- Data structures ---- */

    CASE(LIST): {
        uint16_t count = read_u16(ip); ip += 2;
        int base = g_vm.sp - count;
        if (base < 0) base = 0;
        Value *list = make_list(count);
        for (int i = 0; i < count; i++) {
            if (base + i < g_vm.sp)
                list_append_slot(list, g_vm.stack[base + i]);
        }
        /* Pop the elements */
        for (int i = 0; i < count && g_vm.sp > base; i++)
            val_decref(vm_pop());
        vm_push(list);
        DISPATCH();
    }

    CASE(DICT): {
        uint16_t count = read_u16(ip); ip += 2;
        Value *dict = make_dict(count);
        /* Stack: key0, val0, key1, val1, ... (bottom to top) */
        int base = g_vm.sp - count * 2;
        if (base < 0) base = 0; /* guard against stack underflow */
        for (int i = 0; i < count; i++) {
            /* Only consume pairs actually live on the stack. An untrusted
             * (vm_run_bytecode / sandbox_run) chunk can claim a count larger
             * than the live stack; reading past sp is an OOB access (OP_LIST
             * guards the same way). Indices increase, so stop at the first gap. */
            if (base + i * 2 + 1 >= g_vm.sp) break;
            Value *k = STK_AS_VAL(base + i * 2);
            Value *v = STK_AS_VAL(base + i * 2 + 1);
            if (k->type != VAL_STR) {
                rt_error(EK_TYPE, current_line, "dict key must be a string, got %s", val_type_name(k->type));
                continue;
            }
            dict_set(dict, k->data.str, v);
        }
        for (int i = 0; i < count * 2 && g_vm.sp > base; i++)
            val_decref(vm_pop());
        vm_push(dict);
        DISPATCH();
    }

    CASE(INDEX_GET): {
        /* Slot-aware: an immediate-num index never materializes. */
        EigsSlot idx_s = g_vm.stack[g_vm.sp - 1];
        EigsSlot tgt_s = g_vm.stack[g_vm.sp - 2];
        g_vm.sp -= 2;
        if (slot_is_f64(idx_s) && slot_is_ptr(tgt_s)) {
            Value *target = slot_as_ptr(tgt_s);
            int i, _ok = vm_index_is_int(SLOT_F64_RAW(idx_s), &i);
            if (target->type == VAL_LIST) {
                if (_ok && vm_index_resolve(&i, target->data.list.count)) {
                    EigsSlot r = slot_read_owned(list_slot(target, i));
                    slot_decref(tgt_s);
                    vm_push_slot(r);
                } else {
                    if (!_ok) rt_error(EK_VALUE, current_line, "index must be an integer, got %g", SLOT_F64_RAW(idx_s));
                    else raise_index_range(current_line, "index", eigs_slot_number(idx_s, __func__),
                                           "list length", target->data.list.count);
                    slot_decref(tgt_s);
                    vm_push_slot(slot_null());
                }
                DISPATCH();
            }
            if (target->type == VAL_BUFFER) {
                if (_ok && vm_index_resolve(&i, target->data.buffer.count)) {
                    double v = buffer_read_f64(target, i);
                    slot_decref(tgt_s);
                    vm_push_slot(slot_from_f64(v));
                } else {
                    if (!_ok) rt_error(EK_VALUE, current_line, "index must be an integer, got %g", SLOT_F64_RAW(idx_s));
                    else raise_index_range(current_line, "buffer index", eigs_slot_number(idx_s, __func__),
                                           "length", target->data.buffer.count);
                    slot_decref(tgt_s);
                    vm_push_slot(slot_null());
                }
                DISPATCH();
            }
        }
        /* The helper owns the same slow path and int decisions. Restore the
         * two borrowed stack slots before handing their ownership to it. */
        g_vm.sp += 2;
        (void)jit_helper_index_get();
        DISPATCH();
    }

    CASE(INDEX_SET): {
        /* Slot-aware fast paths: a buffer or list write of an immediate-num
         * value to an immediate-num index never materializes either side. */
        EigsSlot val_s = g_vm.stack[g_vm.sp - 1];
        EigsSlot idx_s = g_vm.stack[g_vm.sp - 2];
        EigsSlot tgt_s = g_vm.stack[g_vm.sp - 3];
        if (slot_is_f64(idx_s) && slot_is_ptr(tgt_s)) {
            Value *target = slot_as_ptr(tgt_s);
            int i = 0, _ok = vm_index_is_int(SLOT_F64_RAW(idx_s), &i);   /* #1775, as in jit_helper_index_set */
            if (target->type == VAL_BUFFER && slot_is_f64(val_s)) {
                if (_ok && vm_index_resolve(&i, target->data.buffer.count)) {
                    buffer_store_f64(target, i, SLOT_F64_RAW(val_s));
                } else {
                    if (!_ok) rt_error(EK_VALUE, current_line, "index must be an integer, got %g", SLOT_F64_RAW(idx_s));
                    else raise_index_range(current_line, "buffer index", eigs_slot_number(idx_s, __func__),
                                           "length", target->data.buffer.count);
                }
                g_vm.sp -= 2;  /* keep val on TOS */
                g_vm.stack[g_vm.sp - 1] = val_s;
                slot_decref(idx_s);
                slot_decref(tgt_s);
                DISPATCH();
            }
            if (target->type == VAL_LIST && slot_is_f64(val_s)) {
                if (_ok && vm_index_resolve(&i, target->data.list.count)) {
                    list_set_f64(target, i, SLOT_F64_RAW(val_s));
                } else {
                    if (!_ok) rt_error(EK_VALUE, current_line, "index must be an integer, got %g", SLOT_F64_RAW(idx_s));
                    else raise_index_range(current_line, "index", eigs_slot_number(idx_s, __func__),
                                           "list length", target->data.list.count);
                }
                g_vm.sp -= 2;
                g_vm.stack[g_vm.sp - 1] = val_s;
                slot_decref(idx_s);
                slot_decref(tgt_s);
                DISPATCH();
            }
        }
        Value *val = vm_pop(); Value *idx = vm_pop(); Value *target = vm_pop();
        if (target->type == VAL_LIST && val_is_number(idx)) {
            int i;
            if (!vm_subscript_index_is_int(idx, &i)) {
                rt_error(EK_VALUE, current_line, "index must be an integer, got %g", eigs_float_arg(idx, "index"));
            } else if (vm_index_resolve(&i, target->data.list.count)) {
                val_incref(val);
                list_set_slot_owned(target, i, slot_from_heap(val));
            } else {
                raise_index_range(current_line, "index", eigs_number_arg(idx, __func__),
                                  "list length", target->data.list.count);
            }
        } else if (target->type == VAL_BUFFER && val_is_number(idx)) {
            int i;
            if (!vm_subscript_index_is_int(idx, &i)) {
                rt_error(EK_VALUE, current_line, "index must be an integer, got %g", eigs_float_arg(idx, "index"));
            } else if (!vm_index_resolve(&i, target->data.buffer.count)) {
                raise_index_range(current_line, "buffer index", eigs_number_arg(idx, __func__),
                                  "length", target->data.buffer.count);
            } else if (val_is_number(val)) {
                buffer_store_number(target, i, val);
            } else {
                /* #1061: the last fail-soft numeric context. A non-number
                 * store was silently DROPPED (the old element stayed), so
                 * `b[0] is "hello"` left 0 in place at rc 0 while `s * 2`
                 * one line later died. Loud, like every other numeric
                 * context. (Mirrored in jit_helper_index_set.) */
                rt_error(EK_TYPE, current_line, "cannot store %s in a buffer (buffers hold numbers)",
                         val_type_name(val->type));
            }
        } else if (target->type == VAL_DICT) {
            const char *key = dict_assignment_key(target, idx, current_line);
            if (key) dict_set(target, key, val);
        } else {
            rt_error(EK_TYPE, current_line, "cannot index %s for assignment", val_type_name(target->type));
        }
        val_decref(target); val_decref(idx);
        val_incref(val);
        vm_push(val);
        val_decref(val);
        DISPATCH();
    }

    CASE(DOT_GET): {
        uint16_t idx = read_u16(ip); ip += 2;
        const char *key = chunk->const_interns[idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
        if (h == 0) { h = env_hash_name(key); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
        Value *target = vm_pop();
        if (target->type == VAL_DICT) {
            EigsSlot v = slot_read_value(vm_dict_slot_cached(target, key, h));
            if (!slot_is_null(v)) {
                slot_incref(v);
                val_decref(target);
                vm_push_slot(v);
#ifdef EIGS_IC_HITCOUNT
                EIGS_IC_HIT_IF_LAST(22);
#endif
                DISPATCH();
            }
        } else {
            rt_error(EK_TYPE, current_line, "cannot access field '%s' on %s",
                key, val_type_name(target->type));
        }
        val_decref(target);
        vm_push_slot(slot_null());
        DISPATCH();
    }

    CASE(DOT_SET): {
        uint16_t idx = read_u16(ip); ip += 2;
        const char *key = chunk->const_interns[idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
        if (h == 0) { h = env_hash_name(key); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
        /* Slot fast path — see jit_helper_dot_set (and LOCAL_DOT_SET):
         * immediate-num write into an exclusive untracked num field
         * mutates in place, skipping the vm_pop materialization. */
        {
            EigsSlot val_s = g_vm.stack[g_vm.sp - 1];
            EigsSlot tgt_s = g_vm.stack[g_vm.sp - 2];
            if (slot_is_f64(val_s) && slot_is_ptr(tgt_s)) {
                Value *t = slot_as_ptr(tgt_s);
                if (t->type == VAL_DICT &&
                    dict_set_cached_immediate(t, key, h, SLOT_F64_RAW(val_s))) {
                    g_vm.sp -= 1;
                    g_vm.stack[g_vm.sp - 1] = val_s;
                    slot_decref(tgt_s);
#ifdef EIGS_IC_HITCOUNT
                    EIGS_IC_HIT_IF_LAST(23);
#endif
                    DISPATCH();
                }
            }
        }
        Value *val = vm_pop(); Value *target = vm_pop();
        if (target->type == VAL_DICT)
            dict_set_cached(target, key, h, val);
        else if (target->type != VAL_NULL)
            rt_error(EK_TYPE, current_line, "cannot set field '%s' on %s",
                key, val_type_name(target->type));
        val_decref(target);
        val_incref(val);
        vm_push(val);
        val_decref(val);
        DISPATCH();
    }

    /* ---- Superinstructions ---- */

    CASE(LOCAL_DOT_GET): {
        /* Fused GET_LOCAL + DOT_GET: push local[slot].field */
        uint16_t slot = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        Value *target = vm_local_lift(e, slot);
        if (target && target->type == VAL_DICT) {
            const char *key = chunk->const_interns[name_idx];
            uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
            if (h == 0) { h = env_hash_name(key); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
            EigsSlot v = slot_read_owned(vm_dict_slot_cached(target, key, h));
            vm_push_slot(v);
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT_IF_LAST(24);
#endif
        } else if (target) {
            const char *key = chunk->const_interns[name_idx];
            rt_error(EK_TYPE, current_line, "cannot access field '%s' on %s",
                key, val_type_name(target->type));
            vm_push_slot(slot_null());
        } else {
            const char *key = chunk->const_interns[name_idx];
            if (vm_local_is_null(e, slot))
                rt_error(EK_TYPE, current_line,
                    "cannot access field '%s' on null", key);
            vm_push_slot(slot_null());
        }
        DISPATCH();
    }

    CASE(LOCAL_DOT_SET): {
        /* Fused GET_LOCAL + DOT_SET: local[slot].field = TOS (keep on stack) */
        uint16_t slot = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        Value *target = vm_local_lift(e, slot);
        if (target && target->type == VAL_DICT) {
            const char *key = chunk->const_interns[name_idx];
            uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
            if (h == 0) { h = env_hash_name(key); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
            EigsSlot tos = g_vm.stack[g_vm.sp - 1];
            if (slot_is_f64(tos) &&
                dict_set_cached_immediate(target, key, h, SLOT_F64_RAW(tos))) {
#ifdef EIGS_IC_HITCOUNT
                EIGS_IC_HIT_IF_LAST(25);
#endif
                DISPATCH();
            }
            Value *val = vm_slot_lift(g_vm.sp - 1);
            dict_set_cached(target, key, h, val);
        } else if (target && target->type != VAL_NULL) {
            const char *key = chunk->const_interns[name_idx];
            rt_error(EK_TYPE, current_line, "cannot set field '%s' on %s",
                key, val_type_name(target->type));
        }
        DISPATCH();
    }

    CASE(LOCAL_IDX_GET): {
        /* Fused GET_LOCAL + CONST(int) + INDEX_GET: push local[slot][idx].
         * Error semantics must match unfused INDEX_GET (vm.c:916): out-of-range
         * and wrong-type indexing raise runtime errors so try/catch can trap them. */
        uint16_t slot = read_u16(ip); ip += 2;
        uint16_t idx = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        Value *target = vm_local_lift(e, slot);
        if (target) {
            int i = (int)idx;
            if (target->type == VAL_BUFFER) {
                /* DMG hot path: mem[addr] — emit immediate, skip make_float. */
                if (i < target->data.buffer.count) {
                    vm_push_slot(slot_from_f64(buffer_read_f64(target, i)));
                } else {
                    rt_error(EK_INDEX, current_line, "buffer index %d out of range (length %d)",
                                  i, target->data.buffer.count);
                    vm_push_slot(slot_null());
                }
                DISPATCH();
            }
            if (target->type == VAL_LIST) {
                if (i < target->data.list.count) {
                EigsSlot item = slot_read_owned(list_slot(target, i));
                vm_push_slot(item);
                } else {
                    rt_error(EK_INDEX, current_line, "index %d out of range (list length %d)",
                                  i, target->data.list.count);
                    vm_push_slot(slot_null());
                }
                DISPATCH();
            }
            if (target->type == VAL_STR) {
                int len = (int)val_str_len(target);
                if (i < len) {
                    char buf[2] = { target->data.str[i], 0 };
                    vm_push(make_str_len(buf, 1));
                } else {
                    rt_error(EK_INDEX, current_line, "string index %d out of range (length %d)",
                                  i, len);
                    vm_push_slot(slot_null());
                }
                DISPATCH();
            }
            rt_error(EK_TYPE, current_line, "cannot index %s", val_type_name(target->type));
        } else if (vm_local_is_null(e, slot)) {
            rt_error(EK_TYPE, current_line, "cannot index null");
        }
        vm_push_slot(slot_null());
        DISPATCH();
    }

    CASE(LOCAL_IDX_DOT_GET): {
        /* Fused local[idx].field — the DMG hot path (ctx[0].a, ctx[1].data, etc).
         * Error semantics match unfused INDEX_GET + DOT_GET path. */
        uint16_t slot = read_u16(ip); ip += 2;
        uint16_t list_idx = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        Value *target = vm_local_lift(e, slot);
        int i = (int)list_idx;
        EIGS_VIEW_NOCHECK(dict_view);
        if (target && target->type == VAL_LIST) {
            if (i < target->data.list.count) {
                Value *dict = list_get_view(target, i, &dict_view);
#if EIGS_BORROW_GUARD
                if (getenv("EIGS_VM_VIEW_GUARD_PLANT")) dict_view.v.refcount++;
#endif
                if (dict && dict->type == VAL_DICT) {
                    const char *key = chunk->const_interns[name_idx];
                    uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
                    if (h == 0) { h = env_hash_name(key); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
                    EigsSlot v = slot_read_value(vm_dict_slot_cached(dict, key, h));
                    if (!slot_is_null(v)) {
                        slot_incref(v);
                        vm_push_slot(v);
#ifdef EIGS_IC_HITCOUNT
                        EIGS_IC_HIT_IF_LAST(26);
#endif
                        eigs_view_check(&dict_view);
                        DISPATCH();
                    }
                } else if (dict) {
                    const char *key = chunk->const_interns[name_idx];
                    rt_error(EK_TYPE, current_line, "cannot access field '%s' on %s",
                        key, val_type_name(dict->type));
                }
            } else {
                rt_error(EK_INDEX, current_line, "index %d out of range (list length %d)",
                              i, target->data.list.count);
            }
        } else if (target) {
            rt_error(EK_TYPE, current_line, "cannot index %s", val_type_name(target->type));
        } else if (vm_local_is_null(e, slot)) {
            rt_error(EK_TYPE, current_line, "cannot index null");
        }
        vm_push_slot(slot_null());
        eigs_view_check(&dict_view);
        DISPATCH();
    }

    CASE(LOCAL_IDX_DOT_SET): {
        /* Fused local[idx].field = TOS — the DMG hot path (ctx[0].a is X).
         * Error semantics match unfused INDEX_SET + DOT_SET path. */
        uint16_t slot = read_u16(ip); ip += 2;
        uint16_t list_idx = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        Value *target = vm_local_lift(e, slot);
        int i = (int)list_idx;
        EIGS_VIEW_NOCHECK(dict_view);
        if (target && target->type == VAL_LIST) {
            if (i < target->data.list.count) {
                Value *dict = list_get_view(target, i, &dict_view);
                if (dict && dict->type == VAL_DICT) {
                    const char *key = chunk->const_interns[name_idx];
                    uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
                    if (h == 0) { h = env_hash_name(key); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
                    /* Immediate-num + exclusive-num-slot fast path:
                     * mutate the existing dict slot's data.num in place
                     * and leave the stack slot as an immediate (no lift). */
                    EigsSlot tos = g_vm.stack[g_vm.sp - 1];
                    if (slot_is_f64(tos) &&
                        dict_set_cached_immediate(dict, key, h, SLOT_F64_RAW(tos))) {
#ifdef EIGS_IC_HITCOUNT
                        EIGS_IC_HIT_IF_LAST(29);
#endif
                        eigs_view_check(&dict_view);
                        DISPATCH();
                    }
                    Value *val = vm_slot_lift(g_vm.sp - 1);
                    dict_set_cached(dict, key, h, val);
                } else if (dict && dict->type != VAL_NULL) {
                    const char *key = chunk->const_interns[name_idx];
                    rt_error(EK_TYPE, current_line, "cannot assign field '%s' on %s",
                        key, val_type_name(dict->type));
                }
                eigs_view_check(&dict_view);
            } else {
                rt_error(EK_INDEX, current_line, "index %d out of range (list length %d)",
                              i, target->data.list.count);
            }
        } else if (target) {
            rt_error(EK_TYPE, current_line, "cannot index %s for assignment",
                          val_type_name(target->type));
        }
        DISPATCH();
    }

    /* ---- Iteration ---- */

    CASE(ITER_SETUP): {
        Value *iterable = vm_pop();
        if (iterable && iterable->type != VAL_LIST && iterable->type != VAL_BUFFER) {
            rt_error(EK_TYPE, current_line, "'for' requires a list or buffer, got %s",
                val_type_name(iterable->type));
        }
        Value *state = make_iter_state(iterable);
        val_decref(iterable);
        vm_push(state);
        DISPATCH();
    }

    CASE(ITER_NEXT): {
        uint16_t exit_offset = read_u16(ip); ip += 2;
        Value *state = vm_peek(0);
        /* The index slot must be a number: make_iter_state always builds one,
         * but an untrusted chunk (vm_run_bytecode / sandbox_run) can reach a
         * bare ITER_NEXT with any list on TOS, and reading VAL_F64_RAW() off a
         * VAL_STR is a type confusion whose result then indexes items[] (#721). */
        if (!state || state->type != VAL_LIST || state->data.list.count < 2) {
            ip += exit_offset;
            DISPATCH();
        }
        int idx;
        if (!vm_iter_index(list_slot(state, 1), &idx)) {
            ip += exit_offset;
            DISPATCH();
        }
        Value *iterable = list_get_ref(state, 0);
        int len = 0;
        if (iterable && iterable->type == VAL_LIST) len = iterable->data.list.count;
        else if (iterable && iterable->type == VAL_BUFFER) len = iterable->data.buffer.count;
        /* #491: cap by the entry-time snapshot (items[2]) so a body that
         * appends can't extend the loop; min() with the live length keeps a
         * remove from reading past the end. See make_iter_state. */
        if (state->data.list.count >= 3) {
            len = vm_iter_limit(list_slot(state, 2), len);
        }

        /* Unsigned compare bounds BOTH ends in one branch: a negative index
         * (only reachable from a hand-built state, but the old code checked
         * the upper end only) reached items[idx] below the array and then
         * val_incref'd whatever pointer it found there (#721). */
        if ((unsigned)idx >= (unsigned)len) {
            ip += exit_offset;
        } else {
            /* S9-K1-C: mirror the helper's in-place SMI update. */
            if (slot_is_smi(list_slot(state, 1)))
                list_bump_smi(state, 1);
            else
                list_set_int(state, 1, (int64_t)idx + 1);
            if (iterable->type == VAL_BUFFER) {
                /* Push number immediate directly — skip make_float + immediate-
                 * promote round-trip through vm_push. */
                vm_push_slot(slot_from_f64(buffer_read_f64(iterable, idx)));
            } else {
                EigsSlot elem = slot_read_owned(list_slot(iterable, idx));
                vm_push_slot(elem);
            }
        }
        DISPATCH();
    }

    CASE(LOOP_ENV_FRESH): {
        /* Create a child env for this loop iteration. The frame's owned
         * ref moves to the child: env_new took a parent-link ref on the
         * current env, so dropping the frame's ref (when it owned one)
         * leaves the current env owned by the child. A borrowed env
         * (owns_env == 0 base frames) keeps its caller's ref untouched. */
        Env *parent = frame->env;
        Env *loop_env = env_new(parent);
        loop_env->is_loop_env = 1;   /* #959: see env_binding_home */
        if (frame->owns_env) env_decref(parent);
        frame->env = loop_env;
        frame->owns_env = 1;
        DISPATCH();
    }

    CASE(LOOP_ENV_END): {
        /* Restore the parent env after loop body: re-take an owned ref
         * on the parent for the frame, then release the loop env (its
         * destructor drops the parent-link ref — net zero on the parent;
         * a captured loop env survives via its closures' refs).
         *
         * Only pop an env this instruction's own FRESH pushed. fn_env is the
         * env the frame was entered with (callframe_init) and nothing but
         * LOOP_ENV_FRESH/END moves frame->env off it, so `env == fn_env` means
         * there is no loop env live and this END is unmatched — reachable only
         * from an assembled chunk (vm_run_bytecode / sandbox_run), never from
         * compiler output. Running it anyway walked the frame off the end of
         * its env chain: it decrefs an env the frame merely BORROWED
         * (owns_env == 0), which is a use-after-free in env_decref, and the
         * next END dereferences a NULL parent — SIGSEGV on release, and it
         * hands the chunk the enclosing scope on the way. Unlike the operand
         * stack this cannot be settled statically: an error unwinding into a
         * catch does not restore frame->env (only sp — see CHECK_ERROR), so
         * the live depth at a handler is not a property of the code. One
         * pointer compare per loop iteration, off the arithmetic fast path. */
        if (__builtin_expect(frame->env == frame->fn_env, 0)) {
            rt_error(EK_VALUE, current_line,
                     "loop-env underflow: LOOP_ENV_END with no matching LOOP_ENV_FRESH");
            DISPATCH();   /* DISPATCH runs CHECK_ERROR — catchable, like TRY_BEGIN's cap */
        }
        Env *loop_env = frame->env;
        Env *parent = loop_env->parent;
        env_incref(parent);
        frame->env = parent;
        env_decref(loop_env);
        DISPATCH();
    }

    CASE(LOOP_ENV_CLEAR): {
        /* Persisted-loop-env optimization: the loop env was created ONCE (a
         * single LOOP_ENV_FRESH before the loop) and is reused across
         * iterations. Reset its bindings here at the top of each iteration so
         * the loop variable and any loop-locals are fresh — identical to the
         * fresh-per-iteration env they replace, but without the per-iteration
         * env_new/env_decref. Only emitted for loops whose body provably
         * creates no closure (the env is never captured, so refcount stays 1
         * and clearing is safe). */
        env_clear(frame->env);
        /* env_clear resets bindings but NOT the slot-keyed observer state
         * (Env::obs). A fresh-per-iteration env starts with none, so an
         * OBSERVED loop-local would otherwise carry its entropy/dH trajectory
         * across iterations and misreport report/observe/predicate. Reset it to
         * match fresh-env semantics; this also drops the VM's last-observed-slot
         * tracker (vm_obs_slot_dropped). Cheap no-op when no observer slots were
         * allocated (the common case). */
        observer_slot_reset(frame->env);
        DISPATCH();
    }

    CASE(BREAK): {
        g_breaking = 1;
        DISPATCH();
    }

    CASE(CONTINUE): {
        g_continuing = 1;
        DISPATCH();
    }

    /* ---- Error handling ---- */

    CASE(TRY_BEGIN): {
        uint16_t catch_offset = read_u16(ip); ip += 2;
        /* Full handler stack: raise instead of registering nothing. The old
         * code incremented g_try_depth and skipped the push, so this try's
         * TRY_END popped the *enclosing* handler — every later raise in the
         * frame took the wrong catch, silently (#726). Compiled source can't
         * get here (the compiler caps nesting); an untrusted chunk can.
         * Check BEFORE touching g_try_depth so BEGIN/END stay balanced. */
        if (frame->try_count >= MAX_TRY_HANDLERS) {
            rt_error(EK_LIMIT, g_vm.current_line,
                     "too many nested try blocks (max %d)", MAX_TRY_HANDLERS);
            DISPATCH();   /* DISPATCH runs CHECK_ERROR first — unwinds to the
                           * nearest enclosing handler, or halts */
        }
        g_try_depth++;
        frame->try_handlers[frame->try_count].catch_ip = ip + catch_offset;
        frame->try_handlers[frame->try_count].catch_bp = g_vm.sp;
        frame->try_handlers[frame->try_count].unobs_depth = g_unobserved_depth;  /* #871 */
        frame->try_handlers[frame->try_count].env = frame->env;
        frame->try_count++;
        frame->is_try = 1;
        DISPATCH();
    }

    CASE(TRY_END): {
        g_try_depth--;
        if (frame->try_count > 0) frame->try_count--;
        frame->is_try = (frame->try_count > 0);
        DISPATCH();
    }

    /* ---- Observer ---- */

    CASE(OBSERVE_ASSIGN): {
        /* #262 Phase-3/E — slot model: a name binding is observed by the
         * OBSERVE_NAME_POST emitted after the SET (when its slot is live), so
         * this pre-SET name hook does nothing. (The opcode is still emitted by
         * the compiler and ouroboros; kept as a no-op consumer.) */
        ip += 2;  /* skip name_idx */
        DISPATCH();
    }

    CASE(OBSERVE_ASSIGN_LOCAL): {
        /* Slot-path counterpart of OBSERVE_ASSIGN. The compiler emits this
         * when the upcoming SET writes to a local slot (SET_LOCAL) — the
         * prior binding lives in frame->fn_env->values[slot], not in any
         * env hash. Without this op, OBSERVE_ASSIGN's env walk misses the
         * prior value and observer history (entropy/dH) resets on every
         * write, so report/predicate misclassify a slot-bound variable
         * (#129). */
        uint16_t slot = read_u16(ip); ip += 2;
        /* #972: the gate test comes FIRST — before the TOS/slot resolution and
         * the helper call. With the gate closed (#915: nothing in this state
         * can interrogate the observer) every helper below returns at its own
         * gate test anyway, so the only things this skips are the call and
         * the bare-predicate alias, and the alias is unreadable while the
         * gate is closed (OP_PREDICATE is a reader, which opens it at compile
         * time; a descriptor's read after a mid-run arming raises through the
         * #1027 gap guard before consulting it). Mirrors the JIT emitter's
         * inline test (jit.c, emit_obs_gate_test). */
        if (!eigs_obs_gate_open()) DISPATCH();
        if (g_unobserved_depth == 0) {
            /* #262 Phase-3/E — slot model: observe the binding's persistent
             * (fn_env, slot) ObserverSlot directly from TOS. No promotion (the
             * num stays immediate), no Value-side state, no window migration —
             * the slot persists across assignments, which is the #262 fix. */
            EigsSlot s = g_vm.stack[g_vm.sp - 1];
            Env *e = frame->fn_env;
            if (observer_slot_is_numeric(s)) {       /* #1758: a float or an int */
                observer_slot_update_numeric(e, (int)slot, s);
                g_last_obs_slot_env = e; g_last_obs_slot_idx = (int)slot;
            } else if (obs_slot_observable(s)) {
                observer_slot_update(e, (int)slot, obs_slot_value(s));
                g_last_obs_slot_env = e; g_last_obs_slot_idx = (int)slot;
            }
        } else {
            /* #1049: elided assignment — the sample still enters the value
             * window (O(1)); the entropy walk, the bare-predicate alias and
             * the tape snapshot are what the block skips. See
             * observer_slot_sample_numeric (eigenscript.c). */
            EigsSlot s = g_vm.stack[g_vm.sp - 1];
            Env *e = frame->fn_env;
            eigs_obs_count_call();
            if (observer_slot_is_numeric(s))  observer_slot_sample_numeric_gated(e, (int)slot, s);
            else if (obs_slot_observable(s)) observer_slot_sample_gated(e, (int)slot, obs_slot_value(s));
        }
        DISPATCH();
    }

    CASE(REPORT_SLOT): {
        uint16_t slot = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        Value *result;
        if (vm_slot_value_opaque(e, (int)slot)) {
            result = make_str("opaque");       /* #708: fn/builtin binding */
        } else {
            vm_slot_query_lock(e, (int)slot);
            const ObserverSlot *os_l = env_obs_slot(e, (int)slot);
            if (os_l && os_l->used) {
                ObserverSlot q = vm_slot_query_view_locked(e, (int)slot, os_l);
                result = make_str(observer_slot_report(&q));
            } else result = NULL;
            env_dump_unlock(e);
            if (!result) {
                if (vm_desc_unrecorded(chunk, current_line, "slot")) { vm_push_slot(slot_null()); DISPATCH(); }
                result = make_str("equilibrium");
            }
        }
        vm_push(result);
        DISPATCH();
    }

    CASE(REPORT_NAME): {
        /* #262 Phase-3 B: report of a non-local name — resolve its (env, slot)
         * and classify the slot, value-path fallback if the slot is empty.
         * Undefined name behaves like GET_NAME: raise + push null. */
        uint16_t name_idx = read_u16(ip); ip += 2;
        const char *name = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
        int oidx = -1, odepth = 0;
        Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
        if (!oe) {
            eigs_raise_missing_name(name, current_line,
                                    vm_missing_module(frame->env, chunk));
            vm_push_slot(slot_null());
            DISPATCH();
        }
        Value *result;
        if (vm_slot_value_opaque(oe, oidx)) {
            result = make_str("opaque");       /* #708: fn/builtin binding */
        } else {
            vm_slot_query_lock(oe, oidx);
            const ObserverSlot *os_n = env_obs_slot(oe, oidx);
            if (os_n && os_n->used) {
                ObserverSlot q = vm_slot_query_view_locked(oe, oidx, os_n);
                result = make_str(observer_slot_report(&q));
            } else result = NULL;
            env_dump_unlock(oe);
            if (!result) {
                if (vm_desc_unrecorded(chunk, current_line, name)) { vm_push_slot(slot_null()); DISPATCH(); }
                result = make_str("equilibrium");
            }
        }
        vm_push(result);
        DISPATCH();
    }

    CASE(REPORT_VALUE_SLOT): {
        /* #294 `report_value of <local>` — classify the VALUE trajectory of the
         * local's slot (not its entropy). observer_slot_report_value returns
         * "equilibrium" for an unobserved / non-numeric binding. */
        uint16_t slot = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        Value *result;
        vm_slot_query_lock(e, (int)slot);
        const ObserverSlot *vs_l = env_obs_slot(e, (int)slot);
        int used = vs_l && vs_l->used;
        int opaque = vm_slot_value_opaque_locked(e, (int)slot);
        if (opaque)
            result = make_str("opaque");       /* #708 */
        else if (vs_l)
            result = make_str(observer_slot_report_value(vs_l));
        else
            result = make_str("equilibrium");
        env_dump_unlock(e);
        if (!used && !opaque &&
            vm_desc_unrecorded(chunk, current_line, "slot")) {
            val_decref(result); vm_push_slot(slot_null()); DISPATCH();
        }
        vm_push(result);
        DISPATCH();
    }

    CASE(REPORT_VALUE_NAME): {
        /* #294 report_value of a non-local name — resolve (env,slot), classify
         * its value trajectory. Undefined name raises like GET_NAME. */
        uint16_t name_idx = read_u16(ip); ip += 2;
        const char *name = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
        int oidx = -1, odepth = 0;
        Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
        if (!oe) {
            eigs_raise_missing_name(name, current_line,
                                    vm_missing_module(frame->env, chunk));
            vm_push_slot(slot_null());
            DISPATCH();
        }
        Value *result;
        vm_slot_query_lock(oe, oidx);
        const ObserverSlot *vs_n = env_obs_slot(oe, oidx);
        int used = vs_n && vs_n->used;
        int opaque = vm_slot_value_opaque_locked(oe, oidx);
        if (opaque)
            result = make_str("opaque");       /* #708 */
        else if (vs_n)
            result = make_str(observer_slot_report_value(vs_n));
        else
            result = make_str("equilibrium");
        env_dump_unlock(oe);
        if (!used && !opaque && vm_desc_unrecorded(chunk, current_line, name)) {
            val_decref(result); vm_push_slot(slot_null()); DISPATCH();
        }
        vm_push(result);
        DISPATCH();
    }

    CASE(TRAJECTORY_SLOT): {
        /* #421 `trajectory of <local>` — snapshot the local slot's observer
         * windows into a dict value that survives a call boundary. An
         * unobserved/out-of-range slot snapshots as an empty trajectory
         * (classifies "equilibrium", mirroring report_value's fallback). */
        uint16_t slot = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        vm_slot_query_lock(e, (int)slot);
        const ObserverSlot *s = env_obs_slot(e, (int)slot);
        int used = s && s->used;
        if (s) {
            /* #711: snapshot the query-time view — the snapshot IS a
             * query, so its entropy field reflects the current value. */
            ObserverSlot q = vm_slot_query_view_locked(e, (int)slot, s);
            vm_push(observer_slot_trajectory(&q));
        } else {
            vm_push(observer_slot_trajectory(s));
        }
        env_dump_unlock(e);
        if (!used && vm_desc_unrecorded(chunk, current_line, "slot")) {
            val_decref(vm_pop()); vm_push_slot(slot_null()); DISPATCH();
        }
        DISPATCH();
    }

    CASE(TRAJECTORY_NAME): {
        /* #421 trajectory of a non-local name — resolve (env,slot), snapshot.
         * Undefined name raises like GET_NAME. */
        uint16_t name_idx = read_u16(ip); ip += 2;
        const char *name = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
        int oidx = -1, odepth = 0;
        Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
        if (!oe) {
            eigs_raise_missing_name(name, current_line,
                                    vm_missing_module(frame->env, chunk));
            vm_push_slot(slot_null());
            DISPATCH();
        }
        vm_slot_query_lock(oe, oidx);
        const ObserverSlot *s = env_obs_slot(oe, oidx);
        int used = s && s->used;
        if (s) {
            ObserverSlot q = vm_slot_query_view_locked(oe, oidx, s);
            vm_push(observer_slot_trajectory(&q));
        } else {
            vm_push(observer_slot_trajectory(s));
        }
        env_dump_unlock(oe);
        if (!used && vm_desc_unrecorded(chunk, current_line, name)) {
            val_decref(vm_pop()); vm_push_slot(slot_null()); DISPATCH();
        }
        DISPATCH();
    }

    CASE(OBSERVE_VALUE_SLOT): {
        /* Numeric: [status, value, last step, previous step].
         * Non-numeric: the existing entropy/dH tuple. */
        uint16_t slot = read_u16(ip); ip += 2;
        Env *e = frame->fn_env;
        vm_slot_query_lock(e, (int)slot);
        const ObserverSlot *s = env_obs_slot(e, (int)slot);
        if (s && s->used) {
            /* #708: opaque for a fn/builtin. #711: non-numeric
             * current entropy includes mutations; steps stay recorded. */
            ObserverSlot q = vm_slot_query_view_locked(e, (int)slot, s);
            Value *list = make_list(4);
            list_append_owned(list, make_str(
                vm_slot_value_opaque_locked(e, (int)slot) ? "opaque"
                                                          : observer_slot_report(&q)));
            list_append_owned(list, observer_slot_readout(&q, 3));
            list_append_owned(list, observer_slot_readout(&q, 4));
            list_append_owned(list, observer_slot_readout(&q, 6));
            vm_push(list);
        } else {
            vm_push(builtin_observe(NULL));
        }
        env_dump_unlock(e);
        DISPATCH();
    }

    CASE(OBSERVE_VALUE_NAME): {
        /* #262 Phase-3 D: `observe of <name>` → slot trajectory of the resolved
         * binding; no-observation tuple otherwise. */
        uint16_t name_idx = read_u16(ip); ip += 2;
        const char *name = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
        int oidx = -1, odepth = 0;
        Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
        if (!oe) {
            /* #1059: observe was the ONE read-shaped form that tolerated an
             * unbound operand (a silent no-observation tuple). Every other
             * read of the same name in the same position dies here; so does
             * this one now. (The AOT carried a carve-out for this case --
             * ouroboros t124 -- which can be deleted at the next pin bump.) */
            eigs_raise_missing_name(name, current_line,
                                    vm_missing_module(frame->env, chunk));
            vm_push_slot(slot_null());
            DISPATCH();
        }
        vm_slot_query_lock(oe, oidx);
        const ObserverSlot *s = env_obs_slot(oe, oidx);
        if (s && s->used) {
            ObserverSlot q = vm_slot_query_view_locked(oe, oidx, s);  /* #711 */
            Value *list = make_list(4);
            list_append_owned(list, make_str(
                vm_slot_value_opaque_locked(oe, oidx) ? "opaque" /* #708 */
                                                      : observer_slot_report(&q)));
            list_append_owned(list, observer_slot_readout(&q, 3));
            list_append_owned(list, observer_slot_readout(&q, 4));
            list_append_owned(list, observer_slot_readout(&q, 6));
            vm_push(list);
        } else {
            vm_push(builtin_observe(NULL));
        }
        env_dump_unlock(oe);
        DISPATCH();
    }

    CASE(OBSERVE_NAME_POST): {
        /* #262 Phase-3 observe-at-SET: the binding now exists (its SET ran),
         * so resolve its owning env+slot and observe the slot from the value
         * still on TOS (SET peeked, didn't pop). Fixes the first-assignment
         * lag for name bindings. Emitted only under the compile-time flag. */
        uint16_t name_idx = read_u16(ip); ip += 2;
        /* #972: gate closed -> skip the name resolution, the slot lookup and
         * the helper call outright (the measured residual: a read-free
         * program hashed and resolved every assigned name only to return at
         * the helper's gate test). #1049: inside `unobserved:` the binding is
         * still resolved when the gate IS open, so the elided assignment's
         * sample reaches the value window; the non-numeric update and bare alias
         * are what the block skips. Mirrors
         * jit_helper_observe_name_post. */
        if (eigs_obs_gate_open()) {
            EigsSlot s = g_vm.stack[g_vm.sp - 1];
            /* #262 Phase-3 D: TOS is now an immediate num for an observed name
             * (default path no longer promotes), or a heap value. Observe the
             * slot from whichever (#1637: a bool too); skip null. */
            int isnum = observer_slot_is_numeric(s);   /* #1758: a float or an int */
            if (isnum || obs_slot_observable(s)) {
                const char *name = chunk->const_interns[name_idx];
                uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
                if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
                int oidx = -1, odepth = 0;
                Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
                if (oe && oidx >= 0 && g_unobserved_depth != 0) {
                    eigs_obs_count_call();
                    if (isnum) observer_slot_sample_numeric_gated(oe, oidx, s);
                    else       observer_slot_sample_gated(oe, oidx, obs_slot_value(s));
                    /* Elided samples update numeric state, never trace history (R31-2). */
                } else if (oe && oidx >= 0) {
                    if (isnum) observer_slot_update_numeric(oe, oidx, s);
                    else observer_slot_update(oe, oidx, obs_slot_value(s));
                    g_last_obs_slot_env = oe;
                    g_last_obs_slot_idx = oidx;
                    /* #262 Phase-3 D2: slot-source the temporal snapshot for
                     * `where/why/how is name at L` (the binding's slot is now
                     * fresh; its history entry was created by the SET's
                     * trace_assign). */
                    if (__builtin_expect(g_trace_obs_hist, 0)) {
                        env_dump_lock(oe);
                        const ObserverSlot *os = env_obs_slot(oe, oidx);
                        if (os) trace_record_obs(name, observer_slot_snapshot(os));
                        env_dump_unlock(oe);
                    }
                }
            }
        }
        DISPATCH();
    }

    CASE(INTERROGATE): {
        uint16_t kind = read_u16(ip); ip += 2;
        Value *v = vm_pop();
        Value *result = make_null();
        switch (kind) {
        case 0: /* what */
            if (v && v->type == VAL_INT) { val_incref(v); result = v; }
            else if (v && v->type == VAL_FLOAT) { result = make_float(VAL_F64_RAW(v)); }
            /* #1637: a bool is its own value -- it fell to the else arm and
             * answered 0, so `what is (5 > 3)` read as false. */
            else if (v && v->type == VAL_BOOL) { result = make_bool(v->data.boolean); }
            else if (v && v->type == VAL_STR) { result = make_int(val_str_len(v)); }
            else if (v && v->type == VAL_LIST) { result = make_int(v->data.list.count); }
            else if (v && v->type == VAL_BUFFER) { result = make_int(v->data.buffer.count); }
            else { result = make_float(0); }
            break;
        case 1: /* who — returns descriptive type name */
            if (v) result = make_str(
                val_is_number(v) ? "number" :
                v->type == VAL_STR ? "string" :
                v->type == VAL_LIST ? "list" :
                v->type == VAL_DICT ? "dict" :
                v->type == VAL_FN ? "function" :
                v->type == VAL_BUILTIN ? "builtin" :
                v->type == VAL_BUFFER ? "buffer" :
                v->type == VAL_BOOL ? "bool" :
                v->type == VAL_NULL ? "null" : "unknown");
            break;
        /* #262 Step E: when/where/why/how on a value-based operand have no
         * slot trajectory (observer state is binding-keyed). where/why/how on a
         * bound ident go through INTERROGATE_NAMED; the bare value form reports
         * the no-observation defaults. */
        case 2: /* when */  result = make_int(0); break;
        case 3: /* where */ result = make_float(0); break;
        case 4: /* why */   result = make_float(0); break;
        case 5: /* how */   result = make_float(1.0); break;
        }
        val_decref(v);
        vm_push(result);
        DISPATCH();
    }

    CASE(INTERROGATE_NAMED): {
        uint16_t kind = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        Value *v = vm_pop();
        Value *result = make_null();
        const char *name = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
        switch (kind) {
        case 1: /* who — return binding name */
            result = make_str(name);
            break;
        case 2: /* when — return assignment count */
            result = make_int(env_get_assign_count(frame->env, name, h));
            break;
        case 6: { /* prev — value just before the most recent assignment */
            EigsSlot prev_slot;
            if (trace_query_prev(name, &prev_slot)) {
                val_decref(result);
                result = slot_to_value(prev_slot);
                slot_decref(prev_slot);
            }
            break;
        }
        case 3: case 4: case 5: {
            /* The numeric triple is recorded at assignment; a non-numeric
             * where still refreshes its current entropy for in-place mutation. */
            int oidx = -1, odepth = 0;
            Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
            const ObserverSlot *s = NULL;
            if (oe) {
                vm_slot_query_lock(oe, oidx);
                s = env_obs_slot(oe, oidx);
            }
            if (s && s->used) {
                ObserverSlot q = vm_slot_query_view_locked(oe, oidx, s);
                val_decref(result);
                result = observer_slot_readout(&q, kind);
            } else {
                /* #262 Step E: unobserved binding — no trajectory. */
                result = make_float(kind == 5 ? 1.0 : 0.0);
            }
            if (oe) env_dump_unlock(oe);
            break;
        }
        }
        val_decref(v);
        vm_push(result);
        DISPATCH();
    }

    CASE(INTERROGATE_NAMED_AT): {
        uint16_t kind = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        Value *line_v = vm_pop();
        /* #1637: the line is a number, as `when`'s ordinal is. A bool (or any
         * other type) used to read as line 0 and answer null silently. */
        if (!line_v || !val_is_number(line_v)) {
            rt_error(EK_TYPE, current_line, "'at' line must be a number, got %s",
                     line_v ? val_type_name(line_v->type) : "null");
            val_decref(line_v);
            vm_push(make_null());
            DISPATCH();
        }
        int line;
        if (line_v->type == VAL_INT) {
            if (!vm_value_index_is_int(line_v, &line)) {
                rt_error(EK_VALUE, current_line, "'at' line %lld is out of range",
                         (long long)VAL_I64_RAW(line_v));
                val_decref(line_v);
                vm_push(make_null());
                DISPATCH();
            }
        } else {
            /* R2.6 (#1746 residue): a float line is integer-valued by N5's
             * exact rule. Convert only after the exactness and range checks:
             * `(int)` truncated 8.5 to line 8 and was undefined for NaN, an
             * infinity or a value outside int. */
            double line_d = VAL_F64_RAW(line_v);
            int64_t line_i;
            if (!num_to_i64_exact(line_d, &line_i)) {
                rt_error(EK_VALUE, current_line,
                         "'at' line must be a whole number, got %g", line_d);
                val_decref(line_v);
                vm_push(make_null());
                DISPATCH();
            }
            if (line_i < INT_MIN || line_i > INT_MAX) {
                rt_error(EK_VALUE, current_line, "'at' line %lld is out of range",
                         (long long)line_i);
                val_decref(line_v);
                vm_push(make_null());
                DISPATCH();
            }
            line = (int)line_i;
        }
        val_decref(line_v);
        Value *result = make_null();
        const char *name = chunk->const_interns[name_idx];
        EigsSlot at_slot;
        if (trace_query_at(kind, name, line, &at_slot)) {
            val_decref(result);
            result = slot_to_value(at_slot);
            slot_decref(at_slot);
        }
        vm_push(result);
        DISPATCH();
    }

    CASE(INTERROGATE_NAMED_WHEN): {
        /* #868: `<kw> is x when <N>` — the state at the Nth recorded
         * assignment. The ordinal is on the stack. */
        uint16_t kind = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        Value *ord_v = vm_pop();
        int ord_is_num = (ord_v && val_is_number(ord_v));
        int ord_is_int = ord_v && ord_v->type == VAL_INT;
        int64_t ord_i = ord_is_int ? VAL_I64_RAW(ord_v) : 0;
        double ord_d = ord_is_num && !ord_is_int ? VAL_F64_RAW(ord_v) : 0.0;
        val_decref(ord_v);
        const char *name = chunk->const_interns[name_idx];

        if (!ord_is_num) {
            rt_error(EK_TYPE, current_line,
                "'when' ordinal must be a number");
            vm_push(make_null());
            DISPATCH();
        }
        /* A fractional ordinal names no assignment. Truncating silently would
         * answer a question that was not asked. R2.6 (#1746 residue): the
         * exactness test itself must not cast first -- `(long long)` of NaN,
         * an infinity or a value outside int64 is undefined. */
        int64_t ord_x = 0;
        if (!ord_is_int && !num_to_i64_exact(ord_d, &ord_x)) {
            rt_error(EK_VALUE, current_line,
                "'when' ordinal must be a whole number, got %g", ord_d);
            vm_push(make_null());
            DISPATCH();
        }

        long long ordinal = ord_is_int ? (long long)ord_i : (long long)ord_x;
        EigsSlot w_slot;
        long long total = 0, oldest = 0;
        int r = trace_query_when(kind, name, ordinal, &w_slot, &total, &oldest);
        if (r == TRACE_WHEN_HIT) {
            Value *result = slot_to_value(w_slot);
            slot_decref(w_slot);
            vm_push(result);
            DISPATCH();
        }
        if (r == TRACE_WHEN_EVICTED) {
            /* The runtime HAD this assignment and dropped it to stay bounded.
             * Reporting null here would be indistinguishable from "never
             * assigned" — a wrong answer rather than a missing one. */
            rt_error(EK_VALUE, current_line,
                "assignment %lld of '%s' is outside the retained window "
                "(retaining %lld..%lld; raise EIGS_OCC_WINDOW, currently %d)",
                ordinal, name, oldest, total, trace_occ_window());
            vm_push(make_null());
            DISPATCH();
        }
        /* MISS: the ordinal names an assignment that has not happened. That is
         * a legitimate question with the answer "nothing yet" — null, as with
         * every other unreachable temporal read. */
        vm_push(make_null());
        DISPATCH();
    }

    CASE(DEFAULT_PARAM): {
        /* [slot:16][skip_off:16] — if the caller supplied an explicit
         * arg for this slot (i.e. slot < frame->call_argc), skip the
         * inlined default expression; else fall through and let the
         * default run, ending with OP_SET_LOCAL <slot>; OP_POP. */
        uint16_t slot = read_u16(ip); ip += 2;
        uint16_t skip = read_u16(ip); ip += 2;
        if ((int)slot < frame->call_argc) ip += skip;
        DISPATCH();
    }

    CASE(DESTRUCTURE_UNPACK): {
        /* [n:16] — pop TOS list, verify it's a VAL_LIST of length n,
         * push its elements onto the stack in reverse so element 0
         * ends up at TOS for the N assignment ops the compiler
         * emits after this. Length mismatch raises. */
        uint16_t n = read_u16(ip); ip += 2;
        EigsSlot tgt_s = g_vm.stack[g_vm.sp - 1];
        g_vm.sp -= 1;
        if (!slot_is_ptr(tgt_s) || slot_as_ptr(tgt_s)->type != VAL_LIST) {
            rt_error(EK_TYPE, current_line,
                "destructuring requires a list, got %s",
                slot_type_name(tgt_s));   /* #1637: names bool/null, not "number" */
            slot_decref(tgt_s);
            for (int i = 0; i < n; i++) vm_push_slot(slot_null());
            DISPATCH();
        }
        Value *lst = slot_as_ptr(tgt_s);
        if (lst->data.list.count != n) {
            rt_error(EK_VALUE, current_line,
                "destructuring expected list of length %d, got %d",
                n, lst->data.list.count);
            slot_decref(tgt_s);
            for (int i = 0; i < n; i++) vm_push_slot(slot_null());
            DISPATCH();
        }
        /* Push elements in reverse: stack ends up [..., e[n-1], ..., e[1], e[0]]
         * so each SET op consumes elements in declaration order. Incref each
         * element so the list's release below doesn't free them prematurely. */
        for (int i = n - 1; i >= 0; i--) {
            EigsSlot e = slot_read_owned(list_slot(lst, i));
            vm_push_slot(e);
        }
        slot_decref(tgt_s);
        DISPATCH();
    }

    CASE(SLICE_GET): {
        /* 0.13.0 slicing: pop 3 (end, start, target); push slice of target.
         * Null in either bound means default (0 / len). Same negative
         * resolution rule as single indexing, then 0<=start<=end<=len
         * (note <= on the upper end — a[len:] is the empty slice, not an
         * error). */
        EigsSlot end_s   = g_vm.stack[g_vm.sp - 1];
        EigsSlot start_s = g_vm.stack[g_vm.sp - 2];
        EigsSlot tgt_s   = g_vm.stack[g_vm.sp - 3];
        g_vm.sp -= 3;

        if (!slot_is_ptr(tgt_s)) {
            rt_error(EK_TYPE, g_vm.current_line, "cannot slice %s", slot_type_name(tgt_s));   /* #1637 */
            slot_decref(start_s); slot_decref(end_s); slot_decref(tgt_s);
            vm_push_slot(slot_null());
            DISPATCH();
        }
        Value *target = slot_as_ptr(tgt_s);
        /* -1, not 0, and not left uninitialised. The switch below is exhaustive
         * over ValType — every arm either sets len or raises and DISPATCHes —
         * and it deliberately has no `default:` so -Werror=switch forces a new
         * ValType to choose. But C lets an enum object hold a value outside its
         * enumerators, so gcc cannot prove exhaustiveness and warns that len
         * "may be used uninitialized" at the negative-bound resolution below
         * (gcc 13.3: vm.c:5172). Reaching that path at all means a corrupted
         * type tag. Seeding 0 would then produce a SILENT empty slice; -1 makes
         * the existing 0<=s<=e<=len check fail loudly with an EK_INDEX error
         * naming the impossible length. Reported by an outside first-run
         * attempt, 2026-08-14 — it was in every default build, scrolling past. */
        int len = -1;
        switch (target->type) {
            case VAL_LIST:   len = target->data.list.count; break;
            case VAL_STR:    len = (int)val_str_len(target); break;
            case VAL_BUFFER: len = target->data.buffer.count; break;
            /* Not sliceable. Enumerated rather than covered by a `default:`
             * so -Werror=switch forces a new ValType to choose here. */
            case VAL_FLOAT: case VAL_INT: case VAL_FN: case VAL_BUILTIN: case VAL_NULL:
            case VAL_DICT: case VAL_TEXT_BUILDER: case VAL_BOOL:
                rt_error(EK_TYPE, g_vm.current_line, "cannot slice %s",
                              val_type_name(target->type));
                slot_decref(start_s); slot_decref(end_s); slot_decref(tgt_s);
                vm_push_slot(slot_null());
                DISPATCH();
        }

        /* Extract a slice bound from a slot: null → use default; immediate
         * num or VAL_FLOAT → must be an exact integer. Returns 1 on success
         * (with *out set), 0 on type error (after raising). */
        int start = 0, end = len;
        int bound_err = 0;

        #define READ_SLICE_BOUND(slot, defval, outvar)                        \
            do {                                                              \
                if (slot_is_f64(slot)) {                                      \
                    if (!vm_index_is_int(SLOT_F64_RAW(slot), &(outvar))) {                \
                        rt_error(EK_VALUE, g_vm.current_line,                      \
                            "slice bound must be an integer, got %g", SLOT_F64_RAW(slot));\
                        bound_err = 1;                                        \
                    }                                                         \
                } else if (slot_is_ptr(slot)) {                               \
                    Value *bv = slot_as_ptr(slot);                            \
                    if (bv->type == VAL_NULL) {                               \
                        (outvar) = (defval);                                  \
                    } else if (bv->type == VAL_INT) {                         \
                        if (!vm_value_index_is_int(bv, &(outvar))) {          \
                            rt_error(EK_VALUE, g_vm.current_line,             \
                                "slice bound %lld is out of range",          \
                                (long long)VAL_I64_RAW(bv));                  \
                            bound_err = 1;                                   \
                        }                                                    \
                    } else if (bv->type == VAL_FLOAT) {                         \
                        if (!vm_index_is_int(VAL_F64_RAW(bv), &(outvar))) {      \
                            rt_error(EK_VALUE, g_vm.current_line,                  \
                                "slice bound must be an integer, got %g",     \
                                VAL_F64_RAW(bv));                                \
                            bound_err = 1;                                    \
                        }                                                     \
                    } else {                                                  \
                        rt_error(EK_VALUE, g_vm.current_line,                      \
                            "slice bound must be an integer or null, got %s", \
                            val_type_name(bv->type));                         \
                        bound_err = 1;                                        \
                    }                                                         \
                } else if (slot_is_null(slot)) {                              \
                    (outvar) = (defval);   /* an omitted bound */             \
                } else if (slot_is_smi(slot)) {                               \
                    /* #1758: an int bound is its value, when an int     \
                     * (the C type) holds it. */                         \
                    int64_t _bv = slot_smi_val(slot);                         \
                    if (_bv < INT_MIN || _bv > INT_MAX) {                     \
                        rt_error(EK_VALUE, g_vm.current_line,                 \
                            "slice bound %lld is out of range",               \
                            (long long)_bv);                                  \
                        bound_err = 1;                                        \
                    } else {                                                  \
                        (outvar) = (int)_bv;                                  \
                    }                                                         \
                } else {                                                      \
                    /* #1637: an immediate bool (or any other non-number     \
                     * slot) is not a bound -- never the default one. */     \
                    rt_error(EK_TYPE, g_vm.current_line,                      \
                        "slice bound must be an integer or null, got %s",     \
                        slot_type_name(slot));                                \
                    bound_err = 1;                                            \
                }                                                             \
            } while (0)

        READ_SLICE_BOUND(start_s, 0, start);
        if (!bound_err) READ_SLICE_BOUND(end_s, len, end);
        #undef READ_SLICE_BOUND

        if (bound_err) {
            slot_decref(start_s); slot_decref(end_s); slot_decref(tgt_s);
            vm_push_slot(slot_null());
            DISPATCH();
        }

        /* #2136: retain the supplied kind and exact integer digits; omitted
         * bounds use their resolved integer defaults. */
        EigsNum orig_start = { .is_int = 1, .value.i64 = start };
        EigsNum orig_end = { .is_int = 1, .value.i64 = end };
        if (slot_type(start_s) == VAL_INT || slot_type(start_s) == VAL_FLOAT) orig_start = eigs_slot_number(start_s, __func__);
        if (slot_type(end_s) == VAL_INT || slot_type(end_s) == VAL_FLOAT) orig_end = eigs_slot_number(end_s, __func__);

        /* Resolve negatives against len, then bounds-check 0<=s<=e<=len. */
        if (start < 0) start += len;
        if (end   < 0) end   += len;
        if (start < 0 || start > len || end < 0 || end > len || start > end) {
            raise_slice_range(g_vm.current_line, orig_start, orig_end, len);
            slot_decref(start_s); slot_decref(end_s); slot_decref(tgt_s);
            vm_push_slot(slot_null());
            DISPATCH();
        }

        int n = end - start;
        Value *result;
        if (target->type == VAL_LIST) {
            result = make_list(n);
            /* #1722: make_list charges the sandbox allocation budget and, on
             * refusal, raises a catchable EK_SANDBOX and CAPS capacity at its
             * 8-slot fallback — it never returns a list sized to a refused n.
             * Writing n slots then overflows the heap. Match the other
             * sandbox-refused list allocators (list_reserve_one drops a
             * refused append; builtin_list_insert_at bails after the raise,
             * #1710): when the real capacity is short of n, make no stores.
             * The raise is already latched, so the next DISPATCH's CHECK_ERROR
             * halts the run and the empty result is discarded by sandbox_run's
             * {ok:0}. (For n <= 8 capacity is always >= n, so the common path
             * is unchanged; a successful charge gives capacity == n.) */
            int fill = result->data.list.capacity < n ? 0 : n;
            for (int i = 0; i < fill; i++) {
                EigsSlot e = slot_read_owned(list_slot(target, start + i));
                list_set_slot_owned(result, i, e);
            }
            result->data.list.count = fill;
        } else if (target->type == VAL_STR) {
            /* This raw copy becomes a retained program value. Charge its
             * payload before allocation; make_str_owned then transfers the
             * already-accounted buffer without charging it again. */
            if (!sandbox_charge((size_t)n + 1)) { /* raised; proceed */ }
            char *buf = xmalloc((size_t)n + 1);
            if (n > 0) memcpy(buf, target->data.str + start, (size_t)n);
            buf[n] = '\0';
            /* #1183: n is the slice length by construction. */
            result = make_str_owned_len(buf, (size_t)n);
        } else {
            /* VAL_BUFFER */
            /* As with every other raw buffer producer, charge the newly
             * allocated element storage before xcalloc. A zero-length slice
             * still allocates one sentinel double, matching buffer(). */
            size_t alloc_elems = n > 0 ? (size_t)n : 1;
            if (!sandbox_charge(alloc_elems * sizeof(double))) { /* raised; proceed */ }
            result = xcalloc(1, sizeof(Value));
            result->type = VAL_BUFFER;
            result->data.buffer.count = n;
            result->data.buffer.data = xcalloc(alloc_elems, sizeof(double));
            if (n > 0)
                memcpy(result->data.buffer.data,
                       target->data.buffer.data + start,
                       (size_t)n * sizeof(double));
            result->refcount = 1;
        }

        slot_decref(start_s); slot_decref(end_s); slot_decref(tgt_s);
        vm_push(result);  /* stack takes the constructor's refcount=1 */
        DISPATCH();
    }

    CASE(PREDICATE): {
        /* #262 Step E: bare predicate (converged/stable/...) reads the
         * last-observed binding's SLOT trajectory. With observer state living
         * only on the slot, an operand with no live slot has no trajectory →
         * the predicate is false. */
        uint16_t kind = read_u16(ip); ip += 2;
        if (vm_pred_unobserved(kind, current_line)) {     /* #871 */
            vm_push_slot(slot_null());
            DISPATCH();
        }
        /* #708 opaque band + #711 query view + kind dispatch, shared with the
         * named ops and with the AOT runtime. require_used=0: the bare op has
         * never tested `used`, unlike PREDICATE_SLOT/NAME below. */
        if (!vm_slot_used(g_last_obs_slot_env, g_last_obs_slot_idx) &&
            vm_desc_unrecorded(chunk, current_line, "<last observed>")) {
            vm_push_slot(slot_null()); DISPATCH();
        }
        int result = observer_predicate_at(g_last_obs_slot_env,
                                           g_last_obs_slot_idx, kind, 0);
        vm_push_slot(slot_from_bool(result));   /* #1637 */
        DISPATCH();
    }

    CASE(PREDICATE_SLOT): {
        /* `<predicate> of <local>` — classify the NAMED local's slot trajectory
         * (mirrors REPORT_SLOT), not the global last-observed alias the bare
         * OP_PREDICATE reads. An unobserved/empty slot is false. */
        uint16_t kind = read_u16(ip); ip += 2;
        uint16_t slot = read_u16(ip); ip += 2;
        if (vm_pred_unobserved(kind, current_line)) {     /* #871 */
            vm_push_slot(slot_null());
            DISPATCH();
        }
        Env *e = frame->fn_env;
        if (!vm_slot_used(e, (int)slot) && !vm_slot_value_opaque(e, (int)slot) &&
            vm_desc_unrecorded(chunk, current_line, "slot")) { vm_push_slot(slot_null()); DISPATCH(); }
        int result = observer_predicate_at(e, (int)slot, kind, 1);
        vm_push_slot(slot_from_bool(result));   /* #1637 */
        DISPATCH();
    }

    CASE(PREDICATE_NAME): {
        /* `<predicate> of <name>` — resolve the binding's (env,slot) and classify
         * its slot (mirrors REPORT_NAME). Undefined name raises like GET_NAME. */
        uint16_t kind = read_u16(ip); ip += 2;
        uint16_t name_idx = read_u16(ip); ip += 2;
        if (vm_pred_unobserved(kind, current_line)) {     /* #871 */
            vm_push_slot(slot_null());
            DISPATCH();
        }
        const char *name = chunk->const_interns[name_idx];
        uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
        if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[name_idx] = h; }
        int oidx = -1, odepth = 0;
        Env *oe = env_resolve_chain(frame->env, name, h, &oidx, &odepth);
        if (!oe) {
            eigs_raise_missing_name(name, current_line,
                                    vm_missing_module(frame->env, chunk));
            vm_push_slot(slot_null());
            DISPATCH();
        }
        if (!vm_slot_used(oe, oidx) && !vm_slot_value_opaque(oe, oidx) &&
            vm_desc_unrecorded(chunk, current_line, name)) { vm_push_slot(slot_null()); DISPATCH(); }
        int result = observer_predicate_at(oe, oidx, kind, 1);
        vm_push_slot(slot_from_bool(result));   /* #1637 */
        DISPATCH();
    }

    CASE(UNOBSERVED_BEGIN): {
        g_unobserved_depth++;
        DISPATCH();
    }

    CASE(UNOBSERVED_END): {
        g_unobserved_depth--;
        DISPATCH();
    }

    CASE(LOOP_STALL_CHECK): {
        uint16_t exit_offset = read_u16(ip); ip += 2;
        if (eigs_loop_stall_step(frame->env)) ip += exit_offset;
        DISPATCH();
    }

    CASE(LOOP_CAP_CHECK): {
        uint16_t exit_offset = read_u16(ip); ip += 2;
        if (eigs_loop_cap_step(frame->env)) ip += exit_offset;
        DISPATCH();
    }

    CASE(LOOP_ENTER): {
        eigs_loop_enter(frame->env);
        DISPATCH();
    }

    CASE(LOOP_STALL_NAMED): {
        uint16_t exit_offset = read_u16(ip); ip += 2;
        uint16_t counter_idx = read_u16(ip); ip += 2;
        if (eigs_loop_stall_step_named(frame->env, frame, counter_idx))
            ip += exit_offset;
        DISPATCH();
    }

    CASE(LOOP_CAP_NAMED): {
        uint16_t exit_offset = read_u16(ip); ip += 2;
        uint16_t counter_idx = read_u16(ip); ip += 2;
        if (eigs_loop_cap_step_named(frame->env, frame, counter_idx))
            ip += exit_offset;
        DISPATCH();
    }

    CASE(LOOP_ENTER_NAMED): {
        uint16_t counter_idx = read_u16(ip); ip += 2;
        eigs_loop_enter_named(frame->env, frame, counter_idx);
        DISPATCH();
    }

    CASE(LOOP_EXIT_NAMED): {
        uint16_t counter_depth = read_u16(ip); ip += 2;
        EigsSlot *counter = loop_counter_slot(frame, counter_depth);
        if (counter) {
            loop_iter_store(frame->env, loop_counter_load(counter));
            while (g_vm.sp > frame->bp + (int)counter_depth)
                slot_decref(g_vm.stack[--g_vm.sp]);
        }
        DISPATCH();
    }

    /* ---- Modules ---- */

    CASE(IMPORT): {
        uint16_t idx = read_u16(ip); ip += 2;
        const char *name = chunk->const_interns[idx];

        /* Sandbox capability gate. builtin_sandbox_run's allowlist filters
         * NAMES in the environment; `import` is an OPCODE, so it bypassed the
         * allowlist entirely — a sandboxed chunk could emit OP_IMPORT, read any
         * .eigs file on the box (the request is "lib/%s.eigs" with no
         * validation, so `../../` traverses out of the script tree) and run its
         * body with the FULL builtin set, then call the returned module dict's
         * functions with the same reach. The name gate and the opcode gate have
         * to move together: any future opcode that touches the outside world
         * needs this check too. */
        if (g_sandbox_active) {
            rt_error(EK_SANDBOX, current_line,
                     "import '%s' blocked in sandbox", name);
            vm_push(make_null());
            DISPATCH();
        }

        /* Source acquisition. The embedder's source provider
         * (eigs_set_source_provider) is consulted FIRST in every
         * profile; the filesystem chain is the hosted fallback and does
         * not exist in the freestanding profile (there the provider —
         * e.g. EigenOS's ROM bundle — is the only module source). */
        char abs_path[8192];         /* module-cache key */
        char *source = NULL;
        long source_size = 0;
        char *tape_identity = NULL;
        char *tape_error = NULL;
        char import_warning[4096] = "";

        Value *warning = NULL;
        if (g_replay_enabled) {
            int warning_taken = trace_replay_take("import_warning", &warning);
            if (!warning_taken) {
                rt_error(EK_IO, current_line,
                         "import_warning: recorded result is not replayable");
                vm_push(make_null());
                DISPATCH();
            }
            if (warning && warning->type == VAL_STR && warning->data.str[0])
                fputs(warning->data.str, stderr);
        }
        val_decref(warning);
        int replay_source = trace_source_replay("import_source", &source, &source_size,
                                                 &tape_identity, &tape_error);
        if (replay_source < 0) {
            vm_push(make_null());
            DISPATCH();
        }
        if (replay_source > 0) {
            if (tape_error) {
                rt_error(EK_IO, current_line, "%s", tape_error);
                free(tape_error);
                vm_push(make_null());
                DISPATCH();
            }
            snprintf(abs_path, sizeof abs_path, "%s", tape_identity);
            free(tape_identity);
        }

        const char *provided = source ? NULL : eigs_source_lookup(name);
        if (provided) {
            /* Copy immediately: downstream owns + frees `source`, and
             * the provider's pointer is only guaranteed for this call.
             * Cache key uses a NUL-adjacent prefix no real path can
             * start with, so provider modules can't collide with files. */
            snprintf(abs_path, sizeof(abs_path), "\x01provider:%.1024s", name);
            Value *provider_cached = NULL;
            if (eigs_module_cache_get(abs_path, &provider_cached)) {
                if (__builtin_expect(g_trace_enabled, 0)) {
                    Value *warning_record = make_str("");
                    trace_nondet_value("import_warning", warning_record);
                    val_decref(warning_record);
                    trace_source_record("import_source", "", 0, abs_path, NULL);
                }
                vm_push(provider_cached);
                DISPATCH();
            }
            source = xstrdup(provided);
            source_size = (long)strlen(source);
        }
#if EIGENSCRIPT_FREESTANDING
        if (!source) {
            /* Raise with the real cause: there is no filesystem here,
             * and the registered provider (if any) had no entry. */
            char message[1400];
            snprintf(message, sizeof message,
                "import: module '%s' not found — no filesystem in the "
                "freestanding profile (no source-provider entry)", name);
            if (__builtin_expect(g_trace_enabled, 0)) {
                Value *warning_record = make_str("");
                trace_nondet_value("import_warning", warning_record);
                val_decref(warning_record);
            }
            trace_source_record("import_source", NULL, 0, NULL, message);
            rt_error(EK_IO, current_line, "%s", message);
            vm_push(make_null());
            DISPATCH();
        }
#else
        if (!source) {
            char request[4096];
            char path_buf[8192];
            char shadowed[8192];


            /* #1056: functions retain their containing file's directory
             * even when called after the importing/loading frame returns. */
            const char *resolve_base = eigs_current_file_dir();

            /* #821: PROJECT-FIRST resolution, #904: a stdlib-root hit on the
             * bare request is the stdlib arm. Both live in eigs_import_resolve
             * (#1046) -- the ONE resolver, shared with the observer gate's
             * compile-time pass in compiler.c, so the module the gate scanned
             * before line 1 ran is the module compiled here. Resolving inline
             * in this handler is what kept #915's import half open: a second
             * copy would drift (#737). Do not re-inline it. */
            if (!eigs_import_resolve(resolve_base, name, path_buf, sizeof(path_buf),
                                     shadowed, sizeof(shadowed))) {
                snprintf(request, sizeof(request), "%.1024s.eigs and lib/%.1024s.eigs", name, name);
                char *message = eigs_file_resolve_message("import", resolve_base, request);
                if (__builtin_expect(g_trace_enabled, 0)) {
                    Value *warning_record = make_str("");
                    trace_nondet_value("import_warning", warning_record);
                    val_decref(warning_record);
                }
                trace_source_record("import_source", NULL, 0, NULL, message);
                rt_error(EK_IO, current_line, "%s", message);
                free(message);
                vm_push(make_null());
                DISPATCH();
            }
            if (shadowed[0] && import_collision_first_report(name)) {
                char ureal[8192];
                if (!realpath(path_buf, ureal))
                    snprintf(ureal, sizeof(ureal), "%s", path_buf);
                snprintf(import_warning, sizeof import_warning,
                        "Warning: import '%.1024s' matches both a "
                        "project file and a stdlib module — using '%.1024s', "
                        "shadowing '%.1024s' (project-first; rename the file "
                        "to use the stdlib module)\n",
                        name, ureal, shadowed);
                fputs(import_warning, stderr);
            }

            /* The resolver has supplied the stable cache identity; consult it
             * before opening the module.  A cached module remains usable even
             * if its backing file was removed or replaced by a directory. */
            if (!realpath(path_buf, abs_path))
                snprintf(abs_path, sizeof(abs_path), "%s", path_buf);
            Value *early_cached = NULL;
            if (eigs_module_cache_get(abs_path, &early_cached)) {
                if (__builtin_expect(g_trace_enabled, 0)) {
                    Value *warning_record = make_str(import_warning);
                    trace_nondet_value("import_warning", warning_record);
                    val_decref(warning_record);
                    trace_source_record("import_source", "", 0, abs_path, NULL);
                }
                vm_push(early_cached);
                DISPATCH();
            }

            /* Module cache: canonicalize to absolute path so two different
             * importers (different cwds, different relative paths) hash to
             * the same entry. A miss re-executes; a hit binds the same dict
             * (shared mutable state — by design, mirrors Python/JS). */
            if (!realpath(path_buf, abs_path)) {
                /* realpath shouldn't fail here (we just resolved + access'd
                 * the file) but fall back to the resolved path so the cache
                 * still functions when it does. */
                snprintf(abs_path, sizeof(abs_path), "%s", path_buf);
            }
            source = read_file_util(path_buf, &source_size);
            if (!source) {
                char message[1400];
                snprintf(message, sizeof message, "import: cannot read '%s'", name);
                if (__builtin_expect(g_trace_enabled, 0)) {
                    Value *warning_record = make_str(import_warning);
                    trace_nondet_value("import_warning", warning_record);
                    val_decref(warning_record);
                }
                trace_source_record("import_source", NULL, 0, NULL, message);
                rt_error(EK_IO, current_line, "%s", message);
                vm_push(make_null());
                DISPATCH();
            }
        }
#endif /* !EIGENSCRIPT_FREESTANDING */

        if (!g_replay_enabled) {
            if (__builtin_expect(g_trace_enabled, 0)) {
                Value *warning_record = make_str(import_warning);
                trace_nondet_value("import_warning", warning_record);
                val_decref(warning_record);
            }
            if (!trace_source_record("import_source", source,
                                     (size_t)source_size, abs_path, NULL)) {
                free(source);
                vm_push(make_null());
                DISPATCH();
            }
        }
        Value *cached_dict = NULL;
        if (eigs_module_cache_get(abs_path, &cached_dict)) {
            free(source);
            vm_push(cached_dict);
            DISPATCH();
        }

        /* #496: circular-import guard. `abs_path` is a confirmed cache
         * miss here (both source branches above return on a hit), so if
         * it is already on the in-flight load stack this import re-enters
         * a module whose load hasn't finished — a cycle that would
         * otherwise recurse to a C-stack SIGSEGV. Raise a catchable error
         * instead. The enter/leave brackets vm_execute below, where any
         * nested import runs. */
        if (eigs_loading_active(abs_path)) {
            free(source);
            rt_error(EK_IO, current_line,
                "import: circular dependency — '%s' is already being loaded",
                name);
            vm_push(make_null());
            DISPATCH();
        }

        /* #1388/#2180: under the sealed builtin layer, not the importer's
         * globals. A builtin name means the builtin unless the MODULE rebinds
         * it; every other name must be local or explicitly imported. */
        Env *mod_env = env_new(g_builtin_env);
        int saved_errors = g_parse_errors;
        g_parse_errors = 0;
        EigsStderrSilence parse_guard;
        eigs_json_parse_silence_begin(&parse_guard);
        TokenList tl = tokenize(source);
        ASTNode *ast = parse(&tl);
        eigs_json_parse_silence_end(&parse_guard);
        if (g_parse_errors > 0) {
            g_parse_errors = saved_errors;
            free_ast(ast);  /* partial tree from the failed module parse (cf. #214) */
            free_tokenlist(&tl);
            free(source);
            env_decref(mod_env);
            rt_error(EK_PARSE, current_line, "import: parse errors in '%s'", name);
            vm_push(make_null());
            DISPATCH();
        }
        /* Compile-stage diagnostics gate below (#337) — the counter stays
         * zeroed through compile_ast, mirroring eval/load_file. */

        Env *saved_load = g_load_env;
        g_load_env = mod_env;

        /* Anchor nested imports at this module's directory. dirname()
         * derived from the canonicalized abs_path so the per-module
         * resolve dir survives symlinks and `..` segments. */
        char saved_resolve_dir[sizeof(g_import_resolve_dir)];
        memcpy(saved_resolve_dir, g_import_resolve_dir, sizeof(saved_resolve_dir));
        const char *last_slash = strrchr(abs_path, '/');
        if (last_slash && last_slash != abs_path) {
            size_t dlen = (size_t)(last_slash - abs_path);
            if (dlen >= sizeof(g_import_resolve_dir))
                dlen = sizeof(g_import_resolve_dir) - 1;
            memcpy(g_import_resolve_dir, abs_path, dlen);
            g_import_resolve_dir[dlen] = '\0';
        } else if (last_slash == abs_path) {
            g_import_resolve_dir[0] = '/';
            g_import_resolve_dir[1] = '\0';
        } else {
            g_import_resolve_dir[0] = '\0';
        }

        int saved_boundary = g_compile_module_boundary;
        g_compile_module_boundary = 1;                   /* #373 */
        /* #589: this module's OWN top-level statements compile here too
         * (mod_env's parent is g_global_env — the importer's scope).
         * Mark it so a bare top-level `name is expr` binds/updates only
         * within mod_env and never walks through to the importer's
         * global — load_file does NOT set this (its documented contract
         * keeps top-level writes in the caller's current scope). */
        int saved_import_toplevel = g_compile_import_toplevel;
        g_compile_import_toplevel = 1;
        /* #1046: the observer gate may have CLOSED on evidence gathered when
         * the importing unit was compiled -- its eager pass resolved this
         * literal import through the same resolver and scanned the module
         * then. The module scanned and the module compiled now are two reads
         * with the whole program in between; see builtin_load_file for the
         * two shapes (rewrite, shadow) and for why the predicate is the
         * module's OWN verdict against the sticky history-gap flag rather
         * than a one-shot bit transition. ACQUIRE pairs with
         * eigs_obs_enable's store order. */
        int obs_before_module = obs_flag_load_acquire(obs_needed);
        EigsChunk *mod_chunk = compile_ast(ast, mod_env, source, abs_path);
        g_compile_module_boundary = saved_boundary;
        g_compile_import_toplevel = saved_import_toplevel;
        /* The override belongs to compilation, not module execution. Runtime
         * eval must inherit its executing function's retained source directory,
         * even when that function is called by this imported module. */
        memcpy(g_import_resolve_dir, saved_resolve_dir, sizeof(saved_resolve_dir));
        if (mod_chunk && chunk_reads_observer(mod_chunk) &&
            (!obs_before_module || g_obs_history_gap)) {
            obs_flag_store(obs_history_gap, 1);
            g_parse_errors = saved_errors;
            chunk_free(mod_chunk);
            g_load_env = saved_load;
            free_ast(ast);
            free_tokenlist(&tl);
            free(source);
            env_decref(mod_env);
            rt_error(EK_IO, current_line,
                "import: '%s' reads observer state, but the observer gate was "
                "closed when this program's earlier assignments ran — they have no "
                "recorded history, so an observer query about them would answer a "
                "rest value rather than the truth. Re-run with EIGS_OBS_FORCE=1.",
                name);
            vm_push(make_null());
            DISPATCH();
        }
        if (g_parse_errors > 0) {
            g_parse_errors = saved_errors;
            chunk_free(mod_chunk);
            g_load_env = saved_load;
            free_ast(ast);
            free_tokenlist(&tl);
            free(source);
            env_decref(mod_env);
            rt_error(EK_PARSE, current_line, "import: compile errors in '%s'", name);
            vm_push(make_null());
            DISPATCH();
        }
        g_parse_errors = saved_errors;
        eigs_loading_enter(abs_path);            /* #496 */
        Value *mod_result = vm_execute(mod_chunk, mod_env);
        eigs_loading_leave(abs_path);            /* #496 */
        if (mod_result) val_decref(mod_result);
        chunk_free(mod_chunk);   /* creator ref; module fns hold their own */
        g_load_env = saved_load;
        free_ast(ast);
        free_tokenlist(&tl);
        free(source);

        /* Collect module bindings into dict */
        /* mod_env has bindings from module execution */
        Value *mod_dict = make_dict(mod_env->count);
        for (int mi = 0; mi < mod_env->count; mi++) {
            if (!mod_env->names[mi] || mod_env->names[mi][0] == '_') continue;
            Value *mv = slot_to_value(mod_env->values[mi]);
            dict_set(mod_dict, mod_env->names[mi], mv);
            val_decref(mv);
        }
        /* Cache before dropping the creator ref — the cache takes its
         * own ref on both dict and env, so the module env stays alive
         * (a fn-free module would otherwise be reclaimed immediately,
         * which is fine, but caching the env keeps observer-trace
         * identity stable across re-imports). */
        /* #1057: the dict is a LIVE VIEW of mod_env, not a snapshot —
         * `M.x` reads the module's current binding and `M.x is v` writes
         * it. attach takes an owning ref on mod_env. */
        eigs_module_ns_attach(mod_dict, mod_env);
        if (!eigs_module_cache_put(abs_path, mod_dict, mod_env)) {
            /* #1144: another thread finished the same import first. Adopt ITS
             * instance instead of pushing this thread's private one.
             *
             * Dropping the store and pushing the private dict anyway is a
             * SILENT SPLIT BRAIN: `M.x is v` through the loser's handle lands
             * in an instance nothing else can reach, and a reader that lost
             * the race never observes the winner's state. Executed on this
             * branch before the fix (two workers importing one slow module,
             * writer sets 41, reader reads after a 300k-iteration spin):
             *   writer=41 reader=7 main=41 | writer=41 reader=7 main=7 | ...
             * the reader NEVER saw 41 in six runs. On a6333bb the same
             * program died loudly ("import: circular dependency"), so the
             * loader fix had converted a loud failure into a quiet one.
             *
             * The cache never removes an entry (only eigs_module_cache_clear
             * at exit does), so the get below cannot miss; the `if` is
             * defensive and falls through to the old behaviour rather than
             * pushing nothing. */
            Value *winner = NULL;
            eigs_module_cache_get(abs_path, &winner);   /* owned ref */
            if (winner) {
                /* Drops the creator ref on the private dict, which detaches
                 * its namespace edge and releases the env ref attach took;
                 * the env_decref below is this frame's own creator ref. */
                val_decref(mod_dict);
                env_decref(mod_env);
                vm_push(winner);
                DISPATCH();
            }
        }
        env_decref(mod_env);
        vm_push(mod_dict);
        DISPATCH();
    }

    CASE(MATCH): {
        /* Match is compiled as a series of DUP+compare+jump by the compiler.
         * This opcode is not used in the current compiler output. */
        read_u16(ip); ip += 2;
        vm_push(make_null());
        DISPATCH();
    }

    CASE(LISTCOMP_BEGIN): {
        vm_push(make_list(8));
        DISPATCH();
    }

    CASE(LISTCOMP_APPEND): {
        Value *item = vm_pop();
        /* Stack: [..., accumulator, iter_state]. Accumulator is 2 below TOS. */
        if (g_vm.sp >= 2) {
            Value *accum = STK_AS_VAL(g_vm.sp - 2);
            if (accum && accum->type == VAL_LIST)
                list_append(accum, item);
        }
        val_decref(item);
        DISPATCH();
    }

    CASE(BINARY_LINE): {
        g_vm.binary_prev_line = current_line;
        g_vm.binary_prev_trace_line = g_vm_multithreaded
            ? current_line : trace_current_line_load();
        /* Same stamp/tape behavior as LINE; only its lifetime differs. */
        goto vm_stamp_line;
    }

    CASE(BINARY_LINE_END): {
        current_line = g_vm.binary_prev_line;
        g_vm.current_line = current_line;
        if (!g_vm_multithreaded)
            trace_current_line_store(g_vm.binary_prev_trace_line);
        if (__builtin_expect(g_trace_enabled, 0))
            trace_line(g_vm.binary_prev_trace_line);
        DISPATCH();
    }

    CASE(LINE):
    vm_stamp_line: {
        uint32_t line = read_u32(ip); ip += 4;   /* #630: 32-bit operand */
        current_line = (int)line;
        g_vm.current_line = (int)line;
        /* History stamping needs the current line whether or not a tape
         * is open — a plain global store is far cheaper than the call
         * (17.8M calls per 500k DMG-shaped steps before this change).
         * #297: skip under MT — the global is shared, history/replay is a
         * single-threaded feature, and the error line is carried per-thread by
         * g_vm.current_line above. (The hot single-threaded path is unchanged:
         * one predicted branch on an already-cached flag.) */
        if (!g_vm_multithreaded) trace_current_line_store(line);
        if (__builtin_expect(g_trace_enabled || g_replay_enabled, 0))
            trace_line(line);
        DISPATCH();
    }

    CASE(DISPATCH): {
        /* Native dispatch: stack [table, key, arg] -> table[key](arg).
         * Exact number extraction matches builtin_dispatch: ints retain all
         * bits, floats satisfy N5 before the C index-range check (#1849).
         * Table and arg are heap pointers in practice (list + ctx). */
        EigsSlot arg_s   = g_vm.stack[g_vm.sp - 1];
        EigsSlot key_s   = g_vm.stack[g_vm.sp - 2];
        EigsSlot table_s = g_vm.stack[g_vm.sp - 3];
        g_vm.sp -= 3;

        ValType key_type = slot_type(key_s);
        if (key_type != VAL_FLOAT && key_type != VAL_INT) {
            slot_decref(arg_s); slot_decref(key_s); slot_decref(table_s);
            rt_error(EK_TYPE, current_line, "dispatch: key must be a number");
            vm_push_slot(slot_null());
            DISPATCH();
        }
        EigsNum key_n = eigs_slot_number(key_s, "dispatch");
        slot_decref(key_s);
        int64_t key_i;
        if (key_n.is_int) {
            key_i = key_n.value.i64;
        } else if (!num_to_i64_exact(key_n.value.f64, &key_i)) {
            slot_decref(arg_s); slot_decref(table_s);
            rt_error(EK_VALUE, current_line,
                "dispatch key must be an integer, got %g", key_n.value.f64);
            vm_push_slot(slot_null());
            DISPATCH();
        }
        if (key_i < INT_MIN || key_i > INT_MAX) {
            slot_decref(arg_s); slot_decref(table_s);
            raise_dispatch_range(current_line, key_n);
            vm_push_slot(slot_null());
            DISPATCH();
        }
        int key = (int)key_i;

        if (!slot_is_ptr(table_s)) {
            slot_decref(arg_s); slot_decref(table_s);
            rt_error(EK_TYPE, current_line, "dispatch: table must be a list");
            vm_push_slot(slot_null());
            DISPATCH();
        }

        Value *table = slot_as_ptr(table_s);
        if (table->type != VAL_LIST) {
            slot_decref(arg_s); slot_decref(table_s);
            rt_error(EK_TYPE, current_line, "dispatch: table must be a list");
            vm_push_slot(slot_null());
            DISPATCH();
        }
        /* Out-of-range key stays a silent null on BOTH implementations —
         * deliberate (sparse dispatch tables); see builtin_dispatch. */
        if (key < 0 || key >= table->data.list.count) {
            slot_decref(arg_s); slot_decref(table_s);
            vm_push_slot(slot_null());
            DISPATCH();
        }

        EIGS_VIEW_NOCHECK(fn_view);

        Value *fn = list_get_view(table, key, &fn_view);

        if (fn && fn->type == VAL_BUILTIN) {
            Value *arg = slot_to_value(arg_s);
            slot_decref(arg_s);
            frame->ip = ip;   /* host-frame line for traces, as CASE(CALL) */
            Env *saved = g_builtin_call_env;
            g_builtin_call_env = frame->env;
            Value *result = eigs_call_builtin(fn->data.builtin, arg);
            g_builtin_call_env = saved;
            if (!result) {
                result = make_null();
            } else {
                /* Borrow protocol (#546/#720) — run before val_decref(arg). */
                vm_borrow_compensate(arg, result, 1, fn, frame->env);
            }
            if (result != arg) val_decref(arg);
            slot_decref(table_s);
            vm_push(result);
            /* A blocking builtin can return because a peer requested exit. */
            POLL_STATE_EXIT();
            CHECK_ERROR();
            eigs_view_check(&fn_view);
            DISPATCH();
        }

        if (fn && fn->type == VAL_FN && fn->data.fn.body_count == -1) {
            /* Bytecode function — push frame inline (no re-entry).
             * Bind the single param directly from the slot (no boxing).
             * Stage 5i: single-arg dispatch, so only param_count <= 1
             * callees pass the take gate (fully-bound requirement). */
            EigsChunk *fn_chunk = (EigsChunk *)fn->data.fn.body;
            Env *call_env = vm_take_call_env(fn_chunk, fn->data.fn.closure,
                                             fn->data.fn.param_count, 1);
            if (call_env) {
                if (fn->data.fn.param_count > 0) {
                    env_rebind_param_slot(call_env, 0, arg_s);
                }
            } else {
            call_env = env_new(fn->data.fn.closure);
            int dpc = fn->data.fn.param_count;
            if (dpc > 0) {
                uint32_t ph = fn->data.fn.param_hashes ? fn->data.fn.param_hashes[0]
                                                       : env_hash_name(fn->data.fn.params[0]);
                vm_bind_fresh_param(call_env, 0,
                    fn->data.fn.params[0], fn->data.fn.param_intern_tbl, ph, arg_s);
            }
            /* DISPATCH always feeds argc=1; underfed tail slots
             * [1..param_count) get null placeholders, then
             * OP_DEFAULT_PARAM fills the defaulted ones. #1661: with or
             * without defaults — see CASE(CALL). */
            if (dpc > 1) {
                uint32_t *phashes = fn->data.fn.param_hashes;
                for (int i = 1; i < dpc; i++) {
                    uint32_t ph = phashes ? phashes[i]
                                          : env_hash_name(fn->data.fn.params[i]);
                    env_bind_fresh_param_slot(call_env,
                        fn->data.fn.params[i], fn->data.fn.param_intern_tbl, ph, slot_null());
                }
            }
            /* Pre-allocate slots for non-captured locals */
            if (fn_chunk->local_count > dpc)
                env_reserve_slots(call_env, fn_chunk->local_count);
            }
            /* Both binding helpers retain their slot. Drop DISPATCH's popped
             * argument reference after binding, including the zero-param case.
             * #1171: the TABLE is what holds the callee (fn is a view into
             * it), so its reference is released only after the frame holds
             * the chunk, as CASE(CALL) releases its callee. */
            slot_decref(arg_s);

            frame->ip = ip;
            if (g_vm.frame_count >= VM_FRAMES_MAX) {
                rt_error(EK_LIMIT, current_line, "call stack overflow");
                env_decref(call_env);
                slot_decref(table_s);
                vm_push(make_null());
                eigs_view_check(&fn_view);
                DISPATCH();
            }
            frame = &g_vm.frames[g_vm.frame_count++];
            /* callframe_init also stamps saved_stall_count/saved_loop_iter,
             * which this site used to leave unset — RETURN then restored
             * stale counters from a previous frame at this depth (#743).
             * The globals are deliberately NOT zeroed here (dispatch keeps
             * the caller's budget, matching pre-#743 behavior). */
            callframe_init(frame, fn_chunk, call_env, fn, 1, 1);
            slot_decref(table_s);
            if (!g_vm_multithreaded) fn_chunk->exec_count++;   /* #297: shared, JIT-only */

            /* JIT hook (mirror of OP_CALL bytecode-fn path; #533 task gate,
             * #728 MT gate — see the OP_CALL hook). */
            if (fn_chunk->jit_state == 0 && !g_vm_multithreaded && !g_task_sched &&
                !g_sandbox_active)
                jit_try_compile_chunk(fn_chunk);
            if (fn_chunk->jit_code && !g_vm_multithreaded && !g_task_sched &&
                !g_sandbox_active) {   /* #873, #940: see the OP_CALL hook */
                jit_call(fn_chunk->jit_code);
                if (fn_chunk->jit_advance == -1) {
                    /* Stage 4s: OP_RETURN sentinel — see OP_CALL hook.
                     * Popped frame's chunk ref is ours to drop. */
                    chunk_decref(fn_chunk);
                    if (g_vm.frame_count <= base_frame) {
                        EigsSlot result_s = g_vm.stack[--g_vm.sp];
                        eigs_view_check(&fn_view);
                        /* Transfer the slot's owned ref into a Value*: the one conversion,
                         * with its #1758 int arm (it was spelled out at four sites). */
                        return slot_bridge_unwrap(result_s);
                    }
                    frame = &g_vm.frames[g_vm.frame_count - 1];
                    ip = frame->ip;
                    chunk = frame->chunk;
                    current_line = g_vm.current_line;
                    eigs_view_check(&fn_view);
                    DISPATCH();
                }
                if (fn_chunk->jit_advance == -2) {
                    /* Stage 5f deep bail — see the OSR site. */
                    frame = &g_vm.frames[g_vm.frame_count - 1];
                    ip = frame->ip;
                    chunk = frame->chunk;
                    current_line = g_vm.current_line;
                    eigs_view_check(&fn_view);
                    DISPATCH();
                }
                frame->ip += fn_chunk->jit_advance;
                current_line = g_vm.current_line;
            }

            ip = frame->ip;
            chunk = fn_chunk;
            eigs_view_check(&fn_view);
            DISPATCH();
        }

        /* Null slot (a hole in the table) is a silent null, matching
         * builtin_dispatch. VAL_FN with an AST body also nulls there
         * (unreachable post-bytecode-migration, kept for parity). */
        if (!fn || fn->type == VAL_NULL || fn->type == VAL_FN) {
            slot_decref(arg_s); slot_decref(table_s);
            vm_push_slot(slot_null());
            eigs_view_check(&fn_view);
            DISPATCH();
        }

        /* Anything else in-range is a populated-with-non-function bug in
         * the program — raise like builtin_dispatch (#353). */
        slot_decref(arg_s); slot_decref(table_s);
        rt_error(EK_TYPE, current_line, "dispatch: slot %d is not a function", key);
        vm_push_slot(slot_null());
        eigs_view_check(&fn_view);
        DISPATCH();
    }

    CASE(WIDE): {
        /* Not yet implemented — placeholder */
        DISPATCH();
    }

    /* Should not reach here */
    chunk_decref(g_vm.frames[g_vm.frame_count - 1].chunk);
    g_vm.frame_count--;
    return make_null();

vm_error_halt:
    vm_error_flush_pending(chunk, ip);   /* #407: belt — normally flushed by CHECK_ERROR */
    /* Uncaught runtime error: unwind every frame this vm_run owns
     * ([base_frame, frame_count)) the same way OP_RETURN does — drain the
     * frame's stack window, free its env if owned, restore the per-frame
     * loop-stall globals — then return null. g_has_error is left set on
     * purpose: the caller (re-entrant vm_run via CHECK_ERROR, or main via
     * its exit code) is responsible for reporting it. */
    while (g_vm.frame_count > base_frame) {
        CallFrame *f = &g_vm.frames[g_vm.frame_count - 1];
        while (g_vm.sp > f->bp) slot_decref(g_vm.stack[--g_vm.sp]);
        if (f->owns_env) env_decref(f->env);
        g_loop_stall_count = f->saved_stall_count;
        g_loop_iterations  = f->saved_loop_iter;
        g_sandbox_loop_iterations = f->saved_sandbox_loop_iter;
        chunk_decref(f->chunk);   /* frame's ref */
        g_vm.frame_count--;
    }
    g_unobserved_depth = entry_unobserved_depth;
    return make_null();

vm_suspend_halt:
    /* #408 suspend: the OPPOSITE of vm_error_halt — do NOT drain the frames,
     * we are preserving them. Sync the live current_line, then hand the whole
     * live slice [0, frame_count)/[0, sp) to the copying-stack save-buffer and
     * retreat the VM to empty so the scheduler can run the next task at base 0.
     * Ownership moves with the memcpy'd bytes; g_task_suspend_request is
     * cleared by the save. Returns NULL — the scheduler distinguishes a
     * suspend from a real result via the task's state (TASK_SUSPENDED). */
    g_vm.current_line = current_line;
    task_save_slice(task_current_running());
    g_task_suspend_request = 0;
    return NULL;
}

/* Ordinary fresh-entry wrapper — the common path for every non-task call. */
static Value *vm_run(EigsChunk *chunk, Env *env, int call_argc) {
    return vm_run_ex(chunk, env, NULL, call_argc);
}

/* ---- The VM half of the task seam (#744) -------------------------------
 * The cooperative scheduler (src/task.c) drives tasks through THIS dispatch
 * loop, so it needs two ways in and one error accessor. They are wrappers,
 * not promotions: `vm_run_ex` is the 3131-line dispatch function and
 * `vm_take_error_value` is inlined into CHECK_ERROR, and making either
 * externally visible would cost the compiler its interprocedural view of the
 * hot loop to save three lines here. Both stay `static`.
 *
 * What did NOT move with the scheduler, and why: the `jit_helper_*` runtime
 * ABI. It consumes the `static inline` vm_push / vm_pop / vm_slot_lift, so
 * moving it needs those promoted to a private header first — a different
 * change with a different risk profile (see #744 item 5). */
Value *vm_task_run_entry(EigsChunk *chunk, Env *env, int call_argc) {
    return vm_run_ex(chunk, env, NULL, call_argc);
}
Value *vm_task_resume(Task *t) {
    return vm_run_ex(NULL, NULL, t, 0);   /* frame already exists */
}
Value *vm_task_take_error(void) {
    return vm_take_error_value();
}

/* ---- Public API ---- */


static Value *vm_execute_common(EigsChunk *chunk, Env *env, int call_argc);

/* #997: same as vm_execute, but the caller states how many parameter slots it
 * actually supplied. vm_execute assumes ALL of them — correct for module-level
 * code and handler entries, which bind every slot — but wrong for spawn /
 * task_spawn / a builtin callback, where an under-arity entry must still let
 * the callee's OP_DEFAULT_PARAM prologue fire. Passing param_count from those
 * paths is what made `spawn of [d, 1]` bind b = null where `d of 1` binds
 * b = 3. Never pass an argc that is too LOW: a default would then fire OVER an
 * explicit argument, which is worse than the bug this closes. */
Value *vm_execute_argc(EigsChunk *chunk, Env *env, int call_argc) {
    return vm_execute_common(chunk, env, call_argc);
}

Value *vm_execute(EigsChunk *chunk, Env *env) {
    return vm_execute_common(chunk, env, chunk->param_count);
}

static Value *vm_execute_common(EigsChunk *chunk, Env *env, int call_argc) {
    /* #915: user code is now executing, so from here on an eigs_obs_enable_runtime()
     * leaves the bindings already assigned without history — that is what the
     * sticky obs_history_gap records, and it is the half of the load guard that
     * survives a mid-run arming.
     *
     * SET HERE, not at the call sites. It used to be set in exactly one place
     * (main.c, immediately before its own vm_execute), which made it a
     * hand-maintained caller list of one — the drift shape compile_ast
     * deliberately avoids by OR-ing its verdict at the single choke point every
     * compilation path funnels through. Every EigsState that main.c did not
     * create therefore ran with the flag at 0, so a mid-run arming recorded NO
     * gap and the guard short-circuited: the exact one-shot unsoundness an
     * earlier round had already fixed once, live again on ext_http `code`
     * routes and the WASM playground.
     *
     * Executed over HTTP before this line existed: a geometrically decaying
     * value reported `equilibrium` where the truth is `improving`, 3/3, rc 200,
     * no error — while the identical source on the CLI correctly refused to
     * answer. Patching the two known entry points would have left the next one
     * to rediscover it.
     *
     * GUARDED, per the #297 write-once pattern: an unconditional store here is
     * a write-write race the moment workers exist — every spawned thread
     * re-stored 1 into the same per-state field, and the TSan CI lane flagged
     * it in six programs at this line (a lane no local run covers; the local
     * suite was 4117/4117 green). The guard removes ALL concurrent writes, not
     * just narrows them: a worker thread is created BY an executing VM, so by
     * the time any worker reaches this line the main thread's store already
     * happened-before it (pthread_create), the read sees 1, and nobody stores.
     * Two threads can both see 0 only if two VMs execute a state that neither
     * has ever executed — impossible: workers exist only downstream of an
     * execute, and every embed/eval entry runs its first execute on the
     * creating thread. */
    if (!g_obs_exec_started) obs_flag_store(obs_exec_started, 1);

    vm_init();
    /* Only the OUTERMOST vm_execute drives the scheduler; a nested call
     * (eval/dispatch/import/comparator) runs to completion on the C stack and
     * may not suspend (enforced at CASE(CALL) via base_frame). Do not infer
     * this from frame_count: a task whose entry is a builtin has no bytecode
     * frame while that builtin invokes a user callback. In that shape the
     * callback used to re-enter the scheduler and deadlock its own task
     * (#1437). execute_depth follows the native vm_execute boundary itself. */
    int outermost = (g_vm.execute_depth == 0);
    g_vm.execute_depth++;
    /* #1434: native code that runs interpreted code (a builtin's callback,
     * an embedder's eval, the AOT) gets back the line it entered with, on
     * every exit. The callee's OP_LINEs overwrite both the VM line and the
     * process-global trace stamp, and #1424's ret_line restore covers only a
     * RETURN: a chunk that error-halts (sandbox_run swallows the error and the
     * caller's expression raises next) left the VM line on the callee's line,
     * and nothing restored the trace stamp, which is the line an embedder or
     * an AOT binary with no live frame raises at (vm_current_line) and files
     * its stores under (prev_record_assign). The trace store is skipped under
     * MT, as at OP_LINE (#297). */
    int entry_vm_line    = g_vm.current_line;
    /* With a VM frame live the VM line is the caller's line: #1424 restores it
     * on RETURN, the trace stamp it does not, so after `mk of k` returned the
     * stamp still held mk's last line when `sort_by of (mk of k)` entered here.
     * Only a native producer with no frame (the AOT, an embedder) keeps the
     * stamp as its line. Where no call returned in between the two are equal
     * (OP_LINE writes both), so tapes of other shapes do not move. */
    int entry_trace_line = (g_vm.frame_count > 0 && !g_vm_multithreaded)
                           ? entry_vm_line : trace_current_line_load();
    Value *r = vm_run(chunk, env, call_argc);
    /* #744: TaskScheduler and the trampoline live in task.c. This is the one
     * place the VM hands control to them; with no scheduler armed it returns
     * `r` unchanged, so a program that never spawns pays one call. */
    if (outermost) r = task_sched_after_outermost(r);
    g_vm.execute_depth--;
    g_vm.current_line = entry_vm_line;
    if (!g_vm_multithreaded) {
        trace_current_line_store(entry_trace_line);
        /* The tape tools (eigs step, eigsdap) file an assignment under the
         * last L record before it, live history under the stamp: put the
         * restored line on the tape too, or a store the caller makes next
         * reads the callee's line there and the entering line here. Line 0
         * is "no line" (main's own entry, an embedder that never stamps), so
         * it writes nothing. trace_line dedups against the tape's last L. */
        if (__builtin_expect(g_trace_enabled || g_replay_enabled, 0) &&
            entry_trace_line > 0)
            trace_line(entry_trace_line);
    }
    return r;
}

/* #1763: keep the wrapper's addressed int64 scratch and range checks out of
 * vm_run_ex. Appended here to preserve every census site's source line. */
__attribute__((noinline, cold))
int vm_index_is_int(double d, int *out) {
    int64_t i;
    if (!num_to_i64_exact(d, &i)) return 0;
    if (i < INT_MIN) *out = INT_MIN;
    else if (i > INT_MAX) *out = INT_MAX;
    else *out = (int)i;
    return 1;
}
