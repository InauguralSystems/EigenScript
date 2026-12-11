/* Runtime entry points called by native thunks. The emitter-visible ABI is
 * declared in jit.h. Stack operations here use the attached thread's VM. */
#include "vm_internal.h"
#include "builtins_internal.h"
#include "jit.h"
#include "task.h"
#include <stddef.h>

/* JIT Stage 4k: out-of-line helper for OP_GET_NAME.
 *
 * Mirrors CASE(GET_NAME) — IC fast path then chain-walk
 * slow path with IC populate. The JIT emits a 6-instruction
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
    env_set_local_pre_interned_slot(vm_env_binding_home(start), name, chunk->intern_tbl, h, s);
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

void jit_helper_set_fn_name_local(EigsChunk *chunk, int idx) {
    if (__builtin_expect(g_trace_hist, 0)) {
        vm_trace_assign(chunk, chunk->const_interns[idx], g_vm.stack[g_vm.sp - 1]);
    }
    EnvIC *ic = &chunk->env_ic[idx];
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Env *target = vm_fn_name_write_target(chunk, frame, idx);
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
 * Mirrors CASE(LOCAL_IDX_GET) — buffer / list / string indexing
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

int jit_helper_local_dot_get(EigsChunk *chunk, int slot, int name_idx) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    vm_push_slot(vm_local_property_get_owned(frame->fn_env, (uint16_t)slot, chunk,
                                             name_idx, g_vm.current_line));
#ifdef EIGS_IC_HITCOUNT
    EIGS_IC_HIT_IF_LAST(17);
#endif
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

/* The emitter syncs sp before these helpers and reloads after return.
 * DOT_GET replaces one slot, DOT_SET consumes one, LOCAL_DOT_SET keeps sp. */
void jit_helper_dot_set(EigsChunk *chunk, int name_idx) {
    Value *target = vm_peek(1);
    int immediate = vm_property_set(target, chunk, name_idx, g_vm.current_line, 1);
    vm_drop_property_receiver(target);
#ifdef EIGS_IC_HITCOUNT
    if (immediate) EIGS_IC_HIT_IF_LAST(20);
#endif
    (void)immediate;
}

void jit_helper_dot_get(EigsChunk *chunk, int name_idx) {
    Value *target = vm_pop();
    EigsSlot result = vm_property_get_owned(target, chunk, name_idx, g_vm.current_line);
    val_decref(target);
    vm_push_slot(result);
#ifdef EIGS_IC_HITCOUNT
    if (!slot_is_null(result)) EIGS_IC_HIT_IF_LAST(19);
#endif
}

void jit_helper_local_dot_set(EigsChunk *chunk, int slot, int name_idx) {
    CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
    Value *target = vm_local_lift(frame->fn_env, (uint16_t)slot);
    int immediate = vm_property_set(target, chunk, name_idx, g_vm.current_line, 0);
#ifdef EIGS_IC_HITCOUNT
    if (immediate) EIGS_IC_HIT_IF_LAST(21);
#endif
    (void)immediate;
}

/* JIT Stage 4o: out-of-line helpers for OP_OBSERVE_ASSIGN /
 * OP_OBSERVE_ASSIGN_LOCAL. Both mirror their interpreter cases: read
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
    Value *result = vm_slot_report(e, slot);
    if (!result) result = make_str("equilibrium");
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
 */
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

/* Stage 4w out-of-line helpers for OP_LOOP_STALL_CHECK / OP_LOOP_CAP_CHECK:
 * the current frame's env fed to the VM loop operations (the JIT emits a call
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
    eigs_loop_exit_named(f, counter_depth);
}

void jit_helper_index_set(void) {
    vm_index_set(g_vm.current_line);
}

/* Stage 4q-c: out-of-line helper for OP_INDEX_GET.
 *
 * Mirrors CASE(INDEX_GET): pops the index and target slots
 * (both from g_vm.stack[sp-1] / sp-2), decrements g_vm.sp by 2,
 * computes the indexed value, pushes the result (or null on error
 * after calling runtime_error to match the interpreter's behavior).
 *
 * The JIT-emitted call site syncs %ecx → g_vm.sp before the call
 * (helper reads sp), then reloads %ecx ← g_vm.sp after (helper
 * mutates sp net -1). */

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
                if (!_ok) rt_error(EK_VALUE, g_vm.current_line, "index must be an integer, got %g", SLOT_F64_RAW(idx_s));
                else vm_raise_index_range(g_vm.current_line, "index",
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
                if (!_ok) rt_error(EK_VALUE, g_vm.current_line, "index must be an integer, got %g", SLOT_F64_RAW(idx_s));
                else vm_raise_index_range(g_vm.current_line, "buffer index",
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
            rt_error(EK_VALUE, g_vm.current_line, "index must be an integer, got %g", eigs_float_payload(idx, "index"));
        } else if (vm_index_resolve(&i, target->data.list.count)) {
            result = list_get_owned(target, i);
        } else {
            vm_raise_index_range(g_vm.current_line, "index", eigs_number_arg(idx, __func__),
                              "list length", target->data.list.count);
        }
    } else if (target->type == VAL_DICT && idx->type == VAL_STR) {
        EigsSlot v = vm_dict_slot_cached(target, idx->data.str,
                                         env_hash_name(idx->data.str));
        if (!slot_is_null(v)) result = eigs_slot_box(v);
    } else if (target->type == VAL_STR && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            rt_error(EK_VALUE, g_vm.current_line, "index must be an integer, got %g", eigs_float_payload(idx, "index"));
        } else if (vm_index_resolve(&i, (int)val_str_len(target))) {
            char buf[2] = { target->data.str[i], 0 };
            result = make_str_len(buf, 1);
        } else {
            vm_raise_index_range(g_vm.current_line, "string index", eigs_number_arg(idx, __func__),
                              "length", (int)val_str_len(target));
        }
    } else if (target->type == VAL_BUFFER && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i))
            rt_error(EK_VALUE, g_vm.current_line, "index must be an integer, got %g", eigs_float_payload(idx, "index"));
        else if (vm_index_resolve(&i, target->data.buffer.count))
            result = make_float(buffer_read_f64(target, i));
        else
            vm_raise_index_range(g_vm.current_line, "buffer index", eigs_number_arg(idx, __func__),
                              "length", target->data.buffer.count);
    } else {
        rt_error(EK_TYPE, g_vm.current_line,
            "cannot index %s", val_type_name(target->type));
    }
    val_decref(target); val_decref(idx);
    vm_push(result);
    return g_has_error;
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

        int param_count = fn_val->data.fn.param_count;
        /* A rejected call leaves a null result and deep-bails at resume_off
         * so CHECK_ERROR can unwind from the caller. */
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
        Env *call_env = vm_prepare_call_env(fn_val, fn_chunk,
                                            &g_vm.stack[g_vm.sp - argc], argc);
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
        vm_callframe_init(frame, fn_chunk, call_env, fn_val, 1, argc);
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
     * teach the inline probe how to find &vm_dict_cache[0] on Mach-O.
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
        out->g_dict_cache_tpoff = (long)((char *)&vm_dict_cache[0] - (char *)tp);
    }
    out->sizeof_dcache_entry = (int)sizeof(DictCacheEntry);
    out->dcache_ways         = DICT_CACHE_WAYS;
#endif
#else
    (void)out;
#endif
}
