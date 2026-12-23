/* #3182: what a thread's open source unit holds is left out of the heap checks
 * on every other thread, and counts on its own. One host thread opens a unit
 * that holds the process far past the limit while the other asks each check,
 * then the same bytes are asked about as ordinary storage. The second part
 * drives the embedding front end, which opens a unit for each evaluation, and
 * a source provider that runs code itself. The third compiles code that does
 * not fit, with every front end that runs code. The fourth ends a unit, and
 * asks for growth, while another thread resizes a large block. The last runs
 * first, each evaluation in a process of its own: it replays some from memory,
 * and has others pass the hard bound. The program writes its source files to
 * the current directory. */
#include "eigenscript.h"
#include "eigs_embed.h"
#include "module_loader.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MIB ((size_t)1024 * 1024)
#define LIMIT (4 * MIB)

static int checks, failures;
static void check(int ok, const char *what) {
    checks++;
    if (ok) return;
    failures++;
    printf("  FAIL: %s\n", what);
}

/* The two threads take turns: reach() publishes a step, wait_for() waits. */
static pthread_mutex_t turn = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t moved = PTHREAD_COND_INITIALIZER;
static int step;
static void reach(int n) {
    pthread_mutex_lock(&turn);
    step = n;
    pthread_cond_broadcast(&moved);
    pthread_mutex_unlock(&turn);
}
static int at_step(int n) {
    pthread_mutex_lock(&turn);
    int there = step >= n;
    pthread_mutex_unlock(&turn);
    return there;
}
static void wait_for(int n) {
    pthread_mutex_lock(&turn);
    while (step < n) pthread_cond_wait(&moved, &turn);
    pthread_mutex_unlock(&turn);
}

/* The largest request this thread's check admits now. */
static size_t admitted(void) {
    size_t low = 0, high = 2 * LIMIT;
    while (low < high) {
        size_t mid = low + (high - low + 1) / 2;
        if (eigs_heap_exceeds_ex(mid, 0)) high = mid - 1;
        else low = mid;
    }
    return low;
}

/* What this thread can still allocate within the limit, without the bound on
 * the process: with a unit of another thread open, that ends sooner. */
static size_t own_room(void) {
    size_t low = 0, high = LIMIT;
    while (low < high) {
        size_t mid = low + (high - low + 1) / 2;
        void *block = xmalloc(mid);
        if (eigs_heap_exceeds_ex(0, 0)) high = mid - 1;
        else low = mid;
        free(block);
    }
    return low;
}

/* As a program's `try` does. */
static void enter_try(void) {
    eigs_current->heap_recovery = 0;
    eigs_current->heap_caught = 0;
}

/* How often this thread would have been raised before the other got to `n`. */
static int raises_until(int n, size_t growth) {
    int raised = 0;
    while (!at_step(n)) raised += eigs_heap_exceeds_ex(growth, 1);
    return raised;
}

static int own_exceeds, own_past, published, admits;

static void *unit_thread(void *state) {
    if (!eigs_thread_attach(state)) abort();
    /* As a front end does: past the hard bound it is stopped at its next
     * poll, and the allocation itself completes. */
    eigs_current->front_end_depth++;
    int unit = eigs_heap_unit_begin();
    void *held = xrealloc(xmalloc(13 * MIB), 17 * MIB);
    int inner = eigs_heap_unit_begin();     /* joins the open unit */
    eigs_heap_unit_end(&inner);
    /* As when a source provider evaluates code for its importer. */
    EigsHeapPause paused = eigs_heap_unit_pause();
    inner = eigs_heap_unit_begin();
    free(xmalloc(1000));
    eigs_heap_unit_end(&inner);
    eigs_heap_unit_resume(&paused);
    eigs_current->front_end_depth--;
    own_exceeds = eigs_heap_exceeds_ex(0, 1);
    own_past = eigs_heap_past_hard_bound();
    published = eigs_heap_unit_publish(&unit);
    reach(1); wait_for(2);

    eigs_heap_unit_end(&unit);
    reach(3); wait_for(4);

    free(held);
    held = xmalloc(3 * MIB);
    unit = eigs_heap_unit_begin();
    free(held);
    reach(5); wait_for(6);
    eigs_heap_unit_end(&unit);

    /* Admitted at the stop level (8 MiB), then made, then admitted and dropped. */
    unit = eigs_heap_unit_begin();
    admits = !eigs_heap_past_stop(5 * MIB);
    paused = eigs_heap_unit_pause();        /* to reclaim, say */
    free(xmalloc(MIB));
    reach(7); wait_for(8);
    eigs_heap_unit_resume(&paused);
    held = xmalloc(5 * MIB);
    reach(9); wait_for(10);
    free(held);
    admits += !eigs_heap_past_stop(5 * MIB);
    eigs_heap_unit_end(&unit);
    reach(11); wait_for(12);
    eigs_thread_detach();
    return NULL;
}

/* How many evaluations a host can keep that each hold 64 KB. */
static int evaluations_kept(void) {
    EigsValue *kept[LIMIT / 65536];
    int count = 0;
    while (count < (int)(LIMIT / 65536) && (kept[count] = eigs_eval_string("buffer of 8192\n"))) count++;
    eigs_clear_error();
    for (int i = 0; i < count; i++) eigs_value_release(kept[i]);
    return count;
}

/* An evaluation the heap cap refused: NULL, and the host can tell why. */
static int refused(EigsValue *value) {
    const char *kind = eigs_has_error() ? eigs_last_error_kind() : NULL;
    int limit = !value && kind && strcmp(kind, "limit") == 0;
    if (value) eigs_value_release(value);
    eigs_clear_error();
    return limit;
}

/* An evaluation that returns this string. */
static int says(const char *expected, const char *source) {
    EigsValue *value = eigs_eval_string(source);
    const char *text = value && !eigs_has_error() ? eigs_value_as_string(value) : NULL;
    int same = text && strcmp(text, expected) == 0;
    if (value) eigs_value_release(value);
    eigs_clear_error();
    return same;
}

/* `count` assignments of distinct numbers. */
static char *assignments(int count) {
    size_t size = (size_t)count * 16 + 1, used = 0;
    char *text = malloc(size);
    if (!text) abort();
    for (int i = 0; i < count; i++)
        used += (size_t)snprintf(text + used, size - used, "x is %d\n", i);
    return text;
}

/* `before`, then one statement: a list with `item` written `count` times. */
static char *long_list(const char *before, const char *item, size_t count) {
    size_t start = strlen(before) + 6, length = strlen(item) + 1;
    char *text = malloc(start + count * length + 2);
    if (!text) abort();
    sprintf(text, "%sx is [", before);
    for (size_t i = 0; i < count; i++) sprintf(text + start + i * length, "%s,", item);
    strcpy(text + start + count * length - 1, "]\n");
    return text;
}

/* ---- the embedding front end ---- */

static int run_exceeds = -1, provided, evaluations, file_runs, file_makes_room, file_refused;
static int code_makes_room, source_refused, keeps_error, large_imports, vast_refused, threaded_calls;
static const char *large_text, *nested;
static char *vast_text, *comment_text;
static void *kept_room, *ballast;
static int nested_calls, nested_refusals, nested_grows = 1, acting_calls;
static int roomy_calls, roomy_at = 1;       /* the call that needs the room */
static size_t roomy_size = 16 * MIB;
static void (*action)(void);                /* what a provider does first */

/* Called by the evaluated code, so while it runs. */
static EigsValue *hold(EigsValue *arg) {
    (void)arg;
    run_exceeds = eigs_heap_exceeds_ex(0, 1);
    reach(14); wait_for(15);
    return eigs_value_new_num(1);
}

/* A source file: a comment of `size` bytes, then `code`. */
static void write_source(const char *path, size_t size, const char *code) {
    FILE *file = fopen(path, "w");
    char *comment = malloc(size + 1);
    if (!file || !comment) abort();
    memset(comment, '#', size);
    comment[size] = '\0';
    fprintf(file, "%s\n%s\n", comment, code);
    if (fclose(file) != 0) abort();
    free(comment);
}

/* Attached by a provider: what does the compiler that asked it hold? */
static int asked = -1;
static void *asking_thread(void *state) {
    if (!eigs_thread_attach(state)) abort();
    asked = eigs_heap_exceeds_ex(8192, 1);
    eigs_thread_detach();
    return NULL;
}

/* A program that reclaims, since a buffer is refused. The first scans for
 * cycles, and one that follows closely does not. */
static void meet_limit(void) {
    EigsValue *value = eigs_eval_string("try:\n    made is buffer of 4000000\ncatch e:\n    made is 1\n");
    if (!value) abort();
    eigs_value_release(value);
}

static void run(const char *source) {
    EigsValue *value = eigs_eval_string(source);
    if (!value) abort();
    eigs_value_release(value);
}

/* The host does not clear the error, so the import raises it. */
static void leave_a_limit(void) {
    if (eigs_eval_string("buffer of 4000000\n")) abort();
}
static void leave_an_error(void) {
    if (eigs_eval_string("unknown\n")) abort();
}

static void run_a_try(void) { run("try:\n    made is 2\ncatch e:\n    made is 1\n"); }
static void run_a_little(void) { run("1 + 1\n"); }

/* 2.5 MB that nothing refers to: in cycles that the collector has as
 * candidates, in cycles that only a scan finds, or in a list that only the
 * collector's own pin holds, so that any refusal releases it. */
#define CYCLES "define leave(n) as:\n    loop while n > 0:\n" \
    "        local ring is {\"pad\": buffer of 32768}\n        ring.self is ring\n" \
    "        n is n - 1\n    return n\nleave of 10\n"
static void leave_cycles(void) { run(CYCLES); }
static void limit_and_cycles(void) {
    meet_limit();
    leave_cycles();
}
static void limit_and_closures(void) {
    meet_limit();
    run("define close(n) as:\n    local pad is buffer of 32768\n    define inner() as:\n"
        "        return pad\n    return n - 1\nn is 10\nloop while n > 0:\n    n is close of n\n");
}
static void limit_and_pinned(void) {
    meet_limit();
    run("held is [buffer of 320000]\nalso is held\nalso is null\nheld is null\n");
}

/* Released, this list makes candidates of 2000 others. That takes storage. */
static void limit_and_shared(void) {
    meet_limit();
    run("kept is [[i] for i in range of 2000]\nheld is kept[0:2000]\nalso is held\nalso is null\nheld is null\n");
}

/* 2.4 MB in 72 levels. A refusal releases only the first few. */
static void limit_and_chain(void) {
    run("chain is null\ni is 0\nloop while i < 72:\n    chain is [chain, byte_buffer of 33000]\n"
        "    i is i + 1\n");
    meet_limit();
    run("node is chain\nloop while node != null:\n    node is node[0]\nchain is null\n");
}
static void meet_the_limit_often(void) {
    for (int i = 0; i < 4; i++) meet_limit();
}

static void limit_and_import(void) {
    meet_limit();
    run("import plain\nplain.answer\n");
}

/* So many released lists that the collector runs by itself. */
static void drop_lists(void) {
    run("i is 0\nloop while i < 1100:\n    made is [i]\n    also is made\n    also is null\n"
        "    i is i + 1\n");
}

/* After sandboxed code, the collector looks at its candidates. */
static void run_sandboxed(void) {
    run("made is [1]\nalso is made\nalso is null\nsandbox_run of [\"1 + 1\"]\n1\n");
}
/* The more the last collection saw, the later one comes by itself. The first
 * here sees all of these lists, and the second few. */
static void keep_lists(void) { run("kept is [[i] for i in range of 2000]\n"); }
static void meet_limit_and_run_sandboxed(void) {
    meet_limit();
    run_sandboxed();
}
/* This one sees lists that are gone when the provider returns. */
static void meet_limit_beside_lists(void) {
    keep_lists();
    meet_limit();
    run("kept is null\n");
}

static EigsState *own;
static void cycles_and_own_state(void) {
    EigsState *home = eigs_current->state;
    leave_cycles();
    own = eigs_state_new();
    if (!own || !eigs_thread_switch(own) || eigs_state_init_runtime(own) != 0 ||
        !eigs_thread_switch(home)) abort();
}

/* The refusal is not the importer's, and its scan passes the importer's cycles. */
static void limit_in_own_state(void) {
    EigsState *home = eigs_current->state;
    if (!eigs_thread_switch(own)) abort();
    meet_limit();
    if (!eigs_thread_switch(home)) abort();
}
static void *loading_thread(void *unused) {
    EigsState *state = eigs_open();
    if (!state) abort();
    meet_limit();
    eigs_close(state);
    return unused;
}

/* The records of these are not the importer's. */
static void read_inputs(void) {
    run("load_file of \"file.eigs\"\nimport file\nmonotonic_ms of null\nrandom_int of [1, 6]\n");
}

static void request_2_mib(void) { free(xmalloc(2 * MIB)); }

static void *requesting_thread(void *unused) {
    free(xmalloc(MIB));
    return unused;
}

static void wait_for_a_thread(void *(*work)(void *)) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, work, NULL) != 0 || pthread_join(thread, NULL) != 0) abort();
}
static void request_on_a_thread(void) { wait_for_a_thread(requesting_thread); }

/* Another thread's request comes before the import, or in the replay after it. */
enum { UNTAPED, RECORDS, REPLAYS, MODES };
static int run_mode;
static EigsValue *beside(EigsValue *after) {
    if (eigs_value_as_num(after) == (run_mode == REPLAYS)) request_on_a_thread();
    return NULL;
}
static void limit_on_a_thread(void) { wait_for_a_thread(loading_thread); }

/* 14 MiB are past the hard bound. */
static void request_14_mib(void) { free(xmalloc(14 * MIB)); }
/* There a scan, which is due, gets no storage for its tables. */
static void meet_the_limit_past_the_bound(void) {
    void *kept = xmalloc(14 * MIB);
    if (!vm_heap_exceeds_after_collect(0, 1)) abort();
    free(kept);
}
static void leave_an_error_past_the_bound(void) {
    leave_an_error();
    request_14_mib();
}

/* Leaves 50 KB. So 100 KB more fit only in the room of a handler (128 KiB). */
static void nearly_fill(void) { ballast = xmalloc(admitted() - 50000); }

static void request_and_limit(void) {
    request_2_mib();
    meet_limit();
}
/* Only the first of the two frees closures. */
static void scan_and_run_sandboxed(void) {
    request_and_limit();
    run_sandboxed();
}

/* 32 MiB, all comment. */
static const char *vast(void) {
    if (!vast_text) {
        if (!(vast_text = malloc(32 * MIB + 1))) abort();
        memset(vast_text, '#', 32 * MIB);
        vast_text[32 * MIB] = '\0';
    }
    return vast_text;
}

/* A provider may run code to make a module's text, or start a thread. */
static const char *provide(const char *name, void *state) {
    if (strcmp(name, "threaded") == 0) {
        pthread_t thread;
        if (threaded_calls++ == 0 &&
            (pthread_create(&thread, NULL, asking_thread, state) != 0 ||
             pthread_join(thread, NULL) != 0)) abort();
        return "answer is 42\n";
    }
    if (strcmp(name, "nested") == 0) {
        nested_calls++;
        nested_refusals += refused(eigs_eval_string(nested));
        nested_grows &= !eigs_front_end_copy_refused(4 * LIMIT);
        return "answer is 42\n";
    }
    if (strcmp(name, "roomy") == 0) {
        /* Past the hard bound. */
        if (++roomy_calls == roomy_at) free(xmalloc(roomy_size));
        return "answer is 42\n";
    }
    if (strcmp(name, "small") == 0) {
        kept_room = xmalloc(12 * MIB);
        return NULL;                        /* there is a file */
    }
    if (strcmp(name, "acting") == 0 || strcmp(name, "commented") == 0 ||
        strcmp(name, "vast") == 0 || strcmp(name, "filed") == 0) {
        acting_calls++;
        if (action) action();
        return *name == 'a' ? "answer is 42\n" : *name == 'c' ? comment_text :
               *name == 'v' ? vast() : NULL;    /* there is a file */
    }
    if (strcmp(name, "cycles") == 0) return CYCLES;
    if (strcmp(name, "plain") == 0) return "answer is 42\n";
    if (strcmp(name, "large") == 0) return large_text;
    if (strcmp(name, "served") != 0) return NULL;
    EigsValue *made = eigs_eval_string("made is buffer of 393216\n1\n");
    if (made) eigs_value_release(made);
    reach(16); wait_for(17);
    return "answer is 42\n";
}

static void test_accounting(void) {
    EigsState *state = eigs_open();
    if (!state) abort();
    size_t whole = admitted();
    check(whole > LIMIT / 2 && whole < LIMIT, "an idle state admits most of the limit");

    void *held;
    pthread_t thread;
    if (pthread_create(&thread, NULL, unit_thread, state) != 0) abort();
    wait_for(1);
    check(own_exceeds && own_past, "a unit counts for the thread that opened it");
    check(!published, "a unit that holds more than the limit cannot be published");
    check(!eigs_heap_exceeds_ex(0, 1), "a unit does not raise another thread at dispatch");
    check(!eigs_heap_exceeds_ex(8192, 1), "a unit does not refuse another thread's growth");
    check(!eigs_heap_past_hard_bound(), "a unit does not put another thread past the hard bound");
    eigs_current->front_end_depth++;
    check(!eigs_heap_exceeds_ex(8192, 1), "a unit does not refuse growth that another front end charges");
    eigs_current->front_end_depth--;
    eigs_heap_arm_recovery();
    /* With no bytecode frame, a refused request ends the process (71). */
    void *small = xmalloc(1000);
    check(!eigs_current->heap_pending, "a request beside a unit does not mark a crossing");
    check(!eigs_heap_recovery_bytes(), "a unit does not keep another thread's recovery room open");
    free(small);
    check(eigs_heap_exceeds_ex(LIMIT, 1), "a thread's own growth is still held to the limit");
    check(eigs_heap_exceeds_ex(3 * MIB + MIB / 2, 1),
          "one large request must fit the process within limit + 16 MiB");
    /* So must smaller growth, except between a cap error and the next try. */
    enter_try();
    void *beside = xmalloc(admitted() - 400000);
    int unit = eigs_heap_unit_begin();
    check(!eigs_heap_past_stop(300000) && !eigs_heap_exceeds_ex(300000, 1),
          "a copy that a front end was admitted to make is charged once");
    eigs_heap_unit_end(&unit);
    free(beside);
    beside = xmalloc(admitted() - 4096);
    check(eigs_heap_exceeds_ex(8192, 1), "growth beside a unit ends at limit + 16 MiB");
    small = xmalloc(8192);
    check(!eigs_heap_exceeds_ex(0, 1), "past that, a unit still does not raise another thread at dispatch");
    free(small);
    eigs_heap_arm_recovery();
    check(!eigs_heap_exceeds_ex(8192, 1), "a unit does not refuse growth in a handler");
    small = xmalloc(1000);
    free(small);
    check(!eigs_heap_recovery_bytes() && !eigs_heap_exceeds_ex(8192, 1),
          "a unit does not refuse growth in a handler that has no room left");
    enter_try();
    eigs_heap_restore_recovery(0);
    check(!eigs_heap_exceeds_ex(8192, 1), "nor where replay restored such an error");
    eigs_heap_arm_recovery();
    check(eigs_heap_recovery_bytes() == 2 * EIGS_HEAP_RECOVERY_ROOM,
          "the next cap error in that handler gets the whole room again");
    small = xmalloc(1000);
    free(small);
    check(eigs_heap_exceeds_ex(600 * 1024, 1), "one large request in a handler must fit the process");
    free(beside);
    beside = xmalloc(own_room() - 200000);
    check(says("kept", "answer is \"none\"\n"
                       "try:\n    buffer of 1000000\n"
                       "catch e:\n    eval of \"1\"\n    buffer of 1024\n    answer is \"kept\"\n"
                       "answer\n"), "code that a handler evaluates does not end that");
    check(says("limit", "answer is \"none\"\n"
                        "try:\n    buffer of 1000000\ncatch e:\n    answer is \"once\"\n"
                        "try:\n    buffer of 1024\ncatch e:\n    answer is e.kind\n"
                        "answer\n"), "a new try ends that");
    /* A provider's `try` and cap errors are not the importer's. */
    eigs_set_source_provider(provide, NULL);
    action = run_a_try;
    check(says("kept", "answer is \"none\"\n"
                       "try:\n    buffer of 1000000\n"
                       "catch e:\n    import acting\n    buffer of 1024\n    answer is \"kept\"\n"
                       "answer\n"), "a `try` that a source provider enters does not");
    action = meet_limit;
    check(says("limit", "answer is \"none\"\n"
                        "try:\n    import acting\n    buffer of 1024\ncatch e:\n    answer is e.kind\n"
                        "answer\n"), "nor does a cap error that it handles start it");
    action = NULL;
    eigs_set_source_provider(NULL, NULL);
    free(beside);
    enter_try();
    /* A host reports the error itself and may never enter a `try`. */
    int kept = evaluations_kept();
    check(refused(eigs_eval_string("buffer of 1000000\n")) && evaluations_kept() == kept,
          "the next evaluation after a cap error must fit the process again");
    beside = xmalloc(own_room() - 50000);
    check(refused(eigs_eval_string("buffer of 1000000\n")) && says("1", "str of 1\n") &&
          eigs_heap_recovery_bytes() && eigs_heap_exceeds_ex(8192, 1),
          "also while the process is too full to withdraw the recovery room");
    free(beside);
    /* As while a server renders a result: past the hard bound, a native
     * request still completes within the second 8 MiB, and is marked. */
    eigs_current->heap_host_render = 1;
    void *native = xmalloc(13 * MIB);
    check(eigs_current->heap_hard_crossed, "a unit does not end a native request that passes the hard bound");
    free(native);
    eigs_current->heap_host_render = 0;
    eigs_current->heap_hard_crossed = eigs_current->heap_pending = 0;

    /* The front-end stop level measures the process, but a source that holds
     * no more than 512 KiB did not take it there. */
    check(eigs_heap_past_stop(0), "the stop level measures the process");
    EigsValue *ran = eigs_eval_string("(sandbox_run of [\"1 + 1\", 1000, 10000000, 100000]).ok\n");
    check(ran && eigs_value_as_bool(ran), "a unit does not spend another thread's sandbox budget");
    if (ran) eigs_value_release(ran);
    eigs_clear_error();
    unit = eigs_heap_unit_begin();
    check(!eigs_heap_past_stop(8192), "a unit does not stop another thread's small source");
    check(eigs_heap_past_stop(MIB), "one large growth of a source is held to the process");
    void *source = xmalloc(600 * 1024);
    check(eigs_heap_past_stop(0), "a large source is held to the process");
    /* Its front end asks again only once an allocation has flagged that. */
    small = xmalloc(16);
    check(eigs_current->heap_over_stop, "a request flags that the process is past the stop level");
    free(small);
    check(eigs_current->heap_over_stop, "a release flags that the process still is");
    free(source);
    eigs_heap_unit_end(&unit);
    reach(2); wait_for(3);

    check(eigs_heap_exceeds_ex(0, 1) && eigs_heap_past_hard_bound(),
          "what a unit still holds when it ends counts for every thread");
    reach(4); wait_for(5);

    /* That thread is attached, which takes some storage of its own. */
    size_t now = admitted();
    check(now <= whole && now + MIB > whole,
          "a unit that released more than it requested neither lends nor costs");
    reach(6); wait_for(7);

    unit = eigs_heap_unit_begin();
    check(eigs_heap_past_stop(5 * MIB), "two sources cannot both take the last room under the stop level");
    check(!eigs_heap_past_stop(MIB), "a source still gets the room that is left");
    /* What a front end was admitted to request is its own, as if it were live:
     * with these it would be past the hard bound, and end the process (71). */
    native = xmalloc(8 * MIB);
    check(!eigs_heap_past_hard_bound(), "a copy that is still to be made counts for its own thread");
    free(native);
    reach(8); wait_for(9);
    check(!eigs_heap_past_stop(MIB), "a copy that was made is counted once");
    native = xmalloc(4 * MIB + MIB / 2);
    EigsHeapPause paused = eigs_heap_unit_pause();
    int nested = eigs_heap_unit_begin();
    check(!eigs_heap_past_stop(8192), "a paused unit does not stop a small source that its provider evaluates");
    eigs_heap_unit_end(&nested);
    eigs_heap_unit_resume(&paused);
    free(native);
    reach(10); wait_for(11);
    check(!eigs_heap_past_stop(5 * MIB), "a copy that was not made is given back when its unit ends");
    check(admits == 2, "a source is admitted to an idle process");
    eigs_heap_unit_end(&unit);
    reach(12);
    if (pthread_join(thread, NULL) != 0) abort();
    check(admitted() + 65536 > whole && admitted() <= whole, "the whole budget is back");

    /* What an evaluation in a handler keeps may use the handler's room. */
    unit = eigs_heap_unit_begin();
    held = xmalloc(admitted() + 32768);
    int fits_limit = eigs_heap_unit_publish(&unit);
    eigs_heap_arm_recovery();
    check(!fits_limit && eigs_heap_unit_publish(&unit), "a unit is published within a handler's room");
    free(held);
    eigs_heap_unit_end(&unit);
    enter_try();

    /* A host at the limit has that room in its next evaluation too. */
    check(says("1", "big is buffer of 100000\nstr of 1\n"), "a host's program keeps 800 KB");
    held = xmalloc(admitted() - 100);
    check(refused(eigs_eval_string("buffer of 100000\n")) &&
          says("released", "small is buffer of 1000\nbig is \"released\"\nbig\n"),
          "the evaluation after a cap error can still release something");
    free(held);

    /* What reading a text takes besides the text differs on replay. */
    eigs_heap_arm_recovery();
    int64_t scans, traffic;
    eigs_heap_scan_state(&scans, &traffic);
    eigs_heap_restore_scans(scans, 0);
    unit = eigs_heap_unit_begin();
    eigs_heap_unit_read_begin(unit);
    free(xmalloc(MIB));
    int keeps_room = eigs_heap_recovery_bytes() > 0;
    eigs_heap_unit_read_end(unit, 1000);
    eigs_heap_scan_state(&scans, &traffic);
    eigs_heap_unit_end(&unit);
    check(traffic == 1000, "reading a text brings the next scan closer by the text alone");
    check(keeps_room, "reading a text does not withdraw a handler's room");
    enter_try();

    /* A dropped unit's numbers do not stay in the thread's pools as boxes for
     * reuse, whatever a unit that opened meanwhile found there. */
    eigs_number_pools_trim((EigsNumberPools){0, 0});
    unit = eigs_heap_unit_begin();
    paused = eigs_heap_unit_pause();
    Value *real = make_float(0.5), *whole_number = make_int(1234567);
    val_decref(real);
    val_decref(whole_number);
    nested = eigs_heap_unit_begin();
    eigs_heap_unit_end(&nested);
    eigs_heap_unit_resume(&paused);
    eigs_heap_unit_end(&unit);
    EigsNumberPools pools = eigs_number_pools();
    check(!pools.floats && !pools.ints, "a dropped unit leaves no number boxes in the pools");

    /* Nor does a package's manifest leave its names, not even in the table that
     * threads share, where they would stay for good: these take 250 KB. */
    FILE *file = fopen("names.json", "w");
    if (!file) abort();
    for (int i = 0; i < 4000; i++) fprintf(file, "%c\"name%d\": %d\n", i ? ',' : '{', i, i);
    fputc('}', file);
    if (fclose(file) != 0) abort();
    size_t room = admitted();
    g_vm_multithreaded = 1;
    char *problem = eigs_package_requirements_error("names", "names.json");
    g_vm_multithreaded = 0;
    check(!problem, "a manifest of many names is read");
    check(admitted() + 32768 > room, "a manifest leaves no names");
    free(problem);
    held = xmalloc(room + 4 * MIB - 300000);
    problem = eigs_package_requirements_error("names", "names.json");
    check(problem && strstr(problem, "does not fit") && !g_parse_errors,
          "a manifest stops at the stop level, which is no parse error of the program");
    eigs_current->compile_heap_stop = 0;
    free(problem);
    free(held);
    eigs_close(state);
}

static void *embed_thread(void *arg) {
    EigsState *state = eigs_open();
    if (!state || eigs_register_function("hold", hold) != 0) abort();
    wait_for(13);
    EigsValue *held = eigs_eval_string("held is buffer of 393216\nhold of 0\n");
    if (held) eigs_value_release(held);
    int clean = !eigs_has_error();
    eigs_close(state);

    if (!(state = eigs_open())) abort();
    eigs_set_source_provider(provide, NULL);
    EigsValue *answer = eigs_eval_string("import served\nserved.answer\n");
    provided = answer && !eigs_has_error() && eigs_value_as_num(answer) == 42;
    if (answer) eigs_value_release(answer);
    eigs_set_source_provider(NULL, NULL);
    eigs_close(state);

    if (!(state = eigs_open())) abort();
    void *ballast = xmalloc(800000);
    for (int round = 0; round < 10; round++) {
        EigsValue *value = eigs_eval_string(arg);
        if (value) eigs_value_release(value);
        if (!eigs_has_error()) evaluations++;
        eigs_clear_error();
    }
    free(ballast);
    if (!clean) evaluations = -1;
    reach(18); wait_for(19);

    /* A file's text belongs to the unit too, however it is read. This file has
     * a syntax error, so it never runs: bytecode keeps a copy of the text. */
    write_source("bad.eigs", 3 * MIB, "x is (");
    write_source("fits.eigs", 3 * MIB, "1 + 1");
    write_source("large.eigs", 32 * MIB, "1 + 1");
    for (int round = 0; round < 5; round++)
        if (eigs_eval_file("bad.eigs") || eigs_eval_string("load_file of \"bad.eigs\"") ||
            eigs_eval_string("import bad")) abort();
    reach(20); wait_for(21);
    EigsValue *value = eigs_eval_file("fits.eigs");
    file_runs = value && !eigs_has_error();
    if (value) eigs_value_release(value);
    /* Beside the cycles, the text and the bytecode's copy of it do not fit. */
    leave_cycles();
    value = eigs_eval_file("fits.eigs");
    file_makes_room = value && !eigs_has_error();
    if (value) eigs_value_release(value);
    /* The same for bytecode that does not fit: 460 KB, with 200 KB left. */
    leave_cycles();
    ballast = xmalloc(admitted() - 200000);
    free(xmalloc(5 * MIB));                 /* the next scan is due */
    char *kept = assignments(1000);
    value = eigs_eval_string(kept);
    code_makes_room = value && !eigs_has_error();
    if (value) eigs_value_release(value);
    free(kept);
    free(ballast);
    /* Read whole, this one would end the process (71). An older error does
     * not hide the reason. */
    if (eigs_eval_string("throw of \"older\"")) abort();
    file_refused = refused(eigs_eval_file("large.eigs"));
    /* The first passes the stop level while it is parsed, the second before. */
    source_refused = 1;
    for (size_t count = 50000; count <= 150000; count += 100000) {
        char *list = long_list("", "1", count);
        source_refused &= refused(eigs_eval_string(list));
        free(list);
    }

    /* As a loader does: reclaim before the text is read, then read it. */
    leave_cycles();
    int unit = eigs_heap_unit_begin();
    free(xmalloc(5 * MIB));                 /* the next scan is due */
    vm_heap_text_past_stop(2 * MIB);
    void *text = xmalloc(2 * MIB);
    reach(22); wait_for(23);
    free(text);
    eigs_heap_unit_end(&unit);
    reach(24); wait_for(25);
    eigs_close(state);

    /* The first evaluation asks for no history, so none is kept. The second
     * does, and its code would not fit either. */
    if (!(state = eigs_open())) abort();
    eigs_set_eval_observer_isolated(1);
    if (!(value = eigs_eval_string("x is 1\n"))) abort();
    eigs_value_release(value);
    kept = assignments(1000);
    strcat(kept, "report of x\n");
    ballast = xmalloc(admitted() - 200000);
    value = eigs_eval_string(kept);
    const char *kind = eigs_last_error_kind();
    keeps_error = !value && kind && strcmp(kind, "value") == 0 &&
        !eigs_current->heap_caught;         /* and no cap error came first */
    eigs_clear_error();
    free(ballast);
    free(kept);
    eigs_close(state);

    if (!(state = eigs_open())) abort();
    eigs_set_source_provider(provide, NULL);
    large_text = arg;
    value = eigs_eval_string("import large\n");
    large_imports = value && !eigs_has_error();
    if (value) eigs_value_release(value);
    reach(28);
    vast_refused = refused(eigs_eval_string("import vast\n"));
    free(vast_text);
    eigs_set_source_provider(NULL, NULL);
    eigs_close(state);
    return NULL;
}

/* A module that is 3 MB of comment, but for one line. */
static char *comments(void) {
    char *text = malloc(3 * MIB + 32);
    if (!text) abort();
    memset(text, '#', 3 * MIB);
    strcpy(text + 3 * MIB, "\nanswer is 42\n");
    return text;
}

/* A source that imports a module, for which its provider evaluates `code`:
 * 1 if it runs, -1 if it is refused with `limit`, 0 if it is rejected. */
static int importer_runs(const char *before, const char *code, const char *after) {
    size_t size = strlen(before) + strlen(after) + 32;
    char *importer = malloc(size);
    if (!importer) abort();
    snprintf(importer, size, "%simport nested\n%s", before, after);
    nested = code;
    EigsValue *value = eigs_eval_string(importer);
    free(importer);
    nested_grows &= !eigs_front_end_copy_refused(4 * LIMIT) && !eigs_current->heap_lifted;
    return value ? 1 - refused(value) : -refused(value);
}

static void test_embedding(void) {
    char *source = assignments(6000);       /* peaks at about 5.7 MB to compile */
    EigsState *state = eigs_open();
    if (!state) abort();
    pthread_t thread;
    if (pthread_create(&thread, NULL, embed_thread, source) != 0) abort();
    reach(13); wait_for(14);
    check(run_exceeds == 0, "an evaluation within the limit is not past it");
    check(eigs_heap_exceeds_ex(MIB + MIB / 2, 1),
          "what an evaluation holds while it runs counts for every thread");
    reach(15); wait_for(16);
    check(eigs_heap_exceeds_ex(MIB + MIB / 2, 1),
          "what a source provider's own code holds counts for every thread");
    reach(17);
    check(!raises_until(18, 0), "compiling an evaluation does not raise another host thread");
    reach(19);
    check(!raises_until(20, 2 * MIB), "a file's text does not refuse another host thread's request");
    reach(21); wait_for(22);
    size_t beside = admitted();
    reach(23); wait_for(24);
    check(beside + 65536 > admitted(), "what a front end reclaims does not count against what its unit holds");
    reach(25);
    check(!raises_until(28, 0), "compiling a provider's module does not raise another host thread");
    if (pthread_join(thread, NULL) != 0) abort();
    check(provided, "a module whose provider runs code is imported");
    /* With either kept until the evaluation returned, its code would not fit. */
    check(evaluations == 10, "an evaluation's tokens and tree are gone before it runs");
    check(file_runs, "a file's text is gone before its code runs");
    check(file_makes_room, "released values are reclaimed before a file is refused");
    check(code_makes_room, "released values are reclaimed before compiled code is refused");
    check(file_refused, "a file past the stop level is refused before it is read");
    check(source_refused, "an evaluation refused by the tokenizer or the parser sets the error");
    check(keeps_error, "an evaluation that is rejected for another reason keeps that error");
    check(large_imports, "a module from a provider is compiled");
    check(vast_refused, "a provider's text past the stop level is refused before it is copied");
    eigs_close(state);

    /* If no other thread is attached, the compiler looks into the modules that
     * a source imports, while it holds the tokens and the tree. */
    if (!(state = eigs_open())) abort();
    eigs_set_eval_observer_isolated(1);
    eigs_set_source_provider(provide, state);
    size_t size = strlen(source) + 32;
    char *importing = malloc(size);
    if (!importing) abort();
    snprintf(importing, size, "%simport threaded\n", source);
    EigsValue *value = eigs_eval_string(importing);
    if (value) eigs_value_release(value);
    check(value && threaded_calls == 2, "a provider is asked while its importer compiles, and when it runs");
    check(asked == 0, "a source whose provider is asked does not refuse a thread that attaches");
    free(importing);

    /* Neither code decides whether the other runs. */
    check(importer_runs("", "x is (", "nested.answer\n") == 1,
          "a source runs whose provider evaluates one with a syntax error");
    int calls = nested_calls;
    check(importer_runs("", "1 + 1", "break\n") == 0 && nested_calls == calls,
          "a source with an error neither runs nor asks for its modules");
    check(importer_runs(source, "1 + 1", "") == 1 && nested_refusals == 1,
          "a source runs that leaves no room for what its provider evaluates");
    char *refused_source = assignments(12000);  /* stops while it is compiled */
    calls = nested_calls;
    check(importer_runs("", "1 + 1", refused_source) == -1 && nested_calls == calls,
          "a source that stops while it is compiled raises `limit` and asks for no module");
    free(refused_source);
    write_source("small.eigs", 8, "1 + 1");
    calls = nested_calls;
    check(importer_runs("import small\n", "1 + 1", "") == -1 && kept_room && nested_calls == calls,
          "a source does not ask for more modules when a provider has used up the room");
    free(kept_room);
    nested = "x is (";
    value = eigs_eval_string("text is \"y is 1\\nimport nested\\nbreak\"\n"
                             "message is (sandbox_run of [text]).error.message\n"
                             "message == \"'break' outside a loop (line 3, column 1)\"\n");
    check(value && eigs_value_as_bool(value), "a sandboxed source with an error reports that error");
    if (value) eigs_value_release(value);
    value = eigs_eval_string("import roomy\nroomy.answer\n");
    check(value && eigs_value_as_num(value) == 42 && roomy_calls == 2,
          "a source runs whose provider needs much room while it compiles");
    if (value) eigs_value_release(value);
    /* Running code is refused after such a request, once it goes on. */
    roomy_calls = 0;
    roomy_at = 2;
    roomy_size = 14 * MIB;
    check(refused(eigs_eval_string("import roomy\nroomy.answer\n")) && roomy_calls == 2,
          "an import is refused whose provider passes the hard bound when it runs");
    /* What compiles beneath it is not: `nested` is asked first while its
     * importer compiles and then beneath it, and each time evaluates code that
     * asks for `roomy` twice. */
    roomy_calls = nested_refusals = 0;
    roomy_at = 3;
    check(importer_runs("", "import roomy\nroomy.answer\n", "nested.answer\n") == 1 &&
          roomy_calls == 4 && !nested_refusals,
          "a source runs whose provider needs much room while it compiles beneath running code");
    /* Last: after a source with functions, this state's compiler asks for no
     * module any more. */
    refused_source = long_list("", "(a) => a", 4000);  /* ends past the hard bound */
    calls = nested_calls;
    check(importer_runs("", "1 + 1", refused_source) == -1 && nested_calls == calls,
          "a source that does not fit does not ask for its modules");
    free(refused_source);
    check(nested_grows, "what a provider runs, and what follows, is not front-end work");
    eigs_set_source_provider(NULL, NULL);
    eigs_close(state);
    free(source);
}

/* Budgets that run out before and while a sandboxed source compiles, then one
 * that is enough. Each in a new state: a compiler asks for modules only until
 * something can read observer history, which a sandboxed source may do. */
static void test_sandbox_budget(void) {
    char *source = long_list("import roomy\n", "1", 5000);
    int in_vain = 0, enough = 0, asked_then = 0;
    for (int budget = 2400000; budget < 4000000 && !enough; budget += 10000) {
        EigsState *state = eigs_open();
        EigsValue *text = state ? eigs_value_new_string(source) : NULL;
        if (!text || eigs_set_global("text", text) != 0) abort();
        eigs_value_release(text);
        eigs_set_eval_observer_isolated(1);
        eigs_set_source_provider(provide, NULL);
        char code[128];
        snprintf(code, sizeof code, "contains of [(sandbox_run of [text, 1000, %d]).error.message, "
                 "\"budget exceeded\"]\n", budget);
        int calls = roomy_calls;
        EigsValue *value = eigs_eval_string(code);
        if (!value) abort();
        enough = !eigs_value_as_bool(value);
        *(enough ? &asked_then : &in_vain) += roomy_calls - calls;
        eigs_value_release(value);
        eigs_set_source_provider(NULL, NULL);
        eigs_close(state);
    }
    check(asked_then && !in_vain, "a sandboxed source past its budget does not ask for its modules");
    free(source);
}

/* ---- code that does not fit once compiled ---- */

#define ROUNDS 20
static const struct { const char *name, *call; } front_ends[] = {
    {"eval", "eval of source"},
    {"load_file", "load_file of \"kept.eigs\""},
    {"import", "import kept"},
    {"sandbox_run", "refusal is (sandbox_run of [source, 1000000, 1073741824, 100000000]).error"},
    {"an evaluation", NULL},
};
#define FRONT_ENDS (int)(sizeof front_ends / sizeof *front_ends)
static int refusals[FRONT_ENDS];
static size_t left_behind[FRONT_ENDS];

static void *refused_thread(void *source) {
    EigsState *state = eigs_open();
    if (!state) abort();
    EigsValue *text = eigs_value_new_string(source);
    if (!text || eigs_set_global("source", text) != 0) abort();
    eigs_value_release(text);
    void *ballast = xmalloc(admitted() - 200000);
    for (int i = 0; i < FRONT_ENDS; i++) {
        /* The error names this code: none of the refused code has run. */
        char code[256];
        snprintf(code, sizeof code, "refusal is {\"kind\": \"ran\", \"file\": \"\"}\n"
                 "try:\n    %s\ncatch e:\n    refusal is e\n"
                 "refusal.kind + refusal.file == \"limit<embed>\"\n",
                 front_ends[i].call ? front_ends[i].call : "x is 0");
        reach(30 + 2 * i); wait_for(31 + 2 * i);
        eigs_number_pools_trim((EigsNumberPools){0, 0});
        size_t room = admitted();
        for (int round = 0; round < ROUNDS; round++) {
            if (!front_ends[i].call) {
                EigsValue *value = eigs_eval_string(source);
                const char *message = eigs_last_error_message();
                int ran = !message || strstr(message, "<embed>");
                refusals[i] += refused(value) && !ran;
                continue;
            }
            EigsValue *value = eigs_eval_string(code);
            refusals[i] += value && eigs_value_as_bool(value);
            if (value) eigs_value_release(value);
        }
        size_t after = admitted();
        left_behind[i] = room > after ? room - after : 0;
    }
    reach(30 + 2 * FRONT_ENDS);
    free(ballast);
    eigs_close(state);
    return NULL;
}

/* Bytecode that stays is ordinary storage. Published before it is known to
 * fit, it raises whichever thread looks before the refused code is freed. */
static void test_code_that_does_not_fit(void) {
    /* Takes about 0.9 MB to compile and keeps 460 KB, with 200 KB left. */
    char *source = assignments(1000);
    FILE *file = fopen("kept.eigs", "w");
    if (!file || fputs(source, file) < 0 || fclose(file) != 0) abort();
    EigsState *state = eigs_open();
    if (!state) abort();
    pthread_t thread;
    if (pthread_create(&thread, NULL, refused_thread, source) != 0) abort();
    wait_for(30);
    for (int i = 0; i < FRONT_ENDS; i++) {
        char what[128];
        reach(31 + 2 * i);
        int raised = raises_until(32 + 2 * i, 0);
        snprintf(what, sizeof what, "%s refuses code that does not fit (%d of %d)",
                 front_ends[i].name, refusals[i], ROUNDS);
        check(refusals[i] == ROUNDS, what);
        snprintf(what, sizeof what, "code refused by %s does not raise another thread", front_ends[i].name);
        check(!raised, what);
        /* Its 1000 number constants take 88 KB, also as boxes kept for reuse. */
        snprintf(what, sizeof what, "code refused by %s is gone (%zu bytes left)",
                 front_ends[i].name, left_behind[i]);
        check(left_behind[i] < 32768, what);
    }
    if (pthread_join(thread, NULL) != 0) abort();
    eigs_close(state);
    free(source);
}

/* ---- a block that is being resized ---- */

static int resizes;

static void *resizing_thread(void *state) {
    if (!eigs_thread_attach(state)) abort();
    size_t size = 3 * MIB;
    void *block = xmalloc(size);
    reach(50);
    for (; !at_step(51); __atomic_add_fetch(&resizes, 1, __ATOMIC_RELAXED))
        block = xrealloc(block, size ^= 65536);
    free(block);

    /* As a front end's, past every bound. */
    eigs_current->front_end_depth++;
    int unit = eigs_heap_unit_begin();
    size = 4 * LIMIT + LIMIT;
    block = xmalloc(size);
    reach(52);
    for (; !at_step(53); __atomic_add_fetch(&resizes, 1, __ATOMIC_RELAXED))
        block = xrealloc(block, size ^= 65536);
    free(block);
    eigs_heap_unit_end(&unit);
    eigs_current->front_end_depth--;
    eigs_thread_detach();
    return NULL;
}

/* Counts the calls between which the thread went on. A fixed number of attempts
 * can pass while a busy machine does not run it. */
static int resized_since(int *last) {
    int was = *last;
    *last = __atomic_load_n(&resizes, __ATOMIC_RELAXED);
    return *last != was;
}

/* Meanwhile its bytes are neither the old block nor the new one. */
static void test_resized_block(void) {
    EigsState *state = eigs_open();
    if (!state) abort();
    pthread_t thread;
    if (pthread_create(&thread, NULL, resizing_thread, state) != 0) abort();
    wait_for(50);
    int unit = eigs_heap_unit_begin(), published_beside = 0, last = 0;
    void *held = xmalloc(MIB + MIB / 2);
    for (int seen = 0; seen < 300 && !published_beside; seen += resized_since(&last))
        published_beside = eigs_heap_unit_publish(&unit);
    check(!published_beside, "a unit is not published beside a resized block that leaves no room");
    eigs_heap_unit_end(&unit);
    free(held);
    reach(51); wait_for(52);
    int admitted_beside = 0;
    for (int seen = 0; seen < 300 && !admitted_beside; seen += resized_since(&last))
        admitted_beside = !eigs_heap_exceeds_ex(8192, 1);
    check(!admitted_beside, "growth is not admitted past limit + 16 MiB beside a block that is being resized");
    reach(53);
    if (pthread_join(thread, NULL) != 0) abort();
    eigs_close(state);
}

/* ---- a replay from memory, and the hard bound ---- */

/* Between two processes: a recording leaves the assignment hooks armed. */
static struct {
    double result[3];
    int64_t scans[3], traffic[3];           /* requested since the last scan */
    int counts[3][3];                       /* that bring a collection by itself */
    size_t size;
    char tape[4 * MIB];
} *shared;

static void keep_tape(const char *line, size_t size, void *user) {
    (void)user;
    if (size > sizeof shared->tape - shared->size) abort();
    memcpy(shared->tape + shared->size, line, size);
    shared->size += size;
}

/* Fills the last 300 KB. A tape gives the calls before that an environment
 * each, which stays. The sum shows that the replay read the tape. */
static int capped_run(int replays) {
    EigsState *state = eigs_open();
    if (!state) return 2;
    if (!replays) eigs_set_trace_sink(keep_tape, NULL);
    else if (!eigs_set_replay_tape(shared->tape, shared->size, 1)) return 3;
    void *ballast = xmalloc(admitted() - 300000);
    EigsValue *value = eigs_eval_string(
        "define up(n) as:\n    return n + 1\n"
        "define down(n) as:\n    return n - 1\n"
        "define twice(n) as:\n    return n * 2\n"
        "define half(n) as:\n    return n * 0.5\n"
        "n is (up of 1) - (down of 3) + (twice of 1) - (half of 4)\n"
        "head is []\n"
        "try:\n    loop while true:\n"
        "        head is [head]\n        n is n + 1\n"
        "catch e:\n    head is null\n"
        "n + (random of null)\n");
    if (value) shared->result[replays] = eigs_value_as_num(value);
    int failed = !value || eigs_has_error();
    if (value) eigs_value_release(value);
    free(ballast);
    eigs_close(state);
    eigs_trace_shutdown();
    return failed;
}

/* The exit status of `job` in a process of its own. */
static int status_of(int (*job)(int), int argument) {
    int status = -1;
    pid_t child = fork();
    if (child == 0) exit(job(argument));
    if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

/* What a provider runs can reclaim, leave garbage, raise and handle errors, or
 * just allocate while the importer waits. Under a tape all of that is as
 * without one. A replay does not ask the provider, but the record says what it
 * did to the collector: the replay ends alike, and its next scan comes at the
 * same request. The first refusal of a process scans for cycles, and so does
 * one that follows 4 MiB of requests since the last scan. */
/* The answer is the module's, or tells the kind of the error: -5 for `limit`. */
#define IMPORTING(module, code) "answer is 0\ntry:\n    import " module "\n" code \
    "    answer is " module ".answer\ncatch e:\n    answer is 0 - (len of e.kind)\nanswer\n"
#define IN_A_HANDLER(code) "answer is 0\ntry:\n    made is byte_buffer of 5000000\ncatch e:\n" \
    "    import acting\n" code "    answer is acting.answer\nanswer\n"
/* 1 if the module is refused and 3 MB fit then, 2 if they do not. */
#define REFUSED(module) "answer is 0\ntry:\n    import " module "\ncatch e:\n    try:\n" \
    "        made is byte_buffer of 3000000\n        answer is 1\n    catch e:\n        answer is 2\nanswer\n"
#define FILES "load_file of \"file.eigs\"\nimport file\nimport package\ntry:\n    import absent\n" \
    "catch e:\n    load_file of \"file.eigs\"\n"
/* Beside those 2.5 MB, 3 MB do not fit. Nor does the text of `commented`. */
#define REQUEST(size) "    made is byte_buffer of " size "\n"
static const struct {
    const char *provider;
    void (*before)(void), (*action)(void);
    const char *source;
    double result, replayed;
    int64_t scans;
} imports[] = {
    {"returns a text", limit_and_cycles, NULL, IMPORTING("acting", REQUEST("3000000")), -5, -5, 1},
    {"returns a text beside files", NULL, NULL, FILES IMPORTING("acting", ""), 42, 42, 0},
    {"returns a text beside a list of lists", limit_and_shared, NULL, IMPORTING("vast", ""), -5, -5, 1},
    {"returns a text beside a thread", limit_and_cycles, NULL, "beside of 0\n"
     IMPORTING("acting", "    load_file of \"file.eigs\"\n    beside of 1\n"), 42, 42, 1},
    {"requests 2 MiB", limit_and_cycles, request_2_mib, IMPORTING("acting", REQUEST("3000000")), 42, 42, 2},
    {"meets the limit", limit_and_pinned, meet_limit, IMPORTING("commented", ""), 42, 42, 1},
    {"meets the limit beside cycles", limit_and_cycles, meet_limit, IMPORTING("acting", REQUEST("3000000")), -5, -5, 1},
    {"meets the limit often", limit_and_chain, meet_the_limit_often,
     IMPORTING("acting", REQUEST("3500000")), 42, 42, 1},
    {"meets the limit, then imports a module", limit_and_pinned, limit_and_import,
     IMPORTING("commented", ""), 42, 42, 1},
    {"meets the limit when a scan is due", limit_and_closures, request_and_limit,
     IMPORTING("commented", ""), 42, 42, 2},
    {"meets the limit in a state of its own", cycles_and_own_state, limit_in_own_state,
     IMPORTING("acting", REQUEST("3000000")), -5, -5, 1},
    {"releases many lists", limit_and_closures, drop_lists, IMPORTING("commented", ""), 42, 42, 1},
    {"runs sandboxed code", limit_and_cycles, run_sandboxed, IMPORTING("commented", ""), 42, 42, 1},
    {"runs sandboxed code beside closures", limit_and_closures, run_sandboxed,
     IMPORTING("acting", REQUEST("3000000")), -5, -5, 1},
    {"runs sandboxed code for a text that does not fit", limit_and_cycles, run_sandboxed, REFUSED("vast"), 1, 1, 1},
    {"meets the limit, then runs sandboxed code", keep_lists, meet_limit_and_run_sandboxed,
     IMPORTING("acting", ""), 42, 42, 1},
    {"meets the limit when a scan is due, then runs sandboxed code", limit_and_closures, scan_and_run_sandboxed,
     IMPORTING("acting", REQUEST("3000000")), 42, 42, 2},
    {"meets the limit beside lists of its own", NULL, meet_limit_beside_lists, IMPORTING("acting", ""), 42, 42, 1},
    {"runs before the first refusal", NULL, run_a_little,
     IMPORTING("acting", "    import cycles\n" REQUEST("3000000")), 42, 42, 1},
    {"runs a program with recorded inputs", NULL, read_inputs, IMPORTING("acting", ""), 42, 42, 0},
    {"passes the hard bound", meet_limit, request_14_mib, IMPORTING("acting", ""), -5, -5, 1},
    {"passes the hard bound and has no text", meet_limit, request_14_mib, IMPORTING("filed", ""), -5, -5, 1},
    {"meets the limit past the hard bound", limit_and_cycles, meet_the_limit_past_the_bound,
     REFUSED("acting"), 2, 2, 2},
    {"leaves an error and passes the hard bound", meet_limit, leave_an_error_past_the_bound,
     IMPORTING("acting", ""), -5, -5, 1},
    {"leaves an error with a text that does not fit", meet_limit, leave_an_error, IMPORTING("vast", ""), -5, -5, 1},
    /* A handler's room is for the program that raised. */
    {"meets the limit near it", nearly_fill, meet_limit, IMPORTING("acting", REQUEST("100000")), -5, -5, 1},
    {"enters a try while the importer handles an error", nearly_fill, run_a_try,
     IN_A_HANDLER(REQUEST("100000")), 42, 42, 1},
    /* The replay has no thread that the provider starts. */
    {"waits for another thread's request", limit_and_cycles, request_on_a_thread,
     IMPORTING("acting", REQUEST("3000000")), -5, -5, 1},
    {"meets the limit on a thread of its own", leave_cycles, limit_on_a_thread,
     IMPORTING("acting", REQUEST("3000000")), -5, 42, 1},
    /* Nor has it the garbage or the error. */
    {"leaves cycles beside a small module", meet_limit, leave_cycles, IMPORTING("acting", ""), 42, 42, 1},
    {"leaves cycles", meet_limit, leave_cycles, IMPORTING("commented", ""), -5, 42, 1},
    {"leaves an error", NULL, leave_an_error, IMPORTING("acting", ""), -14, 42, 0},
    {"leaves a `limit`", nearly_fill, leave_a_limit,
     "answer is 0\ntry:\n    import acting\ncatch e:\n" REQUEST("100000") "    answer is 1\nanswer\n", 1, 0, 1},
};
#define IMPORTS (int)(sizeof imports / sizeof *imports)
static int import_index;

static int importing_run(int mode) {
    run_mode = mode;
    EigsState *state = eigs_open();
    if (!state || eigs_register_function_live("beside", beside) != 0) return 2;
    if (mode == RECORDS) eigs_set_trace_sink(keep_tape, NULL);
    if (mode == REPLAYS && !eigs_set_replay_tape(shared->tape, shared->size, 1)) return 3;
    comment_text = comments();
    if (mode != REPLAYS) eigs_set_source_provider(provide, NULL);
    if (imports[import_index].before) imports[import_index].before();
    action = imports[import_index].action;
    EigsValue *value = eigs_eval_string(imports[import_index].source);
    shared->result[mode] = value ? eigs_value_as_num(value) : 0;
    eigs_heap_scan_state(&shared->scans[mode], &shared->traffic[mode]);
    shared->counts[mode][0] = g_gc_val_admissions;
    shared->counts[mode][1] = g_gc_val_threshold;
    shared->counts[mode][2] = g_gc_threshold;
    if (value) eigs_value_release(value);
    free(ballast);
    free(comment_text);
    free(vast_text);
    if (own) {
        if (!eigs_thread_switch(own)) abort();
        eigs_close(own);
        if (!eigs_thread_switch(state)) abort();
    }
    eigs_close(state);
    eigs_trace_shutdown();
    return !value;
}

static void test_import(int index) {
    static const char *const modes[MODES] = {"running", "recording", "replaying"};
    import_index = index;
    shared->size = 0;
    for (int mode = 0; mode < MODES; mode++) {
        int status = status_of(importing_run, mode);
        double result = mode == REPLAYS ? imports[index].replayed : imports[index].result;
        int differs = result != imports[index].result;
        /* What the provider's code keeps, such as names, the importer does not
         * request again: that takes a few KB in the replay. */
        int64_t moved = shared->traffic[mode] - shared->traffic[UNTAPED];
        int64_t kept = mode == REPLAYS && imports[index].action ? 4096 : 0;
        if (mode == REPLAYS && imports[index].action == request_on_a_thread) moved += MIB;
        const int *counts = shared->counts[mode], *before = shared->counts[UNTAPED];
        char what[300];
        snprintf(what, sizeof what, "%s an import whose provider %s (status %d, result %g, %lld scans, "
                 "the next one moved by %lld bytes, a collection at %d of %d or at %d for %d of %d or at %d)",
                 modes[mode], imports[index].provider, status, shared->result[mode],
                 (long long)shared->scans[mode], (long long)moved, counts[0], counts[1], counts[2],
                 before[0], before[1], before[2]);
        check(status == 0 && shared->scans[mode] == imports[index].scans &&
              shared->result[mode] == result &&
              (differs || (moved >= -kept && moved <= kept && !memcmp(counts, before, sizeof *shared->counts))),
              what);
    }
}

/* The same for a source that is compiled in a handler, and names an import. */
static int handled_run(int runs_code) {
    EigsState *state = eigs_open();
    if (!state) return 2;
    eigs_set_eval_observer_isolated(1);
    eigs_set_source_provider(provide, NULL);
    nearly_fill();
    action = runs_code ? run_a_try : NULL;
    EigsValue *value = eigs_eval_string("try:\n    made is byte_buffer of 5000000\ncatch e:\n"
                                        "    made is sandbox_run of [\"import acting\"]\n"
                                        "    made is byte_buffer of 100000\n1\n");
    int failed = !value;
    if (value) eigs_value_release(value);
    free(ballast);
    eigs_close(state);
    return failed || acting_calls != 1;
}

/* A request past limit + 16 MiB, while the importer compiles or when it runs. */
static int roomy_run(int call) {
    EigsState *state = eigs_open();
    if (!state) return 2;
    eigs_set_eval_observer_isolated(1);
    eigs_set_source_provider(provide, NULL);
    roomy_at = call;
    roomy_size = 24 * MIB;
    EigsValue *value = eigs_eval_string("import roomy\nroomy.answer\n");
    int failed = !value || eigs_value_as_num(value) != 42;
    if (value) eigs_value_release(value);
    eigs_close(state);
    return failed;
}

/* Past the hard bound no table of a collection fits, also not the first. */
static int declining_run(int unused) {
    (void)unused;
    EigsState *state = eigs_open();
    if (!state) return 2;
    leave_cycles();
    eigs_current->heap_lifted++;            /* as for a provider */
    void *kept = xmalloc(14 * MIB);         /* a scan is due */
    eigs_current->heap_lifted--;
    int refuses = vm_heap_exceeds_after_collect(0, 1);
    free(kept);
    free(xmalloc(5 * MIB));                 /* again */
    int reclaims = !vm_heap_exceeds_after_collect(3 * MIB, 1);
    eigs_close(state);
    return !refuses || !reclaims;
}

static void test_in_own_processes(void) {
    shared = mmap(NULL, sizeof *shared, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (shared == MAP_FAILED) abort();
    check(status_of(capped_run, 0) == 0, "an evaluation is recorded under a cap");
    check(status_of(capped_run, 1) == 0, "a tape in memory is replayed under a cap");
    check(shared->result[0] > 100 && shared->result[0] == shared->result[1],
          "a replay from memory reaches the limit where its recording did");
    write_source("file.eigs", 5000, "answer is 42");
    write_source("filed.eigs", 0, "answer is 42");
    if (mkdir("eigs_modules", 0777) != 0 || mkdir("eigs_modules/package", 0777) != 0) abort();
    write_source("eigs_modules/package/package.eigs", 5000, "answer is 42");
    FILE *manifest = fopen("eigs_modules/package/eigs.json", "w");
    if (!manifest || fputs("{\"name\": \"package\", \"requires\": {\"eigenscript\": \">=0.1.0\"}}\n", manifest) < 0 ||
        fclose(manifest) != 0) abort();
    for (int index = 0; index < IMPORTS; index++) test_import(index);
    munmap(shared, sizeof *shared);

    check(status_of(handled_run, 0) == 0, "a handler compiles a source that imports, near the limit");
    check(status_of(handled_run, 1) == 0, "also if the provider enters a try of its own");
    check(status_of(roomy_run, 1) == 0, "a source runs whose provider passes limit + 16 MiB while it compiles");
    check(status_of(roomy_run, 2) == 71, "a provider that passes limit + 16 MiB when the import runs ends the process");
    check(status_of(declining_run, 0) == 0, "a collection past the hard bound declines, and a later one reclaims");
}

int main(void) {
    /* A failure can end the process without a flush. */
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0 || setenv("EIGS_MAX_HEAP", "4194304", 1) != 0) return 2;
    test_in_own_processes();        /* before any thread starts: it forks */
    test_accounting();
    test_embedding();
    test_sandbox_budget();
    test_code_that_does_not_fit();
    test_resized_block();
    if (failures) return 1;
    printf("PASS: heap source units (%d checks)\n", checks);
    return 0;
}
