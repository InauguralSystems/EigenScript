/* #1665 follow-up: planted stale reads of the two kept recycling pools.
 *
 *   test_pool_poison num      read a NUM parked on the per-thread freelist
 *   test_pool_poison int      read an INT parked on the per-thread freelist
 *   test_pool_poison env      read values[0] of a call env parked on its chunk
 *   test_pool_poison envfield read a field (count) of that parked Env struct
 *   test_pool_poison leaf     a frameless leaf accessor allocates no call env
 *   test_pool_poison control  the pools' own reuse paths (pop, take, a cycle
 *                             collection over a parked env) -- must stay clean;
 *                             the half of a pool that is compiled out is skipped
 *   test_pool_poison num-reuse release a NUM, make another, read the first
 *   test_pool_poison env-reuse keep a call's env, read it during the next call
 *   test_pool_poison env-unbound take a parked env, bind one of its two
 *                             parameters, read the other by name (#2754)
 *   test_pool_poison frame-unbound a sixth call entry: a fresh env with one
 *                             of two parameters bound, run through vm_execute (#1666)
 *
 * A fault mode prints "ARMED <mode>: ... reading <address>" just before its
 * stale read and "UNDETECTED <mode>" after it. On an ASan build with pool poisoning the read
 * is reported as use-after-poison and the process dies between the two lines;
 * on a build without it (release, or an ASan build that predates the
 * poisoning) the read is an ordinary in-bounds load of still-allocated memory
 * and the process prints UNDETECTED and exits 0. Exit 3 = the plant could not
 * be armed (no parked object to read), never a verdict.
 *
 * The two -reuse modes read AFTER the pool hands the object back out, which
 * park poisoning cannot see: a pooled build gives the same object to the next
 * allocation, unpoisoned and live, so the read is silent. With that pool
 * compiled out (EIGS_POOL_OFF_NUM / EIGS_POOL_OFF_CALLENV) the object was
 * really freed and ASan reports a heap-use-after-free. Their ARMED line says
 * whether the object was reused; suite section [0fgb] holds which build must
 * report which read.
 *
 * env-unbound plants a call entry that forgets a parameter bind. Under
 * EIGS_SLOT_CHECKS (every ASan build) a parked env's parameter slots hold the
 * parked tag, so the read refuses with "EigenScript FATAL: <read site>" and
 * aborts. Without the tag the slot holds a live null: the mode prints
 * UNDETECTED and exits 0. Suite section [0fgc] requires the refusal.
 *
 * frame-unbound plants a NEW call entry that forgets a bind on a fresh env,
 * which holds no parked tag. Under EIGS_SLOT_CHECKS vm_callframe_init checks
 * every parameter slot at the push and aborts with "EigenScript FATAL: frame
 * push: ...". Without that check the body runs with the parameter missing: the
 * mode prints UNDETECTED and exits 0. Section [0fgc] requires the abort. */
#include <stdio.h>
#include <string.h>

#include "eigs_embed.h"
#include "eigenscript.h"
#include "vm.h"
#include "vm_internal.h"

static const char *PROGRAM =
    "define pool_poison_fn(a) as:\n"
    "    b is a + 1\n"
    "    return b\n"
    "pool_poison_r is pool_poison_fn of [41]\n";

static const char *LEAF_PROGRAM =
    "define pool_poison_leaf(a) as:\n"
    "    return a\n"
    "pool_poison_leaf_r is pool_poison_leaf of [41]\n";

/* The function's chunk, whose env_cache holds the env parked on return. */
static EigsChunk *fn_chunk(void) {
    Value *fn = eigs_get_global("pool_poison_fn");
    if (!fn || fn->type != VAL_FN || fn->data.fn.body_count != -1) {
        if (fn) eigs_value_release(fn);
        return NULL;
    }
    EigsChunk *c = (EigsChunk *)fn->data.fn.body;
    eigs_value_release(fn);   /* the global binding keeps it alive */
    return c;
}

static int run_program(void) {
    Value *r = eigs_eval_string(PROGRAM);
    if (!r) {
        fprintf(stderr, "SETUP FAIL: eval: %s\n",
                eigs_last_error_message() ? eigs_last_error_message() : "?");
        return 0;
    }
    eigs_value_release(r);
    return 1;
}

static int plant_num(void) {
    Value *v = make_float(42.5);
    val_decref(v);                       /* refcount 0 -> parked on the freelist */
    if (g_num_freelist != v) { puts("NOT-ARMED num: value not parked"); return 3; }
    printf("ARMED num: parked NUM %p, reading %p\n", (void *)v,
           (void *)&VAL_F64_RAW(v));
    fflush(stdout);
    volatile double stale = VAL_F64_RAW(v);   /* the planted stale read */
    printf("UNDETECTED num: read %g from a parked NUM\n", stale);
    return 0;
}

static int plant_int(void) {
    Value *v = make_int(INT64_C(1) << 60);
    val_decref(v);
    if (g_int_freelist != v) { puts("NOT-ARMED int: value not parked"); return 3; }
    printf("ARMED int: parked INT %p, reading %p\n", (void *)v,
           (void *)&VAL_I64_RAW(v));
    fflush(stdout);
    volatile int64_t stale = VAL_I64_RAW(v);
    printf("UNDETECTED int: read %lld from a parked INT\n", (long long)stale);
    return 0;
}

static int int_reuse_is_fresh(void) {
    Value *a = make_int((INT64_C(1) << 60) + 1);
    Value *b = make_int((INT64_C(1) << 60) + 2);
    memset(&a->data, 0x5a, sizeof(a->data));
    VAL_I64_RAW(a) = (INT64_C(1) << 60) + 1;
    memset(&b->data, 0x5a, sizeof(b->data));
    VAL_I64_RAW(b) = (INT64_C(1) << 60) + 2;
    val_decref(a);
    val_decref(b);
    if (g_int_freelist_count < 2) { puts("FAIL: fresh comparison parked fewer than two integer boxes"); return 1; }
    Value *reused = make_int(INT64_C(1) << 60);
    eigs_thread_drain_caches(eigs_current);
    Value *fresh = make_int(INT64_C(1) << 60);
    int same = memcmp(reused, fresh, sizeof(Value)) == 0;
    val_decref(reused);
    val_decref(fresh);
    if (!same) { puts("FAIL: reused integer box differs byte-for-byte from fresh box"); return 1; }
    puts("PASS: reused integer box equals fresh box byte-for-byte");
    return 0;
}

static int fill_int_pool(size_t n) {
    Value **held = calloc(n, sizeof(*held));
    if (!held) return 0;
    for (size_t i = 0; i < n; i++) held[i] = make_int(INT64_C(1) << 60);
    for (size_t i = 0; i < n; i++) val_decref(held[i]);
    free(held);
    return 1;
}

#ifndef EIGS_POOL_OFF_NUM
static int int_pool_types_are_int(void) {
#if defined(EIGS_ASAN_POOL_POISON)
    return 1; /* Parked type words are deliberately poisoned in this build. */
#else
    int seen = 0;
    for (Value *v = g_int_freelist; v; ) {
        Value *next;
        if (v->type != VAL_INT) return 0;
        memcpy(&next, EIGS_NUM_LINK(v), sizeof(next));
        v = next;
        seen++;
    }
    return seen == g_int_freelist_count;
#endif
}

static int float_pool_types_are_float(void) {
#if defined(EIGS_ASAN_POOL_POISON)
    return 1;
#else
    int seen = 0;
    for (Value *v = g_num_freelist; v; ) {
        Value *next;
        if (v->type != VAL_FLOAT) return 0;
        memcpy(&next, EIGS_NUM_LINK(v), sizeof(next));
        v = next;
        seen++;
    }
    return seen == g_num_freelist_count;
#endif
}
#endif

static int number_pools_compiled_state(void) {
#ifdef EIGS_POOL_OFF_NUM
    puts("POOLS: num=off");
#else
    puts("POOLS: num=on");
#endif
#ifdef EIGS_POOL_OFF_CALLENV
    puts("POOLS: callenv=off");
#else
    puts("POOLS: callenv=on");
#endif
    return 0;
}

static int bounded_int_pool(void) {
#ifdef EIGS_POOL_OFF_NUM
    if (!fill_int_pool(3 * INT_FREELIST_CAP) || g_int_freelist_count != 0) {
        puts("FAIL: pool-off-num integer count changed"); return 1;
    }
    puts("PASS: pool-off-num integer count stays 0 through burst");
    return 0;
#else
    const int takes[] = {1, 100, INT_FREELIST_CAP};
    if (INT_FREELIST_CAP != NUM_FREELIST_CAP) { puts("FAIL: pool caps differ"); return 1; }
    for (size_t t = 0; t < sizeof(takes) / sizeof(takes[0]); t++) {
        if (!fill_int_pool(3 * INT_FREELIST_CAP) ||
            g_int_freelist_count != INT_FREELIST_CAP) {
            printf("FAIL: int burst count=%d cap=%d\n", g_int_freelist_count, INT_FREELIST_CAP); return 1;
        }
        Value **held = calloc((size_t)takes[t] + 1, sizeof(*held));
        if (!held) return 2;
        for (int i = 0; i < takes[t]; i++) held[i] = make_int(INT64_C(1) << 60);
        if (g_int_freelist_count != INT_FREELIST_CAP - takes[t]) {
            printf("FAIL: after K=%d count=%d expected=%d\n", takes[t], g_int_freelist_count, INT_FREELIST_CAP - takes[t]); free(held); return 1;
        }
        held[takes[t]] = make_int(INT64_C(1) << 60);
        if (takes[t] == INT_FREELIST_CAP && g_int_freelist_count != 0) {
            puts("FAIL: allocation after empty pool changed count"); free(held); return 1;
        }
        printf("PASS: integer pool burst=%d K=%d count=%d\n", 3 * INT_FREELIST_CAP, takes[t], INT_FREELIST_CAP - takes[t]);
        for (int i = 0; i <= takes[t]; i++) val_decref(held[i]);
        free(held);
        eigs_thread_drain_caches(eigs_current);
    }
    return 0;
#endif
}

static int disjoint_number_pools(void) {
#ifdef EIGS_POOL_OFF_NUM
    puts("SKIP: number pools disabled"); return 0;
#else
    Value *seed_float = make_float(.5);
    val_decref(seed_float);
    Value *float_head = g_num_freelist;
    int float_count = g_num_freelist_count;
    Value *int_head = g_int_freelist;
    int int_count = g_int_freelist_count;
    Value *i = make_int(INT64_C(1) << 60);
    val_decref(i);
    if (g_num_freelist != float_head || g_num_freelist_count != float_count) {
        puts("FAIL: releasing integer box changed float list"); return 1;
    }
    if (g_int_freelist_count != int_count + 1) {
        puts("FAIL: releasing integer box did not grow integer list"); return 1;
    }
    Value *next;
    memcpy(&next, EIGS_NUM_LINK(g_int_freelist), sizeof(next));
    if (next != int_head) {
        memcpy(EIGS_NUM_LINK(g_int_freelist), &int_head, sizeof(int_head));
        puts("FAIL: releasing integer box linked it to wrong list"); return 1;
    }
    eigs_thread_drain_caches(eigs_current);

    Value *seed_int = make_int((INT64_C(1) << 60) + 1);
    val_decref(seed_int);
    int_head = g_int_freelist;
    int_count = g_int_freelist_count;
    float_head = g_num_freelist;
    float_count = g_num_freelist_count;
    Value *f = make_float(1.5);
    val_decref(f);
    if (g_int_freelist != int_head || g_int_freelist_count != int_count) {
        puts("FAIL: releasing float box changed integer list"); return 1;
    }
    if (g_num_freelist_count != float_count + 1) {
        puts("FAIL: releasing float box did not grow float list"); return 1;
    }
    memcpy(&next, EIGS_NUM_LINK(g_num_freelist), sizeof(next));
    if (next != float_head) {
        memcpy(EIGS_NUM_LINK(g_num_freelist), &float_head, sizeof(float_head));
        puts("FAIL: releasing float box linked it to wrong list"); return 1;
    }
    eigs_thread_drain_caches(eigs_current);
    Value **held = calloc(NUM_FREELIST_CAP + 1, sizeof(*held));
    if (!held) return 2;
    for (int n = 0; n <= NUM_FREELIST_CAP; n++) held[n] = make_float(n + .5);
    for (int n = 0; n <= NUM_FREELIST_CAP; n++) val_decref(held[n]);
    if (g_num_freelist_count != NUM_FREELIST_CAP || g_int_freelist_count != 0 ||
        !float_pool_types_are_float() || !int_pool_types_are_int()) { puts("FAIL: full float pool changed integer pool"); free(held); return 1; }
    eigs_thread_drain_caches(eigs_current);
    for (int n = 0; n <= INT_FREELIST_CAP; n++) held[n] = make_int((INT64_C(1) << 60) + n);
    for (int n = 0; n <= INT_FREELIST_CAP; n++) val_decref(held[n]);
    free(held);
    if (g_int_freelist_count != INT_FREELIST_CAP || g_num_freelist_count != 0 ||
        !int_pool_types_are_int() || !float_pool_types_are_float()) { puts("FAIL: full integer pool changed float pool"); return 1; }
    puts("PASS: integer and float pools remain disjoint in both directions and at both caps");
    return 0;
#endif
}

static int drain_int_pool(void) {
    if (!fill_int_pool(8) || g_int_freelist_count == 0) { puts("FAIL: integer pool did not fill before drain"); return 1; }
    eigs_thread_drain_caches(eigs_current);
    if (g_int_freelist || g_int_freelist_count) {
        puts("FAIL: drain left integer boxes parked");
        fflush(stdout);
        Value *v = g_int_freelist;
        g_int_freelist = NULL;
        g_int_freelist_count = 0;
        while (v) {
            Value *next;
#ifdef EIGS_ASAN_POOL_POISON
            eigs_num_park_unpoison(v);
#endif
            memcpy(&next, EIGS_NUM_LINK(v), sizeof(next));
            free(v);
            v = next;
        }
        return 1;
    }
    puts("PASS: drain empties integer pool and resets its count");
    return 0;
}

/* The values[] base of a parked env, read WITHOUT instrumentation: the Env
 * struct is poisoned too, so an instrumented `parked->values` would report at
 * the struct field before the planted array read could run. */
#if defined(__SANITIZE_ADDRESS__) || defined(__clang__)
__attribute__((no_sanitize_address))
#endif
static EigsSlot *values_base_unchecked(Env *e) {
    return *(EigsSlot *volatile *)&e->values;
}

static Env *parked_env(const char *mode) {
    if (!run_program()) return NULL;
    EigsChunk *c = fn_chunk();
    Env *parked = c ? c->env_cache : NULL;
    if (!parked) printf("NOT-ARMED %s: no parked call env\n", mode);
    return parked;
}

/* env: the parked env's values[0] (its slot array). */
static int plant_env(void) {
    Env *parked = parked_env("env");
    if (!parked) return 3;
    EigsSlot *vals = values_base_unchecked(parked);
    printf("ARMED env: parked call env %p, reading %p\n", (void *)parked,
           (void *)&vals[0]);
    fflush(stdout);
    volatile uint64_t stale = vals[0].u;             /* the planted stale read */
    printf("UNDETECTED env: read %#llx from a parked env's values[0]\n",
           (unsigned long long)stale);
    return 0;
}

/* envfield: a field of the parked Env struct itself (count). */
static int plant_envfield(void) {
    Env *parked = parked_env("envfield");
    if (!parked) return 3;
    printf("ARMED envfield: parked call env %p, reading %p\n", (void *)parked,
           (void *)&parked->count);
    fflush(stdout);
    volatile int stale = parked->count;              /* the planted stale read */
    printf("UNDETECTED envfield: read count %d from a parked env\n", stale);
    return 0;
}

/* num-reuse: the NUM read through a pointer kept past its last release, after
 * the next make_float. The pooled freelist hands the same Value back. */
static int plant_num_reuse(void) {
    Value *v = make_float(42.5);
    val_decref(v);                       /* refcount 0: parked, or freed */
    Value *next = make_float(7.5);
    printf("ARMED num-reuse: released NUM %p, next NUM %p (reused=%s), reading %p\n",
           (void *)v, (void *)next, next == v ? "yes" : "no",
           (void *)&VAL_F64_RAW(v));
    fflush(stdout);
    volatile double stale = VAL_F64_RAW(v);   /* the planted stale read */
    printf("UNDETECTED num-reuse: read %g through a released NUM\n", stale);
    val_decref(next);
    return 0;
}

/* env-reuse: a host function called from inside pool_reuse_fn keeps the
 * call's env on the first call and reads through it on the second call. The
 * pooled build parks the first env on return and the second call takes it. */
static Env *g_reuse_first_env;
static int g_reuse_calls;
static int g_reuse_armed;

static EigsValue *pool_reuse_probe(EigsValue *arg) {
    (void)arg;
    Env *cur = g_vm.frame_count > 0 ? g_vm.frames[g_vm.frame_count - 1].fn_env : NULL;
    if (g_reuse_calls++ == 0) {
        g_reuse_first_env = cur;
        return make_null();
    }
    if (!g_reuse_first_env || !cur) return make_null();
    g_reuse_armed = 1;
    printf("ARMED env-reuse: first call env %p, this call env %p (reused=%s), reading %p\n",
           (void *)g_reuse_first_env, (void *)cur,
           cur == g_reuse_first_env ? "yes" : "no",
           (void *)&g_reuse_first_env->count);
    fflush(stdout);
    volatile int stale = g_reuse_first_env->count;   /* the planted stale read */
    printf("UNDETECTED env-reuse: read count %d through the first call's env\n", stale);
    return make_null();
}

static int plant_env_reuse(void) {
    if (eigs_register_function("pool_reuse_probe", pool_reuse_probe) != 0) {
        puts("NOT-ARMED env-reuse: could not register the probe");
        return 3;
    }
    Value *r = eigs_eval_string(
        "define pool_reuse_fn(a) as:\n"
        "    b is a + 1\n"
        "    pool_reuse_probe of b\n"
        "    return b\n"
        "pool_reuse_x is pool_reuse_fn of [1]\n"
        "pool_reuse_y is pool_reuse_fn of [2]\n");
    if (r) eigs_value_release(r);
    if (!g_reuse_armed) {
        printf("NOT-ARMED env-reuse: probe ran %d time(s) without a frame env\n", g_reuse_calls);
        return 3;
    }
    return 0;
}

/* env-unbound: park the env of a two-parameter function, take it back as a
 * call entry does, bind only `a`, then read `b` through the read GET_NAME and
 * closures use (env_resolve_chain_ref). */
static int plant_env_unbound(void) {
    Value *r = eigs_eval_string(
        "define pool_unbound_fn(a, b) as:\n"
        "    c is a + b\n"
        "    return c\n"
        "pool_unbound_r is pool_unbound_fn of [1, 2]\n");
    if (!r) { puts("NOT-ARMED env-unbound: eval failed"); return 3; }
    eigs_value_release(r);
    Value *fn = eigs_get_global("pool_unbound_fn");
    if (!fn || fn->type != VAL_FN || fn->data.fn.body_count != -1) {
        if (fn) eigs_value_release(fn);
        puts("NOT-ARMED env-unbound: no bytecode function");
        return 3;
    }
    EigsChunk *c = (EigsChunk *)fn->data.fn.body;
    Env *closure = fn->data.fn.closure;
    eigs_value_release(fn);   /* the global binding keeps it alive */
    Env *e = vm_take_call_env(c, closure, 2, 2);
    if (!e) { puts("NOT-ARMED env-unbound: no parked call env to take"); return 3; }
    env_rebind_param_slot(e, 0, slot_from_int(1));   /* `b` is never bound */
    printf("ARMED env-unbound: took parked env %p, bound a, reading b (slot 1 bits %#llx)\n",
           (void *)e, (unsigned long long)e->values[1].u);
    EigsSlot got = slot_null();
    int slot = -1;
    Env *owner = env_resolve_chain_ref(e, "b", 0, &slot, NULL, &got);
    printf("UNDETECTED env-unbound: b resolved in %s at slot %d to bits %#llx\n",
           owner == e ? "the taken env" : "another env", slot,
           (unsigned long long)got.u);
    slot_decref(got);
    env_rebind_param_slot(e, 1, slot_null());
    env_decref(e);
    return 0;
}

/* frame-unbound: a call entry written without the #1661 bind. It makes a
 * fresh env for a two-parameter function, binds only `a` (by name, as every
 * entry must), and enters the body the way call_eigs_fn and the task and
 * thread entries do, through vm_execute. */
static int plant_frame_unbound(void) {
    Value *r = eigs_eval_string(
        "define frame_unbound_fn(a, b) as:\n"
        "    return [a, b]\n");
    if (!r) { puts("NOT-ARMED frame-unbound: eval failed"); return 3; }
    eigs_value_release(r);
    Value *fn = eigs_get_global("frame_unbound_fn");
    if (!fn || fn->type != VAL_FN || fn->data.fn.body_count != -1 ||
        fn->data.fn.param_count != 2) {
        if (fn) eigs_value_release(fn);
        puts("NOT-ARMED frame-unbound: no two-parameter bytecode function");
        return 3;
    }
    EigsChunk *c = (EigsChunk *)fn->data.fn.body;
    Env *e = env_new(fn->data.fn.closure);
    const char *name = fn->data.fn.params[0];
    uint32_t hash = fn->data.fn.param_hashes ? fn->data.fn.param_hashes[0]
                                             : env_hash_name(name);
    env_bind_fresh_param_slot(e, name, fn->data.fn.param_intern_tbl, hash,
                              slot_from_int(1));   /* `b` is never bound */
    printf("ARMED frame-unbound: fresh env %p binds 1 of %d parameters, entering the body\n",
           (void *)e, c->param_count);
    Value *got = vm_execute(c, e);
    char *text = got ? value_to_string(got) : NULL;
    printf("UNDETECTED frame-unbound: the body ran and returned %s\n", text ? text : "(no value)");
    free(text);
    if (got) val_decref(got);
    env_decref(e);
    eigs_value_release(fn);
    return 0;
}

/* #1703: an exactly-fed one-expression accessor takes the frameless CALL
 * path. Pin both halves of that mechanism: the compiler classified the chunk
 * as a leaf accessor, and repeated successful calls left no call env to park. */
static int leaf_control(void) {
    Value *r = eigs_eval_string(LEAF_PROGRAM);
    if (!r) { puts("FAIL leaf: initial eval failed"); return 1; }
    eigs_value_release(r);
    Value *fn = eigs_get_global("pool_poison_leaf");
    EigsChunk *c = (fn && fn->type == VAL_FN && fn->data.fn.body_count == -1)
                 ? (EigsChunk *)fn->data.fn.body : NULL;
    int classified = c && c->leaf_accessor;
    int no_env = c && !c->env_cache;
    if (fn) eigs_value_release(fn);
    r = eigs_eval_string("pool_poison_leaf_r is pool_poison_leaf of [7]\n");
    if (r) eigs_value_release(r);
    Value *res = eigs_get_global("pool_poison_leaf_r");
    int result_ok = res && res->type == VAL_INT && VAL_I64_RAW(res) == 7;
    if (res) eigs_value_release(res);
    no_env = no_env && c && !c->env_cache;
    if (classified && no_env && result_ok) {
        puts("PASS: leaf accessor is frameless and has no call env to park");
        return 0;
    }
    printf("FAIL leaf: classified=%d no_call_env=%d result_ok=%d\n",
           classified, no_env, result_ok);
    return 1;
}

static int control(void) {
    int bad = 0;
#ifdef EIGS_POOL_OFF_NUM
    puts("control num/int reuse: skipped, the number pools are compiled out");
#else
    /* NUM pop: make_float hands the parked Value back, readable again. */
    Value *v = make_float(1.5);
    val_decref(v);
    Value *again = make_float(2.5);
    if (again != v) { puts("NOT-ARMED control: freelist did not reuse"); return 3; }
    if (VAL_F64_RAW(again) != 2.5 || again->refcount != 1) bad = 1;
    printf("control num reuse: %s\n", bad ? "WRONG" : "ok");
    val_decref(again);

    /* INT pop: make_int hands its own parked Value back, readable again. */
    v = make_int(INT64_C(1) << 60);
    val_decref(v);
    again = make_int((INT64_C(1) << 60) + 1);
    if (again != v) { puts("NOT-ARMED control: integer freelist did not reuse"); return 3; }
    if (VAL_I64_RAW(again) != (INT64_C(1) << 60) + 1 || again->refcount != 1) bad = 1;
    printf("control int reuse: %s\n", bad ? "WRONG" : "ok");
    val_decref(again);
#endif

#ifdef EIGS_POOL_OFF_CALLENV
    puts("control env take and chunk_free: skipped, call-env recycling is compiled out");
#else
    /* Env take: the second call takes the parked env (same struct). */
    if (!run_program()) return 3;
    EigsChunk *c = fn_chunk();
    Env *first = c ? c->env_cache : NULL;
    if (!first) { puts("NOT-ARMED control: no parked call env"); return 3; }
    /* A cycle collection walks chunk -> env_cache; it must lift and then
     * restore the poison without reporting. A captured env binding the
     * function puts fn -> chunk -> parked env in the collector's universe. */
    Value *r = eigs_eval_string(
        "define pool_poison_mk() as:\n"
        "    f is pool_poison_fn\n"
        "    return () => f\n"
        "pool_poison_c is pool_poison_mk of []\n");
    if (r) eigs_value_release(r);
    gc_collect_cycles();
#if defined(EIGS_ASAN_POOL_POISON)
    /* The collector lifts the park poison to walk the env; it must restore
     * it for a chunk that survives. */
    if (!__asan_address_is_poisoned(&first->count)) {
        puts("control gc: parked env left UNPOISONED after a collection");
        bad = 1;
    }
#endif
    r = eigs_eval_string("pool_poison_r is pool_poison_fn of [7]\n");
    if (!r) { puts("control take: eval failed"); return 1; }
    eigs_value_release(r);
    Value *res = eigs_get_global("pool_poison_r");
    /* #1758 N1/N3: this natural integer program returns the exact int 8. */
    int ok = res && res->type == VAL_INT && VAL_I64_RAW(res) == 8;
    if (res) eigs_value_release(res);
    int same = c->env_cache == first;
    printf("control env take: %s (re-parked same env: %s)\n",
           ok ? "ok" : "WRONG", same ? "yes" : "no");
    if (!ok || !same) bad = 1;
    /* A taken branch adds a name. A skipped branch must see the
     * outer binding through the same read site on the recycled env. */
    r = eigs_eval_string(
        "pool_outer is 9\n"
        "define pool_branch(a) as:\n"
        "    if a > 0:\n"
        "        local pool_outer is a\n"
        "    return pool_outer\n"
        "pool_one is pool_branch of 5\n");
    if (!r) return 1;
    eigs_value_release(r);
    Value *branch = eigs_get_global("pool_branch");
    if (!branch || branch->type != VAL_FN || branch->data.fn.body_count != -1) return 1;
    EigsChunk *bc = (EigsChunk *)branch->data.fn.body;
    Env *parked = bc->env_cache;
    r = eigs_eval_string("pool_two is pool_branch of 0\n");
    if (!r) return 1;
    eigs_value_release(r);
    Value *one = eigs_get_global("pool_one"), *two = eigs_get_global("pool_two");
    if (!parked || bc->env_cache != parked || !one || !two ||
        one->type != VAL_INT || two->type != VAL_INT ||
        VAL_I64_RAW(one) != 5 || VAL_I64_RAW(two) != 9) {
        puts("control branch: expected recycled env and fresh name lookup");
        bad = 1;
    }
    if (one) eigs_value_release(one);
    if (two) eigs_value_release(two);
    eigs_value_release(branch);
    /* chunk_free drops a parked env: rebinding the only owner of a function
     * frees its chunk (the defining eval's module chunk is already gone)
     * while its call env is parked. */
    r = eigs_eval_string("define pool_poison_drop(a) as:\n"
                         "    b is a + 1\n"
                         "    return b\n"
                         "pool_poison_d is pool_poison_drop of [3]\n");
    if (r) eigs_value_release(r);
    Value *dfn = eigs_get_global("pool_poison_drop");
    EigsChunk *dc = (dfn && dfn->type == VAL_FN && dfn->data.fn.body_count == -1)
                  ? (EigsChunk *)dfn->data.fn.body : NULL;
    int drop_armed = dc && dc->env_cache && dc->refcount == 1;
    if (dfn) eigs_value_release(dfn);
    if (!drop_armed) { printf("NOT-ARMED control: drop chunk %p env_cache %p refcount %d\n", (void *)dc, dc ? (void *)dc->env_cache : NULL, dc ? dc->refcount : -1); return 3; }
    r = eigs_eval_string("pool_poison_drop is null\n");
    if (r) eigs_value_release(r);
    puts("control chunk_free of a parked env: ok");
#endif
    printf("control: %s\n", bad ? "FAIL" : "all clean");
    return bad;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    /* A verdict must reach the output before a sanitizer can end the process:
     * unbuffered, so no mode's own FAIL line is lost behind a leak report. */
    setvbuf(stdout, NULL, _IONBF, 0);
    EigsState *st = eigs_open();
    if (!st) { fputs("SETUP FAIL: eigs_open\n", stderr); return 2; }
    int rc;
    if (!strcmp(mode, "num")) rc = plant_num();
    else if (!strcmp(mode, "int")) rc = plant_int();
    else if (!strcmp(mode, "pool-state")) rc = number_pools_compiled_state();
    else if (!strcmp(mode, "int-fresh")) rc = int_reuse_is_fresh();
    else if (!strcmp(mode, "int-bounds")) rc = bounded_int_pool();
    else if (!strcmp(mode, "number-kinds")) rc = disjoint_number_pools();
    else if (!strcmp(mode, "int-drain")) rc = drain_int_pool();
    else if (!strcmp(mode, "env")) rc = plant_env();
    else if (!strcmp(mode, "envfield")) rc = plant_envfield();
    else if (!strcmp(mode, "leaf")) rc = leaf_control();
    else if (!strcmp(mode, "control")) rc = control();
    else if (!strcmp(mode, "num-reuse")) rc = plant_num_reuse();
    else if (!strcmp(mode, "env-reuse")) rc = plant_env_reuse();
    else if (!strcmp(mode, "env-unbound")) rc = plant_env_unbound();
    else if (!strcmp(mode, "frame-unbound")) rc = plant_frame_unbound();
    else { fprintf(stderr, "usage: %s num|int|pool-state|int-fresh|int-bounds|number-kinds|int-drain|env|envfield|leaf|control|num-reuse|env-reuse|env-unbound|frame-unbound\n", argv[0]); rc = 2; }
    eigs_close(st);
    return rc;
}
