/*
 * EigenScript Language Runtime — public header.
 * Core types, parser, evaluator, and value constructors.
 * Extension types live in private headers (ext_http_internal.h, ext_db_internal.h).
 */

#ifndef EIGENSCRIPT_H
#define EIGENSCRIPT_H

/* Recycling-layer switches (#1665). Each bypasses exactly one pool so a
 * measurement can price it in isolation (the per-layer decision in #1665's
 * pre-registered rule). The rule removed the Env freelist and the bump arena;
 * the two layers it kept remain switchable. The union flag EIGS_POOL_OFF
 * defines both; the default build (none defined) is the pooled baseline. The
 * call sites below test the per-layer macros only — never EIGS_POOL_OFF
 * directly — so this is the single point of truth for the union.
 *   EIGS_POOL_OFF_NUM     — Value NUM freelist (free_value/make_float/recycle_intermediate)
 *   EIGS_POOL_OFF_CALLENV — call-env recycling (vm_park_call_env/vm_take_call_env) */
#ifdef EIGS_POOL_OFF
#  ifndef EIGS_POOL_OFF_NUM
#    define EIGS_POOL_OFF_NUM
#  endif
#  ifndef EIGS_POOL_OFF_CALLENV
#    define EIGS_POOL_OFF_CALLENV
#  endif
#endif

/* #2754 test hook, never in a shipping build: EIGS_TEST_HOOK_UNDERARITY turns
 * OFF the binds of unsent parameters that #1661 added at every call entry, so
 * the #1661-class fixture (suite section [0fgd], `make underarity-hooks`) can
 * ask which checked build notices a call entry that forgets them. Each
 * skipped bind is counted by eigs_underarity_hook_skip (vm.c); `recycled`
 * says whether the entry was a recycled call env. */
#ifdef EIGS_TEST_HOOK_UNDERARITY
void eigs_underarity_hook_skip(int skipped, int recycled);
#endif

/* Extension flags — set to 0 to compile a minimal language-only binary.
 * Override at compile time: gcc -DEIGENSCRIPT_EXT_HTTP=0 ... */
#ifndef EIGENSCRIPT_EXT_HTTP
#define EIGENSCRIPT_EXT_HTTP 1
#endif
#ifndef EIGENSCRIPT_EXT_DB
#define EIGENSCRIPT_EXT_DB 1
#endif
#ifndef EIGENSCRIPT_EXT_AUTH
#define EIGENSCRIPT_EXT_AUTH 1
#endif
#ifndef EIGENSCRIPT_EXT_GFX
#define EIGENSCRIPT_EXT_GFX 0
#endif
/* Raw TCP sockets on the trace tape (#414). Default OFF like GFX: in no
 * default build — `make server` opts in (src/ext_net.c). */
#ifndef EIGENSCRIPT_EXT_NET
#define EIGENSCRIPT_EXT_NET 0
#endif
/* DEFLATE decompression (`inflate` via the system zlib, -lz). Default OFF
 * like GFX: the minimal build stays zero-dependency — the four builtins
 * stay registered but raise "compiled without zlib support" until
 * `make zlib` opts in (same EIGENSCRIPT_EXT_* gating mechanism as http). */
#ifndef EIGENSCRIPT_EXT_ZLIB
#define EIGENSCRIPT_EXT_ZLIB 0
#endif

/* Freestanding profile (docs/internals/FREESTANDING.md) — the no-libc/EigenOS
 * carve-out. Compiles out everything that needs a host OS beyond the
 * HAL roots + mini-libc/libm allowlist (tools/freestanding_allowlist.txt):
 * filesystem builtins (incl. load_file/import), subprocess, terminal raw
 * mode, libc regex (route to EigenRegex's regex_compat), the trace-tape
 * file sinks, and the JIT (interpreter-only; exec pages are a deferred
 * HAL root). Gated in CI by tools/freestanding_check.sh. The entry point
 * is eigs_embed.h, not main.c. */
#ifndef EIGENSCRIPT_FREESTANDING
#define EIGENSCRIPT_FREESTANDING 0
#endif

/* The JIT is x86-64-only, compiled out when forced off or freestanding
 * (executable pages are a deferred HAL root). All arch gates in jit.c /
 * vm.c go through this so availability cannot drift. */
#if defined(__x86_64__) && !EIGENSCRIPT_FREESTANDING && !(defined(EIGENSCRIPT_JIT_FORCE_OFF) && EIGENSCRIPT_JIT_FORCE_OFF)
#define EIGS_JIT_ENABLED 1
#else
#define EIGS_JIT_ENABLED 0
#endif

/* EIGS_POISON (`make poison`): fill memory the allocator stack hands out
 * fresh or parks dirty with 0xAA instead of leaving it zero/stale. Hosted
 * glibc hands back zero pages, so an uninitialized read is a benign 0 here
 * but wild garbage on a non-glibc substrate (the EigenOS freestanding port)
 * — a layout-sensitive heisenbug class the sanitizer gates can't see (MSan
 * is deferred). Poison makes the read deterministic on every layout, so the
 * hosted suite names it. Sites: xmalloc fresh blocks, xrealloc grown tails.
 * xcalloc and the NUM freelist zero-fill by documented contract
 * and stay untouched. Pairs with
 * MALLOC_PERTURB_ (raw malloc/realloc sites) at suite time. Zero cost off. */
#ifdef EIGS_POISON
#define EIGS_POISON_BYTE 0xAA
#define EIGS_POISON_MEM(p, n) memset((p), EIGS_POISON_BYTE, (n))
#else
#define EIGS_POISON_MEM(p, n) ((void)0)
#endif

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include <stdint.h>
#include <stddef.h>   /* offsetof — the VAL_STR payload/length overlay assert */
#include <limits.h>
#include <setjmp.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <dirent.h>
#include <pthread.h>   /* EigsState carries the per-state lock — see below */
#include <fcntl.h>
#include <time.h>
#include <poll.h>
#include <regex.h>
#include "float_int.h"
#include "int_narrow.h"
/* The name the f-string lowering calls to convert an interpolated value
 * (#1322). `#` starts a comment, so no identifier the lexer produces from
 * user text can contain it: user code cannot bind, shadow or look up this
 * name, and a user binding of `str` no longer reaches f-strings. The leading
 * `_` keeps it module-private, so `M["_#fstr"] is v` never writes through to
 * a module env. register_builtins binds it to builtin_str. */
#define EIGS_FSTR_CONV_NAME "_#fstr"

/* THE predicate for "a runtime-internal binding name no user source can
 * spell" (#1322). Every site that surfaces binding names to a person or a
 * tool (lint suggestions, REPL completion, --api, dumps, diagnostics) skips
 * such names, and every door that binds or looks up a binding by a STRING
 * (embed API, observer-window builtins, assembled bytecode) refuses them.
 * The class is "contains `#`": the lexer can never produce that in an
 * identifier, because `#` starts a comment. */
static inline int eigs_name_is_reserved(const char *name) {
    return name && strchr(name, '#') != NULL;
}

/* Compare the suffixes after the first difference. The linter uses
 * ordinary edit distance, while module hints also count an adjacent swap. */
static inline int eigs_name_one_edit(const char *a, const char *b, int swaps) {
    while (*a && *a == *b) { a++; b++; }
    if (!*a) return *b && !b[1];
    if (!*b) return !a[1];
    if (!strcmp(a + 1, b + 1) || !strcmp(a + 1, b) || !strcmp(a, b + 1))
        return 1;
    return swaps && a[0] == b[1] && a[1] == b[0] && !strcmp(a + 2, b + 2);
}

/* ---- Language limits ---- */

/* Token storage grows on demand in lexer.c and has no fixed token count. */
#define MAX_INDENT      64
#define MAX_VARS        512   /* lint-only; Env uses dynamic arrays */
#define ENV_INIT_CAP    16
/* The loop machinery binds two implicit names into the *function* env at
 * runtime (__loop_iterations__, __loop_exit__ — vm.c) that local_count does
 * not account for. env_reserve_slots reserves this much extra CAPACITY (not
 * count) so a loop in a body whose local_count sits exactly at a power-of-two
 * boundary can't realloc env->values mid-execution. That realloc frees the
 * array the JIT's %r12 (fn_env->values) cache points at — a use-after-free the
 * re-entrant sandbox_run/vm_execute churn turns into "cannot index num" (#291). */
#define ENV_LOOP_BIND_HEADROOM 2
#define MAX_LIST        100000
#define MAX_PARAMS      16
#define MAX_MATCH_CASES 64

/* #1758 R1.3: a source number retains its literal kind through lexing and
 * parsing. Decimal integers outside int64 are floats; hex integers must fit 64 bits. */
typedef struct {
    int is_int;
    union { int64_t i64; double f64; } value;
} EigsNum;

/* ---- Tokenizer ---- */

typedef enum {
    TOK_NUM, TOK_STR, TOK_IDENT,
    /* Word keywords: TOK_IS..TOK_LOCAL must stay contiguous — the parser's
     * tok_is_dot_key accepts the whole run as dict field names after `.`. */
    TOK_IS, TOK_OF, TOK_DEFINE, TOK_AS,
    TOK_IF, TOK_ELSE, TOK_ELIF, TOK_LOOP, TOK_WHILE,
    TOK_RETURN, TOK_AND, TOK_OR, TOK_NOT,
    TOK_FOR, TOK_IN, TOK_NULL, TOK_TRUE, TOK_FALSE,   /* #1637: inside the run, so `d.true` stays a field */
    TOK_WHAT, TOK_WHO, TOK_WHEN, TOK_WHERE, TOK_WHY, TOK_HOW,
    TOK_PREV, TOK_AT,
    TOK_CONVERGED, TOK_STABLE, TOK_IMPROVING, TOK_OSCILLATING, TOK_DIVERGING, TOK_EQUILIBRIUM, TOK_CHAOTIC,
    TOK_TRY, TOK_CATCH, TOK_BREAK, TOK_CONTINUE, TOK_IMPORT,
    TOK_MATCH, TOK_CASE,
    TOK_UNOBSERVED,
    TOK_REPORT, TOK_REPORT_VALUE,
    TOK_LOCAL,
    TOK_PLUS, TOK_MINUS, TOK_STAR, TOK_SLASH, TOK_PERCENT,
    TOK_LT, TOK_GT, TOK_LE, TOK_GE, TOK_EQ, TOK_NE, TOK_ASSIGN,
    TOK_LPAREN, TOK_RPAREN, TOK_LBRACKET, TOK_RBRACKET,
    TOK_COMMA, TOK_COLON, TOK_DOT,
    TOK_LBRACE, TOK_RBRACE,
    TOK_PIPE, TOK_ARROW,
    TOK_AMP, TOK_BITOR, TOK_CARET, TOK_SHL, TOK_SHR, TOK_TILDE,
    TOK_PLUS_EQ, TOK_MINUS_EQ, TOK_STAR_EQ, TOK_SLASH_EQ, TOK_PERCENT_EQ,
    TOK_AMP_EQ, TOK_BITOR_EQ, TOK_CARET_EQ, TOK_SHL_EQ, TOK_SHR_EQ,
    TOK_NEWLINE, TOK_INDENT, TOK_DEDENT,
    TOK_EOF,
    TOK_SLASH_SLASH, TOK_SLASH_SLASH_EQ /* #1758 N4/Q6: append; existing token IDs stay fixed */
} TokType;

typedef struct {
    TokType type;
    EigsNum number;
    char *str_val;
    size_t str_len; /* decoded bytes, independent of source span */
    int line;
    int col;    /* 0-based column offset */
    int len;    /* source lexeme length (for spans: semantic tokens, hover) */
    unsigned char synth;  /* 1 = synthesized by f-string lowering: no source
                           * span of its own; position consumers skip it (#1244) */
} Token;

typedef struct {
    Token *tokens;
    int count;
    int capacity;
    /* Exact source byte ranges occupied by literals.  The formatter consumes
     * these instead of maintaining a second string/f-string scanner. */
    struct LexLiteralSpan *literal_spans;
    int literal_count;
    int literal_capacity;
    int *line_depths;            /* -1: blank/literal/continuation; <-1: comment */
    int line_depth_count;
    int indent_exceeded;
} TokenList;

typedef struct LexLiteralSpan {
    size_t start;
    size_t end;                 /* exclusive */
} LexLiteralSpan;

/* ---- AST ---- */

typedef enum {
    AST_NUM, AST_STR, AST_IDENT, AST_NULL,
    AST_BINOP, AST_UNARY, AST_ASSIGN, AST_RELATION,
    AST_IF, AST_LOOP, AST_FUNC, AST_RETURN,
    AST_BLOCK, AST_LIST, AST_INDEX, AST_LISTCOMP, AST_FOR,
    AST_PROGRAM,
    AST_INTERROGATE, AST_PREDICATE,
    AST_TRY, AST_DICT, AST_DOT, AST_BREAK, AST_CONTINUE, AST_DOT_ASSIGN, AST_IMPORT,
    AST_MATCH, AST_LAMBDA, AST_UNOBSERVED, AST_INDEX_ASSIGN, AST_LIST_PATTERN_ASSIGN,
    AST_SLICE,
    AST_BOOL      /* #1637: `true`/`false`; the value is data.boolean (1 or 0) */
} ASTType;

typedef struct ASTNode ASTNode;
typedef struct Env Env;
typedef struct EnvInternTable EnvInternTable;
typedef struct EnvInternRef EnvInternRef;

struct ASTNode {
    ASTType type;
    size_t str_len; /* AST_STR only */
    int line;
    int col;    /* 0-based column offset */
    uint32_t name_hash; /* cached hash for identifier/name-bearing nodes */
    uint8_t parenthesized; /* expression was written as ( expr ) — a
                            * parenthesized literal list is a single call
                            * argument, never spread (#355) */
    union {
        EigsNum number;
        int boolean;
        char *str;
        struct { char *name; } ident;
        struct { char op[4]; ASTNode *left; ASTNode *right; uint8_t synth; } binop; /* synth: f-string `+` (#1425) */
        struct { char op[4]; ASTNode *operand; } unary;
        struct { char *name; ASTNode *expr; int local_only; } assign;
        struct { ASTNode *left; ASTNode *right; } relation;
        struct { ASTNode *cond; ASTNode **if_body; int if_count; ASTNode **else_body; int else_count; } cond;
        struct { ASTNode *cond; ASTNode **body; int body_count; } loop;
        struct { char *name; char **params; int *param_lines; int *param_cols; ASTNode **param_defaults; int param_count; int first_default; ASTNode **body; int body_count; } func;
        struct { ASTNode *expr; } ret;
        struct { ASTNode **stmts; int count; } block;
        struct { ASTNode **elems; int count; } list;
        struct { ASTNode *target; ASTNode *index; } index;
        struct { ASTNode *expr; char *var; ASTNode *iter; ASTNode *filter; } listcomp;
        struct { char *var; ASTNode *iter; ASTNode **body; int body_count; int header_line; } forloop;
        struct { ASTNode **stmts; int count; } program;
        /* #868: `at_expr` is a source line, `when_expr` an assignment ordinal.
         * At most one is ever non-NULL — the parser takes whichever qualifier
         * it sees and there is no form carrying both. */
        struct { int kind; ASTNode *expr; ASTNode *at_expr; ASTNode *when_expr; } interrogate;
        struct { int kind; } predicate;
        struct { ASTNode **try_body; int try_count; char *err_name; ASTNode **catch_body; int catch_count; int catch_line; } trycatch;
        struct { ASTNode **keys; ASTNode **vals; int count; } dict;
        struct { ASTNode *target; char *key; } dot;
        struct { ASTNode *target; char *key; ASTNode *expr; char compound_op[4]; } dot_assign;
        struct { ASTNode *target; ASTNode *index; ASTNode *expr; char compound_op[4]; } index_assign;
        struct { char *module_name; } import;
        struct { ASTNode *expr; ASTNode **patterns; ASTNode ***bodies; int *body_counts; int case_count; } match;
        struct { char **params; int param_count; ASTNode *body; } lambda;
        struct { char **names; uint32_t *name_hashes; int name_count; ASTNode *expr; } list_pattern_assign;
        struct { ASTNode *target; ASTNode *start; ASTNode *end; } slice; /* start/end NULL = omitted */
    } data;
};

/* ---- Value types ---- */

typedef enum {
    /* #1758 R1.2a: a double. A number Value is a VAL_FLOAT or a
     * VAL_INT; `type of` says "num" for both (decision (B)). */
    VAL_FLOAT, VAL_STR, VAL_LIST, VAL_FN, VAL_BUILTIN, VAL_NULL,
    /* #1690: preserve surviving tags; #1758 appends VAL_INT below. */
    VAL_DICT = 7, VAL_BUFFER, VAL_TEXT_BUILDER,
    /* #1637: a distinct boolean. Two immortal singletons (make_bool); the
     * slot layer carries it as the TAG_BOOL immediate. Arithmetic on it and
     * `==` against a number raise. */
    VAL_BOOL,
    /* #1758: an exact int64. Stack/container slots use an SMI when it fits;
     * the Value API and out-of-SMI values use make_int (design 2.1). */
    VAL_INT,
    VAL_BYTES, VAL_WEAK,
} ValType;

typedef struct Value Value;
typedef Value* (*BuiltinFn)(Value* arg);
/* #1758 R1.2: a number Value is a VAL_FLOAT or a VAL_INT. THE test a number
 * test uses when an int belongs on the same path as a float (a builtin's
 * number test admits an int and reads it through the bridge, design 2.7). */
#define val_is_number(v)  ((v)->type == VAL_FLOAT || (v)->type == VAL_INT)
/* A rounded integer can equal the float even when the two values
 * differ. This slow path only sees integral f, including the upper
 * boundary where (double)INT64_MAX rounds to 2^63. */
static __attribute__((noinline, unused)) int eigs_cmp_wide_tie(int64_t i, double f) {
    int64_t exact;
    if (!FLOAT_TO_INT_TRUNC_CHECKED(f, int64_t, &exact)) return -1;
    return (i > exact) - (i < exact);
}

/* #1758 N2 (design 7): -1, 0 or 1 for i < f, i == f, i > f,
 * and 2 for unordered. Conversion to binary64 preserves order with
 * respect to every representable f except for ties. */
static inline int eigs_cmp_int_float(int64_t i, double f) {
    double d = (double)i;
    if (d < f) return -1;
    if (d > f) return 1;
    if (f != f) return 2;
    if (i >= -INT64_C(9007199254740992) && i <= INT64_C(9007199254740992)) return 0;
    return eigs_cmp_wide_tie(i, f);
}

/* #1637 round 4: the ONE raw way into a Value's number (an lvalue: also the
 * write). Only for a Value whose type is proven (VAL_FLOAT for the double,
 * VAL_INT for the int64), in a function listed in tools/num_read_allowlist.txt
 * with its use count. Everything else uses eigs_float_arg / eigs_list_float /
 * eigs_opt_float. VAL_F64_OFFSET is the double member for JIT-emitted loads and
 * stores (#1758 R1.2). */
#define VAL_F64_RAW(v)  ((v)->data.f64_)
#define VAL_I64_RAW(v)  ((v)->data.i64_)
#define VAL_F64_OFFSET  (EIGS_NARROW(int32_t, offsetof(Value, data.f64_)))

/* EigsSlot union — full inline helpers in value_slot.h, which is
 * included below after the Value struct is fully declared. We need the
 * raw union here because Env::values is EigsSlot*. */
#ifndef EIGENSCRIPT_EIGSSLOT_UNION_DEFINED
#define EIGENSCRIPT_EIGSSLOT_UNION_DEFINED
typedef union { double d_; uint64_t u; } EigsSlot;
#endif

/* Hash index for O(1) variable lookup.  Sits alongside the linear
 * names/values arrays so iteration order and env_decref are unchanged. */
#define ENV_HASH_INIT_CAP 32  /* must be power of 2 */

typedef struct {
    uint32_t *hashes;       /* hash of name */
    int      *indices;      /* index into Env::names/values, or -1 */
    uint32_t *generations;  /* per-slot generation marker */
    int       mask;         /* capacity - 1 (for & masking) */
    uint32_t  generation;   /* current generation; slot is occupied iff generations[i] == this */
} EnvHash;

/* #262: slot-keyed observer state — the ONLY observer model. Keyed to a
 * variable BINDING (env + slot index), not the recyclable Value object, so
 * aliasing/temp-built iterates track their own trajectory. The per-Value
 * observer fields were removed in Step E. See issue #262. */
typedef struct ObserverNumber {
    double value;
    int64_t integer;
    uint8_t is_int;
} ObserverNumber;

typedef struct ObsSnapshot {
    ObserverNumber where, why;
    double how, best;
    double ent_entropy, ent_dH, ent_last_entropy;
    uint8_t numeric, has_step, best_used, since;
} ObsSnapshot;


typedef struct ObserverSlot {
    double  ent_entropy, ent_last_entropy, ent_dH, ent_prev_dH;
    int     obs_age;
    double *dh_window;          /* lazily allocated ring of dH values; dh_cap deep */
    uint8_t dh_window_head, dh_window_count;
    uint8_t used;               /* 1 once this slot has been observed */
    /* #294 value-signal channel: the entropy window above tracks
     * entropy(value) — a lossy proxy that goes flat in mid-magnitude regions
     * (so a real value-oscillation reads "stable"). This parallel window tracks
     * the value's OWN relative step (#1045: Δv / max(|v|, |v_prev|, scale)),
     * so `report_value of x` classifies the value trajectory directly. Same
     * windowed logic/thresholds as the entropy channel; only the observed
     * signal differs. */
    double  last_value;         /* last observed numeric value (Δv source) */
    double *v_rel;           /* lazily allocated ring of relative steps; v_cap deep */
    double *v_raw;          /* #422 raw deltas (Δv un-normalized), same head/count:
                                 * the non-vanishing-step signal that catches additive
                                 * runaway and sub-deadband oscillation, both of which
                                 * relative normalization erases */
    ObserverNumber *v_values; /* W+1 inputs, at least 17 for recurrence */
    uint8_t values_head, values_count, values_cap;
    uint8_t *v_exact;       /* exact int64 difference, per step */
    int64_t last_int, last_step_int;
    uint8_t last_is_int;
    double best;
    uint8_t best_used, since; /* since saturates beyond the maximum window */
    uint8_t v_window_head, v_window_count;
    /* #1044: ring CAPACITIES (what is allocated) and the per-binding window
     * OVERRIDE (what the classifiers read). The depth a slot classifies over
     * is observer_slot_window(s): win_override when nonzero, else the
     * default depth OBSERVER_WINDOW_N. Only a trajectory snapshot handed
     * to classify can supply another depth (#2198). A ring
     * is allocated at that depth on first push (the value rings at the
     * second number if the first is finite, at least the first's depth)
     * and re-grown (samples preserved, oldest first) when the depth in
     * force exceeds the capacity;
     * a depth SMALLER than the capacity simply reads the newest `depth`
     * samples. The input ring also retains enough values to check
     * recurrence without widening any of the step windows. */
    uint8_t v_cap, dh_cap;
    uint8_t win_override;       /* 0 = follow the state default */
    uint8_t v_used;             /* 1 once a numeric value has been recorded */
    uint8_t v_last;             /* #861: 1 iff the MOST RECENT observed
                                 * assignment was numeric. The predicates and
                                 * `report` route to the value channel exactly
                                 * when this is set — a binding rebound from
                                 * number to string falls back to the entropy
                                 * channel instead of answering from a stale
                                 * numeric trajectory. */
    /* #1992 equality route for non-numeric convergence predicates. The
     * retained value is the preceding assignment snapshot; eq_window records
     * whether each successive pair compared equal with the language's `==`.
     * Entropy remains recorded above for report/trajectory diagnostics. */
    Value   *eq_last;
    const Value *eq_identity_last; /* non-owning identity token for fn/builtin */
    uint8_t *eq_window;
    uint8_t  eq_window_head, eq_window_count, eq_cap;
    uint8_t  eq_seen;             /* non-numeric route active, even if refused */
} ObserverSlot;

struct Env {
    char *module_name;  /* owned import name on module roots only */
    char **names;
    EigsSlot *values;   /* slot-typed bindings (immediates live in-place) */
    int *assign_counts; /* per-slot assignment counter for 'when is' */
    int count;
    int capacity;
    Env *parent;        /* lexical parent; an OWNED reference (env_incref'd
                         * by env_new, dropped by env_decref's destructor) */
    int captured;
    /* #959: set on a per-iteration `for`-loop env (OP_LOOP_ENV_FRESH). `is`
     * is outward-mutable — a name not bound in any enclosing scope creates
     * its binding in the ENCLOSING scope — but the create path used the
     * STARTING env, which inside a for body is this per-iteration env, so
     * the binding died with the iteration. That made `for` the only block
     * form whose first-bindings do not escape (`if` and `loop while` create
     * no env, so theirs land in the enclosing scope), and it broke a
     * downstream consumer at a pin bump. env_binding_home (vm.c) walks past
     * these. `local` is unaffected — it is a different opcode. */
    unsigned char is_loop_env;
    /* #1161: "this env is reachable from more than one thread", the ONE
     * predicate behind every MT-only env guard (env_mt_shared). It used to be
     * spelled `parent == NULL`, which is true of the sealed root envs and
     * FALSE of every imported module's namespace env — `env_new(g_global_env)`
     * has a parent — so the #607 lock never engaged for a module namespace and
     * two workers doing `M.new_field is v` grew names[]/slots[] with no lock
     * (realloc under a reader: 61 ThreadSanitizer reports and a SIGSEGV on the
     * 2,000-fields-per-worker repro, 5/5 crashes on the release binary).
     * Set at creation for a root env and by env_mark_shared for a module
     * namespace; env_new assigns it explicitly. */
    unsigned char mt_shared;
    /* #3242: under the module lock, allow doubling on the next observer
     * growth only after a request close to the current capacity. */
    unsigned char obs_grow_geometric;
    int env_refcount;   /* honest owner count: creator/frame + closures
                         * (make_fn) + child envs (parent link) + a chunk's
                         * parked env_cache. 0 -> destroyed. */
    uint64_t binding_version; /* seeded at birth and bumped on new-binding adds;
                               * used by VM inline caches to detect shadowing.
                               * #1674 round 2: 64-bit (was uint32). Seeded at
                               * birth from a process-wide monotonic counter
                               * (see env_new / env_decref in eigenscript.c); the
                               * width removes the uint32-wrap ABA the round-1
                               * seed left as residual (~2^32 env births). */
    /* Cycle-collector registry of captured envs (intrusive list; see
     * gc_collect_cycles in eigenscript.c and docs/internals/CLOSURE_CYCLE_GC.md). */
    Env *gc_next;
    Env *gc_prev;
    unsigned char in_gc_list;
    EnvHash hash;
    /* Counted non-node leaf owners for borrowed binding names. */
    EnvInternRef *intern_refs;
    /* #262 Phase-1: self-managed slot-keyed observer array (own capacity,
     * grown in observer_slot_update; freed/reset at env teardown). NULL
     * until the first shadow observation under EIGS_OBS_SHADOW. */
    struct ObserverSlot *obs;
    int obs_cap;
    /* #607: blocks retired during multithreaded module-env growth — a
     * worker thread may still hold a post-resolve pointer into the old
     * names/values/assign_counts/bucket arrays, so grows under MT publish
     * fresh copies and park the old blocks here instead of freeing them.
     * Freed when the env is destroyed. */
    void **retired;
    int retired_count, retired_cap;
};

/* One owner for the target and one per weak handle. The back pointer is
 * borrowed, so this record never adds a cycle-collector edge. `witness`
 * (#3116) is the chain of edges the last weak read followed to prove the
 * target live; it owns no reference and is freed with the slot. */
struct WeakWitness;
typedef struct {
    Value *target;
    int64_t key;
    uint32_t owners;
    uint32_t next_free;
    struct WeakWitness *witness;
} ObjectIdentity;

struct Value {
    ValType type;
    /* Zero on ordinary values. Fits the hosted gap before the payload.
     * A weak handle stores the same slot number as its target. */
    uint32_t identity_slot;
#if EIGENSCRIPT_FREESTANDING
    /* The HAL provides word exchange but no byte exchange. */
    uint32_t gc_buffered;
#endif
    union {
        /* #1637 round 4: renamed so no unchecked read compiles. A Value's
         * number is read through the checking accessors (eigs_float_arg,
         * eigs_list_float, eigs_opt_float), which raise on a bool or any other
         * non-number, or through VAL_F64_RAW where the type is already
         * proven -- and every VAL_F64_RAW use sits in a function on the
         * reviewed list tools/num_read_allowlist.txt, pinned by count
         * (tools/num_read_check.sh). */
        double f64_;    /* VAL_FLOAT (#1758 R1.2a) */
        int64_t i64_;   /* VAL_INT (#1758) */
        int boolean;    /* VAL_BOOL: 0 or 1 (only the two singletons exist) */
        /* VAL_STR payload: NUL-terminated bytes.
         *
         * #1183: the member is `char *const` on purpose. Every other sequence
         * in this union caches its length (list.count, buffer.count,
         * text_builder.len); a string used to be the odd one out, so every
         * `s[i]` bounds-check called strlen(3) over the whole string and a
         * character scan was O(n^2) (39% of ouroboros's lexer runtime was
         * __strlen_sse2). The length now lives in `strv.len` right next to
         * the pointer — and `const` here is what keeps the two in lockstep:
         * `v->data.str = p` no longer COMPILES, so a new construction site
         * cannot silently skip the length. Writes go through val_str_set()
         * below; reads stay spelled `v->data.str` at all ~270 sites. */
        char *const str;
        /* The same pointer as `str` (offset 0, identical type — pinned by the
         * _Static_assert under this struct) plus its byte count. Writing
         * this member and reading `str` is union type-punning, which both GCC
         * and Clang document as supported when the access goes through the
         * union object, as it does everywhere here. */
        struct { char *ptr; size_t len; } strv;
        /* Only mutable payloads carry a worker id. The dict uses the gap
         * before its hash on LP64, preserving the sandbox charge per Value.
         * The id changes only on adoption of an unpublished private copy. */
        struct { EigsSlot *items; int count; int capacity; uint32_t owner; } list;   /* #1665 arm D: slot storage, src/container.h */
        struct { char *name; char **params; uint32_t *param_hashes; int param_count; ASTNode **body; int body_count; Env *closure; EnvInternTable *param_intern_tbl; } fn;
        /* Registration identity belongs to the value. The same C function
         * can be registered under different names and replay policies. */
        /* `host` marks eigs_register_function*: its result is checked for
         * the calling thread (#3109) on the cold path below. */
        struct { BuiltinFn builtin; char *tape_name; /* owned by the registered builtin, NULL for live calls */ unsigned char host; };
        /* count is live entries; used includes order-array tombstones. */
        struct { char **keys; EigsSlot *vals; int count; int used; int capacity; uint32_t owner; EnvHash hash; EnvInternRef *intern_refs; } dict;
        struct { uint8_t *data; int count; uint32_t owner; } bytes;
        struct { double *data; int count; int rows, cols; uint32_t owner; } buffer;  /* rows==0 => unshaped 1-D (count is length); rows>0 => 2-D, rows*cols==count */
        struct { char *data; size_t len; size_t cap; int parts; uint32_t owner; } text_builder;
    } data;
    /* #262 Step E: observer state (entropy/dH/window/obs_age/dirty) lived here
     * in the value-path model; it now lives only on the per-binding Env slot
     * (ObserverSlot). The Value carries no observer state. */
    int refcount;       /* reference counting GC: 0 = unmanaged, >0 = tracked */
#if !EIGENSCRIPT_FREESTANDING
    /* #307: Bacon-Rajan "possible root" flag. Set when a LIST/DICT that lost a
     * ref (but isn't dead) is parked on the value-candidate buffer for the next
     * cycle collection; cleared when the buffer is drained. Lives in the
     * struct's tail padding (no size change) and is zero-initialized by every
     * Value allocator (xcalloc / freelist reuse memset). */
    unsigned char gc_buffered;
#endif
    /* #1057: 1 iff this VAL_DICT is a module NAMESPACE — the value `import M`
     * binds. Such a dict is a LIVE VIEW of the module's Env: field reads
     * refresh from the module binding, field writes go through to it. The
     * Env* backref lives in a side table (eigs_module_ns_env) so struct Value
     * does not grow; this byte sits in the struct's existing tail padding and
     * is what makes the common (non-namespace) dict path a single byte test —
     * including in the JIT's inline dict-cache probe, which bails on it. */
    unsigned char module_ns;
    /* 1 iff this dictionary has a private-name registry record. Object-local
     * fast rejection: unrelated Value destruction never takes its mutex. */
    unsigned char intern_private;
    /* Zero for data, HandleType + 1 for runtime-issued handles. Keep
     * provenance even after close or reuse of the registry entry.
     * A tagged dictionary has an extended allocation with its id and generation. */
    unsigned char handle_kind;
};

/* #1183: the `str` / `strv.ptr` overlay is the whole mechanism — pin it at
 * compile time rather than trusting the union layout. The size assert is the
 * second half of the claim: caching the length cost ZERO extra bytes in the
 * union on every pointer width (`sizeof(strv) <= sizeof(fn)`). "The union is
 * sized by `fn`" is a 64-bit accident (on ILP32 `dict` is larger); the pages.yml
 * wasm32 build broke on that wording since #1185. */
_Static_assert(offsetof(Value, data.str) == offsetof(Value, data.strv.ptr),
               "VAL_STR payload and its cached length must overlay at offset 0");
_Static_assert(sizeof(((Value *)0)->data.str) == sizeof(((Value *)0)->data.strv.ptr),
               "VAL_STR payload pointer and strv.ptr must be the same type");
_Static_assert(sizeof(((Value *)0)->data.strv) <= sizeof(((Value *)0)->data.fn),
               "cached string length must fit in the union without growing it past `fn` on any pointer width — #1183");

/* #1665 follow-up: ASan stale-read detectors for the two recycling pools the
 * per-layer rule kept (the Value NUM freelist and call-env recycling). A
 * recycled object stays "allocated" to ASan, so a read of a parked object was
 * invisible (#1661 was one, tripped only by the JIT). Under AddressSanitizer
 * the parked object is POISONED while it sits in the pool and unpoisoned when
 * the pool hands it back out, so a stale read reports
 * use-after-poison at the reading instruction. Compiled only when the
 * compiler instruments for ASan; every other build expands these to nothing,
 * so release objects are byte-identical.
 *
 * Parked NUM (free_value / recycle_intermediate -> make_float): the whole Value
 * is poisoned EXCEPT the link word, the sizeof(Value *) bytes the freelist
 * threads its next pointer through (EIGS_NUM_LINK). Only the pool's own push,
 * pop (make_float) and drain (eigs_thread_drain_caches) touch those bytes. In
 * every other build the link overlays the number itself (offset
 * offsetof(Value, data)), which would leave a stale NUMBER read -- the
 * commonest stale read of a recycled NUM -- undetectable; so under ASan the
 * link moves one double further into the union, to bytes
 * [offsetof(Value, data) + 8, offsetof(Value, data) + 16) (16..24 on LP64,
 * the strv.len / list.count+capacity word, meaningless for a NUM). `type`,
 * the number, `refcount`, the rest of the union and the tail flags are all
 * poisoned, so a stale v->type check, number read, or incref/decref on a
 * recycled NUM is reported. Release keeps the old offset: same bytes.
 *
 * Parked call env (vm_park_call_env -> vm_take_call_env, chunk->env_cache):
 * values[], names[], assign_counts[] (capacity entries each), the three hash
 * arrays (mask + 1 entries each) and the Env struct are poisoned, EXCEPT the
 * `parent` field, which vm_take_call_env reads to decide whether the parked
 * env matches the callee's closure. The pool's other legitimate readers --
 * the cycle collector (it walks chunk -> env_cache as an owned edge) and
 * chunk_free (it drops the parked ref) -- unpoison before they touch it. */
#if defined(__SANITIZE_ADDRESS__)
#  define EIGS_ASAN_POOL_POISON 1
#  define EIGS_BORROW_GUARD 1
#elif defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define EIGS_ASAN_POOL_POISON 1
#    define EIGS_BORROW_GUARD 1
#  endif
#endif
/* #548: ASan also checks for borrowed direct children beyond the VM scan cap. */
#ifndef EIGS_BORROW_GUARD
#  define EIGS_BORROW_GUARD 0
#endif
#ifdef EIGS_ASAN_POOL_POISON
#  define EIGS_NUM_LINK_OFF (offsetof(Value, data) + sizeof(double))
#else
#  define EIGS_NUM_LINK_OFF offsetof(Value, data)
#endif
/* Address of a parked NUM's freelist link (see above). */
#define EIGS_NUM_LINK(v) ((void *)((char *)(v) + EIGS_NUM_LINK_OFF))
_Static_assert(EIGS_NUM_LINK_OFF + sizeof(Value *) <=
               offsetof(Value, data) + sizeof(((Value *)0)->data),
               "the NUM freelist link must lie inside the data union");
#ifdef EIGS_ASAN_POOL_POISON
#include <sanitizer/asan_interface.h>
_Static_assert(EIGS_NUM_LINK_OFF % 8 == 0 && sizeof(Value) % 8 == 0,
               "NUM park poisoning assumes 8-byte ASan granules around the link word");
static inline void eigs_num_park_poison(Value *v) {
    size_t link = EIGS_NUM_LINK_OFF, link_end = link + sizeof(Value *);
    ASAN_POISON_MEMORY_REGION(v, link);
    ASAN_POISON_MEMORY_REGION((char *)v + link_end, sizeof(Value) - link_end);
}
static inline void eigs_num_park_unpoison(Value *v) {
    ASAN_UNPOISON_MEMORY_REGION(v, sizeof(Value));
}
_Static_assert(offsetof(Env, parent) % 8 == 0,
               "call-env park poisoning keeps `parent` addressable on its own granule");
static inline void eigs_env_park_mark(Env *e, int poison) {
    /* Sizes are read from the struct, so poison it LAST and unpoison it
     * FIRST. */
    if (!poison) ASAN_UNPOISON_MEMORY_REGION(e, sizeof(Env));
    size_t cap = e->capacity > 0 ? EIGS_NARROW(size_t, e->capacity) : 0;
    size_t hcap = e->hash.hashes ? EIGS_NARROW(size_t, e->hash.mask) + 1 : 0;
    void *blk[6] = { e->values, e->names, e->assign_counts,
                     e->hash.hashes, e->hash.indices, e->hash.generations };
    size_t len[6] = { cap * sizeof(EigsSlot), cap * sizeof(char *), cap * sizeof(int),
                      hcap * sizeof(uint32_t), hcap * sizeof(int), hcap * sizeof(uint32_t) };
    for (int i = 0; i < 6; i++) {
        if (!blk[i] || !len[i]) continue;
        if (poison) ASAN_POISON_MEMORY_REGION(blk[i], len[i]);
        else        ASAN_UNPOISON_MEMORY_REGION(blk[i], len[i]);
    }
    if (poison) {
        size_t p = offsetof(Env, parent), p_end = p + sizeof(Env *);
        ASAN_POISON_MEMORY_REGION(e, p);
        ASAN_POISON_MEMORY_REGION((char *)e + p_end, sizeof(Env) - p_end);
    }
}
#  define eigs_env_park_poison(e)   eigs_env_park_mark((e), 1)
#  define eigs_env_park_unpoison(e) eigs_env_park_mark((e), 0)
#else
#  define eigs_num_park_poison(v)   ((void)0)
#  define eigs_num_park_unpoison(v) ((void)0)
#  define eigs_env_park_poison(e)   ((void)0)
#  define eigs_env_park_unpoison(e) ((void)0)
#endif

/* Install a VAL_STR payload. `s` is adopted (the Value frees
 * it) and `n` counts payload bytes excluding the trailing sentinel. This is the ONLY way to write the payload
 * — `v->data.str` is const, so the compiler refuses the alternative. */
static inline void val_str_set(Value *v, char *s, size_t n) {
    v->data.strv.ptr = s;
    v->data.strv.len = n;
}

/* The trailing sentinel is outside the payload. Interior zeroes are data. */
static inline size_t val_str_len(const Value *v) {
#ifdef EIGS_STR_LEN_CHECK
    if (v->data.str ? v->data.str[v->data.strv.len] != 0 : v->data.strv.len != 0)
        abort();
#endif
    return v->data.strv.len;
}

static inline int val_str_cmp(const Value *a, const Value *b) {
    size_t n = val_str_len(a), m = val_str_len(b);
    int cmp = memcmp(a->data.str, b->data.str, n < m ? n : m);
    return cmp ? cmp : (n > m) - (n < m);
}

static inline int val_str_has_nul(const Value *v) {
    return v && v->type == VAL_STR && strlen(v->data.str) != val_str_len(v);
}

/* Window length for the per-Value dH ring buffer. Predicates require
 * a full window (count == OBSERVER_WINDOW_N) for "converged"-class
 * checks and a partial window (count >= 3) for trend-class checks. */
#define OBSERVER_WINDOW_N 10
/* A classify snapshot may specify a custom depth. Motion bands need
 * two samples per half-window and the ring counters are 8-bit. */
#define OBSERVER_WINDOW_MIN 4
#define OBSERVER_WINDOW_MAX 64
/* Fixed observer thresholds and scale. */
#define OBSERVER_DH_ZERO_DEFAULT  0.001
#define OBSERVER_DH_SMALL_DEFAULT 0.01
#define OBSERVER_H_LOW_DEFAULT    0.1
#define OBSERVER_SCALE_DEFAULT    0.001
/* Effective window depth of a slot (see the ObserverSlot comment). */
int observer_slot_window(const struct ObserverSlot *s);

/* #262 Phase-1 prototype slot-keyed observer API (behind EIGS_OBS_SHADOW). */
void observer_slot_update(struct Env *e, int idx, Value *newval);
/* #262 Phase-3 D: slot update from a raw immediate number (no Value needed). */
void observer_slot_update_numeric(struct Env *e, int idx, EigsSlot num);
/* #1049: the elided (`unobserved:`) assignment — value-window sample only,
 * no entropy walk. What the observe ops call when g_unobserved_depth != 0;
 * exported so the AOT runtime can call the same thing instead of skipping. */
void observer_slot_sample(struct Env *e, int idx, Value *newval);
void observer_slot_sample_numeric(struct Env *e, int idx, EigsSlot num);
/* Fast forms for observe opcodes which already proved the observer gate open. */
void observer_slot_sample_gated(struct Env *e, int idx, Value *newval);
void observer_slot_sample_numeric_gated(struct Env *e, int idx, EigsSlot num);
void observer_slot_reset(struct Env *e);
/* Clear every slot and its inner rings, retaining the initialized outer array
 * only when its allocated capacity is no greater than max_retain_cap.
 * A negative limit requests full destruction. */
void observer_slot_reset_bounded(struct Env *e, int max_retain_cap);
/* Observed-loop halting on an explicit env (no VM-frame dependency): one
 * iteration of OP_LOOP_STALL_CHECK / OP_LOOP_CAP_CHECK. Returns 1 when the loop
 * should exit (observer stalled 100 iters, or the absolute cap). Lets the AOT
 * run the same halting as the interpreter/JIT. (vm.c) */
int eigs_loop_stall_step(struct Env *e);
int eigs_loop_cap_step(struct Env *e);
void eigs_loop_enter(struct Env *e);
/* #660 SIGUSR1 live observer dump: `kill -USR1 <pid>` prints one row per
 * live binding (module scope + the dumping thread's live frame) to stderr at
 * the next loop safepoint. The handler (installed by the CLI, SA_RESTART)
 * only sets the flag — no allocation, no I/O; the VM's loop-cap safepoints
 * test-and-clear it and dump from normal thread context. (vm.c) */
extern volatile sig_atomic_t g_eigs_sigusr1_pending;
void eigs_sigusr1_handler(int sig);
/* #660: hold/release the existing #607 module-env lock for the dump's
 * module-scope walk under MT; no-op single-threaded. (eigenscript.c) */
void env_dump_lock(struct Env *e);
void env_dump_unlock(struct Env *e);
/* Implemented in vm.c: drops the last-observed-slot tracker if it points at e
 * (called from observer_slot_reset so a torn-down env can't be read stale). */
void vm_obs_slot_dropped(struct Env *e);
int  observer_slot_converged(const struct ObserverSlot *s);
/* Classify a binding's observer slot as the VM's PREDICATE opcodes do (opaque
 * band, query view, kind dispatch). Exported for the AOT runtime, which must
 * share this implementation rather than copy it (ouroboros#119/#122).
 * require_used: 0 mirrors the bare op, 1 the named ops. */
int  observer_predicate_at(struct Env *e, int idx, int kind, int require_used);
int  observer_slot_equilibrium(const struct ObserverSlot *s);
int  observer_slot_improving(const struct ObserverSlot *s);
int  observer_slot_diverging(const struct ObserverSlot *s);
int  observer_slot_oscillating(const struct ObserverSlot *s);
int  observer_slot_chaotic(const struct ObserverSlot *s);
int  observer_slot_stable(const struct ObserverSlot *s);
/* Classify a slot into a report band (mirrors builtin_report's priority).
 * Returns a static string; NULL if the slot is unusable. */
const char *observer_slot_report(const struct ObserverSlot *s);
/* The entropy-channel classifier without #861 routing — for the explicit
 * `classify of [t, "entropy"]` channel and non-numeric bindings. */
const char *observer_slot_report_entropy(const struct ObserverSlot *s);
/* #294 value-signal report: classify the binding's VALUE trajectory (not its
 * entropy) — "oscillating"/"converged"/"stable"/"moving"/"equilibrium". */
const char *observer_slot_report_value(const struct ObserverSlot *s);
/* Fold one numeric value into the slot's #294 value channel (relative step
 * Δv/(1+|v|)). Exported for the --step tape-stepper (step.c), which rebuilds
 * per-binding trajectories from tape A records through the SAME classifier
 * the language uses — a reimplementation there could silently drift. */
void observer_slot_record_num(struct ObserverSlot *s, EigsSlot v);
static inline int observer_slot_is_numeric(EigsSlot v);
int observer_slot_quiet(const ObserverSlot *s);
void observer_slot_dispose(ObserverSlot *s);
/* #421 trajectory snapshots: capture a slot's observer windows into a plain
 * dict Value that survives a call boundary (`trajectory of x`), and rebuild
 * a classifiable slot from such a dict (`classify of t`). from_trajectory
 * returns 1 + malloc'd windows in *out (caller frees dh/v/vr_window), 0 on
 * a non-trajectory dict — the caller raises, never tolerates silently. */
struct Value *observer_slot_trajectory(const struct ObserverSlot *s);
int observer_slot_from_trajectory(struct ObserverSlot *out, struct Value *dict);

/* ---- Per-thread execution context ---------------------------------
 *
 * EigsThread carries every datum that used to be a __thread global so
 * the runtime can host multiple interpreter states side by side. Set
 * up by eigs_thread_attach (state.h), reachable as `eigs_current` on
 * any OS thread that has entered a state.
 *
 * Hot fields live up front so the compiler can fold the indirection
 * into one FS-relative TLS access — same cost as
 * the legacy direct __thread access. Identifiers used everywhere in
 * the runtime (g_returning, ...) are macros that expand to
 * `eigs_current->field`.
 *
 * The struct is fully transparent to internal TUs; the public
 * embedding API (Phase 10, embed.h) will expose it through accessor
 * functions only, so the field layout can still evolve. */
typedef struct EigsState  EigsState;
typedef struct EigsThread EigsThread;

/* A stop request is immutable after publication. State, attached threads and
 * not-yet-started workers each retain their evaluation scope, so a new host
 * eval cannot erase an older worker's request or reuse its status storage. */
typedef struct EigsExitScope {
    int refs;
    int latched_storage;
    int code;
} EigsExitScope;
struct EigsThreadHandle;
struct VM;
struct EigsJitCache;
struct EigsChunk;
/* Defined in ext_http_internal.h when EIGENSCRIPT_EXT_HTTP is built;
 * forward-decl here so EigsState can carry an opaque pointer without
 * the header (eigenscript.h is included by everything). */
struct EigsHttpServer;

/* Opaque-pointer handle table — one row per outstanding Store/Thread/
 * Channel resource. Sized per-state; index 0 reserved as invalid. */
#define HANDLE_TABLE_SIZE 256

typedef enum {
    HANDLE_STORE,
    HANDLE_THREAD,
    HANDLE_CHANNEL,
    HANDLE_TASK,     /* #408 cooperative task — id-keyed, drained at teardown */
    HANDLE_NET       /* #414 ext_net socket (listener or connection) */
} HandleType;

/* Live resources which make a mid-state replay install unsafe (#1913). */
enum {
    EIGS_LIVE_STORE   = 1u << 0,
    EIGS_LIVE_THREAD  = 1u << 1,
    EIGS_LIVE_CHANNEL = 1u << 2,
    EIGS_LIVE_TASK    = 1u << 3,
    EIGS_LIVE_SOCKET  = 1u << 4,
    EIGS_LIVE_FILE    = 1u << 5,
    EIGS_LIVE_GFX     = 1u << 6,
    EIGS_LIVE_AUDIO   = 1u << 7,
    EIGS_LIVE_DATABASE = 1u << 8,
    EIGS_LIVE_HTTP    = 1u << 9
};

/* #1146: `gen` is bumped every time the slot is handed out, so a handle
 * VALUE that still names a recycled slot is detectable. Ids recycle
 * round-robin over the 255 usable slots, so after 255 spawn/join cycles a
 * stale thread handle named a slot a DIFFERENT thread now owned and joined
 * it silently (issue #1146 (2)). 0 is never issued — a handle value with no
 * generation (a forged dict, or one whose field was stripped) reads as gen 0
 * and can never match a live slot. */
typedef struct {
    void      *ptr;
    HandleType type;
    uint32_t   gen;
} EigsHandleSlot;

/* Import-time module cache entry (Phase 0a of the package design).
 * Keyed on absolute resolved path; dict + env are counted refs. */
typedef struct {
    char  *path;
    Value *dict;
    Env   *env;
} EigsModuleCacheEntry;

/* Per-thread freelist + intern table sizing — surfaced here so EigsThread
 * can carry the storage inline and so state.c can drain at detach.
 * (Phase 8: these moved off file-static __thread storage in eigenscript.c.) */
#define NUM_FREELIST_CAP          4096
#define INT_FREELIST_CAP          4096
#define ENV_NAME_INTERN_BUCKETS   4096
/* How many dead number boxes a thread's freelists hold for reuse. */
typedef struct { int floats, ints; } EigsNumberPools;
/* What a collector pass does: release values that only the collector's own pins
 * hold, also break the cycles that its candidates reach, or break all cycles.
 * Only the first can leave something for its like, the rest of a long chain. */
enum { GC_PASS_PINS, GC_PASS_CANDIDATES, GC_PASS_ALL };
/* #3182: what a thread has done to the collector so far: passes by kind, scans
 * for a refused request, and the bytes requested since the last scan. */
typedef struct { int64_t passes[GC_PASS_ALL + 1], scans; uint64_t traffic; } EigsGcWork;
/* What reading a module did to it, as the tape says it: that thread's scans and
 * bytes, its passes over pins, its most thorough other pass, if any, and after
 * them the counts that bring the next collection (0 while workers run: none
 * starts by itself then). */
typedef struct {
    int64_t scans, traffic, pins, pass, admissions, val_threshold, env_threshold;
} EigsHeapRead;

typedef struct EnvNameIntern {
    char                 *name;
    uint32_t              hash;
    uint32_t              sandbox_scope; /* 0 = ordinary; scoped sandbox owner */
    struct EnvNameIntern *next;
    struct EnvNameIntern *owner_next; /* detached key owned by one Value */
} EnvNameIntern;

typedef struct EnvInternValueOwner EnvInternValueOwner;

/* #1065: see EigsThread.intern_tbl. */
struct EnvInternTable {
    int            refcount;                       /* atomic */
    int            temporary;   /* its names' users stay on this thread and go first */
    EnvNameIntern *buckets[ENV_NAME_INTERN_BUCKETS];
};
/* Table refs are leaf ownership, not cycle-collector graph nodes. */
struct EnvInternRef { EnvInternTable *table; EnvInternRef *next; };
void env_retain_intern_table(Env *env, EnvInternTable *table);
EnvInternTable *env_intern_table_new(void);
void            env_intern_table_ref(EnvInternTable *t);
void            env_intern_table_unref(EnvInternTable *t);

/* Each buffered value owns exactly one pin. The state collects from its
 * buffer, each attachment contributes a private buffer while MT is active. */
typedef struct {
    Value **items;
    int count, cap;
    int admissions;  /* #1623: full-scan debt, saturates at INT_MAX */
    int cursor;      /* next old candidate to inspect */
    int culling;     /* defer nested culls/scans, not registration */
} GcValueRoots;

/* Per-interpreter-instance config + shared registry. Transparent for
 * internal TUs (Phase 10's embed.h wraps it behind accessors). */
struct EigsState {
    /* Intrusive process registry, guarded by state.c's attached lock. */
    EigsState      *process_next;
    int             process_registered;
    uint64_t trace_state_token;   /* association metadata; never an address */
    pthread_mutex_t threads_lock;
    EigsThread     *threads;
    /* Private promoted keys belong to Values, across same-state attachments. */
    pthread_mutex_t intern_owner_lock;
    EnvInternValueOwner *sandbox_intern_owners;
    /* #915/#1038 observer gate: OPEN at state creation, including hosts that
     * execute native or assembled code without compile_ast. Only the first
     * compile verdict may close it; embed initialization/eigs_obs_enable pin
     * that unit open.
     * MONOTONIC within an execution unit. An explicitly isolated embed eval
     * may start a new unit while the host has exclusive use of the state.
     * Per-state so spawned workers inherit the compiling thread's verdict. */
    int             obs_needed;
    int             obs_dump_armed;  /* collect future stores for live diagnostics */
    /* First compile may choose the closed path, before any user execution.
     * Embed initialization and explicit arming consume this permission.
     * Accessed atomically because
     * worker-reachable arming sites also consume it. */
    int             obs_compile_pending;
    /* Explicit public arming pins the next embed eval boundary too. Internal
     * compiler/runtime arming must not set this one-unit host request. */
    int             obs_host_arm_pending;
    /* Sticky missing-history evidence. Opening the gate cannot reconstruct
     * prior assignments; catching an error must never clear this flag. */
    int             obs_history_gap;
    /* 1 once user code in this unit has begun executing. Late arming records
     * a history gap. Reset only at a serialized, opted-in embed boundary. */
    int             obs_exec_started;
    /* Host configuration, changed only between evals with exclusive state
     * access (never from a worker): permit per-unit compile verdicts. */
    int             eval_observer_isolated;
    /* Host callbacks have no source verdict. Registration pins evals open;
     * registration and eval must be serialized by the host. */
    int             eval_host_callbacks;
    /* Compiled functions can outlive their defining eval. Once an eval has
     * compiled any functions, retain the gate across later evals: their call
     * sites cannot prove what previously compiled code will read. */
    int             obs_eval_retains_code;
    /* EIGS_STRICT controls only the opt-in IEEE arithmetic trap. */
    int             strict_arithmetic;
    int             max_call_depth;
    /* Presence flags sampled before state publication, shared by all attachments. */
#ifdef EIGS_IC_HITCOUNT
    int             ic_helper_only;
#endif
#if EIGS_BORROW_GUARD
    int             borrow_guard_plant;
    int             vm_view_guard_plant;
#endif
    /* Ordinary CLI --json is a property of the whole run/state, not of an
     * OS-thread attachment. Spawn workers have fresh EigsThread objects but
     * share this state, like the other per-run CLI configuration. */
    int             json_diagnostics;
    /* Global lexical scope for the script + REPL line bodies + sourced
     * modules (load_file). Owned by main/eigenlsp; set after env_new. */
    Env            *global_env;
    /* #1388: the builtin layer -- the runtime's registered
     * builtins, eigs_register_function callbacks, and non-builtin values
     * injected by eigs_set_global. It is isolated from program globals.
     * Both the global env and imported namespaces are children, so a builtin
     * name in module code resolves to the builtin before any importer
     * binding. Sealed: an outward `is` never stores into it (vm.c,
     * env_resolve_store). Owned by the state (one creator ref, taken by
     * eigs_global_env_create, dropped by gc_collect_at_exit). */
    Env            *builtin_env;
    /* Filesystem anchors for `import` / `load_file` resolution. */
    char            script_dir[4096];
    char            exe_dir[4096];
    /* Heap-owned absolute executable anchor, immutable after CLI startup. */
    char           *exe_path;
    /* Import-time module cache — populated on first import of a path,
     * read on subsequent imports of the same path. #1144: a worker that
     * imports races the main thread's realloc here, so every read and every
     * write goes through module_lock. The lock is a LEAF over the array
     * only: entries' refs are dropped OUTSIDE it (eigs_module_cache_clear
     * snapshots first), because a val_decref can re-enter the runtime. */
    EigsModuleCacheEntry *module_cache;
    size_t          module_cache_count;
    size_t          module_cache_cap;
    pthread_mutex_t module_lock;
    /* Opaque-pointer handle table (Store/Thread/Channel ids). Locked
     * via handle_mutex since spawn workers can release handles too. */
    EigsHandleSlot  handle_table[HANDLE_TABLE_SIZE];
    pthread_mutex_t handle_mutex;
    pthread_mutex_t store_mutex; /* lookup through completion, including close */
    int             handle_next;
    /* Claimed joins interrupted by exit remain owned until the normal drain.
     * They still contribute to live_workers; their original slots may recycle. */
    struct EigsThreadHandle *deferred_threads;
    /* Set to 1 by builtin_spawn before pthread_create; cleared by
     * spawn_mt_maybe_clear (builtins.c) when the last live worker is joined
     * and the joiner is the state's only attached thread (#1147), and by
     * handle_table_drain at exit. Gates the LOCK-prefixed __atomic_* RMW in
     * val_incref / val_decref / chunk_incref / chunk_decref /
     * env_incref / env_decref / slot_incref / slot_decref, and turns the
     * cycle collector and the JIT off. Single-threaded states (the common
     * case — DMG, MiniSat, Tidepool, REPL) keep it at 0 and skip the atomic
     * ~20-cycle penalty on x86. */
    int             multithreaded;
    /* #1147: spawn()ed workers not yet joined — incremented before
     * pthread_create, decremented after pthread_join (thread_join or the exit
     * drain). Atomic: a worker may spawn or join too. A worker that finished
     * but was never joined still counts, so `multithreaded` stays set until
     * someone joins it; that errs toward the MT (safe) side. */
    int             live_workers;
    /* The harness arms these before spawning and disarms after drain.
     * Workers share one input's remaining bytes and absolute wait limits. */
    size_t          fuzz_byte_max;
    size_t          fuzz_remaining;
    struct timespec fuzz_realtime;
    struct timespec fuzz_monotonic;
    /* The state's default exit scope is replaced at a host eval boundary,
     * under exit_mutex. Each thread retains the scope it executes in; spawned
     * workers inherit that thread's scope before pthread_create. */
    EigsExitScope  *exit_scope;
    /* Completion and exit wakeup share this condition. Scope flags publish
     * atomically and are never reset while any reader can retain the scope. */
    pthread_mutex_t exit_mutex;
    pthread_cond_t  exit_cond;
    /* #1112: number of spawn()ed OS-thread workers that died of an UNCAUGHT
     * runtime error (the #493 rule for cooperative tasks, applied to
     * threads: a fire-and-forget worker's death must not green the run).
     * Incremented atomically by the dying worker in thread_entry, read by
     * main once handle_table_drain has joined every worker. A worker's
     * `exit of N` is a request, not a death, and goes through the latch
     * above instead. */
    int             spawn_err_count;
    /* Graceful-completion status, analogous to Node.js process.exitCode.
     * Any runtime thread may update it; the last atomic store wins. */
    int             graceful_exit_code;
    /* Cycle-collector registry — the intrusive list of captured envs and its
     * live count. Per-STATE (not per-thread) so candidates created on any
     * thread survive that thread's death and stay collectable at exit; gc_lock
     * guards list maintenance and is taken only while `multithreaded` (single-
     * threaded states pay nothing). Collection runs only when single-threaded
     * (gc_collect_impl bails under MT), so it needs no lock. */
    Env            *gc_envs;
    int             gc_captured_live;
    pthread_mutex_t gc_lock;
    pthread_mutex_t identity_lock;
    ObjectIdentity *identities;
    uint32_t identity_capacity, first_free_identity;
    int64_t last_identity_key;
    /* A completed drain is the baseline for local reachability checks.
     * Only single-threaded drops can extend that proof. */
    int weak_gc_clean;
    struct GcUniverse *weak_pending;
    /* Upper bound on references to one identity from its own forward
     * graph. A container edge insertion expires the bound. */
    uint32_t weak_checked_slot;
    int weak_internal;
    /* #307, #1862: private candidate buffers are folded into this one
     * under gc_lock. Only the single-threaded collector drains it. */
    GcValueRoots    gc_roots;
    int             gc_val_threshold; /* #1096: adaptive possible-root trigger */
    /* JIT tuning thresholds (entry / per-iter / OSR). Each state
     * reads its own copy from EIGS_JIT_ENTRY_THRESHOLD /
     * EIGS_JIT_ITER_THRESHOLD / EIGS_JIT_OSR_THRESHOLD at state_new,
     * so two co-located embedded states can tune independently. */
    int             jit_entry_threshold;
    int             jit_iter_threshold;
    int             jit_osr_threshold;
    /* ext_http per-interpreter server config (routes, static prefix,
     * CORS, early-bind fd). Allocated by register_http_builtins on
     * first registration; freed by ext_http_state_destroy at state
     * teardown. NULL when EXT_HTTP isn't built or registration hasn't
     * run yet. Carried as an opaque pointer so eigenscript.h stays
     * independent of the ext_http internal layout. */
    struct EigsHttpServer *ext_http_server;
    /* Only the owner closes a database session. A request can fall back
     * to its serving state, which outlives all workers. */
    pthread_mutex_t        ext_db_lock;
    void                  *ext_db_conn;
    struct EigsState      *ext_db_lender;
    int             stream_teardown_failed; /* stream or store close, read after detach */
};

/* One row of the EIGS_JIT_HOT dump. Snapshotted when a chunk leaves the
 * hotness registry so the shutdown dump survives teardown ordering. */
#define JIT_OSR_SLOTS 4
typedef struct EigsJitHotRow {
    char    *name;          /* owned when owns_name, else borrowed */
    uint64_t exec_count;
    uint32_t back_edge_count;
    int      code_len;
    int      advance;       /* effective native bytes (RETURN sentinel resolved) */
    int      raw_advance;   /* -1 == the OP_RETURN sentinel */
    int      osr_advance;
    int      osr_entry;
    uint32_t osr_short[JIT_OSR_SLOTS];
    int      osr_short_at;  /* common short exit of the representative slot */
    uint8_t  osr_slots;      /* attempted slots (state != 0) */
    uint8_t  osr_compiled;   /* slots with state == 2 */
    uint8_t  osr_cache_full; /* slots with state == 3 */
    uint8_t  jit_state;
    uint8_t  osr_state;
    uint8_t  stop_op;
    uint8_t  owns_name;
} EigsJitHotRow;

struct EigsThread {
    EigsState  *state;
    EigsExitScope *exit_scope;        /* owning, changed only by this thread */
    uint32_t    worker_id;
    int         is_spawn_worker;    /* host evals inside workers inherit scope */
    /* #739: temporal prev-table (`prev of x`, `at <line>`, `state_at`).
     * Per-THREAD because it is keyed by interned name pointer and the
     * intern table above is per-thread — a shared table could never have
     * merged two threads' "x". Opaque here; the layout is trace.c's.
     * Released by eigs_thread_detach (and by trace_shutdown, which must
     * run before the global env dies — see eigs_close). */
    struct TracePrevEntry *prev_tab;
    int          prev_cap;      /* power of two */
    int          prev_count;
    /* Control-flow propagation (return/break/continue out of nested
     * blocks). All three are checked + cleared by the interpreter
     * walk and the VM dispatch loop. */
    struct Value *return_val;
    int          returning;
    int          breaking;
    int          continuing;
    /* Error reporting / try-catch. */
    int          parse_errors;
    int          has_error;
    int          try_depth;
    /* Source-line stamp used by native/AOT callers and temporal history when
     * no VM frame supplies a line. Per-thread so a spawned worker cannot
     * replace its parent's fallback error line (#1435). */
    int          trace_current_line;
    /* #739: `exit of N` request. Sits with has_error/try_depth because
     * CHECK_ERROR reads all three together — an exit unwind is uncatchable.
     * Cleared at host eval entry (eigs_eval_string) so a second eval on this
     * thread is not stuck with the first one's exit. */
    int          exit_requested;
    int          exit_code;
    int          first_error_line;
    int          first_error_col;   /* 0-based column of the first error, or 0 */
    int          first_error_len;   /* source length of the offending token
                                     * (0 = unknown → whole-line LSP range) */
    int          first_error_col_known; /* first_error_col came with a real
                                     * column (col >= 0 && len > 0), not the
                                     * legacy line-only recorder (#955) */
    int          first_error_from_lexer; /* first error came from the lexer;
                                     * a parse error on a synthesized token
                                     * of the same line does not displace it */
    /* #407 residual: uncaught-error printing raised during VM dispatch is
     * deferred to the dispatch loop's CHECK_ERROR, which knows the failing
     * instruction's bytecode offset (→ column) — rt_error/builtin_throw
     * set this instead of printing when the VM is live. */
    int          error_print_pending;
    char         error_msg[4096];
    const char  *first_error_code; /* stable parse diagnostic, normally E002 */
    char         first_error_msg[256];
    struct Value *error_value;      /* owned throw or captured runtime diagnostic */
    /* #406: structured runtime errors. Kind (ErrKind), 1-based line, and
     * the bare message (no "Error path:N:" frame) of the live error —
     * dispatch snapshots these fields and the live frames before unwind
     * unless a throw or transferred diagnostic already owns the payload. */
    int          error_kind;
    int          error_line;
    char         error_file[1024];
    char         error_raw[3900];
    /* Observer execution state — current observer and "unobserved {}"
     * scope depth (incremented on entry, decremented on exit; non-zero
     * suppresses assign-count bumps so observer interrogatives don't
     * count instrumentation traffic). */
    /* #262 Phase-2: last observed binding as (env, slot) for slot-keyed
     * observer reads. Per-thread, parallel to last_observer. idx < 0 = none.
     * Behind EIGS_OBS_SHADOW. */
    struct Env   *last_obs_slot_env;
    int           last_obs_slot_idx;
    int           unobserved_depth;
    /* #865: sticky numeric status, IEEE-754's own model (fetestexcept).
     * Saturation and NaN-collapse keep a program running with a plausible
     * number and no way to tell it happened; these bits make it detectable.
     * Set only on the clamp branches, so the arithmetic fast path is
     * unchanged. Sticky for the lifetime of the interpreter state. */
    unsigned      math_flags;
    /* Dynamic caller scope for env-aware builtins (env_get/env_set
     * polymorphic dispatch needs to know "who called me"). */
    struct Env   *builtin_call_env;
    /* Phase 5: VM execution state. Heap-allocated (the VM struct is
     * ~1MB — stack + frames). Allocated lazily in vm_init on first
     * vm_execute; freed in eigs_thread_detach. */
    struct VM           *vm;
    /* Loop-stall accounting (scoped per call frame via CallFrame.saved_*). */
    int                  loop_stall_count;
    long long            loop_iterations;   /* #772: uncapped frames exceed int range */
    /* #1906: cumulative compiler-loop charge for the armed sandbox. */
    long long            sandbox_loop_iterations;
    const char          *loop_exit_reason;
    /* #940: the sandbox loop budget's SECOND counter, crossed at every
     * OP_JUMP_BACK while a sandbox budget is armed (g_sandbox_loop_max != 0).
     * Deliberately NOT loop_iterations: a compiler-emitted loop crosses both
     * a cap check and a back edge per iteration, so one shared counter would
     * halve the documented max_iterations (#772). Two counters against one
     * budget — compiler output trips at the cap check at exactly the
     * documented max, an assembled chunk (which owes nobody a cap check)
     * trips here. Scoped per sandbox_run, NOT per call frame (builtins.c
     * saves/restores it next to saved_iters): a budget on untrusted code
     * must not reset because the chunk called a function. */
    long long            loop_backedge_count;
    /* #539 v2: next frame-instance serial — incremented at every frame
     * push, stamped into CallFrame.call_serial. Per-thread, never reset
     * (wrap at 2^32 is fine: adjacent frames never collide). */
    uint32_t             call_serial_next;
    /* Per-thread JIT state — chunk → thunk cache, chunk hotness
     * registry, and stop-opcode diagnostics. Lazily initialized;
     * cache + chunks array freed in eigs_thread_detach. */
    struct EigsJitCache *jit_cache;
    /* EIGS_JIT_HOT rows snapshotted at chunk-unregister time. The live
     * registry below is empty by the time the shutdown dump runs (main
     * drops the global env, freeing every chunk, before detach), so the
     * dump reads these plus whatever is still live. Only populated when
     * EIGS_JIT_HOT is set. */
    struct EigsJitHotRow *jit_hot_rows;
    int                  jit_hot_rows_count;
    int                  jit_hot_rows_cap;
    struct EigsChunk   **jit_chunks;
    int                  jit_chunks_count;
    int                  jit_chunks_cap;
    int                  jit_compiled_chunks;
    int                  jit_scanned_chunks;
    uint32_t             jit_stop_counts[256];
    uint32_t             jit_stop_at_zero;
    uint32_t             jit_compiled_count;
    /* In-flight load stack (#496): paths currently executing via import /
     * load_file on THIS THREAD. The module cache is only populated *after* a
     * load completes, so a re-entrant load of a still-loading path misses the
     * cache and recurses through vm_execute until the C stack is exhausted
     * (SIGSEGV, rc=139). This detects the cycle so the loader raises a
     * catchable error instead. Not a cache: repeated *sequential* loads stay
     * legal (each entry pops on completion); only active re-entrancy — a
     * path importing itself, directly or transitively — is a cycle.
     *
     * #1144: per THREAD, not per state. A cycle is re-entrancy on ONE C
     * stack, so the thread is the exact scope of the question — and a
     * per-state stack made two workers loading the SAME module answer
     * "circular dependency" for each other (no cycle existed; the release
     * witness) while the realloc/memmove raced (heap-use-after-free in
     * eigs_loading_active). Per-thread needs no lock at all: nothing but the
     * owning thread ever reads or writes it. Freed by eigs_thread_detach. */
    char               **loading_stack;
    size_t               loading_count;
    size_t               loading_cap;
    /* #373: nonzero while compiling a load_file'd / imported module.
     * Function-body writes then never bind through to a loader-env
     * global that happened to exist at compile time — the write
     * compiles as a fresh local instead. Reads stay dynamic. */
    int                  compile_module_boundary;
    /* #589: nonzero ONLY while compiling an `import`ed module's own
     * top-level statements (never for load_file, whose documented
     * contract is "runs directly in the current scope"). A bare
     * `name is expr` at that top level must resolve/create in the
     * module's own fresh env (mod_env) and never walk through to
     * whatever the importer's scope happens to already bind — the
     * top-level counterpart of #373's function-body boundary. */
    int                  compile_import_toplevel;
    /* Per-import resolution base (Phase 0b). Empty = fall back to
     * state->script_dir. OP_IMPORT saves/restores around module body. */
    char                 import_resolve_dir[4096];
    /* Cycle-collector per-thread state (docs/internals/CLOSURE_CYCLE_GC.md).
     * gc_threshold drives the off-hot-path collection trigger; gc_enabled
     * gates registration; in_gc is the re-entrancy guard. The candidate
     * REGISTRY (gc_envs, gc_captured_live) lives on EigsState — shared across
     * the state's threads, lock-guarded — so MT-created cycles stay
     * collectable; collection still runs only single-threaded. */
    int                  gc_threshold;
    int                  gc_enabled;
    int                  in_gc;
    GcValueRoots         mt_roots;
    /* Per-thread NUM freelist + intern table (Phase 8). The freelist holds
     * recyclable Value memory until thread detach; interns own their names. */
    Value               *num_freelist;
    int                  num_freelist_count;
    Value               *int_freelist;       /* VAL_INT boxes recycle separately. */
    int                  int_freelist_count;
    /* #1674 round 2: the env birth counter is no longer here. Round 1 kept a
     * per-thread uint32 `env_version_ctr`; two per-thread counters could mint
     * EQUAL versions, and a uint32 wrapped at ~2^32 births (reachable in ~1.7h
     * on the fresh-allocation path) which reopened the ABA. It is now ONE
     * process-wide relaxed-atomic uint64 `g_env_version_global` in
     * eigenscript.c, read via __atomic_*; binding_version is uint64 too. */
    /* #1065: the per-thread intern table is a REFCOUNTED heap object. The
     * thread holds one ref; every chunk created on the thread holds one
     * (chunk_new / chunk_decref), because a chunk carries pointers into the
     * table (const_interns[], local_names[]) and can outlive the thread as a
     * function value sent through a channel -- freeing the table at detach
     * was a heap-use-after-free on every later call of such a function. The
     * table frees on the last release: exactly as long as needed, no longer
     * (parking every detaching worker's table instead leaked ~22 KB per
     * request on the HTTP RSS-growth gate). */
    EnvInternTable      *intern_tbl;
    /* Scoped ownership for names created while sandbox bytecode executes.
     * A nonzero current scope routes newly-created names into a run-owned
     * lifetime; returned dictionary keys promote their entries before the
     * scope is released. */
    uint32_t             sandbox_intern_scope;
    uint32_t             sandbox_intern_scope_next;
    /* Recursion-depth guards (parse/tokenize/value_to_string/JSON/native
     * call). Reset per top-level entry; reside here so multiple states
     * sharing an OS thread don't see each other's mid-walk depth. */
    int                  parse_depth;
    /* #912: the compile-depth guard reports once per compile instead of once
     * per node past the limit — a deep expression trips it at every sibling,
     * and N copies of the same message is not N pieces of information. Reset
     * beside g_parse_depth at compile_ast entry. */
    int                  compile_depth_reported;
    /* #915: nesting depth of the observer gate's EAGER module compiles. Its
     * own counter, not g_parse_depth — compile_ast RESETS that one at entry,
     * so the nested compile this guard bounds would clear its own guard. Also
     * the cycle guard: a mutual literal load (a loads b, b loads a) recurses
     * here exactly as #496's did at runtime, and hitting the bound sets the
     * observer bit rather than giving up quietly. */
    int                  obs_gate_depth;
    /* #915: 1 while a compile is allowed to reach the FILESYSTEM on the
     * observer gate's behalf. The eager pass informs a runtime decision, so
     * entry points that compile without ever executing — `--lint`, and the LSP
     * which recompiles on every didChange — clear it. Default 1; only those
     * entry points set it to 0, and they do so for their whole run. */
    int                  obs_gate_scan_enabled;
    int                  tokenize_depth;
    int                  vts_depth;
    int                  json_depth;
    int                  native_call_depth;
    /* #408 cooperative task scheduler — opaque (TaskScheduler defined in
     * vm.c; Task lives in vm.h, not visible here). Allocated lazily on the
     * first task_spawn, freed at thread detach. Per-OS-thread because tasks
     * are single-threaded by construction. */
    void                *task_sched;
    /* #739: the suspend request that drives task_sched. Per-OS-thread for the
     * same reason the scheduler is — it was a plain global, so a task_yield on
     * one thread drove EVERY other thread's next CALL into vm_suspend_halt:
     * with no scheduler of its own the victim saved nothing and its vm_run
     * silently returned NULL mid-evaluation, frames deliberately undrained.
     * Lives here rather than inside TaskScheduler so the CASE(CALL) poll stays
     * one load off the already-hot eigs_current, with no NULL check. */
    int                  task_suspend_request;
    uint64_t             heap_recovery; /* ceiling after a cap error; 0 until one, or a new try */
    /* #739: sandbox_run's caps and budget. Per-OS-thread: the save/restore in
     * builtin_sandbox_run is correct for one thread's nesting, but the
     * premise it documented — "sandbox_run is synchronous / single-threaded" —
     * is true per-thread and false the moment two states run concurrently,
     * which ext_http does per connection. As process globals, one worker
     * entering a sandbox capped every other worker's loops and charged their
     * allocations against its budget. */
    /* Armed by sandbox_run and the fuzz harness. 0 = unarmed (no budget); when armed
     * with no explicit max_iterations the default is 1,000,000 back edges
     * for the WHOLE run (builtins.c). The comment here said "default 100M"
     * — a factor of 100 out, and describing a global default #772 removed
     * (#941). Ordinary execution has no absolute iteration cap. */
    int                  sandbox_loop_max;
    int                  sandbox_cap_hit;    /* set when the armed loop budget
                                              * truncated a loop; sandbox_run
                                              * reports the run as NOT ok (a
                                              * capped program did not "run
                                              * cleanly" — it produced partial
                                              * results with exit 0) */
    /* A single word keeps the common dispatch test independent of the
     * number of slow paths. Each flag belongs to this attached thread. */
    union {
        int dispatch_flags;
        struct {
            unsigned short sandbox_active;
            unsigned short heap_pending;
        };
    };
    /* Cumulative bytecode-dispatch allowance for the whole sandbox boundary.
     * Unlike sandbox_loop_max this charges straight-line and call-heavy work.
     * Zero means unarmed; builtin_sandbox_run owns save/restore. */
    uint64_t             sandbox_work_used;
    uint64_t             sandbox_work_max;
    int                  sandbox_error_latched; /* first diagnostic in the
                                                  * currently armed run wins */
    size_t               sandbox_bytes_used;
    /* Nonzero only while preparing sandbox source. The allocator latches
     * exhaustion and the front end unwinds at ownership boundaries. */
    size_t               compile_remaining;
    int                  compile_exhausted;
    /* Set when a front end stopped at the heap cap (eigs_heap_compile_stop).
     * Callers that raise clear it before tokenizing and read it after. */
    int                  compile_heap_stop;
    /* Kept by the allocator under a heap cap: this thread's last tracked
     * allocation or free left live bytes past the front-end stop level.
     * Lets the parser poll on every token without taking the lock. */
    int                  heap_over_stop;
    /* #3145: a tracked request under a bytecode frame passed the hard
     * bound (alloc.c heap_native_can_raise). The allocator let it through;
     * every further charge refuses and the next dispatch raises `limit`. */
    int                  heap_hard_crossed;
    /* #3145: nonzero while a host renders a finished program's value with
     * no bytecode frame (ext_http's route result). Charges and the hard
     * bound then raise as under a frame; the host checks the error after. */
    int                  heap_host_render;
    /* Nonzero while a request past the hard bound completes that could only
     * end the process. #3145: teardown is running, and no program is left to
     * protect. #3182: a front end waits for its source provider, and checks
     * what the host has kept when that returns. */
    int                  heap_lifted;
    /* #3182: a cap error was raised since this thread's last `try` and last
     * outermost run (eigs_heap_exceeds_ex). */
    int                  heap_caught;
    int64_t              gc_passes[GC_PASS_ALL + 1];    /* on this thread, by kind */
    EigsGcWork           heap_read_start;   /* #3182: before the read in progress */
    /* Nonzero inside tokenize/parse/compile_ast. There a request past the
     * hard heap bound stops the front end instead of exiting (alloc.c). */
    int                  front_end_depth;
    /* #3182: this thread's open source unit (EIGS_HEAP_SOURCE_UNIT) and the
     * net live and in-flight bytes that its units have requested. Zero while
     * none is open or paused. */
    int                  heap_unit_open;    /* HEAP_UNIT_* */
    uint64_t             heap_unit_live;
    uint64_t             heap_unit_base;    /* of those, what paused units hold */
    uint64_t             heap_unit_reserved;
    uint64_t             heap_promised;     /* of those, admitted but not yet requested */
    EigsNumberPools      heap_unit_pools;   /* when it opened */
    size_t               sandbox_byte_max;   /* 0 = no budget */
    /* #965 (fix5): sticky run-level sandbox POLICY refusal, distinct from the
     * catch-clearable g_has_error flag and from sandbox_error_latched (which
     * any ordinary caught error also arms). Armed once per sandboxed run, at
     * the FIRST EK_SANDBOX raise, with that refusal's kind/message/line
     * captured; builtin_sandbox_run reads it so a caught refusal still fails
     * the run with the refusal's own diagnostic. Saved/restored at the
     * sandbox boundary like the latch, so re-entrant runs compose. */
    int                  sandbox_refusal;
    int                  sandbox_refusal_kind;
    int                  sandbox_refusal_line;
    char                 sandbox_refusal_file[1024];
    char                 sandbox_refusal_msg[3900];
    /* #739: stream_open/stream_write/stream_close target. Per-OS-thread: it
     * was one FILE* per process and stream_open unconditionally closes
     * whatever is already open, so two states streaming at once closed each
     * other's file mid-write. Closed at thread detach so an unclosed stream
     * is not leaked. Opaque (FILE*) to keep stdio out of this header. */
    void                *stream_file;
    char                *stream_path;        /* owned while the stream is open */
    int                  stream_write_errno; /* first failed write, until close */
    /* Recording identity belongs to this attachment lifetime, not its OS
     * thread or state. The lazy binding owns its session's emitted caches;
     * both survive parking and the binding is freed only at detach. */
    uint64_t             trace_attachment_token;
    struct TraceRecordingBinding *trace_recording;
    struct TraceStreamOrigin *trace_origin; /* owned, lazy causal descriptor */
    /* Registry list — set by eigs_thread_attach. */
    EigsThread *next;
};

/* Phase 8: free freelist + intern memory held on the thread. Called from
 * eigs_thread_detach before the EigsThread struct itself is released. */
void eigs_thread_drain_caches(EigsThread *th);

extern __thread EigsThread *eigs_current;

static inline uint32_t value_owner(void) {
    return eigs_current ? eigs_current->worker_id : 0;
}
int channel_identity_matches(const Value *v, int id, uint32_t gen);
Value *make_resource_handle(HandleType kind, int id, uint32_t gen);
int value_foreign(const Value *v);
/* #3109: the kinds that carry an owner thread (mutable_owner's list). */
static inline int value_confinable(const Value *v) {
    return v && (v->type == VAL_LIST || v->type == VAL_DICT ||
                 v->type == VAL_BYTES || v->type == VAL_BUFFER ||
                 v->type == VAL_TEXT_BUILDER);
}
/* #3109: the reader check for a reference that arrives WITHOUT a binding
 * read (a constant, a host callback's result). Takes an owned reference and
 * returns an owned one: v itself when this thread owns it, a fresh local view
 * of a foreign resource handle or module namespace, or NULL with a `value`
 * error naming the owner. */
Value *value_for_reader(Value *v);
/* A new local view of a foreign resource or namespace, or a value error. */
Value *value_reader_view(Value *v);
int value_require_owner(const Value *v);
void value_adopt_copy(Value *v);
Value *val_clone_for_send_checked(Value *v);
Value *value_copy_for_thread(Value *v);
int eigs_heap_past_stop(size_t growth);
int eigs_heap_compile_stop(size_t growth);
void eigs_heap_compile_latch(int say);
int eigs_front_end_copy_refused(size_t bytes);
size_t eigs_heap_hard_bound(void);
int eigs_heap_past_hard_bound(void);
/* Polled between tokens and statements. Under EIGS_MAX_HEAP it also stops a
 * front end whose live bytes approach the hard bound (SPEC "Heap budget"). */
static inline int eigs_compile_exhausted(void) {
    EigsThread *t = eigs_current;
    if (!t) return 0;
    if (t->compile_exhausted || t->compile_heap_stop) return 1;
    return __builtin_expect(t->heap_over_stop, 0) && eigs_heap_compile_stop(0);
}

#define g_return_val        (eigs_current->return_val)
#define g_returning         (eigs_current->returning)
#define g_breaking          (eigs_current->breaking)
#define g_continuing        (eigs_current->continuing)
#define g_parse_errors      (eigs_current->parse_errors)
#define g_has_error         (eigs_current->has_error)
#define g_try_depth         (eigs_current->try_depth)
#define g_first_error_line  (eigs_current->first_error_line)
#define g_first_error_col   (eigs_current->first_error_col)
#define g_first_error_len   (eigs_current->first_error_len)
#define g_first_error_col_known (eigs_current->first_error_col_known)
#define g_first_error_from_lexer (eigs_current->first_error_from_lexer)
#define g_error_print_pending (eigs_current->error_print_pending)
#define g_json_diagnostics  (eigs_current->state->json_diagnostics)
#define g_error_msg         (eigs_current->error_msg)
#define g_first_error_code  (eigs_current->first_error_code)
#define g_first_error_msg   (eigs_current->first_error_msg)
#define g_error_value       (eigs_current->error_value)
#define g_error_kind        (eigs_current->error_kind)
#define g_exit_requested    (eigs_current->exit_requested)
#define g_exit_code         (eigs_current->exit_code)
#define g_error_line        (eigs_current->error_line)
#define g_error_file        (eigs_current->error_file)
#define g_error_raw         (eigs_current->error_raw)
#define g_last_obs_slot_env (eigs_current->last_obs_slot_env)
#define g_last_obs_slot_idx (eigs_current->last_obs_slot_idx)
#define g_unobserved_depth  (eigs_current->unobserved_depth)
#define g_math_flags        (eigs_current->math_flags)
#define g_strict_arithmetic (eigs_current->state->strict_arithmetic)

/* #971/#2502: a builtin's argument-type guard.
 *
 * Wrong-typed arguments once produced plausible finite stand-ins:
 * `cos of "hello"` returned zero and `str_upper of 42` returned "".
 * Type errors now raise in every EIGS_STRICT state instead of yielding
 * a value that the caller could mistake for a valid result.
 *
 * Each failed guard raises a catchable `type_mismatch` naming the builtin
 * and the expected argument. EIGS_STRICT configures only IEEE arithmetic
 * traps; it never changes this argument contract.
 *
 * The obsolete `soft` parameter is retained but never evaluated.
 * A macro keeps the early return visible at each call site. Place guards
 * before owning allocations, mutation, I/O and tape effects; if validation
 * requires an allocation first, release it before raising and returning. */
/* #1637/#2502: a bool rejected by a numeric argument contract is a type
 * error at any depth. BOOL_REFUSE walks borrowed list and dict graphs;
 * its work stack and visited set bound C stack use and terminate cycles.
 * Required, element and optional readers likewise reject wrong types.
 * Any-value positions retain their documented bool/container behavior;
 * validate the typed positions instead of scanning unrelated user data.
 * tests/test_bool_fuzz.sh checks true and false in builtin argument slots
 * against its reviewed any-value list; #2502 adds deep and cyclic inputs. */
int eigs_arg_has_bool(const Value *arg);
/* #1637/#1758: required, element and optional checked readers are split
 * by numeric contract below. Raw payload macros require a reviewed kind
 * proof in tools/num_read_allowlist.txt. Callers stop on g_has_error. */
/* Read numeric kind and IEEE payload without a finite-only conversion.
 * Used by arithmetic, equality and ordering after their numeric kind check.
 * It neither owns nor normalizes the value. Non-numbers raise type. */
int eigs_number_read(const Value *v, EigsNum *out, const char *who);
/* #1758 R1.6a: final numeric readers. All inputs are BORROWED, including
 * on a raise: no reader allocates, retains, or releases its argument. Every
 * floating input must be finite. Required, list and element reads reject
 * non-numbers in every EIGS_STRICT state (#2502); optional reads return 0
 * for absent/null or a raise, leaving *out unchanged.
 * A successful range/optional read returns 1. Callers stop on g_has_error. */
EigsNum eigs_number_arg(const Value *v, const char *who);
EigsNum eigs_list_number(const Value *list, int i, const char *who);
EigsNum eigs_elem_number(const Value *v, const char *who);
int eigs_opt_number(const Value *v, EigsNum *out, const char *who);
double eigs_float_arg(const Value *v, const char *who);
/* #2600: a number's value for a message that names it, finite or not
 * ("index must be an integer, got nan"). eigs_float_arg refuses a
 * non-finite float, raising its own error, and returns 0. A NaN comes back
 * with its sign bit clear. Non-numbers raise type. Only for text: a
 * computation reads through eigs_float_arg. Defined in builtins_int.c. */
double eigs_float_payload(const Value *v, const char *who);
double eigs_list_float(const Value *list, int i, const char *who);
double eigs_elem_float(const Value *v, const char *who);
int eigs_opt_float(const Value *v, double *out, const char *who);
int64_t eigs_int_arg(const Value *v, const char *who);
int64_t eigs_list_int(const Value *list, int i, const char *who);
int64_t eigs_elem_int(const Value *v, const char *who);
int eigs_opt_int(const Value *v, int64_t *out, const char *who);
uint8_t eigs_byte_arg(const Value *v, const char *who);
uint8_t eigs_list_byte(const Value *list, int i, const char *who);
uint8_t eigs_elem_byte(const Value *v, const char *who);
int eigs_opt_byte(const Value *v, uint8_t *out, const char *who);
int eigs_int_arg_range(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who);
int eigs_list_int_range(const Value *list, int i, int64_t lo, int64_t hi, int64_t *out, const char *who);
int eigs_elem_int_range(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who);
int eigs_opt_int_range(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who);
/* Q7 geometry: clipped pixel bounds plus borrowed continuous coordinates.
 * CIRCLE/RRECT callers iterate only y..y+h and clip each span to x..x+w. */
typedef enum { EIGS_POINT, EIGS_RECT, EIGS_LINE, EIGS_CIRCLE, EIGS_RRECT } EigsShapeKind;
typedef struct { int x, y, w, h; } EigsRect;
typedef struct {
    EigsShapeKind kind;
    int empty, x, y, w, h, x2, y2;
    double raw[5];
} EigsShape;
int eigs_geom_shape(const Value *args, int first, EigsShapeKind kind,
                    const EigsRect *drawable, EigsShape *out, const char *who);
/* Intersect [x0,y0,x1,y1] with x=edge (axis 0) or y=edge (axis 1).
 * The endpoints must differ on that axis. Request rounding for exact Q4 ties. */
double eigs_geom_intersection(const double *v, int edge_axis, double edge, int rounded);
int eigs_bounded_arg(const Value *v, double lo, double hi, int *out, const char *who);
int eigs_list_bounded(const Value *list, int i, double lo, double hi, int *out, const char *who);
int eigs_elem_bounded(const Value *v, double lo, double hi, int *out, const char *who);
int eigs_opt_bounded(const Value *v, double lo, double hi, int *out, const char *who);
int eigs_magnitude_arg(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who);
int eigs_list_magnitude(const Value *list, int i, int64_t lo, int64_t hi, int64_t *out, const char *who);
int eigs_elem_magnitude(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who);
int eigs_opt_magnitude(const Value *v, int64_t lo, int64_t hi, int64_t *out, const char *who);

/* #1637: the builtin-call bool gate -- the structural half of "a bool is
 * not a number". VM calls and AOT wrappers share the position policy
 * (tools/num_read_check.sh refuses a bare `->data.builtin(` call). When the
 * argument is a bool, or one of the first EIGS_BOOL_GATE_SCAN top-level
 * elements of an argument list is, the builtin's declared bool policy
 * (k_bool_policy in builtins.c: which positions may hold a bool) decides; an
 * undeclared position raises a type error in every strict mode and the
 * builtin is not called. Names outside the core registry (host functions
 * from eigs_register_function, compiled natives) are not gated. VM calls detect bools
 * while packing slots. Prebuilt lists need at most EIGS_BOOL_GATE_SCAN loads. */
#define EIGS_BOOL_GATE_SCAN 8
int eigs_bool_gate_slow(BuiltinFn fn, const Value *arg);
void eigs_bool_gate_exempt(BuiltinFn fn);   /* a host function: never gated */
/* #1637: for a builtin that reads a number without a typed guard (its other
 * wrong types answer null): a bool there raises in every strict mode. */
#define BOOL_REFUSE(v, who)                                                   \
    do {                                                                      \
        if (eigs_arg_has_bool(v)) {                                           \
            rt_error(EK_TYPE, 0, "%s: expected a number, got a bool", (who)); \
            return make_null();                                               \
        }                                                                     \
    } while (0)
/* The documented zero-argument forms are "of null" and "of []".
 * Keep this check inside the builtin so aliases take the same path and
 * unrelated calls pay nothing. The bool gate runs before entry. */
extern const char *const eigs_no_arg_builtins[];
#define REQUIRE_NO_ARG(v, name) do {                                         \
    if ((v) && (v)->type != VAL_NULL &&                                      \
        !((v)->type == VAL_LIST && (v)->data.list.count == 0)) {              \
        rt_error(EK_TYPE, 0, "%s: takes no argument (got %s)",                \
                 (name), val_type_name((v)->type));                          \
        return make_null();                                                  \
    }                                                                        \
} while (0)

/* Argument guards always raise before allocation, mutation, I/O or tape
 * effects. The obsolete soft parameter remains unevaluated at call sites;
 * it is a post-error placeholder, never a language answer (#2502). */
#define ARG_GUARD(cond, who, want, soft)                                      \
    do {                                                                     \
        if (cond) {                                                          \
            rt_error(EK_TYPE, 0, "%s: expected %s", (who), (want));           \
            return make_null();                                              \
        }                                                                    \
    } while (0)

/* The fixed-shape guard belongs before the call's effects too. */
#define STRICT_LIST_MAX(arg, max_count, who)                                  \
    do {                                                                      \
        if ((arg) && (arg)->type == VAL_LIST               \
            && (arg)->data.list.count > (max_count)) {                        \
            rt_error(EK_TYPE, 0, "%s: expected a fixed-shape list with at "   \
                     "most %d elements", (who), (max_count));                 \
            return make_null();                                               \
        }                                                                     \
    } while (0)

/* ARG_GUARD without the unused soft operand, for a coercion-shaped check
 * that never had a single stand-in to name. The STRICT_ prefix is history:
 * before #2502 this raised only under the guard flag or for a bool; it now
 * raises type_mismatch in every EIGS_STRICT state, exactly as ARG_GUARD
 * does. tools/strict_differential.sh finds guard sites by this name, so the
 * name is kept (#2601). */
#define STRICT_REQUIRE(cond, who, want)                                       \
    do {                                                                      \
        if (cond) {                              \
            rt_error(EK_TYPE, 0, "%s: expected %s", (who), (want));           \
            return make_null();                                               \
        }                                                                     \
    } while (0)
#define g_builtin_call_env  (eigs_current->builtin_call_env)
#define g_vm                  (*eigs_current->vm)
#define g_loop_stall_count    (eigs_current->loop_stall_count)
#define g_loop_iterations     (eigs_current->loop_iterations)
#define g_sandbox_loop_iterations (eigs_current->sandbox_loop_iterations)
#define g_loop_backedge_count (eigs_current->loop_backedge_count)
#define g_loop_exit_reason    (eigs_current->loop_exit_reason)
#define g_call_serial_next    (eigs_current->call_serial_next)
#define g_jit_cache           (eigs_current->jit_cache)
#define g_jit_hot_rows        (eigs_current->jit_hot_rows)
#define g_jit_hot_rows_count  (eigs_current->jit_hot_rows_count)
#define g_jit_hot_rows_cap    (eigs_current->jit_hot_rows_cap)
#define g_chunks              (eigs_current->jit_chunks)
#define g_chunks_count        (eigs_current->jit_chunks_count)
#define g_chunks_cap          (eigs_current->jit_chunks_cap)
#define g_jit_compiled_chunks (eigs_current->jit_compiled_chunks)
#define g_jit_scanned_chunks  (eigs_current->jit_scanned_chunks)
#define g_jit_stop_counts     (eigs_current->jit_stop_counts)
#define g_jit_stop_at_zero    (eigs_current->jit_stop_at_zero)
#define g_jit_compiled_count  (eigs_current->jit_compiled_count)
#define g_obs_dh_zero       OBSERVER_DH_ZERO_DEFAULT
#define g_obs_dh_small      OBSERVER_DH_SMALL_DEFAULT
#define g_obs_window        OBSERVER_WINDOW_N
#define g_obs_scale         OBSERVER_SCALE_DEFAULT
#define g_global_env          (eigs_current->state->global_env)
#define g_builtin_env         (eigs_current->state->builtin_env)
#define g_script_dir          (eigs_current->state->script_dir)
#define g_exe_dir             (eigs_current->state->exe_dir)
#define g_exe_path            (eigs_current->state->exe_path)
#define g_compile_module_boundary (eigs_current->compile_module_boundary)
#define g_compile_import_toplevel (eigs_current->compile_import_toplevel)
#define g_import_resolve_dir  (eigs_current->import_resolve_dir)
#define g_vm_multithreaded    (eigs_current->state->multithreaded)
#define g_exit_latched        __atomic_load_n(&eigs_current->exit_scope->latched_storage, __ATOMIC_ACQUIRE)
#define g_gc_envs             (eigs_current->state->gc_envs)
#define g_gc_captured_live    (eigs_current->state->gc_captured_live)
#define g_gc_val_buf          (eigs_current->state->gc_roots.items)
#define g_gc_val_count        (eigs_current->state->gc_roots.count)
#define g_gc_val_threshold    (eigs_current->state->gc_val_threshold)
#define g_gc_val_admissions   (eigs_current->state->gc_roots.admissions)
#define g_gc_val_cursor       (eigs_current->state->gc_roots.cursor)
#define g_gc_val_culling      (eigs_current->state->gc_roots.culling)
#define g_gc_threshold        (eigs_current->gc_threshold)
#define g_gc_enabled          (eigs_current->gc_enabled)
#define g_in_gc               (eigs_current->in_gc)
#define g_num_freelist        (eigs_current->num_freelist)
#define g_num_freelist_count  (eigs_current->num_freelist_count)
#define g_int_freelist        (eigs_current->int_freelist)
#define g_int_freelist_count  (eigs_current->int_freelist_count)
#define g_env_name_interns    (eigs_current->intern_tbl->buckets)
#define g_sandbox_intern_scope (eigs_current->sandbox_intern_scope)
#define g_sandbox_intern_scope_next (eigs_current->sandbox_intern_scope_next)
#define g_sandbox_intern_owners (eigs_current->state->sandbox_intern_owners)
#define g_prev_tab            (eigs_current->prev_tab)
#define g_prev_cap            (eigs_current->prev_cap)
#define g_prev_count          (eigs_current->prev_count)
#define g_parse_depth         (eigs_current->parse_depth)
#define g_obs_gate_depth      (eigs_current->obs_gate_depth)
#define g_obs_gate_scan_enabled (eigs_current->obs_gate_scan_enabled)
#define g_compile_depth_reported (eigs_current->compile_depth_reported)
/* ATOMIC, relaxed. Execution flags are read at every safepoint; the other
 * observer flags also cross threads. They are STORED from
 * whichever thread arms the observer — and `sandbox_run` is deliberately not
 * in OBS_BUILTINS, so a WORKER's call is a legitimate 0->1 store on the shared
 * state with no happens-before edge to any other thread (two workers can both
 * see 0; the #297 write-once pattern that fixed obs_exec_started cannot apply).
 * TSan: T1 write in eigs_obs_enable vs T2 read in eigs_obs_gate_open, 3/3,
 * found by a blind critic (round 16) one field over from the fix the previous
 * commit made — and round 17 found the SAME shape a third field over, in
 * g_trace_obs_hist/g_trace_hist (trace.h), the second operand of the same
 * deciding expression; those now use the same idiom. This block covers the
 * per-STATE obs flags only. The process-global arm NAME SETS (g_arm_*,
 * g_occ_*) are now race-free: #1145 put every reader, writer, and shutdown
 * free under g_arm_mu, with spawn and two-state TSan witnesses in
 * tests/test_arming_mt.sh. Relaxed suffices: no data is published THROUGH
 * these flags — each consumer's correctness rests on its own thread's
 * sequenced reads plus the sticky obs_history_gap semantics, and a reader
 * seeing a stale 0 for a bounded window is the same "conservative-late"
 * behaviour the memo already
 * documents. A relaxed load is a plain MOV on x86.
 * The macros are LOADS (not lvalues), so any new assignment through them
 * fails to compile and must go through obs_flag_store — the write sites stay
 * enumerable. */
#define g_obs_compile_pending __atomic_load_n(&eigs_current->state->obs_compile_pending, __ATOMIC_RELAXED)
#define g_obs_host_arm_pending __atomic_load_n(&eigs_current->state->obs_host_arm_pending, __ATOMIC_RELAXED)
#define g_obs_eval_host_callbacks __atomic_load_n(&eigs_current->state->eval_host_callbacks, __ATOMIC_RELAXED)
#define g_obs_eval_retains_code __atomic_load_n(&eigs_current->state->obs_eval_retains_code, __ATOMIC_RELAXED)
#define g_obs_dump_armed      __atomic_load_n(&eigs_current->state->obs_dump_armed, __ATOMIC_RELAXED)
#define g_obs_needed          __atomic_load_n(&eigs_current->state->obs_needed, __ATOMIC_RELAXED)
#define g_obs_history_gap     __atomic_load_n(&eigs_current->state->obs_history_gap, __ATOMIC_RELAXED)
#define g_obs_exec_started    __atomic_load_n(&eigs_current->state->obs_exec_started, __ATOMIC_RELAXED)
/* RELEASE, not relaxed, on the STORE side. eigs_obs_enable stores gap THEN
 * needed, and builtin_load_file's guard reads needed THEN gap; with both
 * relaxed, a weakly-ordered machine (the macOS ARM legs) may show a loader
 * needed==1 with gap still 0 from a concurrent mid-run arming — a
 * silence-that-should-raise, i.e. conservative-EARLY, which contradicts the
 * "conservative-late only" contract above (found by a blind critic, round
 * 17; window is one full module compile wide, so practically unobservable —
 * fixed because the sound version is free). Release on a cold store costs
 * nothing (plain MOV on x86, stlr on ARM); the HOT safepoint loads stay
 * relaxed — they read one flag in isolation and pair with nothing. The one
 * read that pairs with the store order is the guard's, which uses the
 * acquire load below. */
#define obs_flag_store(field, v) \
    __atomic_store_n(&eigs_current->state->field, (v), __ATOMIC_RELEASE)
#define obs_flag_load_acquire(field) \
    __atomic_load_n(&eigs_current->state->field, __ATOMIC_ACQUIRE)
/* #915: the runtime helper for arming recording mid-unit. `g_obs_needed`
 * answers "is recording on?"; the soundness guards need "is the recorded
 * history COMPLETE?", and those are different questions. Writing the bit
 * directly conflated them: a benign runtime flip — a descriptor that reads
 * nothing, or the multithreaded bail in the eager pass — set the bit and
 * thereby told both guards "the gate is open, nothing at risk", permanently.
 * Executed: one `vm_run_bytecode of [1,[0,0,0,40],[7]]` before the read turned
 * a loud raise into `equilibrium` on a diverging series. This helper keeps the
 * two answers apart. */
void eigs_obs_enable_runtime(void);
/* Public host arming also pins the next embed eval boundary; internal source
 * scan/runtime evidence uses the helper above, without a future host pin. */
void eigs_obs_enable(void);
/* #915: how many EigsThreads are attached PROCESS-WIDE. The observer
 * gate requires a single attached thread for its static load scan. A
 * per-state flag cannot see a sibling state, and ext_http runs one state
 * per connection per thread. */
int  eigs_process_thread_count(void);
/* Reserve the process-wide single-attached-thread state for an operation that
 * mutates process-global compiler resources.  A successful begin blocks new
 * thread attachments until the matching end without holding the lifecycle
 * mutex across the reserved operation or any host callback it invokes. */
int  eigs_process_single_thread_begin(void);
void eigs_process_single_thread_end(void);
/* #1142/#1143: a bare snapshot of the live EigsState count. NOT usable as a
 * close decision — see eigs_process_state_release below. trace_shutdown is
 * its only caller. */
int  eigs_process_state_count(void);
/* #1142/#1143: decrement the live-state count under g_attached_lock and
 * return 1 iff this call took it to zero — i.e. iff the caller is closing
 * the LAST EigsState and so owns the process tape's shutdown. The answer
 * exists ONLY as this return value: a close path that reads the count and
 * then decrements is the decide-then-decrement TOCTOU (two concurrent
 * eigs_close calls both read 2, neither shuts, the tape outlives every
 * state). That window proved unobservable from any harness, so the class is
 * closed by construction and gated structurally —
 * tests/test_trace_mt.sh's `close-count-toctou` check fails any close path
 * that reads a count separately, and pins the count reader's one caller. */
int  eigs_process_state_release(EigsState *st);
void eigs_process_states_visit(void (*visit)(EigsState *, void *), void *ctx);
/* Tear down a state whose live-count was already released by
 * eigs_process_state_release (eigs_close). Other callers use
 * eigs_state_destroy, which releases. */
void eigs_state_destroy_released(EigsState *st);
#define g_tokenize_depth      (eigs_current->tokenize_depth)
#define g_vts_depth           (eigs_current->vts_depth)
#define g_json_depth          (eigs_current->json_depth)
#define g_native_call_depth   (eigs_current->native_call_depth)
#define g_task_sched          (eigs_current->task_sched)
#define g_task_suspend_request (eigs_current->task_suspend_request)
#define g_sandbox_loop_max    (eigs_current->sandbox_loop_max)
#define g_sandbox_cap_hit     (eigs_current->sandbox_cap_hit)
#define g_sandbox_active      (eigs_current->sandbox_active)
#define g_sandbox_work_used   (eigs_current->sandbox_work_used)
#define g_sandbox_work_max    (eigs_current->sandbox_work_max)
#define g_sandbox_error_latched (eigs_current->sandbox_error_latched)
#define g_sandbox_bytes_used  (eigs_current->sandbox_bytes_used)
#define g_sandbox_byte_max    (eigs_current->sandbox_byte_max)
#define g_sandbox_refusal      (eigs_current->sandbox_refusal)
#define g_sandbox_refusal_kind (eigs_current->sandbox_refusal_kind)
#define g_sandbox_refusal_line (eigs_current->sandbox_refusal_line)
#define g_sandbox_refusal_file (eigs_current->sandbox_refusal_file)
#define g_sandbox_refusal_msg  (eigs_current->sandbox_refusal_msg)
#define g_entry_threshold     (eigs_current->state->jit_entry_threshold)
#define g_iter_threshold      (eigs_current->state->jit_iter_threshold)
#define g_osr_threshold       (eigs_current->state->jit_osr_threshold)

/* Cycle collector floor: never collect more often than every 64 captured-
 * env registrations. State.c reads this when initializing EigsThread. */
#define GC_THRESHOLD_MIN 64

/* #307: value-candidate buffer drains a collection once this many LIST/DICT
 * "possible roots" have parked. Bounds the transient memory the buffer pins
 * keep alive between collections (each pinned candidate holds its subtree). */
#define GC_VAL_THRESHOLD 1024

/* ---- OOM-safe allocation wrappers ----
 * Exit with status 71 and a diagnostic on allocation failure. Used by value constructors
 * where a NULL return would immediately crash.
 * The _array variants guard against size_t overflow in nmemb*size. */
void* xmalloc(size_t size);
void* xcalloc(size_t nmemb, size_t size);
void* xrealloc(void *p, size_t size);
char* xstrdup(const char *s);
/* Fatal on failure like xrealloc, but not counted by the heap cap: for tape-owned
 * storage, and for what only a live run or only its replay keeps. Never pass a
 * tracked allocation or use this for program values. */
void *eigs_tape_resize(void *p, size_t size);
/* Fallible resize for optional storage. A nonzero request that returns
 * NULL leaves the previous allocation owned by the caller. */
void *eigs_try_resize(void *p, size_t size);
int eigs_heap_exceeds_ex(size_t growth, int use_room);
/* Slice of the shared recovery allowance (SPEC "Heap budget"). */
#define EIGS_HEAP_RECOVERY_ROOM 65536u
#define EIGS_HEAP_MAX_RECOVERY (8u * EIGS_HEAP_RECOVERY_ROOM)
void eigs_heap_arm_recovery(void);
/* #3182: a source unit being prepared: its text, tokens, tree and bytecode.
 * EIGS_HEAP_SOURCE_UNIT(unit) opens one for the rest of the scope, or until
 * vm_heap_unit_publish. Until then, what this thread allocates is left out of
 * the live bytes that other threads are measured against (alloc.c
 * heap_measured_locked). Open one at every front end that can run beside
 * another thread. Before running the chunk, release the text, tokens and tree
 * and publish the unit: whatever is still live then counts for every thread. */
enum { HEAP_UNIT_CLOSED, HEAP_UNIT_OPEN, HEAP_UNIT_READING };
int eigs_heap_unit_begin(void);
void eigs_heap_unit_end(int *unit);
int eigs_heap_unit_publish(int *unit);
void vm_heap_unit_publish(int *unit, int caller_raises);
#define EIGS_HEAP_SOURCE_UNIT(unit) \
    int unit __attribute__((cleanup(eigs_heap_unit_end))) = eigs_heap_unit_begin()
/* A module's text comes from a file, or on replay from the tape, each with
 * temporaries of its own. Between these two, no request brings the next scan
 * for cycles closer or withdraws a handler's room, so a recording and its
 * replay still refuse and reclaim at the same points. The end counts the text
 * itself. What a host's source provider runs or keeps in between is ordinary
 * storage, which a replay does not have: the tape says only what that did to
 * the collector (eigs_heap_read_state). */
void eigs_heap_unit_read_begin(int unit);
void eigs_heap_unit_read_end(int unit, size_t text_bytes);
/* Within that, a package's manifest is read and decoded as front-end work. */
static inline int eigs_reads_manifest(void) {
    return eigs_current->front_end_depth && eigs_current->heap_unit_open == HEAP_UNIT_READING;
}
EigsHeapRead eigs_heap_read_state(void);
/* From pause to resume, what the thread requests and releases is ordinary
 * storage, and it can open another unit. What the paused unit holds is still
 * left out on other threads. */
typedef struct {
    int open;
    uint64_t base;
    uint64_t promised;
    EigsNumberPools pools;
    EigsGcWork read_start;
} EigsHeapPause;
EigsHeapPause eigs_heap_unit_pause(void);
void eigs_heap_unit_resume(const EigsHeapPause *was);
int64_t eigs_heap_recovery_bytes(void);
void eigs_heap_restore_recovery(uint64_t room);
#define EIGS_HEAP_SCAN_INTERVAL (4u * 1024 * 1024)
int eigs_heap_collection_due(void);
void eigs_heap_scan_state(int64_t *scans, int64_t *traffic);
int eigs_heap_restore_scans(int64_t scans, int64_t traffic);
void eigs_heap_replay_scans(int64_t scans, int64_t traffic);
void vm_replay_heap_refusal(int64_t scans, int64_t traffic);
void vm_replay_heap_read(EigsHeapRead read);
int gc_retire_sole_pins(void);
int eigs_heap_capped(void);
int vm_heap_exceeds_after_collect(size_t bytes, int use_room);
int vm_heap_pending_raises(void);
void vm_heap_compile_refused(void);
int vm_heap_text_past_stop(size_t bytes);
void vm_heap_refuse_text(const char *record);
/* Optional live-byte accounting for diagnostics and the process budget.  Defining free this way
 * lets the candidate checked-allocation chokepoint observe matching releases;
 * untracked pointers are passed through unchanged.  Keep the overwhelmingly
 * common disabled path at the call site so it can call libc directly instead
 * of paying for another out-of-line function call on every release. */
extern int eigs_alloc_stats_enabled __attribute__((weak));
void eigs_alloc_stats_free(void *p) __attribute__((weak));
static inline __attribute__((always_inline))
void eigs_alloc_stats_maybe_free(void *p) {
    /* Small standalone tools (notably `make jit-smoke`) intentionally link
     * no allocator runtime.  Weak references preserve ordinary libc free in
     * that configuration instead of imposing two unresolved symbols. */
    if (!eigs_alloc_stats_free || !&eigs_alloc_stats_enabled ||
        __atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_RELAXED) == 0)
        free(p);
    else
        eigs_alloc_stats_free(p);
}
#define free(p) eigs_alloc_stats_maybe_free(p)
size_t safe_size_mul(size_t a, size_t b);
void* xmalloc_array(size_t nmemb, size_t size);
void* xcalloc_array(size_t nmemb, size_t size);
void* xrealloc_array(void *p, size_t nmemb, size_t size);
/* fopen wrapper for any write mode ("w"/"wb"/"w+"/"a"/...). Pins the
 * created file's mode to 0644 regardless of process umask, so a permissive
 * umask cannot leave the file world-writable. Use for any newly-created
 * file; read-only fopen("r") may call fopen directly. */
FILE* xfopen_write(const char *path, const char *mode);

/* ---- Growable string buffer ----
 * Heap-backed, doubling growth. Used to replace fixed MAX_STR stack
 * buffers in the lexer, regex_replace, JSON encoder, value_to_string. */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
    int    refused;   /* set when a sandbox_charge on growth was refused:
                       * all further appends become no-ops (fail-safe — the
                       * charge already raised a catchable EK_SANDBOX, and a
                       * poisoned buffer must not overflow its old capacity) */
} strbuf;

void   strbuf_init(strbuf *b);
void   strbuf_reserve(strbuf *b, size_t need);
void   strbuf_append_scalar(strbuf *b, unsigned int cp);
void   strbuf_append_char(strbuf *b, char c);
void   strbuf_append(strbuf *b, const char *s);
void   strbuf_append_n(strbuf *b, const char *s, size_t n);
void   strbuf_append_fmt(strbuf *b, const char *fmt, ...);
char  *strbuf_finish(strbuf *b);
void   strbuf_free(strbuf *b);


/* ---- Value constructors ---- */

Value* make_float(double n);
Value* make_float_permanent(double n);
Value* make_int(int64_t n);   /* owned box; ordinary small ints become immediate slots */
static inline Value *mark_handle(Value *v, HandleType type) {
    v->handle_kind = EIGS_NARROW(unsigned char, type + 1);
    return v;
}
static inline int has_handle_tag(const Value *v, HandleType type) {
    return v && v->handle_kind == type + 1;
}
void recycle_intermediate(Value *v);
/* Dead number boxes count as in use. Trim the pools back after work that only
 * a recording or only its replay does, and when a source unit is dropped
 * (#3182). */
static inline EigsNumberPools eigs_number_pools(void) {
    return (EigsNumberPools){g_num_freelist_count, g_int_freelist_count};
}
void eigs_number_pools_trim(EigsNumberPools was);
Value* make_str(const char *s);
Value *make_bytes(int count, const void *source);
Value* make_str_len(const char *s, size_t n);   /* #1183: explicit payload length */
Value* make_str_owned(char *s);
Value* make_str_owned_len(char *s, size_t n);   /* #1183: explicit payload length */
Value* make_null(void);
/* #1637: the immortal true/false singletons (refcount no-ops, like null). */
Value* make_bool(int b);
Value* make_list(int capacity);
Value* make_list_for_overwrite(int capacity);
Value* make_list_heap(int capacity);
Value* make_text_builder(void);
Value* make_fn(const char *name, char **params, int param_count, Env *closure);
Value* make_builtin(BuiltinFn fn);
/* #1060: a NATIVE function that reports as a user function. The Value is a
 * VAL_BUILTIN (every call path stays byte-identical), but the function
 * pointer is registered with a name, so `type of` answers "fn", printing
 * shows `<fn NAME>` and `str of` agrees -- the observable identity a VAL_FN
 * has, for a function the AOT compiled to C. Registration is process-wide
 * and append-only (a compiled program registers each function once). */
Value* make_opaque_callable(int user_fn);
Value* make_native_fn(BuiltinFn fn, const char *name);
const char* eigs_native_fn_name(BuiltinFn fn);   /* NULL for a plain builtin */
Value* make_dict(int capacity);
int dict_set(Value *dict, const char *key, Value *val);
void dict_set_owned(Value *dict, const char *key, Value *val);
/* Shared by indexed assignment and builtins which accept dictionary keys. */
const char *dict_assignment_key(Value *dict, Value *key, int line);
/* Deep-copy a value for cross-thread channel transfer (#293): re-homes dict
 * keys into a process-global intern table so they survive the sender thread's
 * detach. Returns a heap value (refcount 1). */
Value *val_clone_for_send(Value *v);
void list_append(Value *list, Value *item);
void list_append_owned(Value *list, Value *item);

/* Bytecode chunk refcounting (full type + API in vm.h). free_val drops a
 * VAL_FN's chunk ref without needing the chunk layout. */
struct EigsChunk;
void chunk_incref(struct EigsChunk *chunk);
void chunk_decref(struct EigsChunk *chunk);
Value* call_eigs_fn(Value *fn, Value *arg);
uint32_t env_hash_name(const char *name);
uint32_t eigs_hash_bytes(const char *p, size_t n);
/* 0 once the process hash key is fixed; -1 when entropy is unavailable (or,
 * freestanding, the host supplied none). Never aborts (#3112). */
int      eigs_hash_key_ensure(void);
char    *env_intern_name(const char *name);
/* Sandbox intern ownership: begin a nested run scope, promote any returned
 * dictionary key that points at a scoped entry, then release unescaped names.
 * The previous scope is restored by env_intern_scope_end for nesting. */
uint32_t env_intern_scope_begin(void);
void     env_intern_scope_end(uint32_t scope, uint32_t previous);
char    *env_intern_scope_promote(Value *owner, char *name);
void     env_intern_scope_retain(const char *name);
void     env_intern_release_value(Value *owner);
void     env_intern_release_all_values(EigsState *st);
void free_value(Value *v);

/* ---- Reference counting (atomic for thread safety) ----
 * Relaxed increment: caller already holds a reference, so no ordering needed.
 * Acquire-release decrement: release ensures writes are visible before the
 * refcount store; acquire ensures the thread that sees 0 observes all prior
 * writes before calling free_value. */
/* Tensor construction and its binary readers share one element ceiling. */
#define EIGS_TENSOR_MAX_ELEMENTS 10000000
int eigs_tensor_count_valid(int64_t count, const char *who);

/* Sticky arithmetic status is independent of the IEEE result. R2.2 never
 * substitutes a value: NaN stays NaN and infinities stay infinities. */
#define EIGS_MATH_OVERFLOW 1u
#define EIGS_MATH_INVALID  2u
#define EIGS_MATH_UNDERFLOW 4u /* nonzero product/quotient rounded to zero;
                               * detected where its operands are still live */
void eigs_strict_nan_raise(const char *who);
double eigs_math_nonfinite(double x, const char *who);
static inline double eigs_math_result_named(double x, const char *who) {
    if (__builtin_expect(!isfinite(x), 0)) return eigs_math_nonfinite(x, who);
    return x;
}
static inline double eigs_math_result(double x) {
    return eigs_math_result_named(x, NULL);
}

/* #1740: a bitwise operand converts to int64 only if it is an EXACT integer
 * in [-2^63, 2^63) -- Lua 5.4's rule (manual 3.4.3). Returns 0 for a
 * fractional or out-of-range number; the caller raises `value`. This bridge
 * retains existing callers while FLOAT_TO_INT_EXACT owns the test.
 * Refusal leaves *out unchanged; no site conversion remains here. */
static inline int num_to_i64_exact(double x, int64_t *out) {
    /* Keep this bridge for existing callers. All binary64 tests and the
     * conversion live in float_int.c; the wrapper only narrows integers.
     * A refused conversion leaves *out unchanged, so callers retain
     * their existing fallback or error path. */
    return FLOAT_TO_INT_EXACT(x, int64_t, out);
}
/* #1758 N8: Lua 5.4 shifts operate on an unsigned 64-bit pattern.
 * Bound the signed count BEFORE negating it (INT64_MIN is valid input).
 * Convert the result pattern without an out-of-range unsigned-to-signed cast. */
static inline int64_t eigs_bit_shift(int64_t a, int64_t count, int right) {
    if (count <= -64 || count >= 64) return 0;
    if (count < 0) { count = -count; right = !right; }
    uint64_t bits = right ? eigs_i64_bits(a) >> count : eigs_i64_bits(a) << count;
    return bits <= INT64_MAX ? EIGS_NARROW(int64_t, bits) : -1 - EIGS_NARROW(int64_t, UINT64_MAX - bits);
}

/* #2444: transport is lossless. Only conversions require finite cells. */
double buffer_conversion_f64(const Value *buffer, int64_t index);
double buffer_read_f64(const Value *buffer, int64_t index);
int buffer_byte_at(const Value *buffer, int64_t index, uint8_t *out, const char *who);
int buffer_index_at(const Value *buffer, int64_t index, int64_t *out, const char *who);

/* Named opt-in domain error inside a double-returning helper. The caller
 * still computes its IEEE result; strict changes the error state, not bits.
 * `who` is the source-derived strict-differential probe key. */
#define STRICT_DOMAIN(cond, who, what)                                       \
    do {                                                                      \
        if (g_strict_arithmetic && (cond))                                    \
            rt_error(EK_VALUE, 0, "%s: %s", (who), (what));                   \
    } while (0)

/* The g_vm_multithreaded flag (state->multithreaded, bridge macro above)
 * is set to 1 by builtin_spawn before pthread_create, and back to 0 when the
 * last worker is joined with no other thread attached (#1147).
 * Single-threaded scripts (the common case — DMG, MiniSat, Tidepool,
 * REPL) keep it at 0, which lets val_incref/decref, slot_incref/decref,
 * and env_refcount sites skip the LOCK-prefixed atomic RMW (mandatory
 * on x86 for any __atomic_*_fetch). The branch is well-predicted to
 * false until spawn() fires. */

/* #307: Bacon-Rajan possible-root hook. A LIST/DICT that lost a ref but stayed
 * alive may now be the root of a garbage value cycle; buffer it for the next
 * cycle collection. Function drops also enter weak-read validation.
 * Their captured environments already seed the full collector.
 * Out-of-line (keeps val_decref/slot_decref lean) and gated
 * inside on GC-enabled / not-collecting / single-threaded. */
void gc_note_possible_root(Value *v);
void gc_weak_chunk_drop(struct EigsChunk *chunk);
void gc_weak_forget(void *node);
void gc_weak_dispose(EigsState *st);
int gc_weak_live_baseline(void);
/* #3116: 1 when a chain of counted edges from a runtime root reaches the
 * target at this read (see the rule above gc_weak_witness). */
int gc_weak_witness(ObjectIdentity *id, Value *target);
void gc_weak_witness_free(ObjectIdentity *id);
/* #1862: release a LIST/DICT in MT, transferring a candidate before any decrement. */
void gc_decref_mt(Value *v);
void gc_flush_thread_roots(void);

/* Keep reference acquisition inline as the numeric slow paths grow (#1758). */
static inline __attribute__((always_inline)) void val_incref(Value *v) {
    if (v && v->type != VAL_NULL && v->type != VAL_BOOL) {
        if (__builtin_expect(g_vm_multithreaded, 0))
            __atomic_add_fetch(&v->refcount, 1, __ATOMIC_RELAXED);
        else
            v->refcount++;
    }
}
static inline void val_decref(Value *v) {
    if (v && v->type != VAL_NULL && v->type != VAL_BOOL) {
        int newrc;
        if (__builtin_expect(g_vm_multithreaded, 0)) {
            if (v->type == VAL_LIST || v->type == VAL_DICT) {
                gc_decref_mt(v);
                return;
            }
            newrc = __atomic_sub_fetch(&v->refcount, 1, __ATOMIC_ACQ_REL);
        } else
            newrc = --v->refcount;
        if (newrc <= 0) free_value(v);
        else if (__builtin_expect(!g_vm_multithreaded
                                  && (v->type == VAL_LIST || v->type == VAL_DICT || v->type == VAL_FN)
                                  && !v->gc_buffered, 0))
            gc_note_possible_root(v);
    }
}

#include "value_slot.h"

/* Number model 2: exact signed int64 integers beside IEEE 754 doubles.
 * See docs/design/phase2-numbers.md. */
#define EIGS_NUMBER_MODEL 2

/* Generic opcode operations. Arguments are BORROWED slots; the returned
 * slot is a NEW reference (the caller must slot_decref it). The calling
 * thread must have a state attached: an error is recorded on that state, at
 * the active VM line (including the current trace stamp). These are the VM's
 * own operations, called by compiled code that is already running as
 * EigenScript: unlike the embedding entry points they do not save or install
 * the floating-point environment, so the caller must be in the IEEE 754
 * default environment (docs/reference/EMBEDDING.md). */
typedef enum {
    EIGS_OP_ADD, EIGS_OP_SUB, EIGS_OP_MUL, EIGS_OP_DIV, EIGS_OP_IDIV,
    EIGS_OP_MOD, EIGS_OP_EQ, EIGS_OP_NE, EIGS_OP_LT, EIGS_OP_LE,
    EIGS_OP_GT, EIGS_OP_GE, EIGS_OP_BAND, EIGS_OP_BOR, EIGS_OP_BXOR,
    EIGS_OP_SHL, EIGS_OP_SHR, EIGS_OP_NEG, EIGS_OP_NOT, EIGS_OP_BNOT
} EigsOperator;
EigsSlot eigs_op_binary(EigsOperator op, EigsSlot a, EigsSlot b);
EigsSlot eigs_op_unary(EigsOperator op, EigsSlot a);
#include "container.h"

static inline int eigs_builtin_has_bool(const Value *arg) {
    if (!arg || arg->type != VAL_LIST) return arg && arg->type == VAL_BOOL;
    int n = arg->data.list.count < EIGS_BOOL_GATE_SCAN ? arg->data.list.count
                                                       : EIGS_BOOL_GATE_SCAN;
    /* Container storage always encodes booleans as immediates. */
    for (int i = 0; i < n; i++)
        if (slot_is_bool(list_slot(arg, i))) return 1;
    return 0;
}
/* An AOT wrapper keeps the actual call inside its source-line guard.
 * It hands us a prebuilt argument and needs just the rejection verdict. */
static inline int eigs_bool_gate(BuiltinFn fn, const Value *arg) {
    return eigs_builtin_has_bool(arg) && eigs_bool_gate_slow(fn, arg);
}
Value *eigs_taped_call(const char *name, BuiltinFn fn, Value *arg);
/* A host function (eigs_register_function*) may return a pointer it took on
 * another thread. Its result passes the reader check (#3109). */
Value *eigs_host_call(Value *callee, Value *arg, int has_bool);
static inline Value *eigs_call_builtin_checked(Value *callee, Value *arg, int has_bool) {
    BuiltinFn fn = callee->data.builtin;
    if (__builtin_expect(callee->data.host, 0))
        return eigs_host_call(callee, arg, has_bool);
    if (has_bool && eigs_bool_gate_slow(fn, arg)) return NULL;
    return fn(arg);
}
static inline Value *eigs_call_builtin(Value *callee, Value *arg) {
    return eigs_call_builtin_checked(callee, arg, eigs_builtin_has_bool(arg));
}

/* ---- Environment ---- */

/* #1171: a shared env's values/assign_counts are read and written only inside
 * the #607 hold (env_resolve_chain_ref, env_store_slot). The post-resolve
 * accessors that loaded a slot AFTER the hold (env_values_ptr /
 * env_assign_counts_ptr) are gone: the pointer was safe there, the VALUE was
 * not, because a concurrent rebind could free it before the reader's incref. */

/* #694: bounds-checked observer-slot access for an env the MAIN thread may
 * grow concurrently. Same class as env_values_ptr, but obs needs the CAP and
 * the POINTER to be read consistently, so the two are ordered against each
 * other: the writer (observer_obs_grow) publishes the new block with a
 * release store and only THEN the new cap, also release. A reader that loads
 * cap first (acquire) and the pointer second (acquire) therefore sees either
 *   - the old cap, with an old-or-new block — both hold >= old_cap slots,
 *     since the new block is a superset copy and the old one is retired, or
 *   - the new cap, which by the release/acquire chain guarantees the new
 *     block is already visible.
 * Reading them in the other order would admit new-cap-with-old-block, i.e. an
 * out-of-bounds read of the retired array. Returns NULL when idx is out of
 * range, so callers replace the `idx < e->obs_cap && e->obs[idx].used` idiom
 * with a null check. Single-threaded: plain loads behind one predicted-false
 * branch. */
static inline struct ObserverSlot *env_obs_slot(Env *e, int idx) {
    if (!e || idx < 0) return NULL;
    if (__builtin_expect(g_vm_multithreaded, 0)) {
        int cap = __atomic_load_n(&e->obs_cap, __ATOMIC_ACQUIRE);
        if (idx >= cap) return NULL;
        struct ObserverSlot *o = __atomic_load_n(&e->obs, __ATOMIC_ACQUIRE);
        return o ? &o[idx] : NULL;
    }
    if (idx >= e->obs_cap || !e->obs) return NULL;
    return &e->obs[idx];
}

/* #915/#1049: the observer gate as every TU sees it — g_obs_needed is the
 * compile-time half, the trace-history flag the runtime half. The full
 * rationale is on observer_slot_update (eigenscript.c). Lives here so the
 * observe ops in vm.c can ask it before resolving a name they will only
 * sample (#1049). */
extern int g_trace_obs_hist_storage;   /* trace.h — the relaxed-load idiom */
static inline int eigs_obs_gate_open(void) {
    return g_obs_needed || __atomic_load_n(&g_trace_obs_hist_storage, __ATOMIC_RELAXED);
}

/* #972: debug counter behind EIGS_OBS_GATE_STATS=1 — how many times an
 * observer update/sample entry point (observer_slot_update[_num],
 * observer_slot_sample[_num], the JIT observe helpers) was ENTERED, counted
 * before each one's own gate test. With the gate closed the observe ops are
 * meant to skip the helper call entirely (the hoist this counter pins), so
 * the tally must read 0 for a read-free program; `obs-gate: unobserved`
 * alone cannot see the difference between "skipped" and "called and
 * returned at the gate". One predictable branch on a cold global when the
 * flag is off; a relaxed atomic add when it is on (workers observe too). */
extern int  g_obs_count_observe_calls;
extern long g_obs_observe_calls;
static inline void eigs_obs_count_call(void) {
    if (__builtin_expect(g_obs_count_observe_calls, 0))
        __atomic_fetch_add(&g_obs_observe_calls, 1, __ATOMIC_RELAXED);
}
void eigs_obs_gate_stats_report(void);   /* prints `obs-gate: observe-calls N` */

Env* env_new(Env *parent);
/* #1674 round 2 test seam: raise the process-wide env-version counter to at
 * least `v` (atomic max; never lowers it). Called once at thread attach when
 * EIGS_ENV_VERSION_SEED is set, so a test can start births near 2^32 and show
 * correctness across the old uint32 boundary. No effect unless the env var is
 * set; not on any hot path. */
void env_version_seed_floor(uint64_t v);
void env_global_shared_lock(void);    /* #1035: module-env lock for external readers */
void env_global_shared_unlock(void);
/* #1161: mark an env as reachable from more than one thread (see Env::mt_shared).
 * Called from eigs_module_ns_attach — the one place a module namespace is born. */
void env_mark_shared(Env *e);
void env_set(Env *env, const char *name, Value *val);
Value* env_get(Env *env, const char *name);
/* #1869: a COUNTED read for paths reachable while multithreaded. The value is
 * resolved and counted inside the #607 hold (env_resolve_chain_ref), then
 * the held slot's reference is handed over: the caller owns exactly one
 * reference and must val_decref it. NULL when the name is unbound. */
Value* env_get_counted(Env *env, const char *name);
/* Counted as above, but return C NULL on refusal as well as absence. */
Value *env_get_for_host(Env *env, const char *name);
void env_set_local(Env *env, const char *name, Value *val);
uint32_t env_name_hash(const char *name);
void env_set_hashed(Env *env, const char *name, uint32_t h, Value *val);
Value* env_get_hashed(Env *env, const char *name, uint32_t h);
Value* env_get_local_hashed(Env *env, const char *name, uint32_t h);
void env_set_local_hashed(Env *env, const char *name, uint32_t h, Value *val);
/* Slot-flavored fast paths: take/produce EigsSlot directly so immediates
 * never round-trip through make_float + val_decref. Reference-count
 * semantics match the Value* variants: env *borrows* the input slot and
 * incref's internally, *_get returns a slot the caller must slot_decref. */
/* #868/#908: how many assignments this binding has seen, for the `when <n>`
 * ordinal space. Defined in eigenscript.c; the VM's OP_PREV_N path is the
 * only other consumer (it used to re-extern it by hand — #744). */
int env_get_assign_count(Env *env, const char *name, uint32_t h);
void env_set_hashed_slot(Env *env, const char *name, uint32_t h, EigsSlot s);
void env_set_local_hashed_slot(Env *env, const char *name, uint32_t h, EigsSlot s);
/* Same as env_set_local_hashed_slot, but `interned` must come from
 * env_intern_name() so it can be stored directly without re-interning.
 * owner must be the table supplying that exact pointer (usually the chunk
 * table), not necessarily the currently attached thread's table. */
void env_set_local_pre_interned_slot(Env *env, const char *interned,
                                      EnvInternTable *owner,
                                     uint32_t h, EigsSlot s);
/* Bind a parameter into a freshly-created call env. Skips env_hash_find;
 * caller guarantees the name does not collide with an earlier binding. */
void env_bind_fresh_param_slot(Env *env, const char *interned,
                               EnvInternTable *owner,
                               uint32_t h, EigsSlot s);
/* Raw insert into env hash (exposed for vm.c inline call-site fast paths). */
void env_hash_insert(EnvHash *ht, uint32_t h, int idx);
/* Return the insertion slot, or -1. The VM and AOT pass the precomputed
 * environment hash for ABI compatibility. Only namespace bindings can use
 * that hash. Dict probes always use the dictionary's private key. */
int      env_hash_find_dict(Value *dict, const char *key, uint32_t h);
EigsSlot env_get_hashed_slot(Env *env, const char *name, uint32_t h, int *found);
/* Rebind slot `idx` (resolved out-of-band): the store, the displaced value's
 * decref and the assign_counts bump happen in ONE #607 hold (#1171). */
void env_store_slot(Env *env, int idx, EigsSlot s);
/* Walk env chain for `name`. Returns target env on hit (with *out_slot and
 * *out_depth populated), NULL on miss. Depth 0 = start env, 1 = parent, etc. */
Env *env_resolve_chain(Env *start, const char *name, uint32_t h,
                       int *out_slot, int *out_depth);
/* #1171: env_resolve_chain plus the binding's value, with a COUNTED reference
 * taken inside the hold that found it (the caller owns *out_val). The read
 * path for a value that is kept or called: a concurrent rebind can never free
 * it between the load and the reference. */
Env *env_resolve_chain_ref(Env *start, const char *name, uint32_t h,
                           int *out_slot, int *out_depth, EigsSlot *out_val);
/* Promote captured environments before publishing the first worker. */
void env_mark_captured_shared(EigsState *st);
int dict_set_hashed(Value *dict, const char *key, uint32_t h, Value *val);
/* #1057 module namespaces. `import M` binds a dict that is a LIVE VIEW of the
 * module's top-level Env: `M.x` reads the module's CURRENT binding and
 * `M.x is v` writes it. attach flags the dict and takes an OWNING ref on the
 * env (one GC_EDGE_TABLE row); detach hands that ref back to the caller and
 * clears the flag; sync refreshes every entry (for whole-dict readers —
 * `keys`, `values`, `len`, printing, json, iteration, equality). Private
 * (`_`-prefixed) module bindings are not part of the namespace and are never
 * projected. Not guarded for concurrent import, same as the module cache. */
void eigs_module_ns_attach(Value *dict, Env *env);
Env *eigs_module_ns_env(Value *dict);
/* Language reads raise on absence. Presence probes still use dict_get. */
#define EIGS_MODULE_MEMBER_ERRORS 1
/* Called on language lookup misses for tagged resource dictionaries. */
void resource_member_error(const Value *dict, const char *key, int line);
void eigs_module_member_error(Value *dict, const char *key, int line);
Env *eigs_module_ns_detach(Value *dict);
void eigs_module_ns_sync(Value *dict);
void eigs_module_ns_sync_keys(Value *dict);   /* mask foreign containers */
/* Raw (non-routed) dict store — writes the dict's own slot without going
 * through a module namespace's env. The namespace projection uses it. */
int dict_set_hashed_raw(Value *dict, const char *key, uint32_t h, Value *val);
/* Env lifetime is a real refcount: env_new returns with refcount 1 (the
 * creator's ref — adopted by the call frame or the C caller) and an owned
 * ref on its parent. env_decref destroys at 0: drops every binding, drops
 * the parent ref, recycles or frees the struct. */
void env_incref(Env *env);
void env_decref(Env *env);
void env_destroy_final(Env *env);
/* Mark an env captured by a closure and register it with the cycle
 * collector (no-op registration for g_global_env and once spawn() has
 * gone multithreaded). May trigger a collection when the registry has
 * grown past the adaptive threshold. */
void env_mark_captured(Env *env);
/* Reclaim env<->fn reference cycles among captured envs. Safe at any
 * point where refcounts are consistent; conservative — when accounting
 * doesn't prove a subgraph dead it leaks instead of freeing. No-op when
 * multithreaded. */
void gc_collect_cycles(void);
/* Drain buffered LIST/DICT possible roots without seeding the traversal from
 * the unrelated captured-environment registry. */
void gc_collect_value_candidates(void);
/* Re-enable cycle-root admission after gc_collect_at_exit ended a runtime
 * lifetime. Reusable hosts must call this before creating the next root. */
void gc_begin_runtime_lifetime(void);
/* Exit-time teardown of the global scope: drops every global binding,
 * then collects both env<->fn cycles and pure value cycles that were
 * rooted at global scope. Follow with env_decref(global). */
void gc_collect_at_exit(Env *global);
void env_set_local_owned(Env *env, const char *name, Value *val);
void env_clear(Env *env);
/* Reindex the retained prefix after releasing all discarded slots. */
void env_reset_layout(Env *env, int keep);
/* Reserve env slots up to `total` (used at function call to pre-allocate
 * non-captured local slots; OP_SET_LOCAL writes directly to slot indices). */
void env_reserve_slots(Env *env, int total);
/* #1144: env->count read under the #607 shared-module-env lock (a no-op for
 * any non-root env, and single-threaded). */
int  env_count_shared(Env *env);

/* Enable module-level slot promotion (Part B optimization).
 * Off by default. Set to 1 only for the main script chunk; load_file and REPL
 * leave it off so cross-chunk env lookups continue to work. */
extern int g_compile_module_slots;

/* `exit of N` requests a clean process exit with code N. The builtin sets
 * g_exit_requested/g_exit_code + g_has_error to unwind vm_run to main via the
 * existing error path; CHECK_ERROR treats the request as uncatchable (a `try`
 * must not swallow `exit`), and main exits with the code after its normal
 * teardown — so exit is leak-clean, unlike a raw exit().
 *
 * #739: the request is per-THREAD (bridge macros above, beside the
 * g_has_error / g_try_depth CHECK_ERROR reads it with) and cleared at host
 * eval entry. It was process-global and never reset, so one `exit of N` in any
 * state left every later eval in the process running with exception handling
 * silently disabled. A reader of the request must take it BEFORE
 * eigs_thread_detach — there is no thread to read it through afterwards. */

/* ---- Parser / Evaluator ---- */

TokenList tokenize(const char *source);
/* After 0x, consume hex digits to the first non-digit or end (NULL for
 * NUL-terminated source). Return false on overflow, even after leading zeros. */
int eigs_scan_hex(const char **cursor, const char *end, int neg, int64_t *value);
const char *fstr_skip_escape(const char *p);
const char *fstr_interp_end(const char *p, int nesting, int *too_deep);
/* Measure leading spaces/tabs using the language's four-column tab stops.
 * byte_count, when non-NULL, receives the number of source bytes consumed. */
int eigs_measure_indent(const char *line, int *byte_count);
void free_tokenlist(TokenList *tl);
void tokenlist_user_spelling(TokenList *tl);  /* #1322 */

/* Length of the recognised multi-char operator at `s`, or 0. That set has
 * one home (the lexer table behind this function). Other token-type to
 * spelling tables — diagnostics, the corpus detokenizer — are not it.
 * The formatter calls this to copy one operator whole. When `ty` is
 * non-NULL and the length is non-zero, `*ty` receives the token. */
int lexer_operator_len(const char *s, TokType *ty);

/* Number of distinct TokType values; equals the size of the base-token
 * token vocabulary. Identifier slot IDs start at this value. */
int tok_base_string_id_count(void);

/* Placeholder text for each base TokType, used by the corpus detokenizer.
 * Returned strings are static literals. Structural tokens
 * (NEWLINE/INDENT/DEDENT/EOF) return "" — the detokenizer is expected to
 * special-case those IDs (see structural_ids in the vocab JSON). */
const char* tok_base_string(TokType t);
ASTNode* parse(TokenList *tl);
void free_ast(ASTNode *node);
Value* eval_node(ASTNode *node, Env *env);
Value* eval_block(ASTNode **stmts, int count, Env *env);
int eval_result_is_owned(ASTNode *node);

int is_truthy(Value *v);
/* Structural equality for == / != (recursive for lists/dicts/buffers;
 * identity for functions/builtins; no cross-type coercion). */
int values_equal(Value *a, Value *b);
/* #1637: both raise on a bool meeting a number; `op` names the operator or
 * builtin in the message. */
int values_equal_op(Value *a, Value *b, const char *op);
char* value_to_string(Value *v);
/* Byte count of the owned rendering returned by value_to_string. */
static inline size_t rendered_len(const Value *v, const char *text) {
    if (v && v->type == VAL_STR) return val_str_len(v);
    if (v && v->type == VAL_TEXT_BUILDER) return v->data.text_builder.len;
    return strlen(text);
}
/* #875: THE number->text rule. Every producer of number text calls this —
 * `str of`, all three JSON encoders, the SIGUSR1 observer dump — so a copy
 * with a different precision cannot reappear. Needs 32 bytes. */
void eigs_num_text(char *buf, size_t nbuf, double n);
int eigs_int_text(char *buf, size_t nbuf, int64_t i);   /* exact digits, snprintf return contract */
void eigs_json_escape_bytes(strbuf *out, const char *s, size_t len);
void eigs_json_escape_string(strbuf *out, const char *s);
/* #880: decode a JSON string body (s[*pos] = first byte after the opening
 * quote) into `out`, leaving *pos past the closing quote. Returns whether
 * every input scalar was preserved; lenient U+FFFD repair returns false.
 * One decoder serves json_decode, the LSP, and the DAP. */
int eigs_json_decode_string_body(const char *s, int *pos, strbuf *out);

/* ---- Registration ---- */

void register_builtins(Env *env);
#ifdef EIGS_IC_HITCOUNT
enum EigsIcHitPath {
    EIGS_IC_01, EIGS_IC_02, EIGS_IC_03, EIGS_IC_04, EIGS_IC_05,
    EIGS_IC_06, EIGS_IC_07, EIGS_IC_08, EIGS_IC_09, EIGS_IC_10,
    EIGS_IC_11, EIGS_IC_12, EIGS_IC_13, EIGS_IC_14, EIGS_IC_15,
    EIGS_IC_16, EIGS_IC_17, EIGS_IC_18, EIGS_IC_19, EIGS_IC_20,
    EIGS_IC_21, EIGS_IC_22, EIGS_IC_23, EIGS_IC_24, EIGS_IC_25,
    EIGS_IC_26, EIGS_IC_27, EIGS_IC_28, EIGS_IC_29, EIGS_IC_30, EIGS_IC_31,
    EIGS_IC_PATH_COUNT
};
extern unsigned long long eigs_ic_hitcount[EIGS_IC_PATH_COUNT];
extern __thread int eigs_ic_last_dict_hit;
void eigs_ic_hitcount_dump(void);
#define EIGS_IC_HIT(path) (eigs_ic_hitcount[EIGS_IC_##path]++)
#define EIGS_IC_HIT_IF_LAST(path) do { if (eigs_ic_last_dict_hit) EIGS_IC_HIT(path); } while (0)
#endif
/* Caller must hold the shared environment lock while snapshotting. */
int env_has_local_unlocked(const Env *env, const char *name);
/* Create the state's builtin table and its global child. */
Env *eigs_global_env_create(void);
/* #459: the compiler's OP_DISPATCH guard compares the compile-time binding
 * of `dispatch` against the registered builtin to detect a rebound name. */
Value *builtin_dispatch(Value *arg);
void register_hash_builtins(Env *env);
void eigenscript_set_args(int argc, char **argv);

/* ---- Utilities used across modules ---- */

/* Raise a recoverable runtime error: sets the error flag (caught by an
 * enclosing try, otherwise fatal — the VM unwinds) and prints to stderr
 * when uncaught. Declared here so extension TUs (ext_store, etc.) can route
 * argument/operation failures through the same strict channel as the VM. */
const char* val_type_name(ValType t);
/* #869: interrogative word for an AST_INTERROGATE kind (lint + compiler). */
const char* eigs_interrogative_word(int kind);
/* #406: the closed error-kind vocabulary. Every built-in runtime error
 * carries exactly one of these; `catch` binds it as the dict's "kind"
 * string (err_kind_name). The set is CLOSED by design — the same
 * instinct as the closed trajectory vocabulary. Extend only with a SPEC
 * + DIAGNOSTICS.md entry in the same PR. EK_USER marks `throw` (the
 * thrown value itself binds; the kind shows up only in host/embed
 * introspection). EK_INTERNAL is deliberately 0: a raise site that
 * somehow never classified reads as the "runtime invariant broke"
 * bucket, which is the loud interpretation. */
typedef enum {
    EK_INTERNAL = 0,      /* VM invariant broke (unknown opcode, slot table) */
    EK_UNDEFINED_NAME,    /* no binding for a name */
    EK_TYPE,              /* operation/argument received the wrong type */
    EK_VALUE,             /* right type, unacceptable value */
    EK_INDEX,             /* index or slice out of range */
    EK_PARSE,             /* runtime-surfaced parse/compile failure (eval, import, load_file) */
    EK_IO,                /* the outside world failed: files, stores, sockets, threads */
    EK_LIMIT,             /* engine resource cap: stack overflow, size caps, table full */
    EK_SANDBOX,           /* sandbox policy denial or budget exhaustion */
    EK_INTERRUPT,         /* host-requested abort (eigs_abort) */
    EK_ASSERT,            /* assert builtin failure */
    EK_DEADLOCK,          /* #408 all cooperative tasks blocked, none runnable */
    EK_USER,              /* `throw` — catch binds the thrown value, not a dict */
} ErrKind;
const char* err_kind_name(ErrKind k);
/* Reverse lookup through the same closed vocabulary; false for unknown names. */
int err_kind_from_name(const char *name, ErrKind *out);
/* #871: predicate word for a kind (parser/VM/lint share this table). */
const char* eigs_predicate_name(unsigned kind);
void rt_error(ErrKind kind, int line, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
/* Reject zeroes before calling an interface that consumes C strings.
 * A scalar is position zero. Only inspect the specified arguments, never
 * payloads (e.g. write_text's second argument) or arbitrary nested lists. */
static inline int reject_nul_args(Value *arg, int first, int end, const char *who) {
    if (!arg) return 0;
    int count = arg->type == VAL_LIST ? arg->data.list.count : 1;
    for (int i = first; i < count && i < end; i++) {
        Value *v = arg->type == VAL_LIST ? list_get_ref(arg, i) : arg;
        if (val_str_has_nul(v)) {
            rt_error(EK_VALUE, 0, "%s: argument %d contains NUL", who, i + 1);
            return 1;
        }
    }
    return 0;
}

void rt_error_no_int_rep(int line, const char *who, double value);
void rt_error_got_float(ErrKind kind, int line, const char *expected, double value);
/* File provenance is retained by the executing chunk, including closures. */
const char *eigs_current_file_dir(void);
/* Reading a file and resolving a module request are declared in fsutil.h
 * (#744) — a consumer says so by including it, instead of getting them for
 * free from this umbrella. */
Value* eigs_json_parse_value(const char *s, int *pos);
/* #777: the ONLY entry point for a top-level (non-recursive) JSON parse.
 * Clears both thread-local parse flags (g_json_parse_err,
 * g_json_parse_recoverable) before delegating to eigs_json_parse_value, so
 * one malformed parse cannot poison the next parse in the same thread. */
Value* eigs_json_parse_root(const char *s, int *pos);
Value* eigs_json_parse_complete(const char *s, int *pos);
/* Encode any Value as JSON. Returns heap-owned string (caller frees).
 * Functions/builtins emit "null" (matches the json_encode builtin). */
char* eigs_json_encode(Value *v);

/* ---- Control flow (return statement) ---- */
/* return_val, returning, parse_errors, error_msg, error_value,
 * first_error_line, first_error_msg, has_error, breaking, continuing,
 * try_depth are EigsThread fields (see Per-thread execution context
 * above). The declarations below cover the not-yet-migrated globals. */
void eigs_clear_error_value(void);
Value *vm_throw_payload(Value *arg);
int vm_print_error_chain(FILE *out, Value *error);
void vm_print_stack_trace(FILE *out);  /* uncaught-error call stack (vm.c); no-ops without a VM */
int vm_error_has_handler(void);        /* active VM slice has an open try */
void vm_print_json_error(FILE *out, int column, int span);

typedef struct {
    int active;
} EigsStderrSilence;
void eigs_json_parse_silence_begin(EigsStderrSilence *guard);
void eigs_json_parse_silence_end(EigsStderrSilence *guard);
/* Front-end text diagnostics only. Suppression nests on the calling thread.
 * Use fprintf directly here so freestanding builds need no vfprintf. */
void eigs_diag_suppress_begin(void);
void eigs_diag_suppress_end(void);
FILE *eigs_diag_stream(void);
#define EIGS_DIAG(...) do {                          \
    FILE *diag_out = eigs_diag_stream();             \
    if (diag_out) fprintf(diag_out, __VA_ARGS__);    \
} while (0)
int eigs_stderr_write(const char *s, size_t len, int newline);
int vm_current_line(void);             /* live source line (vm.c); 0 without a VM */
const char *vm_current_file(void);      /* stable source identity or <native> */
void eigs_record_first_error(int line, const char *msg);
void eigs_record_first_error_at(int line, int col, int len, const char *msg);
void eigs_record_lexer_error_at(int line, int col, int len, const char *msg);
void eigs_record_synth_error_code_at(int line, int col, int len,
                                     const char *code, const char *msg);
void eigs_record_first_error_code_at(int line, int col, int len,
                                     const char *code, const char *msg);
/* #407: one-line source excerpt + `^` caret under `col` (0-based), the
 * shared format for parse-time and runtime diagnostics. No-op when out or src is
 * NULL or the position is out of range. */
void eigs_print_caret_src(FILE *out, const char *src, int line, int col);
/* #1048: decode one UTF-8 character — length 1..4 if well-formed, 0 if the
 * bytes cannot start one (stray continuation, overlong, surrogate, > U+10FFFF,
 * bad continuation), -1 if the input ends inside a well-formed prefix. Every
 * diagnostic that renders bytes from the source funnels through it, so no
 * channel (stderr, `--lint --json`, the LSP's JSON-RPC) can emit half a
 * character. Defined in strbuf.c. */
int eigs_utf8_step(const unsigned char *s, size_t avail);
/* #1048: copy `src` into `dst` (`cap` bytes) as valid UTF-8 — whole characters
 * only, a byte that is not part of a well-formed one replaced with U+FFFD, an
 * incomplete tail dropped, and a copy that does not fit truncated on a
 * character boundary and marked "...". Defined in strbuf.c. */
void eigs_utf8_sanitize(char *dst, size_t cap, const char *src);
/* Append the JSON-escaped form of `s` (no surrounding quotes), at most
 * `limit` bytes, never splitting an escape or a character; returns the bytes
 * appended. A cut tail is dropped, any other bad byte becomes U+FFFD,
 * controls are escaped. Defined in strbuf.c. */
size_t eigs_json_escape_append(strbuf *sb, const char *s, size_t limit);
/* #407: register the compilation unit's raw source so column-carrying parse
 * errors print a one-line excerpt + caret. NULL = no excerpt (unchanged
 * output). Set before parse, clear after — the parser never reads it outside
 * a parse() call, so the caller's buffer lifetime only has to span parsing. */
void parser_set_caret_source(const char *src);

/* ---- Module cache (Phase 0a of the package design) ---- */
/* Hit: out_dict gets a new counted ref (caller decrefs). Miss: out_dict
 * is NULL and the caller must execute + put. Keyed on the *absolute*
 * resolved path. */
/* Embedder source provider (eigs_embed.h seam): returns module source
 * for `name` or NULL. Consulted by the module loader before the filesystem
 * (hosted) / as the only source (freestanding). */
const char *eigs_source_lookup(const char *name);

int  eigs_module_cache_get(const char *abs_path, Value **out_dict);
/* Adds (incref'ing dict and env, strdup'ing path). No-op if path already
 * cached — first writer wins, since two concurrent inserts of the same
 * module would be a bug anyway. */
/* 1 if this call stored the entry, 0 if the path was already cached (another
 * thread won the same import). #1144: the loser must adopt the cached
 * instance, not push its own — see module_loader.c. */
int  eigs_module_cache_put(const char *abs_path, Value *dict, Env *env);
/* Releases all cached refs. Called from gc_collect_at_exit before the
 * global env's container snapshot, so cached module dicts/envs are
 * dropped first and any pure-value cycle they hold goes through the
 * usual snapshot collection. */
void eigs_module_cache_clear(void);

/* In-flight load guard (#496). eigs_loading_active is true while `abs_path`
 * is between enter and leave — i.e. its load is on the current C stack.
 * import and load_file share this so a cycle that crosses the two (import
 * a → load_file b → import a) is still caught. LIFO in practice. */
int  eigs_loading_active(const char *abs_path);
void eigs_loading_enter(const char *abs_path);
void eigs_loading_leave(const char *abs_path);

/* #412: `how` — deadband-normalized settledness of the last observed step,
 * 1.0 (unmoved) .. 0.0 (moved by >= the settle deadband). Pure function of
 * the recorded dH, shared by the live INTERROGATE paths (vm.c) and the tape
 * history reader (trace.c) so `how is x at L` matches the live reading. */
double observer_settledness_dh(double dH);
double observer_settledness_step(double raw, double relative);
ObsSnapshot observer_slot_snapshot(const ObserverSlot *s);
EigsSlot observer_snapshot_query(const ObsSnapshot *s, int kind);
Value *observer_slot_readout(const ObserverSlot *s, int kind);

/* #711: entropy of the binding's CURRENT value, computed at query time —
 * the current-state channel of the entropy/dH split. Returns 1 + fills
 * *out when the slot holds a measurable value; never writes the slot. */
int observer_entropy_now(struct Env *e, int idx, double *out);
double compute_entropy(Value *v);             /* the #685 O(own-size) fold */
double compute_entropy_locked(Value *v);      /* namespace refreshed before caller's hold */

/* ---- Cross-file functions for tensor builtins ---- */
/* The double-precision kernels are always compiled in builtins_tensor.c so
 * every runtime variant uses the same implementation. */
void ne_softmax_buf(double *data, int64_t rows, int64_t cols);
void ne_matmul_buf(double *a, int64_t a_rows, int64_t a_cols,
                   double *b, int64_t b_cols, double *out);


/* ---- Handle table (opaque pointer indirection) ----
 * Table + lock + types declared up at the EigsState struct.
 *
 * #1146: every handed-out id carries the slot's GENERATION, and the two
 * operations that can race — resolve, and take-ownership-then-destroy — are
 * separate entry points:
 *
 *   handle_register   claim a free slot; *out_gen receives its generation.
 *   handle_lookup     resolve id+gen to the pointer, or NULL. A generation
 *                     mismatch means the slot no longer holds what this handle
 *                     names. `why` (optional) receives a HANDLE_CLAIM_* code so
 *                     the caller can hand it to handle_raise_unresolved.
 *   handle_lookup_slot resolve by RAW INDEX with no generation check. For the
 *                     table SCANS only (task.c walks 1..HANDLE_TABLE_SIZE-1);
 *                     never for a handle a program is holding.
 *   handle_claim      look up AND detach the slot in ONE hold of handle_mutex,
 *                     so exactly one caller can ever own the resource. This is
 *                     the fix for the double `pthread_join` in #1146 (1): two
 *                     joiners both passed the old lookup and both joined one
 *                     tid (POSIX UB — glibc never wakes the second: a HANG).
 *                     *why receives a HANDLE_CLAIM_* code on failure.
 *   handle_release    drop a slot, generation-checked. */
#define HANDLE_CLAIM_OK       0   /* claimed */
#define HANDLE_CLAIM_GONE     1   /* slot empty: already claimed/released */
#define HANDLE_CLAIM_STALE    2   /* slot live but a different generation */
#define HANDLE_CLAIM_TYPE     3   /* slot live, same generation, wrong kind */
#define HANDLE_CLAIM_BADVALUE 4   /* not a handle value at all (round 2) */
int    handle_register(void *ptr, HandleType type, uint32_t *out_gen);
void*  handle_lookup(int id, uint32_t gen, HandleType type, int *why);
void*  handle_lookup_slot(int idx, HandleType type);
void*  handle_claim(int id, uint32_t gen, HandleType type, int *why);
/* ROUND 2 (#1146 G2): the ONE place a refusal for an unresolved handle is
 * worded. Every kind — thread, channel, store — routes here, so a stale
 * handle SAYS "stale" in the same words whatever it names, and the wording
 * cannot drift between kinds as sites are added. Round 1 refused a stale
 * channel with `send: invalid channel`, which is correct but indistinguishable
 * from a handle that was never valid; a user cannot tell "you recycled this"
 * from "you made this up". `gone_verb` is the kind's own past participle
 * ("joined" for a thread, "closed" for a channel or store). */
void   handle_raise_unresolved(const char *who, const char *kind, int id,
                               int why, const char *gone_verb);
Value *builtin_spawn(Value *arg);
Value *builtin_thread_join(Value *arg);
/* Deterministic teardown of every resource in the handle table (builtins.c):
 * HANDLE_THREAD, HANDLE_CHANNEL, HANDLE_NET, HANDLE_STORE, and HANDLE_TASK.
 * Call once execution is done and the value world is still alive (before
 * env/thread teardown). */
void   handle_table_drain(struct EigsState *st);
unsigned handle_table_live_kinds(struct EigsState *st);
void   handle_release(int id, uint32_t gen);

/* `exit`: first request wins within the caller's evaluation scope. Workers
 * retain the scope captured at spawn, including across later host evals. */
void   eigs_state_request_exit(struct EigsState *st, int code);
int    eigs_state_exit_requested(struct EigsState *st, int *code);
void   eigs_state_set_graceful_exit_code(struct EigsState *st, int code);
int    eigs_state_graceful_exit_code(struct EigsState *st);
void   eigs_state_begin_eval(struct EigsState *st);
void   eigs_exit_scope_retain(EigsExitScope *scope);
void   eigs_exit_scope_release(EigsExitScope *scope);
void   eigs_thread_set_exit_scope(EigsExitScope *scope);

/* ---- EigenStore embedded database ---- */
void register_store_builtins(Env *env);
/* handle_table_drain's HANDLE_STORE pass (ext_store.c): closes the file and
 * frees a store the program never store_close'd. Report failures on the
 * owning state even when no thread is attached to it. */
void store_drain_handle(EigsState *st, void *ptr);

/* ---- Tape-stepper (#418; step.c, CLI-only) ----
 * Interactive debugger over a recorded trace tape: `--step <tape> [src]`.
 * Returns the process exit code (3 = version refusal, the replay rule). */
int eigenscript_step(const char *tape_path, const char *src_path);

/* ---- Formatter & Linter ---- */
int eigenscript_fmt(const char *path, int write_mode);
char* format_source_string(const char *source);  /* malloc'd; caller frees */

/* Structured lint diagnostic (for non-CLI consumers like the LSP). */
typedef struct {
    int  line;             /* 1-based source line */
    int  col;              /* 0-based column of the offending token (0 = unknown) */
    int  len;              /* token length; 0 = unknown → whole-line range */
    char code[8];          /* stable code, e.g. "W001" */
    char severity[16];     /* "warning" / "error" / "hint" — sized to
                            * LintWarning.level so the copy in lint_collect
                            * can't truncate */
    char message[256];
} LintDiag;
/* Run all lint checks on an already-parsed AST; fill out[] (up to max),
 * return the count. `path` = the source file's filesystem path (NULL if
 * unknown); it anchors E003's literal-load_file resolution, which reads the
 * loaded files — otherwise no I/O. `source` = the raw source text (NULL if
 * unavailable); it carries the `# lint: loaded-by` fragment directive
 * (#460) — the LSP passes the live doc buffer so as-you-type edits to the
 * directive take effect. Used by the LSP to publish diagnostics. */
int lint_collect(ASTNode *ast, const char *path, const char *source,
                 LintDiag *out, int max);
/* Allocate and return every diagnostic. The caller owns the returned array. */
LintDiag *lint_collect_alloc(ASTNode *ast, const char *path,
                             const char *source, int *count);
/* 1 if the source carries a file-wide `# lint: allow-file <code>` directive
 * for `code` (or `all`). Callers of lint_collect apply it themselves (the
 * CLI and the LSP both do) — suppression filters lint_collect's OUTPUT;
 * the loaded-by directive feeds its INPUT via the `source` param above. */
int lint_file_allows(const char *source, const char *code);
int eigenscript_lint(const char *path, int json_mode, int fail_on_warning);
/* #734: the --api surface index — builtins from the live registry,
 * extensions from ext_names.h by group, public defines from stdlib modules with
 * their parameter lists. Name resolution in one call; conventions stay
 * in docs/reference/BUILTINS.md / docs/reference/STDLIB.md. Hosted-only (lint_host.c). */
int eigs_api_dump(FILE *out, int json);

/* Seed the shared drand48 stream from entropy unless seed_random already pinned it. */
void eigs_ensure_random_seeded(void);
/* The libc drand48 family owns one process-global state.  These are the only
 * entry points runtime code may use, so seeding and draws share one lock. */
double eigs_random_double(void);
long eigs_random_long(void);
void eigs_seed_random(int64_t seed);

#endif /* EIGENSCRIPT_H */
