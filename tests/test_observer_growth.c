/* #3242: Drive the shared publish/retire path with one writer. No bindings or
 * hash tables grow here, so every retired block is an observer table. */
#include "eigs_embed.h"
#include "eigenscript.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "FAIL: line %d: %s\n", __LINE__, #test); return 0; \
} } while (0)

static void record(Env *e, int index, int64_t value) {
    EigsSlot n = slot_from_int(value);
    observer_slot_update_numeric(e, index, n);
    slot_decref(n);
}

/* The old and new tables must both retain the exact step across 2^53.
 * This also exercises the lifetime of the lazily allocated numeric rings. */
static int exact_step(const ObserverSlot *slot) {
    ObsSnapshot s = observer_slot_snapshot(slot);
    return s.numeric && s.where.is_int && s.where.integer == INT64_C(9007199254740993)
        && s.has_step && s.why.is_int && s.why.integer == 1;
}

static int dense(Env *e) {
    enum { COUNT = 2048 };
    size_t retired = 0;
    record(e, 0, INT64_C(9007199254740992));
    record(e, 0, INT64_C(9007199254740993));
    ObserverSlot *reader = env_obs_slot(e, 0);
    CHECK(exact_step(reader));
    for (int i = 1; i < COUNT; i++) {
        ObserverSlot *before = e->obs;
        int cap = e->obs_cap, blocks = e->retired_count;
        record(e, i, i);
        CHECK(i < e->obs_cap);
        if (e->obs_cap != cap) {
            CHECK(e->retired_count == blocks + 1 && e->retired[blocks] == before);
            retired += (size_t)cap;
        } else {
            CHECK(e->retired_count == blocks);
        }
    }
    CHECK(e->retired_count > 0 && reader != e->obs && exact_step(reader));
    CHECK(exact_step(env_obs_slot(e, 0)));
    for (int i = 1; i < COUNT; i++) {
        ObsSnapshot s = observer_slot_snapshot(env_obs_slot(e, i));
        CHECK(s.numeric && s.where.is_int && s.where.integer == i && !s.has_step);
    }
    size_t total = retired + (size_t)e->obs_cap;
    printf("dense: live=%d retired=%zu blocks=%d header_bytes=%zu\n",
           e->obs_cap, retired, e->retired_count, total * sizeof(ObserverSlot));
    /* Old idx + 8 growth holds 263168 headers for 2048 indices. */
    CHECK(total <= 4 * COUNT);
    return 1;
}

#define CHECK_REFUSAL(message) do { \
    CHECK(g_has_error && g_error_kind == EK_LIMIT && !strcmp(g_error_raw, (message))); \
    g_has_error = 0; \
} while (0)

static int sparse(Env *e, int shared) {
    enum { FIRST = 4096 };
    record(e, FIRST, 42);
    int second = e->obs_cap;
    CHECK(second > FIRST && second <= FIRST + 64);
    record(e, second, 43);
    CHECK(e->obs_cap > second && e->obs_cap <= second + 64);
    CHECK(e->retired_count == shared);
    CHECK(!e->obs[0].used && !e->obs[FIRST - 1].used);
    CHECK(env_obs_slot(e, e->obs_cap) == NULL);

    /* A request larger than the entire capped heap must leave the
     * publication, retirement list and both observations intact. */
    ObserverSlot *before = e->obs;
    int cap = e->obs_cap;
    int too_far = EIGS_NARROW(int, eigs_heap_hard_bound() / sizeof(ObserverSlot));
    CHECK(!g_has_error);
    eigs_heap_restore_recovery(0);
    record(e, too_far, 44);
    CHECK_REFUSAL("heap cap exceeded");
    CHECK(eigs_heap_recovery_bytes() == 2 * EIGS_HEAP_RECOVERY_ROOM);
    CHECK(e->obs == before && e->obs_cap == cap && e->retired_count == shared);
    observer_slot_sample_numeric(e, too_far, slot_from_f64(44.5));
    CHECK_REFUSAL("heap cap exceeded");
    CHECK(eigs_heap_recovery_bytes() == 3 * EIGS_HEAP_RECOVERY_ROOM);
    observer_slot_update(e, too_far, make_bool(1));
    CHECK_REFUSAL("heap cap exceeded");
    observer_slot_sample(e, too_far, make_bool(0));
    CHECK_REFUSAL("heap cap exceeded");
    record(e, INT_MAX, 45);
    CHECK_REFUSAL("observer table too large");
    CHECK(e->obs == before && e->obs_cap == cap && e->retired_count == shared);
    CHECK(observer_slot_snapshot(env_obs_slot(e, FIRST)).where.integer == 42);
    CHECK(observer_slot_snapshot(env_obs_slot(e, second)).where.integer == 43);
    record(e, cap, 46);
    CHECK(!g_has_error && e->obs_cap > cap);
    CHECK(observer_slot_snapshot(env_obs_slot(e, cap)).where.integer == 46);
    printf("%s sparse: first_cap=%d second_cap=%d\n",
           shared ? "shared" : "private", second, cap);
    return 1;
}

/* Size each table to 2/7 of the budget. At growth three, two existing
 * tables and a doubled one would need 8/7. A minimal growth takes only
 * 6/7. Test both the ordinary limit and the allocator's hard bound. */
static int tight_budget(Env *e, size_t budget) {
    int first = EIGS_NARROW(int, budget / sizeof(ObserverSlot) * 2 / 7);
    record(e, first, 1);
    int second = e->obs_cap;
    CHECK(second > first);
    record(e, second, 2);
    int third = e->obs_cap;
    CHECK(third > second);
    record(e, third, 3);
    CHECK(!g_has_error);
    CHECK(e->obs_cap > third && e->obs_cap < 2 * third && e->retired_count == 2);
    CHECK(observer_slot_snapshot(env_obs_slot(e, first)).where.integer == 1);
    CHECK(observer_slot_snapshot(env_obs_slot(e, second)).where.integer == 2);
    CHECK(observer_slot_snapshot(env_obs_slot(e, third)).where.integer == 3);
    return 1;
}

int main(void) {
    if (setenv("EIGS_MAX_HEAP", "8388608", 1)) return 2;
    EigsState *state = eigs_open();
    if (!state) return 2;
    eigs_obs_enable();
    g_vm_multithreaded = 1;
    Env *e = env_new(g_global_env);
    env_mark_shared(e);
    int ok = dense(e);
    env_decref(e);
    for (int shared = 0; shared <= 1; shared++) {
        e = env_new(g_global_env);
        if (shared) env_mark_shared(e);
        ok &= sparse(e, shared);
        env_decref(e);
    }
    e = env_new(g_global_env);
    env_mark_shared(e);
    ok &= tight_budget(e, 8388608);
    if (eigs_heap_exceeds_ex(0, 0)) {
        fputs("FAIL: observer slack consumed heap recovery room\n", stderr);
        ok = 0;
    }
    env_decref(e);
    e = env_new(g_global_env);
    env_mark_shared(e);
    ok &= tight_budget(e, eigs_heap_hard_bound());
    env_decref(e);
    g_vm_multithreaded = 0;
    eigs_close(state);
    if (!ok) return 1;
    puts("PASS: observer growth");
    return 0;
}
