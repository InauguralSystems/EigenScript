/* #964: sandbox-only dictionary keys must not pin the thread intern table. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "eigs_embed.h"
#include "eigenscript.h"
#include "state.h"
#include "vm.h"

/* The builtin is intentionally exercised directly so the test can inspect
 * the owning EigsThread without adding a public/debug ABI hook. */
extern Value *builtin_sandbox_run(Value *arg);
extern size_t env_intern_debug_count(const char *prefix);

static void append_num(Value *list, double n) {
    list_append_owned(list, make_float(n));
}

static size_t intern_count(void) {
    return env_intern_debug_count(NULL);
}

static size_t sandbox_only_intern_count(void) {
    return env_intern_debug_count("sandbox-only-key-");
}

static Value *sandbox_descriptor(int key_number) {
    Value *code = make_list(20);
    append_num(code, OP_CONST);
    append_num(code, 2);
    append_num(code, 0);
    append_num(code, OP_GET_NAME);
    append_num(code, 0);
    append_num(code, 0);
    append_num(code, OP_CONST);
    append_num(code, 1);
    append_num(code, 0);
    append_num(code, OP_CALL);
    append_num(code, 1);
    append_num(code, 0);
    append_num(code, OP_ADD);
    append_num(code, OP_CONST);
    append_num(code, 3);
    append_num(code, 0);
    append_num(code, OP_DICT);
    append_num(code, 1);
    append_num(code, 0);
    append_num(code, OP_RETURN);

    Value *constants = make_list(5);
    list_append_owned(constants, make_str("str"));
    append_num(constants, key_number);
    list_append_owned(constants, make_str("sandbox-only-key-"));
    append_num(constants, 1);
    char unused[64];
    snprintf(unused, sizeof unused, "sandbox-descriptor-unused-%d", key_number);
    /* Descriptor construction interns every string constant, even when the
     * bytecode never reads it. Keep one fresh, unused attacker-controlled
     * string per run so the assertion covers the full intern table rather
     * than only the runtime-created dictionary-key prefix. */
    list_append_owned(constants, make_str(unused));

    Value *descriptor = make_list(3);
    append_num(descriptor, 1); /* EIGS_BYTECODE_ABI */
    list_append_owned(descriptor, code);
    list_append_owned(descriptor, constants);
    return descriptor;
}

static Value *sandbox_call(int key_number) {
    Value *arg = make_list(2);
    list_append_owned(arg, sandbox_descriptor(key_number));
    append_num(arg, 100000);
    Value *out = builtin_sandbox_run(arg);
    val_decref(arg);
    return out;
}

static Value *invalid_sandbox_call(void) {
    Value *descriptor = make_list(1);
    append_num(descriptor, 1); /* ABI only: missing code and constants. */
    Value *out = builtin_sandbox_run(descriptor);
    val_decref(descriptor);
    return out;
}

int main(void) {
    EigsState *state = eigs_open();
    assert(state != NULL);

    /* A joined worker leaves this state in atomic-refcount mode. Reproduce
     * that persistent condition directly: sandbox keys must still belong to
     * their dictionaries rather than entering the process-global table. */
    g_vm_multithreaded = 1;
    /* Warm the fixed allowlist and diagnostic-wrapper names that legitimately
     * acquire process lifetime in MT mode before measuring attacker keys. */
    Value *warm = sandbox_call(-1);
    assert(warm != NULL);
    val_decref(warm);
    gc_collect_cycles();
    const size_t baseline = intern_count();
    const size_t sandbox_baseline = sandbox_only_intern_count();
    const int table_users = eigs_current->intern_tbl->refcount;
    Value *escaped = NULL;
    char key[64];

    for (int i = 0; i < 128; i++) {
        snprintf(key, sizeof key, "sandbox-only-key-%d.0", i);
        Value *out = sandbox_call(i);
        assert(out != NULL);
        EigsView ok_view, result_view;
        Value *ok = dict_get_view(out, "ok", &ok_view);
        assert(ok && ok->type == VAL_BOOL && ok->data.boolean == 1);   /* #1637 */
        Value *result = dict_get_view(out, "result", &result_view);
        assert(result && result->type == VAL_DICT);
        if (i == 0) {
            val_incref(result);
            escaped = result;
        }
        val_decref(out);
    }
    gc_collect_cycles();

    const size_t sandbox_retained = intern_count() - baseline;
    const size_t sandbox_prefix_retained =
        sandbox_only_intern_count() - sandbox_baseline;
    snprintf(key, sizeof key, "sandbox-only-key-%d.0", 0);
    /* Check the escaped-result control before the retention assertion: a
     * mutant that restores the leak must still demonstrate that the returned
     * key remains readable through the run boundary. */
    EigsView escaped_view;
    Value *escaped_value = dict_get_view(escaped, key, &escaped_view);
    if (!escaped_value) {
        char *diagnostic = value_to_string(escaped);
        fprintf(stderr, "escaped result=%s expected-key=%s\n", diagnostic, key);
        free(diagnostic);
    }
    assert(escaped_value && escaped_value->type == VAL_FLOAT &&
           VAL_F64_RAW(escaped_value) == 1.0);
    fprintf(stderr,
            "sandbox intern growth: baseline=%zu retained=%zu sandbox_only=%zu\n",
            baseline, sandbox_retained, sandbox_prefix_retained);
    /* `sandbox_retained` is the TOTAL growth of this thread's names and of
     * those that dictionaries own. The prefix count remains diagnostic-only so
     * this gate cannot pass while another descriptor constant leaks under a
     * different name. The names of a run are in a table of its own, which holds
     * a reference to this thread's. */
    assert(sandbox_retained <= 8);
    assert(eigs_current->intern_tbl->refcount <= table_users + 8);

    val_decref(escaped);

    /* Mirror the last join (#1862), then drain the MT candidates before
     * parking a fresh cycle below an inflated adaptive threshold. */
    g_vm_multithreaded = 0;
    gc_flush_thread_roots();
    gc_collect_cycles();
    assert(g_gc_val_count == 0);
    g_gc_threshold = 777777;
    g_gc_val_threshold = 1000000;
    Value *cycle = make_list(1);
    list_append(cycle, cycle);
    val_decref(cycle);
    assert(g_gc_val_count > 0);

    /* Descriptor rejection is still a sandbox boundary: validation has
     * already isolated constants and may itself add more candidates. */
    Value *invalid_out = invalid_sandbox_call();
    assert(invalid_out != NULL);
    EigsView invalid_view;
    Value *invalid_ok = dict_get_view(invalid_out, "ok", &invalid_view);
    assert(invalid_ok && invalid_ok->type == VAL_BOOL &&
           invalid_ok->data.boolean == 0);   /* #1637: ok is a bool */
    val_decref(invalid_out);
    assert(g_gc_val_count == 0);
    /* Candidate-only boundary collection must not scan the unrelated captured
     * environment registry or perturb its independently adaptive threshold. */
    assert(g_gc_threshold == 777777);

    eigs_close(state);
    return 0;
}
