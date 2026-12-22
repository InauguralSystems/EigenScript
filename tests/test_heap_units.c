/* #3182: what a thread's open source unit holds is left out of the heap checks
 * on every other thread, and counts on its own. One host thread opens a unit
 * that holds the process far past the limit while the other asks each check,
 * then the same bytes are asked about as ordinary storage. The second part
 * drives the embedding front end, which opens a unit for each evaluation, and
 * a source provider that runs code itself. The third compiles code that does
 * not fit, with every front end that runs code. It writes its source files to
 * the current directory. */
#include "eigenscript.h"
#include "eigs_embed.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    reach(7); wait_for(8);
    held = xmalloc(5 * MIB);
    reach(9); wait_for(10);
    free(held);
    admits += !eigs_heap_past_stop(5 * MIB);
    eigs_heap_unit_end(&unit);
    reach(11); wait_for(12);
    eigs_thread_detach();
    return NULL;
}

static void test_accounting(void) {
    EigsState *state = eigs_open();
    if (!state) abort();
    size_t whole = admitted();
    check(whole > LIMIT / 2 && whole < LIMIT, "an idle state admits most of the limit");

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
    check(!eigs_current->heap_recovery, "a unit does not keep another thread's recovery room open");
    free(small);
    check(eigs_heap_exceeds_ex(LIMIT, 1), "a thread's own growth is still held to the limit");
    check(eigs_heap_exceeds_ex(3 * MIB + MIB / 2, 1),
          "one large request must fit the process within limit + 16 MiB");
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
    int unit = eigs_heap_unit_begin();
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
    reach(10); wait_for(11);
    check(!eigs_heap_past_stop(5 * MIB), "a copy that was not made is given back when its unit ends");
    check(admits == 2, "a source is admitted to an idle process");
    eigs_heap_unit_end(&unit);
    reach(12);
    if (pthread_join(thread, NULL) != 0) abort();
    check(admitted() + 65536 > whole && admitted() <= whole, "the whole budget is back");
    eigs_close(state);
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

/* An evaluation the heap cap refused: NULL, and the host can tell why. */
static int refused(EigsValue *value) {
    const char *kind = eigs_has_error() ? eigs_last_error_kind() : NULL;
    int limit = !value && kind && strcmp(kind, "limit") == 0;
    if (value) eigs_value_release(value);
    eigs_clear_error();
    return limit;
}

/* ---- the embedding front end ---- */

static int run_exceeds = -1, provided, evaluations, file_runs, file_makes_room, file_refused;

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

/* A provider may run code to make a module's text. */
static const char *provide(const char *name, void *unused) {
    (void)unused;
    if (strcmp(name, "served") != 0) return NULL;
    EigsValue *made = eigs_eval_string("made is buffer of 393216\n1\n");
    if (made) eigs_value_release(made);
    reach(16); wait_for(17);
    return "answer is 42\n";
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
    reach(20);
    EigsValue *value = eigs_eval_file("fits.eigs");
    file_runs = value && !eigs_has_error();
    if (value) eigs_value_release(value);
    /* 2.5 MB of cycles, beside which the text and the bytecode's copy of it
     * do not fit. */
    value = eigs_eval_string("define leave(n) as:\n"
                             "    loop while n > 0:\n"
                             "        local ring is {\"pad\": buffer of 32768}\n"
                             "        ring.self is ring\n"
                             "        n is n - 1\n"
                             "    return n\n"
                             "leave of 10\n");
    if (!value) abort();
    eigs_value_release(value);
    value = eigs_eval_file("fits.eigs");
    file_makes_room = value && !eigs_has_error();
    if (value) eigs_value_release(value);
    /* Read whole, this one would end the process (71). */
    file_refused = refused(eigs_eval_file("large.eigs"));
    eigs_close(state);
    return NULL;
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
    if (pthread_join(thread, NULL) != 0) abort();
    check(provided, "a module whose provider runs code is imported");
    /* With either kept until the evaluation returned, its code would not fit. */
    check(evaluations == 10, "an evaluation's tokens and tree are gone before it runs");
    check(file_runs, "a file's text is gone before its code runs");
    check(file_makes_room, "released values are reclaimed before a file is refused");
    check(file_refused, "a file past the stop level is refused before it is read");
    eigs_close(state);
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
    }
    reach(30 + 2 * FRONT_ENDS);
    free(ballast);
    eigs_close(state);
    return NULL;
}

/* Bytecode that stays is ordinary storage. Published before it is known to
 * fit, it raises whichever thread looks before the refused code is freed. */
static void test_code_that_does_not_fit(void) {
    /* Takes about 0.9 MB to compile and keeps 370 KB, with 200 KB left. */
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
    }
    if (pthread_join(thread, NULL) != 0) abort();
    eigs_close(state);
    free(source);
}

int main(void) {
    /* A failure can end the process without a flush. */
    if (setvbuf(stdout, NULL, _IOLBF, 0) != 0 || setenv("EIGS_MAX_HEAP", "4194304", 1) != 0) return 2;
    test_accounting();
    test_embedding();
    test_code_that_does_not_fit();
    if (failures) return 1;
    printf("PASS: heap source units (%d checks)\n", checks);
    return 0;
}
