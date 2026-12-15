/* Private to the interpreter and its native runtime helpers. Both tiers
 * access the attached thread through eigs_current. Push adopts a value or
 * slot, pop transfers it, and a lifted stack or local value stays borrowed.
 * The emitter ABI and the public embedding interface live separately. */
#ifndef EIGENSCRIPT_VM_INTERNAL_H
#define EIGENSCRIPT_VM_INTERNAL_H

#include "eigenscript.h"
#include "vm.h"
#include "trace.h"
#include <math.h>
#include <string.h>

/* Only discount a promotion consumed straight off the stack. A stored
 * result could replace an external owner with a cycle edge at unchanged
 * refcount. No call, store or branch can intervene in these sequences.
 * A full drain clears any outstanding match, and a clean heap has no
 * buffered targets, so both tiers report the release to the GC hook. */
static inline void vm_weak_temp(Value *arg, Value *result, EigsChunk *chunk,
                                const uint8_t *next) {
    if (arg->type != VAL_WEAK || g_vm_multithreaded || !arg->identity_slot ||
        result->identity_slot != arg->identity_slot || result == arg ||
        !eigs_current->state->weak_gc_clean) return;
    if (result->type != VAL_LIST && result->type != VAL_DICT && result->type != VAL_FN)
        return;
    ptrdiff_t left = chunk->code + chunk->code_len - next;
    /* An operand on the same source line may still have a line stamp. */
    if (left >= 5 && *next == OP_LINE) {
        next += 5;
        left -= 5;
    }
    if (left <= 0) return;
    switch (*next) {
        case OP_POP: case OP_DOT_GET: case OP_NOT:
            break;
        case OP_NULL:
            if (left < 2 || (next[1] != OP_EQ && next[1] != OP_NE)) return;
            break;
        case OP_INT_ZERO: case OP_INT_ONE:
            if (left < 2 || next[1] != OP_INDEX_GET) return;
            break;
        case OP_CONST: case OP_INT_CONST:
            if (left < 4 || next[3] != OP_INDEX_GET) return;
            break;
        default:
            return;
    }
    eigs_current->state->weak_temp_slot = arg->identity_slot;
}

/* Call entry borrows the argument slots and returns an owned environment.
 * An owning frame adopts it and takes a chunk reference. On native return
 * the frame's chunk must survive until the thunk writes its advance. */
Env *vm_prepare_fresh_call_env(const Value *fn, EigsChunk *chunk,
                               const EigsSlot *args, int argc);
Value *vm_collect_call_args(const EigsSlot *args, int argc);
void vm_callframe_init(CallFrame *f, EigsChunk *chunk, Env *env,
                       Value *closure_val, int owns_env, int call_argc);
int vm_park_call_env(EigsChunk *chunk, Env *env);
int vm_leaf_accessor_exec(EigsChunk *c, int argc);

const char *vm_missing_module(Env *env, EigsChunk *chunk);
Env *vm_env_binding_home(Env *start);
Env *vm_fn_name_write_target(EigsChunk *chunk, CallFrame *frame, int idx);
int vm_push_local_report(CallFrame *frame, int slot, int line);

/* Fused constant subscripts and dynamic reads share the type contract. */
static inline void vm_bad_index(int line, ValType receiver, ValType key) {
    if (receiver == VAL_DICT)
        rt_error(EK_TYPE, line, "dict key must be a string, got %s", val_type_name(key));
    else if (receiver == VAL_LIST)
        rt_error(EK_TYPE, line, "list index must be an integer, got %s", val_type_name(key));
    else
        rt_error(EK_TYPE, line, "cannot index %s", val_type_name(receiver));
}

int vm_index_get_slow(EigsSlot tgt_s, EigsSlot idx_s);
void vm_raise_index_range(int line, const char *kind, EigsNum index,
                          const char *length_kind, int length);
void eigs_loop_enter_named(Env *env, CallFrame *frame, uint16_t counter_depth);
void eigs_loop_exit_named(CallFrame *frame, uint16_t counter_depth);
int eigs_loop_stall_step_named(Env *e, CallFrame *frame, uint16_t counter_depth);
int eigs_loop_cap_step_named(Env *e, CallFrame *frame, uint16_t counter_depth);

static inline void env_rebind_param_slot(Env *env, int slot, EigsSlot s) {
    /* A parked parameter slot holds null, or the #2754 parked tag under
     * EIGS_SLOT_CHECKS; neither owns a reference, so no decref of the old
     * value. Same incref contract as env_bind_fresh_param_slot. */
    slot_incref(s);
    env->values[slot] = s;
    if (env->assign_counts) env->assign_counts[slot] = 1;
}

/* Take side, shared by CASE(CALL), jit_helper_call, and CASE(DISPATCH).
 * Returns the recycled env (param slots unbound -- null, or the #2754 parked
 * tag under EIGS_SLOT_CHECKS -- ready for env_rebind_param_slot) or NULL → caller runs the fresh env_new path. */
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

/* Prepare an owned call env from a borrowed callee and argc borrowed slots.
 * CALL, its JIT helper and DISPATCH check arity and handle errors at
 * their own resume points. DISPATCH supplies one argument. Callers consume
 * their stack refs, transfer the env into the frame with the original argc
 * (for OP_DEFAULT_PARAM), and keep the function or table live until the
 * frame owns its chunk. CALL and the JIT reset loop counters; DISPATCH
 * inherits them. */
static inline __attribute__((always_inline))
Env *vm_prepare_call_env(const Value *fn, EigsChunk *chunk,
                         const EigsSlot *args, int argc) {
    int param_count = fn->data.fn.param_count;
    Env *env = vm_take_call_env(chunk, fn->data.fn.closure, param_count, argc);
    if (!env)
        return vm_prepare_fresh_call_env(fn, chunk, args, argc);

    if (param_count == 1) {
        if (argc == 1) {
            env_rebind_param_slot(env, 0, args[0]);
        } else {
            Value *collected = vm_collect_call_args(args, argc);
            env_rebind_param_slot(env, 0, slot_from_heap(collected));
            val_decref(collected);
        }
    } else {
        /* vm_take_call_env admits only fully supplied multi-param calls. */
#ifdef EIGS_TEST_HOOK_UNDERARITY
        if (argc < param_count) eigs_underarity_hook_skip(param_count - argc, 1);
#endif
        for (int i = 0; i < param_count; i++)
            env_rebind_param_slot(env, i, args[i]);
    }
    return env;
}

/* Floor remainder has the divisor's sign. The caller has ruled out
 * zero. Avoid INT64_MIN % -1, which overflows the machine quotient. */
static inline EigsSlot vm_int_mod(int64_t ai, int64_t bi) {
    int64_t ir = bi == -1 ? 0 : ai % bi;
    if (ir != 0 && ((ir < 0) != (bi < 0))) ir += bi;
    return slot_from_int(ir);
}

/* Both iterable types are heap pointers. Read that common case directly
 * on each iteration and retain the normal slot checks for other values. */
static inline Value *vm_iter_source(const Value *state) {
    EigsSlot source = list_slot(state, 0);
    return slot_is_heap(source) ? slot_as_ptr(source) : list_get_ref(state, 0);
}

/* Iterator state is exact int metadata made by make_iter_state (S9-K1).
 * Raw bytecode may supply floats too. Check the C range BEFORE conversion. */
static inline int vm_iter_index(EigsSlot s, int *out) {
    int64_t i;
    if (slot_int_value(s, &i)) {
        if (i < INT_MIN || i > INT_MAX) return 0;
        *out = EIGS_NARROW(int, i);
        return 1;
    }
    double f;
    if (slot_f64_value(s, &f)) {
        if (!(f >= INT_MIN && f <= INT_MAX)) return 0;
        return FLOAT_TO_INT_TRUNC_CHECKED(f, int, out);
    }
    return 0;
}
static inline int vm_iter_limit(EigsSlot s, int len) {
    /* Snapshot lengths are integers. Compare in their original width;
     * only a nonnegative bound below the live C length needs narrowing. */
    int64_t bound;
    if (slot_int_value(s, &bound)) {
        if (bound < 0) return 0;
        return bound < len ? EIGS_NARROW(int, bound) : len;
    }
    int i;
    if (vm_iter_index(s, &i) && i < len) return i < 0 ? 0 : i;
    return len;
}

/* A live dump may opt a read-free unit into sampling after compilation.
 * Only compiler-elided stores need this fallback. Keep diagnostics out of
 * the last-binding alias and the temporal history selection. */
void vm_dump_sample(Env *env, int slot, EigsSlot value);

/* Descriptor stores need unfiltered history when temporal reads are
 * armed. The assignment hook alone may only be feeding the tape. */
static inline void vm_trace_assign(const EigsChunk *chunk, const char *name,
                                   EigsSlot value) {
    /* g_vm.current_line is per-thread. The process-wide trace stamp is not
     * updated while workers are live (#297), so consulting it here filed
     * main-thread stores under the stale pre-spawn line (#1439). */
    trace_assign_vm_at_line(name, value, g_vm.current_line, chunk->compiler_scanned);
}

static inline void vm_trace_name_store(EigsChunk *chunk, int idx, int op) {
    const char *name = chunk->const_interns[idx];
    EigsSlot value = g_vm.stack[g_vm.sp - 1];
    vm_trace_assign(chunk, name, value);
    if (chunk->observer_elided && g_obs_dump_armed) {
        CallFrame *frame = &g_vm.frames[g_vm.frame_count - 1];
        Env *start = op == OP_SET_FN_NAME_LOCAL
            ? vm_fn_name_write_target(chunk, frame, idx) : frame->env;
        /* This hook precedes SET. Only sample an existing target, never
         * an outer namesake that a new local is about to shadow. */
        int slot, depth;
        Env *e = env_resolve_chain(start, name, env_hash_name(name), &slot, &depth);
        if (e && e != g_builtin_env && (op == OP_SET_NAME || depth == 0))
            vm_dump_sample(e, slot, value);
    }
}

/* Local-slot target lift: for LOCAL_DOT and LOCAL_IDX superinstructions
 * whose targets must be heap values (list/dict/etc). If the slot holds
 * an immediate, materialize it into a heap Value and stash it back in
 * the env so the next access sees a stable pointer (and so legacy
 * type-name error reporting works — "cannot index num"). Returns NULL
 * for null / out-of-range, otherwise a Value* the env owns a ref to. */
static inline Value *vm_local_lift(Env *e, uint16_t slot) {
    if (EIGS_NARROW(int, slot) >= e->count) return NULL;
    EigsSlot s = e->values[slot];
    SLOT_REFUSE_IF_PARKED(s, "vm_local_lift: an unbound parameter of a recycled call env");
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
    return EIGS_NARROW(int, slot) < e->count && slot_is_null(e->values[slot]);
}

/* Wrap an owned value in a stack slot. Unwrap transfers ownership to the
 * caller, materializing immediate values as needed. */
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

/* Thunks write slots directly. One instruction consumes at least one byte
 * and can produce at most two slots. Let dispatch grow at the boundary. */
static inline int vm_native_room(const EigsChunk *chunk) {
    return chunk->code_len <= (g_vm.slot_capacity - g_vm.sp) / 2;
}

/* Every VM has the initial slot window. Keep its push check a constant
 * comparison and leave the sandbox accounting to the growth path. */
static __attribute__((noinline, cold)) int vm_reserve_extended_slot(void) {
    if (g_vm.sp < g_vm.slot_capacity) return 1;
    if (g_vm.sp >= VM_STACK_MAX) {
        rt_error(EK_LIMIT, 0, "VM stack overflow");
        return 0;
    }
    int next = g_vm.slot_capacity ? g_vm.slot_capacity : VM_DEFAULT_SLOTS;
    while (next <= g_vm.sp) next *= 2;
    if (!sandbox_charge(EIGS_NARROW(size_t, next - g_vm.slot_capacity) * sizeof(EigsSlot))) return 0;
    g_vm.slot_capacity = next;
    return 1;
}

static inline void vm_push(Value *v) {
    if (g_vm.sp >= VM_DEFAULT_SLOTS && !vm_reserve_extended_slot()) {
        val_decref(v);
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

/* Transfer stack ownership directly into the argument. For a fresh
 * wrapper, classify each slot after normalization (a lifted bool may
 * still be boxed on the stack). Never cache this fact on a mutable list. */
static inline Value *vm_pop_builtin_args(int argc, int *has_bool) {
    if (argc == 1) {
        Value *arg = vm_pop();
        *has_bool = eigs_builtin_has_bool(arg);
        return arg;
    }
    Value *args = make_list_heap(argc);
    int seen = 0;
    g_vm.sp -= argc;
    for (int i = 0; i < argc; i++) {
        EigsSlot stored = list_append_reserved_owned(args, g_vm.stack[g_vm.sp + i]);
        seen |= (i < EIGS_BOOL_GATE_SCAN) & slot_is_bool(stored);
    }
    *has_bool = seen;
    return args;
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
    if (g_vm.sp >= VM_DEFAULT_SLOTS && !vm_reserve_extended_slot()) {
        slot_decref(s);
        return;
    }
    g_vm.stack[g_vm.sp++] = s;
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

extern __thread DictCacheEntry vm_dict_cache[DICT_CACHE_SETS * DICT_CACHE_WAYS];

/* Probe both ways of the set for (dict, hash). Returns the matching
 * entry or NULL. No MRU swapping — see the header comment. */
static inline DictCacheEntry *dict_cache_probe(Value *dict, uint32_t h) {
    int set = EIGS_NARROW(int, (h ^ (uintptr_t)dict) & DICT_CACHE_SET_MASK)
              * DICT_CACHE_WAYS;
    DictCacheEntry *ce = &vm_dict_cache[set];
    if (ce[0].dict == dict && ce[0].hash == h) return &ce[0];
    if (ce[1].dict == dict && ce[1].hash == h) return &ce[1];
    return NULL;
}

static inline void dict_cache_insert(Value *dict, uint32_t h, int idx) {
    int set = EIGS_NARROW(int, (h ^ (uintptr_t)dict) & DICT_CACHE_SET_MASK)
              * DICT_CACHE_WAYS;
    DictCacheEntry *ce = &vm_dict_cache[set];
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
        EigsSlot value = dict_get_hashed_slot(dict, key, h, &found);
        if (!found) eigs_module_member_error(dict, key, g_vm.current_line);
        return value;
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
        EigsSlot old = dict_value_slot(dict, ce->index);
        val_incref(val);
        dict_value_set_owned(dict, ce->index, val);
        slot_decref(old);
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

/* A cached numeric property write can keep the original RHS on the
 * stack. Neither immediate kind owns a reference. Release the previous
 * field, which can be a heap value, only after replacing it. */
static inline __attribute__((always_inline)) int
dict_set_cached_immediate(Value *dict, const char *key, uint32_t h, EigsSlot rhs) {
#ifdef EIGS_IC_HITCOUNT
    eigs_ic_last_dict_hit = 0;
#endif
    if (!slot_is_smi(rhs) && !slot_is_f64(rhs)) return 0;
    if (__builtin_expect(dict->module_ns != 0, 0))
        return 0;                     /* #1057: never in-place on a mirror */
    DictCacheEntry *ce = dict_cache_probe(dict, h);
    if (ce && ce->index < dict->data.dict.used &&
        dict_cached_key_is(dict, ce->index, key)) {
        dict_value_set_slot_owned(dict, ce->index, rhs);
#ifdef EIGS_IC_HITCOUNT
        EIGS_IC_HIT(30);
        EIGS_IC_HIT(16);
        eigs_ic_last_dict_hit = 1;
#endif
        return 1;
    }
    return 0;
}

/* The starting env and its version have already matched. At depth two
 * a newly created shadow in the intervening scope invalidates the hit. */
static inline Env *vm_cached_read_target(Env *start, const EnvIC *ic) {
    if (!ic->walk_depth) return start;
    Env *parent = start->parent;
    if (ic->walk_depth == 1) return parent;
    return parent && parent->binding_version == ic->parent_ver ? parent->parent : NULL;
}

/* Never store through a builtin-table hit. In host code it represents a
 * global binding, even inside a function. In modules it creates a shadow
 * in the writer's own scope, just like a name absent from the chain. */
static inline Env *env_resolve_store(Env *start, const char *name, uint32_t h,
                                     int *slot_idx, int *depth, Env **home) {
    Env *t = env_resolve_chain(start, name, h, slot_idx, depth);
    if (t && t != g_builtin_env) return t;
    if (t) {
        for (Env *e = start; e && e != t; e = e->parent) {
            if (e == g_global_env) {
                *home = e;
                return NULL;
            }
        }
    }
    *home = vm_env_binding_home(start);
    return NULL;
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
    if (!slot_is_heap(tos) && !slot_is_heap(e->values[slot])) {
        e->values[slot] = tos;
        if (count_assignment && e->assign_counts) e->assign_counts[slot]++;
        return;
    }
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

/* A cached name rebind can use the local writer when both values are
 * immediate and the state is single-threaded. Heap values keep the name
 * rebind's reference semantics, and shared values stay under #1171's hold. */
static inline void vm_store_cached_slot(Env *e, int slot, EigsSlot tos) {
    if (!g_vm_multithreaded && !slot_is_heap(tos) && !slot_is_heap(e->values[slot]))
        vm_store_local_slot(e, slot, tos, 1);
    else
        env_store_slot(e, slot, tos);
}

/* A store through a deeper lexical scope can leave the preceding read
 * in the cache. Validate the entire path before observing its slot. */
static inline Env *vm_observe_binding(EigsChunk *chunk, int idx, Env *start, int *slot) {
    EnvIC *ic = &chunk->env_ic[idx];
    /* A shared scope can grow under the environment lock. Leave its
     * binding_version and lookup to the locked chain walk. */
    if (!g_vm_multithreaded && ic->starting_env == start &&
        ic->starting_ver == start->binding_version) {
        Env *target = vm_cached_read_target(start, ic);
        if (target && target->binding_version == ic->target_ver) {
#ifdef EIGS_IC_HITCOUNT
            EIGS_IC_HIT(31);
#endif
            *slot = ic->slot_idx;
            return target;
        }
    }
    const char *name = chunk->const_interns[idx];
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
    if (h == 0) { h = env_hash_name(name); if (chunk->const_hashes) chunk->const_hashes[idx] = h; }
    int depth;
    return env_resolve_chain(start, name, h, slot, &depth);
}

/* #1063: record a slot write on the prev/history tape. The table is keyed by
 * POINTER identity and a query presents chunk->const_interns[idx]; local_names
 * is interned at chunk build (compiler.c) so the two keys coincide -- a
 * strdup'd copy here recorded history no `prev of` could ever present, and an
 * interrogated parameter rebound twice answered null. */
static inline void vm_trace_local_slot(const EigsChunk *chunk, uint16_t slot) {
    if (slot >= chunk->local_count || !chunk->local_names) return;
    if (chunk->observer_elided && g_obs_dump_armed)
        vm_dump_sample(g_vm.frames[g_vm.frame_count - 1].fn_env, slot,
                       g_vm.stack[g_vm.sp - 1]);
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

/* The interpreter and C JIT helpers share dot-property policy. The caller
 * owns the stack or local receiver and supplies its tier's source line. */
static inline uint32_t vm_property_hash(EigsChunk *chunk, int idx, const char *key) {
    uint32_t h = chunk->const_hashes ? chunk->const_hashes[idx] : 0;
    if (!h) {
        h = env_hash_name(key);
        if (chunk->const_hashes) chunk->const_hashes[idx] = h;
    }
    return h;
}

/* Borrow the receiver and return an owned slot, retained before a stack
 * caller releases the receiver (which may be the field's only owner). */
static inline __attribute__((always_inline)) EigsSlot vm_property_get_owned(Value *target, EigsChunk *chunk,
                                            int idx, int line) {
    const char *key = chunk->const_interns[idx];
    if (target && target->type == VAL_DICT) {
        uint32_t h = vm_property_hash(chunk, idx, key);
        return slot_read_owned(vm_dict_slot_cached(target, key, h));
    }
#ifdef EIGS_IC_HITCOUNT
    eigs_ic_last_dict_hit = 0;  /* No lookup for this receiver. */
#endif
    if (target)
        rt_error(EK_TYPE, line, "cannot access field '%s' on %s",
                 key, val_type_name(target->type));
    return slot_null();
}

static inline __attribute__((always_inline)) EigsSlot vm_local_property_get_owned(Env *e, uint16_t slot,
                                                  EigsChunk *chunk, int idx, int line) {
    Value *target = vm_local_lift(e, slot);
    if (!target && vm_local_is_null(e, slot))
        target = make_null();  /* Language null raises; an absent local stays silent. */
    return vm_property_get_owned(target, chunk, idx, line);
}

/* Borrow target and the top stack slot. A cached numeric store can leave an
 * immediate in place; otherwise the stack owns any box the store needs.
 * A null receiver silently skips assignment. Return whether the immediate
 * store fired for the caller's tier-specific cache counter. */
static inline __attribute__((always_inline)) int vm_property_set(Value *target, EigsChunk *chunk, int idx, int line,
                                  int stack_receiver) {
    const char *key = chunk->const_interns[idx];
    if (target && target->type == VAL_DICT) {
        uint32_t h = vm_property_hash(chunk, idx, key);
        EigsSlot rhs = g_vm.stack[g_vm.sp - 1];
        if (dict_set_cached_immediate(target, key, h, rhs))
            return 1;
        dict_set_cached(target, key, h, vm_slot_lift(g_vm.sp - 1));
    } else {
        /* DOT_SET returns a boxed RHS on the fallback, even for a skipped
         * store; LOCAL_DOT_SET leaves its existing RHS untouched here. */
        if (stack_receiver) (void)vm_slot_lift(g_vm.sp - 1);
        if (target && target->type != VAL_NULL)
            rt_error(EK_TYPE, line, "cannot set field '%s' on %s",
                     key, val_type_name(target->type));
    }
    return 0;
}

/* DOT_SET consumes the stack receiver, moving the stack's still-owned RHS
 * into its place. LOCAL_DOT_SET borrows its receiver from the environment
 * and leaves the RHS in place. */
static inline void vm_drop_property_receiver(Value *target) {
    EigsSlot rhs = g_vm.stack[--g_vm.sp];
    g_vm.stack[g_vm.sp - 1] = rhs;
    val_decref(target);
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

/* 0.13.0: resolve negative index against len, then bounds-check.
 * On success, *i is rewritten to the absolute position; on failure
 * *i is left at the original value so error messages report what
 * the user wrote (a[-5] on len 3 says "-5 out of range", not "-2").
 * Negative resolution happens before the bounds check, matching
 * SPEC.md#indexing. */
static inline int vm_index_resolve(int *i, int len) {
    int r = (*i < 0) ? *i + len : *i;
    if (r < 0 || r >= len) return 0;
    *i = r;
    return 1;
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
        else *out = EIGS_NARROW(int, i);
        return 1;
    }
    return vm_index_is_int(VAL_F64_RAW(v), out);
}

static inline void vm_local_byte_get(Value *target, int i, int line) {
    if (i >= 0 && i < target->data.bytes.count) {
        vm_push_slot(slot_from_int(target->data.bytes.data[i]));
    } else {
        rt_error(EK_INDEX, line, "byte_buffer index %d out of range (length %d)",
                 i, target->data.bytes.count);
        vm_push_slot(slot_null());
    }
}

/* Resolve a borrowed subscript without allocating or raising.
 * SMIs fit int64 even after adding a C-sized length. Narrow only after
 * checking the normalized position. The original slot remains intact for
 * the generic path to diagnose a refusal, including large boxed integers. */
static inline int vm_resolve_index_slot(EigsSlot index, int len, int *out) {
    if (slot_is_smi(index)) {
        int64_t pos = slot_smi_val(index);
        if (pos < 0) pos += len;
        if (pos < 0 || pos >= len) return 0;
        *out = EIGS_NARROW(int, pos);
        return 1;
    }
    double d;
    return slot_f64_value(index, &d) && vm_index_is_int(d, out) &&
           vm_index_resolve(out, len);
}

/* Only receivers supported by the allocation-free leaf and write paths. */
static inline int vm_container_index(const Value *target, EigsSlot index, int *out) {
    int len;
    if (target->type == VAL_LIST) len = target->data.list.count;
    else if (target->type == VAL_BYTES) len = target->data.bytes.count;
    else if (target->type == VAL_BUFFER) len = target->data.buffer.count;
    else return 0;
    return vm_resolve_index_slot(index, len, out);
}

/* A leaf borrows list elements while its arguments are live. Ordinary
 * indexing needs an owned result because it consumes the receiver. */
static inline int vm_container_read(Value *target, EigsSlot index, int own, EigsSlot *out) {
    int i;
    if (!vm_container_index(target, index, &i)) return 0;
    if (target->type == VAL_LIST) {
        EigsSlot slot = list_slot(target, i);
        *out = own ? slot_read_owned(slot) : slot_read_value(slot);
    } else if (target->type == VAL_BYTES) {
        *out = slot_from_int(target->data.bytes.data[i]);
    } else if (target->type == VAL_BUFFER) {
        *out = slot_from_f64(buffer_read_f64(target, i));
    } else {
        return 0;
    }
    return 1;
}

/* Interpreter dispatch and native helper both consume the receiver and
 * subscript. Retain a borrowed list element before dropping its container. */
static inline __attribute__((always_inline)) int vm_index_get(void) {
    EigsSlot idx = g_vm.stack[g_vm.sp - 1];
    EigsSlot tgt = g_vm.stack[g_vm.sp - 2];
    g_vm.sp -= 2;
    if (slot_is_ptr(tgt)) {
        Value *target = slot_as_ptr(tgt);
        EigsSlot result;
        if (vm_container_read(target, idx, 1, &result)) {
            slot_decref(tgt);
            slot_decref(idx);
            vm_push_slot(result);
            return g_has_error;
        }
    }
    return vm_index_get_slow(tgt, idx);
}

#ifdef EIGS_TSAN_TEST_SEAM
/* [0] counts arrivals at the paired store, [1] is set once the first store
 * is done. One definition (vm.c), so every translation unit shares them. */
extern unsigned eigs_tsan_buffer_pair[2];
#endif
/* Storage preserves all double values, including non-finite ones. */
static inline void buffer_store_f64(Value *buf, int i, double n) {
#ifdef EIGS_TSAN_TEST_SEAM
    /* #2383: the scope-boundary fixture makes exactly two stores to one
     * buffer, from two workers. Its report needs two things:
     *  - both workers past every VM lock before either stores. Otherwise the
     *    first can store and then release a lock the second acquires on its
     *    way here, which orders the stores (the original miss);
     *  - the stores one after the other, not at the same instant. Two stores
     *    that land together can each miss the other's shadow entry, so TSan
     *    reports nothing (seen in 14 of 300 hosted runs of a seam that only
     *    rendezvoused).
     * So both arrive, the first to arrive stores and raises the flag, and the
     * second stores after it. Relaxed atomics give TSan no happens-before
     * edge, so the two stores stay a race it must report. */
    if (getenv("EIGS_TSAN_BUFFER_PAIR")) {
        unsigned me = __atomic_fetch_add(&eigs_tsan_buffer_pair[0], 1, __ATOMIC_RELAXED);
        while (__atomic_load_n(&eigs_tsan_buffer_pair[0], __ATOMIC_RELAXED) < 2) { }
        if (me == 0) {
            buf->data.buffer.data[i] = n;
            __atomic_store_n(&eigs_tsan_buffer_pair[1], 1, __ATOMIC_RELAXED);
            return;
        }
        while (!__atomic_load_n(&eigs_tsan_buffer_pair[1], __ATOMIC_RELAXED)) { }
    }
#endif
    buf->data.buffer.data[i] = n;
}
static inline void buffer_store_number(Value *buf, int i, const Value *val) {
    if (val->type == VAL_INT) buf->data.buffer.data[i] = (double)VAL_I64_RAW(val);
    else buffer_store_f64(buf, i, VAL_F64_RAW(val));   /* the caller tested val_is_number */
}

/* Consume the owned target, index and value slots, leaving the assigned
 * value on the stack on success or error. The interpreter dispatch and the
 * emitted helper-call fence each handle the error latch on return. Keep
 * this inline: outlining regressed the DMG-shaped workload (#2801). */
static inline __attribute__((always_inline)) void vm_index_set(int line) {
    Value *val, *idx, *target;
    if (__builtin_expect(g_vm.sp >= 3, 1)) {
        EigsSlot val_s = g_vm.stack[g_vm.sp - 1];
        EigsSlot idx_s = g_vm.stack[g_vm.sp - 2];
        EigsSlot tgt_s = g_vm.stack[g_vm.sp - 3];
        if ((slot_is_smi(val_s) || slot_is_f64(val_s)) && slot_is_ptr(tgt_s)) {
            Value *container = slot_as_ptr(tgt_s);
            int i = 0;
            if (vm_container_index(container, idx_s, &i)) {
                if (container->type == VAL_LIST) {
                    /* Both immediate kinds own no reference. */
                    list_set_slot_owned(container, i, val_s);
                } else if (container->type == VAL_BYTES) {
                    uint8_t b = eigs_slot_elem_byte(val_s, "byte_buffer");
                    if (!g_has_error) container->data.bytes.data[i] = b;
                } else {
                    double n = slot_is_smi(val_s) ? (double)slot_smi_val(val_s)
                                                  : SLOT_F64_RAW(val_s);
                    buffer_store_f64(container, i, n);
                }
                g_vm.sp -= 2;
                g_vm.stack[g_vm.sp - 1] = val_s;
                slot_decref(tgt_s);
                slot_decref(idx_s);
                return;
            }
        }
        /* These are the same three owned stack slots read above. Transfer all
         * three before boxing their immediate values. */
        g_vm.sp -= 3;
        val = slot_bridge_unwrap(val_s);
        idx = slot_bridge_unwrap(idx_s);
        target = slot_bridge_unwrap(tgt_s);
    } else {
        /* Raw bytecode may underfill the operand stack. Keep vm_pop's
         * null padding and only consume the slots that actually exist. */
        val = vm_pop();
        idx = vm_pop();
        target = vm_pop();
    }
    if (target->type == VAL_LIST && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            rt_error_got_float(EK_VALUE, line, "index must be an integer", eigs_float_payload(idx, "index"));
        } else if (vm_index_resolve(&i, target->data.list.count)) {
            val_incref(val);
            list_set_slot_owned(target, i, slot_from_heap(val));
        } else {
            vm_raise_index_range(line, "index", eigs_number_arg(idx, __func__),
                              "list length", target->data.list.count);
        }
    } else if (target->type == VAL_BYTES && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            rt_error(EK_VALUE, line, "byte_buffer index must be an integer");
        } else if (!vm_index_resolve(&i, target->data.bytes.count)) {
            vm_raise_index_range(line, "byte_buffer index", eigs_number_arg(idx, __func__),
                                 "length", target->data.bytes.count);
        } else if (!val_is_number(val)) {
            rt_error(EK_TYPE, line, "byte_buffer requires a number");
        } else {
            uint8_t b = eigs_elem_byte(val, "byte_buffer");
            if (!g_has_error) target->data.bytes.data[i] = b;
        }
    } else if (target->type == VAL_BUFFER && val_is_number(idx)) {
        int i;
        if (!vm_subscript_index_is_int(idx, &i)) {
            rt_error_got_float(EK_VALUE, line, "index must be an integer", eigs_float_payload(idx, "index"));
        } else if (!vm_index_resolve(&i, target->data.buffer.count)) {
            vm_raise_index_range(line, "buffer index", eigs_number_arg(idx, __func__),
                              "length", target->data.buffer.count);
        } else if (val_is_number(val)) {
            buffer_store_number(target, i, val);
        } else {
            rt_error(EK_TYPE, line, "cannot store %s in a buffer (buffers hold numbers)",
                     val_type_name(val->type));
        }
    } else if (target->type == VAL_DICT) {
        const char *key = dict_assignment_key(target, idx, line);
        if (key) dict_set(target, key, val);
    } else {
        rt_error(EK_TYPE, line, "cannot index %s for assignment", val_type_name(target->type));
    }
    val_decref(target); val_decref(idx);
    vm_push(val);
}

#endif /* EIGENSCRIPT_VM_INTERNAL_H */
