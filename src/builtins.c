/*
 * EigenScript built-in functions.
 * Core language builtins plus the registration table.
 * Extension builtins (HTTP and DB) live in ext_*.c.
 * Host-only builtins — everything needing a filesystem, subprocesses, a
 * terminal, POSIX regex, or /dev/urandom — live in builtins_host.c (#741),
 * whole-TU gated for the freestanding profile. A new builtin that touches
 * the OS goes THERE, not behind an #ifdef here.
 */

#include "eigenscript.h"
#include "env_flag.h"
#include "state.h"
#include "vm.h"
#include "builtins_internal.h"
#include "trace.h"
#include <limits.h>

#if defined(__GLIBC__) && !EIGENSCRIPT_FREESTANDING
#include <malloc.h>   /* mallinfo2, for builtin_heap_inuse (#770) */
#endif

/* TRACE_NONDET_RET lives in trace.h — centralized in Phase 3 so the
 * replay short-circuit applies to every nondet builtin uniformly. */

#include <pthread.h>

static void wake_channels_for_exit(EigsState *st);

/* N5 followed by the range of the C API receiving the argument. Borrowed
 * input; callers stop on the error latch before indexing or doing work. */
static int builtin_c_int(const Value *v, const char *who) {
    int64_t n = 0;
    eigs_int_arg_range(v, INT_MIN, INT_MAX, &n, who);
    return EIGS_NARROW(int, n);
}

/* #744: the extension ENTRY POINTS, not the extensions' private headers.
 * This TU calls five registrars and uses no extension type; pulling
 * ext_db_internal.h for one declaration dragged <libpq-fe.h> into the core
 * (so the `full` variant needed PostgreSQL headers to compile builtins.c),
 * and model_internal.h dragged the transformer type set. ext_net_internal.h
 * stays: handle_table_drain's HANDLE_NET pass reads EigsNetSock.fd, and that
 * header is deliberately free of socket headers for exactly this use. */
#include "ext_register.h"
#include "ext_names.h"

#if EIGENSCRIPT_EXT_NET
#include "ext_net_internal.h"
#include <unistd.h>   /* close() in handle_table_drain's HANDLE_NET pass */
#endif

/* Registration fills the sealed table from slot zero. Embedders may
 * append callbacks and configuration afterwards. Those additions are
 * visible to modules but are not part of the language surface. */
static int g_builtin_binding_count = 0;  /* atomic: every worker EigsState writes it (#1137) */

/* Omitted extension names remain discoverable without allocating bindings.
 * This classifier is used only after failed language resolution and by rare
 * language-surface discovery. Compiled-in but unregistered names are ordinary
 * undefined names. It never consults or changes the user's environment. */
static const char *omitted_capability_message(const char *name) {
    if (!name) return NULL;
#define X(spelling, fn) if (strcmp(name, #spelling) == 0) return message;
#if !EIGENSCRIPT_EXT_HTTP
    {
        const char *message = "HTTP capability unavailable; use the server profile";
        EIGS_HTTP_BUILTINS(X)
        EIGS_HTTP_REQUEST_BUILTINS(X)
    }
#endif
#if !EIGENSCRIPT_EXT_DB
    {
        const char *message = "database capability unavailable; use the server-db profile";
        EIGS_DB_BUILTINS(X)
    }
#endif
#if !EIGENSCRIPT_EXT_NET
    {
        const char *message = "network capability unavailable; use the server profile";
        EIGS_NET_BUILTINS(X)
    }
#endif

#undef X
    return NULL;
}

/* Shared internal cold failure seam; direct AOT adoption is separate work. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline, cold))
#endif
void eigs_raise_missing_name(const char *name, int line, const char *module) {
    const char *message = omitted_capability_message(name);
    if (message) rt_error(EK_VALUE, line, "%s", message);
    else if (module)
        rt_error(EK_UNDEFINED_NAME, line,
                 "undefined variable '%s' in imported module '%s'; pass the value explicitly",
                 name, module);
    else rt_error(EK_UNDEFINED_NAME, line, "undefined variable '%s'", name);
}

/* True iff `name` belongs to the runtime language surface, including omitted
 * extension names, as opposed to one the running script defined. Deliberately
 * allocation-free: a process-lifetime name snapshot would leak. */
int eigs_is_registered_builtin(const char *name) {
    if (!name) return 0;
    if (omitted_capability_message(name)) return 1;
    if (!g_builtin_env) return 0;
    int n = __atomic_load_n(&g_builtin_binding_count, __ATOMIC_RELAXED);
    if (n > g_builtin_env->count) n = g_builtin_env->count;
    for (int i = 0; i < n; i++) {
        if (g_builtin_env->names[i] && strcmp(g_builtin_env->names[i], name) == 0)
            return 1;
    }
    return 0;
}

/* Internal helpers defined in eigenscript.c. */
const char* val_type_name(ValType t);
int dict_has(Value *dict, const char *key);
void dict_remove(Value *dict, const char *key);

/* Keep a line in one hosted stdio call. A buffered fwrite can accept every
 * byte even as it fails to drain the previous buffer. Check the stream's
 * error indicator too, then consume it so a caught error stays caught. */
static int stdout_bytes(const char *s, size_t len, int flush) {
#if EIGENSCRIPT_FREESTANDING
    /* The HAL exposes putc, which can carry embedded zeroes. */
    for (size_t i = 0; i < len; i++)
        if (putc(eigs_char_byte(s[i]), stdout) == EOF) return errno ? errno : EIO;
    if (flush && fflush(stdout) == EOF) return errno ? errno : EIO;
    return 0;
#else
    /* Serialize the error check with the operation that can set it. */
#if defined(_WIN32) && !defined(__CYGWIN__)
    _lock_file(stdout);
#else
    flockfile(stdout);
#endif
    errno = 0;
    int failed = (len && fwrite(s, 1, len, stdout) != len) ||
                 (flush && fflush(stdout) == EOF) || ferror(stdout);
    int error = failed ? (errno ? errno : EIO) : 0;
    if (failed) clearerr(stdout);
#if defined(_WIN32) && !defined(__CYGWIN__)
    _unlock_file(stdout);
#else
    funlockfile(stdout);
#endif
    return error;
#endif
}

static Value* stdout_output(Value *arg, int newline, const char *name) {
    char *s = value_to_string(arg);
    size_t len = rendered_len(arg, s);
    if (newline) s[len++] = '\n';  /* reuse the owned render buffer's trailing sentinel */
    int error = stdout_bytes(s, len, newline);
    free(s);
    if (error) rt_error(EK_IO, 0, "%s: stdout write failed: %s", name, strerror(error));
    return make_null();
}

Value* builtin_print(Value *arg) {
    return stdout_output(arg, 1, "print");
}

static Value* stderr_output(Value *arg, int newline, const char *name) {
    char *s = value_to_string(arg);
    int failed = eigs_stderr_write(s, rendered_len(arg, s), newline) < 0;
    int saved_errno = errno;
    free(s);
    if (failed) rt_error(EK_IO, 0, "%s: stderr write failed: %s", name, strerror(saved_errno));
    return make_null();
}

/* eprint of value — print's line, written and flushed to stderr (#1636).
 * Same rendering, newline and null result as print, on the already-open
 * stderr stream. Never a pathname: write_text of ["/dev/stderr", s] opens
 * with truncate, wiping a log that `2>&1` shares with stdout, and has no
 * spelling on a platform without /dev/stderr. Flushed per call, as print
 * flushes stdout, so alternating print/eprint lines keep program order in
 * a merged log. Untraced: replay re-executes it live, exactly like print
 * (docs/reference/TRACE.md). */
Value* builtin_eprint(Value *arg) {
    return stderr_output(arg, 1, "eprint");
}

/* ewrite of value — render and flush stderr without adding a newline */
Value* builtin_ewrite(Value *arg) {
    return stderr_output(arg, 0, "ewrite");
}

/* write of value — output without trailing newline */
Value* builtin_write(Value *arg) {
    return stdout_output(arg, 0, "write");
}

/* flush of null — flush stdout */
Value* builtin_flush(Value *arg) {
    REQUIRE_NO_ARG(arg, "flush");
    int error = stdout_bytes(NULL, 0, 1);
    if (error) rt_error(EK_IO, 0, "flush: stdout write failed: %s", strerror(error));
    return make_null();
}

/* Preserve ordinary condition waits. A fuzz input has a single deadline
 * in each condition clock domain. Sandbox policy forbids blocking even
 * through an indirect call. Report refusal only after dropping the mutex. */
static int budget_wait(pthread_cond_t *cond, pthread_mutex_t *mutex,
                       int monotonic, const struct timespec *requested) {
    EigsState *state = eigs_current_state();
    if (g_sandbox_active) return -1;
    if (state->fuzz_byte_max) {
        const struct timespec *end = monotonic ? &state->fuzz_monotonic
                                              : &state->fuzz_realtime;
        if (!requested || end->tv_sec < requested->tv_sec ||
            (end->tv_sec == requested->tv_sec && end->tv_nsec < requested->tv_nsec))
            return pthread_cond_timedwait(cond, mutex, end) == 0 ? 0 : -1;
    }
    return requested ? pthread_cond_timedwait(cond, mutex, requested)
                     : pthread_cond_wait(cond, mutex);
}

static void wait_refused(void) {
    rt_error(EK_SANDBOX, 0, "sandbox wait budget exceeded");
}

/* usleep of microseconds — pause execution */
Value* builtin_usleep(Value *arg) {
    BOOL_REFUSE(arg, "usleep");
    ARG_GUARD(!arg || !val_is_number(arg), "usleep", "a number", make_null());
    int64_t us;
    if (!eigs_magnitude_arg(arg, INT_MIN, INT_MAX, &us, "usleep")) return make_null();
    if (us > 0) {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += us / 1000000;
        deadline.tv_nsec += (long)(us % 1000000) * 1000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
        EigsState *st = eigs_current_state();
        pthread_mutex_lock(&st->exit_mutex);
        int rc = 0;
        while (!rc && !eigs_state_exit_requested(st, NULL))
            rc = budget_wait(&st->exit_cond, &st->exit_mutex, 0, &deadline);
        pthread_mutex_unlock(&st->exit_mutex);
        if (rc < 0) wait_refused();
    }
    return make_null();
}

/* join of [list, separator] — concatenate list elements into a string.
 * C-backed for performance — single allocation instead of O(n²) concat. */
Value* builtin_join(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "join");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "join", "[list, separator]", make_str(""));
    Value *list = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *sep_val = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!list || list->type != VAL_LIST, "join", "a list as its first argument", make_str(""));
    /* Coercion, not a guard — a non-string separator silently became "" and
     * the elements ran together (`join of [["a","b"], 42]` was "ab"). Same
     * class as str_replace, and it has no stand-in return, so it needs
     * STRICT_REQUIRE. tools/strict_differential.sh probes that the raise
     * still names this builtin. */
    STRICT_REQUIRE(sep_val && sep_val->type != VAL_STR, "join", "a string separator");
    const char *sep = (sep_val && sep_val->type == VAL_STR) ? sep_val->data.str : "";
    size_t sep_len = sep_val ? val_str_len(sep_val) : 0;

    /* First pass: compute total length */
    int count = list->data.list.count;
    /* joining no elements produces no characters; "" is the identity
     * of concatenation, not a rejected argument. */
    if (count == 0) return make_str("");

    /* #3145: check the scratch arrays against the heap cap, then render
     * without copying strings: an element string is read in place and only
     * other values are rendered. A rendering can cross the cap one small
     * piece at a time (a long list of numbers), so poll after each. All
     * of this used to be copied before the output charge, so a large join
     * passed the hard heap bound and exited inside a `try`. */
    size_t scratch = safe_size_mul(EIGS_NARROW(size_t, count), sizeof(char*) + sizeof(size_t));
    if (scratch == SIZE_MAX || !vm_heap_charge(scratch)) return make_null();
    char **parts = xmalloc_array(count, sizeof(char*));
    size_t *lengths = xmalloc_array(count, sizeof(size_t));
    size_t total = 0;
    int ok = 1;
    for (int i = 0; i < count; i++) {
        EIGS_VIEW(view_list_i);
        Value *item = list_get_view(list, i, &view_list_i);
        if (item && item->type == VAL_STR) {
            parts[i] = NULL;
            lengths[i] = val_str_len(item);
        } else {
            parts[i] = value_to_string(item);
            lengths[i] = rendered_len(item, parts[i]);
            if (g_has_error || !vm_heap_charge(0)) {
                for (int j = 0; j <= i; j++) free(parts[j]);
                ok = 0;
                break;
            }
        }
        total += lengths[i];
        if (i > 0) total += sep_len;
    }
    if (!ok) {
        free(parts);
        free(lengths);
        return make_null();
    }

    /* Repeated joins can double even a constant input on every iteration.
     * Charge the output, separators and terminator before allocating. */
    if (!sandbox_charge(total + 1)) {
        for (int i = 0; i < count; i++) free(parts[i]);
        free(parts);
        free(lengths);
        return make_null();
    }
    /* Single allocation */
    char *result = xmalloc(total + 1);
    size_t pos = 0;
    for (int i = 0; i < count; i++) {
        if (i > 0 && sep_len > 0) {
            memcpy(result + pos, sep, sep_len);
            pos += sep_len;
        }
        if (parts[i]) {
            memcpy(result + pos, parts[i], lengths[i]);
            free(parts[i]);
        } else {
            /* The list is the argument's own child: rendering other
             * elements runs no program code, so this string is unchanged. */
            EIGS_VIEW(view_list_i);
            Value *item = list_get_view(list, i, &view_list_i);
            if (item && item->type == VAL_STR)
                memcpy(result + pos, item->data.str, lengths[i]);
        }
        pos += lengths[i];
    }
    result[pos] = '\0';
    free(parts);
    free(lengths);

    /* #965: total+1 was charged above — take ownership, no second charge. */
    return make_str_owned_len(result, total);
}

/* Growth chokepoint for every text_builder op (append/append_line/extend):
 * Charge the capacity delta so repeated appends cannot grow a builder
 * past the byte budget even when the input string is reused.
 * Returns 0 on refusal (charge already raised catchable EK_SANDBOX); the
 * caller must not write. */
static int text_builder_reserve(Value *builder, size_t extra) {
    size_t need = builder->data.text_builder.len + extra + 1;
    if (need <= builder->data.text_builder.cap) return 1;
    size_t cap = builder->data.text_builder.cap ? builder->data.text_builder.cap : 256;
    while (cap < need) {
        if (cap > (SIZE_MAX) / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    if (!sandbox_charge(cap - builder->data.text_builder.cap)) return 0;
    builder->data.text_builder.data = xrealloc(builder->data.text_builder.data, cap);
    builder->data.text_builder.cap = cap;
    return 1;
}

static void text_builder_append_raw(Value *builder, const char *s, size_t n, int count_part) {
    if (!builder || builder->type != VAL_TEXT_BUILDER || !s) return;
    int self = s == builder->data.text_builder.data;
    if (!text_builder_reserve(builder, n)) return;
    if (self) s = builder->data.text_builder.data;
    memcpy(builder->data.text_builder.data + builder->data.text_builder.len, s, n);
    builder->data.text_builder.len += n;
    builder->data.text_builder.data[builder->data.text_builder.len] = '\0';
    if (count_part) builder->data.text_builder.parts += 1;
}

static void text_builder_append_value(Value *builder, Value *value) {
    if (!builder || builder->type != VAL_TEXT_BUILDER) return;
    if (value && value->type == VAL_STR) {
        text_builder_append_raw(builder, value->data.str, val_str_len(value), 1);
        return;
    }
    if (value && value->type == VAL_TEXT_BUILDER) {
        text_builder_append_raw(builder, value->data.text_builder.data, value->data.text_builder.len, 1);
        return;
    }
    char *s = value_to_string(value);
    text_builder_append_raw(builder, s, strlen(s), 1);
    free(s);
}

Value* builtin_text_builder_new(Value *arg) {
    REQUIRE_NO_ARG(arg, "text_builder_new");
    return make_text_builder();
}

Value* builtin_text_builder_append(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "text_builder_append");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "text_builder_append", "[text builder, value]", make_null());
    Value *builder = list_get_ref(arg, 0);
    ARG_GUARD(!builder || builder->type != VAL_TEXT_BUILDER, "text_builder_append",
              "a text builder as its first argument", make_null());
    EIGS_VIEW(view_arg_1);
    text_builder_append_value(builder, list_get_view(arg, 1, &view_arg_1));
    return builder;
}

Value* builtin_text_builder_append_line(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "text_builder_append_line");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "text_builder_append_line", "[text builder, value]", make_null());
    Value *builder = list_get_ref(arg, 0);
    ARG_GUARD(!builder || builder->type != VAL_TEXT_BUILDER, "text_builder_append_line",
              "a text builder as its first argument", make_null());
    EIGS_VIEW(view_arg_1);
    text_builder_append_value(builder, list_get_view(arg, 1, &view_arg_1));
    text_builder_append_raw(builder, "\n", 1, 1);
    return builder;
}

Value* builtin_text_builder_to_string(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_TEXT_BUILDER, "text_builder_to_string", "a text builder", make_str(""));
    /* The final copy duplicates the (charge-bounded) buffer — charge it too. */
    if (!sandbox_charge(arg->data.text_builder.len + 1)) return make_null();
    /* #965: charged just above — take ownership of the duplicate. */
    size_t len = arg->data.text_builder.len;
    char *copy = xmalloc(len + 1);
    memcpy(copy, arg->data.text_builder.data ? arg->data.text_builder.data : "", len + 1);
    return make_str_owned_len(copy, len);
}

/* #1758 N8: the bit_* builtins share Lua's exact int64 bit patterns and
 * shift-count rules with the operators. No int operand crosses double. */
/* #1740: an operand without an exact int64 representation raises value. */
static int bit_int(Value *v, int64_t *out, const char *name) {
    *out = eigs_int_arg(v, name);
    return !g_has_error;
}

/* 1 = both operands converted; 0 = wrong shape (caller raises `type`);
 * -1 = a non-integer operand, `value` already raised. */
static int bit_pair(Value *arg, int64_t *a_out, int64_t *b_out, const char *name) {
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) return 0;
    EIGS_VIEW(view_arg_0);
    Value *va = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *vb = list_get_view(arg, 1, &view_arg_1);
    if (!va || !val_is_number(va) || !vb || !val_is_number(vb)) return 0;
    if (!bit_int(va, a_out, name) ||
        !bit_int(vb, b_out, name)) return -1;
    return 1;
}

Value* builtin_bit_and(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "bit_and");
    int64_t a, b;
    int ok = bit_pair(arg, &a, &b, "bit_and");
    if (ok <= 0) { if (ok == 0) rt_error(EK_TYPE, 0, "bit_and expects [number, number]"); return make_null(); }
    return make_int(a & b);
}

Value* builtin_bit_or(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "bit_or");
    int64_t a, b;
    int ok = bit_pair(arg, &a, &b, "bit_or");
    if (ok <= 0) { if (ok == 0) rt_error(EK_TYPE, 0, "bit_or expects [number, number]"); return make_null(); }
    return make_int(a | b);
}

Value* builtin_bit_xor(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "bit_xor");
    int64_t a, b;
    int ok = bit_pair(arg, &a, &b, "bit_xor");
    if (ok <= 0) { if (ok == 0) rt_error(EK_TYPE, 0, "bit_xor expects [number, number]"); return make_null(); }
    return make_int(a ^ b);
}

Value* builtin_bit_not(Value *arg) {
    if (!arg || !val_is_number(arg)) { rt_error(EK_TYPE, 0, "bit_not expects a number"); return make_null(); }
    int64_t a;
    if (!bit_int(arg, &a, "bit_not")) return make_null();
    return make_int(~a);
}

/* popcount of x — number of set bits in the int64 representation */
static Value* builtin_popcount(Value *arg) {
    uint64_t bits = eigs_i64_bits(eigs_int_arg(arg, "popcount"));
    if (g_has_error) return make_null();
    int count = 0;
    while (bits) {
        bits &= bits - 1;
        count++;
    }
    return make_int(count);
}

/* ctz of x — number of trailing zero bits, or 64 for zero */
static Value* builtin_ctz(Value *arg) {
    uint64_t bits = eigs_i64_bits(eigs_int_arg(arg, "ctz"));
    if (g_has_error) return make_null();
    return make_int(bits ? __builtin_ctzll(bits) : 64);
}

/* clz of x — number of leading zero bits, or 64 for zero */
static Value* builtin_clz(Value *arg) {
    uint64_t bits = eigs_i64_bits(eigs_int_arg(arg, "clz"));
    if (g_has_error) return make_null();
    return make_int(bits ? __builtin_clzll(bits) : 64);
}

Value* builtin_bit_shift_left(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "bit_shl");
    int64_t a, b;
    int ok = bit_pair(arg, &a, &b, "bit_shl");
    if (ok <= 0) { if (ok == 0) rt_error(EK_TYPE, 0, "bit_shl expects [number, number]"); return make_null(); }
    return make_int(eigs_bit_shift(a, b, 0));
}

Value* builtin_bit_shift_right(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "bit_shr");
    int64_t a, b;
    int ok = bit_pair(arg, &a, &b, "bit_shr");
    if (ok <= 0) { if (ok == 0) rt_error(EK_TYPE, 0, "bit_shr expects [number, number]"); return make_null(); }
    return make_int(eigs_bit_shift(a, b, 1));
}

/* monotonic_ns of null — nanoseconds from CLOCK_MONOTONIC */
Value* builtin_monotonic_ns(Value *arg) {
    REQUIRE_NO_ARG(arg, "monotonic_ns");
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t seconds = (int64_t)ts.tv_sec, nanos;
    if (__builtin_mul_overflow(seconds, INT64_C(1000000000), &nanos) ||
        __builtin_add_overflow(nanos, (int64_t)ts.tv_nsec, &nanos)) {
        rt_error(EK_VALUE, 0, "monotonic_ns: int64 overflow");
        return make_null();
    }
    TRACE_NONDET_RET("monotonic_ns", make_int(nanos));
}

/* monotonic_ms of null — milliseconds from CLOCK_MONOTONIC */
Value* builtin_monotonic_ms(Value *arg) {
    REQUIRE_NO_ARG(arg, "monotonic_ms");
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    TRACE_NONDET_RET("monotonic_ms", make_float((double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6));
}

/* clock_unix of null — seconds since the Unix epoch from CLOCK_REALTIME
 * (wall clock, sub-second precision). A clock read is nondeterministic, so
 * the value goes through the tape seam like every other nondet input:
 * recorded under EIGS_TRACE, served back under EIGS_REPLAY (#683). */
Value* builtin_clock_unix(Value *arg) {
    REQUIRE_NO_ARG(arg, "clock_unix");
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    TRACE_NONDET_RET("clock_unix", make_float((double)ts.tv_sec + (double)ts.tv_nsec / 1e9));
}

Value* builtin_len(Value *arg) {
    if (arg->type == VAL_LIST)
        return make_int(arg->data.list.count);
    if (arg->type == VAL_STR)
        return make_int(val_str_len(arg));
    if (arg->type == VAL_DICT) {
        eigs_module_ns_sync_keys(arg);   /* #1057 whole-dict reader, names only */
        return make_int(arg->data.dict.count);
    }
    if (arg->type == VAL_BYTES) return make_int(arg->data.bytes.count);
    if (arg->type == VAL_BUFFER)
        return make_int(arg->data.buffer.count);
    if (arg->type == VAL_TEXT_BUILDER)
        return make_int(arg->data.text_builder.len);
    /* #508: a type with no length (number, fn, null, …) used to fold to 0,
     * silently masking a wrong value. Raise. Callers that legitimately mean
     * "empty if absent" already guard with `x != null and len of x` — and
     * `and` short-circuits, so the guarded len is never reached. */
    rt_error(EK_TYPE, 0, "len: %s has no length",
             arg ? val_type_name(arg->type) : "null");
    /* the rt_error above has already raised UNCONDITIONALLY — this
     * is only the C return value the compiler requires. `len` is the reform's
     * finished state, not a candidate for it. */
    return make_int(0);
}

Value* builtin_str(Value *arg) {
    /* #1855: keep the formatter's length. Scanning a temporary heap copy
     * made the cost of short integers depend on heap alignment. */
    if (arg && arg->type == VAL_INT) {
        char buf[32];   /* at most 20 characters including the sign */
        int n = eigs_int_text(buf, sizeof buf, eigs_int_arg(arg, "str"));
        if (n > 0 && EIGS_NARROW(size_t, n) < sizeof buf)
            return make_str_len(buf, EIGS_NARROW(size_t, n));
    }
    char *s = value_to_string(arg);
    /* #965: value_to_string builds list/dict text in a strbuf whose payload
     * is already charged (reserve growth + finish shortfall) — take ownership
     * of that buffer (make_str_owned, no second charge, no copy). Every
     * other type returns an uncharged xstrdup, so the copying constructor
     * charges it there. */
    if (arg && (arg->type == VAL_LIST || arg->type == VAL_DICT))
        return make_str_owned(s);
    Value *v = make_str_len(s, rendered_len(arg, s));
    free(s);
    return v;
}

/* N1/N10/N14: classify signed decimal integer text without a double.
 * 1 = exact int64, 0 = not integer text, -1 = integer outside int64.
 * Validate the entire token before range-checking (scanners skip 12abc). */
static int builtin_decimal_int(const char *s, size_t len, int64_t *out) {
    size_t first = 0;
    int neg = len && s[0] == '-';
    if (len && (s[0] == '-' || s[0] == '+')) first++;
    if (first == len) return 0;
    for (size_t i = first; i < len; i++)
        if (s[i] < '0' || s[i] > '9') return 0;
    uint64_t limit = EIGS_NARROW(uint64_t, INT64_MAX) + EIGS_NARROW(unsigned, neg), n = 0;
    for (size_t i = first; i < len; i++) {
        unsigned d = EIGS_NARROW(unsigned, s[i] - '0');
        if (n > (limit - d) / 10) return -1;
        n = n * 10 + d;
    }
    *out = neg && n ? -1 - EIGS_NARROW(int64_t, n - 1) : EIGS_NARROW(int64_t, n);
    return 1;
}

static Value *builtin_number_value(EigsNum n) {
    return n.is_int ? make_int(n.value.i64) : make_float(n.value.f64);
}

static int builtin_ascii_space(unsigned char c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

/* N10 (#1758 comment 6304880619): complete lexer-grammar text, with a
 * surrounding ASCII space/sign allowance, as Lua tonumber. Hex floats and
 * hex magnitudes above UINT64_MAX are refused. No partial, empty, inf/nan
 * or separator input. */
Value* builtin_num(Value *arg) {
    if (!arg) return make_float(0);
    if (val_is_number(arg)) return arg;
    if (arg->type == VAL_BOOL) {
        rt_error(EK_TYPE, 0, "num: cannot convert a bool to a number (use `if b:` to choose one)");
        return make_null();
    }
    ARG_GUARD(arg->type != VAL_STR, "num", "a number or numeric string", make_float(0));
    const char *start = arg->data.str, *end = start + val_str_len(arg);
    while (start < end && builtin_ascii_space(eigs_char_byte(*start))) start++;
    while (end > start && builtin_ascii_space(eigs_char_byte(end[-1]))) end--;
    const char *p = start;
    int neg = p < end && *p == '-';
    if (p < end && (*p == '+' || *p == '-')) p++;
    if (end - p >= 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        const char *digits = p;
        int64_t n;
        int fits = eigs_scan_hex(&p, end, neg, &n);
        if (p == digits || p != end) goto invalid;
        if (!fits) {
            rt_error(EK_VALUE, 0, "num: hex integer exceeds 64 bits: %.*s%s",
                     end - start > 120 ? 120 : EIGS_NARROW(int, end - start),
                     start, end - start > 120 ? "..." : "");
            return make_null();
        }
        return make_int(n);
    }
    int digits = 0;
    while (p < end && *p >= '0' && *p <= '9') { p++; digits = 1; }
    if (p < end && *p == '.') {
        p++;
        while (p < end && *p >= '0' && *p <= '9') { p++; digits = 1; }
    }
    if (!digits) goto invalid;
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < end && (*p == '+' || *p == '-')) p++;
        const char *exponent = p;
        while (p < end && *p >= '0' && *p <= '9') p++;
        if (p == exponent) goto invalid;
    }
    if (p != end) goto invalid;
    int64_t n;
    if (builtin_decimal_int(start, EIGS_NARROW(size_t, end - start), &n) == 1) return make_int(n);
    /* Isolate the validated span; no locale whitespace or suffix can leak in. */
    size_t len = EIGS_NARROW(size_t, end - start);
    char *text = xmalloc(len + 1);
    memcpy(text, start, len);
    text[len] = '\0';
    double d = strtod(text, NULL);
    free(text);
    d = eigs_math_result_named(d, "num");
    return g_has_error ? make_null() : make_float(d);
invalid:
    rt_error(EK_VALUE, 0, "num: expected complete numeric-literal text");
    return make_null();
}

Value* builtin_append(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "append");
    /* #506: append requires exactly a [list, item] pair. Fewer than two
     * elements (or a non-list arg-vector) was a silent no-op returning the
     * target unchanged. NB a bare list is the builtin's arg-vector (#405),
     * so `append of xs` with xs=[a,b] arrives here as target=a, item=b — if
     * a isn't a list this now raises instead of silently doing nothing. Pass
     * a literal list whole with the paren form: `append of ([ys, item])`. */
    if (arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "append requires [list, item]");
        return make_null();
    }
    Value *target = list_get_ref(arg, 0);
    EigsSlot item = list_slot(arg, 1);
    if (!target || target->type != VAL_LIST) {
        rt_error(EK_TYPE, 0, "append: target must be a list (got %s)",
                 val_type_name(target ? target->type : VAL_FLOAT));
        return make_null();
    }
    list_append_slot(target, item);
    return target;
}


Value* builtin_report(Value *arg) {
    /* #1102: source report forms are reserved and always slot-keyed. Retain
     * this registry entry for vm_run_bytecode's GET_NAME("report") + CALL;
     * tests/test_vm_run_bytecode.eigs pins that compatibility path. Values
     * have no binding trajectory (#262), hence "equilibrium"; callables
     * remain "opaque" (#708). The LSP excludes this entry from completions. */
    if (arg && (arg->type == VAL_FN || arg->type == VAL_BUILTIN))
        return make_str("opaque");
    return make_str("equilibrium");
}

/* Get current observer thresholds.
 * Returns [dh_zero, dh_small, h_low]. */
Value* builtin_get_observer_thresholds(Value *arg) {
    REQUIRE_NO_ARG(arg, "get_observer_thresholds");
    Value *result = make_list(3);
    list_append_owned(result, make_float(g_obs_dh_zero));
    list_append_owned(result, make_float(g_obs_dh_small));
    list_append_owned(result, make_float(OBSERVER_H_LOW_DEFAULT));
    return result;
}

/* #1388: the module namespace env on `start`'s chain -- the env whose parent
 * is the builtin layer. Only module code can resolve a name into the layer,
 * so a caller that reached it always has one. */
/* #1045: the characteristic scale of the value channel — the magnitude
 * below which a value counts as "at zero". The relative step is
 * Δv / max(|v|, |v_prev|, scale): above the scale a verdict is unit-free
 * (the same physics stored in radians, degrees or milliradians reads the
 * same); below it the deadband turns absolute (|Δv| < dh_zero·scale), so
 * float noise around an exact zero is not motion. Default 0.001. Choose it
 * in the unit the binding is stored in — it is the one number a unit
 * choice still touches. */
/* exit of N — request a clean process exit with code N (default 0). Sets the
 * unwind flag (g_has_error) so vm_run returns to main, plus g_exit_requested so
 * the unwind is UNCATCHABLE (a `try` must not swallow `exit`) and main exits
 * with the code after its normal teardown — leak-clean, unlike a raw exit().
 * #739: the request lives on EigsThread, beside the g_has_error / g_try_depth
 * it is consulted with — as a process global nothing ever reset it, so one
 * script's `exit` disabled try/catch for every later eval in the PROCESS, in
 * any state. The exit CODE is additionally latched at the EigsState, so `exit`
 * inside a spawned worker stops its evaluation and decides the CLI status. */
Value* builtin_exit(Value *arg) {
    STRICT_LIST_MAX(arg, 1, "exit");
    EIGS_VIEW(view_arg_0);
    int code = 0;
    if (arg && val_is_number(arg)) {
        code = builtin_c_int(arg, "exit");
    } else if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1 &&
               list_get_view(arg, 0, &view_arg_0) &&
               val_is_number(list_get_view(arg, 0, &view_arg_0))) {
        code = builtin_c_int(list_get_view(arg, 0, &view_arg_0), "exit");
    } else if (arg && arg->type != VAL_NULL &&
               !(arg->type == VAL_LIST && arg->data.list.count == 0)) {
        rt_error(EK_TYPE, 0, "exit: expected a number or no argument");
        return make_null();
    }
    if (g_has_error) return make_null();
    g_exit_code = code;
    g_exit_requested = 1;      /* this thread's unwind: uncatchable */
    eigs_state_request_exit(eigs_current_state(), code);
    wake_channels_for_exit(eigs_current_state());
    g_has_error = 1;   /* triggers CHECK_ERROR -> unwind to main */
    return make_null();
}

/* set_exit_code of N — set the status used if the state completes gracefully.
 * Like Node.js process.exitCode, this does not stop execution. Last store wins. */
Value* builtin_set_exit_code(Value *arg) {
    if (!arg || !val_is_number(arg)) {
        rt_error(EK_VALUE, 0, "set_exit_code requires an integer in 0..255");
        return make_null();
    }
    int64_t num;
    if (!eigs_int_arg_range(arg, 0, 255, &num, "set_exit_code")) return make_null();
    eigs_state_set_graceful_exit_code(eigs_current_state(), EIGS_NARROW(int, num));
    return make_null();
}

Value* builtin_assert(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "assert");
    /* Failure path raises a normal runtime error (g_has_error + g_error_msg)
     * rather than exit(1); that lets vm_run unwind to main, which runs the
     * standard teardown (env_decref, gc_collect_at_exit, chunk_free). Direct
     * exit leaked the global env and every registered builtin. Side effect:
     * assert failures are now catchable in `try`/`catch`, matching `throw`. */
    EIGS_VIEW(cond_view);
    Value *cond = arg;
    if (arg && arg->type == VAL_LIST) { ARG_GUARD(arg->data.list.count < 1, "assert", "a condition or [condition, optional message]", make_null()); cond = list_get_view(arg, 0, &cond_view); } else goto assert_check;
    if (arg->data.list.count >= 2) {
        EIGS_VIEW(view_arg_1);
        Value *msg = list_get_view(arg, 1, &view_arg_1);
        if (!is_truthy(cond)) {
            if (val_str_has_nul(msg)) {
                rt_error(EK_VALUE, 0, "assert: message contains NUL");
                return make_null();
            }
            char *msg_str = value_to_string(msg);
            rt_error(EK_ASSERT, 0, "ASSERT FAIL: %s", msg_str);
            free(msg_str);
        }
        return make_null();
    }
assert_check:
    if (!is_truthy(cond)) {
        rt_error(EK_ASSERT, 0, "ASSERT FAIL");
    }
    return make_null();
}

Value* builtin_throw(Value *arg) {
    /* The catch binding owns the payload independently of its display.
     * Only an explicit wrapper needs a new dictionary for its own frames. */
    /* The sandbox error latch holds a C call's first diagnostic until a catch
     * consumes it (#2538). Do not let this direct error writer replace a prior
     * allocation refusal. */
    if (g_sandbox_active && g_sandbox_error_latched && g_has_error) {
        return make_null();
    }
    Value *payload = vm_throw_payload(arg);
    if (!payload) return make_null();
    char *msg;
    if (val_str_has_nul(arg)) {
        strbuf text;
        strbuf_init(&text);
        eigs_json_escape_bytes(&text, arg->data.str, val_str_len(arg));
        msg = strbuf_finish(&text);
    } else msg = value_to_string(arg);
    snprintf(g_error_msg, sizeof(g_error_msg), "%s", msg);
    snprintf(g_error_raw, sizeof(g_error_raw), "%s", msg);
    g_error_kind = (int)EK_USER;
    g_error_line = vm_current_line();
    snprintf(g_error_file, sizeof(g_error_file), "%s", vm_current_file());
    if (g_sandbox_active) g_sandbox_error_latched = 1;
    g_has_error = 1;
    eigs_clear_error_value();
    g_error_value = payload;
    if (!vm_error_has_handler() && !(eigs_current && g_sandbox_active)) {
        /* #407 residual: defer to CHECK_ERROR for the caret excerpt when
         * the VM is live — mirrors rt_error. */
        if (eigs_current && eigs_current->vm && g_vm.frame_count > 0) {
            g_error_print_pending = 1;
        } else {
            if (g_json_diagnostics) vm_print_json_error(stderr, 0, 0);
            else {
                fprintf(stderr, "%s\n", g_error_msg);
                vm_print_stack_trace(stderr);
            }
        }
    }
    free(msg);
    return make_null();
}

/* ==== Dict builtins ==== */

Value* builtin_keys(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_DICT, "keys", "a dict", make_list(0));
    if (arg->type == VAL_DICT) {
        eigs_module_ns_sync_keys(arg);   /* #1057 whole-dict reader, names only */
        Value *list = make_list(arg->data.dict.count);
        DICT_FOR_EACH(arg, i)
            list_append_owned(list, make_str(arg->data.dict.keys[i]));
        return list;
    }
    return make_list(0);
}

Value* builtin_values(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_DICT, "values", "a dict", make_list(0));
    if (arg->type == VAL_DICT) {
        eigs_module_ns_sync(arg);        /* #1057 whole-dict reader */
        Value *list = make_list(arg->data.dict.count);
        DICT_FOR_EACH(arg, i)
            list_append_slot(list, dict_value_slot(arg, i));
        return list;
    }
    return make_list(0);
}

Value* builtin_has_key(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "has_key");
    if (reject_nul_args(arg, 1, 2, "has_key")) return make_null();
    ARG_GUARD(arg->type != VAL_LIST || arg->data.list.count < 2, "has_key", "[dict, key]", make_bool(0));
    Value *d = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *key = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!d || d->type != VAL_DICT || !key || key->type != VAL_STR, "has_key", "[dict, string]", make_bool(0));
    return make_bool(dict_has(d, key->data.str));
}

Value* builtin_dict_set(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "dict_set");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "dict_set", "[dict, key, value]", make_null());
    Value *d = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *key = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!d || d->type != VAL_DICT, "dict_set", "[dict, key, value]", make_null());
    const char *dict_key = dict_assignment_key(d, key, 0);
    if (!dict_key) return make_null();
    Value *val = list_get_owned(arg, 2);
    dict_set(d, dict_key, val);
    val_decref(val);
    return d;
}

Value* builtin_dict_remove(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "dict_remove");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "dict_remove", "[dict, key]", make_null());
    Value *d = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *key = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!d || d->type != VAL_DICT, "dict_remove", "[dict, key]", make_null());
    const char *dict_key = dict_assignment_key(d, key, 0);
    if (!dict_key) return make_null();
    dict_remove(d, dict_key);
    return d;
}

Value* builtin_observe(Value *arg) {
    /* #262 Step E: value-based fallback for `observe of <expr>` — no binding,
     * no trajectory. `observe of <ident>` is the slot-keyed special form
     * (OP_OBSERVE_VALUE_SLOT/NAME). Returns the no-observation tuple. */
    (void)arg;
    Value *list = make_list(4);
    list_append_owned(list, make_str("equilibrium"));
    list_append_owned(list, make_float(0.0));
    list_append_owned(list, make_float(0.0));
    list_append_owned(list, make_float(0.0));
    return list;
}

Value* builtin_classify(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "classify");
    /* #421 `classify of t` — classify a trajectory SNAPSHOT (the dict
     * `trajectory of x` builds), so a callee can classify what its CALLER
     * observed: the snapshot crosses the call boundary; the binding slot
     * cannot. One arg → the #294 value-channel label (same classifier as
     * `report_value of x`, including the #422 raw-step signals). Two args
     * `classify of [t, "entropy"]` → the entropy-channel label (same as
     * `report of x`). A non-trajectory argument is a loud EK_TYPE error —
     * classifying an arbitrary value would silently mean "no trajectory". */
    Value *t = arg;
    const char *channel = "value";
    EIGS_VIEW(t_view);   /* function scope: t is read after the if-block (#1665) */
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1) {
        t = slot_view(list_slot(arg, 0), &t_view);
        if (arg->data.list.count >= 2) {
            EIGS_VIEW(view_arg_1);
            Value *ch = list_get_view(arg, 1, &view_arg_1);
            if (!ch || ch->type != VAL_STR || val_str_has_nul(ch) ||
                (strcmp(ch->data.str, "value") != 0 &&
                 strcmp(ch->data.str, "entropy") != 0)) {
                rt_error(EK_VALUE, 0,
                         "classify: channel must be \"value\" or \"entropy\"");
                return make_null();
            }
            channel = ch->data.str;
        }
    }
    ObserverSlot s;
    if (!observer_slot_from_trajectory(&s, t)) {
        rt_error(EK_TYPE, 0, "classify: expected a trajectory snapshot "
                 "(from `trajectory of x`), got %s",
                 t ? val_type_name(t->type) : "null");
        return make_null();
    }
    /* #861: the explicit channels must not route — "entropy" answers from the
     * entropy classifier even for a numeric trajectory (that is the point of
     * asking for it by name); "value" was always the numeric classifier. */
    if (s.v_last && strcmp(channel, "entropy") == 0) {
        observer_slot_dispose(&s);
        rt_error(EK_VALUE, 0, "classify: numeric trajectories have no entropy channel");
        return make_null();
    }
    const char *label = (strcmp(channel, "entropy") == 0)
                        ? observer_slot_report_entropy(&s)
                        : observer_slot_report_value(&s);
    Value *out = make_str(label ? label : "equilibrium");
    observer_slot_dispose(&s);
    return out;
}

/* ---- #865: sticky numeric status ----
 *
 * The finite-number invariant (NaN -> 0, overflow -> +/-1e308) keeps a
 * program running, which is the point, but it kept it running with a
 * plausible number and no way to tell. Two consequences the contract did not
 * mention: reassociation silently changes a result by 292 orders of magnitude
 * ((1e300*1e300)/1e300 is 1e8, not 1e300), and an overflowed value compares
 * equal to itself under further growth, so no in-language predicate could
 * distinguish "this is 1e308" from "this overflowed".
 *
 * These are IEEE-754's sticky exception flags. The results are unchanged —
 * the finite invariant is load-bearing for the JIT's bail comparison, the
 * observer's entropy, `str of`, and the JSON encoders — but the clamp is no
 * longer undetectable. `math_flags` exposes the state-lifetime sticky bits.
 */
Value* builtin_math_flags(Value *arg) {
    REQUIRE_NO_ARG(arg, "math_flags");
    Value *d = make_dict(3);
    /* #1637: each flag is a bool. */
    Value *ov = make_bool((g_math_flags & EIGS_MATH_OVERFLOW) != 0);
    Value *iv = make_bool((g_math_flags & EIGS_MATH_INVALID) != 0);
    Value *uv = make_bool((g_math_flags & EIGS_MATH_UNDERFLOW) != 0);
    dict_set_owned(d, "overflow", ov);
    dict_set_owned(d, "invalid", iv);
    dict_set_owned(d, "underflow", uv);
    return d;
}

static int identity_target(const Value *v) {
    return v && (v->type == VAL_LIST || v->type == VAL_DICT ||
                 v->type == VAL_BUFFER || v->type == VAL_BYTES ||
                 v->type == VAL_TEXT_BUILDER || v->type == VAL_FN ||
                 v->type == VAL_BUILTIN);
}

static Value *builtin_same_object(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "same_object");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count != 2,
              "same_object", "[left, right]", make_null());
    EIGS_VIEW(left);
    EIGS_VIEW(right);
    Value *a = list_get_view(arg, 0, &left);
    Value *b = list_get_view(arg, 1, &right);
    ARG_GUARD(!a || !b, "same_object", "two values", make_null());
    if (identity_target(a) || identity_target(b)) return make_bool(a == b);
    if (a->type != b->type && !(val_is_number(a) && val_is_number(b)))
        return make_bool(0);
    return make_bool(values_equal(a, b));
}

/* Reserve the same single-attachment window for installing a record and
 * promoting a borrowed target. No worker can race collection or promotion. */
static int identity_begin(const char *name) {
    if (!g_vm_multithreaded && eigs_process_single_thread_begin()) return 1;
    rt_error(EK_VALUE, 0, "%s requires single-threaded execution", name);
    return 0;
}

/* Slot zero means unobserved. Keep indices in Values so growing the table
 * cannot invalidate a weak handle or move a target. */
static ObjectIdentity *identity_record(Value *v) {
    EigsState *st = eigs_current->state;
    if (v->identity_slot) return &st->identities[v->identity_slot];
    if (!st->first_free_identity) {
        uint32_t old = st->identity_capacity;
        if (old > UINT32_MAX / 2) return NULL;
        uint32_t cap = old ? old * 2 : 32;
        st->identities = xrealloc_array(st->identities, cap, sizeof(ObjectIdentity));
        st->identity_capacity = cap;
        for (uint32_t i = old ? old : 1; i < cap; ++i) {
            st->identities[i] = (ObjectIdentity){ .next_free = st->first_free_identity };
            st->first_free_identity = i;
        }
    }
    v->identity_slot = st->first_free_identity;
    ObjectIdentity *id = &st->identities[v->identity_slot];
    st->first_free_identity = id->next_free;
    *id = (ObjectIdentity){ .target = v, .owners = 1 };
    return id;
}

static Value *builtin_identity_key(Value *arg) {
    ARG_GUARD(!identity_target(arg), "identity_key", "an object", make_null());
    if (!identity_begin("identity_key")) return make_null();
    ObjectIdentity *id = identity_record(arg);
    int64_t *last = &eigs_current->state->last_identity_key;
    /* First observation order excludes allocator, GC and JIT activity. */
    if (id && !id->key && *last < INT64_MAX) id->key = ++*last;
    int64_t key = id ? id->key : 0;
    eigs_process_single_thread_end();
    if (!key) {
        rt_error(EK_VALUE, 0, "identity_key exhausted");
        return make_null();
    }
    char text[32];
    eigs_int_text(text, sizeof(text), key);
    return make_str(text);
}

static Value *builtin_weak_ref(Value *arg) {
    ARG_GUARD(!identity_target(arg) || arg->type == VAL_BUILTIN,
              "weak_ref", "a container or user function", make_null());
    if (!identity_begin("weak_ref")) return make_null();
    ObjectIdentity *id = identity_record(arg);
    if (!id || id->owners == UINT32_MAX) {
        eigs_process_single_thread_end();
        rt_error(EK_VALUE, 0, "weak_ref exhausted");
        return make_null();
    }
    id->owners++;
    eigs_process_single_thread_end();
    Value *handle = xcalloc(1, sizeof(*handle));
    handle->type = VAL_WEAK;
    handle->refcount = 1;
    handle->identity_slot = arg->identity_slot;
    return handle;
}

static Value *builtin_weak_get(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_WEAK, "weak_get", "a weak reference", make_null());
    /* Replayed weak placeholders have no target in this state. */
    if (!arg->identity_slot) return make_null();
    if (!identity_begin("weak_get")) return make_null();
    ObjectIdentity *id = &eigs_current->state->identities[arg->identity_slot];
    Value *target = id->target;
    /* #3116: a chain of counted edges from a root proves the target live
     * at O(chain) cost; otherwise check the drops since the last drain,
     * and only then collect. */
    if (target && !gc_weak_witness(id, target) && !gc_weak_live_baseline()) {
        /* A candidate pin on an indirect owner can keep the target alive.
         * The argument owns the identity entry through collection, but its
         * borrowed target may clear. Read it again before promotion. */
        gc_collect_cycles();
        target = id->target;
    }
    if (target) val_incref(target);
    eigs_process_single_thread_end();
    return target ? target : make_null();
}

/* type of value — return its runtime label; null is labeled `null`. */
Value* builtin_type(Value *arg) {
    if (!arg) return make_str("null");
    switch (arg->type) {
        case VAL_FLOAT: return make_str("num");
        case VAL_INT: return make_str("num");     /* #1758 (B): one number type at the surface */
        case VAL_STR: return make_str("str");
        case VAL_LIST: return make_str("list");
        case VAL_FN: return make_str("fn");
        case VAL_BUILTIN:   /* #1060: a named native function reports as a user fn */
            return make_str(eigs_native_fn_name(arg->data.builtin) ? "fn" : "builtin");
        case VAL_NULL: return make_str("null");
        case VAL_DICT: return make_str("dict");
        case VAL_BYTES: return make_str("byte_buffer");
        case VAL_BUFFER: return make_str("buffer");
        case VAL_WEAK: return make_str("weak");
        case VAL_TEXT_BUILDER: return make_str("text_builder");
        case VAL_BOOL: return make_str("bool");
    }
    return make_str("null");
}

/* #1758 N7: inspect numeric representation without splitting surface type
 * "num". Every other value, including bool, answers null. */
Value* builtin_num_type(Value *arg) {
    if (arg && arg->type == VAL_INT) return make_str("int");
    if (arg && arg->type == VAL_FLOAT) return make_str("float");
    return make_null();
}

/* Bound JSON nesting depth: each array/object descent is a C recursion, so
 * untrusted input like "[[[[...]]]]" would otherwise exhaust the C stack and
 * crash (SIGSEGV). 200 is far beyond any legitimate document. Shared by the
 * decoder (which has enforced it since #495) and the encoder (#730). */
#define JSON_MAX_DEPTH VALUE_NEST_MAX

/* The encoder walks a Value graph, and a Value graph can contain cycles — the
 * cycle collector exists precisely because it can. `d is {}` then
 * `dict_set of [d, "self", d]` is two lines, and `append of [a, a]` builds one
 * by accident. Without a bound the walk recurses until the C stack is gone: a
 * SIGSEGV, which `try`/`catch` cannot catch because it is not a runtime error.
 *
 * Match the decoder's JSON_MAX_DEPTH limit (#495) so a round trip preserves the
 * maximum nesting depth.
 *
 * Depth rides the C stack rather than a thread-local counter — it cannot leak
 * across a bail-out and it is reentrant for free. Returns 0, or -1 once the
 * limit is hit; every caller propagates so the walk unwinds instead of
 * finishing a truncated document. The entry points turn the -1 into a catchable
 * rt_error rather than emitting `null`: a silently truncated document here
 * would be the exact silent-wrong-answer class the 0.33.0 audit was closing. */
#define JSON_ENCODE_MAX_DEPTH JSON_MAX_DEPTH

/* Data serialization must report malformed bytes, including a truncated final
 * character. Diagnostic JSON is allowed to repair text for display. */
static int json_encode_string(strbuf *out, const char *s, size_t len) {
    const unsigned char *bytes = (const unsigned char *)s;
    for (size_t i = 0; i < len;) {
        if (bytes[i] < 0x80) {
            i++;
            continue;
        }
        int width = eigs_utf8_step(bytes + i, len - i);
        if (width <= 0) {
            rt_error(EK_VALUE, 0, "json_encode: invalid UTF-8 at byte %zu", i);
            return -1;
        }
        i += EIGS_NARROW(size_t, width);
    }
    eigs_json_escape_bytes(out, s, len);
    return 0;
}

static int eigs_json_encode_value(Value *v, strbuf *out, int depth) {
    if (!v || v->type == VAL_NULL || v->type == VAL_FN || v->type == VAL_BUILTIN) {
        strbuf_append(out, "null");
        return 0;
    }
    if ((v->type == VAL_LIST || v->type == VAL_DICT) && depth >= JSON_ENCODE_MAX_DEPTH)
        return -1;
    switch (v->type) {
        case VAL_FLOAT: {
            /* #875: one shared rule with `str of` — exact integers to 2^53
             * bare, otherwise the shortest round-tripping form. The local
             * %d fast path stopped at 2^31 and handed everything above it
             * to %.15g, so integer IDs between 2^31 and 2^53 came back as a
             * different number. */
            /* N13: serialization owns refusal and reports failure, rather
             * than formatting a finite-reader stand-in after an error. */
            double n = VAL_F64_RAW(v);
            if (!isfinite(n)) {
                rt_error(EK_VALUE, 0, "eigs_json_encode_value: expected a finite number");
                return -1;
            }
            char nb[32];
            eigs_num_text(nb, sizeof(nb), n);
            strbuf_append(out, nb);
            break;
        }
        case VAL_INT: {     /* #1758 R1.2a: an int encodes as its exact digits */
            char nb[24];
            eigs_int_text(nb, sizeof(nb), VAL_I64_RAW(v));
            strbuf_append(out, nb);
            break;
        }
        case VAL_STR:
            return json_encode_string(out, v->data.str, val_str_len(v));
        case VAL_TEXT_BUILDER:
            return json_encode_string(out, v->data.text_builder.data ? v->data.text_builder.data : "", v->data.text_builder.len);
        case VAL_BOOL:   /* #1637: JSON's own literals; json_decode gives the bool back */
            strbuf_append(out, v->data.boolean ? "true" : "false");
            break;
        case VAL_LIST: {
            strbuf_append_char(out, '[');
            for (int i = 0; i < v->data.list.count; i++) {
                if (i > 0) strbuf_append_char(out, ',');
                EIGS_VIEW(view_v_i);
                if (eigs_json_encode_value(list_get_view(v, i, &view_v_i), out, depth + 1) != 0)
                    return -1;
            }
            strbuf_append_char(out, ']');
            break;
        }
        case VAL_DICT: {
            eigs_module_ns_sync(v);      /* #1057 whole-dict reader */
            strbuf_append_char(out, '{');
            int first = 1;
            DICT_FOR_EACH(v, i) {
                if (!first) strbuf_append_char(out, ',');
                first = 0;
                if (json_encode_string(out, v->data.dict.keys[i], strlen(v->data.dict.keys[i])) != 0)
                    return -1;
                strbuf_append_char(out, ':');
                EIGS_VIEW(view_v_i);
                if (eigs_json_encode_value(dict_value_get_view(v, i, &view_v_i), out, depth + 1) != 0)
                    return -1;
            }
            strbuf_append_char(out, '}');
            break;
        }
        /* #1758 R1.2a: the `default:` that answered "null" is gone, so a new
         * ValType is a build error here (-Werror=switch) instead of a silent
         * null. These are the types it covered, unchanged: null, fn and
         * builtin (also caught above), and a buffer. */
        case VAL_BYTES:
            strbuf_append(out, "null");
            break;
        case VAL_BUFFER:
            /* Keep the established finite-buffer JSON mapping to null, but
             * apply N13 to its stored doubles inside this encoder too. */
            for (int i = 0; i < v->data.buffer.count; i++) {
                if (!isfinite(v->data.buffer.data[i])) {
                    rt_error(EK_VALUE, 0, "eigs_json_encode_value: expected a finite number");
                    return -1;
                }
            }
            strbuf_append(out, "null");
            break;
        case VAL_NULL:
        case VAL_WEAK:
        case VAL_FN:
        case VAL_BUILTIN:
            strbuf_append(out, "null");
            break;
    }
    return 0;
}

/* Shared by every entry point so the message is written once. */
void value_depth_error(const char *who) {
    rt_error(EK_VALUE, 0,
             "%s: value nests deeper than %d levels "
             "(a self-referential value will always exceed this)",
             who, VALUE_NEST_MAX);
}

Value* builtin_json_encode(Value *arg) {
    strbuf out;
    strbuf_init(&out);
    if (eigs_json_encode_value(arg, &out, 0) != 0) {
        strbuf_free(&out);
        if (!g_has_error) value_depth_error("json_encode");
        return make_null();
    }
    /* #965: the strbuf payload is already charged (reserve growth + finish
     * shortfall); take ownership instead of copying (a copy would charge it twice). */
    Value *result = make_str_owned(strbuf_finish(&out));
    return result;
}

/* Returns NULL on any encoding refusal, with the error already set.
 * Callers must stop before mutation; partial output is never returned. */
char* eigs_json_encode(Value *v) {
    if (g_has_error) return NULL;
    strbuf out;
    strbuf_init(&out);
    if (eigs_json_encode_value(v, &out, 0) != 0) {
        strbuf_free(&out);
        if (!g_has_error) value_depth_error("json_encode");
        return NULL;
    }
    char *result = xstrdup(out.data);
    strbuf_free(&out);
    return result;
}

Value* eigs_json_parse_value(const char *s, int *pos);

/* #495: strict-parse error flag. The recursive-descent parser has no error
 * channel (it returns a Value* and, historically, a partial container on
 * malformed input). This thread-local flag is SET by the parse functions on
 * any malformed condition (unexpected token, truncation, unterminated
 * string, over-deep nesting) and CHECKED only by builtin_json_decode, which
 * raises on it. It is also checked mid-parse by the array/object propagation
 * guards, so it must be CLEAR at the start of every fresh parse — that reset
 * is owned by eigs_json_parse_root (#777), never by individual callers.
 * Callers other than json_decode don't read it after parsing and keep the
 * historical lenient behavior. Thread-local like g_json_depth because JSON
 * parsing is per-thread and non-reentrant across threads. */
static __thread int g_json_parse_err = 0;

/* #724: recoverable-parse flag — a SECOND channel, parallel to
 * g_json_parse_err, for conditions the parser can repair in place: an
 * unpaired surrogate or a malformed \u escape inside a
 * string. Those denote one bad scalar, not a broken document, so the parser
 * substitutes U+FFFD and keeps going. The split matters: the #495
 * propagation checks in eigs_json_parse_array/object abort the container
 * parse on g_json_parse_err, which is right for structural damage (there is
 * nothing sensible past a truncation) but would silently DROP every sibling
 * after the offending string for lenient callers (json_path, ext_http) —
 * trading the old CESU-8-in-one-field bug for a lost-fields bug. Recoverable
 * conditions therefore never touch g_json_parse_err: lenient callers receive
 * the complete document with U+FFFD in the one bad string, and only
 * builtin_json_decode reads this flag to raise under strict decode. A side
 * benefit: a strict decode that raises on a recoverable condition leaves
 * g_json_parse_err CLEAR, so it does not poison the next lenient parse in
 * the same thread. Like g_json_parse_err it is reset by
 * eigs_json_parse_root (#777), never by individual callers. */
static __thread int g_json_parse_recoverable = 0;

/* #777: the one non-recursive entry point for a top-level JSON parse, and
 * the single owner of the parse flags' lifetime. eigs_json_parse_value is
 * recursive, so it cannot clear the flags itself — but the parser CHECKS
 * g_json_parse_err mid-parse (the array element and object first-key
 * propagation guards), so a flag left set by one malformed parse silently
 * truncated arrays and emptied objects for the NEXT caller in the same
 * thread (json_path, ext_http). Per-caller resets are how that bug happened
 * — json_decode remembered, every other caller forgot — so both channels are
 * cleared here instead: this wrapper is the one place that defines "fresh
 * parse". Callers must not touch the flags directly; builtin_json_decode
 * still reads them after the call to decide whether to raise, exactly as
 * before. */
Value* eigs_json_parse_root(const char *s, int *pos) {
    g_json_parse_err = 0;
    g_json_parse_recoverable = 0;
    return eigs_json_parse_value(s, pos);
}

static void eigs_json_skip_ws(const char *s, int *pos) {
    while (s[*pos] && (s[*pos] == ' ' || s[*pos] == '\t' || s[*pos] == '\n' || s[*pos] == '\r'))
        (*pos)++;
}

/* Parse a complete document with json_decode's syntax. C NULL signals a
 * refusal, distinct from JSON null. http_post reports the position for
 * malformed non-empty text and preserves any error raised by the parser. */
Value *eigs_json_parse_complete(const char *s, int *pos) {
    Value *v = eigs_json_parse_root(s, pos);
    eigs_json_skip_ws(s, pos);
    if (g_has_error || g_json_parse_err || g_json_parse_recoverable || s[*pos] != '\0') {
        val_decref(v);
        return NULL;
    }
    return v;
}

/* #724: read exactly four hex digits at s[*pos+1 .. *pos+4] (RFC 8259 §7).
 * On success *pos advances to the fourth digit, the scalar is returned via
 * *out, and the return is 1. On any non-hex digit — including the closing
 * quote or EOF arriving early — *pos is left unchanged and the return is 0.
 * Validating before converting matters: strtoul turns "zzzz" into 0,
 * indistinguishable from a real \u0000 escape, and the old read loop even
 * consumed the closing quote into the hex buffer on a short escape. */
static int eigs_json_read_hex4(const char *s, int *pos, unsigned int *out) {
    unsigned int cp = 0;
    for (int i = 1; i <= 4; i++) {
        char c = s[*pos + i];
        if (c >= '0' && c <= '9') cp = (cp << 4) | EIGS_NARROW(unsigned int, c - '0');
        else if (c >= 'a' && c <= 'f') cp = (cp << 4) | EIGS_NARROW(unsigned int, c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') cp = (cp << 4) | EIGS_NARROW(unsigned int, c - 'A' + 10);
        else return 0;
    }
    *pos += 4;
    *out = cp;
    return 1;
}

/* #880: THE JSON string-body decoder. `s[*pos]` is the first byte after the
 * opening quote; decodes into `out` and leaves *pos past the closing quote.
 *
 * Extracted so the LSP and DAP JSON-RPC readers share it instead of each
 * hand-rolling a five-escape subset. Both of those dropped \r, \b, \f and
 * \uXXXX and re-emitted the backslash verbatim, which made every CRLF
 * document unusable — JSON requires a CR to be escaped, so a Windows client's
 * text arrived with literal backslash-r in it and produced a bogus syntax
 * error and zero real diagnostics. */
static int decode_string_body(const char *s, int *pos, strbuf *out, int allow_nul) {
    int lossless = 1;
    while (s[*pos] && s[*pos] != '"') {
        if (s[*pos] == '\\') {
            (*pos)++;
            /* #776: a backslash as the final byte leaves s[*pos] on the NUL
             * terminator. Stop here — the default arm would append it and the
             * loop-bottom (*pos)++ would step past the NUL, so the loop guard
             * reads one byte off the end of the buffer (heap overflow). An
             * escape with nothing after it is truncation: the unterminated
             * string check below then raises, exactly as in the #304 lexer
             * fix one layer down. */
            if (s[*pos] == '\0') break;
            switch (s[*pos]) {
                case '"': strbuf_append_char(out, '"'); break;
                case '\\': strbuf_append_char(out, '\\'); break;
                case 'n': strbuf_append_char(out, '\n'); break;
                case 'r': strbuf_append_char(out, '\r'); break;
                case 't': strbuf_append_char(out, '\t'); break;
                /* #880: \b and \f are RFC 8259 escapes and were missing
                 * here as well — the default arm dropped the backslash, so
                 * json_decode silently turned "a\bc" into "abc". */
                case 'b': strbuf_append_char(out, '\b'); break;
                case 'f': strbuf_append_char(out, '\f'); break;
                case '/': strbuf_append_char(out, '/'); break;
                case 'u': {
                    unsigned int cp;
                    if (!eigs_json_read_hex4(s, pos, &cp)) {
                        /* #724: malformed escape (non-hex digit, or the
                         * closing quote / EOF before four digits). Strict
                         * decode raises; lenient callers get U+FFFD and the
                         * offending text is parsed normally from here. */
                        g_json_parse_recoverable = 1;
                        lossless = 0;
                        strbuf_append_scalar(out, 0xFFFD);
                        break;
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        /* #724: high surrogate — combine with an immediately
                         * following \uDC00-\uDFFF low-surrogate escape into one
                         * astral scalar (RFC 8259 / Unicode). Otherwise the
                         * surrogate is unpaired: strict raise + lenient
                         * U+FFFD, and the next escape/char parses normally. */
                        unsigned int lo = 0;
                        int paired = 0;
                        if (s[*pos + 1] == '\\' && s[*pos + 2] == 'u') {
                            int p2 = *pos + 2;
                            if (eigs_json_read_hex4(s, &p2, &lo) &&
                                lo >= 0xDC00 && lo <= 0xDFFF) {
                                *pos = p2;
                                paired = 1;
                            }
                        }
                        if (paired) {
                            cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                            strbuf_append_scalar(out, cp);
                        } else {
                            g_json_parse_recoverable = 1;
                            lossless = 0;
                            strbuf_append_scalar(out, 0xFFFD);
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        /* #724: lone low surrogate — strict raise + U+FFFD */
                        g_json_parse_recoverable = 1;
                        lossless = 0;
                        strbuf_append_scalar(out, 0xFFFD);
                    } else if (cp == 0 && !allow_nul) {
                        /* LSP/DAP still use C strings: NUL cannot live in a C-terminated string
                         * (EMBEDDING.md) — strict raise + lenient U+FFFD. */
                        g_json_parse_recoverable = 1;
                        lossless = 0;
                        strbuf_append_scalar(out, 0xFFFD);
                    } else {
                        strbuf_append_scalar(out, cp);
                    }
                    break;
                }
                default: strbuf_append_char(out, s[*pos]); break;
            }
        } else {
            strbuf_append_char(out, s[*pos]);
        }
        (*pos)++;
    }
    if (s[*pos] == '"') (*pos)++;
    else {
        g_json_parse_err = 1;   /* #495: unterminated string (hit EOF) */
        lossless = 0;
    }
    return lossless;
}

int eigs_json_decode_string_body(const char *s, int *pos, strbuf *out) {
    return decode_string_body(s, pos, out, 0);
}

static Value* eigs_json_parse_string(const char *s, int *pos) {
    if (s[*pos] != '"') { g_json_parse_err = 1; return NULL; }   /* #495 */
    (*pos)++;
    strbuf buf;
    strbuf_init(&buf);
    decode_string_body(s, pos, &buf, 1);
    /* #965: decode payload charged (reserve growth + finish shortfall) —
     * take ownership. */
    size_t len = buf.len;
    return make_str_owned_len(strbuf_finish(&buf), len);
}

/* #557: RFC 8259 §6 number grammar — [ minus ] int [ frac ] [ exp ].
 * The old scanner accepted 'e'/'E'/'+' but never the '-' of a negative
 * exponent, so any mainstream producer's scientific notation (Python
 * json.dumps, JS JSON.stringify, serde: "1e-06") failed at the sign —
 * including json_encode's OWN %.15g output for tiny/huge magnitudes.
 * The grammar is scanned exactly; a malformed tail ("1e", "1e+", "1.")
 * sets g_json_parse_err instead of letting atof()/strtod() guess silently.
 * (Deliberately lax vs RFC in one spot: leading zeros ("01") stay
 * accepted, matching the old scanner.)
 *
 * #628: the scanner records the token span [start, p) and hands it straight
 * to strtod for the correctly-rounded double at any length. The previous
 * fixed 63-char numbuf silently DROPPED the tail of long tokens (a padded
 * "1.<60 zeros>e50" decoded to 1, a 70-digit integer to 1e62) while the scan
 * still advanced *pos correctly — so json_decode returned a valid-looking
 * number of the wrong magnitude with rc=0. strtod over the span has no cap.
 * The scanner validated a *decimal* JSON number, so strtod cannot "guess";
 * we still verify strtod's endptr landed exactly on the scanned end. The one
 * way strtod can disagree is a C99 hex-float prefix ("0x1p0"): strtod reads
 * "0x…" as hex, but JSON has no hex numbers so the scanner stops at 'x'. On
 * that (or any) endptr mismatch we re-parse the isolated token, keeping the
 * value tied to the grammar the scanner accepted. `s` is always a
 * NUL-terminated C string (the scanner's own `while (s[p])` loops rely on
 * it), so strtod(s + start) reads within bounds. */
static Value* eigs_json_parse_number(const char *s, int *pos) {
    int start = *pos;
    int p = start;
    if (s[p] == '-') p++;
    if (!isdigit(eigs_char_byte(s[p]))) {
        /* failure is signalled out-of-band via g_json_parse_err; the 0 is a placeholder the caller never reads */
        g_json_parse_err = 1; *pos = p; return make_float(0);
    }
    while (isdigit(eigs_char_byte(s[p]))) p++;
    if (s[p] == '.') {
        p++;
        if (!isdigit(eigs_char_byte(s[p]))) {   /* "1." — frac needs digits */
            /* failure is signalled out-of-band via g_json_parse_err; the 0 is a placeholder the caller never reads */
        g_json_parse_err = 1; *pos = p; return make_float(0);
        }
        while (isdigit(eigs_char_byte(s[p]))) p++;
    }
    if (s[p] == 'e' || s[p] == 'E') {
        p++;
        if (s[p] == '+' || s[p] == '-') p++;
        if (!isdigit(eigs_char_byte(s[p]))) {   /* "1e", "1e+" — exp needs digits */
            /* failure is signalled out-of-band via g_json_parse_err; the 0 is a placeholder the caller never reads */
        g_json_parse_err = 1; *pos = p; return make_float(0);
        }
        while (isdigit(eigs_char_byte(s[p]))) p++;
    }
    int64_t integer;
    if (builtin_decimal_int(s + start, EIGS_NARROW(size_t, p - start), &integer) == 1) {
        *pos = p;
        return make_int(integer);
    }
    char *endp;
    double d = strtod(s + start, &endp);
    if (endp != s + p) {
        /* strtod ran past (or short of) the scanned decimal token — only
         * reachable via a C99 hex-float "0x" prefix, which the JSON scanner
         * stops before. Re-parse just the scanned span so the value matches
         * the grammar the scanner accepted. */
        int n = p - start;
        char *iso = xmalloc(EIGS_NARROW(size_t, n) + 1);
        memcpy(iso, s + start, EIGS_NARROW(size_t, n));
        iso[n] = '\0';
        d = strtod(iso, NULL);
        free(iso);
    }
    *pos = p;
    /* N14/R2.5: JSON has no infinity token. An overflowing decimal is
     * a value error in every caller, independently of arithmetic strictness. */
    if (!isfinite(d)) {
        g_json_parse_err = 1;
        rt_error(EK_VALUE, 0, "JSON number is outside the finite float range");
        return make_null();
    }
    return make_float(d);
}

/* JSON_MAX_DEPTH is defined above the encoder, which shares it (#730).
 * g_json_depth lives on EigsThread (Phase 8); bridge macro from eigenscript.h. */

static Value* eigs_json_parse_array(const char *s, int *pos) {
    (*pos)++;
    Value *list = make_list(8);
    eigs_json_skip_ws(s, pos);
    if (s[*pos] == ']') { (*pos)++; return list; }
    while (s[*pos]) {
        eigs_json_skip_ws(s, pos);
        Value *val = eigs_json_parse_value(s, pos);
        if (val) list_append_owned(list, val);
        if (g_json_parse_err) return list;         /* #495: propagate */
        eigs_json_skip_ws(s, pos);
        if (s[*pos] == ',') { (*pos)++; continue; }
        if (s[*pos] == ']') { (*pos)++; return list; }
        g_json_parse_err = 1;    /* #495: expected ',' or ']' */
        return list;
    }
    g_json_parse_err = 1;        /* #495: hit EOF before ']' (truncated) */
    return list;
}

static Value* eigs_json_parse_object(const char *s, int *pos) {
    (*pos)++;
    Value *dict = make_dict(8);
    eigs_json_skip_ws(s, pos);
    if (s[*pos] == '}') { (*pos)++; return dict; }
    while (s[*pos]) {
        eigs_json_skip_ws(s, pos);
        Value *key = eigs_json_parse_string(s, pos);
        if (!key || val_str_has_nul(key) || g_json_parse_err) {           /* #495: bad/absent key */
            if (key) val_decref(key);
            g_json_parse_err = 1;
            return dict;
        }
        eigs_json_skip_ws(s, pos);
        if (s[*pos] != ':') {                      /* #495: missing colon */
            val_decref(key);
            g_json_parse_err = 1;
            return dict;
        }
        (*pos)++;
        eigs_json_skip_ws(s, pos);
        Value *val = eigs_json_parse_value(s, pos);
        dict_set_owned(dict, key->data.str, val ? val : make_null());
        val_decref(key);   /* dict interns its own copy of the key */
        if (g_json_parse_err) return dict;         /* #495: propagate */
        eigs_json_skip_ws(s, pos);
        if (s[*pos] == ',') { (*pos)++; continue; }
        if (s[*pos] == '}') { (*pos)++; return dict; }
        g_json_parse_err = 1;    /* #495: expected ',' or '}' */
        return dict;
    }
    g_json_parse_err = 1;        /* #495: hit EOF before '}' (truncated) */
    return dict;
}

Value* eigs_json_parse_value(const char *s, int *pos) {
    eigs_json_skip_ws(s, pos);
    if (!s[*pos]) { g_json_parse_err = 1; return make_null(); }  /* #495: value expected, hit EOF */
    /* #3182: a package's manifest is decoded as front-end work, which polls
     * the heap cap between values as a parser does between tokens. */
    if (eigs_reads_manifest() && eigs_compile_exhausted()) {
        g_json_parse_err = 1;
        return make_null();
    }
    if (s[*pos] == '"') return eigs_json_parse_string(s, pos);
    /* Refuse to descend past the nesting limit (stack-exhaustion guard).
     * The enclosing array/object loop breaks on the unconsumed bracket, so
     * parsing terminates cleanly instead of crashing. */
    if (s[*pos] == '[') {
        if (g_json_depth >= JSON_MAX_DEPTH) { g_json_parse_err = 1; return make_null(); }
        g_json_depth++;
        Value *v = eigs_json_parse_array(s, pos);
        g_json_depth--;
        return v;
    }
    if (s[*pos] == '{') {
        if (g_json_depth >= JSON_MAX_DEPTH) { g_json_parse_err = 1; return make_null(); }
        g_json_depth++;
        Value *v = eigs_json_parse_object(s, pos);
        g_json_depth--;
        return v;
    }
    if (s[*pos] == '-' || isdigit(s[*pos])) return eigs_json_parse_number(s, pos);
    if (strncmp(s + *pos, "null", 4) == 0) { *pos += 4; return make_null(); }
    /* #1637: JSON's true/false decode to the bool values. */
    if (strncmp(s + *pos, "true", 4) == 0) { *pos += 4; return make_bool(1); }
    /* this IS how JSON `false` is returned — the parsed VALUE,
     * not a stand-in for a rejected argument. */
    if (strncmp(s + *pos, "false", 5) == 0) { *pos += 5; return make_bool(0); }
    g_json_parse_err = 1;   /* #495: unrecognized token */
    return make_null();
}

Value* builtin_json_decode(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "json_decode")) return make_null();
    if (!arg || arg->type != VAL_STR) {
        rt_error(EK_TYPE, 0, "json_decode requires a string, got %s",
                arg ? val_type_name(arg->type) : "null");
        return make_null();
    }
    /* #495: strict decode. Parse one value via eigs_json_parse_root (#777:
     * the wrapper resets both parse flags), then require that only
     * whitespace remains. A partial container, a truncated
     * document, an unterminated string, over-deep nesting, or trailing
     * garbage after a complete value now raises instead of silently
     * succeeding (which also made a genuine JSON `null` indistinguishable
     * from a parse failure). */
    int pos = 0;
    Value *v = eigs_json_parse_root(arg->data.str, &pos);
    eigs_json_skip_ws(arg->data.str, &pos);
    if (g_json_parse_err || g_json_parse_recoverable ||
        arg->data.str[pos] != '\0') {
        if (v) val_decref(v);
        rt_error(EK_VALUE, 0, "json_decode: invalid JSON at position %d", pos);
        return make_null();
    }
    return v;
}

Value* builtin_coalesce(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "coalesce");
    /* coalesce of [value, default] — returns value unless null */
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2)
        return arg ? arg : make_null();
    ValType type = list_elem_type(arg, 0);
    if (type == VAL_NULL) return list_get_return(arg, 1);
    return list_get_return(arg, 0);
}

/* Escape a string for safe embedding in JSON (keys and values).
 * Shared across builtins.c, eigenscript.c, ext_store.c. */
void eigs_json_escape_string(strbuf *out, const char *s) {
    eigs_json_escape_bytes(out, s, strlen(s));
}

void eigs_json_escape_bytes(strbuf *out, const char *s, size_t len) {
    strbuf_append_char(out, '"');
    for (const char *c = s; c < s + len; c++) {
        switch (*c) {
            case '"':  strbuf_append_n(out, "\\\"", 2); break;
            case '\\': strbuf_append_n(out, "\\\\", 2); break;
            case '\n': strbuf_append_n(out, "\\n", 2); break;
            case '\r': strbuf_append_n(out, "\\r", 2); break;
            case '\t': strbuf_append_n(out, "\\t", 2); break;
            default:
                if (eigs_char_byte(*c) < 0x20) {
                    strbuf_append_fmt(out, "\\u%04x", eigs_char_byte(*c));
                } else {
                    strbuf_append_char(out, *c);
                }
                break;
        }
    }
    strbuf_append_char(out, '"');
}

Value* builtin_json_build(Value *arg) {
    /* json_build of [key1, val1, key2, val2, ...] — properly escaped JSON object */
    /* #971 Phase D: a non-list (a dict, a string) built an empty object.
     * `json_build of null` stays the empty-object idiom in both modes. */
    ARG_GUARD(arg && arg->type != VAL_NULL && arg->type != VAL_LIST,
              "json_build", "a list of alternating keys and values", make_str("{}"));
    if (!arg || arg->type == VAL_NULL) return make_str("{}");   /* no pairs — the empty object */
    int count = arg->data.list.count;
    strbuf out;
    strbuf_init(&out);
    strbuf_append_char(&out, '{');
    for (int i = 0; i + 1 < count; i += 2) {
        if (i > 0) strbuf_append_n(&out, ", ", 2);
        EIGS_VIEW(view_arg_i);
        char *key = value_to_string(list_get_view(arg, i, &view_arg_i));
        eigs_json_escape_bytes(&out, key, rendered_len(list_get_view(arg, i, &view_arg_i), key));
        free(key);
        strbuf_append_n(&out, ": ", 2);
        EIGS_VIEW(view_arg_i_1);
        Value *val = list_get_view(arg, i + 1, &view_arg_i_1);
        if (val_is_number(val)) {
            char nb[32];                              /* #875: the shared rule */
            if (val->type == VAL_INT) eigs_int_text(nb, sizeof(nb), VAL_I64_RAW(val));
            else {
                double n = eigs_float_arg(val, "json_build");
                if (g_has_error) { strbuf_free(&out); return make_null(); }
                eigs_num_text(nb, sizeof(nb), n);
            }
            strbuf_append(&out, nb);
        } else if (!val || val->type == VAL_NULL) {
            strbuf_append(&out, "null");
        } else if (val->type == VAL_BOOL) {   /* #1637: a JSON boolean, not the string "true" */
            strbuf_append(&out, val->data.boolean ? "true" : "false");
        } else if (val->type == VAL_STR) {
            eigs_json_escape_bytes(&out, val->data.str, val_str_len(val));
        } else {
            char *vs = value_to_string(val);
            eigs_json_escape_bytes(&out, vs, rendered_len(val, vs));
            free(vs);
        }
    }
    strbuf_append_char(&out, '}');
    /* #965: the strbuf payload is already charged (reserve growth + finish
     * shortfall) — take ownership. */
    Value *result = make_str_owned(strbuf_finish(&out));
    return result;
}

/* ================================================================
 * GENERIC STRING PRIMITIVES — language-level, no product logic
 * ================================================================ */

Value* builtin_str_lower(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_STR, "str_lower", "a string", make_str(""));
    Value *out = make_str_len(arg->data.str, val_str_len(arg));
    char *s = out->data.str;
    for (char *c = s; c < s + val_str_len(out); c++)
        if (*c >= 'A' && *c <= 'Z') *c += 'a' - 'A';
    return out;
}

/* Search a half-open byte range, including zeroes. */
static const char *find_bytes(const char *p, const char *end, const char *needle, size_t n) {
    if (!n) return p;
    if (n > EIGS_NARROW(size_t, end - p)) return NULL;
    for (; p <= end - n; p++)
        if (*p == needle[0] && !memcmp(p, needle, n)) return p;
    return NULL;
}

/* #316: the string predicates reject non-string operands outright. The old
 * idiom folded them to "" — and an empty needle/prefix/suffix matches
 * everything, so `contains of [[1,2,3], 2]` reported a spurious hit. */
Value* builtin_contains(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "contains");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "contains", "[haystack, needle]", make_bool(0));
    EIGS_VIEW(view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *h = list_get_view(arg, 0, &view_arg_0), *n = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!h || h->type != VAL_STR || !n || n->type != VAL_STR, "contains", "two strings", make_bool(0));
    return make_bool(find_bytes(h->data.str, h->data.str + val_str_len(h), n->data.str, val_str_len(n)) != NULL);
}

Value* builtin_starts_with(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "starts_with");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "starts_with", "[string, prefix]", make_bool(0));
    EIGS_VIEW(view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *s = list_get_view(arg, 0, &view_arg_0), *p = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!s || s->type != VAL_STR || !p || p->type != VAL_STR, "starts_with", "two strings", make_bool(0));
    return make_bool(val_str_len(p) <= val_str_len(s) && memcmp(s->data.str, p->data.str, val_str_len(p)) == 0);
}

Value* builtin_split(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "split");
    const char *str = "", *delim = " ";
    /* #971 Phase D: a non-string subject coerced to "" (so `split of 42` was
     * [""], a plausible one-part answer) and a non-string delimiter fell
     * back to " " silently. Coercion shape — no single stand-in to name —
     * so STRICT_REQUIRE, which raises type_mismatch in every EIGS_STRICT
     * state (#2502). */
    EIGS_VIEW(view_arg_0);
    EIGS_VIEW(view_arg_1);
    STRICT_REQUIRE(!arg || !(arg->type == VAL_STR ||
                             (arg->type == VAL_LIST && arg->data.list.count >= 1 &&
                              list_get_view(arg, 0, &view_arg_0)->type == VAL_STR)),
                   "split", "a string or [string, delimiter]");
    STRICT_REQUIRE(arg->type == VAL_LIST && arg->data.list.count >= 2 &&
                   list_get_view(arg, 1, &view_arg_1)->type != VAL_STR,
                   "split", "a string delimiter");
    if (arg && arg->type == VAL_STR) {
        str = arg->data.str;
    } else if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1) {
        if (list_get_view(arg, 0, &view_arg_0)->type == VAL_STR) str = list_get_view(arg, 0, &view_arg_0)->data.str;
        if (arg->data.list.count >= 2 && list_get_view(arg, 1, &view_arg_1)->type == VAL_STR)
            delim = list_get_view(arg, 1, &view_arg_1)->data.str;
    }
    /* Output-proportional and allowlisted: total output ~ input bytes plus a
     * Value + pointer per part. Uncharged, splitting a large string aborted
     * mid-build before the post-run result-scan could refuse it (blind
     * round, 2026-08-17). Count parts first (cheap strstr scan), charge
     * once, then build. */
    size_t dlen = arg->type == VAL_LIST && arg->data.list.count >= 2
        ? val_str_len(list_get_view(arg, 1, &view_arg_1)) : 1;
    size_t in_len = val_str_len(arg->type == VAL_STR ? arg : list_get_view(arg, 0, &view_arg_0));
    const char *end = str + in_len, *p = str, *found;
    size_t n_parts = 1;
    while (dlen && (found = find_bytes(p, end, delim, dlen))) {
        n_parts++;
        p = found + dlen;
    }
    if (!sandbox_charge(in_len + n_parts * (sizeof(Value) + sizeof(Value *))))
        return make_null();
    Value *list = make_list(0);
    p = str;
    for (;;) {
        found = dlen ? find_bytes(p, end, delim, dlen) : NULL;
        size_t len = EIGS_NARROW(size_t, ((found ? found : end) - p));
        char *seg = xmalloc(len + 1);
        memcpy(seg, p, len);
        seg[len] = 0;
        list_append_owned(list, make_str_owned_len(seg, len));
        if (!found) break;
        p = found + dlen;
    }
    return list;
}

/* scan_ints of text
 * scan_ints of [text, comment_marker]
 *
 * Scans whitespace-delimited signed integer tokens directly in C and returns
 * numeric values. Non-integer tokens are skipped. If comment_marker is a
 * non-empty string, lines whose first non-whitespace character matches its
 * first byte are skipped. */
Value* builtin_scan_ints(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "scan_ints");
    if (reject_nul_args(arg, 0, 2, "scan_ints")) return make_null();
    const char *str = NULL;
    char comment_marker = '\0';

    if (arg && arg->type == VAL_STR) {
        str = arg->data.str;
    } else if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1) {
        EIGS_VIEW(view_arg_0);
        Value *text_val = list_get_view(arg, 0, &view_arg_0);
        if (text_val && text_val->type == VAL_STR) str = text_val->data.str;
        if (arg->data.list.count >= 2) {
            EIGS_VIEW(view_arg_1);
            Value *comment_val = list_get_view(arg, 1, &view_arg_1);
            if (comment_val && comment_val->type == VAL_STR && comment_val->data.str[0])
                comment_marker = comment_val->data.str[0];
        }
    }

    /* #971 Phase D: no string in the argument — a wrong type read as
     * "no tokens". Coercion shape: STRICT_REQUIRE, which raises type_mismatch
     * in every EIGS_STRICT state (#2502). The guard sits ABOVE the make_list:
     * STRICT_REQUIRE returns, so a list allocated first would be abandoned
     * by the raise (see write_bytes in builtins_host.c, which frees instead
     * because its buffer is raw). */
    ARG_GUARD(arg && arg->type == VAL_LIST && arg->data.list.count >= 2 &&
              list_elem_type(arg, 1) != VAL_STR, "scan_ints", "a string comment marker", make_null());
    STRICT_REQUIRE(!str, "scan_ints", "a string or [string, comment_marker]");

    Value *out = make_list(128);
    if (!str) return out;

    const char *p = str;
    int line_leading = 1;
    while (*p) {
        unsigned char ch = eigs_char_byte(*p);
        if (isspace(ch)) {
            if (*p == '\n') line_leading = 1;
            p++;
            continue;
        }

        if (comment_marker && line_leading && *p == comment_marker) {
            while (*p && *p != '\n') p++;
            continue;
        }

        line_leading = 0;
        const char *start = p;
        while (*p && !isspace(eigs_char_byte(*p))) p++;
        int64_t value = 0;
        int valid = builtin_decimal_int(start, EIGS_NARROW(size_t, p - start), &value);
        if (valid < 0) {
            rt_error(EK_VALUE, 0, "scan_ints: integer token '%.*s' is outside int64", EIGS_NARROW(int, p - start), start);
            val_decref(out);
            return make_null();
        }
        if (valid) list_append_owned(out, make_int(value));
    }

    return out;
}


/* scan_int_tokens of text
 * scan_int_tokens of [text, comment_marker]
 *
 * Scans whitespace-delimited tokens directly in C and returns rows of
 * [token_text, line, col, start_offset, end_offset, is_int, value]. This keeps
 * scan_tokens-compatible spans while classifying signed integer tokens in the
 * same pass. Invalid integer tokens keep their text/span, set is_int=0, and
 * use value=0. */
Value* builtin_scan_int_tokens(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "scan_int_tokens");
    if (reject_nul_args(arg, 0, 2, "scan_int_tokens")) return make_null();
    const char *str = NULL;
    char comment_marker = '\0';

    if (arg && arg->type == VAL_STR) {
        str = arg->data.str;
    } else if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1) {
        EIGS_VIEW(view_arg_0);
        Value *text_val = list_get_view(arg, 0, &view_arg_0);
        if (text_val && text_val->type == VAL_STR) str = text_val->data.str;
        if (arg->data.list.count >= 2) {
            EIGS_VIEW(view_arg_1);
            Value *comment_val = list_get_view(arg, 1, &view_arg_1);
            if (comment_val && comment_val->type == VAL_STR && comment_val->data.str[0])
                comment_marker = comment_val->data.str[0];
        }
    }

    /* #971 Phase D: no string in the argument — a wrong type read as
     * "no tokens". Coercion shape: STRICT_REQUIRE, which raises type_mismatch
     * in every EIGS_STRICT state (#2502). The guard sits ABOVE the make_list:
     * STRICT_REQUIRE returns, so a list allocated first would be abandoned
     * by the raise (see write_bytes in builtins_host.c, which frees instead
     * because its buffer is raw). */
    ARG_GUARD(arg && arg->type == VAL_LIST && arg->data.list.count >= 2 &&
              list_elem_type(arg, 1) != VAL_STR, "scan_int_tokens", "a string comment marker", make_null());
    STRICT_REQUIRE(!str, "scan_int_tokens", "a string or [string, comment_marker]");

    Value *out = make_list(128);
    if (!str) return out;

    const char *base = str;
    const char *p = str;
    int line = 1;
    int col = 0;
    int line_leading = 1;

    while (*p) {
        unsigned char ch = eigs_char_byte(*p);
        if (isspace(ch)) {
            if (*p == '\n') {
                line++;
                col = 0;
                line_leading = 1;
            } else {
                col++;
            }
            p++;
            continue;
        }

        if (comment_marker && line_leading && *p == comment_marker) {
            while (*p && *p != '\n') {
                p++;
                col++;
            }
            continue;
        }

        line_leading = 0;
        const char *start = p;
        int token_line = line;
        int token_col = col;
        while (*p && !isspace(eigs_char_byte(*p))) {
            p++;
            col++;
        }

        size_t len = EIGS_NARROW(size_t, p - start);
        char *token = xmalloc(len + 1);
        memcpy(token, start, len);
        token[len] = '\0';

        int64_t int_value = 0;
        int is_int = builtin_decimal_int(start, len, &int_value);

        if (is_int < 0) {
            rt_error(EK_VALUE, 0, "scan_int_tokens: integer token '%s' is outside int64", token);
            free(token);
            val_decref(out);
            return make_null();
        }
        Value *row = make_list(7);
        list_append_owned(row, make_str(token));
        list_append_owned(row, make_int(token_line));
        list_append_owned(row, make_int(token_col));
        list_append_owned(row, make_int((start - base)));
        list_append_owned(row, make_int((p - base)));
        list_append_owned(row, make_int(is_int));
        list_append_owned(row, make_int(int_value));
        list_append_owned(out, row);  /* adopt the freshly-built row */
        free(token);
    }

    return out;
}

Value* builtin_trim(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_STR, "trim", "a string", make_str(""));
    const char *s = arg->data.str;
    /* Keep surrounding whitespace consistent with numeric text parsing. */
    while (*s && builtin_ascii_space(eigs_char_byte(*s))) s++;
    size_t len = val_str_len(arg) - EIGS_NARROW(size_t, s - arg->data.str);
    while (len > 0 && builtin_ascii_space(eigs_char_byte(s[len-1]))) len--;
    return make_str_len(s, len);
}

/* Upper bound on a str_replace result, beyond which it raises rather than
 * attempt the allocation (a pathological count × replacement expansion). */
#define STR_REPLACE_MAX (EIGS_NARROW(size_t, 256) * 1024 * 1024)

Value* builtin_str_replace(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "str_replace");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3, "str_replace", "[string, old, new]", make_str(""));
    const char *str = "", *old_s = "", *new_s = "";
    /* Coercion, not a guard: a non-string element silently stays "" and the
     * search runs over an empty string. STRICT_REQUIRE rather than ARG_GUARD
     * because there is no single stand-in — a non-string `old` makes
     * old_len 0, which returns the ORIGINAL string, while a non-string
     * `string` returns "". Since #2502 both macros raise type_mismatch in
     * every EIGS_STRICT state, so the choice no longer changes behaviour. */
    EIGS_VIEW(view_arg_0);
    EIGS_VIEW(view_arg_1);
    EIGS_VIEW(view_arg_2);
    STRICT_REQUIRE(list_get_view(arg, 0, &view_arg_0)->type != VAL_STR, "str_replace", "a string as its first argument");
    STRICT_REQUIRE(list_get_view(arg, 1, &view_arg_1)->type != VAL_STR, "str_replace", "a string as its second argument");
    STRICT_REQUIRE(list_get_view(arg, 2, &view_arg_2)->type != VAL_STR, "str_replace", "a string as its third argument");
    if (list_get_view(arg, 0, &view_arg_0)->type == VAL_STR) str = list_get_view(arg, 0, &view_arg_0)->data.str;
    if (list_get_view(arg, 1, &view_arg_1)->type == VAL_STR) old_s = list_get_view(arg, 1, &view_arg_1)->data.str;
    if (list_get_view(arg, 2, &view_arg_2)->type == VAL_STR) new_s = list_get_view(arg, 2, &view_arg_2)->data.str;
    size_t old_len = val_str_len(list_get_view(arg, 1, &view_arg_1));
    size_t new_len = val_str_len(list_get_view(arg, 2, &view_arg_2));
    size_t str_len = val_str_len(list_get_view(arg, 0, &view_arg_0));
    if (old_len == 0) return make_str_len(str, str_len);
    /* Count occurrences to size buffer */
    size_t count = 0;
    const char *p = str;
    while ((p = find_bytes(p, str + str_len, old_s, old_len)) != NULL) { count++; p += old_len; }
    /* result_len = str_len + count*(new_len - old_len), computed in size_t.
     * The old int form overflowed count*(new_len-old_len) to a small positive
     * value, undersized the malloc, then overran it. Cap the expansion with a
     * catchable error (as tensor ops cap their sizes) so a pathological
     * blow-up neither overflows nor attempts a multi-gigabyte allocation. */
    size_t result_len;
    if (new_len > old_len) {
        size_t grow = new_len - old_len;
        if (count != 0 && grow > (STR_REPLACE_MAX - str_len) / count) {
            rt_error(EK_LIMIT, 0, "str_replace result too large");
            return make_null();
        }
        result_len = str_len + count * grow;
    } else {
        result_len = str_len - count * (old_len - new_len);
    }
    /* Same class as join: output-proportional, allowlisted, was uncharged —
     * 100MB allocated inside a 1000-byte budget (blind round, 2026-08-17).
     * The 256MB hard cap above stays as the catchable upper bound. */
    if (!sandbox_charge(result_len + 1)) return make_null();
    char *result = xmalloc(result_len + 1);
    char *dst = result;
    p = str;
    while (p < str + str_len) {
        if (EIGS_NARROW(size_t, str + str_len - p) >= old_len && memcmp(p, old_s, old_len) == 0) {
            memcpy(dst, new_s, new_len);
            dst += new_len;
            p += old_len;
        } else {
            *dst++ = *p++;
        }
    }
    *dst = '\0';
    /* #965: result_len+1 was charged above — take ownership, no second charge. */
    return make_str_owned_len(result, result_len);
}


/* ==== BUILTIN: str_upper ==== */
Value* builtin_str_upper(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_STR, "str_upper", "a string", make_str(""));
    Value *out = make_str_len(arg->data.str, val_str_len(arg));
    char *s = out->data.str;
    for (char *c = s; c < s + val_str_len(out); c++)
        if (*c >= 'a' && *c <= 'z') *c -= 'a' - 'A';
    return out;
}

/* ==== BUILTIN: char_at ==== */
/* char_at of [string, index] → single character as string, or "" if out of range.
 * Negative indices count from the end, matching the [] operator (#312). */
Value* builtin_char_at(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "char_at");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "char_at", "[string, index]", make_str(""));
    EIGS_VIEW(view_arg_0);
    Value *str_val = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *idx_val = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!str_val || str_val->type != VAL_STR || !idx_val || !val_is_number(idx_val),
              "char_at", "[string, number]", make_str(""));
    int idx = builtin_c_int(idx_val, "char_at");
    if (g_has_error) return make_null();
    int64_t len = EIGS_NARROW(int64_t, val_str_len(str_val));
    int64_t at = idx;
    if (at < 0) at += len;
    /* Probing beyond either end returns the empty string. Invalid operand
     * types have already been rejected before index normalization. */
    if (at < 0 || at >= len) return make_str("");
    char buf[2] = { str_val->data.str[at], '\0' };
    return make_str_len(buf, 1);
}

/* ==== BUILTIN: ends_with ==== */
Value* builtin_ends_with(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "ends_with");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "ends_with", "[string, suffix]", make_bool(0));
    EIGS_VIEW(view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *sv = list_get_view(arg, 0, &view_arg_0), *xv = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!sv || sv->type != VAL_STR || !xv || xv->type != VAL_STR, "ends_with", "two strings", make_bool(0));
    const char *str = sv->data.str, *suffix = xv->data.str;
    size_t slen = val_str_len(sv), xlen = val_str_len(xv);
    /* a suffix longer than the string is not a suffix of it; 0 is
     * the predicate's answer, not a stand-in for a rejected argument. */
    if (xlen > slen) return make_bool(0);
    return make_bool(memcmp(str + slen - xlen, suffix, xlen) == 0);
}

/* ==== BUILTIN: index_of ==== */
/* index_of of [haystack, needle, start=0] → first byte index at or after start, or -1.
 * Non-string operands
 * raise type_mismatch in every EIGS_STRICT state (#2502), never a
 * fold-to-"" false positive at index 0 (#316). */
Value* builtin_index_of(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "index_of");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "index_of", "[haystack, needle]", make_int(-1));
    EIGS_VIEW(view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *h = list_get_view(arg, 0, &view_arg_0), *n = list_get_view(arg, 1, &view_arg_1);
    /* #1008: the -1 for non-string operands was a deliberate choice (#316 —
     * folding to "" gave a false positive at index 0), so ARG_GUARD took it
     * as its placeholder. Since #2502 a non-string operand raises
     * type_mismatch in every EIGS_STRICT state; -1 is only the miss below. */
    ARG_GUARD(!h || h->type != VAL_STR || !n || n->type != VAL_STR,
              "index_of", "two strings", make_int(-1));
    EIGS_VIEW(view_arg_2);
    int64_t start = arg->data.list.count == 3
        ? eigs_int_arg(list_get_view(arg, 2, &view_arg_2), "index_of") : 0;
    if (g_has_error) return make_null();
    size_t len = val_str_len(h), width = val_str_len(n);
    if (start < 0) start = 0;
    /* Bound the scan by cached lengths. Even measuring the suffix on
     * every call would make a delimiter scanner quadratic. */
    if (EIGS_NARROW(uint64_t, start) <= len) {
        const char *found = find_bytes(h->data.str + start, h->data.str + len, n->data.str, width);
        if (found) return make_int(found - h->data.str);
    }
    /* the requested range contains no match. */
    return make_int(-1);
}

/* ================================================================
 * MATH BUILTINS — trig, rounding, abs
 * ================================================================ */

Value* builtin_sin(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "sin", "a number", make_float(0));
    return make_float(eigs_math_result_named(sin(eigs_arithmetic_float(arg, __func__)), "sin"));
}

Value* builtin_cos(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "cos", "a number", make_float(0));
    return make_float(eigs_math_result_named(cos(eigs_arithmetic_float(arg, __func__)), "cos"));
}

Value* builtin_tan(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "tan", "a number", make_float(0));
    return make_float(eigs_math_result_named(tan(eigs_arithmetic_float(arg, __func__)), "tan"));
}

Value* builtin_asin(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "asin", "a number", make_float(0));
    double x = eigs_arithmetic_float(arg, __func__);
    /* R2.2: IEEE NaN outside the domain; strict retains its named error. */
    if (x < -1.0 || x > 1.0) {
        /* Keep the established strict diagnostic. */
        if (g_strict_arithmetic) { rt_error(EK_VALUE, 0, "asin: argument out of domain [-1, 1]"); return make_float(0); }
        g_math_flags |= EIGS_MATH_INVALID;
    }
    return make_float(eigs_math_result_named(asin(x), "asin"));
}

Value* builtin_acos(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "acos", "a number", make_float(0));
    double x = eigs_arithmetic_float(arg, __func__);
    /* R2.2: IEEE NaN outside the domain; strict retains its named error. */
    if (x < -1.0 || x > 1.0) {
        /* Keep the established strict diagnostic. */
        if (g_strict_arithmetic) { rt_error(EK_VALUE, 0, "acos: argument out of domain [-1, 1]"); return make_float(0); }
        g_math_flags |= EIGS_MATH_INVALID;
    }
    return make_float(eigs_math_result_named(acos(x), "acos"));
}

Value* builtin_atan(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "atan", "a number", make_float(0));
    return make_float(eigs_math_result_named(atan(eigs_arithmetic_float(arg, __func__)), "atan"));
}

Value* builtin_atan2(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "atan2");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "atan2", "[y, x]", make_float(0));
    EIGS_VIEW(view_arg_0);
    Value *y = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *x = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!y || !val_is_number(y) || !x || !val_is_number(x), "atan2", "two numbers", make_float(0));
    return make_float(eigs_math_result_named(atan2(eigs_arithmetic_float(y, __func__), eigs_arithmetic_float(x, __func__)), "atan2"));
}

/* to_int of x — exact int64 conversion, with the bitwise operand rule. */
static Value* builtin_to_int(Value *arg) {
    int64_t value = eigs_int_arg(arg, "to_int");
    if (g_has_error) return make_null();
    return make_int(value);
}

Value* builtin_floor(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "floor", "a number", make_float(0));
    EigsNum n = eigs_arithmetic_number(arg, "floor");
    if (g_has_error) return make_null();
    if (n.is_int) return make_int(n.value.i64);
    double result = eigs_math_result_named(floor(n.value.f64), "floor");
    if (g_has_error) return make_null();
    int64_t integer;
    return num_to_i64_exact(result, &integer) ? make_int(integer) : make_float(result);
}

Value* builtin_ceil(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "ceil", "a number", make_float(0));
    EigsNum n = eigs_arithmetic_number(arg, "ceil");
    if (g_has_error) return make_null();
    if (n.is_int) return make_int(n.value.i64);
    double result = eigs_math_result_named(ceil(n.value.f64), "ceil");
    if (g_has_error) return make_null();
    int64_t integer;
    return num_to_i64_exact(result, &integer) ? make_int(integer) : make_float(result);
}

Value* builtin_round(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "round", "a number", make_float(0));
    EigsNum n = eigs_arithmetic_number(arg, "round");
    if (g_has_error) return make_null();
    if (n.is_int) return make_int(n.value.i64);
    double result = eigs_math_result_named(round(n.value.f64), "round");
    if (g_has_error) return make_null();
    int64_t integer;
    return num_to_i64_exact(result, &integer) ? make_int(integer) : make_float(result);
}

Value* builtin_abs(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "abs", "a number", make_float(0));
    EigsNum n = eigs_arithmetic_number(arg, "abs");
    if (g_has_error) return make_null();
    if (n.is_int) {
        if (n.value.i64 == INT64_MIN) {
            rt_error(EK_VALUE, 0, "abs: int64 overflow");
            return make_null();
        }
        return make_int(n.value.i64 < 0 ? -n.value.i64 : n.value.i64);
    }
    return make_float(eigs_math_result_named(fabs(n.value.f64), "abs"));
}

/* Q8 / RULING R22-1: exact numeric order, with -0.0 before the equivalent
 * class {int 0, +0.0}, and canonical NaN after +inf. Ordering equivalence
 * differs from == only for signed zero and NaN; callers keep equivalent
 * ties stable (sort) or retain the first winning argument (min/max). */
static int builtin_numeric_order(EigsNum a, EigsNum b) {
    if (a.is_int && b.is_int)
        return (a.value.i64 > b.value.i64) - (a.value.i64 < b.value.i64);
    if (!a.is_int && isnan(a.value.f64))
        return b.is_int || !isnan(b.value.f64);
    if (!b.is_int && isnan(b.value.f64)) return -1;
    int cmp;
    if (a.is_int) cmp = eigs_cmp_int_float(a.value.i64, b.value.f64);
    else if (b.is_int) cmp = -eigs_cmp_int_float(b.value.i64, a.value.f64);
    else cmp = (a.value.f64 > b.value.f64) - (a.value.f64 < b.value.f64);
    if (cmp != 0) return cmp;
    int a_negative_zero = !a.is_int && a.value.f64 == 0.0 && signbit(a.value.f64);
    int b_negative_zero = !b.is_int && b.value.f64 == 0.0 && signbit(b.value.f64);
    return b_negative_zero - a_negative_zero;
}

/* A buffer has only floats, so the first NaN settles the result. Like
 * list min/max, selecting a stored value leaves arithmetic flags alone. */
static Value *buffer_minmax(const Value *buffer, int want_max) {
    double best = buffer_read_f64(buffer, 0);
    if (isnan(best)) return make_float(best);
    for (int i = 1; i < buffer->data.buffer.count; i++) {
        double x = buffer_read_f64(buffer, i);
        if (isnan(x)) return make_float(x);
        /* R22-1 orders -0.0 before +0.0 even though they compare equal. */
        if ((want_max ? x > best : x < best) ||
            (x == 0.0 && best == 0.0 && (want_max ? !signbit(x) : signbit(x))))
            best = x;
    }
    return make_float(best);
}

/* #317: min/max are N-ary reductions over a flat list of numbers — the old
 * code silently read only items[0..1] (`max of [1,2,3]` was 2) and returned 0
 * for a 1-element list. A single bare number returns itself (mirrors `sum`);
 * empty input raises (R1.6b-D2); a non-number element raises with its
 * index and type rather than inventing a partial answer (#1649). */
static Value* minmax_reduce(Value *arg, int want_max) {
    const char *who = want_max ? "max" : "min";
    if (arg && val_is_number(arg)) {
        EigsNum n;
        if (!eigs_number_read(arg, &n, who)) return make_null();
        return g_has_error ? make_null() : builtin_number_value(n);
    }
    /* Keep the public guard names literal for the source/probe census. */
    int is_buffer = arg && arg->type == VAL_BUFFER;
    if (want_max) {
        ARG_GUARD(!arg || (!is_buffer && arg->type != VAL_LIST),
                  "max", "a number or a list of numbers", make_float(0));
    } else {
        ARG_GUARD(!arg || (!is_buffer && arg->type != VAL_LIST),
                  "min", "a number or a list of numbers", make_float(0));
    }
    /* R1.6b-D2: no winner exists for an empty reduction, in either call
     * form and either strict mode. C2's integer identity belongs to sum. */
    int count = is_buffer ? arg->data.buffer.count : arg->data.list.count;
    if (count < 1) {
        rt_error(EK_VALUE, 0, "%s: expected at least one number", who);
        return make_null();
    }
    if (is_buffer) return buffer_minmax(arg, want_max);
    EigsNum best = {0};
    for (int i = 0; i < count; i++) {
        EIGS_VIEW(view_arg_i);
        Value *v = list_get_view(arg, i, &view_arg_i);
        if (!v || !val_is_number(v)) {
            rt_error(EK_TYPE, 0, "%s: element %d is %s (expected a number)",
                     who, i, val_type_name(v ? v->type : VAL_NULL));
            return make_null();
        }
        EigsNum n;
        if (!eigs_number_read(v, &n, who)) return make_null();
        if (g_has_error) return make_null();
        /* Q8: NaN propagates from any position, but every later element must
         * still be validated so a NaN cannot hide a non-number argument. */
        if (!n.is_int && isnan(n.value.f64)) { best = n; continue; }
        if (i && !best.is_int && isnan(best.value.f64)) continue;
        int cmp = i ? builtin_numeric_order(n, best) : 0;
        if (!i || (want_max ? cmp > 0 : cmp < 0)) best = n;
    }
    return builtin_number_value(best);
}

Value* builtin_min(Value *arg) { return minmax_reduce(arg, 0); }

Value* builtin_max(Value *arg) { return minmax_reduce(arg, 1); }

Value* builtin_pi(Value *arg) {
    REQUIRE_NO_ARG(arg, "pi");
    return make_float(3.14159265358979323846);
}

/* ================================================================
 * SYSTEM BUILTINS — random, args, paths, filesystem
 * ================================================================ */

static int g_random_seeded = 0;
static pthread_once_t g_random_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_random_lock = PTHREAD_MUTEX_INITIALIZER;

static void random_seed_once(void) {
    if (__atomic_load_n(&g_random_seeded, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_random_lock);
    if (__atomic_load_n(&g_random_seeded, __ATOMIC_ACQUIRE)) {
        pthread_mutex_unlock(&g_random_lock);
        return;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
#if EIGENSCRIPT_FREESTANDING
    srand48(ts.tv_sec ^ ts.tv_nsec);   /* no pids on bare metal */
#else
    srand48(ts.tv_sec ^ ts.tv_nsec ^ getpid());
#endif
    __atomic_store_n(&g_random_seeded, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_random_lock);
}

void eigs_ensure_random_seeded(void) {
    if (__atomic_load_n(&g_random_seeded, __ATOMIC_ACQUIRE)) return;
    pthread_once(&g_random_once, random_seed_once);
}

double eigs_random_double(void) {
    eigs_ensure_random_seeded();
    pthread_mutex_lock(&g_random_lock);
    double result = drand48();
    pthread_mutex_unlock(&g_random_lock);
    return result;
}

long eigs_random_long(void) {
    eigs_ensure_random_seeded();
    pthread_mutex_lock(&g_random_lock);
    long result = lrand48();
    pthread_mutex_unlock(&g_random_lock);
    return result;
}

/* random of null → float in [0, 1) */
Value* builtin_random(Value *arg) {
    REQUIRE_NO_ARG(arg, "random");
    /* Seed is part of the live source so a replay take / fail-loud raise
     * does not race g_random_seeded (#1142 TSan on two workers under
     * EIGS_REPLAY). */
    TRACE_NONDET_RET("random", make_float(eigs_random_double()));
}

/* random_int of [lo, hi] → integer in [lo, hi] inclusive */
Value* builtin_random_int(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "random_int");
    /* Reject a malformed range before taking or recording a random value. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "random_int", "[lo, hi]", make_float(0));
    EIGS_VIEW(view_arg_0);
    Value *lo = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *hi = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!lo || !val_is_number(lo) || !hi || !val_is_number(hi),
              "random_int", "numeric bounds", make_float(0));
    int64_t lo_i = eigs_int_arg(lo, "random_int");
    int64_t hi_i = eigs_int_arg(hi, "random_int");
    if (g_has_error) return make_null();
    if (hi_i < lo_i) TRACE_NONDET_RET("random_int", make_int(lo_i));
    /* Unsigned subtraction handles all int64 bounds; span zero is 2^64. */
    uint64_t span = eigs_i64_bits(hi_i) - eigs_i64_bits(lo_i) + 1;
    if (span == 0 || span > EIGS_NARROW(uint64_t, INT32_MAX) + 1) {
        rt_error(EK_VALUE, 0,
                 "random_int: range span %llu exceeds 2^31 (lrand48 supplies 31 bits)",
                 (unsigned long long)span);
        return make_null();
    }
    TRACE_NONDET_RET("random_int", make_int(lo_i + (eigs_random_long() % EIGS_NARROW(int64_t, span))));
}

/* The one way to seed the shared stream: `seed_random` and the CLI's
 * EIGS_SEED_RANDOM (#2120, src/main.c) both come through here. */
void eigs_seed_random(int64_t seed) {
    uint64_t bits = eigs_i64_bits(seed);
    pthread_mutex_lock(&g_random_lock);
    if (bits <= UINT32_MAX) {
        srand48((long)seed);
    } else {
        /* srand48 reads 32 bits (#1886): mix all 64 into the 48-bit state. */
        uint64_t z = bits + UINT64_C(0x9E3779B97F4A7C15);
        z = (z ^ (z >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
        z = (z ^ (z >> 27)) * UINT64_C(0x94D049BB133111EB);
        z ^= z >> 31;
        unsigned short state[3] = {
            EIGS_NARROW(unsigned short, z & 0xFFFF), EIGS_NARROW(unsigned short, ((z >> 16) & 0xFFFF)),
            EIGS_NARROW(unsigned short, ((z >> 32) & 0xFFFF))};
        seed48(state);
    }
    __atomic_store_n(&g_random_seeded, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_random_lock);
}

/* seed_random of n → seeds the RNG, returns true */
Value* builtin_seed_random(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "seed_random", "a number", make_bool(0));
    int64_t seed = eigs_int_arg(arg, "seed_random");
    if (g_has_error) return make_null();
    eigs_seed_random(seed);
    return make_bool(1);
}


/* ---- Command-line arguments ---- */
static int g_argc = 0;
static char **g_argv = NULL;

void eigenscript_set_args(int argc, char **argv) {
    g_argc = argc;
    g_argv = argv;
}

/* args of null → list of command-line arguments (after the script name).
 *
 * argv is a nondeterminism source across invocations (the closed-world
 * replay invariant, #471): a program that branches on args records under
 * one argv and would silently diverge when replayed under another. So the
 * built list rides the tape as one N record and replay serves the recorded
 * list regardless of the live argv. The construction happens before the
 * return value exists, so this uses the TAKE/RECORD pair rather than
 * TRACE_NONDET_RET — under replay the early TAKE short-circuits before the
 * list is built, avoiding both the wasted work and the abandoned (leaked)
 * live list. */
Value* builtin_args(Value *arg) {
    REQUIRE_NO_ARG(arg, "args");
    TRACE_NONDET_TAKE("args");
    Value *list = make_list(g_argc > 2 ? g_argc - 2 : 0);
    /* g_argv[0] = eigenscript, g_argv[1] = script.eigs, g_argv[2..] = user args */
    for (int i = 2; i < g_argc; i++) {
        list_append_owned(list, make_str(g_argv[i]));
    }
    TRACE_NONDET_RECORD("args", list);
}

/* ---- Path manipulation ---- */

/* path_join of [a, b] → "a/b" */
Value* builtin_path_join(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "path_join");
    if (reject_nul_args(arg, 0, 2, "path_join")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "path_join", "[a, b]", make_str(""));
    EIGS_VIEW(view_arg_0);
    Value *a = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *b = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!a || a->type != VAL_STR || !b || b->type != VAL_STR, "path_join", "two strings", make_str(""));
    size_t alen = val_str_len(a);
    size_t blen = val_str_len(b);
    /* Skip trailing slash on a, skip leading slash on b */
    size_t strip_a = (alen > 0 && a->data.str[alen-1] == '/') ? 1 : 0;
    size_t skip_b = (blen > 0 && b->data.str[0] == '/') ? 1 : 0;
    size_t rlen = (alen - strip_a) + 1 + (blen - skip_b);
    char *buf = xmalloc(rlen + 1);
    memcpy(buf, a->data.str, alen - strip_a);
    buf[alen - strip_a] = '/';
    memcpy(buf + alen - strip_a + 1, b->data.str + skip_b, blen - skip_b);
    buf[rlen] = '\0';
    Value *r = make_str(buf);
    free(buf);
    return r;
}

/* path_dir of "a/b/c.txt" → "a/b" */
Value* builtin_path_dir(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "path_dir")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "path_dir", "a string", make_str(""));
    const char *s = arg->data.str;
    const char *last = strrchr(s, '/');
    if (!last) return make_str(".");
    if (last == s) return make_str("/");
    size_t len = EIGS_NARROW(size_t, last - s);
    char *buf = xmalloc(len + 1);
    memcpy(buf, s, len);
    buf[len] = '\0';
    Value *r = make_str(buf);
    free(buf);
    return r;
}

/* path_base of "a/b/c.txt" → "c.txt" */
Value* builtin_path_base(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "path_base")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "path_base", "a string", make_str(""));
    const char *s = arg->data.str;
    const char *last = strrchr(s, '/');
    return make_str(last ? last + 1 : s);
}

/* path_ext of "a/b/c.txt" → ".txt" */
Value* builtin_path_ext(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "path_ext")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "path_ext", "a string", make_str(""));
    const char *base = strrchr(arg->data.str, '/');
    const char *s = base ? base + 1 : arg->data.str;
    const char *dot = strrchr(s, '.');
    return make_str(dot ? dot : "");
}


/* ================================================================
 * GENERIC HTTP CLIENT — language-level, no product logic
 * ================================================================ */


/* ================================================================
 * JSON PATH — dot-notation extraction from nested JSON
 * ================================================================ */

/* Slot-native object-list lookup used only by json_path. */
static Value* json_path_obj_view(Value *obj, const char *key, EigsView *view) {
    if (!obj || obj->type != VAL_LIST) return NULL;
    for (int i = 0; i + 1 < obj->data.list.count; i += 2) {
        EIGS_VIEW(view_obj_i);
        Value *k = list_get_view(obj, i, &view_obj_i);
        if (k && k->type == VAL_STR && strcmp(k->data.str, key) == 0)
            return list_get_view(obj, i + 1, view);
    }
    return NULL;
}

Value* builtin_json_path(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "json_path");
    if (reject_nul_args(arg, 0, 2, "json_path")) return make_null();
    /* json_path of [json_string, "dot.path"] -> text, or null for JSON null or a missing path */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "json_path", "[json_string, path]", make_null());
    ARG_GUARD(list_elem_type(arg, 0) != VAL_STR || list_elem_type(arg, 1) != VAL_STR,
              "json_path", "[json string, path string]", make_null());
    const char *json_str = "", *path = "";
    EIGS_VIEW(view_arg_0);
    if (list_get_view(arg, 0, &view_arg_0)->type == VAL_STR) json_str = list_get_view(arg, 0, &view_arg_0)->data.str;
    EIGS_VIEW(view_arg_1);
    if (list_get_view(arg, 1, &view_arg_1)->type == VAL_STR) path = list_get_view(arg, 1, &view_arg_1)->data.str;

    /* #507: reject empty path segments (a leading/trailing dot or a `..`).
     * strtok silently skips them, so "a..b", ".a" and "a." used to resolve
     * as if the empty piece weren't there — masking a malformed path. An
     * entirely empty path ("") still means the root document. */
    if (path[0] != '\0') {
        size_t plen = strlen(path);
        if (path[0] == '.' || path[plen - 1] == '.' || strstr(path, "..")) {
            rt_error(EK_VALUE, 0, "json_path: empty path segment in '%s'", path);
            /* the rt_error above already raised */
            return make_null();
        }
    }

    int pos = 0;
    Value *root = eigs_json_parse_root(json_str, &pos);   /* #777: fresh parse */
    if (g_has_error) {
        val_decref(root);
        return make_null();
    }
    /* Validate the entire document before walking it. A malformed
     * document must raise even if the requested field was parsed. */
    {
        int end = pos;
        eigs_json_skip_ws(json_str, &end);
        if (!root || g_json_parse_err || g_json_parse_recoverable ||
            json_str[end] != '\0') {
            if (root) val_decref(root);
            rt_error(EK_VALUE, 0, "json_path: invalid JSON at position %d", end);
            return make_null();
        }
    }
    /* the block above raises on every parse failure, a NULL root
     * included, so this return is not reached; it only keeps the walk below
     * from reading a NULL root. */
    if (!root) return make_null();
    Value *current = root;   /* walks borrowed children of root */
    EIGS_VIEW(current_view);

    char path_copy[1024];
    strncpy(path_copy, path, sizeof(path_copy) - 1);
    path_copy[sizeof(path_copy) - 1] = '\0';
    char *saveptr;
    char *segment = strtok_r(path_copy, ".", &saveptr);

    while (segment && current) {
        if (current->type == VAL_DICT) {
            current = dict_get_view(current, segment, &current_view);
            /* key absent from the object — "no value at that path" is
             * this function's documented result. */
            if (!current) { val_decref(root); return make_null(); }
        } else if (current->type == VAL_LIST) {
            /* Array — try numeric index */
            char *endp;
            long idx = strtol(segment, &endp, 10);
            if (*endp == '\0') {
                /* Numeric: treat as array index */
                /* Arrays from json_decode are VAL_LIST with sequential elements */
                if (idx >= 0 && idx < current->data.list.count) {
                    current = list_get_view(current, EIGS_NARROW(int, idx), &current_view);
                } else {
                    /* array index out of range — no value at that path */
                    val_decref(root); return make_null();
                }
            } else {
                /* String key: treat as object lookup */
                current = json_path_obj_view(current, segment, &current_view);
                /* key absent — no value at that path */
                if (!current) { val_decref(root); return make_null(); }
            }
        } else {
            /* a scalar cannot be descended into; the path does not
             * resolve, which is the documented null result. */
            val_decref(root); return make_null();
        }
        segment = strtok_r(NULL, ".", &saveptr);
    }

    /* the walk ended on nothing — no value at that path */
    if (!current) { val_decref(root); return make_null(); }
    if (current->type == VAL_STR) {
        Value *r = make_str_len(current->data.str, val_str_len(current));
        val_decref(root);
        return r;
    }
    if (val_is_number(current)) {
        char buf[64];
        if (current->type == VAL_INT) eigs_int_text(buf, sizeof(buf), VAL_I64_RAW(current));
        else {
            double n = eigs_float_arg(current, "json_path");
            if (g_has_error) { val_decref(root); return make_null(); }
            eigs_num_text(buf, sizeof(buf), n);   /* #875 */
        }
        val_decref(root);
        return make_str(buf);
    }
    /* Preserve JSON null separately from an empty string. */
    if (current->type == VAL_NULL) { val_decref(root); return make_null(); }
    /* For complex types, json_encode them */
    strbuf out;
    strbuf_init(&out);
    if (eigs_json_encode_value(current, &out, 0) != 0) {
        strbuf_free(&out);
        val_decref(root);
        if (!g_has_error) value_depth_error("json_path");
        return make_null();
    }
    /* #965: the strbuf payload is already charged (reserve growth + finish
     * shortfall) — take ownership. */
    Value *r = make_str_owned(strbuf_finish(&out));
    val_decref(root);
    return r;
}


const char *eigs_current_file_dir(void) {
    if (eigs_current && eigs_current->vm && g_vm.frame_count > 0) {
        EigsChunk *chunk = g_vm.frames[g_vm.frame_count - 1].chunk;
        if (chunk->src && chunk->src->resolve_dir) return chunk->src->resolve_dir;
    }
    return g_import_resolve_dir[0] ? g_import_resolve_dir : g_script_dir;
}


/* ================================================================
 * THIN BUILTINS — individual capabilities for .eigs orchestration
 * ================================================================ */


/* ================================================================
 * CORE PLATFORM BUILTINS (always available)
 * ================================================================ */


Value* builtin_env_get(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "env_get")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "env_get", "a string name", make_str(""));
    const char *val = getenv(arg->data.str);
    TRACE_NONDET_RET("env_get", (val ? make_str(val) : make_null()));
}


/* Issue #148 — subprocess and channel builtins cannot be safely replayed.
 * Forking real children, draining real fds, and waking real channel
 * waiters under EIGS_REPLAY would let a recorded script re-run its
 * side effects against a tape that does not carry the host-side causal
 * structure (child exit codes, channel ordering, syscall errnos).
 * Wrapping these with TRACE_NONDET_TAKE is not enough — the value the
 * tape carries does not pin down the host state — so the contract is
 * "fail loudly" at the boundary. Documented in docs/reference/TRACE.md. */
int replay_blocks(const char *fn, const char *boundary) {
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0,
            "%s: not replayable under EIGS_REPLAY (%s boundary; "
            "see docs/reference/TRACE.md)", fn, boundary);
        return 1;
    }
    return 0;
}


/* Free a TokenList's malloc'd storage (token array and str_vals) */
void free_tokenlist(TokenList *tl) {
    for (int i = 0; tl->tokens && i < tl->count; i++) {
        if (tl->tokens[i].str_val) {
            free(tl->tokens[i].str_val);
            tl->tokens[i].str_val = NULL;
        }
    }
    free(tl->tokens);
    free(tl->literal_spans);
    free(tl->line_depths);
    tl->tokens = NULL;
    tl->literal_spans = NULL;
    tl->line_depths = NULL;
    tl->count = 0;
    tl->literal_count = tl->literal_capacity = 0;
    tl->line_depth_count = 0;
}

/* #1322: user code that receives the lexer's tokens (tokenize_with_names) sees the f-string lowering's conversion as `str`, its
 * round-trip-valid spelling, never the reserved `_#fstr`: a detokenized
 * `_#fstr` comments out the rest of its line. Mapped rather than dropped --
 * the rest of the lowering (parens, `+`, literal segments) is synthetic too,
 * and omitting it would erase the f-string from the stream. */
void tokenlist_user_spelling(TokenList *tl) {
    for (int i = 0; i < tl->count; i++) {
        Token *t = &tl->tokens[i];
        if (t->synth && t->type == TOK_IDENT && eigs_name_is_reserved(t->str_val)) {
            free(t->str_val);
            t->str_val = xstrdup("str");
        }
    }
}

/* ==== BUILTIN: token_name ==== */
/* token_name of id → string name of token type (for display) */
Value* builtin_token_name(Value *arg) {
    /* #971 Phase D: "?" is the documented answer for an UNKNOWN id (below);
     * for a non-number it was laundering a type mistake into that answer. */
    ARG_GUARD(!arg || !val_is_number(arg), "token_name", "a token id", make_str("?"));
    int id = builtin_c_int(arg, "token_name");
    if (g_has_error) return make_null();
    static const char *names[] = {
        "NUM", "STR", "IDENT",
        "IS", "OF", "DEFINE", "AS",
        "IF", "ELSE", "ELIF", "LOOP", "WHILE",
        "RETURN", "AND", "OR", "NOT",
        "FOR", "IN", "NULL",
        "WHAT", "WHO", "WHEN", "WHERE", "WHY", "HOW",
        "CONVERGED", "STABLE", "IMPROVING", "OSCILLATING", "DIVERGING", "EQUILIBRIUM", "CHAOTIC",
        "TRY", "CATCH", "BREAK", "CONTINUE", "IMPORT",
        "MATCH", "CASE",
        "UNOBSERVED",
        "LOCAL",
        "+", "-", "*", "/", "%",
        "<", ">", "<=", ">=", "==", "!=", "=",
        "(", ")", "[", "]",
        ",", ":", ".",
        "{", "}",
        "|>", "=>",
        "&", "|", "^", "<<", ">>", "~",
        "+=", "-=", "*=", "/=", "%=",
        "&=", "|=", "^=", "<<=", ">>=",
        "NEWLINE", "INDENT", "DEDENT",
        "EOF"
    };
    if (id >= 0 && id < EIGS_NARROW(int, (sizeof(names) / sizeof(names[0])))) return make_str(names[id]);
    return make_str("?");
}


/* ==== BUILTIN: state_at ==== */
/* state_at(line) → dict of every tracked binding's value at <line>, or
 * null if the line argument isn't a number. Phase 4 backward-state query;
 * the dict snapshot it returns is independent of subsequent program state. */
Value* builtin_state_at(Value *arg) {
    BOOL_REFUSE(arg, "state_at");
    ARG_GUARD(!arg || !val_is_number(arg), "state_at", "a line number", make_null());
    int line = builtin_c_int(arg, "state_at");
    if (g_has_error) return make_null();
    Value *d = trace_state_at(line);
    return d ? d : make_null();
}

/* ==== BUILTIN: secure_equals ==== */
/* secure_equals of [a, b] → true if the two strings are equal, else false.
 * Constant-time in the *contents*: it always scans the full length and folds
 * every byte into the result, so it does not short-circuit on the first
 * differing byte the way `==`/strcmp do. Use it for comparing secrets
 * (tokens, password hashes) to avoid leaking how many leading bytes matched
 * via timing. (Length is not treated as secret — it is folded in but the
 * loop runs over the longer operand.) */
Value* builtin_secure_equals(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "secure_equals");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "secure_equals", "[string, string]", make_bool(0));
    EIGS_VIEW(view_arg_0);
    Value *a = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *b = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!a || !b || a->type != VAL_STR || b->type != VAL_STR, "secure_equals", "two strings", make_bool(0));
    const char *sa = a->data.str ? a->data.str : "";
    const char *sb = b->data.str ? b->data.str : "";
    size_t la = val_str_len(a), lb = val_str_len(b);
    size_t n = la > lb ? la : lb;
    /* volatile accumulator so the compiler cannot turn this into an early-out */
    volatile unsigned char diff = EIGS_NARROW(unsigned char, la != lb);
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = i < la ? eigs_char_byte(sa[i]) : 0;
        unsigned char cb = i < lb ? eigs_char_byte(sb[i]) : 0;
        diff |= EIGS_NARROW(unsigned char, ca ^ cb);
    }
    return make_bool(diff == 0);
}

/* ==== BUILTIN: http_request_headers ==== */
/* http_request_headers of null → request line and header lines, without the body.
 * Only meaningful during HTTP request handling. */

/* ==== BUILTIN: http_request_header ==== */
/* http_request_header of name → matching field values in order as a list.
 * ASCII case ignored, space/tab trimmed. Requires an answering thread. */

/* ==== BUILTIN: chr ==== */
/* chr of byte → one raw byte; chr of [codepoint, "utf8"] → encoded scalar.
 * Both forms encode zero as a single NUL byte (#2740). */
Value* builtin_chr(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "chr");
    if (reject_nul_args(arg, 1, 2, "chr")) return make_null();
    int utf8 = arg && arg->type == VAL_LIST;
    EIGS_VIEW(scalar_view);
    if (utf8) {
        EIGS_VIEW(view_arg_1);
        Value *mode = arg->data.list.count == 2 ? list_get_view(arg, 1, &view_arg_1) : NULL;
        if (!mode || mode->type != VAL_STR || strcmp(mode->data.str, "utf8") != 0) {
            rt_error(EK_TYPE, 0, "chr requires [codepoint, \"utf8\"]");
            return make_null();
        }
        arg = list_get_view(arg, 0, &scalar_view);
    }
    if (!arg || !val_is_number(arg)) {
        rt_error(EK_TYPE, 0, "chr requires a number");
        return make_null();
    }
    int64_t num = eigs_int_arg(arg, "chr");
    if (g_has_error) return make_null();
    if (num == 0) return make_str_len("", 1);
    if (utf8) {
        if (num < 0 || num > 0x10FFFF || (num >= 0xD800 && num <= 0xDFFF)) {
            rt_error(EK_VALUE, 0, "chr: %lld is outside the Unicode scalar range", (long long)num);
            return make_null();
        }
        strbuf out;
        strbuf_init(&out);
        strbuf_append_scalar(&out, EIGS_NARROW(unsigned int, num));
        return make_str_owned(strbuf_finish(&out));
    }
    if (num < 0 || num > 255) {
        rt_error(EK_VALUE, 0, "chr requires an integer byte in 0..255 (got %lld); for a codepoint use utf8_encode (lib/utf8.eigs)", (long long)num);
        return make_null();
    }
    char buf[2] = { eigs_byte_char(EIGS_NARROW(unsigned char, num)), '\0' };
    return make_str(buf);
}

/* ==== BUILTIN: hex ==== */
/* hex of n → uppercase hex string, minimal digits ("0" for 0).
 * hex of [n, nibbles] → zero-padded to at least `nibbles` digits.
 * n must be a non-negative int64 integer (N5); anything else
 * raises — hex of a fraction or a negative has no single right answer
 * and silently picking one is the #316/#368 tolerance class.
 * Demanded by the emulator repos (DMG GAP-DMG-010): addresses/opcodes/
 * registers all want hex diagnostics and every consumer hand-rolled it. */
Value* builtin_hex(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "hex");
    int64_t num, width = 0;
    if (arg && val_is_number(arg)) {
        num = eigs_int_arg(arg, "hex");
    } else if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2) {
        num = eigs_list_int(arg, 0, "hex");
        width = eigs_list_int(arg, 1, "hex");
    } else {
        rt_error(EK_TYPE, 0, "hex requires a number or [number, nibbles]");
        return make_null();
    }
    if (g_has_error) return make_null();
    if (num < 0) {
        rt_error(EK_VALUE, 0, "hex requires a non-negative integer");
        return make_null();
    }
    if (width < 0) width = 0;
    if (width > 16) width = 16;
    char buf[24];
    snprintf(buf, sizeof(buf), "%0*llX", EIGS_NARROW(int, width), EIGS_NARROW(unsigned long long, num));
    return make_str(buf);
}

/* ==== BUILTIN: ord ==== */
/* ord of s → first byte of s as integer (0..255), or -1 on an empty string
 * (a non-string raises type_mismatch in every EIGS_STRICT state, #2502) */
Value* builtin_ord(Value *arg) {
    /* #1008: this was ONE condition carrying two different verdicts — a
     * non-string argument (a mistake) OR an empty string (the documented
     * answer). The classifier never revisits a site that carries a decision,
     * so tagging it either way would have blessed the other half; split, per
     * the same rule that #1008 applied to sum/mean/norm. Since #2502 the
     * non-string half raises type_mismatch in every EIGS_STRICT state; only
     * the empty string answers -1. */
    ARG_GUARD(!arg || arg->type != VAL_STR || !arg->data.str,
              "ord", "a string", make_float(-1));
    /* an empty string has no first byte, so -1 is ord's documented
     * result for it, not a rejected argument. */
    if (!val_str_len(arg)) return make_int(-1);
    return make_int(eigs_char_byte(arg->data.str[0]));
}

/* ==== BUILTIN: try_parse ==== */
/* try_parse of string → true if valid EigenScript syntax, false if not.
 * Tokenizes and parses without executing. Suppresses parse diagnostics. */
Value* builtin_try_parse(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "try_parse")) return make_null();
    /* The wrong-TYPE half is a mistake; the parse-FAILED half below is the
     * documented answer. Phase A's writeup used `try_parse of "!!!"` as its
     * example of a 0 that is an answer — that is the string path, which is
     * untouched here. Handing `try_parse` a number is not that. */
    ARG_GUARD(!arg || arg->type != VAL_STR, "try_parse", "a string", make_bool(0));
    const char *src = arg->data.str;
    /* empty source is not valid EigenScript syntax; 0 is the
     * documented result ("1 if valid, 0 if not"), the same channel a
     * syntactically bad program uses. */
    if (!src || !src[0]) return make_bool(0);

    eigs_diag_suppress_begin();

    /* Reset parse error counter before parsing */
    int saved_errors = g_parse_errors;
    g_parse_errors = 0;

    EIGS_HEAP_SOURCE_UNIT(unit);
    TokenList tl = tokenize(src);
    ASTNode *ast = parse(&tl);

    int errors = g_parse_errors;
    g_parse_errors = saved_errors; /* restore for caller */

    eigs_diag_suppress_end();

    /* A stop at the heap cap says nothing about the syntax: raise. */
    if (eigs_current->compile_heap_stop) {
        free_tokenlist(&tl);
        free_ast(ast);
        vm_heap_compile_refused();
        return make_null();
    }

    /* Valid only if: non-null AST, at least one statement, AND no parse errors */
    int valid = (ast != NULL && ast->type == AST_PROGRAM
                 && ast->data.program.count > 0 && errors == 0) ? 1 : 0;
    free_tokenlist(&tl);
    /* make_node zero-initializes children, so free_ast walks partial
     * parses safely (NULL children are no-ops). */
    free_ast(ast);
    return make_bool(valid);
}

/* ==== BUILTIN: eval ==== */
/* eval of code_string — execute EigenScript code and return result */
Value* builtin_eval(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "eval")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "eval", "a source string", make_null());
    const char *src = arg->data.str;
    if (!src || !src[0]) return make_null();

    /* The compiled chunk retains a copy of the source. Charge it before the
     * front end makes it, so a source that cannot stay is refused here. */
    if (eigs_heap_capped() && !vm_heap_charge(strlen(src) + 1)) return make_null();

    int saved_errors = g_parse_errors;
    g_parse_errors = 0;

    EigsStderrSilence parse_guard;
    eigs_json_parse_silence_begin(&parse_guard);
    eigs_current->compile_heap_stop = 0;
    EIGS_HEAP_SOURCE_UNIT(unit);
    TokenList tl = tokenize(src);
    ASTNode *ast = parse(&tl);
    eigs_json_parse_silence_end(&parse_guard);

    if (g_parse_errors > 0 || !ast) {
        g_parse_errors = saved_errors;
        free_tokenlist(&tl);
        /* parse always returns an AST_PROGRAM node even on partial parses;
         * free it here so error paths don't leak (free_ast walks NULL
         * children safely — see parse_check for the same pattern). */
        free_ast(ast);
        if (eigs_current->compile_heap_stop) vm_heap_compile_refused();
        else rt_error(EK_PARSE, 0, "eval: parse error in code string");
        return make_null();
    }
    /* Keep the zeroed counter through COMPILE too — compile-stage
     * diagnostics ('break' outside a loop #337, un-encodable jumps) must
     * fail the eval instead of executing a placeholder chunk. */
    Env *target = g_builtin_call_env ? g_builtin_call_env : g_global_env;
    EigsChunk *ev_chunk = compile_ast(ast, target, src, "<eval>");
    /* Fn bodies are compiled into chunks, so the chunk borrows nothing from
     * the tokens or the tree. Kept, they would count against the heap budget
     * for as long as the code runs (#3182). */
    free_tokenlist(&tl);
    free_ast(ast);
    vm_heap_unit_publish(&unit, 1);
    if (g_parse_errors > 0) {
        g_parse_errors = saved_errors;
        chunk_free(ev_chunk);
        if (eigs_current->compile_heap_stop) vm_heap_compile_refused();
        else rt_error(EK_PARSE, 0, "eval: compile error in code string");
        return make_null();
    }
    g_parse_errors = saved_errors;
    Value *result = vm_execute(ev_chunk, target);
    /* Chunks are refcounted: drop the creator ref; fn values keep their
     * nested chunks alive. */
    chunk_free(ev_chunk);
    return result ? result : make_null();
}

/* ==== BUILTIN: vm_run_bytecode ==== */
/* #704: the ABI revision stamp on a top-level chunk descriptor.
 *
 * An external bytecode producer (ouroboros' self-hosted codegen, iLambdaAi's
 * vendored copy of it) hardcodes the EIGS_BYTECODE_ABI it was written against
 * as element 0; anything else is refused. See the constant in src/vm.h for why
 * this exists and when to bump it. Element 0 discriminates by TYPE — a stamped
 * descriptor has a number there, an unstamped (pre-#704) one has the code list
 * — so a stale producer is detected with certainty, never guessed at.
 *
 * Nested function descriptors carry NO stamp: the revision describes the chunk
 * handed across the boundary, not every chunk nested inside it.
 *
 * Returns NULL when the stamp is present and current, else the reason (written
 * into buf). */
static const char *vm_desc_abi_error(Value *desc, char *buf, size_t buflen) {
    if (!desc || desc->type != VAL_LIST || desc->data.list.count < 1)
        return "chunk descriptor must be a list";
    EIGS_VIEW(view_desc_0);
    Value *rev = list_get_view(desc, 0, &view_desc_0);
    if (!rev || !val_is_number(rev)) {
        snprintf(buf, buflen,
                 "chunk descriptor carries no bytecode ABI revision (element 0 "
                 "must be the number %d, found %s) — this producer predates the "
                 "revision stamp and its operand widths are unverifiable",
                 EIGS_BYTECODE_ABI, rev ? val_type_name(rev->type) : "nothing");
        return buf;
    }
    int revision = builtin_c_int(rev, "vm_run_bytecode");
    if (g_has_error) return "bytecode ABI revision must be an integer";
    if (revision != EIGS_BYTECODE_ABI) {
        snprintf(buf, buflen,
                 "chunk was produced for bytecode ABI revision %d, but this "
                 "runtime speaks revision %d — regenerate it with a matching "
                 "producer",
                 revision, EIGS_BYTECODE_ABI);
        return buf;
    }
    return NULL;
}

/* ---- Sandbox descriptor verification: ONE context for the whole graph ----
 *
 * A sandbox descriptor is untrusted DATA that becomes an executable chunk
 * before any of the sandbox's own bounds exist: the loop cap and the byte
 * budget are armed only AFTER vm_build_chunk_desc returns, so verification
 * must carry its own bound or become the DoS the sandbox exists to prevent.
 * It must also carry the OWNERSHIP decision, because the constant pool is one
 * of the two ways host state reaches sandboxed code (the other is the
 * allowlist copy in builtin_sandbox_run).
 *
 * One DescVerify context is created per sandbox descriptor build and threaded
 * through every recursive arm — root chunk, nested function chunks, code,
 * constant containers, function lists, local-name lists:
 *
 *   work   ONE total allowance for the ENTIRE graph. A per-chunk or per-pool
 *          allowance is not a bound at all: N nested chunks multiply it by N,
 *          which is exactly how "every child is well inside the limit" sums
 *          to a graph that is not. Exhaustion refuses the descriptor — the
 *          fail-closed direction: a graph that cannot be verified within the
 *          bound is refused, not trusted.
 *   path   the nodes on the CURRENT recursion path. A node that is its own
 *          ancestor is a back edge: refuse rather than recurse forever.
 *          Merely REPEATED aliases (a DAG) are not cycles — they are charged
 *          once per visit and bounded by `work`, which is what stops the
 *          aliased all-data DAG whose every path is explored because nothing
 *          unsafe short-circuits it.
 *   depth  the length of `path`, and so an explicit structural bound on C
 *          recursion across BOTH the value walk and the chunk walk.
 *
 * The allowance is larger than the constants-only bound it replaces because
 * it now also pays for chunk structure, code bytes, function lists and local
 * names: a descriptor that fit the old pool-only bound must still fit the new
 * total. It stays far below the aliased-DAG shapes the pool bound refused. */
#define SANDBOX_DESC_MAX_DEPTH 64
#define SANDBOX_DESC_MAX_WORK  150000

typedef struct {
    long        work;                          /* remaining total allowance */
    int         depth;                         /* nodes on `path` */
    const void *path[SANDBOX_DESC_MAX_DEPTH];  /* current recursion path */
} DescVerify;

/* Spend n units of the one graph allowance; 0 = exhausted. A NULL context is
 * the TRUSTED build (vm_run_bytecode): that descriptor is the host's own
 * bootstrap output, not untrusted input, and is neither bounded nor copied. */
static int desc_spend(DescVerify *ctx, long n) {
    if (!ctx) return 1;
    if (n < 0 || n > ctx->work) { ctx->work = 0; return 0; }
    ctx->work -= n;
    return 1;
}

/* Push a node onto the current path: bounds recursion depth and refuses a
 * back edge. Every successful desc_enter is paired with one desc_leave. */
static int desc_enter(DescVerify *ctx, const void *node) {
    if (!ctx) return 1;
    if (!node || ctx->depth >= SANDBOX_DESC_MAX_DEPTH) return 0;
    for (int i = 0; i < ctx->depth; i++)
        if (ctx->path[i] == node) return 0;
    ctx->path[ctx->depth++] = node;
    return 1;
}

static void desc_leave(DescVerify *ctx) {
    if (ctx && ctx->depth > 0) ctx->depth--;
}

/* Verify AND isolate one descriptor constant: returns a fresh OWNED value
 * that shares no mutable object with the host, or NULL when the value is not
 * admissible data, closes a cycle, or the graph allowance runs out.
 *
 * Verifying and copying are deliberately the SAME walk. Checking the pool and
 * then retaining the checked object by reference is what let a host-owned
 * list stay the very object the sandbox mutates: `append` is allowlisted, a
 * container with spare capacity mutates in place with no allocation and no
 * charge, and the direct-result scan cannot undo a change the host can
 * already see through its own alias — the callable never appears in the
 * returned result at all. So the boundary is closed on the way IN.
 *
 * Scalars are immutable and are shared by refcount; only containers are
 * copied. Dict keys are interned C strings rather than Values, so a dict
 * costs one node per VALUE and needs no separate key walk. A buffer's element
 * storage is its real weight — the same accounting the sibling result scan
 * spends (#965) — and is copied, since buf_set writes it in place.
 * VAL_FN/VAL_BUILTIN are ambient capability and VAL_TEXT_BUILDER is host-owned
 * mutable state: none of them may cross, at any depth. Enumerated rather than
 * covered by a `default:` so -Werror=switch forces a new ValType to choose. */
static Value *desc_isolate_const(DescVerify *ctx, Value *v) {
    if (!v || !desc_spend(ctx, 1)) return NULL;
    switch (v->type) {
    case VAL_FLOAT:
    case VAL_INT:       /* #1758 R1.2a: an immutable scalar, like a float */
    case VAL_STR:
    case VAL_NULL:
    case VAL_BOOL:
        val_incref(v);
        return v;
    case VAL_BYTES:
        if (!desc_spend(ctx, v->data.bytes.count)) return NULL;
        return make_bytes(v->data.bytes.count, v->data.bytes.data);
    case VAL_BUFFER: {
        long n = v->data.buffer.count > 0 ? (long)v->data.buffer.count : 0;
        if (!desc_spend(ctx, n)) return NULL;
        Value *c = xcalloc(1, sizeof(Value));
        c->type = VAL_BUFFER;
        c->data.buffer.owner = value_owner();
        c->data.buffer.count = v->data.buffer.count;
        c->data.buffer.rows  = v->data.buffer.rows;
        c->data.buffer.cols  = v->data.buffer.cols;
        c->data.buffer.data  = xcalloc(n > 0 ? EIGS_NARROW(size_t, n) : 1, sizeof(double));
        if (n > 0)
            memcpy(c->data.buffer.data, v->data.buffer.data,
                   EIGS_NARROW(size_t, n) * sizeof(double));
        c->refcount = 1;
        return c;
    }
    case VAL_LIST: {
        if (!desc_enter(ctx, v)) return NULL;
        /* make_list_heap, not make_list: the copy outlives this builtin call
         * and is sized by a graph already
         * in memory (the uncharged-wrapper rule make_list_heap documents). */
        Value *c = make_list_heap(v->data.list.count);
        for (int i = 0; i < v->data.list.count; i++) {
            Value *input = list_get_owned(v, i);
            Value *e = desc_isolate_const(ctx, input);
            val_decref(input);
            if (!e) { val_decref(c); desc_leave(ctx); return NULL; }
            list_append_owned(c, e);
        }
        desc_leave(ctx);
        return c;
    }
    case VAL_DICT: {
        if (!desc_enter(ctx, v)) return NULL;
        Value *c = make_dict(v->data.dict.count);
        DICT_FOR_EACH(v, i) {
            Value *input = dict_value_get_owned(v, i);
            Value *e = desc_isolate_const(ctx, input);
            val_decref(input);
            if (!e) { val_decref(c); desc_leave(ctx); return NULL; }
            dict_set_owned(c, v->data.dict.keys[i], e);
        }
        desc_leave(ctx);
        return c;
    }
    case VAL_FN:
    case VAL_BUILTIN:
    case VAL_WEAK:
    case VAL_TEXT_BUILDER:
        return NULL;
    }
    return NULL;   /* unreachable for a valid ValType */
}

static EigsChunk *vm_build_chunk_desc_ctx(Value *desc, int off, int sandbox_mode,
                                          DescVerify *ctx, char *why, size_t whyn);

static void vm_desc_error(char *why, size_t whyn, const char *message) {
    if (why && whyn && why[0] == '\0') snprintf(why, whyn, "%s", message);
}

/* Build an EigsChunk from a descriptor list, recursively for nested functions.
 * `off` skips the leading ABI-revision stamp: 1 at the top level (where
 * vm_desc_abi_error has already validated it), 0 for nested descriptors, which
 * carry no stamp. After the offset the layout is:
 *   [ code, constants, functions?, param_count?, name?, local_names?, first_default? ]
 *   - code        : list of byte ints (opcodes + little-endian operands; 16-bit
 *                   except OP_LINE's, which is 32-bit since #630)
 *   - constants   : constant pool (ordinary values; sandbox mode restricts it
 *                   recursively to data-only scalars/containers; strings double as
 *                   GET_NAME/SET_NAME names)
 *   - functions   : (optional) list of descriptors for nested function chunks,
 *                   referenced by OP_CLOSURE [fn_idx]
 *   - param_count : (optional) number of leading local slots that are params
 *   - name        : (optional) chunk/function name
 *   - local_names : (optional) names for local slots in slot order; the count
 *                   sizes the call frame, and the first param_count are the
 *                   parameter names OP_CLOSURE binds.
 *   - first_default : (optional) index of the first trailing default, or
 *                   param_count when omitted. The producer emits the actual
 *                   initializers with OP_DEFAULT_PARAM.
 * The minimal form is code+constants (a flat module chunk).
 *
 * In sandbox mode every arm below spends the ONE DescVerify allowance and
 * every constant is isolated from the host; see DescVerify above. */
static EigsChunk *vm_build_chunk_desc_body(Value *desc, int off, int sandbox_mode,
                                           DescVerify *ctx, char *why, size_t whyn) {
    if (!desc || desc->type != VAL_LIST || desc->data.list.count < off + 2) {
        vm_desc_error(why, whyn, "descriptor must contain code and constants lists");
        return NULL;
    }
    int n = desc->data.list.count - off;
    Value *d[7] = {NULL};
    EigsView d_views[7] = {0};
    for (int i = 0; i < n && i < 7; i++)
        d[i] = slot_view(list_slot(desc, off + i), &d_views[i]);
    Value *code = d[0], *consts = d[1];
    if (!code || code->type != VAL_LIST || !consts || consts->type != VAL_LIST) {
        vm_desc_error(why, whyn, "descriptor code and constants must be lists");
        return NULL;
    }
    /* This chunk plus its code stream: charged BEFORE anything is allocated,
     * so an over-wide code list is refused rather than emitted first. */
    if (!desc_spend(ctx, 1 + (long)code->data.list.count)) {
        vm_desc_error(why, whyn, "descriptor exceeds verification work limit");
        return NULL;
    }

    if (val_str_has_nul(d[4])) {
        vm_desc_error(why, whyn, "function name contains NUL");
        return NULL;
    }
    const char *name = (n >= 5 && d[4] && d[4]->type == VAL_STR) ? d[4]->data.str
                                                                 : "<bootstrap>";
    EigsChunk *chunk = chunk_new(name);

    for (int i = 0; i < code->data.list.count; i++) {
        EIGS_VIEW(view_code_i);
        Value *b = list_get_view(code, i, &view_code_i);
        /* #1637: a non-number code element (a bool) is refused, never
         * emitted as byte 0 (OP_CONST's opcode). */
        if (!b || !val_is_number(b)) {
            chunk_free(chunk);
            vm_desc_error(why, whyn, "descriptor code must be a list of byte numbers");
            return NULL;
        }
        uint8_t byte = eigs_byte_arg(b, "vm_run_bytecode");
        if (g_has_error) { chunk_free(chunk); return NULL; }
        chunk_emit(chunk, byte, 1);
    }
    /* Positional: the code stream indexes this pool by position, so neither
     * the dedup collapse nor a skipped NULL may shift an entry (#721). A hole
     * in the pool is a malformed descriptor — reject rather than renumber.
     * In sandbox mode the pool is verified and ISOLATED in one walk against
     * the graph-wide allowance: the chunk owns a private copy of every
     * mutable constant, so nothing the sandbox does to a constant is visible
     * to the host, and nothing the host does mid-run is visible to it. */
    for (int i = 0; i < consts->data.list.count; i++) {
        Value *item = list_get_owned(consts, i);
        if (!item) {
            vm_desc_error(why, whyn, "constant pool contains an empty entry");
            chunk_free(chunk); return NULL;
        }
        if (sandbox_mode) {
            Value *iso = desc_isolate_const(ctx, item);
            if (!iso) {
                val_decref(item);
                vm_desc_error(why, whyn, "constant pool contains unsafe or over-limit data");
                chunk_free(chunk); return NULL;
            }
            chunk_add_constant_positional(chunk, iso);
            val_decref(iso);            /* the pool holds its own ref */
        } else {
            chunk_add_constant_positional(chunk, item);
        }
        val_decref(item);
    }

    /* nested function chunks (creator ref transfers into functions[]). A
     * nested descriptor that fails to build/verify invalidates the whole
     * chunk — silently dropping it would shift the indices OP_CLOSURE refers
     * to (wrong function, or out of range). The recursion carries the SAME
     * context: a child that reset the allowance would multiply it. */
    if (n >= 3 && d[2] && d[2]->type == VAL_LIST) {
        if (!desc_spend(ctx, d[2]->data.list.count)) {
            chunk_free(chunk);
            return NULL;
        }
        for (int i = 0; i < d[2]->data.list.count; i++) {
            EIGS_VIEW(view_d_2_i);
            EigsChunk *fn = vm_build_chunk_desc_ctx(list_get_view(d[2], i, &view_d_2_i), 0,
                                                    sandbox_mode, ctx, why, whyn);
            if (!fn) { chunk_free(chunk); return NULL; }
            chunk_add_function(chunk, fn);
        }
    }

    /* #1637: a bool param_count is refused rather than read as 0. Any other
     * non-number keeps its documented placeholder meaning, 0 parameters
     * (producers pass [] there; test_vm_run_bytecode's #1030 rows). */
    if (n >= 4 && d[3] && d[3]->type == VAL_BOOL) {
        chunk_free(chunk);
        vm_desc_error(why, whyn, "descriptor param_count must be a number");
        return NULL;
    }
    int param_count = (n >= 4 && d[3] && val_is_number(d[3]))
                      ? builtin_c_int(d[3], "vm_run_bytecode") : 0;
    if (g_has_error) { chunk_free(chunk); return NULL; }
    chunk->param_count = param_count;
    /* Call arity is checked before the default prologue can run (#2423).
     * Existing descriptors have no optional arguments. */
    chunk->first_default = param_count;
    if (n >= 7) {
        int64_t first = 0;
        if (!d[6] || !val_is_number(d[6])) {
            chunk_free(chunk);
            vm_desc_error(why, whyn, "descriptor first_default must be a number");
            return NULL;
        }
        if (!eigs_int_arg_range(d[6], 0, param_count, &first,
                                "vm_run_bytecode first_default")) {
            chunk_free(chunk);
            return NULL;
        }
        chunk->first_default = EIGS_NARROW(int, first);
    }

    /* local-slot names; local_count sizes the call frame (max with param_count) */
    if (n >= 6 && d[5] && d[5]->type == VAL_LIST && d[5]->data.list.count > 0) {
        int lc = d[5]->data.list.count;
        if (!desc_spend(ctx, lc)) { chunk_free(chunk); return NULL; }
        chunk->local_names = xcalloc(lc, sizeof(char *));
        for (int i = 0; i < lc; i++) {
            EIGS_VIEW(view_d_5_i);
            Value *nm = list_get_view(d[5], i, &view_d_5_i);
            if (val_str_has_nul(nm)) {
                vm_desc_error(why, whyn, "local name contains NUL");
                chunk_free(chunk);
                return NULL;
            }
            chunk->local_names[i] = env_intern_name((nm && nm->type == VAL_STR) ? nm->data.str : "");
        }
        chunk->local_count = lc;
        /* Descriptors lack per-slot interrogation metadata. Include all
         * slots when temporal history is requested. */
        chunk->local_traced = xmalloc(EIGS_NARROW(size_t, lc > 0 ? lc : 1));
        memset(chunk->local_traced, 1, EIGS_NARROW(size_t, lc > 0 ? lc : 1));
    }
    /* The VM runs on its global value stack (VM_STACK_MAX), so max_stack is a
     * hint only. */
    chunk->max_stack = 64;

    /* Reject untrusted bytecode with out-of-range constant/function/jump
     * operands before it reaches the VM (which trusts operand indices). */
    if (!chunk_verify_reason(chunk, why, whyn)) { chunk_free(chunk); return NULL; }
    return chunk;
}

/* Enter one chunk of the descriptor graph. The depth/back-edge bound covers
 * CHUNK recursion too, so a self-referential or unboundedly nested descriptor
 * is refused instead of running the C stack out. Wrapping the body keeps the
 * enter/leave pairing off every one of its early returns. */
static EigsChunk *vm_build_chunk_desc_ctx(Value *desc, int off, int sandbox_mode,
                                          DescVerify *ctx, char *why, size_t whyn) {
    if (!desc_enter(ctx, desc)) {
        vm_desc_error(why, whyn, "descriptor is cyclic or nested too deeply");
        return NULL;
    }
    EigsChunk *chunk = vm_build_chunk_desc_body(desc, off, sandbox_mode, ctx,
                                                why, whyn);
    desc_leave(ctx);
    return chunk;
}

/* The one verification context is created HERE — once per sandbox descriptor
 * build — and threaded through every recursive builder and walker arm below
 * it. The trusted (non-sandbox) build runs with no context at all. */
static EigsChunk *vm_build_chunk_desc(Value *desc, int off, int sandbox_mode,
                                      char *why, size_t whyn) {
    if (why && whyn) why[0] = '\0';
    if (!sandbox_mode)
        return vm_build_chunk_desc_ctx(desc, off, 0, NULL, why, whyn);
    DescVerify ctx;
    ctx.work  = SANDBOX_DESC_MAX_WORK;
    ctx.depth = 0;
    return vm_build_chunk_desc_ctx(desc, off, 1, &ctx, why, whyn);
}

/* vm_run_bytecode of <chunk-descriptor> — assemble a chunk (and its nested
 * function chunks) from EigenScript values and run it on the C VM. The
 * self-hosting bootstrap bridge: a compiler written in EigenScript emits
 * bytecode as data, and this hands it to the same vm_execute the C compiler's
 * output runs through — reusing the bytecode VM and its JIT. The caller is
 * responsible for a well-formed chunk ending in OP_RETURN, stamped with the
 * bytecode ABI revision it was built against (#704). */
/* Arm recording for the descriptor's own writes. Only the executing VM
 * knows which reads are reached and whether their bindings have history.
 * Opening the gate cannot recover assignments elided by name selection. */
Value* builtin_vm_run_bytecode(Value *arg) {
    char abibuf[256];
    const char *abi_err = vm_desc_abi_error(arg, abibuf, sizeof abibuf);
    if (g_has_error) return make_null();
    if (abi_err) { rt_error(EK_VALUE, 0, "%s", abi_err); return make_null(); }
    char why[192];
    EigsChunk *chunk = vm_build_chunk_desc(arg, 1, 0, why, sizeof why);
    if (!chunk) {
        if (!g_has_error)
            rt_error(EK_VALUE, 0, "invalid chunk descriptor: %s",
                     why[0] ? why : "verification failed");
        return make_null();
    }
    /* #915: ARM the observer for what this descriptor itself does, exactly as
     * chunk_arm_temporal two lines below arms the temporal channel (#831: "a
     * descriptor must turn recording ON itself" — nothing scanned this chunk).
     *
     * The guard above and this line answer DIFFERENT questions and an earlier
     * revision wrongly swapped one for the other: the guard covers host
     * bindings assigned BEFORE the call, whose history is unrecoverable; this
     * covers everything the descriptor writes and reads AFTER it. Deleting this
     * made a descriptor that writes a geometric series into its own frame slot
     * and reads it back answer `equilibrium` — a regression a blind critic
     * bisected to the commit that removed it. Both are needed.
     *
     * Through eigs_obs_enable_runtime, not a bare assignment: this flip happens mid-
     * execution, so it must also record that earlier bindings have no history. */
    eigs_obs_enable_runtime("vm_run_bytecode", NULL, 0, NULL);
    /* #831: the compiler's temporal scan is what turns history recording on,
     * and it never saw this chunk — arm from the verified bytecode instead,
     * or the chunk's own `prev of` / `at` reads answer null whenever the
     * host program happens to contain no temporal query. */
    chunk_arm_temporal(chunk);
    Env *target = g_builtin_call_env ? g_builtin_call_env : g_global_env;
    /* #1030: a descriptor that DECLARES local slots gets its own frame env.
     * vm_run reserves the chunk's slots in whatever env it is handed and
     * OP_SET_LOCAL writes them by index, so a top-level descriptor run in
     * the caller's env wrote the CALLER's slot 0 -- decref'ing the host's
     * own first binding, which the host then read after the builtin
     * returned (heap-use-after-free under ASan, a clobbered value without
     * it). A child env keeps name resolution (GET_NAME walks the parent
     * chain) and isolates the slots. */
    /* EVERY descriptor, slot-declaring or not: a slot-less descriptor's
     * `SET_LOCAL 0` passed the #348 range check against the HOST env's
     * slot count and clobbered the global env's slot 0 -- `print` became
     * the number 7 ("cannot call num" on the next print). In a fresh child
     * env that write is out of range and raises, as #348 specifies. */
    Env *fenv = env_new(target);
    Value *result = vm_execute(chunk, fenv);
    env_decref(fenv);
    chunk_free(chunk);
    return result ? result : make_null();
}

/* Stub bound (in the sandbox env) over every dangerous builtin name; calling it
 * raises a catchable error so untrusted generated code can't touch the outside. */
Value* builtin_sandbox_blocked(Value *arg) {
    (void)arg;
    rt_error(EK_SANDBOX, 0, "blocked in sandbox");
    return make_null();
}

/* Fail-CLOSED sandbox allowlist. Only these genuinely pure-compute builtins are
 * visible inside a sandbox_run; every other name in the global chain is shadowed
 * by the blocked stub. A blocklist (the previous design) was fail-OPEN — every
 * builtin was reachable unless someone remembered to deny it, so each new
 * builtin (including state-changing observer controls, terminal operations,
 * channel operations, and exit, which kills the host) silently widened the attack surface. With an
 * allowlist a new builtin is SAFE by default; a missing entry only costs a
 * sandboxed program some functionality, never host safety.
 *
 * Membership rule: the builtin reads/derives values, touches only the arguments
 * it is handed, mutates NO process-global state, cannot reach outside the VM
 * (no fs/proc/net/db/terminal/env), does not execute code, spawn, or block.
 * When unsure, leave it out (fail closed). tests/test_sandbox_allow.eigs guards
 * that every entry is a real builtin and that the known-dangerous stay out. */
static const char *SANDBOX_ALLOW[] = {
    /* scalar + tensor math (pure numeric) */
    "abs", "acos", "add", "asin", "atan", "ceil", "cos", "divide", "dot",
    "exp", "expm1", "floor", "log", "log1p", "log2", "log10", "max", "mean", "min", "multiply", "negative",
    "norm", "num", "pi", "pow", "round", "sign_extend", "sin", "sqrt",
    "subtract", "sum", "tan", "gather", "matmul", "reshape", "shape", "zeros",
    "matmul_at", "matmul_bt", "scatter_add",
    "zeros_like", "fill", "leaky_relu", "relu", "softmax", "log_softmax",
    "sgd_update", "sgd_update_cols", "sgd_update_rows", "numerical_grad",
    "numerical_grad_cols", "numerical_grad_rows",
    /* N9 pure width arithmetic */
    "i8_wrapping_add",
    "i8_wrapping_sub",
    "i8_wrapping_mul",
    "i8_checked_add",
    "i8_checked_sub",
    "i8_checked_mul",
    "i8_saturating_add",
    "i8_saturating_sub",
    "i8_saturating_mul",
    "i16_wrapping_add",
    "i16_wrapping_sub",
    "i16_wrapping_mul",
    "i16_checked_add",
    "i16_checked_sub",
    "i16_checked_mul",
    "i16_saturating_add",
    "i16_saturating_sub",
    "i16_saturating_mul",
    "i32_wrapping_add",
    "i32_wrapping_sub",
    "i32_wrapping_mul",
    "i32_checked_add",
    "i32_checked_sub",
    "i32_checked_mul",
    "i32_saturating_add",
    "i32_saturating_sub",
    "i32_saturating_mul",
    "i64_wrapping_add",
    "i64_wrapping_sub",
    "i64_wrapping_mul",
    "i64_checked_add",
    "i64_checked_sub",
    "i64_checked_mul",
    "i64_saturating_add",
    "i64_saturating_sub",
    "i64_saturating_mul",
    "u8_wrapping_add",
    "u8_wrapping_sub",
    "u8_wrapping_mul",
    "u8_checked_add",
    "u8_checked_sub",
    "u8_checked_mul",
    "u8_saturating_add",
    "u8_saturating_sub",
    "u8_saturating_mul",
    "u16_wrapping_add",
    "u16_wrapping_sub",
    "u16_wrapping_mul",
    "u16_checked_add",
    "u16_checked_sub",
    "u16_checked_mul",
    "u16_saturating_add",
    "u16_saturating_sub",
    "u16_saturating_mul",
    "u32_wrapping_add",
    "u32_wrapping_sub",
    "u32_wrapping_mul",
    "u32_checked_add",
    "u32_checked_sub",
    "u32_checked_mul",
    "u32_saturating_add",
    "u32_saturating_sub",
    "u32_saturating_mul",
    "u64_wrapping_add",
    "u64_wrapping_sub",
    "u64_wrapping_mul",
    "u64_checked_add",
    "u64_checked_sub",
    "u64_checked_mul",
    "u64_saturating_add",
    "u64_saturating_sub",
    "u64_saturating_mul",
    "u64_compare",
    "u64_div",
    "u64_rem",
    "u64_to_string",
    "fround", "f64_bits", "f64_from_bits",
    /* bit ops */
    "bit_and", "bit_not", "bit_or", "bit_shl", "bit_shr", "bit_xor",
    "popcount", "ctz", "clz", "to_int",
    /* list / sequence (operate on the value handed in) */
    "append", "concat", "contains", "copy_into", "get_at", "index_of", "len",
    "list_contains", "list_index_of", "list_insert_at", "list_remove_at",
    "list_truncate", "set_at",
    "sort", "sort_by", "range",
    /* dict */
    "dict_set", "dict_remove", "has_key", "keys", "values",
    /* string + regex (pure) */
    "char_at", "chr", "ends_with", "hex", "join", "ord", "split", "starts_with",
    "str", "str_lower", "str_replace", "str_upper", "trim",
    EIGS_FSTR_CONV_NAME,   /* f-strings (#1322) */
    "regex_find", "regex_match", "regex_replace",
    /* buffers + text builders (in-memory only; allocators charge #292) */
    "buffer", "buf_copy", "buf_deinterleave", "buf_dot", "buf_fill",
    "buf_from_list", "buf_from_pcm16le", "buf_get", "buf_get_bits", "buf_len", "buf_mix",
    "buf_peak", "buf_resample_linear", "buf_scale_range", "buf_set", "buf_set_bits",
    "buf_to_pcm16le",
    "str_from_bytes", "text_builder_new", "text_builder_append",
    "text_builder_append_line", "text_builder_to_string",
    /* json (string <-> value, pure) */
    "json_build", "json_decode", "json_encode", "json_path",
    /* DEFLATE codecs (pure bytes <-> bytes; #684) */
    "inflate",
    /* path string manipulation (no fs access) */
    "path_base", "path_dir", "path_ext", "path_join",
    /* type / value utilities */
    "type", "num_type", "coalesce", "num_copy", "secure_equals",
    /* observer reads touch only the sandbox's own values, never globals.
     * record_history is intentionally not here.
     * state_at is also excluded: temporal history belongs to the host thread,
     * not the sealed sandbox environment. */
    "observe", "report", "get_observer_thresholds", "classify",
    /* tokenizer / parser introspection (pure over strings) */
    "token_name", "scan_ints", "scan_int_tokens", "try_parse",
    /* spatial queries (pure over lists) */
    "nearest_in_range", "nearest_in_range_all",
    /* control / output */
    "print", "assert", "throw", "dispatch",
    NULL
};

static int sandbox_name_allowed(const char *name) {
    if (!name) return 0;
    for (int i = 0; SANDBOX_ALLOW[i]; i++)
        if (strcmp(name, SANDBOX_ALLOW[i]) == 0) return 1;
    return 0;
}

/* Does `v` carry a callable? A VAL_FN made inside the sandbox closes over the
 * sandbox env, and handing one back to the host is an escape hatch: the host
 * calls it AFTER sandbox_run has already restored the loop cap and the
 * allocation budget, so sandbox-authored code runs unbounded.
 *
 * Bounded by a NODE budget, not just by depth: containers may be cyclic, and a
 * depth-only bound is exponential on a self-referential list (a list holding
 * itself k times explores k^depth nodes) — the walk itself would become the
 * DoS the sandbox exists to prevent. Exhausting either bound returns "yes",
 * the fail-closed direction: an unwalkable result is refused, not trusted. */
#define SANDBOX_RESULT_MAX_DEPTH 32
#define SANDBOX_RESULT_MAX_NODES 100000
/* Returns 1 if the result contains — or cannot be shown NOT to contain — a
 * callable. Fails closed on an exhausted node/depth budget, but sets
 * `*unverified` when that is why, because the two are different facts and the
 * caller reports them differently: a 10M-element list of numbers is not "a
 * callable crossing the boundary", it just outruns the scan. Blaming a
 * callable there sends the caller hunting for a function that was never in
 * the result. */
static int sandbox_value_has_callable(Value *v, int depth, long *budget,
                                      int *unverified) {
    if (!v) return 0;
    if (v->type == VAL_FN || v->type == VAL_BUILTIN || v->type == VAL_WEAK) return 1;
    if (depth > SANDBOX_RESULT_MAX_DEPTH || --(*budget) <= 0) {
        *unverified = 1;
        return 1;
    }
    if (v->type == VAL_BUFFER || v->type == VAL_BYTES) {
        /* #965: a buffer's element storage is its real weight. Counting it
         * as ONE node let a huge buffer cross the boundary as a single node
         * — aggregated buffers escaped both the byte charge and the node
         * scan (the double-bypass that made buf_from_list land). Spend one
         * node per element ON TOP OF the container node the entry check
         * already spent: exactly 1 + count nodes, including count zero, the
         * identical accounting a
         * flat list of the same length gets — so the exact node boundary
         * behaves the same for both. Exhaustion fails closed like any other
         * unwalkable result. */
        long elems = v->type == VAL_BYTES ? v->data.bytes.count : v->data.buffer.count;
        *budget -= elems;
        if (*budget <= 0) {
            *unverified = 1;
            return 1;
        }
    }
    if (v->type == VAL_LIST) {
        for (int i = 0; i < v->data.list.count; i++) {
            EIGS_VIEW(view_v_i);
            if (sandbox_value_has_callable(list_get_view(v, i, &view_v_i), depth + 1,
                                           budget, unverified))
                return 1;
        }
    } else if (v->type == VAL_DICT) {
        DICT_FOR_EACH(v, i) {
            /* One job: callable detection. The keys need no re-homing, as a
             * dictionary owns them from insertion (env_intern_scope_key). */
            EIGS_VIEW(view_v_i);
            if (sandbox_value_has_callable(dict_value_get_view(v, i, &view_v_i), depth + 1,
                                           budget, unverified))
                return 1;
        }
    }
    return 0;
}

static Value *sandbox_finish_run(Value *out) {
    /* Validation and execution can both park state-wide possible-root pins.
     * Every descriptor outcome reaches this boundary; candidate-only GC
     * avoids a full captured-environment scan for each small sandbox run. */
    gc_collect_value_candidates();
    return out;
}

/* sandbox_run of [descriptor_or_source, max_iterations?, max_bytes?, max_work?] — compile source
 * or run an EigenScript-assembled chunk under safety bounds: dangerous
 * builtins are shadowed by a blocked stub, and loops are capped at
 * max_iterations (default 1,000,000). A separate cumulative instruction
 * limit bounds VM work, but does not bound time inside a native builtin. Runtime errors
 * are caught (not propagated). Returns {"ok": true/false, "result": value} — the graded
 * "does it run?" rung for a self-hosted compiler validating generated code. */
Value* builtin_sandbox_run(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "sandbox_run");
    if (reject_nul_args(arg, 0, 1, "sandbox_run")) return make_null();
    /* #915: same descriptor hazard as vm_run_bytecode. Unexploitable TODAY only
     * because the sandbox env is a sealed root (parent == NULL), so a descriptor
     * cannot reach a host binding's slot — that is the sandbox's defence, not
     * the gate's, and it evaporates the day sealing is relaxed. The guard runs
     * below, once the chunk exists. */
    EIGS_VIEW(view_arg_0);
    Value *desc = (arg && arg->type == VAL_LIST && arg->data.list.count >= 1)
                  ? list_get_view(arg, 0, &view_arg_0) : arg;
    int source_form = desc && desc->type == VAL_STR;
    const char *source = source_form ? desc->data.str : NULL;
    /* #2509: a limit that is given is a number; a wrong-typed one used to fall
     * back to the default silently. A limit is optional by omission. Only the
     * [descriptor_or_source, limits...] form has limits: its first element is a
     * source string or a descriptor list. A list whose first element is not
     * (a bare descriptor such as [1, code, consts]) is the descriptor itself,
     * refused below as a reported {ok: false} value. */
    if (arg && arg->type == VAL_LIST && desc && (desc->type == VAL_STR || desc->type == VAL_LIST)) {
        for (int i = 1; i < arg->data.list.count && i <= 3; i++) {
            EIGS_VIEW(view_arg_i);
            Value *limit = list_get_view(arg, i, &view_arg_i);
            ARG_GUARD(!limit || !val_is_number(limit), "sandbox_run",
                      "number limits [descriptor_or_source, max_iterations?, max_bytes?, max_work?]",
                      make_null());
        }
    }
    int max_iter = 1000000;
    EIGS_VIEW(view_arg_1);
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 2 &&
        list_get_view(arg, 1, &view_arg_1) && val_is_number(list_get_view(arg, 1, &view_arg_1)))
        max_iter = builtin_c_int(list_get_view(arg, 1, &view_arg_1), "sandbox_run");
    if (g_has_error) return make_null();
    /* #292: optional max_bytes (3rd element) — the allocation budget for this
     * run. Default 256 MiB: ample for the short generated snippets grade()
     * runs, small enough that even a few of them can't thrash a 4 GB box. */
    size_t max_bytes = EIGS_NARROW(size_t, 256) * 1024 * 1024;
    EIGS_VIEW(view_arg_2);
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 3 &&
        list_get_view(arg, 2, &view_arg_2) && val_is_number(list_get_view(arg, 2, &view_arg_2))) {
        int64_t requested = eigs_list_int(arg, 2, "sandbox_run");
        if (g_has_error) return make_null();
        if (requested > 0) {
            if (EIGS_NARROW(uint64_t, requested) > SIZE_MAX) {
                rt_error(EK_VALUE, 0, "sandbox_run: byte limit exceeds size_t");
                return make_null();
            }
            max_bytes = EIGS_NARROW(size_t, requested);
        }
    }
    /* VM instructions, cumulative across callback re-entry and function
     * frames.  This is intentionally distinct from the compatibility loop
     * limit.  Ten million keeps normal generated programs comfortable while
     * placing a finite ceiling on straight-line/call-heavy computation. */
    uint64_t max_work = UINT64_C(10000000);
    EIGS_VIEW(view_arg_3);
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 4 &&
        list_get_view(arg, 3, &view_arg_3) && val_is_number(list_get_view(arg, 3, &view_arg_3))) {
        int64_t requested = eigs_list_int(arg, 3, "sandbox_run");
        if (g_has_error) return make_null();
        if (requested >= 1)
            max_work = EIGS_NARROW(uint64_t, requested);
    }

    /* The names that the runtime itself binds in a call with a loop. From the
     * table of a run, a function of the host that is called there keeps it. */
    (void)env_intern_name("__loop_iterations__");
    (void)env_intern_name("__loop_exit__");

    /* Descriptor values are untrusted input. Start the run's name table before
     * validation/assembly: vm_build_chunk_desc interns every string constant,
     * including unused literals, before the VM itself starts. Use it through
     * execution, so that runtime names go there too; output/error wrapper keys
     * are added only after the caller's is back. */
    EnvInternTable *saved_names = eigs_current->intern_tbl;
    EnvInternTable *run_names = env_intern_table_new(saved_names);
    eigs_current->intern_tbl = run_names;

    /* #704: an ABI-revision mismatch is a build failure like any other, but it
     * gets its own message — a grading ladder must be able to tell "your
     * producer is stale" from "your bytecode is malformed" without re-running. */
    char abibuf[256];
    /* A descriptor is guest data: numeric validation failures join the
     * existing structured descriptor rejection. Optional HOST limits above
     * still raise to the caller (N5, Q-SANDBOX). Suppress an uncaught print
     * until this boundary has consumed a numeric reader's error latch. */
    int validation_try_depth = g_try_depth;
    int validation_latched = g_sandbox_error_latched;
    int validation_pending = g_error_print_pending;
    g_try_depth++;
    const char *abi_err = source_form ? NULL :
                          vm_desc_abi_error(desc, abibuf, sizeof abibuf);
    EigsChunk *chunk = source_form ? NULL :
                       (abi_err ? NULL : vm_build_chunk_desc(desc, 1, 1, NULL, 0));
    g_try_depth = validation_try_depth;
    if (g_has_error && g_error_kind == EK_VALUE) {
        snprintf(abibuf, sizeof abibuf, "%.255s", g_error_raw);
        abi_err = abibuf;
        g_has_error = 0;
        g_sandbox_error_latched = validation_latched;
        g_error_print_pending = validation_pending;
        eigs_clear_error_value();
    }
    if (chunk && chunk_reads_shared_temporal(chunk)) {
        chunk_free(chunk);
        chunk = NULL;
        abi_err = "sandbox descriptors cannot access temporal history";
    }
    if (chunk) eigs_obs_enable_runtime("sandbox_run descriptor", NULL, 0, NULL);
    Value *out = make_dict(2);
    if (!chunk && !source_form) {
        /* Descriptor verification may already have interned constants before
         * rejecting the graph. Restore the caller's names before constructing
         * the host-owned diagnostic dictionary. */
        eigs_current->intern_tbl = saved_names;
        env_intern_table_unref(run_names);
        dict_set(out, "ok", make_bool(0));   /* #1637: ok is a bool */
        /* #406: surface the build failure structurally — a descriptor
         * that doesn't verify is a bad argument value, same shape as a
         * runtime failure's error field. */
        Value *ev = make_dict(4);
        dict_set_owned(ev, "kind", make_str(err_kind_name(EK_VALUE)));
        dict_set_owned(ev, "message",
                       make_str(abi_err ? abi_err : "invalid chunk descriptor"));
        dict_set_owned(ev, "line", make_int(0));
        dict_set_owned(ev, "file", make_str("<sandbox>"));
        dict_set_owned(out, "error", ev);
        return sandbox_finish_run(out);
    }
    /* SEALED restricted env. The parent link is NULL, not g_global_env: the
     * sandbox env is a root, and the allowed builtins are COPIED into it.
     *
     * Parenting at the global env leaked in two directions, both confirmed
     * escapes rather than theory:
     *
     *   (1) WRITE-THROUGH. `is` is an outward assignment (OP_SET_NAME), and
     *       env_set walks the parent chain and writes to the first env that
     *       already binds the name. Allowlisted names were deliberately NOT
     *       shadowed, so they resolved straight through — a sandboxed
     *       `sum is 42`, or `len is <closure>`, rebound the HOST's global.
     *       Planting a closure that way ran sandbox-authored code in the host
     *       the next time the host called that builtin, with the loop cap and
     *       allocation budget already torn down.
     *
     *   (2) STALE SNAPSHOT. The stub shadows were a snapshot of the global env
     *       taken at entry, so any name the host defined AFTER this call had no
     *       shadow and stayed reachable through the parent link.
     *
     * Copying the allowlist into a root env closes both at once: there is no
     * outer binding to write through to, and no chain to fall through. The
     * blocked stub is still bound over every other name in the global chain,
     * purely for the diagnostic — an EK_SANDBOX "blocked in sandbox" is far
     * more useful to a grading ladder than a bare undefined-variable error. */
    Env *sbox = env_new(NULL);
    Value *stub = make_builtin(builtin_sandbox_blocked);
    for (int i = 0; SANDBOX_ALLOW[i]; i++) {
        /* The allowlist grants the builtin itself. A same-named host
         * global can be a different function or a mutable container. */
        Value *v = env_get_counted(g_builtin_env, SANDBOX_ALLOW[i]);
        if (!v) continue;               /* extension absent from this build */
        env_set_local(sbox, SANDBOX_ALLOW[i],
                      v->type == VAL_BUILTIN ? v : stub);
        val_decref(v);
    }
    /* Snapshot registered names and program bindings under the shared
     * lock. Stub installation also takes this lock, so do it afterwards.
     * Skip shadows and host injections already present in the table:
     * installing a stub twice changes its observable assignment count. */
    env_global_shared_lock();
    int builtin_n = g_builtin_env->count;
    int snap_n = builtin_n;
    const char **snap = xcalloc(EIGS_NARROW(size_t, builtin_n) + g_global_env->count + 1, sizeof(char *));
    for (int i = 0; i < builtin_n; i++) snap[i] = g_builtin_env->names[i];
    for (int i = 0; i < g_global_env->count; i++) {
        const char *name = g_global_env->names[i];
        if (name && !env_has_local_unlocked(g_builtin_env, name))
            snap[snap_n++] = name;
    }
    env_global_shared_unlock();
    for (int i = 0; i < snap_n; i++) {
        const char *nm = snap[i];
        if (nm && !sandbox_name_allowed(nm))
            env_set_local(sbox, nm, stub);
    }
    free(snap);
    val_decref(stub);

    int saved_max = g_sandbox_loop_max;
    int saved_cap_hit = g_sandbox_cap_hit;
    long long saved_iters = g_loop_iterations;
    long long saved_sandbox_iters = g_sandbox_loop_iterations;
    /* #940: the back-edge counter is the sandbox budget's second half — it
     * is saved/restored HERE, at the sandbox boundary only, never per call
     * frame (a budget on untrusted code must not reset because the chunk
     * called a function). */
    long long saved_backedge_iters = g_loop_backedge_count;
    g_sandbox_loop_max = max_iter > 0 ? max_iter : 1000000;
    g_sandbox_cap_hit = 0;
    g_loop_iterations = 0;
    g_sandbox_loop_iterations = 0;
    g_loop_backedge_count = 0;
    /* #292: arm the allocation budget. Save/restore so nested sandbox_run (or a
     * sandbox_run invoked from already-budgeted code) composes correctly. */
    unsigned short saved_sb_active = g_sandbox_active;
    int    saved_sb_error_latched = g_sandbox_error_latched;
    /* #965 (fix5): the sticky policy-refusal record composes the same way —
     * an inner run arms, reports, and then restores the outer run's record. */
    int    saved_sb_refusal = g_sandbox_refusal;
    int    saved_sb_refusal_kind = g_sandbox_refusal_kind;
    int    saved_sb_refusal_line = g_sandbox_refusal_line;
    char   saved_sb_refusal_file[sizeof g_sandbox_refusal_file];
    memcpy(saved_sb_refusal_file, g_sandbox_refusal_file,
           sizeof saved_sb_refusal_file);
    char   saved_sb_refusal_msg[sizeof g_sandbox_refusal_msg];
    memcpy(saved_sb_refusal_msg, g_sandbox_refusal_msg,
           sizeof saved_sb_refusal_msg);
    size_t saved_sb_used   = g_sandbox_bytes_used;
    size_t saved_sb_max    = g_sandbox_byte_max;
    uint64_t saved_work_used = g_sandbox_work_used;
    uint64_t saved_work_max  = g_sandbox_work_max;
    /* Names made by untrusted descriptor assembly or VM execution belong to
     * this run; a dictionary owns its keys (env_intern_scope_key).
     * Pre-existing host/global names keep their lifetime and pointer identity;
     * channel keys live in their separate stable table. */
    g_sandbox_active     = 1;
    g_sandbox_error_latched = 0;
    g_sandbox_refusal    = 0;
    g_sandbox_bytes_used = 0;
    g_sandbox_byte_max   = max_bytes;
    g_sandbox_work_used  = 0;
    g_sandbox_work_max   = max_work;
    /* #1026: the bare OP_PREDICATE reads the thread's last-observed-slot
     * tracker (g_last_obs_slot_env/idx), not an env, so a descriptor with no
     * operands and no host reference read the HOST's last observed binding
     * through it -- six predicate kinds, six bits per probe, and a flat vs
     * ramping host value told apart from inside the sealed env. Clear the
     * tracker for the run (the descriptor's own observations set it afresh)
     * and restore the host's afterwards, so the host's next bare predicate
     * still reads the host's last observation. The saved tracker must own a
     * reference while it is unpublished: untrusted closure creation can run
     * cycle collection, and vm_obs_slot_dropped cannot invalidate a pointer
     * hidden in this local. Restore it before dropping the reference so that
     * destruction can invalidate the published tracker normally. */
    Env *saved_last_obs_env = g_last_obs_slot_env;
    int  saved_last_obs_idx = g_last_obs_slot_idx;
    if (saved_last_obs_env) env_incref(saved_last_obs_env);
    g_last_obs_slot_env = NULL;
    g_last_obs_slot_idx = -1;

    /* An execution-budget refusal exits without running catch handlers or
     * trailing unobserved/try epilogues. Restore the caller's dynamic scope
     * after the VM has released the run's frames and operands. */
    int saved_try_depth = g_try_depth;
    int saved_unobserved_depth = g_unobserved_depth;
    /* Source compilation is part of the sandbox boundary, not host setup.
     * Reject oversized text before tokenization. The size estimate alone
     * cannot predict token density, so also charge allocator requests and
     * stop at safe boundaries. Execution has its own full allowance.
     *
     * Keep this after the sealed root and all three budgets are armed: source
     * is compiled against exactly the environment it will execute in. */
    if (source_form) {
        size_t source_len = source ? strlen(source) : 0;
        size_t fixed = EIGS_NARROW(size_t, 1024) * 1024;
        int compile_fits = source_len <= (SIZE_MAX - fixed) / 128 &&
                           source_len * 128 + fixed <= max_bytes;
        if (!compile_fits) {
            rt_error(EK_SANDBOX, 0,
                     "source compile budget exceeded (source_bytes=%zu, max_bytes=%zu)",
                     source_len, max_bytes);
        } else {
            int saved_errors = g_parse_errors;
            g_parse_errors = 0;
            g_first_error_line = 0;
            g_first_error_col = 0;
            g_first_error_msg[0] = '\0';
            eigs_diag_suppress_begin();
            /* Compiling sandboxed source must not arm process-wide temporal
             * history: a `prev of x` compiled here would make later HOST
             * assignments to x record history that a later sandbox could
             * read. Suppression is per-thread and nestable (trace.h). */
            trace_arm_suppress_begin();
            eigs_current->compile_remaining = max_bytes;
            eigs_current->compile_exhausted = 0;
            EIGS_HEAP_SOURCE_UNIT(unit);
            TokenList tl = tokenize(source ? source : "");
            ASTNode *ast = eigs_compile_exhausted() ? NULL : parse(&tl);
            if (!eigs_compile_exhausted() && g_parse_errors == 0 && ast) {
                /* The run refuses to load anything, so do not ask the file
                 * system or the source provider for what its text names. */
                int saved_scan = g_obs_gate_scan_enabled;
                g_obs_gate_scan_enabled = 0;
                chunk = compile_ast(ast, sbox, source ? source : "", "<sandbox>");
                g_obs_gate_scan_enabled = saved_scan;
            }
            free_tokenlist(&tl);
            free_ast(ast);
            /* Only accepted code can be scanned: in a chunk with errors, a
             * name's index can be a placeholder (check_const_index). */
            int temporal = chunk && !g_parse_errors && chunk_reads_shared_temporal(chunk);
            /* The source has used what it did of its budget: publishing can
             * collect, and a poll after it would measure other threads. */
            eigs_current->compile_remaining = 0;
            if (!temporal) vm_heap_unit_publish(&unit, 1);
            int heap_stop = eigs_current->compile_heap_stop;
            int exhausted = !heap_stop && eigs_current->compile_exhausted;
            eigs_current->compile_heap_stop = 0;
            eigs_current->compile_exhausted = 0;
            trace_arm_suppress_end();
            int front_errors = g_parse_errors;
            eigs_diag_suppress_end();
            g_parse_errors = saved_errors;
            if (heap_stop || exhausted || front_errors || !chunk) {
                if (chunk) chunk_free(chunk);
                chunk = NULL;
            }
            if (heap_stop) {
                eigs_current->heap_pending = 0;
                eigs_current->heap_hard_crossed = 0;
                eigs_heap_arm_recovery();
                rt_error(EK_LIMIT, 0, "heap cap exceeded");
            } else if (exhausted) {
                rt_error(EK_SANDBOX, 0, "source compile budget exceeded (max_bytes=%zu)", max_bytes);
            } else if (!chunk) {
                int line = g_first_error_line > 0 ? g_first_error_line : 1;
                /* A line-only diagnostic points to its first source token.
                 * An incomplete expression points just past the line. */
                int col = g_first_error_col + 1;
                if (!g_first_error_col_known) {
                    const char *start = source ? source : "";
                    for (int n = 1; n < line && *start; n++) {
                        const char *end = strchr(start, '\n');
                        if (!end) break;
                        start = end + 1;
                    }
                    int offset = 0;
                    if (strcmp(g_first_error_msg, "expected expression") == 0) {
                        while (start[offset] && start[offset] != '\n') offset++;
                    } else {
                        eigs_measure_indent(start, &offset);
                    }
                    col = offset + 1;
                }
                char diagnostic[512];
                snprintf(diagnostic, sizeof diagnostic, "%.450s (line %d, column %d)",
                         g_first_error_msg[0] ? g_first_error_msg : "compile error", line, col);
                rt_error(EK_PARSE, line, "%s", diagnostic);
                snprintf(g_error_file, sizeof g_error_file, "%s", "<sandbox>");
            } else if (temporal) {
                /* The descriptor path rejects this before building; source
                 * only has a chunk now, so the same rule applies here.
                 * Temporal history belongs to the host thread, not the sealed
                 * Env: `prev` could otherwise recover a host builtin or closure
                 * the allowlist never sees. */
                chunk_free(chunk);
                chunk = NULL;
                rt_error(EK_SANDBOX, 0, "sandbox source cannot access temporal history");
            }
        }
    }
    if (source_form && chunk) eigs_obs_enable_runtime("sandbox_run source", NULL, 0, NULL);
    Value *result = chunk ? vm_execute(chunk, sbox) : NULL;
    g_try_depth = saved_try_depth;
    g_unobserved_depth = saved_unobserved_depth;

    g_last_obs_slot_env = saved_last_obs_env;
    g_last_obs_slot_idx = saved_last_obs_idx;
    if (saved_last_obs_env) env_decref(saved_last_obs_env);

    /* #965 (fix5): the run fails on the sticky policy-refusal record too, not
     * only on the catch-clearable g_has_error — a byte-budget refusal the
     * untrusted chunk CAUGHT is still a refused run. */
    int ok = (g_has_error || g_sandbox_refusal) ? 0 : 1;
    /* #965 (fix1): restore the budget/loop state BEFORE building any error
     * result. The dicts below are made of make_dict/make_str calls, which
     * CHARGE an armed budget — and after a refusal the budget is exhausted,
     * so each diagnostic allocation refused again and rt_error CLOBBERED
     * g_error_raw before it could be read into the message, replacing the
     * original "used U + R > M" numbers with a re-entrant refusal's. With
     * the budget disarmed first, error construction charges nothing and the
     * original diagnostic survives verbatim. cap_hit/loop_max are snapshotted
     * for the partial-run message, which is the only consumer. */
    int cap_hit = g_sandbox_cap_hit;
    int loop_max = g_sandbox_loop_max;
    g_sandbox_loop_max = saved_max;
    g_sandbox_cap_hit = saved_cap_hit;
    g_loop_iterations = saved_iters;
    g_sandbox_loop_iterations = saved_sandbox_iters;
    g_loop_backedge_count = saved_backedge_iters;   /* #940 */
    g_sandbox_active     = saved_sb_active;
    g_sandbox_bytes_used = saved_sb_used;
    g_sandbox_byte_max   = saved_sb_max;
    g_sandbox_work_used  = saved_work_used;
    g_sandbox_work_max   = saved_work_max;
    /* The names of the wrapper that we assemble now are the caller's. Those of
     * the run stay until nothing refers to them: a function or environment of
     * the run can outlive it, held by the host or as garbage. */
    eigs_current->intern_tbl = saved_names;
    env_intern_table_unref(run_names);

    /* A cap-truncated loop is NOT a clean run: the program continued past a
     * silently cut loop and produced partial results with exit 0. Reporting
     * ok:1 let a graded validator award its top "runs cleanly" rung to
     * infinite and truncated programs (found by iLambdaAi's grader review,
     * 2026-08-17). Surface it as a structured sandbox error instead. */
    if (ok && cap_hit) {
        ok = 0;
        Value *ev = make_dict(4);
        dict_set_owned(ev, "kind", make_str("sandbox"));
        char capmsg[96];
        snprintf(capmsg, sizeof(capmsg),
                 "loop budget exhausted (max_iterations=%d): partial run",
                 loop_max);
        dict_set_owned(ev, "message", make_str(capmsg));
        dict_set_owned(ev, "line", make_int(0));
        dict_set_owned(ev, "file", make_str("<sandbox>"));
        dict_set_owned(out, "error", ev);
    }
    if (!ok && g_sandbox_refusal) {
        /* #965 (fix5): the run failed BECAUSE of a sandbox policy refusal —
         * report the FIRST refusal's own triple. Not the latched g_error_*,
         * which an earlier caught ordinary error (e.g. throw("sentinel")) may
         * occupy without being a refusal; and not a later error. */
        Value *ev = make_dict(4);
        dict_set_owned(ev, "kind",
                       make_str(err_kind_name(EIGS_NARROW(unsigned, g_sandbox_refusal_kind))));
        dict_set_owned(ev, "message", make_str(g_sandbox_refusal_msg));
        dict_set_owned(ev, "line", make_int(g_sandbox_refusal_line));
        dict_set_owned(ev, "file", make_str(g_sandbox_refusal_file));
        dict_set_owned(out, "error", ev);
        if (g_has_error) {
            g_has_error = 0;
            eigs_clear_error_value();
        }
    } else if (g_has_error) {
        /* #406: surface the failure structurally on the result dict so the
         * graded ladder can discriminate (sandbox denial vs type error vs
         * parse) without re-running outside the sandbox. Keep the sandbox result compact. Live catch
         * bindings also retain frame snapshots. */
        Value *ev = make_dict(4);
        dict_set_owned(ev, "kind", make_str(err_kind_name(EIGS_NARROW(unsigned, g_error_kind))));
        dict_set_owned(ev, "message", make_str(g_error_raw));
        dict_set_owned(ev, "line", make_int(g_error_line));
        dict_set_owned(ev, "file", make_str(g_error_file));
        dict_set_owned(out, "error", ev);
        g_has_error = 0;
        eigs_clear_error_value();
    }

    /* A callable in the result is a containment break, not a value: calling it
     * from the host runs sandbox-authored code with the caps already restored.
     * Drop the result and report it as a sandbox denial — same {kind, message,
     * line} shape as any other refusal, so a grading ladder sees it. */
    long scan_budget = SANDBOX_RESULT_MAX_NODES;
    int scan_unverified = 0;
    int scan_hit = result &&
        sandbox_value_has_callable(result, 0, &scan_budget, &scan_unverified);
    if (scan_hit) {
        val_decref(result);
        result = NULL;
    }
    if (scan_hit && ok) {
        ok = 0;
        Value *ev = make_dict(4);
        dict_set_owned(ev, "kind", make_str(err_kind_name(EK_SANDBOX)));
        dict_set_owned(ev, "message",
                       make_str(scan_unverified
                                ? "sandbox result too large to scan for "
                                  "callables (exceeds the result node/depth "
                                  "budget); refusing to cross the boundary"
                                : "sandbox result contains a callable; "
                                  "functions cannot cross the sandbox boundary"));
        dict_set_owned(ev, "line", make_int(0));
        dict_set_owned(ev, "file", make_str("<sandbox>"));
        dict_set_owned(out, "error", ev);
    }

    dict_set(out, "ok", make_bool(ok != 0));   /* #1637: ok is a bool (immortal) */
    if (result) { dict_set(out, "result", result); val_decref(result); }
    chunk_free(chunk);
    env_decref(sbox);
    g_sandbox_error_latched = saved_sb_error_latched;
    g_sandbox_refusal      = saved_sb_refusal;
    g_sandbox_refusal_kind = saved_sb_refusal_kind;
    g_sandbox_refusal_line = saved_sb_refusal_line;
    memcpy(g_sandbox_refusal_file, saved_sb_refusal_file,
           sizeof saved_sb_refusal_file);
    memcpy(g_sandbox_refusal_msg, saved_sb_refusal_msg,
           sizeof saved_sb_refusal_msg);
    return sandbox_finish_run(out);
}

/* record_history of flag — enable (nonzero) or disable (0) in-memory
 * history recording, which the temporal queries read: `prev of x` and
 * `<kw> is x at <line>` (value history via g_trace_hist) plus the observer-state
 * forms `where/why/how is x at <line>` (entropy/dH history via g_trace_obs_hist).
 * Both are enabled together. The C compiler turns these on automatically when it
 * compiles a temporal query; a self-hosted compiler (whose output runs via
 * vm_run_bytecode) calls this to do the same. A tape keeps its assignment
 * hooks armed when this history is disabled. Returns the previous in-memory
 * request, independent of tape recording. */
Value* builtin_record_history(Value *arg) {
    if (!arg || !val_is_number(arg)) {
        rt_error(EK_TYPE, 0, "record_history requires a number flag (nonzero=on, 0=off), got %s",
                      arg ? val_type_name(arg->type) : "null");
        return make_null();
    }
    int prev = trace_history_requested();
    double flag = eigs_float_arg(arg, "record_history");
    if (g_has_error) return make_null();
    int on = flag != 0.0;
    /* #827: no name to narrow on — a self-hosted compiler calling this is
     * standing in for the whole-program arming, so it gets the wildcard. */
    if (on) { trace_arm_history_all(); trace_flag_store(g_trace_obs_hist_storage, 1); }
    else    trace_history_disable();
    return make_int(prev);
}

/* ==== BUILTIN: tensor_save ==== */
/* tensor_save of [tensor, path] — save 1D or 2D list to binary file.
 * Format: [uint32 ndim][uint32 rows][uint32 cols][uint32 flags]
 *         [float64 × N: data]
 *         [float64 × N × 5: observer state (entropy, dH, last_entropy, obs_age, prev_dH)]
 * flags bit 0 = has observer state */
/* ==== BUILTIN: copy_into ==== */
/* copy_into of [dest, dest_offset, src]
 * Copies elements from src into dest starting at dest_offset:
 * `copy_into of [dest, offset, src]`. Lists into a list; a buffer or a list
 * of numbers into a buffer. Mutates dest in-place, returns dest.
 * #1069: every failure used to `return make_null()` silently -- a wrong arity,
 * a non-list dest, a swapped argument order (docs/reference/BUILTINS.md listed
 * [dest, src, offset] while this read [dest, offset, src]) -- and a buffer
 * destination was one of them. Loud now, like the rest of the numeric
 * contexts; the doc row states the order this code reads. */
Value* builtin_copy_into(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "copy_into");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 3) {
        rt_error(EK_TYPE, 0, "copy_into requires [dest, offset, src]");
        return make_null();
    }
    Value *dest = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *offv = list_get_view(arg, 1, &view_arg_1);
    EIGS_VIEW(view_arg_2);
    Value *src = list_get_view(arg, 2, &view_arg_2);
    if (!offv || !val_is_number(offv)) {
        rt_error(EK_TYPE, 0, "copy_into: offset must be a number, got %s (the order is [dest, offset, src])",
                 offv ? val_type_name(offv->type) : "null");
        return make_null();
    }
    int offset = builtin_c_int(offv, "copy_into");
    if (g_has_error) return make_null();
    if (offset < 0) { rt_error(EK_INDEX, 0, "copy_into: offset %d is negative", offset); return make_null(); }
    if (dest && dest->type == VAL_BUFFER) {
        /* buffer destination: numbers from a buffer or a list of numbers */
        if (src && src->type == VAL_BUFFER) {
            for (int i = 0; i < src->data.buffer.count && offset + i < dest->data.buffer.count; i++)
                dest->data.buffer.data[offset + i] = src->data.buffer.data[i];
            return dest;   /* borrowed, like the list path below */
        }
        if (src && src->type == VAL_LIST) {
            for (int i = 0; i < src->data.list.count && offset + i < dest->data.buffer.count; i++) {
                ValType type = list_elem_type(src, i);
                if (type != VAL_FLOAT && type != VAL_INT) {
                    rt_error(EK_TYPE, 0, "cannot store %s in a buffer (copy_into element %d; buffers hold numbers)",
                             val_type_name(type), i);
                    return make_null();
                }
            }
            for (int i = 0; i < src->data.list.count && offset + i < dest->data.buffer.count; i++) {
                EIGS_VIEW(view_src_i);
                Value *it = list_get_view(src, i, &view_src_i);
                if (!it || !val_is_number(it)) {
                    rt_error(EK_TYPE, 0, "cannot store %s in a buffer (copy_into element %d; buffers hold numbers)",
                             it ? val_type_name(it->type) : "null", i);
                    return make_null();
                }
                double value = eigs_arithmetic_float(it, "copy_into");
                if (g_has_error) return make_null();
                dest->data.buffer.data[offset + i] = value;
            }
            return dest;   /* borrowed, like the list path below */
        }
        rt_error(EK_TYPE, 0, "copy_into: a buffer destination takes a buffer or a list source, got %s",
                 src ? val_type_name(src->type) : "null");
        return make_null();
    }
    if (!dest || dest->type != VAL_LIST || !src || src->type != VAL_LIST) {
        rt_error(EK_TYPE, 0, "copy_into: dest and src must be lists (or a buffer dest), got %s and %s",
                 dest ? val_type_name(dest->type) : "null", src ? val_type_name(src->type) : "null");
        return make_null();
    }
    for (int i = 0; i < src->data.list.count && offset + i < dest->data.list.count; i++) {
        list_set_slot_owned(dest, offset + i, slot_read_owned(list_slot(src, i)));
    }
    return dest;
}

/* ==== BUILTIN: num_copy ==== */
/* num_copy of val → fresh heap-allocated copy of a numeric Value.
 */
Value* builtin_num_copy(Value *arg) {
    BOOL_REFUSE(arg, "num_copy");
    ARG_GUARD(!arg || !val_is_number(arg), "num_copy", "a number", make_null());
    EigsNum n = eigs_arithmetic_number(arg, "num_copy");
    return g_has_error ? make_null() : builtin_number_value(n);
}

/* ==== BUILTIN: concat ==== */
/* concat of [list_a, list_b] → new 1D list with a's elements then b's */
Value* builtin_concat(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "concat");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "concat", "[list, list]", make_null());
    EIGS_VIEW(view_arg_0);
    Value *a = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *b = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!a || a->type != VAL_LIST || !b || b->type != VAL_LIST,
              "concat", "two lists", make_null());
    int total = a->data.list.count + b->data.list.count;
    /* #292: charge the new slots — `result is concat of [result, more]` in a loop
     * grows quadratically and would otherwise aggregate past the budget. */
    if (!sandbox_charge(EIGS_NARROW(size_t, total) * sizeof(Value *))) return make_null();
    Value *result = make_list(total);
    for (int i = 0; i < a->data.list.count; i++)
        list_append_slot(result, list_slot(a, i));
    for (int i = 0; i < b->data.list.count; i++)
        list_append_slot(result, list_slot(b, i));
    return result;
}

/* ==== BUILTIN: range ==== */
/* range of n → [0, 1, ..., n-1]
 * range of [start, end] → [start, start+1, ..., end-1]
 * range of [start, end, step] → [start, start+step, ...] while < end (or > end if step < 0) */
/* A bound outside int range was a UB cast (libFuzzer run 5). No such
 * range could be materialized anyway, so it raises. */
static int range_bound(const Value *v, int *out) {
    int64_t n;
    if (!eigs_int_arg_range(v, INT_MIN, INT_MAX, &n, "range")) return 0;
    *out = EIGS_NARROW(int, n);
    return 1;
}

Value* builtin_range(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "range");
    int start = 0, end = 0, step = 1;

    if (!arg) return make_list(0);

    if (val_is_number(arg)) {
        /* range of n */
        if (!range_bound(arg, &end)) return make_list(0);
    } else if (arg->type == VAL_LIST) {
        int argc = arg->data.list.count;
        /* #497: every provided bound must be numeric. A non-number used to
         * be silently treated as 0 (or fold the whole call to []) — a
         * silent-wrong loop count. */
        for (int i = 0; i < argc && i < 3; i++) {
            EIGS_VIEW(view_arg_i);
            if (!val_is_number(list_get_view(arg, i, &view_arg_i))) {
                rt_error(EK_TYPE, 0,
                    "range: argument %d must be a number, got %s", i,
                    val_type_name(list_get_view(arg, i, &view_arg_i)->type));
                return make_list(0);
            }
        }
        if (argc >= 1) {
            EIGS_VIEW(view_arg_0);
            if (!range_bound(list_get_view(arg, 0, &view_arg_0), &start)) return make_list(0);
        }
        if (argc >= 2) {
            EIGS_VIEW(view_arg_1);
            if (!range_bound(list_get_view(arg, 1, &view_arg_1), &end)) return make_list(0);
        } else
            { end = start; start = 0; } /* single-element list: treat as range of n */
        if (argc >= 3) {
            EIGS_VIEW(view_arg_2);
            if (!range_bound(list_get_view(arg, 2, &view_arg_2), &step)) return make_list(0);
            /* The Euler-like update that feeds step can never produce
             * exactly zero — it trades the zero singularity for infinity.
             * This bound catches the infinity side: a step that would
             * generate an unbounded sequence gets clamped to 1.
             * Division by step below is therefore always safe. */
            if (step == 0) step = 1; /* cppcheck-suppress zerodivcond */
        }
    } else {
        /* #497: a non-num, non-list argument (e.g. a string) is a type
         * error, not a silent empty range. */
        rt_error(EK_TYPE, 0,
            "range requires a number or a list of numbers, got %s",
            val_type_name(arg->type));
        return make_list(0);
    }

    /* Cap at 1M elements to prevent accidental OOM.
     * step is guaranteed non-zero by the Euler invariant bound above. */
    /* int64: with int bounds near INT_MAX (`[0, 2147483647, 2]`, `[-2e9, 2e9]`)
     * the span overflowed int, wrapped negative and became a silent []. */
    int64_t count64;
    if (step > 0) {
        count64 = ((int64_t)end - start + step - 1) / step;
    } else {
        count64 = ((int64_t)start - end - step - 1) / (-(int64_t)step); // cppcheck-suppress zerodivcond
    }
    if (count64 < 0) count64 = 0;
    /* #498: the 1M cap used to size only the prealloc — the loop below still
     * ran to the original `end`, growing the list past the cap (unbounded
     * memory, OOM). Raise loudly instead of silently building a giant list. */
    if (count64 > 1000000) {
        rt_error(EK_LIMIT, 0,
            "range: too many elements (%lld, max 1000000)", (long long)count64);
        return make_list(0);
    }
    int count = EIGS_NARROW(int, count64);
    /* #292: range builds `count` fresh number Values — charge the sandbox budget
     * so a range-in-a-loop can't aggregate past it. */
    if (!sandbox_charge(EIGS_NARROW(size_t, count) * (sizeof(Value) + sizeof(Value *)))) return make_list(0);

    Value *result = make_list_for_overwrite(count);
    /* Keep the induction value in int64: int bounds/step and the 1M cap
     * also keep the final increment in range. Count down without a second
     * increasing index in this allocation loop. */
    int64_t value = start;
    for (int remaining = count; remaining > 0; --remaining, value += step) {
        Value *v = make_int(value);
        list_append(result, v);
        val_decref(v);
    }
    return result;
}

/* fill of [count, value] — create a list of `count` elements all set to `value`.
   Much faster than a loop for large arrays (e.g., 64K memory). */
Value* builtin_fill(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "fill");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "fill requires [count, value]");
        return make_list(0);
    }
    EIGS_VIEW(view_arg_0);
    BOOL_REFUSE(list_get_view(arg, 0, &view_arg_0), "fill");   /* the count; the value may be anything */
    int64_t n = eigs_list_int(arg, 0, "fill");
    if (g_has_error || !eigs_tensor_count_valid(n, "fill")) return make_null();
    int count = EIGS_NARROW(int, n);
    EigsSlot val = list_slot(arg, 1);
    /* #292: charge the sandbox budget — fill stores `count` slots pointing at the
     * shared value (the per-iteration aggregate that defeats the loop cap). */
    if (!sandbox_charge(EIGS_NARROW(size_t, count) * sizeof(Value *))) return make_null();
    Value *result = make_list(count);
    for (int i = 0; i < count; i++)
        list_append_slot(result, val);
    return result;
}

/* ==== BUILTIN: set_at — mutate a list element in place ==== */
/* set_at of [list, index, value] — sets list[index] = value, returns list */
/* set_at of [list, row, col, value] — sets list[row][col] = value for 2D */
/* #499: out-of-range / non-list / non-integer index used to be a silent
 * no-op (set_at) or a fold-to-0 (get_at) — inconsistent with the `xs[i]`
 * operator, which raises index_range. These helpers raise the same kinds. */
static int at_index(Value *idx_val, int count, const char *what,
                    int *out) {
    if (!idx_val || !val_is_number(idx_val)) {
        rt_error(EK_TYPE, 0, "%s index must be an integer", what);
        return 0;
    }
    int idx = builtin_c_int(idx_val, what);
    if (g_has_error) return 0;
    if (idx < 0) idx += count;          /* #312: negative counts from end */
    if (idx < 0 || idx >= count) {
        rt_error(EK_INDEX, 0, "index %d out of range (list length %d)",
                 builtin_c_int(idx_val, what), count);
        return 0;
    }
    *out = idx;
    return 1;
}

/* #1093: the buffer twin of at_index — same negative-from-the-end rule, but
 * the diagnostic `b[i]` and `buf_get` already use for a buffer, so `set_at of
 * [buf, 9, v]` and `buf[9]` do not report the same fault two different ways. */
static int buf_at_index(Value *idx_val, int count, int *out, const char *who) {
    if (!idx_val || !val_is_number(idx_val)) {
        rt_error(EK_TYPE, 0, "buffer index must be a number, got %s",
                 val_type_name(idx_val ? idx_val->type : VAL_NULL));
        return 0;
    }
    int idx = builtin_c_int(idx_val, who);
    if (g_has_error) return 0;
    if (idx < 0) idx += count;
    if (idx < 0 || idx >= count) {
        rt_error(EK_INDEX, 0, "buffer index %d out of range (length %d)",
                 builtin_c_int(idx_val, who), count);
        return 0;
    }
    *out = idx;
    return 1;
}

Value* builtin_set_at(Value *arg) {
    if (!arg || arg->type != VAL_LIST) {
        rt_error(EK_TYPE, 0, "set_at requires [list, index, value] or "
                 "[list, row, col, value]");
        return make_null();
    }
    int argc = arg->data.list.count;
    /* #1093: `zeros of n` is a buffer now, so the indexed accessors take one
     * in the container position — 1-D on any buffer, [row, col] on a shaped
     * one. A non-number value is refused with buf_set's message rather than
     * silently type-punned. `at_index`'s negative-from-the-end rule applies
     * to buffers too. */
    Value *buf = (argc == 3 || argc == 4) ? list_get_ref(arg, 0) : NULL;
    if (buf && buf->type == VAL_BUFFER) {
        EIGS_VIEW(value_view);
        Value *val = list_get_view(arg, argc == 3 ? 2 : 3, &value_view);
        int64_t off;
        if (argc == 3) {
            int idx;
            EIGS_VIEW(view_arg_1);
            if (!buf_at_index(list_get_view(arg, 1, &view_arg_1), buf->data.buffer.count,
                              &idx, "set_at")) return make_null();
            off = idx;
        } else if (argc == 4 && buf->data.buffer.rows > 0) {
            int row, col;
            EIGS_VIEW(view_arg_1);
            if (!buf_at_index(list_get_view(arg, 1, &view_arg_1), buf->data.buffer.rows,
                              &row, "set_at")) return make_null();
            EIGS_VIEW(view_arg_2);
            if (!buf_at_index(list_get_view(arg, 2, &view_arg_2), buf->data.buffer.cols,
                              &col, "set_at")) return make_null();
            off = (int64_t)row * buf->data.buffer.cols + col;
        } else {
            rt_error(EK_TYPE, 0, "set_at: [buffer, row, col, value] needs a "
                     "shaped buffer (see reshape)");
            return make_null();
        }
        if (!val || !val_is_number(val)) {
            rt_error(EK_TYPE, 0, "cannot store %s in a buffer (buffers hold numbers)",
                     val_type_name(val ? val->type : VAL_NULL));
            return make_null();
        }
        double value = eigs_arithmetic_float(val, "set_at");
        if (g_has_error) return make_null();
        buf->data.buffer.data[off] = value;
        /* Direct child of the arg vector — the borrow protocol (#720,
         * vm_borrow_compensate) compensates at the call site, exactly as for
         * the list path's `return list`. */
        return buf;
    }
    if (argc == 3) {
        /* 1D: set_at of [list, index, value] */
        Value *list = list_get_ref(arg, 0);
        if (!list || list->type != VAL_LIST) {
            rt_error(EK_TYPE, 0, "set_at: first argument must be a list");
            return make_null();
        }
        int idx;
        EIGS_VIEW(view_arg_1);
        if (!at_index(list_get_view(arg, 1, &view_arg_1), list->data.list.count, "set_at", &idx))
            return make_null();
        list_set_slot_owned(list, idx, slot_read_owned(list_slot(arg, 2)));
        return list;
    }
    if (argc == 4) {
        /* 2D: set_at of [list, row, col, value] */
        Value *list = list_get_ref(arg, 0);
        if (!list || list->type != VAL_LIST) {
            rt_error(EK_TYPE, 0, "set_at: first argument must be a list");
            return make_null();
        }
        int row;
        EIGS_VIEW(view_arg_1);
        if (!at_index(list_get_view(arg, 1, &view_arg_1), list->data.list.count, "set_at row", &row))
            return make_null();
        EIGS_VIEW(view_list_row);
        Value *rowv = list_get_view(list, row, &view_list_row);
        if (!rowv || rowv->type != VAL_LIST) {
            rt_error(EK_TYPE, 0, "set_at: row %d is not a list", row);
            return make_null();
        }
        int col;
        EIGS_VIEW(view_arg_2);
        if (!at_index(list_get_view(arg, 2, &view_arg_2), rowv->data.list.count, "set_at col", &col))
            return make_null();
        list_set_slot_owned(rowv, col, slot_read_owned(list_slot(arg, 3)));
        return list;
    }
    rt_error(EK_TYPE, 0, "set_at takes [list, index, value] or "
             "[list, row, col, value]");
    return make_null();
}

/* ==== BUILTIN: get_at — read a list element ==== */
/* get_at of [list, index] or get_at of [list, row, col] */
Value* builtin_get_at(Value *arg) {
    if (!arg || arg->type != VAL_LIST) {
        rt_error(EK_TYPE, 0, "get_at requires [list, index] or [list, row, col]");
        return make_null();
    }
    int argc = arg->data.list.count;
    /* #1093: same buffer reading as set_at above. */
    EIGS_VIEW(view_arg_0);
    if ((argc == 2 || argc == 3) && list_get_view(arg, 0, &view_arg_0)
        && list_get_view(arg, 0, &view_arg_0)->type == VAL_BUFFER) {
        Value *buf = list_get_view(arg, 0, &view_arg_0);
        if (argc == 2) {
            int idx;
            EIGS_VIEW(view_arg_1);
            if (!buf_at_index(list_get_view(arg, 1, &view_arg_1), buf->data.buffer.count,
                              &idx, "get_at")) return make_null();
            return make_float(buffer_read_f64(buf, idx));
        }
        if (argc == 3 && buf->data.buffer.rows > 0) {
            int row, col;
            EIGS_VIEW(view_arg_1);
            if (!buf_at_index(list_get_view(arg, 1, &view_arg_1), buf->data.buffer.rows,
                              &row, "get_at")) return make_null();
            EIGS_VIEW(view_arg_2);
            if (!buf_at_index(list_get_view(arg, 2, &view_arg_2), buf->data.buffer.cols,
                              &col, "get_at")) return make_null();
            return make_float(buffer_read_f64(buf, (int64_t)row * buf->data.buffer.cols + col));
        }
        rt_error(EK_TYPE, 0, "get_at: [buffer, row, col] needs a shaped buffer "
                 "(see reshape)");
        return make_null();
    }
    if (argc == 2) {
        Value *list = list_get_ref(arg, 0);
        if (!list || list->type != VAL_LIST) {
            rt_error(EK_TYPE, 0, "get_at: first argument must be a list");
            return make_null();
        }
        int idx;
        EIGS_VIEW(view_arg_1);
        if (!at_index(list_get_view(arg, 1, &view_arg_1), list->data.list.count, "get_at", &idx))
            return make_null();
        return list_get_owned(list, idx);   /* grandchild of arg: vm_borrow_scan never sees it, so it is owned */
    }
    if (argc == 3) {
        Value *list = list_get_ref(arg, 0);
        if (!list || list->type != VAL_LIST) {
            rt_error(EK_TYPE, 0, "get_at: first argument must be a list");
            return make_null();
        }
        int row;
        EIGS_VIEW(view_arg_1);
        if (!at_index(list_get_view(arg, 1, &view_arg_1), list->data.list.count, "get_at row", &row))
            return make_null();
        EIGS_VIEW(view_list_row);
        Value *rowv = list_get_view(list, row, &view_list_row);
        if (!rowv || rowv->type != VAL_LIST) {
            rt_error(EK_TYPE, 0, "get_at: row %d is not a list", row);
            return make_null();
        }
        int col;
        EIGS_VIEW(view_arg_2);
        if (!at_index(list_get_view(arg, 2, &view_arg_2), rowv->data.list.count, "get_at col", &col))
            return make_null();
        return list_get_owned(rowv, col);   /* grandchild of arg: owned, as above */
    }
    rt_error(EK_TYPE, 0, "get_at takes [list, index] or [list, row, col]");
    return make_null();
}

/* ================================================================
 * CONCURRENCY: spawn/join/channel builtins
 * ================================================================ */

typedef struct EigsThreadHandle {
    Value *fn;
    Value **fn_args;       /* arg_count Value* — owned copies */
    int fn_arg_count;
    Env *parent_env;
    EigsState *parent_state;  /* state the spawning thread is attached to */
    void *http_context;       /* opaque ext_http TLS inherited by spawn */
    EigsExitScope *exit_scope; /* owned snapshot BEFORE pthread_create */
    struct TraceSpawnBinding *trace_binding; /* owned, reserved before launch */
    struct EigsThreadHandle *deferred_next;
    Value *result;
    /* Runtime-error metadata crosses as plain C data.  A user-thrown payload
     * crosses as the same deep copy used by channels; the handle owns both. */
    ErrKind error_kind;
    char *error_message;
    Value *error_value;
    volatile int done;
    pthread_t tid;
    /* A spawned function is still part of the evaluation that created it.
     * In particular, a sandbox/fuzz loop cap must not be escaped merely by
     * moving the loop onto a worker thread. */
    int sandbox_loop_max;
} ThreadHandle;

static void *thread_entry(void *arg) {
    ThreadHandle *h = (ThreadHandle *)arg;
    /* Attach this OS thread to the parent's state. eigs_thread_attach
     * performs the required thread initialization, so the legacy call site
     * has moved into the lifecycle. */
    eigs_thread_attach(h->parent_state);
#if EIGENSCRIPT_EXT_HTTP
    ext_http_thread_context_set(h->http_context);
#endif
    trace_spawn_attach(h->trace_binding);
    eigs_thread_set_exit_scope(h->exit_scope);
    static uint32_t next_worker;
    eigs_current->worker_id = __atomic_add_fetch(&next_worker, 1, __ATOMIC_RELAXED);
    eigs_current->is_spawn_worker = 1;
    for (int i = 0; i < h->fn_arg_count; ++i)
        value_adopt_copy(h->fn_args[i]);
    g_sandbox_loop_max = h->sandbox_loop_max;
    g_sandbox_cap_hit = 0;
    g_loop_iterations = 0;
    g_sandbox_loop_iterations = 0;
    g_loop_backedge_count = 0;
    Value *fn = h->fn;
    /* A worker may first get CPU after its eval has already exited and a
     * newer eval has begun. Do not invoke even one builtin/body in that case. */
    if (eigs_state_exit_requested(h->parent_state, &g_exit_code)) {
        g_exit_requested = 1;
        g_has_error = 1;
        h->result = make_null();
    } else if (fn->type == VAL_FN) {
        Env *call_env = env_new(fn->data.fn.closure);
        int bind_n = h->fn_arg_count;
        if (bind_n > fn->data.fn.param_count) bind_n = fn->data.fn.param_count;
        /* #989: a 1-parameter callee RE-COLLECTS the whole argument list at
         * every other entry point (`one of [5, 6]` binds `a = [5, 6]`), but
         * here `bind_n = min(...)` bound 5 and dropped 6 with no diagnostic.
         * Over-arity on 2+-param callees is refused at the spawn site, so
         * this was the last place surplus arguments could still vanish
         * silently. Re-collect instead of truncating, matching the oracle. */
        int recollected = (fn->data.fn.param_count == 1 && h->fn_arg_count > 1);
        if (recollected) {
            Value *collected = make_list(h->fn_arg_count);
            for (int i = 0; i < h->fn_arg_count; i++)
                list_append(collected, h->fn_args[i]);
            env_set_local_owned(call_env, fn->data.fn.params[0], collected);
        }
        for (int i = 0; !recollected && i < bind_n; i++) {
            env_set_local(call_env, fn->data.fn.params[i], h->fn_args[i]);
        }
        /* Under-arity null-fill — skipped when the single slot was
         * re-collected above, or it would overwrite the collected list. */
#ifdef EIGS_TEST_HOOK_UNDERARITY
        if (!recollected && bind_n < fn->data.fn.param_count)   /* #2754 fixture */
            eigs_underarity_hook_skip(fn->data.fn.param_count - bind_n, 0);
#else
        for (int i = bind_n; !recollected && i < fn->data.fn.param_count; i++) {
            env_set_local_owned(call_env, fn->data.fn.params[i], make_null());
        }
#endif
        Value *result = make_null();
        g_returning = 0;
        g_return_val = NULL;
        if (fn->data.fn.body_count == -1) {
            EigsChunk *fn_chunk = (EigsChunk *)fn->data.fn.body;
            if (fn_chunk->local_count > fn->data.fn.param_count)
                env_reserve_slots(call_env, fn_chunk->local_count);
            /* #997: state the REAL argc so an under-arity spawn still fires
             * the callee's defaults — `spawn of [d, 1]` on
             * `define d(a, b is 3)` bound b = null where `d of 1` binds 3.
             * A re-collected single slot counts as one supplied argument. */
            int supplied = recollected ? 1 : h->fn_arg_count;
            result = vm_execute_argc(fn_chunk, call_env, supplied);
        } else {
            /* AST-based function — should not happen after bytecode migration */
            result = make_null();
        }
        /* vm_execute returns an OWNED ref (cf. main.c, which decrefs it); the
         * handle takes over that single ref via h->result. thread_join transfers
         * it to the caller; handle_table_drain decrefs it for an unjoined worker.
         * An extra incref here was a second ref with no owner — it leaked the
         * worker's heap-allocated return value (transient returns masked
         * it, since those aren't individually refcounted). */
        h->result = result;
        env_decref(call_env);
    } else if (fn->type == VAL_BUILTIN) {
        /* Builtins take a single Value*; pass args[0] for 1-arg form,
         * or a list of all args for N-arg form (consistent with how
         * EigenScript surfaces multi-arg calls to builtins). */
        Value *bin_arg;
        if (h->fn_arg_count == 0) {
            bin_arg = make_null();
        } else if (h->fn_arg_count == 1) {
            bin_arg = h->fn_args[0];
            val_incref(bin_arg);
        } else {
            Value *l = make_list(h->fn_arg_count);
            for (int i = 0; i < h->fn_arg_count; i++)
                list_append(l, h->fn_args[i]);
            bin_arg = l;
        }
        Value *result = eigs_call_builtin(fn, bin_arg);
        /* #720: this site owns bin_arg (increfed above, or freshly built)
         * and drops it below, so it runs the VM's own contract —
         * caller_owns_arg=1, and `result == bin_arg` transfers rather than
         * being decrefed. `spawn of [append, xs, 5]` returns a borrowed
         * direct child and used to hand the handle a ref it never held. */
        if (!result) {
            result = make_null();
        } else {
            vm_borrow_compensate(bin_arg, result, 1, fn, NULL);
        }
        if (result != bin_arg) val_decref(bin_arg);
        /* The handle takes over the now-owned ref (see the VAL_FN path
         * above) — no extra incref, which would leak. */
        h->result = result;
    }
    /* Clone the return value before detaching the worker thread. */
    if (h->result) {
        Value *cloned = value_copy_for_thread(h->result);
        val_decref(h->result);
        h->result = cloned;
    }
    /* #1112: an uncaught error on this worker (either path above — a
     * VAL_FN body that unwound, or a builtin that raised, e.g. the replay
     * refusal of `recv`) has already been printed; it used to leave the
     * process exit status at 0, the silent-success #493 closed for tasks.
     * Count it on the STATE so main fails the run. `exit of N` sets
     * g_has_error only to unwind and is latched separately — not a death. */
    if (g_has_error && !g_exit_requested) {
        if (g_error_value)
            h->error_value = value_copy_for_thread(g_error_value);
        h->error_kind = EIGS_NARROW(unsigned, g_error_kind);
        h->error_message = xstrdup(g_error_raw);
        __atomic_add_fetch(&eigs_current->state->spawn_err_count, 1, __ATOMIC_RELAXED);
    }
    /* An uncaught throw on this thread leaves its structured payload in
     * thread-local storage; release it before the thread exits. */
    eigs_clear_error_value();
#if EIGENSCRIPT_EXT_HTTP
    ext_http_thread_context_set(NULL);
#endif
    /* Detach from the state and clear TLS. The
     * cycle collector resumes when the last worker is JOINED and the joiner
     * is the only attached thread (spawn_mt_maybe_clear, #1147), or at the
     * exit drain. */
    eigs_thread_detach();
    /* Completion has the same wakeup lock as exit. Publish only after detach,
     * so a joiner reaching pthread_join has no remaining runtime/I/O work to
     * wait for. The owning join/drain keeps h and the state alive throughout. */
    pthread_mutex_lock(&h->parent_state->exit_mutex);
    __atomic_store_n(&h->done, 1, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&h->parent_state->exit_cond);
    pthread_mutex_unlock(&h->parent_state->exit_mutex);
    return NULL;
}

static void thread_handle_free(ThreadHandle *h) {
    if (h->result) val_decref(h->result);
    if (h->error_value) val_decref(h->error_value);
    free(h->error_message);
    val_decref(h->fn);
    for (int i = 0; i < h->fn_arg_count; i++) val_decref(h->fn_args[i]);
    free(h->fn_args);
    eigs_exit_scope_release(h->exit_scope);
    trace_spawn_release(h->trace_binding);
    free(h);
}

/* #1147: return the state to single-threaded mode once the last worker is
 * joined. `multithreaded` used to be cleared only by the exit drain, so one
 * spawn+join turned the cycle collector (and the JIT, and the parked-env
 * reuse) off for the rest of the run: 117x peak RSS on a closure-cycle loop.
 *
 * Two conditions, both required:
 *   live_workers == 0  no spawned worker is unjoined. The count rises BEFORE
 *                      pthread_create, so a worker that exists but has not
 *                      attached yet (and so is not in st->threads) still
 *                      counts — the threads list alone would miss it.
 *   sole attachment    the caller is the state's only attached thread. An
 *                      embedder may attach more host threads to one state;
 *                      a worker that joins its sibling is never alone,
 *                      because the thread that spawned it is attached.
 * Checked and cleared under threads_lock, so no attach interleaves. The
 * joined worker detached (left st->threads, drained its freelists) before
 * its pthread_join returned, which is the happens-before for every write it
 * made; from here only this thread touches the value graph, exactly as
 * before the first spawn. The MT flag gates no lock held across a builtin
 * call (the env/registry locks are taken and released inside one C
 * function), so no lock taken under MT is left to be released under ST.
 * This thread's vm.c hot caches are reset like an attach does. */
static void spawn_mt_maybe_clear(EigsState *st) {
    if (!st || !eigs_current || !st->multithreaded) return;
    if (__atomic_load_n(&st->live_workers, __ATOMIC_ACQUIRE) != 0) return;
    pthread_mutex_lock(&st->threads_lock);
    int alone = st->threads == eigs_current && eigs_current->next == NULL;
    if (alone && __atomic_load_n(&st->live_workers, __ATOMIC_ACQUIRE) == 0)
        st->multithreaded = 0;
    else
        alone = 0;
    pthread_mutex_unlock(&st->threads_lock);
    if (alone) {
        gc_flush_thread_roots();
        vm_thread_reset_caches();
    }
}

Value* builtin_spawn(Value *arg) {
    Value *fn = arg;
    Value **fn_args = NULL;
    int fn_arg_count = 0;
    /* Accept bare function (0 args) or [fn, arg1, arg2, ...] (N args) */
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1) {
        fn = list_get_ref(arg, 0);
        fn_arg_count = arg->data.list.count - 1;
        if (fn_arg_count > 0) {
            fn_args = xmalloc(sizeof(Value*) * fn_arg_count);
            for (int i = 0; i < fn_arg_count; i++) {
                fn_args[i] = list_get_owned(arg, i + 1);
            }
        }
    }
    if (!fn || (fn->type != VAL_FN && fn->type != VAL_BUILTIN)) {
        if (fn_args) {
            for (int i = 0; i < fn_arg_count; i++) val_decref(fn_args[i]);
            free(fn_args);
        }
        rt_error(EK_TYPE, 0, "spawn requires a function or [function, arg1, ...]");
        return make_null();
    }
    /* #989: `spawn of [fn, 1, 2, 3]` onto a 2-param fn dropped the third arg
     * inside thread_entry. Raise HERE, not in the worker: the mismatch is
     * fully known before the thread exists, and an error raised on a spawned
     * thread has no good way back to the spawning program — it would surface
     * as a worker that quietly returned the wrong answer. Same kind and
     * message as the direct call path; the arity-1 re-collect carve-out does
     * not apply (spawn passes its args flat, never as one re-collected list). */
    if (fn->type == VAL_FN && !vm_check_arity(fn, fn_arg_count, 0)) {
        for (int i = 0; i < fn_arg_count; i++) val_decref(fn_args[i]);
        free(fn_args);
        return make_null();
    }
    for (int i = 0; i < fn_arg_count; ++i) {
        Value *copy = value_copy_for_thread(fn_args[i]);
        val_decref(fn_args[i]);
        fn_args[i] = copy;
        if (g_has_error) {
            for (int j = 0; j < fn_arg_count; ++j) val_decref(fn_args[j]);
            free(fn_args);
            return make_null();
        }
    }
    ThreadHandle *h = xmalloc(sizeof(ThreadHandle));
    h->trace_binding = NULL;
    h->fn = fn;
    val_incref(fn);
    h->fn_args = fn_args;
    h->fn_arg_count = fn_arg_count;
    h->parent_env = g_global_env;
    h->parent_state = eigs_current_state();
#if EIGENSCRIPT_EXT_HTTP
    h->http_context = ext_http_thread_context();
#else
    h->http_context = NULL;
#endif
    h->exit_scope = eigs_current->exit_scope;
    eigs_exit_scope_retain(h->exit_scope);
    h->deferred_next = NULL;
    h->result = NULL;
    h->error_kind = EK_INTERNAL;
    h->error_message = NULL;
    h->error_value = NULL;
    h->done = 0;
    h->sandbox_loop_max = g_sandbox_loop_max;
    uint32_t hgen = 0;
    int hid = handle_register(h, HANDLE_THREAD, &hgen);
    if (hid < 0) {
        thread_handle_free(h);
        /* #1146 (3): RAISE. This used to return make_null() with only a line
         * on stderr from handle_register, and `thread_join of null` then
         * returned null — so 300 unjoined spawns reported
         * `spawned=255 null_handles=45` at exit status 0 and a program that
         * checked nothing carried on with 45 workers it never started. The
         * task path (task_spawn, below) already raised; this is the same
         * kind and the same shape. */
        rt_error(EK_LIMIT, 0,
                 "spawn: handle table full (max %d live threads/channels/"
                 "tasks/sockets)", HANDLE_TABLE_SIZE - 1);
        return make_null();
    }
    if (!trace_spawn_prepare(&h->trace_binding)) {
        handle_release(hid, hgen);
        thread_handle_free(h);
        return make_null();
    }
    /* Flip refcounts to atomic mode before any new thread can observe a Value.
     * pthread_create supplies the full barrier. The cycle collector's registry
     * is per-state and lock-guarded, so registration safely continues across
     * threads; collection is gated to single-threaded and resumes when the
     * last worker is joined (spawn_mt_maybe_clear, #1147).
     *
     * #297: write the flag ONLY on the 0→1 transition. The first spawn flips it
     * while still single-threaded (no concurrent reader); re-writing `= 1` on
     * every later spawn raced with already-running workers reading the flag in
     * env_incref / chunk_incref (the refcount-mode gate). Later spawns now only
     * READ it (the value is already published to all workers via the first
     * write's happens-before through their pthread_create).
     *
     * Publish captured environments before the mode change so workers
     * always resolve their bindings under the shared lock. */
    if (!g_vm_multithreaded) {
        /* #3071: once workers run, the collector cannot return what this
         * thread released after a heap cap error. Return it now, while
         * single-threaded, or the new worker starts over the cap. */
        if (eigs_heap_capped() && g_gc_enabled && !g_in_gc) gc_collect_cycles();
        env_mark_captured_shared(eigs_current->state);
        /* Workers can release roots while single-threaded hooks are off. */
        eigs_current->state->weak_gc_clean = 0;
        g_vm_multithreaded = 1;
    }
    /* #827: #739's per-thread history is filtered by a PROCESS-global armed-name
     * set that the compiler grows. Single-threaded that is fine (compile, then
     * run), but a worker calling eval/load_file compiles concurrently with other
     * workers recording assignments — a realloc of the name array under a
     * reader is a use-after-free, not just a torn read. So the last
     * single-threaded act before the first spawn is to widen to the wildcard,
     * permanently: from here the filter reads only the two ints (the same
     * benign shape as g_trace_hist itself) and the name array is never touched
     * again. Costs nothing that matters — the history is bounded either way
     * now; the narrowing is a per-assign CPU optimization for the
     * single-threaded long-running programs #827 was actually about. */
    trace_arm_history_all_mt();
    __atomic_add_fetch(&eigs_current->state->live_workers, 1, __ATOMIC_RELEASE);  /* #1147 */
    int pc_rc = pthread_create(&h->tid, NULL, thread_entry, h);
    if (pc_rc != 0) {
        __atomic_sub_fetch(&eigs_current->state->live_workers, 1, __ATOMIC_RELEASE);
        /* The thread never started. Returning a live-looking handle here
         * silently strands any code that depends on the thread running —
         * e.g. a sibling that waits on a channel the thread was meant to
         * close, which then blocks until its (possibly enormous) timeout.
         * Raise instead, so the failure surfaces at the spawn point rather
         * than as a hang far away. Seen on a memory-constrained host where
         * the new thread's stack allocation failed with EAGAIN/ENOMEM.
         * thread_entry never ran, so unwind this thread's setup fully. */
        handle_release(hid, hgen);
        thread_handle_free(h);
        /* #1147: this spawn set multithreaded above and no worker exists, so
         * leave MT mode now, as a join would; otherwise a caught spawn failure
         * keeps the collector and JIT off for the rest of the run. */
        spawn_mt_maybe_clear(eigs_current->state);
        rt_error(EK_IO, 0, "spawn: could not create thread: %s", strerror(pc_rc));
        return make_null();
    }
    return make_resource_handle(HANDLE_THREAD, hid, hgen);
}

/* #1146 (1): CLAIM, then join. The claim detaches the slot under
 * handle_mutex, so of any number of callers holding this handle exactly one
 * reaches pthread_join and the rest get a catchable error. The old shape —
 * lookup under the lock, pthread_join outside it, release after — let two
 * joiners both pass the lookup and both join one tid: POSIX UB, a hang on
 * glibc (3/3 here), and the loser then read the freed ThreadHandle.
 *
 * Three distinguishable refusals, all EK_VALUE ("right type, unacceptable
 * value" — the handle is a well-formed handle that no longer names a live
 * thread):
 *   already joined  the slot is empty: this handle won once, or another
 *                   caller won the race, or the drain reclaimed it;
 *   stale handle    the slot is LIVE but a later handle owns it (the ABA);
 *   not a thread    the slot is live at this generation but a channel/store. */
Value* builtin_thread_join(Value *arg) {
    if (!arg || arg->type != VAL_DICT) {
        rt_error(EK_TYPE, 0, "thread_join requires a thread handle");
        return make_null();
    }
    EIGS_VIEW(view_arg_handle_id);
    Value *hv = dict_get_view(arg, "_handle_id", &view_arg_handle_id);
    EIGS_VIEW(view_arg_handle_gen);
    Value *gv = dict_get_view(arg, "_handle_gen", &view_arg_handle_gen);
    if (!hv || !val_is_number(hv)) {
        rt_error(EK_TYPE, 0, "thread_join requires a thread handle");
        return make_null();
    }
    int hid = builtin_c_int(hv, "thread_join");
    int64_t gen = 0;
    if (gv && val_is_number(gv)) eigs_int_arg_range(gv, 0, UINT32_MAX, &gen, "thread_join");
    if (g_has_error) return make_null();
    uint32_t hgen = EIGS_NARROW(uint32_t, gen);
    int why = HANDLE_CLAIM_GONE;
    ThreadHandle *h = (ThreadHandle*)handle_claim(hid, hgen, HANDLE_THREAD, &why);
    if (!h) {
        /* ROUND 2: through the shared formatter, so a stale thread handle and
         * a stale channel or store handle are refused in the same words. */
        handle_raise_unresolved("thread_join", "thread", hid, why, "joined");
        return make_null();
    }
    EigsState *st = eigs_current_state();
    pthread_mutex_lock(&st->exit_mutex);
    int rc = 0;
    while (!rc && !__atomic_load_n(&h->done, __ATOMIC_ACQUIRE) &&
           !eigs_state_exit_requested(st, NULL))
        rc = budget_wait(&st->exit_cond, &st->exit_mutex, 0, NULL);
    int done = __atomic_load_n(&h->done, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&st->exit_mutex);
    if (!done) {
        /* The generation-checked claim already consumed the public handle;
         * its slot may now name another resource. Transfer ownership to the
         * drain instead of restoring that slot or detaching/leaking a worker.
         * live_workers is unchanged until the eventual pthread_join. */
        pthread_mutex_lock(&st->handle_mutex);
        h->deferred_next = st->deferred_threads;
        st->deferred_threads = h;
        pthread_mutex_unlock(&st->handle_mutex);
        if (rc < 0) wait_refused();
        return make_null();
    }
    pthread_join(h->tid, NULL);
    if (h->error_message) {
        /* Claiming makes this the sole observer. Take the handle-owned cross-
         * thread payload and message before freeing it. Observation clears
         * the #493 exit-status count even when the raise below is caught. */
        ErrKind kind = h->error_kind;
        char *message = h->error_message;
        Value *error_value = h->error_value;
        h->error_message = NULL;
        h->error_value = NULL;
        thread_handle_free(h);
        __atomic_sub_fetch(&st->live_workers, 1, __ATOMIC_ACQ_REL);
        __atomic_sub_fetch(&st->spawn_err_count, 1, __ATOMIC_RELAXED);
        spawn_mt_maybe_clear(st);
        rt_error(kind, 0, "%s", message);
        if (error_value) {
            /* rt_error deliberately clears an older payload. Install this
             * transferred user throw afterward so CHECK_ERROR binds it. */
            value_adopt_copy(error_value);
            g_error_value = error_value;
            g_error_kind = (int)EK_USER;
        }
        free(message);
        return make_null();
    }
    Value *result = h->result ? h->result : make_null();
    value_adopt_copy(result);
    h->result = NULL; /* transfer the worker's owned result to the caller */
    thread_handle_free(h);
    __atomic_sub_fetch(&st->live_workers, 1, __ATOMIC_ACQ_REL);   /* #1147 */
    spawn_mt_maybe_clear(st);
    return result;
}

/* ---- Channels ---- */

#define CHANNEL_DEFAULT_CAPACITY 64
#define CHANNEL_MAX_CAPACITY 1000000

typedef struct {
    Value **buffer;
    int capacity;
    int head, tail, count;
    uint64_t published_sequence;
    uint64_t taken_sequence;
    volatile int closed;
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    pthread_cond_t completed;
#ifdef EIGS_TSAN_TEST_SEAM
    int tsan_recv_waiters;   /* #1152: receivers inside recv's wait (mutex) */
#endif
} Channel;

#ifdef EIGS_TSAN_TEST_SEAM
/* #1152 gate witness, TSan build only. With EIGS_TSAN_CLOSE_AWAIT_RECEIVERS=N
 * set, close_channel waits until N receivers are counted inside recv's
 * condition wait, then prints that count before it closes. A receiver counts
 * itself under ch->mutex just before pthread_cond_wait and uncounts after the
 * wait returns with the mutex held again, so while this function holds the
 * mutex every counted receiver is blocked in the wait: the close races
 * blocked receivers, not receivers that have yet to arrive. The poll
 * releases the mutex between reads so receivers can enter. */
static void tsan_close_await_receivers(Channel *ch) {
    const char *want_s = getenv("EIGS_TSAN_CLOSE_AWAIT_RECEIVERS");
    if (!want_s || !*want_s) return;
    int want = atoi(want_s);
    while (ch->tsan_recv_waiters < want &&
           !eigs_state_exit_requested(eigs_current_state(), NULL)) {
        pthread_mutex_unlock(&ch->mutex);
        struct timespec pause = {0, 1000000};
        nanosleep(&pause, NULL);
        pthread_mutex_lock(&ch->mutex);
    }
    fprintf(stderr, "close_channel: %d receiver(s) blocked in recv\n",
            ch->tsan_recv_waiters);
}
#endif

/* Hold ch->mutex after publishing close or exit. A rendezvous sender
 * waits on completed once it has published its ticket, even with no
 * receiver left to take it. Wake it along with readers and writers
 * waiting for buffer space so teardown can join every worker. */
static void channel_wake_all_locked(Channel *ch) {
    pthread_cond_broadcast(&ch->not_empty);
    pthread_cond_broadcast(&ch->not_full);
    pthread_cond_broadcast(&ch->completed);
}

/* Wake channel waiters after publishing a state-wide exit request. Channel
 * slots remain alive until the exit drain, so holding handle_mutex makes this
 * scan stable while a concurrent spawn/channel registration is in flight. */
static void wake_channels_for_exit(EigsState *st) {
    if (!st) return;
    pthread_mutex_lock(&st->handle_mutex);
    for (int i = 1; i < HANDLE_TABLE_SIZE; i++) {
        if (st->handle_table[i].type != HANDLE_CHANNEL) continue;
        Channel *ch = (Channel *)st->handle_table[i].ptr;
        if (!ch) continue;
        pthread_mutex_lock(&ch->mutex);
        channel_wake_all_locked(ch);
        pthread_mutex_unlock(&ch->mutex);
    }
    pthread_mutex_unlock(&st->handle_mutex);
}

/* Validate the tag and private identity before consulting the table.
 * Only a valid handle can report a missing channel as closed. */
static Channel *get_channel_why(Value *v, const char *who, int missing_is_closed) {
    if (!has_handle_tag(v, HANDLE_CHANNEL)) {
        rt_error(EK_TYPE, 0, "%s: expected a tagged channel handle from channel", who);
        return NULL;
    }
    EIGS_VIEW(view_v_channel_id);
    Value *cv = dict_get_view(v, "_channel_id", &view_v_channel_id);
    int id = cv && val_is_number(cv) ? builtin_c_int(cv, who) : 0;
    EIGS_VIEW(view_v_channel_gen);
    Value *gv = dict_get_view(v, "_channel_gen", &view_v_channel_gen);
    int64_t gen = 0;
    if (gv && val_is_number(gv)) eigs_int_arg_range(gv, 0, UINT32_MAX, &gen, who);
    if (g_has_error) return NULL;
    int why = HANDLE_CLAIM_STALE;
    if (channel_identity_matches(v, id, EIGS_NARROW(uint32_t, gen))) {
        Channel *ch = (Channel *)handle_lookup(id, EIGS_NARROW(uint32_t, gen), HANDLE_CHANNEL, &why);
        if (ch || missing_is_closed) return ch;
    }
    handle_raise_unresolved(who, "channel", id, why, "closed");
    return NULL;
}

/* Only channel_closed can answer a failed table lookup with true. */
static Channel *get_channel(Value *arg) {
    return get_channel_why(arg, "channel_closed", 1);
}

static Channel *channel_arg(Value *v, const char *who) {
    return get_channel_why(v, who, 0);
}

/* On Linux (and most other POSIX targets) use CLOCK_MONOTONIC for the
 * channel condvars so recv_timeout's deadline is immune to wall-clock
 * steps (NTP, settimeofday). macOS does not expose
 * pthread_condattr_setclock — its pthread_cond_timedwait is hard-wired
 * to CLOCK_REALTIME — so on Apple we keep the platform default and
 * read the deadline base from the matching clock in recv_timeout. The
 * NTP-immunity hardening from #151 is Linux-only; macOS preserves
 * pre-#151 behavior with no functional regression. */
#if defined(__APPLE__)
#  define EIGS_CHANNEL_CLOCK CLOCK_REALTIME
#else
#  define EIGS_CHANNEL_CLOCK CLOCK_MONOTONIC
#endif

Value* builtin_channel(Value *arg) {
    int capacity = CHANNEL_DEFAULT_CAPACITY;
    if (arg && arg->type != VAL_NULL) {
        if (!val_is_number(arg)) {
            rt_error(EK_TYPE, 0, "channel: capacity must be a non-negative integer or null");
            return make_null();
        }
        EigsNum requested = eigs_number_arg(arg, "channel");
        if (g_has_error) return make_null();
        int64_t requested_integer = 0;
        int exact = requested.is_int;
        if (exact) requested_integer = requested.value.i64;
        else exact = num_to_i64_exact(requested.value.f64, &requested_integer);
        if (!exact ||
            requested_integer < 0 || requested_integer > CHANNEL_MAX_CAPACITY) {
            rt_error(EK_VALUE, 0,
                     "channel: capacity must be an integer from 0 to %d",
                     CHANNEL_MAX_CAPACITY);
            return make_null();
        }
        capacity = EIGS_NARROW(int, requested_integer);
    }
    size_t cells = EIGS_NARROW(size_t, capacity ? capacity : 1);
    if (!sandbox_charge(cells * sizeof(Value *)))
        return make_null();
    Channel *ch = xcalloc(1, sizeof(Channel));
    ch->capacity = capacity;
    /* A rendezvous needs one hand-off slot, but it is never asynchronous:
     * send publishes into the empty cell, then waits for a receiver to consume
     * its ticket before returning. */
    ch->buffer = xcalloc(cells, sizeof(Value *));
    pthread_mutex_init(&ch->mutex, NULL);
    pthread_condattr_t cattr;
    pthread_condattr_init(&cattr);
#if !defined(__APPLE__)
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(&ch->not_empty, &cattr);
    pthread_cond_init(&ch->not_full,  &cattr);
    pthread_cond_init(&ch->completed, &cattr);
    pthread_condattr_destroy(&cattr);
    ch->closed = 0;
    uint32_t cgen = 0;
    int hid = handle_register(ch, HANDLE_CHANNEL, &cgen);
    if (hid < 0) {
        pthread_mutex_destroy(&ch->mutex);
        pthread_cond_destroy(&ch->not_empty);
        pthread_cond_destroy(&ch->not_full);
        pthread_cond_destroy(&ch->completed);
        free(ch->buffer);
        free(ch);
        /* #1146 (3): same raise as spawn. `channel` returned null silently,
         * and every send/recv on that null then raised "invalid channel"
         * somewhere else entirely. */
        rt_error(EK_LIMIT, 0,
                 "channel: handle table full (max %d live threads/channels/"
                 "tasks/sockets)", HANDLE_TABLE_SIZE - 1);
        return make_null();
    }
    return make_resource_handle(HANDLE_CHANNEL, hid, cgen);
}

/* Thread safety: values sent through channels are deep-copied (#293) so the
 * received value is self-contained — independent of the sender thread's
 * lifetime (its dict keys are interned per-thread and freed at detach) and of
 * its originating thread. Data types (num/str/list/dict/buffer/text_builder, nested) are
 * copied; fn/builtin are shared by refcount. The copy also removes the old
 * shared-mutable-value hazard for the copied types. */
Value* builtin_send(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "send");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "send requires [channel, value]");
        return make_null();
    }
    EIGS_VIEW(view_arg_0);
    Channel *ch = channel_arg(list_get_view(arg, 0, &view_arg_0), "send");
    if (!ch) return make_null();
    /* Deep-copy into a self-contained heap value (refcount 1) owned by the
     * channel buffer; receiver adopts that ref. */
    EIGS_VIEW(view_arg_1);
    Value *val = value_copy_for_thread(list_get_view(arg, 1, &view_arg_1));
    if (!val || g_has_error) { val_decref(val); return make_null(); }
    pthread_mutex_lock(&ch->mutex);
    int limit = ch->capacity ? ch->capacity : 1;
    int rc = 0;
    while (!rc && ch->count >= limit && !ch->closed &&
           !eigs_state_exit_requested(eigs_current_state(), NULL))
        rc = budget_wait(&ch->not_full, &ch->mutex, EIGS_CHANNEL_CLOCK == CLOCK_MONOTONIC, NULL);
    if (rc < 0 || eigs_state_exit_requested(eigs_current_state(), NULL)) {
        pthread_mutex_unlock(&ch->mutex);
        val_decref(val);
        if (rc < 0) wait_refused();
        return make_null();
    }
    if (!ch->closed) {
        uint64_t ticket = ++ch->published_sequence;
        ch->buffer[ch->tail] = val;
        ch->tail = (ch->tail + 1) % limit;
        ch->count++;
        pthread_cond_signal(&ch->not_empty);
        /* Zero capacity is a synchronous hand-off. Wait for this ticket,
         * rather than the shared cell, to be marked taken. */
        while (!rc && ch->capacity == 0 && ch->taken_sequence < ticket && !ch->closed &&
               !eigs_state_exit_requested(eigs_current_state(), NULL))
            rc = budget_wait(&ch->completed, &ch->mutex, EIGS_CHANNEL_CLOCK == CLOCK_MONOTONIC, NULL);
        /* Retract only our own unconsumed ticket. A later sender may
         * already own the cell if a receiver won the timeout race. */
        int retract = rc < 0 && ch->taken_sequence < ticket;
        if (retract) {
            ch->buffer[ch->head] = NULL;
            ch->count = 0;
            ch->taken_sequence = ticket;
            pthread_cond_signal(&ch->not_full);
        }
        pthread_mutex_unlock(&ch->mutex);
        if (retract) {
            val_decref(val);
            wait_refused();
        }
    } else {
        /* #505: sending to a closed channel drops the value. Failing open
         * loses messages with rc=0 (producer races a consumer's close). Raise
         * instead — recv on a closed empty channel returns [false, null]. */
        pthread_mutex_unlock(&ch->mutex);
        val_decref(val);
        rt_error(EK_VALUE, 0, "send: channel is closed");
        return make_null();
    }
    return make_null();
}

/* All receive modes finish with the mutex held. A C NULL means
 * no delivery. A queued language null is a real, owned Value. */
static Value *channel_receive_locked(Channel *ch, int wait_result) {
    Value *val = NULL;
    if (ch->count > 0) {
        val = ch->buffer[ch->head];
        ch->head = (ch->head + 1) % (ch->capacity ? ch->capacity : 1);
        ch->count--;
        pthread_cond_signal(&ch->not_full);
        if (ch->capacity == 0) {
            ch->taken_sequence++;
            pthread_cond_broadcast(&ch->completed);
        }
    }
    pthread_mutex_unlock(&ch->mutex);
    if (!val && wait_result < 0) {
        wait_refused();
        return make_null();
    }
    value_adopt_copy(val);
    Value *pair = make_list(2);
    list_append_owned(pair, make_bool(val != NULL));
    list_append_owned(pair, val ? val : make_null());
    return pair;
}

Value* builtin_recv(Value *arg) {
    Channel *ch = channel_arg(arg, "recv");
    if (!ch) return make_null();
    if (replay_blocks("recv", "subprocess/concurrency")) return make_null();
    pthread_mutex_lock(&ch->mutex);
    int rc = 0;
    while (!rc && ch->count == 0 && !ch->closed &&
           !eigs_state_exit_requested(eigs_current_state(), NULL)) {
#ifdef EIGS_TSAN_TEST_SEAM
        ch->tsan_recv_waiters++;   /* #1152: see tsan_close_await_receivers */
#endif
        rc = budget_wait(&ch->not_empty, &ch->mutex, EIGS_CHANNEL_CLOCK == CLOCK_MONOTONIC, NULL);
#ifdef EIGS_TSAN_TEST_SEAM
        ch->tsan_recv_waiters--;
#endif
    }
    return channel_receive_locked(ch, rc);
}

/* try_recv of channel — non-blocking receive, [false, null] if empty */
Value* builtin_try_recv(Value *arg) {
    Channel *ch = channel_arg(arg, "try_recv");   /* #1072: validate before the replay block */
    if (!ch) return make_null();
    if (replay_blocks("try_recv", "subprocess/concurrency")) return make_null();
    pthread_mutex_lock(&ch->mutex);
    return channel_receive_locked(ch, 0);
}

/* recv_timeout of [channel, ms] — milliseconds rounded half away from zero
 * (Q7 magnitude), within the wait call's long range. Negative ms polls. */
Value* builtin_recv_timeout(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "recv_timeout");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "recv_timeout requires [channel, ms]");
        return make_null();
    }
    EIGS_VIEW(view_arg_0);
    Channel *ch = channel_arg(list_get_view(arg, 0, &view_arg_0), "recv_timeout");
    if (!ch) return make_null();
    EIGS_VIEW(view_arg_1);
    Value *ms_v = list_get_view(arg, 1, &view_arg_1);
    if (!ms_v || !val_is_number(ms_v)) {
        rt_error(EK_TYPE, 0, "recv_timeout: ms must be a number");
        return make_null();
    }
    int64_t ms;
    if (!eigs_magnitude_arg(ms_v, LONG_MIN, LONG_MAX, &ms, "recv_timeout")) return make_null();
    if (ms < 0) ms = 0;
    if (replay_blocks("recv_timeout", "subprocess/concurrency")) return make_null();   /* all refusals precede replay */

    struct timespec deadline;
    clock_gettime(EIGS_CHANNEL_CLOCK, &deadline);
    long whole_ms = (long)ms;
    deadline.tv_sec  += whole_ms / 1000;
    deadline.tv_nsec += (whole_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec  += deadline.tv_nsec / 1000000000L;
        deadline.tv_nsec %= 1000000000L;
    }

    pthread_mutex_lock(&ch->mutex);
    int rc = 0;
    while (ch->count == 0 && !ch->closed && rc == 0 &&
           !eigs_state_exit_requested(eigs_current_state(), NULL)) {
        rc = budget_wait(&ch->not_empty, &ch->mutex, EIGS_CHANNEL_CLOCK == CLOCK_MONOTONIC, &deadline);
    }
    return channel_receive_locked(ch, rc);
}

Value* builtin_close_channel(Value *arg) {
    Channel *ch = channel_arg(arg, "close_channel");
    if (!ch) return make_null();
    pthread_mutex_lock(&ch->mutex);
#ifdef EIGS_TSAN_TEST_SEAM
    tsan_close_await_receivers(ch);
#endif
    ch->closed = 1;
    channel_wake_all_locked(ch);
    pthread_mutex_unlock(&ch->mutex);
    return make_null();
}

/* A retained slot is not necessarily a live resource: channels remain
 * queryable after close and cooperative tasks remain queryable after they
 * finish.  Keep these predicates beside the resource implementations. */
unsigned handle_table_live_kinds(EigsState *st) {
    unsigned live = 0;
    if (!st) return 0;
    pthread_mutex_lock(&st->handle_mutex);
    for (int i = 1; i < HANDLE_TABLE_SIZE; i++) {
        EigsHandleSlot *slot = &st->handle_table[i];
        if (!slot->ptr) continue;
        switch (slot->type) {
        case HANDLE_STORE:
            live |= EIGS_LIVE_STORE; /* store_close releases its slot */
            break;
        case HANDLE_THREAD:
            live |= EIGS_LIVE_THREAD; /* thread_join claims its slot */
            break;
        case HANDLE_CHANNEL: {
            Channel *ch = (Channel *)slot->ptr;
            pthread_mutex_lock(&ch->mutex);
            int open = !ch->closed;
            pthread_mutex_unlock(&ch->mutex);
            if (open) live |= EIGS_LIVE_CHANNEL;
            break;
        }
        case HANDLE_TASK: {
            Task *t = (Task *)slot->ptr;
            if (!t->detached && (t->state == TASK_READY ||
                t->state == TASK_RUNNING || t->state == TASK_SUSPENDED))
                live |= EIGS_LIVE_TASK;
            break;
        }
        case HANDLE_NET:
            live |= EIGS_LIVE_SOCKET; /* net_close releases its slot */
            break;
        }
    }
    if (st->deferred_threads ||
        __atomic_load_n(&st->live_workers, __ATOMIC_ACQUIRE) != 0)
        live |= EIGS_LIVE_THREAD;
    pthread_mutex_unlock(&st->handle_mutex);
    return live;
}

Value* builtin_channel_closed(Value *arg) {
    ARG_GUARD(!arg || arg->type != VAL_DICT, "channel_closed", "a channel", make_bool(1));
    Channel *ch = get_channel(arg);
    if (!ch) return make_bool(1);   /* a reclaimed channel counts as closed */
    /* Read ch->closed under the mutex: close_channel writes it while holding
     * the lock, so a bare read here is a data race (caught by the #401 TSan
     * gate — it fired in CI where two workers polled channel_closed against a
     * concurrent close, though single-core timing hid it locally). */
    pthread_mutex_lock(&ch->mutex);
    int closed = ch->closed;
    pthread_mutex_unlock(&ch->mutex);
    return make_bool(closed);
}

/* ==== #408 cooperative task layer (increment 1a: spawn + alive) ====
 *
 * A Task rides the single OS thread; it never flips g_vm_multithreaded, so
 * the JIT stays live and the refcount fast paths stay non-atomic. Increment
 * 1a records tasks and reports liveness; the copying-stack scheduler that
 * actually runs and interleaves them lands in 1b (task_yield/task_join and
 * the suspend/resume surgery). Held refs (entry_fn/args) are kept live by
 * the trial-deletion cycle collector automatically — a counted ref exceeds
 * the collector's internal-edge count within its candidate set U, exactly
 * as ThreadHandle->fn does — so no root registration is needed. These
 * builtins take NO trace records: the scheduling order is a pure function of
 * program order, not host nondeterminism (the #408 deterministic-by-
 * construction ruling), so wrapping them in TRACE_NONDET_RET would be wrong. */
void task_free(Task *t) {
    if (!t) return;
    if (t->entry_fn) val_decref(t->entry_fn);
    if (t->args) {
        for (int i = 0; i < t->argc; i++)
            if (t->args[i]) val_decref(t->args[i]);
        free(t->args);
    }
    if (t->run_env) env_decref(t->run_env);
    if (t->result) val_decref(t->result);
    if (t->error_value) val_decref(t->error_value);
    /* inc 2: drain any undelivered mailbox messages. */
    if (t->mbox) {
        for (int i = 0; i < t->mbox_count; i++)
            val_decref(t->mbox[(t->mbox_head + i) % t->mbox_cap]);
        free(t->mbox);
    }
    /* A task torn down while still SUSPENDED (kill-outstanding at main's end,
     * or an unjoined task at exit) still owns the counted refs sitting in its
     * saved slice — decref them so the leak tally stays 0. */
    if (t->saved_stack) {
        for (int i = 0; i < t->saved_stack_len; i++)
            slot_decref(t->saved_stack[i]);
        free(t->saved_stack);
    }
    if (t->saved_frames) {
        for (int i = 0; i < t->saved_frame_count; i++) {
            CallFrame *f = &t->saved_frames[i];
            /* Same rebalance as task_do_kill: a task torn down while suspended
             * inside a try never runs its TRY_ENDs, and the leftover process-
             * global depth silences every later uncaught error (#726). The
             * g_try_depth fixup is frame bookkeeping, not an owned ref, so it
             * stays here; the owned-field drop (env iff owns_env, then chunk)
             * goes through vm.c's shared callframe_release (#743) — this is the
             * third saved-frame teardown loop, matching the two in vm.c. */
            g_try_depth -= f->try_count;
            callframe_release(f);
        }
        if (g_try_depth < 0) g_try_depth = 0;
        free(t->saved_frames);
    }
    free(t);
}

/* task_spawn of fn  /  task_spawn of [fn, arg1, ...] → task id (a number).
 * Args are copied on the same OS thread. Unlike channel transfers,
 * this copy can retain references beyond the depth limit.
 * The task does not run yet (1a); the scheduler starts it in 1b. */
Value* builtin_task_spawn(Value *arg) {
    Value *fn = arg;
    Value **args = NULL;
    int argc = 0;
    if (arg && arg->type == VAL_LIST && arg->data.list.count >= 1) {
        fn = list_get_ref(arg, 0);
        argc = arg->data.list.count - 1;
        if (argc > 0) {
            args = xmalloc(sizeof(Value*) * argc);
            for (int i = 0; i < argc; i++) {
                Value *owned = list_get_owned(arg, i + 1);
                args[i] = val_clone_for_send_checked(owned);
                val_decref(owned);
                if (!args[i]) {   /* #3145: refused at the heap cap; raised */
                    for (int j = 0; j < i; j++) val_decref(args[j]);
                    free(args);
                    return make_null();
                }
            }
        }
    }
    if (!fn || (fn->type != VAL_FN && fn->type != VAL_BUILTIN)) {
        if (args) {
            for (int i = 0; i < argc; i++) val_decref(args[i]);
            free(args);
        }
        rt_error(EK_TYPE, 0, "task_spawn requires a function or [function, arg1, ...]");
        return make_null();
    }
    /* #989: same over-arity hole as spawn, on the cooperative-task path
     * (task_start, vm.c). Raised here at spawn time for the same reason —
     * the task has not started, so the error lands on the line that made
     * the mistake instead of inside a scheduled task. */
    if (fn->type == VAL_FN && !vm_check_arity(fn, argc, 0)) {
        for (int i = 0; i < argc; i++) val_decref(args[i]);
        free(args);
        return make_null();
    }
    Task *t = xcalloc(1, sizeof(Task));
    t->state = TASK_READY;
    t->entry_fn = fn;
    val_incref(fn);
    t->args = args;
    t->argc = argc;
    uint32_t tgen = 0;
    int id = handle_register(t, HANDLE_TASK, &tgen);
    if (id < 0) {
        task_free(t);
        rt_error(EK_LIMIT, 0, "task_spawn: too many live tasks (max %d)",
                 HANDLE_TABLE_SIZE - 1);
        return make_null();
    }
    t->id = id;
    t->hgen = tgen;
    task_sched_on_spawn(id);   /* enqueue + arm the scheduler */
    return mark_handle(make_int(task_handle_pack(id, tgen)), HANDLE_TASK);
}

/* Check before scheduler shortcuts, including task_send to main. The
 * number zero and the tagged result of task_self compare equal. */
static int require_task_handle(Value *v, const char *who) {
    if (has_handle_tag(v, HANDLE_TASK)) return 1;
    rt_error(EK_TYPE, 0, "%s: expected a tagged task handle from task_spawn or task_self", who);
    return 0;
}

/* Resolve an EigenScript-visible packed task id to the scheduler's raw slot.
 * Empty/invalid ids retain the historical "unknown task" result.  A live
 * slot owned by another generation is different: it is the observable ABA
 * and must raise rather than operating on the replacement task. */
static Task *task_handle_resolve(Value *arg, const char *who, int *out_id) {
    int id = 0;
    uint32_t gen = 0;
    if (!arg || !val_is_number(arg)) return NULL;
    int64_t packed = eigs_int_arg(arg, who);
    if (g_has_error) return NULL;
    if (!task_handle_unpack(packed, &id, &gen)) return NULL;
    int why = HANDLE_CLAIM_GONE;
    Task *t = (Task *)handle_lookup(id, gen, HANDLE_TASK, &why);
    if (!t && (why == HANDLE_CLAIM_STALE || why == HANDLE_CLAIM_TYPE))
        handle_raise_unresolved(who, "task", id, why, "reaped");
    if (t && out_id) *out_id = id;
    return t;
}

/* #488: a `must_not_yield` region asserts atomicity. A critical section under
 * cooperative scheduling is atomic *only* while it issues no yield — the
 * implicit mutual exclusion a non-yielding region gets for free. Nothing marked
 * such a region, so a yield introduced later (directly, or via a builtin that
 * yields internally) broke atomicity silently. While this depth is nonzero,
 * any task builtin that would actually SUSPEND raises instead, so the mistake
 * fails loudly. Only nonzero for the running task — a yield cannot happen
 * inside, so no cooperative task switch occurs while it is set. PER THREAD
 * (#1036): the old process-global counter predated pthread workers; two
 * workers' non-atomic ++/-- raced (TSan 3/3), and a lost decrement left the
 * counter stuck nonzero for the whole process, poisoning every later
 * guarded operation with spurious raises. A region belongs to the thread
 * that entered it, so thread-local storage is the exact scope: no race, and
 * one worker's region never forbids another's yields. */
static __thread int g_no_yield_depth = 0;

static int no_yield_forbidden(const char *what) {
    if (g_no_yield_depth > 0) {
        rt_error(EK_VALUE, 0,
                 "%s inside a must_not_yield region — the critical section "
                 "would suspend, breaking its atomicity", what);
        return 1;
    }
    return 0;
}

/* task_yield of null — cooperatively hand control to the next ready task.
 * Returns null (the value of the yield expression); the scheduler saves and
 * re-enqueues this task at the tail. */
Value* builtin_task_yield(Value *arg) {
    REQUIRE_NO_ARG(arg, "task_yield");
    if (!g_task_sched) return make_null();   /* no scheduler: yield is a no-op */
    if (no_yield_forbidden("task_yield")) return make_null();   /* #488 */
    task_request_yield();
    return make_null();   /* placeholder: execution resumes right after this */
}

/* task_join of id — block until task `id` finishes; return its (deep-copied)
 * result, or re-raise its uncaught error. Joining an already-finished task
 * returns immediately. Only tagged handles reach lookup. Joining self or
 * a gone task, or joining without a scheduler, returns null. Same nesting restriction as task_yield. */
Value* builtin_task_join(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "task_join", "a task id number", make_null());
    if (!require_task_handle(arg, "task_join")) return make_null();
    if (!g_task_sched) return make_null();
    int target = 0;
    Task *t = task_handle_resolve(arg, "task_join", &target);
    if (!t) return make_null();
    if (t->state == TASK_DONE || t->state == TASK_DEAD) {
        /* Already finished: deliver its result / error now, no suspend. */
        if (t->has_error) {
            if (t->err_unobserved) {
                t->err_unobserved = 0;   /* #493: observed by this join (caught or not) */
                task_observe_error();
            }
            if (t->error_value) {
                val_incref(t->error_value);
                eigs_clear_error_value();
                g_error_value = t->error_value;
                g_error_kind = (int)EK_USER;
            }
            snprintf(g_error_msg, sizeof(g_error_msg), "joined task %d failed", target);
            g_has_error = 1;
            return make_null();
        }
        Value *r = t->result ? t->result : make_null();
        val_incref(r);
        return r;
    }
    if (no_yield_forbidden("blocking task_join")) return make_null();   /* #488 */
    if (!task_request_join(target, t->hgen)) return make_null();
    return make_null();   /* placeholder: the scheduler fills it with the result on resume */
}

/* task_send of [id, value] — append a deep-copied message to task `id`'s
 * unbounded FIFO mailbox and wake it if it is waiting in task_recv. Sending to
 * a finished or unknown task is a silent drop (counted as a dead letter), not
 * an error — Akka dead-letters / Erlang cast. Returns 1 if delivered, 0 if
 * dropped. Never blocks (the mailbox is unbounded in v1). */
Value* builtin_task_send(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "task_send");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "task_send", "[id, value]", make_bool(0));
    EIGS_VIEW(view_arg_0);
    Value *idv = list_get_view(arg, 0, &view_arg_0);
    /* The type guard precedes the scheduler-state check deliberately. With the
     * state check first, `task_send of ["x", 1]` outside a task context
     * returned 0 without ever reaching this guard — a guard nothing can
     * trigger, and the differential's probe (which spawns a task first) could
     * not see it. `task_kill` and `stream_write` already order it this way.
     * Since #2502 the wrong-typed id raises type_mismatch in every
     * EIGS_STRICT state; 0 is left for the drops: no scheduler (below), and
     * a finished or unknown task (the header). */
    ARG_GUARD(!idv || !val_is_number(idv), "task_send", "a task id (number)", make_bool(0));
    if (!require_task_handle(idv, "task_send")) return make_bool(0);
    /* no scheduler means there is no task to deliver to, which is
     * the dead-letter drop this function's contract documents ("0 if
     * dropped") — split out of the arity guard above, which is a mistake. */
    int64_t packed = eigs_int_arg(idv, "task_send");
    if (g_has_error || !g_task_sched) return make_bool(0);
    int target = 0;
    /* Main is the reserved public id 0 and has no handle-table generation,
     * but it does have a scheduler mailbox (reply-to-supervisor pattern). */
    if (packed != 0 &&
        !task_handle_resolve(idv, "task_send", &target)) return make_bool(0);
    EIGS_VIEW(view_arg_1);
    Value *copy = val_clone_for_send_checked(list_get_view(arg, 1, &view_arg_1));   /* share-nothing */
    if (!copy) return make_bool(0);   /* #3145: refused at the heap cap; raised */
    int sent = task_deliver(target, copy);
    if (!sent) val_decref(copy);   /* dropped to a dead task — release the copy */
    return make_bool(sent);
}

/* task_recv of null — return the next message from this task's mailbox, or
 * block cooperatively until one arrives (woken by task_send). Same nested-evaluation restriction as the other suspending builtins. */
Value* builtin_task_recv(Value *arg) {
    REQUIRE_NO_ARG(arg, "task_recv");
    if (task_mbox_has()) return task_mbox_pop();
    if (!g_task_sched) {
        rt_error(EK_DEADLOCK, 0, "task_recv: no possible sender");
        return make_null();
    }
    if (no_yield_forbidden("blocking task_recv")) return make_null();   /* #488 */
    task_request_recv();
    return make_null();   /* placeholder: the scheduler delivers the message on resume */
}

/* task_kill of id — deterministically tear down task `id`: drop its mailbox
 * and suspended slice, wake any joiner with an `interrupt` error, mark it
 * dead. Returns 1 if killed, 0 for a bad/self/finished target. */
Value* builtin_task_kill(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "task_kill", "a task id (number)", make_bool(0));
    if (!require_task_handle(arg, "task_kill")) return make_bool(0);
    /* no scheduler means no such target; 0 is the documented
     * "bad/self/finished target" answer, split from the type guard above. */
    (void)eigs_int_arg(arg, "task_kill");
    if (g_has_error || !g_task_sched) return make_bool(0);
    int target = 0;
    if (!task_handle_resolve(arg, "task_kill", &target)) return make_bool(0);
    return make_bool(task_do_kill(target));
}

/* task_alive of id → true while the task is READY/RUNNING/SUSPENDED, else false
 * (DONE, DEAD, or an unknown id). */
Value* builtin_task_alive(Value *arg) {
    ARG_GUARD(!arg || !val_is_number(arg), "task_alive", "a task id (number)", make_bool(0));
    if (!require_task_handle(arg, "task_alive")) return make_bool(0);
    Task *t = task_handle_resolve(arg, "task_alive", NULL);
    /* an unknown id is NOT alive; 0 is this function's documented
     * answer. Four lines above, an identical `return make_bool(0)` is a type
     * guard that DID convert — the pair Phase A pinned as the reason this
     * phase is read by hand and not swept. Do not convert this one. */
    if (!t) return make_bool(0);
    int alive = (t->state == TASK_READY || t->state == TASK_RUNNING ||
                 t->state == TASK_SUSPENDED);
    return make_bool(alive);
}

/* task_sleep of ticks — suspend the current task until the virtual clock
 * advances by `ticks`. The clock is logical (discrete-event): it only jumps
 * forward, to the earliest sleeper, when nothing else is runnable — so this is
 * deterministic-by-construction like the rest of the task layer, NOT wall time.
 * A negative sleep is treated as 0 (a same-tick yield to everything ready). No
 * scheduler (no task ever spawned) → no time to pass, so it is a no-op, like
 * task_yield. Same nesting restriction as the other suspending builtins. */
Value* builtin_task_sleep(Value *arg) {
    /* #1637: the type check comes before the no-scheduler short-circuit, so
     * `task_sleep of true` raises with or without a scheduler. */
    if (!arg || !val_is_number(arg)) {
        rt_error(EK_TYPE, 0, "task_sleep requires a number of ticks");
        return make_null();
    }
    double ticks = eigs_float_arg(arg, "task_sleep");
    if (g_has_error || !g_task_sched) return make_null();   /* no scheduler: nothing to wait for */
    if (no_yield_forbidden("task_sleep")) return make_null();   /* #488 */
    task_request_sleep(ticks);
    return make_null();   /* placeholder: execution resumes when the clock wakes it */
}

/* must_not_yield of fn — run `fn of null` as an ATOMIC critical section and
 * assert it issues no scheduler yield (#488). Any suspending task builtin
 * inside — task_yield, a blocking task_recv/task_join, task_sleep — raises
 * instead of suspending, so a yield introduced into a region that relies on
 * cooperative atomicity (e.g. eddy's snapshot-isolation commit loop) fails
 * loudly rather than corrupting silently under a rare interleaving. Returns
 * fn's result, or propagates its error; the region depth is balanced even when
 * the body raises (call_eigs_fn returns control either way). Nestable. */
Value* builtin_must_not_yield(Value *arg) {
    if (!arg || (arg->type != VAL_FN && arg->type != VAL_BUILTIN)) {
        rt_error(EK_TYPE, 0, "must_not_yield requires a function");
        return make_null();
    }
    g_no_yield_depth++;
    Value *nul = make_null();
    Value *r = call_eigs_fn(arg, nul);
    val_decref(nul);
    g_no_yield_depth--;
    return r ? r : make_null();
}

/* task_self of null → the running task's id (a number, in the same integer
 * space task_spawn returns; the main task is 0, including before any task has
 * been spawned). Lets a worker hand out its own id as a reply address — the
 * message-link supervision pattern (#526). Deterministic; reads scheduler
 * state, so it records no tape nondet. */
Value* builtin_task_self(Value *arg) {
    REQUIRE_NO_ARG(arg, "task_self");
    return mark_handle(make_int(task_current_id()), HANDLE_TASK);
}

/* task_detach of id -> 1 (0 for main/unknown). Marks the task fire-and-forget
 * (#530, the pthread_detach precedent): it is reaped the moment it finishes —
 * or immediately if already finished — releasing its handle slot for reuse,
 * so task-per-message workloads are bounded by CONCURRENT tasks, not lifetime
 * spawns. #1736: no join can ever see a detached task's failure, so its
 * uncaught death prints its trace and STOPS the program at once (exit 1), and
 * detaching a task that already died of an uncaught error nothing joined
 * stops the program at this call instead of discarding the error (both
 * uncatchable; task.c sched_fatal_stop). Joining a reaped id returns null,
 * like any unknown id. Deterministic; no tape participation. */
Value* builtin_task_detach(Value *arg) {
    if (!arg || !val_is_number(arg)) {
        rt_error(EK_TYPE, 0, "task_detach requires a task id (a number)");
        return make_null();
    }
    if (!require_task_handle(arg, "task_detach")) return make_null();
    int target = 0;
    if (!task_handle_resolve(arg, "task_detach", &target)) return make_int(0);
    int detached = task_do_detach(target);
    if (detached < 0) return make_null();   /* #1736: the stop is already raised */
    return make_int(detached);
}

/* task_sched_seed of n — install a scheduling seed. By default tasks run FIFO
 * round-robin; with a seed the scheduler picks the next ready task
 * pseudo-randomly from a deterministic PRNG. The interleaving stays
 * reproducible (same seed → byte-identical run + replay, zero tape nondet); a
 * DIFFERENT seed explores a different ordering — the lever a deterministic
 * simulation tester uses to search interleavings. Typically called once at
 * program start. Returns null. */
Value* builtin_task_sched_seed(Value *arg) {
    if (!arg || !val_is_number(arg)) {
        rt_error(EK_TYPE, 0, "task_sched_seed requires a number (the seed)");
        return make_null();
    }
    int64_t seed = eigs_int_arg(arg, "task_sched_seed");
    if (g_has_error) return make_null();
    task_sched_set_seed(seed);
    return make_null();
}

/* Deterministic teardown of OS-resource handles, run once the program has
 * finished executing (the full value world is still alive, so buffered-message
 * decrefs are safe). Channels and thread handles live in the process handle
 * table keyed by id, not on a refcounted Value, so they are never reclaimed by
 * the GC — `close_channel` only flips a flag, and an unjoined worker leaves its
 * ThreadHandle behind. Reclaim them here so a program that spawns/uses channels
 * is leak-clean at exit:
 *   pass 1 — claim registered/deferred workers and join them, closing
 *            channels while each runs and rescanning for nested spawns;
 *   pass 2 — free each remaining channel: drain + decref buffered messages,
 *            destroy the mutex/conds, free the struct.
 * builtin_thread_join already releases+frees joined threads, so the table holds
 * only the un-joined remainder (including interrupted claims) — no double-join.
 * Idempotent (slots and the deferred list are nulled),
 * so a later eigs_state_destroy sees an empty table. */
void handle_table_drain(EigsState *st) {
    if (!st) return;
    /* A worker can be waiting for a peer that has already unwound.
     * Close and wake channels while waiting for worker completion, before
     * joining. Keep buffered values alive until all workers have stopped. */
    while (__atomic_load_n(&st->live_workers, __ATOMIC_ACQUIRE) != 0) {
        ThreadHandle *h = NULL;
        pthread_mutex_lock(&st->handle_mutex);
        if (st->deferred_threads) {
            h = st->deferred_threads;
            st->deferred_threads = h->deferred_next;
        }
        for (int i = 1; !h && i < HANDLE_TABLE_SIZE; i++) {
            EigsHandleSlot *slot = &st->handle_table[i];
            if (slot->type == HANDLE_THREAD && slot->ptr) {
                h = (ThreadHandle *)slot->ptr;
                /* The drain and thread_join use the same ownership rule:
                 * detach under handle_mutex before pthread_join. */
                slot->ptr = NULL;
                break;
            }
        }
        pthread_mutex_unlock(&st->handle_mutex);

        /* A worker may create a channel after teardown began, or may itself
         * be waiting for a child worker. Keep waking all channels while the
         * claimed worker runs; then rescan for children registered behind the
         * table cursor. */
        if (!h) {
            usleep(1000);
            continue;
        }
        while (!__atomic_load_n(&h->done, __ATOMIC_ACQUIRE)) {
            pthread_mutex_lock(&st->handle_mutex);
            for (int i = 1; i < HANDLE_TABLE_SIZE; i++) {
                if (st->handle_table[i].type != HANDLE_CHANNEL ||
                    !st->handle_table[i].ptr) continue;
                Channel *ch = (Channel *)st->handle_table[i].ptr;
                pthread_mutex_lock(&ch->mutex);
                ch->closed = 1;
                channel_wake_all_locked(ch);
                pthread_mutex_unlock(&ch->mutex);
            }
            pthread_mutex_unlock(&st->handle_mutex);
            usleep(1000);
        }
        pthread_join(h->tid, NULL);
        thread_handle_free(h);
        __atomic_sub_fetch(&st->live_workers, 1, __ATOMIC_ACQ_REL);   /* #1147 */
    }
    for (int i = 1; i < HANDLE_TABLE_SIZE; i++) {
        if (st->handle_table[i].type != HANDLE_CHANNEL) continue;
        Channel *ch = (Channel*)st->handle_table[i].ptr;
        if (!ch) continue;
        while (ch->count > 0) {
            Value *m = ch->buffer[ch->head];
            ch->buffer[ch->head] = NULL;
            ch->head = (ch->head + 1) % (ch->capacity ? ch->capacity : 1);
            ch->count--;
            if (m) val_decref(m);
        }
        pthread_mutex_destroy(&ch->mutex);
        pthread_cond_destroy(&ch->not_empty);
        pthread_cond_destroy(&ch->not_full);
        pthread_cond_destroy(&ch->completed);
        free(ch->buffer);
        free(ch);
        st->handle_table[i].ptr = NULL;
    }
#if EIGENSCRIPT_EXT_NET
    /* #414 sockets: an outstanding listener/connection at exit is an OS fd
     * plus one malloc'd row — close and free. No thread can still be using
     * it: every worker was joined above. */
    for (int i = 1; i < HANDLE_TABLE_SIZE; i++) {
        if (st->handle_table[i].type != HANDLE_NET) continue;
        EigsNetSock *ns = (EigsNetSock*)st->handle_table[i].ptr;
        if (!ns) continue;
        close(ns->fd);
        free(ns);
        st->handle_table[i].ptr = NULL;
    }
#endif

    /* #1361 stores: an unclosed store is a FILE plus the Store and its
     * catalog. Every worker was joined above, so none can still be using it. */
    for (int i = 1; i < HANDLE_TABLE_SIZE; i++) {
        if (st->handle_table[i].type != HANDLE_STORE) continue;
        if (!st->handle_table[i].ptr) continue;
        store_drain_handle(st, st->handle_table[i].ptr);
        st->handle_table[i].ptr = NULL;
    }

    /* #408 tasks: cooperative, single-thread, no OS resource — just held
     * refs. An outstanding task at exit (never joined, or the program ended
     * with it still live) is reclaimed here. Its held entry_fn/args/result
     * decref through task_free; the value world is still alive so this is
     * safe, and it composes with the same leak-tally-0 gate as channels. */
    for (int i = 1; i < HANDLE_TABLE_SIZE; i++) {
        if (st->handle_table[i].type != HANDLE_TASK) continue;
        Task *t = (Task*)st->handle_table[i].ptr;
        if (!t) continue;
        task_free(t);
        st->handle_table[i].ptr = NULL;
    }
    /* Every spawned worker is now joined → the process is single-threaded
     * again. Clear the multithreaded flag so the cycle collector resumes:
     * collection was gated off during the MT window (it races mutators), but
     * the per-state registry kept accumulating candidates the whole time, so
     * the exit-time gc_collect_at_exit now reclaims env↔closure cycles created
     * after the first spawn — on the main thread or in a (since-joined) worker.
     * Safe because no live thread remains to mutate the graph. A worker
     * joined mid-run already cleared it the same way (#1147). */
    gc_flush_thread_roots();
    st->multithreaded = 0;
}

/* nearest_in_range of [entities, x, y, range, world_w, world_h, px_key, py_key, active_key]
   Returns {"index": idx, "dist": d, "dx": dx, "dy": dy} or null if none found.
   Iterates entities (list of dicts), finds nearest active entity within range
   using torus distance. Keys default to "px", "py", "active" if not provided. */
Value* builtin_nearest_in_range(Value *arg) {
    STRICT_LIST_MAX(arg, 9, "nearest_in_range");
    if (reject_nul_args(arg, 6, 9, "nearest_in_range")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 6) {
        rt_error(EK_TYPE, 0, "nearest_in_range requires [entities, x, y, range, world_w, world_h]");
        return make_null();
    }
    EIGS_VIEW(view_arg_0);
    Value *entities = list_get_view(arg, 0, &view_arg_0);
    ARG_GUARD(!entities || entities->type != VAL_LIST, "nearest_in_range",
              "an entities list as its first argument", make_null());
    /* Typed scalar readers validate numeric positions; entity flags and
     * unrelated dict metadata are any-value data and must not be scanned. */
    double px = eigs_list_float(arg, 1, __func__);
    double py = eigs_list_float(arg, 2, __func__);
    double range = eigs_list_float(arg, 3, __func__);
    double ww = eigs_list_float(arg, 4, __func__);
    double wh = eigs_list_float(arg, 5, __func__);
    if (g_has_error) return make_null();   /* #1637: a non-number slot raised */
    const char *px_key = "px", *py_key = "py", *active_key = "active";
    if (arg->data.list.count >= 7) {
        EIGS_VIEW(view_arg_6);
        Value *key = list_get_view(arg, 6, &view_arg_6);
        if (!key || key->type != VAL_STR) { rt_error(EK_TYPE, 0, "nearest_in_range: expected string keys"); return make_null(); }
        px_key = key->data.str;
    }
    if (arg->data.list.count >= 8) {
        EIGS_VIEW(view_arg_7);
        Value *key = list_get_view(arg, 7, &view_arg_7);
        if (!key || key->type != VAL_STR) { rt_error(EK_TYPE, 0, "nearest_in_range: expected string keys"); return make_null(); }
        py_key = key->data.str;
    }
    if (arg->data.list.count >= 9) {
        EIGS_VIEW(view_arg_8);
        Value *key = list_get_view(arg, 8, &view_arg_8);
        if (!key || key->type != VAL_STR) { rt_error(EK_TYPE, 0, "nearest_in_range: expected string keys"); return make_null(); }
        active_key = key->data.str;
    }

    double range_sq = range * range;
    double best_sq = range_sq;
    int best_idx = -1;
    double best_dx = 0, best_dy = 0;
    int n = entities->data.list.count;

    /* Intern the keys once so we can use pointer equality against dict.keys[]
     * (which env_intern_name'd them on insertion). Hash them once too — the
     * hash probe is the fallback when the index hint misses. */
    char *iactive = env_intern_name(active_key);
    char *ipx = env_intern_name(px_key);
    char *ipy = env_intern_name(py_key);
    uint32_t h_active = env_hash_name(iactive);
    uint32_t h_px = env_hash_name(ipx);
    uint32_t h_py = env_hash_name(ipy);

    /* Index hints learned from the first dict that contains each key.
     * For structurally-identical entity dicts (the common case) this lets
     * us skip the hash probe entirely on every subsequent entity. */
    int hint_active = -1, hint_px = -1, hint_py = -1;

    EIGS_VIEW(av_view); EIGS_VIEW(ex_view); EIGS_VIEW(ey_view);

    /* Each entity dict is a separate heap allocation — touching n of them
     * pulls in ~12-15 cache lines per iteration. Prefetch the dict header
     * a few iterations ahead so its first cache line is in L1 by the time
     * we reach it. PFDIST=8 lines up with typical L1 miss latency. */
    enum { PFDIST = 8 };

    for (int i = 0; i < n; i++) {
        EIGS_VIEW(view_entities_i_PFDIST);
        if (i + PFDIST < n)
            __builtin_prefetch(list_get_view(entities, i + PFDIST, &view_entities_i_PFDIST), 0, 1);
        EIGS_VIEW(view_entities_i);
        Value *e = list_get_view(entities, i, &view_entities_i);
        if (!e || e->type != VAL_DICT) continue;
        char **keys = e->data.dict.keys;
        int kcount = e->data.dict.used;

        Value *av;
        if (hint_active >= 0 && hint_active < kcount && keys[hint_active] == iactive) {
            av = slot_view(dict_value_slot(e, hint_active), &av_view);
        } else {
            int idx = env_hash_find_dict(e, iactive, h_active);
            if (idx >= 0 && hint_active < 0) hint_active = idx;
            av = (idx >= 0) ? slot_view(dict_value_slot(e, idx), &av_view) : NULL;
        }
        /* #1637: "active" is a bool (false skips); the older 1/0 number
         * still reads as before. */
        if (av && ((val_is_number(av) && eigs_float_arg(av, __func__) != 1.0)
                   || (av->type == VAL_BOOL && !av->data.boolean))) continue;

        Value *ex;
        if (hint_px >= 0 && hint_px < kcount && keys[hint_px] == ipx) {
            ex = slot_view(dict_value_slot(e, hint_px), &ex_view);
        } else {
            int idx = env_hash_find_dict(e, ipx, h_px);
            if (idx >= 0 && hint_px < 0) hint_px = idx;
            ex = (idx >= 0) ? slot_view(dict_value_slot(e, idx), &ex_view) : NULL;
        }

        Value *ey;
        if (hint_py >= 0 && hint_py < kcount && keys[hint_py] == ipy) {
            ey = slot_view(dict_value_slot(e, hint_py), &ey_view);
        } else {
            int idx = env_hash_find_dict(e, ipy, h_py);
            if (idx >= 0 && hint_py < 0) hint_py = idx;
            ey = (idx >= 0) ? slot_view(dict_value_slot(e, idx), &ey_view) : NULL;
        }

        /* A present position field is numeric data, regardless of the key
         * chosen by the caller.  Missing fields still mean "not an entity". */
        if ((ex && !val_is_number(ex)) || (ey && !val_is_number(ey))) {
            eigs_float_arg((ex && !val_is_number(ex)) ? ex : ey, "nearest_in_range");
            return make_null();
        }
        if (!ex || !ey || !val_is_number(ex) || !val_is_number(ey)) continue;

        double dx = eigs_float_arg(ex, __func__) - px;
        double dy = eigs_float_arg(ey, __func__) - py;
        if (g_has_error) return make_null();
        double hw = ww * 0.5, hh = wh * 0.5;
        if (dx > hw) dx -= ww; else if (dx < -hw) dx += ww;
        if (dy > hh) dy -= wh; else if (dy < -hh) dy += wh;
        double dsq = dx * dx + dy * dy;
        if (dsq < best_sq) {
            best_sq = dsq;
            best_idx = i;
            best_dx = dx;
            best_dy = dy;
        }
    }
    if (best_idx < 0) return make_null();
    Value *result = make_dict(8);
    dict_set_owned(result, "index", make_int(best_idx));
    dict_set_owned(result, "dist", make_float(sqrt(best_sq)));
    dict_set_owned(result, "dx", make_float(best_dx));
    dict_set_owned(result, "dy", make_float(best_dy));
    return result;
}

/* nearest_in_range_all of [entities, range, world_w, world_h, px_key?, py_key?, active_key?]
   Batched form: for every entity i in entities, return the nearest other
   active entity (never i itself) within range.
   Returns a list of len(entities) results; each is {index,dist,dx,dy} or null.

   Why this exists: the per-entity nearest_in_range pattern walks the list of
   entity dicts O(n) times per simulation step, paying the dict pointer-chase
   per scalar field on every visit. Batching extracts (px,py,active) into
   parallel double arrays once, then runs the O(n^2) scan over a flat SoA
   layout that fits L1 (24 bytes/entity ≈ 18KB at n=768). The expensive part
   becomes pure arithmetic on contiguous doubles instead of cache-missing
   pointer chases through 6-key dicts. */
Value* builtin_nearest_in_range_all(Value *arg) {
    STRICT_LIST_MAX(arg, 7, "nearest_in_range_all");
    if (reject_nul_args(arg, 4, 7, "nearest_in_range_all")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 4) {
        rt_error(EK_TYPE, 0, "nearest_in_range_all requires [entities, range, world_w, world_h]");
        return make_null();
    }
    EIGS_VIEW(view_arg_0);
    Value *entities = list_get_view(arg, 0, &view_arg_0);
    ARG_GUARD(!entities || entities->type != VAL_LIST, "nearest_in_range_all",
              "an entities list as its first argument", make_null());
    /* Typed scalar readers validate numeric positions; entity flags and
     * unrelated dict metadata are any-value data and must not be scanned. */
    double range = eigs_list_float(arg, 1, __func__);
    double ww = eigs_list_float(arg, 2, __func__);
    double wh = eigs_list_float(arg, 3, __func__);
    if (g_has_error) return make_null();   /* #1637: a non-number slot raised */
    const char *px_key = "px", *py_key = "py", *active_key = "active";
    if (arg->data.list.count >= 5) {
        EIGS_VIEW(view_arg_4);
        Value *key = list_get_view(arg, 4, &view_arg_4);
        if (!key || key->type != VAL_STR) { rt_error(EK_TYPE, 0, "nearest_in_range_all: expected string keys"); return make_null(); }
        px_key = key->data.str;
    }
    if (arg->data.list.count >= 6) {
        EIGS_VIEW(view_arg_5);
        Value *key = list_get_view(arg, 5, &view_arg_5);
        if (!key || key->type != VAL_STR) { rt_error(EK_TYPE, 0, "nearest_in_range_all: expected string keys"); return make_null(); }
        py_key = key->data.str;
    }
    if (arg->data.list.count >= 7) {
        EIGS_VIEW(view_arg_6);
        Value *key = list_get_view(arg, 6, &view_arg_6);
        if (!key || key->type != VAL_STR) { rt_error(EK_TYPE, 0, "nearest_in_range_all: expected string keys"); return make_null(); }
        active_key = key->data.str;
    }

    int n = entities->data.list.count;
    double range_sq = range * range;
    double hw = ww * 0.5, hh = wh * 0.5;

    if (n <= 0) return make_list(0);

    /* SoA arrays — one entry per original position, valid[] indicates
     * whether the dict at that index produced usable numeric coords. */
    double *px_arr = xmalloc_array(n, sizeof(double));
    double *py_arr = xmalloc_array(n, sizeof(double));
    char *active_arr = xmalloc_array(n, sizeof(char));
    char *valid_arr = xmalloc_array(n, sizeof(char));

    char *iactive = env_intern_name(active_key);
    char *ipx = env_intern_name(px_key);
    char *ipy = env_intern_name(py_key);
    uint32_t h_active = env_hash_name(iactive);
    uint32_t h_px = env_hash_name(ipx);
    uint32_t h_py = env_hash_name(ipy);
    int hint_active = -1, hint_px = -1, hint_py = -1;

    EIGS_VIEW(av_view); EIGS_VIEW(ex_view); EIGS_VIEW(ey_view);
    enum { PFDIST = 8 };
    for (int i = 0; i < n; i++) {
        EIGS_VIEW(view_entities_i_PFDIST);
        if (i + PFDIST < n)
            __builtin_prefetch(list_get_view(entities, i + PFDIST, &view_entities_i_PFDIST), 0, 1);
        EIGS_VIEW(view_entities_i);
        Value *e = list_get_view(entities, i, &view_entities_i);
        if (!e || e->type != VAL_DICT) {
            valid_arr[i] = 0;
            active_arr[i] = 0;
            continue;
        }
        char **keys = e->data.dict.keys;
        int kcount = e->data.dict.used;

        Value *av;
        if (hint_active >= 0 && hint_active < kcount && keys[hint_active] == iactive) {
            av = slot_view(dict_value_slot(e, hint_active), &av_view);
        } else {
            int idx = env_hash_find_dict(e, iactive, h_active);
            if (idx >= 0 && hint_active < 0) hint_active = idx;
            av = (idx >= 0) ? slot_view(dict_value_slot(e, idx), &av_view) : NULL;
        }
        /* active default: 1 (matches single-call behavior where missing/non-num
         * is treated as active). Explicit 0/non-1 value flips to inactive. */
        active_arr[i] = (av && ((val_is_number(av) && eigs_float_arg(av, __func__) != 1.0)
                                || (av->type == VAL_BOOL && !av->data.boolean))) ? 0 : 1;   /* #1637 */

        Value *ex;
        if (hint_px >= 0 && hint_px < kcount && keys[hint_px] == ipx) {
            ex = slot_view(dict_value_slot(e, hint_px), &ex_view);
        } else {
            int idx = env_hash_find_dict(e, ipx, h_px);
            if (idx >= 0 && hint_px < 0) hint_px = idx;
            ex = (idx >= 0) ? slot_view(dict_value_slot(e, idx), &ex_view) : NULL;
        }
        Value *ey;
        if (hint_py >= 0 && hint_py < kcount && keys[hint_py] == ipy) {
            ey = slot_view(dict_value_slot(e, hint_py), &ey_view);
        } else {
            int idx = env_hash_find_dict(e, ipy, h_py);
            if (idx >= 0 && hint_py < 0) hint_py = idx;
            ey = (idx >= 0) ? slot_view(dict_value_slot(e, idx), &ey_view) : NULL;
        }
        if ((ex && !val_is_number(ex)) || (ey && !val_is_number(ey))) {
            eigs_float_arg((ex && !val_is_number(ex)) ? ex : ey, "nearest_in_range_all");
            break;
        }
        if (!ex || !ey || !val_is_number(ex) || !val_is_number(ey)) {
            valid_arr[i] = 0;
            continue;
        }
        px_arr[i] = eigs_float_arg(ex, __func__);
        py_arr[i] = eigs_float_arg(ey, __func__);
        if (g_has_error) break;
        valid_arr[i] = 1;
    }
    if (g_has_error) {   /* #1637 round 4: a bool coordinate raised above */
        free(px_arr); free(py_arr); free(active_arr); free(valid_arr);
        return make_null();
    }

    Value *result = make_list(n);

    for (int i = 0; i < n; i++) {
        if (!valid_arr[i]) {
            list_append_owned(result, make_null());
            continue;
        }
        double pi_x = px_arr[i];
        double pi_y = py_arr[i];
        double best_sq = range_sq;
        int best_idx = -1;
        double best_dx = 0, best_dy = 0;

        /* Tight SoA inner loop — pure double arithmetic, no pointer chasing.
         * At n=768 the three input arrays total ~14KB, comfortably in L1. */
        for (int j = 0; j < n; j++) {
            if (j == i || !valid_arr[j] || !active_arr[j]) continue;
            double dx = px_arr[j] - pi_x;
            double dy = py_arr[j] - pi_y;
            if (dx > hw) dx -= ww; else if (dx < -hw) dx += ww;
            if (dy > hh) dy -= wh; else if (dy < -hh) dy += wh;
            double dsq = dx * dx + dy * dy;
            if (dsq < best_sq) {
                best_sq = dsq;
                best_idx = j;
                best_dx = dx;
                best_dy = dy;
            }
        }
        if (best_idx < 0) {
            list_append_owned(result, make_null());
        } else {
            Value *r = make_dict(8);
            dict_set_owned(r, "index", make_int(best_idx));
            dict_set_owned(r, "dist", make_float(sqrt(best_sq)));
            dict_set_owned(r, "dx", make_float(best_dx));
            dict_set_owned(r, "dy", make_float(best_dy));
            list_append_owned(result, r);  /* adopt the freshly-built dict */
        }
    }

    free(px_arr);
    free(py_arr);
    free(active_arr);
    free(valid_arr);
    return result;
}


/* ---- Typed numeric buffers, the vectorized buf_* kernels, the PCM16LE
 * codecs and the DEFLATE codecs moved to src/builtins_buf.c (#744): one
 * cohesive group, no shared statics with the rest of this file (measured:
 * zero symbols crossed in either direction). Their prototypes are in
 * builtins_internal.h; register_builtins below still binds them. ---- */

/* sign_extend of [val, bits] — sign-extend the low bits of val.
 * E.g. sign_extend of [0x1FF, 8] → -1 */
Value* builtin_sign_extend(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "sign_extend");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "sign_extend", "[val, bits]", make_float(0));
    EIGS_VIEW(view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *v0 = list_get_view(arg, 0, &view_arg_0), *v1 = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!v0 || !val_is_number(v0) || !v1 || !val_is_number(v1), "sign_extend", "two numbers", make_float(0));
    int64_t val = eigs_list_int(arg, 0, "sign_extend");
    int64_t bits = eigs_list_int(arg, 1, "sign_extend");
    if (g_has_error) return make_null();
    if (bits <= 0 || bits > 64 || bits == 64) return make_int(val);
    uint64_t mask = (UINT64_C(1) << bits) - 1;
    uint64_t sign = UINT64_C(1) << (bits - 1);
    uint64_t result = (((eigs_i64_bits(val) & mask) ^ sign) - sign);
    /* Decode two's-complement bits without an implementation-defined cast. */
    int64_t signed_result = result <= INT64_MAX
        ? EIGS_NARROW(int64_t, result) : -1 - EIGS_NARROW(int64_t, UINT64_MAX - result);
    return make_int(signed_result);
}

/* list_truncate of [list, new_len] — shrink list in-place to new_len items.
 * If new_len >= current length, no-op. Returns the list. */
Value* builtin_list_truncate(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "list_truncate");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "list_truncate requires [list, new_len]");
        return make_null();
    }
    Value *list = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *len_val = list_get_view(arg, 1, &view_arg_1);
    if (!list || list->type != VAL_LIST) {
        rt_error(EK_TYPE, 0, "list_truncate: first argument must be a list");
        return make_null();
    }
    if (!len_val || !val_is_number(len_val)) {
        rt_error(EK_TYPE, 0, "list_truncate: new_len must be a number");
        return make_null();
    }
    int new_len = builtin_c_int(len_val, "list_truncate");
    if (g_has_error) return make_null();
    /* #503: a negative new_len used to silently empty the list (an
     * undocumented soft clamp to 0). Raise instead. */
    if (new_len < 0) {
        rt_error(EK_VALUE, 0, "list_truncate: new_len must be >= 0 (got %d)", new_len);
        return make_null();
    }
    if (new_len >= list->data.list.count) return list;
    for (int i = new_len; i < list->data.list.count; i++) {
        slot_decref(list_slot(list, i));
        list_set_owned(list, i, NULL);
    }
    list->data.list.count = new_len;
    return list;
}

/* list_remove_at of [list, index] — remove element at index, shift tail down.
 * Require an existing position before releasing any element. Returns the list. */
Value* builtin_list_remove_at(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "list_remove_at");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "list_remove_at", "[list, index]", make_null());
    Value *list = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *idx_val = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!list || list->type != VAL_LIST, "list_remove_at",
              "a list as its first argument", make_null());
    /* #1637: a non-number index raises type_mismatch in every EIGS_STRICT
     * state (#2502) instead of silently doing nothing. */
    ARG_GUARD(!idx_val || !val_is_number(idx_val), "list_remove_at", "a number index", list);
    int idx = builtin_c_int(idx_val, "list_remove_at");
    if (g_has_error) return make_null();
    if (idx < 0 || idx >= list->data.list.count) {
        rt_error(EK_INDEX, 0, "list_remove_at index %d out of range (list length %d)",
                 idx, list->data.list.count);
        return make_null();
    }
    slot_decref(list_slot(list, idx));
    int tail = list->data.list.count - idx - 1;
    if (tail > 0)
        list_move(list, idx, idx + 1, tail);
    list->data.list.count--;
    return list;
}

/* list_insert_at of [list, index, value] — insert value at index, shift tail
 * up. Dual of list_remove_at. The end position appends. Reject invalid
 * positions before growing the list. Returns the list. */
Value* builtin_list_insert_at(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "list_insert_at");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "list_insert_at", "[list, index, value]", make_null());
    Value *list = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *idx_val = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!list || list->type != VAL_LIST, "list_insert_at",
              "a list as its first argument", make_null());
    /* #1637: a non-number index raises type_mismatch in every EIGS_STRICT
     * state (#2502) instead of silently doing nothing. */
    ARG_GUARD(!idx_val || !val_is_number(idx_val), "list_insert_at", "a number index", list);
    int idx = builtin_c_int(idx_val, "list_insert_at");
    if (g_has_error) return make_null();
    int count = list->data.list.count;
    if (idx < 0 || idx > count) {
        rt_error(EK_INDEX, 0, "list_insert_at index %d out of range (list length %d)",
                 idx, count);
        return make_null();
    }
    if (idx == count) {
        list_append_slot(list, list_slot(arg, 2));
        return list;
    }
    /* Grow by one slot, transfer the old last slot's ownership to that new
     * copy, then move the tail and install an independently owned value (an
     * immediate number is never retained as a Value view). */
    list_append_slot(list, list_slot(list, count - 1));
    /* list_append_slot can refuse a capacity growth after raising the
     * sandbox budget error.  A raise does not unwind this direct C call, so
     * do not shift into the slot that was never reserved. */
    if (list->data.list.count != count + 1) return list;
    slot_decref(list_slot(list, count - 1));
    list_move(list, idx + 1, idx, count - idx);
    Value *val = list_get_owned(arg, 2);
    list_set_owned(list, idx, val);
    return list;
}

/* Both membership builtins stop at the first == match or comparison error. */
static int sequence_index_of(Value *seq, Value *needle, const char *who) {
    if (seq->type == VAL_BUFFER) {
        if (!seq->data.buffer.count) return -1;
        if (!val_is_number(needle)) {
            /* Every cell has the same type. One comparison reproduces the
             * bool/number error (#1637) or rules out every other type. */
            EIGS_VIEW(cell);
            EigsSlot first = slot_from_f64(buffer_read_f64(seq, 0));
            return values_equal_op(slot_view(first, &cell), needle, who) ? 0 : -1;
        }
        EigsNum n;
        if (!eigs_number_read(needle, &n, who)) return -1;
        double target = n.is_int ? (double)n.value.i64 : n.value.f64;
        /* N2: an int lost in conversion cannot equal any buffer cell. */
        if (n.is_int && eigs_cmp_int_float(n.value.i64, target) != 0) return -1;
        for (int i = 0; i < seq->data.buffer.count; i++)
            if (buffer_read_f64(seq, i) == target) return i;
        return -1;
    }
    for (int i = 0; i < seq->data.list.count; i++) {
        EIGS_VIEW(cell);
        int equal = values_equal_op(list_get_view(seq, i, &cell), needle, who);
        if (g_has_error) return -1;
        if (equal) return i;
    }
    return -1;
}

Value* builtin_list_index_of(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "list_index_of");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "list_index_of", "[list, value]", make_int(-1));
    Value *seq = list_get_ref(arg, 0);
    ARG_GUARD(!seq || (seq->type != VAL_LIST && seq->type != VAL_BUFFER),
              "list_index_of", "a list as its first argument", make_int(-1));
    EIGS_VIEW(needle);
    int index = sequence_index_of(seq, list_get_view(arg, 1, &needle), "list_index_of");
    return g_has_error ? make_null() : make_int(index);
}

Value* builtin_list_contains(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "list_contains");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "list_contains", "[list, value]", make_bool(0));
    Value *seq = list_get_ref(arg, 0);
    ARG_GUARD(!seq || (seq->type != VAL_LIST && seq->type != VAL_BUFFER),
              "list_contains", "a list as its first argument", make_bool(0));
    EIGS_VIEW(needle);
    int index = sequence_index_of(seq, list_get_view(arg, 1, &needle), "list_contains");
    return g_has_error ? make_null() : make_bool(index >= 0);
}

/* sort_by of [list, key_fn] — sort list by numeric keys from key_fn.
 * Evaluates key_fn once per element, then qsorts by key (ascending).
 * Stable tiebreak by original index. Returns a NEW sorted list. */
typedef struct { union { double key; int64_t int_key; }; int is_int; int index; } SortByPair;

static int sort_by_pair_cmp(const void *a, const void *b) {
    const SortByPair *pa = a, *pb = b;
    EigsNum ka = {.is_int = pa->is_int}, kb = {.is_int = pb->is_int};
    if (pa->is_int) ka.value.i64 = pa->int_key;
    else ka.value.f64 = pa->key;
    if (pb->is_int) kb.value.i64 = pb->int_key;
    else kb.value.f64 = pb->key;
    int cmp = builtin_numeric_order(ka, kb);
    if (cmp != 0) return cmp;
    return pa->index - pb->index;
}

Value* builtin_sort_by(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "sort_by");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "sort_by", "[list, key function]", make_null());
    Value *list = list_get_ref(arg, 0);
    EIGS_VIEW(view_arg_1);
    Value *key_fn = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!list || list->type != VAL_LIST, "sort_by", "a list as its first argument", make_null());
    ARG_GUARD(!key_fn || (key_fn->type != VAL_FN && key_fn->type != VAL_BUILTIN),
              "sort_by", "a key function as its second argument", make_null());
    int n = list->data.list.count;
    if (n == 0) return make_list(0);
    SortByPair *pairs = calloc(n, sizeof(SortByPair));
    if (!pairs) return make_null();
    for (int i = 0; i < n; i++) {
        Value *input = list_get_owned(list, i);
        Value *kv = call_eigs_fn(key_fn, input);
        val_decref(input);
        /* #989: the key function itself raised (over-arity, or anything its
         * body threw). Its error is the real one — reporting "must return a
         * number" on top of it would bury the cause under a symptom. */
        if (g_has_error) {
            if (kv) val_decref(kv);
            free(pairs);
            return make_null();
        }
        /* #501: a non-numeric key used to coerce to 0.0 — a silent wrong
         * order. Raise instead (mirrors `sort` #368). */
        if (!kv || !val_is_number(kv)) {
            const char *kt = kv ? val_type_name(kv->type) : "null";
            if (kv) val_decref(kv);
            free(pairs);
            rt_error(EK_TYPE, 0,
                "sort_by: key function must return a number (element %d "
                "gave %s)", i, kt);
            return make_null();
        }
        EigsNum key;
        (void)eigs_number_read(kv, &key, __func__); /* numeric kind proven above */
        pairs[i].is_int = key.is_int;
        if (key.is_int) pairs[i].int_key = key.value.i64;
        else pairs[i].key = key.value.f64;
        pairs[i].index = i;
        val_decref(kv);
    }
    qsort(pairs, n, sizeof(SortByPair), sort_by_pair_cmp);
    Value *result = make_list(n);
    for (int i = 0; i < n; i++) {
        list_append_slot(result, list_slot(list, pairs[i].index));
    }
    free(pairs);
    return result;
}

/* sort of list — stable in-place sort of an all-number or all-string list.
 * Anything else raises (#368): the old comparator returned 0 for any
 * non-numeric pair, so sorting a list of records silently no-oped —
 * with libc-dependent element order on top (qsort gives no stability
 * guarantee for all-equal elements). Record sorting is sort_by's job. */
static int sort_cmp_num(const void *a, const void *b) {
    /* builtin_sort has validated every element. Read through the typed slot
     * accessors rather than dereferencing possibly-null borrowed views. */
    EIGS_VIEW(av); EIGS_VIEW(bv);
    EigsNum va, vb;
    (void)eigs_number_read(slot_view(*(const EigsSlot *)a, &av), &va, __func__);
    (void)eigs_number_read(slot_view(*(const EigsSlot *)b, &bv), &vb, __func__);
    return builtin_numeric_order(va, vb);
}

static int sort_cmp_str(const void *a, const void *b) {
    return val_str_cmp(slot_as_ptr(*(const EigsSlot *)a),
                       slot_as_ptr(*(const EigsSlot *)b));
}

Value* builtin_sort(Value *arg) {
    /* #971 Phase D: a non-list was handed back unchanged, as if sorted. */
    STRICT_REQUIRE(arg && arg->type != VAL_LIST, "sort", "a list");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count == 0)
        return arg ? arg : make_null();
    EIGS_VIEW(view_arg_0);
    ValType t = list_get_view(arg, 0, &view_arg_0) ? list_get_view(arg, 0, &view_arg_0)->type
                                        : VAL_NULL;
    for (int i = 0; i < arg->data.list.count; i++) {
        EIGS_VIEW(view_arg_i);
        Value *v = list_get_view(arg, i, &view_arg_i);
        int numeric = (t == VAL_FLOAT || t == VAL_INT);
        if (!v || (numeric ? !val_is_number(v) : t != VAL_STR || v->type != VAL_STR)) {
            rt_error(EK_TYPE, 0, "sort requires all numbers or all strings "
                          "(element %d is %s); use sort_by for records",
                          i, v ? val_type_name(v->type) : "null");
            return make_null();
        }
    }
    list_sort(arg, (t == VAL_FLOAT || t == VAL_INT) ? sort_cmp_num : sort_cmp_str);
    return arg;
}

/* dispatch of [table, key, arg] — O(1) function dispatch.
   table: list of functions (or null for unused slots).
   key: integer index into the table.
   arg: value passed to the selected function.
   Returns the function's return value, or null if slot is empty. */
Value* builtin_dispatch(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "dispatch");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 3) {
        rt_error(EK_TYPE, 0, "dispatch requires [table, key, arg]");
        return make_null();
    }
    EIGS_VIEW(view_arg_0);
    Value *table = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *key_v = list_get_view(arg, 1, &view_arg_1);
    EIGS_VIEW(view_arg_2);
    Value *fn_arg = list_get_view(arg, 2, &view_arg_2);

    /* Key validation mirrors OP_DISPATCH (#353): a non-number key used to
     * reinterpret whatever union member the value carried as a double. */
    if (!key_v || !val_is_number(key_v)) {
        rt_error(EK_TYPE, 0, "dispatch: key must be a number");
        return make_null();
    }
    EigsNum key_n = eigs_number_arg(key_v, "dispatch");
    if (g_has_error) return make_null();
    int64_t key_i;
    if (key_n.is_int) key_i = key_n.value.i64;
    else if (!num_to_i64_exact(key_n.value.f64, &key_i)) {
        rt_error_got_float(EK_VALUE, 0, "dispatch key must be an integer",
                 key_n.value.f64);
        return make_null();
    }
    /* #1849/#2136: range-check the N5 result, but render the supplied
     * numeric kind under N6, matching OP_DISPATCH and the index helpers. */
    if (key_i < INT_MIN || key_i > INT_MAX) {
        char key_text[32];
        if (key_n.is_int) eigs_int_text(key_text, sizeof(key_text), key_n.value.i64);
        else eigs_num_text(key_text, sizeof(key_text), key_n.value.f64);
        rt_error(EK_INDEX, 0, "dispatch key %s out of range", key_text);
        return make_null();
    }
    int key = EIGS_NARROW(int, key_i);

    if (!table || table->type != VAL_LIST) {
        rt_error(EK_TYPE, 0, "dispatch: table must be a list");
        return make_null();
    }
    if (key < 0 || key >= table->data.list.count) {
        return make_null();
    }
    EIGS_VIEW(view_table_key);
    Value *fn = list_get_view(table, key, &view_table_key);
    if (!fn || fn->type == VAL_NULL) {
        return make_null();
    }

    if (fn->type == VAL_BUILTIN) {
        /* free_val CONSUMES a reference, and fn_arg is a child of our own
         * arg vector, which still points at it — lend it a ref of our own
         * making rather than the arg vector's (#720). */
        /* #1665: an immediate numeric fn_arg is a stack view in THIS frame.
         * Lift it before calling a builtin that returns its argument (`num`).
         * HEAP numbers stay shared and follow the direct-child borrow rule. */
        if (fn_arg && val_is_number(fn_arg)) {
            Value *boxed = list_get_owned(arg, 2);
            Value *res = eigs_call_builtin(fn, boxed);
            if (res == boxed) {
                /* A HEAP number can alias our direct child. Return that
                 * borrow for the outer scan; only fresh boxes transfer. */
                if (boxed == fn_arg) val_decref(boxed);
                return res;
            }
            val_decref(boxed);
            return res ? res : make_null();
        }
        Value *result = eigs_call_builtin(fn, fn_arg);
        if (!result) return make_null();
        /* #720: the inner builtin may return a borrow of fn_arg, which is a
         * *grandchild* of our own arg vector — one level deeper than any
         * caller's direct-child scan can see. Own it here, per the protocol's
         * rule that a deeper-than-direct-child borrow is the builtin's to
         * incref. caller_owns_arg=1 deliberately leaves `result == fn_arg`
         * a raw borrow: that IS a direct child of our arg, so our own
         * caller's compensation covers it, and increfing here would
         * double-count into a leak. */
        vm_borrow_compensate(fn_arg, result, 1, fn, NULL);
        return result;
    }

    if (fn->type == VAL_FN) {
        if (!vm_check_arity(fn, 1, 0)) return make_null();
        int dpc = fn->data.fn.param_count;
        Env *call_env = env_new(fn->data.fn.closure);
        if (dpc > 0) {
            env_set_local(call_env, fn->data.fn.params[0], fn_arg);
        }
        /* #1661: under-arity null-fill of [1, param_count), as CASE(DISPATCH)
         * does. The entry reserve below makes the slots exist, but leaves them
         * nameless, so a closure resolved an unsent param in an outer scope. */
#ifdef EIGS_TEST_HOOK_UNDERARITY
        if (dpc > 1) eigs_underarity_hook_skip(dpc - 1, 0);   /* #2754 fixture */
#else
        for (int i = 1; i < dpc; i++)
            env_set_local_owned(call_env, fn->data.fn.params[i], make_null());
#endif
        if (fn->data.fn.body_count == -1) {
            /* Bytecode function */
            EigsChunk *fn_chunk = (EigsChunk *)fn->data.fn.body;
            /* #997: mirror CASE(DISPATCH) (vm.c). This C fallback fed
             * call_argc = param_count, so the callee's OP_DEFAULT_PARAM
             * prologue never fired and `dispatch of argv` gave [1, null]
             * where the compiled OP_DISPATCH form of the SAME call, and a
             * direct `d of 1`, both give [1, 3]. The two forms are chosen by
             * a compiler guard that falls back here whenever the unit merely
             * MENTIONS eval (#459), so an unrelated eval reference silently
             * changed parameter binding.
             *
             * This path enters through vm_run_ex, whose first act is
             * `if (chunk->local_count > env->count) env_reserve_slots(...)`,
             * so OP_DEFAULT_PARAM always has a slot to write. That reserve
             * leaves the slots NAMELESS, though, which is why the null-fill
             * above binds [1, param_count) by name (#1661: the fill was once
             * judged redundant here because no repro read the unsent param
             * through a closure). */
            if (fn_chunk->local_count > dpc)
                env_reserve_slots(call_env, fn_chunk->local_count);
            Value *result = vm_execute_argc(fn_chunk, call_env, dpc > 0 ? 1 : 0);
            env_decref(call_env);
            return result ? result : make_null();
        }
        /* AST-based function — should not happen after bytecode migration */
        env_decref(call_env);
        return make_null();
    }

    rt_error(EK_TYPE, 0, "dispatch: slot %d is not a function", key);
    return make_null();
}

/* ==== association-unspecified reduction: dot ====
 * `dot of [a, b]` = sum over i of a[i]*b[i] for two numeric buffers (length =
 * the shorter of the two). SPEC: the summation ORDER / ASSOCIATION is
 * UNSPECIFIED — callers must not depend on the exact low-bit rounding of the
 * result. This is the deliberate opt-in that licenses a backend (e.g. the AOT
 * native compiler) to REASSOCIATE the sum across SIMD lanes; programs that
 * need a strict left-to-right reduction write the explicit `loop while`
 * accumulation instead. Each operation retains its IEEE result and reports
 * arithmetic status/the opt-in strict trap. */
static Value* builtin_dot(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "dot");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2, "dot", "[a, b]", make_float(0));
    EIGS_VIEW(view_arg_0);
    Value *a = list_get_view(arg, 0, &view_arg_0);
    EIGS_VIEW(view_arg_1);
    Value *b = list_get_view(arg, 1, &view_arg_1);
    ARG_GUARD(!a || !b || a->type != VAL_BUFFER || b->type != VAL_BUFFER, "dot", "two buffers", make_float(0));
    int n = a->data.buffer.count;
    if (b->data.buffer.count < n) n = b->data.buffer.count;
    double s = 0.0;
    for (int i = 0; i < n; i++) {
        double av = buffer_read_f64(a, i);
        if (g_has_error) return make_null();
        double bv = buffer_read_f64(b, i);
        if (g_has_error) return make_null();
        s = eigs_math_result(s + eigs_math_result(av * bv));
    }
    return make_float(s);
}

#if EIGS_BORROW_GUARD
/* #548 planted fault: deliberately violates the borrow-scan invariant by
 * returning a borrowed direct child PAST VM_BORROW_SCAN_CAP. Exists only
 * to prove the guard converts a missed borrow into a loud abort — a
 * checker nobody has watched fail is not a checker. Registered only in
 * sanitizer builds AND under EIGS_BORROW_GUARD_SELFTEST, so fuzzers
 * (whose harnesses are ASan builds) can never reach a deliberate abort. */
#endif

/* W025: only the builtins documented exclusively as "name of null".
 * tests/no_arg.py checks this table against both signatures and guards. */
const char *const eigs_no_arg_builtins[] = {
    "args",                     /* all command-line arguments */
    "audio_capture_close",      /* the active recording device */
    "audio_capture_read",       /* all pending samples */
    "audio_queue_size",         /* all mixer channels */
    "audio_stream_clear",       /* all queued stream data */
    "audio_stream_close",       /* the active stream */
    "audio_stream_queued",      /* the active stream's buffer */
    "clock_unix",               /* the system wall clock */
    "db_connect",               /* connection settings come from DATABASE_URL */
    "exe_path",                 /* the running executable */
    "flush",                    /* standard output */
    "get_observer_thresholds",  /* the current observer settings */
    "getcwd",                   /* the process working directory */
    "gfx_close",                /* the active window */
    "gfx_driver",               /* the active video driver */
    "gfx_poll",                 /* the next window event */
    "gfx_present",              /* the current backbuffer */
    "gfx_ticks",                /* the SDL timer */
    "http_request_body",        /* the entire current body */
    "http_request_headers",     /* the entire header block (http_request_header selects a field) */
    "http_session_id",          /* the current session */
    "math_flags",               /* the current numeric status */
    "mktemp",                   /* a fresh file with a runtime-generated name */
    "monotonic_ms",             /* the monotonic clock in milliseconds */
    "monotonic_ns",             /* the monotonic clock in nanoseconds */
    "pi",                       /* a mathematical constant */
    "random",                   /* one draw from the current generator */
    "read_line",                /* standard input */
    "shared_clear",             /* the entire store (shared_delete selects a key) */
    "shared_keys",              /* every key in the store */
    "shared_size",              /* the total entry count */
    "stream_close",             /* the current stream */
    "task_recv",                /* the running task's mailbox */
    "task_self",                /* the running task */
    "task_yield",               /* the running task yields */
    "text_builder_new",         /* a fresh empty builder */
    NULL
};

/* ==== #1637: the builtin-call bool gate (eigs_bool_gate, eigenscript.h) ====
 * k_bool_policy is THE reviewed list of where a core builtin takes a bool.
 * A position not declared here refuses a bool before the builtin runs, in
 * every strict mode -- so a bool never reaches a builtin's own soft paths
 * (`add of true` answering null, `exit of true` exiting 0, `pi of true`
 * ignoring it). Positions: BA_ARG is the argument itself (`f of true`),
 * BA_POS(i) is element i of the argument list (`f of [x, true]` is position
 * 1; a one-argument builtin given a list sees the list's elements here).
 * The gate scans the first EIGS_BOOL_GATE_SCAN positions; beyond that the
 * builtin's own typed readers and ARG_GUARD decide.
 * tests/test_bool_fuzz.sh is the oracle: it puts true and false in every
 * slot of every builtin and checks this table against its own reviewed
 * any-value list (tests/bool_fuzz_anyvalue.txt). */
#define BA_ARG      0x001u
#define BA_POS(i)   (1u << ((i) + 1))
#define BA_ELEMS    0x1FEu                /* every scanned list position */
#define BA_ANY      (BA_ARG | BA_ELEMS)
static const struct { const char *name; unsigned mask; const char *why; } k_bool_policy[] = {
    {"same_object",    BA_POS(0) | BA_POS(1), "each operand may be any value"},
    {"identity_key",   BA_ELEMS, "list contents do not affect identity"},
    {"weak_ref",       BA_ELEMS, "list contents do not affect ownership"},
    {"print",          BA_ANY,  "renders any value"},
    {"eprint",         BA_ANY,  "renders any value"},
    {"ewrite",         BA_ANY,  "renders any value"},
    {"write",          BA_ANY,  "renders any value"},
    {"str",            BA_ANY,  "converts any value to text (\"true\"/\"false\")"},
    {"type",           BA_ANY,  "names any value's type (null is named null)"},
    {"num_type",       BA_ANY,  "names a numeric kind or returns null for any other value"},
    {"json_encode",    BA_ANY,  "JSON has true/false"},
    {"observe",        BA_ANY,  "the observer measures bools (entropy 0/1)"},
    {"classify",       BA_ANY,  "the observer classifies any value"},
    {"report",         BA_ANY,  "the bytecode twin of OP_REPORT_NAME, which reports any value"},
    {"coalesce",       BA_ANY,  "picks the first non-null of any values"},
    {"len",            BA_ELEMS, "counts a list's elements, whatever they are"},
    {"assert",         BA_ARG | BA_POS(0), "the condition is a bool"},
    {"append",         BA_POS(1), "a list element may be any value"},
    {"set_at",         BA_POS(2), "a list element may be any value"},
    {"list_insert_at", BA_POS(2), "a list element may be any value"},
    {"fill",           BA_POS(1), "a list element may be any value"},
    {"dict_set",       BA_POS(2), "a dict value may be any value"},
    {"list_index_of",  BA_POS(1), "searches a list for any value"},
    {"list_contains",  BA_POS(1), "searches a list for any value"},
    {"json_build",     BA_POS(1) | BA_POS(3) | BA_POS(5) | BA_POS(7), "JSON values may be true/false (keys may not)"},
    {"send",           BA_POS(1), "a channel carries any value"},
    {"task_send",      BA_POS(1), "a mailbox carries any value"},
    {"spawn",          BA_ELEMS & ~BA_POS(0), "arguments for the spawned function"},
    {"task_spawn",     BA_ELEMS & ~BA_POS(0), "arguments for the spawned task"},
    {"dispatch",       BA_POS(2), "the argument for the dispatched function"},
    {"write_bytes",    BA_POS(2), "the append flag"},
    {"shared_set",     BA_POS(1), "a shared value may be any value"},
    {"db_query_value", BA_ELEMS & ~BA_POS(0), "SQL parameters: a bool binds as an SQL boolean"},
    {"db_execute",     BA_ELEMS & ~BA_POS(0), "SQL parameters: a bool binds as an SQL boolean"},
    {"db_query_json",  BA_ELEMS & ~BA_POS(0), "SQL parameters: a bool binds as an SQL boolean"},
};

/* The policy rows resolved to function pointers, once, from the running
 * state's pristine builtin layer: ~30 env lookups, no allocation (round 6:
 * the round-4 lazy table build qsort'ed ~350 entries, and the free of
 * qsort's work buffer made glibc consolidate every fastbin of a hot loop's
 * garbage -- +7% instructions on bench/unobserved_loop, whose only bool is
 * the final `print of (x > 0)`). */
#define BOOL_POLICY_N (sizeof k_bool_policy / sizeof k_bool_policy[0])
static BuiltinFn g_bool_policy_fn[BOOL_POLICY_N];
static int g_bool_policy_ready;   /* release-published after the fill */
static pthread_mutex_t g_bool_gate_mu = PTHREAD_MUTEX_INITIALIZER;

/* Host functions (eigs_register_function) are not gated; neither are
 * compiled natives (eigs_native_fn_name) nor the sandbox's blocked stub. */
static BuiltinFn g_bool_gate_host[64];
static int g_bool_gate_host_n;   /* under g_bool_gate_mu */
static int g_bool_gate_host_overflow;

void eigs_bool_gate_exempt(BuiltinFn fn) {
    pthread_mutex_lock(&g_bool_gate_mu);
    int seen = 0;
    for (int i = 0; i < g_bool_gate_host_n; i++) if (g_bool_gate_host[i] == fn) seen = 1;
    if (!seen) {
        if (g_bool_gate_host_n < EIGS_NARROW(int, sizeof g_bool_gate_host / sizeof g_bool_gate_host[0]))
            g_bool_gate_host[g_bool_gate_host_n++] = fn;
        else g_bool_gate_host_overflow = 1;   /* past 64 hosts: gate no host fn */
    }
    pthread_mutex_unlock(&g_bool_gate_mu);
}

static int bool_gate_is_host(BuiltinFn fn) {
    if (fn == builtin_sandbox_blocked || eigs_native_fn_name(fn)) return 1;
    pthread_mutex_lock(&g_bool_gate_mu);
    int host = g_bool_gate_host_overflow;
    for (int i = 0; !host && i < g_bool_gate_host_n; i++) host = (g_bool_gate_host[i] == fn);
    pthread_mutex_unlock(&g_bool_gate_mu);
    return host;
}

/* A replay take also forwards the record to any active sink. Only live
 * calls record here, so simultaneous recording and replay cannot double it. */
/* A host result must belong to the calling thread, as if read from a
 * binding (#3109). A pointer the host kept from another thread raises the
 * owner error instead of reaching this thread's stack. */
static Value *host_result_for_reader(Value *result) {
    if (!result || g_has_error) return result;
    return value_for_reader(result);
}

Value *eigs_host_call(Value *callee, Value *arg, int has_bool) {
    BuiltinFn fn = callee->data.builtin;
    if (callee->data.tape_name)
        return eigs_taped_call(callee->data.tape_name, fn, arg);
    if (has_bool && eigs_bool_gate_slow(fn, arg)) return NULL;
    return host_result_for_reader(fn(arg));
}

Value *eigs_taped_call(const char *name, BuiltinFn fn, Value *arg) {
    Value *result = NULL;
    if (g_replay_enabled && trace_replay_host(name, &result)) return result;
    if (trace_host_depth) return host_result_for_reader(fn(arg));
    trace_host_depth++;
    /* Check before recording: the tape then holds the raise, and a replay
     * raises too instead of handing back a recorded value. */
    result = host_result_for_reader(fn(arg));
    trace_host_depth--;
    if (g_trace_enabled && g_has_error) {
        if (!g_exit_requested) trace_host_raise(name);
    } else if (g_trace_enabled) {
        trace_nondet_value(name, result);
        if (g_has_error) {
            val_decref(result);
            return NULL;
        }
    }
    return result;
}

/* The builtin's script name, for the error only (off every success path). */
static const char *bool_gate_name(BuiltinFn fn) {
    Env *env = g_builtin_env;
    for (int i = 0; env && i < env->count; i++) {
        if (!env->names[i] || !slot_is_ptr(env->values[i])) continue;
        Value *v = slot_as_ptr(env->values[i]);
        if (v && v->type == VAL_BUILTIN && v->data.builtin == fn) return env->names[i];
    }
    return "builtin";
}

int eigs_bool_gate_slow(BuiltinFn fn, const Value *arg) {
    if (!__atomic_load_n(&g_bool_policy_ready, __ATOMIC_ACQUIRE)) {
        Env *env = g_builtin_env;
        if (!env) return 0;   /* no builtin layer: not a script call */
        pthread_mutex_lock(&g_bool_gate_mu);
        if (!g_bool_policy_ready) {
            for (size_t k = 0; k < BOOL_POLICY_N; k++) {
                Value *v = env_get_counted(env, k_bool_policy[k].name);
                g_bool_policy_fn[k] = (v && v->type == VAL_BUILTIN) ? v->data.builtin : NULL;
                if (v) val_decref(v);
            }
            __atomic_store_n(&g_bool_policy_ready, 1, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&g_bool_gate_mu);
    }
    unsigned mask = 0;
    int listed = 0;
    for (size_t k = 0; k < BOOL_POLICY_N; k++)
        if (g_bool_policy_fn[k] == fn) { mask |= k_bool_policy[k].mask; listed = 1; }
    if (!listed && bool_gate_is_host(fn)) return 0;
    if (arg->type == VAL_BOOL) {
        if (mask & BA_ARG) return 0;
        rt_error(EK_TYPE, 0, "%s: does not take a bool argument", bool_gate_name(fn));
        return 1;
    }
    int n = arg->data.list.count < EIGS_BOOL_GATE_SCAN ? arg->data.list.count
                                                       : EIGS_BOOL_GATE_SCAN;
    for (int i = 0; i < n; i++) {
        EIGS_VIEW(view_arg_i);
        const Value *it = list_get_view(arg, i, &view_arg_i);
        if (!it || it->type != VAL_BOOL || (mask & BA_POS(i))) continue;
        const char *nm = bool_gate_name(fn);
        rt_error(EK_TYPE, 0, "%s: argument %d is a bool, which %s does not take there",
                 nm, i + 1, nm);
        return 1;
    }
    return 0;
}

void register_builtins(Env *env) {
    /* ---- Core language builtins (always available) ---- */
    /* #1758 N9: width operations and unsigned bit-pattern utilities. */
    /* @api {"name": "i8_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_wrapping_add of [a, b]`", "summary": "N9: i8 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "i8_wrapping_add", make_builtin(builtin_i8_wrapping_add));
    /* @api {"name": "i8_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_wrapping_sub of [a, b]`", "summary": "N9: i8 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "i8_wrapping_sub", make_builtin(builtin_i8_wrapping_sub));
    /* @api {"name": "i8_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_wrapping_mul of [a, b]`", "summary": "N9: i8 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "i8_wrapping_mul", make_builtin(builtin_i8_wrapping_mul));
    /* @api {"name": "i8_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_checked_add of [a, b]`", "summary": "N9: i8 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_checked_add of [4, 2])"} */
    env_set_local_owned(env, "i8_checked_add", make_builtin(builtin_i8_checked_add));
    /* @api {"name": "i8_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_checked_sub of [a, b]`", "summary": "N9: i8 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "i8_checked_sub", make_builtin(builtin_i8_checked_sub));
    /* @api {"name": "i8_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_checked_mul of [a, b]`", "summary": "N9: i8 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "i8_checked_mul", make_builtin(builtin_i8_checked_mul));
    /* @api {"name": "i8_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_saturating_add of [a, b]`", "summary": "N9: i8 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "i8_saturating_add", make_builtin(builtin_i8_saturating_add));
    /* @api {"name": "i8_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_saturating_sub of [a, b]`", "summary": "N9: i8 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "i8_saturating_sub", make_builtin(builtin_i8_saturating_sub));
    /* @api {"name": "i8_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i8_saturating_mul of [a, b]`", "summary": "N9: i8 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i8_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "i8_saturating_mul", make_builtin(builtin_i8_saturating_mul));
    /* @api {"name": "i16_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_wrapping_add of [a, b]`", "summary": "N9: i16 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "i16_wrapping_add", make_builtin(builtin_i16_wrapping_add));
    /* @api {"name": "i16_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_wrapping_sub of [a, b]`", "summary": "N9: i16 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "i16_wrapping_sub", make_builtin(builtin_i16_wrapping_sub));
    /* @api {"name": "i16_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_wrapping_mul of [a, b]`", "summary": "N9: i16 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "i16_wrapping_mul", make_builtin(builtin_i16_wrapping_mul));
    /* @api {"name": "i16_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_checked_add of [a, b]`", "summary": "N9: i16 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_checked_add of [4, 2])"} */
    env_set_local_owned(env, "i16_checked_add", make_builtin(builtin_i16_checked_add));
    /* @api {"name": "i16_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_checked_sub of [a, b]`", "summary": "N9: i16 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "i16_checked_sub", make_builtin(builtin_i16_checked_sub));
    /* @api {"name": "i16_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_checked_mul of [a, b]`", "summary": "N9: i16 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "i16_checked_mul", make_builtin(builtin_i16_checked_mul));
    /* @api {"name": "i16_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_saturating_add of [a, b]`", "summary": "N9: i16 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "i16_saturating_add", make_builtin(builtin_i16_saturating_add));
    /* @api {"name": "i16_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_saturating_sub of [a, b]`", "summary": "N9: i16 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "i16_saturating_sub", make_builtin(builtin_i16_saturating_sub));
    /* @api {"name": "i16_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i16_saturating_mul of [a, b]`", "summary": "N9: i16 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i16_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "i16_saturating_mul", make_builtin(builtin_i16_saturating_mul));
    /* @api {"name": "i32_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_wrapping_add of [a, b]`", "summary": "N9: i32 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "i32_wrapping_add", make_builtin(builtin_i32_wrapping_add));
    /* @api {"name": "i32_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_wrapping_sub of [a, b]`", "summary": "N9: i32 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "i32_wrapping_sub", make_builtin(builtin_i32_wrapping_sub));
    /* @api {"name": "i32_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_wrapping_mul of [a, b]`", "summary": "N9: i32 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "i32_wrapping_mul", make_builtin(builtin_i32_wrapping_mul));
    /* @api {"name": "i32_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_checked_add of [a, b]`", "summary": "N9: i32 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_checked_add of [4, 2])"} */
    env_set_local_owned(env, "i32_checked_add", make_builtin(builtin_i32_checked_add));
    /* @api {"name": "i32_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_checked_sub of [a, b]`", "summary": "N9: i32 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "i32_checked_sub", make_builtin(builtin_i32_checked_sub));
    /* @api {"name": "i32_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_checked_mul of [a, b]`", "summary": "N9: i32 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "i32_checked_mul", make_builtin(builtin_i32_checked_mul));
    /* @api {"name": "i32_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_saturating_add of [a, b]`", "summary": "N9: i32 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "i32_saturating_add", make_builtin(builtin_i32_saturating_add));
    /* @api {"name": "i32_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_saturating_sub of [a, b]`", "summary": "N9: i32 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "i32_saturating_sub", make_builtin(builtin_i32_saturating_sub));
    /* @api {"name": "i32_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i32_saturating_mul of [a, b]`", "summary": "N9: i32 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i32_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "i32_saturating_mul", make_builtin(builtin_i32_saturating_mul));
    /* @api {"name": "i64_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_wrapping_add of [a, b]`", "summary": "N9: i64 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "i64_wrapping_add", make_builtin(builtin_i64_wrapping_add));
    /* @api {"name": "i64_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_wrapping_sub of [a, b]`", "summary": "N9: i64 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "i64_wrapping_sub", make_builtin(builtin_i64_wrapping_sub));
    /* @api {"name": "i64_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_wrapping_mul of [a, b]`", "summary": "N9: i64 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "i64_wrapping_mul", make_builtin(builtin_i64_wrapping_mul));
    /* @api {"name": "i64_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_checked_add of [a, b]`", "summary": "N9: i64 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_checked_add of [4, 2])"} */
    env_set_local_owned(env, "i64_checked_add", make_builtin(builtin_i64_checked_add));
    /* @api {"name": "i64_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_checked_sub of [a, b]`", "summary": "N9: i64 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "i64_checked_sub", make_builtin(builtin_i64_checked_sub));
    /* @api {"name": "i64_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_checked_mul of [a, b]`", "summary": "N9: i64 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "i64_checked_mul", make_builtin(builtin_i64_checked_mul));
    /* @api {"name": "i64_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_saturating_add of [a, b]`", "summary": "N9: i64 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "i64_saturating_add", make_builtin(builtin_i64_saturating_add));
    /* @api {"name": "i64_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_saturating_sub of [a, b]`", "summary": "N9: i64 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "i64_saturating_sub", make_builtin(builtin_i64_saturating_sub));
    /* @api {"name": "i64_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`i64_saturating_mul of [a, b]`", "summary": "N9: i64 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (i64_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "i64_saturating_mul", make_builtin(builtin_i64_saturating_mul));
    /* @api {"name": "u8_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_wrapping_add of [a, b]`", "summary": "N9: u8 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "u8_wrapping_add", make_builtin(builtin_u8_wrapping_add));
    /* @api {"name": "u8_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_wrapping_sub of [a, b]`", "summary": "N9: u8 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "u8_wrapping_sub", make_builtin(builtin_u8_wrapping_sub));
    /* @api {"name": "u8_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_wrapping_mul of [a, b]`", "summary": "N9: u8 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "u8_wrapping_mul", make_builtin(builtin_u8_wrapping_mul));
    /* @api {"name": "u8_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_checked_add of [a, b]`", "summary": "N9: u8 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_checked_add of [4, 2])"} */
    env_set_local_owned(env, "u8_checked_add", make_builtin(builtin_u8_checked_add));
    /* @api {"name": "u8_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_checked_sub of [a, b]`", "summary": "N9: u8 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "u8_checked_sub", make_builtin(builtin_u8_checked_sub));
    /* @api {"name": "u8_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_checked_mul of [a, b]`", "summary": "N9: u8 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "u8_checked_mul", make_builtin(builtin_u8_checked_mul));
    /* @api {"name": "u8_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_saturating_add of [a, b]`", "summary": "N9: u8 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "u8_saturating_add", make_builtin(builtin_u8_saturating_add));
    /* @api {"name": "u8_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_saturating_sub of [a, b]`", "summary": "N9: u8 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "u8_saturating_sub", make_builtin(builtin_u8_saturating_sub));
    /* @api {"name": "u8_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u8_saturating_mul of [a, b]`", "summary": "N9: u8 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u8_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "u8_saturating_mul", make_builtin(builtin_u8_saturating_mul));
    /* @api {"name": "u16_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_wrapping_add of [a, b]`", "summary": "N9: u16 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "u16_wrapping_add", make_builtin(builtin_u16_wrapping_add));
    /* @api {"name": "u16_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_wrapping_sub of [a, b]`", "summary": "N9: u16 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "u16_wrapping_sub", make_builtin(builtin_u16_wrapping_sub));
    /* @api {"name": "u16_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_wrapping_mul of [a, b]`", "summary": "N9: u16 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "u16_wrapping_mul", make_builtin(builtin_u16_wrapping_mul));
    /* @api {"name": "u16_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_checked_add of [a, b]`", "summary": "N9: u16 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_checked_add of [4, 2])"} */
    env_set_local_owned(env, "u16_checked_add", make_builtin(builtin_u16_checked_add));
    /* @api {"name": "u16_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_checked_sub of [a, b]`", "summary": "N9: u16 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "u16_checked_sub", make_builtin(builtin_u16_checked_sub));
    /* @api {"name": "u16_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_checked_mul of [a, b]`", "summary": "N9: u16 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "u16_checked_mul", make_builtin(builtin_u16_checked_mul));
    /* @api {"name": "u16_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_saturating_add of [a, b]`", "summary": "N9: u16 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "u16_saturating_add", make_builtin(builtin_u16_saturating_add));
    /* @api {"name": "u16_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_saturating_sub of [a, b]`", "summary": "N9: u16 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "u16_saturating_sub", make_builtin(builtin_u16_saturating_sub));
    /* @api {"name": "u16_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u16_saturating_mul of [a, b]`", "summary": "N9: u16 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u16_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "u16_saturating_mul", make_builtin(builtin_u16_saturating_mul));
    /* @api {"name": "u32_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_wrapping_add of [a, b]`", "summary": "N9: u32 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "u32_wrapping_add", make_builtin(builtin_u32_wrapping_add));
    /* @api {"name": "u32_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_wrapping_sub of [a, b]`", "summary": "N9: u32 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "u32_wrapping_sub", make_builtin(builtin_u32_wrapping_sub));
    /* @api {"name": "u32_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_wrapping_mul of [a, b]`", "summary": "N9: u32 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "u32_wrapping_mul", make_builtin(builtin_u32_wrapping_mul));
    /* @api {"name": "u32_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_checked_add of [a, b]`", "summary": "N9: u32 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_checked_add of [4, 2])"} */
    env_set_local_owned(env, "u32_checked_add", make_builtin(builtin_u32_checked_add));
    /* @api {"name": "u32_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_checked_sub of [a, b]`", "summary": "N9: u32 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "u32_checked_sub", make_builtin(builtin_u32_checked_sub));
    /* @api {"name": "u32_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_checked_mul of [a, b]`", "summary": "N9: u32 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "u32_checked_mul", make_builtin(builtin_u32_checked_mul));
    /* @api {"name": "u32_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_saturating_add of [a, b]`", "summary": "N9: u32 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "u32_saturating_add", make_builtin(builtin_u32_saturating_add));
    /* @api {"name": "u32_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_saturating_sub of [a, b]`", "summary": "N9: u32 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "u32_saturating_sub", make_builtin(builtin_u32_saturating_sub));
    /* @api {"name": "u32_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u32_saturating_mul of [a, b]`", "summary": "N9: u32 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u32_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "u32_saturating_mul", make_builtin(builtin_u32_saturating_mul));
    /* @api {"name": "u64_wrapping_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_wrapping_add of [a, b]`", "summary": "N9: u64 wrapping add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_wrapping_add of [4, 2])"} */
    env_set_local_owned(env, "u64_wrapping_add", make_builtin(builtin_u64_wrapping_add));
    /* @api {"name": "u64_wrapping_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_wrapping_sub of [a, b]`", "summary": "N9: u64 wrapping sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_wrapping_sub of [4, 2])"} */
    env_set_local_owned(env, "u64_wrapping_sub", make_builtin(builtin_u64_wrapping_sub));
    /* @api {"name": "u64_wrapping_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_wrapping_mul of [a, b]`", "summary": "N9: u64 wrapping mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_wrapping_mul of [4, 2])"} */
    env_set_local_owned(env, "u64_wrapping_mul", make_builtin(builtin_u64_wrapping_mul));
    /* @api {"name": "u64_checked_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_checked_add of [a, b]`", "summary": "N9: u64 checked add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_checked_add of [4, 2])"} */
    env_set_local_owned(env, "u64_checked_add", make_builtin(builtin_u64_checked_add));
    /* @api {"name": "u64_checked_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_checked_sub of [a, b]`", "summary": "N9: u64 checked sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_checked_sub of [4, 2])"} */
    env_set_local_owned(env, "u64_checked_sub", make_builtin(builtin_u64_checked_sub));
    /* @api {"name": "u64_checked_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_checked_mul of [a, b]`", "summary": "N9: u64 checked mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_checked_mul of [4, 2])"} */
    env_set_local_owned(env, "u64_checked_mul", make_builtin(builtin_u64_checked_mul));
    /* @api {"name": "u64_saturating_add", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_saturating_add of [a, b]`", "summary": "N9: u64 saturating add; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_saturating_add of [4, 2])"} */
    env_set_local_owned(env, "u64_saturating_add", make_builtin(builtin_u64_saturating_add));
    /* @api {"name": "u64_saturating_sub", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_saturating_sub of [a, b]`", "summary": "N9: u64 saturating sub; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_saturating_sub of [4, 2])"} */
    env_set_local_owned(env, "u64_saturating_sub", make_builtin(builtin_u64_saturating_sub));
    /* @api {"name": "u64_saturating_mul", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_saturating_mul of [a, b]`", "summary": "N9: u64 saturating mul; N5 then type range without masking; exact int result (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_saturating_mul of [4, 2])"} */
    env_set_local_owned(env, "u64_saturating_mul", make_builtin(builtin_u64_saturating_mul));
    /* @api {"name": "u64_compare", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_compare of [a, b]`", "summary": "N9: N5 int64 bit patterns; unsigned order gives int -1, 0 or 1 (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_compare of [5, 2])"} */
    env_set_local_owned(env, "u64_compare", make_builtin(builtin_u64_compare));
    /* @api {"name": "u64_div", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_div of [a, b]`", "summary": "N9: N5 int64 bit patterns; unsigned quotient as int64 bits; zero raises value (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_div of [5, 2])"} */
    env_set_local_owned(env, "u64_div", make_builtin(builtin_u64_div));
    /* @api {"name": "u64_rem", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_rem of [a, b]`", "summary": "N9: N5 int64 bit patterns; unsigned remainder as int64 bits; zero raises value (Rust std).", "args": "`[a, b]`", "returns": "num", "example": "print of (u64_rem of [5, 2])"} */
    env_set_local_owned(env, "u64_rem", make_builtin(builtin_u64_rem));
    /* @api {"name": "u64_to_string", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`u64_to_string of x`", "summary": "N9: N5 int64 bit pattern to unsigned decimal string (Rust std).", "args": "`x`", "returns": "str", "example": "print of (u64_to_string of 42)"} */
    env_set_local_owned(env, "u64_to_string", make_builtin(builtin_u64_to_string));
    /* @api {"name": "fround", "section": "width-arithmetic-n9-i8_wrapping_add", "signature": "`fround of x`", "summary": "N9: int converts to f64 first; f64 to f32 to f64, returning a float (see [Scalar Math](#scalar-math) for non-finite arguments and result traps).", "args": "`x`", "returns": "num", "example": "print of (fround of 0.5)"} */
    env_set_local_owned(env, "fround", make_builtin(builtin_fround));

    /* @api {"name": "print", "section": "type-system-print", "signature": "`print of value`", "summary": "Write a line to stdout and flush it. Raises `io` on a write or flush failure.", "args": "`value`", "returns": "null", "example": "print of (print of 42)"} */
    env_set_local_owned(env, "print", make_builtin(builtin_print));
    /* @api {"name": "eprint", "section": "type-system-print", "signature": "`eprint of value`", "summary": "Output value to stderr with newline. The rendering, the newline and the `null` result are `print`'s; the line goes to the already-open stderr stream and is flushed, and no pathname is opened (#1636). A failed write raises `io`, `eprint: stderr write failed: <reason>`. Each call is flushed, as `print` flushes stdout, so with `> log 2>&1` alternating `print`/`eprint` lines keep program order; text from `write` stays buffered until the next `print` or `flush of null`, so flush it before an `eprint` that must follow it. Lines from different threads are ordered only by the program's own synchronization. A line written while another thread is inside `try_parse`, `sandbox_run` or a `--json` parse, which suppress only their own front-end diagnostics, still reaches stderr. Like `print`, it is not recorded on the trace tape: replay runs it again. Not available inside `sandbox_run`.", "args": "`value`", "returns": "null", "example": "define example() as:\n    return eprint of \"Invalid input\""} */
    env_set_local_owned(env, "eprint", make_builtin(builtin_eprint));
    /* @api {"name": "ewrite", "section": "type-system-print", "signature": "`ewrite of value`", "summary": "Render as `write` does and flush the existing stderr stream without adding a newline. Returns `null`, raises `io` on failure and runs live during replay.", "args": "`value`", "returns": "null", "example": "define example() as:\n    return ewrite of \"Invalid input\""} */
    env_set_local_owned(env, "ewrite", make_builtin(builtin_ewrite));
    /* @api {"name": "write", "section": "file-i-o-load_file", "signature": "`write of value`", "summary": "Write to stdout without adding a newline or forcing a flush. Raises `io` on a detected write failure. Use `flush of null` to catch a deferred error in the program. If the CLI first detects it at shutdown, it prints one line on stderr and exits 1 unless the program requested an explicit exit status.", "args": "`value`", "returns": "null", "example": "print of (write of 42)"} */
    env_set_local_owned(env, "write", make_builtin(builtin_write));
    /* @api {"name": "flush", "section": "file-i-o-load_file", "signature": "`flush of null`", "summary": "Flush buffered stdout. Raises `io` if the flush fails.", "args": "`null`", "returns": "null", "example": "print of (flush of null)"} */
    env_set_local_owned(env, "flush", make_builtin(builtin_flush));
    /* @api {"name": "usleep", "section": "time-monotonic_ns", "signature": "`usleep of microseconds`", "summary": "Pause execution. The continuous duration rounds half away from zero; a result outside the C int range raises `value` (Q7 magnitude). Nonpositive durations return immediately.", "args": "`microseconds`", "returns": "null", "example": "print of (usleep of 0)"} */
    env_set_local_owned(env, "usleep", make_builtin(builtin_usleep));
    /* @api {"name": "monotonic_ns", "section": "time-monotonic_ns", "signature": "`monotonic_ns of null`", "summary": "Exact int64 nanoseconds from `CLOCK_MONOTONIC` (jump-free); raises `value` if the nanosecond count overflows int64.", "args": "`null`", "returns": "num", "example": "print of (monotonic_ns of null)"} */
    env_set_local_owned(env, "monotonic_ns", make_builtin(builtin_monotonic_ns));
    /* @api {"name": "monotonic_ms", "section": "time-monotonic_ns", "signature": "`monotonic_ms of null`", "summary": "Milliseconds from `CLOCK_MONOTONIC` as a float.", "args": "`null`", "returns": "num", "example": "print of (monotonic_ms of null)"} */
    env_set_local_owned(env, "monotonic_ms", make_builtin(builtin_monotonic_ms));
    /* @api {"name": "clock_unix", "section": "time-monotonic_ns", "signature": "`clock_unix of null`", "summary": "Seconds since the Unix epoch (float, wall clock, tape-captured for replay).", "args": "`null`", "returns": "num", "example": "print of (clock_unix of null)"} */
    env_set_local_owned(env, "clock_unix", make_builtin(builtin_clock_unix));
    /* @api {"name": "join", "section": "strings-str_lower", "signature": "`join of [list, sep]`", "summary": "Concatenate list elements with separator (C-backed, O(n)).", "args": "`[list, sep]`", "returns": "str", "example": "print of (join of [[\"a\", \"b\"], \",\"])"} */
    env_set_local_owned(env, "join", make_builtin(builtin_join));
    /* @api {"name": "text_builder_new", "section": "strings-str_lower", "signature": "`text_builder_new of null`", "summary": "Create a native growable text builder", "args": "`null`", "returns": "text_builder", "example": "print of (text_builder_new of null)"} */
    env_set_local_owned(env, "text_builder_new", make_builtin(builtin_text_builder_new));
    /* @api {"name": "text_builder_append", "section": "strings-str_lower", "signature": "`text_builder_append of [builder, value]`", "summary": "Append one value as text", "args": "`[builder, value]`", "returns": "text_builder", "example": "print of (text_builder_append of [text_builder_new of null, \"hello\"])"} */
    env_set_local_owned(env, "text_builder_append", make_builtin(builtin_text_builder_append));
    /* @api {"name": "text_builder_append_line", "section": "strings-str_lower", "signature": "`text_builder_append_line of [builder, value]`", "summary": "Append one value and a newline", "args": "`[builder, value]`", "returns": "text_builder", "example": "print of (text_builder_append_line of [text_builder_new of null, \"hello\"])"} */
    env_set_local_owned(env, "text_builder_append_line", make_builtin(builtin_text_builder_append_line));
    /* @api {"name": "text_builder_to_string", "section": "strings-str_lower", "signature": "`text_builder_to_string of builder`", "summary": "Render buffered text.", "args": "`builder`", "returns": "str", "example": "print of (text_builder_to_string of text_builder_new of null)"} */
    env_set_local_owned(env, "text_builder_to_string", make_builtin(builtin_text_builder_to_string));
    /* @api {"name": "bit_and", "section": "bitwise-bit_and", "signature": "`bit_and of [a, b]`", "summary": "Bitwise AND (prefer `a & b`)", "args": "`[a, b]`", "returns": "num", "example": "print of (bit_and of [2, 3])"} */
    env_set_local_owned(env, "bit_and", make_builtin(builtin_bit_and));
    /* @api {"name": "bit_or", "section": "bitwise-bit_and", "signature": "`bit_or of [a, b]`", "summary": "Bitwise OR (prefer `a \\| b`)", "args": "`[a, b]`", "returns": "num", "example": "print of (bit_or of [2, 3])"} */
    env_set_local_owned(env, "bit_or", make_builtin(builtin_bit_or));
    /* @api {"name": "bit_xor", "section": "bitwise-bit_and", "signature": "`bit_xor of [a, b]`", "summary": "Bitwise XOR (prefer `a ^ b`)", "args": "`[a, b]`", "returns": "num", "example": "print of (bit_xor of [2, 3])"} */
    env_set_local_owned(env, "bit_xor", make_builtin(builtin_bit_xor));
    /* @api {"name": "bit_not", "section": "bitwise-bit_and", "signature": "`bit_not of x`", "summary": "Bitwise NOT (prefer `~x`)", "args": "`x`", "returns": "num", "example": "print of (bit_not of 65)"} */
    env_set_local_owned(env, "bit_not", make_builtin(builtin_bit_not));
    /* @api {"name": "popcount", "section": "bitwise-bit_and", "signature": "`popcount of x`", "summary": "Number of set bits in the 64-bit two's-complement representation. The count for −1 is 64.", "args": "`x`", "returns": "num", "example": "print of (popcount of 65)"} */
    env_set_local_owned(env, "popcount", make_builtin(builtin_popcount));
    /* @api {"name": "ctz", "section": "bitwise-bit_and", "signature": "`ctz of x`", "summary": "Number of trailing zero bits. The count for zero is 64.", "args": "`x`", "returns": "num", "example": "print of (ctz of 65)"} */
    env_set_local_owned(env, "ctz", make_builtin(builtin_ctz));
    /* @api {"name": "clz", "section": "bitwise-bit_and", "signature": "`clz of x`", "summary": "Number of leading zero bits. The count for zero is 64.", "args": "`x`", "returns": "num", "example": "print of (clz of 65)"} */
    env_set_local_owned(env, "clz", make_builtin(builtin_clz));
    /* @api {"name": "bit_shl", "section": "bitwise-bit_and", "signature": "`bit_shl of [a, b]`", "summary": "Left shift (prefer `a << b`)", "args": "`[a, b]`", "returns": "num", "example": "print of (bit_shl of [2, 3])"} */
    env_set_local_owned(env, "bit_shl", make_builtin(builtin_bit_shift_left));
    /* @api {"name": "bit_shr", "section": "bitwise-bit_and", "signature": "`bit_shr of [a, b]`", "summary": "Unsigned right shift (prefer `a >> b`)", "args": "`[a, b]`", "returns": "num", "example": "print of (bit_shr of [2, 3])"} */
    env_set_local_owned(env, "bit_shr", make_builtin(builtin_bit_shift_right));
    /* @api {"name": "len", "section": "type-system-print", "signature": "`len of value`", "summary": "Exact int length of string, list, dict, buffer or text builder", "args": "`value`", "returns": "num", "example": "print of (len of \"Hello\")"} */
    env_set_local_owned(env, "len", make_builtin(builtin_len));
    /* @api {"name": "str", "section": "type-system-print", "signature": "`str of value`", "summary": "Convert to string representation", "args": "`value`", "returns": "str", "example": "print of (str of 42)"} */
    env_set_local_owned(env, "str", make_builtin(builtin_str));
    /* f-string conversion (#1322): unspellable in source, so never shadowed. */
    env_set_local_owned(env, EIGS_FSTR_CONV_NAME, make_builtin(builtin_str));
    /* @api {"name": "num", "section": "type-system-print", "signature": "`num of number_or_text`", "summary": "Numbers retain their kind. Strings must contain complete numeric-literal text (N10), with an optional sign and surrounding ASCII whitespace. Decimal integer text fitting int64 gives an int. A point/exponent or decimal overflow gives a float. Hex values below 2^64 give a two's-complement int64. Hex values of 2^64 or more (before applying the sign), partial/empty text, separators, 0b/0o, hex floats, inf and nan raise `value` in every `EIGS_STRICT` state. Every other kind raises `type_mismatch`.", "args": "`number_or_text`", "returns": "num", "example": "print of (num of \"42\")"} */
    env_set_local_owned(env, "num", make_builtin(builtin_num));
    /* @api {"name": "append", "section": "lists-append", "signature": "`append of [list, item]`", "summary": "Append item to list (mutates list)", "args": "`[list, item]`", "returns": "list", "example": "print of (append of [[1, 2], 1])"} */
    env_set_local_owned(env, "append", make_builtin(builtin_append));
    /* @api {"name": "report", "section": "observer-observe", "signature": "`report of variable`", "summary": "Report the observer classification of a named variable. Source uses the reserved form. The registry entry supports bytecode.", "args": "`variable`", "returns": "str", "example": "x is 42\nprint of (report of x)"} */
    env_set_local_owned(env, "report", make_builtin(builtin_report));
    /* @api {"name": "get_observer_thresholds", "section": "observer-observe", "signature": "`get_observer_thresholds of null`", "summary": "Return the floats `[dh_zero, dh_small, h_low]`.", "args": "`null`", "returns": "list", "example": "print of (get_observer_thresholds of null)"} */
    env_set_local_owned(env, "get_observer_thresholds", make_builtin(builtin_get_observer_thresholds));
    /* @api {"name": "assert", "section": "type-system-print", "signature": "`assert of condition` or `assert of [condition, optional message]`", "summary": "Read the condition by truthiness, as `if` does. A bare condition and a one-item or two-item argument list are accepted; the message may be any value and is shown as text (N6); an empty list raises `type_mismatch`. Otherwise raise catchable error `\"ASSERT FAIL: <msg>\"` if the condition is false.", "args": "`condition`", "returns": "bool", "example": "print of (assert of 1 == 1)"} */
    env_set_local_owned(env, "assert", make_builtin(builtin_assert));
    /* @api {"name": "exit", "section": "type-system-print", "signature": "`exit of N`", "summary": "Terminate the program with a numeric code `N`, or a one-number list. `null`, `[]` and `([])` default to 0. Other types raise catchable `type_mismatch` before any exit request in every `EIGS_STRICT` state. A surplus list raises `type_mismatch` in every `EIGS_STRICT` state. **Uncatchable** — a `try`/`catch` does not intercept it — and unwinds through normal teardown, so it is leak-clean even with live closures. Code after it does not run. The request is scoped to the evaluating thread and cleared at each host eval entry, so under the embedding API a script that calls `exit` does not disable `try`/`catch` for the host's *next* eval (#739). A supplied numeric code follows N5, then the C int range; invalid codes raise catchably before requesting exit.", "args": "`N`", "returns": "no normal return", "example": "define example() as:\n    return exit of 1"} */
    env_set_local_owned(env, "exit", make_builtin(builtin_exit));
    /* @api {"name": "set_exit_code", "section": "type-system-print", "signature": "`set_exit_code of N`", "summary": "Set the status (integer 0..255) used when the process ends gracefully, without ending it. The last call wins. Explicit `exit` and runtime failures retain their own status. Integral floats are accepted; fractions raise `value` (N5).", "args": "`N`", "returns": "null", "example": "print of (set_exit_code of 0)"} */
    env_set_local_owned(env, "set_exit_code", make_builtin(builtin_set_exit_code));
    /* @api {"name": "throw", "section": "type-system-print", "signature": "`throw of message`", "summary": "Raise catchable error. The documented operation can report `THROWN`.", "args": "`message`", "returns": "no normal return", "example": "try:\n    throw of \"bad input\"\ncatch err:\n    print of err"} */
    env_set_local_owned(env, "throw", make_builtin(builtin_throw));
    /* @api {"name": "keys", "section": "dictionaries-keys", "signature": "`keys of dict`", "summary": "List of keys", "args": "`dict`", "returns": "list", "example": "print of (keys of {\"a\": 1})"} */
    env_set_local_owned(env, "keys", make_builtin(builtin_keys));
    /* @api {"name": "values", "section": "dictionaries-keys", "signature": "`values of dict`", "summary": "List of values", "args": "`dict`", "returns": "list", "example": "print of (values of {\"a\": 1})"} */
    env_set_local_owned(env, "values", make_builtin(builtin_values));
    /* @api {"name": "has_key", "section": "dictionaries-keys", "signature": "`has_key of [dict, \"key\"]`", "summary": "`true` or `false`.", "args": "`[dict, \"key\"]`", "returns": "bool", "example": "print of (has_key of [{\"a\": 1}, \"a\"])"} */
    env_set_local_owned(env, "has_key", make_builtin(builtin_has_key));
    /* @api {"name": "dict_set", "section": "dictionaries-keys", "signature": "`dict_set of [dict, \"key\", value]`", "summary": "Set key in dict (mutates), return dict. A non-string key raises `type_mismatch`, just like indexed dictionary assignment.", "args": "`[dict, \"key\", value]`", "returns": "dict", "example": "print of (dict_set of [{}, \"a\", 1])"} */
    env_set_local_owned(env, "dict_set", make_builtin(builtin_dict_set));
    /* @api {"name": "dict_remove", "section": "dictionaries-keys", "signature": "`dict_remove of [dict, \"key\"]`", "summary": "Remove key from dict (mutates), return dict. A non-string key raises `type_mismatch`, just like indexed dictionary assignment. An absent string key returns the dictionary unchanged.", "args": "`[dict, \"key\"]`", "returns": "dict", "example": "print of (dict_remove of [{\"a\": 1}, \"a\"])"} */
    env_set_local_owned(env, "dict_remove", make_builtin(builtin_dict_remove));
    /* @api {"name": "observe", "section": "observer-observe", "signature": "`observe of value`", "summary": "Return `[band, where, why, previous why]`: numeric value/displacements, non-numeric entropy/dH", "args": "`value`", "returns": "list", "example": "print of (observe of 42)"} */
    env_set_local_owned(env, "observe", make_builtin(builtin_observe));
    /* @api {"name": "classify", "section": "observer-observe", "signature": "`classify of t` or `classify of [t, \"entropy\"]`", "summary": "Classify a trajectory snapshot (from `trajectory of x`, #421): value-channel label by default; `\"entropy\"` selects a non-numeric entropy snapshot and raises `value` on a numeric snapshot. A non-snapshot raises `type_mismatch`", "args": "`t`", "returns": "str", "example": "x is 1\nx is 2\nprint of (classify of (trajectory of x))"} */
    env_set_local_owned(env, "classify", make_builtin(builtin_classify));
    /* @api {"name": "same_object", "section": "type-system-print", "signature": "`same_object of [left, right]`", "summary": "Compare objects by identity and scalars by value.", "args": "`[left, right]`", "returns": "bool", "example": "print of (same_object of [[], []])"} */
    env_set_local_owned(env, "same_object", make_builtin(builtin_same_object));
    /* @api {"name": "identity_key", "section": "type-system-print", "signature": "`identity_key of object`", "summary": "Return a replay-stable key assigned on first request in this runtime.", "args": "`object`", "returns": "str", "example": "print of (identity_key of {})"} */
    env_set_local_owned(env, "identity_key", make_builtin(builtin_identity_key));
    /* @api {"name": "weak_ref", "section": "type-system-print", "signature": "`weak_ref of object`", "summary": "Observe a container or user function without keeping it alive.", "args": "`object`", "returns": "weak", "example": "print of (weak_ref of {})"} */
    env_set_local_owned(env, "weak_ref", make_builtin(builtin_weak_ref));
    /* @api {"name": "weak_get", "section": "type-system-print", "signature": "`weak_get of handle`", "summary": "Return the live target or null, collecting cycles if needed.", "args": "`handle`", "returns": "object or null", "example": "print of (weak_get of (weak_ref of {}))"} */
    env_set_local_owned(env, "weak_get", make_builtin(builtin_weak_get));
    /* @api {"name": "type", "section": "type-system-print", "signature": "`type of value`", "summary": "Return type name: \"num\", \"bool\", \"str\", \"list\", \"dict\", \"buffer\", \"text_builder\", \"weak\", \"fn\", \"builtin\", \"null\" (the null value; the type label matches the literal)", "args": "`value`", "returns": "str", "example": "print of (type of \"Hello\")"} */
    env_set_local_owned(env, "type", make_builtin(builtin_type));
    /* @api {"name": "num_type", "section": "type-system-print", "signature": "`num_type of value`", "summary": "Return \"int\" for an int64, \"float\" for a binary64, or `null` for any other value. Both numeric kinds still have `type of` \"num\" (#1758 N7).", "args": "`value`", "returns": "str", "example": "print of (num_type of 0.5)"} */
    env_set_local_owned(env, "num_type", make_builtin(builtin_num_type));
    /* @api {"name": "math_flags", "section": "runtime-status-and-control-math_flags", "signature": "`math_flags of null`", "summary": "Return sticky `overflow`, `invalid`, and `underflow` numeric-status booleans.", "args": "`null`", "returns": "dict", "example": "print of (math_flags of null)"} */
    env_set_local_owned(env, "math_flags", make_builtin(builtin_math_flags));            /* #865 */
    /* @api {"name": "json_encode", "section": "json-json_encode", "signature": "`json_encode of value`", "summary": "Serialize value to JSON string. Malformed UTF-8 in a string value or object key raises `value`. Raises on a value nested deeper than 200 levels — which includes any **cyclic** value (`dict_set of [d, \"self\", d]`, `append of [a, a]`), since a cycle has no depth. Catchable.", "args": "`value`", "returns": "str", "example": "print of (json_encode of {\"a\": 1})"} */
    env_set_local_owned(env, "json_encode", make_builtin(builtin_json_encode));
    /* @api {"name": "json_decode", "section": "json-json_encode", "signature": "`json_decode of s`", "summary": "Parse JSON string to value. Integer text fitting int64 decodes exactly as int; decimal overflow, a point or exponent produces float (N14). Uses the same 200-level nesting limit as `json_encode`. `\\uXXXX` surrogate pairs are combined into one code point; unpaired surrogates, NUL in keys, and malformed `\\u` escapes raise. The documented operation can report `value`.", "args": "`s`", "returns": "value", "example": "print of (json_decode of \"[1, 2]\")"} */
    env_set_local_owned(env, "json_decode", make_builtin(builtin_json_decode));
    /* @api {"name": "coalesce", "section": "type-system-print", "signature": "`coalesce of [value, default]`", "summary": "Return value unless null, else default", "args": "`[value, default]`", "returns": "value", "example": "print of (coalesce of [null, \"unknown\"])"} */
    env_set_local_owned(env, "coalesce", make_builtin(builtin_coalesce));
    /* @api {"name": "json_build", "section": "json-json_encode", "signature": "`json_build of [k1, v1, k2, v2, ...]`", "summary": "Build JSON object from key-value pairs. `json_build of null` is `{}`.", "args": "`[k1, v1, k2, v2, ...]`", "returns": "str", "example": "print of (json_build of [\"a\", 1])"} */
    env_set_local_owned(env, "json_build", make_builtin(builtin_json_build));
    /* @api {"name": "json_path", "section": "json-json_encode", "signature": "`json_path of [json string, path string]`", "summary": "Extract nested values as text, with exact int64 digits (N14). A document that `json_decode` rejects raises a catchable `value` error naming the position in every `EIGS_STRICT` state. Missing paths and JSON null return null.", "args": "`[json string, path string]`", "returns": "value", "example": "print of (json_path of [\"[1]\", \"[0]\"])"} */
    env_set_local_owned(env, "json_path", make_builtin(builtin_json_path));
    /* @api {"name": "str_lower", "section": "strings-str_lower", "signature": "`str_lower of s`", "summary": "Convert ASCII A–Z to lowercase. Other bytes pass through. Unicode case mapping belongs in a package.", "args": "`s`", "returns": "str", "example": "print of (str_lower of \"Hello\")"} */
    env_set_local_owned(env, "str_lower", make_builtin(builtin_str_lower));
    /* @api {"name": "str_upper", "section": "strings-str_lower", "signature": "`str_upper of s`", "summary": "Convert ASCII a–z to uppercase. Other bytes pass through. Unicode case mapping belongs in a package.", "args": "`s`", "returns": "str", "example": "print of (str_upper of \"Hello\")"} */
    env_set_local_owned(env, "str_upper", make_builtin(builtin_str_upper));
    /* @api {"name": "char_at", "section": "strings-str_lower", "signature": "`char_at of [s, index]`", "summary": "Single character at index as string (\"\" if out of range); negative indices count from the end, like `[]`. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`[s, index]`", "returns": "str", "example": "print of (char_at of [\"Hello\", 1])"} */
    env_set_local_owned(env, "char_at", make_builtin(builtin_char_at));
    /* @api {"name": "ends_with", "section": "strings-str_lower", "signature": "`ends_with of [s, suffix]`", "summary": "`true` if s ends with suffix, else `false`.", "args": "`[s, suffix]`", "returns": "bool", "example": "print of (ends_with of [\"abc\", \"ab\"])"} */
    env_set_local_owned(env, "ends_with", make_builtin(builtin_ends_with));
    /* @api {"name": "index_of", "section": "strings-str_lower", "signature": "`index_of of [haystack, needle, start=0]`", "summary": "First absolute byte index at or after start, or -1. Negative starts clamp to zero. An empty needle matches through the end. Integral floats are accepted.", "args": "`[haystack, needle, start=0]`", "returns": "num", "example": "print of (index_of of [\"abc\", \"ab\"])"} */
    env_set_local_owned(env, "index_of", make_builtin(builtin_index_of));
    /* @api {"name": "sin", "section": "scalar-math-abs", "signature": "`sin of x`", "summary": "Sine (radians). Numeric inputs convert to float; numeric results are floats.", "args": "`x`", "returns": "num", "example": "print of (sin of 0.5)"} */
    env_set_local_owned(env, "sin", make_builtin(builtin_sin));
    /* @api {"name": "cos", "section": "scalar-math-abs", "signature": "`cos of x`", "summary": "Cosine (radians). Numeric inputs convert to float; numeric results are floats.", "args": "`x`", "returns": "num", "example": "print of (cos of 0.5)"} */
    env_set_local_owned(env, "cos", make_builtin(builtin_cos));
    /* @api {"name": "tan", "section": "scalar-math-abs", "signature": "`tan of x`", "summary": "Tangent (radians). Numeric inputs convert to float; numeric results are floats.", "args": "`x`", "returns": "num", "example": "print of (tan of 0.5)"} */
    env_set_local_owned(env, "tan", make_builtin(builtin_tan));
    /* @api {"name": "asin", "section": "scalar-math-abs", "signature": "`asin of x`", "summary": "Inverse sine; input outside [-1, 1] gives NaN by default and raises `value` under `EIGS_STRICT=1`. Numeric inputs convert to float; numeric results are floats.", "args": "`x`", "returns": "num", "example": "print of (asin of 0.5)"} */
    env_set_local_owned(env, "asin", make_builtin(builtin_asin));
    /* @api {"name": "acos", "section": "scalar-math-abs", "signature": "`acos of x`", "summary": "Inverse cosine; input outside [-1, 1] gives NaN by default and raises `value` under `EIGS_STRICT=1`. Numeric inputs convert to float; numeric results are floats.", "args": "`x`", "returns": "num", "example": "print of (acos of 0.5)"} */
    env_set_local_owned(env, "acos", make_builtin(builtin_acos));
    /* @api {"name": "atan", "section": "scalar-math-abs", "signature": "`atan of x`", "summary": "Inverse tangent. Numeric inputs convert to float; numeric results are floats.", "args": "`x`", "returns": "num", "example": "print of (atan of 0.5)"} */
    env_set_local_owned(env, "atan", make_builtin(builtin_atan));
    /* @api {"name": "atan2", "section": "scalar-math-abs", "signature": "`atan2 of [y, x]`", "summary": "Two-argument inverse tangent. Numeric inputs convert to float; numeric results are floats.", "args": "`[y, x]`", "returns": "num", "example": "print of (atan2 of [2, 3])"} */
    env_set_local_owned(env, "atan2", make_builtin(builtin_atan2));
    /* @api {"name": "to_int", "section": "scalar-math-abs", "signature": "`to_int of x`", "summary": "An int or whole float in int64 range becomes that exact int. Other numbers (including infinity and NaN) raise `value` in every mode. Other types raise `type_mismatch`. Use `num` first for text.", "args": "`x`", "returns": "num", "example": "print of (to_int of 2.0)"} */
    env_set_local_owned(env, "to_int", make_builtin(builtin_to_int));
    /* @api {"name": "floor", "section": "scalar-math-abs", "signature": "`floor of x`", "summary": "Round down; int inputs remain exact. A float result fitting int64 becomes an int; otherwise it remains float.", "args": "`x`", "returns": "num", "example": "print of (floor of 0.5)"} */
    env_set_local_owned(env, "floor", make_builtin(builtin_floor));
    /* @api {"name": "ceil", "section": "scalar-math-abs", "signature": "`ceil of x`", "summary": "Round up; int inputs remain exact. A float result fitting int64 becomes an int; otherwise it remains float.", "args": "`x`", "returns": "num", "example": "print of (ceil of 0.5)"} */
    env_set_local_owned(env, "ceil", make_builtin(builtin_ceil));
    /* @api {"name": "round", "section": "scalar-math-abs", "signature": "`round of x`", "summary": "Round half away from zero; int inputs remain exact. A float result fitting int64 becomes an int; otherwise it remains float.", "args": "`x`", "returns": "num", "example": "print of (round of 0.5)"} */
    env_set_local_owned(env, "round", make_builtin(builtin_round));
    /* @api {"name": "abs", "section": "scalar-math-abs", "signature": "`abs of x`", "summary": "Absolute value, preserving int or float kind. `abs` of INT64_MIN raises `value` because its positive magnitude does not fit in int64 (#1758 N4b).", "args": "`x`", "returns": "num", "example": "print of (abs of 0.5)"} */
    env_set_local_owned(env, "abs", make_builtin(builtin_abs));
    /* @api {"name": "min", "section": "scalar-math-abs", "signature": "`min of [n1, n2, ...]` or `min of buffer`", "summary": "Return the winning number with its int/float kind. A buffer yields a float. Mixed-kind comparisons are exact. NaN propagates in any position. For zero ties, `-0.0` precedes the equivalent class `{0, 0.0}`. The first ordering-equivalent argument wins (R22-1). A non-number element raises an error naming its index and type. Empty input raises `value`, naming the builtin, in both call forms and every `EIGS_STRICT` state (R1.6b-D2).", "args": "`[n1, n2, ...]` or `buffer`", "returns": "element", "example": "print of (min of (buf_from_list of [1, 5, -7]))"} */
    env_set_local_owned(env, "min", make_builtin(builtin_min));
    /* @api {"name": "max", "section": "scalar-math-abs", "signature": "`max of [n1, n2, ...]` or `max of buffer`", "summary": "Return the winning number with its int/float kind. A buffer yields a float. Mixed-kind comparisons are exact. NaN propagates in any position. For zero ties, `-0.0` precedes the equivalent class `{0, 0.0}`. The first ordering-equivalent argument wins (R22-1). A non-number element raises an error naming its index and type. Empty input raises `value`, naming the builtin, in both call forms and every `EIGS_STRICT` state (R1.6b-D2).", "args": "`[n1, n2, ...]` or `buffer`", "returns": "element", "example": "print of (max of (buf_from_list of [1, 5, -7]))"} */
    env_set_local_owned(env, "max", make_builtin(builtin_max));
    /* @api {"name": "pi", "section": "scalar-math-abs", "signature": "`pi of null`", "summary": "The constant &pi; as a float (3.14159265...).", "args": "`null`", "returns": "num", "example": "print of (pi of null)"} */
    env_set_local_owned(env, "pi", make_builtin(builtin_pi));
    /* @api {"name": "random", "section": "random-random", "signature": "`random of null`", "summary": "Random float in [0, 1).", "args": "`null`", "returns": "num", "example": "print of (random of null)"} */
    env_set_local_owned(env, "random", make_builtin(builtin_random));
    /* @api {"name": "random_int", "section": "random-random", "signature": "`random_int of [lo, hi]`", "summary": "Random int in [lo, hi] inclusive. Bounds follow N5: integral floats convert; fractions and out-of-int64 values raise `value`. The existing span limit is 2^31; a larger span raises `value`.", "args": "`[lo, hi]`", "returns": "num", "example": "print of (random_int of [2, 3])"} */
    env_set_local_owned(env, "random_int", make_builtin(builtin_random_int));
    /* @api {"name": "seed_random", "section": "random-random", "signature": "`seed_random of n`", "summary": "Seed the RNG from an exact int64 (N5); fractional floats raise. Every one of the seed's 64 bits can change the 48-bit generator state and therefore the stream, but the mapping cannot be injective: distinct int64 seeds are not promised distinct streams. Seeds from 0 through 2^32-1 retain their historical stream byte for byte; negative seeds and seeds at or above 2^32 use the new full-width mapping. `random` is not cryptographic. The `eigenscript` CLI reads `EIGS_SEED_RANDOM=<integer>` at startup and seeds the shared stream with it before the program runs, which makes it predictable for the whole process (for differential testing and reproduction); an unset or empty value does nothing. A nonempty value is accepted when `strtoll` parses the entire value as a representable decimal int64; leading whitespace and a sign (such as `+7`) are accepted, but trailing characters and out-of-range values are startup errors (exit 2). This environment variable is CLI-only: embedders call `seed_random`. Under `EIGS_TRACE` seeded draws are recorded; under `EIGS_REPLAY` recorded values are served and this knob is irrelevant.", "args": "`n`", "returns": "bool", "example": "print of (seed_random of 42)"} */
    env_set_local_owned(env, "seed_random", make_builtin(builtin_seed_random));
    /* @api {"name": "args", "section": "command-line-arguments-args", "signature": "`args of null`", "summary": "List of arguments after the script name", "args": "`null`", "returns": "list", "example": "print of (args of null)"} */
    env_set_local_owned(env, "args", make_builtin(builtin_args));
    /* @api {"name": "path_join", "section": "path-manipulation-path_join", "signature": "`path_join of [a, b]`", "summary": "Join two path segments with `/`.", "args": "`[a, b]`", "returns": "str", "example": "print of (path_join of [\"src\", \"main.eigs\"])"} */
    env_set_local_owned(env, "path_join", make_builtin(builtin_path_join));
    /* @api {"name": "path_dir", "section": "path-manipulation-path_join", "signature": "`path_dir of path`", "summary": "Directory portion (\"a/b/c\" → \"a/b\").", "args": "`path`", "returns": "str", "example": "print of (path_dir of \"src/main.eigs\")"} */
    env_set_local_owned(env, "path_dir", make_builtin(builtin_path_dir));
    /* @api {"name": "path_base", "section": "path-manipulation-path_join", "signature": "`path_base of path`", "summary": "Filename portion (\"a/b/c.txt\" → \"c.txt\").", "args": "`path`", "returns": "str", "example": "print of (path_base of \"src/main.eigs\")"} */
    env_set_local_owned(env, "path_base", make_builtin(builtin_path_base));
    /* @api {"name": "path_ext", "section": "path-manipulation-path_join", "signature": "`path_ext of path`", "summary": "Extension including dot (\".eigs\"), or \"\".", "args": "`path`", "returns": "str", "example": "print of (path_ext of \"src/main.eigs\")"} */
    env_set_local_owned(env, "path_ext", make_builtin(builtin_path_ext));
    /* @api {"name": "contains", "section": "strings-str_lower", "signature": "`contains of [haystack, needle]`", "summary": "`true` if haystack contains needle, else `false`.", "args": "`[haystack, needle]`", "returns": "bool", "example": "print of (contains of [\"abc\", \"ab\"])"} */
    env_set_local_owned(env, "contains", make_builtin(builtin_contains));
    /* @api {"name": "starts_with", "section": "strings-str_lower", "signature": "`starts_with of [s, prefix]`", "summary": "`true` if s starts with prefix, else `false`.", "args": "`[s, prefix]`", "returns": "bool", "example": "print of (starts_with of [\"abc\", \"ab\"])"} */
    env_set_local_owned(env, "starts_with", make_builtin(builtin_starts_with));
    /* @api {"name": "split", "section": "strings-str_lower", "signature": "`split of [s, delim]` or `split of s`", "summary": "Split string by delimiter into list; `split of s` splits on a single space. A non-string subject or delimiter raises `type_mismatch`.", "args": "`[s, delim]`", "returns": "list", "example": "print of (split of [\"a,b\", \",\"])"} */
    env_set_local_owned(env, "split", make_builtin(builtin_split));
    /* @api {"name": "scan_ints", "section": "strings-str_lower", "signature": "`scan_ints of string` or `scan_ints of [string, string comment_marker]`", "summary": "Whitespace-delimited signed integer tokens of `s` as exact int64 values; tokens that are not integers are skipped, and so is a line whose first non-whitespace character is the first byte of a non-empty `comment_marker`. An integer token outside int64 raises `value` naming it.", "args": "`string`", "returns": "list", "example": "print of (scan_ints of \"10 20\")"} */
    env_set_local_owned(env, "scan_ints", make_builtin(builtin_scan_ints));
    /* @api {"name": "scan_int_tokens", "section": "strings-str_lower", "signature": "`scan_int_tokens of string` or `scan_int_tokens of [string, string comment_marker]`", "summary": "Token rows `[text, line, col, start, end, is_int, value]`; all numeric fields are ints. Integer text beyond int64 raises `value` naming the token (C3).", "args": "`string`", "returns": "list", "example": "print of (scan_int_tokens of \"10 20\")"} */
    env_set_local_owned(env, "scan_int_tokens", make_builtin(builtin_scan_int_tokens));
    /* @api {"name": "trim", "section": "strings-str_lower", "signature": "`trim of s`", "summary": "Strip leading/trailing ASCII whitespace: space, tab, newline, carriage return, vertical tab and form feed. Interior whitespace and other bytes are preserved.", "args": "`s`", "returns": "str", "example": "print of (trim of \"Hello\")"} */
    env_set_local_owned(env, "trim", make_builtin(builtin_trim));
    /* @api {"name": "str_replace", "section": "strings-str_lower", "signature": "`str_replace of [s, old, new]`", "summary": "Replace all occurrences of old with new.", "args": "`[s, old, new]`", "returns": "str", "example": "print of (str_replace of [\"abc\", \"a\", \"x\"])"} */
    env_set_local_owned(env, "str_replace", make_builtin(builtin_str_replace));
    /* @api {"name": "env_get", "section": "file-i-o-load_file", "signature": "`env_get of \"VAR_NAME\"`", "summary": "Get environment variable (null if unset, empty string if set empty).", "args": "`\"VAR_NAME\"`", "returns": "string or null", "example": "print of (env_get of \"LANG\")"} */
    env_set_local_owned(env, "env_get", make_builtin(builtin_env_get));

    /* ---- Tensor / math stdlib (always available) ---- */
    /* @api {"name": "dot", "section": "buffers-byte_buffer", "signature": "`dot of [a, b]`", "summary": "IEEE arithmetic applies to cells, including NaN propagation. Dot product of float buffers, returning a float; summation association is unspecified. IEEE values are accepted.", "args": "`[a, b]`", "returns": "num", "example": "print of (dot of [buffer of 2, buffer of 2])"} */
    env_set_local_owned(env, "dot", make_builtin(builtin_dot));
    /* @api {"name": "matmul", "section": "linear-algebra-matmul", "signature": "`matmul of [a, b]`", "summary": "Matrix multiplication. Two shaped buffers multiply on the flat data and give a buffer; a 1-D left operand gives a 1-D result. Mixed list/buffer operands give a list. Non-finite elements take part in IEEE products and sums (`inf * 0` and an accumulation reaching `inf - inf` give NaN), in the same tiled kernel order with no fused multiply-add. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises a catchable `value` error naming `matmul` on a non-finite result (#971, #2444, R2.2). Kernels may retain raw non-finite values in buffer storage. Indexing and iteration, like `get_at`, refuse stored NaN and infinity with `value` in every `EIGS_STRICT` state (N13). Under `EIGS_STRICT=1` a NaN keeps the first-NaN diagnostic and INVALID flag; the interpreter, JIT and leaf fallback agree on the error source line. A product or copied operand over the cap raises `limit`.", "args": "`[a, b]`", "returns": "list or buffer", "example": "print of (matmul of [[[1]], [[2]]])"} */
    env_set_local_owned(env, "matmul", make_builtin(builtin_tensor_matmul));
    /* @api {"name": "matmul_at", "section": "linear-algebra-matmul", "signature": "`matmul_at of [a, b]`", "summary": "`aᵀ·b` without materialising the transpose: `a` is `(m × k)`, `b` is `(m × n)`, result `(k × n)` — the weight gradient `dW = Xᵀ·dY` of a linear layer. Buffers and nested lists; byte-identical to `matmul` of the explicitly transposed operand (same tiled kernel order, no fused multiply-add). Two 1-D operands give their `(k × n)` outer product. Non-finite elements take part in IEEE products and sums (`inf * 0` gives NaN). With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `arithmetic` on a non-finite result. Shape and type errors follow `matmul` (#973, #2444). A product or copied operand over the cap raises `limit`.", "args": "`[a, b]`", "returns": "list or buffer", "example": "print of (matmul_at of [[[1]], [[2]]])"} */
    env_set_local_owned(env, "matmul_at", make_builtin(builtin_tensor_matmul_at));
    /* @api {"name": "matmul_bt", "section": "linear-algebra-matmul", "signature": "`matmul_bt of [a, b]`", "summary": "`a·bᵀ`: `a` is `(m × k)`, `b` is `(n × k)`, result `(m × n)` — the input gradient `dX = dY·Wᵀ`. A 1-D left operand is a row vector and yields a 1-D result, as for `matmul`. Non-finite elements take part in IEEE products and sums (`inf * 0` gives NaN), in the same tiled kernel order with no fused multiply-add. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `arithmetic` on a non-finite result (#973, #2444). A product or copied operand over the cap raises `limit`.", "args": "`[a, b]`", "returns": "list or buffer", "example": "print of (matmul_bt of [[[1]], [[2]]])"} */
    env_set_local_owned(env, "matmul_bt", make_builtin(builtin_tensor_matmul_bt));
    /* @api {"name": "scatter_add", "section": "linear-algebra-matmul", "signature": "`scatter_add of [dst, indices, values]`", "summary": "IEEE arithmetic applies to cells, including NaN propagation. N5 exact indices (fractions raise `value`). The gradient of `gather`, accumulated **in place** into the buffer `dst` (returned). A shaped `[rows × cols]` dst does `dst[i][indices[i]] += values[i]` per row; a 1-D dst does the flat `dst[indices[j]] += values[j]`. `values` is a buffer, a list of numbers, or one number broadcast to every index; repeats accumulate. Lengths must line up exactly — a non-scalar `values` shorter or longer than `indices`, or a per-row `dst` whose row count differs from the index count, raises `value` rather than truncating (a dropped gradient entry is a silent wrong number). Every index is validated **before** anything is written, so a raise (`index_range`, `value`, or `type_mismatch` for a non-buffer dst / non-numeric index or value) leaves `dst` untouched (#973)", "args": "`[dst, indices, values]`", "returns": "buffer", "example": "print of (scatter_add of [buffer of 2, [1], [2.0]])"} */
    env_set_local_owned(env, "scatter_add", make_builtin(builtin_tensor_scatter_add));
    /* @api {"name": "add", "section": "arithmetic-add", "signature": "`add of [a, b]`", "summary": "Element-wise addition; two int scalar or list elements produce an exact int, raising `value` on int64 overflow. Buffer arithmetic stays float. Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`.", "args": "`[a, b]`", "returns": "number, list or buffer", "example": "print of (add of [[2, 4], [1, 2]])"} */
    env_set_local_owned(env, "add", make_builtin(builtin_tensor_add));
    /* @api {"name": "subtract", "section": "arithmetic-add", "signature": "`subtract of [a, b]`", "summary": "Element-wise subtraction; two int scalar or list elements produce an exact int, raising `value` on int64 overflow. Buffer arithmetic stays float. Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`.", "args": "`[a, b]`", "returns": "number, list or buffer", "example": "print of (subtract of [[2, 4], [1, 2]])"} */
    env_set_local_owned(env, "subtract", make_builtin(builtin_tensor_subtract));
    /* @api {"name": "multiply", "section": "arithmetic-add", "signature": "`multiply of [a, b]`", "summary": "Element-wise multiplication; two int scalar or list elements produce an exact int, raising `value` on int64 overflow. Buffer arithmetic stays float. Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`.", "args": "`[a, b]`", "returns": "number, list or buffer", "example": "print of (multiply of [[2, 4], [1, 2]])"} */
    env_set_local_owned(env, "multiply", make_builtin(builtin_tensor_multiply));
    /* @api {"name": "divide", "section": "arithmetic-add", "signature": "`divide of [a, b]`", "summary": "Element-wise IEEE division; a zero denominator gives signed infinity for a nonzero numerator and NaN for zero. `EIGS_STRICT=1` raises `divide: division by zero`; overflow gives infinity by default (#971, R2.2). Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`.", "args": "`[a, b]`", "returns": "number, list or buffer", "example": "print of (divide of [[2, 4], [1, 2]])"} */
    env_set_local_owned(env, "divide", make_builtin(builtin_tensor_divide));
    /* @api {"name": "pow", "section": "arithmetic-add", "signature": "`pow of [base, exp]`", "summary": "Element-wise exponentiation; overflow gives infinity. A negative base with a fractional exponent gives NaN and sets `math_flags.invalid`; `EIGS_STRICT=1` raises a `value` error naming `pow` (#971, R2.2). Broadcasting or truncating two buffers raises `limit` if the result exceeds the cap. A list result nested too deeply raises `value`.", "args": "`[base, exp]`", "returns": "number, list or buffer", "example": "print of (pow of [2, 3])"} */
    env_set_local_owned(env, "pow", make_builtin(builtin_tensor_pow));
    /* @api {"name": "sqrt", "section": "functions-sqrt", "signature": "`sqrt of t`", "summary": "Element-wise square root; negative input returns NaN and sets `math_flags.invalid` (`EIGS_STRICT=1` raises `value`). Lists nested too deeply raise `value`.", "args": "`t`", "returns": "number, list or buffer", "example": "print of (sqrt of 0.5)"} */
    env_set_local_owned(env, "sqrt", make_builtin(builtin_tensor_sqrt));
    /* @api {"name": "exp", "section": "functions-sqrt", "signature": "`exp of t`", "summary": "Element-wise e^x; overflow gives infinity by default and raises `value` under `EIGS_STRICT=1`. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "number, list or buffer", "example": "print of (exp of 0.5)"} */
    env_set_local_owned(env, "exp", make_builtin(builtin_tensor_exp));
    /* @api {"name": "log", "section": "functions-sqrt", "signature": "`log of t`", "summary": "Element-wise natural log. Positive input, however small, is exact (`log of 1e-15` = -34.538…); zero gives `-inf` and sets `overflow`; negative input gives NaN and sets `invalid`. `EIGS_STRICT=1` traps non-finite results (#865, #1041, R2.2). Lists nested too deeply raise `value`.", "args": "`t`", "returns": "number, list or buffer", "example": "print of (log of 0.5)"} */
    env_set_local_owned(env, "log", make_builtin(builtin_tensor_log));
    /* @api {"name": "expm1", "section": "functions-sqrt", "signature": "`expm1 of t`", "summary": "Element-wise exp(x)-1 via C libm, accurate near zero. Preserves signed zero and tiny inputs; -infinity gives -1.0. Overflow gives infinity by default and raises `value` under `EIGS_STRICT=1`. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "number, list or buffer", "example": "print of (expm1 of 0.5)"} */
    env_set_local_owned(env, "expm1", make_builtin(builtin_tensor_expm1));
    /* @api {"name": "log1p", "section": "functions-sqrt", "signature": "`log1p of t`", "summary": "Element-wise ln(1+x) via C libm, accurate near zero. Preserves signed zero and tiny inputs. -1 gives -infinity and sets `overflow`; input below -1 gives NaN and sets `invalid`. `EIGS_STRICT=1` raises `value` for input <= -1 and for non-finite results. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "number, list or buffer", "example": "print of (log1p of 0.5)"} */
    env_set_local_owned(env, "log1p", make_builtin(builtin_tensor_log1p));
    /* @api {"name": "log2", "section": "functions-sqrt", "signature": "`log2 of t`", "summary": "Element-wise base-2 logarithm via libm. Accepts a number, list or buffer. Zero, negative input and strict mode follow `log`. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "number, list or buffer", "example": "print of (log2 of 0.5)"} */
    env_set_local_owned(env, "log2", make_builtin(builtin_tensor_log2));
    /* @api {"name": "log10", "section": "functions-sqrt", "signature": "`log10 of t`", "summary": "Element-wise base-10 logarithm via libm. Accepts a number, list or buffer. Zero, negative input and strict mode follow `log`. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "number, list or buffer", "example": "print of (log10 of 0.5)"} */
    env_set_local_owned(env, "log10", make_builtin(builtin_tensor_log10));
    /* @api {"name": "negative", "section": "arithmetic-add", "signature": "`negative of t`", "summary": "Element-wise negation; scalar and list ints remain exact ints, raising `value` at INT64_MIN. Float and buffer elements remain floats. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "list or buffer", "example": "print of (negative of [-1, 1])"} */
    env_set_local_owned(env, "negative", make_builtin(builtin_tensor_negative));
    /* @api {"name": "softmax", "section": "functions-sqrt", "signature": "`softmax of t`", "summary": "Row-wise `exp(x[j] - m) / s`, where `m` is the first-maximum scan (`x[j] > m`) and `s = sum(exp(x - m))`; no uniform fallback. Infinity and NaN elements take part in IEEE arithmetic: `[inf, 0]` and `[nan, 0]` give `[nan, nan]`, while `[-inf, 0]` gives `[0.0, 1.0]`. A scalar is a one-element row: finite input gives `1.0`, non-finite input gives NaN. A shaped buffer keeps its shape (a 1-D buffer is one row). With `EIGS_STRICT` unset or `0`, results retain their IEEE values and arithmetic flags; `EIGS_STRICT=1` raises `value` naming `softmax` on a non-finite result (#2444). A list over the element cap raises `limit`. Buffers are exempt.", "args": "`t`", "returns": "list or buffer", "example": "print of (softmax of [-1, 1])"} */
    env_set_local_owned(env, "softmax", make_builtin(builtin_tensor_softmax));
    /* @api {"name": "log_softmax", "section": "functions-sqrt", "signature": "`log_softmax of t`", "summary": "Row-wise `(x[j] - m) - log(s)`, with the same `m` and `s` as `softmax`; no probability floor. Thus `[0, -1000]` gives `[0.0, -1000.0]`. Non-finite elements take part in IEEE arithmetic: `[inf, 0]` gives `[nan, nan]`, and `[-inf, 0]` gives `[-inf, 0.0]`. A scalar is a one-element row: finite input gives `0.0`, non-finite input gives NaN. Buffers keep their shape. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `log_softmax` on a non-finite result. The `[tensor, dim]` form is recognised only as exactly `[list, number]` (#973, #2444). A list over the element cap raises `limit`. Buffers are exempt.", "args": "`t`", "returns": "list or buffer", "example": "print of (log_softmax of [-1, 1])"} */
    env_set_local_owned(env, "log_softmax", make_builtin(builtin_tensor_log_softmax));
    /* @api {"name": "relu", "section": "functions-sqrt", "signature": "`relu of t`", "summary": "Element-wise `x < 0 ? 0.0 : x`, on a scalar, list or buffer (buffers keep their shape). Non-finite elements are arithmetic: `-inf` gives `0.0`, `inf` gives `inf`, and NaN gives NaN. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `relu` on a non-finite result (#2444). A list or buffer over the element cap raises `limit`.", "args": "`t`", "returns": "list or buffer", "example": "print of (relu of [-1, 1])"} */
    env_set_local_owned(env, "relu", make_builtin(builtin_tensor_relu));
    /* @api {"name": "leaky_relu", "section": "functions-sqrt", "signature": "`leaky_relu of t`", "summary": "Element-wise `x < 0 ? 0.01 * x : x`, on a scalar, list or buffer (buffers keep their shape). Non-finite elements are arithmetic: `-inf` gives `-inf`, `inf` gives `inf`, and NaN gives NaN. With `EIGS_STRICT` unset or `0`, IEEE results and arithmetic flags are retained; `EIGS_STRICT=1` raises `value` naming `leaky_relu` on a non-finite result (#973, #2444). A list over the element cap raises `limit`. Buffers are exempt.", "args": "`t`", "returns": "list or buffer", "example": "print of (leaky_relu of [-1, 1])"} */
    env_set_local_owned(env, "leaky_relu", make_builtin(builtin_tensor_leaky_relu));
    /* @api {"name": "mean", "section": "reductions-mean", "signature": "`mean of t`", "summary": "IEEE values are accepted. Average of all elements (list, nested list or buffer; an empty buffer or list is `0.0`). A non-number element raises an error naming its zero-based flattened index and type, in either call form; a bool directly in the top-level list raises naming its 1-based position instead (`mean: argument 2 is a bool, which mean does not take there`) (#1649/#2112). Too many elements raise `limit`. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "num", "example": "print of (mean of [-1, 1])"} */
    env_set_local_owned(env, "mean", make_builtin(builtin_tensor_mean));
    /* @api {"name": "sum", "section": "reductions-mean", "signature": "`sum of t`", "summary": "Sum of all elements (list, nested list or buffer). An all-int input returns an exact int and raises `value` on int64 overflow. A float anywhere in a nested input makes the reduction float from the start; buffers produce floats with the same IEEE arithmetic rule as lists. An empty list returns int `0`. A non-number element raises an error naming its zero-based flattened index and type, in either call form; a bool directly in the top-level list raises naming its 1-based position instead (`sum: argument 2 is a bool, which sum does not take there`) (#1649/#2112). Lists nested too deeply raise `value`.", "args": "`t`", "returns": "num", "example": "print of (sum of [-1, 1])"} */
    env_set_local_owned(env, "sum", make_builtin(builtin_tensor_sum));
    /* @api {"name": "norm", "section": "reductions-mean", "signature": "`norm of t`", "summary": "IEEE arithmetic applies to cells, including NaN propagation. Euclidean norm of all elements (list, nested list or buffer; an empty buffer or list is `0.0`). A non-number element raises an error naming its flattened index and type. Too many elements raise `limit`. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "num", "example": "print of (norm of [-1, 1])"} */
    env_set_local_owned(env, "norm", make_builtin(builtin_tensor_norm));
    /* @api {"name": "zeros", "section": "construction-zeros", "signature": "`zeros of n` or `zeros of [rows, cols]`", "summary": "`zeros of n` returns a **buffer** of `n` zeros (`type of` is `buffer`, `print of` shows `<buffer:n>`); `zeros of [rows, cols]` returns the nested-list 2-D tensor. Breaking change in #1093 — `zeros of n` used to return a list; write `[0 for i in range of n]` if you need that. Counts and dimensions accept exact integers, including integral floats (N5). A negative count or dimension raises `value`. A count, dimension or product above the element cap raises `limit` before allocation, including when the other dimension is zero. Successful allocations charge the sandbox budget.", "args": "`n`", "returns": "list or buffer", "example": "print of (zeros of 4)"} */
    env_set_local_owned(env, "zeros", make_builtin(builtin_tensor_zeros));
    /* @api {"name": "zeros_like", "section": "construction-zeros", "signature": "`zeros_like of t`", "summary": "Zero tensor matching `t`'s shape **and container**: a buffer gives a buffer (shape preserved), a list gives a list, a number gives `0.0`. Lists nested too deeply raise `value`.", "args": "`t`", "returns": "list or buffer", "example": "print of (zeros_like of [-1, 1])"} */
    env_set_local_owned(env, "zeros_like", make_builtin(builtin_tensor_zeros_like));
    /* @api {"name": "gather", "section": "linear-algebra-matmul", "signature": "`gather of [matrix, indices, dim]`", "summary": "Infinity and NaN pass through. N5 exact indices (integral floats accepted; fractions raise `value`). Selected list cells retain their numeric kind; buffer elements are floats. Gather one element per row: `out[i] = matrix[i][indices[i]]`. `matrix` may be a nested list or shaped buffer, and `indices` may be a list or buffer; a nested-list `matrix` gives a list and a shaped-buffer `matrix` gives a buffer. A per-row buffer result over the cap raises `limit`. `gather of [vec, i]` on a 1-D tensor returns element `i`. An **out-of-range index raises `index_range`** — in every form, list or buffer (#973/#1093, settled at integration: there is no element there, and `scatter_add` raises on the same index). Per-row selection raises `type_mismatch` with the row index if a selected list element is not a list or the input buffer has only one dimension. An argument that is not a list (`gather of \"s\"`, a number, `null`, a dict or a bool) raises `type_mismatch` in every state.", "args": "`[matrix, indices, dim]`", "returns": "list or buffer", "example": "print of (gather of [[[1, 2]], [0]])"} */
    env_set_local_owned(env, "gather", make_builtin(builtin_tensor_gather));
    /* @api {"name": "set_at", "section": "lists-append", "signature": "`set_at of [list, index, value]`", "summary": "Infinity and NaN pass through. Set element at index (mutates list); negative indices count from the end, like `[]`. Also takes a **buffer** in the first position — `set_at of [buf, i, v]`, or `set_at of [shaped_buf, row, col, v]` — where a non-number value is refused (`cannot store str in a buffer`). Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`[list, index, value]`", "returns": "list", "example": "print of (set_at of [[1, 3], 1, 2])"} */
    env_set_local_owned(env, "set_at", make_builtin(builtin_set_at));
    /* @api {"name": "get_at", "section": "lists-append", "signature": "`get_at of [list, index]`", "summary": "Get element at index; negative indices count from the end, like `[]`. Also takes a **buffer**: `get_at of [buf, i]`, or `get_at of [shaped_buf, row, col]`. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5). Buffer reads preserve IEEE values.", "args": "`[list, index]`", "returns": "element", "example": "print of (get_at of [[1, 2], 1])"} */
    env_set_local_owned(env, "get_at", make_builtin(builtin_get_at));
    /* @api {"name": "random_normal", "section": "construction-zeros", "signature": "`random_normal of [rows, cols, scale]`", "summary": "Gaussian random float tensor; dimensions follow N5 (integral floats accepted; fractions raise `value`). Dimension refusal precedes the trace-tape boundary", "args": "`[rows, cols, scale]`", "returns": "list", "example": "print of (random_normal of [0, 1])"} */
    env_set_local_owned(env, "random_normal", make_builtin(builtin_random_normal));
    /* @api {"name": "shape", "section": "construction-zeros", "signature": "`shape of t`", "summary": "Return dimensions as a list of exact integers", "args": "`t`", "returns": "list", "example": "print of (shape of [-1, 1])"} */
    env_set_local_owned(env, "shape", make_builtin(builtin_tensor_shape));
    /* @api {"name": "numerical_grad", "section": "gradients-sgd-numerical_grad", "signature": "`numerical_grad of [loss_fn, params, eps]`", "summary": "Central finite-difference gradient. `params` is a 1-D/2-D list **or a shaped buffer** (#973: each element is perturbed in place and restored; the gradient comes back with the parameter's shape). O(params) forward passes — the gradient-check oracle for `lib/autograd.eigs`, not a training path.", "args": "`[loss_fn, params, eps]`", "returns": "list or buffer", "example": "p is [1.0]\ndefine loss(_) as:\n    return p[0] * p[0]\nprint of (numerical_grad of [loss, p, 0.001])"} */
    env_set_local_owned(env, "numerical_grad", make_builtin(builtin_numerical_grad));
    /* @api {"name": "numerical_grad_rows", "section": "gradients-sgd-numerical_grad", "signature": "`numerical_grad_rows of [loss_fn, params, rows, eps]`", "summary": "Gradient for specific rows. Every row index must be in `[0, row_count)`; otherwise raises `index_range` before perturbing any parameter.", "args": "`[loss_fn, params, rows, eps]`", "returns": "list or buffer", "example": "p is [[1.0]]\ndefine loss(_) as:\n    return p[0][0] * p[0][0]\nprint of (numerical_grad_rows of [loss, p, [0], 0.001])"} */
    env_set_local_owned(env, "numerical_grad_rows", make_builtin(builtin_numerical_grad_rows));
    /* @api {"name": "sgd_update", "section": "gradients-sgd-numerical_grad", "signature": "`sgd_update of [params, grad, lr]`", "summary": "Update matching list or buffer shapes in place using the SGD rules above.", "args": "`[params, grad, lr]`", "returns": "list or buffer", "example": "print of (sgd_update of [[1.0], [0.1], 0.01])"} */
    env_set_local_owned(env, "sgd_update", make_builtin(builtin_sgd_update));
    /* @api {"name": "sgd_update_rows", "section": "gradients-sgd-numerical_grad", "signature": "`sgd_update_rows of [params, grad, rows, lr]`", "summary": "SGD for specific rows. `params` and `grad` are both lists of rows or both buffers, and a buffer `params` is 2-D. A list with a buffer (either way round), or a 1-D buffer `params`, raises `type_mismatch` naming both kinds (`got a list params and a 2-D buffer grad`), in every strictness state, before the learning rate, the cells or the row shapes are read. A list `params` or `grad` whose elements are not lists raises `type_mismatch` (`expected parameter and gradient matrices with list rows`). `rows` is a list or buffer of indices. A buffer `grad` with too few rows is the index case below. Every row index must exist in both `params` and `grad` (`[0, min(params_rows, grad_rows))`); otherwise raises `index_range` before any update. Apply the SGD arithmetic rules above only to selected rows, across columns present in both rows.", "args": "`[params, grad, rows, lr]`", "returns": "list or buffer", "example": "print of (sgd_update_rows of [[[1.0]], [[0.1]], [0], 0.01])"} */
    env_set_local_owned(env, "sgd_update_rows", make_builtin(builtin_sgd_update_rows));
    /* @api {"name": "numerical_grad_cols", "section": "gradients-sgd-numerical_grad", "signature": "`numerical_grad_cols of [loss_fn, params, cols, eps]`", "summary": "Gradient for specific columns. Every column index must be in `[0, column_count)`; otherwise raises `index_range` before perturbing any parameter.", "args": "`[loss_fn, params, cols, eps]`", "returns": "list or buffer", "example": "p is [[1.0]]\ndefine loss(_) as:\n    return p[0][0] * p[0][0]\nprint of (numerical_grad_cols of [loss, p, [0], 0.001])"} */
    env_set_local_owned(env, "numerical_grad_cols", make_builtin(builtin_numerical_grad_cols));
    /* @api {"name": "sgd_update_cols", "section": "gradients-sgd-numerical_grad", "signature": "`sgd_update_cols of [params, grad, cols, lr]`", "summary": "SGD for specific columns. `params` and `grad` are both lists of rows or both buffers, and a buffer `params` is 2-D. A list with a buffer (either way round), or a 1-D buffer `params`, raises `type_mismatch` naming both kinds (`got a list params and a 2-D buffer grad`), in every strictness state, before the learning rate, the cells or the row shapes are read. A list `params` or `grad` whose elements are not lists raises `type_mismatch` (`expected parameter and gradient matrices with list rows`). `cols` is a list or buffer of indices. A buffer `grad` with too few columns is the index case below. Every column index must exist in both `params` and `grad` (`[0, min(params_cols, grad_cols))`); otherwise raises `index_range` before any update. Apply the SGD arithmetic rules above only to selected columns, across rows present in both matrices.", "args": "`[params, grad, cols, lr]`", "returns": "list or buffer", "example": "print of (sgd_update_cols of [[[1.0]], [[0.1]], [0], 0.01])"} */
    env_set_local_owned(env, "sgd_update_cols", make_builtin(builtin_sgd_update_cols));
    /* @api {"name": "token_name", "section": "tokenizer-introspection-token_name", "signature": "`token_name of id`", "summary": "Return token type name by ID (`\"?\"` for an unknown id). Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`id`", "returns": "str", "example": "print of (token_name of 65)"} */
    env_set_local_owned(env, "token_name", make_builtin(builtin_token_name));
    /* @api {"name": "chr", "section": "strings-str_lower", "signature": "`chr of byte`, `chr of [codepoint, \"utf8\"]`", "summary": "The byte form writes one raw byte in 0–255. The UTF-8 form encodes one Unicode scalar. Fractions, out-of-range inputs, and UTF-8 surrogates raise `value`.", "args": "`byte`", "returns": "str", "example": "print of (chr of 65)"} */
    env_set_local_owned(env, "chr", make_builtin(builtin_chr));
    /* @api {"name": "hex", "section": "lists-append", "signature": "`hex of n` or `hex of [n, nibbles]`", "summary": "Exact uppercase hex digits for any non-negative int64. Value and optional nibble count follow N5; fractions raise, integral floats convert. Width clamps to 0..16, never truncating digits.", "args": "`n`", "returns": "str", "example": "print of (hex of 65)"} */
    env_set_local_owned(env, "hex", make_builtin(builtin_hex));
    /* @api {"name": "ord", "section": "strings-str_lower", "signature": "`ord of s`", "summary": "First byte of `s` as an int (0–255); an empty string answers int `-1`.", "args": "`s`", "returns": "num", "example": "print of (ord of \"Hello\")"} */
    env_set_local_owned(env, "ord", make_builtin(builtin_ord));
    /* @api {"name": "state_at", "section": "temporal-state_at", "signature": "`state_at of line`", "summary": "Dict of every tracked binding's value at or before `line`. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`line`", "returns": "dict", "example": "print of (state_at of 1)"} */
    env_set_local_owned(env, "state_at", make_builtin(builtin_state_at));
    /* @api {"name": "secure_equals", "section": "strings-str_lower", "signature": "`secure_equals of [a, b]`", "summary": "Constant-time string equality (`true`/`false`). Compares every byte regardless of where a mismatch occurs, so comparison time doesn't leak how much of a secret matched. Non-string arguments raise `type_mismatch` (`secure_equals: expected two strings`) in every `EIGS_STRICT` state.", "args": "`[a, b]`", "returns": "bool", "example": "print of (secure_equals of [\"a\", \"b\"])"} */
    env_set_local_owned(env, "secure_equals", make_builtin(builtin_secure_equals));
    /* @api {"name": "try_parse", "section": "file-i-o-load_file", "signature": "`try_parse of code_string`", "summary": "`true` if string is valid EigenScript syntax, `false` otherwise.", "args": "`code_string`", "returns": "bool", "example": "print of (try_parse of \"1 + 2\")"} */
    env_set_local_owned(env, "try_parse", make_builtin(builtin_try_parse));
    /* @api {"name": "eval", "section": "type-system-print", "signature": "`eval of code_string`", "summary": "Execute EigenScript code, return result. The documented operation can report `undefined_name`.", "args": "`code_string`", "returns": "program result", "example": "print of (eval of \"1 + 2\")"} */
    env_set_local_owned(env, "eval", make_builtin(builtin_eval));
    /* @api {"name": "vm_run_bytecode", "section": "self-hosting-vm_run_bytecode", "signature": "`vm_run_bytecode of <descriptor>`", "summary": "Assemble a chunk from a descriptor and run it on the C VM, returning the result. Descriptor: `[abi, code, constants, functions?, param_count?, name?, local_names?, first_default?]` — `abi` is the **bytecode ABI revision** the producer was built against (currently `1`; see below); `code` is a list of byte ints (opcodes + little-endian operands, 16-bit except `OP_LINE`'s, which is 32-bit since #630); `constants` is the pool; `functions` is a list of nested descriptors referenced by `OP_CLOSURE` (nested descriptors carry **no** `abi` element); `local_names` (slot order) sizes the call frame and names parameters. For a nested function with trailing defaults, `first_default` is the zero-based index of the first optional parameter (an integer from 0 through `param_count`, inclusive). Omitting the field means `param_count`. The VM uses it for the call arity check. The producer must still emit `OP_DEFAULT_PARAM` and the initializer for each default. An explicit `null` counts as supplied. The minimal `[abi, code, constants]` form is a flat module chunk. The bridge for an EigenScript-written compiler: emit bytecode as data, execute it on the same VM (and JIT) the C compiler's output uses. Caller supplies a well-formed chunk ending in `OP_RETURN`. **The chunk must also be stack-balanced**. `vm_run_bytecode` rejects an invalid chunk by raising a catchable `value` error whose diagnostic names the malformed field or stack-verification failure; `sandbox_run` returns its structured rejection `{ok: false, error: {kind: \"value\", message: \"invalid chunk descriptor\", line: 0}}` instead. No instruction may be reached with fewer operands on the stack than it consumes, and the stack depth must be the same on every path into a given instruction — the JVM/Wasm rule, which keeps verification linear. So an `if`/`else` whose two arms leave different depths is rejected, as is a `CALL` that cannot see its own callee; the depth an instruction runs at is measured from the chunk's own frame base, and consuming below it would reach the caller's operands. This is the shape the C compiler already emits — a conditional's arms each push their value before the join — so a producer that mirrors compiler output needs no change. **A descriptor whose `abi` is missing or does not match the runtime raises (kind `value`) rather than executing** — #704: opcode numbers *and* operand widths are the bytecode ABI, and before the stamp a producer built against an older revision ran misaligned garbage at exit 0 with no error. Producers must hardcode the revision as a literal; a producer that reads the runtime's current value back would always agree and the check would be decoration. A non-list descriptor also raises (it silently returned `null` before #704). ABI and parameter counts follow N5 and the C int range; code bytes follow N5 and 0..255, without truncation or wrapping.", "args": "`<descriptor>`", "returns": "program result", "example": "define example(descriptor) as:\n    return vm_run_bytecode of descriptor"} */
    env_set_local_owned(env, "vm_run_bytecode", make_builtin(builtin_vm_run_bytecode));
    /* @api {"name": "record_history", "section": "self-hosting-vm_run_bytecode", "signature": "`record_history of flag`", "summary": "Enable (nonzero) / disable (0) per-assignment history recording that `prev of x` and `<kw> is x at <line>` temporal queries read (sets both value- and observer-state history). The C compiler auto-enables it when compiling a temporal query; a self-hosted compiler calls this. The flag must be a number — a non-numeric flag raises (it is not silently treated as disable). Returns the previous setting as an int; fractional numeric flags retain nonzero truthiness.", "args": "`flag`", "returns": "num", "example": "print of (record_history of 1)"} */
    env_set_local_owned(env, "record_history", make_builtin(builtin_record_history));
    /* @api {"name": "sandbox_run", "section": "self-hosting-vm_run_bytecode", "signature": "`sandbox_run of [descriptor_or_source, max_iterations?, max_bytes?, max_work?]`", "summary": "Run an ABI-stamped descriptor, or compile a source string with the C compiler and run it, in the same sealed-root allowlist. Returns `{ok:true,result:...}` or `{ok:false,error:{kind,message,line,file}}`; A refused descriptor (including a non-list or stale ABI) gives `value`, a source front-end failure gives `parse`, and a policy denial, exhausted sandbox budget or refused result gives `sandbox`. The first policy refusal survives a guest catch. Otherwise an uncaught guest error keeps its runtime kind: `user` (throw), `assert` (failed assertion), `undefined_name` (missing binding), `type_mismatch` (wrong type), `value` (invalid value), `index_range` (bad index or slice), `parse` (compilation failure), `limit` (engine resource cap), `interrupt` (host abort), `internal` (broken VM invariant), `io` (external operation failed) or `deadlock` (all cooperative tasks blocked). This vocabulary does not grant access to host operations or tasks. Invalid host limit arguments raise to the caller outside this result. Budgets are deterministic and cumulative for the whole call: loop back edges default to **1,000,000**, allocation/output bytes default to **256 MiB**, and executed VM instructions (including function-call entry/dispatch and callback re-entry) default to **10,000,000**. Source preparation additionally has a deterministic compile-phase sub-budget under `max_bytes`: **1 MiB + 128 bytes per source byte** is the initial admission check. The front end also counts allocation requests, including whole replacement buffers, and refuses exhausted runs at safe checkpoints before execution. Execution has its own allowance. The optional process-wide `EIGS_MAX_HEAP` live-byte limit also applies and raises `limit`. Source diagnostics include line and column. This is deliberately not a wall-clock deadline; native blocking calls are excluded, preserving replay determinism. Iteration, byte and work limits require exact integers (N5); fractions raise `value`. Error line numbers are ints.", "args": "`[descriptor_or_source, max_iterations?, max_bytes?, max_work?]`", "returns": "dict", "example": "print of (sandbox_run of [\"1 + 2\", 1000, 10000])"} */
    env_set_local_owned(env, "sandbox_run", make_builtin(builtin_sandbox_run));
    /* @api {"name": "copy_into", "section": "lists-append", "signature": "`copy_into of [dest, offset, src]`", "summary": "Infinity and NaN pass through. Copy src elements into dest starting at offset — a list into a list, or a buffer / list of numbers into a buffer. Returns dest. Wrong arity, a non-number offset (the doc used to list `[dest, src, offset]`, the code has always read `[dest, offset, src]`), a bad type, or a non-number element bound for a buffer RAISES (#1069; it silently returned null). Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`[dest, offset, src]`", "returns": "list", "example": "print of (copy_into of [[1, 2], 0, [3, 4]])"} */
    env_set_local_owned(env, "copy_into", make_builtin(builtin_copy_into));
    /* @api {"name": "num_copy", "section": "lists-append", "signature": "`num_copy of number`", "summary": "Create an independent numeric copy, preserving int/float kind and every int64 bit; a non-number raises `type_mismatch`.", "args": "`number`", "returns": "num", "example": "print of (num_copy of 0.5)"} */
    env_set_local_owned(env, "num_copy", make_builtin(builtin_num_copy));
    /* @api {"name": "concat", "section": "lists-append", "signature": "`concat of [a, b]`", "summary": "Concatenate two lists into new list", "args": "`[a, b]`", "returns": "list", "example": "print of (concat of [[1], [2]])"} */
    env_set_local_owned(env, "concat", make_builtin(builtin_concat));
    /* @api {"name": "range", "section": "lists-append", "signature": "`range of n` or `range of [start, end]`", "summary": "Generate int elements for [0..n), [start..end), or [start..end) by step. Every bound/step follows N5: integral floats convert, fractions raise `value`, then C int bounds and the existing element cap apply.", "args": "`n`", "returns": "list", "example": "print of (range of 4)"} */
    env_set_local_owned(env, "range", make_builtin(builtin_range));

    /* ---- Concurrency builtins ---- */
    /* @api {"name": "spawn", "section": "concurrency-spawn", "signature": "`spawn of fn` or `spawn of [fn, arg1, ...]`", "summary": "Spawn a thread running `fn`. Bare-fn form passes no args; list form passes `arg1...` positionally. Missing trailing params bind to `null`. Extra args follow the direct-call rule (docs/reference/SPEC.md, Functions): a callee of 2+ parameters raises `call passes 3 arguments but the callee takes 2` at the spawn site (`spawn of [two, 1, 2, 99]`), and a 1-parameter callee receives the whole list (`spawn of [one, 5, 6]` binds `[5, 6]`). Arguments are copied as for channel sends. Returns a thread handle dict. A code route drains unjoined workers before responding: it waits for them, and an uncaught worker error answers the generic 500 unless an explicit `exit` takes precedence (#2622).", "args": "`fn`", "returns": "worker handle", "example": "worker is spawn of (() => 42)\nprint of (thread_join of worker)"} */
    env_set_local_owned(env, "spawn", make_builtin(builtin_spawn));
    /* @api {"name": "task_spawn", "section": "concurrency-spawn", "signature": "`task_spawn of fn` or `task_spawn of [fn, arg1, ...]`", "summary": "Create a cooperative task (#408) running `fn` on the single OS thread — deterministic by construction, unlike `spawn`'s OS thread. Args are deep-COPIED (share-nothing, like channel sends), not shared by reference. Returns a numeric task id. A ready task can run when the current task explicitly yields, suspends in a blocking scheduler operation, or finishes.", "args": "`fn`", "returns": "task ID", "example": "worker is task_spawn of (() => 42)\nprint of (task_join of worker)"} */
    env_set_local_owned(env, "task_spawn", make_builtin(builtin_task_spawn));
    /* @api {"name": "task_alive", "section": "concurrency-spawn", "signature": "`task_alive of id`", "summary": "Returns `true` while the task is runnable or suspended, `false` once it has finished (or for an unknown id). Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`.", "args": "`id`", "returns": "boolean", "example": "define example(worker) as:\n    return task_alive of worker"} */
    env_set_local_owned(env, "task_alive", make_builtin(builtin_task_alive));
    /* @api {"name": "task_self", "section": "concurrency-spawn", "signature": "`task_self of null`", "summary": "The **running task's own id** (a number, in the same integer space `task_spawn` returns; the main task is 0, including before any task has been spawned). Lets a worker hand out its own id as a reply address — the message-link pattern a mailbox otherwise cannot express (#526). Deterministic — reads scheduler state, records no nondeterminism.", "args": "`null`", "returns": "num", "example": "print of (task_self of null)"} */
    env_set_local_owned(env, "task_self", make_builtin(builtin_task_self));
    /* @api {"name": "task_detach", "section": "concurrency-spawn", "signature": "`task_detach of id`", "summary": "Mark task `id` **fire-and-forget** (the pthread-detach precedent, #530): it is reaped the moment it finishes — or immediately if already finished — releasing its handle slot for reuse, so task-per-message workloads are bounded by *concurrent* tasks, not lifetime spawns. No join can ever see a detached task's failure, so its uncaught death prints its trace and **stops the program** (exit 1) at main's next scheduling point; detaching a task that already died of an uncaught error nothing joined stops the program at this call instead of discarding the error. Neither stop is catchable (#1736, [CONCURRENCY.md](CONCURRENCY.md#when-a-task-dies-of-an-uncaught-error-1736)). A reaped id reads as unknown afterwards (`task_join` null, `task_alive` `false`). A task may detach itself: `task_detach of (task_self of null)`. Returns 1, or 0 for main/unknown. Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`.", "args": "`id`", "returns": "number", "example": "define example(worker) as:\n    return task_detach of worker"} */
    env_set_local_owned(env, "task_detach", make_builtin(builtin_task_detach));
    /* @api {"name": "task_yield", "section": "concurrency-spawn", "signature": "`task_yield of null`", "summary": "Cooperatively hand control to the next ready task; this task resumes round-robin. A no-op when no task has been spawned. Forbidden inside a nested evaluation (raises `value`).", "args": "`null`", "returns": "null", "example": "print of (task_yield of null)"} */
    env_set_local_owned(env, "task_yield", make_builtin(builtin_task_yield));
    /* @api {"name": "must_not_yield", "section": "runtime-status-and-control-math_flags", "signature": "`must_not_yield of fn`", "summary": "Run a callback while rejecting cooperative suspension.", "args": "`fn`", "returns": "callback result", "example": "print of (must_not_yield of () => 42)"} */
    env_set_local_owned(env, "must_not_yield", make_builtin(builtin_must_not_yield));
    /* @api {"name": "task_join", "section": "concurrency-spawn", "signature": "`task_join of id`", "summary": "Block until task `id` finishes, then return its deep-copied result — or re-raise its uncaught error (as the same `{kind, message, line}` it died with). Joining an already-finished task returns immediately; an unknown id (or self) returns null. All tasks blocked with none runnable is a `deadlock` error, not a hang — catchable by a `try`/`catch` around the join on the main task (`e.kind == \"deadlock\"`); terminal only if unhandled. Requires a tagged task handle from `task_spawn` or `task_self`. Arithmetic produces an ordinary number and raises `type_mismatch` when passed to `task_join`.", "args": "`id`", "returns": "callback result", "example": "worker is task_spawn of (() => 42)\nprint of (task_join of worker)"} */
    env_set_local_owned(env, "task_join", make_builtin(builtin_task_join));
    /* @api {"name": "task_send", "section": "concurrency-spawn", "signature": "`task_send of [id, value]`", "summary": "Append a deep-copied message to task `id`'s unbounded FIFO mailbox, waking it if it waits in `task_recv`. Returns `true` if delivered, `false` if `id` is finished/unknown (a silent drop — send-to-dead is never an error). Never blocks. Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`.", "args": "`[id, value]`", "returns": "boolean", "example": "define example(worker) as:\n    return task_send of [worker, 42]"} */
    env_set_local_owned(env, "task_send", make_builtin(builtin_task_send));
    /* @api {"name": "task_recv", "section": "concurrency-spawn", "signature": "`task_recv of null`", "summary": "Return the next message from this task's mailbox, or block cooperatively until one arrives. Raises deadlock if no sender is possible. Forbidden inside a nested evaluation (raises `value`).", "args": "`null`", "returns": "received message", "example": "define example() as:\n    return task_recv of null"} */
    env_set_local_owned(env, "task_recv", make_builtin(builtin_task_recv));
    /* @api {"name": "task_kill", "section": "concurrency-spawn", "signature": "`task_kill of id`", "summary": "Tear down task `id`: drop its mailbox, mark it dead, wake any joiner with an `interrupt` error. Returns `true` if killed, `false` for a finished/unknown/self target. Requires a tagged task handle from `task_spawn` or `task_self`. Plain numbers raise `type_mismatch`.", "args": "`id`", "returns": "boolean", "example": "define example(worker) as:\n    return task_kill of worker"} */
    env_set_local_owned(env, "task_kill", make_builtin(builtin_task_kill));
    /* @api {"name": "task_sleep", "section": "concurrency-spawn", "signature": "`task_sleep of ticks`", "summary": "Suspend this task until the **virtual clock** advances by `ticks`. The clock is logical (discrete-event): it only jumps forward — to the earliest sleeper — when nothing else is runnable, so sleeping stays deterministic, not wall-clock. A negative sleep is treated as 0. A no-op when no task has been spawned.", "args": "`ticks`", "returns": "null", "example": "print of (task_sleep of 0)"} */
    env_set_local_owned(env, "task_sleep", make_builtin(builtin_task_sleep));
    /* @api {"name": "task_sched_seed", "section": "concurrency-spawn", "signature": "`task_sched_seed of n`", "summary": "Install a scheduling **seed**: the scheduler switches from FIFO round-robin to picking the next ready task from a seeded, platform-independent PRNG. Same seed ⇒ same interleaving (byte-identical run + replay, zero tape nondeterminism); a different seed explores a different ordering — the lever a deterministic simulation tester uses to search interleavings. No seed ⇒ unchanged FIFO. Typically called once at program start. Returns null.", "args": "`n`", "returns": "null", "example": "print of (task_sched_seed of 0)"} */
    env_set_local_owned(env, "task_sched_seed", make_builtin(builtin_task_sched_seed));
    /* @api {"name": "thread_join", "section": "concurrency-spawn", "signature": "`thread_join of handle`", "summary": "Block until the thread completes. Returns the thread function's copied return value, or re-raises a worker's uncaught error with the same kind and message. Catching that raise observes the worker failure, matching `task_join`; in a code route, an observed failure does not trigger the unjoined-worker generic 500. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5).", "args": "`handle`", "returns": "callback result", "example": "worker is spawn of (() => 42)\nprint of (thread_join of worker)"} */
    env_set_local_owned(env, "thread_join", make_builtin(builtin_thread_join));
    /* @api {"name": "channel", "section": "concurrency-spawn", "signature": "`channel of capacity`", "summary": "Create a bounded FIFO channel. A non-negative integer selects the exact capacity, with `0` making a synchronous rendezvous channel; `null` selects the default capacity 64. Returns a channel handle dict. Numeric capacity follows N5 and the C int range; fractional or out-of-range values raise `value`.", "args": "`capacity`", "returns": "dict", "example": "print of (channel of 1)"} */
    env_set_local_owned(env, "channel", make_builtin(builtin_channel));
    /* @api {"name": "send", "section": "concurrency-spawn", "signature": "`send of [channel, value]`", "summary": "Send a value to the channel. Blocks if full. Sending to a **closed** channel raises a catchable `value` error (rather than silently dropping the value); `recv` on a closed empty channel returns [false, null]. Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5).", "args": "`[channel, value]`", "returns": "null", "example": "print of (send of [channel of 1, 42])"} */
    env_set_local_owned(env, "send", make_builtin(builtin_send));
    /* @api {"name": "recv", "section": "concurrency-spawn", "signature": "`recv of channel`", "summary": "Return [true, value] for a delivery, including null, or [false, null] when closed and drained. **Blocks** until a value is available or the channel is closed. Requires a tagged handle from `channel`. A dictionary rebuilt from its fields raises `type_mismatch`. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5).", "args": "`channel`", "returns": "[ok, value]", "example": "c is channel of 1\nsend of [c, 1]\nprint of (recv of c)"} */
    env_set_local_owned(env, "recv", make_builtin(builtin_recv));
    /* @api {"name": "try_recv", "section": "concurrency-spawn", "signature": "`try_recv of channel`", "summary": "Non-blocking receive. Return [true, value] for a delivery or [false, null] when empty. Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5).", "args": "`channel`", "returns": "[ok, value]", "example": "print of (try_recv of channel of 1)"} */
    env_set_local_owned(env, "try_recv", make_builtin(builtin_try_recv));
    /* @api {"name": "recv_timeout", "section": "concurrency-spawn", "signature": "`recv_timeout of [channel, ms]`", "summary": "Bounded-wait receive. Requires a tagged channel. Return [true, value] on delivery or [false, null] on timeout or drained close. Negative `ms` degenerates to a `try_recv`. The timeout rounds half away from zero to milliseconds (Q7 magnitude); values outside the C long range raise `value`. The previous one-year cap is removed.", "args": "`[channel, ms]`", "returns": "[ok, value]", "example": "print of (recv_timeout of [channel of 1, 0])"} */
    env_set_local_owned(env, "recv_timeout", make_builtin(builtin_recv_timeout));
    /* @api {"name": "nearest_in_range", "section": "spatial-queries-nearest_in_range", "signature": "`nearest_in_range of [entities, x, y, range, world_w, world_h]`", "summary": "Position query: find the nearest active entity to `(x, y)` within `range` using torus (wrapping) distance. Because the query has no entity identity, no candidate is implicitly excluded. Returns `{\"index\", \"dist\", \"dx\", \"dy\"}` or `null`. Optional extra args: custom key names `[..., px_key, py_key, active_key]`. The index field is an int; distance and displacements are floats.", "args": "`[entities, x, y, range, world_w, world_h]`", "returns": "match or null", "example": "print of (nearest_in_range of [[], 2, 3, 5, 10, 10])"} */
    env_set_local_owned(env, "nearest_in_range", make_builtin(builtin_nearest_in_range));
    /* @api {"name": "nearest_in_range_all", "section": "spatial-queries-nearest_in_range", "signature": "`nearest_in_range_all of [entities, range, world_w, world_h]`", "summary": "For every entity `i`, return its nearest **other** active entity within `range` using torus distance, or `null`; entity `i` is never its own candidate. The result list has one entry per input entity. Optional trailing custom key names `[..., px_key, py_key, active_key]`. The index field is an int; distance and displacements are floats.", "args": "`[entities, range, world_w, world_h]`", "returns": "list", "example": "print of (nearest_in_range_all of [[], 5, 10, 10])"} */
    env_set_local_owned(env, "nearest_in_range_all", make_builtin(builtin_nearest_in_range_all));
    /* @api {"name": "dispatch", "section": "lists-append", "signature": "`dispatch of [table, key, arg]`", "summary": "Index list `table` by numeric `key` and call the resulting function with `arg` — a jump table (mirrors the `OP_DISPATCH` fast path). `key` must be a number. An ordinary builtin, not a special form: a user binding of the name wins (#459 — the fast path steps aside for any unit that rebinds `dispatch`, references `eval`, or compiles against an env where it is already rebound), and the parenthesized `dispatch of ([t, k, a])` form is one argument per #355/#405", "args": "`[table, key, arg]`", "returns": "callback result", "example": "print of (dispatch of [[(x) => x + 1], 0, 3])"} */
    env_set_local_owned(env, "dispatch", make_builtin(builtin_dispatch));
    /* @api {"name": "fill", "section": "lists-append", "signature": "`fill of [count, value]`", "summary": "Construct a list of repeated values. The count must be an exact int64 under N5, including integral floats. A negative count raises `value`. A count above 10,000,000 raises `limit` before allocation.", "args": "`[count, value]`", "returns": "list", "example": "print of (fill of [3, \"a\"])"} */
    env_set_local_owned(env, "fill", make_builtin(builtin_fill));
    /* @api {"name": "byte_buffer", "section": "buffers-byte_buffer", "signature": "`byte_buffer of count`", "summary": "Allocate zeroed, mutable bytes. A string or list argument copies raw bytes or checked byte values. Index reads yield ints. Stores accept exact integers in 0..255, including whole floats. Invalid numbers raise `value` and other types raise `type_mismatch`.", "args": "`count`", "returns": "byte_buffer", "example": "print of (byte_buffer of 4)"} */
    env_set_local_owned(env, "byte_buffer", make_builtin(builtin_byte_buffer));
    /* @api {"name": "buffer", "section": "buffers-byte_buffer", "signature": "`buffer of count`", "summary": "Create a zero-filled buffer of the given size, or use `buffer of [rows, cols]` for a shaped buffer. The count and dimensions must be exact int64 values under N5. A negative count or dimension raises `value`. A requested total above 10,000,000 elements raises `limit` before allocation. For a zero-element shape, a dimension above the C `int` maximum raises `value` because the buffer stores each dimension as a C `int`.", "args": "`count`", "returns": "buffer", "example": "print of (buffer of 4)"} */
    env_set_local_owned(env, "buffer", make_builtin(builtin_buffer));
    /* @api {"name": "reshape", "section": "construction-zeros", "signature": "`reshape of [buffer, rows, cols]`", "summary": "Rows/columns follow N5, then the C int range. New numeric buffer with the same data reinterpreted as `rows`×`cols` (requires `rows*cols == count`; `null` otherwise)", "args": "`[buffer, rows, cols]`", "returns": "buffer", "example": "print of (reshape of [buffer of 2, 1, 2])"} */
    env_set_local_owned(env, "reshape", make_builtin(builtin_reshape));
    /* @api {"name": "buf_get", "section": "buffers-byte_buffer", "signature": "`buf_get of [buf, index]`", "summary": "Infinity and NaN pass through. The index follows N5; the returned element is float. Out-of-range raises `index_range` (#502 — folding to 0 was indistinguishable from a real stored 0), matching the `buf[i]` operator.", "args": "`[buf, index]`", "returns": "num", "example": "print of (buf_get of [buffer of 2, 0])"} */
    env_set_local_owned(env, "buf_get", make_builtin(builtin_buf_get));
    /* @api {"name": "buf_get_bits", "section": "buffers-byte_buffer", "signature": "`buf_get_bits of [buf, index]`", "summary": "Return a cell's raw IEEE bits as signed int64, preserving every NaN payload. Index validation mirrors `buf_get`: N5, then `index_range` for negative/out-of-range indices. Wrong types or missing arguments raise `type_mismatch` in every `EIGS_STRICT` state (N12, R24-1).", "args": "`[buf, index]`", "returns": "num", "example": "print of (buf_get_bits of [buffer of 2, 0])"} */
    env_set_local_owned(env, "buf_get_bits", make_builtin(builtin_buf_get_bits));
    /* @api {"name": "buf_set", "section": "buffers-byte_buffer", "signature": "`buf_set of [buf, index, value]`", "summary": "Infinity and NaN pass through. The index follows N5; stored values convert to float (Q2). Write element and return `null`.", "args": "`[buf, index, value]`", "returns": "null", "example": "print of (buf_set of [buffer of 2, 0, 1])"} */
    env_set_local_owned(env, "buf_set", make_builtin(builtin_buf_set));
    /* @api {"name": "buf_set_bits", "section": "buffers-byte_buffer", "signature": "`buf_set_bits of [buf, index, bits]`", "summary": "Store exact int64 bits verbatim and return `null`. Index and bits follow N5 (integral floats in int64 range accepted; fractions, non-finite inputs and out-of-range floats raise `value`). Index validation mirrors `buf_set`; negative/out-of-range indices raise `index_range`. Wrong types or missing arguments raise `type_mismatch` in every `EIGS_STRICT` state (N12, R24-1).", "args": "`[buf, index, bits]`", "returns": "null", "example": "print of (buf_set_bits of [buffer of 2, 0, 1])"} */
    env_set_local_owned(env, "buf_set_bits", make_builtin(builtin_buf_set_bits));
    /* @api {"name": "buf_len", "section": "buffers-byte_buffer", "signature": "`buf_len of buf`", "summary": "Returns an integer count. Return buffer element count.", "args": "`buf`", "returns": "num", "example": "print of (buf_len of buffer of 2)"} */
    env_set_local_owned(env, "buf_len", make_builtin(builtin_buf_len));
    /* @api {"name": "buf_from_list", "section": "buffers-byte_buffer", "signature": "`buf_from_list of list`", "summary": "Infinity and NaN pass through. Integer cells convert to float storage (Q2). Convert numeric list to buffer. A non-list argument (a number, string, `null`, dict or bool) raises `type_mismatch` in every `EIGS_STRICT` state, as does a non-number element; `buf_from_list of [1]` passes the number 1, so write `buf_from_list of ([1])` for a one-element list (#2467)", "args": "`list`", "returns": "buffer", "example": "print of (buf_from_list of [1, 2])"} */
    env_set_local_owned(env, "buf_from_list", make_builtin(builtin_buf_from_list));
    /* @api {"name": "str_from_bytes", "section": "bytes-values-str_from_bytes", "signature": "`str_from_bytes of <list\\|buffer\\|byte_buffer>`", "summary": "Input bytes follow N5, then 0..255; fractions/out-of-range bytes raise `value`. Build a string from raw byte values (0–255) — the list form of `chr` (`chr of n` == `str_from_bytes of ([n])` for 0–255), inverting an `ord`-over-bytes loop. Conversion preserves all bytes including zero.", "args": "`<list\\|buffer\\|byte_buffer>`", "returns": "str", "example": "print of (str_from_bytes of [65, 66])"} */
    env_set_local_owned(env, "str_from_bytes", make_builtin(builtin_str_from_bytes));
    /* @api {"name": "f64_to_bytes", "section": "bytes-values-str_from_bytes", "signature": "`f64_to_bytes of x`", "summary": "An integer input first converts to nearest f64 (Q2). List of 8 ints: the big-endian IEEE-754 encoding of double `x` (network byte order, portable across host endianness).", "args": "`x`", "returns": "list", "example": "print of (f64_to_bytes of 1.25)"} */
    env_set_local_owned(env, "f64_to_bytes", make_builtin(builtin_f64_to_bytes));
    /* @api {"name": "f64_from_bytes", "section": "bytes-values-str_from_bytes", "signature": "`f64_from_bytes of <list\\|buffer>`", "summary": "Input bytes follow N5, then 0..255; fractions/out-of-range bytes raise `value`. Decode a double from the first 8 big-endian IEEE-754 bytes; the input must contain at least 8 bytes. Inverse of `f64_to_bytes`. A `NaN` bit pattern produces canonical NaN and sets `math_flags.invalid`; `EIGS_STRICT=1` raises a `value` error (#971, R2.2).", "args": "`<list\\|buffer>`", "returns": "num", "example": "print of (f64_from_bytes of [0,0,0,0,0,0,0,0])"} */
    env_set_local_owned(env, "f64_from_bytes", make_builtin(builtin_f64_from_bytes));
    /* @api {"name": "f64_bits", "section": "type-system-print", "signature": "`f64_bits of number`", "summary": "Return IEEE-754 binary64 bits as signed int64 two's complement; `-0.0` gives `-9223372036854775808`. An int input first converts to float (Q2). Accepts infinity and canonical NaN without changing `math_flags`. Non-numbers raise `type_mismatch` in every `EIGS_STRICT` state (N12).", "args": "`number`", "returns": "num", "example": "print of (f64_bits of 0.5)"} */
    env_set_local_owned(env, "f64_bits", make_builtin(builtin_f64_bits));
    /* @api {"name": "f64_from_bits", "section": "type-system-print", "signature": "`f64_from_bits of bits`", "summary": "Reconstruct a float from exact int64 bits (N5 accepts integral floats in int64 range). All NaN payloads canonicalize to `0x7FF8000000000000`; other representations retain their bits. No arithmetic trap or `math_flags` change. Fractions, non-finite inputs and out-of-range floats raise `value`; non-numbers raise `type_mismatch` in every `EIGS_STRICT` state (N12).", "args": "`bits`", "returns": "num", "example": "print of (f64_from_bits of 65)"} */
    env_set_local_owned(env, "f64_from_bits", make_builtin(builtin_f64_from_bits));
    /* DEFLATE codecs (#684) — registered unconditionally; the bodies
     * raise "compiled without zlib support" when EIGENSCRIPT_EXT_ZLIB=0. */
    /* @api {"name": "inflate", "section": "runtime-status-and-control-math_flags", "signature": "`inflate of bytes`", "summary": "Input bytes follow N5, then 0..255; output byte values are ints. Decode raw DEFLATE bytes when zlib support is enabled. The documented operation can report `value`.", "args": "`bytes`", "returns": "list", "example": "define example(compressed) as:\n    return inflate of compressed"} */
    env_set_local_owned(env, "inflate", make_builtin(builtin_inflate));
    /* @api {"name": "buf_copy", "section": "buffers-byte_buffer", "signature": "`buf_copy of [src, src_off, dst, dst_off, count]`", "summary": "Offsets/counts follow N5; fractions raise `value`. Bulk copy between buffers (`memmove`, overlap-safe). Out-of-range windows / negative count raise (`index_range`/`value`); count 0 is a no-op", "args": "`[src, src_off, dst, dst_off, count]`", "returns": "null", "example": "print of (buf_copy of [buffer of 2, 0, buffer of 2, 0, 2])"} */
    env_set_local_owned(env, "buf_copy", make_builtin(builtin_buf_copy));
    /* @api {"name": "buf_mix", "section": "buffers-byte_buffer", "signature": "`buf_mix of [dst, src, dst_off, src_off, count, gain]`", "summary": "IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. In-place mix: `dst[dst_off+i] += src[src_off+i] * gain` over the window — the audio mix-down kernel (#597). VM-identical arithmetic (byte-equal to the interpreted loop); same-buffer overlap runs forward in index order. Bad windows raise", "args": "`[dst, src, dst_off, src_off, count, gain]`", "returns": "null", "example": "print of (buf_mix of [buffer of 2, buffer of 2, 0, 0, 2, 1])"} */
    env_set_local_owned(env, "buf_mix", make_builtin(builtin_buf_mix));
    /* @api {"name": "buf_scale_range", "section": "buffers-byte_buffer", "signature": "`buf_scale_range of [b, off, count, gain]`", "summary": "IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. In-place multiply over a window: `b[off+i] *= gain` (fades, normalize). Bad windows raise", "args": "`[b, off, count, gain]`", "returns": "null", "example": "print of (buf_scale_range of [buffer of 2, 0, 2, 1])"} */
    env_set_local_owned(env, "buf_scale_range", make_builtin(builtin_buf_scale_range));
    /* @api {"name": "buf_fill", "section": "buffers-byte_buffer", "signature": "`buf_fill of [b, off, count, value]`", "summary": "Infinity and NaN pass through. Offsets/counts follow N5; fractions raise `value`. Bulk store over a window: `b[off+i] = value`. Bad windows raise", "args": "`[b, off, count, value]`", "returns": "null", "example": "print of (buf_fill of [buffer of 2, 0, 2, 1])"} */
    env_set_local_owned(env, "buf_fill", make_builtin(builtin_buf_fill));
    /* @api {"name": "buf_peak", "section": "buffers-byte_buffer", "signature": "`buf_peak of [b, off, count]`", "summary": "IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. Max absolute value over a window (normalize/meter scans); 0 for an empty window. Bad windows raise", "args": "`[b, off, count]`", "returns": "num", "example": "print of (buf_peak of [buffer of 2, 0, 2])"} */
    env_set_local_owned(env, "buf_peak", make_builtin(builtin_buf_peak));
    /* @api {"name": "buf_dot", "section": "buffers-byte_buffer", "signature": "`buf_dot of [a, b, a_off, b_off, count]`", "summary": "IEEE arithmetic applies to cells, including NaN propagation. Offsets/counts follow N5; fractions raise `value`. Windowed dot product: sum of `a[a_off+i] * b[b_off+i]` (YIN autocorrelation). Like `dot`, summation order/association is **unspecified** (backends may reassociate). Bad windows raise", "args": "`[a, b, a_off, b_off, count]`", "returns": "num", "example": "print of (buf_dot of [buffer of 2, buffer of 2, 0, 0, 2])"} */
    env_set_local_owned(env, "buf_dot", make_builtin(builtin_buf_dot));
    /* @api {"name": "buf_from_pcm16le", "section": "buffers-byte_buffer", "signature": "`buf_from_pcm16le of [bytes, byte_off, count]`", "summary": "Input bytes follow N5, then 0..255. Offsets/counts follow N5. Decode `count` little-endian signed 16-bit PCM samples starting at `byte_off` into a NEW float buffer: `v = b0 + 256*b1`, two's-complement fold at 32768, `v / 32767` — bit-identical to the interpreted per-sample loop it replaces (#602, the WAV-import kernel). Bad windows raise", "args": "`[bytes, byte_off, count]`", "returns": "buffer", "example": "print of (buf_from_pcm16le of [buffer of 4, 0, 2])"} */
    env_set_local_owned(env, "buf_from_pcm16le", make_builtin(builtin_buf_from_pcm16le));
    /* @api {"name": "buf_to_pcm16le", "section": "buffers-byte_buffer", "signature": "`buf_to_pcm16le of [floats, off, count]`", "summary": "Offsets/counts follow N5. Encode `count` samples into a NEW byte buffer (2 bytes/sample, LE): clamp to [-1, 1], `round(x*32767)`, two's complement via +65536 — bit-identical to the interpreted write loop (#602). Bad windows raise", "args": "`[floats, off, count]`", "returns": "buffer", "example": "print of (buf_to_pcm16le of [buffer of 2, 0, 2])"} */
    env_set_local_owned(env, "buf_to_pcm16le", make_builtin(builtin_buf_to_pcm16le));
    /* @api {"name": "buf_deinterleave", "section": "buffers-byte_buffer", "signature": "`buf_deinterleave of [src, channel, nch, count?]`", "summary": "Channel/count arguments follow N5. Every `nch`-th sample starting at index `channel` into a NEW buffer (interleaved channel split). `count` is optional by omission and then defaults to the full available tail; a `count` that is given must be a number, so an explicit `null` raises `type_mismatch` like a string or list (#2467). Bad `channel`/`nch` raise `value`, count overrun raises `index_range` (#602)", "args": "`[src, channel, nch, count?]`", "returns": "buffer", "example": "print of (buf_deinterleave of [buffer of 4, 0, 2])"} */
    env_set_local_owned(env, "buf_deinterleave", make_builtin(builtin_buf_deinterleave));
    /* @api {"name": "buf_resample_linear", "section": "buffers-byte_buffer", "signature": "`buf_resample_linear of [src, dst_len]`", "summary": "Destination length follows N5. Endpoint-inclusive **linear** resample into a NEW buffer: `pos = i*(n-1)/(dst_len-1)`, lerp between the floor/ceil neighbors — bit-identical to DeslanStudio's interpreted `ab_resample_linear` (#603). The kernel is linear interpolation, **not** Fourier/sinc resampling (the consumer-documented divergence from `scipy.signal.resample`; no anti-aliasing). `dst_len` 0 → empty buffer; empty `src` with `dst_len > 0` raises `value`", "args": "`[src, dst_len]`", "returns": "buffer", "example": "print of (buf_resample_linear of [buffer of 2, 4])"} */
    env_set_local_owned(env, "buf_resample_linear", make_builtin(builtin_buf_resample_linear));
    /* @api {"name": "sign_extend", "section": "bitwise-bit_and", "signature": "`sign_extend of [val, bits]`", "summary": "Mask `val` to its low `bits` bits, then sign-extend to an exact int64 result. Widths 1..64 are interpreted; widths outside that range return `val` unchanged. Value and width follow N5: integral floats convert, fractions and floats outside int64 raise `value`, and bools, strings, and other non-numbers raise `type_mismatch`.", "args": "`[val, bits]`", "returns": "num", "example": "print of (sign_extend of [2, 3])"} */
    env_set_local_owned(env, "sign_extend", make_builtin(builtin_sign_extend));
    /* @api {"name": "sort", "section": "lists-append", "signature": "`sort of list`", "summary": "Stably sort an all-number or all-string list in-place (numeric / lexicographic); equal elements keep their input order on every platform. Mixed or non-scalar elements raise — use `sort_by` for records. Returns the list.", "args": "`list`", "returns": "list", "example": "print of (sort of [2, 3, 1])"} */
    env_set_local_owned(env, "sort", make_builtin(builtin_sort));
    /* @api {"name": "list_truncate", "section": "lists-append", "signature": "`list_truncate of [list, new_len]`", "summary": "Shrink list in-place to new_len items. No-op if new_len >= length. Returns the list. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`[list, new_len]`", "returns": "list", "example": "print of (list_truncate of [[1, 2], 1])"} */
    env_set_local_owned(env, "list_truncate", make_builtin(builtin_list_truncate));
    /* @api {"name": "list_remove_at", "section": "lists-append", "signature": "`list_remove_at of [list, index]`", "summary": "Remove element at index, shift tail down (mutates). Raises `index_range` outside [0, length). Returns the list. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`[list, index]`", "returns": "list", "example": "print of (list_remove_at of [[1, 2], 1])"} */
    env_set_local_owned(env, "list_remove_at", make_builtin(builtin_list_remove_at));
    /* @api {"name": "list_insert_at", "section": "lists-append", "signature": "`list_insert_at of [list, index, value]`", "summary": "Insert value at index, shift tail up (mutates) — dual of `list_remove_at`. `index == len` appends; indices outside [0, length] raise `index_range`. Returns the list. Integer positions, lengths and counts accept integral floats; fractions or values outside the C int range raise `value` (N5).", "args": "`[list, index, value]`", "returns": "list", "example": "print of (list_insert_at of [[1, 3], 1, 2])"} */
    env_set_local_owned(env, "list_insert_at", make_builtin(builtin_list_insert_at));
    /* @api {"name": "list_index_of", "section": "lists-append", "signature": "`list_index_of of [list, value]` or `list_index_of of [buffer, value]`", "summary": "First zero-based index matching `value` under `==`, or int -1 when absent. Numeric equality is exact (N2). A shaped buffer uses flat row-major indices.", "args": "`[list, value]` or `[buffer, value]`", "returns": "num", "example": "print of (list_index_of of [buf_from_list of [1, 5, -7], 5])"} */
    env_set_local_owned(env, "list_index_of", make_builtin(builtin_list_index_of));
    /* @api {"name": "list_contains", "section": "lists-append", "signature": "`list_contains of [list, value]` or `list_contains of [buffer, value]`", "summary": "`true` if any list element or buffer cell equals `value` under `==`, else `false`. Lists and dictionaries compare by structure.", "args": "`[list, value]` or `[buffer, value]`", "returns": "bool", "example": "print of (list_contains of [buf_from_list of [1, 5, -7], 5])"} */
    env_set_local_owned(env, "list_contains", make_builtin(builtin_list_contains));
    /* @api {"name": "sort_by", "section": "lists-append", "signature": "`sort_by of [list, key_fn]`", "summary": "Stably sort list by numeric keys from key_fn, evaluated once per element; equal keys keep their input order on every platform. Returns a new sorted list", "args": "`[list, key_fn]`", "returns": "list", "example": "print of (sort_by of [[3, 1, 2], (x) => x])"} */
    env_set_local_owned(env, "sort_by", make_builtin(builtin_sort_by));
    /* @api {"name": "close_channel", "section": "concurrency-spawn", "signature": "`close_channel of channel`", "summary": "Close the channel. Wakes all blocked senders/receivers. Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5).", "args": "`channel`", "returns": "null", "example": "print of (close_channel of channel of 1)"} */
    env_set_local_owned(env, "close_channel", make_builtin(builtin_close_channel));
    /* @api {"name": "channel_closed", "section": "concurrency-spawn", "signature": "`channel_closed of channel`", "summary": "Returns `true` if closed, `false` otherwise. An unknown or reclaimed channel is closed (`true`). Requires a tagged channel. Handle ids and generations require exact integers (integral floats are accepted); fractions raise `value` before effects (N5).", "args": "`channel`", "returns": "bool", "example": "print of (channel_closed of channel of 1)"} */
    env_set_local_owned(env, "channel_closed", make_builtin(builtin_channel_closed));

    /* ---- Hash builtins (sha256, md5) ---- */
    register_hash_builtins(env);

#if EIGENSCRIPT_EXT_HTTP
    register_http_builtins(env);
#endif

#if EIGENSCRIPT_EXT_DB
    register_db_builtins(env);
#endif

#if EIGENSCRIPT_EXT_NET
    register_net_builtins(env);
#endif



#if EIGENSCRIPT_EXT_GFX
    register_gfx_builtins(env);
#endif

    /* All entry points share this registration order, including embedders.
     * Freestanding builds link a no-op store registrar. */
    register_store_builtins(env);

    /* ---- Host-only builtins (#741): one registrar, whole-TU gated ---- */
    register_host_builtins(env);

    /* Everything bound above this line is the language; everything bound after
     * it belongs to whatever program is running. See eigs_is_registered_builtin. */
    /* Every per-connection worker EigsState runs this registrar concurrently
     * (http_conn_thread), all writing the same count; a plain store is a data
     * race under TSan (#1137). Relaxed atomics: the value is identical from
     * every writer and the reader only needs a consistent int. */
    __atomic_store_n(&g_builtin_binding_count, env->count, __ATOMIC_RELAXED);

}

/* The host and imported namespaces are siblings. Both see builtins
 * through their parent, but program bindings never cross between them. */
Env *eigs_global_env_create(void) {
    Env *layer = env_new(NULL);
    register_builtins(layer);
    Env *global = env_new(layer);
    /* Workers can reach both environments. Only roots are auto-marked. */
    env_mark_shared(global);
    g_builtin_env = layer;
    g_global_env = global;
    return global;
}
