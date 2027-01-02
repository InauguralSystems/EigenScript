/*
 * EigenScript Native Bootstrap Runtime
 * Core: tokenizer + parser + evaluator + builtins
 * Compiles with: gcc -O2 -o eigenscript eigenscript.c -lm -lpthread
 */

#include <float.h>   /* DBL_EPSILON — the #422 raw-step fp-noise floor */
#include "env_flag.h"
#include "eigenscript.h"
#include "dict_hash.h"
#include "vm.h"   /* EigsChunk layout: the cycle collector traverses
                   * fn -> chunk -> env_cache / functions[] edges */
#include <pthread.h>
#if !EIGENSCRIPT_FREESTANDING && !defined(_WIN32) && !defined(__CYGWIN__)
#include <sys/uio.h>   /* writev: eprint's line and newline in one write */
#endif

/* #298 follow-up: surface use-after-recycle on the per-thread Value NUM
 * freelist to Valgrind. A NUM whose refcount hits 0 is recycled (not freed),
 * so ASan — and un-annotated Valgrind — see it as
 * still-allocated: a stale incref/decref on a prematurely-recycled object is
 * invisible. We poison just the REFCOUNT field NOACCESS while the object sits on
 * the freelist (it's the field a dangling refcount op touches, it's separate
 * from the link stored in v->data, and it's reset on
 * reuse so re-defining it is clean). Gated behind EIGS_VALGRIND (`make
 * valgrind`); no-op, zero cost in normal/release/asan builds. */
#ifdef EIGS_VALGRIND
#include <valgrind/memcheck.h>
#define EIGS_VG_NOACCESS(p, n) VALGRIND_MAKE_MEM_NOACCESS((p), (n))
#define EIGS_VG_DEFINED(p, n)  VALGRIND_MAKE_MEM_DEFINED((p), (n))
#else
#define EIGS_VG_NOACCESS(p, n) ((void)0)
#define EIGS_VG_DEFINED(p, n)  ((void)0)
#endif

/* HTTP server globals and health thread are in ext_http.c.
 *
 * The control-flow/error-state TLS globals (g_return_val, g_returning,
 * g_breaking, g_continuing, g_parse_errors, g_error_msg,
 * g_first_error_line, g_first_error_msg, g_has_error, g_try_depth,
 * g_error_value) now live as fields on `eigs_current` (EigsThread, see
 * eigenscript.h). The g_* identifiers are macros that expand to
 * `eigs_current->field`. */

/* Earliest syntax/parse error of the current tokenize+parse pass, captured
 * for consumers that can't see the parser's stderr (the LSP, which turns
 * it into a publishDiagnostics squiggle). Lexing runs over the whole source
 * before parsing, so phase order is not source order: compare source lines
 * here and keep the lower one. Lexer call sites pass their tracked source
 * columns and lengths; legacy call sites without a trustworthy column still
 * retain the first writer on an equal-line tie. Reset at the top of
 * tokenize(). g_first_error_line is 1-based and 0 when no source error has
 * been recorded. g_first_error_col_known is an EigsThread field like its
 * four siblings (#955) — per-context, so two EigsStates on one thread
 * cannot cross-read known-ness. */

static void record_first_error(int line, int col, int len, const char *code,
                               const char *msg, int from_lexer, int on_synth) {
    int candidate_col_known = col >= 0 && len > 0;
    if (g_first_error_line > 0) {
        if (line <= 0 || line > g_first_error_line) return;
        if (line == g_first_error_line) {
            /* A token the f-string lowering synthesized exists only because
             * the lexer lowered that f-string; once the lexer has failed on
             * this line (e.g. its nesting limit), an error on that
             * scaffolding is the lexer error's cascade, however early its
             * column (#1244). Errors on real source tokens still compete by
             * column. */
            if (g_first_error_from_lexer && on_synth) return;
            if (!g_first_error_col_known || !candidate_col_known ||
                col >= g_first_error_col) return;
        }
    }
    g_first_error_code = code;
    g_first_error_line = line;
    g_first_error_col = candidate_col_known ? col : 0;
    g_first_error_len = len;
    g_first_error_col_known = candidate_col_known;
    g_first_error_from_lexer = from_lexer;
    /* Cut on a character boundary: the LSP publishes this text (#1336). */
    eigs_utf8_sanitize(g_first_error_msg, sizeof(g_first_error_msg),
                       msg ? msg : "syntax error");
}

void eigs_record_first_error_code_at(int line, int col, int len,
                                     const char *code, const char *msg) {
    record_first_error(line, col, len, code, msg, 0, 0);
}

void eigs_record_synth_error_code_at(int line, int col, int len,
                                     const char *code, const char *msg) {
    record_first_error(line, col, len, code, msg, 0, 1);
}

void eigs_record_lexer_error_at(int line, int col, int len, const char *msg) {
    record_first_error(line, col, len, "E002", msg, 1, 0);
}

void eigs_record_first_error_at(int line, int col, int len, const char *msg) {
    eigs_record_first_error_code_at(line, col, len, "E002", msg);
}

void eigs_record_first_error(int line, const char *msg) {
    eigs_record_first_error_at(line, -1, 0, msg);
}

/* An owned throw or a runtime diagnostic captured before frame unwind.
 * A handler takes ownership. Replacement and uncaught cleanup release it. */
void eigs_clear_error_value(void) {
    if (g_error_value) {
        val_decref(g_error_value);
        g_error_value = NULL;
    }
}

/* Defined in vm.c; prints the live call stack for uncaught errors.
 * Safe to call when no VM is active (it no-ops). */
void vm_print_stack_trace(FILE *out);
const char *vm_current_file(void);

/* #2693: Only the human-readable front-end diagnostics are optional.
 * A quiet parse still records errors, and never changes another thread's
 * output or hides a runtime or fatal report. The front end can also run
 * without an attached EigsThread (e.g. tooling). */
static __thread unsigned g_diag_suppress_depth;

void eigs_diag_suppress_begin(void) {
    g_diag_suppress_depth++;
}

void eigs_diag_suppress_end(void) {
    g_diag_suppress_depth--;
}

FILE *eigs_diag_stream(void) {
    /* After a heap-cap stop (which printed its own line) the partial
     * unit's syntax errors are noise. */
    if (eigs_current && eigs_current->compile_heap_stop) return NULL;
    return g_diag_suppress_depth ? NULL : stderr;
}

#if !EIGENSCRIPT_FREESTANDING
static pthread_mutex_t g_stderr_write_mu = PTHREAD_MUTEX_INITIALIZER;
#endif
#if !EIGENSCRIPT_FREESTANDING && !defined(_WIN32) && !defined(__CYGWIN__)

/* Every byte of the iovecs to fd, resuming after a short write or EINTR. */
static int stderr_writev_all(int fd, struct iovec *iov, int cnt) {
    while (cnt > 0) {
        ssize_t w = writev(fd, iov, cnt);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        while (cnt > 0 && EIGS_NARROW(size_t, w) >= iov->iov_len) {
            w -= EIGS_NARROW(ssize_t, iov->iov_len);
            iov++;
            cnt--;
        }
        if (cnt > 0) {
            iov->iov_base = (char *)iov->iov_base + w;
            iov->iov_len -= EIGS_NARROW(size_t, w);
        }
    }
    return 0;
}
#endif

/* Serialize the entire line, including retries after short writes, even
 * past PIPE_BUF. eprint and ewrite share this lock. Return -1 with errno on error. */
int eigs_stderr_write(const char *s, size_t len, int newline) {
    int rc;
#if !EIGENSCRIPT_FREESTANDING
    int saved_errno;
#if !defined(_WIN32) && !defined(__CYGWIN__)
    struct iovec iov[2] = {
        { .iov_base = (void *)s, .iov_len = len },
        { .iov_base = (void *)"\n", .iov_len = 1 },
    };
#endif
    pthread_mutex_lock(&g_stderr_write_mu);
    fflush(stderr);   /* earlier stdio stderr output first */
#if defined(_WIN32) || defined(__CYGWIN__)
    rc = fwrite(s, 1, len, stderr) != len || (newline && fputc('\n', stderr) == EOF) ||
         fflush(stderr) == EOF ? -1 : 0;
#else
    rc = stderr_writev_all(STDERR_FILENO, iov, newline ? 2 : 1);
#endif
    saved_errno = errno;
    pthread_mutex_unlock(&g_stderr_write_mu);
    errno = saved_errno;
#else
    for (size_t i = 0; i < len; i++)
        if (putc(eigs_char_byte(s[i]), stderr) == EOF) return -1;
    rc = (newline && putc('\n', stderr) == EOF) || fflush(stderr) == EOF ? -1 : 0;
#endif
    return rc;
}

/* In JSON mode, the caller reports the recorded error once. */
void eigs_json_parse_silence_begin(EigsStderrSilence *guard) {
    guard->active = g_json_diagnostics;
    if (guard->active) eigs_diag_suppress_begin();
}

void eigs_json_parse_silence_end(EigsStderrSilence *guard) {
    if (guard->active) eigs_diag_suppress_end();
    guard->active = 0;
}

/* #406: kind → the string `catch` sees in the bound dict's "kind" field.
 * Table order tracks the ErrKind enum. */
const char* err_kind_name(ErrKind k) {
    switch (k) {
        case EK_INTERNAL:       return "internal";
        case EK_UNDEFINED_NAME: return "undefined_name";
        case EK_TYPE:           return "type_mismatch";
        case EK_VALUE:          return "value";
        case EK_INDEX:          return "index_range";
        case EK_PARSE:          return "parse";
        case EK_IO:             return "io";
        case EK_LIMIT:          return "limit";
        case EK_SANDBOX:        return "sandbox";
        case EK_INTERRUPT:      return "interrupt";
        case EK_ASSERT:         return "assert";
        case EK_DEADLOCK:       return "deadlock";
        case EK_USER:           return "user";
    }
    return "internal";
}

int err_kind_from_name(const char *name, ErrKind *out) {
    if (!name) return 0;
    for (ErrKind k = EK_INTERNAL; k <= EK_USER; k++) {
        if (strcmp(name, err_kind_name(k)) == 0) {
            if (out) *out = k;
            return 1;
        }
    }
    return 0;
}

void rt_error(ErrKind kind, int line, const char *fmt, ...) {
    char tmp[3900];
    va_list args;
    va_start(args, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
    /* Tolerate a trailing newline in the format (some call sites carried one
     * over from fprintf): the "Error path:N:" frame and the stderr write add
     * their own, and a trailing \n would also leak into a caught error's text. */
    size_t _tl = strlen(tmp);
    if (_tl > 0 && tmp[_tl - 1] == '\n') tmp[_tl - 1] = '\0';
    /* Builtins raise with line 0 (they don't carry source positions);
     * stamp the VM's live line so both the printed frame and the caught
     * dict's `line` point at the failing statement instead of 0. */
    if (line == 0) line = vm_current_line();
    /* #965 (fix5): an actual sandbox policy refusal is a property of the RUN,
     * not of one raise. Record the FIRST one per armed run in state the VM
     * catch path cannot clear (CHECK_ERROR only clears g_has_error), so
     * builtin_sandbox_run still reports {ok:0} with this refusal's own
     * kind/message/line after untrusted code catches it. Ordinary errors —
     * including a caught throw() — never arm this record, so they cannot
     * suppress a later refusal's diagnostic either. Deliberately independent
     * of the error latch below: an earlier latched ordinary error must not
     * keep a refusal out of the record. */
    if (eigs_current && g_sandbox_active && kind == EK_SANDBOX &&
        !g_sandbox_refusal) {
        g_sandbox_refusal = 1;
        g_sandbox_refusal_kind = EIGS_NARROW(int, kind);
        g_sandbox_refusal_line = line;
        snprintf(g_sandbox_refusal_file, sizeof(g_sandbox_refusal_file),
                 "%s", vm_current_file());
        snprintf(g_sandbox_refusal_msg, sizeof(g_sandbox_refusal_msg),
                 "%s", tmp);
    }
    /* A sandboxed producer may keep working in the same C call after a
     * refused allocation. Keep that call's first diagnostic stable across
     * every later rt_error until a catch consumes it (#2538), while leaving
     * ordinary non-sandbox errors with their existing last-write behavior.
     * The latch holds only while that first error is still pending: a catch
     * clears g_has_error (CHECK_ERROR), and the next error is then recorded
     * as itself. Keeping the test here, off the VM's catch path, leaves
     * CHECK_ERROR untouched: a reset there cost bench_idxset (JIT) Ir. */
    if (eigs_current && g_sandbox_active && g_sandbox_error_latched && g_has_error) {
        return;
    }
    const char *file = vm_current_file();
    snprintf(g_error_file, sizeof(g_error_file), "%s", file);
    /* The structured message is deliberately location-free.  Source identity
     * has its own file/line fields; only the uncaught stderr header combines
     * them for people reading a traceback. */
    snprintf(g_error_raw, sizeof(g_error_raw), "%s", tmp);
    snprintf(g_error_msg, sizeof(g_error_msg), "Error %s:%d: %s", file, line, tmp);
    g_error_kind = EIGS_NARROW(int, kind);
    g_error_line = line;
    if (eigs_current && g_sandbox_active) g_sandbox_error_latched = 1;
    g_has_error = 1;
    eigs_clear_error_value();   /* a new error supersedes any thrown value */
    if (!vm_error_has_handler() && !(eigs_current && g_sandbox_active)) {
        /* #407 residual: when the VM is mid-dispatch, defer the uncaught
         * print to CHECK_ERROR, which knows the failing instruction's
         * bytecode offset and can add a source excerpt + column caret.
         * Same print decision, same content prefix — the excerpt is
         * inserted between the message and the stack trace. Outside
         * dispatch (embed API, teardown) print immediately as before.
         * sandbox_run is itself the catcher at the C boundary: it consumes
         * g_has_error into its structured result after vm_execute returns, so
         * an error raised in an otherwise handler-free sandbox is not an
         * uncaught error and must not be printed on the way to that boundary. */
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
}

/* Keep the established first-NaN diagnostic for strict arithmetic and
 * existing finite data readers. Default arithmetic retains the IEEE result. */
void eigs_strict_nan_raise(const char *who) {
    rt_error(EK_VALUE, 0, "%s: result is not a number (NaN has no defined value)",
             who ? who : "arithmetic");
}
double eigs_math_nonfinite(double x, const char *who) {
    g_math_flags |= isnan(x) ? EIGS_MATH_INVALID : EIGS_MATH_OVERFLOW;
    if (g_strict_arithmetic && !g_has_error) {
        if (isnan(x)) eigs_strict_nan_raise(who);
        else rt_error(EK_VALUE, 0, "%s: non-finite arithmetic result (infinity)",
                      who ? who : "arithmetic");
    }
    /* R2.4: boxed arithmetic temporaries are valid too. Normalize on this
     * already-cold result path before a reuse store can retain NaN payloads.
     * The single slot writer owns the only NaN payload policy. */
    EigsSlot canonical = slot_from_f64(x);
    return SLOT_F64_RAW(canonical);
}

const char* tok_type_name(TokType t) {
    switch (t) {
        case TOK_NUM: return "number";
        case TOK_STR: return "string";
        case TOK_IDENT: return "identifier";
        case TOK_IS: return "'is'";
        case TOK_OF: return "'of'";
        case TOK_DEFINE: return "'define'";
        case TOK_AS: return "'as'";
        case TOK_IF: return "'if'";
        case TOK_ELSE: return "'else'";
        case TOK_ELIF: return "'elif'";
        case TOK_LOOP: return "'loop'";
        case TOK_WHILE: return "'while'";
        case TOK_RETURN: return "'return'";
        case TOK_AND: return "'and'";
        case TOK_OR: return "'or'";
        case TOK_NOT: return "'not'";
        case TOK_FOR: return "'for'";
        case TOK_IN: return "'in'";
        case TOK_NULL: return "'null'";
        case TOK_TRUE: return "'true'";
        case TOK_FALSE: return "'false'";
        case TOK_UNOBSERVED: return "'unobserved'";
        case TOK_REPORT: return "'report'";
        case TOK_REPORT_VALUE: return "'report_value'";
        case TOK_LOCAL: return "'local'";
        case TOK_PLUS: return "'+'";
        case TOK_MINUS: return "'-'";
        case TOK_STAR: return "'*'";
        case TOK_SLASH: return "'/'";
        case TOK_SLASH_SLASH: return "'//'";
        case TOK_SLASH_SLASH_EQ: return "'//='";
        case TOK_PERCENT: return "'%'";
        case TOK_LT: return "'<'";
        case TOK_GT: return "'>'";
        case TOK_LE: return "'<='";
        case TOK_GE: return "'>='";
        case TOK_EQ: return "'=='";
        case TOK_NE: return "'!='";
        case TOK_ASSIGN: return "'='";
        case TOK_LPAREN: return "'('";
        case TOK_RPAREN: return "')'";
        case TOK_LBRACKET: return "'['";
        case TOK_RBRACKET: return "']'";
        case TOK_COMMA: return "','";
        case TOK_COLON: return "':'";
        case TOK_DOT: return "'.'";
        case TOK_LBRACE: return "'{'";
        case TOK_RBRACE: return "'}'";
        case TOK_NEWLINE: return "newline";
        case TOK_INDENT: return "indent";
        case TOK_DEDENT: return "dedent";
        case TOK_EOF: return "end of file";
        case TOK_TRY: return "'try'";
        case TOK_CATCH: return "'catch'";
        case TOK_BREAK: return "'break'";
        case TOK_CONTINUE: return "'continue'";
        case TOK_IMPORT: return "'import'";
        case TOK_MATCH: return "'match'";
        case TOK_CASE: return "'case'";
        case TOK_PIPE: return "'|>'";
        case TOK_ARROW: return "'=>'";
        case TOK_AMP: return "'&'";
        case TOK_BITOR: return "'|'";
        case TOK_CARET: return "'^'";
        case TOK_SHL: return "'<<'";
        case TOK_SHR: return "'>>'";
        case TOK_TILDE: return "'~'";
        case TOK_PLUS_EQ: return "'+='";
        case TOK_MINUS_EQ: return "'-='";
        case TOK_STAR_EQ: return "'*='";
        case TOK_SLASH_EQ: return "'/='";
        case TOK_PERCENT_EQ: return "'%='";
        case TOK_AMP_EQ: return "'&='";
        case TOK_BITOR_EQ: return "'|='";
        case TOK_CARET_EQ: return "'^='";
        case TOK_SHL_EQ: return "'<<='";
        case TOK_SHR_EQ: return "'>>='";
        default: return "?";
    }
}

/* #869: the interrogative words, in AST_INTERROGATE kind order. Shared by
 * lint's W019 and the compiler's discarded-statement check so the two cannot
 * name different words for the same kind. */
const char* eigs_interrogative_word(int kind) {
    static const char *words[] = {"what", "who", "when", "where", "why", "how"};
    return (kind >= 0 && kind <= 5) ? words[kind] : "prev";
}

const char* val_type_name(ValType t) {
    switch (t) {
        case VAL_FLOAT: return "num";
        case VAL_INT: return "num";     /* #1758 (B): one number type at the surface */
        case VAL_STR: return "str";
        case VAL_LIST: return "list";
        case VAL_FN: return "fn";
        case VAL_BUILTIN: return "builtin";
        case VAL_NULL: return "null";
        case VAL_DICT: return "dict";
        case VAL_WEAK: return "weak";
        case VAL_BYTES: return "byte_buffer";
        case VAL_BUFFER: return "buffer";
        case VAL_TEXT_BUILDER: return "text_builder";
        case VAL_BOOL: return "bool";
        /* No `default:` — -Werror=switch (Makefile CFLAGS) makes a new
         * ValType a build error here instead of printing "?". */
    }
    return "?";   /* unreachable for valid ValType values */
}
/* g_global_env is an EigsState field — see eigenscript.h bridge macros. */


/* Forward declarations for hash helpers (used by dict and env). */
uint32_t env_hash_name(const char *name);
static void env_hash_init(EnvHash *ht, int cap, const uint64_t *key);
void env_hash_insert(EnvHash *ht, uint32_t h, int idx);
static void env_hash_rebuild(EnvHash *ht, char **names, int count, int is_dict);
static int env_hash_find(const EnvHash *ht, const char *name, uint32_t h, char **names);
static int env_hash_remove(EnvHash *ht, const char *name, uint32_t h, char **names);
static void dict_compact(Value *dict);
static void env_intern_scope_remove(char *name);

/* ================================================================
 * VALUE CONSTRUCTORS
 * ================================================================ */

/* NUM_FREELIST_CAP / ENV_NAME_INTERN_BUCKETS and the EnvNameIntern typedef
 * live in eigenscript.h so EigsThread can carry the NUM freelist head + intern
 * table inline. The g_num_freelist / g_env_name_interns
 * identifiers are bridge macros — same access syntax, one extra TLS
 * deref through eigs_current. */

/* Refcount-aware teardown. Called by val_decref when refcount hits 0.
 * Children are val_decref'd (not recursively freed), so shared values
 * tracked by refcount elsewhere stay alive. */
/* ---- Observer system (moved from eval.c) ---- */

/* #262 Phase-3 D: scalar entropy of a number, factored out so the slot
 * observer can update from a raw immediate double without materializing a
 * Value (the default path no longer promotes observed nums to tracked
 * pointers). Single source of truth for the VAL_FLOAT entropy formula. */
static double entropy_of_num(double num) {
    /* #412: unity is the HORIZON, not a home point. The binary-entropy
     * formula is smooth and maximal at |x| = 1 (p = 0.5, H = 1.0); the old
     * `x == 1.0 -> 0.0` special case inverted it, so a value placed exactly
     * at 1.0 read as converged while 1.0000001 read as maximally entropic —
     * a discontinuity the formula never had. |x| = 0 keeps H = 0 (p = 1,
     * the guard below), which IS the formula's limit there. */
    double x = fabs(num);
    if (x == 0.0) return 0.0;
    double p = 1.0 / (1.0 + x);
    if (p <= 0.0 || p >= 1.0) return 0.0;
    return -(p * log2(p) + (1.0-p) * log2(1.0-p));
}

/* #412: `how` — deadband-normalized settledness of the last observed step.
 * 1.0 = the last assignment moved entropy not at all; 0.0 = it moved by the
 * settle deadband (g_obs_dh_zero, the same threshold the converged window
 * uses) or more; linear in between. A pure function of the recorded dH, so
 * `how is x at L` reads identically from tape history — no new record kind.
 * (The old 1 - entropy/last_entropy was degenerate: the observer refreshes
 * last_entropy to entropy on every push, so it read 0 or 1 only.) */
double observer_settledness_dh(double dH) {
    double r = fabs(dH) / g_obs_dh_zero;
    if (r > 1.0) r = 1.0;
    return 1.0 - r;
}

/* Shannon entropy over a counted byte string (256-bin frequency count). */
static double entropy_of_bytes(const char *sp, size_t len) {
    size_t freq[256] = {0};
    for (size_t i = 0; i < len; i++) freq[eigs_char_byte(sp[i])]++;
    if (len == 0) return 0.0;
    double h = 0.0;
    for (int i = 0; i < 256; i++) {
        if (freq[i] > 0) { double p = (double)freq[i] / len; h -= p * log2(p); }
    }
    return h;
}

static double compute_entropy_impl(Value *v);

/* A container child contributes only its own size term: the walk STOPS at a
 * reference. This is the rule VAL_BUFFER and VAL_TEXT_BUILDER have always
 * used — they hold raw bytes/doubles, so there were never child Values to
 * recurse into — and #685 extends it to the two types that could. A dict
 * holding a 5-element list now measures exactly as one holding a 5-element
 * buffer.
 *
 * Consequences, all of them the point:
 *  - cost is O(own size), never O(reachable), so a short-lived binding that
 *    references a large structure is no longer quadratic (#685: 4.93s -> 0.06s
 *    at N=8000, and linear rather than merely faster);
 *  - cycles and shared substructure are STRUCTURALLY unreachable rather than
 *    defended against, which is why #571's visited set and the depth-64 cap
 *    are gone rather than ported;
 *  - the promise shrinks to one the runtime can keep. Deep semantics claimed a
 *    container's entropy reflected everything it reached, but nothing
 *    re-observed a binding when a referenced structure was mutated, so that
 *    claim was already broken on the first in-place write (measured: 6.2M
 *    mutations onto already-summarized values per fleet run). */
static double ent_child(Value *c) {
    if (c && (c->type == VAL_LIST || c->type == VAL_DICT)) {
        int n = (c->type == VAL_LIST) ? c->data.list.count : c->data.dict.count;
        return log2((double)n + 1.0);
    }
    return compute_entropy_impl(c);
}

static double ent_child_slot(EigsSlot s) {
    if (slot_is_f64(s)) return entropy_of_num(SLOT_F64_RAW(s));
    /* #1758: an int is observed as its double until round 3 (design 7). */
    if (slot_is_smi(s)) return entropy_of_num((double)slot_smi_val(s));
    return ent_child(eigs_slot_ref(s));
}

static double compute_entropy_impl(Value *v) {
    if (!v) return 0.0;
    switch (v->type) {
        case VAL_NULL: return 0.0;
        case VAL_FLOAT: return entropy_of_num(VAL_F64_RAW(v));
        /* #1758 R1.2a (design 7): an int's entropy is its double's; it joins
         * the numeric channel when ints exist (R1.3). */
        case VAL_INT: return entropy_of_num((double)VAL_I64_RAW(v));
        case VAL_STR:      return entropy_of_bytes(v->data.str, val_str_len(v));
        case VAL_LIST: {
            if (v->data.list.count == 0) return 0.0;
            double sum = 0.0;
            for (int i = 0; i < v->data.list.count; i++)
                sum += ent_child_slot(list_slot(v, i));
            return sum / v->data.list.count + log2((double)v->data.list.count + 1.0);
        }
        case VAL_DICT: {
            /* Observation can use local exports, but must never demand a
             * foreign container just because the gate opened. */
            eigs_module_ns_sync_keys(v);
            if (v->data.dict.count == 0) return 0.0;
            double sum = 0.0;
            DICT_FOR_EACH(v, i)
                sum += ent_child_slot(dict_value_slot(v, i));
            return sum / v->data.dict.count + log2((double)v->data.dict.count + 1.0);
        }
        case VAL_WEAK:
        case VAL_FN: return 1.0;          /* #708: a constant, so dH never moves */
        case VAL_BUILTIN:
            /* #1060 follow-up (ouroboros#193): a NAMED native function is a
             * user function to the observer too -- the AOT's compiled `h`
             * bound to a name must observe like the VM's VAL_FN (entropy 1.0),
             * not like a runtime builtin. The constants are unchanged. */
            return eigs_native_fn_name(v->data.builtin) ? 1.0 : 0.0;
        case VAL_BYTES: return log2((double)v->data.bytes.count + 1.0);
        case VAL_BUFFER: return log2((double)v->data.buffer.count + 1.0);
        case VAL_TEXT_BUILDER: return log2((double)v->data.text_builder.len + 1.0);
        /* #1637: a bool is one bit. false sits at 0.0 and true at 1.0, the
         * binary-entropy floor and ceiling — the values entropy_of_num gave
         * the 0/1 a comparison used to produce, so a flag binding's entropy
         * trajectory is unchanged. No existing constant moves. */
        case VAL_BOOL: return v->data.boolean ? 1.0 : 0.0;
    }
    /* No `default:` above, and no fallthrough value here: with -Werror=switch a
     * new ValType is a BUILD failure at this switch rather than a silent 0.0.
     * A plausible number for a type nobody measured is the worst outcome — it
     * reads as "perfectly quiet" and pins dH at 0, so the binding classifies
     * `equilibrium` no matter what it does. Reaching here at runtime means a
     * corrupted type tag. */
    fprintf(stderr, "eigenscript: compute_entropy: unhandled ValType %d\n", EIGS_NARROW(int, v->type));
    abort();
}

double compute_entropy(Value *v) {
    return compute_entropy_impl(v);
}

/* Query paths refresh a module namespace before taking g_module_env_lock, then
 * call this while holding that non-recursive lock.  Namespace writes update
 * the dict mirror in the same hold (#1161), so the refreshed mirror remains
 * current and safe to walk here.
 * This fold allocates nothing; in particular it cannot enter the cycle
 * collector while the module-env lock is held. */
double compute_entropy_locked(Value *v) {
    if (!v || v->type != VAL_DICT || !v->module_ns)
        return compute_entropy_impl(v);
    if (v->data.dict.count == 0) return 0.0;
    double sum = 0.0;
    DICT_FOR_EACH(v, i)
        sum += ent_child_slot(dict_value_slot(v, i));
    return sum / v->data.dict.count +
           log2((double)v->data.dict.count + 1.0);
}


/* ===== #262 slot-keyed observer (the only observer model) =====
 *
 * Observer trajectory state lives on a per-binding ObserverSlot (env + slot
 * index), not on the recyclable Value object. Updated EAGERLY at assignment
 * time (no dirty/lazy step): the variable's own value sequence is observed
 * regardless of which Value object backs it, so an iterate built through
 * aliasing temps tracks correctly. This is what fixed #262 — the value-path
 * observer model (state on the Value) was removed in Step E. */

/* A trajectory snapshot supplied to classify can override the fixed depth. */
static inline int obs_win(const ObserverSlot *s) {
    if (s && s->win_override) return s->win_override;
    return OBSERVER_WINDOW_N;
}
int observer_slot_window(const ObserverSlot *s) { return obs_win(s); }

/* Only the newest samples up to the effective depth enter the classifier. */
static inline size_t obs_dh_count(const ObserverSlot *s) {
    size_t n = EIGS_NARROW(size_t, obs_win(s));
    return s->dh_window_count < n ? s->dh_window_count : n;
}
static inline size_t obs_v_count(const ObserverSlot *s) {
    size_t n = EIGS_NARROW(size_t, obs_win(s));
    return s->v_window_count < n ? s->v_window_count : n;
}
static inline size_t obs_eq_count(const ObserverSlot *s) {
    size_t n = EIGS_NARROW(size_t, obs_win(s));
    return s->eq_window_count < n ? s->eq_window_count : n;
}

static void observer_slot_eq_ensure(ObserverSlot *s, int n) {
    if (s->eq_window && s->eq_cap >= n) return;
    uint8_t *nw = xcalloc(EIGS_NARROW(size_t, n), sizeof(*nw));
    int cnt = s->eq_window ? s->eq_window_count : 0;
    if (cnt > n) cnt = n;
    for (int i = cnt - 1; i >= 0; i--) {
        int old = EIGS_NARROW(int, s->eq_window_head) - cnt + i;
        while (old < 0) old += s->eq_cap;
        nw[i] = s->eq_window[old];
    }
    free(s->eq_window);
    s->eq_window = nw;
    s->eq_cap = EIGS_NARROW(uint8_t, n);
    s->eq_window_count = EIGS_NARROW(uint8_t, cnt);
    s->eq_window_head = EIGS_NARROW(uint8_t, cnt % n);
}

#define OBSERVER_EQ_SNAPSHOT_MAX_UNITS 4096

static int observer_eq_charge(size_t *units, size_t add) {
    if (add > OBSERVER_EQ_SNAPSHOT_MAX_UNITS - *units) return 0;
    *units += add;
    return 1;
}

/* Bound the extra work equality observation adds to an assignment.  This is
 * deliberately a read-only, short-circuiting walk: assignment is already a
 * writer, but shared values may concurrently be read, and observer probing
 * must not hide normalization or caching writes in this traversal. */
static int observer_eq_within_budget(Value *v, size_t *units, int depth) {
    if (!v) return 1;
    if (!observer_eq_charge(units, 1)) return 0;
    /* The general-purpose clone shares containers beyond its depth bound.
     * Sharing here would turn a snapshot back into an alias, so refuse it. */
    if (depth > 64) return 0;
    /* A closure is an owning edge into its environment.  ObserverSlot is not
     * a GC edge, so it must never retain one (including inside a container). */
    if (v->type == VAL_FN || v->type == VAL_BUILTIN) return 0;
    if (v->type == VAL_LIST) {
        for (int i = 0; i < v->data.list.count; i++) {
            EIGS_VIEW(child);
            if (!observer_eq_within_budget(list_get_view(v, i, &child), units, depth + 1))
                return 0;
        }
    } else if (v->type == VAL_DICT) {
        /* Prepare nested mirrors too. Copy exactly the projection checked
         * here, without refreshing bindings between the budget and copy. */
        eigs_module_ns_sync_keys(v);
        DICT_FOR_EACH(v, i) {
            if (!observer_eq_charge(units, strlen(v->data.dict.keys[i]))) return 0;
            EIGS_VIEW(child);
            if (!observer_eq_within_budget(dict_value_get_view(v, i, &child), units, depth + 1))
                return 0;
        }
    } else if (v->type == VAL_STR) {
        if (!observer_eq_charge(units, val_str_len(v))) return 0;
    } else if (v->type == VAL_BYTES) {
        if (!observer_eq_charge(units, EIGS_NARROW(size_t, v->data.bytes.count))) return 0;
    } else if (v->type == VAL_BUFFER) {
        if (!observer_eq_charge(units, EIGS_NARROW(size_t, v->data.buffer.count))) return 0;
    } else if (v->type == VAL_TEXT_BUILDER) {
        if (!observer_eq_charge(units, v->data.text_builder.len)) return 0;
    }
    return 1;
}

/* Shared structural reflexivity test (R1.6z-D2), defined with equality below. */
static int equal_structure_reflexive(Value *root);

/* Equality used only by observer bookkeeping.  Unlike language equality it
 * cannot raise (notably num-vs-bool), set g_has_error, normalize buffers, or
 * synchronize module namespaces.  Observer snapshots are ordinary detached
 * values, and unsupported/deep values are refused before reaching here. */
static int values_equal_for_observation(Value *a, Value *b, int depth) {
    if (a == b && (!a || a->type != VAL_FLOAT)) {
        if (a && (a->type == VAL_LIST || a->type == VAL_DICT || a->type == VAL_BUFFER))
            return equal_structure_reflexive(a);
        return 1;
    }
    if (!a || !b || depth > 64) return 0;
    if (a->type != b->type) {
        /* N2 applies to numeric elements inside the equality snapshots too.
         * Keep this observer-only comparison non-raising for every other
         * kind pair, especially number/bool. */
        if (a->type == VAL_INT && b->type == VAL_FLOAT)
            return eigs_cmp_int_float(VAL_I64_RAW(a), VAL_F64_RAW(b)) == 0;
        if (a->type == VAL_FLOAT && b->type == VAL_INT)
            return eigs_cmp_int_float(VAL_I64_RAW(b), VAL_F64_RAW(a)) == 0;
        return 0;
    }
    switch (a->type) {
        case VAL_FLOAT: return VAL_F64_RAW(a) == VAL_F64_RAW(b);
        case VAL_INT: return VAL_I64_RAW(a) == VAL_I64_RAW(b);
        case VAL_STR: return val_str_cmp(a, b) == 0;
        case VAL_NULL: return 1;
        case VAL_BOOL: return a->data.boolean == b->data.boolean;
        case VAL_LIST:
            if (a->data.list.count != b->data.list.count) return 0;
            for (int i = 0; i < a->data.list.count; i++) {
                EIGS_VIEW(av); EIGS_VIEW(bv);
                if (!values_equal_for_observation(list_get_view(a, i, &av),
                        list_get_view(b, i, &bv), depth + 1)) return 0;
            }
            return 1;
        case VAL_DICT:
            if (a->data.dict.count != b->data.dict.count) return 0;
            DICT_FOR_EACH(a, i) {
                EIGS_VIEW(av); EIGS_VIEW(bv);
                int j = -1;
                /* Do not call a lookup path which may synchronize or rebuild
                 * a namespace/hash: observation is deliberately side-effect
                 * free, and snapshots are capped so this bounded scan is OK. */
                DICT_FOR_EACH(b, k)
                    if (strcmp(a->data.dict.keys[i], b->data.dict.keys[k]) == 0) {
                        j = k;
                        break;
                    }
                if (j < 0 || !values_equal_for_observation(
                        dict_value_get_view(a, i, &av),
                        dict_value_get_view(b, j, &bv), depth + 1)) return 0;
            }
            return 1;
        case VAL_BYTES:
            return a->data.bytes.count == b->data.bytes.count &&
                   !memcmp(a->data.bytes.data, b->data.bytes.data, EIGS_NARROW(size_t, a->data.bytes.count));
        case VAL_BUFFER:
            if (a->data.buffer.count != b->data.buffer.count) return 0;
            for (int i = 0; i < a->data.buffer.count; i++) {
                /* S10-D1 / R1.6z-D1: observe the stored IEEE values,
                 * never normalize the work area or alter math flags. */
                if (a->data.buffer.data[i] != b->data.buffer.data[i]) return 0;
            }
            return 1;
        case VAL_TEXT_BUILDER:
            return a->data.text_builder.len == b->data.text_builder.len &&
                   memcmp(a->data.text_builder.data, b->data.text_builder.data,
                          a->data.text_builder.len) == 0;
        case VAL_WEAK:
        case VAL_FN:
        case VAL_BUILTIN:
            return 0; /* identity was handled above */
    }
    return 0;
}

static void observer_slot_record_eq_bit(ObserverSlot *s, int n, int equal) {
    if (!s->eq_window || s->eq_cap < n) observer_slot_eq_ensure(s, n);
    s->eq_window[s->eq_window_head] = EIGS_NARROW(uint8_t, equal);
    if (++s->eq_window_head >= s->eq_cap) s->eq_window_head = 0;
    if (s->eq_window_count < s->eq_cap) s->eq_window_count++;
}

typedef struct {
    Value *snapshot;
    Value *identity;
    int within_budget;
} ObserverEqualitySnapshot;

static Value *observer_clone_prepared(Value *v);

/* Prepare outside env_shared_fold_lock. Refreshing namespace mirrors in
 * the budget walk takes the same non-recursive module lock. */
static ObserverEqualitySnapshot observer_equality_snapshot(Value *v) {
    ObserverEqualitySnapshot out = {0};
    if (v && (v->type == VAL_FN || v->type == VAL_BUILTIN)) {
        out.identity = v;
        return out;
    }
    size_t units = 0;
    if (!observer_eq_within_budget(v, &units, 0)) return out;
    out.within_budget = 1;
    out.snapshot = observer_clone_prepared(v);
    return out;
}

static void observer_slot_record_equality(ObserverSlot *s,
                                           ObserverEqualitySnapshot *next) {
    int n = obs_win(s);
    s->eq_seen = 1;
    if (next->identity) {
        if (s->eq_last || s->eq_identity_last)
            observer_slot_record_eq_bit(s, n, !s->eq_last &&
                                        s->eq_identity_last == next->identity);
        val_decref(s->eq_last);
        s->eq_last = NULL;
        s->eq_identity_last = next->identity; /* compare address; do not own */
        return;
    }
    if (!next->within_budget) {
        /* Refusal to judge: keep the predicate false until a later run of a
         * full window of bounded values, rather than silently falling back to
         * entropy or doing value-size-proportional observer work. */
        val_decref(s->eq_last);
        s->eq_last = NULL;
        s->eq_identity_last = NULL;
        s->eq_window_count = s->eq_window_head = 0;
        return;
    }
    if (s->eq_last || s->eq_identity_last)
        observer_slot_record_eq_bit(s, n, s->eq_last &&
                                    values_equal_for_observation(
                                        s->eq_last, next->snapshot, 0));
    /* Keep a private content snapshot, not a reference to the binding's
     * mutable container.  In particular, `append of [xs, k]; xs is xs` must
     * compare the post-append value with the pre-append contents.  Reuse the
     * existing bounded-depth copier rather than growing a second clone. */
    val_decref(s->eq_last);
    s->eq_last = next->snapshot;
    next->snapshot = NULL; /* ownership moved into the slot under the hold */
    s->eq_identity_last = NULL;
}

/* The ordinary interpreter/JIT path does not need a detached value: no other
 * thread can mutate the binding while this fold runs.  Keep the old direct
 * fold there, including making the snapshot only when the equality channel
 * actually accepts the value.  The shared path above must instead prepare
 * before taking env_shared_fold_lock (namespace refresh can take its lock). */
static void observer_slot_record_equality_local(ObserverSlot *s, Value *v) {
    int n = obs_win(s);
    s->eq_seen = 1;
    if (v && (v->type == VAL_FN || v->type == VAL_BUILTIN)) {
        if (s->eq_last || s->eq_identity_last)
            observer_slot_record_eq_bit(s, n, !s->eq_last &&
                                        s->eq_identity_last == v);
        val_decref(s->eq_last);
        s->eq_last = NULL;
        s->eq_identity_last = v;
        return;
    }
    size_t units = 0;
    if (!observer_eq_within_budget(v, &units, 0)) {
        val_decref(s->eq_last);
        s->eq_last = NULL;
        s->eq_identity_last = NULL;
        s->eq_window_count = s->eq_window_head = 0;
        return;
    }
    if (s->eq_last || s->eq_identity_last)
        observer_slot_record_eq_bit(s, n, s->eq_last &&
                                    values_equal_for_observation(s->eq_last,
                                                                 v, 0));
    Value *snapshot = observer_clone_prepared(v);
    val_decref(s->eq_last);
    s->eq_last = snapshot;
    s->eq_identity_last = NULL;
}

static int observer_slot_eq_settled(const ObserverSlot *s) {
    size_t n = EIGS_NARROW(size_t, observer_slot_window(s));
    if (!s || obs_eq_count(s) < n) return 0;
    for (size_t i = 0; i < n; i++) {
        int at = EIGS_NARROW(int, s->eq_window_head) - 1 - EIGS_NARROW(int, i);
        while (at < 0) at += s->eq_cap;
        if (!s->eq_window[at]) return 0;
    }
    return 1;
}

static double observer_slot_window_get(const ObserverSlot *s, size_t offset_back) {
    if (!s->dh_window || offset_back >= s->dh_window_count) return 0.0;
    int idx = EIGS_NARROW(int, s->dh_window_head) - 1 - EIGS_NARROW(int, offset_back);
    while (idx < 0) idx += s->dh_cap;
    return s->dh_window[idx];
}

/* Make the dH ring at least `n` deep, keeping the samples it holds (newest
 * min(count, n) of them, re-laid oldest-first). Allocation is the one cost
 * #1044 adds to the common path, and only when the depth in force exceeds
 * the capacity — at the default depth this is the same single xcalloc the
 * ring always paid. */
static void observer_slot_dh_ensure(ObserverSlot *s, int n) {
    if (s->dh_window && s->dh_cap >= n) return;
    double *nw = xcalloc(EIGS_NARROW(size_t, n), sizeof(double));
    int cnt = s->dh_window ? s->dh_window_count : 0;
    if (cnt > n) cnt = n;
    for (int i = 0; i < cnt; i++)
        nw[i] = observer_slot_window_get(s, EIGS_NARROW(size_t, cnt - 1 - i));
    free(s->dh_window);
    s->dh_window = nw;
    s->dh_cap = EIGS_NARROW(uint8_t, n);
    s->dh_window_count = EIGS_NARROW(uint8_t, cnt);
    s->dh_window_head = EIGS_NARROW(uint8_t, cnt % n);
}

static void observer_slot_window_push(ObserverSlot *s, double dh) {
    int n = obs_win(s);
    if (!s->dh_window || s->dh_cap < n) observer_slot_dh_ensure(s, n);
    s->dh_window[s->dh_window_head] = dh;
    if (++s->dh_window_head >= s->dh_cap) s->dh_window_head = 0;
    if (s->dh_window_count < s->dh_cap) s->dh_window_count++;
}

/* #294 value-signal channel: same ring buffer as the entropy window, but the
 * pushed quantity is the value's own relative step Δv/(1+|v|). #422 adds a
 * parallel RAW-step ring (Δv un-normalized, same head/count): the relative
 * step is the deliberate primary contract, but normalization erases exactly
 * two classes — additive/polynomial runaway (Δv/|v| → 0 while Δv doesn't)
 * and oscillation below the deadband — and both are recoverable from the
 * raw step's sign/decay structure alone. */
static double observer_slot_v_get(const ObserverSlot *s, size_t offset_back) {
    if (!s->v_rel || offset_back >= s->v_window_count) return 0.0;
    int idx = EIGS_NARROW(int, s->v_window_head) - 1 - EIGS_NARROW(int, offset_back);
    while (idx < 0) idx += s->v_cap;
    return s->v_rel[idx];
}

static double observer_slot_vr_get(const ObserverSlot *s, size_t offset_back) {
    if (!s->v_raw || offset_back >= s->v_window_count) return 0.0;
    int idx = EIGS_NARROW(int, s->v_window_head) - 1 - EIGS_NARROW(int, offset_back);
    while (idx < 0) idx += s->v_cap;
    return s->v_raw[idx];
}

/* #1044: value-channel twin of observer_slot_dh_ensure (both rings share
 * head/count, so they grow together). */
static int observer_slot_exact_get(const ObserverSlot *s, size_t back) {
    int i = EIGS_NARROW(int, s->v_window_head) - 1 - EIGS_NARROW(int, back);
    while (i < 0) i += s->v_cap;
    return s->v_exact && back < s->v_window_count ? s->v_exact[i] : 0;
}

static ObserverNumber observer_slot_value_get(const ObserverSlot *s, size_t back) {
    if (!s->v_values) {
        ObserverNumber retained = { .value = s->last_value, .integer = s->last_int,
                                    .is_int = s->last_is_int };
        return retained;
    }
    int i = EIGS_NARROW(int, s->values_head) - 1 - EIGS_NARROW(int, back);
    while (i < 0) i += s->values_cap;
    return s->v_values[i];
}

/* The recurrence horizon is independent of the public step window.
 * Other readers cap their view at W+1, including trajectory snapshots. */
enum { RECURRENCE_VALUES = 17 };

/* Capacity growth is cold: keep its allocation/copy register setup out of
 * the per-sample recorder (R31 round4 cost attribution). */
static __attribute__((noinline)) void observer_slot_v_grow(ObserverSlot *s, int n) {
    if (!s->v_rel && s->v_cap > n) n = s->v_cap;
    double *nv = xcalloc(EIGS_NARROW(size_t, n), sizeof(double));
    /* Keep the preceding half-window for envelope estimation only. */
    double *nr = xcalloc(EIGS_NARROW(size_t, n) + OBSERVER_WINDOW_N / 2, sizeof(double));
    uint8_t *ne = xcalloc(EIGS_NARROW(size_t, n), sizeof(uint8_t));
    int retained = n + 1 < RECURRENCE_VALUES ? RECURRENCE_VALUES : n + 1;
    ObserverNumber *nx = xcalloc(EIGS_NARROW(size_t, retained), sizeof(*nx));
    int cnt = s->v_rel ? s->v_window_count : 0;
    if (cnt > n) cnt = n;
    for (int i = 0; i < cnt; i++) {
        nv[i] = observer_slot_v_get(s, EIGS_NARROW(size_t, cnt - 1 - i));
        nr[i] = observer_slot_vr_get(s, EIGS_NARROW(size_t, cnt - 1 - i));
        ne[i] = EIGS_NARROW(uint8_t, observer_slot_exact_get(s, EIGS_NARROW(size_t, cnt - 1 - i)));
    }
    int xc = s->values_count;
    if (xc > retained) xc = retained;
    for (int i = 0; i < xc; i++)
        nx[i] = observer_slot_value_get(s, EIGS_NARROW(size_t, xc - 1 - i));
    free(s->v_rel); free(s->v_raw); free(s->v_exact); free(s->v_values);
    s->v_rel = nv; s->v_raw = nr; s->v_exact = ne; s->v_values = nx;
    s->v_cap = EIGS_NARROW(uint8_t, n);
    s->values_cap = EIGS_NARROW(uint8_t, retained);
    s->values_count = EIGS_NARROW(uint8_t, xc);
    s->values_head = EIGS_NARROW(uint8_t, xc % retained);
    s->v_window_count = EIGS_NARROW(uint8_t, cnt);
    s->v_window_head = EIGS_NARROW(uint8_t, cnt % n);
}

static inline void observer_slot_v_ensure(ObserverSlot *s, int n) {
    if (!s->v_rel || s->v_cap < n || s->values_cap < n + 1)
        observer_slot_v_grow(s, n);
}

/* #422/#861: raw motion starts at four steps. Relative steps alone
 * lose both additive runaways and small cycles around large offsets. */
/* #1758 O1/#1830: exactness is one property of the active step window.
 * Partial raw tests and full-window settled tests share this definition. */
static int observer_slot_all_exact(const ObserverSlot *s) {
    size_t cnt = s ? obs_v_count(s) : 0;
    if (!cnt || !s->v_exact) return 0;
    for (size_t i = 0; i < cnt; i++) {
        int idx = EIGS_NARROW(int, s->v_window_head) - 1 - EIGS_NARROW(int, i);
        while (idx < 0) idx += s->v_cap;
        if (!s->v_exact[idx]) return 0;
    }
    return 1;
}

/* C99 fmax semantics (a NaN operand yields the other) without the libm
 * import: the freestanding profile's allowlist (tools/freestanding_allowlist.txt)
 * carries fabs but not fmax, and this file is in that profile. */
static double obs_fmax(double a, double b) {
    if (isnan(a)) return b;
    if (isnan(b)) return a;
    return a > b ? a : b;
}

/* #1580: one fixed 0.001 floor per step, including replayed histories. */
static double obs_floor_scale(const ObserverSlot *s) {
    (void)s;
    return OBSERVER_SCALE_DEFAULT;
}

static double observer_slot_noise_floor(const ObserverSlot *s) {
    return observer_slot_all_exact(s) ? 0.0
        : 4.0 * DBL_EPSILON * (1.0 + fabs(s->last_value));
}

static int observer_slot_raw_nonvanishing(const ObserverSlot *s) {
    size_t cnt = obs_v_count(s);
    if (cnt < 4) return 0;
    double floor_eps = observer_slot_noise_floor(s);
    size_t half = cnt / 2;
    double recent = 0.0, older = 0.0;
    for (size_t i = 0; i < half; i++)        recent += fabs(observer_slot_vr_get(s, i));
    for (size_t i = half; i < cnt; i++)      older  += fabs(observer_slot_vr_get(s, i));
    recent /= (double)half;
    older  /= (double)(cnt - half);
    if (older <= floor_eps || recent <= floor_eps) return 0;
    return recent >= older * (1.0 - 1e-9);
}

static int obs_prior_index(const ObserverSlot *s, int back) {
    int half = OBSERVER_WINDOW_N / 2;
    return OBSERVER_WINDOW_N + (s->v_window_head + half - 1 - back) % half;
}

/* A Bernstein polynomial lies within the range of its coefficients.
 * Subdivide at the midpoint when the signs disagree. If the bound
 * stays inconclusive, keep the raw veto. */
static int obs_positive_poly(const double *p, int depth) {
    if (!(p[0] > 0 && p[8] > 0)) return 0;
    int i = 1;
    while (i < 8 && p[i] > 0) i++;
    if (i == 8) return 1;
    if (!depth) return 0;
    double left[9], right[9];
    for (i = 0; i <= 8; i++) left[i] = p[i];
    right[8] = p[8];
    for (int j = 1; j <= 8; j++) {
        for (i = 8; i >= j; i--) left[i] = (left[i] + left[i-1])*0.5;
        right[8-j] = left[8];
    }
    return obs_positive_poly(left, depth - 1) &&
           obs_positive_poly(right, depth - 1);
}

/* Exclude every competing radius r >= limit, even if a local solver
 * would miss it. For fixed r the recurrence is v = a*u. The minimum
 * squared residual times ||u||^2 is the sum of squared 2x2 minors
 * of [u,v]. Form those minors directly to avoid Gram cancellation. */
static int obs_radius_resolved(const double *x, int n, double limit, double tolerance) {
    double p[9] = {0};
    /* A competing fit within tolerance on each row would have
     * squared residual at most this budget. */
    double budget = (n-3)*tolerance*tolerance;
    for (int i = 0; i < n-3; i++) {
        /* Coefficients in t = r - limit. */
        double u = x[i+1] - limit*x[i+2], d = -x[i+2];
        p[0] -= budget*u*u;
        p[1] -= budget*2*u*d;
        p[2] -= budget*d*d;
        for (int j = 0; j < i; j++) {
            double uj = x[j+1] - limit*x[j+2], e = -x[j+2];
            /* Expand u_i*x_j - u_j*x_i - (limit+t)^3*(a+b*t). */
            double a = u*x[j+3] - uj*x[i+3];
            double b = d*x[j+3] - e*x[i+3];
            double h[5] = {
                u*x[j] - uj*x[i] - limit*limit*limit*a,
                d*x[j] - e*x[i] - limit*limit*(3*a + limit*b),
                -3*limit*(a + limit*b), -a - 3*limit*b, -b
            };
            for (int k = 0; k <= 4; k++)
                for (int l = 0; l <= 4; l++) p[k+l] += h[k]*h[l];
        }
    }
    /* Substitute t = z/(1-z) and multiply by (1-z)^8. Divide by
     * binomial coefficients to obtain Bernstein form on [0,1]. */
    static const double choose[9] = {1,8,28,56,70,56,28,8,1};
    for (int i = 0; i <= 8; i++) p[i] /= choose[i];
    return obs_positive_poly(p, 12);
}

/* For r, r exp(±iw) the recurrence has only two parameters:
 * a = r(1 + 2 cos w), b = -ar, c = r^3. Fit a and r together by
 * Gauss-Newton over every row. A local solution only supplies a candidate.
 * The polynomial bound must independently rule out slow decay. */
static int obs_shared_radius(const double *x, int n) {
    const double tolerance = 1e-7;
    double r = 0.98;
    double a = 3*r;
    /* Bound the work even when the two Jacobian columns u and v
     * become nearly parallel. Check the final residual independently. */
    for (int k = 0; k < 12; k++) {
        double uu = 0, uv = 0, vv = 0, ue = 0, ve = 0;
        for (int i = 0; i < n - 3; i++) {
            double u = x[i+1] - r*x[i+2];
            double v = 3*r*r*x[i+3] - a*x[i+2];
            double e = x[i] - a*u - r*r*r*x[i+3];
            uu += u*u;
            uv += u*v;
            vv += v*v;
            ue += u*e;
            ve += v*e;
        }
        double det = uu*vv - uv*uv;
        if (!(det > sqrt(DBL_EPSILON) * uu*vv)) return 0;
        r += (uu*ve - uv*ue)/det;
        a += (vv*ue - uv*ve)/det;
    }
    if (!(r > 0)) return 0;
    double cs = (a/r - 1)*0.5;
    if (!(fabs(cs) < 1)) return 0;
    /* A near-unit triple root amplifies step errors by up to
     * 1 + 3 + 3 + 1. Allow a little headroom for rounding. */
    for (int i = 0; i < n - 3; i++) {
        double u = x[i+1] - r*x[i+2];
        if (!(fabs(x[i] - a*u - r*r*r*x[i+3]) < tolerance)) return 0;
    }
    /* Demand a larger loss when the unconstrained fit is noisy. */
    double limit = pow(0.95, 1.0/n);
    if (!(r < limit)) return 0;
    /* Put three adjacent samples on the same scale. The symmetric
     * sum gives the baseline and the difference gives the quadrature
     * component. A same-sign envelope needs amplitude below the baseline magnitude. */
    double mid = r*x[1], left = r*r*x[2], right = x[0];
    double base = (left+right-2*cs*mid)/(2*(1-cs));
    double sine = (left-right)*0.5;
    return (mid-base)*(mid-base) + sine*sine/(1-cs*cs) < base*base &&
           obs_radius_resolved(x, n, limit, tolerance);
}

/* Steps proportional to r^k (1 + m cos(w k + phase)) have modes
 * r and r exp(±iw). Only a well-resolved contraction of all three
 * across the available history may override the raw mean test. */
static int obs_modulated_decay(const ObserverSlot *s) {
    if (s->v_cap != OBSERVER_WINDOW_N || obs_v_count(s) != OBSERVER_WINDOW_N) return 0;
    double x[OBSERVER_WINDOW_N + OBSERVER_WINDOW_N / 2];
    int n = OBSERVER_WINDOW_N;
    double peak = 0.0;
    for (int i = 0; i < n; i++) {
        x[i] = observer_slot_vr_get(s, i);
        if (fabs(x[i]) > peak) peak = fabs(x[i]);
    }
    for (int i = 0; i < OBSERVER_WINDOW_N / 2; i++) {
        double d = s->v_raw[obs_prior_index(s, i)];
        if (!d || !!signbit(d) != !!signbit(x[0])) break;
        x[n++] = d;
        if (fabs(d) > peak) peak = fabs(d);
    }
    if (!isfinite(peak) || !peak) return 0;
    for (int i = 0; i < n; i++) x[i] /= peak;
    /* Geometric steps make the first two columns proportional. Test
     * the second pivot before building the matrix so a steady ratio
     * costs only a scan. Use the same first pivot and elimination
     * order as the full fit, including ties. */
    int first_row = 0;
    for (int i = 1; i < n - 3; i++)
        if (fabs(x[i+1]) > fabs(x[first_row+1])) first_row = i;
    double first = x[first_row+1];
    if (!(fabs(first) > sqrt(DBL_EPSILON))) return 0;
    int independent = 0;
    for (int i = 0; i < n - 3; i++) {
        double residual = x[i+2] - (x[i+1] / first) * x[first_row+2];
        if (fabs(residual) > sqrt(DBL_EPSILON)) {
            independent = 1;
            break;
        }
    }
    if (!independent) return 0;
    /* Fit x[i] = a*x[i+1] + b*x[i+2] + c*x[i+3] (newest first).
     * Pivot over the whole history so a single phase cannot choose
     * three nearly dependent equations. After peak normalization the
     * smallest pivot estimates how much independent signal remains. */
    double rows[OBSERVER_WINDOW_N + OBSERVER_WINDOW_N / 2 - 3][4];
    for (int i = 0; i < n - 3; i++) {
        for (int j = 0; j < 3; j++) rows[i][j] = x[i+j+1];
        rows[i][3] = x[i];
    }
    double signal = 1.0;
    for (int j = 0; j < 3; j++) {
        int p = j == 0 ? first_row : j;
        if (j != 0) {
            for (int i = j + 1; i < n - 3; i++)
                if (fabs(rows[i][j]) > fabs(rows[p][j])) p = i;
        }
        for (int k = j; k < 4; k++) {
            double tmp = rows[p][k];
            rows[p][k] = rows[j][k];
            rows[j][k] = tmp;
        }
        double pivot = rows[j][j];
        if (!(fabs(pivot) > sqrt(DBL_EPSILON))) return 0;
        if (fabs(pivot) < signal) signal = fabs(pivot);
        for (int i = j + 1; i < n - 3; i++) {
            double scale = rows[i][j] / pivot;
            for (int k = j + 1; k < 4; k++) rows[i][k] -= scale * rows[j][k];
        }
    }
    double c = rows[2][3] / rows[2][2];
    double b = (rows[1][3] - c*rows[1][2]) / rows[1][1];
    double a = (rows[0][3] - c*rows[0][2] - b*rows[0][1]) / rows[0][0];
    /* A residual small against the peak can swamp a weak mode. */
    for (int i = 0; i < n - 3; i++) {
        double fit = a*x[i+1] + b*x[i+2] + c*x[i+3];
        if (!(fabs(x[i] - fit) <= 1e-4 * signal)) {
            /* Noise in the weakest mode can move the free roots apart.
             * Try the common radius only after all pivots pass. */
            return obs_shared_radius(x, n);
        }
    }
    if (!(c > 0 && c < 1)) return 0;
    /* The three modulation modes share a radius. Require even the
     * slowest to lose 0.5% over the history and at least half the
     * mean log decay (c is the product of the roots). Apply Jury to
     * roots divided by this radius without computing them explicitly. */
    double radius = pow(0.995, 1.0/n);
    double slow_limit = pow(c, 1.0/6.0);
    if (slow_limit < radius) radius = slow_limit;
    a /= radius;
    b /= radius * radius;
    c /= radius * radius * radius;
    return c < 1 && 1 - a - b - c > 0 && 1 + a - b + c > 0 &&
           1 + b + a*c - c*c > 0;
}

/* #1755: with strictly alternating steps, compare each parity with
 * itself. Both subsequences must advance in the same direction, with
 * non-shrinking two-step displacements on each parity. */
static int obs_alternating_runaway(const ObserverSlot *s) {
    size_t n = obs_v_count(s);
    if (n < 6 || n < EIGS_NARROW(size_t, observer_slot_window(s))) return 0;
    double prev = observer_slot_vr_get(s, 0), last[2] = {0};
    double floor_eps = observer_slot_noise_floor(s);
    for (size_t i = 1; i < n; i++) {
        double d = observer_slot_vr_get(s, i), pair = prev + d;
        if (!(prev * d < 0 && fabs(pair) > floor_eps) ||
            (i > 1 && !!signbit(pair) != !!signbit(last[(i-1)%2])) ||
            (i > 2 && fabs(pair) * (1 - 1e-9) > fabs(last[i%2]))) return 0;
        last[i%2] = pair;
        prev = d;
    }
    return 1;
}

static int observer_slot_raw_diverging(const ObserverSlot *s) {
    size_t cnt = obs_v_count(s);
    if (cnt < 4) return 0;
    double first = observer_slot_vr_get(s, 0);
    if (first * observer_slot_vr_get(s, 1) < 0) return obs_alternating_runaway(s);
    if (!observer_slot_raw_nonvanishing(s)) return 0;
    for (size_t i = 1; i < cnt; i++)
        if (observer_slot_vr_get(s, i) * first <= 0.0) return 0;
    return !obs_modulated_decay(s);
}

static int observer_slot_raw_oscillating(const ObserverSlot *s) {
    if (!observer_slot_raw_nonvanishing(s)) return 0;
    size_t cnt = obs_v_count(s);
    const int FLIPS = (observer_slot_window(s) + 2) / 3;
    double floor_eps = observer_slot_noise_floor(s);
    int flips = 0;
    for (size_t i = 0; i + 1 < cnt; i++) {
        double a = observer_slot_vr_get(s, i);
        double b = observer_slot_vr_get(s, i + 1);
        if (a * b < 0.0 && fabs(a) > floor_eps && fabs(b) > floor_eps) flips++;
    }
    return flips >= FLIPS;
}

/* Fold one observed numeric value into the slot's value channel. The stored
 * step is RELATIVE so the thresholds carry the same meaning across value
 * scales: a ±0.6 swing around 5 reads "moving" (~12% steps), the same swing
 * around 1e6 is effectively settled. First value seeds last_value only.
 *
 * #1045: rel = Δv / max(|v|, |v_prev|, scale). The old Δv/(1+|v|) was the
 * entropy formula's normalisation borrowed as a step: below |v| ~ 1 the
 * denominator is ~1 and rel is just Δv — an ABSOLUTE deadband — so one
 * physical trajectory read `converged` stored in radians and `moving` in
 * degrees (phugoid's spiral mode, 0.0124 rad = 0.71 deg). The step's own
 * local scale, max(|v|, |v_prev|), is the textbook relative step |Δx|/|x|
 * symmetrised so it is bounded (|rel| <= 2) and defined across a zero
 * crossing; `scale` (the fixed floor, 1e-3) is the magnitude
 * below which a value counts as "at zero" and the tolerance turns absolute
 * — so float noise around an exact zero (Δv ~ 1e-16) reads 1e-13, not O(1).
 * Above the scale the verdict is unit-free: `converged` means every recent
 * step under dh_zero of the value's own size, i.e. |Δx| <= rtol·|x| with
 * an absolute floor of rtol·scale (1e-6 by default), and a geometric decay
 * toward zero keeps rel = (1 - r) — `improving`, never `converged` — until
 * it is inside the scale.
 *
 * Not the window's running max |v| (the design first proposed): for a
 * monotone decay that max is the OLDEST sample, so rel = (1 - r)·r^(N-1)
 * and any ratio r < ~0.5 reads `converged` at the first full window no
 * matter how far from its limit the value still is (1e6·0.3^k certifies at
 * x ~= 1.8) — and widening the window (#1044) makes it worse, r^49 at
 * N = 50. A local scale is independent of the window length. */
int observer_slot_quiet(const ObserverSlot *s) {
    if (!s) return 0;
    if (s->v_last && s->v_used)
        return obs_v_count(s) && fabs(observer_slot_v_get(s, 0)) < g_obs_dh_zero;
    return fabs(s->ent_dH) < g_obs_dh_zero;
}


static ObserverNumber observer_number(EigsSlot v) {
    ObserverNumber n = {0};
    n.is_int = !slot_is_f64(v);
    if (n.is_int) {
        n.integer = slot_is_smi(v) ? slot_smi_val(v) : VAL_I64_RAW(slot_as_ptr(v));
        n.value = (double)n.integer;
    } else n.value = SLOT_F64_RAW(v);
    return n;
}

static inline double relative_step(const ObserverSlot *s, double raw, double a, double b) {
    return raw / obs_fmax(obs_fmax(fabs(a), fabs(b)), obs_floor_scale(s));
}

void observer_slot_record_num(ObserverSlot *s, EigsSlot value) {
    ObserverNumber v = observer_number(value);
    if (s->v_used) {
        observer_slot_v_ensure(s, obs_win(s));
        int64_t delta = 0;
        int exact = v.is_int && s->last_is_int &&
            !__builtin_sub_overflow(v.integer, s->last_int, &delta);
        double raw = exact ? (double)delta : v.value - s->last_value;
        int h = s->v_window_head;
        s->v_rel[h] = relative_step(s, raw, v.value, s->last_value);
        if (s->v_cap == OBSERVER_WINDOW_N)
            s->v_raw[OBSERVER_WINDOW_N + h % (OBSERVER_WINDOW_N / 2)] = s->v_raw[h];
        s->v_raw[h] = raw;
        s->v_exact[h] = EIGS_NARROW(uint8_t, exact);
        s->last_step_int = delta;
        if (++s->v_window_head >= s->v_cap) s->v_window_head = 0;
        if (s->v_window_count < s->v_cap) s->v_window_count++;
        s->v_values[s->values_head] = v;
        if (++s->values_head >= s->values_cap) s->values_head = 0;
        if (s->values_count < s->values_cap) s->values_count++;
    } else {
        s->since = UINT8_MAX;
        if (s->v_rel || !(v.is_int || isfinite(v.value))) {
            observer_slot_v_ensure(s, obs_win(s));
            s->v_values[s->values_head] = v;
            if (++s->values_head >= s->values_cap) s->values_head = 0;
            if (s->values_count < s->values_cap) s->values_count++;
        } else {
            s->v_cap = EIGS_NARROW(uint8_t, obs_win(s)); /* the first number's window */
            s->values_count = 1;
        }
    }
    double scale = obs_floor_scale(s);
    if (!s->best_used && isfinite(v.value)) {
        s->best = v.value; s->best_used = 1;
    } else if (s->best_used && isfinite(v.value) &&
               (v.is_int ? eigs_cmp_int_float(v.integer, s->best - g_obs_dh_zero * obs_fmax(fabs(s->best), scale)) < 0
                         : v.value < s->best - g_obs_dh_zero * obs_fmax(fabs(s->best), scale))) {
        s->best = v.value; s->since = 0;
    } else if (s->since < UINT8_MAX) s->since++;
    s->last_value = v.value;
    s->last_int = v.integer; s->last_is_int = v.is_int;
    s->v_used = s->v_last = 1;
}

double observer_settledness_step(double raw, double relative) {
    if (isnan(raw)) return NAN;
    if (isinf(raw)) return 0.0;
    return g_obs_dh_zero / (g_obs_dh_zero + fabs(relative));
}

static ObserverNumber observer_slot_step(const ObserverSlot *s, size_t back) {
    ObserverNumber out = {0};
    out.value = observer_slot_vr_get(s, back);
    out.is_int = EIGS_NARROW(uint8_t, observer_slot_exact_get(s, back));
    if (out.is_int) {
        ObserverNumber now = observer_slot_value_get(s, back);
        ObserverNumber prev = observer_slot_value_get(s, back + 1);
        if (__builtin_sub_overflow(now.integer, prev.integer, &out.integer))
            out.is_int = 0; /* a malformed snapshot cannot invent exactness */
    }
    return out;
}

static EigsSlot observer_number_slot(ObserverNumber n) {
    return n.is_int ? slot_from_int(n.integer) : slot_from_f64(n.value);
}

static Value *observer_number_value(ObserverNumber n) {
    return n.is_int ? make_int(n.integer) : make_float(n.value);
}

ObsSnapshot observer_slot_snapshot(const ObserverSlot *s) {
    ObsSnapshot out = {0};
    if (!s) return out;
    out.numeric = s->v_used && s->v_last;
    out.ent_entropy = s->ent_entropy;
    out.ent_dH = s->ent_dH;
    out.ent_last_entropy = s->ent_last_entropy;
    out.best = s->best; out.best_used = s->best_used; out.since = s->since;
    if (out.numeric) {
        out.where.value = s->last_value;
        out.where.integer = s->last_int; out.where.is_int = s->last_is_int;
        out.has_step = obs_v_count(s) > 0;
        if (out.has_step) {
            out.why = observer_slot_step(s, 0);
            out.how = observer_settledness_step(out.why.value, observer_slot_v_get(s, 0));
        }
    }
    return out;
}

EigsSlot observer_snapshot_query(const ObsSnapshot *s, int kind) {
    if (!s->numeric) return slot_from_f64(kind == 3 ? s->ent_entropy :
        kind == 4 ? s->ent_dH : observer_settledness_dh(s->ent_dH));
    if (kind == 3) return observer_number_slot(s->where);
    if (!s->has_step) return slot_null();
    return kind == 4 ? observer_number_slot(s->why) : slot_from_f64(s->how);
}

Value *observer_slot_readout(const ObserverSlot *s, int kind) {
    ObsSnapshot snap = observer_slot_snapshot(s);
    if (kind == 6) { /* previous why in observe's tuple */
        if (snap.numeric) {
            if (obs_v_count(s) < 2) return make_null();
            return observer_number_value(observer_slot_step(s, 1));
        }
        return make_float(s->ent_prev_dH);
    }
    EigsSlot value = observer_snapshot_query(&snap, kind);
    Value *out = slot_to_value(value);
    slot_decref(value);
    return out;
}

/* #694: grow e->obs to cover `idx`. Defined with the #607 module-env MT
 * helpers below (it needs the lock + retire machinery). Returns 0 on OOM. */
static int observer_obs_grow(Env *e, int idx);

/* Pair every unlocked capacity check with the #694 publication. The fold
 * itself resolves the slot again under the shared binding lock. */
static inline int observer_obs_ensure(Env *e, int idx) {
    int cap = __builtin_expect(g_vm_multithreaded, 0)
        ? __atomic_load_n(&e->obs_cap, __ATOMIC_ACQUIRE) : e->obs_cap;
    return idx < cap || observer_obs_grow(e, idx);
}

static inline void env_shared_fold_lock(void);
static inline void env_shared_fold_unlock(void);

/* #1867: an ObserverSlot is part of the shared binding protected by #607,
 * not merely an append-only statistic.  Keep the complete fold in one hold;
 * observer_obs_grow takes the same non-recursive mutex, so callers grow
 * before entering here.  The TSan-only switch is the gate's planted fault. */
static inline int observer_fold_is_shared(Env *e) {
    int shared = __builtin_expect(g_vm_multithreaded, 0) && e->mt_shared;
#ifdef EIGS_TSAN_TEST_SEAM
    if (shared && getenv("EIGS_TSAN_OBSERVER_FOLD_OUTSIDE_HOLD")) shared = 0;
#endif
    return shared;
}

/* Core: fold a precomputed entropy into binding slot `idx` of env `e`. */
static void observer_slot_update_e_locked(Env *e, int idx, double new_entropy) {
    if (!e || idx < 0) return; /* defensive for the locked worker contract */
    /* Acquire-load the (possibly just-republished) block rather than reading
     * e->obs plainly: a worker assigning a module binding can reach here while
     * the main thread grows. Which block a racing writer lands in is #607's
     * declared out-of-scope case (same-slot value semantics, not array memory
     * safety) — retirement keeps either block alive — but the POINTER word
     * itself must still be synchronized. */
    ObserverSlot *s = env_obs_slot(e, idx);
    if (!s) return;
    s->ent_prev_dH = s->ent_dH;
    if (!s->used || s->obs_age == 0) {
        s->ent_dH = 0;                 /* first observation of this binding */
    } else {
        s->ent_dH = new_entropy - s->ent_last_entropy;
        observer_slot_window_push(s, s->ent_dH);
    }
    s->ent_entropy = new_entropy;
    s->ent_last_entropy = new_entropy;
    s->obs_age++;
    s->used = 1;
}

static inline void observer_slot_update_numeric_locked(Env *e, int idx, EigsSlot num) {
    ObserverSlot *s = env_obs_slot(e, idx);
    if (!s) return;
    observer_slot_record_num(s, num);
    s->used = 1; s->obs_age++;
    val_decref(s->eq_last); s->eq_last = NULL; s->eq_identity_last = NULL;
    s->eq_window_count = s->eq_window_head = s->eq_seen = 0;
}

static inline void observer_slot_update_locked(Env *e, int idx, Value *newval,
                                               double entropy) {
    observer_slot_update_e_locked(e, idx, entropy);
    ObserverSlot *s = env_obs_slot(e, idx);
    if (s) { s->v_last = 0; observer_slot_record_equality_local(s, newval); }
}

static inline void observer_slot_sample_numeric_locked(Env *e, int idx, EigsSlot num) {
    ObserverSlot *s = env_obs_slot(e, idx);
    if (s) { observer_slot_record_num(s, num); s->used = 1; }
}

static inline void observer_slot_sample_locked(Env *e, int idx) {
    ObserverSlot *s = env_obs_slot(e, idx);
    if (s) s->v_last = 0;
}

/* Keep the lock-taking arms out of the single-threaded hot functions. Besides
 * making the dispatch explicit, this prevents their mutex temporaries from
 * increasing register saves on every private fold. */
static void __attribute__((noinline)) observer_slot_update_shared(
        Env *e, int idx, double entropy, ObserverEqualitySnapshot *eq) {
    env_shared_fold_lock();
    observer_slot_update_e_locked(e, idx, entropy);
    ObserverSlot *s = env_obs_slot(e, idx);
    if (s) {
        s->v_last = 0;
        observer_slot_record_equality(s, eq);
    }
    env_shared_fold_unlock();
}

static __attribute__((noinline)) void observer_slot_update_numeric_shared(
        Env *e, int idx, EigsSlot num) {
    env_shared_fold_lock();
    observer_slot_update_numeric_locked(e, idx, num);
    env_shared_fold_unlock();
}

static __attribute__((noinline)) void observer_slot_sample_numeric_shared(
        Env *e, int idx, EigsSlot num) {
    env_shared_fold_lock();
    observer_slot_sample_numeric_locked(e, idx, num);
    env_shared_fold_unlock();
}

static __attribute__((noinline)) void observer_slot_sample_shared(Env *e,
                                                                  int idx) {
    env_shared_fold_lock();
    observer_slot_sample_locked(e, idx);
    env_shared_fold_unlock();
}

/* #915: the one place the observer gate is decided — eigs_obs_gate_open,
 * a static inline in eigenscript.h (#1049 moved it there so the observe ops
 * in vm.c can ask it too).
 *
 * g_obs_needed is the compile-time half: chunk_reads_observer said some unit in
 * this state can interrogate. g_trace_obs_hist is the runtime half: a tape is
 * recording observer snapshots, so the bookkeeping is needed even though the
 * PROGRAM never asks for it.
 *
 * The trace flag is READ there rather than mirrored into g_obs_needed at each of
 * the five sites that arm it (builtins.c, chunk.c, compiler.c x2, repl.c).
 * Mirroring would be five hand-maintained copies of one fact, and a sixth arming
 * site added later would silently record a tape full of dead observer snapshots
 * — the same drift shape whose compile-invocation checks #921/#925 fixed.
 * One read, no copies. */
#define g_trace_obs_hist __atomic_load_n(&g_trace_obs_hist_storage, __ATOMIC_RELAXED)

/* #972: the observe-call tally (eigenscript.h) — a debug instrument, so its
 * report is host-only; the freestanding profile never sets the flag. */
int  g_obs_count_observe_calls = 0;
long g_obs_observe_calls = 0;
void eigs_obs_gate_stats_report(void) {
#if !EIGENSCRIPT_FREESTANDING
    fprintf(stderr, "obs-gate: observe-calls %ld\n",
            __atomic_load_n(&g_obs_observe_calls, __ATOMIC_RELAXED));
#endif
}

void observer_slot_update_numeric(Env *e, int idx, EigsSlot num) {
    eigs_obs_count_call();
    if (!eigs_obs_gate_open() || !e || idx < 0) return;
    if (!observer_obs_ensure(e, idx)) return;
    if (observer_fold_is_shared(e)) observer_slot_update_numeric_shared(e, idx, num);
    else observer_slot_update_numeric_locked(e, idx, num);
}

void observer_slot_update(Env *e, int idx, Value *newval) {
    if (newval && val_is_number(newval)) {
        EigsSlot num = newval->type == VAL_INT ? slot_from_int(VAL_I64_RAW(newval))
                                              : slot_from_f64(VAL_F64_RAW(newval));
        observer_slot_update_numeric(e, idx, num);
        slot_decref(num);
        return;
    }
    eigs_obs_count_call();
    if (!eigs_obs_gate_open()) return;
    double entropy = compute_entropy(newval);
    if (!e || idx < 0) return;
    if (!observer_obs_ensure(e, idx)) return;
    if (observer_fold_is_shared(e)) {
        ObserverEqualitySnapshot eq = observer_equality_snapshot(newval);
        observer_slot_update_shared(e, idx, entropy, &eq);
        val_decref(eq.snapshot);
    } else observer_slot_update_locked(e, idx, newval, entropy);
}

void observer_slot_sample_numeric_gated(Env *e, int idx, EigsSlot num) {
    if (!e || idx < 0) return;
    if (!observer_obs_ensure(e, idx)) return;
    if (observer_fold_is_shared(e)) observer_slot_sample_numeric_shared(e, idx, num);
    else observer_slot_sample_numeric_locked(e, idx, num);
}

void observer_slot_sample_gated(Env *e, int idx, Value *newval) {
    if (newval && val_is_number(newval)) {
        EigsSlot num = newval->type == VAL_INT ? slot_from_int(VAL_I64_RAW(newval))
                                              : slot_from_f64(VAL_F64_RAW(newval));
        observer_slot_sample_numeric_gated(e, idx, num);
        slot_decref(num);
        return;
    }
    if (!e || idx < 0) return;
    if (!observer_obs_ensure(e, idx)) return;
    if (observer_fold_is_shared(e)) observer_slot_sample_shared(e, idx);
    else observer_slot_sample_locked(e, idx);
}

void observer_slot_sample_numeric(Env *e, int idx, EigsSlot num) {
    eigs_obs_count_call();
    if (eigs_obs_gate_open()) observer_slot_sample_numeric_gated(e, idx, num);
}

void observer_slot_sample(Env *e, int idx, Value *newval) {
    eigs_obs_count_call();
    if (eigs_obs_gate_open()) observer_slot_sample_gated(e, idx, newval);
}

void observer_slot_reset_bounded(Env *e, int max_retain_cap) {
    if (!e || !e->obs) return;
    e->obs_grow_geometric = 0;
    vm_obs_slot_dropped(e);   /* invalidate the VM's last-observed-slot tracker */
    for (int i = 0; i < e->obs_cap; i++) {
        free(e->obs[i].dh_window);
        free(e->obs[i].v_rel);   /* #294 value-signal window */
        free(e->obs[i].v_exact);
        free(e->obs[i].v_values);
        free(e->obs[i].v_raw);  /* #422 raw-step window */
        val_decref(e->obs[i].eq_last);
        free(e->obs[i].eq_window);
    }
    /* observer_obs_grow initializes the entire allocated extent, not merely
     * the binding prefix. Clearing obs_cap slots is therefore both necessary
     * (an override may exist on an otherwise unused slot) and sufficient. */
    if (max_retain_cap >= 0 && e->obs_cap <= max_retain_cap) {
        memset(e->obs, 0, EIGS_NARROW(size_t, e->obs_cap) * sizeof(*e->obs));
        return;
    }
    free(e->obs);
    e->obs = NULL;
    e->obs_cap = 0;
}

void observer_slot_reset(Env *e) {
    observer_slot_reset_bounded(e, -1);
}

/* Finite values, including 1e308 and every larger finite f64, can be rest
 * states. Non-finite observations cannot establish rest; the observer never
 * changes the stored value or arithmetic flags when classifying it. */
static int observer_slot_nonfinite(const ObserverSlot *s) {
    return s && s->v_used && !isfinite(s->last_value);
}

/* Numeric predicates and report use the value trajectory. Each step is
 * relative to the larger endpoint magnitude, subject to the scale floor.
 * Non-numeric bindings use entropy and equality. Recurrence needs numeric
 * distances, so chaotic is always false on that route.
 *
 * A finite window supports a stopping criterion, not proof of a limit:
 * the harmonic series has vanishing steps and an unbounded sum. */

/* Window flags: every |rel step| under dh_zero / dh_small. */
static void obs_num_flags(const ObserverSlot *s, int *all_zero, int *all_small) {
    size_t cnt = obs_v_count(s);
    *all_zero = 1; *all_small = 1;
    for (size_t i = 0; i < cnt; i++) {
        double w = fabs(observer_slot_v_get(s, i));
        if (w >= g_obs_dh_zero)  *all_zero = 0;
        if (w >= g_obs_dh_small) *all_small = 0;
    }
}

/* Relative-step sign-flip oscillation — the head test report_value has
 * always run (flips above the deadband, >= FLIPS of them). */
static int obs_num_rel_oscillating(const ObserverSlot *s) {
    size_t cnt = obs_v_count(s);
    if (cnt < 3) return 0;
    const int FLIPS = (observer_slot_window(s) + 2) / 3;
    int flips = 0;
    for (size_t i = 0; i + 1 < cnt; i++) {
        double a = observer_slot_v_get(s, i);
        double b = observer_slot_v_get(s, i + 1);
        if (a * b < 0.0 && fabs(a) > g_obs_dh_zero && fabs(b) > g_obs_dh_zero) flips++;
    }
    return (flips >= FLIPS) ? 1 : 0;
}

/* Bounded oscillation at the WINDOW scale (#861): a sinusoid sampled a few
 * times per period flips step-sign only at each half-period — 2 reversals
 * per period, under the FLIPS threshold the per-sample tests use — so the
 * canonical oscillator read "moving". The defining property that separates
 * oscillation from drift is that the path folds back on itself: net travel
 * is small against path length. Full window, motion above the fp floor
 * (non-vanishing — a damped approach falls through to the settle bands),
 * at least 2 direction reversals and limited net travel. A partial
 * period can leave appreciable net motion (up to 0.345 of the sampled
 * path for sin(n) over ten steps). */
static int obs_num_bounded_oscillating(const ObserverSlot *s) {
    size_t cnt = obs_v_count(s);
    if (cnt < EIGS_NARROW(size_t, observer_slot_window(s))) return 0;
    /* No non-vanishing gate here, deliberately: an underdamped oscillator's
     * x DECAYS while oscillating, and its oscillation is the fact worth
     * reporting mid-flight. The handoff to the settle bands is the all-under-
     * deadband guard below — cos's fixed-point iteration alternates sign all
     * the way down, and once its steps sit under dh_zero it is SETTLED, not
     * oscillating (the corpus's case 5 caught exactly that misfire). */
    {
        int az, asm_;
        obs_num_flags(s, &az, &asm_);
        if (az) return 0;
    }
    double floor_eps = observer_slot_noise_floor(s);
    double net = 0.0, path = 0.0, prev = 0.0;
    int reversals = 0, have_prev = 0;
    for (size_t i = 0; i < cnt; i++) {
        double d = observer_slot_vr_get(s, i);
        net += d;
        path += fabs(d);
        if (fabs(d) > floor_eps) {
            if (have_prev && d * prev < 0.0) reversals++;
            prev = d;
            have_prev = 1;
        }
    }
    if (path <= floor_eps) return 0;
    return (reversals >= 2 && fabs(net) <= 0.35 * path) ? 1 : 0;
}

/* The W+1 retained input values are authoritative for the standard tests.
 * They cannot be recovered by inverting rounded or non-finite deltas. */
static size_t obs_num_value_count(const ObserverSlot *s) {
    size_t n = EIGS_NARROW(size_t, observer_slot_window(s)) + 1;
    return s->values_count < n ? s->values_count : n;
}

static int obs_num_finite_window(const ObserverSlot *s) {
    size_t n = obs_num_value_count(s);
    for (size_t i = 0; i < n; i++)
        if (!isfinite(observer_slot_value_get(s, i).value)) return 0;
    return n != 0;
}

static int obs_num_opposite_inf(const ObserverSlot *s) {
    size_t n = obs_num_value_count(s);
    for (size_t i = 0; i < n; i++) {
        double v = observer_slot_value_get(s, i).value;
        if (isinf(v) && !!signbit(v) != !!signbit(s->last_value)) return 1;
    }
    return 0;
}

/* Strictly contracting alternation, or a damped sinusoid. For the
 * latter, successive 2x2 Hankel determinants scale by r^2. */
static int obs_contracting_swing(const ObserverSlot *s) {
    size_t n = obs_v_count(s);
    if (n < 6 || n < EIGS_NARROW(size_t, observer_slot_window(s))) return 0;
    double a = observer_slot_vr_get(s, 0), b = observer_slot_vr_get(s, 1);
    int alternating = a*b < 0 && fabs(a) < fabs(b)*(1 - 1e-9);
    int damped = 1;
    double prev = 0, ratio = 0;
    for (size_t i = 2; i < n; i++) {
        double c = observer_slot_vr_get(s, i);
        alternating &= b*c < 0 && fabs(b) < fabs(c)*(1 - 1e-9);
        double det = b*b - a*c;
        if (!(det > 0)) damped = 0;
        if (damped && i == 3) {
            ratio = prev / det;
            damped = ratio > 0 && ratio < 1 - 1e-6;
        }
        if (i > 3 && !(fabs(prev - ratio*det) <= 1e-6*prev)) damped = 0;
        if (!damped && !alternating) return 0;
        prev = det;
        a = b;
        b = c;
    }
    if (damped) return 1;
    if (!alternating) return 0;
    /* A shrinking transient can approach a permanent two-cycle. Use
     * three same-parity magnitudes to extrapolate its residual by
     * Aitken delta-squared. A reciprocal tail leaves about half its
     * current magnitude; a near-constant swing leaves nearly all. */
    double small = fabs(observer_slot_vr_get(s, 0));
    double mid = fabs(observer_slot_vr_get(s, 2));
    double large = fabs(observer_slot_vr_get(s, 4));
    double curvature = (large - mid) - (mid - small);
    return curvature <= 0 || 3 * (mid - small) * (mid - small) >= small * curvature;
}

static int obs_num_oscillating(const ObserverSlot *s) {
    if (isnan(s->last_value)) return 0;
    if (isinf(s->last_value)) return obs_num_opposite_inf(s);
    if (!(obs_num_rel_oscillating(s) || observer_slot_raw_oscillating(s)
          || obs_num_bounded_oscillating(s))) return 0;
    return !obs_alternating_runaway(s) && !obs_contracting_swing(s);
}

/* Finite drift can look small relative to the current value. Check
 * both alternating parity drift and same-sign progress without a
 * resolved decaying envelope, as in the settlement veto. */
static int obs_num_diverging(const ObserverSlot *s) {
    if (isnan(s->last_value)) return 0;
    if (isinf(s->last_value)) return !obs_num_opposite_inf(s);
    return observer_slot_raw_diverging(s);
}

/* D2's bounded approximation uses reference.py's diverging, not the
 * incumbent diverging predicate. w is oldest-first, as in that reference. */
static int obs_num_reference_diverging(const ObserverSlot *s, const double *w, size_t n, size_t full) {
    if (n < full) return 0;
    double scale = obs_floor_scale(s);
    double tau = g_obs_dh_zero * obs_fmax(fabs(w[n - 1]), scale);
    int positive = 1, negative = 1;
    for (size_t i = 1; i < n; i++) {
        double d = w[i] - w[i - 1];
        if (!(d > tau)) positive = 0;
        if (!(d < -tau)) negative = 0;
    }
    if (!positive && !negative) return 0;
    double sum_log = 0.0;
    for (size_t i = 2; i < n; i++) {
        double a = w[i - 1] - w[i - 2], b = w[i] - w[i - 1];
        sum_log += log(fabs(b) / fabs(a));
    }
    return exp(sum_log / (double)(n - 2)) >= 1.0 - 1e-9;
}

static int obs_num_reference_expanding(const double *w, size_t n) {
    double mean = 0.0;
    for (size_t i = 0; i < n; i++) mean += w[i];
    mean /= (double)n;
    size_t half = n / 2;
    double older = 0.0, newer = 0.0;
    int crossings = 0;
    for (size_t i = 0; i < n; i++) {
        double d = w[i] - mean, magnitude = fabs(d);
        if (i < half) {
            if (magnitude > older) older = magnitude;
        } else {
            if (magnitude > newer) newer = magnitude;
        }
        if (i && (w[i - 1] - mean) * d < 0.0) crossings++;
    }
    return crossings >= 2 && newer > older;
}

static int obs_num_improving(const ObserverSlot *s) {
    if (!s->best_used || s->since >= observer_slot_window(s)
        || !obs_num_finite_window(s)) return 0;
    size_t n = obs_num_value_count(s);
    size_t full = EIGS_NARROW(size_t, observer_slot_window(s)) + 1;
    double w[OBSERVER_WINDOW_MAX + 1];
    for (size_t i = 0; i < n; i++)
        w[i] = observer_slot_value_get(s, n - 1 - i).value;
    return !obs_num_reference_diverging(s, w, n, full)
        && !(n >= full && obs_num_reference_expanding(w, n));
}

/* #1753: below the settle tolerance, a chance excess of recent
 * variation is weak evidence against settlement. Keep the #422 veto
 * for fixed-size steps or recurring swings, independently of the
 * Hardy oscillation predicate. Exact steps retain their raw veto. */
static int obs_swing_veto(const ObserverSlot *s, int all_zero) {
    if (!observer_slot_raw_oscillating(s)) return 0;
    if (!all_zero || observer_slot_all_exact(s)) return 1;
    size_t n = obs_v_count(s);
    double eps = observer_slot_noise_floor(s);
    /* A fixed-step random walk has a persistent magnitude even
     * when its signs never repeat (#2407 quiet-jitter controls). */
    double magnitude = fabs(observer_slot_vr_get(s, 0));
    size_t same = 1;
    while (same < n && fabs(fabs(observer_slot_vr_get(s, same)) - magnitude) <= eps)
        same++;
    if (same == n) return 1;
    for (size_t period = 2; period <= n / 2; period++) {
        size_t i = period;
        for (; i < n; i++)
            if (fabs(observer_slot_vr_get(s, i) - observer_slot_vr_get(s, i-period)) > eps)
                break;
        if (i == n) return 1;
    }
    return 0;
}

/* A full finite window of relative steps under dh_zero, with raw
 * guards for persistent drift and repeating swings. */
static int obs_num_converged(const ObserverSlot *s) {
    if (obs_v_count(s) < EIGS_NARROW(size_t, observer_slot_window(s))
        || !obs_num_finite_window(s)) return 0;
    int all_zero, all_small;
    obs_num_flags(s, &all_zero, &all_small);
    if (!all_zero) return 0;
    if (observer_slot_raw_diverging(s) || obs_swing_veto(s, all_zero)) return 0;
    return 1;
}

/* A trend needs evidence of motion: exact-zero steps are neutral because
 * repeated sampling must neither break a direction nor manufacture one. */
static int observer_slot_raw_one_direction(const ObserverSlot *s, size_t n) {
    int first_negative = 0;
    size_t nonzero = 0;
    for (size_t i = 0; i < n; i++) {
        double step = observer_slot_vr_get(s, i);
        if (step == 0.0) continue;
        if (nonzero == 0)
            first_negative = signbit(step) ? 1 : 0;
        else if ((signbit(step) ? 1 : 0) != first_negative)
            return 0;
        nonzero++;
    }
    return nonzero >= 2;
}

/* Equilibrium: balanced motion — window mean ~ 0 and variance under the
 * deadband², individual steps possibly larger. A one-direction trajectory
 * is a trend, not an equilibrium, even after its steps enter the converged
 * deadband (#1891 makes this distinction observable for damped tails). */
static int obs_num_equilibrium(const ObserverSlot *s) {
    if (observer_slot_nonfinite(s)) return 0;
    size_t N = EIGS_NARROW(size_t, observer_slot_window(s));
    if (obs_v_count(s) < N) return 0;
    if (observer_slot_raw_one_direction(s, N) || observer_slot_raw_oscillating(s)) return 0;
    double sum = 0.0;
    for (size_t i = 0; i < N; i++) sum += observer_slot_v_get(s, i);
    double mean = sum / (double)N;
    if (fabs(mean) >= g_obs_dh_zero) return 0;
    double var = 0.0;
    for (size_t i = 0; i < N; i++) {
        double d = observer_slot_v_get(s, i) - mean;
        var += d * d;
    }
    var /= (double)N;
    return (var < g_obs_dh_zero * g_obs_dh_zero) ? 1 : 0;
}

/* Stable, the incumbent's test (v0.47.0, restored by the reveal, #2407) on
 * this build's observations: small motion. A full window of relative steps,
 * every one under dh_small, no two steps in a row of opposite sign that are
 * both above dh_zero, and the window neither raw-diverging nor
 * raw-oscillating. It may carry steady drift (a harmonic-class crawl reads
 * stable). A window holding a value that is not finite is refused.
 * converged implies stable. */
static int obs_num_stable(const ObserverSlot *s) {
    size_t N = EIGS_NARROW(size_t, observer_slot_window(s));
    if (obs_v_count(s) < N || !obs_num_finite_window(s)) return 0;
    int all_zero, all_small;
    obs_num_flags(s, &all_zero, &all_small);
    if (!all_small || observer_slot_raw_diverging(s) || obs_swing_veto(s, all_zero)) return 0;
    for (size_t i = 0; i + 1 < N; i++) {
        double a = observer_slot_v_get(s, i);
        double b = observer_slot_v_get(s, i + 1);
        if (a * b < 0.0 && fabs(a) > g_obs_dh_zero && fabs(b) > g_obs_dh_zero) return 0;
    }
    return 1;
}

/* Numeric `report`: the canonical priority order over the family above,
 * `moving` for a full window in no band, and report_value's historical
 * partial-window fallback preserved verbatim. */
static const char *obs_num_report(const ObserverSlot *s) {
    if (!s || !s->v_used) return "equilibrium";
    if (isnan(s->last_value)) return "undefined";
    size_t cnt = obs_v_count(s);
    if (obs_num_oscillating(s)) return "oscillating";
    if (obs_num_diverging(s)) return "diverging";
    if (cnt == 0) return "equilibrium";
    if (obs_num_improving(s)) return "improving";
    if (cnt >= EIGS_NARROW(size_t, observer_slot_window(s))) {
        if (obs_num_converged(s)) return "converged";
        if (obs_num_equilibrium(s)) return "equilibrium";
        if (obs_num_stable(s)) return "stable";
        return "moving";
    }
    int all_zero, all_small;
    obs_num_flags(s, &all_zero, &all_small);
    (void)all_zero;
    if (all_small) return "stable";
    return "moving";
}

/* Route: value channel iff the most recent observed assignment was numeric. */
static int obs_route_num(const ObserverSlot *s) {
    return s && s->v_used && s->v_last;
}

/* Public predicates: dispatch numeric bindings to the value-channel family
 * above (#861); everything else keeps the entropy classifiers below. The
 * numeric route handles non-finite positions itself, so the entropy route
 * does not substitute a result for those observations. */
static int obs_entropy_converged(const ObserverSlot *s) {
    if (!s) return 0;
    size_t N = EIGS_NARROW(size_t, observer_slot_window(s));
    if (obs_dh_count(s) < N) return 0;
    for (size_t i = 0; i < N; i++)
        if (fabs(observer_slot_window_get(s, i)) >= g_obs_dh_zero) return 0;
    return (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;
}

/* Require a full finite oscillation history. Compare every available
 * pair at lag k, including the shared endpoint of two length-eight cycles.
 * A single near return in an irregular series is insufficient. */
int observer_slot_chaotic(const ObserverSlot *s) {
    if (!obs_route_num(s) || s->values_count < RECURRENCE_VALUES ||
        !obs_num_oscillating(s) || obs_num_converged(s)) return 0;
    double x[RECURRENCE_VALUES];
    for (int i = 0; i < RECURRENCE_VALUES; i++) {
        x[i] = observer_slot_value_get(s, EIGS_NARROW(size_t, i)).value;
        if (!isfinite(x[i])) return 0;
    }
    for (int k = 1; k <= (RECURRENCE_VALUES - 1) / 2; k++) {
        int i = k;
        for (; i < RECURRENCE_VALUES; i++) {
            double step = relative_step(s, x[i] - x[i - k], x[i], x[i - k]);
            if (fabs(step) >= g_obs_dh_zero) break;
        }
        if (i == RECURRENCE_VALUES) return 0;
    }
    return 1;
}

int observer_slot_converged(const ObserverSlot *s) {
    if (obs_route_num(s)) return obs_num_converged(s);
    if (s && s->eq_seen) return observer_slot_eq_settled(s);
    return obs_entropy_converged(s);
}

int observer_slot_equilibrium(const ObserverSlot *s) {
    if (obs_route_num(s)) return obs_num_equilibrium(s);
    if (!s) return 0;
    size_t N = EIGS_NARROW(size_t, observer_slot_window(s));
    if (obs_dh_count(s) < N) return 0;
    double sum = 0.0;
    for (size_t i = 0; i < N; i++) sum += observer_slot_window_get(s, i);
    double mean = sum / (double)N;
    if (fabs(mean) >= g_obs_dh_zero) return 0;
    double var = 0.0;
    for (size_t i = 0; i < N; i++) {
        double d = observer_slot_window_get(s, i) - mean;
        var += d * d;
    }
    var /= (double)N;
    return (var < g_obs_dh_zero * g_obs_dh_zero) ? 1 : 0;
}

/* Windowed predicates over the binding's observer slot. */
int observer_slot_improving(const ObserverSlot *s) {
    if (obs_route_num(s)) return obs_num_improving(s);
    size_t cnt = s ? obs_dh_count(s) : 0;
    if (cnt < 3) return 0;
    double sum = 0.0; int down = 0;
    for (size_t i = 0; i < cnt; i++) {
        double w = observer_slot_window_get(s, i);
        sum += w;
        if (w < -g_obs_dh_small) down++;
    }
    return (sum < 0.0 && EIGS_NARROW(size_t, down * 5) >= cnt * 3) ? 1 : 0;
}

int observer_slot_diverging(const ObserverSlot *s) {
    if (obs_route_num(s)) return obs_num_diverging(s);
    size_t cnt = s ? obs_dh_count(s) : 0;
    if (cnt < 3) return 0;
    double sum = 0.0; int up = 0;
    for (size_t i = 0; i < cnt; i++) {
        double w = observer_slot_window_get(s, i);
        sum += w;
        if (w > g_obs_dh_small) up++;
    }
    return (sum > 0.0 && EIGS_NARROW(size_t, up * 5) >= cnt * 3) ? 1 : 0;
}

int observer_slot_oscillating(const ObserverSlot *s) {
    if (obs_route_num(s)) return obs_num_oscillating(s);
    size_t cnt = s ? obs_dh_count(s) : 0;
    if (cnt < 3) return 0;
    const int FLIPS = (observer_slot_window(s) + 2) / 3;
    int flips = 0;
    for (size_t i = 0; i + 1 < cnt; i++) {
        double a = observer_slot_window_get(s, i);
        double b = observer_slot_window_get(s, i + 1);
        if (a * b < 0.0 && fabs(a) > g_obs_dh_zero && fabs(b) > g_obs_dh_zero) flips++;
    }
    return (flips >= FLIPS) ? 1 : 0;
}

static int obs_entropy_stable(const ObserverSlot *s) {
    size_t cnt = s ? obs_dh_count(s) : 0;
    if (cnt < EIGS_NARROW(size_t, observer_slot_window(s))) return 0;
    if (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) return 0;
    for (size_t i = 0; i < cnt; i++)
        if (fabs(observer_slot_window_get(s, i)) >= g_obs_dh_small) return 0;
    for (size_t i = 0; i + 1 < cnt; i++) {
        double a = observer_slot_window_get(s, i);
        double b = observer_slot_window_get(s, i + 1);
        if (a * b < 0.0 && fabs(a) > g_obs_dh_zero && fabs(b) > g_obs_dh_zero) return 0;
    }
    return 1;
}

/* The snapshot is detached and bounded by observer_eq_within_budget.
 * Its caller owns the slot or holds the shared-env fold lock while querying. */
int observer_slot_stable(const ObserverSlot *s) {
    if (obs_route_num(s)) return obs_num_stable(s);
    if (s && s->eq_seen) {
        /* S10-D1 retains bank stability for a snapshot reaching a NaN
         * buffer: its entropy can be stable while IEEE equality can never
         * certify convergence. Finite snapshots keep #2048's equality
         * route. Refusal clears bounded-window eligibility even when the
         * older entropy window was already stable. */
        if (obs_eq_count(s) < EIGS_NARROW(size_t, observer_slot_window(s))) return 0;
        if (s->eq_last && !equal_structure_reflexive(s->eq_last))
            return obs_entropy_stable(s);
        return observer_slot_eq_settled(s);
    }
    return obs_entropy_stable(s);
}

/* #871: the predicate vocabulary, in kind order. The parser derives a kind as
 * `TOK_CONVERGED + k` (parser.c:842) and vm_slot_predicate switches on the same
 * k, so this table is the one place the words live — lint's W016 reads it too,
 * rather than keeping a second copy that could drift out of order. */
static const char *EIGS_PREDICATE_NAMES[] = {
    "converged", "stable", "improving", "oscillating", "diverging", "equilibrium", "chaotic"
};

const char* eigs_predicate_name(unsigned kind) {
    return kind < sizeof(EIGS_PREDICATE_NAMES) / sizeof(*EIGS_PREDICATE_NAMES)
        ? EIGS_PREDICATE_NAMES[kind] : "predicate";
}

/* Slot mirror of builtin_report — same priority order and partial-window
 * fallback, reading the slot trajectory instead of a Value's. */
/* The entropy-channel report — the classifier for non-numeric bindings, and
 * the explicit `classify of [t, "entropy"]` channel. Routed callers go
 * through observer_slot_report below. */
const char *observer_slot_report_entropy(const ObserverSlot *s) {
    if (!s) return NULL;
    if (observer_slot_oscillating(s)) return "oscillating";
    if (observer_slot_diverging(s))   return "diverging";
    if (observer_slot_improving(s))   return "improving";
    if (obs_entropy_converged(s))     return "converged";
    if (observer_slot_equilibrium(s)) return "equilibrium";
    if (obs_entropy_stable(s))        return "stable";
    /* #735: the instantaneous fallback is for a PARTIAL window only. Ungated,
     * it let a full window whose six predicates are all false still be labelled
     * from the last dH alone — a low-entropy gray-band drift (every step under
     * dh_small, so not improving/diverging per #187; mean over dh_zero, so not
     * equilibrium/converged; entropy under h_low, so not stable) reported
     * "equilibrium" while nothing was settled. PREDICATES.md guarantees report
     * agrees with the bare predicates at a full window, so at a full window the
     * windowed helpers are the ONLY authority: no band true means the residual
     * band, "moving" — the same label the value channel uses for exactly this
     * state. Reporting a still-moving value as settled is what broke the
     * documented settled-plus-hold recipe. */
    if (obs_dh_count(s) >= EIGS_NARROW(size_t, observer_slot_window(s))) return "moving";
    /* Partial-window best-effort label (mirrors builtin_report's tail). */
    if (fabs(s->ent_dH) < g_obs_dh_zero) return "equilibrium";
    if (fabs(s->ent_dH) < g_obs_dh_small && s->ent_entropy >= OBSERVER_H_LOW_DEFAULT) return "stable";
    return "stable";
}

/* #861: `report` uses the value channel for a binding whose latest observed
 * assignment is numeric, entropy otherwise. #1992 deliberately narrows the
 * latter statement for predicates: non-numeric converged/stable use equality,
 * while report remains the canonical entropy classification surface. */
const char *observer_slot_report(const ObserverSlot *s) {
    if (obs_route_num(s)) return obs_num_report(s);
    return observer_slot_report_entropy(s);
}

/* #294 value-signal report — since #861 this is the numeric classifier
 * itself, shared with `report`/the predicates on numeric bindings, so the
 * explicit `report_value of x` surface and the routed words can never
 * disagree about the same trajectory. The old body lives on as
 * obs_num_report; the historical head cases (no trajectory / one value →
 * "equilibrium") and the partial-window fallback are preserved there. */
const char *observer_slot_report_value(const ObserverSlot *s) {
    return obs_num_report(s);
}


/* ---- #711: query-time entropy — the current-state channel. -------------
 * The stored slot entropy is a snapshot taken at the last ASSIGNMENT, so an
 * in-place mutation (dict_set, append, an indexed scalar store) left it
 * stale — measured fleet-wide at 1.42% of folds, ~127 stale observations
 * per question asked. The split: `entropy` is a pure function of the
 * binding's CURRENT value and is recomputed here at ask time (post-#685
 * that is O(own size)); `dH` is a trajectory and stays recorded at
 * assignment. The fresh value is NEVER stored back into the slot — a
 * query must not perturb the recorded trajectory (dH/last_entropy keep
 * their assignment-sequence meaning, and adding a query to a program
 * cannot change what the next assignment's dH will be).
 *
 * Returns 1 and fills *out when the slot currently holds a measurable
 * value (number or heap value); 0 otherwise (caller falls back to the
 * stored snapshot). The slot word is read under the #607 module-env lock
 * (the #708/TSan discipline); a heap value is incref'd under the lock and
 * walked after release, so a concurrent rebind cannot free it mid-walk.
 * A counted reference protects lifetime, while the owner check before
 * the walk protects the container's contents from a competing writer. */
/* #711: exported for call sites that already hold the module-env lock
 * (the SIGUSR1 dump) and so cannot go through observer_entropy_now —
 * the mutex is not recursive. Single source of truth stays entropy_of_num. */
int observer_entropy_now(Env *e, int idx, double *out) {
    if (!e || idx < 0) return 0;
    Value *held = NULL;
    env_dump_lock(e);
    if (idx < e->count) {
        EigsSlot s = e->values[idx];
        if (slot_is_bool(s)) held = make_bool(slot_as_bool(s));
        else if (slot_is_ptr(s)) {
            Value *v = slot_as_ptr(s);
            if (v && v->type != VAL_NULL && !val_is_number(v)) {
                held = v; val_incref(held);
            }
        }
    }
    env_dump_unlock(e);
    if (!held) return 0;
    if (value_foreign(held)) {
        Value *view = value_reader_view(held);
        val_decref(held);
        if (!view) return 0;
        held = view;
    }
    *out = compute_entropy(held);
    val_decref(held);
    return 1;
}

/* ---- #421: trajectory snapshots across call boundaries. ----------------
 * The observer's state is binding-identity (Env::obs[slot]) — passing x
 * into a function gives the callee a fresh slot with no history, so a
 * contract function cannot classify what its caller built up. `trajectory
 * of x` snapshots the slot's windows into a plain dict VALUE, which does
 * survive the call; `classify of t` rebuilds a slot from the dict and runs
 * the same classifiers. The dict is deliberately transparent (inspectable,
 * JSON-able, tape-visible as <dict:N>) rather than an opaque handle. */

Value *observer_slot_trajectory(const ObserverSlot *s) {
    Value *out = make_dict(16);
    int numeric = s && s->v_last && s->v_used;
    int vc = s ? EIGS_NARROW(int, obs_v_count(s)) : 0;
    int dc = s && !numeric ? EIGS_NARROW(int, obs_dh_count(s)) : 0;
    Value *rel = make_list_heap(vc + 1), *raw = make_list_heap(vc + 1);
    Value *exact = make_list_heap(vc + 1), *values = make_list_heap(vc + 2);
    Value *dh = make_list_heap(dc + 1);
    for (int i = vc - 1; i >= 0; i--) {
        list_append_owned(rel, make_float(observer_slot_v_get(s, EIGS_NARROW(size_t, i))));
        list_append_owned(raw, observer_number_value(observer_slot_step(s, EIGS_NARROW(size_t, i))));
        list_append_owned(exact, make_bool(observer_slot_exact_get(s, EIGS_NARROW(size_t, i))));
    }
    int xc = s ? s->values_count : 0;
    if (xc > observer_slot_window(s) + 1) xc = observer_slot_window(s) + 1;
    for (int i = xc - 1; i >= 0; i--)
        list_append_owned(values, observer_number_value(observer_slot_value_get(s, EIGS_NARROW(size_t, i))));
    for (int i = dc - 1; i >= 0; i--)
        list_append_owned(dh, make_float(observer_slot_window_get(s, EIGS_NARROW(size_t, i))));
    dict_set_owned(out, "kind", make_str("trajectory"));
    dict_set_owned(out, "rel", rel); dict_set_owned(out, "raw", raw);
    if (vc == OBSERVER_WINDOW_N && s->v_cap == OBSERVER_WINDOW_N) {
        Value *prior = make_list_heap(OBSERVER_WINDOW_N / 2);
        for (int i = OBSERVER_WINDOW_N / 2 - 1; i >= 0; i--)
            list_append_owned(prior, observer_number_value((ObserverNumber){
                .value = s->v_raw[obs_prior_index(s, i)] }));
        dict_set_owned(out, "prior_raw", prior);
    }
    dict_set_owned(out, "exact", exact); dict_set_owned(out, "values", values);
    dict_set_owned(out, "dh", dh);
    dict_set_owned(out, "entropy", numeric ? make_null() : make_float(s ? s->ent_entropy : 0.0));
    dict_set_owned(out, "dH", numeric ? make_null() : make_float(s ? s->ent_dH : 0.0));
    dict_set_owned(out, "last_entropy", numeric ? make_null() : make_float(s ? s->ent_last_entropy : 0.0));
    dict_set_owned(out, "last_value", s && s->v_used ?
        observer_number_value((ObserverNumber){s->last_value, s->last_int, s->last_is_int}) : make_null());
    dict_set_owned(out, "best", s && s->best_used ? make_float(s->best) : make_null());
    dict_set_owned(out, "since", s && s->since != UINT8_MAX ? make_int(s->since) : make_null());
    dict_set_owned(out, "observed", make_bool(s && s->used));
    dict_set_owned(out, "numeric", make_bool(numeric));
    dict_set_owned(out, "window", make_int(observer_slot_window(s)));
    return out;
}

void observer_slot_dispose(ObserverSlot *s) {
    free(s->v_rel); free(s->v_raw); free(s->v_exact); free(s->v_values);
    free(s->dh_window); free(s->eq_window); val_decref(s->eq_last);
    memset(s, 0, sizeof *s);
}

/* Snapshot signals deliberately retain IEEE values. The ordinary scalar
 * API rejects non-finite data; this validated numeric payload is observer
 * history, not a scalar data conversion. */
static double observer_snapshot_number(const Value *v) {
    EigsNum n = {0};
    (void)eigs_number_read(v, &n, __func__);
    return n.is_int ? (double)n.value.i64 : n.value.f64;
}

int observer_slot_from_trajectory(ObserverSlot *out, Value *dict) {
    memset(out, 0, sizeof *out);
    out->since = UINT8_MAX;
    if (!dict || dict->type != VAL_DICT) return 0;
    EIGS_VIEW(kv); EIGS_VIEW(rv); EIGS_VIEW(bv); EIGS_VIEW(dv);
    EIGS_VIEW(ev); EIGS_VIEW(xv); EIGS_VIEW(nv); EIGS_VIEW(ov); EIGS_VIEW(wv);
    EIGS_VIEW(pv);
    Value *kind = dict_get_view(dict, "kind", &kv);
    Value *rel = dict_get_view(dict, "rel", &rv), *raw = dict_get_view(dict, "raw", &bv);
    Value *dh = dict_get_view(dict, "dh", &dv), *ex = dict_get_view(dict, "exact", &ev);
    Value *xs = dict_get_view(dict, "values", &xv), *numeric = dict_get_view(dict, "numeric", &nv);
    Value *observed = dict_get_view(dict, "observed", &ov), *win = dict_get_view(dict, "window", &wv);
    if (!kind || kind->type != VAL_STR || val_str_has_nul(kind) || strcmp(kind->data.str, "trajectory") ||
        !rel || rel->type != VAL_LIST || !raw || raw->type != VAL_LIST ||
        !dh || dh->type != VAL_LIST || (numeric && numeric->type != VAL_BOOL) ||
        (observed && observed->type != VAL_BOOL)) return 0;
    if (win) {
        if (!val_is_number(win)) return 0;
        double n = observer_snapshot_number(win);
        if (!isfinite(n) || n != floor(n) ||
            !FLOAT_TO_INT_TRUNC_CHECKED_RANGE(n, uint8_t, OBSERVER_WINDOW_MIN,
                                              OBSERVER_WINDOW_MAX, &out->win_override)) return 0;
    }
    int n = observer_slot_window(out), vc = rel->data.list.count;
    if (raw->data.list.count != vc) return 0;
    out->used = observed ? observed->data.boolean != 0 : 1;
    out->v_used = out->v_last = numeric ? numeric->data.boolean != 0 : vc != 0;
    int current_numeric = out->v_last;
    if (out->v_used || (xs && xs->type == VAL_LIST && xs->data.list.count != 0)) {
        if (!ex || ex->type != VAL_LIST || ex->data.list.count != vc ||
            !xs || xs->type != VAL_LIST || xs->data.list.count != vc + 1) return 0;
        /* Rebuild the signal by recording the retained inputs, then restore
         * D2's history-wide scalars. Never infer values from rounded deltas. */
        int xc = xs->data.list.count, first = xc > n + 1 ? xc - n - 1 : 0;
        out->v_used = 0;
        for (int i = first; i < xc; i++) {
            EigsSlot v = list_slot(xs, i);
            if (!observer_slot_is_numeric(v)) goto bad;
            observer_slot_record_num(out, v);
        }
        for (int i = first; i < vc; i++) {
            EigsSlot r = list_slot(rel, i), d = list_slot(raw, i), e = list_slot(ex, i);
            if (!observer_slot_is_numeric(r) || !observer_slot_is_numeric(d) || !slot_is_bool(e)) goto bad;
            size_t back = EIGS_NARROW(size_t, vc - 1 - i);
            int j = EIGS_NARROW(int, out->v_window_head) - 1 - EIGS_NARROW(int, back);
            while (j < 0) j += out->v_cap;
            out->v_rel[j] = observer_number(r).value;
            out->v_raw[j] = observer_number(d).value;
            if (slot_as_bool(e) && !out->v_exact[j]) goto bad;
            out->v_exact[j] = EIGS_NARROW(uint8_t, slot_as_bool(e));
        }
    }
    Value *prior = dict_get_view(dict, "prior_raw", &pv);
    if (prior && n == OBSERVER_WINDOW_N && out->v_window_count == n) {
        if (prior->type != VAL_LIST || prior->data.list.count != n / 2) goto bad;
        for (int i = 0; i < n / 2; i++) {
            EigsSlot d = list_slot(prior, n / 2 - 1 - i);
            if (!observer_slot_is_numeric(d)) goto bad;
            out->v_raw[obs_prior_index(out, i)] = observer_number(d).value;
        }
    }
    out->v_last = EIGS_NARROW(uint8_t, current_numeric);
    out->dh_window = xcalloc(EIGS_NARROW(size_t, n), sizeof(double)); out->dh_cap = EIGS_NARROW(uint8_t, n);
    int dc = dh->data.list.count, first = dc > n ? dc - n : 0;
    for (int i = first; i < dc; i++) {
        EigsSlot v = list_slot(dh, i);
        if (!observer_slot_is_numeric(v)) goto bad;
        out->dh_window[out->dh_window_count++] = observer_number(v).value;
    }
    out->dh_window_head = EIGS_NARROW(uint8_t, out->dh_window_count % n);
    const char *keys[] = {"entropy", "dH", "last_entropy", "best"};
    double *dst[] = {&out->ent_entropy, &out->ent_dH, &out->ent_last_entropy, &out->best};
    for (int i = 0; i < 4; i++) {
        EIGS_VIEW(vv); Value *v = dict_get_view(dict, keys[i], &vv);
        if (!v || v->type == VAL_NULL) continue;
        if (!val_is_number(v)) goto bad;
        *dst[i] = observer_snapshot_number(v);
        if (i == 3) { if (!isfinite(*dst[i])) goto bad; out->best_used = 1; }
    }
    out->since = UINT8_MAX;
    {   /* Own block: clang refuses a goto that jumps past a cleanup-attributed
         * declaration at function scope (the gotos above target `bad`). */
        EIGS_VIEW(sv); Value *since = dict_get_view(dict, "since", &sv);
        if (since && since->type != VAL_NULL) {
            if (!val_is_number(since)) goto bad;
            double age = observer_snapshot_number(since);
            if (!isfinite(age) || age != floor(age) ||
                !FLOAT_TO_INT_TRUNC_CHECKED(age, uint8_t, &out->since)) goto bad;
        }
    }
    out->obs_age = out->dh_window_count + out->v_window_count;
    return 1;
bad:
    observer_slot_dispose(out);
    return 0;
}


/* g_last_observer, g_builtin_call_env, g_unobserved_depth are EigsThread
 * fields. See the macros
 * in eigenscript.h that bridge the source identifiers to those fields. */

/* Phase 8: release per-thread NUM freelist memory + intern table at detach.
 * The freelist stores recyclable NUM Values; the intern table owns names.
 * Called from eigs_thread_detach BEFORE eigs_current is cleared, so
 * the bridge macros still resolve. */
void eigs_thread_drain_caches(EigsThread *th) {
    if (!th) return;

    /* num_freelist: each entry's link word (EIGS_NUM_LINK, inside data) holds
     * the next-pointer. Save next, free node, advance. */
    Value *vn = th->num_freelist;
    while (vn) {
        Value *next;
        memcpy(&next, EIGS_NUM_LINK(vn), sizeof(Value *));
        free(vn);
        vn = next;
    }
    th->num_freelist = NULL;
    th->num_freelist_count = 0;
    /* The thread owns both disjoint box pools; detach ends every parked
     * integer's lifetime just as it does every parked float's. */
    vn = th->int_freelist;
    while (vn) {
        Value *next;
        eigs_num_park_unpoison(vn);
        EIGS_VG_DEFINED(vn, sizeof(*vn));
        memcpy(&next, EIGS_NUM_LINK(vn), sizeof(next));
        free(vn);
        vn = next;
    }
    th->int_freelist = NULL;
    th->int_freelist_count = 0;

    /* Private keys (env_intern_scope_key) are Value-owned in the state registry;
     * detaching their creator must not release keys that surviving Values use. */

    /* env_name_interns (#1065): release the THREAD's ref on its intern
     * table. Chunks created on this thread hold their own refs (they carry
     * pointers into the table and may outlive the thread as function values
     * sent through a channel), so the table -- bucket heads + nodes owning
     * ->name -- frees on the last release, not here. */
    env_intern_table_unref(th->intern_tbl);
    th->intern_tbl = NULL;
}

/* The text is in the same block, behind the entry. */
static EnvNameIntern *env_name_new(const char *name, uint32_t h) {
    size_t n = strlen(name) + 1;
    EnvNameIntern *it = xcalloc(1, sizeof *it + n);
    it->name = memcpy(it + 1, name, n);
    it->hash = h;
    return it;
}

/* The table of a run starts small, as it can wait for a collection. */
EnvInternTable *env_intern_table_new(EnvInternTable *outer) {
    EnvInternTable *t = xcalloc(1, sizeof *t);
    t->refcount = 1;
    t->mask = (outer ? 64 : ENV_NAME_INTERN_BUCKETS) - 1;
    t->buckets = xcalloc_array(t->mask + 1, sizeof *t->buckets);
    t->outer = outer;
    env_intern_table_ref(outer);
    return t;
}

void env_intern_table_ref(EnvInternTable *t) {
    if (!t) return;
    __atomic_add_fetch(&t->refcount, 1, __ATOMIC_RELAXED);
}

void env_intern_table_unref(EnvInternTable *t) {
    if (!t) return;
    if (__atomic_sub_fetch(&t->refcount, 1, __ATOMIC_ACQ_REL) > 0) return;
    for (uint32_t i = 0; i <= t->mask; i++) {
        EnvNameIntern *it = t->buckets[i];
        while (it) {
            EnvNameIntern *next = it->next;
            free(it);
            it = next;
        }
    }
    free(t->buckets);
    env_intern_table_unref(t->outer);
    free(t);
}

static void env_intern_add(EnvInternTable *t, EnvNameIntern *it) {
    if (t->count > t->mask) {
        uint32_t mask = t->mask * 2 + 1;
        EnvNameIntern **buckets = xcalloc_array((size_t)mask + 1, sizeof *buckets);
        for (uint32_t i = 0; i <= t->mask; i++)
            for (EnvNameIntern *held = t->buckets[i], *next; held; held = next) {
                next = held->next;
                held->next = buckets[held->hash & mask];
                buckets[held->hash & mask] = held;
            }
        free(t->buckets);
        t->buckets = buckets;
        t->mask = mask;
    }
    it->next = t->buckets[it->hash & t->mask];
    t->buckets[it->hash & t->mask] = it;
    t->count++;
}

/* The thread's own table, which is around those of its sandbox runs. What
 * outlives a run takes new names from there, or it would keep all of the run. */
static EnvInternTable *env_intern_own_table(void) {
    EnvInternTable *t = eigs_current->intern_tbl;
    while (t->outer) t = t->outer;
    return t;
}

/* The copy of a name in table *t or one around it, made in *t if there is none.
 * *t is then the table that has it: a reference to that one keeps the name. */
static char *env_intern_name_in(EnvInternTable **t, const char *name, uint32_t h);

/* Leaf references: no outgoing runtime-object edges and no GC traversal.
 * Callers serialize this list exactly as the names they publish. */
static void intern_ref_add(EnvInternRef **refs, EnvInternTable *table) {
    if (!table) return;
    for (EnvInternRef *r = *refs; r; r = r->next)
        if (r->table == table) return;
    EnvInternRef *r = xmalloc(sizeof(*r));
    env_intern_table_ref(table);
    r->table = table; r->next = *refs; *refs = r;
}
static void intern_refs_release(EnvInternRef **refs) {
    EnvInternRef *r = *refs; *refs = NULL;
    while (r) {
        EnvInternRef *next = r->next;
        env_intern_table_unref(r->table); free(r); r = next;
    }
}
void env_retain_intern_table(Env *env, EnvInternTable *table) {
    intern_ref_add(&env->intern_refs, table);
}

/* Creation and promotion reserve single-threaded execution. Workers can
 * still drop existing objects concurrently. Recycle a slot only after both
 * the target and all handles have gone, so stale handles cannot revive. */
static void identity_drop(Value *v) {
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->identity_lock);
    ObjectIdentity *id = &st->identities[v->identity_slot];
    if (v->type != VAL_WEAK) {
        id->target = NULL;
        if (!g_vm_multithreaded && st->weak_checked_slot == v->identity_slot)
            st->weak_checked_slot = 0;
    }
    if (--id->owners == 0) {
        gc_weak_witness_free(id);
        id->next_free = st->first_free_identity;
        st->first_free_identity = v->identity_slot;
    }
    v->identity_slot = 0;
    pthread_mutex_unlock(&st->identity_lock);
}

/* Lists, dictionaries and functions hold each other to any depth, and freeing
 * a child from inside its parent uses the C stack at every level. So only this
 * many levels go that way. Containers that die deeper wait in a list, which the
 * outermost free_value on the thread empties before it returns. */
#define FREE_DEPTH_MAX 32
static __thread struct { Value *waiting; int depth; } g_freeing;

/* Where a waiting container keeps the next one, so that waiting needs no memory
 * and cannot fail: the last word of the payload. A list and a function have
 * nothing there. A dictionary has the owners of its key names, which can go
 * first: freeing it does not read a key. */
#define WAITING_LINK(v) ((void *)&(v)->data.dict.intern_refs)
_Static_assert(offsetof(Value, data.list.owner) + sizeof(uint32_t) <=
                   offsetof(Value, data.dict.intern_refs) &&
               offsetof(Value, data.fn.param_intern_tbl) + sizeof(EnvInternTable *) <=
                   offsetof(Value, data.dict.intern_refs),
               "the link of a waiting container must not overlay a list or function field");

/* Whether to free a dead container now. If not, it waits. */
static int free_container_begin(Value *v) {
    if (g_freeing.depth < FREE_DEPTH_MAX) {
        g_freeing.depth++;
        return 1;
    }
    if (v->type == VAL_DICT) intern_refs_release(&v->data.dict.intern_refs);
    memcpy(WAITING_LINK(v), &g_freeing.waiting, sizeof(Value *));
    g_freeing.waiting = v;
    return 0;
}

static void free_container_end(void) {
    while (g_freeing.depth == 1 && g_freeing.waiting) {
        Value *v = g_freeing.waiting;
        memcpy(&g_freeing.waiting, WAITING_LINK(v), sizeof(Value *));
        memset(WAITING_LINK(v), 0, sizeof(Value *));
        free_value(v);
    }
    g_freeing.depth--;
}

void free_value(Value *v) {
    if (!v) return;
    if (v->type == VAL_FN) gc_weak_forget(v);
    if (v->identity_slot) identity_drop(v);
    env_intern_release_value(v);
    if (v->type == VAL_FLOAT) {   /* this list recycles float boxes; an int box has its own, in case VAL_INT below */
#ifndef EIGS_POOL_OFF_NUM
        /* Route freed NUMs to freelist for reuse by make_float */
        if (g_num_freelist_count < NUM_FREELIST_CAP) {
            memcpy(EIGS_NUM_LINK(v), &g_num_freelist, sizeof(Value *));
            g_num_freelist = v;
            g_num_freelist_count++;
            EIGS_VG_NOACCESS(&v->refcount, sizeof(v->refcount));  /* #297/#298 */
            eigs_num_park_poison(v);   /* ASan: all but the link word */
            return;
        }
#endif  /* EIGS_POOL_OFF_NUM (#1665): never park — a refcount-0 NUM is free()d so
         * ASan sees its lifetime end at the real system-allocator boundary. */
        free(v);
        return;
    }
    switch (v->type) {
        case VAL_STR:
            if (v->data.str) free(v->data.str);
            break;
        case VAL_LIST:
            if (!free_container_begin(v)) return;
            for (int i = 0; i < v->data.list.count; i++)
                slot_decref(list_slot(v, i));
            free(*list_values_storage_ref(v));
            free_container_end();
            break;
        case VAL_DICT:
            if (!free_container_begin(v)) return;
            if (v->module_ns) {
                /* #1057: the non-cycle mirror of the module-namespace row of
                 * GC_EDGE_TABLE — a namespace that dies by ordinary
                 * refcounting drops its owning ref on the module env here. */
                Env *me = eigs_module_ns_detach(v);
                if (me) env_decref(me);
            }
            for (int i = 0; i < v->data.dict.used; i++) {
                /* Keys have table/private-node ownership; do not free individually. */
                slot_decref(dict_value_slot(v, i));
            }
            free(v->data.dict.keys);
            free(dict_values_storage(v));
            free(v->data.dict.hash.hashes);
            free(v->data.dict.hash.indices);
            free(v->data.dict.hash.generations);
            intern_refs_release(&v->data.dict.intern_refs);
            free_container_end();
            break;
        case VAL_FN:
            if (!free_container_begin(v)) return;
            free(v->data.fn.name);
            /* Parameters keep an independent leaf table ref, separate from body. */
            free(v->data.fn.params);
            free(v->data.fn.param_hashes);
            env_intern_table_unref(v->data.fn.param_intern_tbl);
            v->data.fn.param_intern_tbl = NULL;
            if (v->data.fn.body_count != -1) {
                /* AST-based function — free body nodes */
                for (int i = 0; i < v->data.fn.body_count; i++)
                    free_ast(v->data.fn.body[i]);
                free(v->data.fn.body);
            }
            /* body_count == -1 means bytecode fn: body is a chunk ptr;
             * this fn holds a ref on it (taken in OP_CLOSURE). This is the
             * non-cycle mirror of the VAL_FN rows of GC_EDGE_TABLE (the
             * collector section below): a fn collected as cyclic garbage already
             * dropped this ref in gc_clear_node (which NULLs body first),
             * so the decref below is a no-op for collected fns and the
             * real drop for fns that die by ordinary refcounting. */
            if (v->data.fn.body_count == -1)
                chunk_decref((struct EigsChunk *)v->data.fn.body);
            {
                Env *clo = v->data.fn.closure;
                v->data.fn.closure = NULL;  /* break cycle before decrement */
                env_decref(clo);
            }
            free_container_end();
            break;
        case VAL_BYTES:
            free(v->data.bytes.data);
            break;
        case VAL_BUFFER:
            free(v->data.buffer.data);
            break;
        case VAL_TEXT_BUILDER:
            free(v->data.text_builder.data);
            break;
        /* No owned memory. Enumerated rather than covered by a `default:` so
         * that -Werror=switch (Makefile CFLAGS) makes a new ValType a build
         * error here instead of a silent leak. */
        case VAL_INT:
#ifndef EIGS_POOL_OFF_NUM
            /* The final reference parks this integer box on its thread's
             * integer-only list for make_int to reuse. */
            if (g_int_freelist_count < INT_FREELIST_CAP) {
                memcpy(EIGS_NUM_LINK(v), &g_int_freelist, sizeof(Value *));
                g_int_freelist = v;
                g_int_freelist_count++;
                EIGS_VG_NOACCESS(&v->refcount, sizeof(v->refcount));
                eigs_num_park_poison(v);
                return;
            }
#endif
            break;
        case VAL_BUILTIN:
            free(v->data.tape_name);
            break;
        case VAL_WEAK:
        case VAL_FLOAT:
        case VAL_NULL:
        case VAL_BOOL:
            break;
    }
    free(v);
}

static inline Value *make_float_pooled(double n) __attribute__((always_inline));
static inline Value *make_float_pooled(double n) {
    Value *v;
#ifndef EIGS_POOL_OFF_NUM
    if (g_num_freelist) {
        v = g_num_freelist;
        memcpy(&g_num_freelist, EIGS_NUM_LINK(v), sizeof(Value *));
        g_num_freelist_count--;
        EIGS_VG_DEFINED(&v->refcount, sizeof(v->refcount));  /* un-poison before reuse */
        eigs_num_park_unpoison(v);
        memset(v, 0, sizeof(Value));
    } else
#endif  /* EIGS_POOL_OFF_NUM (#1665): never satisfy a make_float from the freelist —
         * every heap NUM is a fresh xcalloc. */
    {
        v = xcalloc(1, sizeof(Value));
    }
    v->type = VAL_FLOAT;
    VAL_F64_RAW(v) = n;
    v->refcount = 1;
    return v;
}

/* Construction/copying retains IEEE bits and never raises or writes status.
 * Arithmetic producers report their result before constructing the value. */
Value *make_float(double n) { return make_float_pooled(n); }

/* Large int slots and Value API boundaries own ordinary heap Values.
 * make_int takes a dead box from the integer-only list and restores it as a
 * fresh integer box; integer boxes never enter the float list. */
Value* make_int(int64_t n) {
    Value *v;
#ifndef EIGS_POOL_OFF_NUM
    if (g_int_freelist) {
        v = g_int_freelist;
        memcpy(&g_int_freelist, EIGS_NUM_LINK(v), sizeof(Value *));
        g_int_freelist_count--;
        EIGS_VG_DEFINED(&v->refcount, sizeof(v->refcount));
        eigs_num_park_unpoison(v);
        memset(v, 0, sizeof(Value));
    } else
#endif
    {
        v = xcalloc(1, sizeof(Value));
    }
    v->type = VAL_INT;
    VAL_I64_RAW(v) = n;
    v->refcount = 1;
    return v;
}

static void number_pool_trim(Value **pool, int *parked, int keep) {
    while (*parked > keep) {
        Value *v = *pool;
        eigs_num_park_unpoison(v);
        EIGS_VG_DEFINED(v, sizeof(*v));
        memcpy(pool, EIGS_NUM_LINK(v), sizeof(Value *));
        --*parked;
        free(v);
    }
}

void eigs_number_pools_trim(EigsNumberPools was) {
    number_pool_trim(&g_num_freelist, &g_num_freelist_count, was.floats);
    number_pool_trim(&g_int_freelist, &g_int_freelist_count, was.ints);
}

void recycle_intermediate(Value *v) {
    if (!v || v->type != VAL_FLOAT || v->refcount > 1) return;
#ifdef EIGS_POOL_OFF_NUM
    /* #1665: no freelist — a discarded intermediate NUM is freed outright
     * (the pooled path already free()s it when the cap is hit, so callers
     * already treat the value as gone after this returns). */
    free(v);
    return;
#else
    if (g_num_freelist_count >= NUM_FREELIST_CAP) {
        free(v);
        return;
    }
    memcpy(EIGS_NUM_LINK(v), &g_num_freelist, sizeof(Value *));
    g_num_freelist = v;
    g_num_freelist_count++;
    EIGS_VG_NOACCESS(&v->refcount, sizeof(v->refcount));  /* #297/#298 */
    eigs_num_park_poison(v);   /* ASan: all but the link word */
#endif
}

/* Unpooled make_float: never touches the per-thread NUM freelist, so it is
 * safe without a current VM thread (C-level fixtures, tests/test_intern_owners.c). */
Value* make_float_permanent(double n) {
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_FLOAT;
    VAL_F64_RAW(v) = n;
    v->refcount = 1;
    return v;
}


/* Forward decl of the VAL_NULL singleton — defined below near make_null. */
static Value g_null_singleton;
/* #1637: the two VAL_BOOL singletons are immortal like null.
 * make_bool hands out one of these; no other
 * VAL_BOOL Value is ever allocated. */
/* The singletons' refcounts are never maintained (val_incref/val_decref skip
 * them), so the starting count is only a margin before a stray decrement frees
 * a static. Sanitizer builds shrink it so a refcount imbalance on a singleton
 * aborts within the ordinary suite instead of after a million operations
 * (EigenLua's warmup fuzz found one that way, 2026-10-11). */
#if defined(__SANITIZE_ADDRESS__)
#define EIGS_SINGLETON_RC 1000
#else
#define EIGS_SINGLETON_RC 1000000
#endif
static Value g_true_singleton  = { .type = VAL_BOOL, .data = { .boolean = 1 }, .refcount = EIGS_SINGLETON_RC };
static Value g_false_singleton = { .type = VAL_BOOL, .data = { .boolean = 0 }, .refcount = EIGS_SINGLETON_RC };
Value* make_bool(int b) { return b ? &g_true_singleton : &g_false_singleton; }

static const char *num_who(const char *who) {
    if (!who) return "builtin";
    return strncmp(who, "builtin_", 8) == 0 ? who + 8 : who;
}

/* The final readers never own their argument. Keep the payload/type
 * predicate here so all forms share it, including every refusal path. */
int eigs_number_read(const Value *v, EigsNum *out, const char *who) {
    if (v && v->type == VAL_INT) {
        out->is_int = 1; out->value.i64 = VAL_I64_RAW(v); return 1;
    }
    if (v && v->type == VAL_FLOAT) {
        out->is_int = 0; out->value.f64 = VAL_F64_RAW(v); return 1;
    }
    if (!g_has_error)
        rt_error(EK_TYPE, 0, "%s: expected a number, got %s", num_who(who),
                 v ? val_type_name(v->type) : "nothing");
    return 0;
}

EigsNum eigs_number_arg(const Value *v, const char *who) {
    EigsNum n = { .is_int = 0, .value = { .f64 = 0.0 } };
    if (!eigs_number_read(v, &n, who)) return n;
    if (!n.is_int && !isfinite(n.value.f64)) {
        if (!g_has_error)
            rt_error(EK_VALUE, 0, "%s: expected a finite number", num_who(who));
        n.value.f64 = 0.0;
    }
    return n;
}

double eigs_float_arg(const Value *v, const char *who) {
    EigsNum n = eigs_number_arg(v, who);
    return n.is_int ? (double)n.value.i64 : n.value.f64;
}

int64_t eigs_int_arg(const Value *v, const char *who) {
    EigsNum n = { .is_int = 0, .value = { .f64 = 0.0 } };
    if (!eigs_number_read(v, &n, who)) return 0;
    if (n.is_int) return n.value.i64;
    int64_t i;
    if (num_to_i64_exact(n.value.f64, &i)) return i;
    if (!g_has_error)
        rt_error_no_int_rep(0, num_who(who), n.value.f64);
    return 0;
}

int eigs_int_arg_range(const Value *v, int64_t lo, int64_t hi,
                       int64_t *out, const char *who) {
    int64_t i = eigs_int_arg(v, who);
    if (g_has_error) return 0;
    if (i < lo || i > hi || lo > hi) {
        rt_error(EK_VALUE, 0, "%s: integer %lld is outside [%lld, %lld]", num_who(who),
                 (long long)i, (long long)lo, (long long)hi);
        return 0;
    }
    *out = i;
    return 1;
}

/* The embed constructor can be called on a thread with no attached state.
 * Reject an invalid size there too; only an attached state can hold an error. */
int eigs_tensor_count_valid(int64_t count, const char *who) {
    if (count >= 0 && count <= EIGS_TENSOR_MAX_ELEMENTS) return 1;
    if (eigs_current) {
        if (count < 0)
            rt_error(EK_VALUE, 0, "%s: negative size %lld", who, (long long)count);
        else
            rt_error(EK_LIMIT, 0, "%s: requested %lld elements, over the %d-element cap",
                     who, (long long)count, EIGS_TENSOR_MAX_ELEMENTS);
    }
    return 0;
}

uint8_t eigs_byte_arg(const Value *v, const char *who) {
    int64_t i;
    return eigs_int_arg_range(v, 0, 255, &i, who) ? EIGS_NARROW(uint8_t, i) : 0;
}

/* Q7 clips complete continuous shapes before Q4 conversion. */
/* Exact sums of up to six binary64 products. A product occupies bits
 * 0..4195 in units of 2^-2148; six terms need at most bit4198. Fixed
 * 66-word positive/negative accumulators retain cancellation and Q4 ties
 * without assuming long double has a wider exponent range than double. */
#define EIGS_GEOM_WORDS 66
static double eigs_geom_products(const double terms[][2], int count, int *sign, int *exponent) {
    uint64_t positive[EIGS_GEOM_WORDS]={0},negative[EIGS_GEOM_WORDS]={0};
    for (int k=0;k<count;++k) {
        uint64_t bits[2],mant[2];int power[2];
        for (int j=0;j<2;++j) {
            memcpy(&bits[j],&terms[k][j],sizeof bits[j]);
            unsigned e=EIGS_NARROW(unsigned, ((bits[j]>>52)&0x7ff));
            mant[j]=(bits[j]&UINT64_C(0xfffffffffffff)) | (e ? UINT64_C(0x10000000000000) : 0);
            power[j]=e ? EIGS_NARROW(int, e)-1075 : -1074;
        }
        if (!mant[0] || !mant[1]) continue;
        /* S10-D4: the freestanding rv32 target has no __int128. Keep the
         * native path unchanged; the test-only macro exercises the same
         * portable path on hosted compilers that do provide __int128. */
#if defined(__SIZEOF_INT128__) && !defined(EIGS_TEST_FORCE_PORTABLE_GEOM)
        unsigned __int128 product=(unsigned __int128)mant[0]*mant[1];
        int shift=power[0]+power[1]+2148,word=shift/64,b=shift%64;
        uint64_t lo=EIGS_NARROW(uint64_t, product & UINT64_MAX),hi=EIGS_NARROW(uint64_t, product>>64),part[3];
#else
        uint64_t a0=(mant[0] & UINT32_MAX),a1=mant[0]>>32;
        uint64_t b0=(mant[1] & UINT32_MAX),b1=mant[1]>>32;
        uint64_t p00=a0*b0,p01=a0*b1,p10=a1*b0,p11=a1*b1;
        uint64_t middle=(p00>>32)+(p01 & UINT32_MAX)+(p10 & UINT32_MAX);
        uint64_t lo=(middle<<32)|(p00 & UINT32_MAX);
        uint64_t hi=p11+(p01>>32)+(p10>>32)+(middle>>32),part[3];
        int shift=power[0]+power[1]+2148,word=shift/64,b=shift%64;
#endif
        part[0]=lo<<b;
        part[1]=b ? (hi<<b)|(lo>>(64-b)) : hi;
        part[2]=b ? hi>>(64-b) : 0;
        uint64_t *dest=((bits[0]^bits[1])>>63) ? negative : positive;
#if defined(__SIZEOF_INT128__) && !defined(EIGS_TEST_FORCE_PORTABLE_GEOM)
        unsigned __int128 carry=0;
#else
        uint64_t carry=0;
#endif
        for (int j=0;j<3 || carry;++j) {
            if (word+j>=EIGS_GEOM_WORDS) abort(); /* internal six-product bound */
#if defined(__SIZEOF_INT128__) && !defined(EIGS_TEST_FORCE_PORTABLE_GEOM)
            unsigned __int128 sum=(unsigned __int128)dest[word+j]+(j<3 ? part[j] : 0)+carry;
            dest[word+j]=EIGS_NARROW(uint64_t, sum & UINT64_MAX);carry=sum>>64;
#else
            uint64_t addend=j<3 ? part[j] : 0;
            uint64_t sum=dest[word+j]+addend,overflow=sum<dest[word+j];
            uint64_t next=sum+carry;
            dest[word+j]=next;carry=overflow | (next<sum);
#endif
        }
    }
    int cmp=0;
    for (int i=EIGS_GEOM_WORDS-1;i>=0;--i)
        if (positive[i]!=negative[i]) { cmp=positive[i]>negative[i] ? 1 : -1;break; }
    *sign=cmp;*exponent=0;if (!cmp) return 0;
    uint64_t *large=cmp>0 ? positive : negative,*small=cmp>0 ? negative : positive;
    unsigned borrow=0;
    for (int i=0;i<EIGS_GEOM_WORDS;++i) {
#if defined(__SIZEOF_INT128__) && !defined(EIGS_TEST_FORCE_PORTABLE_GEOM)
        unsigned __int128 a=large[i],b=(unsigned __int128)small[i]+borrow;
        large[i]=EIGS_NARROW(uint64_t, (a-b) & UINT64_MAX);borrow=a<b;
#else
        uint64_t a=large[i],b=small[i],difference=a-b;
        unsigned underflow=a<b;
        large[i]=difference-borrow;borrow=underflow | (difference<borrow);
#endif
    }
    int top=EIGS_GEOM_WORDS-1;while (!large[top]) --top;
    *exponent=top*64-2148+64;
    return (double)large[top]*0x1p-64+(top ? (double)large[top-1]*0x1p-128 : 0);
}
#undef EIGS_GEOM_WORDS

/* Scaling by encoded normal powers needs no extra libm entry point in the
 * freestanding runtime. An overflowing candidate is outside the drawable;
 * selected visible coordinates and rounding thresholds stay C-int sized. */
static double eigs_geom_scale(double value,int power) {
    while (power) {
        int chunk=power>1023 ? 1023 : power < -1022 ? -1022 : power;
        uint64_t bits=EIGS_NARROW(uint64_t, chunk+1023)<<52;double factor;
        memcpy(&factor,&bits,sizeof factor);value*=factor;power-=chunk;
    }
    return value;
}
double eigs_geom_intersection(const double *v,int edge_axis,double edge,int rounded) {
    double x0=v[0],y0=v[1],x1=v[2],y1=v[3],a0,a1,terms[6][2];
    if (!edge_axis) {
        terms[0][0]=y1;terms[0][1]=edge;terms[1][0]=-y0;terms[1][1]=edge;
        terms[2][0]=x1;terms[2][1]=y0;terms[3][0]=-x0;terms[3][1]=y1;
        a0=x0;a1=x1;
    } else {
        terms[0][0]=x1;terms[0][1]=edge;terms[1][0]=-x0;terms[1][1]=edge;
        terms[2][0]=-x1;terms[2][1]=y0;terms[3][0]=x0;terms[3][1]=y1;
        a0=y0;a1=y1;
    }
    int sign,ne,de,ds;double nm=eigs_geom_products(terms,4,&sign,&ne);
    double denominator[2][2]={{1,a1},{-1,a0}};
    double dm=eigs_geom_products(denominator,2,&ds,&de);
    double q=eigs_geom_scale((sign*ds)*nm/dm,ne-de);
    if (!rounded || !isfinite(q)) return q;
    double lower=floor(q),tie=lower+0.5;
    terms[4][0]=-tie;terms[4][1]=a1;terms[5][0]=tie;terms[5][1]=a0;
    (void)eigs_geom_products(terms,6,&sign,&ne);sign*=ds;
    return sign>0 || (sign==0 && tie>=0) ? lower+1 : lower;
}
static double eigs_geom_min(double a,double b) { return a<b ? a : b; }
static double eigs_geom_max(double a,double b) { return a>b ? a : b; }
static int eigs_geom_line(const EigsRect *d, const double *v, EigsShape *out) {
    double x0=v[0], y0=v[1], x1=v[2], y1=v[3];
    double left=d->x, top=d->y, right=left+d->w, bottom=top+d->h;
    if (eigs_geom_max(x0,x1)<left || eigs_geom_min(x0,x1)>=right ||
        eigs_geom_max(y0,y1)<top || eigs_geom_min(y0,y1)>=bottom) return 0;
    int dx=(x1>x0)-(x1<x0),dy=(y1>y0)-(y1<y0);
    if (!dx && !dy) {
        if (!FLOAT_TO_INT_ROUND_CLAMP(x0, int, &out->x) ||
            !FLOAT_TO_INT_ROUND_CLAMP(y0, int, &out->y)) return 0;
        out->x2=out->x; out->y2=out->y;
        return out->x<right && out->y<bottom;
    }
    int sx,sy,xe,ye;
    double xt[2][2]={{1,x1},{-1,x0}},yt[2][2]={{1,y1},{-1,y0}};
    double xm=eigs_geom_products(xt,2,&sx,&xe),ym=eigs_geom_products(yt,2,&sy,&ye);
    int axis=!dx ? 1 : !dy ? 0 : xe>ye || (xe==ye && xm>=ym) ? 0 : 1;
    double direction=(axis ? dy : dx)>0 ? 1 : -1;
    double enter=direction*(axis ? y0 : x0), leave=direction*(axis ? y1 : x1);
    double ex=x0, ey=y0, lx=x1, ly=y1;
    int enter_edge=-1,leave_edge=-1;
    double bound[4]={left,right,top,bottom};
    double p[4]={-dx,dx,-dy,dy};
    double q[4]={x0-left,right-x0,y0-top,bottom-y0};
    for (int k=0;k<4;++k) {
        if (p[k]==0) { if (q[k]<0) return 0; continue; }
        double cx,cy;
        if (k<2) { cx=bound[k]; cy=eigs_geom_intersection(v,0,cx,0); }
        else { cy=bound[k]; cx=eigs_geom_intersection(v,1,cy,0); }
        double u=direction*(axis ? cy : cx);
        if (p[k]<0) {
            if (u>leave) return 0;
            if (u>enter) { enter=u;ex=cx;ey=cy;enter_edge=k; }
        } else {
            if (u<enter) return 0;
            if (u<leave) { leave=u;lx=cx;ly=cy;leave_edge=k; }
        }
    }
    if (enter_edge>=0) {
        if (enter_edge<2) ey=eigs_geom_intersection(v,0,bound[enter_edge],1);
        else ex=eigs_geom_intersection(v,1,bound[enter_edge],1);
    }
    if (leave_edge>=0) {
        if (leave_edge<2) ly=eigs_geom_intersection(v,0,bound[leave_edge],1);
        else lx=eigs_geom_intersection(v,1,bound[leave_edge],1);
    }
    if (!FLOAT_TO_INT_ROUND_CLAMP(eigs_geom_max(left,eigs_geom_min(right,ex)), int, &out->x) ||
        !FLOAT_TO_INT_ROUND_CLAMP(eigs_geom_max(top,eigs_geom_min(bottom,ey)), int, &out->y) ||
        !FLOAT_TO_INT_ROUND_CLAMP(eigs_geom_max(left,eigs_geom_min(right,lx)), int, &out->x2) ||
        !FLOAT_TO_INT_ROUND_CLAMP(eigs_geom_max(top,eigs_geom_min(bottom,ly)), int, &out->y2)) return 0;
    return 1;
}

int eigs_geom_shape(const Value *args, int first, EigsShapeKind kind,
                    const EigsRect *drawable, EigsShape *out, const char *who) {
    memset(out, 0, sizeof *out);
    out->empty = 1;
    out->kind = kind;
    int count = kind == EIGS_POINT ? 2 : kind == EIGS_CIRCLE ? 3 : kind == EIGS_RRECT ? 5 : 4;
    for (int i = 0; i < count; ++i) {
        out->raw[i] = eigs_list_float(args, first + i, who);
        if (g_has_error) return 0;
    }
    if (!drawable || drawable->w <= 0 || drawable->h <= 0) return 1;
    double left = drawable->x, top = drawable->y;
    double right = left + drawable->w, bottom = top + drawable->h;
    /* Drawable bounds themselves are C ints supplied by the renderer. */
    if (left < INT_MIN || top < INT_MIN || right > INT_MAX || bottom > INT_MAX) {
        rt_error(EK_VALUE, 0, "%s: drawable bounds do not fit a C int", num_who(who));
        return 0;
    }
    double x = out->raw[0], y = out->raw[1], x2, y2;
    if (kind == EIGS_POINT) {
        if (x < left || x >= right || y < top || y >= bottom) return 1;
        if (!FLOAT_TO_INT_ROUND_CLAMP(x, int, &out->x) ||
            !FLOAT_TO_INT_ROUND_CLAMP(y, int, &out->y)) return 0;
        if (out->x >= right || out->y >= bottom) return 1;
        out->w = out->h = 1;
    } else if (kind == EIGS_LINE) {
        if (!eigs_geom_line(drawable,out->raw,out)) return 1;
    } else {
        if (kind == EIGS_CIRCLE) {
            double r = out->raw[2];
            if (r < 0) return 1;
            x2 = x+r+1; y2 = y+r+1; x -= r; y -= r;
        } else {
            if (out->raw[2] <= 0 || out->raw[3] <= 0) return 1;
            x2 = x+out->raw[2]; y2 = y+out->raw[3];
        }
        x = eigs_geom_max(left, x); y = eigs_geom_max(top, y);
        x2 = eigs_geom_min(right, x2); y2 = eigs_geom_min(bottom, y2);
        if (x >= x2 || y >= y2) return 1;
        int right_i, bottom_i;
        if (!FLOAT_TO_INT_ROUND_CLAMP(x, int, &out->x) ||
            !FLOAT_TO_INT_ROUND_CLAMP(y, int, &out->y) ||
            !FLOAT_TO_INT_ROUND_CLAMP(x2, int, &right_i) ||
            !FLOAT_TO_INT_ROUND_CLAMP(y2, int, &bottom_i)) return 0;
        out->w = right_i - out->x;
        out->h = bottom_i - out->y;
        if (out->w <= 0 || out->h <= 0) return 1;
    }
    out->empty = 0;
    return 1;
}

int eigs_bounded_arg(const Value *v, double lo, double hi, int *out, const char *who) {
    double x = eigs_float_arg(v, who);
    if (g_has_error) return 0;
    if (!isfinite(lo) || !isfinite(hi) || lo > hi) {
        rt_error(EK_VALUE, 0, "%s: invalid bounded range", num_who(who)); return 0;
    }
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    x = round(x);                 /* Q4: half away from zero, after clamping */
    if (!(x >= (double)INT_MIN && x <= (double)INT_MAX)) {
        rt_error(EK_VALUE, 0, "%s: bounded value does not fit a C int", num_who(who));
        return 0;
    }
    return FLOAT_TO_INT_ROUND_CLAMP(x, int, out);
}

int eigs_magnitude_arg(const Value *v, int64_t lo, int64_t hi,
                       int64_t *out, const char *who) {
    EigsNum n = eigs_number_arg(v, who);
    if (g_has_error) return 0;
    int64_t i;
    if (n.is_int) i = n.value.i64;
    else if (!num_to_i64_exact(round(n.value.f64), &i)) {
        rt_error(EK_VALUE, 0, "%s: magnitude has no integer representation", num_who(who));
        return 0;
    }
    if (i < lo || i > hi || lo > hi) {
        rt_error(EK_VALUE, 0, "%s: magnitude is outside [%lld, %lld]", num_who(who),
                 (long long)lo, (long long)hi);
        return 0;
    }
    *out = i;
    return 1;
}

/* Validate list shape once; readers below use borrowed views of its slot. */
static const Value *eigs_reader_list_arg(const Value *list, int i,
                                        EigsView *view, const char *who) {
    if (list && list->type == VAL_LIST && i >= 0 && i < list->data.list.count)
        return list_get_view(list, i, view);
    if (!g_has_error)
        rt_error(EK_TYPE, 0, "%s: expected a number as argument %d, got nothing",
                 num_who(who), i);
    return NULL;
}

EigsNum eigs_list_number(const Value *list, int i, const char *who) {
    EIGS_VIEW(view);
    const Value *v = eigs_reader_list_arg(list, i, &view, who);
    return g_has_error ? (EigsNum){ .is_int = 0, .value = { .f64 = 0.0 } } : eigs_number_arg(v, who);
}
EigsNum eigs_elem_number(const Value *v, const char *who) {
    return eigs_number_arg(v, who);
}
int eigs_opt_number(const Value *v, EigsNum *out, const char *who) {
    if (!v || v->type == VAL_NULL) return 0;
    EigsNum n = eigs_number_arg(v, who);
    if (g_has_error) return 0;
    *out = n; return 1;
}

double eigs_list_float(const Value *list, int i, const char *who) {
    EIGS_VIEW(view);
    const Value *v = eigs_reader_list_arg(list, i, &view, who);
    return g_has_error ? 0 : eigs_float_arg(v, who);
}
double eigs_elem_float(const Value *v, const char *who) {
    return eigs_float_arg(v, who);
}
int eigs_opt_float(const Value *v, double *out, const char *who) {
    if (!v || v->type == VAL_NULL) return 0;
    double n = eigs_float_arg(v, who);
    if (g_has_error) return 0;
    *out = n; return 1;
}

int64_t eigs_list_int(const Value *list, int i, const char *who) {
    EIGS_VIEW(view);
    const Value *v = eigs_reader_list_arg(list, i, &view, who);
    return g_has_error ? 0 : eigs_int_arg(v, who);
}
int64_t eigs_elem_int(const Value *v, const char *who) {
    return eigs_int_arg(v, who);
}
int eigs_opt_int(const Value *v, int64_t *out, const char *who) {
    if (!v || v->type == VAL_NULL) return 0;
    int64_t n = eigs_int_arg(v, who);
    if (g_has_error) return 0;
    *out = n; return 1;
}

uint8_t eigs_list_byte(const Value *list, int i, const char *who) {
    EIGS_VIEW(view);
    const Value *v = eigs_reader_list_arg(list, i, &view, who);
    return g_has_error ? 0 : eigs_byte_arg(v, who);
}
uint8_t eigs_elem_byte(const Value *v, const char *who) {
    return eigs_byte_arg(v, who);
}
int eigs_opt_byte(const Value *v, uint8_t *out, const char *who) {
    if (!v || v->type == VAL_NULL) return 0;
    uint8_t n = eigs_byte_arg(v, who);
    if (g_has_error) return 0;
    *out = n; return 1;
}

int eigs_list_int_range(const Value *list, int i, int64_t lo, int64_t hi, int64_t *out, const char *who) {
    EIGS_VIEW(view);
    const Value *v = eigs_reader_list_arg(list, i, &view, who);
    return g_has_error ? 0 : eigs_int_arg_range(v, lo, hi, out, who);
}
int eigs_elem_int_range(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who) {
    return eigs_int_arg_range(v, lo, hi, out, who);
}
int eigs_opt_int_range(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who) {
    if (!v || v->type == VAL_NULL) return 0;
    return eigs_int_arg_range(v, lo, hi, out, who);
}

int eigs_list_bounded(const Value *list, int i, double lo, double hi, int *out, const char *who) {
    EIGS_VIEW(view);
    const Value *v = eigs_reader_list_arg(list, i, &view, who);
    return g_has_error ? 0 : eigs_bounded_arg(v, lo, hi, out, who);
}
int eigs_elem_bounded(const Value *v, double lo, double hi, int *out, const char *who) {
    return eigs_bounded_arg(v, lo, hi, out, who);
}
int eigs_opt_bounded(const Value *v, double lo, double hi, int *out, const char *who) {
    if (!v || v->type == VAL_NULL) return 0;
    return eigs_bounded_arg(v, lo, hi, out, who);
}

int eigs_list_magnitude(const Value *list, int i, int64_t lo, int64_t hi, int64_t *out, const char *who) {
    EIGS_VIEW(view);
    const Value *v = eigs_reader_list_arg(list, i, &view, who);
    return g_has_error ? 0 : eigs_magnitude_arg(v, lo, hi, out, who);
}
int eigs_elem_magnitude(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who) {
    return eigs_magnitude_arg(v, lo, hi, out, who);
}
int eigs_opt_magnitude(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who) {
    if (!v || v->type == VAL_NULL) return 0;
    return eigs_magnitude_arg(v, lo, hi, out, who);
}

/* A scalar read transports a double. The slot writer canonicalizes NaNs. */
double buffer_read_f64(const Value *buffer, int64_t index) {
    return buffer->data.buffer.data[index];
}

/* PCM, audio, byte and index conversions retain the #1417 diagnostic. */
double buffer_conversion_f64(const Value *buffer, int64_t index) {
    double x = buffer_read_f64(buffer, index);
    if (g_strict_arithmetic && x != x && !g_has_error) {
        g_math_flags |= EIGS_MATH_INVALID;
        eigs_strict_nan_raise(NULL);
        return 0.0;
    }
    if (!isfinite(x)) {
        if (!g_has_error)
            rt_error(EK_VALUE, 0, "buffer_read_f64: expected a finite number");
        return 0.0;
    }
    return x;
}

Value *make_bytes(int count, const void *source) {
    size_t size = count ? EIGS_NARROW(size_t, count) : 1;
    if (!sandbox_charge(size)) return make_null();
    Value *v = xcalloc(1, sizeof(Value));
    v->refcount = 1;
    v->type = VAL_BYTES;
    v->data.bytes.owner = value_owner();
    v->data.bytes.count = count;
    v->data.bytes.data = xcalloc(size, 1);
    if (source && count) memcpy(v->data.bytes.data, source, EIGS_NARROW(size_t, count));
    return v;
}

int buffer_index_at(const Value *buffer, int64_t index, int64_t *out, const char *who) {
    if (!buffer || buffer->type != VAL_BUFFER || index < 0 || index >= buffer->data.buffer.count) {
        if (!g_has_error) rt_error(EK_INDEX, 0, "%s: buffer index is out of range", num_who(who));
        return 0;
    }
    /* #1417: exact byte/index reads share the data boundary's first-NaN
     * diagnostic and INVALID flag. Stop before converting its stand-in or
     * reading a later cell; non-strict nonfinite inputs still refuse (N13). */
    double cell = buffer_conversion_f64(buffer, index);
    if (g_has_error) return 0;
    Value v = { .type = VAL_FLOAT };
    VAL_F64_RAW(&v) = cell;
    int64_t i = eigs_int_arg(&v, who);
    if (g_has_error) return 0;
    *out = i; return 1;
}
int buffer_byte_at(const Value *buffer, int64_t index, uint8_t *out, const char *who) {
    int64_t i;
    if (!buffer_index_at(buffer, index, &i, who)) return 0;
    if (i < 0 || i > 255) {
        rt_error(EK_VALUE, 0, "%s: byte is outside [0, 255]", num_who(who)); return 0;
    }
    *out = EIGS_NARROW(uint8_t, i); return 1;
}

/* ---- NaN-boxing boundary shims ----
 *
 * slot_from_value: takes ownership of the input ref.
 *   - NULL or VAL_NULL singleton -> immediate null (input is borrowed)
 *   - VAL_FLOAT -> immediate double; input released (#262 Step E: nums never
 *     carry observer state, so there is no tracked-pointer case)
 *   - any other type -> TAG_HEAP; ref transferred
 *
 */
EigsSlot slot_from_value(Value *v) {
    if (!v || v->type == VAL_NULL) {
        if (v && v != &g_null_singleton) val_decref(v);
        return slot_null();
    }
    if (v->type == VAL_FLOAT) {
        /* #262 Step E: a number never carries observer state (it lives on the
         * Env slot), so every VAL_FLOAT ships as an immediate double. TAG_TRACKED
         * is dead. */
        double n = VAL_F64_RAW(v);
        val_decref(v);
        return slot_from_f64(n);
    }
    /* Numeric handles need their box so a later raise can distinguish
     * them from data with exactly the same integer value. */
    if (v->type == VAL_INT && !v->handle_kind) {
        int64_t i = VAL_I64_RAW(v);
        if (i >= SLOT_SMI_MIN && i <= SLOT_SMI_MAX) {
            val_decref(v);
            return slot_from_int(i);
        }
        return slot_from_heap(v);
    }
    if (v->type == VAL_BOOL) return slot_from_bool(v->data.boolean); /* singleton: borrowed */
    return slot_from_heap(v);
}

/* slot_to_value: produces a Value* the caller owns a ref to.
 *   - immediate double -> make_float
 *   - immediate null -> g_null_singleton
 *   - immediate bool -> the true/false singleton (#1637)
 *   - heap/tracked pointer -> incref and return
 *   - SMI (#1758) -> a fresh int Value. This is the ONE place that boxes an
 *     SMI (the lifts, slot_bridge_unwrap, eigs_slot_box and the *_get_return
 *     readers all route here).
 *   - any other tag is a broken contract and aborts (it used to read back
 *     as null, silently).
 */
Value* slot_to_value(EigsSlot s) {
    if (slot_is_f64(s)) return make_float(SLOT_F64_RAW(s));
    if (slot_is_null(s)) return &g_null_singleton;
    if (slot_is_bool(s)) return make_bool(slot_as_bool(s));
    if (slot_is_heap(s)) {
        Value *v = slot_as_ptr(s);
        val_incref(v);
        return v;
    }
    if (slot_is_smi(s)) return make_int(slot_smi_val(s));
    eigs_slot_refuse("slot_to_value", s);
}

void eigs_slot_refuse(const char *who, EigsSlot s) {
    fprintf(stderr, "EigenScript FATAL: %s: slot 0x%016llx (tag 0x%04llx) is not "
            "a value this reader handles (#1758)\n", who,
            (unsigned long long)s.u, (unsigned long long)(s.u >> 48));
    abort();
}

Value* make_str(const char *s) {
    /* #965: the copying string constructor is the sandbox chokepoint for the
     * pure string transforms (str_lower/str_upper/trim/
     * str_from_bytes, and every other fresh copy): each output is a NEW
     * allocation no upstream allocator accounted for, so charge the payload
     * here — once, at the constructor, not per builtin. "Bounded by
     * ARGUMENTS" was true per call and false across a loop re-using one
     * charged input (50 uncharged ~20MB outputs under a 200KB budget).
     * Producers whose payload IS already charged upstream — the VM's ADD
     * concat, join/split/str_replace/text_builder_to_string (explicit
     * charges), and the strbuf consumers (json_encode/json_build/json_path/
     * json_decode/regex_replace/value_to_string, charged at strbuf_reserve
     * growth PLUS the payload shortfall at strbuf_finish)
     * — wrap with make_str_owned instead, which takes ownership of a buffer
     * its producer already accounted for and so must NOT charge again.
     * Refusal follows the make_list precedent: sandbox_charge has already
     * raised a catchable budget error; the string is
     * still built (bounded by the iteration cap) so callers' non-NULL
     * assumption holds. Input and process budgets use the same growth sites. */
    size_t n = strlen(s);   /* #1183: measured once here, then cached */
    if (!sandbox_charge(n + 1)) { /* raised; proceed like make_list */ }
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_STR;
    char *copy = xmalloc(n + 1);
    memcpy(copy, s, n + 1);
    val_str_set(v, copy, n);
    v->refcount = 1;
    return v;
}

/* make_str for a caller that already knows the length (excluding the sentinel) —
 * skips the re-measure. Same charging contract as make_str. */
Value* make_str_len(const char *s, size_t n) {
    if (!sandbox_charge(n + 1)) { /* raised; proceed like make_list */ }
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_STR;
    char *copy = xmalloc(n + 1);
    memcpy(copy, s, n);
    copy[n] = '\0';
    val_str_set(v, copy, n);
    v->refcount = 1;
    return v;
}

Value* make_str_owned(char *s) {
    /* Deliberately UNCHARGED: ownership-taking constructor for buffers whose
     * producer already accounted for them (see make_str). Every call site
     * must uphold that — raw VM slice copies charge their payload immediately
     * before this transfer, and all other sandbox-reachable producers either
     * charge at their allocator chokepoint or are explicit host-only paths. */
    return make_str_owned_len(s, s ? strlen(s) : 0);
}

/* make_str_owned for a producer that already knows the length it built
 * (excluding the sentinel) — the VM's concat and slice both do, and re-measuring
 * their own output is exactly the O(n) scan #1183 is removing. */
Value* make_str_owned_len(char *s, size_t n) {
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_STR;
    val_str_set(v, s, n);
    v->refcount = 1;
    return v;
}

static Value g_null_singleton = { .type = VAL_NULL, .refcount = EIGS_SINGLETON_RC };
/* forward decl resolved here */

Value* make_null(void) {
    return &g_null_singleton;
}

static Value *make_list_with_storage(int capacity, int initialize_spare_slots) {
    /* Charge the node and initial slots even for a small list. Nesting
     * can multiply the storage for small lists without growing any of them.
     * On refusal the
     * charge has raised a catchable budget error and we proceed with the default
     * capacity — callers assume a non-NULL list; the uncharged slack is one
     * small node per refused creation, bounded by the iteration cap and
     * stated here. make_list_heap stays uncharged: VM-internal wrappers
     * (arg packing, promotion copies, temporal history), all sized by
     * arguments already in memory, never by an amplifying parse. */
    {
        int chg_cap = capacity < 8 ? 8 : capacity;
        if (!sandbox_charge(sizeof(Value) +
                            EIGS_NARROW(size_t, chg_cap) * sizeof(EigsSlot)))
            capacity = 8;
    }
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_LIST;
    v->data.list.owner = value_owner();
    v->data.list.capacity = capacity < 8 ? 8 : capacity;
    list_alloc_storage(v, initialize_spare_slots);
    v->data.list.count = 0;
    v->refcount = 1;
    return v;
}

Value* make_list(int capacity) {
    return make_list_with_storage(capacity, 1);
}

/* Range appends each element before exposing it. Only the prefix below
 * count is live, so its backing array does not need to be cleared first. */
Value* make_list_for_overwrite(int capacity) {
    return make_list_with_storage(capacity, 0);
}

/* Uncharged list for VM-internal wrappers sized by existing values. */
Value* make_list_heap(int capacity) {
    /* Deliberately uncharged: see make_list — every call site is a
     * VM-internal wrapper sized by values already in memory. */
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_LIST;
    v->data.list.owner = value_owner();
    v->data.list.capacity = capacity < 8 ? 8 : capacity;
    list_alloc_storage(v, 1);
    v->data.list.count = 0;
    v->refcount = 1;
    return v;
}

Value* make_text_builder(void) {
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_TEXT_BUILDER;
    v->data.text_builder.owner = value_owner();
    v->data.text_builder.cap = 256;
    v->data.text_builder.data = xmalloc(v->data.text_builder.cap);
    v->data.text_builder.data[0] = '\0';
    v->data.text_builder.len = 0;
    v->data.text_builder.parts = 0;
    v->refcount = 1;
    return v;
}

Value* make_fn(const char *name, char **params, int param_count, Env *closure) {
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_FN;
    v->data.fn.name = xstrdup(name);
    v->data.fn.params = xmalloc_array(param_count, sizeof(char*));
    v->data.fn.param_hashes = xmalloc_array(param_count, sizeof(uint32_t));
    v->data.fn.param_count = param_count;
    EnvInternTable *names = NULL;   /* what keeps them all */
    for (int i = 0; i < param_count; i++) {
        EnvInternTable *t = eigs_current->intern_tbl;
        uint32_t h = env_hash_name(params[i]);
        v->data.fn.params[i] = env_intern_name_in(&t, params[i], h);
        v->data.fn.param_hashes[i] = h;
        names = i == 0 || t == names ? t : eigs_current->intern_tbl;
    }
    v->data.fn.param_intern_tbl = names;
    env_intern_table_ref(names);
    /* AST bodies died with the tree-walking evaluator. OP_CLOSURE
     * overwrites body with the compiled chunk ptr and body_count with
     * the -1 bytecode sentinel right after this returns. */
    v->data.fn.body = NULL;
    v->data.fn.body_count = 0;
    v->data.fn.closure = closure;
    env_incref(closure);   /* the fn's owned ref on its captured env */
    v->refcount = 1;
    return v;
}

Value* make_builtin(BuiltinFn fn) {
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_BUILTIN;
    v->data.builtin = fn;
    v->refcount = 1;
    return v;
}

/* #1060: native-function names, keyed by function pointer. A small
 * append-only table: the population is the compiled functions of one
 * program (hundreds at most), looked up only by `type of`, printing and
 * `str of` -- never on a call. */
typedef struct { BuiltinFn fn; const char *name; } NativeFnName;
static NativeFnName *g_native_fn_names = NULL;
static int g_native_fn_count = 0, g_native_fn_cap = 0;

/* Replay can preserve the type of a thrown function but cannot restore
 * its code or captures. Keep these identities immutable across workers. */
static Value *opaque_builtin(Value *arg) {
    (void)arg;
    rt_error(EK_VALUE, 0, "cannot invoke an opaque replay placeholder");
    return make_null();
}

static Value *opaque_function(Value *arg) {
    return opaque_builtin(arg);
}

Value *make_opaque_callable(int user_fn) {
    return make_builtin(user_fn ? opaque_function : opaque_builtin);
}

const char* eigs_native_fn_name(BuiltinFn fn) {
    if (fn == opaque_function) return "<opaque>";
    for (int i = 0; i < g_native_fn_count; i++)
        if (g_native_fn_names[i].fn == fn) return g_native_fn_names[i].name;
    return NULL;
}

Value* make_native_fn(BuiltinFn fn, const char *name) {
    if (name && !eigs_native_fn_name(fn)) {
        if (g_native_fn_count == g_native_fn_cap) {
            g_native_fn_cap = g_native_fn_cap ? g_native_fn_cap * 2 : 32;
            g_native_fn_names = xrealloc(g_native_fn_names,
                                         EIGS_NARROW(size_t, g_native_fn_cap) * sizeof(NativeFnName));
        }
        g_native_fn_names[g_native_fn_count].fn = fn;
        g_native_fn_names[g_native_fn_count].name = xstrdup(name);
        g_native_fn_count++;
    }
    return make_builtin(fn);
}

/* A host may replace a memory tape while older dictionaries are still
 * reachable. Snapshot the key when the index is allocated so their buckets never
 * change underneath them. Intern tables span sessions and always use the
 * process key, even when a tape supplies the key for new dictionaries.
 *
 * #3112: the same process key also seeds env_hash_name, so every table a
 * runtime string can reach (dicts, module namespaces, environments, the
 * constant pool, HTTP header grouping) is keyed. The key is fixed before the
 * first hash: eigs_hash_key_ensure runs at every fallible boundary (the CLI's
 * main, eigs_state_new) and reports an entropy failure instead of aborting.
 * A host may supply the key first through eigs_set_hash_key; the
 * freestanding profile has no OS entropy and requires that. */
static uint64_t process_key[2];
static uint64_t replay_key[2];
static pthread_mutex_t key_mutex = PTHREAD_MUTEX_INITIALIZER;
static int has_replay_key;
static int key_ready;   /* written once under key_mutex, read with acquire */

#if !EIGENSCRIPT_FREESTANDING
#ifdef EIGS_TEST_HOOKS
/* Supplied only by the dedicated test-hook binary (tests/fsync_test_hook.c). */
extern int eigs_test_entropy_hook(unsigned char out[16]);
#endif
static int read_os_entropy(unsigned char out[16]) {
#ifdef EIGS_TEST_HOOKS
    int hooked = eigs_test_entropy_hook(out);
    if (hooked >= 0) return hooked;
#endif
    FILE *source = fopen("/dev/urandom", "rb");
    if (!source) return 0;
    int ok = fread(out, 16, 1, source) == 1;
    fclose(source);
    return ok;
}
#endif

int eigs_hash_key_ensure(void) {
    if (__atomic_load_n(&key_ready, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&key_mutex);
    int rc = 0;
    if (!key_ready) {
#if EIGENSCRIPT_FREESTANDING
        rc = -1;   /* no OS entropy: the host must call eigs_set_hash_key */
#else
        unsigned char bytes[16];
        if (read_os_entropy(bytes)) {
            memcpy(process_key, bytes, sizeof process_key);
            __atomic_store_n(&key_ready, 1, __ATOMIC_RELEASE);
        } else {
            rc = -1;
        }
#endif
    }
    pthread_mutex_unlock(&key_mutex);
    return rc;
}

int eigs_set_hash_key(const unsigned char key[16]) {
    if (!key) return -1;
    pthread_mutex_lock(&key_mutex);
    int rc = -1;
    if (!key_ready) {   /* a key already in use can never change */
        memcpy(process_key, key, sizeof process_key);
        __atomic_store_n(&key_ready, 1, __ATOMIC_RELEASE);
        rc = 0;
    }
    pthread_mutex_unlock(&key_mutex);
    return rc;
}

static const uint64_t *live_key(void) {
    if (__builtin_expect(!__atomic_load_n(&key_ready, __ATOMIC_ACQUIRE), 0) &&
        eigs_hash_key_ensure() != 0) {
        /* Only a caller that hashes before any fallible boundary gets here:
         * every supported entry point has already reported the failure. */
        fprintf(stderr, "eigenscript: no hash key (entropy unavailable and none supplied by the host)\n");
        abort();
    }
    return process_key;
}

void dict_hash_snapshot(uint64_t key[2]) {
    const uint64_t *live = live_key();
    pthread_mutex_lock(&key_mutex);
    memcpy(key, has_replay_key ? replay_key : live, sizeof process_key);
    pthread_mutex_unlock(&key_mutex);
}

void dict_hash_replay(const uint64_t key[2]) {
    pthread_mutex_lock(&key_mutex);
    has_replay_key = key != NULL;
    if (key) memcpy(replay_key, key, sizeof replay_key);
    pthread_mutex_unlock(&key_mutex);
}

static inline uint64_t sip_rotate(uint64_t x, int bits) {
    return (x << bits) | (x >> (64 - bits));
}

static inline void sip_round(uint64_t *a, uint64_t *b, uint64_t *c, uint64_t *d) {
    *a += *b; *b = sip_rotate(*b, 13) ^ *a; *a = sip_rotate(*a, 32);
    *c += *d; *d = sip_rotate(*d, 16) ^ *c;
    *a += *d; *d = sip_rotate(*d, 21) ^ *a;
    *c += *b; *b = sip_rotate(*b, 17) ^ *c; *c = sip_rotate(*c, 32);
}

/* SipHash-1-3 over exactly the bytes compared by strcmp. Only the hash
 * tables use this result. Iteration, rendering and caches use dense slots. */
static uint32_t bucket_hash(const char *name, const uint64_t key[2]) {
    uint64_t a = key[0] ^ UINT64_C(0x736f6d6570736575);
    uint64_t b = key[1] ^ UINT64_C(0x646f72616e646f6d);
    uint64_t c = key[0] ^ UINT64_C(0x6c7967656e657261);
    uint64_t d = key[1] ^ UINT64_C(0x7465646279746573);
    uint64_t word = 0, len = 0;
    for (; *name; name++) {
        word |= (uint64_t)eigs_char_byte(*name) << (8 * (len & 7));
        if ((++len & 7) == 0) {
            d ^= word; sip_round(&a, &b, &c, &d); a ^= word;
            word = 0;
        }
    }
    word |= len << 56;
    d ^= word; sip_round(&a, &b, &c, &d); a ^= word;
    c ^= 0xff;
    for (int i = 0; i < 3; i++) sip_round(&a, &b, &c, &d);
    uint32_t h = EIGS_NARROW(uint32_t, (a ^ b ^ c ^ d) & UINT32_MAX);
    return h ? h : 1;
}

/* Reserve four trailing words in the dict hash allocation. Growing Value
 * would charge every scalar and container for a dictionary key. Use memcpy
 * so the hash array needs no stronger alignment than uint32_t. */
static const uint32_t *bucket_key(const EnvHash *ht) {
    return ht->hashes + ht->mask + 1;
}

static void dict_index_init(EnvHash *ht) {
    uint64_t key[2];
    dict_hash_snapshot(key);
    env_hash_init(ht, ENV_HASH_INIT_CAP, key);
}

static uint32_t dict_probe_hash(const Value *dict, const char *name) {
    const EnvHash *ht = &dict->data.dict.hash;
    if (!ht->hashes) return 0;  /* A namespace mirror can still be empty. */
    uint64_t key[2];
    memcpy(key, bucket_key(ht), sizeof key);
    return bucket_hash(name, key);
}

static Value *make_dict_sized(int capacity, size_t size) {
    if (capacity < 0) capacity = 0;
    /* Charged at birth like make_list — JSON objects of <=8 keys were fully
     * uncharged (same small-container hole, dict half; blind round,
     * 2026-08-17). Refusal raises and proceeds small — see make_list. */
    if (!sandbox_charge(size +
                        EIGS_NARROW(size_t, capacity) * (sizeof(char *) + sizeof(EigsSlot))))
        capacity = capacity ? 8 : 0;
    Value *v = xcalloc(1, size);
    v->type = VAL_DICT;
    v->data.dict.owner = value_owner();
    v->data.dict.keys = capacity ? xcalloc(capacity, sizeof(char*)) : NULL;
    *dict_values_storage_ref(v) = capacity ? xcalloc(capacity, sizeof(EigsSlot)) : NULL;
    v->data.dict.count = 0;
    v->data.dict.used = 0;
    v->data.dict.capacity = capacity;
    /* A literal {} reaches here with capacity zero.  Keep all three backing
     * allocations absent until its first insertion; dict_set_hashed_raw is
     * the single materialisation point. */
    if (capacity)
        dict_index_init(&v->data.dict.hash);
    v->refcount = 1;
    v->module_ns = 0;      /* #1057: a plain dict is never a module namespace */
    return v;
}

Value *make_dict(int capacity) {
    return make_dict_sized(capacity, sizeof(Value));
}

/* A handle names a shared resource, but the user-visible dictionary
 * can itself be edited. Rebuild a private facade from immutable fields
 * when a closure reads a handle across threads. Never inspect the other
 * thread's dictionary storage. */
typedef struct {
    Value dict;
    int id;
    uint32_t gen;
    int reader_view;
} ResourceHandle;

/* Only tagged dictionaries have the extended allocation. */
static HandleType resource_kind(const ResourceHandle *h) {
    return h->dict.handle_kind - 1u;
}

static Value *resource_dict(HandleType kind, int id, uint32_t gen, int capacity) {
    Value *d = make_dict_sized(capacity, sizeof(ResourceHandle));
    ResourceHandle *h = (ResourceHandle *)d;
    h->id = id;
    h->gen = gen;
    h->reader_view = 0;
    return mark_handle(d, kind);
}

/* Only the identity captured at creation authorizes a lookup. */
int channel_identity_matches(const Value *v, int id, uint32_t gen) {
    if (!has_handle_tag(v, HANDLE_CHANNEL) || v->type != VAL_DICT) return 0;
    const ResourceHandle *h = (const ResourceHandle *)v;
    return h->id == id && h->gen == gen;
}

Value *make_resource_handle(HandleType kind, int id, uint32_t gen) {
    Value *d = resource_dict(kind, id, gen, 8);
    switch (kind) {
        case HANDLE_THREAD:
            dict_set_owned(d, "_handle_id", make_int(id));
            dict_set_owned(d, "_handle_gen", make_int(gen));
            dict_set_owned(d, "done", make_int(0));
            break;
        case HANDLE_CHANNEL:
            dict_set_owned(d, "_channel_id", make_int(id));
            dict_set_owned(d, "_channel_gen", make_int(gen));
            break;
        case HANDLE_STORE:
            dict_set_owned(d, "_store_id", make_int(id));
            dict_set_owned(d, "_store_gen", make_int(gen));
            dict_set_owned(d, "_type", make_str("eigenstore"));
            break;
        case HANDLE_TASK:
        case HANDLE_NET:
            abort(); /* these use packed numeric handles */
    }
    return d;
}

static const uint32_t *mutable_owner(const Value *v) {
    switch (v->type) {
        case VAL_LIST: return &v->data.list.owner;
        case VAL_DICT: return &v->data.dict.owner;
        case VAL_BYTES: return &v->data.bytes.owner;
        case VAL_BUFFER: return &v->data.buffer.owner;
        case VAL_TEXT_BUILDER: return &v->data.text_builder.owner;
        default: return NULL;
    }
}

int value_foreign(const Value *v) {
    const uint32_t *owner = v ? mutable_owner(v) : NULL;
    return owner && *owner != value_owner();
}

int value_require_owner(const Value *v) {
    if (!value_foreign(v)) return 1;
    rt_error(EK_VALUE, 0, "%s belongs to owner thread %u, accessed by thread %u",
             val_type_name(v->type), *mutable_owner(v), value_owner());
    return 0;
}

/* Build the view outside the binding hold. Only immutable identity is
 * shared. The importing thread owns the projection and its keys. */
Value *value_reader_view(Value *v) {
    if (v->module_ns) {
        Value *view = make_dict(0);
        eigs_module_ns_attach(view, eigs_module_ns_env(v));
        return view;
    }
    if (v->type == VAL_DICT && v->handle_kind) {
        ResourceHandle *h = (ResourceHandle *)v;
        Value *view = make_resource_handle(resource_kind(h), h->id, h->gen);
        ((ResourceHandle *)view)->reader_view = 1;
        return view;
    }
    value_require_owner(v);
    return NULL;
}

/* A miss on a rebuilt view cannot distinguish an absent key from an
 * owner-local field. Only language reads diagnose it, never presence probes. */
void resource_member_error(const Value *dict, const char *key, int line) {
    const ResourceHandle *h = (const ResourceHandle *)dict;
    if (!h->reader_view) return;
    HandleType kind = resource_kind(h);
    const char *name = kind == HANDLE_CHANNEL ? "channel" :
                       kind == HANDLE_THREAD ? "thread" : "store";
    rt_error(EK_VALUE, line, "%s handle field '%s' is unavailable in this thread", name, key);
}

/* A counted load from a captured environment is the ingress for
 * references shared by closures. Reject before publishing to the VM,
 * including when the creating worker has already been joined. */
static EigsSlot binding_for_reader(EigsSlot s) {
    if (!slot_is_ptr(s)) return s;
    Value *v = slot_as_ptr(s);
    if (!value_foreign(v)) return s;
    Value *view = value_reader_view(v);
    EigsSlot result = view ? slot_from_heap(view) : slot_null();
    val_decref(v);
    return result;
}

/* The same check for references that reach a thread by another route
 * (#3109): a chunk constant pushed by OP_CONST, and a value a host callback
 * returns. */
Value *value_for_reader(Value *v) {
    if (!v || !value_foreign(v)) return v;
    Value *view = value_reader_view(v);
    val_decref(v);
    return view;
}


/* ==== Module namespaces: a LIVE VIEW of the module env (#1057) ========
 *
 * `import M` used to bind a SHALLOW SNAPSHOT of M's top-level bindings, so
 * whether an importer saw live state depended on the VALUE'S TYPE: a dict
 * or list was shared by reference and tracked, a number or string was
 * copied at import time and went silently stale, and `M.x is v` reached
 * only the copy. The rule a user had to learn — "module state must be
 * boxed in a container or it will go stale in your importer" — had no
 * principle behind it and failed as a wrong number rather than an error.
 *
 * A namespace dict is now FLAGGED (Value::module_ns) and carries an OWNING
 * backref to the module's Env. Field reads project the module's CURRENT
 * binding into the dict slot and return it; field writes go through to the
 * module binding. The dict's own storage is kept as a mirror so every
 * whole-dict reader (keys / values / len / printing / json / iteration /
 * equality) still works — those call eigs_module_ns_sync first.
 *
 * The Env* lives in this side table rather than in `struct Value`; only a
 * flagged dictionary pays for the namespace lookup. Value layout is not a
 * fixed-size contract.
 *
 * Ownership: attach takes env_incref; the edge is one GC_EDGE_TABLE row
 * (dict -> env), cleared by gc_clear_node and by free_value. Module
 * PRIVATE bindings (`_`-prefixed) are not part of the namespace and are
 * never projected — the namespace's public surface is unchanged.
 *
 * Concurrency (#1144): the READ path runs on every `M.field` access
 * (dict_get_hashed -> eigs_module_ns_env), so it must not take a lock. It
 * takes none in EITHER mode — it is wait-free:
 *
 *   - the table is an IMMUTABLE-SHAPE snapshot (`ModuleNsTab`: capacity and
 *     entries in ONE allocation) published through ONE atomic pointer. A
 *     reader acquire-loads that pointer once and then uses a `cap` that
 *     cannot change under it. (Separate `tab`/`cap` globals could tear
 *     across a rebuild — the old array read with the new mask — and index
 *     out of bounds.)
 *   - an entry becomes visible by a RELEASE store of its `dict` word after
 *     its `env` word is written, and a reader ACQUIRE-loads `dict` before
 *     reading `env`. A reader that has not yet seen a just-attached module
 *     falls back to the dict's own entry, which is what an un-projected
 *     namespace read does anyway.
 *   - removal writes a TOMBSTONE instead of rehashing. The old code rehashed
 *     the whole table on every detach, which freed and republished the array
 *     a concurrent probe was walking — the reported use-after-free (free in
 *     module_ns_rebuild vs read in module_ns_slot <- eigs_module_ns_env <-
 *     dict_get_hashed). A tombstone keeps the probe cluster intact, so no
 *     reader is orphaned mid-probe.
 *   - a table that IS replaced (growth, or a tombstone purge) is RETIRED,
 *     not freed, while the process is multithreaded — the same
 *     retire-and-publish discipline the #607 module-env arrays use, because
 *     a reader can hold the old pointer across the swap. The retire list is
 *     drained as soon as the process is back to one thread, so a normal
 *     single-threaded program frees exactly as before and retains nothing;
 *     what a spawned program retains until its workers are gone is bounded
 *     by the tables replaced during that window, and the list head is a
 *     static root, so LeakSanitizer sees still-reachable, not leaked
 *     (the residual, stated exactly — mechanical-gates §6).
 *
 * WRITES (attach / detach / rebuild) serialize on g_module_ns_mu, a LEAF
 * mutex: nothing called while it is held takes another lock.
 */
static inline void env_shared_lock(const Env *e);      /* #607, defined below */
static inline void env_shared_unlock(const Env *e);

typedef struct { Value *dict; Env *env; } ModuleNsEntry;

typedef struct ModuleNsTab {
    size_t              cap;            /* power of two; immutable */
    struct ModuleNsTab *retired_next;
    ModuleNsEntry       ent[];
} ModuleNsTab;

/* A removed entry. Never dereferenced — only compared. */
#define MODULE_NS_TOMB ((Value *)EIGS_NARROW(uintptr_t, 1))

static ModuleNsTab *g_module_ns_pub = NULL;   /* atomic: the published table */
static size_t g_module_ns_count = 0;          /* LIVE entries (writer-only) */
static size_t g_module_ns_used  = 0;          /* live + tombstones (writer-only) */
static pthread_mutex_t g_module_ns_mu = PTHREAD_MUTEX_INITIALIZER;
static ModuleNsTab *g_module_ns_retired = NULL;   /* static root; see above */

static int module_ns_public(const char *name) {
    return name && name[0] != '_' && !eigs_name_is_reserved(name);
}

/* "Could another thread be reading a retired table?" — true while this
 * process has more than one attached thread, or this state has spawned.
 * Deliberately the PROCESS-wide question (#915): `multithreaded` is a
 * per-STATE flag and is 0 on every thread of a two-state embed host. */
static int module_ns_mt(void) {
    if (eigs_process_thread_count() > 1) return 1;
    return eigs_current && eigs_current->state && eigs_current->state->multithreaded;
}

/* Caller holds g_module_ns_mu. */
static void module_ns_retire_locked(ModuleNsTab *old) {
    if (!old) return;
    if (!module_ns_mt()) { free(old); return; }
    old->retired_next = g_module_ns_retired;
    g_module_ns_retired = old;
}

/* Caller holds g_module_ns_mu. Runs at every write; a no-op while the
 * process is multithreaded, so the window's retained tables are released as
 * soon as the workers are gone. */
static void module_ns_drain_retired_locked(void) {
    if (module_ns_mt()) return;
    while (g_module_ns_retired) {
        ModuleNsTab *n = g_module_ns_retired->retired_next;
        free(g_module_ns_retired);
        g_module_ns_retired = n;
    }
}

/* Index of `d` in `t`, or -1. Stops at an EMPTY slot; steps over tombstones.
 * The load factor (live + tombstones) is held <= 70%, so an empty slot
 * always exists and the probe terminates. */
static long module_ns_find(ModuleNsTab *t, Value *d) {
    size_t i = ((uintptr_t)d >> 4) & (t->cap - 1);
    for (;;) {
        Value *cur = __atomic_load_n(&t->ent[i].dict, __ATOMIC_ACQUIRE);
        if (!cur) return -1;
        if (cur == d) return EIGS_NARROW(long, i);
        i = (i + 1) & (t->cap - 1);
    }
}

/* Writer-side probe: the slot `d` belongs in — its own entry if present,
 * else the first tombstone, else the terminating empty slot. Caller holds
 * g_module_ns_mu, so plain reads are fine here. */
static size_t module_ns_insert_slot(ModuleNsTab *t, Value *d) {
    size_t i = ((uintptr_t)d >> 4) & (t->cap - 1);
    long tomb = -1;
    for (;;) {
        Value *cur = t->ent[i].dict;
        if (!cur) return (tomb >= 0) ? EIGS_NARROW(size_t, tomb) : i;
        if (cur == d) return i;
        if (cur == MODULE_NS_TOMB && tomb < 0) tomb = EIGS_NARROW(long, i);
        i = (i + 1) & (t->cap - 1);
    }
}

/* Publish a fresh table holding exactly the live entries; retire the old
 * one. Caller holds the mutex. `ncap` is a power of two with room for
 * g_module_ns_count at the <= 70% load factor. */
static void module_ns_rebuild_locked(size_t ncap) {
    ModuleNsTab *old = g_module_ns_pub;
    ModuleNsTab *nt = xcalloc(1, sizeof(ModuleNsTab) + ncap * sizeof(ModuleNsEntry));
    nt->cap = ncap;
    size_t live = 0;
    if (old) {
        for (size_t i = 0; i < old->cap; i++) {
            Value *d = old->ent[i].dict;
            if (!d || d == MODULE_NS_TOMB) continue;
            size_t j = module_ns_insert_slot(nt, d);
            nt->ent[j] = old->ent[i];
            live++;
        }
    }
    g_module_ns_count = live;
    g_module_ns_used  = live;
    __atomic_store_n(&g_module_ns_pub, nt, __ATOMIC_RELEASE);
    module_ns_retire_locked(old);
}

Env *eigs_module_ns_env(Value *dict) {
    if (!dict || dict->type != VAL_DICT || !dict->module_ns) return NULL;
    ModuleNsTab *t = __atomic_load_n(&g_module_ns_pub, __ATOMIC_ACQUIRE);
    if (!t) return NULL;
    long i = module_ns_find(t, dict);
    return (i >= 0) ? t->ent[i].env : NULL;
}

void eigs_module_member_error(Value *dict, const char *key, int line) {
    Env *env = eigs_module_ns_env(dict);
    rt_error(EK_UNDEFINED_NAME, line, "module '%s' has no member '%s'",
             env && env->module_name ? env->module_name : "?", key);
    /* Keep the caught and JSON messages exact. Only the pending text
     * diagnostic needs a suggestion. Read public names under the same
     * lock as projection, without touching any exported values. */
    if (!env || !g_error_print_pending || g_json_diagnostics ||
        g_sandbox_active || strlen(key) < 3) return;
    env_shared_lock(env);
    for (int i = 0; i < env->count; i++) {
        const char *name = env->names[i];
        if (!module_ns_public(name) || !eigs_name_one_edit(key, name, 1)) continue;
        size_t used = strlen(g_error_msg);
        snprintf(g_error_msg + used, sizeof(g_error_msg) - used,
                 "\nDid you mean '%s'?", name);
        break;
    }
    env_shared_unlock(env);
}

void eigs_module_ns_attach(Value *dict, Env *env) {
    if (!dict || dict->type != VAL_DICT || !env) return;
    pthread_mutex_lock(&g_module_ns_mu);
    if (dict->module_ns) {                          /* already a namespace */
        pthread_mutex_unlock(&g_module_ns_mu);
        return;
    }
    module_ns_drain_retired_locked();
    ModuleNsTab *t = g_module_ns_pub;
    if (!t || (g_module_ns_used + 1) * 10 > t->cap * 7) {
        /* Grow only when the LIVE population demands it; otherwise this is
         * a tombstone purge at the same capacity. */
        size_t ncap = t ? t->cap : 16;
        while ((g_module_ns_count + 1) * 10 > ncap * 7) ncap *= 2;
        module_ns_rebuild_locked(ncap);
        t = g_module_ns_pub;
    }
    size_t i = module_ns_insert_slot(t, dict);
    if (t->ent[i].dict == NULL) g_module_ns_used++;   /* fresh slot, not a tomb */
    g_module_ns_count++;
    t->ent[i].env = env;
    /* RELEASE: the `env` write above is visible to any reader that sees
     * this `dict`. */
    __atomic_store_n(&t->ent[i].dict, dict, __ATOMIC_RELEASE);
    env_incref(env);              /* OWNING edge — GC_EDGE_TABLE row below */
    /* #1161: this env is now reachable from every thread that can reach the
     * namespace dict — which, once anything spawns, is all of them. This is
     * the ONE place a module namespace is born, so it is the one place that
     * has to say so. */
    env_mark_shared(env);
    gc_weak_edge_inserted();
    dict->module_ns = 1;
    pthread_mutex_unlock(&g_module_ns_mu);
}

Env *eigs_module_ns_detach(Value *dict) {
    if (!dict || !dict->module_ns) return NULL;
    Env *e = NULL;
    pthread_mutex_lock(&g_module_ns_mu);
    ModuleNsTab *t = g_module_ns_pub;
    if (t) {
        long i = module_ns_find(t, dict);
        if (i >= 0) {
            e = t->ent[i].env;
            /* Tombstone, never rehash: a concurrent probe must be able to
             * walk PAST this slot to the rest of its cluster. `env` is left
             * in place for a reader that already matched the dict. */
            __atomic_store_n(&t->ent[i].dict, MODULE_NS_TOMB, __ATOMIC_RELEASE);
            g_module_ns_count--;
        }
    }
    dict->module_ns = 0;
    module_ns_drain_retired_locked();
    pthread_mutex_unlock(&g_module_ns_mu);
    return e;                     /* caller owns the returned ref */
}

/* Project module binding `key` into the namespace's own slot and return it
 * (borrowed, exactly like a plain dict_get). Falls back to the dict's own
 * entry when the module has no such binding — a key written onto the
 * namespace that the module does not define stays readable. */
static EigsSlot module_ns_project(Value *d, Env *e, const char *key, uint32_t h,
                                  int *found, int keys_only) {
    /* #607: find + load under one hold, exactly as env_get_hashed_slot does —
     * a concurrent module-env grow republishes names/values. No-op when the
     * process is single-threaded. */
    env_shared_lock(e);
    int ei = env_hash_find(&e->hash, key, h, e->names);
    EigsSlot s = (ei >= 0) ? e->values[ei] : slot_null();
    if (ei >= 0) slot_incref(s);       /* pin across the unlock */
    env_shared_unlock(e);
    /* A module may export a mutable value. Check its pinned binding
     * before installing anything in this thread's private mirror. Name queries
     * and observer snapshots use null for foreign containers. Explicit
     * value reads project again and enforce ownership. */
    if (ei >= 0 && keys_only && slot_is_ptr(s) && value_foreign(slot_as_ptr(s))) {
        slot_decref(s);
        s = slot_null();
    }
    if (ei >= 0) s = binding_for_reader(s);
    env_shared_lock(e);
    h = dict_probe_hash(d, key);
    int di = env_hash_find(&d->data.dict.hash, key, h, d->data.dict.keys);
    if (ei < 0) {
        EigsSlot miss = (di >= 0) ? dict_value_slot(d, di) : slot_null();
        *found = di >= 0;
        env_shared_unlock(e);
        return miss;
    }
    if (di >= 0) {
        EigsSlot cur = dict_value_slot(d, di);
        if (cur.u == s.u) {
            /* Already current: a reference binding shared by identity, or
             * an immediate with the same bits. */
            env_shared_unlock(e);
            slot_decref(s);
            *found = 1;
            return cur;
        }
        if (slot_is_f64(s) && slot_is_f64(cur)) {
            /* Number over number: a plain slot store with nothing to
             * release, so no destructor runs under the hold. (#1758: an
             * int takes the general path below; slot_to_value boxes it and
             * the dict store re-canonicalizes it.) */
            dict_value_rewrite_f64(d, di, SLOT_F64_RAW(s));
            env_shared_unlock(e);
            *found = 1;
            return dict_value_slot(d, di);
        }
    }
    Value *mv = slot_to_value(s);            /* owned */
    dict_set_hashed_raw(d, key, h, mv);
    h = dict_probe_hash(d, key);
    di = env_hash_find(&d->data.dict.hash, key, h, d->data.dict.keys);
    EigsSlot out = (di >= 0) ? dict_value_slot(d, di) : slot_null();
    *found = di >= 0;
    env_shared_unlock(e);
    slot_decref(s);                          /* drop the pin */
    val_decref(mv);
    return out;
}

/* Refresh every projected entry. Whole-dict readers (keys / values / len /
 * value_to_string / json / `for k in M` / equality) call this first; a
 * single-field read does not need it (dict_get_hashed projects that one
 * key). Also picks up module bindings created after the import. */
static void module_ns_sync_ex(Value *dict, int keys_only) {
    if (!dict || !dict->module_ns) return;
    Env *e = eigs_module_ns_env(dict);
    if (!e) return;
    env_shared_lock(e);
    int n = e->count;
    env_shared_unlock(e);
    for (int i = 0; i < n; i++) {
        /* Names are interned and never freed while the env lives, so the
         * pointer is stable once read; only the ARRAY can be republished
         * under MT (#607), hence the hold across the load. */
        env_shared_lock(e);
        const char *nm = (i < e->count) ? e->names[i] : NULL;
        env_shared_unlock(e);
        if (!module_ns_public(nm)) continue;
        int found;
        (void)module_ns_project(dict, e, nm, env_hash_name(nm), &found, keys_only);
    }
}

void eigs_module_ns_sync(Value *dict) {
    module_ns_sync_ex(dict, 0);
}

/* Name queries and observers retain readable exports and mask foreign
 * containers. Neither operation grants access to an export's contents. */
void eigs_module_ns_sync_keys(Value *dict) {
    module_ns_sync_ex(dict, 1);
}

/* ---- Process-global dict-key intern table (#293, #1141) ----------------
 *
 * An interned name normally lives in the WRITING THREAD's table
 * (`g_env_name_interns` == `eigs_current->intern_tbl->buckets`), which
 * `eigs_thread_drain_caches` frees at detach. That is safe only while every
 * holder of the pointer dies with the thread. Two holders do not:
 *
 *   #293  — a value SENT ON A CHANNEL outlives the sender; `chan_clone_rec`
 *           re-homes the copy's dict keys here.
 *   #1141 — a dict written IN PLACE through a reference the parent also holds
 *           (`d.k is v` inside a worker) IS the parent's dict. Nothing copies
 *           it and nothing re-homes it at a boundary, because it never crosses
 *           one — so the key must be re-homed at INSERTION. Symptom on the
 *           release binary: `keys of d` prints freed bytes and every new field
 *           reads back `null`, rc 0; under TSan, heap-use-after-free in
 *           `make_str` <- `builtin_keys` against a free in
 *           `env_intern_table_unref` <- `eigs_thread_detach`.
 *
 * The table is a static root, so LeakSanitizer sees its entries as
 * still-reachable rather than leaked; it is deduped, so N writes of one key
 * cost one entry; and nothing ever removes an entry, so a pointer handed out
 * here is valid for the life of the PROCESS. That last property is the whole
 * point: it is the only lifetime that dominates every dict, on every thread,
 * without a per-dict owner list or a refcount on every key.
 *
 * Residual (mechanical-gates §6), and it is a real cost, not a disclaimer:
 * entries are never reclaimed. A long-running multithreaded program whose
 * workers write an UNBOUNDED number of DISTINCT dict keys retains
 * sizeof(EnvNameIntern) + strlen(key) + 1 bytes per distinct key for the life
 * of the process, where the same program single-threaded frees them at thread
 * detach. The bound is the number of distinct key STRINGS — not the number of
 * writes, not the number of dicts, and not affected by dicts dying. Removing
 * that residual needs a refcount on every dict key (paid on every dict free,
 * single-threaded included), which is a worse trade than the leak it removes.
 */
static EnvNameIntern *g_shared_key_interns[ENV_NAME_INTERN_BUCKETS];
static size_t g_shared_key_intern_count;
static pthread_mutex_t g_shared_key_mutex = PTHREAD_MUTEX_INITIALIZER;

/* The mutex is load-bearing, not hygiene: two workers inserting into one
 * bucket at the same time lose an entry through the unsynchronised list push,
 * and a reader can be handed `it->name` of a node whose `name` the other
 * thread has not stored yet. Lookups outside this function need no lock —
 * entries are never unlinked and `name` never changes after insertion. */
static const char *shared_intern_key(const char *name) {
    uint32_t h = bucket_hash(name, live_key());
    int bucket = h & (ENV_NAME_INTERN_BUCKETS - 1);
    pthread_mutex_lock(&g_shared_key_mutex);
    for (EnvNameIntern *it = g_shared_key_interns[bucket]; it; it = it->next) {
        if (it->hash == h && strcmp(it->name, name) == 0) {
            pthread_mutex_unlock(&g_shared_key_mutex);
            return it->name;
        }
    }
    EnvNameIntern *it = env_name_new(name, h);
    it->next = g_shared_key_interns[bucket];
    g_shared_key_interns[bucket] = it;
    g_shared_key_intern_count++;
    pthread_mutex_unlock(&g_shared_key_mutex);
    return it->name;
}

/* Growth leaves order slots unchanged, so redistribute stored hashes.
 * Compaction changes slot numbers and must rebuild from the dense keys. */
static void dict_index_grow(EnvHash *ht) {
    EnvHash old = *ht;
    uint64_t key[2];
    memcpy(key, bucket_key(&old), sizeof key);
    env_hash_init(ht, (old.mask + 1) * 2, key);
    for (int i = 0; i <= old.mask; i++) {
        if (old.generations[i] == old.generation)
            env_hash_insert(ht, old.hashes[i], old.indices[i]);
    }
    free(old.hashes);
    free(old.indices);
    free(old.generations);
}

static char *env_intern_scope_key(Value *dict, const char *key);

int dict_set_hashed_raw(Value *dict, const char *key, uint32_t h, Value *val) {
    if (!dict || dict->type != VAL_DICT) return 0;
    if (dict->data.dict.capacity == 0) {
        const int initial_cap = 8;
        if (!sandbox_charge(EIGS_NARROW(size_t, initial_cap) *
                            (sizeof(char *) + sizeof(EigsSlot) + sizeof(Value))))
            return 0;
        dict->data.dict.keys = xcalloc(initial_cap, sizeof(char *));
        *dict_values_storage_ref(dict) = xcalloc(initial_cap, sizeof(EigsSlot));
        dict->data.dict.capacity = initial_cap;
        dict_index_init(&dict->data.dict.hash);
    }
    h = dict_probe_hash(dict, key);
    int idx = env_hash_find(&dict->data.dict.hash, key, h, dict->data.dict.keys);
    if (idx >= 0) {
        /* Store first, release the old occupant after, so its destructor
         * sees the dict in its new state. val is borrowed: the incref is
         * the container's reference, consumed by dict_value_set_owned. */
        EigsSlot old = dict_value_slot(dict, idx);
        val_incref(val);
        dict_value_set_owned(dict, idx, val);
        slot_decref(old);
        return 1;
    }
    /* Reclaim deleted order slots before growing.  This is CPython's compact
     * dict arrangement: deletion is O(1), while occasional compaction is
     * charged to the deletions which created the holes. */
    if (dict->data.dict.used >= dict->data.dict.capacity &&
        dict->data.dict.count < dict->data.dict.used)
        dict_compact(dict);
    /* Grow if needed */
    if (dict->data.dict.used >= dict->data.dict.capacity) {
        int new_cap = dict->data.dict.capacity * 2;
        /* Sandbox chokepoint, dict half (JSON objects): see list_append. */
        if (!sandbox_charge(EIGS_NARROW(size_t, new_cap - dict->data.dict.capacity) *
                            (sizeof(char *) + sizeof(EigsSlot) + sizeof(Value))))
            return 0;
        dict->data.dict.keys = xrealloc_array(dict->data.dict.keys, new_cap, sizeof(char*));
        *dict_values_storage_ref(dict) = xrealloc_array(dict_values_storage(dict), new_cap, sizeof(EigsSlot));
        dict->data.dict.capacity = new_cap;
    }
    /* #1141: while the process is multithreaded, a key must outlive the
     * WRITING thread — see the g_shared_key_interns header above. Gated on
     * g_vm_multithreaded exactly as the refcount-atomics gate is, so a program
     * that never spawns takes the branch it has always taken and pays one
     * predicted-false test on the INSERT path only (an update of an existing
     * key returned above and never reaches here).
     *
     * A sandbox run takes precedence over the MT arm. There, a dictionary
     * owns private copies of its keys. Sending those attacker-controlled keys
     * to the process-lifetime table would bypass both that cleanup and the
     * sandbox allocation boundary. A temporary table keeps its keys also when
     * multithreaded: its dictionaries go before it does. */
    char *interned;
    if (eigs_current->intern_tbl->outer) {
        interned = env_intern_scope_key(dict, key);
    } else if (__builtin_expect(g_vm_multithreaded, 0) &&
               !eigs_current->intern_tbl->temporary) {
        interned = (char *)shared_intern_key(key);
    } else {
        /* Index initialization publishes the immutable process key before
         * any insertion. A replay may have selected a different index key. */
        uint32_t ih = memcmp(bucket_key(&dict->data.dict.hash), process_key, sizeof process_key)
                      ? bucket_hash(key, process_key) : h;
        EnvInternTable *t = eigs_current->intern_tbl;
        interned = env_intern_name_in(&t, key, ih);
        intern_ref_add(&dict->data.dict.intern_refs, t);
    }
    int insert_at = dict->data.dict.used++;
    dict->data.dict.keys[insert_at] = interned;
    val_incref(val);                 /* the container's reference; consumed below */
    dict_value_set_owned(dict, insert_at, val);
    dict->data.dict.count++;
    if (dict->data.dict.count * 10 > (dict->data.dict.hash.mask + 1) * 7)
        dict_index_grow(&dict->data.dict.hash);
    env_hash_insert(&dict->data.dict.hash, h, insert_at);
    return 1;
}

/* Routed store: a module namespace (#1057) writes THROUGH to the module's
 * binding, then mirrors into its own slot so whole-dict readers stay
 * consistent. Everything else is the raw store. */
int dict_set_hashed(Value *dict, const char *key, uint32_t h, Value *val) {
    if (!dict || dict->type != VAL_DICT) return 0;
    if (__builtin_expect(dict->module_ns != 0, 0)) {
        if (h == 0) h = env_hash_name(key);
        Env *me = eigs_module_ns_env(dict);
        if (me && module_ns_public(key))
            /* env_set_local_hashed bumps the binding's assign_counts, so
             * `when is x` inside the module counts a namespace write. It does
             * NOT record assignment HISTORY: the tape's trace_assign calls
             * live on the VM's SET_NAME/SET_LOCAL paths, keyed by the writing
             * chunk's scan set, and there is no chunk here. So after
             * `M.v is 50` the module's own `prev of v` still answers the
             * value before its last INTERNAL write. Known, narrow (needs a
             * temporal query and a scalar namespace write in the same
             * program) and ledgered on #1057; a fix belongs with the tape,
             * not here. */
            env_set_local_hashed(me, key, h, val);
        if (me) {
            /* #1161: the mirror half, in its OWN hold — see module_ns_project.
             * env_set_local_hashed above took and released the same
             * non-recursive mutex, so this cannot be folded into one hold. */
            env_shared_lock(me);
            int stored = dict_set_hashed_raw(dict, key, h, val);
            env_shared_unlock(me);
            return stored;
        }
    }
    return dict_set_hashed_raw(dict, key, h, val);
}

int dict_set(Value *dict, const char *key, Value *val) {
    return dict_set_hashed(dict, key, 0, val);
}

/* Adopting setter: dict_set increfs internally, so passing a freshly
 * made value directly strands its birth ref (one leaked Value per
 * call). This consumes the birth ref — use it whenever the caller
 * does not keep its own pointer to the value. */
void dict_set_owned(Value *dict, const char *key, Value *val) {
    dict_set(dict, key, val);
    val_decref(val);
}

const char *dict_assignment_key(Value *dict, Value *key, int line) {
    if (val_str_has_nul(key)) {
        rt_error(EK_VALUE, line, "dict key contains NUL");
        return NULL;
    }
    if (dict && dict->type == VAL_DICT && key && key->type == VAL_STR)
        return key->data.str;
    rt_error(EK_TYPE, line, "cannot index %s for assignment",
             val_type_name(dict ? dict->type : VAL_NULL));
    return NULL;
}

/* #293: cross-thread channel transfer. A value sent on a channel can outlive
 * the SENDER thread, but its dict keys are interned in that thread's
 * env_name_interns table (eigs_thread_drain_caches frees it at detach) — the
 * receiver then reads dangling key pointers ("cannot index num" / garbage
 * keys). String VALUES are strdup-owned per Value and survive on refcount;
 * only the interned KEYS need rehoming. We deep-copy the value on send and
 * re-intern its dict keys into the process-global table above. Copying
 * also removes the old shared-by-reference concurrent-mutation footgun for the
 * data types it covers. Buffers and text builders are mutable values, so they
 * are copied too. Weak handles, functions and builtins remain shared by refcount;
 * function parameters now retain their own intern table independently of
 * the creating attachment. This does not permit cross-state Value transfer. */

#define CHAN_CLONE_MAX_DEPTH 64
static Value *chan_clone_rec(Value *v, int depth, int *failed, int prepared) {
    if (!v) return make_null();
    /* Local observer snapshots may share a deep tail. No such edge
     * may cross an OS thread boundary. */
    if (failed && *failed) return make_null();
    if (failed && depth > CHAN_CLONE_MAX_DEPTH && mutable_owner(v)) {
        *failed = 1;
        return make_null();
    }
    /* #1665: scalars are copied at any depth: a number may be a stack view,
     * which must never be shared out of its frame. */
    if (depth > CHAN_CLONE_MAX_DEPTH && v->type != VAL_FLOAT && v->type != VAL_INT && v->type != VAL_NULL &&
        v->type != VAL_BOOL && v->type != VAL_STR) { val_incref(v); return v; }
    switch (v->type) {
        case VAL_FLOAT: return make_float(VAL_F64_RAW(v));
        case VAL_INT: {
            Value *out = make_int(VAL_I64_RAW(v));
            out->handle_kind = v->handle_kind;
            return out;
        }
        case VAL_NULL: return make_null();
        case VAL_BOOL: return make_bool(v->data.boolean);
        case VAL_STR:  return make_str_len(v->data.str, val_str_len(v));
        case VAL_LIST: {
            int n = v->data.list.count;
            Value *out = make_list_heap(n > 0 ? n : 1);
            for (int i = 0; i < n; i++) {
                EIGS_VIEW(child_view);
                Value *ce = chan_clone_rec(list_get_view(v, i, &child_view), depth + 1, failed, prepared);
                list_append(out, ce);   /* increfs */
                val_decref(ce);         /* drop birth ref */
            }
            return out;
        }
        case VAL_DICT: {
            /* Transfers require current values. Observer copies use the
             * thread-local mirror already checked by the budget walk. */
            if (!prepared) eigs_module_ns_sync(v);
            int capacity = v->data.dict.count > 0 ? v->data.dict.count : 8;
            ResourceHandle *h = v->handle_kind ? (ResourceHandle *)v : NULL;
            Value *out = h ? resource_dict(resource_kind(h), h->id, h->gen, capacity)
                           : make_dict(capacity);
            DICT_FOR_EACH(v, i) {
                EIGS_VIEW(child_view);
                Value *cv = chan_clone_rec(dict_value_get_view(v, i, &child_view), depth + 1, failed, prepared);
                dict_set_owned(out, v->data.dict.keys[i], cv);  /* consumes cv */
            }
            /* Rehome keys from the (thread-local, soon-freed) intern table to
             * the process-global one. env_hash_find compares by hash+strcmp, so
             * the differing key-pointer pool is fine. Under #1141 the insert
             * above has usually already done this (a send happens while
             * multithreaded), but a clone can also run on the last thread after
             * handle_table_drain has cleared the flag — so this stays. */
            DICT_FOR_EACH(out, i)
                out->data.dict.keys[i] = (char *)shared_intern_key(out->data.dict.keys[i]);
            intern_refs_release(&out->data.dict.intern_refs);
            env_intern_release_value(out);
            return out;
        }
        case VAL_BYTES: return make_bytes(v->data.bytes.count, v->data.bytes.data);
        case VAL_BUFFER: {
            int n = v->data.buffer.count;
            Value *out = xcalloc(1, sizeof(Value));
            out->type = VAL_BUFFER;
            out->data.buffer.owner = value_owner();
            out->data.buffer.count = n;
            out->data.buffer.rows = v->data.buffer.rows;
            out->data.buffer.cols = v->data.buffer.cols;
            out->data.buffer.data = xcalloc(n > 0 ? EIGS_NARROW(size_t, n) : 1,
                                            sizeof(double));
            if (n > 0)
                memcpy(out->data.buffer.data, v->data.buffer.data,
                       EIGS_NARROW(size_t, n) * sizeof(double));
            out->refcount = 1;
            return out;
        }
        case VAL_TEXT_BUILDER: {
            size_t cap = v->data.text_builder.cap;
            Value *out = xcalloc(1, sizeof(Value));
            out->type = VAL_TEXT_BUILDER;
            out->data.text_builder.owner = value_owner();
            out->data.text_builder.cap = cap;
            out->data.text_builder.data = xmalloc(cap > 0 ? cap : 1);
            out->data.text_builder.len = v->data.text_builder.len;
            out->data.text_builder.parts = v->data.text_builder.parts;
            if (v->data.text_builder.data)
                memcpy(out->data.text_builder.data, v->data.text_builder.data,
                       v->data.text_builder.len + 1);
            else
                out->data.text_builder.data[0] = '\0';
            out->refcount = 1;
            return out;
        }
        /* Shared by refcount, not cloned. Enumerated rather than covered by a
         * `default:` so that -Werror=switch (Makefile CFLAGS) forces a new
         * ValType to choose clone-vs-share here. */
        case VAL_WEAK:
        case VAL_FN:
        case VAL_BUILTIN:
            val_incref(v);
            return v;
    }
    val_incref(v);   /* unreachable for valid ValType values */
    return v;
}

/* #3145: bytes a clone of v would allocate, walked like chan_clone_rec
 * (references past the depth limit are shared, not copied). An aliased
 * graph counts every occurrence, as the copy makes each one. The walk
 * stops once the total passes `stop`, and it allocates nothing. */
static size_t chan_clone_size(Value *v, int depth, size_t total, size_t stop) {
    if (!v || total > stop) return total;
    if (depth > CHAN_CLONE_MAX_DEPTH && v->type != VAL_STR) return total;
#define CLONE_ADD(n) do { size_t _n = (n); \
        total = _n > SIZE_MAX - total ? SIZE_MAX : total + _n; } while (0)
    switch (v->type) {
        case VAL_FLOAT: case VAL_INT: case VAL_NULL: case VAL_BOOL:
        case VAL_WEAK: case VAL_FN: case VAL_BUILTIN:
            break;
        case VAL_STR:
            CLONE_ADD(sizeof(Value) + val_str_len(v) + 1);
            break;
        case VAL_BYTES:
            CLONE_ADD(sizeof(Value) + EIGS_NARROW(size_t, v->data.bytes.count) + 1);
            break;
        case VAL_BUFFER:
            CLONE_ADD(sizeof(Value) + (EIGS_NARROW(size_t, v->data.buffer.count) + 1) * sizeof(double));
            break;
        case VAL_TEXT_BUILDER:
            CLONE_ADD(sizeof(Value) + v->data.text_builder.cap + 1);
            break;
        case VAL_LIST: {
            int n = v->data.list.count;
            CLONE_ADD(sizeof(Value) + (EIGS_NARROW(size_t, n > 0 ? n : 1)) * sizeof(EigsSlot));
            for (int i = 0; i < n && total <= stop; i++) {
                EIGS_VIEW(child_view);
                total = chan_clone_size(list_get_view(v, i, &child_view), depth + 1, total, stop);
            }
            break;
        }
        case VAL_DICT: {
            int n = v->data.dict.count > 0 ? v->data.dict.count : 8;
            CLONE_ADD(sizeof(Value) + EIGS_NARROW(size_t, n) * (sizeof(char *) + sizeof(EigsSlot) + 2 * sizeof(int)));
            DICT_FOR_EACH(v, i) {
                if (total > stop) break;
                EIGS_VIEW(child_view);
                total = chan_clone_size(dict_value_get_view(v, i, &child_view), depth + 1, total, stop);
            }
            break;
        }
    }
#undef CLONE_ADD
    return total;
}

/* #3145: refuse a clone that would pass the heap cap before making it.
 * Under a bytecode frame this is the ordinary charge (it may collect
 * first); without one (a worker's result after its last frame) only the
 * cap is checked. Returns 1 when refused; the caller raises. */
static int chan_clone_refused(Value *v) {
    if (!eigs_heap_capped() || !eigs_current) return 0;
    /* Stop at the hard bound: any total past it is refused anyway, and a
     * graph with repeated self-references would otherwise walk ~2^depth. */
    size_t need = chan_clone_size(v, 0, 0, eigs_heap_hard_bound());
    if (need < 4096) return 0;
    if (eigs_current->vm && g_vm.frame_count && !g_in_gc)
        return !vm_heap_charge(need);
    /* No frame (a finished task): arm the recovery room before the caller
     * builds the error, as vm_heap_charge does. */
    if (!eigs_heap_exceeds_ex(need, 1)) return 0;
    eigs_heap_arm_recovery();
    return 1;
}

/* The budget walk prepared every namespace in this graph. */
static Value *observer_clone_prepared(Value *v) {
    return chan_clone_rec(v, 0, NULL, 1);
}

/* Local copies for cooperative tasks require a full namespace refresh. */
Value *val_clone_for_send(Value *v) {
    return chan_clone_rec(v, 0, NULL, 0);
}

/* #3145: val_clone_for_send for a caller that can report a refusal:
 * returns NULL after raising `limit` when the copy would pass the cap. */
Value *val_clone_for_send_checked(Value *v) {
    if (chan_clone_refused(v)) {
        if (!g_has_error) rt_error(EK_LIMIT, 0, "heap cap exceeded");
        return NULL;
    }
    return chan_clone_rec(v, 0, NULL, 0);
}

Value *value_copy_for_thread(Value *v) {
    /* Charge the whole copy first (#3145): an aliased list copies every
     * occurrence. Nothing below touches v after a refusal, so raising
     * here is safe even when v is the current throw payload. */
    if (chan_clone_refused(v)) {
        if (!g_has_error) rt_error(EK_LIMIT, 0, "heap cap exceeded");
        return NULL;
    }
    /* Defer the raise until traversal has finished. The source can be
     * the worker's current throw payload, which rt_error releases. */
    int failed = 0;
    Value *out = chan_clone_rec(v, 0, &failed, 0);
    if (!failed) return out;
    val_decref(out);
    rt_error(EK_VALUE, 0, "thread transfer: cyclic or excessively deep value");
    return NULL;
}

/* Only the receiver can reach this bounded, private copy. Function
 * environments stay shared and are checked on individual binding loads. */
void value_adopt_copy(Value *v) {
    if (!v) return;
    /* The incoming graph is private and writable until this walk returns. */
    uint32_t *owner = (uint32_t *)mutable_owner(v);
    if (!owner) return;
    *owner = value_owner();
    if (v->type == VAL_LIST) {
        for (int i = 0; i < v->data.list.count; ++i) {
            EigsSlot s = list_slot(v, i);
            if (slot_is_ptr(s)) value_adopt_copy(slot_as_ptr(s));
        }
    } else if (v->type == VAL_DICT) {
        DICT_FOR_EACH(v, i) {
            EigsSlot s = dict_value_slot(v, i);
            if (slot_is_ptr(s)) value_adopt_copy(slot_as_ptr(s));
        }
    }
}

EigsSlot dict_get_hashed_slot(Value *dict, const char *key, uint32_t h, int *found) {
    *found = 0;
    if (!dict || dict->type != VAL_DICT) return slot_null();
    if (__builtin_expect(dict->module_ns != 0, 0)) {
        if (h == 0) h = env_hash_name(key);
        Env *me = eigs_module_ns_env(dict);
        if (me && module_ns_public(key))
            return module_ns_project(dict, me, key, h, found, 0);
        if (me) {
            /* #1161: a module-PRIVATE (`_`-prefixed) key is never projected,
             * so it never took the mirror hold above — but a sibling worker
             * writing any public field reallocs the same keys[]/vals[] this
             * probe walks. Same lock, same reason. */
            env_shared_lock(me);
            h = dict_probe_hash(dict, key);
            int pidx = env_hash_find(&dict->data.dict.hash, key, h,
                                     dict->data.dict.keys);
            EigsSlot pv = (pidx >= 0) ? dict_value_slot(dict, pidx) : slot_null();
            *found = pidx >= 0;
            env_shared_unlock(me);
            return pv;
        }
    }
    if (dict->data.dict.count == 0) return slot_null();
    h = dict_probe_hash(dict, key);
    int idx = env_hash_find(&dict->data.dict.hash, key, h, dict->data.dict.keys);
    if (idx < 0) return slot_null();
    *found = 1;
    return dict_value_slot(dict, idx);
}

int env_hash_find_dict(Value *dict, const char *key, uint32_t h) {
    if (!dict || dict->type != VAL_DICT) return -1;
    if (dict->data.dict.count == 0) return -1;
    h = dict_probe_hash(dict, key);
    return env_hash_find(&dict->data.dict.hash, key, h, dict->data.dict.keys);
}

int dict_has(Value *dict, const char *key) {
    int found;
    (void)dict_get_slot(dict, key, &found);
    return found;
}

void dict_remove(Value *dict, const char *key) {
    if (!dict || dict->type != VAL_DICT) return;
    if (dict->data.dict.count == 0) return;
    uint32_t h = dict_probe_hash(dict, key);
    int idx = env_hash_remove(&dict->data.dict.hash, key, h, dict->data.dict.keys);
    if (idx < 0) return;
    /* keys are interned — do not free */
    env_intern_scope_remove(dict->data.dict.keys[idx]);
    slot_decref(dict_value_take_slot(dict, idx));
    dict->data.dict.keys[idx] = NULL; /* order-array tombstone */
    dict->data.dict.count--;
    /* Keep holes bounded.  Repeated deletion remains amortized O(1): each
     * compaction requires at least as many newly-created holes as survivors. */
    if (dict->data.dict.count &&
        dict->data.dict.used - dict->data.dict.count > dict->data.dict.count)
        dict_compact(dict);
}

static void dict_compact(Value *dict) {
    if (dict->data.dict.used == dict->data.dict.count) return;
    int dst = 0;
    for (int src = 0; src < dict->data.dict.used; src++) {
        if (!dict->data.dict.keys[src]) continue;
        if (dst != src) {
            dict->data.dict.keys[dst] = dict->data.dict.keys[src];
            dict_value_set_slot_owned(dict, dst, dict_value_take_slot(dict, src));
            dict->data.dict.keys[src] = NULL;
        }
        dst++;
    }
    dict->data.dict.used = dst;
    env_hash_rebuild(&dict->data.dict.hash, dict->data.dict.keys, dst, 1);
}

int list_reserve_one(Value *list) {
    if (!list || list->type != VAL_LIST) return 0;
    if (list->data.list.count >= list->data.list.capacity) {
        int new_cap = list->data.list.capacity * 2;
        /* JSON and tokenization can expand compact input into many nodes.
         * Charge each new slot at full node weight
         * (slot pointer + Value) on the growth delta — amortized, off the
         * no-growth fast path, no-op without an armed budget. On refusal
         * the append is DROPPED (no incref taken, so list_append_owned
         * still releases the item) and a catchable budget error is
         * already raised. */
        if (!sandbox_charge(EIGS_NARROW(size_t, new_cap - list->data.list.capacity) *
                            (sizeof(EigsSlot) + sizeof(Value))))
            return 0;
        *list_values_storage_ref(list) = xrealloc_array(*list_values_storage_ref(list), new_cap,
                                                       sizeof **list_values_storage_ref(list));
        list->data.list.capacity = new_cap;
    }
    return 1;
}

void list_append(Value *list, Value *item) {
    list_append_slot(list, eigs_container_slot(item));
}

/* Adopting append: list_append increfs internally, so appending a
 * freshly made value directly strands its birth ref (one leaked Value
 * per element). This consumes the birth ref — use it whenever the
 * caller does not keep its own pointer to the item. */
void list_append_owned(Value *list, Value *item) {
    if (!list_reserve_one(list)) { val_decref(item); return; }
    list_set_owned(list, list->data.list.count++, item);
}

int is_truthy(Value *v) {
    if (!v) return 0;
    switch (v->type) {
        case VAL_NULL: return 0;
        case VAL_FLOAT: return VAL_F64_RAW(v) != 0.0;
        case VAL_INT: return VAL_I64_RAW(v) != 0;   /* #1758 R1.2a */
        case VAL_STR: return val_str_len(v) != 0;
        case VAL_LIST: return v->data.list.count > 0;
        case VAL_WEAK:
        case VAL_FN: return 1;
        case VAL_BUILTIN: return 1;
        case VAL_DICT: eigs_module_ns_sync_keys(v); return v->data.dict.count > 0;
        case VAL_BYTES: return v->data.bytes.count > 0;
        case VAL_BUFFER: return v->data.buffer.count > 0;
        case VAL_TEXT_BUILDER: return v->data.text_builder.len > 0;
        case VAL_BOOL: return v->data.boolean;
    }
    return 0;
}

/* R1.6z-D2 / R2.2: identity is sound only if every reachable element is
 * reflexive. Both NaN-holding buffers and NaN floats (including immediate
 * container slots) are non-reflexive.
 * The work stack avoids C recursion and the pointer set visits shared
 * containers/buffers once, so DAGs stay linear and cycles terminate.
 * All pointers are borrowed for this call. No scalar boundary, raise or
 * g_math_flags write belongs in this scan. */
typedef struct {
    Value **todo, **seen;
    size_t count, capacity, seen_count, seen_capacity;
} EqualScan;

static size_t equal_scan_hash(Value *v) {
    uintptr_t x = (uintptr_t)v;
    x ^= x >> 16; x *= 0x45d9f3bU; x ^= x >> 13;
    return (size_t)x;
}

/* Return true if already visited; otherwise insert before following edges. */
static int equal_scan_seen(EqualScan *scan, Value *v) {
    if (!scan->seen_capacity || scan->seen_count * 2 >= scan->seen_capacity) {
        size_t old_capacity = scan->seen_capacity;
        Value **old = scan->seen;
        scan->seen_capacity = old_capacity ? old_capacity * 2 : 64;
        scan->seen = xcalloc_array(scan->seen_capacity, sizeof(*scan->seen));
        for (size_t i = 0; i < old_capacity; i++) {
            if (!old[i]) continue;
            size_t slot = equal_scan_hash(old[i]) & (scan->seen_capacity - 1);
            while (scan->seen[slot]) slot = (slot + 1) & (scan->seen_capacity - 1);
            scan->seen[slot] = old[i];
        }
        free(old);
    }
    size_t slot = equal_scan_hash(v) & (scan->seen_capacity - 1);
    while (scan->seen[slot]) {
        if (scan->seen[slot] == v) return 1;
        slot = (slot + 1) & (scan->seen_capacity - 1);
    }
    scan->seen[slot] = v;
    scan->seen_count++;
    return 0;
}

static int equal_scan_push(EqualScan *scan, Value *v) {
    if (v && v->type == VAL_FLOAT) {
        /* The proven kind makes this raw numeric reader non-raising. Unlike
         * an arithmetic boundary, equality never normalizes or writes flags. */
        EigsNum n;
        (void)eigs_number_read(v, &n, "equality");
        return !isnan(n.value.f64);
    }
    if (!v || (v->type != VAL_LIST && v->type != VAL_DICT && v->type != VAL_BUFFER))
        return 1;
    if (scan->count == scan->capacity) {
        scan->capacity = scan->capacity ? scan->capacity * 2 : 32;
        scan->todo = xrealloc_array(scan->todo, scan->capacity, sizeof(*scan->todo));
    }
    scan->todo[scan->count++] = v;
    return 1;
}

static int equal_structure_reflexive(Value *root) {
    EqualScan scan = {0};
    int reflexive = equal_scan_push(&scan, root);
    while (scan.count && reflexive) {
        Value *v = scan.todo[--scan.count];
        if (equal_scan_seen(&scan, v)) continue;
        if (v->type == VAL_BUFFER) {
            for (int i = 0; i < v->data.buffer.count; i++) {
                if (isnan(v->data.buffer.data[i])) { reflexive = 0; break; }
            }
        } else if (v->type == VAL_LIST) {
            for (int i = 0; i < v->data.list.count; i++) {
                EIGS_VIEW(view);
                if (!equal_scan_push(&scan, list_get_view(v, i, &view))) {
                    reflexive = 0;
                    break;
                }
            }
        } else {
            eigs_module_ns_sync(v);      /* #1057 whole-dict reader */
            DICT_FOR_EACH(v, i) {
                EIGS_VIEW(view);
                if (!equal_scan_push(&scan, dict_value_get_view(v, i, &view))) {
                    reflexive = 0;
                    break;
                }
            }
        }
    }
    free(scan.todo);
    free(scan.seen);
    return reflexive;
}

/* #2502: scan borrowed list/dict graphs at arbitrary depth. Reuse the
 * equality walk's growing work stack and open-addressed pointer set: cycles
 * and shared subgraphs terminate without C recursion or owning new edges. */
int eigs_arg_has_bool(const Value *arg) {
    if (!arg) return 0;
    if (arg->type == VAL_BOOL) return 1;
    if (arg->type != VAL_LIST && arg->type != VAL_DICT) return 0;
    EqualScan scan = {0};
    int found = 0;
    equal_scan_push(&scan, (Value *)arg);
    while (scan.count && !found) {
        Value *v = scan.todo[--scan.count];
        if (equal_scan_seen(&scan, v)) continue;
        if (v->type == VAL_LIST) {
            for (int i = 0; i < v->data.list.count; i++) {
                ValType type = list_elem_type(v, i);
                if (type == VAL_BOOL) { found = 1; break; }
                if (type == VAL_LIST || type == VAL_DICT)
                    equal_scan_push(&scan, list_get_ref(v, i));
            }
        } else {
            eigs_module_ns_sync(v);
            DICT_FOR_EACH(v, i) {
                ValType type = slot_type(dict_value_slot(v, i));
                if (type == VAL_BOOL) { found = 1; break; }
                if (type == VAL_LIST || type == VAL_DICT)
                    equal_scan_push(&scan, dict_value_get_ref(v, i));
            }
        }
    }
    free(scan.todo);
    free(scan.seen);
    return found;
}

/* Structural equality for `==` / `!=`.
 * Scalars compare by value (numbers, strings, null); collections compare
 * recursively by structure (lists element-wise, dicts by key/value
 * order-independently, buffers/text-builders by contents). Functions,
 * and builtins compare by identity. Mixed types are never equal
 * (no coercion — consistent with the comparison operators), except an int
 * and a float, which are one type, `num`, and compare by value (#1758 N2). The depth
 * guard prevents runaway recursion on self-referential containers; beyond
 * it we fall back to identity. */
/* #1637 item 6: a bool met by a number — at any depth of the two values —
 * RAISES instead of answering "not equal", so `(pred of x) == 1` written
 * against the old 1/0 predicates fails loudly rather than silently flipping.
 * There is NO non-raising mode: the membership builtins (list_contains,
 * list_index_of) search with this same comparison and raise the same way, or
 * an old 1/0 membership check would flip from found to not-found. `op` names
 * the operator (`==`, `!=`) or the builtin, for the message. Every other
 * mixed-type pair stays unequal. */
static int values_equal_impl(Value *a, Value *b, int depth, const char *op) {
    /* #1417 / R1.6z-D2 / R2.2: identity cannot hide a NaN float/buffer. */
    if (a == b && (!a || (a->type != VAL_BUFFER && a->type != VAL_FLOAT))) {
        if (a && (a->type == VAL_LIST || a->type == VAL_DICT))
            return equal_structure_reflexive(a);
        return 1;
    }
    if (!a || !b) return 0;
    if (a->type != b->type) {
        /* #1758 N2 (design 7): an int and a float are both numbers and are
         * equal exactly when their values are; no conversion rounds either
         * side. */
        if (a->type == VAL_INT && b->type == VAL_FLOAT)
            return eigs_cmp_int_float(VAL_I64_RAW(a), VAL_F64_RAW(b)) == 0;
        if (a->type == VAL_FLOAT && b->type == VAL_INT)
            return eigs_cmp_int_float(VAL_I64_RAW(b), VAL_F64_RAW(a)) == 0;
        if ((a->type == VAL_BOOL && val_is_number(b)) ||
            (val_is_number(a) && b->type == VAL_BOOL)) {
            if (op[0] == '=' || op[0] == '!')
                rt_error(EK_TYPE, 0, "cannot compare %s and %s with '%s'",
                         val_type_name(a->type), val_type_name(b->type), op);
            else
                rt_error(EK_TYPE, 0, "%s: cannot compare %s and %s (a bool is not a number)",
                         op, val_type_name(a->type), val_type_name(b->type));
        }
        return 0;
    }
    /* #1665: the depth cap is for containers only; scalars compare by value
     * (a number may be a view, so pointer identity is meaningless). */
    if (depth > 64 && (a->type == VAL_LIST || a->type == VAL_DICT)) return a == b;
    switch (a->type) {
        case VAL_FLOAT: return VAL_F64_RAW(a) == VAL_F64_RAW(b);
        case VAL_INT:  return VAL_I64_RAW(a) == VAL_I64_RAW(b);   /* #1758 R1.2a: both ints */
        case VAL_STR:  return val_str_cmp(a, b) == 0;
        case VAL_NULL: return 1;
        case VAL_BOOL: return a->data.boolean == b->data.boolean;
        case VAL_LIST: {
            if (a->data.list.count != b->data.list.count) return 0;
            for (int i = 0; i < a->data.list.count; i++) {
                EIGS_VIEW(av); EIGS_VIEW(bv);
                if (!values_equal_impl(list_get_view(a, i, &av),
                                       list_get_view(b, i, &bv), depth + 1, op))
                    return 0;
            }
            return 1;
        }
        case VAL_DICT: {
            eigs_module_ns_sync(a);      /* #1057 whole-dict reader */
            eigs_module_ns_sync(b);
            if (a->data.dict.count != b->data.dict.count) return 0;
            DICT_FOR_EACH(a, i) {
                EIGS_VIEW(av); EIGS_VIEW(bview);
                Value *bv = dict_get_view(b, a->data.dict.keys[i], &bview);
                if (!bv) return 0;
                if (!values_equal_impl(dict_value_get_view(a, i, &av), bv, depth + 1, op))
                    return 0;
            }
            return 1;
        }
        case VAL_BYTES:
            return a->data.bytes.count == b->data.bytes.count &&
                   !memcmp(a->data.bytes.data, b->data.bytes.data, EIGS_NARROW(size_t, a->data.bytes.count));
        case VAL_BUFFER: {
            if (a->data.buffer.count != b->data.buffer.count) return 0;
            for (int i = 0; i < a->data.buffer.count; i++) {
                /* R1.6z-D1: total IEEE equality on stored doubles. No
                 * scalar boundary, normalization, error or math-flag write. */
                if (!(a->data.buffer.data[i] == b->data.buffer.data[i])) return 0;
            }
            return 1;
        }
        case VAL_TEXT_BUILDER:
            return a->data.text_builder.len == b->data.text_builder.len &&
                   memcmp(a->data.text_builder.data, b->data.text_builder.data,
                          a->data.text_builder.len) == 0;
        /* Identity comparison. Enumerated rather than covered by a `default:`
         * so -Werror=switch forces a new ValType to choose its equality. */
        case VAL_WEAK:
        case VAL_FN:
        case VAL_BUILTIN:
            return a == b;
    }
    return a == b;   /* unreachable for valid ValType values */
}

int values_equal(Value *a, Value *b) { return values_equal_impl(a, b, 0, "=="); }
int values_equal_op(Value *a, Value *b, const char *op) { return values_equal_impl(a, b, 0, op); }

/* Exact decimal int64 text. Return the full length even when the caller
 * requests only a prefix, as snprintf does. */
int eigs_int_text(char *buf, size_t nbuf, int64_t i) {
    char digits[20];  /* sign and up to 19 digits */
    char *end = digits + sizeof digits;
    char *p = end;
    /* Avoid signed negation of INT64_MIN. */
    uint64_t magnitude = i < 0 ? EIGS_NARROW(uint64_t, -(i + 1)) + 1
                               : EIGS_NARROW(uint64_t, i);
    do {
        *--p = EIGS_NARROW(char, '0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude);
    if (i < 0) *--p = '-';
    size_t len = EIGS_NARROW(size_t, end - p);
    if (nbuf) {
        size_t copied = len < nbuf ? len : nbuf - 1;
        memcpy(buf, p, copied);
        buf[copied] = '\0';
    }
    return EIGS_NARROW(int, len);
}

/* THE number->text rule, in one place (#875).
 *
 * SPEC.md#numeric-guarantees promises `num of (str of x) == x`. That held for
 * `str of` and for nothing else: the three JSON encoders each carried their
 * own `%.15g`, one digit short of the 17 a double needs, so a value written
 * as JSON and read back was a DIFFERENT number — silently, in the primary
 * serialization format. They also each had their own integer fast path with
 * a different bound (2^31, 1e9, 1e9), so every integer between that bound
 * and 2^53 went through `%.15g` too: 1234567890123456 encoded as
 * 1.23456789012346e+15 and decoded as 1234567890123460.
 *
 * Every producer of number text now calls this, so a fourth copy cannot
 * appear with a fourth rule. Writes at most 32 bytes. */
void eigs_num_text(char *buf, size_t nbuf, double n) {
    if (nbuf == 0) return;
    if (isnan(n)) { snprintf(buf, nbuf, "nan"); return; }
    int neg = signbit(n) != 0;
    if (isinf(n)) { snprintf(buf, nbuf, "%sinf", neg ? "-" : ""); return; }
    if (n == 0.0) { snprintf(buf, nbuf, "%s0.0", neg ? "-" : ""); return; }
    /* In Python's fixed range every integral float has its exact integer
     * digits followed by .0. Keep this formatting range before the helper. */
    int64_t integer;
    if (fabs(n) < 1e16 && FLOAT_TO_INT_EXACT(n, int64_t, &integer)) {
        snprintf(buf, nbuf, "%lld.0", (long long)integer);
        return;
    }

    /* The first decimal precision that round-trips is the shortest. The
     * correctly-rounded %e candidate is closest, with decimal half-even
     * ties. At a binary power of two the rounding interval is asymmetric:
     * its closest decimal can fail while the adjacent decimal succeeds
     * (2^-24 needs 5.960464477539063e-08). Check the neighbors too. */
    double magnitude = fabs(n);
    uint64_t significand = 0;
    int scale = 0;
    /* Existence of a round-tripping decimal is monotone in precision:
     * appending a zero preserves that decimal at the next precision.
     * Most binary64 values need 16 or 17 digits; try 15 first, then 16/17.
     * If 15 works, test 1 and binary-search the remaining smaller range. */
    int low = 1, high = 17, precision = 15;
    while (low <= high) {
        char rounded[32];
        snprintf(rounded, sizeof rounded, "%.*e", precision - 1, magnitude);
        uint64_t nearest = 0;
        const char *p = rounded;
        while (*p != 'e' && *p != 'E') {
            /* Ignore the locale's decimal separator. Candidate text below
             * has an integer significand, so strtod needs no separator. */
            if (*p >= '0' && *p <= '9') nearest = nearest * 10 + EIGS_NARROW(unsigned, *p - '0');
            p++;
        }
        p++;
        int exponent_negative = *p == '-';
        if (*p == '+' || *p == '-') p++;
        int exponent = 0;
        while (*p >= '0' && *p <= '9') exponent = exponent * 10 + (*p++ - '0');
        if (exponent_negative) exponent = -exponent;
        int rounded_scale = exponent - precision + 1;
        uint64_t minimum = 1;
        for (int i = 1; i < precision; i++) minimum *= 10;
        int found = 0;
        for (int neighbor = 0; neighbor < 3; neighbor++) {
            uint64_t candidate = neighbor == 0 ? nearest :
                                 neighbor == 1 ? nearest - 1 : nearest + 1;
            int candidate_scale = rounded_scale;
            /* The predecessor of 1.00eE is 9.99e(E-1), where the decimal
             * grid is ten times finer. Keep the actual p-digit neighbor. */
            if (neighbor == 1 && nearest == minimum) {
                candidate = nearest * 10 - 1;
                candidate_scale--;
            }
            if (candidate == 0) continue;
            /* uint64 digits + e + signed int32 exponent + NUL: at most 33. */
            char decimal[40];
            snprintf(decimal, sizeof decimal, "%llue%+d",
                     (unsigned long long)candidate, candidate_scale);
            if (strtod(decimal, NULL) == magnitude) {
                significand = candidate;
                scale = candidate_scale;
                found = 1;
                break;
            }
        }
        if (found) {
            high = precision - 1;
            precision = precision == 15 ? 1 : (low + high) / 2;
        } else {
            low = precision + 1;
            precision = precision >= 15 ? precision + 1 : (low + high) / 2;
        }
    }

    while (significand % 10 == 0) { significand /= 10; scale++; }
    char digits[24], text[32];
    snprintf(digits, sizeof digits, "%llu", (unsigned long long)significand);
    int count = EIGS_NARROW(int, strlen(digits));
    int exponent = scale + count - 1;
    int len = 0;
    if (neg) text[len++] = '-';
    if (exponent >= -4 && exponent < 16) {
        int point = exponent + 1;
        if (point <= 0) {
            text[len++] = '0';
            text[len++] = '.';
            for (int i = 0; i < -point; i++) text[len++] = '0';
            for (int i = 0; i < count; i++) text[len++] = digits[i];
        } else {
            for (int i = 0; i < point || i < count; i++) {
                if (i == point) text[len++] = '.';
                text[len++] = i < count ? digits[i] : '0';
            }
            if (point >= count) { text[len++] = '.'; text[len++] = '0'; }
        }
        text[len] = '\0';
    } else {
        text[len++] = digits[0];
        if (count > 1) {
            text[len++] = '.';
            for (int i = 1; i < count; i++) text[len++] = digits[i];
        }
        snprintf(text + len, sizeof text - EIGS_NARROW(size_t, len), "e%+03d", exponent);
    }
    snprintf(buf, nbuf, "%s", text);
}

char* value_to_string(Value *v) {
    if (!v) return xstrdup("null");
    if (g_vts_depth > 64) return xstrdup("[...]");
    char buf[256];
    switch (v->type) {
        case VAL_NULL: return xstrdup("null");
        case VAL_FLOAT: {
            eigs_num_text(buf, sizeof(buf), VAL_F64_RAW(v));
            return xstrdup(buf);
        }
        case VAL_INT: {     /* #1758 R1.2a: an int prints its exact digits */
            eigs_int_text(buf, sizeof(buf), VAL_I64_RAW(v));
            return xstrdup(buf);
        }
        case VAL_STR: {
            size_t n = val_str_len(v);
            char *copy = xmalloc(n + 1);
            memcpy(copy, v->data.str, n + 1);
            return copy;
        }
        case VAL_LIST: {
            strbuf out;
            strbuf_init(&out);
            strbuf_append_char(&out, '[');
            g_vts_depth++;
            for (int i = 0; i < v->data.list.count; i++) {
                if (i > 0) strbuf_append_n(&out, ", ", 2);
                EIGS_VIEW(item_view);
                Value *item = list_get_view(v, i, &item_view);
                char *s = value_to_string(item);
                if (list_elem_type(v, i) == VAL_STR)
                    eigs_json_escape_bytes(&out, s, val_str_len(item));
                else if (item && item->type == VAL_TEXT_BUILDER && strlen(s) != item->data.text_builder.len)
                    eigs_json_escape_bytes(&out, s, item->data.text_builder.len);
                else
                    strbuf_append(&out, s);
                free(s);
            }
            g_vts_depth--;
            strbuf_append_char(&out, ']');
            return strbuf_finish(&out);
        }
        case VAL_FN: snprintf(buf, sizeof(buf), "<fn %s>", v->data.fn.name); return xstrdup(buf);
        case VAL_DICT: {
            strbuf out;
            eigs_module_ns_sync(v);      /* #1057 whole-dict reader */
            strbuf_init(&out);
            strbuf_append_char(&out, '{');
            g_vts_depth++;
            int first = 1;
            DICT_FOR_EACH(v, i) {
                if (!first) strbuf_append_n(&out, ", ", 2);
                first = 0;
                eigs_json_escape_string(&out, v->data.dict.keys[i]);
                strbuf_append_n(&out, ": ", 2);
                EIGS_VIEW(item_view);
                Value *item = dict_value_get_view(v, i, &item_view);
                char *vs = value_to_string(item);
                if (dict_value_type(v, i) == VAL_STR)
                    eigs_json_escape_bytes(&out, vs, val_str_len(item));
                else if (item && item->type == VAL_TEXT_BUILDER && strlen(vs) != item->data.text_builder.len)
                    eigs_json_escape_bytes(&out, vs, item->data.text_builder.len);
                else
                    strbuf_append(&out, vs);
                free(vs);
            }
            g_vts_depth--;
            strbuf_append_char(&out, '}');
            return strbuf_finish(&out);
        }
        case VAL_BUILTIN: {
            const char *nn = eigs_native_fn_name(v->data.builtin);   /* #1060 */
            if (nn) { snprintf(buf, sizeof(buf), "<fn %s>", nn); return xstrdup(buf); }
            return xstrdup("<builtin>");
        }
        case VAL_BYTES:
            snprintf(buf, sizeof(buf), "<byte_buffer:%d>", v->data.bytes.count);
            return xstrdup(buf);
        case VAL_BUFFER:
            snprintf(buf, sizeof(buf), "<buffer:%d>", v->data.buffer.count);
            return xstrdup(buf);
        case VAL_TEXT_BUILDER:
        {
            size_t len = v->data.text_builder.len;
            char *copy = xmalloc(len + 1);
            memcpy(copy, v->data.text_builder.data ? v->data.text_builder.data : "", len + 1);
            return copy;
        }
        case VAL_WEAK: return xstrdup("<weak>");
        case VAL_BOOL: return xstrdup(v->data.boolean ? "true" : "false");
    }
    return xstrdup("?");
}

/* ================================================================
 * ENVIRONMENT
 * ================================================================ */

/* Keyed with the process key (#3112): a module namespace write, a
 * name compiled by `eval` and every other runtime string that becomes an
 * environment name lands here, so an unseeded hash let colliding keys turn
 * each insert into a linear probe. Precomputed hashes (constant pool,
 * AST, parameters, AOT inline caches) live only inside this process, and the
 * key is fixed before the first one is taken. Never zero (the empty-slot
 * sentinel and "not computed" marker). */
uint32_t env_hash_name(const char *name) {
    return bucket_hash(name, live_key());
}

/* The same keyed hash over an explicit length, for byte strings that may hold
 * NUL (constant-pool strings). */
uint32_t eigs_hash_bytes(const char *p, size_t n) {
    const uint64_t *key = live_key();
    uint64_t a = key[0] ^ UINT64_C(0x736f6d6570736575);
    uint64_t b = key[1] ^ UINT64_C(0x646f72616e646f6d);
    uint64_t c = key[0] ^ UINT64_C(0x6c7967656e657261);
    uint64_t d = key[1] ^ UINT64_C(0x7465646279746573);
    uint64_t word = 0;
    size_t i = 0;
    for (; i < n; i++) {
        word |= (uint64_t)eigs_char_byte(p[i]) << (8 * (i & 7));
        if ((i & 7) == 7) {
            d ^= word; sip_round(&a, &b, &c, &d); a ^= word;
            word = 0;
        }
    }
    word |= (uint64_t)n << 56;
    d ^= word; sip_round(&a, &b, &c, &d); a ^= word;
    c ^= 0xff;
    for (int r = 0; r < 3; r++) sip_round(&a, &b, &c, &d);
    uint32_t h = EIGS_NARROW(uint32_t, (a ^ b ^ c ^ d) & UINT32_MAX);
    return h ? h : 1;
}

uint32_t env_name_hash(const char *name) {
    return env_hash_name(name);
}

static void env_hash_init(EnvHash *ht, int cap, const uint64_t *key) {
    ht->mask = cap - 1;
    ht->hashes = xmalloc_array(cap + (key ? 4 : 0), sizeof(uint32_t));
    if (key) memcpy(ht->hashes + cap, key, sizeof process_key);
    ht->indices     = xmalloc_array(cap, sizeof(int));
    ht->generations = xcalloc(cap, sizeof(uint32_t));  /* zero => empty (current gen starts at 1) */
    ht->generation  = 1;
    for (int i = 0; i < cap; i++) ht->indices[i] = -1;
}

void env_hash_insert(EnvHash *ht, uint32_t h, int idx) {
    int slot = h & ht->mask;
    uint32_t gen = ht->generation;
    while (ht->generations[slot] == gen) {
        slot = (slot + 1) & ht->mask;
    }
    ht->hashes[slot] = h;
    ht->indices[slot] = idx;
    ht->generations[slot] = gen;
}

static void env_hash_rebuild(EnvHash *ht, char **names, int count, int is_dict) {
    /* Environment growth and dictionary compaction both need room for
     * the live entries. A compaction may shrink the index substantially. */
    int new_cap = ENV_HASH_INIT_CAP;
    while (new_cap < count * 2) new_cap *= 2;
    uint64_t key[2];
    if (is_dict) memcpy(key, bucket_key(ht), sizeof key);
    free(ht->hashes);
    free(ht->indices);
    free(ht->generations);
    env_hash_init(ht, new_cap, is_dict ? key : NULL);
    for (int i = 0; i < count; i++) {
        /* Skip slot-only entries (names[i] == NULL). Function envs interleave
         * compiler-assigned local slots (addressed by index, never in the
         * hash) with later SET_NAME_LOCAL appends (named, in the hash). The
         * rebuild must reinsert only the named entries — feeding env_hash_name
         * a NULL pointer crashes in strlen. */
        if (names[i]) env_hash_insert(ht, is_dict ? bucket_hash(names[i], key) : env_hash_name(names[i]), i);
    }
}

/* Lookup name in hash table. Returns index into names/values or -1.
 * Slot is "occupied" iff its generation matches the table's current gen.
 *
 * Fast path: when both the lookup name and stored name come from the
 * intern pool (env_intern_name), they're pointer-equal on match — no
 * strcmp needed. Dynamic probes and keys from different intern pools
 * still require byte equality. */
static int env_hash_find(const EnvHash *ht, const char *name, uint32_t h, char **names) {
    if (!ht->generations) return -1;
    int slot = h & ht->mask;
    uint32_t gen = ht->generation;
    while (ht->generations[slot] == gen) {
        if (ht->hashes[slot] == h) {
            const char *stored = names[ht->indices[slot]];
            if (stored == name || strcmp(stored, name) == 0)
                return ht->indices[slot];
        }
        slot = (slot + 1) & ht->mask;
    }
    return -1;
}

/* Knuth backward-shift deletion for a linear-probing table.  Closing the
 * probe-chain hole avoids tombstones (and their eventual full-table rebuild)
 * while moving only the entries whose probe sequence crosses that hole. */
static int env_hash_remove(EnvHash *ht, const char *name, uint32_t h, char **names) {
    if (!ht->generations) return -1;
    int slot = h & ht->mask;
    uint32_t gen = ht->generation;
    while (ht->generations[slot] == gen) {
        int idx = ht->indices[slot];
        if (ht->hashes[slot] == h &&
            (names[idx] == name || strcmp(names[idx], name) == 0)) {
            int removed = idx;
            int hole = slot;
            int next = (hole + 1) & ht->mask;
            while (ht->generations[next] == gen) {
                int home = ht->hashes[next] & ht->mask;
                if (((next - home) & ht->mask) > ((hole - home) & ht->mask)) {
                    ht->hashes[hole] = ht->hashes[next];
                    ht->indices[hole] = ht->indices[next];
                    ht->generations[hole] = gen;
                    hole = next;
                }
                next = (next + 1) & ht->mask;
            }
            ht->generations[hole] = 0;
            ht->indices[hole] = -1;
            return removed;
        }
        slot = (slot + 1) & ht->mask;
    }
    return -1;
}

/* ---- #607: module-env concurrency guard ----
 * Module-level code (main thread) is the only runtime creator of new
 * bindings in the module env (parent == NULL — post-#373 a worker fn's
 * bare assignment creates a fn-local); spawned workers read the module
 * env on every global name resolution (under MT the inline caches never
 * populate for worker frames per #297, so every worker global lookup
 * walks the chain). Unsynchronized, a grow (names/values/assign_counts
 * realloc) or hash rebuild frees arrays a concurrent worker walk is
 * still reading — a real use-after-free class, TSan-visible.
 *
 * The guard, all gated on g_vm_multithreaded so single-threaded programs
 * pay only predicted-false branches:
 *   - g_module_env_lock serializes module-env structural mutation
 *     against the module-env hop of every chain walker;
 *   - grown-out arrays are RETIRED on the env (freed only when the env
 *     is parked/destroyed), so a reader still holding an old array
 *     pointer can never touch freed memory (total waste is bounded by
 *     geometric doubling: < 2x the final array size);
 *   - the names/values/assign_counts pointers are published with release
 *     stores.
 * #1171 widened this from the arrays to the BINDING: two threads on the
 * SAME slot (one rebinding, one reading or calling it) used to be declared
 * out of scope here, and the reader could count and call a value the
 * rebind had just freed. Now a shared env's slot is read and written only
 * inside this hold: env_resolve_chain_ref takes the reader's reference
 * inside it, env_store_slot drops the displaced value and bumps the
 * assign-count inside it, and the state mode check keeps the
 * lock-free inline-cache hits off shared envs while multithreaded. Which
 * value a racing reader sees is still the program's logic race (#1837). */
static pthread_mutex_t g_module_env_lock = PTHREAD_MUTEX_INITIALIZER;

/* Observer folds dispatch on the MT predicate once, then use these raw
 * operations. Calling env_shared_lock/unlock here would retest the predicate
 * on both sides of every single-threaded fold (#1867). */
static inline void env_shared_fold_lock(void) {
    pthread_mutex_lock(&g_module_env_lock);
}
static inline void env_shared_fold_unlock(void) {
    pthread_mutex_unlock(&g_module_env_lock);
}

/* #1161/#1866: ONE definition of "shared env under MT". The old spelling was
 * `e->parent == NULL`, which silently excluded every imported module's
 * namespace env (`env_new(g_global_env)` — parent NOT NULL), i.e. exactly the
 * envs two workers can extend through `M.field is v`. A captured env is also
 * reachable by closures published to workers, so #1866 promotes captured
 * envs to mt_shared at the first spawn (and immediately when captured under
 * MT). The reader's counted reference and the writer's replacement/decref
 * are then serialized exactly as they are for module bindings. The
 * g_vm_multithreaded test stays FIRST and is the whole single-threaded cost:
 * one predicted-false load, exactly as before. */
static inline int env_mt_shared(const Env *e) {
    return __builtin_expect(g_vm_multithreaded, 0) &&
           __atomic_load_n(&e->mt_shared, __ATOMIC_RELAXED);
}
static inline void env_shared_lock(const Env *e) {
    if (env_mt_shared(e)) pthread_mutex_lock(&g_module_env_lock);
}
static inline void env_shared_unlock(const Env *e) {
    if (env_mt_shared(e)) pthread_mutex_unlock(&g_module_env_lock);
}
/* Exported form for readers outside this file that walk g_global_env's
 * names/count (builtin_sandbox_run's snapshot, #1035). */
void env_global_shared_lock(void)   { env_shared_lock(g_global_env); }
void env_global_shared_unlock(void) { env_shared_unlock(g_global_env); }

/* #1161: see Env::mt_shared. Idempotent, and deliberately one-way — an env
 * that has been published to another thread never becomes private again. */
void env_mark_shared(Env *e) {
    if (e) __atomic_store_n(&e->mt_shared, 1, __ATOMIC_RELAXED);
}

/* A closure can publish a previously private environment. Promote the
 * captured set before the first worker starts, while the registry is stable.
 * Cache readers check the state mode themselves, including in live thunks. */
void env_mark_captured_shared(EigsState *st) {
    for (Env *e = st->gc_envs; e; e = e->gc_next)
        __atomic_store_n(&e->mt_shared, 1, __ATOMIC_RELAXED);
}

/* #660: exported for the SIGUSR1 observer dump (vm.c) — the dump's
 * module-scope walk holds the existing #607 module-env lock under MT
 * (no new locking scheme; a no-op single-threaded via the env_mt_shared
 * gate). Only the module env is structurally mutated cross-thread, and
 * only by the main thread; the dump's frame/loop envs are thread-local. */
void env_dump_lock(Env *e)   { env_shared_lock(e); }
void env_dump_unlock(Env *e) { env_shared_unlock(e); }

/* Park a grown-out block on the env; freed at park/destroy time. */
static void env_retire_block(Env *env, void *block) {
    if (!block) return;
    if (env->retired_count >= env->retired_cap) {
        int nc = env->retired_cap ? env->retired_cap * 2 : 8;
        void **nr = realloc(env->retired, nc * sizeof(void *));
        if (!nr) { fprintf(stderr, "Out of memory retiring env block\n"); exit(1); }
        env->retired = nr;
        env->retired_cap = nc;
    }
    env->retired[env->retired_count++] = block;
}

static void env_free_retired(Env *env) {
    for (int i = 0; i < env->retired_count; i++)
        free(env->retired[i]);
    free(env->retired);
    env->retired = NULL;
    env->retired_count = env->retired_cap = 0;
}

/* Grow names/values/assign_counts for a shared env under MT: publish
 * fresh copies (release) and retire the old blocks. Caller holds
 * g_module_env_lock. */
static void env_grow_retire(Env *env, int new_cap) {
    size_t nsz = EIGS_NARROW(size_t, new_cap) * sizeof(char *);
    size_t vsz = EIGS_NARROW(size_t, new_cap) * sizeof(EigsSlot);
    char **nn = xmalloc(nsz);
    EigsSlot *nv = xmalloc(vsz);
    memcpy(nn, env->names, env->count * sizeof(char *));
    memcpy(nv, env->values, env->count * sizeof(EigsSlot));
    int *na = NULL;
    if (env->assign_counts) {
        na = xmalloc(EIGS_NARROW(size_t, new_cap) * sizeof(int));
        memcpy(na, env->assign_counts, env->count * sizeof(int));
    }
    env_retire_block(env, env->names);
    env_retire_block(env, env->values);
    env_retire_block(env, env->assign_counts);
    __atomic_store_n(&env->names, nn, __ATOMIC_RELEASE);
    __atomic_store_n(&env->values, nv, __ATOMIC_RELEASE);
    __atomic_store_n(&env->assign_counts, na, __ATOMIC_RELEASE);
    env->capacity = new_cap;
}

/* #694: grow the observer-slot array to cover binding `idx`.
 *
 * Single-threaded (and for every thread-local frame/loop env) this stays the
 * plain realloc it always was. On a SHARED module env under MT it mirrors the
 * #607 discipline exactly, because the hazard is identical: worker threads
 * read a chain-resolved module env's obs array with no lock held (report of /
 * when is on a module binding), while the main thread first-observes a new
 * module binding and grows it. A realloc there frees the block a worker is
 * still walking — the same use-after-free class #607 fixed for
 * names/values/assign_counts, and the reason this one survived is that module
 * obs grows only on the FIRST observation of a binding, so the window is
 * narrow enough never to have been hit in practice.
 *
 * So: copy into a fresh block, RETIRE the old one until park/destroy,
 * publish the pointer with a
 * release store, and only then publish the wider cap — see env_obs_slot for
 * why that store order is load-bearing. */
static int observer_obs_grow(Env *e, int idx) {
    int limited = 0, collected = 0;
    if (idx < 0 || idx > INT_MAX - 8) goto too_large;
    int ncap = idx + 8;
    size_t nsz = safe_size_mul(EIGS_NARROW(size_t, ncap), sizeof(ObserverSlot));
    if (nsz == SIZE_MAX) goto too_large;
retry:
    if (!env_mt_shared(e)) {
        size_t osz = EIGS_NARROW(size_t, e->obs_cap) * sizeof(ObserverSlot);
        ObserverSlot *no = eigs_try_resize_ex(e->obs, nsz, &limited);
        if (!no) goto refused;
        memset((char *)no + osz, 0, nsz - osz);
        e->obs = no;
        e->obs_cap = ncap;
        return 1;
    }
    pthread_mutex_lock(&g_module_env_lock);
    if (idx >= e->obs_cap) {              /* re-check: another grow may have won */
        /* #3242: dense first observations used to retire a full copy every
         * eight slots. After a jump of at least 2x (including first use),
         * take one minimal growth in case only two high indices are used.
         * Otherwise double. With room for this policy, every two grows at
         * least double capacity, bounding all headers by 4x the live array. */
        int old = e->obs_cap;
        size_t osz = EIGS_NARROW(size_t, old) * sizeof(ObserverSlot);
        int nearby = ncap - old < old;
        ObserverSlot *no = NULL;
        /* The allocator allows recovery room above the ordinary heap
         * limit. Avoid asking for slack that would use that room. */
        if (nearby && e->obs_grow_geometric && old <= INT_MAX / 2 &&
            osz <= SIZE_MAX / 2 && !eigs_heap_exceeds_ex(osz * 2, 0)) {
            no = eigs_try_resize(NULL, osz * 2);
            if (no) {
                ncap = old * 2;
                nsz = osz * 2;
            }
        }
        /* Speculative slack must never prevent a smaller allocation. */
        if (!no) no = eigs_try_resize_ex(NULL, nsz, &limited);
        if (!no) {
            pthread_mutex_unlock(&g_module_env_lock);
            goto refused;
        }
        if (e->obs) memcpy(no, e->obs, osz);
        memset((char *)no + osz, 0, nsz - osz);
        env_retire_block(e, e->obs);
        e->obs_grow_geometric = EIGS_NARROW(unsigned char, nearby);
        __atomic_store_n(&e->obs, no, __ATOMIC_RELEASE);
        __atomic_store_n(&e->obs_cap, ncap, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_module_env_lock);
    return 1;

refused:
    if (!limited) x_oom(nsz);
    if (!collected) {
        /* Reclaim outside the module lock. Retry the actual reservation:
         * a private resize pays the delta, a shared copy its entire size.
         * Another writer may already have grown the shared table. */
        collected = 1;
        (void)vm_heap_exceeds_after_collect(0, 1);
        goto retry;
    }
    vm_heap_refused();
    return 0;

too_large:
    if (!g_has_error) rt_error(EK_LIMIT, 0, "observer table too large");
    return 0;
}

/* Hash rebuild for a shared env under MT: same sizing as
 * env_hash_rebuild, but the old bucket arrays are retired, not freed —
 * belt-and-suspenders (probes are lock-serialized, but a freed bucket
 * array must be impossible even for a future unlocked probe). Caller
 * holds g_module_env_lock. */
static void env_hash_rebuild_retire(Env *env) {
    EnvHash *ht = &env->hash;
    uint32_t *old_hashes = ht->hashes;
    int      *old_indices = ht->indices;
    uint32_t *old_gens = ht->generations;
    int new_cap = ENV_HASH_INIT_CAP;
    while (new_cap < env->count * 2) new_cap *= 2;
    env_hash_init(ht, new_cap, NULL);
    for (int i = 0; i < env->count; i++)
        if (env->names[i]) env_hash_insert(ht, env_hash_name(env->names[i]), i);
    env_retire_block(env, old_hashes);
    env_retire_block(env, old_indices);
    env_retire_block(env, old_gens);
}

/* The entry for a name in table *t or one around it, which *t then is. */
static EnvNameIntern *env_intern_find(EnvInternTable **t, const char *name, uint32_t h) {
    for (; *t; *t = (*t)->outer)
        for (EnvNameIntern *it = (*t)->buckets[h & (*t)->mask]; it; it = it->next)
            if (it->hash == h && strcmp(it->name, name) == 0) return it;
    return NULL;
}

struct EnvInternValueOwner {
    Value *value;
    EnvNameIntern *names;
    struct EnvInternValueOwner *next;
};

static EnvInternValueOwner *env_intern_owner_find(Value *value) {
    for (EnvInternValueOwner *it = g_sandbox_intern_owners; it; it = it->next)
        if (it->value == value) return it;
    return NULL;
}

static void env_intern_owner_add(Value *value, EnvNameIntern *name) {
    pthread_mutex_lock(&eigs_current->state->intern_owner_lock);
    EnvInternValueOwner *owner = env_intern_owner_find(value);
    if (!owner) {
        owner = xcalloc(1, sizeof(*owner));
        owner->value = value;
        owner->next = g_sandbox_intern_owners;
        g_sandbox_intern_owners = owner;
    }
    name->owner_next = owner->names;
    owner->names = name;
    value->intern_private = 1;
    pthread_mutex_unlock(&eigs_current->state->intern_owner_lock);
}

static void env_intern_scope_remove(char *name) {
    EnvNameIntern *drop = NULL;
    pthread_mutex_lock(&eigs_current->state->intern_owner_lock);
    for (EnvInternValueOwner *owner = g_sandbox_intern_owners; owner; owner = owner->next) {
        for (EnvNameIntern **link = &owner->names; *link; link = &(*link)->owner_next) {
            if ((*link)->name == name) {
                drop = *link; *link = drop->owner_next; break;
            }
        }
        if (drop) break;
    }
    pthread_mutex_unlock(&eigs_current->state->intern_owner_lock);
    free(drop);
}

size_t env_intern_debug_count(const char *prefix) {
    size_t count = 0;
    for (uint32_t i = 0; i <= eigs_current->intern_tbl->mask; i++)
        for (EnvNameIntern *it = g_env_name_interns[i]; it; it = it->next)
            if (!prefix || strncmp(it->name, prefix, strlen(prefix)) == 0) count++;
    pthread_mutex_lock(&eigs_current->state->intern_owner_lock);
    for (EnvInternValueOwner *o = g_sandbox_intern_owners; o; o = o->next)
        for (EnvNameIntern *it = o->names; it; it = it->owner_next)
            if (!prefix || strncmp(it->name, prefix, strlen(prefix)) == 0) count++;
    pthread_mutex_unlock(&eigs_current->state->intern_owner_lock);
    if (!prefix) {
        pthread_mutex_lock(&g_shared_key_mutex);
        count += g_shared_key_intern_count;
        pthread_mutex_unlock(&g_shared_key_mutex);
    }
    return count;
}

/* The key of a dictionary that a sandbox run adds to. If the thread's own names
 * have it, they are shared. Else the dictionary owns a copy, which goes with it
 * (free_value): a run can make any number of keys, and a dictionary that holds
 * the run's table, as in the result, would keep all names of the run. */
static char *env_intern_scope_key(Value *dict, const char *key) {
    uint32_t h = env_hash_name(key);
    EnvInternTable *t = env_intern_own_table();
    EnvNameIntern *it = env_intern_find(&t, key, h);
    if (it) {
        intern_ref_add(&dict->data.dict.intern_refs, t);
        return it->name;
    }
    it = env_name_new(key, h);
    env_intern_owner_add(dict, it);
    return it->name;
}

static void env_intern_private_owner_free(EnvInternValueOwner *owner) {
    EnvNameIntern *name = owner->names;
    while (name) {
        EnvNameIntern *next = name->owner_next;
        free(name); name = next;
    }
    free(owner);
}

void env_intern_release_value(Value *value) {
    if (!value || value->type != VAL_DICT || !value->intern_private ||
        !eigs_current) return;
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->intern_owner_lock);
    EnvInternValueOwner **link = &st->sandbox_intern_owners;
    while (*link && (*link)->value != value) link = &(*link)->next;
    EnvInternValueOwner *owner = *link;
    if (owner) *link = owner->next;
    value->intern_private = 0;
    pthread_mutex_unlock(&st->intern_owner_lock);
    if (owner) env_intern_private_owner_free(owner);
}

void env_intern_release_all_values(EigsState *st) {
    /* Shutdown fallback after Values have ceased borrowing these names.
     * Detach the registry under its lock; destruction never holds the lock. */
    pthread_mutex_lock(&st->intern_owner_lock);
    EnvInternValueOwner *owner = st->sandbox_intern_owners;
    st->sandbox_intern_owners = NULL;
    pthread_mutex_unlock(&st->intern_owner_lock);
    while (owner) {
        EnvInternValueOwner *next = owner->next;
        env_intern_private_owner_free(owner); owner = next;
    }
}

static char *env_intern_name_in(EnvInternTable **t, const char *name, uint32_t h) {
    EnvInternTable *first = *t;
    EnvNameIntern *it = env_intern_find(t, name, h);
    if (!it) {
        it = env_name_new(name, h);
        env_intern_add(first, it);
        *t = first;
    }
    return it->name;
}

char *env_intern_name(const char *name) {
    EnvInternTable *t = eigs_current->intern_tbl;
    return env_intern_name_in(&t, name, env_hash_name(name));
}

const char *env_interned(const char *name) {
    EnvInternTable *t = eigs_current->intern_tbl;
    EnvNameIntern *it = env_intern_find(&t, name, env_hash_name(name));
    return it ? it->name : name;
}

/* #1674 round 2: ONE process-wide monotonic env-birth counter. Every fresh
 * (xcalloc) env seeds its binding_version from a relaxed-atomic increment of
 * this; env_decref's free path raises it (atomic max) past a dying env's final
 * binding_version before the struct can be reused. A reborn env at a reused
 * address therefore always carries a STRICTLY GREATER binding_version than any
 * inline cache (EnvIC / g_loop_iter_cache) cached against the prior occupant,
 * so the cache misses on address reuse instead of firing on a version
 * collision. uint64: at this box's measured ~715k env births/s, 2^64 is
 * ~800,000 years away — the uint32-wrap residual
 * round 1 accepted is gone. RELAXED ordering is justified at the two use sites;
 * the allocator's free→reuse edge supplies the happens-before. */
static uint64_t g_env_version_global = 0;

/* Test seam (#1674 round 2): raise the counter to at least `v`, atomically,
 * never lowering it. Lets a test start env births near the old 2^32 boundary
 * (EIGS_ENV_VERSION_SEED, read once at thread attach) and show the version
 * check stays correct across it. Harmless if never called. */
void env_version_seed_floor(uint64_t v) {
    uint64_t cur = __atomic_load_n(&g_env_version_global, __ATOMIC_RELAXED);
    while (v > cur) {
        if (__atomic_compare_exchange_n(&g_env_version_global, &cur, v,
                                        0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            break;   /* cur reloaded with the current value on CAS failure */
    }
}

Env* env_new(Env *parent) {
    Env *e = xcalloc(1, sizeof(Env));
    e->capacity = ENV_INIT_CAP;
    e->names  = xcalloc(ENV_INIT_CAP, sizeof(char *));
    e->values = xcalloc(ENV_INIT_CAP, sizeof(EigsSlot));
    e->assign_counts = xcalloc(ENV_INIT_CAP, sizeof(int));
    env_hash_init(&e->hash, ENV_HASH_INIT_CAP, NULL);
    /* #1674: a fresh xcalloc may land on a just-free()d env's address.
     * calloc zeroes binding_version to 0, so without this it would climb
     * 0,1,2,… through exactly the small values an inline cache (and
     * g_loop_iter_cache) cached against the prior occupant — the stale
     * read that Env address recycling exposed (#1661 family). Seed from the
     * process-wide monotonic env counter, which env_decref's free path
     * carries up past every freed env's final binding_version: so this
     * seed is STRICTLY GREATER than any version this address ever held,
     * and the env only climbs further from here. The IC/version checks
     * therefore MISS on address reuse and fall to the correct chain walk.
     * A persisted loop env is xcalloc'd once and keeps climbing from its
     * seed, so its hot IC survives across iterations. Every general Env
     * takes this fresh-allocation path; call-env recycling is separate.
     *
     * Round 2 (#1674): the counter is ONE process-wide uint64 advanced with
     * a relaxed atomic add (not a per-thread uint32). This removes two
     * round-1 residuals: uint32 wrap at ~2^32 births (the ABA could reopen
     * after the counter wrapped back through the cached low values) and the
     * cross-thread case where two per-thread counters minted equal versions
     * for an address aliased across threads. RELAXED is sufficient: the
     * only consumer that must observe this seed is a LATER env born at the
     * same address, and address handoff (free on one thread → malloc reuse
     * on any thread) carries the allocator's own release/acquire edge, so
     * everything sequenced before the freeing env_decref — including its
     * high-water store below — happens-before this add_fetch. */
    e->binding_version =
        __atomic_add_fetch(&g_env_version_global, 1, __ATOMIC_RELAXED);
    e->parent = parent;
    if (parent) env_incref(parent);   /* the parent link is an owned ref */
    e->captured = 0;
    e->is_loop_env = 0;
    /* #1161: same reason as is_loop_env — a recycled env must not inherit the
     * previous occupant's shared flag, and a sealed ROOT env is shared by
     * construction (it is the module/global scope every worker resolves
     * through). A module namespace is marked later, at eigs_module_ns_attach. */
    e->module_name = NULL;
    e->mt_shared = (parent == NULL);
    e->env_refcount = 1;              /* creator's ref (frame or C caller) */
    return e;
}

void env_incref(Env *env) {
    if (!env) return;
    if (__builtin_expect(g_vm_multithreaded, 0))
        __atomic_add_fetch(&env->env_refcount, 1, __ATOMIC_RELAXED);
    else
        env->env_refcount++;
}

int env_has_local_unlocked(const Env *env, const char *name) {
    return env_hash_find(&env->hash, name, env_hash_name(name), env->names) >= 0;
}

/* Host builtin registration counts as the first assignment for 'when is'.
 * Materialize that count only when a shadow is created. The shared lock
 * covers both tables. Modules start their own binding history at one. */
static int env_initial_assignments(Env *env, const char *name, uint32_t h) {
    if (env->parent && env == g_global_env && env->parent == g_builtin_env &&
        env_hash_find(&env->parent->hash, name, h, env->parent->names) >= 0)
        return 2;
    return 1;
}

void env_set_hashed(Env *env, const char *name, uint32_t h, Value *val) {
    if (h == 0) h = env_hash_name(name);
    Env *e = env;
    while (e) {
        env_shared_lock(e);   /* #607: module hop vs main-thread binding creation */
        int idx = env_hash_find(&e->hash, name, h, e->names);
        if (idx >= 0) {
            val_incref(val);
            EigsSlot new_s = slot_from_value(val);
            slot_decref(e->values[idx]);
            e->values[idx] = new_s;
            if (__builtin_expect(g_vm_multithreaded, 0)) e->binding_version++;
            if (e->assign_counts)
                e->assign_counts[idx]++;
            env_shared_unlock(e);
            return;
        }
        env_shared_unlock(e);
        e = e->parent;
    }
    env_set_local_hashed(env, name, h, val);
}

void env_set(Env *env, const char *name, Value *val) {
    env_set_hashed(env, name, env_hash_name(name), val);
}

/* The scopes of builtins, globals and modules, where the host can add names at
 * any time, also while it runs for a sandbox run. */
static int env_outlives_runs(const Env *env) {
    return g_builtin_env && (env == g_builtin_env || env->parent == g_builtin_env);
}

void env_set_local_hashed(Env *env, const char *name, uint32_t h, Value *val) {
    if (h == 0) h = env_hash_name(name);
    env_shared_lock(env);   /* #607: vs concurrent worker chain walks */
    int idx = env_hash_find(&env->hash, name, h, env->names);
    if (idx >= 0) {
        val_incref(val);
        EigsSlot new_s = slot_from_value(val);
        slot_decref(env->values[idx]);
        env->values[idx] = new_s;
        if (__builtin_expect(g_vm_multithreaded, 0)) env->binding_version++;
        if (env->assign_counts)
            env->assign_counts[idx]++;
        env_shared_unlock(env);
        return;
    }
    if (env->count >= env->capacity) {
        int new_cap = env->capacity * 2;
        size_t nsz = new_cap * sizeof(char *);
        size_t vsz = new_cap * sizeof(EigsSlot);
        if (env_mt_shared(env)) {
            env_grow_retire(env, new_cap);   /* #607: publish + retire */
        } else {
            env->names  = xrealloc(env->names, nsz);
            env->values = xrealloc(env->values, vsz);
            env->assign_counts = xrealloc(env->assign_counts, new_cap * sizeof(int));
        }
        env->capacity = new_cap;
    }
    /* #1141, the module-namespace half. `M.k is v` inside a worker routes
     * dict_set_hashed -> here, creating a BINDING in the module env — a
     * sealed root that outlives every worker. The dict key is already
     * re-homed at the insert below in dict_set_hashed_raw, but the binding's
     * NAME was still interned in the writing thread's table, so the next
     * `keys of M` walked e->names[] into freed memory (executed under ASan:
     * heap-use-after-free in module_ns_public <- eigs_module_ns_sync <-
     * builtin_keys, freed by T1 in env_intern_table_unref).
     *
     * The gate is g_vm_multithreaded, NOT env_mt_shared(). That was the first
     * spelling and it was wrong, measured: env_mt_shared() is
     * `multithreaded && parent == NULL`, and a module env is
     * `env_new(g_global_env)` — it has a parent, so the guard was false on
     * exactly the env this fixes and the ASan trace above reproduced
     * unchanged. (That also says #607's module-env LOCK does not cover a
     * module NAMESPACE env either; separate pre-existing question, filed with
     * the repro, not fixed here.) This function is not a VM hot path — the
     * interpreter's SET_NAME paths use env_set_local_pre_interned_slot with
     * chunk-owned names — so gating on the process-wide flag costs a
     * predicted-false test per call and nothing single-threaded.
     *
     * shared_intern_key takes only its own mutex and reaches nothing that can
     * take an env lock (strcmp / env_hash_name / xcalloc / xstrdup), so
     * calling it inside env_shared_lock (held when env IS a sealed root)
     * cannot cycle — the trap the #1035 deadlock came from. */
    EnvInternTable *t = env_outlives_runs(env) ? env_intern_own_table() : eigs_current->intern_tbl;
    env->names[env->count] = __builtin_expect(g_vm_multithreaded, 0)
                             ? (char *)shared_intern_key(name)
                             : env_intern_name_in(&t, name, env_hash_name(name));
    if (!g_vm_multithreaded)
        env_retain_intern_table(env, t);
    val_incref(val);
    env->values[env->count] = slot_from_value(val);
    if (env->assign_counts)
        env->assign_counts[env->count] = env_initial_assignments(env, name, h);
    env->count++;
    env->binding_version++;

    /* Insert into hash; rebuild if load factor > 70% */
    if (env->count * 10 > (env->hash.mask + 1) * 7) {
        if (env_mt_shared(env)) env_hash_rebuild_retire(env);   /* #607 */
        else env_hash_rebuild(&env->hash, env->names, env->count, 0);
    } else
        env_hash_insert(&env->hash, h, env->count - 1);
    env_shared_unlock(env);
}

/* ---- Slot-flavored env helpers (Phase B-5 hot path) ----
 * env borrows the input slot and slot_incref's internally to take a ref.
 */
/* A worker can publish a foreign value into a previously cached slot.
 * Bump the version during MT so the first post-join load checks its owner. */
/* A REBIND: the store and its `when is` assign-count bump, in ONE hold.
 * #1171: every caller used to bump the count after this returned, outside
 * the hold, so two threads rebinding one shared-root name raced on the count
 * (TSan, vm.c SET_NAME vs SET_NAME). The displaced value's reference is
 * dropped inside the hold, which is what lets a reader that takes its
 * reference inside the same hold (env_resolve_chain_ref) never count a value
 * this store has already freed. */
void env_store_slot(Env *env, int idx, EigsSlot s) {
    env_shared_lock(env);   /* #607: a concurrent module-env grow would
                             * republish `values`; storing into the retired
                             * copy would silently lose this update. */
    slot_incref(s);
    slot_decref(env->values[idx]);
    env->values[idx] = s;
    if (__builtin_expect(g_vm_multithreaded, 0)) env->binding_version++;
    if (env->assign_counts)
        env->assign_counts[idx]++;
    env_shared_unlock(env);
}

void env_set_hashed_slot(Env *env, const char *name, uint32_t h, EigsSlot s) {
    if (h == 0) h = env_hash_name(name);
    Env *e = env;
    while (e) {
        env_shared_lock(e);   /* #607: module hop vs main-thread binding creation */
        int idx = env_hash_find(&e->hash, name, h, e->names);
        env_shared_unlock(e); /* env_store_slot re-locks; mutex is non-recursive */
        if (idx >= 0) {
            env_store_slot(e, idx, s);   /* bumps assign_counts in its hold */
            return;
        }
        e = e->parent;
    }
    env_set_local_hashed_slot(env, name, h, s);
}

/* Core local-set implementation: caller has already interned `name`. */
void env_set_local_pre_interned_slot(Env *env, const char *interned,
                                      EnvInternTable *owner,
                                     uint32_t h, EigsSlot s) {
    /* #1144: the probe MUST be inside the hold. Its old comment — "single
     * writer (module code runs on the main thread only), so the unlocked
     * probe cannot go stale between probe and insert" — was the #607
     * assumption this issue falsifies: `load_file`/`import` inside a worker
     * runs MODULE-LEVEL code on a spawned thread, so two workers loading the
     * same module both probe-miss and both insert the same name, and the
     * unlocked probe itself walks hash/names arrays a sibling is
     * republishing. Probe and insert are now one hold. The found path still
     * stores in a SECOND hold (env_store_slot takes the same non-recursive
     * mutex): a hit index is stable — entries are appended, never moved or
     * removed, while the env is live. */
    env_shared_lock(env);
    int idx = env_hash_find(&env->hash, interned, h, env->names);
    if (idx >= 0) {
        env_shared_unlock(env);
        env_store_slot(env, idx, s);   /* bumps assign_counts in its hold */
        return;
    }
    if (env->count >= env->capacity) {
        int new_cap = env->capacity * 2;
        size_t nsz = new_cap * sizeof(char *);
        size_t vsz = new_cap * sizeof(EigsSlot);
        if (env_mt_shared(env)) {
            env_grow_retire(env, new_cap);   /* #607: publish + retire */
        } else {
            env->names = xrealloc(env->names, nsz);
            env->values = xrealloc(env->values, vsz);
            env->assign_counts = xrealloc(env->assign_counts, new_cap * sizeof(int));
        }
        env->capacity = new_cap;
    }
    /* #1144, the #1141 lifetime half. `interned` came from the WRITING
     * thread's intern table (chunk->const_interns / env_intern_name), and
     * under #1144 the writing thread can be a spawned WORKER running
     * module-level code through load_file/import — so the binding it creates
     * in the shared root env outlives the table its NAME lives in.
     * `env_intern_table_unref` frees that table at eigs_thread_detach, and
     * the next lookup strcmp'd freed bytes: measured under ASan as
     *   heap-use-after-free READ in strcmp <- env_hash_find <-
     *   env_set_local_pre_interned_slot <- vm_run_ex <- builtin_load_file <-
     *   thread_entry, freed by T2 in env_intern_table_unref,
     * and on the release binary as an intermittent `undefined variable
     * 'mod_b_fn'` for a name the same thread had just defined (plus
     * occasional glibc "malloc(): mismatching next->prev_size").
     * Re-home into the process-global, mutex-guarded, never-freed table
     * exactly as env_set_local_hashed does, on the same g_vm_multithreaded
     * gate (NOT env_mt_shared — see that function's note on why the
     * narrower spelling was measured wrong). */
    env->names[env->count] = __builtin_expect(g_vm_multithreaded, 0)
                             ? (char *)shared_intern_key(interned)
                             : (char *)interned;
    if (!g_vm_multithreaded) {
        if (owner && owner->outer && env_outlives_runs(env)) {
            owner = env_intern_own_table();
            env->names[env->count] = env_intern_name_in(&owner, interned, env_hash_name(interned));
        }
        env_retain_intern_table(env, owner);
    }
    slot_incref(s);
    env->values[env->count] = s;
    if (env->assign_counts)
        env->assign_counts[env->count] = env_initial_assignments(env, interned, h);
    env->count++;
    env->binding_version++;
    if (env->count * 10 > (env->hash.mask + 1) * 7) {
        if (env_mt_shared(env)) env_hash_rebuild_retire(env);   /* #607 */
        else env_hash_rebuild(&env->hash, env->names, env->count, 0);
    } else
        env_hash_insert(&env->hash, h, env->count - 1);
    env_shared_unlock(env);
}

void env_set_local_hashed_slot(Env *env, const char *name, uint32_t h, EigsSlot s) {
    if (h == 0) h = env_hash_name(name);
    EnvInternTable *t = eigs_current->intern_tbl;
    char *interned = env_intern_name_in(&t, name, env_hash_name(name));
    env_set_local_pre_interned_slot(env, interned, t, h, s);
}

/* Bind a parameter into a freshly-created call env. Caller guarantees:
 *   - env was just returned by env_new (count=N with N<param)
 *   - `interned` came from env_intern_name (or VAL_FN.params, now interned)
 *   - the param name does not collide with any earlier param in this env
 *     (compiler rejects duplicate params)
 * Skips env_hash_find. */
void env_bind_fresh_param_slot(Env *env, const char *interned,
                               EnvInternTable *owner,
                               uint32_t h, EigsSlot s) {
    if (env->count >= env->capacity) {
        int new_cap = env->capacity * 2;
        size_t nsz = new_cap * sizeof(char *);
        size_t vsz = new_cap * sizeof(EigsSlot);
        env->names = xrealloc(env->names, nsz);
        env->values = xrealloc(env->values, vsz);
        env->assign_counts = xrealloc(env->assign_counts, new_cap * sizeof(int));
        env->capacity = new_cap;
    }
    env_retain_intern_table(env, owner);
    env->names[env->count] = (char*)interned;
    slot_incref(s);
    env->values[env->count] = s;
    if (env->assign_counts) env->assign_counts[env->count] = 1;
    env->count++;
    env->binding_version++;
    if (env->count * 10 > (env->hash.mask + 1) * 7)
        env_hash_rebuild(&env->hash, env->names, env->count, 0);
    else
        env_hash_insert(&env->hash, h, env->count - 1);
}

/* Walk the env chain for `name`. On hit, returns target env, slot index in
 * that env, and depth (0 = starting env, 1 = parent, ...). On miss, returns
 * NULL. Used by VM IC populate path so we don't re-walk to discover depth.
 * With out_val, also returns the binding's value with a counted reference
 * taken inside the hold that found it (env_resolve_chain_ref, #1171). */
static inline Env *env_resolve_walk(Env *start, const char *name, uint32_t h,
                                    int *out_slot, int *out_depth,
                                    EigsSlot *out_val) {
    if (h == 0) h = env_hash_name(name);
    Env *e = start;
    int depth = 0;
    while (e) {
#ifdef EIGS_TSAN_TEST_SEAM
        int omit_captured_read_hold = getenv("EIGS_TSAN_CAPTURED_ENV_READ_NO_HOLD") &&
            e->parent && __atomic_load_n(&e->captured, __ATOMIC_RELAXED);
        if (!omit_captured_read_hold)
#endif
        env_shared_lock(e);   /* #607: module hop vs main-thread binding
                               * creation (grow/rebuild frees the arrays
                               * this probe walks). */
        int idx = env_hash_find(&e->hash, name, h, e->names);
        if (idx >= 0) {
            if (out_val) {
                EigsSlot s = e->values[idx];
                SLOT_REFUSE_IF_PARKED(s, "env_resolve_chain_ref: an unbound parameter of a recycled call env");
                slot_incref(s);
                *out_val = s;
            }
#ifdef EIGS_TSAN_TEST_SEAM
            if (!omit_captured_read_hold)
#endif
                env_shared_unlock(e);
            if (out_slot)  *out_slot  = idx;
            if (out_depth) *out_depth = depth;
            return e;
        }
#ifdef EIGS_TSAN_TEST_SEAM
        if (!omit_captured_read_hold)
#endif
            env_shared_unlock(e);
        e = e->parent;
        depth++;
    }
    return NULL;
}

Env *env_resolve_chain(Env *start, const char *name, uint32_t h,
                       int *out_slot, int *out_depth) {
    return env_resolve_walk(start, name, h, out_slot, out_depth, NULL);
}

/* #1171: a READ of a binding's value. The reference is taken inside the hold
 * that found the binding, never after it.
 *
 * GET_NAME used to resolve under the hold, release it, and only then load the
 * slot word and incref it. env_store_slot drops the displaced value's
 * reference INSIDE the hold, so a rebind on another thread could free the
 * value between the reader's load and its incref: the reader then counted and
 * CALLED freed memory (#1171's table, tests/loader_mt_userrace.eigs under
 * TSan: 1 of 30 runs crashed on main, 12 of 30 on the Phase 2 branch, a jump
 * into the binary's own mapping). With the incref inside the hold, either the reader
 * counts the old value before the writer's decref (which then leaves it
 * alive) or it loads the new one. That is #1837's rule for bindings: reading
 * or writing a binding never tears or frees under a reader; WHICH value a
 * racing reader gets is the program's logic race.
 *
 * The caller owns *out_val. For an env that is not shared, and whenever the
 * process is single-threaded, the hold is the same predicted-false branch
 * env_resolve_chain pays, and the load + incref are the ones the caller used
 * to do itself. */
Env *env_resolve_chain_ref(Env *start, const char *name, uint32_t h,
                           int *out_slot, int *out_depth, EigsSlot *out_val) {
    Env *target = env_resolve_walk(start, name, h, out_slot, out_depth, out_val);
    if (target && out_val) *out_val = binding_for_reader(*out_val);
    return target;
}

/* Returns a BORROWED slot. The AOT runtime (ouroboros aot_rt.h) reads numbers
 * through it, and an immediate needs no reference. A heap value read here is
 * unprotected once the hold is released: a concurrent rebind may free it. A
 * caller that keeps or calls the value uses env_resolve_chain_ref (#1171). */
EigsSlot env_get_hashed_slot(Env *env, const char *name, uint32_t h, int *found) {
    if (h == 0) h = env_hash_name(name);
    Env *e = env;
    while (e) {
        env_shared_lock(e);   /* #607: find + load under one hold */
        int idx = env_hash_find(&e->hash, name, h, e->names);
        if (idx >= 0) {
            EigsSlot s = e->values[idx];
            env_shared_unlock(e);
            SLOT_REFUSE_IF_PARKED(s, "env_get_hashed_slot: an unbound parameter of a recycled call env");
            if (found) *found = 1;
            return s;
        }
        env_shared_unlock(e);
        e = e->parent;
    }
    if (found) *found = 0;
    return slot_null();
}

/* `when is x`. Every bump site — here, in vm.c, and the JIT's emitted inline
 * SET_NAME sequence — is unconditional behind the NULL check: an assignment
 * made inside an `unobserved:` block is counted (#908). The block suppresses
 * OBSERVATION (entropy/dH), not assignment, and the history's own
 * recorded-assignment counter (trace.c) has never skipped them — it is the
 * ordinal space `<kw> is x when <n>` addresses (#868), so a gate here would
 * put this counter below the largest ordinal that exists. Do not reintroduce
 * one: a performance annotation must not change an answer. */
int env_get_assign_count(Env *env, const char *name, uint32_t h) {
    if (h == 0) h = env_hash_name(name);
    Env *e = env;
    while (e) {
        env_shared_lock(e);   /* #607 */
        int idx = env_hash_find(&e->hash, name, h, e->names);
        if (idx >= 0) {
            int c = e->assign_counts ? e->assign_counts[idx] : 0;
            env_shared_unlock(e);
            return c;
        }
        env_shared_unlock(e);
        e = e->parent;
    }
    return 0;
}

void env_set_local(Env *env, const char *name, Value *val) {
    env_set_local_hashed(env, name, env_hash_name(name), val);
}

/* Adopting setter for registration code. env_set_local increfs the
 * value internally, so passing a freshly made value directly strands
 * its birth ref — every builtin used to sit at refcount 2 with a
 * single owner, unfreeable by any teardown. This consumes the birth
 * ref so the env holds the only reference. */
void env_set_local_owned(Env *env, const char *name, Value *val) {
    env_set_local(env, name, val);
    val_decref(val);
}

/* Unlink an env from the captured-env registry (defined with the cycle
 * collector below). Safe to call on unregistered envs. */
static void gc_unregister_env(Env *env);

static void gc_weak_env_drop(Env *env);

void env_decref(Env *env) {
    if (!env) return;
    int newrc;
    if (__builtin_expect(g_vm_multithreaded, 0))
        newrc = __atomic_sub_fetch(&env->env_refcount, 1, __ATOMIC_ACQ_REL);
    else
        newrc = --env->env_refcount;
    if (newrc > 0) {
        if (!g_vm_multithreaded) gc_weak_env_drop(env);
        return;
    }
    gc_weak_forget(env);
    /* Destructor: drop bindings, drop the parent link's owned ref,
     * and free the struct. */
    gc_unregister_env(env);
    for (int i = 0; i < env->count; i++) {
        slot_decref(env->values[i]);
    }
    Env *parent = env->parent;
    /* #262 Phase-1: drop slot-keyed observer state before freeing the env. */
    observer_slot_reset(env);
    intern_refs_release(&env->intern_refs);
    /* #1674: this struct's address may be handed to a fresh env_new next.
     * Carry the process-wide env-version counter up to at least this env's
     * final binding_version, so the reborn env's seed (add_fetch) is
     * STRICTLY GREATER than every version this address ever held — hence
     * greater than anything an inline cache or g_loop_iter_cache cached
     * against it. Without this high-water step the fresh seed only exceeds
     * the prior occupant's SEED, not its seed+per-binding bumps, leaving a
     * narrow reuse collision; this closes it.
     *
     * Round 2 (#1674): an atomic max (CAS loop), since the counter is now
     * process-wide. Correct under concurrency without a stronger order: the
     * store completes before free() releases the struct's address, and the
     * next occupant can only be minted by a malloc() that reuses that
     * address, which acquires the allocator edge free() released — so this
     * max is visible to that occupant's seeding add_fetch. RELAXED on both
     * ends is therefore enough (the allocator, not g_env_version_global,
     * carries the happens-before for address handoff). */
    {
        uint64_t cur =
            __atomic_load_n(&g_env_version_global, __ATOMIC_RELAXED);
        while (env->binding_version > cur) {
            if (__atomic_compare_exchange_n(&g_env_version_global, &cur,
                    env->binding_version, 0,
                    __ATOMIC_RELAXED, __ATOMIC_RELAXED))
                break;   /* cur reloaded on CAS failure */
        }
    }
    env_free_retired(env);   /* #607 */
    free(env->module_name);
    free(env->names);
    free(env->values);
    free(env->assign_counts);
    free(env->hash.hashes);
    free(env->hash.indices);
    free(env->hash.generations);
    free(env);
    env_decref(parent);   /* after the struct is gone: chains release iteratively */
}

/* Shutdown-only teardown for the global env.
 *
 * Honest refcounts mean closures still hold the env (env_refcount > 0)
 * at process exit, leaking the whole global scope whenever a script
 * defined a function — the fn value lives *in* the env that it captures,
 * a cycle the plain counts can't break. Force the issue: detach the slot
 * array first so reentrant env_decref calls (a dying closure decrementing
 * env_refcount mid-loop) see an empty env, pin env_refcount high so those
 * calls cannot free the struct under us, then decref every binding and
 * free the arrays unconditionally. Only call this when nothing will touch
 * the env again — i.e. immediately before exit, after trace_shutdown has
 * dropped its own value refs. (main.c's normal teardown now uses
 * env_clear + gc_collect_cycles + env_decref instead; this remains for
 * paths that must hard-destroy an env regardless of live references.) */
void env_destroy_final(Env *env) {
    if (env) gc_weak_forget(env);
    if (!env) return;
    gc_unregister_env(env);
    EigsSlot *vals = env->values;
    int count = env->count;
    env->values = NULL;
    env->count = 0;
    env->captured = 1;
    env->env_refcount = 1 << 30;
    for (int i = 0; i < count; i++)
        slot_decref(vals[i]);
    observer_slot_reset(env);   /* #262 Phase-1 */
    intern_refs_release(&env->intern_refs);
    env_free_retired(env);      /* #607 */
    free(vals);
    free(env->module_name);
    free(env->names);
    free(env->assign_counts);
    free(env->hash.hashes);
    free(env->hash.indices);
    free(env->hash.generations);
    free(env);
}

/* ================================================================
 * CLOSURE-CYCLE COLLECTOR  (docs/internals/CLOSURE_CYCLE_GC.md)
 *
 * The env<->fn cycle (an env binding a closure that captures it) keeps
 * both refcounts above zero forever. With env lifetime now an honest
 * refcount — creator/frame, closures, child envs via parent, parked
 * env_cache all counted — cyclic garbage is detectable locally:
 *
 *   1. U := every object reachable from the registered captured envs
 *      through OWNED edges only (env slots, env->parent, fn->closure,
 *      list items, dict values). g_global_env is a stop node: it holds
 *      the creator ref for the whole process lifetime, so it is always
 *      externally rooted and traversing into it would just drag the
 *      entire heap into every collection.
 *   2. internal[n] := number of edges into n from inside U.
 *   3. roots := nodes with refcount > internal — some reference exists
 *      that we did not traverse (VM stack slot, a frame's env ref, a C
 *      caller's ref, the trace tape, a parked env's parent link, ...).
 *      Every such holder owns a counted ref, so it shows up here without
 *      any root-set enumeration.
 *   4. Mark from the roots within U; unmarked nodes are unreachable
 *      cyclic garbage. Pin them, clear their outgoing edges (normal
 *      decrefs), then unpin — each node frees through its ordinary
 *      destructor path.
 *
 * Conservative by construction: if internal counts ever exceed a
 * refcount (an uncounted edge was traversed — accounting bug), the
 * whole collection aborts and the memory leaks instead. Mid-run
 * collection is deferred (not disabled) once spawn() goes multithreaded:
 * cross-thread roots are still counted refs (so nothing would be freed
 * wrongly), and registration continues under the per-state gc_lock, but
 * the collector only runs single-threaded, so worker-created env<->closure
 * cycles are reclaimed once the last worker is joined — mid-run when the
 * joiner is the only attached thread (spawn_mt_maybe_clear, #1147), else by
 * the exit sweep (#297).
 * ================================================================ */

/* gc_threshold, gc_enabled, in_gc are per-thread (EigsThread); the candidate
 * registry (gc_envs, gc_captured_live) is per-state (EigsState). The g_* names
 * are bridge macros from eigenscript.h. GC_THRESHOLD_MIN is defined there so
 * state.c can seed gc_threshold on attach. */

/* Registry-list lock: contended only while the state is multithreaded; a
 * single-threaded state never touches the mutex. Collection holds NO lock (it
 * runs only when single-threaded), so register/unregister under the lock can
 * never deadlock against it. */
static inline void gc_registry_lock(void) {
    if (g_vm_multithreaded) pthread_mutex_lock(&eigs_current->state->gc_lock);
}
static inline void gc_registry_unlock(void) {
    if (g_vm_multithreaded) pthread_mutex_unlock(&eigs_current->state->gc_lock);
}

static void gc_unregister_env(Env *env) {
    if (!env->in_gc_list) return;   /* fast path: not a candidate, no lock */
    gc_registry_lock();
    if (!env->in_gc_list) { gc_registry_unlock(); return; }
    env->in_gc_list = 0;
    if (env->gc_prev) env->gc_prev->gc_next = env->gc_next;
    else g_gc_envs = env->gc_next;
    if (env->gc_next) env->gc_next->gc_prev = env->gc_prev;
    env->gc_next = NULL;
    env->gc_prev = NULL;
    g_gc_captured_live--;
    gc_registry_unlock();
}

void env_mark_captured(Env *env) {
    if (!env) return;
    /* #1144: RELAXED store, not a plain write. Two threads can capture the
     * SAME env at once — `load_file` from two workers each compiles the
     * module's `define`, and both closures capture the shared loader env —
     * so this is a write/write race on one int even though both write 1
     * (TSan: "Previous write ... by thread T2", both frames env_mark_captured
     * <- vm_run_ex <- builtin_load_file). The only READER, vm_park_call_env,
     * returns before it under g_vm_multithreaded, so no acquire is owed. */
    __atomic_store_n(&env->captured, 1, __ATOMIC_RELAXED);
    /* #1866: a closure created after the first spawn may itself be published
     * by a later spawn. Identical concurrent stores are atomic because two
     * loader workers can capture the same environment. */
    if (g_vm_multithreaded)
        __atomic_store_n(&env->mt_shared, 1, __ATOMIC_RELAXED);
    if (!g_gc_enabled || g_in_gc || env->in_gc_list || env == g_global_env)
        return;
    gc_registry_lock();
    if (!g_vm_multithreaded) eigs_current->state->weak_gc_clean = 0;
    env->in_gc_list = 1;
    env->gc_prev = NULL;
    env->gc_next = g_gc_envs;
    if (g_gc_envs) g_gc_envs->gc_prev = env;
    g_gc_envs = env;
    int live = ++g_gc_captured_live;
    gc_registry_unlock();
    /* Capture events are the only way the candidate universe grows, so this is
     * the (off-hot-path) collection trigger — but never collect while
     * multithreaded (gc_collect_impl bails anyway; skip the work). */
    if (!g_vm_multithreaded && __builtin_expect(live >= g_gc_threshold, 0))
        gc_collect_cycles();
}

/* ---- Collection universe: pointer -> node-index hash + node arrays ----
 * Node kinds: values (containers/fns), envs, and bytecode chunks. Chunks
 * are on the cycle when a fn's chunk parks a recycled call env whose
 * owned parent ref points back into the fn's captured env
 * (fn -> chunk -> env_cache -> parent -> env -> fn). */
#define GC_KIND_VAL   0
#define GC_KIND_ENV   1
#define GC_KIND_CHUNK 2
typedef struct GcUniverse {
    void    **objs;
    uint8_t  *kind;
    int32_t  *internal;
    int32_t  *pinned;    /* refs held by the collector's own seed pins
                          * (exit-time snapshot of global bindings) */
    uint8_t  *mark;
    uint8_t  *has_node_children; /* valid within this collection, before clearing */
    int       count, cap;
    int      *table;     /* open addressing, holds node index or -1 */
    int       mask;      /* table size - 1 (power of two) */
    /* #3145: a collection's tables are optional work. With `fallible`
     * set, growth that does not fit under the heap cap's hard bound sets
     * `failed` instead of exiting, and the collection aborts with the
     * graph unchanged (eigs_try_resize). */
    int       fallible, failed;
} GcU;

static uint32_t gc_ptr_hash(void *p) {
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 16; x *= 0x45d9f3bU; x ^= x >> 13;
    return EIGS_NARROW(uint32_t, x & UINT32_MAX);
}

static int gcu_find(GcU *u, void *obj) {
    uint32_t i = gc_ptr_hash(obj) & u->mask;
    while (u->table[i] != -1) {
        if (u->objs[u->table[i]] == obj) return u->table[i];
        i = (i + 1) & u->mask;
    }
    return -1;
}

/* Grow one universe array; on a declined request keep the old block. */
static int gcu_grow(GcU *u, void **arr, size_t count, size_t elem) {
    if (!u->fallible) {
        *arr = xrealloc_array(*arr, count, elem);
        return 1;
    }
    size_t bytes = safe_size_mul(count, elem);
    void *grown = bytes == SIZE_MAX ? NULL : eigs_try_resize(*arr, bytes);
    if (!grown) {
        u->failed = 1;
        return 0;
    }
    *arr = grown;
    return 1;
}

static void gcu_rehash(GcU *u, int new_size) {
    if (u->fallible) {
        void *table = NULL;
        if (!gcu_grow(u, &table, EIGS_NARROW(size_t, new_size), sizeof(int)))
            return;
        free(u->table);
        u->table = table;
    } else {
        free(u->table);
        u->table = xmalloc_array(new_size, sizeof(int));
    }
    for (int i = 0; i < new_size; i++) u->table[i] = -1;
    u->mask = new_size - 1;
    for (int n = 0; n < u->count; n++) {
        uint32_t i = gc_ptr_hash(u->objs[n]) & u->mask;
        while (u->table[i] != -1) i = (i + 1) & u->mask;
        u->table[i] = n;
    }
}

/* Add obj to U if absent. Returns 1 when newly added. */
static int gcu_add(GcU *u, void *obj, int kind) {
    if (u->failed || gcu_find(u, obj) >= 0) return 0;
    if (u->count >= u->cap) {
        size_t cap = u->cap ? EIGS_NARROW(size_t, u->cap) * 2 : 256;
        /* A block grown before a later one is declined stays larger than
         * cap, which is harmless: cap moves only when all six grew. */
        if (!gcu_grow(u, (void **)&u->objs, cap, sizeof(void *)) ||
            !gcu_grow(u, (void **)&u->kind, cap, sizeof(uint8_t)) ||
            !gcu_grow(u, (void **)&u->internal, cap, sizeof(int32_t)) ||
            !gcu_grow(u, (void **)&u->pinned, cap, sizeof(int32_t)) ||
            !gcu_grow(u, (void **)&u->mark, cap, sizeof(uint8_t)) ||
            !gcu_grow(u, (void **)&u->has_node_children, cap, sizeof(uint8_t)))
            return 0;
        u->cap = EIGS_NARROW(int, cap);
    }
    int n = u->count++;
    u->objs[n] = obj;
    u->kind[n] = EIGS_NARROW(uint8_t, kind);
    u->internal[n] = 0;
    u->pinned[n] = 0;
    u->mark[n] = 0;
    u->has_node_children[n] = 0;
    /* A declined rehash keeps the old table, which still has a free
     * slot (it was at most 3/4 full); the collection then aborts. */
    if (u->count * 4 > (u->mask + 1) * 3)
        gcu_rehash(u, (u->mask + 1) * 2);
    uint32_t i = gc_ptr_hash(obj) & u->mask;
    while (u->table[i] != -1) i = (i + 1) & u->mask;
    u->table[i] = n;
    return 1;
}

/* Only these value types can hold references (and so participate in an
 * env-involving cycle). Everything else is a leaf: dropped by ordinary
 * decrefs when its garbage owner is cleared.
 *
 * A value type is a node EXACTLY WHEN it has rows in GC_EDGE_TABLE below,
 * so this switch is also the ValType exhaustiveness gate for that table:
 * the table's rows are selected by `_v->type == VAL_x` guards, which
 * -Werror=switch cannot see, so without this a new ValType would compile
 * silently against both dispatches (the #737/#738 build-error property —
 * closed-enum switches carry no `default:` arm; enumerate no-op cases
 * instead). Adding a ValType breaks the build here: decide node vs leaf,
 * and give a node its GC_EDGE_TABLE rows. */
static int gc_value_is_node(Value *v) {
    if (!v) return 0;
    switch (v->type) {
    /* Nodes: each has one or more GC_EDGE_TABLE rows. */
    case VAL_LIST:
    case VAL_DICT:
    case VAL_FN:
        return 1;
    /* Leaves: no owned edges out, so no rows and never a cycle member. */
    case VAL_FLOAT:
    case VAL_INT:
    case VAL_STR:
    case VAL_NULL:
    case VAL_BUILTIN:
    case VAL_BYTES:
    case VAL_BUFFER:
    case VAL_WEAK:
    case VAL_TEXT_BUILDER:
    case VAL_BOOL:
        return 0;
    }
    return 0;   /* unreachable for valid ValType values */
}

/* An env child edge worth traversing: real, heap, and not the global
 * stop node. */
static int gc_env_is_node(Env *e) {
    return e && e != g_global_env;
}

/* =========================================================================
 * GC edge table — the SINGLE definition of every owned edge out of a GC
 * node (#743). The two dispatches that must move in lockstep are both
 * generated from this table:
 *
 *   - GC_FOR_EACH_CHILD, the collector's walker (U build, internal
 *     refcounting, root marking), expands GC_EDGE_WALK over the rows;
 *   - gc_clear_node, the cycle-breaker, expands GC_EDGE_CLEAR.
 *
 * A new owning edge out of Value/Env/Chunk is ONE new row here, so the
 * two can no longer drift apart (previously the walker reported VAL_FN's
 * compiled-chunk edge while gc_clear_node never cleared it).
 *
 * Row: X(GUARD, COUNT, CHILD, CHILD_KIND, IS_NODE, CLEAR)
 *   GUARD      which container the row belongs to (_e/_c/_v alias the
 *              node, _k is its GC_KIND_*)
 *   COUNT      number of edge slots (1 for a scalar edge)
 *   CHILD      child object expr (evaluated only when IS_NODE holds)
 *   CHILD_KIND GC_KIND_* of the child
 *   IS_NODE    counted-edge-and-worth-traversing predicate. Each reported
 *              edge corresponds to exactly one counted reference;
 *              reporting anything uncounted would corrupt the root
 *              derivation (the abort check below catches that as
 *              internal > refcount). Slots failing IS_NODE are leaf refs:
 *              never walked, but the clear still drops them.
 *   CLEAR      per-slot statement dropping the edge (leaf refs included)
 *
 * Chunk edges: a VAL_FN owns one ref on its compiled chunk (taken in
 * OP_CLOSURE); a chunk owns one creator ref per nested functions[] entry
 * and one ref on its parked env_cache. Chunk constants are literal leaves
 * (never containers/fns) and are not traversed. A fn that dies by ordinary
 * refcounting (never cycle-broken) instead drops its closure/chunk refs
 * from free_value — the value destructor is the non-cycle mirror of this
 * table for VAL_FN's two edges.
 * ========================================================================= */
#define GC_EDGE_TABLE(X, ...)                                                 \
    /* Env: the parent link, then every value slot. */                        \
    X((_k == GC_KIND_ENV), 1,                                                 \
      _e->parent, GC_KIND_ENV,                                                \
      gc_env_is_node(_e->parent),                                             \
      { Env *_o = _e->parent;                                                 \
        _e->parent = NULL;                                                    \
        env_decref(_o); }, __VA_ARGS__)                                       \
    X((_k == GC_KIND_ENV), _e->count,                                         \
      slot_as_ptr(_e->values[_i]), GC_KIND_VAL,                               \
      (slot_is_ptr(_e->values[_i]) &&                                         \
       gc_value_is_node(slot_as_ptr(_e->values[_i]))),                        \
      { EigsSlot _o = _e->values[_i];                                         \
        _e->values[_i] = slot_null();                                         \
        slot_decref(_o); }, __VA_ARGS__)                                      \
    /* Chunk: creator refs on nested functions[], parked env_cache. */        \
    X((_k == GC_KIND_CHUNK), _c->fn_count,                                    \
      _c->functions[_i], GC_KIND_CHUNK,                                       \
      (_c->functions[_i] != NULL),                                            \
      { EigsChunk *_o = _c->functions[_i];                                    \
        _c->functions[_i] = NULL;                                             \
        chunk_decref(_o); }, __VA_ARGS__)                                     \
    X((_k == GC_KIND_CHUNK), 1,                                               \
      _c->env_cache, GC_KIND_ENV,                                             \
      gc_env_is_node(_c->env_cache),                                          \
      { Env *_o = _c->env_cache;                                              \
        _c->env_cache = NULL;                                                 \
        env_decref(_o); }, __VA_ARGS__)                                       \
    /* VAL_FN: closure env, then the compiled-chunk ref taken in             \
     * OP_CLOSURE (body_count == -1 — the edge gc_clear_node once missed).   \
     * Two invariants keep the chunk row's CLEAR safe (GC_EDGE_CLEAR ignores \
     * IS_NODE — see its macro — so the CLEAR statement runs for EVERY        \
     * cleared VAL_FN regardless of body_count, unlike the guarded WALK):     \
     *  (1) chunk_decref((EigsChunk *)fn.body) runs unconditionally, but is   \
     *      type-safe ONLY because make_fn sets body = NULL (body_count == 0) \
     *      and OP_CLOSURE is the sole writer that makes it a real chunk (and \
     *      sets body_count == -1); chunk_decref(NULL) no-ops for the         \
     *      never-closured case. A future VAL_FN constructor that put a       \
     *      NON-chunk pointer in body (e.g. reviving AST bodies, body_count   \
     *      != -1) would turn this into a type-confused decref — guard the    \
     *      CLEAR on body_count == -1 if that ever happens.                   \
     *  (2) The `body = NULL` below is LOAD-BEARING: it makes free_value's    \
     *      later `body_count == -1` chunk_decref a no-op instead of a        \
     *      double-decref (use-after-free) when a collected fn is then freed. \
     *      A "simplification" that drops it reintroduces the double free. */ \
    X((_k == GC_KIND_VAL && _v->type == VAL_FN), 1,                           \
      _v->data.fn.closure, GC_KIND_ENV,                                       \
      gc_env_is_node(_v->data.fn.closure),                                    \
      { Env *_o = _v->data.fn.closure;                                        \
        _v->data.fn.closure = NULL;                                           \
        env_decref(_o); }, __VA_ARGS__)                                       \
    X((_k == GC_KIND_VAL && _v->type == VAL_FN), 1,                           \
      (EigsChunk *)_v->data.fn.body, GC_KIND_CHUNK,                           \
      (_v->data.fn.body_count == -1 && _v->data.fn.body != NULL),             \
      { EigsChunk *_o = (EigsChunk *)_v->data.fn.body;                        \
        _v->data.fn.body = NULL;      /* invariant (2): load-bearing */       \
        chunk_decref(_o); }, __VA_ARGS__)                                     \
    /* VAL_LIST / VAL_DICT: every element slot. */                            \
    X((_k == GC_KIND_VAL && _v->type == VAL_LIST), _v->data.list.count,       \
      slot_as_ptr(list_slot(_v, _i)), GC_KIND_VAL,                            \
      slot_is_ptr(list_slot(_v, _i)) &&                                      \
        gc_value_is_node(slot_as_ptr(list_slot(_v, _i))),                     \
      { EigsSlot _o = list_take_slot(_v, _v->data.list.count - 1);            \
        slot_decref(_o); }, __VA_ARGS__)                                      \
    X((_k == GC_KIND_VAL && _v->type == VAL_DICT), _v->data.dict.used,        \
      slot_as_ptr(dict_value_slot(_v, _i)), GC_KIND_VAL,                      \
      slot_is_ptr(dict_value_slot(_v, _i)) &&                                 \
        gc_value_is_node(slot_as_ptr(dict_value_slot(_v, _i))),               \
      { EigsSlot _o = dict_value_take_slot(_v, _i);   /* leaves null */       \
        slot_decref(_o); }, __VA_ARGS__)                                      \
    /* #1057 module namespace: the owning backref to the module Env taken   \
     * by eigs_module_ns_attach. Without this row a garbage                 \
     * namespace <-> module-env cycle would look externally referenced and  \
     * leak (and gc_clear_node would leave the edge dangling). free_value   \
     * is the non-cycle mirror. */                                          \
    X((_k == GC_KIND_VAL && _v->type == VAL_DICT && _v->module_ns), 1,        \
      eigs_module_ns_env(_v), GC_KIND_ENV,                                    \
      gc_env_is_node(eigs_module_ns_env(_v)),                                 \
      { Env *_o = eigs_module_ns_detach(_v);                                  \
        if (_o) env_decref(_o); }, __VA_ARGS__)

#define GC_EDGE_WALK(GUARD, COUNT, CHILD, CHILD_KIND, IS_NODE, CLEAR,         \
                     OUT_OBJ, OUT_KIND, BODY)                                 \
    if (GUARD) {                                                              \
        for (int _i = 0; _i < (COUNT); _i++) {                                \
            if (IS_NODE) {                                                    \
                void *OUT_OBJ = (void *)(CHILD);                              \
                int OUT_KIND = (CHILD_KIND);                                  \
                BODY                                                          \
            }                                                                 \
        }                                                                     \
    }

#define GC_EDGE_CLEAR(GUARD, COUNT, CHILD, CHILD_KIND, IS_NODE, CLEAR,        \
                      _x1, _x2, _x3)                                          \
    if (GUARD) {                                                              \
        int _edge_count = (COUNT);                                            \
        for (int _i = 0; _i < _edge_count; _i++)                              \
            CLEAR                                                             \
    }

/* Invoke BODY for every OWNED node edge out of node n (the GC_EDGE_TABLE
 * rows whose IS_NODE predicate holds). */
#define GC_FOR_EACH_CHILD(u, n, CHILD_OBJ, CHILD_KIND, BODY)                  \
    do {                                                                      \
        int _k = (u)->kind[n];                                                \
        Env *_e = (Env *)(u)->objs[n];                                        \
        EigsChunk *_c = (EigsChunk *)(u)->objs[n];                            \
        Value *_v = (Value *)(u)->objs[n];                                    \
        GC_EDGE_TABLE(GC_EDGE_WALK, CHILD_OBJ, CHILD_KIND, BODY)              \
    } while (0)

/* Traversal work includes the node and every slot the walker tests, even
 * leaves and duplicate references. Derive it from the ownership table so
 * budgeting cannot drift from traversal. No extra child walk is needed. */
#define GC_EDGE_WORK(GUARD, COUNT, CHILD, CHILD_KIND, IS_NODE, CLEAR,         \
                     _x1, _x2, _x3)                                         \
    if (GUARD) work += EIGS_NARROW(uint64_t, COUNT);

static uint64_t gc_node_work(void *obj, int kind) {
    int _k = kind;
    Env *_e = (Env *)obj;
    EigsChunk *_c = (EigsChunk *)obj;
    Value *_v = (Value *)obj;
    uint64_t work = 1;
    GC_EDGE_TABLE(GC_EDGE_WORK, 0, 0, 0)
    return work;
}

/* Clear every outgoing edge of a garbage node (exactly the edges
 * GC_EDGE_TABLE lists, leaf refs included) so the cycle is broken; the
 * node itself stays allocated (pinned) until the unpin pass. */
static void gc_clear_node(void *obj, int kind) {
    int _k = kind;
    Env *_e = (Env *)obj;
    EigsChunk *_c = (EigsChunk *)obj;
    Value *_v = (Value *)obj;
    GC_EDGE_TABLE(GC_EDGE_CLEAR, 0, 0, 0)
    /* Container bookkeeping that is not an edge. */
    if (kind == GC_KIND_ENV) {
        _e->count = 0;
        _e->binding_version++;
        if (++_e->hash.generation == 0) {
            memset(_e->hash.generations, 0,
                   (_e->hash.mask + 1) * sizeof(uint32_t));
            _e->hash.generation = 1;
        }
    } else if (kind == GC_KIND_VAL) {
        if (_v->type == VAL_LIST) _v->data.list.count = 0;
        else if (_v->type == VAL_DICT) { _v->data.dict.count = 0; _v->data.dict.used = 0; }
    }
}

/* Core collection. seeds (may be NULL) are extra value-node roots the
 * caller holds exactly one pinning ref on apiece (exit-time snapshot of
 * the global scope); their pins are accounted so a seed kept alive only
 * by its pin + in-universe edges still counts as garbage. */
/* #1096: cost-aware trigger. A collection walks the WHOLE universe (every
 * container, env and chunk), so its cost is O(heap), while the trigger
 * counts captured envs. With `threshold = 2 * live` a program whose live
 * capture count stays small under a large heap -- the AOT compiler: a few
 * hundred closures over an AST of hundreds of thousands of containers --
 * collected every few hundred capture events at O(heap) each: 62-70% of an
 * 82-second compile, quadratic in program size. Requiring the capture count
 * to grow by a fraction of the last universe before the next collection
 * makes the amortised scan cost O(1) per capture event; when the heap is
 * mostly captured envs (last universe ~ live) this is the old 2x rule. */
/* #1096/#1442, the possible-root side: budget surviving traversal WORK,
 * not just nodes. A dense live graph has many slots per node; a node-only
 * budget repeatedly rescans its edges during short-lived task churn. Count
 * one unit per surviving node plus each owned slot tested by its walker
 * (including leaves). Garbage contributes nothing to the next walk's cost,
 * so garbage-heavy collections return to the floor rather than accumulating
 * ~8200 candidates when only ~5 nodes survive. The floor amortises setup;
 * the cap bounds the candidate buffer. Use wide arithmetic before clamping. */
static int gc_val_next_threshold(uint64_t work) {
    uint64_t t = work;
    if (t < GC_VAL_THRESHOLD) t = GC_VAL_THRESHOLD;
    if (t > 100000000L) t = 100000000L;
    return EIGS_NARROW(int, t);
}
static int gc_next_threshold(int live, int last_universe) {
    int grow = live;
    if (last_universe / 16 > grow) grow = last_universe / 16;
    long t = (long)live + grow;
    if (t < GC_THRESHOLD_MIN) t = GC_THRESHOLD_MIN;
    if (t > 1000000000L) t = 1000000000L;
    return EIGS_NARROW(int, t);
}

#ifdef EIGS_ASAN_POOL_POISON
/* Re-poison every parked call env the collector unpoisoned during discovery.
 * Only SURVIVING chunks still own one (a garbage chunk's env_cache was cleared
 * and freed with it), so after a completed collection only marked chunks are
 * visited; after an aborted one the graph is unchanged and all are. */
static void gc_repoison_parked(GcU *u, int survivors_only) {
    for (int n = 0; n < u->count; n++) {
        if (u->kind[n] != GC_KIND_CHUNK || (survivors_only && !u->mark[n]))
            continue;
        Env *parked = ((EigsChunk *)u->objs[n])->env_cache;
        if (parked) eigs_env_park_poison(parked);
    }
}
#endif

/* Discover the forward closure of the seeds and mark all nodes with
 * external support, without breaking edges or releasing any pins. */
static int gc_mark_reachable(GcU *u, uint64_t *work) {
    for (int n = 0; n < u->count; n++) {
        GC_FOR_EACH_CHILD(u, n, child, child_kind, {
            gcu_add(u, child, child_kind);
            if (u->failed) return 0;   /* #3145: declined; graph unchanged */
#ifdef EIGS_ASAN_POOL_POISON
            /* A chunk's only Env edge is its parked env_cache: the collector
             * reads it from here on, so lift the park poison (eigenscript.h);
             * gc_repoison_parked restores it before returning. */
            if (child_kind == GC_KIND_ENV && u->kind[n] == GC_KIND_CHUNK)
                eigs_env_park_unpoison((Env *)child);
#endif
            /* gcu_add may reallocate the arrays; retain indices, not pointers
             * into them. The target is now present even on a forward edge. */
            int ci = gcu_find(u, child);
            u->internal[ci]++;
            u->has_node_children[n] = 1;
        });
    }

    /* 3. Roots: refcount > internal + collector pins. Sanity: accounted
     * refs exceeding the refcount means an uncounted edge got traversed —
     * abort the whole collection (leak, never free). */
    int *stack = NULL;
    if (u->fallible) {
        if (!gcu_grow(u, (void **)&stack, u->count ? EIGS_NARROW(size_t, u->count) : 1,
                      sizeof(int)))
            return 0;
    } else {
        stack = xmalloc_array(u->count ? u->count : 1, sizeof(int));
    }
    int sp = 0, bad = 0;
    for (int n = 0; n < u->count; n++) {
        int rc = u->kind[n] == GC_KIND_ENV   ? ((Env *)u->objs[n])->env_refcount
               : u->kind[n] == GC_KIND_CHUNK ? ((EigsChunk *)u->objs[n])->refcount
                                            : ((Value *)u->objs[n])->refcount;
        int accounted = u->internal[n] + u->pinned[n];
        if (accounted > rc) { bad = 1; break; }
        if (rc > accounted) {
            u->mark[n] = 1;
            stack[sp++] = n;
        }
    }
    if (bad) {
        free(stack);
        return 0;
    }
    /* 4. Mark everything reachable from the roots within U. */
    uint64_t survivor_work = 0;
    while (sp > 0) {
        int n = stack[--sp];
        survivor_work += gc_node_work(u->objs[n], u->kind[n]);
        if (!u->has_node_children[n]) continue;
        GC_FOR_EACH_CHILD(u, n, child, child_kind, {
            (void)child_kind;
            int ci = gcu_find(u, child);
            if (ci >= 0 && !u->mark[ci]) {
                u->mark[ci] = 1;
                stack[sp++] = ci;
            }
        });
    }
    free(stack);

    *work = survivor_work;
    return 1;
}

/* Lists and dictionaries already have candidate pins. Other nodes must
 * stay borrowed: retaining a call environment changes frame recycling.
 * Forget a borrowed address before it can be freed, reused or parked.
 * Once invalidated the entire set is ignored until the next full drain. */
static void gc_weak_note(void *obj, int kind) {
    EigsState *st = eigs_current->state;
    if (!st->weak_gc_clean || g_in_gc) return;
    if (!st->identities) {
        st->weak_gc_clean = 0;
        return;
    }
    if (!st->weak_pending) {
        st->weak_pending = xcalloc(1, sizeof(GcU));
        gcu_rehash(st->weak_pending, 16);
    }
    gcu_add(st->weak_pending, obj, kind);
}

static void gc_weak_env_drop(Env *env) {
    if (gc_env_is_node(env)) gc_weak_note(env, GC_KIND_ENV);
}

void gc_weak_chunk_drop(EigsChunk *chunk) {
    gc_weak_note(chunk, GC_KIND_CHUNK);
}

void gc_weak_forget(void *node) {
    if (g_vm_multithreaded) return;
    EigsState *st = eigs_current->state;
    if (st->weak_gc_clean && st->weak_pending &&
        gcu_find(st->weak_pending, node) >= 0)
        st->weak_gc_clean = 0;
}

void gc_weak_dispose(EigsState *st) {
    GcU *u = st->weak_pending;
    if (!u) return;
    free(u->table); free(u->objs); free(u->kind);
    free(u->internal); free(u->pinned); free(u->mark);
    free(u->has_node_children);
    free(u);
    st->weak_pending = NULL;
}

/* After a full drain a newly unreachable component must contain a
 * surviving drop, or be downstream of one. A zero-count destructor
 * reports its children's drops in turn. Thus outside the forward closure
 * of the drops every owner is still live. Count internal edges and pins
 * exactly as in the full collector. If every node is supported we can
 * release the pins without a destructor; otherwise let the full collector
 * decide. No assumption about the source or destination of a reference. */
int gc_weak_live_baseline(void) {
    EigsState *st = eigs_current->state;
    if (!st->weak_gc_clean || g_in_gc || g_vm_multithreaded) return 0;
    GcU *u = st->weak_pending;
    /* For a single dropped root, one incoming edge from outside its
     * forward graph supports every descendant. Reuse the last internal
     * count only while it remains an upper bound. Subtract the buffer
     * pin, and never treat another pending drop as external support. */
    Value *root = NULL;
    if (!u || !u->count) {
        if (!g_gc_val_count) return 1;
        if (g_gc_val_count == 1) root = g_gc_val_buf[0];
        if (root && st->weak_checked_slot &&
            root->identity_slot == st->weak_checked_slot &&
            root->refcount - 1 > st->weak_internal) {
            root->gc_buffered = 0;
            root->refcount--;
            g_gc_val_count = g_gc_val_cursor = g_gc_val_admissions = 0;
            return 1;
        }
    }
    for (int i = 0; i < g_gc_val_count; i++) {
        gc_weak_note(g_gc_val_buf[i], GC_KIND_VAL);
        u = st->weak_pending;
        u->pinned[gcu_find(u, g_gc_val_buf[i])]++;
    }
    uint64_t work;
    int live = gc_mark_reachable(u, &work);
#ifdef EIGS_ASAN_POOL_POISON
    gc_repoison_parked(u, 0);
#endif
    /* Only container graphs have all their new edges covered by the
     * slot write barrier. An environment, function or chunk requires
     * fresh accounting because its bindings or parked frame can change. */
    int cacheable = root && root->identity_slot;
    for (int n = 0; live && n < u->count; n++) {
        live = u->mark[n];
        if (u->kind[n] != GC_KIND_VAL || ((Value *)u->objs[n])->type == VAL_FN ||
            ((Value *)u->objs[n])->module_ns)
            cacheable = 0;
    }
    if (!live) {
        st->weak_gc_clean = 0;
        return 0;
    }
    if (cacheable) {
        st->weak_checked_slot = root->identity_slot;
        st->weak_internal = u->internal[0];
    }
    for (int i = 0; i < g_gc_val_count; i++) {
        Value *v = g_gc_val_buf[i];
        v->gc_buffered = 0;
        v->refcount--;
    }
    g_gc_val_count = g_gc_val_cursor = g_gc_val_admissions = 0;
    /* Reuse the small traversal workspace across reads. */
    if (u->cap > 256) gc_weak_dispose(st);
    else {
        u->count = 0;
        for (int i = 0; i <= u->mask; i++) u->table[i] = -1;
    }
    return 1;
}

/* ---- #3116: weak-read witnesses -------------------------------------------
 * Rule. A weak read returns its target without a collection when, at this
 * read, it follows a chain of counted edges (rows of GC_EDGE_TABLE) from a
 * root the runtime holds outside the heap to the target:
 *   - the env or fn_env of an active VM frame,
 *   - the global env,
 *   - the env or namespace dict of a cached module,
 *   - the run env or a saved frame env of a cooperative task.
 * Each of those carries a reference the collector cannot account to a heap
 * node (or, for the global env, is never a node), so a full collection treats
 * it as external and marks everything reachable from it. A node on such a
 * chain therefore survives gc_collect_cycles, and returning the target equals
 * collect-then-read, the 2d96b12a semantics. When no chain is found the read
 * falls back to gc_weak_live_baseline and then to a collection.
 *
 * Cost. The chain is kept on the identity as a root descriptor plus one
 * (row, index) step per edge. The next read follows the same steps on
 * whatever the slots hold now and checks that it ends at the target, so a
 * read costs O(steps) whatever the program dropped or allocated since: it
 * never walks a graph. Only when the steps no longer end at the target (the
 * target moved, or the reader runs at another frame depth) does the read
 * search again: a breadth-first search from the roots that stops at the
 * target. Chunk edges are never followed: they lead only to chunks and to
 * parked call envs, which hold no values a target can sit in.
 *
 * A miss is remembered: after a search that finds no chain, the next
 * 1, 2, 4, ... reads (capped) skip the search and go straight to the
 * fallback, so a target held only by some other root does not pay a search
 * per read. All decisions depend only on the heap's shape and the read
 * count, so record and replay take the same branches. */
enum { WR_FRAME = 1, WR_GLOBAL, WR_MODULE, WR_TASK };
typedef struct { uint8_t row; int32_t idx; } WeakStep;
typedef struct WeakWitness {
    uint8_t root_kind;
    int32_t root_a, root_b;    /* frame/module/task slot, which entry */
    uint32_t root_gen;         /* task handle generation */
    int len, cap, valid;
    WeakStep *steps;
    uint32_t skip, backoff;    /* searches skipped after a miss */
} WeakWitness;
#define WEAK_BACKOFF_MAX 4096u

void gc_weak_witness_free(ObjectIdentity *id) {
    if (!id->witness) return;
    free(id->witness->steps);
    free(id->witness);
    id->witness = NULL;
}

/* The child on edge (row, idx) of a node, generated from GC_EDGE_TABLE so
 * it cannot drift from the collector's edges. Rows are numbered in table
 * order. Returns 0 if the row does not belong to the node, the index is out
 * of range, the slot holds no node, or the child is a chunk. */
#define GC_EDGE_AT(GUARD, COUNT, CHILD, CHILD_KIND, IS_NODE, CLEAR,           \
                   _x1, _x2, _x3)                                             \
    if (_row == want_row) {                                                   \
        if (!(GUARD)) return 0;                                               \
        int _i = idx;                                                         \
        if (_i < 0 || _i >= (COUNT) || !(IS_NODE)) return 0;                  \
        if ((CHILD_KIND) == GC_KIND_CHUNK) return 0;                          \
        *out = (void *)(CHILD);                                               \
        *out_kind = (CHILD_KIND);                                             \
        return 1;                                                             \
    }                                                                         \
    _row++;

/* A weak target may be a leaf (buffer, bytes, text builder): no rows of
 * its own, so the table's IS_NODE refuses it as a child. WEAK_LEAF_NODE
 * widens the value-slot predicate to also accept the one target being
 * read. Every row still checks slot_is_ptr first, and a leaf reached as
 * an intermediate step has no rows, so gc_edge_at refuses to go further. */
#define WEAK_LEAF_NODE(v) (gc_value_is_node(v) || (Value *)(v) == weak_leaf)

static int gc_edge_at(void *obj, int kind, int want_row, int idx,
                      void **out, int *out_kind, const Value *weak_leaf) {
    int _k = kind;
    Env *_e = (Env *)obj;
    EigsChunk *_c = (EigsChunk *)obj;
    Value *_v = (Value *)obj;
    int _row = 0;
    (void)_c;
#define gc_value_is_node(v) WEAK_LEAF_NODE(v)
    GC_EDGE_TABLE(GC_EDGE_AT, 0, 0, 0)
#undef gc_value_is_node
    return 0;
}

/* GC_EDGE_WALK with the row number visible to BODY as _row. */
#define GC_EDGE_WALK_ROW(GUARD, COUNT, CHILD, CHILD_KIND, IS_NODE, CLEAR,     \
                         OUT_OBJ, OUT_KIND, BODY)                             \
    if (GUARD) {                                                              \
        for (int _i = 0; _i < (COUNT); _i++) {                                \
            if (IS_NODE) {                                                    \
                void *OUT_OBJ = (void *)(CHILD);                              \
                int OUT_KIND = (CHILD_KIND);                                  \
                BODY                                                          \
            }                                                                 \
        }                                                                     \
    }                                                                         \
    _row++;

/* Resolve a root descriptor against the runtime as it stands now. */
static int weak_root_get(int kind, int a, int b, uint32_t gen,
                         void **out, int *out_kind) {
    Env *env = NULL;
    *out_kind = GC_KIND_ENV;
    switch (kind) {
    case WR_FRAME:
        if (!eigs_current->vm || a < 0 || a >= g_vm.frame_count) return 0;
        env = b ? g_vm.frames[a].fn_env : g_vm.frames[a].env;
        break;
    case WR_GLOBAL:
        env = g_global_env;
        break;
    case WR_MODULE: {
        EigsState *st = eigs_current->state;
        if (a < 0 || EIGS_NARROW(size_t, a) >= st->module_cache_count) return 0;
        if (b) {
            *out = st->module_cache[a].dict;
            *out_kind = GC_KIND_VAL;
            return *out != NULL;
        }
        env = st->module_cache[a].env;
        break;
    }
    case WR_TASK:
        if (b < 0 || b >= task_weak_root_count(a, gen)) return 0;
        env = task_weak_root(a, gen, b);
        break;
    default:
        return 0;
    }
    *out = env;
    return env != NULL;
}

static int weak_witness_follow(const WeakWitness *w, Value *target) {
    void *n;
    int k;
    if (!weak_root_get(w->root_kind, w->root_a, w->root_b, w->root_gen, &n, &k))
        return 0;
    for (int s = 0; s < w->len; s++)
        if (!gc_edge_at(n, k, w->steps[s].row, w->steps[s].idx, &n, &k, target))
            return 0;
    return k == GC_KIND_VAL && n == (void *)target;
}

typedef struct { uint8_t kind; int32_t a, b; uint32_t gen; } WeakRootDesc;

static void weak_search_root(GcU *u, WeakRootDesc **descs, int *cap,
                             int kind, int a, int b, uint32_t gen) {
    void *obj;
    int k;
    if (!weak_root_get(kind, a, b, gen, &obj, &k)) return;
    if (!gcu_add(u, obj, k)) return;
    int n = u->count - 1;
    if (n >= *cap) {
        *cap = *cap ? *cap * 2 : 64;
        *descs = xrealloc_array(*descs, *cap, sizeof(WeakRootDesc));
    }
    (*descs)[n] = (WeakRootDesc){ EIGS_NARROW(uint8_t, kind), a, b, gen };
    u->internal[n] = -1;
}

/* Breadth-first search from the roots for the shortest chain to target.
 * internal[] holds the parent index, pinned[] the slot index and mark[] the
 * row of the edge that reached each node. */
static int weak_witness_search(WeakWitness *w, Value *target) {
    GcU u = {0};
    u.table = xmalloc_array(512, sizeof(int));
    for (int i = 0; i < 512; i++) u.table[i] = -1;
    u.mask = 511;
    WeakRootDesc *descs = NULL;
    int dcap = 0;
    /* Longest-lived roots first, so a tie between equally short chains
     * goes to the root a later read still finds: the global env, then the
     * module cache, then frames from the outermost in, so a reader whose
     * call depth goes up and down keeps the chain it found. */
    weak_search_root(&u, &descs, &dcap, WR_GLOBAL, 0, 0, 0);
    EigsState *st = eigs_current->state;
    for (size_t m = 0; m < st->module_cache_count && m < INT32_MAX; m++) {
        weak_search_root(&u, &descs, &dcap, WR_MODULE, EIGS_NARROW(int, m), 0, 0);
        weak_search_root(&u, &descs, &dcap, WR_MODULE, EIGS_NARROW(int, m), 1, 0);
    }
    if (eigs_current->vm)
        for (int i = 0; i < g_vm.frame_count; i++) {
            weak_search_root(&u, &descs, &dcap, WR_FRAME, i, 1, 0);
            weak_search_root(&u, &descs, &dcap, WR_FRAME, i, 0, 0);
        }
    for (int slot = 0; slot < HANDLE_TABLE_SIZE; slot++) {
        uint32_t gen = slot ? st->handle_table[slot].gen : 0;
        int roots = task_weak_root_count(slot, gen);
        for (int k = 0; k < roots; k++)
            weak_search_root(&u, &descs, &dcap, WR_TASK, slot, k, gen);
    }
    int found = gcu_find(&u, target);
    int edge_row = -1, edge_idx = 0;
    for (int n = 0; found < 0 && n < u.count; n++) {
        int _row = 0;
        int _k = u.kind[n];
        Env *_e = (Env *)u.objs[n];
        EigsChunk *_c = (EigsChunk *)u.objs[n];
        Value *_v = (Value *)u.objs[n];
        (void)_c;
        if (_k == GC_KIND_CHUNK) continue;
        const Value *weak_leaf = target;
#define gc_value_is_node(v) WEAK_LEAF_NODE(v)
        GC_EDGE_TABLE(GC_EDGE_WALK_ROW, child, child_kind, {
            if (found < 0 && child_kind != GC_KIND_CHUNK) {
                if (child == (void *)target) {
                    found = n;
                    edge_row = _row;
                    edge_idx = _i;
                } else if (gcu_add(&u, child, child_kind)) {
                    int ci = u.count - 1;
                    u.internal[ci] = n;
                    u.pinned[ci] = _i;
                    u.mark[ci] = EIGS_NARROW(uint8_t, _row);
                }
            }
        })
#undef gc_value_is_node
    }
    int ok = found >= 0;
    if (ok) {
        /* Count the chain, then fill it from the target end. */
        int len = edge_row >= 0 ? 1 : 0;
        int r = found;
        while (u.internal[r] >= 0) { len++; r = u.internal[r]; }
        if (len > w->cap) {
            w->steps = xrealloc_array(w->steps, len, sizeof(WeakStep));
            w->cap = len;
        }
        w->len = len;
        int s = len;
        if (edge_row >= 0)
            w->steps[--s] = (WeakStep){ EIGS_NARROW(uint8_t, edge_row), edge_idx };
        for (r = found; u.internal[r] >= 0; r = u.internal[r])
            w->steps[--s] = (WeakStep){ u.mark[r], u.pinned[r] };
        WeakRootDesc d = descs[r];
        w->root_kind = d.kind;
        w->root_a = d.a;
        w->root_b = d.b;
        w->root_gen = d.gen;
    }
    w->valid = ok;
    free(descs);
    free(u.table); free(u.objs); free(u.kind);
    free(u.internal); free(u.pinned); free(u.mark);
    free(u.has_node_children);
    return ok;
}

int gc_weak_witness(ObjectIdentity *id, Value *target) {
    if (g_in_gc || g_vm_multithreaded || !target) return 0;
    WeakWitness *w = id->witness;
    if (w && w->valid && weak_witness_follow(w, target)) return 1;
    if (!w) w = id->witness = xcalloc(1, sizeof(*w));
    if (w->skip) {
        w->skip--;
        return 0;
    }
    if (weak_witness_search(w, target)) {
        w->backoff = 0;
        return 1;
    }
    w->backoff = !w->backoff ? 1
               : w->backoff < WEAK_BACKOFF_MAX ? w->backoff * 2 : WEAK_BACKOFF_MAX;
    w->skip = w->backoff;
    return 0;
}

/* #3145: the last collection on this thread declined its tables at the
 * heap cap (the graph is unchanged, candidates must be kept). */
static __thread int g_gc_declined;

/* Only a completed pass can justify skipping a later weak-read scan. */
static int gc_collect_impl(Value **seeds, int seed_count,
                           int include_captured_envs, int fallible) {
    g_gc_declined = 0;
    if (g_in_gc || g_vm_multithreaded) return 0;
    if ((!include_captured_envs || !g_gc_envs) && seed_count == 0) {
        if (include_captured_envs) g_gc_threshold = GC_THRESHOLD_MIN;
        return 1;
    }
    g_in_gc = 1;

    GcU u = {0};
    u.fallible = fallible;
    gcu_rehash(&u, 512);

    /* 1-2. Build U and count internal refs in the same edge walk. u.count
     * grows during the scan — the node array is the worklist. Each owned
     * edge counts, including duplicate edges and self references. The graph
     * stays unchanged until clearing, so discovery also records which nodes
     * have no node children; marking need not scan their leaf slots again. */
    if (include_captured_envs) {
        for (Env *e = g_gc_envs; e; e = e->gc_next)
            gcu_add(&u, e, GC_KIND_ENV);
    }
    for (int s = 0; s < seed_count && !u.failed; s++) {
        gcu_add(&u, seeds[s], GC_KIND_VAL);
        int si = gcu_find(&u, seeds[s]);
        if (si >= 0) u.pinned[si]++;
    }
    uint64_t survivor_work;
    if (u.failed || !gc_mark_reachable(&u, &survivor_work)) {
        g_gc_declined = u.failed;
        if (eigs_env_flag("EIGS_GC_DEBUG"))
            fprintf(stderr, u.failed ? "[gc] tables declined at the heap cap — collection aborted\n"
                                     : "[gc] accounting mismatch — collection aborted\n");
        /* The graph is unchanged: recover its discovery work only on abort,
         * so successful collections never budget garbage they will discard. */
        uint64_t discovery_work = 0;
        for (int n = 0; n < u.count; n++)
            discovery_work += gc_node_work(u.objs[n], u.kind[n]);
#ifdef EIGS_ASAN_POOL_POISON
        gc_repoison_parked(&u, 0);
#endif
        free(u.table); free(u.objs); free(u.kind);
        free(u.internal); free(u.pinned); free(u.mark);
        free(u.has_node_children);
        if (include_captured_envs)
            g_gc_threshold = gc_next_threshold(g_gc_captured_live, u.count);
        g_gc_val_threshold = gc_val_next_threshold(discovery_work);
        g_in_gc = 0;
        return 0;
    }

    /* 5-7. Unmarked nodes are cyclic garbage: pin, clear edges, unpin.
     * Single-threaded by construction, so plain ++ pins are fine. */
    int garbage = 0;
    for (int n = 0; n < u.count; n++) {
        if (u.mark[n]) continue;
        garbage++;
        if      (u.kind[n] == GC_KIND_ENV)   ((Env *)u.objs[n])->env_refcount++;
        else if (u.kind[n] == GC_KIND_CHUNK) ((EigsChunk *)u.objs[n])->refcount++;
        else                                 ((Value *)u.objs[n])->refcount++;
    }
    if (garbage) {
        for (int n = 0; n < u.count; n++)
            if (!u.mark[n]) gc_clear_node(u.objs[n], u.kind[n]);
        for (int n = 0; n < u.count; n++) {
            if (u.mark[n]) continue;
            if      (u.kind[n] == GC_KIND_ENV)   env_decref((Env *)u.objs[n]);
            else if (u.kind[n] == GC_KIND_CHUNK) chunk_decref((EigsChunk *)u.objs[n]);
            else                                 val_decref((Value *)u.objs[n]);
        }
    }
    if (eigs_env_flag("EIGS_GC_DEBUG"))
        fprintf(stderr, "[gc] universe %d, freed %d, live captured %d\n",
                u.count, garbage, g_gc_captured_live);
#ifdef EIGS_ASAN_POOL_POISON
    gc_repoison_parked(&u, 1);
#endif

    free(u.table); free(u.objs); free(u.kind);
    free(u.internal); free(u.pinned); free(u.mark);
    free(u.has_node_children);
    if (include_captured_envs)
        g_gc_threshold = gc_next_threshold(g_gc_captured_live, u.count);
    g_gc_val_threshold = gc_val_next_threshold(survivor_work);
    g_in_gc = 0;
    return 1;
}

/* #307, #1862: each entry owns a pin. A flush transfers pins intact and
 * carries the admission count even for candidates retired by early culls. */
static void gc_reserve_roots(GcValueRoots *roots, int additional) {
    if (additional <= roots->cap - roots->count) return;
    if (additional > INT_MAX - roots->count) {
        fprintf(stderr, "too many possible cycle roots\n");
        abort();
    }
    int need = roots->count + additional;
    int cap = roots->cap ? roots->cap : 64;
    while (cap < need) cap = cap > INT_MAX / 2 ? INT_MAX : cap * 2;
    roots->items = xrealloc_array(roots->items, cap, sizeof(Value *));
    roots->cap = cap;
}

/* #1623: remove a sole pin and advance the cursor BEFORE destroying it.
 * A destructor may append child roots and reallocate the buffer, so
 * defer nested culls and scans but never suppress registration.
 * Only the owner touches this buffer.
 * Under MT another thread may still own the value. An acquire load of 1
 * sees its last release and only our pin remains, so no new owner can arise.
 * No registry lock spans a destructor. */
static inline void gc_cull_root(GcValueRoots *roots, int i, int mt) {
    Value *old = roots->items[i];
    int retire = (mt ? __atomic_load_n(&old->refcount, __ATOMIC_ACQUIRE)
                     : old->refcount) == 1;
    if (retire) {
        roots->items[i] = roots->items[roots->count - 1];
        roots->items[--roots->count] = NULL;
        old->gc_buffered = 0;
    }
    roots->cursor = i + 1 < roots->count ? i + 1 : 0;
    if (retire) {
        roots->culling = 1;
        val_decref(old);
        roots->culling = 0;
    }
}

static inline void gc_append_root(GcValueRoots *roots, Value *v, int mt) {
    gc_reserve_roots(roots, 1);
    int prior = roots->count;
    roots->items[roots->count++] = v;
    if (roots->admissions < INT_MAX) roots->admissions++;
    if (prior && !roots->culling)
        gc_cull_root(roots, roots->cursor < prior ? roots->cursor : 0, mt);
}

/* C callers still own the reference they are about to drop. Exactly one
 * caller swaps the flag from zero and hands that reference to its buffer,
 * with no decrement/re-pin gap. A competing caller needs no access to the
 * winner's buffer, just a normal atomic release. Never read v after that. */
void gc_decref_mt(Value *v) {
    if (g_gc_enabled && !g_in_gc
        && __atomic_load_n(&v->refcount, __ATOMIC_ACQUIRE) > 1
        && !__atomic_exchange_n(&v->gc_buffered, 1, __ATOMIC_RELAXED)) {
        gc_append_root(&eigs_current->mt_roots, v, 1);
        return;
    }
    if (__atomic_sub_fetch(&v->refcount, 1, __ATOMIC_ACQ_REL) <= 0)
        free_value(v);
}

void gc_flush_thread_roots(void) {
    GcValueRoots *src = &eigs_current->mt_roots;
    if (!src->count) return;
    EigsState *st = eigs_current->state;
    GcValueRoots *dst = &st->gc_roots;
    pthread_mutex_lock(&st->gc_lock);
    gc_reserve_roots(dst, src->count);
    memcpy(dst->items + dst->count, src->items, src->count * sizeof(Value *));
    dst->count += src->count;
    dst->admissions += src->admissions > INT_MAX - dst->admissions
                     ? INT_MAX - dst->admissions : src->admissions;
    src->count = src->admissions = src->cursor = 0;
    pthread_mutex_unlock(&st->gc_lock);
}

/* Single-threaded post-decrement hook. An already-running JIT frame may
 * enter after spawn. It has already decremented, so must never pin in MT. */
void gc_note_possible_root(Value *v) {
    if (g_vm_multithreaded || !g_gc_enabled || g_in_gc || v->gc_buffered) return;
    EigsState *st = eigs_current->state;
    if (v->type == VAL_FN) {
        gc_weak_note(v, GC_KIND_VAL);
        return;
    }
    /* The candidate buffer itself records list and dictionary drops. */
    if (!st->identities) st->weak_gc_clean = 0;
    v->gc_buffered = 1;
    v->refcount++;
    gc_append_root(&eigs_current->state->gc_roots, v, 0);
    if (!g_gc_val_threshold) g_gc_val_threshold = GC_VAL_THRESHOLD;
    if (!g_gc_val_culling && __builtin_expect(g_gc_val_admissions >= g_gc_val_threshold, 0))
        gc_collect_cycles();
}

static void gc_drain_value_candidates(int include_captured_envs) {
    if (g_in_gc || g_vm_multithreaded) return;
    /* Feed the value-candidate buffer in as pinned seeds (each holds exactly
     * one buffer pin, accounted like the exit snapshot's), optionally
     * alongside the captured-env registry. */
    int completed = gc_collect_impl(g_gc_val_buf, g_gc_val_count, include_captured_envs, 1);
    /* #3145: a collection that declined its tables at the heap cap broke no
     * cycle. Keep the candidates buffered (flag and pin) so a later pass,
     * after the program releases memory, can still reclaim them; start a
     * new admission epoch so the next attempt waits for a threshold. #3182:
     * those that only their pin holds need no pass. Kept as well, they could
     * leave a handler past the hard bound, where it is raised again. */
    if (!completed && g_gc_declined) {
        g_gc_val_admissions = 0;
        gc_retire_sole_pins();
        return;
    }
    eigs_current->gc_passes[include_captured_envs ? GC_PASS_ALL : GC_PASS_CANDIDATES]++;
    /* Drain the buffer: clear the buffered flags, then drop each pin. The
     * collection has already broken any garbage cycle's internal edges, so the
     * final pin drop frees the garbage; live candidates keep their other refs.
     * Re-arm g_in_gc across the drain so the child decrefs while freeing don't
     * re-register (which would realloc the array we're walking). */
    if (g_gc_val_count) {
        int n = g_gc_val_count;
        g_in_gc = 1;
        for (int i = 0; i < n; i++) g_gc_val_buf[i]->gc_buffered = 0;
        g_gc_val_count = 0;
        for (int i = 0; i < n; i++) val_decref(g_gc_val_buf[i]);
        g_in_gc = 0;
    }
    /* Both full-drain modes end this admission epoch, even with no seeds.
     * The early MT/in_gc return above must leave live debt/cursor intact. */
    g_gc_val_admissions = 0;
    g_gc_val_cursor = 0;
    gc_weak_dispose(eigs_current->state);
    eigs_current->state->weak_checked_slot = 0;
    eigs_current->state->weak_gc_clean = include_captured_envs && completed;
}

void gc_collect_cycles(void) {
    gc_drain_value_candidates(1);
}

/* Scan backwards because retirement swaps in the tail and a destructor
 * may append new candidates. Only the owning thread can scan its pins.
 * Retiring a parent can leave an already visited child as a sole pin, so
 * rescan while a pass retires something. Each further pass peels one
 * level of such a chain; the amortized full scan covers deeper ones.
 * Returns whether the last pass retired something. */
int gc_retire_sole_pins(void) {
    int mt = g_vm_multithreaded;
    GcValueRoots *roots = mt ? &eigs_current->mt_roots : &eigs_current->state->gc_roots;
    if (roots->culling) return 0;
    eigs_current->gc_passes[GC_PASS_PINS]++;
    int retired = 1;
    for (int pass = 0; retired && pass < 8; pass++) {
        retired = 0;
        for (int i = roots->count - 1; i >= 0; i--) {
            if (i >= roots->count) continue;
            Value *v = roots->items[i];
            gc_cull_root(roots, i, mt);
            if (i >= roots->count || roots->items[i] != v) retired = 1;
        }
    }
    return retired;
}

void gc_collect_value_candidates(void) {
    /* #964, #1862: during MT the cycle collector cannot walk shared graphs.
     * Still retire this thread's sole pins at the sandbox boundary so that
     * already released results don't keep private dictionary keys alive. */
    if (g_vm_multithreaded) {
        gc_retire_sole_pins();
        return;
    }
    /* Sandbox budgets end at each invocation, so their state-wide candidate
     * pins must end there too. Seed only from those candidates: captured envs
     * reached from a candidate are still traversed, but unrelated captured
     * graphs and their adaptive threshold are left alone. */
    gc_drain_value_candidates(0);
}

/* ---- Module cache (Phase 0a) ----------------------------------------
 * Linear scan; modules-per-program is small (single digits to dozens).
 * Cache owns: strdup'd path, one ref on the dict, one ref on mod_env.
 *
 * #1144: guarded by st->module_lock. `import` inside a `define` body is an
 * ordinary statement, so it is legal inside a spawned worker, and the old
 * comment here ("the population pattern is main thread imports at startup")
 * was an assumption the language never enforced: two workers importing
 * concurrently reallocated this array under each other. The lock is
 * unconditional rather than gated on g_vm_multithreaded because the embed
 * API also attaches host threads to one state without any `spawn` (that flag
 * stays 0 there) — and because a load is file I/O, so an uncontended mutex
 * is not measurable next to it.
 *
 * LOCK ORDER: module_lock is a LEAF over the ARRAY. Ref drops happen outside
 * it (clear snapshots first) — val_decref can re-enter the runtime, and a
 * lock held across re-entry is how #1035 deadlocked. */
int eigs_module_cache_get(const char *abs_path, Value **out_dict) {
    if (out_dict) *out_dict = NULL;
    if (!abs_path || !eigs_current) return 0;
    EigsState *st = eigs_current->state;
    int found = 0;
    pthread_mutex_lock(&st->module_lock);
    for (size_t i = 0; i < st->module_cache_count; i++) {
        if (strcmp(st->module_cache[i].path, abs_path) == 0) {
            if (out_dict) {
                *out_dict = st->module_cache[i].dict;
                val_incref(*out_dict);
            }
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&st->module_lock);
    if (found && out_dict && *out_dict && (*out_dict)->data.dict.owner != value_owner()) {
        EigsSlot view = binding_for_reader(slot_from_heap(*out_dict));
        *out_dict = slot_is_ptr(view) ? slot_as_ptr(view) : make_null();
    }
    return found;
}

/* Returns 1 if THIS call stored the entry, 0 if a matching path was already
 * cached (i.e. another thread completed the same import first).
 *
 * #1144: the return value is not cosmetic. `import` builds a private dict and
 * env, then caches them; when the cache already had the path, the old code
 * silently dropped the store AND pushed its own private instance anyway, so
 * two threads importing the same module got two live modules. Writes through
 * the loser's `M` landed in an instance nothing else could see, and a reader
 * that lost the race never observed the winner's state — a silent split
 * brain where a6333bb had failed loudly with a (false) circular dependency.
 * The caller uses this answer to adopt the winner's instance. */
int eigs_module_cache_put(const char *abs_path, Value *dict, Env *env) {
    if (!abs_path || !dict || !eigs_current) return 0;
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->module_lock);
    for (size_t i = 0; i < st->module_cache_count; i++) {
        if (strcmp(st->module_cache[i].path, abs_path) == 0) {
            pthread_mutex_unlock(&st->module_lock);
            return 0;                    /* another thread won the race */
        }
    }
    if (st->module_cache_count == st->module_cache_cap) {
        size_t newcap = st->module_cache_cap ? st->module_cache_cap * 2 : 8;
        st->module_cache = xrealloc_array(st->module_cache, newcap,
                                          sizeof(EigsModuleCacheEntry));
        st->module_cache_cap = newcap;
    }
    EigsModuleCacheEntry *e = &st->module_cache[st->module_cache_count++];
    e->path = strdup(abs_path);
    e->dict = dict;
    val_incref(dict);
    e->env = env;
    if (env) env_incref(env);
    pthread_mutex_unlock(&st->module_lock);
    return 1;
}

void eigs_module_cache_clear(void) {
    if (!eigs_current) return;
    EigsState *st = eigs_current->state;
    /* Detach the entries under the lock, then drop their refs outside it:
     * val_decref / env_decref run destructors that re-enter the runtime. */
    pthread_mutex_lock(&st->module_lock);
    EigsModuleCacheEntry *snap = st->module_cache;
    size_t n = st->module_cache_count;
    st->module_cache = NULL;
    st->module_cache_count = 0;
    st->module_cache_cap = 0;
    pthread_mutex_unlock(&st->module_lock);
    for (size_t i = 0; i < n; i++) {
        free(snap[i].path);
        val_decref(snap[i].dict);
        if (snap[i].env) env_decref(snap[i].env);
    }
    free(snap);
}

/* ---- In-flight load guard (#496) ------------------------------------
 * A circular import/load_file re-enters the loader for a path whose load
 * hasn't finished. The module cache is populated only *after* a load
 * completes (eigs_module_cache_put below the vm_execute), so the re-entry
 * misses the cache and recurses through vm_execute until the C stack
 * overflows — SIGSEGV, rc=139, uncatchable. This stack records paths whose
 * load is currently on the C stack; the loader checks it on entry and
 * raises a catchable error instead of recursing.
 *
 * #1144: the stack is per THREAD (EigsThread), not per state. "Is this path
 * already being loaded?" is a question about ONE C stack, so the thread is
 * its exact scope. A per-state stack answered it for the wrong thread — two
 * workers loading the same module got "circular dependency" with no cycle
 * present (rc 1 on the release binary), and the enter/leave realloc+memmove
 * raced the concurrent scan (heap-use-after-free in eigs_loading_active).
 * Per-thread needs no lock: nothing but the owning thread touches it, and a
 * REAL cycle — which is always re-entrancy on one stack — is still caught. */
int eigs_loading_active(const char *abs_path) {
    if (!abs_path || !eigs_current) return 0;
    EigsThread *th = eigs_current;
    for (size_t i = 0; i < th->loading_count; i++)
        if (strcmp(th->loading_stack[i], abs_path) == 0) return 1;
    return 0;
}

void eigs_loading_enter(const char *abs_path) {
    if (!abs_path || !eigs_current) return;
    EigsThread *th = eigs_current;
    if (th->loading_count == th->loading_cap) {
        size_t newcap = th->loading_cap ? th->loading_cap * 2 : 8;
        th->loading_stack = xrealloc_array(th->loading_stack, newcap,
                                           sizeof(char *));
        th->loading_cap = newcap;
    }
    th->loading_stack[th->loading_count++] = strdup(abs_path);
}

void eigs_loading_leave(const char *abs_path) {
    if (!abs_path || !eigs_current) return;
    EigsThread *th = eigs_current;
    /* LIFO in practice; scan from the top and remove the match so an
     * unexpected out-of-order leave can't strand the wrong entry. */
    for (size_t i = th->loading_count; i-- > 0; ) {
        if (strcmp(th->loading_stack[i], abs_path) == 0) {
            free(th->loading_stack[i]);
            memmove(&th->loading_stack[i], &th->loading_stack[i + 1],
                    (th->loading_count - i - 1) * sizeof(char *));
            th->loading_count--;
            return;
        }
    }
}

/* Exit-time collection. Pure value->value cycles bound at global scope
 * (e.g. a list appended to itself) are unreachable from the captured-env
 * registry, so snapshot the global scope's container values first (one
 * pinning ref each), drop the global bindings, collect with the pins
 * accounted, then release the pins — a snapshot value kept alive only by
 * its own cycle dies here; anything else just loses our temporary ref. */
void gc_begin_runtime_lifetime(void) {
    g_gc_enabled = 1;
}

void gc_collect_at_exit(Env *global) {
    /* Drop module-cache refs first: a module's dict + env can hold
     * closures that close over global bindings, so releasing the cache
     * before snapshotting globals exposes those for collection. */
    eigs_module_cache_clear();
    /* #307: disable the possible-root hook for the rest of teardown, THEN flush
     * the value-candidate buffer (and release its pins). Disabling first is
     * essential: the env_clear(global) below drops every global slot, and a
     * dropped LIST/DICT would otherwise re-register into the buffer *after* this
     * drain — with nothing left to release those new pins, leaking the whole
     * global container set. gc_collect_cycles/gc_collect_impl don't consult
     * gc_enabled (only env_mark_captured and the hook do), so the drain and the
     * snapshot collection below still run. Live globally-rooted candidates
     * survive this drain (reclaimed by the snapshot pass); purely-local cycles
     * still buffered at exit are reclaimed here. */
    g_gc_enabled = 0;
    /* #3145: a program that caught `limit` and kept its values ends past
     * the bound; teardown's collections must complete, not decline (which
     * would leave the candidates buffered) or exit 71. */
    if (eigs_current) eigs_current->heap_lifted++;
    gc_collect_cycles();
    Value **seeds = NULL;
    int seed_count = 0, seed_cap = 0;
    if (global && !g_vm_multithreaded) {
        for (int i = 0; i < global->count; i++) {
            EigsSlot s = global->values[i];
            if (!slot_is_ptr(s)) continue;
            Value *v = slot_as_ptr(s);
            if (!gc_value_is_node(v)) continue;
            if (seed_count >= seed_cap) {
                seed_cap = seed_cap ? seed_cap * 2 : 64;
                seeds = xrealloc_array(seeds, seed_cap, sizeof(Value *));
            }
            val_incref(v);
            seeds[seed_count++] = v;
        }
    }
    if (global) env_clear(global);
    /* Not fallible: a declined snapshot would leave cycles between the dropped
     * globals, and teardown has no program left to protect. */
    gc_collect_impl(seeds, seed_count, 1, 0);
    if (eigs_current) eigs_current->heap_lifted--;
    for (int i = 0; i < seed_count; i++)
        val_decref(seeds[i]);
    free(seeds);
    /* #1388: the builtin layer lives exactly as long as the global scope, so
     * the global scope's teardown clears it and drops the state's ref on it.
     * Module envs parented on it normally went with the module cache and the
     * collection above; clearing first (as env_clear(global) does for the
     * global scope) means one that is still pinned (a value retained past
     * teardown) keeps only the layer's struct alive, never every builtin. The
     * layer's own ref on the global env goes with it, before the caller's
     * env_decref(global) releases the creator ref. */
    if (eigs_current && eigs_current->state->builtin_env) {
        Env *layer = eigs_current->state->builtin_env;
        eigs_current->state->builtin_env = NULL;
        env_clear(layer);
        env_decref(layer);
    }
}

/* #1144: `env->count` of a SHARED module env, read under the #607 lock.
 * vm_execute's slot-promotion guard read it bare while the main thread was
 * appending a binding under g_module_env_lock (env_set_local_hashed) — a
 * TSan-reported data race on a plain int, and the decision it feeds
 * (reserve slots or not) is a structural one. Single-threaded and for every
 * non-root env this is the same plain load it always was. */
int env_count_shared(Env *env) {
    if (!env) return 0;
#ifdef EIGS_TSAN_TEST_SEAM
    /* #2090 gate self-test: reproduce compile_ast's former bare read without
     * putting the fault in any production build. */
    if (getenv("EIGS_TSAN_COMPILER_ENV_COUNT_NO_HOLD")) return env->count;
#endif
    env_shared_lock(env);
    int n = env->count;
    env_shared_unlock(env);
    return n;
}

void env_reserve_slots(Env *env, int total) {
    if (!env) return;
    /* #1144: a module-level chunk entering vm_execute reserves slots on the
     * SHARED root env, which under MT is exactly the #607 hazard — a bare
     * xrealloc here frees names/values/assign_counts while a worker's chain
     * walk is reading them. Take the same lock and use the same
     * retire-and-publish grow as env_set_local_hashed. The lock is a no-op
     * unless the env is a sealed root AND the state is multithreaded. */
    env_shared_lock(env);
    if (total <= env->count) { env_shared_unlock(env); return; }
    /* Grow capacity if needed. Mirrors env_set_local_hashed's grow path.
     * Reserve ENV_LOOP_BIND_HEADROOM extra CAPACITY (count still ends at
     * `total`) so the runtime loop bindings don't realloc values[] out from
     * under a live JIT %r12 cache (#291). Headroom alone is not the
     * guard: a by-name local can add any number of bindings, so the JIT
     * also reloads %r12 after each helper that may bind (#3157). */
    int want_cap = total + ENV_LOOP_BIND_HEADROOM;
    if (want_cap > env->capacity) {
        int new_cap = env->capacity ? env->capacity : ENV_INIT_CAP;
        while (new_cap < want_cap) new_cap *= 2;
        size_t nsz = new_cap * sizeof(char *);
        size_t vsz = new_cap * sizeof(EigsSlot);
        if (env_mt_shared(env)) {
            env_grow_retire(env, new_cap);   /* #607: publish + retire */
        } else {
            env->names  = xrealloc(env->names,  nsz);
            env->values = xrealloc(env->values, vsz);
            env->assign_counts = xrealloc(env->assign_counts, new_cap * sizeof(int));
        }
        env->capacity = new_cap;
    }
    /* Zero new slots: names NULL, values immediate-null, assign_counts 0.
     * Non-captured local slots aren't hash-inserted — they're addressed
     * purely by slot index via OP_GET_LOCAL/OP_SET_LOCAL. */
    for (int i = env->count; i < total; i++) {
        env->names[i]  = NULL;
        env->values[i] = slot_null();
        if (env->assign_counts) env->assign_counts[i] = 0;
    }
    env->count = total;
    env_shared_unlock(env);
}

void env_clear(Env *env) {
    if (!env) return;
    for (int i = 0; i < env->count; i++) {
        slot_decref(env->values[i]);
    }
    env_reset_layout(env, 0);
}

void env_reset_layout(Env *env, int keep) {
    env->count = keep;
    env->binding_version++;
    if (++env->hash.generation == 0) {
        memset(env->hash.generations, 0,
               (env->hash.mask + 1) * sizeof(uint32_t));
        env->hash.generation = 1;
    }
    for (int i = 0; i < keep; i++)
        if (env->names[i])
            env_hash_insert(&env->hash, env_hash_name(env->names[i]), i);
}

Value* env_get_hashed(Env *env, const char *name, uint32_t h) {
    if (h == 0) h = env_hash_name(name);
    Env *e = env;
    while (e) {
        env_shared_lock(e);   /* #607: find + load/materialize under one hold */
        int idx = env_hash_find(&e->hash, name, h, e->names);
        if (idx >= 0) {
            EigsSlot s = e->values[idx];
            if (slot_is_ptr(s)) { env_shared_unlock(e); return slot_as_ptr(s); }
            /* immediate — materialize a borrowed Value* in the env slot
             * itself so the returned pointer's lifetime matches the slot.
             * This mirrors the legacy semantics where env owned the ref. */
            Value *v = slot_to_value(s);
            slot_decref(e->values[idx]);  /* drop immediate (no-op) */
            e->values[idx] = slot_from_heap(v);  /* env now owns v */
            env_shared_unlock(e);
            return v;
        }
        env_shared_unlock(e);
        e = e->parent;
    }
    return NULL;
}

Value* env_get_local_hashed(Env *env, const char *name, uint32_t h) {
    if (!env) return NULL;
    if (h == 0) h = env_hash_name(name);
    env_shared_lock(env);   /* #607 */
    int idx = env_hash_find(&env->hash, name, h, env->names);
    if (idx >= 0) {
        EigsSlot s = env->values[idx];
        if (slot_is_ptr(s)) { env_shared_unlock(env); return slot_as_ptr(s); }
        Value *v = slot_to_value(s);
        slot_decref(env->values[idx]);
        env->values[idx] = slot_from_heap(v);
        env_shared_unlock(env);
        return v;
    }
    env_shared_unlock(env);
    return NULL;
}

/* #915 — see the declaration in eigenscript.h for why this is not a plain
 * assignment. Turning recording ON mid-execution does not restore the history
 * of what already ran; it only stops the bleeding. The gap flag records that
 * distinction so the guards stay armed. */
void eigs_obs_enable_runtime(const char *why, const char *file, int line, const char *target) {
    if (!eigs_current) return;
    /* Claim the cause before publishing the decision. A worker that sees
     * the gate open must not replace its reason with a later request. */
    int report = !obs_flag_load_acquire(obs_cause_reported) &&
                 eigs_env_flag("EIGS_OBS_GATE_STATS") &&
                 !__atomic_exchange_n(&eigs_current->state->obs_cause_reported, 1, __ATOMIC_RELAXED);
    obs_flag_store(obs_compile_pending, 0);
    if (!g_obs_needed) {
        if (g_obs_exec_started) obs_flag_store(obs_history_gap, 1);
        obs_flag_store(obs_needed, 1);
    }

    /* Report here, while the source and load names still exist. A host can
     * pin a provisionally open gate before the first compile, and a live
     * dump can open a closed gate after the last one. Neither would be
     * visible from the per-unit verdict alone. */
    if (!report) return;
    if (!file) {
        file = vm_current_file();
        line = vm_current_line();
    }
    if (line > 0)
        fprintf(stderr, "obs-gate-cause: %s%s%s, %s line %d\n",
                why, target ? " " : "", target ? target : "", file, line);
    else
        fprintf(stderr, "obs-gate-cause: %s%s%s, %s\n",
                why, target ? " " : "", target ? target : "", file);
}

void eigs_obs_enable(void) {
    if (!eigs_current) return;
    obs_flag_store(obs_host_arm_pending, 1);
    eigs_obs_enable_runtime("eigs_obs_enable", NULL, 0, NULL);
}

Value* env_get(Env *env, const char *name) {
    return env_get_hashed(env, name, env_hash_name(name));
}

/* Keep the counted load under the binding hold. The slot reader maps
 * refusal to script null, but a host must distinguish those outcomes
 * independently of any error already pending on this thread. */
Value *env_get_for_host(Env *env, const char *name) {
    EigsSlot held;
    if (!env_resolve_walk(env, name, 0, NULL, NULL, &held)) return NULL;
    /* value_for_reader consumes the held reference. */
    return slot_is_ptr(held) ? value_for_reader(slot_as_ptr(held)) : slot_to_value(held);
}

Value* env_get_counted(Env *env, const char *name) {
    EigsSlot held;
    if (!env_resolve_chain_ref(env, name, 0, NULL, NULL, &held)) return NULL;
    /* slot_to_value takes its own reference for a heap value (or boxes an
     * immediate), so release the one taken inside the hold. */
    Value *v = slot_to_value(held);
    slot_decref(held);
    return v;
}

/* ================================================================
 * HANDLE TABLE — opaque pointer indirection for Store/Thread/Channel
 * Table + lock live on EigsState (see eigenscript.h).
 * ================================================================ */

int handle_register(void *ptr, HandleType type, uint32_t *out_gen) {
    if (out_gen) *out_gen = 0;
    if (!eigs_current) return -1;
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->handle_mutex);
    for (int i = 0; i < HANDLE_TABLE_SIZE; i++) {
        int idx = (st->handle_next + i) % HANDLE_TABLE_SIZE;
        if (idx == 0) continue;
        if (st->handle_table[idx].ptr == NULL) {
            /* #1146: a fresh generation per handing-out. Skip 0 on wrap —
             * gen 0 is the "no generation" reading a forged or stripped
             * handle value produces, and it must never match a live slot. */
            uint32_t g = st->handle_table[idx].gen + 1;
            if (g == 0) g = 1;
            st->handle_table[idx].gen  = g;
            st->handle_table[idx].ptr  = ptr;
            st->handle_table[idx].type = type;
            st->handle_next = (idx + 1) % HANDLE_TABLE_SIZE;
            pthread_mutex_unlock(&st->handle_mutex);
            if (out_gen) *out_gen = g;
            return idx;
        }
    }
    pthread_mutex_unlock(&st->handle_mutex);
    /* #1146 (3): NO diagnostic here. The table being full is a catchable
     * engine-limit error at the SPAWN/CHANNEL/OPEN site (rt_error EK_LIMIT),
     * not a line on stderr under a `null` return that the program then joins
     * silently. This function only reports the failure. */
    return -1;
}

void* handle_lookup(int id, uint32_t gen, HandleType type, int *why) {
    if (why) *why = HANDLE_CLAIM_BADVALUE;
    if (!eigs_current) return NULL;
    if (id <= 0 || id >= HANDLE_TABLE_SIZE) return NULL;
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->handle_mutex);
    EigsHandleSlot *sl = &st->handle_table[id];
    void *ptr = NULL;
    /* ROUND 2: the same three-way diagnosis handle_claim already made, so a
     * resolve that FAILS can say which of the three happened instead of
     * folding all of them into one "invalid" (#1146 G2). */
    if (sl->ptr == NULL) {
        if (why) *why = HANDLE_CLAIM_GONE;
    } else if (sl->gen != gen) {
        if (why) *why = HANDLE_CLAIM_STALE;
    } else if (sl->type != type) {
        if (why) *why = HANDLE_CLAIM_TYPE;
    } else {
        ptr = sl->ptr;
        if (why) *why = HANDLE_CLAIM_OK;
    }
    pthread_mutex_unlock(&st->handle_mutex);
    return ptr;
}

/* #1146 G2 (round 2): ONE wording for every unresolved handle, of every kind.
 * Bought by a blind critic: round 1 refused a stale CHANNEL handle with
 * `value: send: invalid channel` — a refusal, which was the bar, but a user
 * cannot tell a recycled handle from one that was never valid, and
 * `thread_join` two files away was already distinguishing three reasons in
 * its own words. Two vocabularies for one condition is how they drift. The
 * STALE text deliberately does NOT say "reused": a channel slot is never
 * released today, so the only way to reach STALE for a channel is a handle
 * whose generation was forged or stripped — "no longer holds the X this
 * handle names" is true of both that and a real recycle. */
void handle_raise_unresolved(const char *who, const char *kind, int id,
                             int why, const char *gone_verb) {
    switch (why) {
    case HANDLE_CLAIM_STALE:
        rt_error(EK_VALUE, 0,
                 "%s: stale %s handle (slot %d no longer holds the %s this "
                 "handle names)", who, kind, id, kind);
        return;
    case HANDLE_CLAIM_TYPE:
        rt_error(EK_VALUE, 0, "%s: handle %d is not a %s handle",
                 who, id, kind);
        return;
    case HANDLE_CLAIM_BADVALUE:
        /* "Not a handle at all", which is the ONLY reason that existed before
         * round 2 — keep its exact pre-existing wording and kind so the
         * refusals this work did not change do not drift either
         * (tests/test_builtin_errors.eigs BE06-BE08 grep this text, and
         * tests/test_replay_boundary_exit.sh greps it on the worker path). */
        rt_error(EK_VALUE, 0, "%s: invalid %s", who, kind);
        return;
    default:   /* HANDLE_CLAIM_GONE */
        rt_error(EK_VALUE, 0, "%s: %s handle %d has already been %s",
                 who, kind, id, gone_verb);
        return;
    }
}

/* Raw-index resolve, no generation check. ONLY for the table SCANS (task.c
 * walks 1..HANDLE_TABLE_SIZE-1 to find live tasks); a scan has no handle
 * value in hand, so it has no generation to present. Never call this with an
 * id that came from a program. */
void* handle_lookup_slot(int idx, HandleType type) {
    if (!eigs_current) return NULL;
    if (idx <= 0 || idx >= HANDLE_TABLE_SIZE) return NULL;
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->handle_mutex);
    void *ptr = NULL;
    if (st->handle_table[idx].ptr != NULL && st->handle_table[idx].type == type)
        ptr = st->handle_table[idx].ptr;
    pthread_mutex_unlock(&st->handle_mutex);
    return ptr;
}

/* #1146 (1): the CLAIM step. Resolve and DETACH in one hold of handle_mutex,
 * so the resource has exactly one owner no matter how many callers hold the
 * handle. thread_join then runs pthread_join UNLOCKED on a tid nobody else
 * can reach. Before this, two joiners both passed handle_lookup and both
 * called pthread_join on one tid: POSIX undefined behaviour, and on glibc the
 * second never wakes — the process HUNG, 3/3 runs on this box (7/7 across two
 * reviewers on the issue). The loser also went on to read the freed handle. */
void* handle_claim(int id, uint32_t gen, HandleType type, int *why) {
    if (why) *why = HANDLE_CLAIM_GONE;
    if (!eigs_current) return NULL;
    if (id <= 0 || id >= HANDLE_TABLE_SIZE) return NULL;
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->handle_mutex);
    EigsHandleSlot *sl = &st->handle_table[id];
    void *ptr = NULL;
    if (sl->ptr == NULL) {
        if (why) *why = HANDLE_CLAIM_GONE;
    } else if (sl->gen != gen) {
        if (why) *why = HANDLE_CLAIM_STALE;
    } else if (sl->type != type) {
        if (why) *why = HANDLE_CLAIM_TYPE;
    } else {
        ptr = sl->ptr;
        sl->ptr = NULL;            /* detached: no second claimant exists */
        if (why) *why = HANDLE_CLAIM_OK;
    }
    pthread_mutex_unlock(&st->handle_mutex);
    return ptr;
}

void handle_release(int id, uint32_t gen) {
    if (!eigs_current) return;
    if (id <= 0 || id >= HANDLE_TABLE_SIZE) return;
    EigsState *st = eigs_current->state;
    pthread_mutex_lock(&st->handle_mutex);
    /* Generation-checked: releasing through a STALE handle would free a slot
     * its current owner is still using — the write half of the #1146 (2) ABA. */
    if (st->handle_table[id].gen == gen)
        st->handle_table[id].ptr = NULL;
    pthread_mutex_unlock(&st->handle_mutex);
}
