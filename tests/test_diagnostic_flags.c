/* #2806: each state keeps the diagnostic settings it was created with. */
#include "eigenscript.h"
#include "eigs_embed.h"
#include "state.h"

#if !defined(EIGS_IC_HITCOUNT) && !EIGS_BORROW_GUARD
#error "build this test with inline-cache counters or the borrow guard"
#endif

static const char *const flags[] = {
    "EIGS_IC_HELPER_ONLY", "EIGS_BORROW_GUARD_PLANT", "EIGS_VM_VIEW_GUARD_PLANT"
};

typedef struct {
    const char *value[3];
    EigsState *state;
} TestCase;

static void select_environment(const TestCase *row) {
    for (int i = 0; i < 3; ++i) {
        int rc = row->value[i] ? setenv(flags[i], row->value[i], 1) : unsetenv(flags[i]);
        if (rc != 0) { perror(flags[i]); exit(2); }
    }
}

static void check_field(const TestCase *row, int index, int actual) {
    if (actual != (row->value[index] != NULL)) {
        fprintf(stderr, "%s at state creation: %s, observed flag: %d\n",
                flags[index], row->value[index] ? row->value[index] : "(unset)", actual);
        exit(1);
    }
}

static void check_attachment(const TestCase *row) {
    EigsState *current = eigs_current_state();
    if (current != row->state) { fputs("wrong attached state\n", stderr); exit(1); }
#ifdef EIGS_IC_HITCOUNT
    check_field(row, 0, current->ic_helper_only);
#endif
#if EIGS_BORROW_GUARD
    check_field(row, 1, current->borrow_guard_plant);
    check_field(row, 2, current->vm_view_guard_plant);
#endif
}

#ifdef EIGS_IC_HITCOUNT
/* The three existing witnesses exercise both interpreter local stores and the
 * emitted get/set paths after the host has changed the environment. */
static void check_ic_paths(int helper_only) {
    const char *files[] = {
        "tests/ic_paths/IC-03.eigs", "tests/ic_paths/IC-04.eigs", "tests/jit_env_flags_float.eigs"
    };
    const struct { int helper, fast; } pairs[] = {
        {EIGS_IC_03, EIGS_IC_07}, {EIGS_IC_04, EIGS_IC_08},
#if EIGS_JIT_ENABLED
        {EIGS_IC_01, EIGS_IC_09}, {EIGS_IC_02, EIGS_IC_10},
#endif
    };
    memset(eigs_ic_hitcount, 0, sizeof(eigs_ic_hitcount));
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        EigsValue *value = eigs_eval_file(files[i]);
        if (!value || eigs_has_error()) {
            fprintf(stderr, "failed to run %s\n", files[i]);
            exit(1);
        }
        eigs_value_release(value);
    }
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); ++i) {
        unsigned long long fast = eigs_ic_hitcount[pairs[i].fast];
        unsigned long long helper = eigs_ic_hitcount[pairs[i].helper];
        if (helper_only ? (fast != 0 || helper == 0) : (fast == 0)) {
            fprintf(stderr, "helper-only=%d: IC-%02d=%llu IC-%02d=%llu\n",
                    helper_only, pairs[i].fast + 1, fast, pairs[i].helper + 1, helper);
            exit(1);
        }
    }
}
#endif

static void *check_worker(void *arg) {
    TestCase *row = arg;
    if (!eigs_thread_attach(row->state)) exit(2);
    check_attachment(row);
    eigs_thread_detach();
    return NULL;
}

int main(void) {
    TestCase cases[] = {
        {{NULL, "", "0"}, NULL},
        {{"0", NULL, "enabled"}, NULL},
        {{"enabled", "0", NULL}, NULL},
        {{"", "enabled", ""}, NULL},
    };
    const size_t count = sizeof(cases) / sizeof(cases[0]);

    /* Keep the first state attached while constructing its siblings. */
    for (size_t i = 0; i < count; ++i) {
        select_environment(&cases[i]);
        cases[i].state = eigs_state_new();
        if (!cases[i].state) return 2;
        if (i == 0 && !eigs_thread_attach(cases[i].state)) return 2;
        check_attachment(&cases[0]);
    }
    eigs_thread_detach();

    for (size_t i = 0; i < count; ++i) {
        TestCase *row = &cases[i];
        /* Flip every flag before attaching on the original and a new thread. */
        TestCase flipped = {0};
        for (int j = 0; j < 3; ++j)
            flipped.value[j] = row->value[j] ? NULL : "1";
        select_environment(&flipped);
        if (!eigs_thread_attach(row->state)) return 2;
        check_attachment(row);
#ifdef EIGS_IC_HITCOUNT
        if (eigs_state_init_runtime(row->state) != 0) return 2;
        check_ic_paths(row->value[0] != NULL);
#endif
        pthread_t worker;
        if (pthread_create(&worker, NULL, check_worker, row) != 0) return 2;
        if (pthread_join(worker, NULL) != 0) return 2;
        eigs_close(row->state);
    }
    puts("PASS: diagnostic flags retain creation-time presence across attachments");
    return 0;
}
