/* ================================================================
 * EigenScript Bytecode VM — Header
 * ================================================================
 * Stack-based bytecode VM replacing the AST tree-walker.
 * Encoding: one opcode byte followed by little-endian operands (EIGS_OPCODES).
 */
#ifndef EIGENSCRIPT_VM_H
#define EIGENSCRIPT_VM_H

#include <stdint.h>

/* Forward declarations from eigenscript.h */
typedef struct Value Value;
typedef struct Env Env;
typedef struct ASTNode ASTNode;

/* EigsSlot is defined in eigenscript.h; value_slot.h, included via
 * eigenscript.h after the Value struct is fully declared, holds the
 * inline slot_incref / slot_decref refcount helpers (#2640). */
#include "value_slot.h"
/* Re-include is harmless because of the header guard, but if a TU
 * includes vm.h before eigenscript.h, slot_incref / slot_decref will
 * be incomplete-typed. All current TUs include eigenscript.h first. */

/* Direct-borrow scan cap (#546): a borrowing builtin can only return an
 * argument it actually read, and every registered builtin reads its arg
 * vector at small fixed indices (max arity 7). Shared with builtins.c so
 * the #548 guard self-test can construct a past-the-cap violation. */
#define VM_BORROW_SCAN_CAP 8

/* #720: the builtin-result borrow protocol, shared by the three VM call
 * sites and the out-of-VM ones (call_eigs_fn, builtin_dispatch,
 * thread_entry) so they cannot drift apart again. caller_owns_arg=1 means
 * `result == arg` transfers the caller's ref; 0 means the caller only
 * borrows `arg` and identity needs an incref too. Full rationale is at the
 * definition in vm.c. */
void vm_borrow_compensate(Value *arg, Value *result, int caller_owns_arg,
                          Value *fn_val, Env *env);


/* Bytecode ABI: append only. Row order assigns the numeric opcode used by
 * external producers. Changing an operand width requires an ABI revision.
 *
 * X(name, observer class, operand 1, operand 2, operand 3)
 * Classify the handler itself (see docs/explanation/OBSERVER.md). DIAG only reaches
 * observer state via diagnostics. IMPORT relies on the static module scan
 * and runtime guard. For an observed name the compiler emits a no-op
 * OBSERVE_ASSIGN before SET and OBSERVE_NAME_POST to sample the live slot
 * afterwards. An observed local needs only OBSERVE_ASSIGN_LOCAL before SET.
 *
 * Operand suffixes are widths in bits. RAW means no verifier bound, including
 * slots and kinds guarded at runtime. NONE pads unused trailing positions.
 */
#define EIGS_OPCODES(X) \
    X(CONST,                    NONE,   CONST16,  NONE,    NONE) \
    X(NULL,                     NONE,   NONE,     NONE,    NONE) \
    X(NUM_ZERO,                 NONE,   NONE,     NONE,    NONE) \
    X(NUM_ONE,                  NONE,   NONE,     NONE,    NONE) \
    X(ADD,                      NONE,   NONE,     NONE,    NONE) \
    X(SUB,                      NONE,   NONE,     NONE,    NONE) \
    X(MUL,                      NONE,   NONE,     NONE,    NONE) \
    X(DIV,                      NONE,   NONE,     NONE,    NONE) \
    X(MOD,                      NONE,   NONE,     NONE,    NONE) \
    X(BAND,                     NONE,   NONE,     NONE,    NONE) \
    X(BOR,                      NONE,   NONE,     NONE,    NONE) \
    X(BXOR,                     NONE,   NONE,     NONE,    NONE) \
    X(SHL,                      NONE,   NONE,     NONE,    NONE) \
    X(SHR,                      NONE,   NONE,     NONE,    NONE) \
    X(NEG,                      NONE,   NONE,     NONE,    NONE) \
    X(NOT,                      NONE,   NONE,     NONE,    NONE) \
    X(BNOT,                     NONE,   NONE,     NONE,    NONE) \
    X(EQ,                       NONE,   NONE,     NONE,    NONE) \
    X(NE,                       NONE,   NONE,     NONE,    NONE) \
    X(LT,                       NONE,   NONE,     NONE,    NONE) \
    X(GT,                       NONE,   NONE,     NONE,    NONE) \
    X(LE,                       NONE,   NONE,     NONE,    NONE) \
    X(GE,                       NONE,   NONE,     NONE,    NONE) \
    X(GET_LOCAL,                NONE,   RAW16,    NONE,    NONE) \
    X(SET_LOCAL,                WRITES, RAW16,    NONE,    NONE) \
    X(GET_NAME,                 NONE,   NAME16,   NONE,    NONE) \
    X(SET_NAME,                 WRITES, NAME16,   NONE,    NONE) \
    X(SET_NAME_LOCAL,           WRITES, NAME16,   NONE,    NONE) \
    X(SET_FN_NAME_LOCAL,        WRITES, NAME16,   NONE,    NONE) \
    X(JUMP,                     NONE,   JFWD16,   NONE,    NONE) \
    X(JUMP_BACK,                NONE,   JBACK16,  NONE,    NONE) \
    X(JUMP_IF_FALSE,            NONE,   JFWD16,   NONE,    NONE) \
    X(JUMP_IF_TRUE,             NONE,   JFWD16,   NONE,    NONE) \
    X(JUMP_IF_FALSE_PEEK,       NONE,   JFWD16,   NONE,    NONE) \
    X(JUMP_IF_TRUE_PEEK,        NONE,   JFWD16,   NONE,    NONE) \
    X(POP,                      NONE,   NONE,     NONE,    NONE) \
    X(DUP,                      NONE,   NONE,     NONE,    NONE) \
    X(DUP2,                     NONE,   NONE,     NONE,    NONE) \
    X(CLOSURE,                  NONE,   FN16,     NONE,    NONE) \
    X(CALL,                     NONE,   RAW16,    NONE,    NONE) \
    X(RETURN,                   NONE,   NONE,     NONE,    NONE) \
    X(RETURN_NULL,              NONE,   NONE,     NONE,    NONE) \
    X(LIST,                     NONE,   RAW16,    NONE,    NONE) \
    X(DICT,                     NONE,   RAW16,    NONE,    NONE) \
    X(INDEX_GET,                NONE,   NONE,     NONE,    NONE) \
    X(INDEX_SET,                NONE,   NONE,     NONE,    NONE) \
    X(DOT_GET,                  NONE,   NAME16,   NONE,    NONE) \
    X(DOT_SET,                  NONE,   NAME16,   NONE,    NONE) \
    X(ITER_SETUP,               NONE,   NONE,     NONE,    NONE) \
    X(ITER_NEXT,                NONE,   JFWD16,   NONE,    NONE) \
    X(LOOP_ENV_FRESH,           NONE,   NONE,     NONE,    NONE) \
    X(LOOP_ENV_END,             NONE,   NONE,     NONE,    NONE) \
    X(BREAK,                    NONE,   NONE,     NONE,    NONE) \
    X(CONTINUE,                 NONE,   NONE,     NONE,    NONE) \
    X(TRY_BEGIN,                NONE,   JFWD16,   NONE,    NONE) \
    X(TRY_END,                  NONE,   NONE,     NONE,    NONE) \
    X(OBSERVE_ASSIGN,           NONE,   RAW16,    NONE,    NONE) \
    X(OBSERVE_ASSIGN_LOCAL,     WRITES, RAW16,    NONE,    NONE) \
    X(INTERROGATE,              NONE,   RAW16,    NONE,    NONE) \
    X(PREDICATE,                READS,  RAW16,    NONE,    NONE) \
    X(UNOBSERVED_BEGIN,         WRITES, NONE,     NONE,    NONE) \
    X(UNOBSERVED_END,           WRITES, NONE,     NONE,    NONE) \
    X(LOOP_STALL_CHECK,         READS,  JFWD16,   NONE,    NONE) \
    X(LOOP_CAP_CHECK,           DIAG,   JFWD16,   NONE,    NONE) \
    X(IMPORT,                   NONE,   NAME16,   NONE,    NONE) \
    X(MATCH,                    NONE,   RAW16,    NONE,    NONE) \
    X(LISTCOMP_BEGIN,           NONE,   NONE,     NONE,    NONE) \
    X(LISTCOMP_APPEND,          NONE,   NONE,     NONE,    NONE) \
    X(LINE,                     WRITES, RAW32,    NONE,    NONE) \
    X(WIDE,                     NONE,   NONE,     NONE,    NONE) \
    X(DISPATCH,                 NONE,   NONE,     NONE,    NONE) \
    X(LOCAL_DOT_GET,            NONE,   RAW16,    NAME16,  NONE) \
    X(LOCAL_DOT_SET,            NONE,   RAW16,    NAME16,  NONE) \
    X(LOCAL_IDX_GET,            NONE,   RAW16,    RAW16,   NONE) \
    X(LOCAL_IDX_DOT_GET,        NONE,   RAW16,    RAW16,   NAME16) \
    X(LOCAL_IDX_DOT_SET,        NONE,   RAW16,    RAW16,   NAME16) \
    X(INTERROGATE_NAMED,        READS,  RAW16,    NAME16,  NONE) \
    X(INTERROGATE_NAMED_AT,     READS,  RAW16,    NAME16,  NONE) \
    X(DEFAULT_PARAM,            NONE,   RAW16,    JFWD16,  NONE) \
    X(DESTRUCTURE_UNPACK,       NONE,   RAW16,    NONE,    NONE) \
    X(SLICE_GET,                NONE,   NONE,     NONE,    NONE) \
    X(REPORT_SLOT,              READS,  RAW16,    NONE,    NONE) \
    X(OBSERVE_NAME_POST,        WRITES, NAME16,   NONE,    NONE) \
    X(REPORT_NAME,              READS,  NAME16,   NONE,    NONE) \
    X(OBSERVE_VALUE_SLOT,       READS,  RAW16,    NONE,    NONE) \
    X(OBSERVE_VALUE_NAME,       READS,  NAME16,   NONE,    NONE) \
    X(LOOP_ENV_CLEAR,           WRITES, NONE,     NONE,    NONE) \
    X(PREDICATE_SLOT,           READS,  RAW16,    RAW16,   NONE) \
    X(PREDICATE_NAME,           READS,  RAW16,    NAME16,  NONE) \
    X(REPORT_VALUE_SLOT,        READS,  RAW16,    NONE,    NONE) \
    X(REPORT_VALUE_NAME,        READS,  NAME16,   NONE,    NONE) \
    X(TRAJECTORY_SLOT,          READS,  RAW16,    NONE,    NONE) \
    X(TRAJECTORY_NAME,          READS,  NAME16,   NONE,    NONE) \
    X(INTERROGATE_NAMED_WHEN,   READS,  RAW16,    NAME16,  NONE) \
    X(SET_LOCAL_INTERNAL,       NONE,   RAW16,    NONE,    NONE) \
    X(TRUE,                     NONE,   NONE,     NONE,    NONE) \
    X(FALSE,                    NONE,   NONE,     NONE,    NONE) \
    X(INT_ZERO,                 NONE,   NONE,     NONE,    NONE) \
    X(INT_ONE,                  NONE,   NONE,     NONE,    NONE) \
    X(INT_CONST,                NONE,   CONST16,  NONE,    NONE) \
    X(IDIV,                     NONE,   NONE,     NONE,    NONE) \
    X(LOOP_ENTER,               DIAG,   NONE,     NONE,    NONE) \
    X(LOOP_STALL_NAMED,         READS,  JFWD16,   RAW16,   NONE) \
    X(LOOP_CAP_NAMED,           DIAG,   JFWD16,   RAW16,   NONE) \
    X(LOOP_ENTER_NAMED,         DIAG,   RAW16,    NONE,    NONE) \
    X(LOOP_EXIT_NAMED,          DIAG,   RAW16,    NONE,    NONE) \
    X(BINARY_LINE,              WRITES, RAW32,    NONE,    NONE) \
    X(BINARY_LINE_END,          WRITES, NONE,     NONE,    NONE)

typedef enum {
#define EIGS_ENUM(name, obs, a, b, c) OP_##name,
    EIGS_OPCODES(EIGS_ENUM)
#undef EIGS_ENUM
    OP_COUNT            /* sentinel — number of opcodes */
} OpCode;

/* #704: the bytecode ABI revision.
 *
 * Opcode NUMBERS are an ABI (see the append-only rule above) and so is
 * every operand's WIDTH — but only the numbers were ever guarded. v0.33.0
 * widened OP_LINE's operand 16->32 bits (#630) without renumbering anything,
 * so `test_opcode_abi.c`'s static asserts stayed green while every external
 * producer's chunks ran misaligned: ouroboros emitted empty output for all 44
 * parity programs at exit 0, and iLambdaAi's grading ladder silently lost its
 * top rung. Consumers pin a release, so their CI structurally cannot warn us
 * before the bump.
 *
 * So: an external producer stamps the revision it was BUILT against as element
 * 0 of the top-level descriptor, and vm_run_bytecode / sandbox_run refuse any
 * other value. A stale producer now gets a named error instead of executing
 * garbage.
 *
 * BUMP THIS whenever an opcode's number changes, an opcode is inserted
 * mid-enum, or any operand's width changes. (Appending a NEW opcode at the end
 * does not require a bump — existing chunks stay byte-identical.)
 *
 * The stamp must be a LITERAL in the producer. Do NOT expose this value as a
 * builtin for producers to read back: a producer that asks the runtime which
 * revision it speaks always matches, and the guard becomes decoration. */
#define EIGS_BYTECODE_ABI 1

/* ---- Inline cache for env name resolution ----
 * One entry per string constant, populated lazily by GET_NAME/SET_NAME/
 * SET_NAME_LOCAL on cache miss. Validates via:
 *   - starting_env identity (the frame's env at lookup time)
 *   - starting_env->binding_version unchanged (no shadow added)
 *   - the target version, plus the intervening parent's version for
 *     depth-two reads. Stores only use local and direct-parent hits. */
typedef struct {
    struct Env *starting_env; /* NULL = empty entry */
    uint64_t starting_ver;    /* #1674 round 2: 64-bit, matches Env.binding_version */
    uint64_t target_ver;
    uint64_t parent_ver;
    int      slot_idx;
    uint8_t  walk_depth;      /* 0 = local, 1 = parent, 2 = grandparent */
} EnvIC;

/* ---- Bytecode Chunk ---- */

/* #407: shared source blob for runtime-error caret excerpts. One blob per
 * compile unit (script, REPL line, eval'd string, imported module); the
 * root chunk and every nested function chunk hold a ref, so the excerpt
 * text outlives the caller's source buffer (REPL lines and eval strings
 * are freed while closures keep their chunks alive). Not a GC edge —
 * plain owned data like chunk->name. Refcount policy mirrors chunk
 * refcounts: atomic when g_vm_multithreaded. */
typedef struct EigsSrcBuf {
    int   refcount;
    char *text;
    char *file;                /* compiler-supplied source identity (#1651) */
    char *resolve_dir;         /* owned canonical containing-file directory;
                               * shared with nested functions, not a GC edge */
} EigsSrcBuf;

EigsSrcBuf *srcbuf_new(const char *text, const char *file);
void        srcbuf_incref(EigsSrcBuf *sb);
void        srcbuf_decref(EigsSrcBuf *sb);

typedef struct {
    int resume_offset;
    char *name;
} EigsMemberCall;

/* A compiler-verified recurrence. No AST, Value or environment is retained.
 * weight[0] multiplies the immediately preceding result. */
typedef struct {
    int order;
    int seed[4], weight[4];
    int bias, slope;
    uint64_t calls, steps;
} RecurrencePlan;

typedef struct EigsChunk {
    /* Lifetime: 1 creator ref (compile_ast caller, or the parent chunk's
     * functions[] slot for nested chunks) + 1 per live VAL_FN pointing at
     * this chunk (taken in OP_CLOSURE) + 1 per active call frame running
     * it. Atomic when g_vm_multithreaded, plain otherwise — same policy
     * as Value/env refcounts. */
    int      refcount;

    /* Only compiler-produced chunks may narrow history to armed names.
     * Descriptor chunks can request temporal history but conservatively
     * retain every name when it is requested. Tape output is independent. */
    uint8_t  compiler_scanned;
    uint8_t  observer_elided; /* no sampling ops in this read-free unit */
    /* #3109: 1 iff the pool holds a list, dict, byte buffer, numeric buffer
     * or text builder that OP_CONST hands to user code. Such a constant
     * belongs to the thread that built the chunk, and a function value
     * carries the chunk to any thread, so CONST checks the owner exactly as
     * a binding read does. The compiler's literal pages are not counted:
     * they are read only by the INDEX_GET emitted after them. */
    uint8_t  confined_consts;

    uint8_t *code;              /* bytecode array */
    int      code_len;
    int      code_cap;

    Value  **constants;         /* constant pool */
    uint32_t *const_hashes;     /* cached hashes for string constants */
    char    **const_interns;    /* interned pointers for string constants (NULL for non-str) */
    /* #1065: the intern table those pointers (and local_names[]) point into;
     * one ref held for the chunk's lifetime, taken in chunk_new. */
    struct EnvInternTable *intern_tbl;
    EnvIC   *env_ic;            /* IC entry per string constant (zeroed = empty) */
    int      const_count;
    int      const_cap;
    int     *const_dedup;       /* compile-time NUM/STR dedup index — open
                                 * addressing, slot = const index+1, 0=empty.
                                 * The linear dedup scan it replaces was 92%
                                 * of compile time on many-name programs
                                 * (#341). Rebuilt on grow; freed with the
                                 * chunk. */
    int      const_dedup_cap;   /* power of two; 0 until first NUM/STR add */

    int      cur_col;           /* compile-time cursor: column stamped into
                                 * cols[] by chunk_emit; maintained by
                                 * compile_node's save/set/restore. */

    int     *lines;             /* line number per bytecode offset */
    int      lines_len;
    int      lines_cap;
    int     *cols;              /* #407: 0-based column per bytecode offset
                                 * (the emitting AST node's col; 0 when
                                 * unknown). Same length/cap as lines[].
                                 * Compile-time only data, read on the
                                 * cold error path — never in dispatch. */
    /* Sparse diagnostic data. A null value has no record of which
     * field produced it once the arguments have been evaluated. */
    EigsMemberCall *member_calls;
    int member_call_count, member_call_cap;
    RecurrencePlan *recurrence; /* owned, null unless verified (#3240) */
    EigsSrcBuf *src;            /* #407: source text for caret excerpts;
                                 * shared across the unit's chunks. May be
                                 * NULL (no caret printed then). */

    struct EigsChunk **functions; /* nested function chunks */
    int      fn_count;
    int      fn_cap;

    char   **local_names;       /* local variable names (INTERNED, not owned -- #1063) */
    int      local_count;
    uint8_t *local_traced;      /* #1063: per slot, 1 iff THIS chunk interrogates
                                 * the name (prev of / what is x at / when).
                                 * The prev/history table is keyed by NAME
                                 * across all frames, so recording every slot
                                 * write of every function would let a callee's
                                 * same-named local rewrite the caller's `prev`
                                 * (dynamics__physics: frame_velocity's x vs
                                 * step's x). Name-routing already records a
                                 * local only in a function that interrogates
                                 * it; slot writes follow the same rule. NULL
                                 * (no array) = include all slots when
                                 * history is requested. */

    char    *name;              /* function name or "<module>" */
    uint8_t  module_scope_writes; /* imported entry chunk only: SET_FN_NAME_LOCAL
                                  * updates a nearer loop binding if present,
                                  * otherwise binds in the module entry env.
                                  * Nested functions retain function-local rules. */
    int      param_count;
    int      first_default;     /* slot index of first param with a default; ==
                                 * param_count when no defaults. Calls with
                                 * argc in [first_default, param_count] are
                                 * legal; missing tail slots are filled by the
                                 * body prologue via OP_DEFAULT_PARAM. */
    int      max_stack;         /* computed max stack depth */

    /* JIT — populated lazily on first frame push.
     * jit_state: 0 = untried, 1 = failed/unsupported, 2 = compiled,
     * 3 = supported but rejected because the code cache was full.
     * jit_code: callable native thunk (signature void(void)) when
     * jit_state == 2. The thunk runs a prefix of opcodes against g_vm
     * thread-local state and returns; the caller advances frame->ip by
     * jit_advance bytes. Keeping the ip math out of the thunk avoids
     * ~15 cycles of frame_count/sizeof_callframe arithmetic per call. */
    uint8_t  jit_state;
    int      jit_advance;
    void    *jit_code;
    uint8_t  jit_stop_op;       /* opcode that stopped the JIT prefix scan,
                                 * or OP_COUNT if scan ran to end of chunk */

    /* #366: body is a single pure accessor expression over param locals
     * (field/index gets + num arithmetic, ending in RETURN — set by
     * chunk_scan_leaf_accessor at compile time). Exactly-fed calls run
     * frameless against the caller's stack: no env take/rebind/park, no
     * frame push, no chunk refcount round-trip. Any runtime surprise
     * (type mismatch, out-of-range index) bails to the generic CALL
     * path before touching the stack, so error semantics are byte-
     * identical. */
    uint8_t  leaf_accessor;

    /* OSR — On-Stack Replacement. The from-zero JIT slot above only
     * helps chunks that get called repeatedly (exec_count gate) or do
     * enough loop iterations to trip back_edge_count over the iter
     * threshold *between* calls. A "one big function called once with
     * a hot inner loop" — e.g. gauntlet's top-level chunk — never
     * benefits because exec_count tops out at 1.
     *
     * OSR fixes that: while the chunk is mid-execution and a back-edge
     * fires for the Nth time, the JUMP_BACK handler asks the JIT for a
     * thunk that starts at the loop header (entry_offset) instead of
     * byte 0. The interpreter then jumps directly into native code,
     * skipping the prologue + everything before the loop header.
     *
     * jit_osr_state: 0 = untried, 1 = failed/unsupported, 2 = compiled.
     * jit_osr_entry_offset: bytecode offset the thunk begins at.
     * jit_osr_code: callable JitChunkFn when jit_osr_state == 2.
     * jit_osr_advance: bytes to add to frame->ip (which is at
     *   entry_offset at handoff time) after the thunk returns. */
    /* Stage 5g: one OSR slot per hot loop header, JIT_OSR_SLOTS max.
     * A single slot per chunk let whichever loop crossed the back-edge
     * threshold FIRST own native execution forever — bench_dmg_shape's
     * 65k-iteration setup loop pinned the slot and the 500k-iteration
     * main loop ran interpreted for good. The JUMP_BACK handler scans
     * for a slot matching the current loop header and allocates a free
     * one (compiling lazily) when the back-edge gate trips. Failed
     * offsets stay recorded (state 1) so they don't retry-storm.
     * state: 0 = free, 1 = failed/unsupported, 2 = compiled. */
    struct {
        uint8_t  state;
        uint8_t  stop_op;
        int      entry_offset;
        int      advance;
        int      short_at;     /* common bytecode exit, or -1 for mixed/deep */
        uint32_t short_exits;  /* saturates so a later full exit cannot hide a bail */
        void    *code;
    } jit_osr[JIT_OSR_SLOTS];

    /* Diagnostic: incremented on every frame entry (vm_run + both CALL
     * paths). Dumped at shutdown when EIGS_JIT_HOT=1 so we can correlate
     * chunk hotness with jit_state and the stop-opcode histogram. */
    uint64_t exec_count;

    /* Hotness: incremented on every interpreter back-edge (OP_JUMP_BACK)
     * while this chunk is the current frame's chunk. Captures internal
     * loop iterations so chunks that are *called* infrequently but
     * *iterate* heavily can still earn a JIT thunk (e.g. one-shot
     * top-level chunk or a worker function called <50× with hot inner
     * loops). u32 saturates at ~4.3B back-edges; on overflow the gate
     * still trips correctly because exec_count or saturation crosses
     * the threshold long before. */
    uint32_t back_edge_count;

    /* An uncaptured, exclusively owned call env can be parked on
     * single-threaded return. Fixed layouts keep parameter hashes and
     * binding_version so inline caches stay hot. A short dynamic tail
     * is stripped and the fixed prefix reindexed before parking.
     * Owned by the chunk; released in chunk_decref's destructor. */
    struct Env *env_cache;
} EigsChunk;

/* ---- Call Frame ---- */

/* Max `try` blocks live at once in a single frame. Both the compiler (source)
 * and TRY_BEGIN (untrusted chunks) reject going past it — see #726. */
#define MAX_TRY_HANDLERS 8

typedef struct {
    /* #743: the OWNED fields of a frame are exactly {env (iff owns_env),
     * chunk}; their init and release have a single definition in vm.c —
     * vm_callframe_init (every frame push) and callframe_release (declared
     * below, non-static for cross-TU use). callframe_release covers ALL
     * THREE saved-frame teardown loops: task_sched_thread_free and
     * task_do_kill (vm.c) and task_free (builtins.c). Add an owned field to
     * one of those two helpers, never to an individual teardown site. The
     * live-frame POP paths — the OP_RETURN family, vm_error_halt, and the
     * CHECK_ERROR unwind — deliberately inline the same drops because they
     * ALSO drain the operand-stack window and restore the per-frame
     * loop-stall globals (and OP_RETURN parks reusable envs / defers the
     * chunk ref to a -1 sentinel); a new owned field must be audited there
     * too. */
    EigsChunk *chunk;
    uint8_t   *ip;              /* instruction pointer */
    int        bp;              /* base pointer into value stack */
    Env       *env;             /* current env (may be loop-fresh child) */
    Env       *fn_env;          /* function's original env (for GET_LOCAL/SET_LOCAL) */
    Value     *closure_val;     /* the VAL_FN that was called */
    int        owns_env;        /* 1 if frame owns its env (free on return) */
    int        is_try;          /* 1 if any try handler active */
    /* Try handler stack (supports nested try/catch within a frame). The
     * compiler rejects source that nests deeper than MAX_TRY_HANDLERS; the
     * VM re-checks because untrusted chunks (vm_run_bytecode / sandbox_run)
     * reach TRY_BEGIN without going through the compiler at all (#726). */
    /* #871: unobs_depth is g_unobserved_depth as it stood when this handler
     * was registered. An error unwinding INTO the catch skips every
     * OP_UNOBSERVED_END between the raise and here, so without restoring it
     * the runtime depth stays elevated and the observer silently stops
     * recording for the rest of the process. */
    struct {
        uint8_t *catch_ip;
        int catch_bp;
        int unobs_depth;
        Env *env;  /* lexical environment active when TRY_BEGIN ran */
    } try_handlers[MAX_TRY_HANDLERS];
    int        try_count;       /* number of active try handlers */
    /* Saved loop-stall globals (so a callee's loops don't inherit caller's
     * accumulated stall count / iteration count). Scoped per call frame. */
    int        saved_stall_count;
    long long  saved_loop_iter;   /* #772: matches EigsState.loop_iterations */
    long long  saved_sandbox_loop_iter; /* #1906: old compiler-loop budget scope */
    int        call_argc;        /* args actually passed to this call; <= chunk->param_count.
                                  * Used by OP_DEFAULT_PARAM to decide if a slot was bound
                                  * by the caller or needs its default expression run. */
    uint32_t   call_serial;      /* #539 v2: per-thread monotonically increasing
                                  * frame-instance id, stamped at every frame push.
                                  * The tape's S records carry it so the stepper can
                                  * tell two invocations of the same function apart
                                  * (POD — rides the task save/restore memcpy). */
    int        ret_line;         /* #1424: the CALLER's current line when this frame was
                                  * pushed (g_vm.current_line, stamped by vm_callframe_init).
                                  * The OP_RETURN family and the JIT return helpers put it
                                  * back, so a raise in the caller's expression after the
                                  * call reports the caller's line, not the callee's last
                                  * one. Not an owned field (POD). */
} CallFrame;

/* SIGUSR1 safepoint renderer. Borrows the dumping thread's current scope and
 * innermost frame (NULL when frameless) for this call. Walks the module scope
 * under its shared lock; the frame and loop scopes belong to this thread. */
void eigs_observer_dump(Env *leaf, const CallFrame *frame);

/* #743: drop a saved frame's owned refs — env iff owns_env, then chunk. The
 * single release definition (see the CallFrame comment above for the owned-set
 * invariant); non-static so builtins.c's task_free reaches the same helper as
 * the two vm.c teardown loops. Live-frame POP paths do NOT use it. */
void callframe_release(CallFrame *f);

/* ---- VM State ---- */
/* Hosted VMs reserve stable addresses so saved C pointers and native
 * displacements survive growth. The OS supplies pages on first write. */
#define VM_DEFAULT_FRAMES 4096
#define VM_DEFAULT_SLOTS 65536
#if EIGENSCRIPT_FREESTANDING || defined(__EMSCRIPTEN__)
#define VM_FRAMES_MAX VM_DEFAULT_FRAMES
#else
#define VM_FRAMES_MAX 32768
#endif
#define VM_STACK_MAX (VM_FRAMES_MAX * 16)

typedef struct VM {
    EigsSlot   stack[VM_STACK_MAX];
    int        sp;
    CallFrame  frames[VM_FRAMES_MAX];
    int        frame_count;
    int        frame_capacity;
    int        slot_capacity;
    /* Native callers can nest vm_execute while no bytecode frame is live
     * (for example a builtin task entry invoking a user callback). */
    int        execute_depth;
    int        current_line;
    /* #1425: scratch for adjacent BINARY_LINE / binop / BINARY_LINE_END.
     * No call, jump or suspension lies inside a compiler-emitted scope. */
    int        binary_prev_line;
    int        binary_prev_trace_line;
    /* Back-pointer to the owning EigsThread, set in vm_init. Lets the
     * JIT reach EigsThread fields (e.g. unobserved_depth) via a single
     * `mov off_vm_owner(%rbx), %rax` instead of a TLS read at every
     * mid-thunk access — and the same encoding works on both Linux ELF
     * and Darwin/Mach-O (no platform-specific TLS sequence needed). */
    struct EigsThread *owner;
} VM;

/* ---- #408 cooperative task layer ------------------------------------
 * A Task is a reified VM context on the single OS thread — cooperatively
 * scheduled, deterministic by construction (no tape records: interleaving
 * is a pure function of program order). Increment 1a defines the full
 * struct; the copying-stack save-buffer fields (saved_*) are populated by
 * the suspend/resume surgery in increment 1b. Held refs (entry_fn/args/
 * result/error_value) keep their objects live under the trial-deletion
 * cycle collector automatically — a counted ref exceeds the collector's
 * internal edge count within U, exactly as ThreadHandle->fn does; no
 * special root registration needed (docs/internals/CLOSURE_CYCLE_GC.md). */
typedef enum {
    TASK_READY,       /* runnable, not started or between yields */
    TASK_RUNNING,     /* currently executing (== scheduler current) */
    TASK_SUSPENDED,   /* yielded/blocked with a live save-buffer (1b) */
    TASK_DONE,        /* returned normally */
    TASK_DEAD         /* died of an uncaught error */
} TaskState;

typedef struct Task {
    int        id;                 /* == handle-table id; 1-based */
    /* The handle-table GENERATION this task's slot was handed out at.
     * task_reap releases the slot, and handle_release is generation-checked,
     * so the reap must present the generation it was given or it would either
     * no-op (leaking the slot) or free a slot a LATER task_spawn now owns.
     * Public task ids pack this generation with the slot; scheduler queues
     * retain the raw slot because they never outlive the registered Task. */
    uint32_t   hgen;
    TaskState  state;
    int        started;            /* 0 until first scheduled (1b) */
    Value     *entry_fn;           /* owned VAL_FN/VAL_BUILTIN to run */
    Value    **args;               /* owned, deep-copied at spawn */
    int        argc;
    /* The task's base call env (1b), created at start from entry_fn's
     * closure with args bound. The base frame BORROWS it (owns_env=0), so
     * the Task owns it across suspend/resume; decref'd when the task ends
     * (or in task_free). NULL for main (task 0 runs on the global env). */
    struct Env *run_env;
    /* Copying-stack save-buffer — valid only while TASK_SUSPENDED (1b). */
    EigsSlot  *saved_stack;
    int        saved_stack_len;
    CallFrame *saved_frames;
    int        saved_frame_count;
    int        saved_current_line;
    /* Blocking join (1b): while this task is suspended in task_join, the id
     * of the task it waits on (0 = not joining). On resume the scheduler
     * writes the joinee's deep-copied result over the placeholder the
     * task_join builtin left on the stack top — a builtin can't return a
     * value it doesn't know yet — or re-raises the joinee's error. */
    int        join_target;
    uint32_t   join_target_gen; /* generation captured before the join suspended */
    /* Inc 2: unbounded FIFO mailbox of deep-copied messages (share-nothing,
     * Erlang-style — bounded/backpressure is a cheap later add). Circular
     * buffer; grows on demand. recv_blocked is 1 while this task is suspended
     * in task_recv on an empty mailbox — woken by task_send, delivered to the
     * stack top on resume (same placeholder mechanism as join). */
    Value    **mbox;
    int        mbox_head, mbox_count, mbox_cap;
    int        recv_blocked;
    /* Inc 3: virtual time. `sleeping` is 1 while this task is suspended in
     * task_sleep; `wake_at` is the virtual-clock value it becomes runnable at.
     * The clock is logical (discrete-event) — it never tracks wall time and
     * only jumps forward to the earliest sleeper when nothing else is runnable,
     * so sleeping stays deterministic-by-construction (no tape records). */
    int        sleeping;
    double     wake_at;
    /* Completion. */
    Value     *result;             /* owned, deep-copied on normal end */
    int        has_error;          /* died of an uncaught error */
    Value     *error_value;        /* owned diagnostic or thrown value */
    /* #493: set when a worker (id != 0) dies of an uncaught runtime error and
     * NOT yet observed by a task_join. Cleared once a joiner delivers/re-raises
     * the error (caught or not). A task killed via task_kill is a deliberate
     * teardown, not an uncaught error, so it never sets this. Any task left
     * with this at process exit makes the process exit non-zero — a
     * fire-and-forget worker's death must not silently green a run. */
    int        err_unobserved;
    /* #530: fire-and-forget. Set by task_detach; the task is reaped (freed +
     * handle slot released) the moment it finishes or is killed, instead of
     * lingering joinable until process exit. #1736: no join can observe a
     * detached task, so its uncaught death stops the program (task.c
     * sched_fatal_stop) instead of waiting for the exit gate above. */
    int        detached;
    /* #535: monotonic spawn stamp (scheduler counter; main is 0). The
     * same-instant sleeper-wake tie-break orders by THIS, never by handle
     * id — ids come from a rotating cursor and encode allocation history. */
    uint64_t   spawn_seq;
} Task;

/* Free a Task's held refs and the struct. Safe on any state; called by
 * handle_table_drain and (1b) by the scheduler on join/teardown. */
void task_free(Task *t);

/* #408 scheduler interface (1b). The task_* builtins (builtins.c) signal the
 * cooperative scheduler through these; the trampoline lives in vm.c, just
 * above the outermost vm_execute, so C-stack depth stays flat across any
 * number of task switches. Suspension is deterministic-by-construction — no
 * tape records. */
/* g_task_suspend_request (set by a suspending builtin, actioned at CASE(CALL))
 * is a per-thread bridge macro in eigenscript.h — #739: as a global it drove
 * other threads' CALL sites into a suspend they never asked for. */
void task_sched_on_spawn(int id);    /* enqueue a freshly spawned task, arm the scheduler */
void task_request_yield(void);       /* current task → tail of the ready queue */
int  task_request_join(int target, uint32_t gen); /* current task blocks on this exact handle */
void task_sched_thread_free(void);   /* release the scheduler at thread detach */
int  task_any_unobserved_error(void);/* #493: any worker died of an uncaught error and was never joined? */
void task_observe_error(void);       /* task_join consumed one scheduler-local death */
/* Inc 2 mailbox interface (builtins.c task_send/task_recv/task_try_recv/task_kill). */
int   task_deliver(int tid, Value *msg_owned); /* append msg (ownership taken); 1 sent / 0 dropped-to-dead */
int   task_mbox_has(void);           /* current task has a queued message? */
Value *task_mbox_pop(void);          /* pop current task's front message (owned ref) */
void  task_request_recv(void);       /* current task blocks awaiting a message */
int   task_do_kill(int tid);         /* deterministic teardown of `tid`; 0 = bad target */
int   task_do_detach(int tid);       /* #530: mark fire-and-forget (reap at finish); 0 = main/unknown; -1 = #1736 stop raised */
/* Inc 3 virtual time (builtins.c task_sleep). */
void   task_request_sleep(double ticks); /* current task sleeps until virtual now + ticks */
int64_t task_current_id(void);            /* public running task id; 0 = main — task_self (#526) */
int64_t task_handle_pack(int id, uint32_t gen); /* exact numeric public id */
int    task_handle_unpack(int64_t packed, int *id, uint32_t *gen);
/* Inc 4 seeded scheduling strategy (builtins.c task_sched_seed). */
void   task_sched_set_seed(int64_t seed); /* install a seed → seeded pick; ensures the scheduler */

/* #3116: the environments a cooperative task holds outside the running
 * slice, as roots for weak reads. Slot 0 is this thread's main task, any
 * other slot a handle-table task of generation `gen`. Entry 0 is the task's
 * run env, entry 2i+1 / 2i+2 saved frame i's env / fn_env (suspended tasks
 * only). task_weak_root_count is 0 when the slot holds no such task. */
int task_weak_root_count(int slot, uint32_t gen);
struct Env *task_weak_root(int slot, uint32_t gen, int k);

/* ---- Public API ---- */

/* Chunk lifecycle */
EigsChunk *chunk_new(const char *name);
void       chunk_free(EigsChunk *chunk);   /* alias of chunk_decref */
void       chunk_incref(EigsChunk *chunk);
void       chunk_decref(EigsChunk *chunk);
int        chunk_add_constant(EigsChunk *chunk, Value *val);
int        chunk_add_constant_positional(EigsChunk *chunk, Value *val);
int        chunk_add_literal_page(EigsChunk *chunk, Value *page);
void       chunk_emit(EigsChunk *chunk, uint8_t byte, int line);
void       chunk_emit_u16(EigsChunk *chunk, uint16_t val, int line);
void       chunk_emit_u32(EigsChunk *chunk, uint32_t val, int line);
int        chunk_emit_jump(EigsChunk *chunk, uint8_t op, int line);
void       chunk_patch_jump(EigsChunk *chunk, int offset, int operand_bytes);
int        chunk_add_function(EigsChunk *chunk, EigsChunk *fn);
void       chunk_scan_leaf_accessor(EigsChunk *chunk);  /* #366 */
void       chunk_disassemble(EigsChunk *chunk, const char *label);
/* #915: 1 if anything in this chunk (or a nested function chunk) can READ
 * observer state — a reader opcode, or an observer-read builtin name in the
 * constant pool (aliasing: `local r is report` emits no reader opcode).
 * Conservative in one direction only: every unclear case answers 1. Drives
 * the observer gate, so a wrong 0 is silently-wrong observer results. */
int        chunk_reads_observer(const EigsChunk *chunk);
/* First reader in scan order, or NULL. The returned spelling is static. */
const char *chunk_observer_reader(const EigsChunk *chunk, int *line);
/* #915: the opcode half alone — true if the chunk contains ANY reader opcode,
 * with no reachability question asked. Recurses into functions[]. Used by
 * chunk_reads_observer and by the descriptor sites (vm_run_bytecode /
 * sandbox_run), which ARM the observer before running rather than asking the
 * finer question "can the read reach the HOST's history" — three static
 * guards for that were tried and each broke either the self-hosting bridge or
 * its own fixture; the residual is filed as #1027. (A prior version of this
 * comment named a chunk_reads_host_observer function that never existed —
 * a comment is load-bearing, and this one sent a reader hunting a phantom.) */
/* Includes conservative readers. Use this predicate for all liveness scans. */
int        opcode_is_observer_reader(uint8_t op);
int        chunk_has_reader_opcode(const EigsChunk *chunk);
/* #915: hand every STRING-LITERAL `load_file` target (is_import=0) and every
 * `import NAME` target (is_import=1, #1046) in this chunk to `visit`.
 * Returns 1 if the unit is OPAQUE — it uses the name `load_file` in any shape
 * this scan does not recognize. An opaque unit must be treated as observing.
 * This does NOT check resolver parity between compile time and run time; that
 * is enforced at the load itself (builtin_load_file / OP_IMPORT). See the
 * definition. */
int        chunk_scan_static_loads(const EigsChunk *chunk,
                                   void (*visit)(const char *path, int is_import,
                                                 int line, void *ud),
                                   void *ud, int *opaque_line);
const char *op_name(uint8_t op);
/* Verify an assembled (untrusted) chunk's bytecode is in-bounds before the VM
 * runs it. Returns 1 if safe to execute, 0 if it must be rejected. */
int        chunk_verify(EigsChunk *chunk);
/* Diagnostic form used at descriptor boundaries. On rejection, writes the
 * verifier's reason to why (when non-NULL). */
int        chunk_verify_reason(EigsChunk *chunk, char *why, size_t whyn);
/* EIGS_VERIFY_SELF=1 gate: assert the C compiler's own output satisfies
 * chunk_verify (including the stack-height pass), or exit 70 naming the chunk
 * and the reason. Called from compile_ast; see chunk.c for the rationale. */
void       chunk_verify_self_check(EigsChunk *chunk, const char *unit);
/* #831: arm history recording for the temporal opcodes an assembled chunk
 * contains (the compiler's source scan, replayed over verified bytecode).
 * Only call on a chunk tree chunk_verify accepted. */
void       chunk_arm_temporal(const EigsChunk *chunk);
/* True when a verified chunk tree can read the thread-wide temporal history.
 * Sandboxes reject such chunks until history storage is sandbox-local. */
int        chunk_reads_shared_temporal(const EigsChunk *chunk);

/* Compiler */
EigsChunk *compile_ast(ASTNode *ast, Env *env, const char *src,
                       const char *file);

/* Sandbox loop-iteration cap (0 = default 100M). Set by builtin_sandbox_run.
 * Per-thread bridge macro in eigenscript.h (#739). */

/* Async abort seam: embedder-registered flag polled on every loop
 * back-edge — interpreter AND JIT (#410) — see the definition in vm.c and
 * eigs_set_abort_flag in eigs_embed.h. NEVER NULL: unregistered points at
 * the always-zero sentinel below so both tiers poll with one deref. */
extern volatile int *g_vm_abort_flag;
extern volatile int g_vm_abort_never;

/* #292: sandbox allocation budget. Set by builtin_sandbox_run; size-controlled
 * allocators call sandbox_charge() before allocating. Returns 1 if the charge
 * fits (and commits it), 0 if it would exceed the budget (after raising a
 * catchable runtime_error). Also checks fuzz and process budgets when armed.
 *
 * g_sandbox_active / _bytes_used / _byte_max are per-thread bridge macros in
 * eigenscript.h (#739): as process globals, two states running concurrently
 * (ext_http, one state per connection) shared one budget and one active
 * flag. */
int sandbox_charge(size_t bytes);
/* #3145: the heap cap check alone (no sandbox/fuzz budget); 0 polls a
 * pending crossing. Returns 0 after raising `limit`. */
int vm_heap_charge(size_t bytes);
/* Report a refused heap reservation after releasing any caller locks. */
void vm_heap_refused(void);
/* The byte reader and replay both hold the input until the last double
 * is written. Even an empty buffer owns one cell. */
static inline int vm_charge_byte_buffer(size_t count) {
    size_t stride = 1 + sizeof(double);
    if (!count) return vm_heap_charge(sizeof(Value) + sizeof(double));
    return vm_heap_charge(count > (SIZE_MAX - sizeof(Value)) / stride
                          ? SIZE_MAX : sizeof(Value) + count * stride);
}
void vm_heap_settle_catch(void);

/* Every user-function entry checks before making an env, task or worker.
 * The caller counts arguments after applying its own spread rules. Only a
 * short call needs the bytecode prologue's required-parameter count.
 * Single-parameter calls retain their whole-list binding (#733). */
int vm_check_mismatched_arity(const Value *fn, int argc, int line) __attribute__((noinline));
static inline int vm_check_arity(const Value *fn, int argc, int line) {
    int pc = fn->data.fn.param_count;
    if (pc < 2) return 1;
    if (argc == pc) return 1;
    return vm_check_mismatched_arity(fn, argc, line);
}

/* VM execution */
Value     *vm_execute(EigsChunk *chunk, Env *env);
/* Shared sandbox dispatch accounting; public for the focused boundary unit. */
int        vm_sandbox_work_charge(uint64_t amount);
/* #997: vm_execute with an explicit caller-supplied argument count, so an
 * under-arity entry from spawn / task_spawn / a builtin callback still lets
 * the callee's default-parameter prologue fire. vm_execute passes
 * chunk->param_count (every slot supplied), which is right for module-level
 * and handler entries and wrong for those three. */
Value     *vm_execute_argc(EigsChunk *chunk, Env *env, int call_argc);

/* Phase 5: free the per-thread VM struct. Called by eigs_thread_detach
 * so the heap-allocated VM (~1MB) doesn't leak. Safe on a thread whose
 * VM was never lazily initialized. */
struct EigsThread;
void       vm_thread_destroy(struct EigsThread *th);

/* Phase 9: zero the hot dict/loop-iter caches that stay __thread on
 * this OS thread, so a state attach on a recycled thread starts clean. */
void       vm_thread_reset_caches(void);

#include <limits.h>
#include <math.h>

/* Shared by the VM's subscript paths, native OP_DISPATCH and the dispatch
 * builtin (#1849): one integrality-and-range predicate, not one per site. */
/* Integer-valued test for a subscript index: an exact integer (2.0) returns 1
 * and is written to *out; a fractional value (2.5) — or one from float drift
 * (2.9999998) — returns 0 so the caller can raise "index must be an integer"
 * instead of silently truncating. Pure predicate, no side effects: the raise
 * lives at the handling site so a target the fast path doesn't own (string,
 * dict) falls through to the slow path and is diagnosed exactly once. An
 * integral double outside the C int range is clamped to the nearest endpoint.
 * That preserves the predicate's compact
 * interface while sending it through the caller's ordinary out-of-range path;
 * critically, Phase2's exact signed-int64 check happens before either cast.
 * A fractional, non-finite or out-of-int64 float is a value refusal (N5);
 * an exact int64 outside the C index domain takes main's range-error path.
 * num_to_i64_exact forwards to the shared out-of-line exact core.
 * Negatives pass here and fail the usual range check downstream, unchanged. */
/* The vm.c body owns the addressed int64 scratch, outside hot dispatch. */
int vm_index_is_int(double d, int *out) __attribute__((noinline, cold));

#endif /* EIGENSCRIPT_VM_H */
