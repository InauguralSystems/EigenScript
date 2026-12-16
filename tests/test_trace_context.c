/* Ordinary source suspension and explicit session boundaries. Small fixed
 * tapes, one continuing worker, condition handshakes, no timing oracle. */
#include "eigenscript.h"
#include "eigs_embed.h"
#include "state.h"
#include "trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The current tape format, from trace.h, so a format bump cannot leave these
 * fixtures behind (#1816 moved v7 to v8). The refused row stays a literal old
 * version on purpose. */
#define TRACE_FORMAT_STR_(v) #v
#define TRACE_FORMAT_STR_X(v) TRACE_FORMAT_STR_(v)
#define TRACE_FORMAT_STR TRACE_FORMAT_STR_X(TRACE_FORMAT_VERSION)
#include <sys/wait.h>

static int passed, failed, total;
static void check(int ok, const char *name) {
    total++;
    if (ok) passed++; else failed++;
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
}
static double take(const char *name) {
    EigsValue *v = NULL;
    int got = eigs_replay_take(name, &v);
    double n = got && v && !eigs_has_error() ? eigs_value_as_num(v) : -999;
    eigs_value_release(v);
    return n;
}
static EigsValue *advance_callback(EigsValue *arg) {
    (void)arg;
    return eigs_value_new_num(eigs_replay_advance_session());
}

static const char file_tape[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 1 1 0 root -\nB 1 2 2 0 host 70656572\n"
    "N 1 peer=12\nN 0 root=11\nN 0 root=13\nE\n"
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 1 1 0 root -\nB 1 2 2 0 host 70656572\n"
    "N 0 root=21\nN 1 peer=22\nE\n";
static const char memory_tape[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 101 11 0 root -\nB 1 102 12 0 host 70656572\n"
    "N 1 peer=102\nN 0 root=101\nN 0 root=103\n"
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 101 11 0 root -\nN 0 root=201\n";
static const char replacement[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 201 21 0 root -\nB 1 202 22 0 host 70656572\n"
    "N 1 peer=302\nN 0 root=301\n";
static const char unknown[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 101 11 0 root -\nZ 0 whatever\n";
static const char torn[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 101 11 0 root -\nN 0 root=12";
static const char refused[] = "V 5 " EIGENSCRIPT_VERSION "\n";   /* #1637: v5 predates bool values */

/* #1637: a host-recorded name's record must be a kind it declared. A child
 * installs `tape` and takes `name`. Through the memory tape the refusal is
 * served as null, sets the state's error (`want` is echoed on stderr) and
 * the process goes on (#3004); the child exits 7 for that, 0 otherwise. */
static const char host_kind_tape[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 401 41 0 root -\nN 0 root=true\n";
static const char host_undeclared_tape[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 501 51 0 root -\nN 0 ghost=7\n";
static int child_refuses(const char *tape, size_t len, const char *name, const char *want) {
    int fds[2];
    if (pipe(fds) != 0) return 0;
    fflush(stdout); fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return 0; }
    if (pid == 0) {
        dup2(fds[1], 2); close(fds[0]); close(fds[1]);
        if (!eigs_set_replay_tape(tape, len, 1)) _exit(4);
        EigsValue *v = NULL;
        int served = eigs_replay_take(name, &v);
        _exit(served && v && eigs_value_type(v) == EIGS_TYPE_NULL && eigs_has_error() ? 7 : 0);
    }
    close(fds[1]);
    char buf[1024]; size_t got = 0; ssize_t r;
    while (got < sizeof buf - 1 && (r = read(fds[0], buf + got, sizeof buf - 1 - got)) > 0)
        got += (size_t)r;
    buf[got] = 0;
    close(fds[0]);
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 7 && strstr(buf, want) != NULL;
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int phase, completed, live_calls, live_bias, worker_error;
static double observed[2];
static char journal[4096];
static size_t used;
static int bad_sink;
static void sink(const char *s, size_t n, void *unused) {
    (void)unused;
    if (!n || s[n-1] != '\n' || memchr(s, '\n', n-1) || n >= sizeof(journal)-used) {
        bad_sink = 1;
        return;
    }
    memcpy(journal+used, s, n); used += n; journal[used] = 0;
}
static Value *continuing_worker(Value *arg) {
    (void)arg;
    for (int i = 0; i < 2; i++) {
        pthread_mutex_lock(&mu);
        while (phase < i) pthread_cond_wait(&cv, &mu);
        pthread_mutex_unlock(&mu);
        Value *v = NULL;
        if (!trace_replay_take("sample", &v)) {
            v = make_float(7 + i + live_bias);
            trace_nondet_value("sample", v);
            live_calls++;
        }
        observed[i] = eigs_value_as_num(v);
        val_decref(v);
        pthread_mutex_lock(&mu);
        worker_error |= g_has_error;
        completed = i + 1;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);
    }
    return make_float(observed[0]*10 + observed[1]);
}
static Value *start_worker(void) {
    phase = completed = worker_error = 0;
    Value *args = make_list(1), *fn = make_builtin(continuing_worker);
    list_append(args, fn); val_decref(fn);
    Value *handle = builtin_spawn(args); val_decref(args);
    if (!handle || handle->type != VAL_DICT || g_has_error) {
        fputs("trace context: ordinary worker setup failed\n", stderr);
        exit(2);
    }
    pthread_mutex_lock(&mu);
    while (completed < 1) pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
    return handle;
}
static double finish_worker(Value *handle) {
    pthread_mutex_lock(&mu);
    phase = 1; pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mu);
    Value *v = builtin_thread_join(handle);
    double n = eigs_value_as_num(v);
    val_decref(v); val_decref(handle);
    return n;
}

/* No pending N can block advancement. The first session's unclaimed
 * declaration must be checked before its association table is retired. */
static const char unclaimed[] =
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 1 1 0 root -\nB 1 2 2 0 host 70656572\nE\n"
    "V " TRACE_FORMAT_STR " " EIGENSCRIPT_VERSION " 00000000000000000000000000000001\n"
    "B 0 1 1 0 root -\nE\n";

int main(int argc, char **argv) {
    int strict = argc == 2 && !strcmp(argv[1], "--strict-advance");
    EigsState *root = eigs_open();
    if (!root) return 2;
    /* #1637: a host-recorded name declares its return kinds before replay. */
    const char *const host_names[] = {"root", "peer", "sample", "file_alias"};
    for (size_t i = 0; i < sizeof host_names / sizeof host_names[0]; i++)
        eigs_trace_declare_kind(host_names[i], EIGS_KIND(EIGS_TYPE_NUM));
    check(!eigs_replay_advance_session(), "advance without a source refuses");
    char path[] = "/tmp/eigs_trace_context_XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return 2;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(path); return 2; }
    const char *fixture = strict ? unclaimed : file_tape;
    int written = fwrite(fixture, 1, strlen(fixture), f) == strlen(fixture);
    int closed = fclose(f) == 0;
    if (!written || !closed) { unlink(path); return 2; }
    setenv("EIGS_REPLAY", path, 1);
    setenv("EIGS_REPLAY_STRICT", strict ? "1" : "0", 1);
    trace_init();
    unsetenv("EIGS_REPLAY"); unsetenv("EIGS_REPLAY_STRICT"); unlink(path);
    /* Bypass shutdown so its own strict check cannot satisfy this test. */
    if (strict) _exit(eigs_replay_advance_session() ? 0 : 2);
    check(take("root") == 11, "file root read queues preceding sibling value");
    EigsState *peer = eigs_state_new();
    if (!eigs_thread_switch(peer)) return 2;
    check(eigs_trace_bind_stream("peer"), "file peer binds without consuming its queued value");
    if (!eigs_thread_switch(root)) return 2;
    check(eigs_set_replay_tape(memory_tape, sizeof(memory_tape)-1, 1), "memory source suspends file");
    check(take("root") == 101, "memory uses its own namespace and pending queue");
    check(!eigs_set_replay_tape(refused, sizeof(refused)-1, 0) &&
          eigs_last_error_message() && strstr(eigs_last_error_message(), "tape format v5"),
          "refused replacement leaves memory source installed");
    eigs_clear_error();
    check(!eigs_set_replay_tape(unknown, sizeof(unknown)-1, 0) &&
          eigs_last_error_message() && strstr(eigs_last_error_message(), "unknown tape record"),
          "unknown journal kind refused at install");
    eigs_clear_error();
    check(!eigs_set_replay_tape(torn, sizeof(torn)-1, 0) &&
          eigs_last_error_message() && strstr(eigs_last_error_message(), "torn last record"),
          "torn journal value refused at install");
    eigs_clear_error();
    check(take("root") == 103, "refusal preserves current memory cursor");
    check(!eigs_replay_advance_session(), "advance refuses queued sibling outcome");
    if (!eigs_thread_switch(peer)) return 2;
    check(take("peer") == 102, "sibling retains its queued memory outcome after refusal");
    if (!eigs_thread_switch(root)) return 2;
    eigs_register_function_live("advance_probe", advance_callback);
    EigsValue *probe = eigs_eval_string("advance_probe of []");
    check(probe && eigs_value_as_num(probe) == 0, "advance inside ordinary evaluation refuses");
    eigs_value_release(probe);
    check(eigs_replay_advance_session(), "quiescent host explicitly advances memory session");
    check(take("root") == 201, "continuing root resolves next-session lifetime");
    check(!eigs_replay_advance_session(), "memory EOF refuses advance");
    check(eigs_set_replay_tape(NULL, 0, 0), "clear restores suspended file context");
    /* Different name intentionally exercises restored FILE strict=0 after
     * memory strict=1; only this expected ordinary warning is emitted. */
    check(take("file_alias") == 13, "file cursor and lenient strictness both resume");
    check(!eigs_replay_advance_session(), "file's older sibling value still blocks advance");
    check(take("root") == -999 && eigs_has_error(), "ordinary take cannot borrow next V value");
    eigs_clear_error();
    if (!eigs_thread_switch(peer)) return 2;
    check(take("peer") == 12, "file's original pending sibling value survives memory source");
    if (!eigs_thread_switch(root)) return 2;
    check(eigs_replay_advance_session(), "file advances only after sibling consumption");
    check(take("root") == 21, "file root resumes at explicit next namespace");
    if (!eigs_thread_switch(peer)) return 2;
    check(take("peer") == 22, "continuing keyed peer resolves next namespace");
    if (!eigs_thread_switch(root)) return 2;
    check(!eigs_replay_advance_session(), "file EOF does not invent a session");
    check(eigs_set_replay_tape(memory_tape, sizeof(memory_tape)-1, 1), "fresh memory context installs independently");
    check(take("root") == 101, "fresh memory source restarts only its own cursor");
    check(eigs_set_replay_tape(replacement, sizeof(replacement)-1, 1), "valid replacement publishes new memory context");
    if (!eigs_thread_switch(peer)) return 2;
    check(take("peer") == 302, "replacement cannot serve discarded memory sibling value");
    if (!eigs_thread_switch(root)) return 2;
    check(take("root") == 301, "replacement root uses its own recorded namespace");
    check(eigs_set_replay_tape(NULL, 0, 0), "second clear restores same suspended file EOF");
    check(!eigs_replay_advance_session(), "resumed file remains exhausted");
    trace_shutdown();
    check(!g_replay_enabled, "shutdown releases both replay contexts");

    eigs_set_trace_sink(sink, NULL);
    Value *handle = start_worker();
    check(observed[0] == 7 && !worker_error, "recording child finishes first session before boundary");
    eigs_set_trace_sink(sink, NULL);
    check(finish_worker(handle) == 78 && !worker_error, "same child records second session after host boundary");
    eigs_set_trace_sink(NULL, NULL);
    check(live_calls == 2 && !bad_sink, "two bounded live outcomes and complete journal records");
    check(eigs_set_replay_tape(journal, used, 1), "two-session child journal installs");
    live_bias = 100;
    handle = start_worker();
    check(observed[0] == 7 && !worker_error, "replay child serves first causal lifetime");
    check(eigs_replay_advance_session(), "parked child permits explicit quiescent advance");
    check(finish_worker(handle) == 78 && !worker_error, "same causal child resolves after namespace reset");
    check(live_calls == 2, "continuing child never consults changed live source");
    check(!eigs_replay_advance_session(), "child journal ends after its declared sessions");
    check(eigs_set_replay_tape(NULL, 0, 0), "memory clear disables replay when no file remains");
    check(!g_replay_enabled, "final memory source is fully released");
    check(child_refuses(host_kind_tape, sizeof(host_kind_tape)-1, "root",
                        "root returns a num, the tape holds a bool; refusing to replay"),
          "a declared host name refuses a record of another kind (served null)");
    check(child_refuses(host_undeclared_tape, sizeof(host_undeclared_tape)-1, "ghost",
                        "ghost has no declared return kind"),
          "an undeclared host name is refused at replay (served null)");
    check(!eigs_trace_declare_kind("random", EIGS_KIND(EIGS_TYPE_BOOL)) &&
          !eigs_trace_declare_kind("", EIGS_KIND(EIGS_TYPE_NUM)) &&
          !eigs_trace_declare_kind("fnval", EIGS_KIND(EIGS_TYPE_FN)) &&
          !eigs_trace_declare_kind("nokind", 0),
          "a runtime name, an empty name, a FN kind and no kind are refused");

    /* #1758 v9: unlike the bridge builtins, a host can supply actual int
     * N values now. Exercise the production writer AND parser, with values
     * whose low bits would be lost by a double intermediate. */
    used = 0; journal[0] = 0; bad_sink = 0;
    eigs_set_trace_sink(sink, NULL);
    Value *numbers[] = {make_int(3), make_int(INT64_C(9007199254740993)),
                        make_int(INT64_MIN), make_int(INT64_MAX),
                        make_float(3.0), make_float(-0.0)};
    for (size_t i = 0; i < sizeof numbers / sizeof numbers[0]; i++) {
        trace_nondet_value("sample", numbers[i]);
        val_decref(numbers[i]);
    }
    eigs_set_trace_sink(NULL, NULL);
    check(!bad_sink && strstr(journal, " sample=9007199254740993\n") &&
          strstr(journal, " sample=-9223372036854775808\n") &&
          strstr(journal, " sample=9223372036854775807\n") &&
          strstr(journal, " sample=3.0\n") && strstr(journal, " sample=-0.0\n"),
          "v9 writer spells exact int digits and marks integral floats");
    check(eigs_set_replay_tape(journal, used, 1), "v9 numeric-kind journal installs");
    const int64_t exact[] = {3, INT64_C(9007199254740993), INT64_MIN, INT64_MAX};
    for (size_t i = 0; i < sizeof exact / sizeof exact[0]; i++) {
        EigsValue *v = NULL;
        int got = eigs_replay_take("sample", &v);
        check(got && v && v->type == VAL_INT && VAL_I64_RAW(v) == exact[i],
              "v9 int replay retains exact kind and int64 payload");
        eigs_value_release(v);
    }
    for (int i = 0; i < 2; i++) {
        EigsValue *v = NULL;
        int got = eigs_replay_take("sample", &v);
        check(got && v && v->type == VAL_FLOAT &&
              VAL_F64_RAW(v) == (i ? -0.0 : 3.0) &&
              (!!signbit(VAL_F64_RAW(v)) == i),
              "v9 float replay retains kind and signed zero");
        eigs_value_release(v);
    }
    check(eigs_set_replay_tape(NULL, 0, 0), "v9 numeric-kind replay releases its source");
    if (!eigs_thread_switch(peer)) return 2;
    eigs_thread_detach(); eigs_state_destroy(peer);
    if (!eigs_thread_switch(root)) return 2;
    eigs_close(root);
    printf("trace context: %d passed, %d failed (55 declared)\n", passed, failed);
    return failed || total != 55;
}
