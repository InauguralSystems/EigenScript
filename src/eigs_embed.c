/*
 * eigs_embed.c — Phase 10 embedding API implementation.
 *
 * Thin wrappers over the internal runtime: most calls forward to
 * make_*, env_*, tokenize/parse/compile/vm_execute already exposed by
 * eigenscript.h / vm.h / state.h. The point is the *contract* — opaque
 * types, ref-count-clean ownership rules, error retrieval that matches
 * the multi-state model — not new behavior.
 */
#include "eigenscript.h"
#include "fsutil.h"
#include "state.h"
#include "vm.h"
#include "trace.h"
#include "eigs_embed.h"
#include "ext_register.h"
#include "builtins_internal.h"
#include <stdarg.h>
#include <fenv.h>
#if defined(__x86_64__)
#include <xmmintrin.h>
#endif

/* Every public boundary owns the environment it observes.  In particular, a
 * reentrant call from a callback must not inherit a mode selected temporarily
 * by that callback. */
typedef struct {
    fenv_t env;
    int swapped;
} EmbedFenv;

static int embed_fenv_is_default(void) {
#if defined(__x86_64__)
    unsigned short cw, sw;
    __asm__ volatile ("fnstcw %0" : "=m" (cw));
    __asm__ volatile ("fnstsw %0" : "=am" (sw));
    return _mm_getcsr() == 0x1f80u && cw == 0x037fu && (sw & 0x3fu) == 0;
#elif defined(__aarch64__)
    unsigned long fpcr, fpsr;
    __asm__ volatile ("mrs %0, fpcr" : "=r" (fpcr));
    __asm__ volatile ("mrs %0, fpsr" : "=r" (fpsr));
    return fpcr == 0 && fpsr == 0;
#else
    return 0;
#endif
}

static void embed_fenv_enter(EmbedFenv *state) {
    state->swapped = !embed_fenv_is_default();
    if (state->swapped) {
        fegetenv(&state->env);
        fesetenv(FE_DFL_ENV);
    }
}

static void embed_fenv_leave(EmbedFenv *state) {
    if (state->swapped)
        fesetenv(&state->env);
    else
        /* The fast-path entry proved that every exception flag was clear. */
        feclearexcept(FE_ALL_EXCEPT);
}

/* ---- Lifecycle ---------------------------------------------------- */

int eigs_state_init_runtime(EigsState *st) {
    int result = -1;
    EmbedFenv fenv;
    embed_fenv_enter(&fenv);
    if (!st) goto out;
    if (!eigs_current || eigs_current->state != st) goto out;
    if (g_global_env) { result = 0; goto out; }
    if (!eigs_global_env_create()) goto out;   /* + builtin layer (#1388) */
    /* #1038: a module compiled later cannot classify the surrounding native
     * host. Pin default embedding open; only the explicit eval opt-in may
     * renew permission for a compile verdict. CLI state setup is separate. */
    eigs_obs_enable_runtime();
    result = 0;
out:
    embed_fenv_leave(&fenv);
    return result;
}

EigsState *eigs_open(void) {
    EmbedFenv fenv;
    embed_fenv_enter(&fenv);
    EigsState *st = eigs_state_new();
    if (!st) goto out;
    if (!eigs_thread_attach(st)) {
        eigs_state_destroy(st);
        st = NULL;
        goto out;
    }
    if (eigs_state_init_runtime(st) != 0) {
        eigs_thread_detach();
        eigs_state_destroy(st);
        st = NULL;
        goto out;
    }
out:
    embed_fenv_leave(&fenv);
    return st;
}

int eigs_state_set_max_call_depth(EigsState *st, int depth) {
    if (!st || depth < 1 || depth > VM_FRAMES_MAX || st->obs_exec_started) return 0;
    st->max_call_depth = depth;
    return 1;
}

void eigs_state_set_strict(EigsState *st, int enabled) {
    if (st) {
        st->strict_arithmetic = enabled != 0;
    }
}

void eigs_state_set_strict_arithmetic(EigsState *st, int enabled) {
    if (st) st->strict_arithmetic = enabled != 0;
}

void eigs_close(EigsState *st) {
    EmbedFenv fenv;
    embed_fenv_enter(&fenv);
    if (!st) goto out;
    /* Mirror main.c's teardown order. #301: drain the handle table FIRST — reap
     * any spawned workers (join after closing channels, #303) and free channels.
     * This is also the only place st->multithreaded is cleared back to 0; skip
     * it and gc_collect_at_exit below bails (g_vm_multithreaded), silently
     * collecting nothing, AND channels/threads leak, AND a still-running worker
     * can UAF the env/state we free next. Then: this thread's prev-table (its
     * slots hold refs whose death can touch the env), collect cycles, drop the
     * creator ref.
     *
     * #1143: the process tape is NOT this state's to shut unless this is the
     * last live EigsState. A sibling state still recording would otherwise
     * keep evaluating and emit nothing, with no error. The process owner
     * who wants the tape closed while states remain calls eigs_trace_shutdown. */
    /* Decide-and-decrement is one step under g_attached_lock: the closer
     * that takes the count to zero shuts the tape. Two concurrent closes
     * both reading count==2 used to leave the tape open with zero states. */
    int last_state = eigs_process_state_release(st);
    if (eigs_current && eigs_current->state == st) {
        handle_table_drain(st);
        /* A host may close immediately after a failed eval. Drop the
         * owned payload before collection, just as the CLI does. */
        eigs_clear_error_value();
        if (g_global_env) {
            Env *global = g_global_env;
            /* trace_shutdown includes this attachment's prev-table drain, but
             * it is process-wide and therefore reserved for the last state.
             * A non-last close still has to drop its own trace-held refs
             * before cycle collection: imported module namespaces and their
             * exported functions can both be retained there, making their
             * otherwise-unreachable cycle look externally rooted (#1608). */
            if (last_state) trace_shutdown();
            else trace_thread_release();
            gc_collect_at_exit(global);
            env_decref(global);
            g_global_env = NULL;
        }
    } else if (last_state) {
        trace_shutdown();
    }
    eigs_thread_detach();
    eigs_state_destroy_released(st);
out:
    embed_fenv_leave(&fenv);
}

void eigs_trace_shutdown(void) {
    trace_shutdown();
}

/* ---- Eval --------------------------------------------------------- */

void eigs_set_eval_observer_isolated(int enabled) {
    if (eigs_current)
        eigs_current->state->eval_observer_isolated = enabled != 0;
}

/* Missing-history evidence: a unit that executed while recording was off has
 * assignments no later reader can reconstruct. The flag is sticky and the
 * store is idempotent, so it is safe to record at both the end of the unit
 * (#1114: truthful for a DIRECT host predicate read between units) and the
 * next boundary (the pre-#1114 site, kept for code that executes closed
 * outside eval_source, e.g. a host driving vm_execute itself). */
static void obs_record_closed_execution(void) {
    if (!g_obs_needed && g_obs_exec_started)
        obs_flag_store(obs_history_gap, 1);
}

/* The caller opens the source unit. `text` is where it keeps a buffer behind
 * `src` that is to be released with the unit, or NULL when the host owns it. */
static EigsValue *eval_source(const char *src, const char *file_dir,
                              const char *file, char **text, int *unit) {
    if (!src || !eigs_current || !g_global_env) return NULL;
    Env *global = g_global_env;

    g_parse_errors = 0;
    eigs_clear_error();
    /* #739/#1149: a new eval owns a fresh stop scope. Existing workers keep
     * their inherited scope and its immutable exit code until they detach;
     * clearing a shared latch here could revive them or import their late
     * exit into this eval. Host calls into one attachment stay sequential. */
    if (!eigs_current->is_spawn_worker &&
        (!eigs_current->vm || g_vm.frame_count == 0)) {
        g_exit_requested = 0;
        eigs_state_begin_eval(eigs_current->state);
    }
    /* A host callback may evaluate nested source. It is part of the active
     * evaluation, so it shares that scope rather than replacing its caller's. */
    if (eigs_state_exit_requested(eigs_current->state, &g_exit_code)) {
        g_exit_requested = 1;
        g_has_error = 1;
        return NULL;
    }

    TokenList tl = tokenize(src);
    if (g_parse_errors > 0) {
        free_tokenlist(&tl);
        if (eigs_current->compile_heap_stop) vm_heap_compile_refused();
        return NULL;
    }

    ASTNode *ast = parse(&tl);
    if (g_parse_errors > 0) {
        free_ast(ast);
        free_tokenlist(&tl);
        if (eigs_current->compile_heap_stop) vm_heap_compile_refused();
        return NULL;
    }

    g_returning = 0;
    g_return_val = NULL;

    /* REPL-style compilation: top-level names land in the global env
     * (not module-export slots), so the host can read them back through
     * eigs_get_global and successive eigs_eval_string calls accumulate. */
    /* #1028: only an explicit host promise permits a new compile verdict.
     * Snapshot missing history before resetting this unit's execution latch.
     * A retained function may be invoked without a reader in the new source,
     * so in that case keep the accumulated verdict instead. All boundary
     * resets require exclusive state access; worker arming stays atomic. */
    int host_armed = __atomic_exchange_n(
        &eigs_current->state->obs_host_arm_pending, 0, __ATOMIC_ACQ_REL);
    if (eigs_current->state->eval_observer_isolated &&
        !g_obs_eval_host_callbacks) {
        obs_record_closed_execution();
        if (!g_obs_eval_retains_code) {
            obs_flag_store(obs_exec_started, 0);
            obs_flag_store(obs_needed, 1);
            /* A public host arm applies across this boundary. The compiler's
             * own previous verdict does not carry such a one-unit request. */
            obs_flag_store(obs_compile_pending, !host_armed);
        }
    } else {
        eigs_obs_enable_runtime();
    }
    /* A file's explicit base must beat a caller frame while compiling, but
     * must never outlive compilation: runtime eval belongs to its own frame.
     * Keep this pair at the compile boundary for both embed entry points. */
    char *saved_dir = file_dir ? xstrdup(g_import_resolve_dir) : NULL;
    if (file_dir)
        snprintf(g_import_resolve_dir, sizeof(g_import_resolve_dir), "%s", file_dir);
    EigsChunk *chunk = compile_ast(ast, global, src, file);
    if (saved_dir) {
        snprintf(g_import_resolve_dir, sizeof(g_import_resolve_dir), "%s", saved_dir);
        free(saved_dir);
    }
    /* As in builtin_eval: the chunk owns all it needs. */
    free_ast(ast);
    free_tokenlist(&tl);
    if (text) {
        free(*text);
        *text = NULL;
    }

    /* Like load_file, reject conservatively at the compile boundary. The
     * source scan cannot prove which binding a future read will reach. Keep
     * this guard after opt-out as well: arming does not repair past history. */
    int obs_after_compile = obs_flag_load_acquire(obs_needed);
    int history_missing = chunk && (chunk_reads_observer(chunk) ||
                                    g_obs_eval_host_callbacks) &&
        (!obs_after_compile || g_obs_history_gap);
    if (!history_missing) vm_heap_unit_publish(unit);
    if (eigs_current->compile_heap_stop) vm_heap_compile_refused();
    if (history_missing) {
        rt_error(EK_VALUE, 1,
            "embed eval reads observer state, but the observer gate was closed "
            "during an earlier unit; its assignments have no recorded history. "
            "Restart the state with EIGS_OBS_FORCE=1 before the first eval.");
    }
    Value *result = g_has_error || g_parse_errors ? NULL : vm_execute(chunk, global);
    /* #1114: the unit has finished. If it executed with the gate closed, its
     * assignments already have no history -- record that NOW, not at the next
     * boundary, so a host reading observer_predicate_at directly between
     * units sees a truthful flag. Stored even when the unit raised: the
     * assignments before the raise are just as unrecorded. */
    obs_record_closed_execution();
    chunk_free(chunk);

    if (g_has_error) {
        if (result) val_decref(result);
        return NULL;
    }
    return result;
}

EigsValue *eigs_eval_string(const char *src) {
    EmbedFenv fenv;
    embed_fenv_enter(&fenv);
    EIGS_HEAP_SOURCE_UNIT(unit);
    EigsValue *result = eval_source(src, NULL, "<embed>", NULL, &unit);
    embed_fenv_leave(&fenv);
    return result;
}

EigsValue *eigs_eval_file(const char *path) {
    EmbedFenv fenv;
    embed_fenv_enter(&fenv);
    EigsValue *result = NULL;
    EIGS_HEAP_SOURCE_UNIT(unit);
#if EIGENSCRIPT_FREESTANDING
    (void)path;
    /* no filesystem — embed callers pass source strings */
#else
    if (!path || !eigs_current) goto out;
    /* As in load_file, a text that does not fit is refused before the read. */
    if (eigs_heap_capped() && vm_heap_text_past_stop(source_file_bytes(path))) {
        eigs_clear_error();
        vm_heap_compile_refused();
        goto out;
    }
    long size = 0;
    char *text = read_file_util(path, &size);
    if (!text) goto out;
    char *dir = eigs_file_directory(path);
    result = eval_source(text, dir, path, &text, &unit);
    free(dir);
    free(text);
#endif /* !EIGENSCRIPT_FREESTANDING */
out:
    embed_fenv_leave(&fenv);
    return result;
}

/* ---- Errors ------------------------------------------------------- */

const char *eigs_last_error_message(void) {
    if (!eigs_current) return NULL;
    return g_has_error ? g_error_msg : NULL;
}

int eigs_has_error(void) {
    return (eigs_current && g_has_error) ? 1 : 0;
}

const char *eigs_last_error_kind(void) {
    if (!eigs_current || !g_has_error) return NULL;
    return err_kind_name(EIGS_NARROW(unsigned, g_error_kind));
}

int eigs_last_error_line(void) {
    if (!eigs_current || !g_has_error) return 0;
    return g_error_line;
}

void eigs_clear_error(void) {
    if (!eigs_current) return;
    g_has_error = 0;
    g_error_msg[0] = '\0';
    g_error_raw[0] = '\0';
    g_error_file[0] = '\0';
    g_error_kind = 0;
    g_error_line = 0;
    g_first_error_msg[0] = '\0';
    g_first_error_line = 0;
    eigs_clear_error_value();
}

/* ---- Globals ------------------------------------------------------ */

/* #1322: a reserved name (eigs_name_is_reserved) is runtime-internal; the
 * embed API refuses to bind or read it, reporting through the pending error
 * like any other bad input. Returns 1 when refused. */
static int embed_refuse_reserved(const char *api, const char *name) {
    if (!eigs_name_is_reserved(name)) return 0;
    rt_error(EK_VALUE, 0, "%s: '%s' is a reserved runtime name", api, name);
    return 1;
}

static int embed_binding_valid(const char *api, const char *name,
                               const char *missing_arg) {
    if (!eigs_current) return 0;
    if (!name || missing_arg) {
        rt_error(EK_TYPE, 0, "%s: expected a non-NULL %s", api, !name ? "name" : missing_arg);
        return 0;
    }
    if (!g_global_env) {
        rt_error(EK_VALUE, 0, "%s: runtime is not initialized", api);
        return 0;
    }
    return !embed_refuse_reserved(api, name);
}

/* A host can keep a pointer across spawn. Check before publishing it
 * or reading its payload. Unattached callers have no error channel. */
static int embed_foreign(const EigsValue *v) {
    if (!eigs_current || !v || !value_foreign(v)) return 0;
    value_require_owner(v);
    return 1;
}

int eigs_set_global(const char *name, EigsValue *val) {
    if (!embed_binding_valid("eigs_set_global", name, val ? NULL : "value")) return -1;
    if (embed_foreign(val)) return -1;
    /* env_set_local incref's its argument — caller's ref is undisturbed,
     * matching the documented contract. */
    env_set_local(g_global_env, name, val);
    /* Host-injected configuration is ambient to imported modules, unlike a
     * binding made by evaluated program text. Preserve #1388's ordering:
     * builtin-name assignments change the host view only. */
    if (g_builtin_env && !eigs_is_registered_builtin(name))
        env_set_local(g_builtin_env, name, val);
    return 0;
}

EigsValue *eigs_get_global(const char *name) {
    if (!name || !eigs_current || !g_global_env) return NULL;
    if (embed_refuse_reserved("eigs_get_global", name)) return NULL;
    return env_get_for_host(g_global_env, name);
}

/* ---- Values ------------------------------------------------------- */

/* R2.4: the public double boundary uses the same ONE writer as slots.
 * Extracting its float bits adds no arithmetic, flag write or payload policy;
 * non-NaNs (including infinity, subnormals and signed zero) stay exact. */
static double embed_f64(double number) {
    EigsSlot slot = slot_from_f64(number);
    return SLOT_F64_RAW(slot);
}

EigsValue *eigs_value_new_num(double n)         { return make_float(embed_f64(n)); }
EigsValue *eigs_value_new_int(int64_t n)        { return make_int(n); }
static void embed_value_error(ErrKind kind, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
EigsValue *eigs_value_new_string_len(const char *s, size_t len) {
    if (!s && len) {
        embed_value_error(EK_VALUE, "eigs_value_new_string_len: NULL with nonzero length");
        return NULL;
    }
    return make_str_len(s ? s : "", len);
}

EigsValue *eigs_value_new_string(const char *s) { return make_str(s ? s : ""); }
EigsValue *eigs_value_new_null(void)            { return make_null(); }
EigsValue *eigs_value_new_bool(int b)           { return make_bool(b != 0); }
EigsValue *eigs_value_new_list(int capacity)    { return make_list(capacity > 0 ? capacity : 0); }
EigsValue *eigs_value_new_dict(int capacity)    { return make_dict(capacity > 0 ? capacity : 0); }

void eigs_value_retain(EigsValue *v)  { if (v) val_incref(v); }
void eigs_value_release(EigsValue *v) { if (v) val_decref(v); }

EigsValueType eigs_value_type(EigsValue *v) {
    if (embed_foreign(v)) return EIGS_TYPE_NULL;
    if (!v) return EIGS_TYPE_NULL;
    switch (v->type) {
        case VAL_FLOAT:     return EIGS_TYPE_NUM;
        case VAL_INT:     return EIGS_TYPE_NUM;   /* #1758 (Q3): one embed number type */
        case VAL_STR:     return EIGS_TYPE_STR;
        case VAL_LIST:    return EIGS_TYPE_LIST;
        case VAL_DICT:    return EIGS_TYPE_DICT;
        case VAL_NULL:    return EIGS_TYPE_NULL;
        case VAL_FN:
        case VAL_BUILTIN: return EIGS_TYPE_FN;
        case VAL_BUFFER:  return EIGS_TYPE_BUFFER;
        case VAL_BOOL:    return EIGS_TYPE_BOOL;   /* #1637 */
        /* No public embed-API mapping. Enumerated rather than covered by a
         * `default:` so -Werror=switch forces a new ValType to choose one. */
        case VAL_WEAK:
        case VAL_BYTES:
        case VAL_TEXT_BUILDER: return EIGS_TYPE_OTHER;
    }
    return EIGS_TYPE_OTHER;   /* unreachable for valid ValType values */
}

/* #1925/#1932: a bad value access is reported through the pending error, as
 * #1322's embed_refuse_reserved does. A thread with no attached state has no
 * error channel (eigs_has_error answers 0 there), so it gets the sentinel
 * alone rather than a write through a NULL eigs_current. */
static void embed_value_error(ErrKind kind, const char *fmt, ...) {
    if (!eigs_current) return;
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rt_error(kind, 0, "%s", msg);
}

int eigs_value_as_bool(EigsValue *v) {
    if (embed_foreign(v)) return 0;
    if (!v || v->type != VAL_BOOL) {
        embed_value_error(EK_TYPE, "eigs_value_as_bool: expected a bool");
        return 0;
    }
    return v->data.boolean;
}

/* #1637: a bool answers NaN, not 0.0, so a host that reads a bool as a
 * number sees the mistake propagate (NaN poisons the arithmetic) instead of a
 * plausible false-as-zero. Other non-numbers keep the documented 0.0. Hosts
 * test eigs_value_type first, or read a bool with eigs_value_as_bool. */
double eigs_value_as_num(EigsValue *v) {
    if (embed_foreign(v)) return 0.0;
    /* Phase 2 (Q3): an int is a number, converted like lua_tonumber. R2.4
     * canonicalizes a float only as it crosses this double boundary, without
     * mutating the runtime Value. Anything else reports through #1932's
     * pending error (attached threads only), keeping #1637's NaN for a bool
     * and 0.0 otherwise. The NaN sentinel is canonical too. */
    if (v && v->type == VAL_INT) return (double)VAL_I64_RAW(v);
    if (v && v->type == VAL_FLOAT) return embed_f64(VAL_F64_RAW(v));
    embed_value_error(EK_TYPE, "eigs_value_as_num: expected a number");
    return (v && v->type == VAL_BOOL) ? embed_f64(NAN) : 0.0;
}

int64_t eigs_value_as_int(EigsValue *v, int *ok) {
    if (ok) *ok = 0;
    if (embed_foreign(v)) return 0;
    if (v && v->type == VAL_INT) {
        if (ok) *ok = 1;
        return VAL_I64_RAW(v);
    }
    if (v && v->type == VAL_FLOAT) {
        /* The exactness comparison must see subnormals even in a host
         * callback using DAZ. Preserve host flags as well as its controls. */
        EmbedFenv fenv;
        embed_fenv_enter(&fenv);
        int64_t result = 0;
        int exact = num_to_i64_exact(VAL_F64_RAW(v), &result);
        embed_fenv_leave(&fenv);
        if (ok) *ok = exact;
        return exact ? result : 0;
    }
    embed_value_error(EK_TYPE, "eigs_value_as_int: expected a number");
    return 0;
}

int eigs_value_is_int(EigsValue *v) {
    if (embed_foreign(v)) return 0;
    return v && v->type == VAL_INT;
}

const char *eigs_value_as_string_len(EigsValue *v, size_t *len) {
    if (embed_foreign(v)) {
        if (len) *len = 0;
        return NULL;
    }
    if (len) *len = v && v->type == VAL_STR ? val_str_len(v) : 0;
    return v && v->type == VAL_STR ? v->data.str : NULL;
}

const char *eigs_value_as_string(EigsValue *v) {
    if (embed_foreign(v)) return NULL;
    if (val_str_has_nul(v)) return NULL;
    return (v && v->type == VAL_STR) ? v->data.str : NULL;
}

int eigs_value_list_len(EigsValue *v) {
    if (!v || v->type != VAL_LIST) {
        embed_value_error(EK_TYPE, "eigs_value_list_len: expected a list");
        return 0;
    }
    if (embed_foreign(v)) return 0;
    return v->data.list.count;
}

EigsValue *eigs_value_list_get(EigsValue *v, int i) {
    if (embed_foreign(v)) return NULL;
    if (!v || v->type != VAL_LIST) return NULL;
    if (i < 0 || i >= v->data.list.count) return NULL;
    return list_get_owned(v, i);
}

int eigs_value_list_append(EigsValue *v, EigsValue *item) {
    if (!eigs_current) return -1;
    if (!v || v->type != VAL_LIST) {
        embed_value_error(EK_TYPE, "eigs_value_list_append: expected a list");
        return -1;
    }
    if (!item) {
        embed_value_error(EK_TYPE, "eigs_value_list_append: expected a non-NULL item");
        return -1;
    }
    if (embed_foreign(v) ||
        embed_foreign(item)) return -1;
    return list_append_slot(v, eigs_container_slot(item)) ? 0 : -1;
}

EigsValue *eigs_value_dict_get(EigsValue *v, const char *k) {
    if (embed_foreign(v)) return NULL;
    if (!v || v->type != VAL_DICT || !k) return NULL;
    int i = env_hash_find_dict(v, k, env_hash_name(k));
    return i >= 0 ? dict_value_get_owned(v, i) : NULL;
}

int eigs_value_dict_set(EigsValue *v, const char *k, EigsValue *val) {
    if (!eigs_current) return -1;
    if (!v || v->type != VAL_DICT) {
        embed_value_error(EK_TYPE, "eigs_value_dict_set: expected a dict");
        return -1;
    }
    if (!k || !val) {
        embed_value_error(EK_TYPE, "eigs_value_dict_set: expected a non-NULL %s",
                          !k ? "key" : "value");
        return -1;
    }
    if (embed_foreign(v) ||
        embed_foreign(val)) return -1;
    return dict_set(v, k, val) ? 0 : -1;
}

/* ---- Buffers ------------------------------------------------------- */

EigsValue *eigs_value_new_buffer(int count) {
    if (!eigs_tensor_count_valid(count, "eigs_value_new_buffer")) return NULL;
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_BUFFER;
    v->data.buffer.owner = value_owner();
    v->data.buffer.count = count;            /* rows/cols stay 0: unshaped 1-D */
    v->data.buffer.data = xcalloc(count > 0 ? EIGS_NARROW(size_t, count) : 1, sizeof(double));
    v->refcount = 1;
    return v;
}

int eigs_value_buffer_len(EigsValue *v) {
    if (!v || v->type != VAL_BUFFER) {
        embed_value_error(EK_TYPE, "eigs_value_buffer_len: expected a buffer");
        return 0;
    }
    if (embed_foreign(v)) return 0;
    return v->data.buffer.count;
}

double eigs_value_buffer_get(EigsValue *v, int i) {
    if (!v || v->type != VAL_BUFFER) {
        embed_value_error(EK_TYPE, "eigs_value_buffer_get: expected a buffer");
        return 0.0;
    }
    if (embed_foreign(v)) return 0.0;
    if (i < 0 || i >= v->data.buffer.count) {
        embed_value_error(EK_INDEX,
                           "eigs_value_buffer_get: buffer index %d out of range (length %d)",
                           i, v->data.buffer.count);
        return 0.0;
    }
    /* R2.4 amends R1.6z-D1's NaN payload promise at the C double boundary.
     * The raw cell stays untouched; integer buffer-bits access retains it. */
    return embed_f64(v->data.buffer.data[i]);
}

int eigs_value_buffer_set(EigsValue *v, int i, double x) {
    if (!eigs_current) return -1;
    if (!v || v->type != VAL_BUFFER) {
        embed_value_error(EK_TYPE, "eigs_value_buffer_set: expected a buffer");
        return -1;
    }
    if (embed_foreign(v)) return -1;
    if (i < 0 || i >= v->data.buffer.count) {
        embed_value_error(EK_INDEX,
                           "eigs_value_buffer_set: buffer index %d out of range (length %d)",
                           i, v->data.buffer.count);
        return -1;
    }
    v->data.buffer.data[i] = embed_f64(x);
    return 0;
}

/* ---- Trace tape (record + replay) ---------------------------------- */

void eigs_set_trace_sink(EigsTraceSink cb, void *ud) {
    trace_set_sink(cb, ud);
}

int eigs_trace_bind_stream(const char *key) {
    return trace_bind_stream(key);
}

/* A memory replay source is process-wide, but its embed entry point belongs
 * to the currently attached state.  Inventory every resource owned by that
 * state before publishing the source.  The table and attachment list have
 * their own locks; never inspect either lock-free while a worker can close or
 * register a handle. */
static unsigned replay_live_handles(EigsState *st) {
    unsigned live = 0;
    if (!st) return 0;
    live |= handle_table_live_kinds(st);

    pthread_mutex_lock(&st->threads_lock);
    for (EigsThread *th = st->threads; th; th = th->next)
        if (th->stream_file) { live |= EIGS_LIVE_FILE; break; }
    pthread_mutex_unlock(&st->threads_lock);
#if EIGENSCRIPT_EXT_GFX
    live |= ext_gfx_live_handles();
#endif
#if EIGENSCRIPT_EXT_DB
    if (st->ext_db_conn) live |= EIGS_LIVE_DATABASE;
#endif
#if EIGENSCRIPT_EXT_HTTP
    live |= ext_http_live_handles(st);
#endif
    return live;
}

typedef struct {
    EigsState *caller;
    unsigned live;
    unsigned foreign;
} ReplayLiveInventory;

static void replay_inventory_state(EigsState *st, void *opaque) {
    ReplayLiveInventory *inventory = (ReplayLiveInventory *)opaque;
    unsigned live = replay_live_handles(st);
    inventory->live |= live;
    if (st != inventory->caller) inventory->foreign |= live;
}

static void replay_live_handles_text(unsigned live, char *buf, size_t cap) {
    static const struct { unsigned bit; const char *name; } kinds[] = {
        {EIGS_LIVE_SOCKET, "sockets"}, {EIGS_LIVE_FILE, "files"},
        {EIGS_LIVE_STORE, "stores"}, {EIGS_LIVE_THREAD, "threads"},
        {EIGS_LIVE_CHANNEL, "channels"}, {EIGS_LIVE_TASK, "tasks"},
        {EIGS_LIVE_GFX, "gfx"}, {EIGS_LIVE_AUDIO, "audio"},
        {EIGS_LIVE_DATABASE, "database"}, {EIGS_LIVE_HTTP, "http"}
    };
    size_t used = 0;
    buf[0] = '\0';
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        if (!(live & kinds[i].bit) || used >= cap) continue;
        int n = snprintf(buf + used, cap - used, "%s%s",
                         used ? ", " : "", kinds[i].name);
        if (n < 0 || EIGS_NARROW(size_t, n) >= cap - used) { buf[cap - 1] = '\0'; break; }
        used += EIGS_NARROW(size_t, n);
    }
}

int eigs_set_replay_tape(const char *bytes, size_t len, int strict) {
    EmbedFenv fenv;
    embed_fenv_enter(&fenv);
    /* Clearing a tape never needs this gate.  Validate live ownership at the
     * sole memory-install seam so malformed tapes and valid tapes cannot take
     * different routes around the policy. */
    if (bytes) {
        ReplayLiveInventory inventory = { .caller = eigs_current_state() };
        eigs_process_states_visit(replay_inventory_state, &inventory);
        if (inventory.live) {
            char kinds[128];
            replay_live_handles_text(inventory.live, kinds, sizeof kinds);
            const char *where = inventory.foreign
                ? "another state holds open handle kinds"
                : "state has open handle kinds";
            fprintf(stderr, "trace: refusing replay tape install: %s: %s\n",
                    where, kinds);
            embed_value_error(EK_IO,
                "eigs_set_replay_tape: refused while %s: %s", where, kinds);
            embed_fenv_leave(&fenv);
            return 0;
        }
    }
    TraceRefusal reason = { "trace: cannot allocate replay tape" };
    int result = trace_set_replay_mem(bytes, len, strict, &reason);
    if (!result && eigs_current) rt_error(EK_IO, 0, "%s", reason.text);
    embed_fenv_leave(&fenv);
    return result;
}

int eigs_replay_advance_session(void) {
    return trace_replay_advance_session();
}

int eigs_replay_take(const char *name, EigsValue **out) {
    if (!out) return 0;
    return trace_replay_host(name, (Value **)out);
}

void eigs_trace_record_nondet(const char *name, EigsValue *v) {
    EmbedFenv fenv;
    embed_fenv_enter(&fenv);
    if (embed_foreign(v)) {
        /* A taped callback records its own pending error on return. */
        if (g_trace_enabled && !trace_host_depth) trace_host_raise(name);
    } else if (g_trace_enabled) {
        trace_nondet_value(name, (Value *)v);
    }
    embed_fenv_leave(&fenv);
}

/* #1637: EIGS_KIND(EIGS_TYPE_X) bits -> the runtime's ValType bits. */
int eigs_trace_declare_kind(const char *name, unsigned kinds) {
    static const struct { EigsValueType e; ValType v; } map[] = {
        {EIGS_TYPE_NULL, VAL_NULL}, {EIGS_TYPE_NUM, VAL_FLOAT}, {EIGS_TYPE_NUM, VAL_INT}, {EIGS_TYPE_STR, VAL_STR},
        {EIGS_TYPE_LIST, VAL_LIST}, {EIGS_TYPE_DICT, VAL_DICT},
        {EIGS_TYPE_BUFFER, VAL_BUFFER}, {EIGS_TYPE_BOOL, VAL_BOOL},
    };
    unsigned vk = 0, seen = 0;
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (kinds & EIGS_KIND(map[i].e)) { vk |= 1u << map[i].v; seen |= EIGS_KIND(map[i].e); }
    if (kinds & ~seen) return 0;   /* FN / OTHER cannot be on a tape */
    return trace_declare_kind(name, vk);
}

/* ---- Async abort (see eigs_embed.h) -------------------------------- */

void eigs_set_abort_flag(volatile int *flag) {
    /* #410: NULL (unregister) maps to the always-zero sentinel so the
     * pointer is never NULL — both tiers poll with a single deref. */
    g_vm_abort_flag = flag ? flag : &g_vm_abort_never;
}

/* ---- FFI ---------------------------------------------------------- */

static int register_host_function(const char *name, EigsHostFn fn, int record) {
    if (!embed_binding_valid("eigs_register_function", name, fn ? NULL : "function")) return -1;
    /* #1028: a C callback can observe its own assignments, but has no source
     * the compile verdict can inspect. This pin survives enabling isolation
     * after registration. Late registration records the gap; eval's guard
     * refuses to enter opaque host code with incomplete history. */
    obs_flag_store(eval_host_callbacks, 1);
    eigs_obs_enable_runtime();
    eigs_bool_gate_exempt((BuiltinFn)fn);   /* #1637: host functions are not bool-gated */
    Value *bv = make_builtin((BuiltinFn)fn);
    bv->data.host = 1;
    if (record) bv->data.tape_name = xstrdup(name);
    /* #1388: a registered function joins the builtin layer too, so module
     * code sees it (and the host's own rebinding of the name stays out of
     * modules, as for any builtin). eigs_set_global publishes non-builtin
     * host values into this layer as well, without replacing builtins. */
    env_set_local(g_global_env, name, bv);
    if (g_builtin_env) env_set_local(g_builtin_env, name, bv);
    val_decref(bv);
    return 0;
}

int eigs_register_function(const char *name, EigsHostFn fn) {
    return register_host_function(name, fn, 1);
}

int eigs_register_function_live(const char *name, EigsHostFn fn) {
    return register_host_function(name, fn, 0);
}

/* ---- Source provider (the module seam; see eigs_embed.h) ---------- */

static EigsSourceProvider g_source_provider    = 0;
static void              *g_source_provider_ud = 0;

void eigs_set_source_provider(EigsSourceProvider fn, void *userdata) {
    g_source_provider    = fn;
    g_source_provider_ud = userdata;
}

/* Internal: the module loader calls this before (hosted) or instead of
 * (freestanding) the filesystem resolution chain. */
const char *eigs_source_lookup(const char *name) {
    if (!g_source_provider || !name) return 0;
    /* #3182: the callers hold a source unit open, and may be compiling. The
     * provider is host code that can run programs. What those keep is ordinary
     * storage. Their front-end errors are not the importer's (left behind, they
     * rejected a good source). Neither is the room of their handlers, unless the
     * provider leaves an error: that is raised in the importer. While a front end
     * waits, a request past the hard bound on this thread, in this state, neither
     * ends the process nor refuses the source: only what the provider keeps
     * counts. When an import runs, the provider is bound like any native
     * operation (eigs_import_module). */
    EigsThread *t = eigs_current;
    EigsHeapPause unit = eigs_heap_unit_pause();
    int depth = t->front_end_depth, errors = g_parse_errors;
    int crossed = t->heap_hard_crossed, caught = t->heap_caught;
    uint64_t room = t->heap_recovery, requested = eigs_heap_requested();
    t->front_end_depth = 0;
    t->heap_lifted += depth;
    trace_host_depth++;                     /* the import records the text */
    const char *text = g_source_provider(name, g_source_provider_ud);
    trace_host_depth--;
    t->heap_lifted -= depth;
    t->front_end_depth = depth;
    if (depth) t->heap_hard_crossed = crossed;
    if (!g_has_error) {
        t->heap_caught = caught;
        t->heap_recovery = room;
    }
    g_parse_errors = errors;
    eigs_heap_unit_resume(unit);
    if (eigs_heap_requested() != requested) {
        /* Something ran. It can have left cycles, or used up the scan that the
         * importer's next refusal would make: that refusal scans. A replay does
         * not ask the provider. So a recording also scans here, as its replay
         * will when it reads the tape, and both go on alike. */
        int64_t scans, traffic;
        eigs_heap_scan_state(&scans, &traffic);
        t->heap_read_reclaimed = 0;
        if (g_trace_enabled) vm_replay_heap_refusal(scans + 1, EIGS_HEAP_SCAN_INTERVAL);
        else eigs_heap_restore_scans(scans, EIGS_HEAP_SCAN_INTERVAL);
    }
    return text;
}
