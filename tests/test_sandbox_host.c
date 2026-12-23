/* What a sandbox run shares with its host. Sandboxed code calls a host function
 * that is registered under an allowed name (`print`). What it gives the host,
 * and what the host makes meanwhile, must stay usable after the run, and leave
 * nothing once the host drops it. Text that only names a module asks the host's
 * source provider for nothing. */
#include <stdio.h>
#include <string.h>

#include "eigs_embed.h"
#include "eigenscript.h"
#include "trace.h"

extern size_t env_intern_debug_count(const char *prefix);

static int checks, failed;
static void check(const char *label, const char *what, int ok) {
    checks++;
    if (!ok) failed++;
    printf("%s: %s: %s\n", ok ? "PASS" : "FAIL", label, what);
}

/* The number that a program gives, or -1. */
static double eval(const char *source) {
    EigsValue *v = eigs_eval_string(source);
    double n = v && !eigs_has_error() && eigs_value_type(v) == EIGS_TYPE_NUM ? eigs_value_as_num(v) : -1;
    if (eigs_has_error()) printf("  %s\n", eigs_last_error_message());
    eigs_clear_error();
    if (v) eigs_value_release(v);
    return n;
}

static void set(const char *name, EigsValue *owned) {
    eigs_set_global(name, owned);
    eigs_value_release(owned);
}

/* `print` for sandboxed code: the host runs a string as a program, and calls its
 * own function `host` with anything else. */
static EigsValue *host_print(EigsValue *arg) {
    const char *program = eigs_value_as_string(arg);
    if (!program) eigs_set_global("got", arg);
    EigsValue *v = eigs_eval_string(program ? program : "host of got\n");
    return v ? v : eigs_value_new_null();
}

/* What stops a sandbox run of `guest`, or "". Its result stays in `r`. */
static const char *run(const char *guest) {
    static char error[256];
    set("guest", eigs_value_new_string(guest));
    eval("r is sandbox_run of [guest, 1000, 1200000, 20000]\nerror is \"\"\n"
         "if not r.ok:\n    error is r.error.message\n0\n");
    EigsValue *v = eigs_get_global("error");
    const char *text = v ? eigs_value_as_string(v) : NULL;
    snprintf(error, sizeof error, "%s", text ? text : "no message");
    if (v) eigs_value_release(v);
    return error;
}
static int runs(const char *guest) {
    const char *error = run(guest);
    if (*error) printf("  %s\n", error);
    return !*error;
}

/* What the host dropped is gone, also what only a collection finds. Then only
 * what the test itself uses holds the thread's names, also through the names of
 * a run. */
static int names_held(void) {
    eval("host is 0\nheld is 0\nr is 0\n0\n");
    set("got", eigs_value_new_null());
    gc_collect_cycles();
    return eigs_current->intern_tbl->refcount;
}

/* `#` is the number of the row, so that none finds the names of another. */
static const char *numbered(const char *text, size_t row) {
    static char out[1024];
    size_t n = 0;
    for (; *text && n < sizeof out - 8; text++)
        n += (size_t)snprintf(out + n, sizeof out - n, *text == '#' ? "%c%zu" : "%c", *text == '#' ? '_' : *text, row);
    out[n] = 0;
    return out;
}

#define KEEP "define host(x) as:\n    held is x\n"
#define F "((guest_x) => guest_x.field# + guest_step)"
#define USE " of {\"field#\": 41}\n"
static const struct { const char *label, *host, *guest, *after; } rows[] = {
    {"a function", KEEP, "print of " F, "held" USE},
    {"a function from a run that fails", KEEP, "print of " F "\nthrow of \"stop\"", "held" USE},
    {"a function in a dictionary", KEEP, "print of {\"guest_f\": " F "}", "held.guest_f" USE},
    {"a function that a list gets later", KEEP,
     "guest_list is []\nprint of guest_list\nappend of [guest_list, " F "]", "held[0]" USE},
    {"a function through another builtin", KEEP, "dispatch of [[print], 0, " F "]", "held" USE},
    {"a function that a list of the host gets", "held is []\ndefine host(x) as:\n    return held\n",
     "append of [print of 0, " F "]", "held[0]" USE},
    {"a function that a value thrown by the host gets",
     "held is {\"kind\": \"refused\"}\ndefine host(x) as:\n    throw of held\n",
     "try:\n    print of 0\ncatch guest_e:\n    guest_e.guest_f is " F, "held.guest_f" USE},
    {"a function that a builtin from the host gets",
     "define host(x) as:\n    if x == 0:\n        return task_spawn\n    held is x\n",
     "guest_spawn is print of 0\nprint of (guest_spawn of [" F ", {\"field#\": 41}])",
     "answer is task_join of held\ntask_detach of held\nanswer\n"},
    {"a function, before the host runs another sandbox",
     "define host(x) as:\n    if (type of x) == \"fn\":\n        held is x\n    return (host_text) => sandbox_run of host_text\n",
     "guest_sandbox is print of " F "\nguest_sandbox of \"print of [1, 2]\"", "held" USE},
    {"a function from a sandbox in a sandbox",
     "define host(x) as:\n    if (type of x) == \"fn\":\n        held is x\n    else:\n"
     "        sandbox_run of \"guest_step is 1\\nprint of ((guest_y) => guest_y.field# + guest_step)\"\n",
     "print of 0", "held" USE},
    {"a function of the host", "define host(x) as:\n    held is (host_x) => host_x.field# + x\n",
     "host_x is 1\nprint of host_x", "held" USE},
    {"a program that the host runs", "",
     "host_new is 1\nprint of \"define host_new(host_y) as:\\n    return host_y.field# + 1\\nheld is host_new\\nhost_new is 0\\n\"",
     "held" USE},
};

static int provider_calls;
static const char *provider(const char *name, void *userdata) {
    (void)userdata;
    provider_calls++;
    if (strcmp(name, "guest_module") != 0) return NULL;
    /* Its own program is longer than the work that the sandbox run may do. */
    static char text[64];
    snprintf(text, sizeof text, "answer is %d\n",
             (int)eval("provider_total is 0\nfor provider_i in range of 5000:\n"
                       "    provider_total is provider_total + 1\nprovider_total\n"));
    return text;
}

static EigsValue *host_sets(EigsValue *name) {
    EigsValue *one = eigs_value_new_num(1);
    eigs_set_global(eigs_value_as_string(name), one);
    return one;
}

int main(void) {
    char text[1024];
    EigsState *st = eigs_open();
    if (!st || eigs_register_function("print", host_print) != 0 ||
        eigs_register_function("host_sets", host_sets) != 0) return 2;
    eval("host_new is 0\nerror is \"\"\n0\n");
    int held = names_held();

    for (size_t i = 0; i < sizeof rows / sizeof *rows; i++) {
        eval(numbered(rows[i].host, i));
        snprintf(text, sizeof text, "guest_step is 1\n%s\n0\n", rows[i].guest);
        const char *error = run(numbered(text, i));
        int ok = !strcmp(error, strstr(rows[i].guest, "stop") ? "stop" : "");
        if (!ok) printf("  %s\n", error);
        for (int j = 0; j < 300; j++) {      /* reuse the memory of freed names */
            snprintf(text, sizeof text, "x#%03d is %d\n0\n", j, j);
            eval(numbered(text, i));
        }
        check(rows[i].label, "works after the run", ok && eval(numbered(rows[i].after, i)) == 42);
        check(rows[i].label, "leaves nothing", names_held() == held);
    }

    /* Dictionary keys that sandboxed code makes while the host calls it. */
    eval("define host(x) as:\n    held is x of 0\n");
    check("keys that a function makes while the host calls it", "stay with the dictionary",
          runs("define f(x) as:\n    d is {}\n    for i in range of 100:\n        d[f\"made_{i}\"] is i\n"
               "    return d\nprint of f\n0\n") &&
          eval("len of (keys of held)\n") == 100 && env_intern_debug_count("made_") == 100);
    check("keys that a function makes while the host calls it", "leave nothing",
          names_held() == held && env_intern_debug_count("made_") == 0);

    check("a descriptor that is refused", "leaves nothing",
          eval("r is sandbox_run of [[1, [0], [\"guest_constant\"], [0]]]\nr.error.line\n") == 0 &&
          names_held() == held && env_intern_debug_count("guest_constant") == 1);

    /* What the host has for longer keeps no names of a run: the scope of a call,
     * which is kept for the next one, those of its globals, of builtins and of a
     * module, and a dictionary that gets a key in a sandbox in a sandbox. */
    eigs_set_source_provider(provider, NULL);
    eval("import guest_module\nhost_dict is {}\n"
         "define host_loop(x) as:\n    local i is 0\n    loop while i < 3:\n        i is i + 1\n"
         "    return (y) => i + y\ndefine host_plain(i) as:\n    return (y) => i + y\nhost_kept is host_plain of 3\n"
         "define host_eval(x) as:\n    eval of \"host_local is 1\"\n    return x\n0\n");
    eigs_set_source_provider(NULL, NULL);
    static const struct { const char *label, *host, *guest, *after; } stay[] = {
        {"calls of host functions with a loop and with eval",
         "define host(x) as:\n    host_kept is host_loop of (host_eval of x)\n    return x\n", "print of %d\n0\n",
         "host_kept of 0\n"},
        {"globals of the host", "", "print of \"host_global_%d is 1\"\n0\n",
         "host_global_0 + host_global_1 + host_global_2\n"},
        {"globals that the host sets in C", "",
         "host_set_%d is 1\nprint of \"host_sets of \\\"host_set_%d\\\"\"\n0\n",
         "host_set_0 + host_set_1 + host_set_2\n"},
        {"a module of the host", "define host(x) as:\n    return guest_module\n",
         "guest_m is print of 0\nguest_m.member_%d is 1\n0\n",
         "guest_module.member_0 + guest_module.member_1 + guest_module.member_2\n"},
        {"a dictionary in a sandbox in a sandbox", "",
         "host_key_%d is 1\nprint of \"sandbox_run of \\\"print of \\\\\\\"host_dict.host_key_%d is 1\\\\\\\"\\\"\"\n0\n",
         "len of (keys of host_dict)\n"},
    };
    for (size_t i = 0; i < sizeof stay / sizeof *stay; i++) {
        int ok = 1;
        held = names_held();
        for (int j = 0; j < 3; j++) {
            eval(stay[i].host);
            snprintf(text, sizeof text, stay[i].guest, j, j);
            ok &= runs(text);
        }
        check(stay[i].label, "keep no names of a run", ok && names_held() == held && eval(stay[i].after) == 3);
    }

    /* The history of a name outlives the function that assigned it. */
    trace_arm_history_all();
    eval(KEEP);
    runs("define f(x) as:\n    guest_total is x\n    return x\nguest_total is 0\nprint of f\n0\n");
    eval("held of 41\nheld of 42\n0\n");
    names_held();
    check("a name that a function assigned after the run", "keeps its history",
          eval("guest_total is 43\nprev of guest_total\n") == 42);

    /* A global with a new name keeps it, though it was made during a run. */
    runs("host_new_global is 1\nprint of \"host_new_global is 42\"\n0\n");
    check("a global that the host makes", "works after the run", eval("host_new_global\n") == 42);

    /* Sandboxed text can import nothing, so the provider is not asked for what
     * it names. The importer below is then the first to ask. */
    eigs_close(st);
    st = eigs_open();
    if (!st) return 2;
    provider_calls = 0;
    eigs_set_eval_observer_isolated(1);
    eigs_set_source_provider(provider, NULL);
    check("text that names a module", "does not ask the provider",
          eval("r is sandbox_run of [\"define f() as:\\n    import guest_module\\n    return guest_module.answer\\n42\\n\", 1000, 1200000, 2000]\nr.result\n") == 42 &&
          provider_calls == 0);
    check("an import", "asks it, and it answers in full",
          eval("import guest_module\nguest_module.answer\n") == 5000 && provider_calls > 0);
    eigs_set_source_provider(NULL, NULL);
    eigs_close(st);

    printf("sandbox host: %d checks, %d failed\n", checks, failed);
    fflush(stdout);
    return failed ? 1 : 0;
}
