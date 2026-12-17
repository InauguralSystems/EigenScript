/* Observe each transition in isolation. Returning from a normal call
 * drops several owners together, masking a missing invalidation. */
#include "vm_internal.h"
#include "eigs_embed.h"
#include "jit.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static void expect_clean(void) {
    gc_collect_cycles();
    assert(eigs_current->state->weak_gc_clean);
}

static void expect_dirty(void) {
    assert(!eigs_current->state->weak_gc_clean || eigs_current->state->weak_pending || g_gc_val_count);
}

/* Stop inside the native callee before return drops its env and chunk.
 * A C thunk exercises the real call helper even on interpreter builds. */
static int entered;
static void inspect_entry(void) {
    expect_dirty();
    entered = 1;
    EigsChunk *chunk = g_vm.frames[g_vm.frame_count - 1].chunk;
    jit_helper_return_null();
    chunk->jit_advance = -1;
}

/* Keep the last external owner in C so a root witness cannot hide a
 * stale internal count. A second C reference supplies the drop that
 * primes the cache without changing the graph. */
static Value *weak_call(const char *name, Value *arg) {
    Value *fn = env_get(g_global_env, name);
    assert(fn && fn->type == VAL_BUILTIN);
    Value *result = fn->data.builtin(arg);
    assert(result && !eigs_has_error());
    return result;
}

static void prime_count(Value *v) {
    expect_clean();
    val_incref(v);
    val_decref(v);
    assert(gc_weak_live_baseline());
}

static void expect_dead(const char *site, Value *target, Value *handle) {
    val_decref(target);
    Value *got = weak_call("weak_get", handle);
    if (got->type != VAL_NULL) {
        fprintf(stderr, "%s returned a dead target\n", site);
        abort();
    }
    val_decref(got);
    val_decref(handle);
}

static void check_weak_guards(void) {
    Value *v = make_list(1);
    list_append(v, make_null());
    Value *handle = weak_call("weak_ref", v);
    prime_count(v);
    val_incref(v);
    list_set_owned(v, 0, v); /* The displaced null is immortal. */
    expect_dead("list_set_owned", v, handle);

    v = make_dict(1);
    dict_set_owned(v, "edge", make_null());
    handle = weak_call("weak_ref", v);
    prime_count(v);
    val_incref(v);
    dict_value_set_slot_owned(v, 0, slot_from_heap(v));
    expect_dead("dict_value_set_slot_owned", v, handle);

    v = make_list(1);
    handle = weak_call("weak_ref", v);
    prime_count(v);
    val_incref(v);
    list_append_reserved_owned(v, slot_from_heap(v));
    expect_dead("list_append_reserved_owned", v, handle);

    /* Attaching closes dict -> env -> dict. Account for the dropped
     * environment owner while the dict still has external support, so
     * that pending seed cannot force a traversal on the final read. */
    Env *env = env_new(g_global_env);
    v = make_dict(0);
    env_set_local(env, "edge", v);
    handle = weak_call("weak_ref", v);
    prime_count(v);
    eigs_module_ns_attach(v, env);
    env_decref(env);
    assert(gc_weak_live_baseline());
    expect_dead("namespace attach", v, handle);

    /* Reverse the order. The namespace already exists at proof time.
     * A later environment binding bypasses container write barriers. */
    env = env_new(g_global_env);
    v = make_dict(0);
    eigs_module_ns_attach(v, env);
    env_decref(env);
    handle = weak_call("weak_ref", v);
    prime_count(v);
    env_set_local(env, "edge", v);
    expect_dead("non-container graph", v, handle);

    /* Build the cycle before caching zero for a different identity. */
    v = make_list(1);
    list_append(v, v);
    handle = weak_call("weak_ref", v);
    Value *other = make_list(0);
    Value *other_handle = weak_call("weak_ref", other);
    prime_count(other);
    expect_dead("slot mismatch", v, handle);
    val_decref(other_handle);
    val_decref(other);

    /* Model a worker write with no concurrent threads. The shared
     * store skips the single-thread barrier. The post-join drain must
     * discard the pre-worker count even though the target survives. */
    v = make_list(1);
    handle = weak_call("weak_ref", v);
    prime_count(v);
    g_vm_multithreaded = 1;
    list_append(v, v);
    g_vm_multithreaded = 0;
    expect_clean();
    expect_dead("collection", v, handle);
}

int main(void) {
    EigsState *state = eigs_open();
    assert(state);
    Value *init = eigs_eval_string("wide is range of 100000\nprobe is weak_ref of wide\n");
    assert(init && !eigs_has_error());
    eigs_value_release(init);

    check_weak_guards();

    /* The first drop computes the number of incoming internal edges.
     * Subsequent polls must not even allocate a traversal workspace. */
    Value *wide = env_get(g_global_env, "wide");
    assert(wide && wide->identity_slot && wide->data.list.count == 100000);
    expect_clean();
    val_incref(wide);
    val_decref(wide);
    assert(gc_weak_live_baseline());
    assert(state->weak_checked_slot == wide->identity_slot && state->weak_internal == 0);
    gc_weak_dispose(state);
    for (int i = 0; i < 1000; i++) {
        val_incref(wide);
        val_decref(wide);
        assert(gc_weak_live_baseline());
        assert(!state->weak_pending);
    }
    /* Inserting a back edge invalidates the old zero. A subsequent
     * loss of the external owner leaves just that edge and the pin. */
    list_append(wide, wide);
    assert(!state->weak_checked_slot);
    val_incref(wide);
    val_decref(wide);
    assert(gc_weak_live_baseline());
    assert(state->weak_internal == 1 && state->weak_checked_slot == wide->identity_slot);
    env_set_local_owned(g_global_env, "wide", make_null());
    assert(!gc_weak_live_baseline());
    expect_clean();
    assert(!state->weak_checked_slot);

    Env *env = env_new(g_global_env);
    env_incref(env);
    expect_clean();
    env_decref(env);
    expect_dirty();
    expect_clean();
    env_mark_captured(env);
    expect_dirty();

    EigsChunk *chunk = chunk_new("probe");
    chunk_incref(chunk);
    expect_clean();
    chunk_decref(chunk);
    expect_dirty();

    Value *list = make_list(0);
    val_incref(list);
    expect_clean();
    val_decref(list);
    expect_dirty();
    Value *dict = make_dict(0);
    val_incref(dict);
    expect_clean();
    slot_decref(slot_from_heap(dict));
    expect_dirty();

    Value *fn = make_fn("probe", NULL, 0, env);
    fn->data.fn.body = (ASTNode **)chunk;
    fn->data.fn.body_count = -1;
    val_incref(fn);
    expect_clean();
    val_decref(fn);
    expect_dirty();

    /* A second drop must be observed after a successful proof. Equal
     * counts do not imply equal ownership when a self edge replaces a root. */
    Value *cycle = make_list(1);
    val_incref(cycle);
    expect_clean();
    val_decref(cycle);
    assert(gc_weak_live_baseline());
    assert(!cycle->gc_buffered && cycle->refcount == 1);
    list_append(cycle, cycle);
    val_decref(cycle);
    assert(!gc_weak_live_baseline());
    expect_clean();

    /* Borrowed seeds cannot outlive the object they describe. Check
     * invalidation before any traversal could dereference freed storage. */
    Env *short_env = env_new(g_global_env);
    env_incref(short_env);
    env_decref(short_env);
    assert(state->weak_pending && state->weak_gc_clean);
    env_decref(short_env);
    assert(!state->weak_gc_clean);
    expect_clean();

    EigsChunk *short_chunk = chunk_new("short");
    chunk_incref(short_chunk);
    chunk_decref(short_chunk);
    assert(state->weak_pending && state->weak_gc_clean);
    chunk_decref(short_chunk);
    assert(!state->weak_gc_clean);
    expect_clean();

    Value *short_fn = make_fn("short", NULL, 0, env);
    val_incref(short_fn);
    val_decref(short_fn);
    assert(state->weak_pending && state->weak_gc_clean);
    val_decref(short_fn);
    assert(!state->weak_gc_clean);
    expect_clean();

    chunk->jit_state = 2;
    chunk->jit_code = (void *)inspect_entry;
    vm_callframe_init(&g_vm.frames[g_vm.frame_count++], chunk, env, NULL, 0, 0);
    val_incref(fn);
    vm_push(fn);
    expect_clean();
    int status = jit_helper_call(chunk, 0, 0);
    assert(status == 0 && entered);
    slot_decref(g_vm.stack[--g_vm.sp]);
    g_vm.frame_count--;
    chunk->jit_code = NULL;
    chunk->jit_state = 0;
    chunk_decref(chunk);

    expect_clean();
    gc_collect_value_candidates();
    expect_dirty();
    val_decref(fn);
    val_decref(dict);
    val_decref(list);
    env_decref(env);
    eigs_close(state);
    return 0;
}
