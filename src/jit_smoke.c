/*
 * JIT executable-cache and native EnvIC store smoke tests.
 *
 * Allocates a code cache, emits a thunk returning a known int64, seals
 * the cache (RW -> RX), invokes the thunk, and asserts the result. Run
 * directly after `make jit-smoke` to confirm the platform allows
 * executable mmap regions and the chosen calling convention works.
 * Synthetic Env fixtures also execute entry and OSR SET_NAME thunks
 * produced by the production emitter, with receipt-only helper fallback.
 * Zero-initialized synthetic states deliberately leave diagnostic flags off
 * so native-path fixtures are independent of the caller's environment.
 */
#include "jit.h"
#include "eigenscript.h"
#include "vm.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Use the real public layouts and this executable's TLS offset. Dict
 * emitters are not exercised here, so their private cache stays disabled. */
void eigs_jit_get_layout(EigsJitLayout *out) {
    memset(out, 0, sizeof *out);
    out->off_thread_vm = offsetof(EigsThread, vm);
    out->off_thread_unobserved_depth = offsetof(EigsThread, unobserved_depth);
    out->off_vm_owner = offsetof(VM, owner);
    out->off_thread_state = offsetof(EigsThread, state);
    out->off_state_obs_needed = offsetof(EigsState, obs_needed);
    out->off_thread_exit_scope = offsetof(EigsThread, exit_scope);
    out->off_exit_scope_latched = offsetof(EigsExitScope, latched_storage);
    out->off_sp = offsetof(VM, sp);
    out->off_stack = offsetof(VM, stack);
    out->off_frame_count = offsetof(VM, frame_count);
    out->off_frames = offsetof(VM, frames);
    out->off_current_line = offsetof(VM, current_line);
    out->off_callframe_ip = offsetof(CallFrame, ip);
    out->off_callframe_fn_env = offsetof(CallFrame, fn_env);
    out->sizeof_callframe = sizeof(CallFrame);
    out->off_env_values = offsetof(Env, values);
    out->off_env_count = offsetof(Env, count);
#if defined(__x86_64__) && !defined(__APPLE__)
    void *tp;
    __asm__ __volatile__("mov %%fs:0, %0" : "=r"(tp));
    out->eigs_current_tpoff = (long)((char *)&eigs_current - (char *)tp);
#endif
}

/* Darwin/Mach-O TLV-aware prologue helper for the synthetic thread. */
void *eigs_jit_load_eigs_current(void) { return eigs_current; }

/* Phase 5: jit_module_shutdown reads eigs_current to decide whether
 * to flush stats — the fixture clears it after destroying its cache. */
__thread EigsThread *eigs_current = NULL;

/* Stage 4c references &free_value as an immediate in the decref emitter,
 * so the linker needs a definition. Synthetic heap values keep a
 * fixture reference throughout the native call. */
void free_value(Value *v) { (void)v; }
/* A wide integer literal must retain the existing constant, never
 * allocate a new box while generating the thunk. */
Value *make_int(int64_t n) {
    fprintf(stderr, "unexpected allocation of int %" PRId64 " in JIT smoke\n", n);
    abort();
}
/* #728: the decref tail also bakes &gc_note_possible_root (the #307
 * possible-cycle-root hook arm). Lives in eigenscript.c for real. */
void gc_note_possible_root(Value *v) { (void)v; }

/* Stage 5b references &g_trace_hist as an immediate in the SET-name
 * inline trace gate. Lives in trace.c in the real binary. */
int g_trace_hist_storage = 0;
int g_trace_obs_hist_storage = 0;   /* #972: emit_obs_gate_test bakes its address */
/* OP_LINE asks trace.c for the current thread's flat stamp address. */
static int g_trace_current_line_smoke = 0;
int *trace_current_line_addr(void) { return &g_trace_current_line_smoke; }
int g_trace_enabled_storage = 0;
void trace_line(int line) { (void)line; }
/* #410: the back-edge abort poll bakes &g_vm_abort_flag (vm.c). Never NULL
 * there; the smoke stub mirrors the sentinel shape. */
static volatile int g_smoke_abort = 0;
volatile int *g_vm_abort_flag = &g_smoke_abort;

/* Stage 5d computes the dict-cache hash at compile time via
 * env_hash_name (eigenscript.c). The smoke binary never reaches the
 * LOCAL_DOT emitters, but the linker needs a definition. */
#include <stdint.h>
uint32_t env_hash_name(const char *name) { (void)name; return 0; }

/* Diagnostic histogram in jit_module_shutdown references op_name from
 * chunk.c. The smoke binary never triggers the histogram path because
 * EIGS_JIT_STOPS is not set, but the linker still needs a definition. */
const char *op_name(uint8_t op) { return op == OP_GET_LOCAL ? "GET_LOCAL" : "?"; }

/* Stage 4k references &jit_helper_get_name as an immediate in the
 * OP_GET_NAME emitter. Smoke test never invokes that emitter, but
 * the linker needs a definition. */
struct EigsChunk;
void jit_helper_get_name(struct EigsChunk *chunk, int idx) {
    (void)chunk; (void)idx;
}

/* Receipt-only helper: controlled statuses test the production emitter's
 * call/bailout ABI without running a language error or changing runtime state. */
static struct { int status, calls, bad; } index_receipt;
int jit_helper_local_idx_get(int slot, int idx) {
    VM *vm = eigs_current->vm;
    index_receipt.calls++;
    if (slot != 0 || idx != 0 || vm->sp != 0) index_receipt.bad++;
    vm->stack[vm->sp++] = index_receipt.status ? slot_null() : slot_from_f64(42);
    return index_receipt.status;
}

/* Stage 4m: same shape — emitter takes &jit_helper_local_dot_get as an
 * immediate. Smoke binary never invokes the emit path. */
int jit_helper_local_dot_get(struct EigsChunk *chunk, int slot, int name_idx) {
    (void)chunk; (void)slot; (void)name_idx; return 0;
}

/* Stage 4o: same shape — emitter takes &jit_helper_observe_assign{,_local}
 * as immediates. Smoke binary never invokes those emit paths. */
void jit_helper_observe_assign(struct EigsChunk *chunk, int name_idx) {
    (void)chunk; (void)name_idx;
}
void jit_helper_observe_assign_local(int slot) {
    (void)slot;
}
/* #262 Phase-3 C.2: slot-keyed observer op helpers (linker-immediate stubs). */
int jit_helper_report_slot(int slot) { (void)slot; return 0; }
void jit_helper_observe_name_post(struct EigsChunk *chunk, int name_idx) {
    (void)chunk; (void)name_idx;
}

/* Controlled reader statuses exercise the production emitter without
 * constructing containers, raising runtime errors, or executing a language
 * program. These receipts cover only the helper-call/exit ABI. */
static struct {
    uint8_t *ip;
    int kind, status, calls, bad;
} reader_receipt;
int jit_helper_iter_next(void) {
    VM *vm = eigs_current->vm;
    reader_receipt.calls++;
    if (reader_receipt.kind != 1 || vm->sp != 1 ||
        SLOT_F64_RAW(vm->stack[0]) != 0 || vm->frames[0].ip != reader_receipt.ip ||
        vm->current_line != 71)
        reader_receipt.bad++;
    if (reader_receipt.status != 1)
        vm->stack[vm->sp++] = slot_from_f64(reader_receipt.status ? 0 : 42);
    return reader_receipt.status;
}
/* The emission tests require actual inline execution. A helper exit is
 * deliberately a bail so it cannot substitute for an inline result. */
int jit_helper_integer_pair(int op) { (void)op; return 0; }
/* The buffer fixtures count helper calls without touching the stack.
 * This distinguishes actual native reads/stores from helper fallbacks. */
static int buffer_calls = -1;
int jit_helper_index_get(void) {
    if (buffer_calls >= 0) { buffer_calls++; return 0; }
    VM *vm = eigs_current->vm;
    reader_receipt.calls++;
    if (reader_receipt.kind != 0 || vm->sp != 2 ||
        SLOT_F64_RAW(vm->stack[0]) != 0 || SLOT_F64_RAW(vm->stack[1]) != 1 ||
        vm->frames[0].ip != reader_receipt.ip || vm->current_line != 71)
        reader_receipt.bad++;
    vm->sp -= 2;
    vm->stack[vm->sp++] = slot_from_f64(reader_receipt.status ? 0 : 42);
    return reader_receipt.status;
}
void jit_helper_index_set(void) {
    if (buffer_calls >= 0) buffer_calls++;
}
/* Remaining Stage 4q/4v helpers are linker-immediate stubs. */
int jit_helper_loop_stall_check(uint16_t counter_depth) { (void)counter_depth; return 1; }
int jit_helper_loop_cap_check(uint16_t counter_depth) { (void)counter_depth; return 1; }
void jit_helper_loop_enter(uint16_t counter_depth) { (void)counter_depth; }
void jit_helper_loop_exit(uint16_t counter_depth) { (void)counter_depth; }
/* Receipt only: never resolves a name or writes a binding. A helper visit
 * must occur with every synthetic binding still untouched. */
static struct {
    EigsChunk *chunk;
    EigsSlot *values;
    int *counts;
    uint8_t *ip;
    int calls, bad;
} store_receipt;
void jit_helper_set_name(struct EigsChunk *chunk, int idx) {
    store_receipt.calls++;
    if (chunk != store_receipt.chunk || idx != 0 || g_vm.sp != 3 ||
        SLOT_F64_RAW(g_vm.stack[0]) != 42 || SLOT_F64_RAW(g_vm.stack[1]) != 0 ||
        SLOT_F64_RAW(g_vm.stack[2]) != 1 || g_vm.frames[0].ip != store_receipt.ip)
        store_receipt.bad = 1;
    for (int i = 0; i < 3; i++) {
        if (SLOT_F64_RAW(store_receipt.values[i]) != 10 + i ||
            store_receipt.counts[i] != 17)
            store_receipt.bad = 1;
    }
}
void jit_helper_set_name_local(struct EigsChunk *chunk, int idx) { (void)chunk; (void)idx; }
void jit_helper_set_fn_name_local(struct EigsChunk *chunk, int idx) { (void)chunk; (void)idx; }
void jit_helper_set_local(struct EigsChunk *chunk, int slot) { (void)chunk; (void)slot; }
void jit_helper_local_dot_set(struct EigsChunk *chunk, int slot, int name_idx) {
    (void)chunk; (void)slot; (void)name_idx;
}
void jit_helper_dot_get(struct EigsChunk *chunk, int name_idx) {
    (void)chunk; (void)name_idx;
}
void jit_helper_dot_set(struct EigsChunk *chunk, int name_idx) {
    (void)chunk; (void)name_idx;
}
int jit_helper_local_idx_dot_get(struct EigsChunk *chunk, int slot,
                                 int list_idx, int name_idx) {
    (void)chunk; (void)slot; (void)list_idx; (void)name_idx; return 0;
}

/* Stages 4r / 4s / 4t / 5f: OP_CALL / OP_RETURN / OP_RETURN_NULL
 * helpers, same unreachable-stub story. */
int jit_helper_call(struct EigsChunk *chunk, int argc, int resume_off) {
    (void)chunk; (void)argc; (void)resume_off; return 1;
}
void jit_helper_return(void) { }
void jit_helper_return_null(void) { }

/* Stage 4u: jit.c references chunk_disassemble in its EIGS_JIT_DUMP_PREFIX
 * diagnostic path. Smoke binary never sets that env var, so the call is
 * unreachable. */
struct EigsChunk;
void chunk_disassemble(struct EigsChunk *chunk, const char *label) {
    (void)chunk; (void)label;
}

static int run_case(int64_t expected) {
    EigsJitCache *jc = jit_cache_new(1);
    if (!jc) {
        fprintf(stderr, "FAIL: jit_cache_new\n");
        return 1;
    }
    JitConstFn fn = jit_emit_const_return(jc, expected);
    if (!fn) {
        fprintf(stderr, "FAIL: jit_emit_const_return\n");
        jit_cache_free(jc);
        return 1;
    }
    if (jit_cache_seal(jc) != 0) {
        fprintf(stderr, "FAIL: jit_cache_seal\n");
        jit_cache_free(jc);
        return 1;
    }
    int64_t got = fn();
    int rc = 0;
    if (got != expected) {
        fprintf(stderr, "FAIL: expected %" PRId64 ", got %" PRId64 "\n",
                expected, got);
        rc = 1;
    } else {
        printf("ok  const_return(%" PRId64 ") = %" PRId64
               "  [%zu bytes emitted]\n",
               expected, got, jit_cache_used(jc));
    }
    jit_cache_free(jc);
    return rc;
}

#if EIGS_JIT_ENABLED
/* Each tiny thunk ends in x86 RET and is emitted into a fresh, zero-filled
 * part of the mapping. Read its extent independently of the allocation
 * cursor. The 1 KiB window fits within this fixture's private arena. */
static size_t fresh_thunk_bytes(const uint8_t *code) {
    size_t n = 1024;
    while (n && code[n - 1] == 0) n--;
    return n && code[n - 1] == 0xc3 ? n : 0;
}
#endif

static int run_cache_tail_cases(void) {
#if EIGS_JIT_ENABLED
    EigsState *state = calloc(1, sizeof *state);
    EigsThread *thread = calloc(1, sizeof *thread);
    VM *vm = calloc(1, sizeof *vm);
    if (!state || !thread || !vm) {
        free(vm); free(thread); free(state);
        fprintf(stderr, "FAIL: cache-tail fixture allocation\n");
        return 1;
    }
    thread->state = state;
    thread->vm = vm;
    vm->owner = thread;
    eigs_current = thread;
    state->jit_entry_threshold = 1;
    thread->jit_cache = jit_cache_new(256);

    uint8_t code[] = {OP_NUM_ZERO, OP_NUM_ONE, OP_NULL, OP_POP};
    EigsChunk live = {.code = code, .code_len = sizeof code, .exec_count = 1};
    uint8_t *base = jit_cache_alloc(thread->jit_cache, 0);
    int rc = 1;
    jit_try_compile_chunk(&live);
    if (!base || live.jit_state != 2 || live.jit_code != base) {
        fprintf(stderr, "FAIL: cache-tail entry did not compile at base\n");
        goto done;
    }
    size_t entry = fresh_thunk_bytes(base);
    size_t used = jit_cache_used(thread->jit_cache);
    if (!entry || used != entry) {
        fprintf(stderr, "FAIL: cache-tail entry emitted=%zu used=%zu\n", entry, used);
        goto done;
    }
    jit_try_compile_chunk_osr(&live, 1, 0);
    if (live.jit_osr[0].state != 2 || live.jit_osr[0].code != base + entry) {
        fprintf(stderr, "FAIL: cache-tail OSR did not reuse the entry tail\n");
        goto done;
    }
    size_t osr = fresh_thunk_bytes(base + entry);
    used = jit_cache_used(thread->jit_cache);
    if (!osr || used != entry + osr) {
        fprintf(stderr, "FAIL: cache-tail entry=%zu OSR=%zu used=%zu\n", entry, osr, used);
        goto done;
    }

    /* Each NEG needs two bailout patches. The 129th refuses the
     * reservation after the preceding body has been written. */
    uint8_t busy[1 + 129];
    busy[0] = OP_NUM_ONE;
    memset(busy + 1, OP_NEG, sizeof busy - 1);
    for (int i = 0; i < 3; i++) {
        EigsChunk refused = {.code = busy, .code_len = sizeof busy, .exec_count = 1};
        jit_try_compile_chunk(&refused);
        jit_unregister_chunk(&refused);
        if (refused.jit_state != 1 || refused.jit_code || !base[used] ||
            jit_cache_used(thread->jit_cache) != used) {
            fprintf(stderr, "FAIL: cache-tail abort %d state=%d used=%zu expected=%zu\n",
                    i + 1, refused.jit_state, jit_cache_used(thread->jit_cache), used);
            goto done;
        }
        vm->sp = 0;
        jit_call(live.jit_code);
        if (vm->sp != 2 || vm->stack[0].u != slot_from_f64(0).u ||
            vm->stack[1].u != slot_from_f64(1).u) {
            fprintf(stderr, "FAIL: cache-tail entry call after abort %d\n", i + 1);
            goto done;
        }
    }
    /* The new OSR slot must start at the failed body's address. Both
     * old thunks and the newly published one still run after resealing. */
    jit_try_compile_chunk_osr(&live, 1, 1);
    if (live.jit_osr[1].state != 2 || live.jit_osr[1].code != base + used ||
        jit_cache_used(thread->jit_cache) != used + osr) {
        fprintf(stderr, "FAIL: cache-tail OSR did not reuse the aborted reservation\n");
        goto done;
    }
    vm->sp = 0;
    jit_call(live.jit_code);
    jit_call(live.jit_osr[0].code);
    jit_call(live.jit_osr[1].code);
    if (vm->sp != 4 || vm->stack[0].u != slot_from_f64(0).u ||
        vm->stack[1].u != slot_from_f64(1).u || vm->stack[2].u != slot_from_f64(1).u ||
        vm->stack[3].u != slot_from_f64(1).u) {
        fprintf(stderr, "FAIL: cache-tail entry and OSR calls after reuse\n");
        goto done;
    }
    printf("Cache-tail smoke: entry=%zu OSR=%zu retained_after_three_aborts=%zu "
           "after_reuse=%zu\n", entry, osr, used, jit_cache_used(thread->jit_cache));
    rc = 0;
done:
    jit_unregister_chunk(&live);
    jit_thread_destroy(thread);
    eigs_current = NULL;
    free(vm); free(thread); free(state);
    return rc;
#else
    printf("Cache-tail smoke: SKIP (native JIT unavailable).\n");
    return 0;
#endif
}

static int store_checks;
static int store_assert(int ok, const char *mode, const char *row,
                        const char *expr) {
    store_checks++;
    if (!ok) fprintf(stderr, "FAIL native_store %s/%s assertion: %s\n",
                     mode, row, expr);
    return !ok;
}
#define STORE_ASSERT(expr) \
    (rc |= store_assert((expr), mode, row, #expr))

/* No runtime env construction, builtin registration, or language execution:
 * only inert local Env/IC fixtures drive the actual production emitter. */
static int run_store_cases(void) {
    int rc = 0, rows = 0, native = 0, helpers = 0;
    const char *mode = "setup", *row = "allocation";
    EigsState *state = calloc(1, sizeof *state);
    EigsThread *thread = calloc(1, sizeof *thread);
    VM *vm = calloc(1, sizeof *vm);
    STORE_ASSERT(state && thread && vm);
    if (rc) { free(vm); free(thread); free(state); return rc; }
    thread->state = state;
    thread->vm = vm;
    vm->owner = thread;
    eigs_current = thread;
    state->jit_entry_threshold = 1;
    state->jit_iter_threshold = 1;
    Env env[3] = {{0}}; /* start, ordinary parent, protected inert parent */
    EigsSlot values[3];
    int counts[3];
    for (int i = 0; i < 3; i++) {
        env[i].values = &values[i];
        env[i].assign_counts = &counts[i];
        env[i].count = env[i].capacity = 1;
        env[i].binding_version = 100 + i;
    }
    state->builtin_env = &env[2]; /* constant for both compiled thunks */
    static const struct {
        const char *name;
        int parent;
        uint8_t depth;
        int fault, helper;
    } cases[] = {
        {"ordinary",       1, 1, 0, 0},
        {"protected",      2, 1, 0, 1},
        {"ordinary-again", 1, 1, 0, 0},
        {"depth-zero",     2, 0, 0, 0},
        {"null-parent",   -1, 1, 0, 1},
        {"stale-identity", 1, 1, 1, 1},
        {"stale-start",    1, 1, 2, 1},
        {"stale-target",   1, 1, 3, 1},
        /* #1674 round 2: binding_version / EnvIC.*_ver are 64-bit. These two
         * rows set the IC version to match in the LOW 32 bits but differ in the
         * HIGH 32 (fault 4 = starting_ver, fault 5 = target_ver). The emitted
         * load+compare MUST be 64-bit (REX.W) and MISS → helper. An emitter that
         * dropped REX.W would truncate to the matching low 32 bits and wrongly
         * HIT (storing into the slot, helper not called) — this row catches that
         * silent-wrong regression, which small-valued rows cannot. */
        {"wide-start",     1, 1, 4, 1},
        {"wide-target",    1, 1, 5, 1},
    };
    uint8_t code[] = {OP_NULL, OP_POP, OP_NUM_ZERO, OP_NUM_ONE,
                      OP_SET_NAME, 0, 0};
    char *names[] = {"inert_slot"};
    EnvIC ic = {0};
    EigsChunk chunk = {0};
    chunk.const_count = 1;
    chunk.const_interns = names;
    chunk.env_ic = &ic;
    chunk.exec_count = 1;
    for (int osr = 0; osr < 2; osr++) {
        mode = osr ? "osr" : "entry";
        row = "compile";
        chunk.code = code + (osr ? 0 : 2);
        chunk.code_len = osr ? sizeof code : sizeof code - 2;
        int entry = osr ? 2 : 0;
        if (osr) jit_try_compile_chunk_osr(&chunk, entry, 0);
        else jit_try_compile_chunk(&chunk);
        void *thunk = osr ? chunk.jit_osr[0].code : chunk.jit_code;
        STORE_ASSERT((osr ? chunk.jit_osr[0].state : chunk.jit_state) == 2);
        STORE_ASSERT(thunk != NULL);
        if (!thunk) break;
        for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
            row = cases[c].name;
            for (int i = 0; i < 3; i++) {
                values[i] = slot_from_f64(10 + i);
                counts[i] = 17;
            }
            env[0].parent = cases[c].parent < 0 ? NULL : &env[cases[c].parent];
            int target = cases[c].depth ? cases[c].parent : 0;
            ic.starting_env = cases[c].fault == 1 ? &env[1] : &env[0];
            ic.starting_ver = env[0].binding_version + (cases[c].fault == 2);
            if (cases[c].fault == 4) ic.starting_ver += EIGS_NARROW(uint64_t, 1) << 32; /* high-32 differ */
            ic.target_ver = target < 0 ? 0 : env[target].binding_version;
            ic.target_ver += cases[c].fault == 3;
            if (cases[c].fault == 5) ic.target_ver += EIGS_NARROW(uint64_t, 1) << 32;   /* high-32 differ */
            ic.walk_depth = cases[c].depth;
            ic.slot_idx = 0;
            vm->sp = 1;
            vm->stack[0] = slot_from_f64(42);
            vm->stack[1] = vm->stack[2] = slot_null();
            vm->frame_count = 1;
            vm->frames[0].chunk = &chunk;
            vm->frames[0].env = vm->frames[0].fn_env = &env[0];
            vm->frames[0].ip = chunk.code + entry;
            chunk.jit_advance = chunk.jit_osr[0].advance = -99;
            store_receipt.chunk = &chunk;
            store_receipt.values = values;
            store_receipt.counts = counts;
            store_receipt.ip = vm->frames[0].ip;
            store_receipt.calls = store_receipt.bad = 0;
            jit_call(thunk);
            rows++;
            STORE_ASSERT(store_receipt.calls == cases[c].helper);
            STORE_ASSERT(store_receipt.bad == 0);
            STORE_ASSERT(vm->sp == 3);
            STORE_ASSERT(SLOT_F64_RAW(vm->stack[0]) == 42 && SLOT_F64_RAW(vm->stack[1]) == 0);
            STORE_ASSERT(SLOT_F64_RAW(vm->stack[2]) == 1);
            STORE_ASSERT(vm->frames[0].ip == store_receipt.ip);
            STORE_ASSERT((osr ? chunk.jit_osr[0].advance : chunk.jit_advance) == 5);
            STORE_ASSERT((osr ? chunk.jit_advance : chunk.jit_osr[0].advance) == -99);
            STORE_ASSERT(state->builtin_env == &env[2]);
            for (int i = 0; i < 3; i++) {
                int stored = !cases[c].helper && i == target;
                STORE_ASSERT(SLOT_F64_RAW(values[i]) == (stored ? 1 : 10 + i));
                STORE_ASSERT(counts[i] == 17 + stored);
            }
            helpers += store_receipt.calls;
            native += !cases[c].helper && counts[target] == 18;
        }
    }
    row = "population";
    STORE_ASSERT(rows == 20 && native == 6 && helpers == 14);
    printf("JIT native_store: rows=%d native=%d helpers=%d assertions=%d status=%s\n",
           rows, native, helpers, store_checks, rc ? "FAIL" : "PASS");
    jit_unregister_chunk(&chunk);
    jit_thread_destroy(thread);
    eigs_current = NULL;
    memset(&store_receipt, 0, sizeof store_receipt);
    free(vm); free(thread); free(state);
    return rc;
}
#undef STORE_ASSERT

/* This prefix contains no other bailout opcode. Entry and OSR therefore
 * cannot inherit r13 preservation/writeback from RETURN or arithmetic. */
static int run_index_bail_cases(void) {
#if EIGS_JIT_ENABLED
    int rc = 0, rows = 0;
    EigsState *state = calloc(1, sizeof *state);
    EigsThread *thread = calloc(1, sizeof *thread);
    VM *vm = calloc(1, sizeof *vm);
    if (!state || !thread || !vm) {
        fprintf(stderr, "FAIL: index-bail fixture allocation\n");
        free(vm); free(thread); free(state);
        return 1;
    }
    thread->state = state;
    thread->vm = vm;
    vm->owner = thread;
    eigs_current = thread;
    state->jit_entry_threshold = state->jit_iter_threshold = 1;
    /* The balanced pair after offset 2 keeps the OSR prefix above the
     * scanner's three-operation minimum without introducing a bailout. */
    uint8_t code[] = {OP_NULL, OP_POP, OP_NULL, OP_POP,
                      OP_LOCAL_IDX_GET, 0, 0, 0, 0, OP_NUM_ONE};
    EigsChunk chunk = {0};
    chunk.code = code;
    chunk.code_len = sizeof code;
    chunk.local_count = 1;
    chunk.exec_count = 1;
    for (int osr = 0; osr < 2; osr++) {
        if (osr) jit_try_compile_chunk_osr(&chunk, 2, 0);
        else jit_try_compile_chunk(&chunk);
        void *thunk = osr ? chunk.jit_osr[0].code : chunk.jit_code;
        int compiled = (osr ? chunk.jit_osr[0].state : chunk.jit_state) == 2;
        if (!compiled || !thunk) {
            fprintf(stderr, "FAIL: index-bail %s did not compile\n",
                    osr ? "osr" : "entry");
            rc = 1;
            continue;
        }
        for (int status = 0; status < 2; status++) {
            vm->sp = 0;
            vm->stack[0] = vm->stack[1] = slot_null();
            index_receipt.status = status;
            index_receipt.calls = index_receipt.bad = 0;
            chunk.jit_advance = chunk.jit_osr[0].advance = -99;
            /* A live callee-saved register witnesses the callable ABI.
             * The barriers prevent constant-folding the preservation check. */
            register uint64_t saved_r13 __asm__("r13") = UINT64_C(0x13579bdf2468ace0);
            __asm__ __volatile__("" : "+r"(saved_r13));
            jit_call(thunk);
            __asm__ __volatile__("" : "+r"(saved_r13));
            int advance = osr ? chunk.jit_osr[0].advance : chunk.jit_advance;
            int expected = EIGS_NARROW(int, sizeof code) - (status ? 1 : 0) - (osr ? 2 : 0);
            int good = saved_r13 == UINT64_C(0x13579bdf2468ace0) &&
                advance == expected && index_receipt.calls == 1 &&
                index_receipt.bad == 0 && vm->sp == (status ? 1 : 2) &&
                (status ? slot_is_null(vm->stack[0]) :
                          SLOT_F64_RAW(vm->stack[0]) == 42 && SLOT_F64_RAW(vm->stack[1]) == 1);
            rows++;
            if (!good) {
                fprintf(stderr, "FAIL: index-bail %s status=%d r13=%" PRIx64
                        " advance=%d/%d sp=%d calls=%d bad=%d\n",
                        osr ? "osr" : "entry", status, saved_r13, advance,
                        expected, vm->sp, index_receipt.calls, index_receipt.bad);
                rc = 1;
            } else {
                printf("ok  index-bail %s status=%d ABI/advance/continuation\n",
                       osr ? "osr" : "entry", status);
            }
        }
    }
    jit_unregister_chunk(&chunk);
    jit_thread_destroy(thread);
    eigs_current = NULL;
    free(vm); free(thread); free(state);
    if (rows != 4) rc = 1;
    if (!rc) printf("Index-bail smoke: 4/4 rows passed.\n");
    return rc;
#else
    printf("Index-bail smoke: SKIP (native JIT unavailable).\n");
    return 0;
#endif
}

#if EIGS_JIT_ENABLED
static int run_buffer_cases(VM *vm) {
    /* A negative position means the helper must receive the original
     * operands. The 2^32 index catches narrowing before checking bounds. */
    const struct {
        EigsSlot index, value;
        int position;
        double converted;
    } cases[] = {
        {slot_from_int(1), slot_from_int(SLOT_SMI_MIN), 1, (double)SLOT_SMI_MIN},
        {slot_from_int(-2), slot_from_f64(-1.25), 0, -1.25},
        {slot_from_f64(-1.0), slot_from_int(SLOT_SMI_MAX), 1, (double)SLOT_SMI_MAX},
        {slot_from_f64(0.0), slot_from_f64(-0.0), 0, -0.0},
        {slot_from_int(-3), slot_from_int(1), -1, 0},
        {slot_from_int(2), slot_from_int(1), -1, 0},
        {slot_from_int(INT64_C(1) << 32), slot_from_int(1), -1, 0},
        {slot_from_int(-(INT64_C(1) << 32)), slot_from_int(1), -1, 0},
        {slot_from_f64(4294967296.0), slot_from_int(1), -1, 0},
        {slot_from_f64(-0x1p63), slot_from_int(1), -1, 0},
        {slot_from_f64(0.5), slot_from_int(1), -1, 0},
        {slot_from_f64(NAN), slot_from_int(1), -1, 0},
        {slot_true(), slot_from_int(1), -1, 0},
        {slot_from_int(0), slot_from_f64(INFINITY), -1, INFINITY},
        {slot_from_int(0), slot_from_f64(NAN), -1, NAN},
        {slot_from_int(0), slot_true(), -1, -INFINITY},
    };
    int rc = 0, rows = 0;
    for (int store = 0; store < 2; store++) {
        uint8_t code[] = {OP_NULL, OP_POP, OP_NULL, OP_POP,
                          store ? OP_INDEX_SET : OP_INDEX_GET};
        EigsChunk chunk = {0};
        chunk.code = code;
        chunk.code_len = sizeof code;
        chunk.exec_count = 1;
        for (int osr = 0; osr < 2; osr++) {
            int entry = osr ? 2 : 0;
            if (osr) jit_try_compile_chunk_osr(&chunk, entry, 0);
            else jit_try_compile_chunk(&chunk);
            void *thunk = osr ? chunk.jit_osr[0].code : chunk.jit_code;
            if (!thunk || (osr ? chunk.jit_osr[0].state : chunk.jit_state) != 2) {
                fprintf(stderr, "FAIL: buffer store=%d osr=%d did not compile\n", store, osr);
                rc = 1;
                continue;
            }
            for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
                int pos = cases[k].position;
                double cells[] = {-0.0, 7.75}, expected[2];
                /* A non-finite write must not overwrite a good cell.
                 * A non-finite read must not become an immediate slot. */
                if (!store && !isfinite(cases[k].converted)) cells[0] = cases[k].converted;
                memcpy(expected, cells, sizeof cells);
                if (store && pos >= 0) expected[pos] = cases[k].converted;
                Value buffer = {.type = VAL_BUFFER, .refcount = 2};
                buffer.data.buffer.count = 2;
                buffer.data.buffer.data = cells;
                EigsSlot operands[] = {slot_from_heap(&buffer), cases[k].index, cases[k].value};
                vm->sp = 2 + store;
                memcpy(vm->stack, operands, vm->sp * sizeof *operands);
                vm->frame_count = 1;
                vm->frames[0].chunk = &chunk;
                vm->frames[0].ip = code + entry;
                buffer_calls = 0;
                jit_call(thunk);
                int ok = memcmp(cells, expected, sizeof cells) == 0;
                if (pos < 0) {
                    ok &= buffer_calls == 1 && buffer.refcount == 2 && vm->sp == 2 + store &&
                          memcmp(vm->stack, operands, (2 + store) * sizeof *operands) == 0;
                } else {
                    EigsSlot result = store ? cases[k].value : slot_from_f64(expected[pos]);
                    ok &= buffer_calls == 0 && buffer.refcount == 1 && vm->sp == 1 &&
                          vm->stack[0].u == result.u;
                }
                rows++;
                if (!ok) {
                    fprintf(stderr, "FAIL: buffer store=%d osr=%d row=%zu calls=%d sp=%d\n",
                            store, osr, k, buffer_calls, vm->sp);
                    rc = 1;
                }
            }
        }
        jit_unregister_chunk(&chunk);
    }
    buffer_calls = -1;
    if (!rc) printf("Buffer access smoke: %d rows passed.\n", rows);
    return rc;
}
#endif

/* Each prefix has only its reader as a bailout opcode, including the OSR
 * slice at offset 2. A later LINE and immediate push witness continuation;
 * ITER_NEXT also has an in-prefix exhaustion target distinct from error. */
static int run_reader_bail_cases(void) {
#if EIGS_JIT_ENABLED
    int rc = 0, rows = 0;
    EigsState *state = calloc(1, sizeof *state);
    EigsThread *thread = calloc(1, sizeof *thread);
    VM *vm = calloc(1, sizeof *vm);
    if (!state || !thread || !vm) {
        fprintf(stderr, "FAIL: reader-bail fixture allocation\n");
        free(vm); free(thread); free(state);
        return 1;
    }
    thread->state = state;
    thread->vm = vm;
    vm->owner = thread;
    eigs_current = thread;
    state->jit_entry_threshold = state->jit_iter_threshold = 1;
    uint8_t index_code[] = {OP_NULL, OP_POP, OP_NULL, OP_POP,
        OP_NUM_ZERO, OP_NUM_ONE, OP_INDEX_GET,
        OP_LINE, 72, 0, 0, 0, OP_NUM_ONE};
    uint8_t iter_code[] = {OP_NULL, OP_POP, OP_NULL, OP_POP,
        OP_NUM_ZERO, OP_ITER_NEXT, 6, 0,
        OP_LINE, 72, 0, 0, 0, OP_NUM_ONE, OP_NUM_ZERO};
    for (int kind = 0; kind < 2; kind++) {
        EigsChunk chunk = {0};
        chunk.code = kind ? iter_code : index_code;
        chunk.code_len = kind ? sizeof iter_code : sizeof index_code;
        chunk.exec_count = 1;
        const char *name = kind ? "iter" : "dynamic-index";
        for (int osr = 0; osr < 2; osr++) {
            if (osr) jit_try_compile_chunk_osr(&chunk, 2, 0);
            else jit_try_compile_chunk(&chunk);
            void *thunk = osr ? chunk.jit_osr[0].code : chunk.jit_code;
            int compiled = (osr ? chunk.jit_osr[0].state : chunk.jit_state) == 2;
            if (!compiled || !thunk) {
                fprintf(stderr, "FAIL: reader-bail %s/%s did not compile\n",
                        name, osr ? "osr" : "entry");
                rc = 1;
                continue;
            }
            for (int status = 0; status < (kind ? 3 : 2); status++) {
                vm->sp = 0;
                for (int k = 0; k < 4; k++) vm->stack[k] = slot_null();
                vm->frame_count = 1;
                vm->frames[0].chunk = &chunk;
                vm->frames[0].ip = chunk.code + (osr ? 2 : 0);
                vm->current_line = g_trace_current_line_smoke = 71;
                reader_receipt.ip = vm->frames[0].ip;
                reader_receipt.kind = kind;
                reader_receipt.status = status;
                reader_receipt.calls = reader_receipt.bad = 0;
                chunk.jit_advance = chunk.jit_osr[0].advance = -99;
                register uint64_t saved_r13 __asm__("r13") = UINT64_C(0x13579bdf2468ace0);
                __asm__ __volatile__("" : "+r"(saved_r13));
                jit_call(thunk);
                __asm__ __volatile__("" : "+r"(saved_r13));
                int raised = status == (kind ? 2 : 1);
                int expected = (raised ? (kind ? 8 : 7) : chunk.code_len) -
                               (osr ? 2 : 0);
                int advance = osr ? chunk.jit_osr[0].advance : chunk.jit_advance;
                int expected_sp = kind ? (status ? 2 : 4) : (status ? 1 : 2);
                int expected_line = status ? 71 : 72;
                int stack_ok = kind
                    ? SLOT_F64_RAW(vm->stack[0]) == 0 &&
                      (status ? SLOT_F64_RAW(vm->stack[1]) == 0 :
                       SLOT_F64_RAW(vm->stack[1]) == 42 && SLOT_F64_RAW(vm->stack[2]) == 1 &&
                       SLOT_F64_RAW(vm->stack[3]) == 0)
                    : (status ? SLOT_F64_RAW(vm->stack[0]) == 0 :
                       SLOT_F64_RAW(vm->stack[0]) == 42 && SLOT_F64_RAW(vm->stack[1]) == 1);
                int good = saved_r13 == UINT64_C(0x13579bdf2468ace0) &&
                    advance == expected && reader_receipt.calls == 1 &&
                    reader_receipt.bad == 0 && vm->sp == expected_sp && stack_ok &&
                    vm->frame_count == 1 && vm->frames[0].chunk == &chunk &&
                    vm->frames[0].ip == reader_receipt.ip &&
                    vm->current_line == expected_line &&
                    g_trace_current_line_smoke == expected_line;
                rows++;
                if (!good) {
                    fprintf(stderr, "FAIL: reader-bail %s/%s status=%d r13=%" PRIx64
                            " advance=%d/%d sp=%d/%d line=%d/%d calls=%d bad=%d\n",
                            name, osr ? "osr" : "entry", status, saved_r13,
                            advance, expected, vm->sp, expected_sp, vm->current_line,
                            expected_line, reader_receipt.calls, reader_receipt.bad);
                    rc = 1;
                } else {
                    printf("ok  reader-bail %s/%s status=%d ABI/advance/frame/line/continuation\n",
                           name, osr ? "osr" : "entry", status);
                }
            }
        }
        jit_unregister_chunk(&chunk);
    }
    rc |= run_buffer_cases(vm);
    jit_thread_destroy(thread);
    eigs_current = NULL;
    free(vm); free(thread); free(state);
    if (rows != 10) rc = 1;
    if (!rc) printf("Reader-bail smoke: 10/10 rows passed.\n");
    return rc;
#else
    printf("Reader-bail smoke: SKIP (native JIT unavailable).\n");
    return 0;
#endif
}

/* A four-iteration stack-only loop executes the real production emitter in
 * both entry and OSR mode. A stopped scope must bail at the FIRST back-edge;
 * removing that poll still terminates after four iterations and fails the
 * value/advance assertions, without a timing race or an unbounded loop. The
 * state's default and the executing thread's scope deliberately disagree.
 * OSR at 2 enters just before an inner loop. OSR at 4 starts on the loop
 * header itself and must include the back-edge but leave the trailing NULL
 * for the interpreter (#267). Executing that NULL would change sp. */
static int run_exit_cases(void) {
    int rc = 0, rows = 0, bailed = 0, completed = 0;
    EigsState *state = calloc(1, sizeof *state);
    EigsThread *thread = calloc(1, sizeof *thread);
    VM *vm = calloc(1, sizeof *vm);
    if (!state || !thread || !vm) {
        free(state); free(thread); free(vm);
        fprintf(stderr, "FAIL native_exit allocation\n");
        return 1;
    }
    EigsExitScope open = {.refs = 1}, stopped = {.refs = 1, .latched_storage = 1, .code = 5};
    thread->state = state;
    thread->vm = vm;
    vm->owner = thread;
    eigs_current = thread;
    state->jit_entry_threshold = state->jit_iter_threshold = 1;
    Value limit = {.type = VAL_FLOAT};
    VAL_F64_RAW(&limit) = 4;
    Value *constants[] = {&limit};
    uint8_t code[] = {OP_NULL, OP_POP, OP_NULL, OP_POP,
                      OP_NUM_ONE, OP_ADD, OP_DUP, OP_CONST, 0, 0,
                      OP_LT, OP_JUMP_IF_FALSE, 3, 0, OP_JUMP_BACK, 13, 0,
                      OP_NULL};
    EigsChunk chunk = {0};
    chunk.constants = constants;
    chunk.const_count = 1;
    chunk.exec_count = 1;
    for (int entry = 0; entry <= 4; entry += 2) {
        int osr = entry != 0;
        int slot = entry == 4;
        chunk.code = code + (osr ? 0 : 4);
        chunk.code_len = sizeof code - (osr ? 0 : 4) - (entry == 4 ? 0 : 1);
        if (osr) jit_try_compile_chunk_osr(&chunk, entry, slot);
        else jit_try_compile_chunk(&chunk);
        void *thunk = osr ? chunk.jit_osr[slot].code : chunk.jit_code;
        if (!thunk || (osr ? chunk.jit_osr[slot].state : chunk.jit_state) != 2) {
            fprintf(stderr, "FAIL native_exit entry=%d did not compile\n", entry);
            rc = 1;
            continue;
        }
        for (int row = 0; row < 4; row++) {
            int stop = row == 1 || row == 3;
            g_smoke_abort = row == 3;
            thread->exit_scope = row == 1 ? &stopped : &open;
            state->exit_scope = row == 2 ? &stopped : &open;
            vm->sp = vm->frame_count = 1;
            vm->stack[0] = slot_from_f64(0);
            vm->frames[0].chunk = &chunk;
            vm->frames[0].ip = chunk.code + entry;
            chunk.jit_advance = chunk.jit_osr[slot].advance = -99;
            jit_call(thunk);
            g_smoke_abort = 0;
            rows++;
            int advance = osr ? chunk.jit_osr[slot].advance : chunk.jit_advance;
            int other = osr ? chunk.jit_advance : chunk.jit_osr[slot].advance;
            int want_advance = (stop ? 10 : 13) + (entry == 2 ? 2 : 0);
            int ok = vm->sp == 1 && SLOT_F64_RAW(vm->stack[0]) == (stop ? 1 : 4) &&
                     advance == want_advance && other == -99 &&
                     vm->frames[0].ip == chunk.code + entry;
            if (!ok) {
                fprintf(stderr, "FAIL native_exit entry=%d row=%d sp=%d value=%g advance=%d other=%d\n",
                        entry, row, vm->sp, SLOT_F64_RAW(vm->stack[0]), advance, other);
                rc = 1;
            }
            if (ok && stop) bailed++;
            if (ok && !stop) completed++;
        }
    }
    if (rows != 12 || bailed != 6 || completed != 6) rc = 1;
    printf("JIT native_exit: rows=%d backedge=%d completed=%d status=%s\n",
           rows, bailed, completed, rc ? "FAIL" : "PASS");
    jit_unregister_chunk(&chunk);
    jit_thread_destroy(thread);
    eigs_current = NULL;
    free(vm); free(thread); free(state);
    return rc;
}

/* #1637: the bool emitters, read off the native stack. Every comparison and
 * NOT pushes the TAG_BOOL slot bits (never 0.0/1.0), NOT flips a bool, and
 * JUMP_IF_FALSE decides on a bool without bailing — so the thunk must run to
 * the end of the chunk (advance == code_len). Removing the JUMP_IF bool arm
 * makes it stop at the first JUMP_IF_FALSE; a comparison emitting numbers
 * fails the slot-bits rows. */
static int run_bool_cases(void) {
    int rc = 0, checked = 0;
    EigsState *state = calloc(1, sizeof *state);
    EigsThread *thread = calloc(1, sizeof *thread);
    VM *vm = calloc(1, sizeof *vm);
    if (!state || !thread || !vm) {
        free(state); free(thread); free(vm);
        fprintf(stderr, "FAIL bool allocation\n");
        return 1;
    }
    EigsExitScope open = {.refs = 1};
    thread->state = state;
    thread->vm = vm;
    vm->owner = thread;
    eigs_current = thread;
    thread->exit_scope = state->exit_scope = &open;
    uint8_t code[] = {
        OP_TRUE, OP_NOT,                         /* false */
        OP_FALSE, OP_NOT,                        /* true  */
        OP_NUM_ZERO, OP_NOT,                     /* true  */
        OP_NUM_ONE, OP_NUM_ZERO, OP_LT,          /* 1 < 0: false */
        OP_NUM_ZERO, OP_NUM_ONE, OP_LT,          /* 0 < 1: true  */
        OP_TRUE, OP_JUMP_IF_FALSE, 1, 0, OP_NUM_ONE,   /* not taken: push 1 */
        OP_FALSE, OP_JUMP_IF_FALSE, 1, 0, OP_NUM_ZERO, /* taken: skip */
    };
    const uint64_t want[] = {SLOT_FALSE_BITS, SLOT_TRUE_BITS, SLOT_TRUE_BITS,
                             SLOT_FALSE_BITS, SLOT_TRUE_BITS, 0x3FF0000000000000ULL};
    const int nwant = EIGS_NARROW(int, sizeof want / sizeof want[0]);
    EigsChunk chunk = {0};
    chunk.code = code;
    chunk.code_len = sizeof code;
    chunk.exec_count = 1;
    jit_try_compile_chunk(&chunk);
    if (!chunk.jit_code || chunk.jit_state != 2) {
        fprintf(stderr, "FAIL bool: chunk did not compile\n");
        rc = 1;
    } else {
        vm->sp = 1;
        vm->stack[0] = slot_null();
        vm->frame_count = 1;
        vm->frames[0].chunk = &chunk;
        vm->frames[0].ip = chunk.code;
        chunk.jit_advance = -99;
        jit_call(chunk.jit_code);
        if (chunk.jit_advance != EIGS_NARROW(int, sizeof code) || vm->sp != 1 + nwant) {
            fprintf(stderr, "FAIL bool: advance=%d (want %d) sp=%d (want %d)\n",
                    chunk.jit_advance, EIGS_NARROW(int, sizeof code), vm->sp, 1 + nwant);
            rc = 1;
        } else {
            for (int k = 0; k < nwant; k++) {
                checked++;
                if (vm->stack[1 + k].u != want[k]) {
                    fprintf(stderr, "FAIL bool: slot %d = %016llx, want %016llx\n", k,
                            (unsigned long long)vm->stack[1 + k].u,
                            (unsigned long long)want[k]);
                    rc = 1;
                }
            }
        }
    }
    if (checked != nwant) rc = 1;
    printf("JIT bool: slots=%d/%d status=%s\n", checked, nwant, rc ? "FAIL" : "PASS");
    jit_unregister_chunk(&chunk);
    jit_thread_destroy(thread);
    eigs_current = NULL;
    free(vm); free(thread); free(state);
    return rc;
}


/* R2.1: execute production-emitted entry and OSR code with raw IEEE inputs
 * unavailable to ordinary programs until R2.2/R2.4. A guard must leave the
 * operand slots and sp untouched and resume AT the opcode, so the interpreter
 * (the oracle) re-executes it. Finite controls must complete natively. */
#if EIGS_JIT_ENABLED
static int numeric_smoke_rows;
static int numeric_smoke_row(const char *name, uint8_t op, int arity,
                         EigsSlot a, EigsSlot b, uint64_t constant_bits,
                         int bail, EigsSlot result) {
    int rc = 0;
    uint8_t code[] = {OP_NULL, OP_POP, OP_NUM_ZERO, OP_POP, op, 0, 0, 0};
    int end = op == OP_CONST || op == OP_INT_CONST ? 7 : 5;
    code[end++] = OP_TRUE; /* completion witness after the tested opcode */
    Value constant = {.type = VAL_FLOAT};
    if (op == OP_INT_CONST) {
        constant.type = VAL_INT;
        constant.refcount = 1;
        memcpy(&VAL_I64_RAW(&constant), &constant_bits, sizeof constant_bits);
    } else {
        memcpy(&VAL_F64_RAW(&constant), &constant_bits, sizeof constant_bits);
    }
    if (op == OP_INT_CONST && constant_bits == INT64_MAX)
        result = slot_from_heap(&constant);
    Value *constants[] = {&constant};
    for (int osr = 0; osr < 2; osr++) {
        EigsChunk chunk = {0};
        chunk.code = code;
        chunk.code_len = end;
        chunk.constants = constants;
        chunk.const_count = 1;
        chunk.exec_count = 1;
        int entry = osr ? 2 : 0;
        if (osr) jit_try_compile_chunk_osr(&chunk, entry, 0);
        else jit_try_compile_chunk(&chunk);
        void *thunk = osr ? chunk.jit_osr[0].code : chunk.jit_code;
        if (!thunk || (osr ? chunk.jit_osr[0].state : chunk.jit_state) != 2) {
            fprintf(stderr, "FAIL numeric_%s %s did not compile\n", name, osr ? "osr" : "entry");
            rc = 1;
        } else {
            VM *vm = eigs_current->vm;
            vm->sp = 1 + arity;
            vm->frame_count = 1;
            vm->stack[0] = slot_from_f64(42);
            vm->stack[1] = a;
            vm->stack[2] = b;
            EigsSlot before[3];
            memcpy(before, vm->stack, sizeof before);
            vm->frames[0].chunk = &chunk;
            vm->frames[0].ip = code + entry;
            /* A CONST-only prefix has no fallible opcode: its advance is
             * initialized at compile time, not written by the thunk. Preserve
             * that ABI; the pushed constant/TRUE slots witness execution. */
            if (arity != 0)
                chunk.jit_advance = chunk.jit_osr[0].advance = -99;
            else if (osr) chunk.jit_advance = -99;
            else chunk.jit_osr[0].advance = -99;
            jit_call(thunk);
            int advance = osr ? chunk.jit_osr[0].advance : chunk.jit_advance;
            int other = osr ? chunk.jit_advance : chunk.jit_osr[0].advance;
            int ok = other == -99 && vm->frames[0].ip == code + entry;
            if (bail) {
                ok &= advance == 4 - entry && vm->sp == 1 + arity;
                for (int k = 0; k <= arity; k++) ok &= vm->stack[k].u == before[k].u;
            } else {
                ok &= advance == end - entry && vm->sp == 3 &&
                      vm->stack[0].u == before[0].u &&
                      vm->stack[1].u == result.u && vm->stack[2].u == SLOT_TRUE_BITS;
            }
            if (op == OP_INT_CONST) {
                int wide = constant_bits == INT64_MAX;
                ok &= constant.refcount == 1 + wide;
                if (wide) constant.refcount = 1; /* drop the synthetic stack owner */
            }
            if (!ok) {
                fprintf(stderr, "FAIL numeric_%s %s bail=%d advance=%d sp=%d value=%016llx\n",
                        name, osr ? "osr" : "entry", bail, advance, vm->sp,
                        (unsigned long long)vm->stack[1].u);
                rc = 1;
            }
        }
        numeric_smoke_rows++;
        jit_unregister_chunk(&chunk);
    }
    return rc;
}
#endif
static int run_numeric_cases(void) {
#if EIGS_JIT_ENABLED
    int rc = 0;
    EigsState *state = calloc(1, sizeof *state);
    EigsThread *thread = calloc(1, sizeof *thread);
    VM *vm = calloc(1, sizeof *vm);
    if (!state || !thread || !vm) {
        free(state); free(thread); free(vm);
        fprintf(stderr, "FAIL nan allocation\n"); return 1;
    }
    thread->state = state; thread->vm = vm; vm->owner = thread;
    eigs_current = thread;
    state->jit_entry_threshold = state->jit_iter_threshold = 1;
    EigsSlot zero = slot_from_f64(0), one = slot_from_f64(1.5), two = slot_from_f64(2);
    EigsSlot nan = {.u = 0x7FF8000000000000ULL};
    EigsSlot inf = {.u = 0x7FF0000000000000ULL};
    EigsSlot ninf = {.u = 0xFFF0000000000000ULL};
    uint8_t arith[] = {OP_ADD, OP_SUB, OP_MUL, OP_DIV};
    EigsSlot lhs[] = {inf, inf, zero, zero};
    EigsSlot rhs[] = {ninf, inf, inf, zero};
    double finite[] = {3.5, -0.5, 3.0, 0.75};
    for (int i = 0; i < 4; i++) {
        rc |= numeric_smoke_row("arithmetic", arith[i], 2, lhs[i], rhs[i], 0, 1, zero);
        rc |= numeric_smoke_row("arithmetic_control", arith[i], 2, one, two, 0, 0, slot_from_f64(finite[i]));
    }
    rc |= numeric_smoke_row("neg", OP_NEG, 1, nan, zero, 0, 1, zero);
    rc |= numeric_smoke_row("neg_control", OP_NEG, 1, one, zero, 0, 0, slot_from_f64(-1.5));
    /* R2.2: non-finites still bail for status/strict handling, while the
     * complete finite f64 range is native after clamp retirement (R21-1). */
    rc |= numeric_smoke_row("neg", OP_NEG, 1, inf, zero, 0, 1, zero);
    rc |= numeric_smoke_row("neg", OP_NEG, 1, ninf, zero, 0, 1, zero);
    rc |= numeric_smoke_row("neg_control", OP_NEG, 1, slot_from_f64(1.5e308), zero, 0, 0, slot_from_f64(-1.5e308));
    rc |= numeric_smoke_row("neg_control", OP_NEG, 1, zero, zero, 0, 0, slot_from_f64(-0.0));
    rc |= numeric_smoke_row("neg_control", OP_NEG, 1, slot_from_f64(-0.0), zero, 0, 0, zero);
    uint8_t compare[] = {OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE};
    int truth[] = {0, 1, 1, 0, 1, 0};
    for (int i = 0; i < 6; i++) {
        rc |= numeric_smoke_row("compare", compare[i], 2, nan, two, 0, 1, zero);
        rc |= numeric_smoke_row("compare", compare[i], 2, one, nan, 0, 1, zero);
        rc |= numeric_smoke_row("compare_control", compare[i], 2, one, two, 0, 0, slot_from_bool(truth[i]));
    }
    static const uint64_t constants[] = {
        0xFFF8000000000000ULL, 0xFFF9000000000001ULL, 0xFFFA000000000005ULL,
        0xFFFB000000001000ULL, 0xFFFC000000000000ULL, 0xFFFD000000000000ULL,
        0xFFFE000000000000ULL, 0xFFFF000000000000ULL,
        0x7FF0000000000001ULL, 0xFFF0000000000001ULL, 0x7FF8000000000000ULL
    };
    for (unsigned i = 0; i < sizeof constants / sizeof constants[0]; i++)
        rc |= numeric_smoke_row("const", OP_CONST, 0, zero, zero, constants[i], 0, nan);
    rc |= numeric_smoke_row("const_control", OP_CONST, 0, zero, zero, 0x8000000000000000ULL, 0, slot_from_f64(-0.0));
    rc |= numeric_smoke_row("const_control", OP_CONST, 0, zero, zero, inf.u, 0, inf);
    if (numeric_smoke_rows != 92) rc = 1;
    printf("JIT NaN: rows=%d arithmetic=16 neg=14 compare=36 const=26 status=%s\n",
           numeric_smoke_rows, rc ? "FAIL" : "PASS");
    /* #1758: the same entry and OSR controls distinguish native success
     * from interpreter fallback even when their final answers agree. */
    int start = numeric_smoke_rows;
    EigsSlot lo = slot_from_int(SLOT_SMI_MIN), hi = slot_from_int(SLOT_SMI_MAX);
    EigsSlot pos = slot_from_int(1), neg = slot_from_int(-1);
    EigsSlot iz = slot_from_int(0);
    rc |= numeric_smoke_row("zero", OP_INT_ZERO, 0, iz, iz, 0, 0, iz);
    rc |= numeric_smoke_row("one", OP_INT_ONE, 0, iz, iz, 0, 0, pos);
    rc |= numeric_smoke_row("small", OP_INT_CONST, 0, iz, iz, SLOT_SMI_MAX, 0, hi);
    rc |= numeric_smoke_row("wide", OP_INT_CONST, 0, iz, iz, INT64_MAX, 0, iz);
    rc |= numeric_smoke_row("add", OP_ADD, 2, lo, hi, 0, 0, neg);
    rc |= numeric_smoke_row("sub", OP_SUB, 2, neg, hi, 0, 0, lo);
    rc |= numeric_smoke_row("mul", OP_MUL, 2, slot_from_int(1LL << 46),
                            slot_from_int(-2), 0, 0, lo);
    rc |= numeric_smoke_row("add_box", OP_ADD, 2, hi, pos, 0, 1, iz);
    rc |= numeric_smoke_row("sub_box", OP_SUB, 2, lo, pos, 0, 1, iz);
    rc |= numeric_smoke_row("mul_box", OP_MUL, 2, lo, neg, 0, 1, iz);
    rc |= numeric_smoke_row("mul_overflow", OP_MUL, 2, hi, hi, 0, 1, iz);
    rc |= numeric_smoke_row("mixed", OP_ADD, 2, one, pos, 0, 1, iz);
    rc |= numeric_smoke_row("mixed_rev", OP_SUB, 2, pos, two, 0, 1, iz);
    rc |= numeric_smoke_row("bool", OP_EQ, 2, pos, slot_true(), 0, 1, iz);
    rc |= numeric_smoke_row("null", OP_NE, 2, slot_null(), lo, 0, 1, iz);
    const uint8_t cmp[] = {OP_EQ, OP_NE, OP_LT, OP_GT, OP_LE, OP_GE};
    const int less[] = {0, 1, 1, 0, 1, 0};
    const int same[] = {1, 0, 0, 0, 1, 1};
    for (int k = 0; k < 6; k++) {
        rc |= numeric_smoke_row("signed", cmp[k], 2, lo, hi, 0, 0, slot_from_bool(less[k]));
        rc |= numeric_smoke_row("equal", cmp[k], 2, lo, lo, 0, 0, slot_from_bool(same[k]));
    }
    if (numeric_smoke_rows - start != 54) rc = 1;
    printf("JIT SMI: rows=%d status=%s\n", numeric_smoke_rows - start, rc ? "FAIL" : "PASS");
    jit_thread_destroy(thread); eigs_current = NULL;
    free(vm); free(thread); free(state);
    return rc;
#else
    printf("JIT NaN: SKIP (native JIT unavailable).\n"); return 0;
#endif
}

#ifdef EIGS_JIT_CHECKED
/* Deterministic positive control: the bytecode scanner accepts local slot 1,
 * while the executing frame deliberately has only slot 0. If the emitter's
 * checked-local call disappears, the thunk returns and this plant fails
 * normally instead of producing the required abort diagnostic. */
static int run_checked_local_plant(void) {
#if EIGS_JIT_ENABLED
    EigsState state = {0};
    EigsThread thread = {0};
    /* Keep the reserved VM arrays off the native stack in this one-shot probe. */
    static VM vm;
    Env env = {0};
    EigsSlot values[2] = {slot_null(), slot_null()};
    uint8_t code[] = {OP_NULL, OP_POP, OP_GET_LOCAL, 1, 0};
    int lines[] = {1704, 1704, 1704, 1704, 1704};
    EigsChunk chunk = {0};
    thread.state = &state;
    thread.vm = &vm;
    vm.owner = &thread;
    eigs_current = &thread;
    env.values = values;
    env.count = env.capacity = 1;
    chunk.code = code;
    chunk.code_len = sizeof code;
    chunk.lines = lines;
    chunk.lines_len = sizeof lines / sizeof lines[0];
    chunk.name = "jit-checked-positive-control";
    chunk.local_count = 2; /* scanner contract; deliberately above env.count */
    chunk.exec_count = 1;
    jit_try_compile_chunk(&chunk);
    if (!chunk.jit_code || chunk.jit_state != 2) {
        fprintf(stderr, "FAIL: jit-checked positive control did not compile\n");
        return 1;
    }
    vm.frame_count = 1;
    vm.frames[0].chunk = &chunk;
    vm.frames[0].fn_env = &env;
    vm.frames[0].ip = code;
    jit_call(chunk.jit_code);
    fprintf(stderr, "FAIL: jit-checked positive control returned without aborting\n");
    return 1;
#else
    fprintf(stderr, "FAIL: jit-checked positive control requires the native JIT\n");
    return 1;
#endif
}
#endif

int main(int argc, char **argv) {
#ifdef EIGS_JIT_CHECKED
    if (argc == 2 && strcmp(argv[1], "--checked-local-plant") == 0)
        return run_checked_local_plant();
#else
    (void)argc;
    (void)argv;
#endif
    int rc = 0;
    rc |= run_case(42);
    rc |= run_case(-1);
    rc |= run_case(0x0123456789ABCDEFLL);
    rc |= run_case(INT64_MIN);
    rc |= run_case(INT64_MAX);
    rc |= run_cache_tail_cases();
    rc |= run_store_cases();
    rc |= run_index_bail_cases();
    rc |= run_reader_bail_cases();
    rc |= run_exit_cases();
    rc |= run_bool_cases();
    rc |= run_numeric_cases();
    if (rc == 0) printf("\nJIT smoke: all cases passed.\n");
    return rc;
}
