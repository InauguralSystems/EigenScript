/* ================================================================
 * EigenScript Bytecode Compiler — AST to bytecode
 * ================================================================ */

#include "eigenscript.h"
#include "env_flag.h"
#include "fsutil.h"
#include "vm.h"
#include "trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#if !EIGENSCRIPT_FREESTANDING
#include <sys/stat.h>  /* stat/S_ISREG — reject a non-regular speculative target */
#endif

#include "recurrence.h"

static __attribute__((noinline)) void attach_recurrence(const ASTNode *def,
                                                         EigsChunk *chunk) {
    RecurrencePlan plan = {0};
    if (!recurrence_analyze(def, chunk, &plan)) return;
    chunk->recurrence = xmalloc(sizeof(plan));
    *chunk->recurrence = plan;
}

/* ---- Compiler state ---- */

#define MAX_LOCALS 512

typedef struct {
    char    *name;
    uint32_t hash;
    int      depth;     /* scope depth (0 = function-level) */
    int      slot;
    int      captured;
    int      hidden;    /* compiler-only slot; never participates in source
                         * name resolution (its name is diagnostic only) */
    int      retired;   /* #1105: a fresh `for` binder's slot after its loop.
                         * Still owned by the frame (the slot index stays
                         * allocated) but invisible to name resolution, so a
                         * post-loop read compiles to OP_GET_NAME and raises
                         * `undefined variable` like module scope does. */
} Local;

typedef struct {
    int *break_jumps;   /* grown on demand — a fixed cap here once dropped the
                         * 65th break's jump while still emitting its env
                         * cleanup: double free (#335) */
    int  break_count;
    int  break_cap;
    int  continue_target;
    int  scope_depth;
    int  has_fresh_env; /* 1 if loop emits OP_LOOP_ENV_FRESH per iteration (for-loops) */
    int  unobs_depth_at_entry; /* #871: c->unobs_depth when the loop opened —
                              * break/continue leave every `unobserved:` block
                              * they jump out of, exactly as they leave `try`. */
    int  try_depth_at_entry; /* c->try_depth when the loop opened — break/continue
                              * must emit one OP_TRY_END per try block they jump
                              * out of, or the handler stays registered (#726) */
    int  lexical_depth_at_entry;
} LoopCtx;

/* Dynamic set of name pointers used for escape analysis & module-name tracking.
 * Strings are NOT owned (point into AST nodes); only the array is malloc'd. */
typedef struct {
    const char **names;
    int          count;
    int          cap;
    int         *index;      /* open addressing: slot -> names idx+1, 0=empty.
                              * The linear-scan dedup/lookup it replaces was
                              * the second quadratic compile cost on many-name
                              * programs (#341). */
    int          index_cap;  /* power of two; 0 until first add */
} NameSet;

typedef struct Compiler {
    EigsChunk        *chunk;
    struct Compiler  *enclosing;
    /* Keep MAX_LOCALS off the recursive compiler stack. Only the prefix
     * below local_count is live. add_local initializes every field before
     * advancing the count, so unused slots need no initialization. */
    Local            *locals;
    int               local_count;
    int               scope_depth;
    LoopCtx         **loops;        /* stack of heap-allocated ctxs; a pointer
                                     * array (not a LoopCtx array) so growth
                                     * can't dangle an outer loop's lp held
                                     * across compile_block (#336) */
    int               loop_depth;
    int               loop_cap;
    Env              *env;          /* for resolving globals at compile time */
    int               stack_depth;  /* tracked stack depth for validation */
    int               max_stack;    /* high-water mark */
    int               param_count;  /* number of function params (for local opt) */
    NameSet          *observed;      /* borrowed unit demand, NULL for dynamic readers */
    NameSet           captured;     /* names captured by nested closures (slow path) */
    NameSet           interrogated; /* names used in `who/when is x` (slow path for assign_counts) */
    NameSet           env_bound;    /* Names that must stay by name across all assignments,
                                     * including bindings first made on a conditional path. */
    /* #1074: names bound by an ACTIVE loop env in this function (a `for`
     * binder on the LOOP_ENV_FRESH/persist path, i.e. interrogated or
     * shadowing an outer/module name). A body write of such a name must
     * land in that loop env (OP_SET_NAME_LOCAL binds in frame->env, the
     * loop env while the body runs); routing it to the function env by
     * name (SET_FN_NAME_LOCAL) split the storage -- the body's next read
     * walked the chain, met the binder in the loop env first, and never
     * saw the write (`7 8` instead of `17 18`), while the post-loop read
     * saw it. A stack, not a set: the same name can bind nested loop envs. */
    const char      **lev_names;
    int               lev_count;
    int               lev_cap;
    const char      **lex_names;   /* active comprehension/catch binders */
    int              *lex_depths;  /* child-environment depth each opened */
    int               lex_count;
    int               lex_cap;
    int               lexical_depth;
    NameSet          *module_names; /* root-compiler-owned: names defined at module scope */
    NameSet           module_slot_names; /* root-compiler-owned: names promoted to module slots */
    ASTNode          *root_ast;     /* root-compiler-owned: full AST for escape analysis */
    int               last_line;    /* #174: last OP_LINE value emitted; -1 = "next emit must
                                     * stamp the line". Reset at every basic-block boundary
                                     * (patch_jump targets, emit_loop, loop_start capture,
                                     * after CALL/DISPATCH/RETURN, fn entry). */
    int               req_lo, req_hi; /* #1425: min/max line passed to emit_line (requested,
                                     * deduped or not) since compile_operand_then_op opened
                                     * its window; meaningful only inside that window. */
    int               dispatch_rebound; /* #459, root-computed and copied to fn
                                     * compilers: the unit binds `dispatch`
                                     * somewhere (any scope) or references
                                     * `eval`, so the OP_DISPATCH
                                     * superinstruction must not fire — the
                                     * normal name-call path honors the user
                                     * binding, and the builtin fallback is
                                     * semantically identical (fail-open). */
    int               unobs_depth;  /* #871: lexical `unobserved:` nesting here.
                                     * g_unobserved_depth is a runtime counter
                                     * that only UNOBSERVED_END decrements, so
                                     * every non-fallthrough exit must emit its
                                     * own — same disease as #726's try_depth. */
    int               try_depth;    /* #726: lexical `try` nesting at this point in
                                     * THIS function's body (a nested AST_FUNC gets
                                     * its own Compiler, so it restarts at 0 —
                                     * matching the per-CallFrame handler stack).
                                     * Drives the non-local-exit OP_TRY_END
                                     * unwinding and the MAX_TRY_HANDLERS cap. */
} Compiler;

int g_compile_module_slots = 0;

/* ---- NameSet helpers ---- */

/* Keyed (#3112): `eval` and `sandbox_run` compile runtime text, so a name
 * set can hold names an input chose. */
static uint32_t name_set_hash(const char *name) {
    return env_hash_name(name);
}

static void name_set_index_insert(NameSet *s, uint32_t h, int idx) {
    uint32_t mask = EIGS_NARROW(uint32_t, s->index_cap) - 1;
    uint32_t slot = h & mask;
    while (s->index[slot]) slot = (slot + 1) & mask;
    s->index[slot] = idx + 1;
}

static void name_set_index_grow(NameSet *s) {
    int new_cap = s->index_cap ? s->index_cap * 2 : 16;
    free(s->index);
    s->index = xcalloc(new_cap, sizeof(int));
    s->index_cap = new_cap;
    for (int i = 0; i < s->count; i++)
        name_set_index_insert(s, name_set_hash(s->names[i]), i);
}

static int name_set_has(const NameSet *s, const char *name) {
    if (!s || s->count == 0) return 0;
    uint32_t mask = EIGS_NARROW(uint32_t, s->index_cap) - 1;
    uint32_t slot = name_set_hash(name) & mask;
    while (s->index[slot]) {
        const char *have = s->names[s->index[slot] - 1];
        if (have == name || strcmp(have, name) == 0) return 1;
        slot = (slot + 1) & mask;
    }
    return 0;
}

static void name_set_add(NameSet *s, const char *name) {
    if (!name) return;
    if ((s->count + 1) * 2 > s->index_cap) name_set_index_grow(s);
    if (name_set_has(s, name)) return;
    if (s->count >= s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->names = xrealloc(s->names, s->cap * sizeof(const char *));
    }
    name_set_index_insert(s, name_set_hash(name), s->count);
    s->names[s->count++] = name;
}

static void name_set_free(NameSet *s) {
    free(s->names);
    s->names = NULL;
    free(s->index);
    s->index = NULL;
    s->count = s->cap = s->index_cap = 0;
}

/* Swap-remove + index rebuild. The removal sites (param filtering) used
 * to swap entries directly, which is fine for a linear array but stales
 * the hash index. These sets are tiny (a function's captured names), so
 * the rebuild is cheap. */
static void name_set_remove(NameSet *s, const char *name) {
    for (int i = 0; i < s->count; i++) {
        if (s->names[i] == name || strcmp(s->names[i], name) == 0) {
            s->names[i] = s->names[--s->count];
            memset(s->index, 0, s->index_cap * sizeof(int));
            for (int k = 0; k < s->count; k++)
                name_set_index_insert(s, name_set_hash(s->names[k]), k);
            return;
        }
    }
}

static int lev_has(const Compiler *c, const char *name) {
    for (int i = c->lev_count - 1; i >= 0; i--)
        if (strcmp(c->lev_names[i], name) == 0) return 1;
    return 0;
}
static void lev_push(Compiler *c, const char *name) {
    if (c->lev_count == c->lev_cap) {
        c->lev_cap = c->lev_cap ? c->lev_cap * 2 : 4;
        c->lev_names = xrealloc(c->lev_names, EIGS_NARROW(size_t, c->lev_cap) * sizeof(const char *));
    }
    c->lev_names[c->lev_count++] = name;
}

static int lexical_has(const Compiler *c, const char *name) {
    for (int i = c->lex_count - 1; i >= 0; i--)
        if (strcmp(c->lex_names[i], name) == 0) return 1;
    return 0;
}

static void lexical_push(Compiler *c, const char *name) {
    if (c->lex_count == c->lex_cap) {
        c->lex_cap = c->lex_cap ? c->lex_cap * 2 : 4;
        c->lex_names = xrealloc(c->lex_names,
                                EIGS_NARROW(size_t, c->lex_cap) * sizeof(const char *));
        c->lex_depths = xrealloc(c->lex_depths,
                                 EIGS_NARROW(size_t, c->lex_cap) * sizeof(int));
    }
    c->lex_names[c->lex_count] = name;
    c->lex_depths[c->lex_count] = c->lexical_depth;
    c->lex_count++;
}

/* ---- Forward declarations ---- */
static int for_loop_reads_observer(ASTNode *node);   /* #1062, defined after obs_ast_scan */
static void compile_node(Compiler *c, ASTNode *node);
static void compile_node_inner(Compiler *c, ASTNode *node);
static void compile_block(Compiler *c, ASTNode **stmts, int count);
static void check_discarded_interrogative(ASTNode *stmt);   /* #869 */

/* ---- Loop-context stack (#335/#336) ----
 * Push/pop are strictly balanced within each AST_LOOP/AST_FOR case, so the
 * stack frees itself when the outermost loop pops — no compiler-teardown
 * hook needed. */
static LoopCtx *loop_push(Compiler *c) {
    if (c->loop_depth == c->loop_cap) {
        c->loop_cap = c->loop_cap ? c->loop_cap * 2 : 8;
        c->loops = xrealloc_array(c->loops, c->loop_cap, sizeof(LoopCtx*));
    }
    LoopCtx *lp = xcalloc(1, sizeof(LoopCtx));
    lp->try_depth_at_entry = c->try_depth;
    lp->unobs_depth_at_entry = c->unobs_depth;
    lp->lexical_depth_at_entry = c->lexical_depth;
    c->loops[c->loop_depth++] = lp;
    return lp;
}

static void loop_pop(Compiler *c) {
    LoopCtx *lp = c->loops[--c->loop_depth];
    free(lp->break_jumps);
    free(lp);
    if (c->loop_depth == 0) {
        free(c->loops);
        c->loops = NULL;
        c->loop_cap = 0;
    }
}

static void loop_add_break(LoopCtx *lp, int jump_offset) {
    if (lp->break_count == lp->break_cap) {
        lp->break_cap = lp->break_cap ? lp->break_cap * 2 : 8;
        lp->break_jumps = xrealloc_array(lp->break_jumps, lp->break_cap, sizeof(int));
    }
    lp->break_jumps[lp->break_count++] = jump_offset;
}

/* Cap the compiler's recursion depth over the AST. The walk overflows the C
 * stack on a pathological tree — a long postfix `a[0][0]…` or left-assoc binop
 * `1+1+…` chain, which the parser builds iteratively and so the parse-depth
 * guard never sees. compile_node sees the *combined* depth (nesting + chains),
 * so one bound here covers every shape. Kept well below the worst-case
 * (-O0 + AddressSanitizer) ~180-frame stack-overflow point measured locally,
 * and far above any real expression depth. Reuses the per-thread parse_depth
 * counter (0 once parsing has finished). */
#define COMPILE_MAX_DEPTH 128

/* ---- Stack depth tracking ---- */

static void adjust_stack(Compiler *c, int delta) {
    c->stack_depth += delta;
    if (c->stack_depth > c->max_stack)
        c->max_stack = c->stack_depth;
    if (c->stack_depth < 0) {
        EIGS_DIAG("[compiler] stack underflow at bytecode offset %d (depth=%d)\n",
                c->chunk->code_len, c->stack_depth);
        c->stack_depth = 0;
    }
}

/* ---- Emit helpers ---- */

/* Stack effect of each opcode.
 * #737: exhaustive switch on OpCode, NO default arm — -Werror=switch
 * makes a new opcode a build error here instead of a silent depth-0
 * assumption (a wrong depth surfaces as stack corruption far from the
 * cause). Dynamic-effect opcodes are listed explicitly and return 0;
 * their emit sites adjust the depth with the real operand. */
static int op_stack_effect(uint8_t op8) {
    OpCode opcode = op8;
    switch (opcode) {
    /* Push 1 */
    case OP_CONST: case OP_NULL: case OP_NUM_ZERO: case OP_NUM_ONE:
    case OP_INT_ZERO: case OP_INT_ONE: case OP_INT_CONST:
    case OP_TRUE: case OP_FALSE:
    case OP_GET_LOCAL: case OP_GET_NAME: case OP_DUP:
    case OP_PREDICATE: case OP_LISTCOMP_BEGIN:
    case OP_REPORT_SLOT: case OP_REPORT_NAME:
    case OP_REPORT_VALUE_SLOT: case OP_REPORT_VALUE_NAME:
    case OP_TRAJECTORY_SLOT: case OP_TRAJECTORY_NAME:
    case OP_OBSERVE_VALUE_SLOT: case OP_OBSERVE_VALUE_NAME:
    case OP_PREDICATE_SLOT: case OP_PREDICATE_NAME:
        return 1;
    /* Push 2 */
    case OP_DUP2:
        return 2;
    /* Pop 1 */
    case OP_POP:
        return -1;
    /* Pop 2, push 1 = net -1 */
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_IDIV:
    case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR:
    case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
    case OP_INDEX_GET:
        return -1;
    /* Pop 1, push 1 = net 0 */
    case OP_NEG: case OP_NOT: case OP_BNOT:
    case OP_INTERROGATE:
        return 0;
    /* SET: peek, no change */
    case OP_SET_LOCAL: case OP_SET_LOCAL_INTERNAL: case OP_SET_NAME: case OP_SET_NAME_LOCAL:
    case OP_SET_FN_NAME_LOCAL:
    case OP_OBSERVE_ASSIGN: case OP_OBSERVE_ASSIGN_LOCAL:
    case OP_OBSERVE_NAME_POST:   /* #262 Phase-3: peeks TOS, no stack change */
        return 0;
    /* Jumps: conditional pops 1, unconditional 0, peek 0 */
    case OP_JUMP_IF_FALSE: case OP_JUMP_IF_TRUE:
        return -1;
    case OP_JUMP: case OP_JUMP_BACK:
    case OP_JUMP_IF_FALSE_PEEK: case OP_JUMP_IF_TRUE_PEEK:
        return 0;
    /* Dot: pop target push result = 0 */
    case OP_DOT_GET:
        return 0;
    /* Dot set: pop value, pop target, push value = -1 */
    case OP_DOT_SET:
        return -1;
    /* Superinstructions */
    case OP_LOCAL_DOT_GET:  /* push result = +1 */
        return 1;
    case OP_LOCAL_DOT_SET:  /* peek TOS, write to local.field = 0 */
        return 0;
    case OP_LOCAL_IDX_GET:  /* push result = +1 */
        return 1;
    case OP_LOCAL_IDX_DOT_GET:  /* push result = +1 */
        return 1;
    case OP_LOCAL_IDX_DOT_SET:  /* peek TOS, write = 0 */
        return 0;
    case OP_INTERROGATE_NAMED:  /* pop 1, push 1 = 0 */
    case OP_INTERROGATE_NAMED_WHEN: /* pop ordinal, push result = 0 */
    case OP_INTERROGATE_NAMED_AT:  /* pop line, push result = 0 */
        return 0;
    case OP_DEFAULT_PARAM:  /* conditional skip — no stack change */
        return 0;
    case OP_DESTRUCTURE_UNPACK:  /* dynamic: -1 + n; caller adjusts directly */
        return 0;
    case OP_SLICE_GET:  /* pop end, start, target; push slice = -2 */
        return -2;
    /* Index set: pop value, pop index, pop target, push value = -2 */
    case OP_INDEX_SET:
        return -2;
    /* Return: special */
    case OP_RETURN: case OP_RETURN_NULL:
        return 0;
    /* Loop env: no stack change */
    case OP_LOOP_ENV_FRESH: case OP_LOOP_ENV_END: case OP_LOOP_ENV_CLEAR:
        return 0;
    /* Iterator: SETUP pops iterable pushes state = 0; NEXT pushes elem = +1 */
    case OP_ITER_SETUP:
        return 0;
    case OP_ITER_NEXT:
        return 1; /* on non-exit path */
    /* Try: no stack change */
    case OP_TRY_BEGIN: case OP_TRY_END:
        return 0;
    /* Loop guards: exit-jump only, no stack change. (#737: these two fell
     * through the old default arm — right answer, by accident.) */
    case OP_LOOP_STALL_CHECK: case OP_LOOP_CAP_CHECK: case OP_LOOP_ENTER:
    case OP_LOOP_STALL_NAMED: case OP_LOOP_CAP_NAMED:
        return 0;
    case OP_LOOP_ENTER_NAMED:
        return 1;
    case OP_LOOP_EXIT_NAMED:
        return -1;
    /* Observer blocks: no stack change */
    case OP_UNOBSERVED_BEGIN: case OP_UNOBSERVED_END:
        return 0;
    /* Line: no stack change */
    case OP_LINE: case OP_BINARY_LINE: case OP_BINARY_LINE_END:
        return 0;
    /* Break/continue: no stack change (compiler emits as jumps) */
    case OP_BREAK: case OP_CONTINUE:
        return 0;
    /* Closure: pushes 1 */
    case OP_CLOSURE:
        return 1;
    /* LISTCOMP_APPEND: pops 1 */
    case OP_LISTCOMP_APPEND:
        return -1;
    /* IMPORT: pushes 1 */
    case OP_IMPORT:
        return 1;
    /* DISPATCH: pop 3 (table, key, arg), push 1 = -2 */
    case OP_DISPATCH:
        return -2;
    /* Dynamic — the emit site adjusts by the real operand count. */
    case OP_CALL:    /* pops argc + fn, pushes result */
    case OP_LIST:    /* pops count, pushes list */
    case OP_DICT:    /* pops 2*count, pushes dict */
    case OP_MATCH:   /* dispatch; compiled arms manage their own depth */
        return 0;
    case OP_WIDE:    /* placeholder — never emitted */
        return 0;
    case OP_COUNT:   /* sentinel — never emitted */
        return 0;
    }
    return 0;   /* unreachable */
}

static void emit(Compiler *c, uint8_t op, int line) {
    chunk_emit(c->chunk, op, line);
    adjust_stack(c, op_stack_effect(op));
}

static void emit_op_u16(Compiler *c, uint8_t op, uint16_t arg, int line) {
    chunk_emit(c->chunk, op, line);
    chunk_emit_u16(c->chunk, arg, line);
    adjust_stack(c, op_stack_effect(op));
}

/* #630: 32-bit operand form (OP_LINE only). */
static void emit_op_u32(Compiler *c, uint8_t op, uint32_t arg, int line) {
    chunk_emit(c->chunk, op, line);
    chunk_emit_u32(c->chunk, arg, line);
    adjust_stack(c, op_stack_effect(op));
}

static void emit_op_u16_u16(Compiler *c, uint8_t op, uint16_t arg1, uint16_t arg2, int line) {
    chunk_emit(c->chunk, op, line);
    chunk_emit_u16(c->chunk, arg1, line);
    chunk_emit_u16(c->chunk, arg2, line);
    adjust_stack(c, op_stack_effect(op));
}

static void emit_op_u16_u16_u16(Compiler *c, uint8_t op, uint16_t a1, uint16_t a2, uint16_t a3, int line) {
    chunk_emit(c->chunk, op, line);
    chunk_emit_u16(c->chunk, a1, line);
    chunk_emit_u16(c->chunk, a2, line);
    chunk_emit_u16(c->chunk, a3, line);
    adjust_stack(c, op_stack_effect(op));
}

static void emit_call(Compiler *c, uint16_t argc, ASTNode *call) {
    int line = call->line;
    chunk_emit(c->chunk, OP_CALL, line);
    chunk_emit_u16(c->chunk, argc, line);
    ASTNode *fn = call->data.relation.left;
    if (fn->type == AST_DOT && fn->data.dot.target->type == AST_IDENT) {
        EigsChunk *chunk = c->chunk;
        if (chunk->member_call_count == chunk->member_call_cap) {
            int cap = chunk->member_call_cap ? chunk->member_call_cap * 2 : 8;
            chunk->member_calls = xrealloc_array(chunk->member_calls, cap,
                                                 sizeof(*chunk->member_calls));
            chunk->member_call_cap = cap;
        }
        strbuf name;
        strbuf_init(&name);
        strbuf_append(&name, fn->data.dot.target->data.ident.name);
        strbuf_append_char(&name, '.');
        strbuf_append(&name, fn->data.dot.key);
        chunk->member_calls[chunk->member_call_count++] =
            (EigsMemberCall){chunk->code_len, strbuf_finish(&name)};
    }
    /* CALL pops fn + argc args, pushes result = -(argc+1) + 1 = -argc */
    adjust_stack(c, -EIGS_NARROW(int, argc));
    /* #174: the callee runs its own OP_LINE stream, leaving the VM's
     * current_line on whatever it returned from. The next instruction
     * here must restamp. */
    c->last_line = -1;
}

static void emit_list(Compiler *c, uint16_t count, int line) {
    chunk_emit(c->chunk, OP_LIST, line);
    chunk_emit_u16(c->chunk, count, line);
    /* LIST pops count items, pushes list = -(count) + 1 = -(count-1) */
    adjust_stack(c, -EIGS_NARROW(int, count) + 1);
}

static void emit_dict(Compiler *c, uint16_t count, int line) {
    chunk_emit(c->chunk, OP_DICT, line);
    chunk_emit_u16(c->chunk, count, line);
    /* DICT pops count*2 items (keys+values), pushes dict */
    adjust_stack(c, -EIGS_NARROW(int, count) * 2 + 1);
}

static int emit_jump(Compiler *c, uint8_t op, int line) {
    chunk_emit(c->chunk, op, line);
    adjust_stack(c, op_stack_effect(op));
    int patch = c->chunk->code_len;
    chunk_emit_u16(c->chunk, 0xFFFF, line);
    return patch;
}

static void patch_jump(Compiler *c, int offset) {
    chunk_patch_jump(c->chunk, offset, 2);
    /* #174: the next emit lands at the jump target — control may arrive
     * from either fall-through or this jump, so the runtime current_line
     * could be anything. Force the next OP_LINE through. */
    c->last_line = -1;
}

/* Ordinary --json runs report the recorded diagnostic once at the CLI or
 * VM boundary. Suppress only compiler text in this state, including when a
 * worker compiles an eval or module. */
static void compile_error(int line, const char *message) {
    if (!g_json_diagnostics) {
        if (line >= 0) EIGS_DIAG("Compile error line %d: %s\n", line, message);
        else EIGS_DIAG("Compile error: %s\n", message);
    }
    eigs_record_first_error(line < 0 ? 0 : line, message);
}

static void emit_loop(Compiler *c, int loop_start, int line) {
    chunk_emit(c->chunk, OP_JUMP_BACK, line);
    int offset = c->chunk->code_len - loop_start + 2;
    if (offset > 0xFFFF) {
        /* Back-edge too far for a u16 operand. The old code silently
         * truncated it (wrong back-jump → corrupt control flow). Flag the
         * error and clamp to an in-bounds 0 so nothing executes a wild jump. */
        compile_error(line, "bytecode loop offset too large");
        g_parse_errors++;
        offset = 0;
    }
    chunk_emit_u16(c->chunk, EIGS_NARROW(uint16_t, offset), line);
    /* #174: the next emit is past the back-jump; the loop's exit edge
     * lands either here (fall-through after a false condition) or via
     * a patched forward jump. Both are merge points. */
    c->last_line = -1;
}

/* #174: capture loop_start. The bytecode emitted next is a back-edge
 * target, so future iterations re-enter with the previous iteration's
 * current_line state. Reset so the first instruction at loop_start
 * stamps the line. */
static int capture_loop_start(Compiler *c) {
    c->last_line = -1;
    return c->chunk->code_len;
}

/* #174: dedup OP_LINE emission. Per-AST-node line stamps spammed the
 * dispatch loop with redundant updates (most child nodes share their
 * parent's line). Emit only when the line changes; reset at every
 * basic-block boundary so we never *skip* a stamp the runtime needs. */
static void emit_line(Compiler *c, int line) {
    if (line < c->req_lo) c->req_lo = line;   /* #1425: see compile_operand_then_op */
    if (line > c->req_hi) c->req_hi = line;
    if (c->last_line == line) return;
    emit_op_u32(c, OP_LINE, EIGS_NARROW(uint32_t, line), line);   /* #630: 32-bit — was (uint16_t), wrapped past line 65535 */
    c->last_line = line;
}

/* #1381: a statement is filed under its FIRST line. A store whose value
 * expression moved the stamp to a later line (a multi-line list, string or
 * interpolation), or that runs after the stamp went elsewhere (a loop body,
 * a call, a jump target), re-stamps `line` first. A no-op when the stamp is
 * known to be on `line` already; after a call or a jump target it is not
 * known, so a one-line call-valued assignment gains one OP_LINE. */
static void restamp_line(Compiler *c, int line) {
    emit_line(c, line);   /* emit_line's own dedup is exactly the test */
}

/* #1425: scope the operator line to the binary instruction. Saving the
 * runtime line, rather than guessing from last_line, preserves whichever
 * short-circuit/conditional operand path executed. Calls also invalidate
 * last_line. Only a differing stamp needs the scope; one-line bytecode stays
 * identical. The markers surround one non-calling instruction, so scopes
 * cannot nest or suspend. An error unwinds before BINARY_LINE_END and keeps
 * the operator line for its diagnostic; success restores both line caches. */
static void compile_operand_then_op(Compiler *c, ASTNode *rhs, uint8_t opc, int op_line) {
    int lo = c->req_lo, hi = c->req_hi;
    c->req_lo = INT_MAX; c->req_hi = INT_MIN;
    compile_node(c, rhs);
    int spans = c->req_lo != op_line || c->req_hi != op_line;
    if (c->req_lo > lo) c->req_lo = lo;
    if (c->req_hi < hi) c->req_hi = hi;
    if (!opc) return;
    int scope = spans && c->last_line != op_line;
    if (scope) emit_op_u32(c, OP_BINARY_LINE, EIGS_NARROW(uint32_t, op_line), op_line);
    emit(c, opc, op_line);
    if (scope) emit(c, OP_BINARY_LINE_END, op_line);
}

/* ---- Constant helpers ---- */

/* u16 operand ceiling: constant indices are encoded as 16-bit operands
 * everywhere (OP_CONST, the name ops, ...). A chunk can have 65536
 * constants, but its largest encodable index is 65535. Reject larger
 * indices here so a program error never reaches the checked emitter. */
static int check_const_index(int idx) {
    if (idx > 0xFFFF) {
        /* Report once (the first index past the line is exactly 0x10000 —
         * dedup returns only existing indices below it); count every
         * occurrence so the post-compile gate always aborts. */
        if (idx == 0x10000) {
            compile_error(-1, "constant pool exceeds 65536 entries in one chunk");
        }
        g_parse_errors++;
        return 0;   /* in-bounds placeholder; the post-compile gate aborts */
    }
    return idx;
}

static int add_string_constant(Compiler *c, const char *str) {
    Value *v = make_str(str);
    int idx = chunk_add_constant(c->chunk, v);
    val_decref(v);
    return check_const_index(idx);
}

static int add_num_constant(Compiler *c, double num) {
    Value *v = make_float(num);
    int idx = chunk_add_constant(c->chunk, v);
    val_decref(v);
    return check_const_index(idx);
}

static int add_int_constant(Compiler *c, int64_t integer) {
    Value *v = make_int(integer);
    int idx = chunk_add_constant(c->chunk, v);
    val_decref(v);
    return check_const_index(idx);
}

/* A fused literal index is an exact u16 for either numeric kind. Check
 * before casting: large int/float literals must take the generic path. */
static int literal_index_u16(const ASTNode *node, int *out) {
    EigsNum n = node->data.number;
    if (n.is_int) {
        if (n.value.i64 < 0 || n.value.i64 > 0xFFFF) return 0;
        *out = EIGS_NARROW(int, n.value.i64);
        return 1;
    }
    return FLOAT_TO_INT_EXACT_RANGE(n.value.f64, int, 0, 65535, out);
}

/* ---- Local variable tracking ---- */

static int resolve_local(Compiler *c, const char *name, uint32_t hash) {
    if (lexical_has(c, name)) return -1;
    for (int i = c->local_count - 1; i >= 0; i--) {
        if (c->locals[i].retired || c->locals[i].hidden) continue;
        if (c->locals[i].hash == hash && strcmp(c->locals[i].name, name) == 0)
            return c->locals[i].slot;
    }
    return -1;
}

/* #895: slot resolution for the observer call-forms whose operand is a bare
 * name — `report of x`, `report_value of x`, `trajectory of x`, `observe of x`,
 * `<predicate> of x`. Each picks a *_SLOT opcode when the name is a frame slot
 * and a *_NAME opcode otherwise, and each used to ask for the slot only inside
 * a function (`c->enclosing`). At module scope that is wrong for exactly the
 * names an `unobserved:` block promotes to module slots (Part B): the binding
 * is a slot, so the *_NAME opcode's env lookup finds nothing and the form
 * raised `undefined variable` for a name a plain read of resolves two lines
 * later. Mirrors the AST_IDENT read path — module scope resolves a slot only
 * for a promoted name, so an ordinary module binding still takes *_NAME. */
static int resolve_observer_operand_slot(Compiler *c, ASTNode *id) {
    const char *name = id->data.ident.name;
    if (!c->enclosing && !name_set_has(&c->module_slot_names, name)) return -1;
    uint32_t h = id->name_hash ? id->name_hash : env_hash_name(name);
    return resolve_local(c, name, h);
}

static int add_local(Compiler *c, const char *name, uint32_t hash) {
    if (c->local_count >= MAX_LOCALS) return -1;
    int slot = c->local_count;
    c->locals[slot].name = (char *)name;
    c->locals[slot].hash = hash;
    c->locals[slot].depth = c->scope_depth;
    c->locals[slot].slot = slot;
    c->locals[slot].captured = 0;
    c->locals[slot].hidden = 0;
    c->locals[slot].retired = 0;
    c->local_count++;
    return slot;
}

static int add_hidden_local(Compiler *c, const char *diagnostic_name) {
    int slot = add_local(c, diagnostic_name, env_hash_name(diagnostic_name));
    if (slot >= 0) c->locals[slot].hidden = 1;
    return slot;
}

/* ---- Binary operator mapping ---- */

static uint8_t binop_to_opcode(const char *op) {
    if (op[0] == '+' && op[1] == 0) return OP_ADD;
    if (op[0] == '-' && op[1] == 0) return OP_SUB;
    if (op[0] == '*' && op[1] == 0) return OP_MUL;
    if (op[0] == '/' && op[1] == 0) return OP_DIV;
    if (op[0] == '/' && op[1] == '/') return OP_IDIV;
    if (op[0] == '%' && op[1] == 0) return OP_MOD;
    if (op[0] == '&' && op[1] == 0) return OP_BAND;
    if (op[0] == '|' && op[1] == 0) return OP_BOR;
    if (op[0] == '^' && op[1] == 0) return OP_BXOR;
    if (op[0] == '<' && op[1] == '<') return OP_SHL;
    if (op[0] == '>' && op[1] == '>') return OP_SHR;
    if (op[0] == '<' && op[1] == 0) return OP_LT;
    if (op[0] == '>' && op[1] == 0) return OP_GT;
    if (op[0] == '<' && op[1] == '=') return OP_LE;
    if (op[0] == '>' && op[1] == '=') return OP_GE;
    if (op[0] == '=' && op[1] == 0) return OP_EQ;
    if (op[0] == '!' && op[1] == '=') return OP_NE;
    return 0;
}

/* ---- AST walkers for escape analysis ---- */

/* Forward decl */
static void collect_referenced_names(ASTNode *node, NameSet *out);

/* Like collect_referenced_names, but skips the subtree rooted at `skip` (pointer
 * comparison). Used by module-slot escape analysis to find names referenced
 * OUTSIDE a particular unobserved block. */
/* A single conditional on the false edge represents another arm.
 * All compiler walks must follow this spine without C recursion. */
static int next_arm(const ASTNode *node) {
    return node->data.cond.else_count == 1 &&
           node->data.cond.else_body[0]->type == AST_IF;
}

static void collect_referenced_names_skip(ASTNode *node, ASTNode *skip, NameSet *out) {
    if (!node || node == skip) return;
    switch (node->type) {
    case AST_IDENT:
        name_set_add(out, node->data.ident.name);
        break;
    case AST_ASSIGN:
        name_set_add(out, node->data.assign.name);
        collect_referenced_names_skip(node->data.assign.expr, skip, out);
        break;
    case AST_BINOP:
        collect_referenced_names_skip(node->data.binop.left, skip, out);
        collect_referenced_names_skip(node->data.binop.right, skip, out);
        break;
    case AST_UNARY:
        collect_referenced_names_skip(node->data.unary.operand, skip, out);
        break;
    case AST_RELATION:
        collect_referenced_names_skip(node->data.relation.left, skip, out);
        collect_referenced_names_skip(node->data.relation.right, skip, out);
        break;
    case AST_IF:
        for (;;) {
            collect_referenced_names_skip(node->data.cond.cond, skip, out);
            for (int i = 0; i < node->data.cond.if_count; i++)
                collect_referenced_names_skip(node->data.cond.if_body[i], skip, out);
            if (!next_arm(node)) break;
            node = node->data.cond.else_body[0];
        }
        for (int i = 0; i < node->data.cond.else_count; i++)
            collect_referenced_names_skip(node->data.cond.else_body[i], skip, out);
        break;
    case AST_LOOP:
        collect_referenced_names_skip(node->data.loop.cond, skip, out);
        for (int i = 0; i < node->data.loop.body_count; i++)
            collect_referenced_names_skip(node->data.loop.body[i], skip, out);
        break;
    case AST_RETURN:
        collect_referenced_names_skip(node->data.ret.expr, skip, out);
        break;
    case AST_BLOCK:
    case AST_UNOBSERVED:
        for (int i = 0; i < node->data.block.count; i++)
            collect_referenced_names_skip(node->data.block.stmts[i], skip, out);
        break;
    case AST_LIST:
        for (int i = 0; i < node->data.list.count; i++)
            collect_referenced_names_skip(node->data.list.elems[i], skip, out);
        break;
    case AST_INDEX:
        collect_referenced_names_skip(node->data.index.target, skip, out);
        collect_referenced_names_skip(node->data.index.index, skip, out);
        break;
    case AST_LISTCOMP:
        collect_referenced_names_skip(node->data.listcomp.expr, skip, out);
        collect_referenced_names_skip(node->data.listcomp.iter, skip, out);
        collect_referenced_names_skip(node->data.listcomp.filter, skip, out);
        break;
    case AST_FOR:
        name_set_add(out, node->data.forloop.var);
        collect_referenced_names_skip(node->data.forloop.iter, skip, out);
        for (int i = 0; i < node->data.forloop.body_count; i++)
            collect_referenced_names_skip(node->data.forloop.body[i], skip, out);
        break;
    case AST_FUNC:
        name_set_add(out, node->data.func.name);
        for (int i = 0; i < node->data.func.body_count; i++)
            collect_referenced_names_skip(node->data.func.body[i], skip, out);
        break;
    case AST_LAMBDA:
        collect_referenced_names_skip(node->data.lambda.body, skip, out);
        break;
    case AST_INTERROGATE:
        collect_referenced_names_skip(node->data.interrogate.expr, skip, out);
        if (node->data.interrogate.at_expr)
            collect_referenced_names_skip(node->data.interrogate.at_expr, skip, out);
        if (node->data.interrogate.when_expr)
            collect_referenced_names_skip(node->data.interrogate.when_expr, skip, out);
        break;
    case AST_TRY:
        for (int i = 0; i < node->data.trycatch.try_count; i++)
            collect_referenced_names_skip(node->data.trycatch.try_body[i], skip, out);
        if (node->data.trycatch.err_name) name_set_add(out, node->data.trycatch.err_name);
        for (int i = 0; i < node->data.trycatch.catch_count; i++)
            collect_referenced_names_skip(node->data.trycatch.catch_body[i], skip, out);
        break;
    case AST_DICT:
        for (int i = 0; i < node->data.dict.count; i++) {
            collect_referenced_names_skip(node->data.dict.keys[i], skip, out);
            collect_referenced_names_skip(node->data.dict.vals[i], skip, out);
        }
        break;
    case AST_DOT:
        collect_referenced_names_skip(node->data.dot.target, skip, out);
        break;
    case AST_DOT_ASSIGN:
        collect_referenced_names_skip(node->data.dot_assign.target, skip, out);
        collect_referenced_names_skip(node->data.dot_assign.expr, skip, out);
        break;
    case AST_INDEX_ASSIGN:
        collect_referenced_names_skip(node->data.index_assign.target, skip, out);
        collect_referenced_names_skip(node->data.index_assign.index, skip, out);
        collect_referenced_names_skip(node->data.index_assign.expr, skip, out);
        break;
    case AST_MATCH:
        collect_referenced_names_skip(node->data.match.expr, skip, out);
        for (int i = 0; i < node->data.match.case_count; i++) {
            collect_referenced_names_skip(node->data.match.patterns[i], skip, out);
            for (int j = 0; j < node->data.match.body_counts[i]; j++)
                collect_referenced_names_skip(node->data.match.bodies[i][j], skip, out);
        }
        break;
    case AST_LIST_PATTERN_ASSIGN:
        for (int i = 0; i < node->data.list_pattern_assign.name_count; i++)
            name_set_add(out, node->data.list_pattern_assign.names[i]);
        collect_referenced_names_skip(node->data.list_pattern_assign.expr, skip, out);
        break;
    case AST_SLICE:
        collect_referenced_names_skip(node->data.slice.target, skip, out);
        collect_referenced_names_skip(node->data.slice.start, skip, out);
        collect_referenced_names_skip(node->data.slice.end, skip, out);
        break;
    case AST_PROGRAM:
        for (int i = 0; i < node->data.program.count; i++)
            collect_referenced_names_skip(node->data.program.stmts[i], skip, out);
        break;
    /* Nothing to do for these. Enumerated rather than covered by a `default:`
     * so that -Werror=switch (Makefile CFLAGS) makes a new ASTType a build
     * error here instead of a silent no-op. */
    case AST_NUM:
    case AST_STR:
    case AST_NULL: case AST_BOOL:
    case AST_PREDICATE:
    case AST_BREAK:
    case AST_CONTINUE:
    case AST_IMPORT:
        break;
    }
}

/* Collect every identifier referenced anywhere in a subtree (transitively, including
 * inside nested closures). Used to determine which outer names a closure captures.
 * Does NOT track shadowing by deeper nested locals — conservative over-collection. */
static void collect_referenced_names(ASTNode *node, NameSet *out) {
    if (!node) return;
    switch (node->type) {
    case AST_IDENT:
        name_set_add(out, node->data.ident.name);
        break;
    case AST_ASSIGN:
        name_set_add(out, node->data.assign.name);
        collect_referenced_names(node->data.assign.expr, out);
        break;
    case AST_BINOP:
        collect_referenced_names(node->data.binop.left, out);
        collect_referenced_names(node->data.binop.right, out);
        break;
    case AST_UNARY:
        collect_referenced_names(node->data.unary.operand, out);
        break;
    case AST_RELATION:
        collect_referenced_names(node->data.relation.left, out);
        collect_referenced_names(node->data.relation.right, out);
        break;
    case AST_IF:
        for (;;) {
            collect_referenced_names(node->data.cond.cond, out);
            for (int i = 0; i < node->data.cond.if_count; i++)
                collect_referenced_names(node->data.cond.if_body[i], out);
            if (!next_arm(node)) break;
            node = node->data.cond.else_body[0];
        }
        for (int i = 0; i < node->data.cond.else_count; i++)
            collect_referenced_names(node->data.cond.else_body[i], out);
        break;
    case AST_LOOP:
        collect_referenced_names(node->data.loop.cond, out);
        for (int i = 0; i < node->data.loop.body_count; i++)
            collect_referenced_names(node->data.loop.body[i], out);
        break;
    case AST_RETURN:
        collect_referenced_names(node->data.ret.expr, out);
        break;
    case AST_BLOCK:
    case AST_UNOBSERVED:
        for (int i = 0; i < node->data.block.count; i++)
            collect_referenced_names(node->data.block.stmts[i], out);
        break;
    case AST_LIST:
        for (int i = 0; i < node->data.list.count; i++)
            collect_referenced_names(node->data.list.elems[i], out);
        break;
    case AST_INDEX:
        collect_referenced_names(node->data.index.target, out);
        collect_referenced_names(node->data.index.index, out);
        break;
    case AST_LISTCOMP:
        collect_referenced_names(node->data.listcomp.expr, out);
        collect_referenced_names(node->data.listcomp.iter, out);
        collect_referenced_names(node->data.listcomp.filter, out);
        break;
    case AST_FOR:
        name_set_add(out, node->data.forloop.var);
        collect_referenced_names(node->data.forloop.iter, out);
        for (int i = 0; i < node->data.forloop.body_count; i++)
            collect_referenced_names(node->data.forloop.body[i], out);
        break;
    case AST_FUNC:
        /* Nested function — recurse into its body. The function's own name and
         * params will be filtered out by the caller when needed. */
        name_set_add(out, node->data.func.name);
        for (int i = 0; i < node->data.func.body_count; i++)
            collect_referenced_names(node->data.func.body[i], out);
        break;
    case AST_LAMBDA:
        collect_referenced_names(node->data.lambda.body, out);
        break;
    case AST_INTERROGATE:
        collect_referenced_names(node->data.interrogate.expr, out);
        if (node->data.interrogate.at_expr)
            collect_referenced_names(node->data.interrogate.at_expr, out);
        if (node->data.interrogate.when_expr)
            collect_referenced_names(node->data.interrogate.when_expr, out);
        break;
    case AST_PREDICATE:
        /* PREDICATE uses similar shape to relation/interrogate; descend on whatever lives in it */
        break;
    case AST_TRY:
        for (int i = 0; i < node->data.trycatch.try_count; i++)
            collect_referenced_names(node->data.trycatch.try_body[i], out);
        if (node->data.trycatch.err_name) name_set_add(out, node->data.trycatch.err_name);
        for (int i = 0; i < node->data.trycatch.catch_count; i++)
            collect_referenced_names(node->data.trycatch.catch_body[i], out);
        break;
    case AST_DICT:
        for (int i = 0; i < node->data.dict.count; i++) {
            collect_referenced_names(node->data.dict.keys[i], out);
            collect_referenced_names(node->data.dict.vals[i], out);
        }
        break;
    case AST_DOT:
        collect_referenced_names(node->data.dot.target, out);
        break;
    case AST_DOT_ASSIGN:
        collect_referenced_names(node->data.dot_assign.target, out);
        collect_referenced_names(node->data.dot_assign.expr, out);
        break;
    case AST_INDEX_ASSIGN:
        collect_referenced_names(node->data.index_assign.target, out);
        collect_referenced_names(node->data.index_assign.index, out);
        collect_referenced_names(node->data.index_assign.expr, out);
        break;
    case AST_MATCH:
        collect_referenced_names(node->data.match.expr, out);
        for (int i = 0; i < node->data.match.case_count; i++) {
            collect_referenced_names(node->data.match.patterns[i], out);
            for (int j = 0; j < node->data.match.body_counts[i]; j++)
                collect_referenced_names(node->data.match.bodies[i][j], out);
        }
        break;
    case AST_LIST_PATTERN_ASSIGN:
        for (int i = 0; i < node->data.list_pattern_assign.name_count; i++)
            name_set_add(out, node->data.list_pattern_assign.names[i]);
        collect_referenced_names(node->data.list_pattern_assign.expr, out);
        break;
    case AST_SLICE:
        collect_referenced_names(node->data.slice.target, out);
        collect_referenced_names(node->data.slice.start, out);
        collect_referenced_names(node->data.slice.end, out);
        break;
    case AST_PROGRAM:
        for (int i = 0; i < node->data.program.count; i++)
            collect_referenced_names(node->data.program.stmts[i], out);
        break;
    /* Nothing to do for these. Enumerated rather than covered by a `default:`
     * so that -Werror=switch (Makefile CFLAGS) makes a new ASTType a build
     * error here instead of a silent no-op. */
    case AST_NUM:
    case AST_STR:
    case AST_NULL: case AST_BOOL:
    case AST_BREAK:
    case AST_CONTINUE:
    case AST_IMPORT:
        break;
    }
}

/* Walk a function body looking for nested closures. For each one found,
 * collect names it references that aren't its own params — those are captures
 * of our scope. Used so the outer function can mark matching locals as captured. */
static void scan_for_captures(ASTNode *node, NameSet *out) {
    if (!node) return;
    switch (node->type) {
    case AST_FUNC: {
        NameSet inner = {0};
        for (int i = 0; i < node->data.func.body_count; i++)
            collect_referenced_names(node->data.func.body[i], &inner);
        /* Filter out the closure's own params */
        for (int i = 0; i < inner.count; i++) {
            int shadowed = 0;
            for (int j = 0; j < node->data.func.param_count; j++) {
                if (strcmp(inner.names[i], node->data.func.params[j]) == 0) {
                    shadowed = 1; break;
                }
            }
            if (!shadowed) name_set_add(out, inner.names[i]);
        }
        name_set_free(&inner);
        break;
    }
    case AST_LAMBDA: {
        NameSet inner = {0};
        collect_referenced_names(node->data.lambda.body, &inner);
        for (int i = 0; i < inner.count; i++) {
            int shadowed = 0;
            for (int j = 0; j < node->data.lambda.param_count; j++) {
                if (strcmp(inner.names[i], node->data.lambda.params[j]) == 0) {
                    shadowed = 1; break;
                }
            }
            if (!shadowed) name_set_add(out, inner.names[i]);
        }
        name_set_free(&inner);
        break;
    }
    /* Descend through control flow / blocks to find nested closures */
    case AST_IF:
        for (;;) {
            for (int i = 0; i < node->data.cond.if_count; i++)
                scan_for_captures(node->data.cond.if_body[i], out);
            if (!next_arm(node)) break;
            node = node->data.cond.else_body[0];
        }
        for (int i = 0; i < node->data.cond.else_count; i++)
            scan_for_captures(node->data.cond.else_body[i], out);
        break;
    case AST_LOOP:
        for (int i = 0; i < node->data.loop.body_count; i++)
            scan_for_captures(node->data.loop.body[i], out);
        break;
    case AST_BLOCK:
    case AST_UNOBSERVED:
        for (int i = 0; i < node->data.block.count; i++)
            scan_for_captures(node->data.block.stmts[i], out);
        break;
    case AST_FOR:
        for (int i = 0; i < node->data.forloop.body_count; i++)
            scan_for_captures(node->data.forloop.body[i], out);
        break;
    case AST_TRY:
        for (int i = 0; i < node->data.trycatch.try_count; i++)
            scan_for_captures(node->data.trycatch.try_body[i], out);
        for (int i = 0; i < node->data.trycatch.catch_count; i++)
            scan_for_captures(node->data.trycatch.catch_body[i], out);
        break;
    case AST_MATCH:
        for (int i = 0; i < node->data.match.case_count; i++)
            for (int j = 0; j < node->data.match.body_counts[i]; j++)
                scan_for_captures(node->data.match.bodies[i][j], out);
        break;
    /* Expressions that may contain lambdas */
    case AST_BINOP:
        scan_for_captures(node->data.binop.left, out);
        scan_for_captures(node->data.binop.right, out);
        break;
    case AST_UNARY:
        scan_for_captures(node->data.unary.operand, out);
        break;
    case AST_RELATION:
        scan_for_captures(node->data.relation.left, out);
        scan_for_captures(node->data.relation.right, out);
        break;
    case AST_ASSIGN:
        scan_for_captures(node->data.assign.expr, out);
        break;
    case AST_RETURN:
        scan_for_captures(node->data.ret.expr, out);
        break;
    case AST_LIST:
        for (int i = 0; i < node->data.list.count; i++)
            scan_for_captures(node->data.list.elems[i], out);
        break;
    case AST_INDEX:
        scan_for_captures(node->data.index.target, out);
        scan_for_captures(node->data.index.index, out);
        break;
    case AST_LISTCOMP:
        scan_for_captures(node->data.listcomp.expr, out);
        scan_for_captures(node->data.listcomp.iter, out);
        scan_for_captures(node->data.listcomp.filter, out);
        break;
    case AST_DICT:
        for (int i = 0; i < node->data.dict.count; i++) {
            scan_for_captures(node->data.dict.keys[i], out);
            scan_for_captures(node->data.dict.vals[i], out);
        }
        break;
    case AST_DOT:
        scan_for_captures(node->data.dot.target, out);
        break;
    case AST_DOT_ASSIGN:
        scan_for_captures(node->data.dot_assign.target, out);
        scan_for_captures(node->data.dot_assign.expr, out);
        break;
    case AST_INDEX_ASSIGN:
        scan_for_captures(node->data.index_assign.target, out);
        scan_for_captures(node->data.index_assign.index, out);
        scan_for_captures(node->data.index_assign.expr, out);
        break;
    case AST_LIST_PATTERN_ASSIGN:
        scan_for_captures(node->data.list_pattern_assign.expr, out);
        break;
    case AST_SLICE:
        scan_for_captures(node->data.slice.target, out);
        scan_for_captures(node->data.slice.start, out);
        scan_for_captures(node->data.slice.end, out);
        break;
    /* Nothing to do for these. Enumerated rather than covered by a `default:`
     * so that -Werror=switch (Makefile CFLAGS) makes a new ASTType a build
     * error here instead of a silent no-op. */
    case AST_NUM:
    case AST_STR:
    case AST_IDENT:
    case AST_NULL: case AST_BOOL:
    case AST_PROGRAM:
    case AST_INTERROGATE:
    case AST_PREDICATE:
    case AST_BREAK:
    case AST_CONTINUE:
    case AST_IMPORT:
        break;
    }
}

/* True if the subtree defines any closure (function/lambda). Used to gate the
 * persisted-loop-env optimization: OP_CLOSURE captures frame->env
 * unconditionally (even with no free variables — see CASE(CLOSURE)), so a body
 * that defines any closure pins the loop env and must NOT have that env reused
 * /cleared across iterations. Mirrors scan_for_captures' node coverage so it
 * can't miss a nesting site; returns on the first closure found. Does not
 * descend into a closure's own body (finding the closure is sufficient). */
static int ast_has_closure(ASTNode *node) {
    if (!node) return 0;
#define ANY(n) do { if (ast_has_closure(n)) return 1; } while (0)
    switch (node->type) {
    case AST_FUNC:
    case AST_LAMBDA:
        return 1;
    case AST_IF:
        for (;;) {
            ANY(node->data.cond.cond);
            for (int i = 0; i < node->data.cond.if_count; i++) ANY(node->data.cond.if_body[i]);
            if (!next_arm(node)) break;
            node = node->data.cond.else_body[0];
        }
        for (int i = 0; i < node->data.cond.else_count; i++) ANY(node->data.cond.else_body[i]);
        break;
    case AST_LOOP:
        ANY(node->data.loop.cond);
        for (int i = 0; i < node->data.loop.body_count; i++) ANY(node->data.loop.body[i]);
        break;
    case AST_BLOCK:
    case AST_UNOBSERVED:
        for (int i = 0; i < node->data.block.count; i++) ANY(node->data.block.stmts[i]);
        break;
    case AST_FOR:
        ANY(node->data.forloop.iter);
        for (int i = 0; i < node->data.forloop.body_count; i++) ANY(node->data.forloop.body[i]);
        break;
    case AST_TRY:
        for (int i = 0; i < node->data.trycatch.try_count; i++) ANY(node->data.trycatch.try_body[i]);
        for (int i = 0; i < node->data.trycatch.catch_count; i++) ANY(node->data.trycatch.catch_body[i]);
        break;
    case AST_MATCH:
        ANY(node->data.match.expr);
        for (int i = 0; i < node->data.match.case_count; i++)
            for (int j = 0; j < node->data.match.body_counts[i]; j++)
                ANY(node->data.match.bodies[i][j]);
        break;
    case AST_BINOP:
        ANY(node->data.binop.left); ANY(node->data.binop.right);
        break;
    case AST_UNARY:
        ANY(node->data.unary.operand);
        break;
    case AST_RELATION:
        ANY(node->data.relation.left); ANY(node->data.relation.right);
        break;
    case AST_ASSIGN:
        ANY(node->data.assign.expr);
        break;
    case AST_RETURN:
        ANY(node->data.ret.expr);
        break;
    case AST_LIST:
        for (int i = 0; i < node->data.list.count; i++) ANY(node->data.list.elems[i]);
        break;
    case AST_INDEX:
        ANY(node->data.index.target); ANY(node->data.index.index);
        break;
    case AST_LISTCOMP:
        ANY(node->data.listcomp.expr); ANY(node->data.listcomp.iter); ANY(node->data.listcomp.filter);
        break;
    case AST_DICT:
        for (int i = 0; i < node->data.dict.count; i++) {
            ANY(node->data.dict.keys[i]); ANY(node->data.dict.vals[i]);
        }
        break;
    case AST_DOT:
        ANY(node->data.dot.target);
        break;
    case AST_DOT_ASSIGN:
        ANY(node->data.dot_assign.target); ANY(node->data.dot_assign.expr);
        break;
    case AST_INDEX_ASSIGN:
        ANY(node->data.index_assign.target); ANY(node->data.index_assign.index);
        ANY(node->data.index_assign.expr);
        break;
    case AST_LIST_PATTERN_ASSIGN:
        ANY(node->data.list_pattern_assign.expr);
        break;
    case AST_SLICE:
        ANY(node->data.slice.target); ANY(node->data.slice.start); ANY(node->data.slice.end);
        break;
    case AST_INTERROGATE:
        ANY(node->data.interrogate.expr); ANY(node->data.interrogate.at_expr);
        ANY(node->data.interrogate.when_expr);
        break;
    /* Nothing to do for these. Enumerated rather than covered by a `default:`
     * so that -Werror=switch (Makefile CFLAGS) makes a new ASTType a build
     * error here instead of a silent no-op. */
    case AST_NUM:
    case AST_STR:
    case AST_IDENT:
    case AST_NULL: case AST_BOOL:
    case AST_PROGRAM:
    case AST_PREDICATE:
    case AST_BREAK:
    case AST_CONTINUE:
    case AST_IMPORT:
        break;
    }
#undef ANY
    return 0;
}

/* Overwrite-safety analysis for the persisted loop env. The persist+overwrite
 * tier skips the per-iteration CLEAR (keeping binding_version stable so the
 * outer-variable inline cache stays hot) — but that is only correct if the loop
 * body creates NO binding that lives in the loop env, because such a binding
 * would persist across iterations instead of being fresh each pass. A binding
 * lands in the loop env when the body assigns a name not already bound in an
 * enclosing scope (a loop-local), or via `local`, a lexical comprehension or
 * catch binder, a list-pattern, an import, or a closure. This routine
 * returns 1 only when it can PROVE the subtree creates none of those: every
 * plain assignment targets a name in `bound` (unconditionally bound before the
 * loop) or an existing global/builtin, and no hard-to-prove binder appears.
 * Conservative: anything unrecognised returns 0 (→ fall back to persist+clear,
 * which is always correct). Nested for-loops/functions get their own env, but
 * are bailed on here rather than reasoned through. */
static int subtree_overwrite_safe(ASTNode *n, NameSet *bound, Env *env) {
    if (!n) return 1;
#define SAFE(x) do { if (!subtree_overwrite_safe((x), bound, env)) return 0; } while (0)
    switch (n->type) {
    /* Binders / leak / closure / opaque — cannot prove fresh-per-iteration. */
    case AST_FUNC: case AST_LAMBDA:
    case AST_LISTCOMP: case AST_TRY: case AST_MATCH:
    case AST_FOR: case AST_IMPORT: case AST_LIST_PATTERN_ASSIGN:
        return 0;
    case AST_ASSIGN:
        if (n->data.assign.local_only) return 0;            /* explicit shadow */
        if (!name_set_has(bound, n->data.assign.name)) {
            uint32_t h = env_hash_name(n->data.assign.name);
            if (!(env && env_get_hashed(env, n->data.assign.name, h)))
                return 0;                                   /* fresh loop-local */
        }
        SAFE(n->data.assign.expr);
        break;
    /* Same-env control flow — every child must be safe. */
    case AST_IF:
        for (;;) {
            SAFE(n->data.cond.cond);
            for (int i = 0; i < n->data.cond.if_count; i++) SAFE(n->data.cond.if_body[i]);
            if (!next_arm(n)) break;
            n = n->data.cond.else_body[0];
        }
        for (int i = 0; i < n->data.cond.else_count; i++) SAFE(n->data.cond.else_body[i]);
        break;
    case AST_LOOP:
        SAFE(n->data.loop.cond);
        for (int i = 0; i < n->data.loop.body_count; i++) SAFE(n->data.loop.body[i]);
        break;
    case AST_BLOCK:
    case AST_UNOBSERVED:
        for (int i = 0; i < n->data.block.count; i++) SAFE(n->data.block.stmts[i]);
        break;
    /* Expressions: no name binding, but recurse to catch nested lambdas/comps. */
    case AST_BINOP:        SAFE(n->data.binop.left); SAFE(n->data.binop.right); break;
    case AST_UNARY:        SAFE(n->data.unary.operand); break;
    case AST_RELATION:     SAFE(n->data.relation.left); SAFE(n->data.relation.right); break;
    case AST_RETURN:       SAFE(n->data.ret.expr); break;
    case AST_LIST:         for (int i = 0; i < n->data.list.count; i++) SAFE(n->data.list.elems[i]); break;
    case AST_INDEX:        SAFE(n->data.index.target); SAFE(n->data.index.index); break;
    case AST_DICT:
        for (int i = 0; i < n->data.dict.count; i++) { SAFE(n->data.dict.keys[i]); SAFE(n->data.dict.vals[i]); }
        break;
    case AST_DOT:          SAFE(n->data.dot.target); break;
    case AST_DOT_ASSIGN:   SAFE(n->data.dot_assign.target); SAFE(n->data.dot_assign.expr); break;
    case AST_INDEX_ASSIGN: SAFE(n->data.index_assign.target); SAFE(n->data.index_assign.index); SAFE(n->data.index_assign.expr); break;
    case AST_SLICE:        SAFE(n->data.slice.target); SAFE(n->data.slice.start); SAFE(n->data.slice.end); break;
    case AST_INTERROGATE:  SAFE(n->data.interrogate.expr); SAFE(n->data.interrogate.at_expr);
                           SAFE(n->data.interrogate.when_expr); break;
    /* Leaves with no binding effect. */
    case AST_IDENT: case AST_NUM: case AST_STR: case AST_NULL: case AST_BOOL:
    case AST_PREDICATE: case AST_BREAK: case AST_CONTINUE:
        break;
    /* These take the fallback the deleted `default:` supplied. Enumerated
     * rather than covered by a `default:` so that -Werror=switch (Makefile
     * CFLAGS) makes a new ASTType a build error here. */
    case AST_PROGRAM:
        return 0;
    }
#undef SAFE
    return 1;
}

/* Collect names unconditionally bound at module top level BEFORE `loop_node`:
 * the targets of direct top-level binding statements that precede it in the
 * program. These are guaranteed bound when the loop runs, so a body assignment
 * to one of them is an outer mutation, not a loop-local. Returns 1 if loop_node
 * was found as a direct top-level statement (so `bound` is meaningful), else 0
 * (the loop is nested — caller must not use the overwrite tier). */
/* Add the name(s) a single statement unconditionally binds in the current env. */
static void collect_stmt_bind(ASTNode *s, NameSet *bound) {
    if (!s) return;
    if (s->type == AST_ASSIGN && !s->data.assign.local_only)
        name_set_add(bound, s->data.assign.name);
    else if (s->type == AST_FUNC)
        name_set_add(bound, s->data.func.name);
    else if (s->type == AST_LIST_PATTERN_ASSIGN)
        for (int j = 0; j < s->data.list_pattern_assign.name_count; j++)
            name_set_add(bound, s->data.list_pattern_assign.names[j]);
}

/* Collect names unconditionally bound BEFORE `loop_node` in a statement list,
 * recursing through `unobserved`/plain blocks (transparent — same env, no
 * branching — so their bindings leak to this scope and execute in order).
 * Returns 1 if loop_node was reached (so `bound` is complete and the overwrite
 * tier may apply), 0 if not found in this unconditional stream (the loop is
 * nested under a conditional / loop / function — caller stays on persist+clear).
 * `if` is intentionally NOT descended: a binding inside one is not guaranteed
 * before the loop. */
static int collect_bound_before_in_block(ASTNode **stmts, int count,
                                         ASTNode *loop_node, NameSet *bound) {
    for (int i = 0; i < count; i++) {
        ASTNode *s = stmts[i];
        if (s == loop_node) return 1;
        if (!s) continue;
        if (s->type == AST_UNOBSERVED || s->type == AST_BLOCK) {
            if (collect_bound_before_in_block(s->data.block.stmts, s->data.block.count,
                                              loop_node, bound))
                return 1;  /* loop is inside this block; binds before it collected */
            for (int j = 0; j < s->data.block.count; j++)
                collect_stmt_bind(s->data.block.stmts[j], bound);  /* whole block ran before */
        } else {
            collect_stmt_bind(s, bound);
        }
    }
    return 0;
}

static int collect_bound_before_loop(ASTNode *root, ASTNode *loop_node, NameSet *bound) {
    if (!root || root->type != AST_PROGRAM) return 0;
    return collect_bound_before_in_block(root->data.program.stmts,
                                         root->data.program.count, loop_node, bound);
}

/* Walk a function body collecting names that appear in `who is x` or `when is x`
 * interrogations. These need the slow path so env assign_counts stays consistent. */
/* #1063: see EigsChunk.local_traced. Called once per function/lambda chunk
 * after its local_names[] are final and before the compiler's interrogated
 * set is freed. */
static void stamp_local_traced(EigsChunk *ch, NameSet *interrogated) {
    if (ch->local_count <= 0 || !ch->local_names) return;
    ch->local_traced = xcalloc(EIGS_NARROW(size_t, ch->local_count), 1);
    for (int i = 0; i < ch->local_count; i++)
        ch->local_traced[i] = ch->local_names[i] && name_set_has(interrogated, ch->local_names[i]) ? 1 : 0;
}

static void scan_for_interrogated(ASTNode *node, NameSet *out) {
    if (!node) return;
    switch (node->type) {
    case AST_INTERROGATE:
        if (node->data.interrogate.expr &&
            node->data.interrogate.expr->type == AST_IDENT) {
            name_set_add(out, node->data.interrogate.expr->data.ident.name);
        }
        scan_for_interrogated(node->data.interrogate.expr, out);
        scan_for_interrogated(node->data.interrogate.at_expr, out);
        scan_for_interrogated(node->data.interrogate.when_expr, out);
        break;
    case AST_BINOP:
        scan_for_interrogated(node->data.binop.left, out);
        scan_for_interrogated(node->data.binop.right, out);
        break;
    case AST_UNARY:
        scan_for_interrogated(node->data.unary.operand, out);
        break;
    case AST_RELATION:
        scan_for_interrogated(node->data.relation.left, out);
        scan_for_interrogated(node->data.relation.right, out);
        break;
    case AST_ASSIGN:
        scan_for_interrogated(node->data.assign.expr, out);
        break;
    case AST_IF:
        for (;;) {
            scan_for_interrogated(node->data.cond.cond, out);
            for (int i = 0; i < node->data.cond.if_count; i++)
                scan_for_interrogated(node->data.cond.if_body[i], out);
            if (!next_arm(node)) break;
            node = node->data.cond.else_body[0];
        }
        for (int i = 0; i < node->data.cond.else_count; i++)
            scan_for_interrogated(node->data.cond.else_body[i], out);
        break;
    case AST_LOOP:
        scan_for_interrogated(node->data.loop.cond, out);
        for (int i = 0; i < node->data.loop.body_count; i++)
            scan_for_interrogated(node->data.loop.body[i], out);
        break;
    case AST_RETURN:
        scan_for_interrogated(node->data.ret.expr, out);
        break;
    case AST_BLOCK:
    case AST_UNOBSERVED:
        for (int i = 0; i < node->data.block.count; i++)
            scan_for_interrogated(node->data.block.stmts[i], out);
        break;
    case AST_LIST:
        for (int i = 0; i < node->data.list.count; i++)
            scan_for_interrogated(node->data.list.elems[i], out);
        break;
    case AST_INDEX:
        scan_for_interrogated(node->data.index.target, out);
        scan_for_interrogated(node->data.index.index, out);
        break;
    case AST_FOR:
        scan_for_interrogated(node->data.forloop.iter, out);
        for (int i = 0; i < node->data.forloop.body_count; i++)
            scan_for_interrogated(node->data.forloop.body[i], out);
        break;
    case AST_TRY:
        for (int i = 0; i < node->data.trycatch.try_count; i++)
            scan_for_interrogated(node->data.trycatch.try_body[i], out);
        for (int i = 0; i < node->data.trycatch.catch_count; i++)
            scan_for_interrogated(node->data.trycatch.catch_body[i], out);
        break;
    case AST_DICT:
        for (int i = 0; i < node->data.dict.count; i++) {
            scan_for_interrogated(node->data.dict.keys[i], out);
            scan_for_interrogated(node->data.dict.vals[i], out);
        }
        break;
    case AST_DOT:
        scan_for_interrogated(node->data.dot.target, out);
        break;
    case AST_DOT_ASSIGN:
        scan_for_interrogated(node->data.dot_assign.target, out);
        scan_for_interrogated(node->data.dot_assign.expr, out);
        break;
    case AST_INDEX_ASSIGN:
        scan_for_interrogated(node->data.index_assign.target, out);
        scan_for_interrogated(node->data.index_assign.index, out);
        scan_for_interrogated(node->data.index_assign.expr, out);
        break;
    case AST_MATCH:
        scan_for_interrogated(node->data.match.expr, out);
        for (int i = 0; i < node->data.match.case_count; i++)
            for (int j = 0; j < node->data.match.body_counts[i]; j++)
                scan_for_interrogated(node->data.match.bodies[i][j], out);
        break;
    case AST_LIST_PATTERN_ASSIGN:
        scan_for_interrogated(node->data.list_pattern_assign.expr, out);
        break;
    case AST_SLICE:
        scan_for_interrogated(node->data.slice.target, out);
        scan_for_interrogated(node->data.slice.start, out);
        scan_for_interrogated(node->data.slice.end, out);
        break;
    /* Nothing to do for these. Enumerated rather than covered by a `default:`
     * so that -Werror=switch (Makefile CFLAGS) makes a new ASTType a build
     * error here instead of a silent no-op. */
    case AST_LISTCOMP:
        /* #1075: an interrogate operand that appears ONLY inside a
         * comprehension body used to arm nothing (this case was a no-op
         * beside AST_FUNC), so `[prev of y for v in xs]` answered [null]
         * while the same query one line outside answered the value. The
         * comprehension runs in this function's frame, so its operands
         * arm this function's names like any other expression. */
        scan_for_interrogated(node->data.listcomp.expr, out);
        scan_for_interrogated(node->data.listcomp.iter, out);
        if (node->data.listcomp.filter)   /* absent on a filter-less comprehension */
            scan_for_interrogated(node->data.listcomp.filter, out);
        break;
    case AST_NUM:
    case AST_STR:
    case AST_IDENT:
    case AST_NULL: case AST_BOOL:
    case AST_FUNC:
    case AST_PROGRAM:
    case AST_PREDICATE:
    case AST_BREAK:
    case AST_CONTINUE:
    case AST_IMPORT:
    case AST_LAMBDA:
        break;
    }
}

/* A scope-local AST walk shared by every analysis of names which are bound by
 * name.  Keeping the child-position table here (rather than in each analysis)
 * means a new expression position cannot silently be visible to only one of
 * the function, module, and unobserved-block prepasses. */
typedef void (*ScopeNodeVisitor)(ASTNode *, NameSet *, int);

static void walk_scope_ast(ASTNode *node, NameSet *out, int in_branch,
                           ScopeNodeVisitor visit);
static void walk_scope_block(ASTNode **nodes, int count, NameSet *out,
                             int in_branch, ScopeNodeVisitor visit) {
    for (int i = 0; i < count; i++)
        walk_scope_ast(nodes[i], out, in_branch, visit);
}

static void walk_scope_ast(ASTNode *node, NameSet *out, int in_branch,
                           ScopeNodeVisitor visit) {
    if (!node) return;
    visit(node, out, in_branch);
    switch (node->type) {
    case AST_ASSIGN:
        walk_scope_ast(node->data.assign.expr, out, in_branch, visit); break;
    case AST_BINOP:
        walk_scope_ast(node->data.binop.left, out, in_branch, visit);
        walk_scope_ast(node->data.binop.right, out, in_branch, visit); break;
    case AST_UNARY:
        walk_scope_ast(node->data.unary.operand, out, in_branch, visit); break;
    case AST_RELATION:
        walk_scope_ast(node->data.relation.left, out, in_branch, visit);
        walk_scope_ast(node->data.relation.right, out, in_branch, visit); break;
    case AST_IF:
        for (;;) {
            walk_scope_ast(node->data.cond.cond, out, in_branch, visit);
            walk_scope_block(node->data.cond.if_body, node->data.cond.if_count, out, 1, visit);
            if (!next_arm(node)) break;
            node = node->data.cond.else_body[0];
        }
        walk_scope_block(node->data.cond.else_body, node->data.cond.else_count, out, 1, visit); break;
    case AST_LOOP:
        walk_scope_ast(node->data.loop.cond, out, in_branch, visit);
        walk_scope_block(node->data.loop.body, node->data.loop.body_count, out, in_branch, visit); break;
    case AST_RETURN:
        walk_scope_ast(node->data.ret.expr, out, in_branch, visit); break;
    case AST_BLOCK: case AST_UNOBSERVED:
        walk_scope_block(node->data.block.stmts, node->data.block.count, out, in_branch, visit); break;
    case AST_LIST:
        walk_scope_block(node->data.list.elems, node->data.list.count, out, in_branch, visit); break;
    case AST_INDEX:
        walk_scope_ast(node->data.index.target, out, in_branch, visit);
        walk_scope_ast(node->data.index.index, out, in_branch, visit); break;
    case AST_LISTCOMP:
        walk_scope_ast(node->data.listcomp.expr, out, in_branch, visit);
        walk_scope_ast(node->data.listcomp.iter, out, in_branch, visit);
        walk_scope_ast(node->data.listcomp.filter, out, in_branch, visit); break;
    case AST_FOR:
        walk_scope_ast(node->data.forloop.iter, out, in_branch, visit);
        walk_scope_block(node->data.forloop.body, node->data.forloop.body_count, out, in_branch, visit); break;
    case AST_INTERROGATE:
        walk_scope_ast(node->data.interrogate.expr, out, in_branch, visit);
        walk_scope_ast(node->data.interrogate.at_expr, out, in_branch, visit);
        walk_scope_ast(node->data.interrogate.when_expr, out, in_branch, visit); break;
    case AST_TRY:
        walk_scope_block(node->data.trycatch.try_body, node->data.trycatch.try_count, out, in_branch, visit);
        walk_scope_block(node->data.trycatch.catch_body, node->data.trycatch.catch_count, out, in_branch, visit); break;
    case AST_DICT:
        walk_scope_block(node->data.dict.keys, node->data.dict.count, out, in_branch, visit);
        walk_scope_block(node->data.dict.vals, node->data.dict.count, out, in_branch, visit); break;
    case AST_DOT:
        walk_scope_ast(node->data.dot.target, out, in_branch, visit); break;
    case AST_DOT_ASSIGN:
        walk_scope_ast(node->data.dot_assign.target, out, in_branch, visit);
        walk_scope_ast(node->data.dot_assign.expr, out, in_branch, visit); break;
    case AST_INDEX_ASSIGN:
        walk_scope_ast(node->data.index_assign.target, out, in_branch, visit);
        walk_scope_ast(node->data.index_assign.index, out, in_branch, visit);
        walk_scope_ast(node->data.index_assign.expr, out, in_branch, visit); break;
    case AST_MATCH:
        walk_scope_ast(node->data.match.expr, out, in_branch, visit);
        for (int i = 0; i < node->data.match.case_count; i++) {
            walk_scope_ast(node->data.match.patterns[i], out, in_branch, visit);
            walk_scope_block(node->data.match.bodies[i], node->data.match.body_counts[i], out, in_branch, visit);
        }
        break;
    case AST_LIST_PATTERN_ASSIGN:
        walk_scope_ast(node->data.list_pattern_assign.expr, out, in_branch, visit); break;
    case AST_SLICE:
        walk_scope_ast(node->data.slice.target, out, in_branch, visit);
        walk_scope_ast(node->data.slice.start, out, in_branch, visit);
        walk_scope_ast(node->data.slice.end, out, in_branch, visit); break;
    case AST_PROGRAM:
        walk_scope_block(node->data.program.stmts, node->data.program.count, out, in_branch, visit); break;
    /* Function/lambda bodies are new scopes.  The remaining nodes have no AST
     * expression children (predicate carries only parser metadata). */
    case AST_FUNC: case AST_LAMBDA: case AST_NUM: case AST_STR: case AST_IDENT:
    case AST_NULL: case AST_BOOL: case AST_PREDICATE: case AST_BREAK:
    case AST_CONTINUE: case AST_IMPORT:
        break;
    }
}

/* #1902: Slot promotion is valid only while every access to a promoted module
 * binding is visible to the compiler. A call is an escape hatch: the callee
 * may be eval/load_file, an alias of either, or a user function which reaches
 * one. Do not guess at a call graph: if a block can make any call, keep the
 * whole block on the name path. Function/lambda bodies are new scopes and the
 * shared walk deliberately stops before their bodies. */
static void note_call_node(ASTNode *node, NameSet *calls, int in_branch) {
    (void)in_branch;
    /* The walker's out-parameter is a NameSet, so record into a real one
     * rather than punning an int through it; one entry answers the question. */
    if (node->type == AST_RELATION && calls->count == 0)
        name_set_add(calls, "<call>");
}

static int ast_can_call(ASTNode *node) {
    NameSet calls = {0};
    walk_scope_ast(node, &calls, 0, note_call_node);
    int can_call = calls.count > 0;
    name_set_free(&calls);
    return can_call;
}

typedef struct {
    NameSet *no_slot;
    NameSet *bound_before;
} ByNameSets;

/* A reserved slot starts as null, indistinguishable from an executed
 * assignment of null. Only a store may create a conditional binding.
 * An earlier unconditional assignment already established the binding,
 * so a branch updating it can keep using its slot. */
static void note_branch_target(ByNameSets *sets, const char *name) {
    if (!sets->bound_before || !name_set_has(sets->bound_before, name))
        name_set_add(sets->no_slot, name);
}

/* One set of slot exclusions for functions and unobserved module blocks.
 * Lexical binders constrain storage without changing the target scope of
 * an ordinary assignment. The walk stops at nested function boundaries. */
static void collect_by_name_binder_node(ASTNode *node, NameSet *opaque,
                                        int in_branch) {
    ByNameSets *sets = (ByNameSets *)opaque;
    NameSet *out = sets->no_slot;
    switch (node->type) {
    case AST_FOR: name_set_add(out, node->data.forloop.var); break;
    case AST_TRY: name_set_add(out, node->data.trycatch.err_name); break;
    case AST_FUNC: name_set_add(out, node->data.func.name); break;
    case AST_LISTCOMP: name_set_add(out, node->data.listcomp.var); break;
    case AST_IMPORT: name_set_add(out, node->data.import.module_name); break;
    case AST_LOOP:
        name_set_add(out, "__loop_exit__");
        name_set_add(out, "__loop_iterations__");
        break;
    case AST_ASSIGN:
        if (in_branch) note_branch_target(sets, node->data.assign.name);
        break;
    case AST_LIST_PATTERN_ASSIGN:
        if (in_branch)
            for (int i = 0; i < node->data.list_pattern_assign.name_count; i++)
                note_branch_target(sets, node->data.list_pattern_assign.names[i]);
        break;
    default: break;
    }
}

static void scan_for_env_bound(ASTNode *node, NameSet *no_slot,
                               NameSet *bound_before) {
    ByNameSets sets = { no_slot, bound_before };
    walk_scope_ast(node, (NameSet *)&sets, 0, collect_by_name_binder_node);
}

/* Collect module-level names (functions defined, top-level assignments).
 * Stops at function/lambda boundaries — those introduce their own scope.
 * Used to decide whether an assignment inside a function is updating a global
 * (slow name path) vs creating a fresh local (fast slot path). An
 * `unobserved:` block also takes its slot candidates from it, minus
 * the slot exclusions from scan_for_env_bound; this set keeps every name. */
static void collect_module_name_node(ASTNode *node, NameSet *out,
                                     int in_branch) {
    (void)in_branch;
    /* Preserve the established module-name inventory.  A function definition
     * is module-visible; lexical catch/comprehension binders are merely
     * no-slot storage constraints and must not change a nested function's
     * write target. */
    if (node->type == AST_FUNC)
        name_set_add(out, node->data.func.name);
    if (node->type == AST_ASSIGN)
        name_set_add(out, node->data.assign.name);
    else if (node->type == AST_LIST_PATTERN_ASSIGN)
        for (int i = 0; i < node->data.list_pattern_assign.name_count; i++)
            name_set_add(out, node->data.list_pattern_assign.names[i]);
}
static void collect_module_names_walk(ASTNode *node, NameSet *out) {
    walk_scope_ast(node, out, 0, collect_module_name_node);
}

/* #459: does this compilation unit bind `dispatch` anywhere — module scope,
 * any function/lambda body, any binder position (a plain `dispatch is ...`
 * inside a function writes through to the global builtin binding, see
 * in_globals in emit_assign_for_tos) — or reference `eval`, which can bind
 * it dynamically (the same escape E003 honors)? Match patterns compare, they
 * don't bind (same reading as the E003 walker). Over-approximation is
 * deliberate: a spurious hit only costs the OP_DISPATCH fast path; a miss is
 * a silent wrong answer. Cross-unit rebinding (a load_file'd module that
 * rebinds `dispatch` for a sibling unit) is out of scope here and is what
 * the compile-time env check at the emit site catches for the REPL/embed
 * sequential-unit case. */
static int scan_dispatch_rebind_block(ASTNode **stmts, int count);
static int scan_dispatch_rebind(ASTNode *n) {
    if (!n) return 0;
    switch (n->type) {
    case AST_IDENT:
        return strcmp(n->data.ident.name, "eval") == 0;
    case AST_ASSIGN:
        if (strcmp(n->data.assign.name, "dispatch") == 0) return 1;
        return scan_dispatch_rebind(n->data.assign.expr);
    case AST_FUNC:
        if (strcmp(n->data.func.name, "dispatch") == 0) return 1;
        for (int i = 0; i < n->data.func.param_count; i++) {
            if (strcmp(n->data.func.params[i], "dispatch") == 0) return 1;
            if (n->data.func.param_defaults &&
                scan_dispatch_rebind(n->data.func.param_defaults[i])) return 1;
        }
        return scan_dispatch_rebind_block(n->data.func.body, n->data.func.body_count);
    case AST_LAMBDA:
        for (int i = 0; i < n->data.lambda.param_count; i++)
            if (strcmp(n->data.lambda.params[i], "dispatch") == 0) return 1;
        return scan_dispatch_rebind(n->data.lambda.body);
    case AST_BINOP:
        return scan_dispatch_rebind(n->data.binop.left) ||
               scan_dispatch_rebind(n->data.binop.right);
    case AST_UNARY:
        return scan_dispatch_rebind(n->data.unary.operand);
    case AST_RELATION:
        return scan_dispatch_rebind(n->data.relation.left) ||
               scan_dispatch_rebind(n->data.relation.right);
    case AST_IF:
        for (;;) {
            if (scan_dispatch_rebind(n->data.cond.cond) ||
                scan_dispatch_rebind_block(n->data.cond.if_body, n->data.cond.if_count)) return 1;
            if (!next_arm(n)) break;
            n = n->data.cond.else_body[0];
        }
        return scan_dispatch_rebind_block(n->data.cond.else_body, n->data.cond.else_count);
    case AST_LOOP:
        return scan_dispatch_rebind(n->data.loop.cond) ||
               scan_dispatch_rebind_block(n->data.loop.body, n->data.loop.body_count);
    case AST_RETURN:
        return scan_dispatch_rebind(n->data.ret.expr);
    case AST_BLOCK:
    case AST_UNOBSERVED:
        return scan_dispatch_rebind_block(n->data.block.stmts, n->data.block.count);
    case AST_LIST:
        return scan_dispatch_rebind_block(n->data.list.elems, n->data.list.count);
    case AST_INDEX:
        return scan_dispatch_rebind(n->data.index.target) ||
               scan_dispatch_rebind(n->data.index.index);
    case AST_LISTCOMP:
        if (n->data.listcomp.var && strcmp(n->data.listcomp.var, "dispatch") == 0) return 1;
        return scan_dispatch_rebind(n->data.listcomp.expr) ||
               scan_dispatch_rebind(n->data.listcomp.iter) ||
               scan_dispatch_rebind(n->data.listcomp.filter);
    case AST_FOR:
        if (strcmp(n->data.forloop.var, "dispatch") == 0) return 1;
        return scan_dispatch_rebind(n->data.forloop.iter) ||
               scan_dispatch_rebind_block(n->data.forloop.body, n->data.forloop.body_count);
    case AST_PROGRAM:
        return scan_dispatch_rebind_block(n->data.program.stmts, n->data.program.count);
    case AST_INTERROGATE:
        return scan_dispatch_rebind(n->data.interrogate.expr) ||
               scan_dispatch_rebind(n->data.interrogate.at_expr);
    case AST_TRY:
        if (n->data.trycatch.err_name &&
            strcmp(n->data.trycatch.err_name, "dispatch") == 0) return 1;
        return scan_dispatch_rebind_block(n->data.trycatch.try_body, n->data.trycatch.try_count) ||
               scan_dispatch_rebind_block(n->data.trycatch.catch_body, n->data.trycatch.catch_count);
    case AST_DICT:
        return scan_dispatch_rebind_block(n->data.dict.keys, n->data.dict.count) ||
               scan_dispatch_rebind_block(n->data.dict.vals, n->data.dict.count);
    case AST_DOT:
        return scan_dispatch_rebind(n->data.dot.target);
    case AST_DOT_ASSIGN:
        return scan_dispatch_rebind(n->data.dot_assign.target) ||
               scan_dispatch_rebind(n->data.dot_assign.expr);
    case AST_INDEX_ASSIGN:
        return scan_dispatch_rebind(n->data.index_assign.target) ||
               scan_dispatch_rebind(n->data.index_assign.index) ||
               scan_dispatch_rebind(n->data.index_assign.expr);
    case AST_IMPORT:
        return strcmp(n->data.import.module_name, "dispatch") == 0;
    case AST_MATCH:
        if (scan_dispatch_rebind(n->data.match.expr)) return 1;
        for (int i = 0; i < n->data.match.case_count; i++) {
            if (scan_dispatch_rebind(n->data.match.patterns[i])) return 1;
            if (scan_dispatch_rebind_block(n->data.match.bodies[i],
                                           n->data.match.body_counts[i])) return 1;
        }
        return 0;
    case AST_LIST_PATTERN_ASSIGN:
        for (int i = 0; i < n->data.list_pattern_assign.name_count; i++)
            if (strcmp(n->data.list_pattern_assign.names[i], "dispatch") == 0) return 1;
        return scan_dispatch_rebind(n->data.list_pattern_assign.expr);
    case AST_SLICE:
        return scan_dispatch_rebind(n->data.slice.target) ||
               scan_dispatch_rebind(n->data.slice.start) ||
               scan_dispatch_rebind(n->data.slice.end);
    /* These take the fallback the deleted `default:` supplied. Enumerated
     * rather than covered by a `default:` so that -Werror=switch (Makefile
     * CFLAGS) makes a new ASTType a build error here. */
    case AST_NUM:
    case AST_STR:
    case AST_NULL: case AST_BOOL:
    case AST_PREDICATE:
    case AST_BREAK:
    case AST_CONTINUE:
        break;
    }
    return 0;
}
static int scan_dispatch_rebind_block(ASTNode **stmts, int count) {
    for (int i = 0; i < count; i++)
        if (scan_dispatch_rebind(stmts[i])) return 1;
    return 0;
}

/* Is this name visible in an enclosing function's locals/params?
 * Checks three places per enclosing compiler:
 *   - locals[]: names that the enclosing function chose to put on slot-path.
 *   - captured: names referenced by inner closures of the enclosing function
 *     (kept on name-path because the inner closure escapes).
 *   - interrogated: names subject to WHAT/WHO/WHY queries (also name-path).
 * Missing the latter two caused #130: a write like `val is val + 1` inside
 * an inner closure was mis-classified as a fresh local because the outer
 * `val` lives in the env (name-path), not in e->locals[]. */
static int name_in_enclosing(Compiler *c, const char *name) {
    for (Compiler *e = c->enclosing; e && e->enclosing; e = e->enclosing) {
        for (int i = 0; i < e->local_count; i++)
            if (!e->locals[i].retired && !e->locals[i].hidden &&
                strcmp(e->locals[i].name, name) == 0) return 1;
        if (name_set_has(&e->captured, name)) return 1;
        if (name_set_has(&e->interrogated, name)) return 1;
    }
    return 0;
}

typedef struct {
    uint8_t set_op;
    uint16_t set_arg;
    uint8_t obs_op;
    uint16_t obs_arg;
} UserLocalStore;

/* Choose the ONE bytecode route for a user-visible write to a function/module
 * slot.  Interrogated bindings live on the name path because that store owns
 * their assignment counter; ordinary bindings retain the slot fast path.
 * Compiler bookkeeping uses OP_SET_LOCAL_INTERNAL directly and deliberately
 * does not come through here. */
static UserLocalStore user_local_store(Compiler *c, const char *name, int slot) {
    UserLocalStore route;
    if (name_set_has(&c->interrogated, name)) {
        int idx = add_string_constant(c, name);
        route.set_op = OP_SET_FN_NAME_LOCAL;
        route.set_arg = EIGS_NARROW(uint16_t, idx);
        route.obs_op = OP_OBSERVE_ASSIGN;
        route.obs_arg = EIGS_NARROW(uint16_t, idx);
    } else {
        route.set_op = OP_SET_LOCAL;
        route.set_arg = EIGS_NARROW(uint16_t, slot);
        route.obs_op = OP_OBSERVE_ASSIGN_LOCAL;
        route.obs_arg = EIGS_NARROW(uint16_t, slot);
    }
    return route;
}

/* Emit SET and any requested observation ops for an assignment whose value is already on TOS.
 * Mirrors the AST_ASSIGN body so list-pattern destructuring (which leaves
 * each element on TOS via OP_DESTRUCTURE_UNPACK) can reuse the same
 * slot/captured/global resolution rules. local_only matches
 * node->data.assign.local_only — destructure callers pass 0. */
static void emit_assign_for_tos(Compiler *c, const char *name, uint32_t name_hash,
                                int local_only, int line) {
    uint32_t h = name_hash ? name_hash : env_hash_name(name);
    uint8_t  set_op   = 0;
    uint16_t set_arg  = 0;
    uint8_t  obs_op   = 0;
    uint16_t obs_arg  = 0;

    if (c->enclosing) {
        int slot = resolve_local(c, name, h);
        if (slot >= 0) {
            UserLocalStore route = user_local_store(c, name, slot);
            set_op = route.set_op; set_arg = route.set_arg;
            obs_op = route.obs_op; obs_arg = route.obs_arg;
        } else if (lexical_has(c, name)) {
            /* An active lexical binder shadows slots and function-env names.
             * Update (and observe) the nearest child-env binding. */
            int idx = add_string_constant(c, name);
            set_op = OP_SET_NAME; set_arg = EIGS_NARROW(uint16_t, idx);
            obs_op = OP_OBSERVE_ASSIGN; obs_arg = EIGS_NARROW(uint16_t, idx);
        } else if (lev_has(c, name)) {
            /* #1074: the name is this function's active `for` binder in a
             * loop env -- write where the body reads. */
            int idx = add_string_constant(c, name);
            set_op = OP_SET_NAME_LOCAL; set_arg = EIGS_NARROW(uint16_t, idx);
            obs_op = OP_OBSERVE_ASSIGN; obs_arg = EIGS_NARROW(uint16_t, idx);
        } else {
            int captured     = name_set_has(&c->captured, name);
            int interrogated = name_set_has(&c->interrogated, name);
            int env_bound    = name_set_has(&c->env_bound, name);
            int in_outer     = name_in_enclosing(c, name);
            int in_module    = c->module_names && name_set_has(c->module_names, name);
            /* #373: whether a pre-existing env binding is a write-through
             * target must not depend on load order. Inside a module compile,
             * loader globals are never write-through; imported modules cannot
             * read them either, while load_file keeps its shared read scope. */
            int in_globals   = !g_compile_module_boundary &&
                               c->env && env_get_hashed(c->env, name, h) != NULL;
            /* Decide WHERE the write goes exactly as if there were no by-name
             * binder.  A binder collision may only change the representation
             * of a function-local slot below; it must never turn a slot into
             * an outward OP_SET_NAME, nor turn an outward write local. */
            int local_eligible = !captured && !interrogated && !in_outer && !in_module && !in_globals;
            /* #2474: where a write lands is decided by whether the name exists outside, and by
             * `local`.  It is not decided by what the function READS (`interrogated`), by an inner
             * function that mentions the name (`captured`), or by a comprehension variable or a
             * catch name of the same name: docs/reference/SPEC.md gives those two the scope of their
             * expression and of their handler, and no binding of the function's. */
            int outward = !local_only && (in_outer || in_module || in_globals);

            if (outward) {
                int idx = add_string_constant(c, name);
                set_op = OP_SET_NAME; set_arg = EIGS_NARROW(uint16_t, idx);
                obs_op = OP_OBSERVE_ASSIGN; obs_arg = EIGS_NARROW(uint16_t, idx);
            } else if (local_eligible) {
                int new_slot = env_bound ? -1 : add_local(c, name, h);
                if (!env_bound && new_slot >= 0) {
                    UserLocalStore route = user_local_store(c, name, new_slot);
                    set_op = route.set_op; set_arg = route.set_arg;
                    obs_op = route.obs_op; obs_arg = route.obs_arg;
                } else {
                    int idx = add_string_constant(c, name);
                    set_op = OP_SET_FN_NAME_LOCAL; set_arg = EIGS_NARROW(uint16_t, idx);
                    obs_op = OP_OBSERVE_ASSIGN; obs_arg = EIGS_NARROW(uint16_t, idx);
                }
            } else {
                /* `local` over a name that exists outside, or a name with no binding outside
                 * that the function reads or an inner function mentions: the function's own,
                 * kept by name. */
                int idx = add_string_constant(c, name);
                set_op = OP_SET_FN_NAME_LOCAL; set_arg = EIGS_NARROW(uint16_t, idx);
                obs_op = OP_OBSERVE_ASSIGN; obs_arg = EIGS_NARROW(uint16_t, idx);
            }
        }
    } else {
        int picked = 0;
        if (name_set_has(&c->module_slot_names, name)) {
            int slot = resolve_local(c, name, h);
            if (slot >= 0) {
                UserLocalStore route = user_local_store(c, name, slot);
                set_op = route.set_op; set_arg = route.set_arg;
                obs_op = route.obs_op; obs_arg = route.obs_arg;
                picked = 1;
            }
        }
        if (!picked) {
            int idx = add_string_constant(c, name);
            /* #589: at an IMPORTED module's own top level, a bare write
             * must never walk past mod_env to rebind whatever the
             * importer's scope already holds under the same name —
             * mirrors #373's function-body rule one level up. load_file
             * doesn't set g_compile_import_toplevel, so its top-level
             * writes keep walking the chain into the caller's scope,
             * per its documented "current scope" contract. */
            if (lexical_has(c, name)) {
                set_op = OP_SET_NAME; set_arg = EIGS_NARROW(uint16_t, idx);
            } else if (local_only) {
                set_op = OP_SET_NAME_LOCAL; set_arg = EIGS_NARROW(uint16_t, idx);
            } else if (lev_has(c, name)) {
                /* An outer loop's binder may be written inside an inner
                 * loop: follow the binding, rather than creating a shadow
                 * in the innermost loop env. It cannot escape the file. */
                set_op = OP_SET_NAME; set_arg = EIGS_NARROW(uint16_t, idx);
            } else if (g_compile_import_toplevel) {
                /* #1056: update the nearest binding within this module,
                 * including an existing loop-local; create in the module
                 * entry env only when no nearer binding exists. The entry
                 * chunk's module_scope_writes tag bounds the VM lookup. */
                set_op = OP_SET_FN_NAME_LOCAL; set_arg = EIGS_NARROW(uint16_t, idx);
            } else {
                set_op = OP_SET_NAME; set_arg = EIGS_NARROW(uint16_t, idx);
            }
            obs_op = OP_OBSERVE_ASSIGN; obs_arg = EIGS_NARROW(uint16_t, idx);
        }
    }

    int observe = !c->observed || name_set_has(c->observed, name);
    if (observe) emit_op_u16(c, obs_op, obs_arg, line);
    emit_op_u16(c, set_op, set_arg, line);

    /* The name route reserves the pre-store opcode for bytecode consumers.
     * Only the post-store op samples it, once SET has created the binding.
     * A local already has a slot and samples before SET. */
    if (observe && obs_op == OP_OBSERVE_ASSIGN) {
        emit_op_u16(c, OP_OBSERVE_NAME_POST, obs_arg, line);
    }
}

/* ---- AST compilation ---- */

/* Observer loop-stall (auto-halt on convergence) is OPT-IN: a `loop while`
 * gets it only when its condition is observer-based — i.e. references a bare
 * predicate (converged/stable/improving/diverging/oscillating/equilibrium).
 * This single classification is correctness-critical (see CHANGELOG / the
 * loop-halting design): observer->plain misclassification silently drops the
 * convergence backstop; plain->observer reintroduces the global-observer
 * cross-talk false-halt. We deliberately bias toward "plain": recurse only
 * through the boolean / comparison / unary structure of the condition; calls,
 * lambdas, names, literals, indexing, etc. are opaque and contribute nothing
 * (a predicate buried in a call argument won't enable halting — but also can't
 * cause a false-halt). Runs once at compile time and is encoded in the emitted
 * opcode (OP_LOOP_STALL_CHECK vs OP_LOOP_CAP_CHECK), so the interpreter and JIT
 * can never disagree on the classification. */
static int cond_is_observer_based(const ASTNode *n) {
    if (!n) return 0;
    switch (n->type) {
        case AST_PREDICATE: return 1;
        case AST_UNARY:    return cond_is_observer_based(n->data.unary.operand);
        case AST_BINOP:    return cond_is_observer_based(n->data.binop.left) ||
                                  cond_is_observer_based(n->data.binop.right);
        case AST_RELATION:
            /* A NAMED predicate `<pred> of <ident>` is an explicit, self-
             * terminating loop condition — it reads that binding's slot each
             * iteration — so it must NOT get the global-alias auto-stall, which
             * would halt on whatever was observed last (the settle_steps bug).
             * Only the BARE predicate opts into the stall. */
            if (n->data.relation.left &&
                n->data.relation.left->type == AST_PREDICATE &&
                n->data.relation.right &&
                n->data.relation.right->type == AST_IDENT) {
                return 0;
            }
            return cond_is_observer_based(n->data.relation.left) ||
                   cond_is_observer_based(n->data.relation.right);
        /* These take the fallback the deleted `default:` supplied. Enumerated
         * rather than covered by a `default:` so that -Werror=switch (Makefile
         * CFLAGS) makes a new ASTType a build error here. */
        case AST_NUM:
        case AST_STR:
        case AST_IDENT:
        case AST_NULL: case AST_BOOL:
        case AST_ASSIGN:
        case AST_IF:
        case AST_LOOP:
        case AST_FUNC:
        case AST_RETURN:
        case AST_BLOCK:
        case AST_LIST:
        case AST_INDEX:
        case AST_LISTCOMP:
        case AST_FOR:
        case AST_PROGRAM:
        case AST_INTERROGATE:
        case AST_TRY:
        case AST_DICT:
        case AST_DOT:
        case AST_BREAK:
        case AST_CONTINUE:
        case AST_DOT_ASSIGN:
        case AST_IMPORT:
        case AST_MATCH:
        case AST_LAMBDA:
        case AST_UNOBSERVED:
        case AST_INDEX_ASSIGN:
        case AST_LIST_PATTERN_ASSIGN:
        case AST_SLICE:
            break;
    }
    return 0;
}

static void compile_node(Compiler *c, ASTNode *node) {
    if (g_parse_depth >= COMPILE_MAX_DEPTH) {
        /* Too deep to compile without overflowing the C stack. Flag the error
         * (entry paths abort before executing, cf. the post-compile check) and
         * emit a safe in-bounds placeholder rather than recursing further.
         *
         * #912: this was the one g_parse_errors++ site in the file that never
         * printed anything, so from a terminal the program died with a bare
         * "N compile error(s) — aborting" and `--lint` stayed clean. The
         * recorded message reached an embedder and nobody else. It bites
         * through f-strings above all: the lexer desugars one into a `+` chain
         * (~2 levels per interpolation), so a long status line reaches the
         * limit with nothing in the source that looks nested. Report once per
         * compile — the guard trips again at every sibling of the offending
         * node, and repeating one message is not more information. */
        if (!g_compile_depth_reported && !g_json_diagnostics) {
            g_compile_depth_reported = 1;
            EIGS_DIAG(
                    "Compile error line %d: expression nesting too deep to "
                    "compile (limit %d) — split the expression. Note an "
                    "f-string costs about two levels per interpolation, so a "
                    "long one reaches this with nothing nested-looking in the "
                    "source.\n",
                    node ? node->line : 0, COMPILE_MAX_DEPTH);
        }
        eigs_record_first_error(node ? node->line : 0,
                                "expression nesting too deep to compile");
        g_parse_errors++;
        emit(c, OP_NULL, node ? node->line : 0);
        return;
    }
    g_parse_depth++;
    /* #407: position cursor for the per-byte cols[] table. Set to this
     * node's column for everything it emits, restore on exit so a parent
     * resuming after a child recursion stamps its own ops with its own
     * column (post-order emission would otherwise leave the last child's
     * column on the parent's opcode). */
    int saved_col = c->chunk->cur_col;
    if (node) c->chunk->cur_col = node->col;
    compile_node_inner(c, node);
    c->chunk->cur_col = saved_col;
    g_parse_depth--;
}

/* A literal may exceed both the 16-bit count and the constant table.
 * Keep primitive constants in private pages, addressed by small reusable
 * offsets. The bytecode only exposes elements, never the mutable page.
 * Dynamic expressions retain source order and normal scope. */
static void compile_large_literal(Compiler *c, ASTNode *node) {
    int dict = node->type == AST_DICT;
    int count = dict ? node->data.dict.count : node->data.list.count;
    if (dict) emit_dict(c, 0, node->line);
    else {
        emit_list(c, 0, node->line);
        emit(c, OP_NULL, node->line); /* iterator position for LISTCOMP_APPEND */
    }
    Value *page = NULL;
    int index = 0;
    for (int i = 0; i < count; ++i) {
        if (dict) emit(c, OP_DUP, node->line);
        for (int col = 0; col <= dict; ++col) {
            ASTNode *item = !dict ? node->data.list.elems[i] :
                col ? node->data.dict.vals[i] : node->data.dict.keys[i];
            if (item->type != AST_STR && item->type != AST_NUM) {
                compile_node(c, item);
                continue;
            }
            if (!page || page->data.list.count == 256) {
                page = make_list(256);
                index = check_const_index(chunk_add_literal_page(c->chunk, page));
                val_decref(page); /* the chunk owns it for the rest of compilation */
            }
            int offset = page->data.list.count;
            if (item->type == AST_STR)   /* #3145: as AST_STR below */
                list_append_owned(page, eigs_front_end_copy_refused(item->str_len + 1)
                    ? make_str_len("", 0) : make_str_len(item->data.str, item->str_len));
            else {
                EigsNum n = item->data.number;
                list_append_owned(page, n.is_int ? make_int(n.value.i64) : make_float(n.value.f64));
            }
            emit_line(c, item->line);
            emit_op_u16(c, OP_CONST, EIGS_NARROW(uint16_t, index), item->line);
            emit_op_u16(c, OP_INT_CONST, EIGS_NARROW(uint16_t, add_int_constant(c, offset)), item->line);
            emit(c, OP_INDEX_GET, item->line);
        }
        if (dict) {
            emit(c, OP_INDEX_SET, node->line);
            emit(c, OP_POP, node->line);
        } else emit(c, OP_LISTCOMP_APPEND, node->line);
    }
    if (!dict) emit(c, OP_POP, node->line);
}

static void compile_node_inner(Compiler *c, ASTNode *node) {
    if (!node) { emit(c, OP_NULL, 0); return; }

    /* AST_PROGRAM is a synthetic container stamped at the parser's EOF.
     * Let its first real child emit the first line instead of beginning every
     * tape with a line that never executed (#1382). */
    if (node->type != AST_PROGRAM) emit_line(c, node->line);

    switch (node->type) {

    case AST_NUM: {
        EigsNum number = node->data.number;
        if (number.is_int) {
            int64_t i = number.value.i64;
            if (i == 0) emit(c, OP_INT_ZERO, node->line);
            else if (i == 1) emit(c, OP_INT_ONE, node->line);
            else emit_op_u16(c, OP_INT_CONST,
                             EIGS_NARROW(uint16_t, add_int_constant(c, i)), node->line);
        } else {
            double f = number.value.f64;
            if (f == 0.0) emit(c, OP_NUM_ZERO, node->line);
            else if (f == 1.0) emit(c, OP_NUM_ONE, node->line);
            else emit_op_u16(c, OP_CONST,
                             EIGS_NARROW(uint16_t, add_num_constant(c, f)), node->line);
        }
        break;
    }

    case AST_STR: {
        /* #3145: a refused copy leaves an empty constant in a rejected unit. */
        Value *literal = eigs_front_end_copy_refused(node->str_len + 1)
            ? make_str_len("", 0) : make_str_len(node->data.str, node->str_len);
        int idx = check_const_index(chunk_add_constant(c->chunk, literal));
        val_decref(literal);
        emit_op_u16(c, OP_CONST, EIGS_NARROW(uint16_t, idx), node->line);
        break;
    }

    case AST_NULL:
        emit(c, OP_NULL, node->line);
        break;

    case AST_BOOL:   /* #1637 */
        emit(c, node->data.boolean ? OP_TRUE : OP_FALSE, node->line);
        break;

    case AST_IDENT: {
        /* A reference to the state_at builtin means assignment history
         * will be queried at runtime — enable recording. (Aliasing that
         * hides the name — dict lookups, eval-built strings — won't be
         * seen; recording then starts at the aliasing program's own
         * temporal queries, or never. Documented in TRACE.md.) */
        if (strcmp(node->data.ident.name, "state_at") == 0)
            trace_arm_history_all();   /* #827: state_at queries every name */
        /* Try local slot resolution for params (fast path) */
        if (c->enclosing) {
            uint32_t h = node->name_hash;
            if (h == 0) h = env_hash_name(node->data.ident.name);
            int slot = resolve_local(c, node->data.ident.name, h);
            if (slot >= 0) {
                emit_op_u16(c, OP_GET_LOCAL, EIGS_NARROW(uint16_t, slot), node->line);
                break;
            }
        } else if (name_set_has(&c->module_slot_names, node->data.ident.name)) {
            uint32_t h = node->name_hash;
            if (h == 0) h = env_hash_name(node->data.ident.name);
            int slot = resolve_local(c, node->data.ident.name, h);
            if (slot >= 0) {
                emit_op_u16(c, OP_GET_LOCAL, EIGS_NARROW(uint16_t, slot), node->line);
                break;
            }
        }
        int idx = add_string_constant(c, node->data.ident.name);
        emit_op_u16(c, OP_GET_NAME, EIGS_NARROW(uint16_t, idx), node->line);
        break;
    }

    case AST_ASSIGN: {
        compile_node(c, node->data.assign.expr);
        /* #1251: a value spanning lines (a multi-line interpolation, string
         * or bracket) leaves the last stamp on a later line. The binding is
         * recorded under the current line, so restamp the statement's own
         * line first. A call in the value also counts: the callee ran its own
         * lines and left the VM there (emit_call resets last_line), so a
         * call-valued assignment gains one OP_LINE. */
        restamp_line(c, node->line);
        emit_assign_for_tos(c, node->data.assign.name, node->name_hash,
                            node->data.assign.local_only, node->line);
        break;
    }

    case AST_LIST_PATTERN_ASSIGN: {
        /* Compile RHS, unpack into N stack slots (element 0 at TOS), then
         * for each name: obs+set (peek-only) followed by OP_POP to expose
         * the next element. Skip the trailing POP on the last name so the
         * statement leaves exactly one value on TOS, matching AST_ASSIGN's
         * convention (the outer AST_PROGRAM/BLOCK emits inter-statement POPs). */
        int n = node->data.list_pattern_assign.name_count;
        compile_node(c, node->data.list_pattern_assign.expr);
        /* #1381: file the stores under the statement's first line, as
         * AST_ASSIGN does. */
        restamp_line(c, node->line);
        chunk_emit(c->chunk, OP_DESTRUCTURE_UNPACK, node->line);
        chunk_emit_u16(c->chunk, EIGS_NARROW(uint16_t, n), node->line);
        adjust_stack(c, n - 1);  /* pop list (-1), push n elements (+n) */
        for (int i = 0; i < n; i++) {
            emit_assign_for_tos(c,
                node->data.list_pattern_assign.names[i],
                node->data.list_pattern_assign.name_hashes[i],
                0, node->line);
            if (i + 1 < n) emit(c, OP_POP, node->line);
        }
        break;
    }

    case AST_BINOP: {
        const char *op = node->data.binop.op;
        /* Short-circuit: and / or */
        if (strcmp(op, "and") == 0) {
            compile_node(c, node->data.binop.left);
            int jump = emit_jump(c, OP_JUMP_IF_FALSE_PEEK, node->line);
            emit(c, OP_POP, node->line);
            compile_node(c, node->data.binop.right);
            patch_jump(c, jump);
            break;
        }
        if (strcmp(op, "or") == 0) {
            compile_node(c, node->data.binop.left);
            int jump = emit_jump(c, OP_JUMP_IF_TRUE_PEEK, node->line);
            emit(c, OP_POP, node->line);
            compile_node(c, node->data.binop.right);
            patch_jump(c, jump);
            break;
        }
        /* Normal binary op. An f-string's `+` (lexer-synthesized) keeps
         * the old stamping: #1425 decided written operators only. */
        compile_node(c, node->data.binop.left);
        uint8_t opc = binop_to_opcode(op);
        if (node->data.binop.synth) {
            compile_node(c, node->data.binop.right);
            if (opc) emit(c, opc, node->line);
        } else {
            compile_operand_then_op(c, node->data.binop.right, opc, node->line);
        }
        break;
    }

    case AST_UNARY: {
        compile_node(c, node->data.unary.operand);
        if (node->data.unary.op[0] == '-') emit(c, OP_NEG, node->line);
        else if (strcmp(node->data.unary.op, "not") == 0) emit(c, OP_NOT, node->line);
        else if (node->data.unary.op[0] == '~') emit(c, OP_BNOT, node->line);
        break;
    }

    case AST_PROGRAM: {
        for (int i = 0; i < node->data.program.count; i++) {
            ASTNode *stmt = node->data.program.stmts[i];
            int old_count = c->chunk->fn_count;
            compile_node(c, stmt);
            /* Restrict to direct definitions in the CLI entry unit, after
             * slot allocation. Never attach a plan to a partial chunk. */
            if (stmt && stmt->type == AST_FUNC && node == c->root_ast &&
                eigs_current && eigs_current->compile_recurrences &&
                c->chunk->fn_count == old_count + 1 && !g_parse_errors &&
                !eigs_compile_exhausted())
                attach_recurrence(stmt, c->chunk->functions[old_count]);
            /* A complete statement leaves one value on the stack. End
             * here so the discarded chunk still has a valid return. */
            if (eigs_compile_exhausted()) break;
            if (i + 1 < node->data.program.count) {
                check_discarded_interrogative(node->data.program.stmts[i]);  /* #869 */
                emit(c, OP_POP, node->line);
            }
        }
        break;
    }

    case AST_BLOCK: {
        compile_block(c, node->data.block.stmts, node->data.block.count);
        break;
    }

    /* ---- Control flow (Stage 4) ---- */

    case AST_IF: {
        /* Each false edge starts at the same stack height. A flat chain
         * needs jump patches, not one compiler activation per branch. */
        int count = 0, cap = 8;
        int *ends = xmalloc_array(cap, sizeof(int));
        for (;;) {
            compile_node(c, node->data.cond.cond);
            int otherwise = emit_jump(c, OP_JUMP_IF_FALSE, node->line);
            int depth = c->stack_depth;
            compile_block(c, node->data.cond.if_body, node->data.cond.if_count);
            if (count == cap) {
                cap *= 2;
                ends = xrealloc_array(ends, cap, sizeof(int));
            }
            ends[count++] = emit_jump(c, OP_JUMP, node->line);
            patch_jump(c, otherwise);
            c->stack_depth = depth;
            if (!next_arm(node)) break;
            node = node->data.cond.else_body[0];
            emit_line(c, node->line);
        }
        if (node->data.cond.else_count)
            compile_block(c, node->data.cond.else_body, node->data.cond.else_count);
        else emit(c, OP_NULL, node->line);
        while (count) patch_jump(c, ends[--count]);
        free(ends);
        break;
    }

    case AST_LOOP: {
        /* Push loop context for break/continue */
        LoopCtx *lp = loop_push(c);
        lp->scope_depth = c->scope_depth;
        lp->has_fresh_env = 0; /* while-loops don't allocate per-iter envs */

        /* Entry, rather than exit, also covers zero-iteration loops.  If an
         * inner loop completes, its count remains the most recently completed
         * loop visible inside the outer body (#1906). */
        /* Keep the counter in this activation's operand-stack window.  Unlike
         * an environment hidden local this cannot collide with an eval'd
         * chunk, consume MAX_LOCALS, or accumulate bindings in a shared env. */
        int counter_depth = c->stack_depth;
        emit_op_u16(c, OP_LOOP_ENTER_NAMED, EIGS_NARROW(uint16_t, counter_depth), node->line);

        int depth_at_loop = c->stack_depth;

        /* Every path which completes an iteration meets at this one guard:
         * body fallthrough reaches the back edge below, `continue` emits the
         * same back edge, and JIT/OSR execute that bytecode edge rather than
         * manufacturing a second counter update.  Jump over the guard on
         * entry: no iteration has completed before the first condition. */
        int first_condition = emit_jump(c, OP_JUMP, node->line);
        int iteration_end = capture_loop_start(c);
        lp->continue_target = iteration_end;

        /* Observer stall+cap for observer-based conditions, cap-only for
         * plain loops (opt-in halting; see cond_is_observer_based). */
        uint8_t stall_op = cond_is_observer_based(node->data.loop.cond)
                           ? OP_LOOP_STALL_NAMED : OP_LOOP_CAP_NAMED;
        int stall_jump = emit_jump(c, stall_op, node->line);
        chunk_emit_u16(c->chunk, EIGS_NARROW(uint16_t, counter_depth), node->line);

        patch_jump(c, first_condition);
        compile_node(c, node->data.loop.cond);
        int exit_jump = emit_jump(c, OP_JUMP_IF_FALSE, node->line);
        /* condition popped by JUMP_IF_FALSE */

        compile_block(c, node->data.loop.body, node->data.loop.body_count);
        emit(c, OP_POP, node->line); /* discard body result before next iteration */

        /* Reset depth for the shared iteration-end back edge. */
        c->stack_depth = depth_at_loop;
        emit_loop(c, iteration_end, node->line);

        /* Exit path: condition was false or stall detected.
         * Set __loop_exit__ and __loop_iterations__ env vars.
         * For stall exit, LOOP_STALL_CHECK already set them.
         * For normal exit, emit code to set them. */
        patch_jump(c, exit_jump);
        /* Normal exit — set __loop_exit__ only; __loop_iterations__ already
         * set by LOOP_STALL_CHECK on each iteration */
        {
            int exit_idx = add_string_constant(c, "__loop_exit__");
            int normal_idx = add_string_constant(c, "normal");
            emit_op_u16(c, OP_CONST, EIGS_NARROW(uint16_t, normal_idx), node->line);
            emit_op_u16(c, OP_SET_NAME_LOCAL, EIGS_NARROW(uint16_t, exit_idx), node->line);
            emit(c, OP_POP, node->line);
        }
        /* The counter operand extends the guard two bytes past emit_jump's
         * ordinary shape, so its forward offset is based on five bytes. */
        chunk_patch_jump(c->chunk, stall_jump, 4);
        c->stack_depth = depth_at_loop;

        /* Patch break jumps to land BEFORE OP_NULL so the break path also
         * pushes the loop result, matching the condition-exit/stall-exit paths
         * and the compile-time stack tracking (AST_BREAK's adjust_stack +1). */
        for (int i = 0; i < lp->break_count; i++)
            patch_jump(c, lp->break_jumps[i]);
        loop_pop(c);

        emit_op_u16(c, OP_LOOP_EXIT_NAMED, EIGS_NARROW(uint16_t, counter_depth), node->line);

        emit(c, OP_NULL, node->line); /* loop result */
        break;
    }

    case AST_FOR: {
        compile_node(c, node->data.forloop.iter);
        emit(c, OP_ITER_SETUP, node->line);

        /* Env-skip optimization: when this for-loop sits inside a function
         * and the body contains no closures and no nested rebinding of the
         * loop var, bind the loop var to a function-env slot via SET_LOCAL
         * and skip LOOP_ENV_FRESH/END entirely. Body reads resolve through
         * the existing resolve_local → GET_LOCAL path. This is purely a
         * perf win (no env_new per iteration, slot-cached writes) and also
         * makes ITER_NEXT the only remaining JIT blocker for hot for-range
         * loops. */
        const char *loop_var = node->data.forloop.var;
        uint32_t loop_var_hash = env_hash_name(loop_var);
        int can_skip_env = 0;
        int loop_var_slot = -1;
        int prior_slot = -1, save_slot = -1;   /* #1064 */
        if (c->enclosing) {
            int captured     = name_set_has(&c->captured, loop_var);
            int interrogated = name_set_has(&c->interrogated, loop_var);
            int in_outer     = name_in_enclosing(c, loop_var);
            int in_module    = c->module_names && name_set_has(c->module_names, loop_var);
            /* #1063: a name that ALREADY has a frame slot -- a parameter,
             * or a local slotted earlier in this body -- stays a slot for
             * its writes (the assignment path above resolves the slot
             * before consulting any of these flags) and for the body's
             * reads (GET_LOCAL). Sending its `for` binder to a loop env
             * because the name is interrogated split the storage: the
             * binder landed in the env, every body read hit the parameter
             * slot, and `for p in [7, 8]: print of p` printed the incoming
             * argument twice. An interrogated name with NO slot is a
             * name-routed local (its assignments go SET_FN_NAME_LOCAL), so
             * the exclusion is still right for it. */
            int has_slot = resolve_local(c, loop_var, loop_var_hash) >= 0;
            if (!captured && (has_slot || (!interrogated && !in_outer && !in_module))) {
                NameSet captured_here = {0};
                for (int i = 0; i < node->data.forloop.body_count; i++)
                    scan_for_captures(node->data.forloop.body[i], &captured_here);
                if (captured_here.count == 0) {
                    /* Reuse an existing slot for the loop var if there is one
                     * (sequential `for i ...; for i ...` or nested `for i in:
                     * for i in: ...`). Sharing the slot keeps body reads of
                     * the loop var (which compile to GET_LOCAL of the existing
                     * slot) consistent with the SET_LOCAL we emit per iter.
                     * If we used LOOP_ENV_FRESH+SET_NAME_LOCAL here instead,
                     * the body would still GET_LOCAL the stale outer slot. */
                    loop_var_slot = resolve_local(c, loop_var, loop_var_hash);
                    if (loop_var_slot >= 0) {
                        /* #1064: the binder reuses a slot the name already
                         * has (a parameter, a `local`, an earlier plain
                         * assignment). SPEC.md#binding-scope promises a for
                         * binder does not leak past its loop, and module
                         * scope keeps that promise; the slot path made the
                         * binder's last value the name's value after the
                         * loop (`define f(p): for p in [7, 8]: ...` returned
                         * 8 for p). Save the pre-loop value in a hidden slot
                         * and restore it at the loop exit (both the exhausted
                         * and the break paths converge there). A name with
                         * NO prior binding gets a fresh slot that is
                         * retired at the loop exit (#1105, below). */
                        prior_slot = loop_var_slot;
                        save_slot = add_hidden_local(c, "<for-save>");
                    } else
                        loop_var_slot = add_local(c, loop_var, loop_var_hash);
                    if (loop_var_slot >= 0) can_skip_env = 1;
                }
                name_set_free(&captured_here);
            }
        }

        if (can_skip_env && prior_slot >= 0 && save_slot >= 0) {   /* #1064: save */
            emit_op_u16(c, OP_GET_LOCAL, EIGS_NARROW(uint16_t, prior_slot), node->line);
            emit_op_u16(c, OP_SET_LOCAL_INTERNAL, EIGS_NARROW(uint16_t, save_slot), node->line);
            emit(c, OP_POP, node->line);
        }

        /* Persisted-loop-env optimization: for any for-loop that still needs a
         * per-iteration env (can_skip_env didn't apply — notably every
         * module-scope loop, where the loop var and loop-locals must not leak),
         * create the loop env ONCE before the loop and CLEAR it at the top of
         * each iteration instead of allocating a fresh env every pass. The only
         * requirement is that the body define no closure: OP_CLOSURE captures
         * frame->env unconditionally, so a closure would pin the env we reuse.
         * Clearing each iteration makes every iteration identical to the fresh
         * env it replaces, so loop-var/loop-local/shadow semantics are
         * unchanged (the env is still torn down after the loop — the loop var
         * does not leak). Net: one env_new + one env_decref per loop instead of
         * one per iteration. */
        int can_persist_env = 0;
        if (!can_skip_env) {
            int body_has_closure = 0;
            for (int i = 0; i < node->data.forloop.body_count && !body_has_closure; i++)
                if (ast_has_closure(node->data.forloop.body[i])) body_has_closure = 1;
            can_persist_env = !body_has_closure;
        }

        /* Overwrite tier: when the body provably creates no loop-local binding
         * (every assignment is an outer mutation), the loop var can simply be
         * overwritten each iteration with no CLEAR, so binding_version stays
         * stable and the outer-var inline cache stays hot — capturing the IC
         * win on top of the allocation win. Restricted to module top-level
         * loops, where "bound before the loop" is decidable. Anything not
         * provably safe stays on the persist+clear path. */
        int persist_overwrite = 0;
        if (can_persist_env && !c->enclosing && c->root_ast) {
            NameSet bound = {0};
            if (collect_bound_before_loop(c->root_ast, node, &bound)) {
                int safe = 1;
                for (int i = 0; i < node->data.forloop.body_count && safe; i++)
                    if (!subtree_overwrite_safe(node->data.forloop.body[i], &bound, c->env))
                        safe = 0;
                /* #1062: the overwrite tier skips the per-iteration CLEAR, and
                 * CLEAR is what resets the binder's observer slot -- so a
                 * `report of i` inside the loop saw history ACCUMULATE across
                 * iterations for a pre-bound name and RESET for a fresh one,
                 * identical bodies answering differently. SPEC.md#binding-scope
                 * says each iteration binds a fresh variable; a body that
                 * reads the observer therefore stays on the CLEAR tier. */
                if (safe && for_loop_reads_observer(node)) safe = 0;
                persist_overwrite = safe;
            }
            name_set_free(&bound);
        }

        LoopCtx *lp = loop_push(c);
        lp->scope_depth = c->scope_depth;
        /* break emits its own per-iteration LOOP_ENV_END only in the
         * classic fresh-per-iteration path. The skip path has no env; the
         * persist path has a single LOOP_ENV_END at the loop exit that
         * break falls through to. */
        lp->has_fresh_env = (can_skip_env || can_persist_env) ? 0 : 1;

        int depth_before_loop = c->stack_depth;
        /* Persist: create the reused loop env once, before the back-edge target
         * so continue/JUMP_BACK never re-create it. */
        if (can_persist_env) emit(c, OP_LOOP_ENV_FRESH, node->line);
        int loop_start = capture_loop_start(c);
        lp->continue_target = loop_start;

        /* #1381: every iteration's loop-variable store is filed under the
         * `for` line. #1417: stamp before ITER_NEXT too: a buffer read can
         * raise before the binder store. The back-edge/continue target must
         * include this stamp so a later read cannot inherit the body line. */
        int for_line = node->data.forloop.header_line ? node->data.forloop.header_line
                                                      : node->line;
        restamp_line(c, for_line);
        int exit_jump = emit_jump(c, OP_ITER_NEXT, node->line);
        /* ITER_NEXT pushes element on non-exit (+1) */

        if (can_skip_env) {
            /* Bind loop var to a function-env slot. SET_LOCAL leaves the
             * value on the stack (matching SET_NAME_LOCAL's convention),
             * so the POP below still applies. */
            UserLocalStore route = user_local_store(c, loop_var, loop_var_slot);
            emit_op_u16(c, route.set_op, route.set_arg, node->line);
            emit(c, OP_POP, node->line);
        } else if (can_persist_env) {
            /* Reuse the loop env created once above. Clear tier: reset its
             * bindings for this iteration. Overwrite tier (provably no
             * loop-local): skip the CLEAR — the SET_NAME_LOCAL below overwrites
             * the loop var in place (no binding_version bump), keeping the
             * outer-var IC hot. */
            if (!persist_overwrite) emit(c, OP_LOOP_ENV_CLEAR, node->line);
            int var_idx = add_string_constant(c, loop_var);
            emit_op_u16(c, OP_SET_NAME_LOCAL, EIGS_NARROW(uint16_t, var_idx), node->line);
            emit(c, OP_POP, node->line);
        } else {
            /* Create fresh loop env for each iteration (required for correct scoping) */
            emit(c, OP_LOOP_ENV_FRESH, node->line);
            int var_idx = add_string_constant(c, loop_var);
            emit_op_u16(c, OP_SET_NAME_LOCAL, EIGS_NARROW(uint16_t, var_idx), node->line);
            emit(c, OP_POP, node->line);
        }

        int lev_pushed = 0;
        if (!can_skip_env) { lev_push(c, loop_var); lev_pushed = 1; }   /* #1074, #1056 */
        compile_block(c, node->data.forloop.body, node->data.forloop.body_count);
        if (lev_pushed) c->lev_count--;
        emit(c, OP_POP, node->line); /* discard body result */

        if (!can_skip_env && !can_persist_env)
            emit(c, OP_LOOP_ENV_END, node->line);

        /* Reset depth for back-edge (same as loop start) */
        c->stack_depth = depth_before_loop;
        emit_loop(c, loop_start, node->line);

        /* Break lands here — env already cleaned by break's LOOP_ENV_END
         * when has_fresh_env=1; in the env-skip path AST_BREAK saw
         * has_fresh_env=0 and skipped the cleanup. */
        for (int i = 0; i < lp->break_count; i++)
            patch_jump(c, lp->break_jumps[i]);

        /* Exit path: ITER_NEXT jumped here (no element pushed), or break jumped here */
        patch_jump(c, exit_jump);
        c->stack_depth = depth_before_loop; /* iterator state still on stack */
        /* Persist: a single LOOP_ENV_END tears down the reused env. Both the
         * normal exit (ITER_NEXT exhausted) and break converge here with
         * frame->env still the loop env, so both restore the parent exactly
         * once. */
        if (can_persist_env) emit(c, OP_LOOP_ENV_END, node->line);
        emit(c, OP_POP, node->line); /* pop iterator state */
        if (can_skip_env && prior_slot >= 0 && save_slot >= 0) {   /* #1064: restore */
            /* #1384: save/restore are compiler bookkeeping, not user
             * assignments. Keep both out of assignment history and the
             * trace tape; exposing the save leaked __for_save, while tracing
             * only the function-tier restore made temporal answers depend on
             * the compiler's slot-vs-loop-env optimisation. */
            emit_op_u16(c, OP_GET_LOCAL, EIGS_NARROW(uint16_t, save_slot), node->line);
            emit_op_u16(c, OP_SET_LOCAL_INTERNAL, EIGS_NARROW(uint16_t, prior_slot), node->line);
            emit(c, OP_POP, node->line);
        } else if (can_skip_env && prior_slot < 0) {
            /* #1105: a binder with NO prior binding is loop-scoped here
             * exactly as at module scope. The slot was the loop's storage;
             * once the loop is over, no later statement may resolve the
             * name to it. Retiring it (rather than reusing it) keeps every
             * GET_LOCAL/SET_LOCAL already emitted for the body valid and
             * routes a post-loop read through OP_GET_NAME, which raises
             * `undefined variable` unless an outer binding exists -- the
             * same answer module scope gives. A post-loop write or a later
             * `for` over the same name allocates a new slot. (A binder over
             * an EXISTING slot whose #1064 save slot could not be allocated
             * at MAX_LOCALS reaches here with prior_slot >= 0: that slot is
             * the parameter/local itself and must never be retired.) */
            c->locals[loop_var_slot].retired = 1;
        }
        emit(c, OP_NULL, node->line); /* for-loop result */

        loop_pop(c);
        break;
    }

    case AST_BREAK: {
        if (c->loop_depth > 0) {
            LoopCtx *lp = c->loops[c->loop_depth - 1];
            /* Unwind any `try` blocks this break jumps out of, innermost
             * first. Without this the handler stays registered after the
             * loop: a later error jumped back into the dead catch body with
             * a stale catch_bp, and the restored env lost its bindings
             * (#726). Mirrors the loop-env cleanup below. */
            for (int t = c->try_depth; t > lp->try_depth_at_entry; t--)
                emit(c, OP_TRY_END, node->line);
            /* #871: and leave every `unobserved:` block being jumped out of.
             * Without this the runtime depth stayed elevated for the rest of
             * the PROCESS — the observer silently stopped recording, so every
             * later `report` read `equilibrium` on a moving value and every
             * predicate answered about a frozen trajectory. */
            for (int u = c->unobs_depth; u > lp->unobs_depth_at_entry; u--)
                emit(c, OP_UNOBSERVED_END, node->line);
            for (int l = c->lexical_depth; l > lp->lexical_depth_at_entry; l--)
                emit(c, OP_LOOP_ENV_END, node->line);
            /* Clean up loop env before jumping out, but ONLY if the loop allocated
             * a per-iteration env. While-loops don't — emitting OP_LOOP_ENV_END
             * there would free the surrounding env (often the global one). */
            if (lp->has_fresh_env)
                emit(c, OP_LOOP_ENV_END, node->line);
            /* The jump must ALWAYS pair with the env cleanup above — a capped
             * break that emitted LOOP_ENV_END and then fell through double-freed
             * the loop env (#335). */
            loop_add_break(lp, emit_jump(c, OP_JUMP, node->line));
            /* Phantom +1 for stack accounting (dead code follows jump) */
            adjust_stack(c, 1);
        } else {
            /* Break outside any loop: a compile error (#337). This used to
             * be a silent no-op, turning a mis-indented break into a loop
             * that never exits. Emit OP_NULL so compilation continues with
             * balanced stack accounting; the post-compile g_parse_errors
             * gate aborts before execution. */
            compile_error(node->line, "'break' outside a loop");
            g_parse_errors++;
            emit(c, OP_NULL, node->line);
        }
        break;
    }

    case AST_CONTINUE: {
        if (c->loop_depth > 0) {
            LoopCtx *lp = c->loops[c->loop_depth - 1];
            /* Same handler unwinding as break (#726) — a `continue` inside a
             * try re-entered TRY_BEGIN each iteration while its TRY_END never
             * ran, so try_count climbed until it pinned at the cap. */
            for (int t = c->try_depth; t > lp->try_depth_at_entry; t--)
                emit(c, OP_TRY_END, node->line);
            /* #871: and leave every `unobserved:` block being jumped out of.
             * Without this the runtime depth stayed elevated for the rest of
             * the PROCESS — the observer silently stopped recording, so every
             * later `report` read `equilibrium` on a moving value and every
             * predicate answered about a frozen trajectory. */
            for (int u = c->unobs_depth; u > lp->unobs_depth_at_entry; u--)
                emit(c, OP_UNOBSERVED_END, node->line);
            for (int l = c->lexical_depth; l > lp->lexical_depth_at_entry; l--)
                emit(c, OP_LOOP_ENV_END, node->line);
            /* End this iteration's env before jumping back, exactly as break
             * does below — the back-edge target sits BEFORE the per-iteration
             * OP_LOOP_ENV_FRESH, so without this the env is never torn down:
             * each continue nests another env under the live one, and a
             * continue on the final iteration leaves frame->env pointing at
             * the loop env for everything that follows. At module top level
             * that meant every definition after the loop landed in the leaked
             * loop env instead of the module env and silently vanished from
             * the export dict (#722). Same has_fresh_env gate as break: the
             * env-skip path has no env, and the persist path ends its single
             * reused env at the loop exit. */
            if (lp->has_fresh_env)
                emit(c, OP_LOOP_ENV_END, node->line);
            emit_loop(c, lp->continue_target, node->line);
            /* Phantom +1 for stack accounting (dead code follows jump) */
            adjust_stack(c, 1);
        } else {
            /* Continue outside any loop: a compile error (#337), same
             * rationale as break above. */
            compile_error(node->line, "'continue' outside a loop");
            g_parse_errors++;
            emit(c, OP_NULL, node->line);
        }
        break;
    }

    /* ---- Functions (Stage 5) ---- */

    case AST_FUNC: {
        /* Compile function body into nested chunk */
        EigsChunk *fn_chunk = chunk_new(node->data.func.name);
        fn_chunk->compiler_scanned = 1;   /* #830: this scan armed its names */
        fn_chunk->param_count = node->data.func.param_count;
        fn_chunk->first_default = node->data.func.first_default;
        fn_chunk->src = c->chunk->src;           /* #407: share the unit's blob */
        srcbuf_incref(fn_chunk->src);

        Compiler fn_compiler;
        memset(&fn_compiler, 0, sizeof(fn_compiler));
        fn_compiler.locals = xmalloc_array(MAX_LOCALS, sizeof(Local));
        fn_compiler.chunk = fn_chunk;
        fn_compiler.enclosing = c;
        fn_compiler.observed = c->observed;
        fn_chunk->observer_elided = c->chunk->observer_elided;
        fn_compiler.env = c->env;
        fn_compiler.last_line = -1;  /* #174: force first OP_LINE in this chunk */
        fn_compiler.param_count = node->data.func.param_count;
        fn_compiler.module_names = c->module_names;
        fn_compiler.dispatch_rebound = c->dispatch_rebound;

        /* Escape analysis: find names captured by nested closures + names that
         * are interrogated (who/when is x). These stay on the slow name path. */
        NameSet bound_before = {0};
        for (int i = 0; i < node->data.func.body_count; i++) {
            scan_for_captures(node->data.func.body[i], &fn_compiler.captured);
            scan_for_interrogated(node->data.func.body[i], &fn_compiler.interrogated);
            scan_for_env_bound(node->data.func.body[i], &fn_compiler.env_bound,
                               &bound_before);
            /* Only direct body statements dominate every later statement
             * reached in this call. A skipped arm cannot establish a slot. */
            ASTNode *stmt = node->data.func.body[i];
            if (stmt->type == AST_ASSIGN)
                name_set_add(&bound_before, stmt->data.assign.name);
            else if (stmt->type == AST_LIST_PATTERN_ASSIGN)
                collect_stmt_bind(stmt, &bound_before);
        }
        name_set_free(&bound_before);
        /* Function's own params are never "captured by themselves" */
        for (int i = 0; i < node->data.func.param_count; i++)
            name_set_remove(&fn_compiler.captured, node->data.func.params[i]);

        /* Store param names in chunk AND add as compiler locals.
         * Params are at env slots 0..param_count-1, bound by OP_CALL. */
        fn_chunk->local_names = xcalloc(node->data.func.param_count, sizeof(char *));
        fn_chunk->local_count = node->data.func.param_count;
        for (int i = 0; i < node->data.func.param_count; i++) {
            fn_chunk->local_names[i] = env_intern_name(node->data.func.params[i]);
            uint32_t h = env_hash_name(node->data.func.params[i]);
            add_local(&fn_compiler, node->data.func.params[i], h);
        }

        /* Default-param prologue: for each trailing param with a default,
         * emit OP_DEFAULT_PARAM <slot> <skip>; <default expr>; the store
         * selected by user_local_store; OP_POP. Skip target is just past
         * OP_POP. The opcode reads
         * frame->call_argc — if argc > slot, jump skip (default already
         * supplied by caller). Else fall through (run the default). */
        if (node->data.func.param_defaults) {
            for (int i = node->data.func.first_default;
                 i < node->data.func.param_count; i++) {
                ASTNode *dflt = node->data.func.param_defaults[i];
                if (!dflt) continue;  /* defensive; parser enforces trailing */
                int line = dflt->line ? dflt->line : node->line;
                chunk_emit(fn_chunk, OP_DEFAULT_PARAM, line);
                chunk_emit_u16(fn_chunk, EIGS_NARROW(uint16_t, i), line);
                int skip_patch = fn_chunk->code_len;
                chunk_emit_u16(fn_chunk, 0xFFFF, line);
                compile_node(&fn_compiler, dflt);
                /* #1381: a default spanning lines is filed under its first */
                restamp_line(&fn_compiler, line);
                UserLocalStore route = user_local_store(
                    &fn_compiler, node->data.func.params[i], i);
                emit_op_u16(&fn_compiler, route.set_op, route.set_arg, line);
                chunk_emit(fn_chunk, OP_POP, line);
                adjust_stack(&fn_compiler, -1);
                chunk_patch_jump(fn_chunk, skip_patch, 2);
            }
        }

        compile_block(&fn_compiler, node->data.func.body, node->data.func.body_count);

        /* Ensure function always returns */
        emit(&fn_compiler, OP_RETURN_NULL, node->line);

        /* Writeback: extend chunk->local_count to include any non-param locals
         * the compiler added via add_local during body compilation. The VM uses
         * this to pre-allocate env slots at call time so OP_SET_LOCAL writes land. */
        if (fn_compiler.local_count > fn_chunk->local_count) {
            int new_total = fn_compiler.local_count;
            fn_chunk->local_names = xrealloc(fn_chunk->local_names, new_total * sizeof(char *));
            for (int i = fn_chunk->local_count; i < new_total; i++)
                fn_chunk->local_names[i] = env_intern_name(fn_compiler.locals[i].name);
            fn_chunk->local_count = new_total;
        }

        stamp_local_traced(fn_chunk, &fn_compiler.interrogated);
        free(fn_compiler.lev_names);
        free(fn_compiler.lex_names);
        free(fn_compiler.lex_depths);
        name_set_free(&fn_compiler.captured);
        name_set_free(&fn_compiler.interrogated);
        name_set_free(&fn_compiler.env_bound);
        free(fn_compiler.locals);

        chunk_scan_leaf_accessor(fn_chunk);  /* #366 */

        int fn_idx = chunk_add_function(c->chunk, fn_chunk);
        emit_op_u16(c, OP_CLOSURE, EIGS_NARROW(uint16_t, fn_idx), node->line);

        /* Bind function name in current scope */
        int name_idx = add_string_constant(c, node->data.func.name);
        emit_op_u16(c, OP_SET_NAME_LOCAL, EIGS_NARROW(uint16_t, name_idx), node->line);
        break;
    }

    case AST_LAMBDA: {
        EigsChunk *fn_chunk = chunk_new("<lambda>");
        fn_chunk->compiler_scanned = 1;   /* #830: this scan armed its names */
        fn_chunk->param_count = node->data.lambda.param_count;
        fn_chunk->first_default = node->data.lambda.param_count;  /* lambdas don't support defaults */
        fn_chunk->src = c->chunk->src;           /* #407: share the unit's blob */
        srcbuf_incref(fn_chunk->src);

        Compiler fn_compiler;
        memset(&fn_compiler, 0, sizeof(fn_compiler));
        fn_compiler.locals = xmalloc_array(MAX_LOCALS, sizeof(Local));
        fn_compiler.chunk = fn_chunk;
        fn_compiler.enclosing = c;
        fn_compiler.observed = c->observed;
        fn_chunk->observer_elided = c->chunk->observer_elided;
        fn_compiler.env = c->env;
        fn_compiler.last_line = -1;  /* #174: force first OP_LINE in this chunk */
        fn_compiler.param_count = node->data.lambda.param_count;
        fn_compiler.module_names = c->module_names;
        fn_compiler.dispatch_rebound = c->dispatch_rebound;

        scan_for_captures(node->data.lambda.body, &fn_compiler.captured);
        scan_for_interrogated(node->data.lambda.body, &fn_compiler.interrogated);
        scan_for_env_bound(node->data.lambda.body, &fn_compiler.env_bound, NULL);
        for (int i = 0; i < node->data.lambda.param_count; i++) {
            name_set_remove(&fn_compiler.captured, node->data.lambda.params[i]);
        }

        fn_chunk->local_names = xcalloc(node->data.lambda.param_count, sizeof(char *));
        fn_chunk->local_count = node->data.lambda.param_count;
        for (int i = 0; i < node->data.lambda.param_count; i++) {
            fn_chunk->local_names[i] = env_intern_name(node->data.lambda.params[i]);
            uint32_t h = env_hash_name(node->data.lambda.params[i]);
            add_local(&fn_compiler, node->data.lambda.params[i], h);
        }

        /* Lambda body is a single expression — compile and return it */
        compile_node(&fn_compiler, node->data.lambda.body);
        emit(&fn_compiler, OP_RETURN, node->line);

        if (fn_compiler.local_count > fn_chunk->local_count) {
            int new_total = fn_compiler.local_count;
            fn_chunk->local_names = xrealloc(fn_chunk->local_names, new_total * sizeof(char *));
            for (int i = fn_chunk->local_count; i < new_total; i++)
                fn_chunk->local_names[i] = env_intern_name(fn_compiler.locals[i].name);
            fn_chunk->local_count = new_total;
        }

        stamp_local_traced(fn_chunk, &fn_compiler.interrogated);
        free(fn_compiler.lev_names);
        free(fn_compiler.lex_names);
        free(fn_compiler.lex_depths);
        name_set_free(&fn_compiler.captured);
        name_set_free(&fn_compiler.interrogated);
        name_set_free(&fn_compiler.env_bound);
        free(fn_compiler.locals);

        chunk_scan_leaf_accessor(fn_chunk);  /* #366 */

        int fn_idx = chunk_add_function(c->chunk, fn_chunk);
        emit_op_u16(c, OP_CLOSURE, EIGS_NARROW(uint16_t, fn_idx), node->line);
        break;
    }

    case AST_RETURN: {
        if (node->data.ret.expr)
            compile_node(c, node->data.ret.expr);
        /* Leave every enclosing `try` before the frame goes away. The frame's
         * try_count dies with the CallFrame, but g_try_depth is a PROCESS
         * global: a `return` from inside a try leaked it permanently, and
         * rt_error's `g_try_depth == 0` gate then swallowed the message of
         * every later uncaught error in the process (#726). */
        for (int t = c->try_depth; t > 0; t--)
            emit(c, OP_TRY_END, node->line);
        /* #871: same for `unobserved:` — a `return` from inside one leaked the
         * runtime depth permanently and killed the observer process-wide. */
        for (int u = c->unobs_depth; u > 0; u--)
            emit(c, OP_UNOBSERVED_END, node->line);
        for (int l = c->lexical_depth; l > 0; l--)
            emit(c, OP_LOOP_ENV_END, node->line);
        emit(c, node->data.ret.expr ? OP_RETURN : OP_RETURN_NULL, node->line);
        break;
    }

    case AST_RELATION: {
        /* Function call: f of [a, b] or f of arg */
        ASTNode *fn_node = node->data.relation.left;
        ASTNode *arg_node = node->data.relation.right;

        {
            /* `<predicate> of <ident>` (converged/stable/improving/oscillating/
             * diverging/equilibrium/chaotic): classify the NAMED binding's slot
             * trajectory — not the global last-observed alias the bare predicate
             * reads. Parallels `report of x`; the operand removes the ambiguity. */
            if (fn_node && fn_node->type == AST_PREDICATE &&
                arg_node && arg_node->type == AST_IDENT) {
                uint16_t pkind = EIGS_NARROW(uint16_t, fn_node->data.predicate.kind);
                int pslot = resolve_observer_operand_slot(c, arg_node);
                if (pslot >= 0) {
                    emit_op_u16_u16(c, OP_PREDICATE_SLOT, pkind, EIGS_NARROW(uint16_t, pslot), node->line);
                    break;
                }
                int pnidx = add_string_constant(c, arg_node->data.ident.name);
                emit_op_u16_u16(c, OP_PREDICATE_NAME, pkind, EIGS_NARROW(uint16_t, pnidx), node->line);
                break;
            }
            /* #1102: the parser reserves the report words and validates
             * their identifier operand before any unit reaches compilation.
             * Keep these name/slot emissions and runtime semantics unchanged. */
            if (fn_node && fn_node->type == AST_IDENT &&
                strcmp(fn_node->data.ident.name, "report") == 0 &&
                arg_node && arg_node->type == AST_IDENT) {
                int rslot = resolve_observer_operand_slot(c, arg_node);
                if (rslot >= 0) { emit_op_u16(c, OP_REPORT_SLOT, EIGS_NARROW(uint16_t, rslot), node->line); break; }
                /* Phase-3 B: not a local — report the name's binding via its slot. */
                int rnidx = add_string_constant(c, arg_node->data.ident.name);
                emit_op_u16(c, OP_REPORT_NAME, EIGS_NARROW(uint16_t, rnidx), node->line);
                break;
            }
            if (fn_node && fn_node->type == AST_IDENT &&
                strcmp(fn_node->data.ident.name, "report_value") == 0 &&
                arg_node && arg_node->type == AST_IDENT) {
                /* #294 `report_value of <ident>` — classify the binding's VALUE
                 * trajectory (parallel to report, which classifies entropy). */
                int rslot = resolve_observer_operand_slot(c, arg_node);
                if (rslot >= 0) { emit_op_u16(c, OP_REPORT_VALUE_SLOT, EIGS_NARROW(uint16_t, rslot), node->line); break; }
                int rnidx = add_string_constant(c, arg_node->data.ident.name);
                emit_op_u16(c, OP_REPORT_VALUE_NAME, EIGS_NARROW(uint16_t, rnidx), node->line);
                break;
            }
            if (fn_node && fn_node->type == AST_IDENT &&
                strcmp(fn_node->data.ident.name, "trajectory") == 0 &&
                arg_node && arg_node->type == AST_IDENT) {
                /* #421 `trajectory of <ident>` — snapshot the binding's observer
                 * windows into a dict VALUE that survives a call boundary (the
                 * slot itself is binding-identity). `classify of t` reads it. */
                int tslot = resolve_observer_operand_slot(c, arg_node);
                if (tslot >= 0) { emit_op_u16(c, OP_TRAJECTORY_SLOT, EIGS_NARROW(uint16_t, tslot), node->line); break; }
                int tnidx = add_string_constant(c, arg_node->data.ident.name);
                emit_op_u16(c, OP_TRAJECTORY_NAME, EIGS_NARROW(uint16_t, tnidx), node->line);
                break;
            }
            /* #262 Phase-3 D: `observe of <ident>` reads the binding's slot
             * trajectory, parallel to report — the value path no longer carries
             * observer state on the Value object. Non-ident operands fall
             * through to the builtin_observe call below. */
            if (fn_node && fn_node->type == AST_IDENT &&
                strcmp(fn_node->data.ident.name, "observe") == 0 &&
                arg_node && arg_node->type == AST_IDENT) {
                int oslot = resolve_observer_operand_slot(c, arg_node);
                if (oslot >= 0) { emit_op_u16(c, OP_OBSERVE_VALUE_SLOT, EIGS_NARROW(uint16_t, oslot), node->line); break; }
                int onidx = add_string_constant(c, arg_node->data.ident.name);
                emit_op_u16(c, OP_OBSERVE_VALUE_NAME, EIGS_NARROW(uint16_t, onidx), node->line);
                break;
            }
        }

        /* Optimize: dispatch of [table, key, arg] → OP_DISPATCH.
         * #459 guards, all fail-open to the semantically identical normal
         * call path: (a) the unit statically binds `dispatch` or references
         * `eval` (dispatch_rebound); (b) `dispatch` is already rebound in
         * the compile-time env — a prior REPL line or embed eval (an absent
         * binding stays on the fast path: some embeds run without
         * register_builtins); (c) the parenthesized #355 form is ONE
         * argument, not three (bare-list-only, matching the #405 rule). */
        if (fn_node && fn_node->type == AST_IDENT &&
            strcmp(fn_node->data.ident.name, "dispatch") == 0 &&
            !c->dispatch_rebound &&
            arg_node && arg_node->type == AST_LIST &&
            !arg_node->parenthesized &&
            arg_node->data.list.count == 3) {
            compile_node(c, arg_node->data.list.elems[0]); /* table */
            compile_node(c, arg_node->data.list.elems[1]); /* key */
            compile_node(c, arg_node->data.list.elems[2]); /* arg */
            emit(c, OP_DISPATCH, node->line);
            /* #174: dispatch invokes a callee — same reset as emit_call. */
            c->last_line = -1;
            break;
        }

        compile_node(c, fn_node);

        if (arg_node && arg_node->type == AST_LIST && !arg_node->parenthesized) {
            if (arg_node->data.list.count > UINT16_MAX) {
                compile_error(node->line, "call exceeds 65535 arguments");
                g_parse_errors++;
                break;
            }
            /* #405: a bare literal list after `of` is ALWAYS an argument
             * list, at every count — `f of []` is zero args, `f of [x]`
             * is one arg (x itself, not a 1-element list), `f of [a, b]`
             * is two. #355's parenthesized form `f of ([x])` remains the
             * pass-a-literal-list-whole escape hatch. */
            /* The final argument can itself be a call. Keep pending calls
             * on a work list while emitting operands left to right. Named
             * dispatch retains its own lowering in compile_node. */
            ASTNode **pending = NULL;
            int used = 0, cap = 0;
            for (;;) {
                int n = arg_node->data.list.count;
                for (int i = 0; i + 1 < n; i++)
                    compile_node(c, arg_node->data.list.elems[i]);
                ASTNode *last = n ? arg_node->data.list.elems[n-1] : NULL;
                if (!last || last->type != AST_RELATION ||
                    last->data.relation.left->type != AST_IDENT ||
                    !strcmp(last->data.relation.left->data.ident.name, "dispatch") ||
                    last->data.relation.right->type != AST_LIST ||
                    last->data.relation.right->parenthesized ||
                    last->data.relation.right->data.list.count > UINT16_MAX) {
                    if (last) compile_node(c, last);
                    emit_call(c, EIGS_NARROW(uint16_t, n), node);
                    break;
                }
                if (used == cap) {
                    cap = cap ? cap * 2 : 8;
                    pending = xrealloc_array(pending, cap, sizeof(*pending));
                }
                pending[used++] = node;
                node = last;
                c->chunk->cur_col = node->col;
                emit_line(c, node->line);
                compile_node(c, node->data.relation.left);
                arg_node = node->data.relation.right;
            }
            while (used) {
                node = pending[--used];
                c->chunk->cur_col = node->col;
                emit_call(c, EIGS_NARROW(uint16_t, node->data.relation.right->data.list.count), node);
            }
            free(pending);
        } else {
            /* Single arg */
            compile_node(c, arg_node);
            emit_call(c, 1, node);
        }
        break;
    }

    /* ---- Data structures (Stage 6) ---- */

    case AST_LIST: {
        if (node->data.list.count > 8192) {
            compile_large_literal(c, node);
            break;
        }
        for (int i = 0; i < node->data.list.count; i++)
            compile_node(c, node->data.list.elems[i]);
        emit_list(c, EIGS_NARROW(uint16_t, node->data.list.count), node->line);
        break;
    }

    case AST_DICT: {
        if (node->data.dict.count > 8192) {
            compile_large_literal(c, node);
            break;
        }
        for (int i = 0; i < node->data.dict.count; i++) {
            compile_node(c, node->data.dict.keys[i]);
            compile_node(c, node->data.dict.vals[i]);
        }
        emit_dict(c, EIGS_NARROW(uint16_t, node->data.dict.count), node->line);
        break;
    }

    case AST_INDEX: {
        /* Superinstruction: local[const_int] → OP_LOCAL_IDX_GET */
        if (c->enclosing &&
            node->data.index.target->type == AST_IDENT &&
            node->data.index.index->type == AST_NUM) {
            int iv;
            if (literal_index_u16(node->data.index.index, &iv)) {
                const char *tname = node->data.index.target->data.ident.name;
                uint32_t th = node->data.index.target->name_hash;
                if (th == 0) th = env_hash_name(tname);
                int slot = resolve_local(c, tname, th);
                if (slot >= 0) {
                    emit_op_u16_u16(c, OP_LOCAL_IDX_GET, EIGS_NARROW(uint16_t, slot), EIGS_NARROW(uint16_t, iv), node->line);
                    break;
                }
            }
        }
        compile_node(c, node->data.index.target);
        compile_node(c, node->data.index.index);
        emit(c, OP_INDEX_GET, node->line);
        break;
    }

    case AST_SLICE: {
        compile_node(c, node->data.slice.target);
        if (node->data.slice.start) compile_node(c, node->data.slice.start);
        else                        emit(c, OP_NULL, node->line);
        if (node->data.slice.end)   compile_node(c, node->data.slice.end);
        else                        emit(c, OP_NULL, node->line);
        emit(c, OP_SLICE_GET, node->line);
        break;
    }

    case AST_INDEX_ASSIGN: {
        compile_node(c, node->data.index_assign.target);
        compile_node(c, node->data.index_assign.index);
        if (node->data.index_assign.compound_op[0]) {
            /* Compound: target index → DUP2 → INDEX_GET → expr → BINOP → INDEX_SET */
            emit(c, OP_DUP2, node->line);
            emit(c, OP_INDEX_GET, node->line);
            compile_node(c, node->data.index_assign.expr);
            uint8_t op = binop_to_opcode(node->data.index_assign.compound_op);
            emit(c, op, node->line);
        } else {
            compile_node(c, node->data.index_assign.expr);
        }
        /* The target/index/RHS may each span lines or call a function.  The
         * mutation belongs to the assignment statement's first line, just as
         * a plain binding assignment does (#1382). */
        restamp_line(c, node->line);
        emit(c, OP_INDEX_SET, node->line);
        break;
    }

    case AST_DOT: {
        /* Superinstruction: local[const].field → OP_LOCAL_IDX_DOT_GET */
        if (c->enclosing && node->data.dot.target->type == AST_INDEX) {
            ASTNode *idx_node = node->data.dot.target;
            if (idx_node->data.index.target->type == AST_IDENT &&
                idx_node->data.index.index->type == AST_NUM) {
                int iv;
                if (literal_index_u16(idx_node->data.index.index, &iv)) {
                    const char *tname = idx_node->data.index.target->data.ident.name;
                    uint32_t th = idx_node->data.index.target->name_hash;
                    if (th == 0) th = env_hash_name(tname);
                    int slot = resolve_local(c, tname, th);
                    if (slot >= 0) {
                        int name_idx = add_string_constant(c, node->data.dot.key);
                        emit_op_u16_u16_u16(c, OP_LOCAL_IDX_DOT_GET,
                            EIGS_NARROW(uint16_t, slot), EIGS_NARROW(uint16_t, iv), EIGS_NARROW(uint16_t, name_idx), node->line);
                        break;
                    }
                }
            }
        }
        /* Superinstruction: if target is a local, fuse GET_LOCAL + DOT_GET */
        if (c->enclosing && node->data.dot.target->type == AST_IDENT) {
            const char *tname = node->data.dot.target->data.ident.name;
            uint32_t th = node->data.dot.target->name_hash;
            if (th == 0) th = env_hash_name(tname);
            int slot = resolve_local(c, tname, th);
            if (slot >= 0) {
                int idx = add_string_constant(c, node->data.dot.key);
                emit_op_u16_u16(c, OP_LOCAL_DOT_GET, EIGS_NARROW(uint16_t, slot), EIGS_NARROW(uint16_t, idx), node->line);
                break;
            }
        }
        compile_node(c, node->data.dot.target);
        int idx = add_string_constant(c, node->data.dot.key);
        emit_op_u16(c, OP_DOT_GET, EIGS_NARROW(uint16_t, idx), node->line);
        break;
    }

    case AST_DOT_ASSIGN: {
        /* Compound `target.key op= expr` (#1250): the target is evaluated
         * ONCE and reused for the read and the write, as AST_INDEX_ASSIGN
         * does with OP_DUP2. The fused paths below have side-effect-free
         * targets (a local, or local[const]), so re-reading them is exact. */
        const char *cop = node->data.dot_assign.compound_op;
        /* Superinstruction: local[const].field = expr → OP_LOCAL_IDX_DOT_SET */
        if (c->enclosing && node->data.dot_assign.target->type == AST_INDEX) {
            ASTNode *idx_node = node->data.dot_assign.target;
            if (idx_node->data.index.target->type == AST_IDENT &&
                idx_node->data.index.index->type == AST_NUM) {
                int iv;
                if (literal_index_u16(idx_node->data.index.index, &iv)) {
                    const char *tname = idx_node->data.index.target->data.ident.name;
                    uint32_t th = idx_node->data.index.target->name_hash;
                    if (th == 0) th = env_hash_name(tname);
                    int slot = resolve_local(c, tname, th);
                    if (slot >= 0) {
                        int name_idx = add_string_constant(c, node->data.dot_assign.key);
                        if (cop[0])
                            emit_op_u16_u16_u16(c, OP_LOCAL_IDX_DOT_GET,
                                EIGS_NARROW(uint16_t, slot), EIGS_NARROW(uint16_t, iv), EIGS_NARROW(uint16_t, name_idx), node->line);
                        compile_node(c, node->data.dot_assign.expr);
                        if (cop[0]) emit(c, binop_to_opcode(cop), node->line);
                        restamp_line(c, node->line);
                        emit_op_u16_u16_u16(c, OP_LOCAL_IDX_DOT_SET,
                            EIGS_NARROW(uint16_t, slot), EIGS_NARROW(uint16_t, iv), EIGS_NARROW(uint16_t, name_idx), node->line);
                        break;
                    }
                }
            }
        }
        /* Superinstruction: if target is a local, fuse GET_LOCAL + DOT_SET */
        if (c->enclosing && node->data.dot_assign.target->type == AST_IDENT) {
            const char *tname = node->data.dot_assign.target->data.ident.name;
            uint32_t th = node->data.dot_assign.target->name_hash;
            if (th == 0) th = env_hash_name(tname);
            int slot = resolve_local(c, tname, th);
            if (slot >= 0) {
                int idx = add_string_constant(c, node->data.dot_assign.key);
                if (cop[0])
                    emit_op_u16_u16(c, OP_LOCAL_DOT_GET, EIGS_NARROW(uint16_t, slot), EIGS_NARROW(uint16_t, idx), node->line);
                compile_node(c, node->data.dot_assign.expr);
                if (cop[0]) emit(c, binop_to_opcode(cop), node->line);
                restamp_line(c, node->line);
                emit_op_u16_u16(c, OP_LOCAL_DOT_SET, EIGS_NARROW(uint16_t, slot), EIGS_NARROW(uint16_t, idx), node->line);
                break;
            }
        }
        compile_node(c, node->data.dot_assign.target);
        int idx = add_string_constant(c, node->data.dot_assign.key);
        if (cop[0]) {
            /* target → DUP → DOT_GET → expr → BINOP → DOT_SET */
            emit(c, OP_DUP, node->line);
            emit_op_u16(c, OP_DOT_GET, EIGS_NARROW(uint16_t, idx), node->line);
            compile_node(c, node->data.dot_assign.expr);
            emit(c, binop_to_opcode(cop), node->line);
        } else {
            compile_node(c, node->data.dot_assign.expr);
        }
        restamp_line(c, node->line);
        emit_op_u16(c, OP_DOT_SET, EIGS_NARROW(uint16_t, idx), node->line);
        break;
    }

    case AST_LISTCOMP: {
        emit(c, OP_LISTCOMP_BEGIN, node->line);
        compile_node(c, node->data.listcomp.iter);
        emit(c, OP_ITER_SETUP, node->line);
        /* The iterable belongs to the enclosing scope; the binder, filter,
         * and body belong to one comprehension-local lexical scope. */
        emit(c, OP_LOOP_ENV_FRESH, node->line);
        c->lexical_depth++;
        lexical_push(c, node->data.listcomp.var);

        int loop_start = capture_loop_start(c);
        /* #1381: the comprehension variable is filed under the
         * comprehension's first line. #1417: establish that line before
         * the fallible iterator read, including every back-edge entry. */
        restamp_line(c, node->line);
        int exit_jump = emit_jump(c, OP_ITER_NEXT, node->line);

        /* Bind loop var via Env */
        {
            int var_idx = add_string_constant(c, node->data.listcomp.var);
            emit_op_u16(c, OP_SET_NAME_LOCAL, EIGS_NARROW(uint16_t, var_idx), node->line);
            emit(c, OP_POP, node->line);
        }

        /* Optional filter */
        int filter_jump = -1;
        int depth_before_filter = c->stack_depth;
        if (node->data.listcomp.filter) {
            compile_node(c, node->data.listcomp.filter);
            filter_jump = emit_jump(c, OP_JUMP_IF_FALSE, node->line);
            /* JUMP_IF_FALSE popped the condition */
        }

        /* Expression to collect */
        compile_node(c, node->data.listcomp.expr);
        emit(c, OP_LISTCOMP_APPEND, node->line);

        if (filter_jump >= 0) {
            int skip = emit_jump(c, OP_JUMP, node->line);
            /* False path: JUMP_IF_FALSE already popped condition */
            patch_jump(c, filter_jump);
            c->stack_depth = depth_before_filter;
            patch_jump(c, skip);
        }

        c->stack_depth = depth_before_filter;
        emit_loop(c, loop_start, node->line);

        patch_jump(c, exit_jump);
        emit(c, OP_POP, node->line); /* pop iterator state */
        emit(c, OP_LOOP_ENV_END, node->line);
        c->lex_count--;
        c->lexical_depth--;
        /* listcomp accumulator is now TOS */
        break;
    }

    /* ---- Error handling / observer (Stage 7) ---- */

    case AST_TRY: {
        /* The VM's per-frame handler stack is a fixed MAX_TRY_HANDLERS array.
         * Past it, TRY_BEGIN used to register nothing while its TRY_END still
         * popped — silently mis-pairing every handler from there out, so a
         * raise took the WRONG catch with no diagnostic (#726). Reject at
         * compile time instead, the way `break` outside a loop is (#337). */
        if (c->try_depth >= MAX_TRY_HANDLERS) {
            if (!g_json_diagnostics)
                EIGS_DIAG("Compile error line %d: 'try' nested more than %d "
                                "deep (handler stack limit)\n",
                        node->line, MAX_TRY_HANDLERS);
            eigs_record_first_error(node->line, "'try' nested too deep");
            g_parse_errors++;
            emit(c, OP_NULL, node->line);
            break;
        }
        int catch_jump = emit_jump(c, OP_TRY_BEGIN, node->line);
        c->try_depth++;
        compile_block(c, node->data.trycatch.try_body, node->data.trycatch.try_count);
        c->try_depth--;
        emit(c, OP_TRY_END, node->line);
        int end_jump = emit_jump(c, OP_JUMP, node->line);

        patch_jump(c, catch_jump);
        /* Error message string is on stack, pushed by VM error handler */
        /* A catch binder is local to its handler, just like a comprehension
         * binder. TRY unwinding restores this parent on a handler error. */
        emit(c, OP_LOOP_ENV_FRESH, node->line);
        c->lexical_depth++;
        if (node->data.trycatch.err_name) {
            /* #1381: the catch binding is filed under the `catch` line, not
             * the faulting line inside the try body. */
            restamp_line(c, node->data.trycatch.catch_line ? node->data.trycatch.catch_line
                                                          : node->line);
            int idx = add_string_constant(c, node->data.trycatch.err_name);
            emit_op_u16(c, OP_SET_NAME_LOCAL, EIGS_NARROW(uint16_t, idx), node->line);
            emit(c, OP_POP, node->line);
            lexical_push(c, node->data.trycatch.err_name);
        }
        compile_block(c, node->data.trycatch.catch_body, node->data.trycatch.catch_count);
        if (node->data.trycatch.err_name) c->lex_count--;
        c->lexical_depth--;
        emit(c, OP_LOOP_ENV_END, node->line);
        patch_jump(c, end_jump);
        break;
    }

    case AST_INTERROGATE: {
        int kind = node->data.interrogate.kind;
        ASTNode *expr = node->data.interrogate.expr;
        ASTNode *at_expr = node->data.interrogate.at_expr;

        /* `prev of x` and every `at <line>` form answer from the
         * per-assign history — enable recording. #827: arm only the NAME
         * this query can reach. Both history-reading forms compile to a
         * NAMED opcode carrying a compile-time identifier, so the reachable
         * set is exact; a non-ident operand never reads the history at all
         * (bare OP_INTERROGATE) but arms the wildcard anyway — widening is
         * the safe direction. */
        ASTNode *when_expr = node->data.interrogate.when_expr;

        if (kind == 6 || at_expr || when_expr) {
            if (expr && expr->type == AST_IDENT)
                trace_arm_history_name(expr->data.ident.name);
            else
                trace_arm_history_all();
        }

        /* #868: `when <N>` addresses an occurrence, which needs the ring.
         * Armed per-name and only here — see trace.h on why this tier has no
         * wildcard. A non-name operand has no binding and therefore no
         * occurrence sequence, so it is an error rather than a silently
         * dropped qualifier. */
        if (when_expr) {
            if (expr && expr->type == AST_IDENT) {
                trace_arm_occurrences_name(expr->data.ident.name);
            } else {
                compile_error(node->line, "'when <n>' requires a variable name");
                g_parse_errors++;
            }
        }

        if (when_expr && expr && expr->type == AST_IDENT) {
            /* `<kw> is x when <expr>` — push the ordinal, emit the WHEN op.
             * Same shape as the AT form below: the operand's value is never
             * needed, only its compile-time name. */
            if (kind >= 3 && kind <= 5)
                trace_arm_observer_history();   /* enable observer-state capture */
            compile_node(c, when_expr);
            int name_idx = add_string_constant(c, expr->data.ident.name);
            emit_op_u16_u16(c, OP_INTERROGATE_NAMED_WHEN,
                            EIGS_NARROW(uint16_t, kind), EIGS_NARROW(uint16_t, name_idx), node->line);
            break;
        }

        if (at_expr && expr && expr->type == AST_IDENT) {
            /* `<kw> is x at <expr>` — operand value is not needed; only
             * the name (compile-time known). Push line, emit AT op. */
            if (kind >= 3 && kind <= 5)
                trace_arm_observer_history();   /* enable observer-state capture */
            compile_node(c, at_expr);
            int name_idx = add_string_constant(c, expr->data.ident.name);
            emit_op_u16_u16(c, OP_INTERROGATE_NAMED_AT,
                            EIGS_NARROW(uint16_t, kind), EIGS_NARROW(uint16_t, name_idx), node->line);
            break;
        }

        compile_node(c, expr);
        /* #262 Phase-3 A: where/why/how (3/4/5) on a bare ident also go named,
         * so they read the binding's slot — but only under the compile-time
         * flag, so flag-off bytecode is byte-identical. */
        int named_obs = 0;
        if (kind >= 3 && kind <= 5 && expr->type == AST_IDENT) {
            named_obs = 1;
        }
        if (((kind == 1 || kind == 2 || kind == 6) || named_obs) && expr->type == AST_IDENT) {
            /* who/when/prev (always) + where/why/how (flagged) with known
             * binding name: emit name index */
            int name_idx = add_string_constant(c, expr->data.ident.name);
            emit_op_u16_u16(c, OP_INTERROGATE_NAMED, EIGS_NARROW(uint16_t, kind), EIGS_NARROW(uint16_t, name_idx), node->line);
        } else {
            emit_op_u16(c, OP_INTERROGATE, EIGS_NARROW(uint16_t, kind), node->line);
        }
        break;
    }

    case AST_PREDICATE: {
        emit_op_u16(c, OP_PREDICATE, EIGS_NARROW(uint16_t, node->data.predicate.kind), node->line);
        break;
    }

    case AST_UNOBSERVED: {
        /* Module-level slot promotion (Part B): if we're at module scope and
         * the optimization is enabled, find names assigned inside this block
         * that never escape it, and promote them to frame slots. */
        if (g_compile_module_slots && !c->enclosing && c->root_ast) {
            int can_call = 0;
            NameSet assigned = {0};
            NameSet outside  = {0};
            NameSet captured_here = {0};
            NameSet interrogated_here = {0};
            NameSet by_name = {0};   /* #1883 */

            for (int i = 0; i < node->data.block.count; i++) {
                collect_module_names_walk(node->data.block.stmts[i], &assigned);
                if (ast_can_call(node->data.block.stmts[i])) can_call = 1;
            }
            collect_referenced_names_skip(c->root_ast, node, &outside);
            for (int i = 0; i < node->data.block.count; i++) {
                scan_for_captures(node->data.block.stmts[i], &captured_here);
                scan_for_interrogated(node->data.block.stmts[i], &interrogated_here);
            }
            /* The whole unit's module scope, not only this block: a binder
             * outside it (an import, a `loop while`, a comprehension whose
             * expression never reads its binder) writes the same module
             * binding, and is no reference `outside` records. */
            scan_for_env_bound(c->root_ast, &by_name, NULL);

            for (int i = 0; i < assigned.count; i++) {
                const char *nm = assigned.names[i];
                if (can_call) continue; /* #1902: a callee can access any name dynamically */
                if (name_set_has(&outside, nm)) continue;
                if (name_set_has(&captured_here, nm)) continue;
                if (name_set_has(&interrogated_here, nm)) continue;
                if (name_set_has(&by_name, nm)) continue;   /* #1883: written by name */
                if (name_set_has(&c->module_slot_names, nm)) continue; /* already promoted */
                uint32_t h = env_hash_name(nm);
                if (c->env && env_get_hashed(c->env, nm, h)) continue;
                if (resolve_local(c, nm, h) >= 0) continue;
                int slot = add_local(c, nm, h);
                if (slot >= 0) name_set_add(&c->module_slot_names, nm);
            }

            name_set_free(&assigned);
            name_set_free(&outside);
            name_set_free(&captured_here);
            name_set_free(&interrogated_here);
            name_set_free(&by_name);
        }
        emit(c, OP_UNOBSERVED_BEGIN, node->line);
        c->unobs_depth++;                                     /* #871 */
        /* Unobserved block body is stored as block.stmts */
        compile_block(c, node->data.block.stmts, node->data.block.count);
        c->unobs_depth--;
        emit(c, OP_UNOBSERVED_END, node->line);
        break;
    }

    case AST_MATCH: {
        compile_node(c, node->data.match.expr);
        int end_jumps[256];
        int end_count = 0;

        for (int i = 0; i < node->data.match.case_count; i++) {
            ASTNode *pattern = node->data.match.patterns[i];
            if (pattern == NULL) {
                /* Wildcard — always matches */
                emit(c, OP_POP, node->line); /* discard match expr */
                compile_block(c, node->data.match.bodies[i], node->data.match.body_counts[i]);
                if (end_count < 256)
                    end_jumps[end_count++] = emit_jump(c, OP_JUMP, node->line);
                break;
            }
            emit(c, OP_DUP, node->line);
            compile_node(c, pattern);
            emit(c, OP_EQ, node->line);
            int next_case = emit_jump(c, OP_JUMP_IF_FALSE, node->line);
            /* JUMP_IF_FALSE popped the comparison result. Match expr dup is still on stack. */
            emit(c, OP_POP, node->line); /* pop match expr dup */
            compile_block(c, node->data.match.bodies[i], node->data.match.body_counts[i]);
            if (end_count < 256)
                end_jumps[end_count++] = emit_jump(c, OP_JUMP, node->line);
            patch_jump(c, next_case);
            /* JUMP_IF_FALSE already popped comparison result. DUP'd match expr still on stack for next case. */
        }
        /* No match — pop expr, push null */
        emit(c, OP_POP, node->line);
        emit(c, OP_NULL, node->line);

        for (int i = 0; i < end_count; i++)
            patch_jump(c, end_jumps[i]);
        break;
    }

    /* ---- Module system (Stage 8) ---- */

    case AST_IMPORT: {
        int idx = add_string_constant(c, node->data.import.module_name);
        emit_op_u16(c, OP_IMPORT, EIGS_NARROW(uint16_t, idx), node->line);
        /* #1381: the module's own code ran in between and left the stamp on
         * its last line; file the binding under the `import` line. */
        c->last_line = -1;
        emit_line(c, node->line);
        /* Bind the result dict to the module name */
        emit_op_u16(c, OP_SET_NAME_LOCAL, EIGS_NARROW(uint16_t, idx), node->line);
        break;
    }

    /* No `default:` on purpose: every ASTType is handled above, so the arm
     * could only ever run for an out-of-range value, while its presence
     * disabled -Wswitch for the main compile dispatch — the one switch where
     * a silently uncompiled new node type is most expensive. */
    }
}

/* #869: a statement whose value is about to be thrown away. For an
 * interrogative that is always a mistake — `what is 42` reads as an
 * assignment, parses as a question about the literal 42, and had NO effect at
 * all: the program ran to completion, rc=0, with no diagnostic on stderr.
 * Only lint caught it. Every neighbouring mistake in the language is loud (an
 * unresolved name is fatal, `break` outside a loop is a compile error), so
 * this was the odd one out.
 *
 * The DISCARD is the signal, which is why the check lives here and not in the
 * parser: the REPL and `eval` compile a unit whose LAST statement is the
 * result, so `what is x` typed at the REPL still answers, and only a value
 * nobody can read is refused. (A discarded interrogative as a unit's final
 * statement is therefore not caught here — lint's W019 still flags it.)
 *
 * Called from both statement loops: AST_PROGRAM (a script's or REPL line's top
 * level) and compile_block (every nested body). */
static void check_discarded_interrogative(ASTNode *stmt) {
    if (!stmt || stmt->type != AST_INTERROGATE) return;
    int k = stmt->data.interrogate.kind;
    if (k < 0 || k > 5) return;          /* `prev of x` — lint W019 covers it */
    char msg[256];
    snprintf(msg, sizeof(msg),
        "'%s is ...' is an interrogative, not an assignment — question words "
        "cannot be assigned with 'is', and this statement's result is discarded",
        eigs_interrogative_word(k));
    compile_error(stmt->line, msg);
    g_parse_errors++;
}

static void compile_block(Compiler *c, ASTNode **stmts, int count) {
    if (count == 0) {
        emit(c, OP_NULL, 0);
        return;
    }
    for (int i = 0; i < count; i++) {
        int depth_before = c->stack_depth;
        compile_node(c, stmts[i]);
        int depth_after = c->stack_depth;
        if (depth_after != depth_before + 1) {
            EIGS_DIAG("[compiler] stmt %d/%d at line %d: expected stack +1, got %+d (depth %d->%d)\n",
                    i + 1, count, stmts[i]->line,
                    depth_after - depth_before, depth_before, depth_after);
        }
        /* A heap-cap stop (or the sandbox allowance) ends the block after a
         * complete statement, which leaves the block's one value. */
        if (eigs_compile_exhausted()) break;
        if (i + 1 < count) {
            check_discarded_interrogative(stmts[i]);
            emit(c, OP_POP, stmts[i]->line);
        }
    }
}

/* ---- Public API ---- */

/* #915: scan literal loads before the parent's first assignment. A
 * module discovered only at runtime could otherwise enable the observer
 * too late to recover that assignment. The scan reads source bytes without
 * invoking the front end, so it emits no speculative diagnostics. Unknown
 * targets and resource limits conservatively enable the observer. */
enum { OBS_GATE_MAX_LOADS = 64, OBS_GATE_MAX_DEPTH = 8 };
/* Ceiling on a SPECULATIVELY read module. This pass reads on behalf of code that
 * may never run, so an unbounded read is unbounded cost for no benefit. 8 MiB is
 * far above any real .eigs module; over it the pass declines and the gate stays
 * conservatively open. */
#define OBS_GATE_MAX_MODULE_BYTES (8L * 1024 * 1024)
/* Cumulative per-thread ceiling on bytes this pass may read SPECULATIVELY, on
 * behalf of code the program may never run. Once spent the pass declines and
 * the gate stays conservatively open, so the cost of a hostile or merely huge
 * module tree is bounded. The measurements below informed the original
 * eager compiler budget, before #1031 replaced it with a source scan.
 *
 * PICKED AGAINST A POPULATION, not chosen round. Transitive literal-load
 * closures of all 86 multi-unit trees across the 13 ecosystem repos: the
 * largest is EigenScript/lib/ui.eigs at 287 KiB (19 units), then
 * DeslanStudio/src/client/studio 252, Tidepool 201, EigenMiniSat 179 — a tight
 * band, and NOTHING above 1 MiB. The first value tried here was 256 KiB, which
 * lands INSIDE that band: it bit ui.eigs by 12% (so the repo's own largest tree
 * paid a quarter-megabyte of speculative compiling AND lost the gate) and
 * cleared studio.eigs by under 2%. This clears the whole measured population
 * 3.5x over and still stops the pathological case at ~7% of its work.
 *
 * The floor is asserted, not just documented: suite [99u] requires lib/ui.eigs
 * to still gate CLOSED, so a tree growing past this budget fails a check and
 * forces a deliberate re-pick instead of silently losing the win. That check
 * covers this repo only — the consumer trees above are why the headroom is
 * 3.5x rather than the 1.8x that would suffice for lib/ alone. */
#define OBS_GATE_SPECULATIVE_BUDGET (1024L * 1024)

/* The resolution buffer is reused for the next load. Only a statistics
 * run needs to retain the name of each file that did the loading. */
typedef struct {
    char *file;
    int line;
} ObsLoadSite;

typedef struct {
    char **paths;
    char **bases;              /* directory of the file containing each load */
    unsigned char *kinds;      /* #1046: 1 = `import NAME`, 0 = literal load_file */
    const char *base;          /* borrowed while collecting one file */
    const char *file;
    ObsLoadSite *sites;        /* NULL with statistics off */
    char *overflow_path;
    const char *cause;         /* static spelling, never points into a temporary expression */
    int cause_line;
    int count, cap, overflow;
    int import_seen;           /* any import noted, even past the cap */
    NameSet *demand;           /* collect named reads, stop on wildcard */
} ObsLoadList;

static void obs_gate_note_load(const char *path, int is_import, int line, void *ud) {
    /* Collect into a bounded, owned list; resolving here would re-enter the
     * compiler while chunk_scan_static_loads is still walking the chunk. */
    ObsLoadList *L = ud;
    if (is_import) L->import_seen = 1;
    if (L->count >= L->cap) {
        if (!L->overflow && L->sites) {
            L->overflow_path = xstrdup(path);
            L->cause_line = line;
        }
        L->overflow = 1;
        return;
    }
    if (L->sites) {
        L->sites[L->count].file = xstrdup(L->file);
        L->sites[L->count].line = line;
    }
    if (L->bases) L->bases[L->count] = xstrdup(L->base);
    if (L->kinds) L->kinds[L->count] = EIGS_NARROW(unsigned char, is_import != 0);
    L->paths[L->count++] = xstrdup(path);
}

/* Memo of resolved paths this top-level compile has already scanned.
 *
 * Without it the eager pass is EXPONENTIAL in a module DAG, not linear: it walks
 * the load graph as a TREE, so a diamond revisits the shared leaf once per
 * distinct path to it. Measured with the old eager compiler on an 8-file DAG
 * (7 levels, fanout 4, all observer-free): 131,072 re-compiles of one 12-byte
 * leaf, 313,122 file opens, 145,636 fd-2 mute cycles, and 8.5 s wall against
 * 1.2 s for the same program with the gate off — a 7x REGRESSION delivered by a
 * feature whose entire purpose is speed. The runtime path has eigs_loading_enter
 * (#496) as its memo; the eager path had only the depth cap, which bounds depth
 * and not breadth.
 *
 * Thread-local, and it persists for the LIFE OF THE THREAD rather than for one
 * top-level compile. Clearing per-compile still left the pass re-resolving every
 * module on every runtime `load_file` — measured on the DAG above at 38,228 leaf
 * opens against the program's own 16,384, i.e. the pass roughly DOUBLED the file
 * I/O of module-heavy code. `load_file` has no module cache by design (#496: "it
 * re-executes every call"), so without a persistent memo the eager pass inherits
 * that multiplier.
 *
 * Staleness is not a soundness question here: skipping a re-scan can only make
 * the eager pass MISS a module that has since become observing, and that is
 * exactly the condition builtin_load_file raises on (the bit flipping 0 -> 1 at
 * the load). The memo can make the gate conservative-late, never silently wrong.
 * Released by eigs_obs_memo_release() at thread detach.
 *
 * FILE IDENTITY (st_dev, st_ino), NOT PATH SPELLING. resolve_eigenscript_file
 * does not canonicalize — try_resolve_path is access(2) plus a copy — so a
 * string key gave one file N entries for N spellings, and the pass then read,
 * compiled and CHARGED it N times. Executed on one 55,180-byte module written
 * four natural ways (relative, absolute, through a symlink, and `./`-prefixed):
 * 4 speculative opens where the oracle is 1; with enough distinct spellings the
 * budget is spent on referenced rather than unique bytes and the gate flips
 * open (24 spellings of that one file: 19 speculative opens, gate `observed`).
 * That is the same double-charge defect fixed one commit earlier, re-entering
 * through the KEY instead of the ORDERING — and no existing check saw it,
 * because check 31's diamond writes the identical literal in every parent.
 *
 * The inode pair identifies the source bytes, including hard links. Since
 * #1056 the key ALSO includes the containing directory's identity: hard links
 * in different directories can reach different children, while symlink and
 * ./ aliases of the same file still share its canonical directory. The
 * current cost includes a file stat and a directory stat PER REFERENCE, memo
 * hits included; the old string key stat'd only on misses. This trades extra
 * metadata queries on repeated references for correct identity. That is
 * the deliberate price of keying on identity: the stat is what YIELDS the key,
 * it is microseconds against a read+compile, and unlike the read it charges
 * nothing against the budget. A stat FAILURE on a later reference of an
 * already-scanned file now takes the conservative reject path rather than the
 * memo hit, which is also the direction we want. */
/* #1056: hard links share bytes but can resolve different relative children.
 * Keep alias deduplication within a canonical containing directory; include
 * that directory's identity when memoizing a transitive scan. */
typedef struct { dev_t dev, dir_dev; ino_t ino, dir_ino; } ObsMemoKey;
static __thread ObsMemoKey *g_obs_memo = NULL;
static __thread int g_obs_memo_n = 0, g_obs_memo_cap = 0;
static __thread long g_obs_spec_bytes = 0;   /* see OBS_GATE_SPECULATIVE_BUDGET */

static int obs_memo_seen(dev_t dev, ino_t ino, dev_t dir_dev, ino_t dir_ino) {
    for (int i = 0; i < g_obs_memo_n; i++)
        if (g_obs_memo[i].dev == dev && g_obs_memo[i].ino == ino &&
            g_obs_memo[i].dir_dev == dir_dev && g_obs_memo[i].dir_ino == dir_ino) return 1;
    return 0;
}
static void obs_memo_add(dev_t dev, ino_t ino, dev_t dir_dev, ino_t dir_ino) {
    if (g_obs_memo_n == g_obs_memo_cap) {
        int nc = g_obs_memo_cap ? g_obs_memo_cap * 2 : 16;
        ObsMemoKey *np = realloc(g_obs_memo, EIGS_NARROW(size_t, nc) * sizeof(ObsMemoKey));
        if (!np) return;                 /* out of memory: lose the memo, not correctness */
        g_obs_memo = np; g_obs_memo_cap = nc;
    }
    g_obs_memo[g_obs_memo_n].dev = dev;
    g_obs_memo[g_obs_memo_n].ino = ino;
    g_obs_memo[g_obs_memo_n].dir_dev = dir_dev;
    g_obs_memo[g_obs_memo_n].dir_ino = dir_ino;
    g_obs_memo_n++;
}
void eigs_obs_memo_release(void);
static void obs_memo_clear(void) {
    free(g_obs_memo);                    /* keys are values now, nothing per-entry to free */
    g_obs_memo = NULL; g_obs_memo_n = 0; g_obs_memo_cap = 0;
}
void eigs_obs_memo_release(void) { obs_memo_clear(); g_obs_spec_bytes = 0; }

/* #1031: the eager pass answered "does this literally-loaded module read the
 * observer?" by tokenize + parse + compile_ast + chunk_reads_observer, then
 * chunk_free -- and builtin_load_file compiled the same file again (load_file
 * has no module cache by design, #496). Every literal module was compiled
 * twice at startup: `load_file of "lib/ui.eigs"` 0.11 s vs 0.06 s for the
 * computed spelling that skips the pass. The compiled chunk cannot be handed
 * to load_file (compile_ast numbers module slots from the env it is given,
 * and the scan env is not load_file's), so the pass answers from the AST
 * alone. Two rules, each the AST form of the chunk rule it replaces:
 *   reader  -- chunk_reads_observer: an interrogative, a predicate, or an
 *              observer builtin's name used AS A NAME (an AST_IDENT --
 *              OBS_BUILTINS in chunk.c, mirrored here by name; a string
 *              literal spelling one is AST_STR and never arms, #1046); a loop
 *              whose condition reads a predicate is covered by the predicate
 *              node.
 *   loads   -- chunk_scan_static_loads: `load_file` may appear ONLY as the
 *              callee of a call (an AST_RELATION node -- the parser's spelling
 *              of `f of arg`) whose argument is a string literal (or
 *              an unparenthesised one-element list holding one); that path is
 *              appended to the load list. Any other occurrence of the name
 *              makes the unit opaque, exactly as the chunk scan does. An
 *              `import NAME` (AST_IMPORT) is appended as an import-kind entry
 *              (#1046) -- its target is a bare name, literal by construction.
 * Both are conservative in the safe direction: a stray name arms the gate
 * (observed, slower), never the reverse. Returns 1 when the module must arm. */
static int obs_ast_name_is_observer_builtin(const char *nm) {
    /* Mirrors OBS_BUILTINS in chunk.c, name for name. `report` / `report_value`
     * are load-bearing HERE even though they are reserved forms (#1102): the
     * parser spells `report of x` as an AST_RELATION whose callee is the
     * IDENT "report" (compile_node then emits OP_REPORT_NAME), so this list is
     * how the AST scan sees an interrogation. Executed: with the two names
     * dropped, a host importing a module whose only read was `report of x`
     * compiled `unobserved` and the import-time guard had to raise. */
    static const char *OBS_NAMES[] = {
        "observe", "report", "report_value", "trajectory", "classify",
        "state_at", "get_observer_thresholds", "eval", "record_history", NULL };
    for (int i = 0; OBS_NAMES[i]; i++) if (*nm == *OBS_NAMES[i] && strcmp(nm, OBS_NAMES[i]) == 0) return 1;
    return 0;
}

/* #1873: Cheap answer for a speculatively-read module.  The host unit has
 * already been compiled, but a literal target may sit in an uncalled function;
 * parsing that target (and every target below it) made optional modules charge
 * their full parser cost at import.  Tokens are sufficient for the deliberately
 * conservative question asked here: reserved observer forms and value-callable
 * readers have fixed word spellings, and a nested literal load/import can be
 * collected without building an AST.
 *
 * False positives merely leave recording enabled.  Anything whose load shape
 * is not exactly provable from tokens therefore returns opaque (1).  String
 * tokens are data and are never searched for reader names. */
static const char *obs_word_is_reader(const char *s, size_t n) {
    static const char *names[] = {
        "converged", "stable", "improving", "oscillating", "diverging", "equilibrium", "chaotic",
        "observe", "report", "report_value", "trajectory", "classify",
        "state_at", "get_observer_thresholds", "eval", "record_history", NULL
    };
    for (int i = 0; names[i]; i++)
        if (strlen(names[i]) == n && memcmp(s, names[i], n) == 0) return names[i];
    return NULL;
}

static const char *obs_word_is_interrogative(const char *s, size_t n) {
    static const char *names[] = { "what", "who", "when", "where", "why", "how", NULL };
    for (int i = 0; names[i]; i++)
        if (strlen(names[i]) == n && memcmp(s, names[i], n) == 0) return names[i];
    return NULL;
}

static const char *obs_skip_space(const char *p);
static const char *obs_skip_trivia(const char *p) {
    /* The lexer drops a comment and its newline inside parentheses, so
     * `prev # note` + newline + `of x` is still `prev of x`: skip comments
     * as well as whitespace before the next word (codex review on #2130). */
    for (;;) {
        p = obs_skip_space(p);
        if (*p != '#') break;
        while (*p && *p != '\n') p++;
    }
    return p;
}

static int obs_next_word_is(const char *p, const char *word) {
    p = obs_skip_trivia(p);
    size_t n = strlen(word);
    return strncmp(p, word, n) == 0 &&
           !(isalnum(eigs_char_byte(p[n])) || p[n] == '_');
}

static const char *obs_skip_space(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

/* #3336: a plain define signature binds its parameters to local slots.
 * Remember only reader names, using the static strings from obs_word_is_reader.
 * A default is executable code: leave the whole signature to the regular
 * scan if it contains anything beyond a list of names. */
typedef struct {
    const char *names[MAX_PARAMS];
    int count, indent;
} ObsParams;

static const char *obs_plain_params(const char *p, ObsParams *params) {
    const char *q = obs_skip_space(p);
    if (!isalpha(eigs_char_byte(*q)) && *q != '_') return p;
    while (isalnum(eigs_char_byte(*q)) || *q == '_') q++;
    q = obs_skip_space(q);
    if (*q != '(') return p;
    q = obs_skip_trivia(q + 1);
    int count = 0;
    while (*q != ')') {
        if (!isalpha(eigs_char_byte(*q)) && *q != '_') return p;
        const char *name = q++;
        while (isalnum(eigs_char_byte(*q)) || *q == '_') q++;
        const char *reader = obs_word_is_reader(name, EIGS_NARROW(size_t, q - name));
        if (reader) {
            if (count == MAX_PARAMS) return p;
            params->names[count++] = reader;
        }
        q = obs_skip_trivia(q);
        if (*q == ')') break;
        if (*q != ',') return p;
        q = obs_skip_trivia(q + 1);
    }
    params->count = count;
    return q + 1;
}

static int obs_param_read(const ObsParams *params, const char *reader) {
    /* These two can lower directly to observer opcodes even when a
     * parameter has that name (including a pipe or parenthesized call). */
    if (!strcmp(reader, "observe") || !strcmp(reader, "trajectory")) return 0;
    for (int i = 0; i < params->count; i++)
        if (params->names[i] == reader) return 1;
    return 0;
}

/* `of` consumes one unary-or-tighter RHS (parse_relation), so postfix syntax
 * belongs to that argument while infix syntax resumes outside the call.  A
 * literal is therefore complete only at a statement boundary or when an
 * enclosing expression supplies its delimiter; every other continuation is
 * opaque, just like chunk_scan_static_loads' non-exact bytecode shape. */
static int obs_literal_argument_ends(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    return *p == '\0' || *p == '\n' || *p == '#' ||
           *p == ')' || *p == ']' || *p == '}' || *p == ',';
}

static char *obs_copy_word(const char *s, size_t n) {
    char *copy = xmalloc(n + 1);
    memcpy(copy, s, n);
    copy[n] = '\0';
    return copy;
}

/* Count newlines only for statistics and only up to a load, interpolation
 * or reader. Each invocation walks forward in its own buffer. */
typedef struct { const char *at; int line; } ObsCursor;
static int obs_source_line(ObsLoadList *L, ObsCursor *pos, const char *to) {
    if (!L->sites) return 0;
    while (pos->at < to) {
        if (*pos->at == '\n') pos->line++;
        pos->at++;
    }
    return pos->line;
}

static int obs_source_cause(ObsLoadList *L, const char *why, int line) {
    if (!L->overflow) {
        L->cause = why;
        L->cause_line = line;
    }
    return 1;
}

static int obs_source_scan(const char *source, ObsLoadList *L, int first_line,
                           const ObsParams *outer);

/* Scan only f-string interpolations. The real lexer's one boundary predicate
 * decides where each code segment ends; literal segments remain data. */
static int obs_scan_fstring(const char **pp, ObsLoadList *L, ObsCursor *pos,
                            const ObsParams *params) {
    const char *p = *pp + 2;
    int start_line = obs_source_line(L, pos, *pp);
    while (*p && *p != '"') {
        if (*p == '\\') { p = fstr_skip_escape(p); continue; }
        if (*p != '{') { p++; continue; }
        int too_deep = 0;
        const char *end = fstr_interp_end(p + 1, 0, &too_deep);
        if (too_deep || *end != '}')
            return obs_source_cause(L, "unreadable interpolation", obs_source_line(L, pos, p));
        char *expr = obs_copy_word(p + 1, EIGS_NARROW(size_t, (end - (p + 1))));
        int opaque = obs_source_scan(expr, L, obs_source_line(L, pos, p + 1), params);
        free(expr);
        if (opaque) return 1;
        p = end + 1;
    }
    if (*p != '"')
        return obs_source_cause(L, "unterminated f-string", start_line);
    *pp = p + 1;
    return 0;
}

/* This byte class replaces strcspn: freestanding's libc contract deliberately
 * does not include it. Designated entries keep the population reviewable. */
static const unsigned char OBS_SCAN_BYTE[256] = {
    ['.'] = 1, ['\n'] = 1, ['='] = 1,
    ['('] = 1, ['['] = 1, ['{'] = 1, [')'] = 1, [']'] = 1, ['}'] = 1,
    ['#'] = 1, ['"'] = 1, ['f'] = 1, ['_'] = 1,
    ['a'] = 1, ['b'] = 1, ['c'] = 1, ['d'] = 1, ['e'] = 1,
    ['g'] = 1, ['h'] = 1, ['i'] = 1, ['j'] = 1, ['k'] = 1,
    ['l'] = 1, ['m'] = 1, ['n'] = 1, ['o'] = 1, ['p'] = 1,
    ['q'] = 1, ['r'] = 1, ['s'] = 1, ['t'] = 1, ['u'] = 1,
    ['v'] = 1, ['w'] = 1, ['x'] = 1, ['y'] = 1, ['z'] = 1,
    ['A'] = 1, ['B'] = 1, ['C'] = 1, ['D'] = 1, ['E'] = 1,
    ['F'] = 1, ['G'] = 1, ['H'] = 1, ['I'] = 1, ['J'] = 1,
    ['K'] = 1, ['L'] = 1, ['M'] = 1, ['N'] = 1, ['O'] = 1,
    ['P'] = 1, ['Q'] = 1, ['R'] = 1, ['S'] = 1, ['T'] = 1,
    ['U'] = 1, ['V'] = 1, ['W'] = 1, ['X'] = 1, ['Y'] = 1, ['Z'] = 1
};

static int obs_source_scan(const char *source, ObsLoadList *L, int first_line,
                           const ObsParams *outer) {
    ObsCursor pos = {source, first_line};
    ObsParams params = {0};
    if (outer) params = *outer;  /* interpolation in the same frame */
    int brackets = 0;
    const char *line_start = source;
    const char *p = source;
    while (*p) {
        while (*p && !OBS_SCAN_BYTE[eigs_char_byte(*p)]) p++;
        if (!*p) break;
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }
        if (*p == '(' || *p == '[' || *p == '{') { brackets++; p++; continue; }
        if (*p == ')' || *p == ']' || *p == '}') {
            if (brackets) brackets--;
            p++;
            continue;
        }
        if (*p == '\n') {
            line_start = ++p;
            if (!outer && !brackets && params.count) {
                int bytes;
                int indent = eigs_measure_indent(p, &bytes);
                const char *next = p + bytes;
                if (*next != '#' && *next != '\n' && *next != '\r' &&
                    indent <= params.indent) params.count = 0;
            }
            continue;
        }
        if (*p == '=') {
            if (p[1] == '>') params.count = 0;  /* separate lambda frame */
            p++;
            continue;
        }
        if (*p == '.') {
            /* Leave the word after a trailing decimal point visible
             * (`1. for eval in ...`). A digit suffix on `cell1` belongs
             * to the identifier, so its dot still introduces a field. */
            const char *digits = p;
            while (digits > source && isdigit(eigs_char_byte(digits[-1]))) digits--;
            if (digits < p && (digits == source ||
                (!isalpha(eigs_char_byte(digits[-1])) && digits[-1] != '_'))) {
                p++;
                continue;
            }
            p = obs_skip_trivia(p + 1);
            if (isalpha(eigs_char_byte(*p)) || *p == '_')
                while (isalnum(eigs_char_byte(*p)) || *p == '_') p++;
            continue;
        }
        if (*p == 'f' && p[1] == '"') {
            if (obs_scan_fstring(&p, L, &pos, &params)) return 1;
            continue;
        }
        if (*p == '"') {
            const char *start = p++;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p += 2; else p++;
            }
            if (!*p)
                return obs_source_cause(L, "unterminated string", obs_source_line(L, &pos, start));
            p++;
            continue;
        }
        if (!(isalpha(eigs_char_byte(*p)) || *p == '_')) { p++; continue; }
        const char *word = p++;
        while (isalnum(eigs_char_byte(*p)) || *p == '_') p++;
        size_t n = EIGS_NARROW(size_t, p - word);
        if (n == 6 && memcmp(word, "define", 6) == 0) {
            params.count = 0;
            params.indent = eigs_measure_indent(line_start, NULL);
            p = obs_plain_params(p, &params);
            continue;
        }
        /* A comprehension or catch binding of the same name forces
         * resolve_local onto the name path. The comprehension expression
         * comes before its binder, so keep the binder itself visible. */
        if (params.count && (((brackets || outer) && n == 3 && memcmp(word, "for", 3) == 0) ||
                             (n == 5 && memcmp(word, "catch", 5) == 0))) {
            for (int i = 0; i < params.count; i++) {
                if (obs_next_word_is(p, params.names[i])) {
                    params.count = 0;
                    break;
                }
            }
        }
        const char *reader = obs_word_is_reader(word, n);
        if (reader && params.count && obs_param_read(&params, reader)) continue;
        /* prev/at and the six question words are soft keywords.  The parser
         * accepts them as ordinary binding names, so spelling alone is not an
         * observer read: only `prev of` and `<question> is` begin the special
         * forms.  `at` can only qualify an already-detected form. */
        if (!reader && n == 4 && memcmp(word, "prev", 4) == 0 &&
            obs_next_word_is(p, "of")) reader = "prev";
        if (!reader) {
            const char *question = obs_word_is_interrogative(word, n);
            if (question && obs_next_word_is(p, "is")) reader = question;
        }
        if (reader) return obs_source_cause(L, reader, obs_source_line(L, &pos, word));

        if (n == 6 && memcmp(word, "import", 6) == 0) {
            const char *name = obs_skip_space(p), *end = name;
            int line = obs_source_line(L, &pos, word);
            if (!(isalpha(eigs_char_byte(*end)) || *end == '_'))
                return obs_source_cause(L, "unrecognized import", line);
            while (isalnum(eigs_char_byte(*end)) || *end == '_') end++;
            char *module = obs_copy_word(name, EIGS_NARROW(size_t, end - name));
            obs_gate_note_load(module, 1, line, L);
            free(module);
            p = end;
            continue;
        }
        if (n != 9 || memcmp(word, "load_file", 9) != 0) continue;
        int line = obs_source_line(L, &pos, word);
        const char *q = obs_skip_space(p);
        if (q[0] != 'o' || q[1] != 'f' ||
            isalnum(eigs_char_byte(q[2])) || q[2] == '_') goto opaque;
        q = obs_skip_space(q + 2);
        int paren = *q == '(';
        if (paren) q = obs_skip_space(q + 1);
        if (*q++ != '"') goto opaque;
        const char *path = q;
        while (*q && *q != '"') {
            if (*q == '\\') goto opaque;
            q++;
        }
        if (!*q) goto opaque;
        char *literal = obs_copy_word(path, EIGS_NARROW(size_t, q - path));
        q++;
        if (paren) q = obs_skip_space(q);
        if (paren && *q++ != ')') { free(literal); goto opaque; }
        if (!obs_literal_argument_ends(q)) { free(literal); goto opaque; }
        obs_gate_note_load(literal, 0, line, L);
        free(literal);
        p = q;
        continue;
opaque:
        return obs_source_cause(L, "load_file without a simple literal path", line);
    }
    return 0;
}
static int obs_ast_scan_d(ASTNode *n, ObsLoadList *L, int depth);
static int obs_ast_scan(ASTNode *n, ObsLoadList *L) { return obs_ast_scan_d(n, L, 0); }
/* #1062: does a `for` loop's body or iterable read the observer? The
 * persist-overwrite tier skips the per-iteration LOOP_ENV_CLEAR, which is
 * what resets the binder's observer slot, so such a loop stays on the CLEAR
 * tier and every tier answers `report of i` per iteration alike. */
static int for_loop_reads_observer(ASTNode *node) {
    ObsLoadList L = {0};
    int r = 0;
    for (int i = 0; i < node->data.forloop.body_count && !r; i++)
        if (obs_ast_scan(node->data.forloop.body[i], &L)) r = 1;
    if (!r && node->data.forloop.iter && obs_ast_scan(node->data.forloop.iter, &L)) r = 1;
    /* #1046: an `import` in the body no longer arms the scan by itself, but
     * for THIS question it keeps its pre-#1046 answer -- a module imported
     * from a top-level loop body shares the host's scope and could read the
     * binder, so the loop stays on the CLEAR tier as before. */
    if (!r && L.import_seen) r = 1;
    for (int i = 0; i < L.count; i++) free(L.paths[i]);
    free(L.paths);
    return r;
}
static int obs_ast_scan_d(ASTNode *n, ObsLoadList *L, int depth) {
    if (!n) return 0;
    /* the compiler refuses nesting past COMPILE_MAX_DEPTH; a walk with no
     * such guard segfaulted on the suite's deep-module OOM probe (rc 139). Past the limit the unit is opaque. */
    if (depth > COMPILE_MAX_DEPTH) return 1;
    switch (n->type) {
    case AST_INTERROGATE: {
        ASTNode *expr = n->data.interrogate.expr;
        if (!L->demand) return 1;
        if (expr && expr->type == AST_IDENT) name_set_add(L->demand, expr->data.ident.name);
        else if (obs_ast_scan_d(expr, L, depth + 1)) return 1;
        return obs_ast_scan_d(n->data.interrogate.at_expr, L, depth + 1) ||
               obs_ast_scan_d(n->data.interrogate.when_expr, L, depth + 1);
    }
    case AST_PREDICATE: return 1; /* bare: any assignment can be last */
    case AST_IMPORT:   /* #1046: resolved and scanned by the caller's loop, like a literal load */
        if (L->demand) return 1;
        obs_gate_note_load(n->data.import.module_name, 1, n->line, L);
        return 0;
    case AST_IDENT:
        if (strcmp(n->data.ident.name, "load_file") == 0) return 1;   /* not the call shape below */
        return obs_ast_name_is_observer_builtin(n->data.ident.name);
    case AST_BINOP: return obs_ast_scan_d(n->data.binop.left, L, depth + 1) || obs_ast_scan_d(n->data.binop.right, L, depth + 1);
    case AST_RELATION: {   /* a call: `f of arg` (the compiler's AST_RELATION arm) */
        ASTNode *fn = n->data.relation.left, *arg = n->data.relation.right;
        if (L->demand && fn && arg && arg->type == AST_IDENT &&
            (fn->type == AST_PREDICATE ||
             (fn->type == AST_IDENT &&
              (!strcmp(fn->data.ident.name, "report") ||
               !strcmp(fn->data.ident.name, "report_value") ||
               !strcmp(fn->data.ident.name, "trajectory") ||
               !strcmp(fn->data.ident.name, "observe"))))) {
            name_set_add(L->demand, arg->data.ident.name);
            return 0;
        }
        if (fn && fn->type == AST_IDENT && strcmp(fn->data.ident.name, "load_file") == 0) {
            if (L->demand) return 1;
            ASTNode *lit = NULL;
            if (arg && arg->type == AST_STR) lit = arg;
            else if (arg && arg->type == AST_LIST && !arg->parenthesized &&
                     arg->data.list.count == 1 && arg->data.list.elems[0] &&
                     arg->data.list.elems[0]->type == AST_STR)
                lit = arg->data.list.elems[0];
            if (!lit || !lit->data.str || strlen(lit->data.str) != lit->str_len) return 1;
            obs_gate_note_load(lit->data.str, 0, n->line, L);
            return 0;
        }
        return obs_ast_scan_d(fn, L, depth + 1) || obs_ast_scan_d(arg, L, depth + 1);
    }
    case AST_ASSIGN: return obs_ast_scan_d(n->data.assign.expr, L, depth + 1);
    case AST_UNARY: return obs_ast_scan_d(n->data.unary.operand, L, depth + 1);
    case AST_IF:
        if (obs_ast_scan_d(n->data.cond.cond, L, depth + 1)) return 1;
        for (int i = 0; i < n->data.cond.if_count; i++) if (obs_ast_scan_d(n->data.cond.if_body[i], L, depth + 1)) return 1;
        for (int i = 0; i < n->data.cond.else_count; i++) if (obs_ast_scan_d(n->data.cond.else_body[i], L, depth + 1)) return 1;
        return 0;
    case AST_LOOP:
        if (obs_ast_scan_d(n->data.loop.cond, L, depth + 1)) return 1;
        for (int i = 0; i < n->data.loop.body_count; i++) if (obs_ast_scan_d(n->data.loop.body[i], L, depth + 1)) return 1;
        return 0;
    case AST_RETURN: return obs_ast_scan_d(n->data.ret.expr, L, depth + 1);
    case AST_BLOCK: case AST_UNOBSERVED:
        for (int i = 0; i < n->data.block.count; i++) if (obs_ast_scan_d(n->data.block.stmts[i], L, depth + 1)) return 1;
        return 0;
    case AST_PROGRAM:
        for (int i = 0; i < n->data.program.count; i++) if (obs_ast_scan_d(n->data.program.stmts[i], L, depth + 1)) return 1;
        return 0;
    case AST_LIST:
        for (int i = 0; i < n->data.list.count; i++) if (obs_ast_scan_d(n->data.list.elems[i], L, depth + 1)) return 1;
        return 0;
    case AST_INDEX: return obs_ast_scan_d(n->data.index.target, L, depth + 1) || obs_ast_scan_d(n->data.index.index, L, depth + 1);
    case AST_LISTCOMP: return obs_ast_scan_d(n->data.listcomp.expr, L, depth + 1) || obs_ast_scan_d(n->data.listcomp.iter, L, depth + 1) || obs_ast_scan_d(n->data.listcomp.filter, L, depth + 1);
    case AST_FOR:
        if (obs_ast_scan_d(n->data.forloop.iter, L, depth + 1)) return 1;
        for (int i = 0; i < n->data.forloop.body_count; i++) if (obs_ast_scan_d(n->data.forloop.body[i], L, depth + 1)) return 1;
        return 0;
    case AST_FUNC:
        if (n->data.func.param_defaults)
            for (int i = 0; i < n->data.func.param_count; i++)
                if (obs_ast_scan_d(n->data.func.param_defaults[i], L, depth + 1)) return 1;
        for (int i = 0; i < n->data.func.body_count; i++) if (obs_ast_scan_d(n->data.func.body[i], L, depth + 1)) return 1;
        return 0;
    case AST_LAMBDA: return obs_ast_scan_d(n->data.lambda.body, L, depth + 1);
    case AST_TRY:
        for (int i = 0; i < n->data.trycatch.try_count; i++) if (obs_ast_scan_d(n->data.trycatch.try_body[i], L, depth + 1)) return 1;
        for (int i = 0; i < n->data.trycatch.catch_count; i++) if (obs_ast_scan_d(n->data.trycatch.catch_body[i], L, depth + 1)) return 1;
        return 0;
    case AST_DICT:
        for (int i = 0; i < n->data.dict.count; i++)
            if (obs_ast_scan_d(n->data.dict.keys[i], L, depth + 1) || obs_ast_scan_d(n->data.dict.vals[i], L, depth + 1)) return 1;
        return 0;
    case AST_DOT: return obs_ast_scan_d(n->data.dot.target, L, depth + 1);
    case AST_DOT_ASSIGN: return obs_ast_scan_d(n->data.dot_assign.target, L, depth + 1) || obs_ast_scan_d(n->data.dot_assign.expr, L, depth + 1);
    case AST_INDEX_ASSIGN: return obs_ast_scan_d(n->data.index_assign.target, L, depth + 1) || obs_ast_scan_d(n->data.index_assign.index, L, depth + 1) || obs_ast_scan_d(n->data.index_assign.expr, L, depth + 1);
    case AST_LIST_PATTERN_ASSIGN: return obs_ast_scan_d(n->data.list_pattern_assign.expr, L, depth + 1);
    case AST_SLICE: return obs_ast_scan_d(n->data.slice.target, L, depth + 1) || obs_ast_scan_d(n->data.slice.start, L, depth + 1) || obs_ast_scan_d(n->data.slice.end, L, depth + 1);
    case AST_MATCH:
        if (obs_ast_scan_d(n->data.match.expr, L, depth + 1)) return 1;
        for (int i = 0; i < n->data.match.case_count; i++) {
            if (obs_ast_scan_d(n->data.match.patterns[i], L, depth + 1)) return 1;
            for (int j = 0; j < n->data.match.body_counts[i]; j++) if (obs_ast_scan_d(n->data.match.bodies[i][j], L, depth + 1)) return 1;
        }
        return 0;
    case AST_NUM: case AST_STR: case AST_NULL: case AST_BOOL: case AST_BREAK: case AST_CONTINUE: return 0;
    }
    return 1;   /* an unknown node kind arms the gate, never the reverse */
}

static void obs_load_cause(const ObsLoadList *L, int i, const char *why) {
    const ObsLoadSite *site = L->sites ? &L->sites[i] : NULL;
    eigs_obs_enable_runtime(why, site ? site->file : L->file, site ? site->line : 0, L->paths[i]);
}

static void obs_overflow_cause(const ObsLoadList *L) {
    eigs_obs_enable_runtime("more than 64 loads at", L->file, L->cause_line, L->overflow_path);
}

static void obs_gate_resolve_static_loads(EigsChunk *chunk, const char *file, int stats) {
    ObsLoadList L = {0};
    char *slots[OBS_GATE_MAX_LOADS];
    char *resolved = NULL;
    char *module_dir = NULL;
    int single_thread_reserved = 0;
    L.paths = slots; L.count = 0; L.cap = OBS_GATE_MAX_LOADS; L.overflow = 0;

    /* The eager pass informs a RUNTIME decision. Entry points that compile
     * without ever executing — `--lint` and the LSP, which recompiles on every
     * didChange — must not reach out to the filesystem on its behalf.
     * src/lint_host.c documents "import and load_file are executed by the VM,
     * not resolved here, so lint still touches nothing but the file in front of
     * it"; a blind critic caught this pass making that false, and an editor
     * stat/read/compiling a file's load targets on every keystroke with it.
     * Nor must sandbox_run, whose text can load nothing. */
    if (!g_obs_gate_scan_enabled) return;

    int depth_limit = g_obs_gate_depth >= OBS_GATE_MAX_DEPTH;
    if (depth_limit && !stats) {
        eigs_obs_enable_runtime("load depth limit (8)", file, 0, NULL);
        return;
    }
    L.file = file;
    if (stats) L.sites = xcalloc_array(OBS_GATE_MAX_LOADS, sizeof(*L.sites));

    L.bases = xcalloc_array(OBS_GATE_MAX_LOADS, sizeof(char *));
    L.kinds = xcalloc_array(OBS_GATE_MAX_LOADS, sizeof(unsigned char));
    L.base = chunk->src && chunk->src->resolve_dir
                 ? chunk->src->resolve_dir : eigs_current_file_dir();

    int opaque_line = 0;
    int opaque = chunk_scan_static_loads(chunk, obs_gate_note_load, &L, stats ? &opaque_line : NULL);
    /* At the depth limit, statistics may inspect this chunk for a site,
     * but we must not resolve any of its loads. */
    if (depth_limit) {
        if (L.count) obs_load_cause(&L, 0, "load depth limit (8) at");
        else eigs_obs_enable_runtime("load depth limit (8)", file, opaque_line, NULL);
        goto done;
    }
    if (L.overflow) { obs_overflow_cause(&L); goto done; }
    if (opaque) {
        eigs_obs_enable_runtime("load_file without a simple literal path", file, opaque_line, NULL);
        goto done;
    }
    /* A trace already records observer history.  If this unit names a static
     * load, record and replay choose the same conservative gate answer rather
     * than doing speculative filesystem I/O outside the runtime loader. */
    if (g_trace_enabled || g_replay_enabled) {
        if (L.count > 0) obs_load_cause(&L, 0, "trace or replay at");
        goto done;
    }

    /* Reserve only for actual loads. A per-state flag alone misses sibling
     * states such as HTTP workers. See eigs_process_single_thread_begin. */
    if (L.count > 0) {
        if (g_vm_multithreaded || !eigs_process_single_thread_begin()) {
            obs_load_cause(&L, 0, "concurrent execution at"); goto done;
        }
        single_thread_reserved = 1;
    }

    /* HEAP, not stack. As `char resolved[8192]` inside the loop this frame
     * measured 8,864 bytes (gcc -fstack-usage) on EVERY compile_ast, and this
     * function recurses to OBS_GATE_MAX_DEPTH — 8 x 8,864 = 70,912 bytes of
     * `resolved` alone, more than the whole 64 KiB budget that
     * tools/embed_stack_soak.sh enforces, before tokenize/parse/compile_node
     * frames are counted. .claude/rules/c-runtime-memory.md calls >= ~2 KiB in a
     * recursive path suspect; that rule was bought on exactly this shape. */
    if (L.count > 0) {
        resolved = malloc(8192);
        if (!resolved) { obs_load_cause(&L, 0, "no resolution buffer for"); goto done; }
    }

    /* #3182: a unit that does not compile never runs, so it needs no answer. */
    for (int i = 0; i < L.count && !g_obs_needed && !g_parse_errors; i++) {
        long size = 0;
        char *source = NULL;
        char *tape_identity = NULL, *tape_error = NULL;
        free(module_dir);
        module_dir = NULL;
        int source_replayed = trace_source_replay("observer_source", &source, &size,
                                                   &tape_identity, &tape_error);
        if (source_replayed) {
            if (tape_error) {
                free(tape_error);
                obs_load_cause(&L, i, "source replay failed for"); break;
            }
            snprintf(resolved, 8192, "%s", tape_identity);
            free(tape_identity);
            if (size == 0) { free(source); continue; } /* recorded memo hit/empty unit */
        } else {
#if !EIGENSCRIPT_FREESTANDING
        /* Guarded on the VALUE, and the guard must cover the CALLEES, not only
         * the helpers. builtins_host.c is a whole-TU carve-out in this profile,
         * so read_file_util does not exist to link against; leaving these two
         * calls outside the guard broke `make freestanding-check` and
         * tools/embed_stack_soak.sh at the LINK step. Both are CI-only, which is
         * why a green release suite and a green ASan suite could not see it —
         * and it is the same defect class as the #ifdef-vs-#if mistake this file
         * already records, made a second time while fixing the first. */
        int resolved_ok;
        if (L.kinds[i]) {
            /* #1046: `import NAME`. An embedder's source provider is consulted
             * FIRST by OP_IMPORT and serves source that is not a file; a
             * provider-served module is not scanned here and arms the unit
             * (conservative, and the shape that has no stat identity for the
             * memo or budget anyway). Otherwise resolve through
             * eigs_import_resolve -- THE resolver the OP_IMPORT handler calls,
             * project-first then stdlib -- so what is scanned is what runs. */
            /* A provider is host code and may synchronously start and join a
             * worker that attaches an interpreter thread.  Attachments wait
             * for this reservation, so never retain it across the callback:
             * the provider would otherwise wait for a worker which waits for
             * us.  Nothing process-global is temporarily modified here; take
             * the reservation again before resuming the eager scan. */
            eigs_process_single_thread_end();
            single_thread_reserved = 0;
            if (eigs_source_lookup(L.paths[i])) {
                trace_source_record("observer_source", NULL, 0, NULL, "observer gate: provider source");
                obs_load_cause(&L, i, "provider source for"); break;
            }
            if (g_vm_multithreaded || !eigs_process_single_thread_begin()) {
                trace_source_record("observer_source", NULL, 0, NULL, "observer gate: concurrent source");
                obs_load_cause(&L, i, "concurrent execution at"); break;
            }
            single_thread_reserved = 1;
            resolved_ok = eigs_import_resolve(L.bases[i], L.paths[i], resolved, 8192, NULL, 0);
        } else {
            resolved_ok = resolve_eigenscript_file_from(L.bases[i], L.paths[i], resolved, 8192);
        }
#else
        int resolved_ok = 0;
#endif
        if (!resolved_ok) {
            trace_source_record("observer_source", NULL, 0, NULL, "observer gate: unresolved source");
            obs_load_cause(&L, i, "unresolved source for"); break;
        }

#if !EIGENSCRIPT_FREESTANDING
        /* STAT BEFORE OPEN. This pass reads files on behalf of code the program
         * may never run — a literal load inside an uncalled function or a dead
         * branch is still scanned, because chunk_scan_static_loads recurses into
         * chunk->functions. try_resolve_path admits anything access(F_OK)
         * accepts, including a FIFO, and read_file_util's S_ISREG rejection
         * happens AFTER fopen, so it cannot prevent the block.
         *
         * Executed: `define maybe() as: return load_file of "fifo.eigs"` with
         * maybe() NEVER CALLED hung the compiler indefinitely (rc 124 under
         * timeout, nothing printed, dead before vm_execute); the same program
         * with a computed path ran fine. A 120 MB target referenced only from an
         * uncalled function took peak RSS from 2.8 MB to 248 MB.
         *
         * A real load_file that executes is unaffected — this bounds only the
         * SPECULATIVE read. Anything rejected here is simply unresolvable to the
         * pass, which is already its conservative answer.
         *
         * The stat runs BEFORE the memo is consulted and the CHARGE runs after
         * it, and the split is deliberate. Charging on the way past a memo hit
         * bills a shared module once per reference while reading it once, so a
         * DAG exhausts the budget on bytes it never reads — the same defect the
         * memo exists to fix, re-committed in the accounting instead of the I/O.
         * Executed: six thin parents sharing ONE 59 KiB leaf (59 KiB unique,
         * a fraction of the budget) opened the gate, while that leaf loaded once
         * closed it. The budget must count bytes READ. Statting first costs
         * nothing against the budget and is what yields the identity the memo
         * keys on — see ObsMemoKey above for why the spelling would not do. */
        struct stat st;
        int regular = stat(resolved, &st) == 0 && S_ISREG(st.st_mode);
        if (!regular || st.st_size > OBS_GATE_MAX_MODULE_BYTES) {
            trace_source_record("observer_source", NULL, 0, NULL, "observer gate: inadmissible source");
            obs_load_cause(&L, i, regular ? "8 MiB module limit at" : "unavailable or non-regular source for"); break;
        }
        module_dir = eigs_file_directory(resolved);
        struct stat dir_st;
        if (stat(module_dir, &dir_st) != 0) {
            trace_source_record("observer_source", NULL, 0, NULL, "observer gate: unavailable directory");
            obs_load_cause(&L, i, "unavailable directory for"); break;
        }
        if (obs_memo_seen(st.st_dev, st.st_ino, dir_st.st_dev, dir_st.st_ino)) {
            trace_source_record("observer_source", "", 0, resolved, NULL);
            continue;
        }
        if (g_obs_spec_bytes + st.st_size > OBS_GATE_SPECULATIVE_BUDGET) {
            trace_source_record("observer_source", NULL, 0, NULL, "observer gate: source budget");
            obs_load_cause(&L, i, "1 MiB scan budget at"); break;
        }
        g_obs_spec_bytes += st.st_size;
        source = read_file_util(resolved, &size);
#endif
        if (!source) {
            trace_source_record("observer_source", NULL, 0, NULL,
                                "observer gate: module source unavailable");
            obs_load_cause(&L, i, "cannot read source for"); break;
        }
#if !EIGENSCRIPT_FREESTANDING
        obs_memo_add(st.st_dev, st.st_ino, dir_st.st_dev, dir_st.st_ino);
#endif
        trace_source_record("observer_source", source, EIGS_NARROW(size_t, size), resolved, NULL);
        }

        /* #1873: answer directly from source tokens. Building an AST here charged
         * optional modules in uncalled functions most of their compile cost.
         * Nested literal loads are appended to L and visited by this same loop
         * (whose bound re-reads L.count). */
        L.base = module_dir;
        L.file = resolved;
        int scan_armed = obs_source_scan(source, &L, 1, NULL);
        if (L.overflow) obs_overflow_cause(&L);
        else if (scan_armed) eigs_obs_enable_runtime(L.cause, L.file, L.cause_line, NULL);
        free(source);
    }

done:
    if (single_thread_reserved) eigs_process_single_thread_end();
    free(module_dir);
    free(resolved);
    for (int i = 0; i < L.count; i++) {
        free(L.paths[i]);
        free(L.bases[i]);
        if (L.sites) free(L.sites[i].file);
    }
    free(L.overflow_path);
    free(L.sites);
    free(L.bases);
    free(L.kinds);
}

static EigsChunk *compile_ast_unit(ASTNode *ast, Env *env, const char *src,
                                   const char *file);

/* The front-end depth lets the allocator turn a heap-cap hard stop inside
 * compilation into a front-end stop (eigs_heap_compile_stop). */
EigsChunk *compile_ast(ASTNode *ast, Env *env, const char *src,
                       const char *file) {
    if (!eigs_current) return compile_ast_unit(ast, env, src, file);
    eigs_current->front_end_depth++;
    EigsChunk *chunk = compile_ast_unit(ast, env, src, file);
    eigs_current->front_end_depth--;
    /* Fail closed: a unit the heap-cap stop cut short is never returned,
     * so no caller can run a prefix of it. The stop also counted as a
     * front-end error, which every caller checks before running. */
    if (eigs_current->compile_heap_stop) {
        chunk_free(chunk);
        return NULL;
    }
    return chunk;
}

static EigsChunk *compile_ast_unit(ASTNode *ast, Env *env, const char *src,
                                   const char *file) {
    EigsChunk *chunk = chunk_new("<module>");
    chunk->module_scope_writes = g_compile_import_toplevel != 0;
    /* #830: the arming below is compile-time evidence about THIS chunk, so
     * only this chunk (and the fn chunks compiled under it) may use the
     * armed-name filter. See EigsChunk.compiler_scanned in vm.h. */
    chunk->compiler_scanned = 1;
    /* #407: retain the unit's source for runtime-error caret excerpts.
     * Owned copy — callers free their buffers while closures can keep
     * chunks alive indefinitely. Nested fn chunks share the blob.
     * #3182: as large as the source, so checked like its other copies. */
    if (src && !eigs_front_end_copy_refused(strlen(src) + 1))
        chunk->src = srcbuf_new(src, file);
    if (chunk->src) {
        /* Compile context wins over the still-running loader's frame.
         * Nested functions share this owned blob after the loader returns. */
        const char *base = g_import_resolve_dir[0] ? g_import_resolve_dir
                                                 : eigs_current_file_dir();
#if !EIGENSCRIPT_FREESTANDING
        chunk->src->resolve_dir = realpath(base, NULL);
#endif
        /* #3182: not counted, as realpath's result is not. A replay often has
         * no such directory, where its recording had. */
        if (!chunk->src->resolve_dir) {
            size_t bytes = strlen(base) + 1;
            chunk->src->resolve_dir = memcpy(eigs_tape_resize(NULL, bytes), base, bytes);
        }
    }

    Compiler compiler;
    memset(&compiler, 0, sizeof(compiler));
    compiler.locals = xmalloc_array(MAX_LOCALS, sizeof(Local));
    compiler.chunk = chunk;
    compiler.env = env;
    compiler.last_line = -1;  /* #174: force first OP_LINE at module entry */
    compiler.root_ast = ast;

    /* Scan before emitting any stores. Closures can read or mutate outer
     * bindings, so share demand across the whole unit. A host, a later unit
     * or a dynamic reader may interrogate names absent from this AST. */
    NameSet demand = {0};
    ObsLoadList scan = { .demand = &demand };
    int force_observer = eigs_env_flag("EIGS_OBS_FORCE");
    if (g_obs_compile_pending && !g_obs_exec_started && !g_trace_obs_hist &&
        !force_observer && !obs_ast_scan(ast, &scan))
        compiler.observed = &demand;
    chunk->observer_elided = compiler.observed && !demand.count;

    /* Pre-pass: collect names defined at module scope so function bodies can
     * distinguish "update a global" (slow name path) from "fresh local" (fast slot). */
    NameSet module_names = {0};
    if (ast) collect_module_names_walk(ast, &module_names);
    compiler.module_names = &module_names;

    /* #459: OP_DISPATCH must not hijack a user-rebound `dispatch`. Static
     * half: the unit binds the name somewhere or references eval. Dynamic
     * half: a PRIOR unit in this env (REPL line, embed eval) already rebound
     * it — visible at compile time as a non-builtin_dispatch binding. */
    compiler.dispatch_rebound = ast ? scan_dispatch_rebind(ast) : 0;
    if (!compiler.dispatch_rebound && env) {
        Value *dv = env_get_counted(env, "dispatch");
        if (dv && !(dv->type == VAL_BUILTIN && dv->data.builtin == builtin_dispatch))
            compiler.dispatch_rebound = 1;
        if (dv) val_decref(dv);
    }

    g_parse_depth = 0;  /* reuse the parse-depth counter as the compile-depth guard */
    g_compile_depth_reported = 0;   /* #912: one report per compile */

    /* For module-level slot promotion: seed local_count past existing env entries
     * so SET_LOCAL slot indices don't collide with builtins/globals already there. */
    int slot_base = 0;
    if (env) {
        /* A worker may compile a load_file/import unit while module code on
         * another thread appends to this shared env.  Slot promotion needs a
         * coherent structural snapshot, not a bare count read. */
        slot_base = env_count_shared(env);
        compiler.local_count = slot_base;
    }

    compile_node(&compiler, ast);
    emit(&compiler, OP_RETURN, ast ? ast->line : 0);

    /* If any module slots were promoted, write back the total local_count so the
     * VM knows to reserve env slots at module run-time. */
    if (g_compile_module_slots && compiler.local_count > slot_base) {
        chunk->local_count = compiler.local_count;
    }

    name_set_free(&module_names);
    name_set_free(&compiler.module_slot_names);
    free(compiler.locals);
    free(compiler.lev_names);
    name_set_free(&demand);
    free(compiler.lex_names);
    free(compiler.lex_depths);

    /* Opt-in self-check: every chunk this compiler emits must satisfy the
     * verifier that gates untrusted chunks. Off unless EIGS_VERIFY_SELF=1 (the
     * suite sets it for one full pass), so the normal compile path is untouched
     * bar one cached getenv. */
    /* #1142: two states compiling on two threads both cached this
     * one-shot getenv, and TSan reported the read/write on
     * `verify_self` on EVERY concurrent embed run — which masked the
     * tape races the #1142 gate exists to catch (halt_on_error=1 stops
     * at the first report). Relaxed atomics: the value is idempotent,
     * so a racing recompute is fine, but the access must not be a
     * plain int race. */
    static int verify_self = -1;
    int verify_self_now = __atomic_load_n(&verify_self, __ATOMIC_RELAXED);
    if (verify_self_now < 0) {
        verify_self_now = eigs_env_flag("EIGS_VERIFY_SELF");
        __atomic_store_n(&verify_self, verify_self_now, __ATOMIC_RELAXED);
    }
    /* Only assert on a CLEAN compile: a unit that already failed to parse or
     * compile can carry a patched-to-0 jump or a truncated tail by design, and
     * the entry paths abort before running it. Verifying that is checking the
     * error path, not the table. */
    if (verify_self_now && g_parse_errors == 0)
        chunk_verify_self_check(chunk, chunk->name ? chunk->name : "?");

    /* #1038: an uncompiled state starts OPEN. Consume the first-compile
     * permission only before execution (hosts serialize compile/eval per state);
     * explicit arming (REPL/default embed/native host) already consumed it.
     * The existing scan below still decides the verdict, unchanged. Later
     * compilations OR their evidence into this unit, never close its gate. */
    const char *unit = file ? file : chunk->name;
    int stats = eigs_env_flag("EIGS_OBS_GATE_STATS");
    if (g_obs_compile_pending) {
        obs_flag_store(obs_compile_pending, 0);
        /* Already a RELEASE atomic store. The surrounding decision requires
         * serialized first compilation; exchanging this one flag would not
         * make check-then-clear atomic against concurrent native arming. */
        if (!g_obs_exec_started)
            obs_flag_store(obs_needed, 0);
        else
            eigs_obs_enable_runtime("execution before first compile", unit, 0, NULL);
    }
    /* #1028: functions may escape through globals, module exports, containers
     * or callbacks. Their later call sites have no source to scan. Preserve
     * the unit's accumulated verdict across future embed evals once any
     * compilation has emitted a function (including runtime module loads). */
    if (chunk->fn_count > 0) obs_flag_store(obs_eval_retains_code, 1);

    /* #915 escape hatch. Any non-empty, non-"0" value arms it — the same rule
     * as EIGS_STRICT (state.c) and EIGS_VERIFY_SELF above, and NOT a bare
     * getenv. A bare getenv made `EIGS_OBS_FORCE=0` and `EIGS_OBS_FORCE=` force
     * the gate OPEN, i.e. do exactly what `=1` does, inverting a documented
     * control for anyone who spells "off" the obvious way.
     *
     * Corpus comparisons depend on this distinction. If the gated run
     * treats "0" as enabled, both arms force observation and a missing
     * reader classification becomes invisible. */
    if (!g_obs_needed && force_observer)
        eigs_obs_enable_runtime("EIGS_OBS_FORCE", unit, 0, NULL);
    if (!g_obs_needed) {
        int line = 0;
        const char *reader = chunk_observer_reader(chunk, stats ? &line : NULL);
        if (reader) eigs_obs_enable_runtime(reader, unit, line, NULL);
    }
    if (!g_obs_needed) obs_gate_resolve_static_loads(chunk, unit, stats);
    /* Same convention as EIGS_OBS_FORCE above — these two are documented as
     * adjacent rows of one table in docs/explanation/OBSERVER.md, and read with a bare
     * getenv this one printed its stats for EIGS_OBS_GATE_STATS=0. Found by
     * sweeping every getenv site after fixing the FORCE flag, rather than
     * assuming that defect was isolated. */
    if (stats)
        fprintf(stderr, "obs-gate: %s %s\n",
                g_obs_needed ? "observed" : "unobserved", unit);

    return chunk;
}
