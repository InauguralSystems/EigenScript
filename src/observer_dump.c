/* Live SIGUSR1 diagnostics. The VM consumes the request at a loop safepoint. */
#include "eigenscript.h"
#include "vm.h"
#include "trace.h"
#include <stdio.h>
#include <string.h>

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
                for (i = 0; i < 100 && i < val_str_len(v) && o + 2 < nbuf; i++) {
                    unsigned char c = eigs_char_byte(v->data.str[i]);
                    buf[o++] = (c >= 32 && c < 127) ? eigs_byte_char(EIGS_NARROW(unsigned char, c)) : ' ';
                }
                if (i < val_str_len(v) && o + 5 <= nbuf) { memcpy(buf + o, "...", 3); o += 3; }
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
            case VAL_BYTES: snprintf(buf, nbuf, "<byte_buffer:%d>", v->data.bytes.count); break;
            case VAL_BUFFER: snprintf(buf, nbuf, "<buffer:%d>", v->data.buffer.count); break;
            case VAL_WEAK: snprintf(buf, nbuf, "<weak>"); break;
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
 * walk (a no-op single-threaded): shared scopes can grow while workers
 * run. Frame and loop envs are thread-local. Skip runtime-internal `__*`
 * bindings and builtins, including those reached through the shared table.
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
            /* A diagnostic dump must not traverse another worker's storage. */
            if (v && (v->type == VAL_BUILTIN || value_foreign(v))) continue;
        }
        obs_dump_value(s, vbuf, sizeof(vbuf));
        /* `when` merges the two assignment counters, because neither alone
         * is complete. env->assign_counts is bumped only by the env write
         * paths (env_set*, param binding) — the compiler keeps it consistent
         * for `when is x` by forcing interrogated names onto those paths
         * (compiler.c "interrogated"), but a plain fn-local's SET_LOCAL fast
         * path never touches it (reads 0 after thousands of assignments).
         * obs_age counts sampled assignments, including those captured
         * after a live dump armed the store hooks. Recycled call envs reset
         * both counters. For late arming the larger count is a lower bound. */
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
 * Stop a host chain at the program globals before the shared table.
 * For other chains keep the root. The live frame is the dumping thread's
 * innermost VM frame (fn_env), plus its current loop-child env when that
 * differs. Under MT the module walk holds the existing #607 lock — no new
 * locking scheme; frame/loop envs are this thread's own. */
void eigs_observer_dump(Env *leaf, const CallFrame *frame) {
    if (!leaf) return;
    Env *root = leaf;
    while (root != g_global_env && root->parent) root = root->parent;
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
        eigs_obs_enable_runtime("live observer dump", NULL, 0, NULL);
        /* The compiler may have omitted every sampling instruction.
         * Reuse the assignment slow path in both tiers from this point. */
        obs_flag_store(obs_dump_armed, 1);
        trace_arm_assignment_hooks();
    }
    obs_dump_scope("module", root, 1, NULL);
    Env *fn_env = frame ? frame->fn_env : NULL;
    if (fn_env && fn_env != root)
        obs_dump_scope("frame", fn_env, 0, frame->chunk);
    /* The leaf differs from fn_env when the safepoint caught a loop-child
     * env (LOOP_ENV_FRESH); its bindings are hash-named, no chunk needed. */
    if (leaf != root && leaf != fn_env)
        obs_dump_scope("loop", leaf, 0, NULL);
    fprintf(stderr, "# end dump\n");
    fflush(stderr);
}
