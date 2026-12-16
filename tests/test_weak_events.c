/* Observe each transition in isolation. Returning from a normal call
 * drops several owners together, masking a missing invalidation. */
#include "vm_internal.h"
#include "eigs_embed.h"
#include "jit.h"
#include <assert.h>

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

int main(void) {
    EigsState *state = eigs_open();
    assert(state);
    Value *init = eigs_eval_string("wide is range of 100000\nprobe is weak_ref of wide\n");
    assert(init && !eigs_has_error());
    eigs_value_release(init);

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
