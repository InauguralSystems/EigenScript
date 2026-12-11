#include "jit.h"
#include "env_flag.h"
#include "eigenscript.h"
#include "vm.h"
#include "opcode_operands.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__APPLE__)
/* macOS 11+ requires JIT memory to be created with MAP_JIT and toggled
 * between writable/executable via pthread_jit_write_protect_np —
 * plain mprotect(PROT_READ|PROT_EXEC) on a region that was previously
 * writable in the same mapping is rejected under hardened runtime
 * (SIGSEGV on first thunk entry on macos-15-intel, latent before the
 * 0.14.0 release run that first exercised that runner). On Intel Mac
 * pthread_jit_write_protect_np is a no-op, but MAP_JIT is still
 * required for the mapping to be exec-eligible. */
#include <pthread.h>
#endif

/* Stage 5b: the inline SET-name fast path guards on the trace flag so
 * traced assignments always route to the helper (which runs the trace
 * hook). Plain global in trace.c — its address is baked as a movabs
 * immediate at compile time. Declared here instead of pulling in
 * trace.h (which drags Value/Env decls the smoke build stubs out). */
extern int g_trace_hist_storage;
#define g_trace_hist __atomic_load_n(&g_trace_hist_storage, __ATOMIC_RELAXED)
/* Same rationale as g_trace_hist (declared here, not via trace.h, to keep the
 * smoke build free of Value/Env decls): its address is baked as a movabs
 * immediate so OP_LINE can stamp it. The interpreter CASE(LINE) writes it
 * unconditionally — the line prev_record_assign records into history — so the
 * JIT must too, or temporal at/when/state_at freeze at the OSR point. */
extern int *trace_current_line_addr(void);
/* OP_LINE also emits the tape's L record when a trace sink is open.  Keep the
 * flag test in native code so an ordinary (untraced) run pays no helper call. */
extern int g_trace_enabled_storage;
extern void trace_line(int line);
/* #410: async abort seam (vm.c). NEVER NULL — unregistered points at an
 * always-zero sentinel — so the back-edge poll is movabs + two derefs +
 * cmpl, mirroring the interpreter's CASE(JUMP_BACK) check. Declared here
 * (not via vm.h) for the same smoke-build reason; jit_smoke.c stubs it. */
extern volatile int *g_vm_abort_flag;
/* Reservation accounting is branch-free at writes in release builds. The
 * checked build couples each write to the immediately preceding reservation. */
typedef struct {
    const char *name;
    int count;
    int capacity;
#ifdef EIGS_JIT_CHECKED
    int limit;
#endif
} JitReservation;
typedef struct { int target; uint8_t *patch; } JitPendingPatch;

static inline int jit_reserve(JitReservation *table, int n) {
    if (n < 0 || table->count > table->capacity - n) return 0;
#ifdef EIGS_JIT_CHECKED
    table->limit = table->count + n;
#endif
    return 1;
}
enum { JIT_PATCH_CAPACITY = 256 };
typedef struct { uint8_t *jit_bail_entries[JIT_PATCH_CAPACITY]; } JitBailSlots;
typedef struct { JitPendingPatch jit_pending_entries[JIT_PATCH_CAPACITY]; } JitPendingSlots;

static inline int jit_take_patch_index(JitReservation *table) {
#ifdef EIGS_JIT_CHECKED
    if (table->count >= table->limit || table->count >= table->capacity) {
        fprintf(stderr, "EIGS_JIT_CHECKED: %s count=%d limit=%d capacity=%d\n",
                table->name, table->count, table->limit, table->capacity);
        abort();
    }
#endif
    return table->count++;
}

static inline uint8_t **jit_bail_slot(JitReservation *table, JitBailSlots *slots) {
    return &slots->jit_bail_entries[jit_take_patch_index(table)];
}

static inline JitPendingPatch *jit_pending_slot(JitReservation *table, JitPendingSlots *slots) {
    return &slots->jit_pending_entries[jit_take_patch_index(table)];
}

/* The emitter reads completed entries by value. Only the reserving accessors
 * above can hand it a writable slot. Keep these private member names local
 * even in the single-file amalgamation. */
static inline uint8_t *jit_bail_at(const JitBailSlots *slots, int i) {
    return slots->jit_bail_entries[i];
}

static inline JitPendingPatch jit_pending_at(const JitPendingSlots *slots, int i) {
    return slots->jit_pending_entries[i];
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC poison jit_bail_entries jit_pending_entries
#endif

struct EigsJitCache {
    uint8_t *base;
    size_t   capacity;
    size_t   used;
    int      sealed;
};

#if EIGENSCRIPT_FREESTANDING
/* No exec pages without the map_exec HAL root — every cache op is a
 * benign failure and the compile hooks (stubbed under !EIGS_JIT_ENABLED)
 * never ask for one. */
EigsJitCache *jit_cache_new(size_t page_count) { (void)page_count; return NULL; }
void jit_cache_free(EigsJitCache *jc) { (void)jc; }
void *jit_cache_alloc(EigsJitCache *jc, size_t bytes) { (void)jc; (void)bytes; return NULL; }
int jit_cache_seal(EigsJitCache *jc) { (void)jc; return -1; }
int jit_cache_unseal(EigsJitCache *jc) { (void)jc; return -1; }
#else
EigsJitCache *jit_cache_new(size_t page_count) {
    if (page_count == 0) page_count = 1;
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) ps = 4096;
    size_t cap = page_count * (size_t)ps;
#if defined(__APPLE__)
    int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_JIT;
#else
    int prot = PROT_READ | PROT_WRITE;
    int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#endif
    void *p = mmap(NULL, cap, prot, flags, -1, 0);
    if (p == MAP_FAILED) return NULL;
    EigsJitCache *jc = calloc(1, sizeof *jc);
    if (!jc) {
        munmap(p, cap);
        return NULL;
    }
    jc->base = (uint8_t *)p;
    jc->capacity = cap;
    return jc;
}

void jit_cache_free(EigsJitCache *jc) {
    if (!jc) return;
    if (jc->base) munmap(jc->base, jc->capacity);
    free(jc);
}

void *jit_cache_alloc(EigsJitCache *jc, size_t bytes) {
    if (!jc || jc->sealed) return NULL;
    if (bytes > jc->capacity - jc->used) return NULL;
    void *p = jc->base + jc->used;
    jc->used += bytes;
    return p;
}

int jit_cache_seal(EigsJitCache *jc) {
    if (!jc) return -1;
    if (jc->sealed) return 0;
#if defined(__APPLE__)
    /* MAP_JIT region — flip the thread to exec mode. No-op on Intel,
     * the actual W^X enforcement on Apple Silicon. */
    pthread_jit_write_protect_np(1);
#else
    if (mprotect(jc->base, jc->capacity, PROT_READ | PROT_EXEC) != 0) return -1;
#endif
#if !defined(__wasm__)
    /* clang's wasm backend doesn't implement llvm.clear_cache; the WASM
     * build is interpreter-only (see the __x86_64__ gate below) so this
     * cache never holds emitted code. */
    __builtin___clear_cache((char *)jc->base, (char *)jc->base + jc->capacity);
#endif
    jc->sealed = 1;
    return 0;
}

int jit_cache_unseal(EigsJitCache *jc) {
    if (!jc) return -1;
    if (!jc->sealed) return 0;
#if defined(__APPLE__)
    pthread_jit_write_protect_np(0);
#else
    if (mprotect(jc->base, jc->capacity, PROT_READ | PROT_WRITE) != 0) return -1;
#endif
    jc->sealed = 0;
    return 0;
}

#endif /* EIGENSCRIPT_FREESTANDING cache stubs */

size_t jit_cache_used(const EigsJitCache *jc) {
    return jc ? jc->used : 0;
}

/* x86-64 SysV: int64 return goes in %rax.
 *
 *   48 B8 <imm64>   movabs $imm64, %rax
 *   C3              ret
 *
 * 11 bytes total. */
JitConstFn jit_emit_const_return(EigsJitCache *jc, int64_t value) {
#if EIGS_JIT_ENABLED
    uint8_t *code = jit_cache_alloc(jc, 11);
    if (!code) return NULL;
    code[0] = 0x48;
    code[1] = 0xB8;
    memcpy(&code[2], &value, 8);
    code[10] = 0xC3;
    return (JitConstFn)(void *)code;
#else
    (void)jc;
    (void)value;
    return NULL;
#endif
}

/* ---- In-VM integration ---- */

/* Phase 5: per-thread JIT state — chunk → thunk cache, hotness
 * registry, scan counters, and stop-opcode histogram — all live on
 * `eigs_current` (EigsThread). The `g_*` identifiers below are
 * bridge macros (eigenscript.h) so call-site code stays unchanged.
 * Stop-opcode histogram rules in jit_try_compile_chunk: every scanner result
 * that reaches a verdict bumps g_jit_stop_counts[stop_op]; if prefix==0 it
 * also bumps
 * g_jit_stop_at_zero. Compiled chunks bump g_jit_compiled_count and
 * ALSO record their trailing stop_op (the op that would unlock
 * further extension). */

void jit_register_chunk(struct EigsChunk *chunk) {
    if (!chunk) return;
    for (int i = 0; i < g_chunks_count; i++) {
        if (g_chunks[i] == chunk) return;
    }
    if (g_chunks_count == g_chunks_cap) {
        int new_cap = g_chunks_cap ? g_chunks_cap * 2 : 64;
        struct EigsChunk **p = realloc(g_chunks, new_cap * sizeof(*p));
        if (!p) return;
        g_chunks = p;
        g_chunks_cap = new_cap;
    }
    g_chunks[g_chunks_count++] = chunk;
}

/* Called from chunk_decref when a chunk dies, so the hotness registry
 * (and its EIGS_JIT_HOT shutdown dump) never dereferences a freed chunk.
 * The registry is thread-local; a chunk registered on one thread and
 * freed on another stays in the registering thread's array — that only
 * matters for the debug dump, and only main's registry is dumped. */
/* Ceiling on retained EIGS_JIT_HOT rows. A long-running program that
 * churns chunks (repeated import/eval) would otherwise let a
 * diagnostic-only array grow without bound. Overflow is reported, never
 * silent. */
#define JIT_HOT_ROWS_MAX 8192
/* Relaxed atomic, not a plain int: jit_unregister_chunk runs on whichever
 * thread frees the chunk, so two workers can bump this at once. Same
 * reasoning as g_trace_hist_storage above. */
static int g_jit_hot_rows_dropped = 0;

/* EIGS_JIT_HOT. Deliberately NOT cached in a static: a `static int cached`
 * lazy-init is a read/write race on every multithreaded run -- flag set or
 * not, since the miss still WRITES -- and the tsan race gate is right to
 * refuse it however identical the two values are. eigs_env_flag is a bare
 * getenv, and this runs once per chunk free, not per opcode. */
static int jit_hot_enabled(void) {
    return eigs_env_flag("EIGS_JIT_HOT");
}

/* Fill one dump row from a chunk. `dup_name` strdups the name for rows
 * that must outlive the chunk (the unregister snapshot); live rows
 * borrow it. jit_advance == -1 is the OP_RETURN sentinel: the thunk ran
 * a full return, so its native coverage is the whole chunk. */
static void jit_hot_row_fill(EigsJitHotRow *r, const struct EigsChunk *c,
                             int dup_name) {
    memset(r, 0, sizeof *r);
    const char *nm = c->name ? c->name : "<anon>";
    if (dup_name) {
        size_t n = strlen(nm) + 1;
        char *copy = malloc(n);
        if (copy) { memcpy(copy, nm, n); r->owns_name = 1; }
        r->name = copy;                 /* NULL on OOM -> printed as <anon> */
    } else {
        r->name = (char *)nm;
    }
    r->exec_count      = c->exec_count;
    r->back_edge_count = c->back_edge_count;
    r->code_len        = c->code_len;
    r->jit_state       = c->jit_state;
    r->raw_advance     = c->jit_advance;
    r->advance         = c->jit_state == 2
        ? (c->jit_advance == -1 ? c->code_len
           : c->jit_advance >= 0 ? c->jit_advance : 0) : 0;
    /* Aggregate every loop-header slot.  The legacy osr/oadv/oent columns
     * remain a representative compiled slot (the widest coverage) so the
     * native-byte weighting keeps its established meaning; oslots/ocomp/
     * ofull expose the complete attempted/compiled/cache-rejected population. */
    for (int i = 0; i < JIT_OSR_SLOTS; i++) {
        uint8_t state = c->jit_osr[i].state;
        if (!state) continue;
        r->osr_slots++;
        if (state == 3) r->osr_cache_full++;
        if (state != 2) {
            if (!r->osr_state) r->osr_state = state;
            continue;
        }
        r->osr_compiled++;
        /* -2 is a deep bailout, not coverage; -1 is a completed return. */
        int advance = c->jit_osr[i].advance == -1 ? c->code_len
            : c->jit_osr[i].advance >= 0 ? c->jit_osr[i].advance : 0;
        if (r->osr_state != 2 || advance > r->osr_advance) {
            r->osr_state = 2;
            r->osr_advance = advance;
            r->osr_entry = c->jit_osr[i].entry_offset;
        }
    }
    r->stop_op         = c->jit_stop_op;
}

void jit_unregister_chunk(struct EigsChunk *chunk) {
    if (!chunk) return;
    for (int i = 0; i < g_chunks_count; i++) {
        if (g_chunks[i] == chunk) {
            /* Snapshot before the chunk dies. Without this the shutdown
             * dump sees an EMPTY registry in every normal run -- main
             * drops the global env (freeing every chunk) before
             * eigs_thread_detach -- and prints nothing at all. That was
             * the state from 0.11.8 (chunk refcounting, 2026-06-10)
             * until this row was added: a diagnostic that silently
             * measured nothing for three months. */
            if (jit_hot_enabled() && chunk->exec_count > 0) {
                if (g_jit_hot_rows_count == g_jit_hot_rows_cap &&
                    g_jit_hot_rows_cap < JIT_HOT_ROWS_MAX) {
                    int nc = g_jit_hot_rows_cap ? g_jit_hot_rows_cap * 2 : 64;
                    if (nc > JIT_HOT_ROWS_MAX) nc = JIT_HOT_ROWS_MAX;
                    EigsJitHotRow *nr = realloc(g_jit_hot_rows,
                                                (size_t)nc * sizeof *nr);
                    if (nr) { g_jit_hot_rows = nr; g_jit_hot_rows_cap = nc; }
                }
                /* Dropped rows are COUNTED and printed. A diagnostic that
                 * silently measures less than it claims is the bug this
                 * whole path exists to fix (#1176). */
                if (g_jit_hot_rows_count < g_jit_hot_rows_cap)
                    jit_hot_row_fill(&g_jit_hot_rows[g_jit_hot_rows_count++],
                                     chunk, 1);
                else
                    __atomic_fetch_add(&g_jit_hot_rows_dropped, 1,
                                       __ATOMIC_RELAXED);
            }
            g_chunks[i] = g_chunks[--g_chunks_count];
            return;
        }
    }
}

/* Probe counter: chunks rejected because the code cache was full. */
static int g_jit_cache_full_rejects = 0;


void jit_module_init(void) {
    /* Defer cache creation until the first compile request. */
}

__attribute__((constructor))
static void jit_register_atexit(void) {
    atexit(jit_module_shutdown);
}

void jit_module_shutdown(void) {
    /* Runs at atexit AFTER main returns. If main detached cleanly,
     * the dump+free already ran inside eigs_thread_detach and there's
     * nothing to do. Otherwise (a thread is still attached) we run
     * the same path here so spawned threads still flush. */
    if (!eigs_current) return;
    jit_thread_destroy(eigs_current);
}

void jit_thread_destroy(EigsThread *th) {
    if (!th) return;
    if (eigs_env_flag("EIGS_JIT_STATS")) {
        fprintf(stderr, "[jit] scanned=%d compiled=%d cache_used=%zu cache_full_rejects=%d\n",
                g_jit_scanned_chunks, g_jit_compiled_chunks,
                g_jit_cache ? jit_cache_used(g_jit_cache) : 0,
                g_jit_cache_full_rejects);
    }
    if (eigs_env_flag("EIGS_JIT_STOPS")) {
        uint32_t total_stops = 0;
        for (int i = 0; i < 256; i++) total_stops += g_jit_stop_counts[i];
        fprintf(stderr, "=== JIT compile stops ===\n");
        fprintf(stderr, "compiled:        %u\n", g_jit_compiled_count);
        fprintf(stderr, "total bailouts:  %u\n",
                total_stops - g_jit_compiled_count);
        fprintf(stderr, "  stop_at_zero:  %u\n", g_jit_stop_at_zero);
        /* Split: terminators (RETURN/RETURN_NULL/<end>) are scanner
         * successes — the chunk fit. Bailouts are real blockers — the
         * next opcode to chain to widen native coverage. % for bailouts
         * is computed against bailout total, not total_stops, so the
         * relative magnitudes are decision-grade. */
        uint32_t bailout_total =
            total_stops - g_jit_stop_counts[OP_RETURN]
                        - g_jit_stop_counts[OP_RETURN_NULL]
                        - g_jit_stop_counts[OP_COUNT];
        fprintf(stderr, "\nstop opcode histogram (terminators):\n");
        for (int op = 0; op < 256; op++) {
            int is_term = (op == OP_RETURN || op == OP_RETURN_NULL ||
                           op == OP_COUNT);
            if (!is_term || !g_jit_stop_counts[op]) continue;
            uint32_t c = g_jit_stop_counts[op];
            double pct = total_stops ? (100.0 * c / total_stops) : 0.0;
            const char *name = (op == OP_COUNT) ? "OP_<end-of-chunk>"
                                                : op_name((uint8_t)op);
            fprintf(stderr, "  %6u  %-22s (%.1f%%)\n", c, name, pct);
        }
        fprintf(stderr, "\nstop opcode histogram (bailouts, %% of %u):\n",
                bailout_total);
        /* Selection sort by count, descending. ~256 entries, one-shot. */
        int order[256];
        int order_n = 0;
        for (int i = 0; i < 256; i++) {
            int is_term = (i == OP_RETURN || i == OP_RETURN_NULL ||
                           i == OP_COUNT);
            if (!is_term && g_jit_stop_counts[i]) order[order_n++] = i;
        }
        for (int a = 0; a < order_n; a++) {
            int best = a;
            for (int b = a + 1; b < order_n; b++) {
                if (g_jit_stop_counts[order[b]] >
                    g_jit_stop_counts[order[best]]) best = b;
            }
            int tmp = order[a]; order[a] = order[best]; order[best] = tmp;
        }
        for (int a = 0; a < order_n; a++) {
            int op = order[a];
            uint32_t c = g_jit_stop_counts[op];
            double pct = bailout_total ? (100.0 * c / bailout_total) : 0.0;
            fprintf(stderr, "  %6u  %-22s (%.1f%%)\n",
                    c, op_name((uint8_t)op), pct);
        }
    }
    if (jit_hot_enabled()) {
        /* Rows, not live chunks: see jit_unregister_chunk. The registry
         * is empty at this point in every normal run, so the dump merges
         * the unregister snapshots with whatever is still registered. */
        int live = g_chunks_count;
        int nrows = live + g_jit_hot_rows_count;
        EigsJitHotRow *rows = nrows
            ? calloc((size_t)nrows, sizeof *rows) : NULL;
        if (!rows) {
            /* Never exit silently with the flag set: an empty dump and a
             * broken dump looked identical for three months (#1176). */
            fprintf(stderr, "\n=== Hot chunks: none recorded ===\n");
            fprintf(stderr, "total chunk entries: 0\n");
            if (nrows) fprintf(stderr, "  (row allocation failed)\n");
        } else {
            int n = 0;
            for (int i = 0; i < live; i++)
                jit_hot_row_fill(&rows[n++], g_chunks[i], 0);
            for (int i = 0; i < g_jit_hot_rows_count; i++)
                rows[n++] = g_jit_hot_rows[i];   /* moves name ownership */
            g_jit_hot_rows_count = 0;

            /* Selection sort top-N by exec_count. Small set (~80 on DMG),
             * one-shot at exit, no need for a real sort. */
            int top = nrows < 30 ? nrows : 30;
            for (int a = 0; a < top; a++) {
                int best = a;
                for (int b = a + 1; b < nrows; b++)
                    if (rows[b].exec_count > rows[best].exec_count) best = b;
                if (best != a) {
                    EigsJitHotRow t = rows[a]; rows[a] = rows[best]; rows[best] = t;
                }
            }
            uint64_t total_exec = 0;
            for (int i = 0; i < nrows; i++) total_exec += rows[i].exec_count;
            /* Estimated native-byte coverage diagnostic. Frame entries
             * account for one trip through the chunk; interpreter back-edges
             * account for another trip through its bytecode. A compiled OSR
             * thunk contributes its covered bytes on each such trip. The
             * chunk length is deliberately the denominator for a back-edge:
             * the counter does not retain individual loop spans, so this is
             * a conservative estimate rather than silently ignoring loops. */
            uint64_t bytes_native = 0, bytes_total = 0;
            uint64_t bytes_native_top = 0, bytes_total_top = 0;
            fprintf(stderr, "\n=== Hot chunks (top %d of %d) ===\n",
                    top, nrows);
            fprintf(stderr, "total chunk entries: %" PRIu64 "\n", total_exec);
            int dropped = __atomic_load_n(&g_jit_hot_rows_dropped,
                                          __ATOMIC_RELAXED);
            if (dropped)
                fprintf(stderr,
                    "WARNING: %d chunk rows dropped (retained-row cap %d) "
                    "-- the figures below are INCOMPLETE\n",
                    dropped, JIT_HOT_ROWS_MAX);
            fprintf(stderr,
                "%-28s %12s  %3s  %6s  %5s %5s %6s  %4s  %3s %5s %5s  %s\n",
                "chunk", "exec", "jit", "pct", "adv", "len", "nat%", "bked",
                "osr", "oadv", "oent", "stop  oslots ocomp ofull");
            for (int a = 0; a < top; a++) {
                EigsJitHotRow *r = &rows[a];
                if (r->exec_count == 0) break;
                const char *jstate = r->jit_state == 2 ? "yes " :
                    r->jit_state == 1 ? "no  " :
                    r->jit_state == 3 ? "full" : "?   ";
                const char *ostate = r->osr_state == 2 ? "yes " :
                    r->osr_state == 1 ? "no  " :
                    r->osr_state == 3 ? "full" : "?   ";
                double pct = total_exec
                    ? (100.0 * (double)r->exec_count / (double)total_exec) : 0.0;
                double nat = r->code_len
                    ? (100.0 * (double)r->advance / (double)r->code_len) : 0.0;
                /* Display the raw advance with a RET tag when it is the
                 * RETURN sentinel, so the reader can distinguish
                 * "compiled to end of straight-line" from "compiled
                 * through a full return". */
                char adv_buf[16];
                if (r->jit_state == 2 && r->raw_advance == -1)
                    snprintf(adv_buf, sizeof adv_buf, "RET");
                else
                    snprintf(adv_buf, sizeof adv_buf, "%d", r->advance);
                fprintf(stderr,
                        "%-28s %12" PRIu64 "  %s  %5.1f%%  %5s %5d %5.1f%%  %4u  %s %5d %5d  %-12s %6u %5u %5u\n",
                        r->name ? r->name : "<anon>",
                        r->exec_count, jstate, pct, adv_buf, r->code_len, nat,
                        r->back_edge_count, ostate, r->osr_advance, r->osr_entry,
                        r->jit_state == 3 ? "<cache-full>" :
                        r->stop_op == OP_COUNT ? "<end>" : op_name(r->stop_op),
                        r->osr_slots,
                        r->osr_compiled, r->osr_cache_full);
                bytes_native_top += r->exec_count * (uint64_t)r->advance
                    + r->back_edge_count * (uint64_t)r->osr_advance;
                bytes_total_top  += (r->exec_count + r->back_edge_count)
                    * (uint64_t)r->code_len;
            }
            for (int i = 0; i < nrows; i++) {
                bytes_native += rows[i].exec_count * (uint64_t)rows[i].advance
                    + rows[i].back_edge_count * (uint64_t)rows[i].osr_advance;
                bytes_total  += (rows[i].exec_count + rows[i].back_edge_count)
                    * (uint64_t)rows[i].code_len;
            }
            double nat_share_top = bytes_total_top
                ? 100.0 * (double)bytes_native_top / (double)bytes_total_top : 0.0;
            double nat_share_all = bytes_total
                ? 100.0 * (double)bytes_native / (double)bytes_total : 0.0;
            fprintf(stderr,
                "native-byte share (top %d hot): %.1f%%   "
                "(all %d chunks): %.1f%%\n",
                top, nat_share_top, nrows, nat_share_all);
            fprintf(stderr,
                "  bytes native: %" PRIu64 " / total: %" PRIu64 "\n",
                bytes_native, bytes_total);
            for (int i = 0; i < nrows; i++)
                if (rows[i].owns_name) free(rows[i].name);
            free(rows);
        }
    }
    if (th->jit_cache) {
        jit_cache_free(th->jit_cache);
        th->jit_cache = NULL;
    }
    if (th->jit_hot_rows) {
        for (int i = 0; i < th->jit_hot_rows_count; i++)
            if (th->jit_hot_rows[i].owns_name) free(th->jit_hot_rows[i].name);
        free(th->jit_hot_rows);
        th->jit_hot_rows = NULL;
        th->jit_hot_rows_count = 0;
        th->jit_hot_rows_cap = 0;
    }
    if (th->jit_chunks) {
        free(th->jit_chunks);
        th->jit_chunks = NULL;
        th->jit_chunks_count = 0;
        th->jit_chunks_cap = 0;
    }
}

#if EIGS_JIT_ENABLED
/* A failed RX transition can fall back to the interpreter if nothing callable
 * lives here yet. Otherwise even returning to a native caller could execute
 * the RW mapping before the VM got a chance to observe an error. */
static int jit_reseal_cache(EigsJitCache *jc, int has_live_code) {
    if (jit_cache_seal(jc) == 0) return 1;
    if (has_live_code) {
        fputs("JIT: cannot restore execute permission on live code\n", stderr);
        abort();
    }
    return 0;
}

/* Finish one compiler reservation. x86-64 needs no padding between thunks.
 * Only the tail may shrink: a later allocation must keep its original address. */
static int jit_finish_reservation(EigsJitCache *jc, uint8_t *code,
                                  size_t reserved, size_t written, int publish) {
    size_t start = (size_t)(code - jc->base);
    int is_tail = start + reserved == jc->used;
    if (written > reserved) {
        /* If the excess is confined to unused arena space, preserve fallback
         * but quarantine the remainder. Outside it we cannot bound the damage. */
        if (!is_tail || written > jc->capacity - start) {
            fputs("JIT: emitter overran the code cache\n", stderr);
            abort();
        }
        jc->used = jc->capacity;
        jit_reseal_cache(jc, start != 0);
        return 0;
    }
    int sealed = jit_reseal_cache(jc, start != 0 || !is_tail);
    if (is_tail) jc->used = start + (publish && sealed ? written : 0);
    return publish && sealed;
}

/* Stage 3b: layout descriptor captured once via the VM layout probe. */
static int g_layout_inited = 0;
static EigsJitLayout g_layout;

static void ensure_layout(void) {
    if (g_layout_inited) return;
    eigs_jit_get_layout(&g_layout);
    g_layout_inited = 1;
}

/* `make jit-checked` (EIGS_JIT_CHECKED): each op whose emitted code indexes
 * an env's values[] directly gets a slot-witness call (emit_checked_local /
 * emit_checked_env_slot below); charge its bytes to the size estimate. */
#ifdef EIGS_JIT_CHECKED
#define JIT_CHECKED_BYTES 48
#define JIT_CHECKED_SCAN_EXTRA() (*extra_size += JIT_CHECKED_BYTES)
#else
#define JIT_CHECKED_SCAN_EXTRA() ((void)0)
#endif

/* Scan a chunk-start prefix of opcodes we can natively translate.
 * Returns prefix length in *bytes* (0 = nothing compilable). Sets
 * *needs_env_cache when the prefix touches fn_env->values[]; sets
 * *has_bail_op when the prefix contains an op that can bail at runtime
 * (currently OP_ADD / OP_SUB on non-num or overflowing operands). The
 * emitter uses these to size the prologue and to decide whether to
 * thread an advance-tracker register.
 *
 * Stage 4 supported set:
 *   OP_NULL/NUM_ZERO/NUM_ONE/
 *   OP_TRUE/OP_FALSE         — inline immediate push.
 *   OP_LINE                  — inline 32-bit store to current_line.
 *   OP_CONST [idx:16]        — pre-encoded slot push + inline incref for
 *                              heap.
 *   OP_GET_LOCAL [slot:16]   — load fn_env->values[slot]; inline
 *                              conditional incref.
 *   OP_SET_LOCAL [slot:16]   — load old, store new, conditional incref
 *                              of new, conditional decref of old (with
 *                              helper call to free_value on rc<=0).
 *   OP_DUP                   — duplicate TOS, conditional incref.
 *   OP_DUP2                  — duplicate top two slots, conditional
 *                              incref of each.
 *   OP_ADD / OP_SUB /
 *   OP_MUL / OP_DIV          — load both, type-check (immediate-num),
 *                              addsd/subsd/mulsd/divsd, NaN/overflow
 *                              check via abs-bits >= infinity; bail on any
 *                              check fail. Div-by-zero produces ±Inf
 *                              or NaN, both caught by the overflow
 *                              check — no separate divisor guard.
 *   OP_EQ / OP_NE / OP_LT /
 *   OP_GT / OP_LE / OP_GE    — load both, type-check (immediate-num),
 *                              ucomisd + cmovcc to materialize the
 *                              false/true bool slot bits (#1637). No output
 *                              overflow check needed (bounded). Type and
 *                              unordered checks bail to the interpreter.
 *   OP_POP                   — peephole `dec %ecx`, valid only when the
 *                              most recent push was an immediate whose
 *                              slot_decref is a no-op. GET_LOCAL/DUP/
 *                              DUP2/SET_LOCAL/ADD/SUB break the chain.
 */
/* entry_offset: starting byte offset within chunk->code at which the
 * thunk will begin execution. 0 for the existing from-zero compile;
 * non-zero is the OSR entry point (Phase 2+). The returned `last_good`
 * is still an *absolute* bytecode offset (one past the last good op).
 * The "no prefix" sentinel remains a literal 0 return — callers that
 * support entry_offset > 0 must additionally check `prefix > entry_offset`. */
static int jit_supported_prefix(const struct EigsChunk *chunk,
                                int entry_offset,
                                int *needs_env_cache, int *has_bail_op,
                                int *needs_frame_cache, int *extra_size,
                                uint8_t *stop_op, int *stop_offset) {
    int i = entry_offset, ops = 0, non_line_ops = 0;
    int last_good = entry_offset;
    *needs_env_cache = 0;
    *has_bail_op = 0;
    *needs_frame_cache = 0;  /* Stage 5b: %r15 = &frames[fc-1] in prologue */
    *extra_size = 0;         /* Stage 5: native bytes beyond the per-byte
                              * budget (only 1-byte INDEX_SET needs this) */
    *stop_op = OP_COUNT;   /* sentinel: ran off the end with no break */
    *stop_offset = 0;
    while (i < chunk->code_len) {
        uint8_t op = chunk->code[i];
        if (op == OP_NULL || op == OP_NUM_ZERO || op == OP_NUM_ONE ||
            op == OP_TRUE || op == OP_FALSE) {
            i += 1; ops++; non_line_ops++;
        } else if (op == OP_CONST) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t idx = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            if (idx >= chunk->const_count) { *stop_op = op; *stop_offset = i; break; }
            Value *v = chunk->constants[idx];
            if (!v) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
        } else if (op == OP_GET_LOCAL) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            /* #348: the emitter writes env->values[slot] with no bounds
             * check, relying on the reserve-local_count invariant. Bytecode
             * that violates it (hand-built descriptors) must interpret this
             * op instead — the interpreter raises the runtime error. */
            {
                uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
                if ((int)slot >= chunk->local_count) { *stop_op = op; *stop_offset = i; break; }
            }
            i += 3; ops++; non_line_ops++;
            *needs_env_cache = 1;
            JIT_CHECKED_SCAN_EXTRA();
        } else if (op == OP_GET_NAME) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t idx = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            /* Helper needs chunk->env_ic and chunk->const_interns to be
             * non-NULL; the compiler always allocates env_ic when there
             * are any string constants, but guard anyway. */
            if (!chunk->env_ic || !chunk->const_interns ||
                idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
            /* Stage 5b: inline EnvIC fast path reads frame->env via the
             * %r15 frame cache; helper fallback still needs %r14=chunk. */
            *needs_frame_cache = 1;
            JIT_CHECKED_SCAN_EXTRA();
            /* Result could be any slot type (whatever the binding holds).
             * Subsequent OP_POP cannot use the immediate peephole. */
        } else if (op == OP_SET_NAME || op == OP_SET_NAME_LOCAL ||
                   op == OP_SET_FN_NAME_LOCAL) {
            /* Stage 4x: 3-byte ops [op][name_idx:16]. Helpers run the
             * interpreter case verbatim (trace hook, EnvIC, resolve/
             * create). Stack untouched — the value stays on TOS — and
             * no error paths. Same chunk-pointer guards as GET_NAME;
             * has_bail_op so %r14=chunk is loaded in the prologue.
             * last_imm defaults to 0 after these, which is correct:
             * a preceding OBSERVE_ASSIGN may have promoted the TOS to
             * a tracked pointer. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t sidx = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            if (!chunk->env_ic || !chunk->const_interns ||
                sidx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
            *needs_frame_cache = 1;   /* Stage 5b inline IC fast path */
            JIT_CHECKED_SCAN_EXTRA();
        } else if (op == OP_LOCAL_IDX_GET) {
            /* 5-byte op: [op][slot:16][idx:16]. Helper handles VAL_BUFFER/
             * VAL_LIST/VAL_STR dispatch and reports a latched error.
             * Its bailout writes r13d, so even an index-only prefix needs
             * the saved advance registers and epilogue writeback. */
            if (i + 5 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 5; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_LOCAL_DOT_GET) {
            /* Stage 4m: 5-byte op [op][slot:16][name_idx:16]. Helper needs
             * chunk pointer for const_interns/const_hashes lookup — same
             * shape as OP_GET_NAME. Stage 5d: the dict-cache-hit fast
             * path inlines via %r12 (fn_env values), so needs_env_cache. */
            if (i + 5 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t name_idx = (uint16_t)(chunk->code[i + 3] |
                                           ((uint16_t)chunk->code[i + 4] << 8));
            if (!chunk->const_interns || name_idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 5; ops++; non_line_ops++;
            *has_bail_op = 1;
            *needs_env_cache = 1;
            JIT_CHECKED_SCAN_EXTRA();
        } else if (op == OP_LOCAL_IDX_DOT_GET) {
            /* Stage 4v: 7-byte op [op][slot:16][list_idx:16][name_idx:16].
             * Helper needs chunk pointer (const_interns/const_hashes) —
             * forces has_bail_op=1 so %r14=chunk is set in prologue.
             * Was 48% of DMG bailouts before chaining. */
            if (i + 7 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t name_idx = (uint16_t)(chunk->code[i + 5] |
                                           ((uint16_t)chunk->code[i + 6] << 8));
            if (!chunk->const_interns || name_idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 7; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_DOT_GET) {
            /* Stage 4q-f: 3-byte op [op][name_idx:16]. Pop target, push
             * target.name — sp neutral. Helper needs chunk pointer. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t name_idx = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
            if (!chunk->const_interns || name_idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_DOT_SET) {
            /* Stage 5g: 3-byte op [op][name_idx:16]. Pop value + target,
             * push value back (net sp -1) — helper runs CASE(DOT_SET)
             * verbatim. Was the last unsupported op in the DMG main
             * loop. Pushed value type is opaque (vm_push bridge), so
             * the OP_POP peephole chain breaks (default last_imm = 0). */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t name_idx = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
            if (!chunk->const_interns || name_idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_LOCAL_DOT_SET) {
            /* Stage 4q-d: 5-byte op [op][slot:16][name_idx:16]. Mirror of
             * LOCAL_DOT_GET on the write side. Helper writes
             * local[slot].name = TOS without popping; TOS slot type is
             * unchanged from the perspective of subsequent ops (the next
             * OP_POP clears it). has_bail_op=1 for the runtime_error path
             * on non-dict target. */
            if (i + 5 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t name_idx = (uint16_t)(chunk->code[i + 3] |
                                           ((uint16_t)chunk->code[i + 4] << 8));
            if (!chunk->const_interns || name_idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 5; ops++; non_line_ops++;
            *has_bail_op = 1;
            *needs_env_cache = 1;   /* Stage 5d inline fast path */
            JIT_CHECKED_SCAN_EXTRA();
        } else if (op == OP_SET_LOCAL) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            /* #348: same bounds rule as OP_GET_LOCAL above. */
            {
                uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
                if ((int)slot >= chunk->local_count) { *stop_op = op; *stop_offset = i; break; }
            }
            i += 3; ops++; non_line_ops++;
            *needs_env_cache = 1;
            *has_bail_op = 1;   /* #1063: %r14=chunk for the traced slow path */
            JIT_CHECKED_SCAN_EXTRA();
        } else if (op == OP_DUP) {
            i += 1; ops++; non_line_ops++;
        } else if (op == OP_DUP2) {
            i += 1; ops++; non_line_ops++;
        } else if (op == OP_ADD || op == OP_SUB ||
                   op == OP_MUL || op == OP_DIV) {
            i += 1; ops++; non_line_ops++;
            *has_bail_op = 1;
            /* Stage 5e: the tracked-operand loaders + commit decrefs
             * grow these 1-byte ops well past the per-byte budget. */
            *extra_size += 320;
            /* Result type at runtime is num (when not bailed), so
             * subsequent OP_POP is still a no-op-decref. */
        } else if (op == OP_EQ || op == OP_NE || op == OP_LT ||
                   op == OP_GT || op == OP_LE || op == OP_GE) {
            i += 1; ops++; non_line_ops++;
            *has_bail_op = 1;
            *extra_size += 320;   /* Stage 5e loaders + decrefs */
            /* #1637: the result is the false/true TAG_BOOL immediate, so
             * OP_POP after a comparison remains a no-op peephole. */
        } else if (op == OP_NEG || op == OP_NOT) {
            i += 1; ops++; non_line_ops++;
            *has_bail_op = 1;
            if (op == OP_NEG) *extra_size += 32; /* R2.1 NaN guard */
        } else if (op == OP_JUMP || op == OP_JUMP_BACK) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            /* #267: an OSR thunk (entry_offset > 0) is invoked at a hot loop
             * header with the LIVE stack pointer. Its job is to accelerate
             * THAT loop body — once the loop's own back-edge (a JUMP_BACK
             * whose target == entry_offset) is emitted, the loop is complete
             * and any further ops are the post-loop continuation. For an
             * INNER loop that continuation is ENCLOSING-loop code, compiled
             * against the enclosing loop's stack frame — but the OSR thunk
             * entered mid-nest at the inner header, so running that code
             * natively read the wrong (reserved-null / stale) stack slots and
             * corrupted execution (forced-OSR EIGS_JIT_OSR_THRESHOLD=1,
             * dynamics__solve.eigs: nondeterministic "cannot index num", a
             * null INDEX_GET target). Confining each OSR thunk to its own
             * loop body — the post-loop tail interprets — fixes it and is the
             * correct OSR boundary anyway: every nested loop now gets its own
             * tight thunk instead of one over-reaching inner thunk. The
             * from-zero compile (entry_offset == 0) is unaffected: it enters
             * at the function start where the stack frame matches the
             * compiler's tracking, so its loops + tails stay in one thunk. */
            int stop_after_backedge = 0;
            if (op == OP_JUMP_BACK && entry_offset > 0) {
                uint16_t boff = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
                if (i + 3 - (int)boff == entry_offset) stop_after_backedge = 1;
            }
            i += 3; ops++; non_line_ops++;
            /* Uses r13d/r14 machinery to either chain into native code at
             * the target or bail with jit_advance = target. */
            *has_bail_op = 1;
            if (stop_after_backedge) {
                *stop_op = OP_JUMP_BACK; *stop_offset = i; break;
            }
            /* Stack TOS at the jump target is whatever the predecessor
             * left — opaque to this scanner. */
        } else if (op == OP_JUMP_IF_FALSE || op == OP_JUMP_IF_TRUE) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
            /* TOS was popped — new TOS is unknown to us. */
        } else if (op == OP_JUMP_IF_FALSE_PEEK || op == OP_JUMP_IF_TRUE_PEEK) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
            /* PEEK leaves the (arbitrary-typed) condition operand on the stack
             * — for `and`/`or` the left operand can be a heap value — so the
             * following OP_POP must NOT assume an immediate. The emitter treats
             * these as last_imm pass-through (see the last_imm switch). */
        } else if (op == OP_ITER_NEXT) {
            /* Stage 4q-a: 3-byte op [op][exit_offset:16]. Helper does the
             * iter step against g_vm.stack[sp-1] and returns 1 (exhausted),
             * 0 (pushed an element), or 2 (read raised). Exhaustion branches
             * to the exit target; error exits the thunk with post-op advance.
             * has_bail_op preserves r13/r14 and publishes that advance even
             * when this is the prefix's only fallible opcode.
             * Fall-through TOS may be a heap pointer (VAL_LIST element)
             * or an immediate num (VAL_BUFFER element) — cannot guarantee
             * immediate, so disable the OP_POP peephole. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_INDEX_GET) {
            /* Stage 4q-c: 1-byte op. Helper pops 2 (idx, target), pushes
             * 1 result and returns the pending error status. The emitter
             * immediately exits on error, with post-op advance for CHECK_ERROR.
             * has_bail_op=1 preserves r13/r14 and publishes that advance even
             * when this is the prefix's only fallible opcode. Pushed value
             * type is opaque to the scanner. */
            i += 1; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_INDEX_SET) {
            /* Stage 4v: 1-byte op. Helper pops 3 (val, idx, target) and
             * pushes val back (net sp -2); full opcode semantics live in
             * the helper. A pending error immediately bails to CHECK_ERROR; native
             * execution must not continue to the following opcode. Pushed value type is opaque.
             *
             * Stage 5a: the emitter now inlines the buffer-write fast
             * path (guards + store + decref) ahead of the helper call.
             * ~260 native bytes for a 1-byte opcode blows the per-byte
             * size budget — account the overflow explicitly. */
            i += 1; ops++; non_line_ops++;
            *has_bail_op = 1;
            *extra_size += 224; /* includes slow-path error bailout */
        } else if (op == OP_LOOP_STALL_NAMED || op == OP_LOOP_CAP_NAMED) {
            /* Stage 4w: 5-byte op [op][exit_offset:16][counter_name:16]. Helper returns
             * 1 when the loop must exit (stall / iteration cap); the
             * emitter conditional-jumps to the exit target — exactly
             * the ITER_NEXT shape. Stack untouched. Both opcodes have the
             * same shape; only the helper differs (cap vs stall+cap). */
            if (i + 5 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 5; ops++; non_line_ops++;
            *has_bail_op = 1;
            *extra_size += 5; /* immediate counter-slot helper argument */
        } else if (op == OP_LOOP_ENTER_NAMED) {
            /* Three-byte loop-entry diagnostic reset.  The helper publishes
             * zero through the same env/cache path as the interpreter. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
            *extra_size += 5; /* immediate counter-slot helper argument */
        } else if (op == OP_LOOP_EXIT_NAMED) {
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
            *extra_size += 5;
        } else if (op == OP_CALL) {
            /* Stage 4r: 3-byte op [op][argc:16]. Helper handles the
             * VAL_BUILTIN case inline; for VAL_FN / VAL_CLOSURE / non-
             * callable, the helper returns 1 without touching the stack
             * and the emitter bails via the standard pre-set %r13d =
             * op_start pattern so the interpreter re-executes the call.
             * has_bail_op=1 because we need the bail-back-to-CALL path. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_RETURN) {
            /* Stage 4s: 1-byte op, terminates the function. Helper does
             * the full frame teardown + result push; emitter pre-sets
             * %r13d = (uint32_t)-1 so the epilogue's writeback lands a
             * sentinel in chunk->jit_advance, which vm_run's post-thunk
             * code uses to resync frame/ip/chunk (or return result as
             * Value* when frame_count <= base_frame).
             *
             * has_bail_op=1 to enable the per-op r13d advance writeback
             * machinery (the epilogue branch on has_bail_op). We also
             * stop the scan here — bytes after RETURN are unreachable
             * within this thunk, mirroring how OP_JUMP terminates.
             *
             * Stage 4u: record stop_op = OP_RETURN before break so the
             * histogram distinguishes RETURN-terminated prefixes from
             * scanner-walked-off-end (which keeps stop_op = OP_COUNT). */
            *stop_op = op; *stop_offset = i;
            i += 1; ops++; non_line_ops++;
            last_good = i;
            *has_bail_op = 1;
            break;
        } else if (op == OP_RETURN_NULL) {
            /* Stage 4t: 1-byte op, same sentinel pattern as OP_RETURN
             * but pushes slot_null() rather than the TOS. The DMG hot
             * dump showed this as the #2 single-op blocker (16.5% of
             * stops), affecting write_r8 / cpu_mem_write / alu_xor /
             * push16 / set_hl.
             *
             * Stage 4u: same stop_op fix as OP_RETURN. */
            *stop_op = op; *stop_offset = i;
            i += 1; ops++; non_line_ops++;
            last_good = i;
            *has_bail_op = 1;
            break;
        } else if (op == OP_POP) {
            /* Always supported — emitter picks the path via its local
             * `last_imm` tracker (peephole `dec %ecx` when the prior
             * push was an immediate, else load + conditional decref).
             * Neither path bails, so no has_bail_op tax. */
            i += 1; ops++; non_line_ops++;
        } else if (op == OP_OBSERVE_ASSIGN) {
            /* Stage 4o: 3-byte op [op][name_idx:16]. Helper needs
             * chunk->const_interns (const_hashes may be NULL — helper
             * fills lazily). Forces has_bail_op=1 so %r14=chunk is set
             * in the prologue, same as OP_GET_NAME. The helper may
             * mutate stack[sp-1] (immediate-num → tracked ptr), so any
             * subsequent OP_POP cannot use the immediate peephole. */
            /* #211/#231: OSR-compiled observed-assign loops used to leak one
             * Value per taken-branch iteration. #211 root-caused it to the
             * OSR thunk and fixed it conservatively by bailing here when
             * entry_offset > 0 (forfeiting JIT acceleration for the canonical
             * `loop while improving: x is refine(x)` shape). #231 found the
             * real cause — the OP_POP last_imm peephole was unsound at a
             * forward-jump merge (see the emit loop) — and fixed it there, so
             * this bail is removed and observed-assign loops OSR-compile again. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t name_idx = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
            if (!chunk->const_interns || name_idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_OBSERVE_ASSIGN_LOCAL) {
            /* Stage 4o: 3-byte op [op][slot:16]. Helper reads prior
             * value directly from frame->fn_env->values[slot] — no
             * chunk pointer needed, so no has_bail_op tax. */
            /* #211/#231: OSR bail removed — see OP_OBSERVE_ASSIGN above. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
        } else if (op == OP_REPORT_SLOT) {
            /* #262 C.2: 3-byte [op][slot:16]. Helper reads frame->fn_env and
             * pushes a result — emitter reloads %ecx from g_vm.sp after the
             * call. No chunk (local slot always exists), so no has_bail_op. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 3; ops++; non_line_ops++;
        } else if (op == OP_OBSERVE_NAME_POST) {
            /* #262 C.2: 3-byte [op][name_idx:16]. Helper needs chunk->const_interns;
             * has_bail_op forces %r14=chunk. Peeks TOS, no stack change. */
            if (i + 3 > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            uint16_t np_idx = (uint16_t)(chunk->code[i + 1] |
                                         ((uint16_t)chunk->code[i + 2] << 8));
            if (!chunk->const_interns || np_idx >= chunk->const_count) {
                *stop_op = op; *stop_offset = i; break;
            }
            i += 3; ops++; non_line_ops++;
            *has_bail_op = 1;
        } else if (op == OP_UNOBSERVED_BEGIN || op == OP_UNOBSERVED_END) {
            /* Stage 4q-e: 1-byte ops, just inc/dec a TLS counter. Emitted
             * inline as 9-byte FS-prefixed inc/dec dword [disp32] — no
             * call, no bail, no sp/env interaction. */
            i += 1; ops++; non_line_ops++;
        } else if (op == OP_BINARY_LINE_END) {
            i += 1; ops++;
        } else if (op == OP_LINE || op == OP_BINARY_LINE) {
            /* #630: [op][line:32] = 5 bytes. */
            int width = opcode_operand_bytes(op);
            if (i + 1 + width > chunk->code_len) { *stop_op = op; *stop_offset = i; break; }
            i += 1 + width; ops++;
        } else {
            *stop_op = op; *stop_offset = i;
            break;
        }
        last_good = i;
    }
    if (non_line_ops == 0 || ops < 3) return 0;
    return last_good;
}

/* Upper bound on emitted bytes:
 *   prologue 23 (always) + 35 (env-cache when needs_env_cache) +
 *                          17 (advance tracker init when has_bail_op) +
 *                          45 (frame cache when needs_frame_cache) +
 *   epilogue 10 (always) +  7 (advance writeback when has_bail_op) +
 *   192 bytes/op worst case + 7 bytes/op advance update when
 *   has_bail_op + extra_size accumulated by the scanner for ops whose
 *   inline fast path overruns the per-byte budget (Stage 5a INDEX_SET:
 *   ~310 native bytes for a 1-byte opcode). The caller advances
 *   frame->ip by chunk->jit_advance, which is initialized at compile
 *   time to the full prefix but may be overwritten by the thunk on bail.
 *
 * The 192-byte budget covers OP_MOD (load + 2 type checks + zero-check
 * + xmm setup + push/movabs/call/pop + extract + overflow check + store
 * ≈ 150 bytes) and the Stage 5b inline-IC SET_NAME (~320 bytes against
 * a 3-byte opcode's 576 budget). Smaller ops use a fraction of the
 * slack. */
static size_t jit_estimate_size(int prefix, int needs_env_cache,
                                int has_bail_op, int needs_frame_cache,
                                int extra_size) {
    /* The macOS prologue replaces a 9-byte %fs read with a 17-byte
     * push/movabs/call/pop/mov-to-rbx sequence (8 bytes wider) to
     * route eigs_current through the TLV-aware helper. */
#if defined(__APPLE__)
    const int prologue_baseline = 25 + 8;
#else
    const int prologue_baseline = 25;
#endif
    return prologue_baseline + (needs_env_cache ? 35 : 0) +
           (has_bail_op ? 17 : 0) + (needs_frame_cache ? 45 : 0) +
           10 + (has_bail_op ? 11 : 0) +
           (size_t)prefix * (192 + (has_bail_op ? 6 : 0)) +
           (size_t)extra_size;
}

/* ---- x86-64 encoding helpers ---- */

static uint8_t *emit_u8(uint8_t *w, uint8_t b)         { *w++ = b; return w; }
static uint8_t *emit_u32(uint8_t *w, uint32_t v)       { memcpy(w, &v, 4); return w + 4; }
static uint8_t *emit_u64(uint8_t *w, uint64_t v)       { memcpy(w, &v, 8); return w + 8; }

/* mov %fs:0, %rsi  — load TLS base into %rsi (9 bytes). Used in the
 * dict-cache probe to materialize tls_base for `lea g_dict_cache_tpoff
 * (%rsi, %rax, 1), %rsi` since %rbx is now &EigsThread.vm (heap) and
 * no longer carries tls_base. */
static uint8_t *emit_load_fs_zero_rsi(uint8_t *w) {
    *w++ = 0x64; *w++ = 0x48; *w++ = 0x8B;
    *w++ = 0x34; *w++ = 0x25;
    return emit_u32(w, 0);
}

#if !defined(__APPLE__)
/* mov %fs:disp32, %rbx  (9 bytes) — load a TLS 64-bit value into %rbx.
 * Used in the prologue (Linux only) to materialize `eigs_current` so
 * the follow-up `mov off_thread_vm(%rbx), %rbx` resolves to the live
 * VM ptr. On Darwin the prologue calls eigs_jit_load_eigs_current
 * instead. */
static uint8_t *emit_mov_fs_disp32_to_rbx(uint8_t *w, int32_t disp) {
    *w++ = 0x64; *w++ = 0x48; *w++ = 0x8B; *w++ = 0x1C; *w++ = 0x25;
    return emit_u32(w, (uint32_t)disp);
}
#endif

/* mov disp32(%rbx), %rax  (7 bytes) — load qword from VM[disp] into
 * %rax. Used to chase `vm->owner` (the EigsThread back-pointer) so
 * mid-thunk eigs_current accesses go through %rbx instead of a TLS
 * read at every site; portable across Linux ELF and Darwin Mach-O.
 * Encoding: 48 (REX.W) 8B (MOV r, r/m) 83 (ModR/M = 10 000 011,
 * mod=disp32 rm=%rbx, reg=%rax) disp32. */
static uint8_t *emit_mov_disp32_rbx_to_rax(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x83;
    return emit_u32(w, (uint32_t)disp);
}

#if defined(__APPLE__)
/* mov %rax, %rbx  (3 bytes) — used by the Darwin prologue to move
 * `&eigs_current` (returned in %rax by the TLS-aware helper) into
 * %rbx where the rest of the prologue expects it. Encoding:
 * 48 (REX.W) 89 (MOV r/m, r) C3 (ModR/M = 11 000 011). */
static uint8_t *emit_mov_rax_to_rbx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xC3; return w;
}
#endif

/* mov disp32(%rbx), %rbx  (7 bytes) — load qword from [rbx+disp32]
 * into %rbx. Encoding: 48 (REX.W) 8B 9B disp32. */
static uint8_t *emit_mov_disp32_rbx_to_rbx(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x9B;
    return emit_u32(w, (uint32_t)disp);
}

/* incl disp32(%rax)  (6 bytes) — increment dword at [rax+disp32].
 * Encoding: FF /0 with ModR/M=10 000 000 (mod=disp32, reg=/0, rm=rax). */
static uint8_t *emit_incl_disp32_rax(uint8_t *w, int32_t disp) {
    *w++ = 0xFF; *w++ = 0x80;
    return emit_u32(w, (uint32_t)disp);
}

/* decl disp32(%rax)  (6 bytes) — symmetric to emit_incl_disp32_rax.
 * Encoding: FF /1 with ModR/M=10 001 000. */
static uint8_t *emit_decl_disp32_rax(uint8_t *w, int32_t disp) {
    *w++ = 0xFF; *w++ = 0x88;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%rbx), %ecx  — load 32-bit (6 bytes) */
static uint8_t *emit_mov_disp32_rbx_to_ecx(uint8_t *w, int32_t disp) {
    *w++ = 0x8B; *w++ = 0x8B;
    return emit_u32(w, (uint32_t)disp);
}

/* mov %ecx, disp32(%rbx)  — store 32-bit (6 bytes) */
static uint8_t *emit_mov_ecx_to_disp32_rbx(uint8_t *w, int32_t disp) {
    *w++ = 0x89; *w++ = 0x8B;
    return emit_u32(w, (uint32_t)disp);
}

/* movabs $imm64, %rax  (10 bytes) */
static uint8_t *emit_movabs_rax(uint8_t *w, uint64_t imm) {
    *w++ = 0x48; *w++ = 0xB8;
    return emit_u64(w, imm);
}

/* mov %rax, disp32(%rbx, %rcx, 8)  — store 64-bit at stack[sp] (8 bytes) */
static uint8_t *emit_store_rax_at_stack(uint8_t *w, int32_t off_stack) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0x84; *w++ = 0xCB;
    return emit_u32(w, (uint32_t)off_stack);
}

/* movl $imm32, disp32(%rbx)  (10 bytes) */
static uint8_t *emit_movl_imm_at_disp32_rbx(uint8_t *w, int32_t disp,
                                            int32_t value) {
    *w++ = 0xC7; *w++ = 0x83;
    w = emit_u32(w, (uint32_t)disp);
    return emit_u32(w, (uint32_t)value);
}

/* movl $imm32, (%rax)  (6 bytes) — store immediate to *(int32_t*)%rax. Used to
 * stamp a global whose address was just baked into %rax via movabs. */
static uint8_t *emit_movl_imm_at_rax(uint8_t *w, int32_t value) {
    *w++ = 0xC7; *w++ = 0x00;
    return emit_u32(w, (uint32_t)value);
}

/* inc %ecx (2 bytes) */
static uint8_t *emit_inc_ecx(uint8_t *w) { *w++ = 0xFF; *w++ = 0xC1; return w; }
/* dec %ecx (2 bytes) */
static uint8_t *emit_dec_ecx(uint8_t *w) { *w++ = 0xFF; *w++ = 0xC9; return w; }

/* movabs $imm64, %rdi  (10 bytes) */
static uint8_t *emit_movabs_rdi(uint8_t *w, uint64_t imm) {
    *w++ = 0x48; *w++ = 0xBF;
    return emit_u64(w, imm);
}

/* lock addl $1, disp32(%rdi)  — atomic refcount increment (8 bytes) */
static uint8_t *emit_lock_addl_1_disp32_rdi(uint8_t *w, int32_t disp) {
    *w++ = 0xF0; *w++ = 0x83; *w++ = 0x87;
    w = emit_u32(w, (uint32_t)disp);
    *w++ = 0x01;
    return w;
}

/* mov disp32(%rbx), %eax   — load 32-bit (6 bytes) */
static uint8_t *emit_mov_disp32_rbx_to_eax(uint8_t *w, int32_t disp) {
    *w++ = 0x8B; *w++ = 0x83;
    return emit_u32(w, (uint32_t)disp);
}

/* #1425: 32-bit stores for the scoped line caches. %eax/%rdx are scratch. */
static uint8_t *emit_mov_eax_to_disp32_rbx(uint8_t *w, int32_t disp) {
    *w++ = 0x89; *w++ = 0x83;
    return emit_u32(w, (uint32_t)disp);
}

static uint8_t *emit_mov_disp32_rbx_to_edx(uint8_t *w, int32_t disp) {
    *w++ = 0x8B; *w++ = 0x93;
    return emit_u32(w, (uint32_t)disp);
}

/* dec %eax (2 bytes) */
static uint8_t *emit_dec_eax(uint8_t *w) { *w++ = 0xFF; *w++ = 0xC8; return w; }

/* imul $imm32, %rax, %rax  (7 bytes) */
static uint8_t *emit_imul_imm32_rax(uint8_t *w, int32_t imm) {
    *w++ = 0x48; *w++ = 0x69; *w++ = 0xC0;
    return emit_u32(w, (uint32_t)imm);
}

/* lea disp32(%rbx, %rax, 1), %r12   — &g_vm.frames[fc-1] (8 bytes) */
static uint8_t *emit_lea_rbx_rax_to_r12(uint8_t *w, int32_t disp) {
    *w++ = 0x4C; *w++ = 0x8D; *w++ = 0xA4; *w++ = 0x03;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%r12), %r12   — chase pointer through frame->fn_env then
 * env->values (9 bytes per chase: REX.WRB + opcode + SIB + disp32).
 * We always use disp32 since field offsets may be large. */
static uint8_t *emit_mov_disp32_r12_to_r12(uint8_t *w, int32_t disp) {
    *w++ = 0x4D; *w++ = 0x8B; *w++ = 0xA4; *w++ = 0x24;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%r12), %rax   — load 8-byte slot from cached values base
 * at compile-time-known offset (9 bytes). */
static uint8_t *emit_mov_disp32_r12_to_rax(uint8_t *w, int32_t disp) {
    *w++ = 0x49; *w++ = 0x8B; *w++ = 0x84; *w++ = 0x24;
    return emit_u32(w, (uint32_t)disp);
}

/* mov %rax, %rdx  (3 bytes) */
static uint8_t *emit_mov_rax_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xC2; return w;
}
/* mov %rax, %rdi  (3 bytes) */
static uint8_t *emit_mov_rax_rdi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xC7; return w;
}
/* shr $48, %rdx  (4 bytes) */
static uint8_t *emit_shr_48_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xC1; *w++ = 0xEA; *w++ = 0x30; return w;
}
/* shl $16, %rdi  (4 bytes) */
static uint8_t *emit_shl_16_rdi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xC1; *w++ = 0xE7; *w++ = 0x10; return w;
}
/* shr $16, %rdi  (4 bytes) */
static uint8_t *emit_shr_16_rdi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xC1; *w++ = 0xEF; *w++ = 0x10; return w;
}
/* cmp $imm32, %edx  (6 bytes) */
static uint8_t *emit_cmp_imm32_edx(uint8_t *w, uint32_t imm) {
    *w++ = 0x81; *w++ = 0xFA;
    return emit_u32(w, imm);
}
/* testb $1, disp32(%rdi)  (7 bytes) */
static uint8_t *emit_testb_1_disp32_rdi(uint8_t *w, int32_t disp) {
    *w++ = 0xF6; *w++ = 0x87;
    w = emit_u32(w, (uint32_t)disp);
    *w++ = 0x01;
    return w;
}
/* jb rel8 (2 bytes); patch second byte to be (target - end_of_jb). */
static uint8_t *emit_jb_rel8(uint8_t *w, uint8_t **patch) {
    *w++ = 0x72; *patch = w; *w++ = 0x00; return w;
}
/* jnz rel8 (2 bytes) */
static uint8_t *emit_jnz_rel8(uint8_t *w, uint8_t **patch) {
    *w++ = 0x75; *patch = w; *w++ = 0x00; return w;
}
/* jg rel8 (2 bytes) — jump if signed greater (skip free_value when rc>0) */
static uint8_t *emit_jg_rel8(uint8_t *w, uint8_t **patch) {
    *w++ = 0x7F; *patch = w; *w++ = 0x00; return w;
}

/* mov disp32(%rbx, %rcx, 8), %rax  — load 8-byte slot from stack at
 * disp32+sp*8 (8 bytes). Pass disp32 = off_stack - k*8 to address
 * stack[sp-k]. */
static uint8_t *emit_load_stack_to_rax(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x84; *w++ = 0xCB;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%r12), %rsi  — load 8 bytes from values[]+slot (9 bytes) */
static uint8_t *emit_mov_disp32_r12_to_rsi(uint8_t *w, int32_t disp) {
    *w++ = 0x49; *w++ = 0x8B; *w++ = 0xB4; *w++ = 0x24;
    return emit_u32(w, (uint32_t)disp);
}

/* mov %rax, disp32(%r12)  — store 8 bytes to values[]+slot (9 bytes) */
static uint8_t *emit_mov_rax_to_disp32_r12(uint8_t *w, int32_t disp) {
    *w++ = 0x49; *w++ = 0x89; *w++ = 0x84; *w++ = 0x24;
    return emit_u32(w, (uint32_t)disp);
}

/* mov %rsi, %rdx (3 bytes) */
static uint8_t *emit_mov_rsi_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xF2; return w;
}
/* mov %rsi, %rdi (3 bytes) */
static uint8_t *emit_mov_rsi_rdi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xF7; return w;
}

/* lock subl $1, disp32(%rdi)  — atomic refcount decrement (8 bytes) */
static uint8_t *emit_lock_subl_1_disp32_rdi(uint8_t *w, int32_t disp) {
    *w++ = 0xF0; *w++ = 0x83; *w++ = 0xAF;
    w = emit_u32(w, (uint32_t)disp);
    *w++ = 0x01;
    return w;
}

/* push %rcx (1 byte) — also re-aligns %rsp from 8-mod-16 to 0-mod-16. */
static uint8_t *emit_push_rcx(uint8_t *w) { *w++ = 0x51; return w; }
/* pop %rcx (1 byte) */
static uint8_t *emit_pop_rcx(uint8_t *w) { *w++ = 0x59; return w; }
/* call *%rax (2 bytes) */
static uint8_t *emit_call_rax(uint8_t *w) { *w++ = 0xFF; *w++ = 0xD0; return w; }

/* Emit inline conditional incref of a slot held in %rax.
 *
 * Sequence (~32 bytes):
 *   mov %rax, %rdx;  shr $48, %rdx;
 *   cmp $0xFFFB, %edx;  jb .skip       // immediate (num/null/bool)
 *   mov %rax, %rdi;  shl $16, %rdi;  shr $16, %rdi   // mask payload
 *   lock addl $1, off_refcount(%rdi)
 *  .skip:
 *
 * Returns the advanced write pointer; aborts (sets *bail=1) on rel8
 * overflow. */
static uint8_t *emit_conditional_incref_rax(uint8_t *w, int *bail) {
    w = emit_mov_rax_rdx(w);
    w = emit_shr_48_rdx(w);
    w = emit_cmp_imm32_edx(w, 0xFFFB);
    uint8_t *jb_patch;
    w = emit_jb_rel8(w, &jb_patch);
    uint8_t *jb_after = w;
    w = emit_mov_rax_rdi(w);
    w = emit_shl_16_rdi(w);
    w = emit_shr_16_rdi(w);
    w = emit_lock_addl_1_disp32_rdi(w, (int32_t)offsetof(Value, refcount));
    int jb_rel = (int)(w - jb_after);
    if (jb_rel > 127) { *bail = 1; return w; }
    *jb_patch = (uint8_t)jb_rel;
    return w;
}

/* ---- Stage 4d: SSE / bail helpers ---- */

/* push %r13 (2 bytes), pop %r13 (2 bytes). Advance tracker. */
static uint8_t *emit_push_r13(uint8_t *w)  { *w++=0x41; *w++=0x55; return w; }
static uint8_t *emit_pop_r13(uint8_t *w)   { *w++=0x41; *w++=0x5D; return w; }
/* push %r14 (2 bytes), pop %r14 (2 bytes). Chunk pointer. */
static uint8_t *emit_push_r14(uint8_t *w)  { *w++=0x41; *w++=0x56; return w; }
static uint8_t *emit_pop_r14(uint8_t *w)   { *w++=0x41; *w++=0x5E; return w; }

/* movabs $imm64, %r14  (10 bytes) — chunk pointer. */
static uint8_t *emit_movabs_r14(uint8_t *w, uint64_t imm) {
    *w++ = 0x49; *w++ = 0xBE;
    return emit_u64(w, imm);
}

/* mov %r14, %rdi  (3 bytes) — pass chunk pointer to a helper. */
static uint8_t *emit_mov_r14_rdi(uint8_t *w) {
    *w++ = 0x4C; *w++ = 0x89; *w++ = 0xF7;
    return w;
}

/* mov $imm32, %esi  (5 bytes) — pass a 32-bit immediate as 2nd helper arg. */
static uint8_t *emit_mov_imm32_esi(uint8_t *w, uint32_t imm) {
    *w++ = 0xBE;
    return emit_u32(w, imm);
}

/* mov $imm32, %edi  (5 bytes) — pass a 32-bit immediate as 1st helper arg. */
static uint8_t *emit_mov_imm32_edi(uint8_t *w, uint32_t imm) {
    *w++ = 0xBF;
    return emit_u32(w, imm);
}

/* mov $imm32, %edx  (5 bytes) — pass a 32-bit immediate as 3rd helper arg. */
static uint8_t *emit_mov_imm32_edx(uint8_t *w, uint32_t imm) {
    *w++ = 0xBA;
    return emit_u32(w, imm);
}

/* mov $imm32, %ecx  (5 bytes) — pass a 32-bit immediate as 4th helper arg.
 * Clobbers the sp cache; caller must have already synced %ecx → g_vm.sp
 * and must reload g_vm.sp → %ecx after the call returns. */
static uint8_t *emit_mov_imm32_ecx(uint8_t *w, uint32_t imm) {
    *w++ = 0xB9;
    return emit_u32(w, imm);
}

/* mov $imm32, %r13d  (6 bytes) — set advance tracker. */
static uint8_t *emit_mov_imm32_r13d(uint8_t *w, uint32_t imm) {
    *w++ = 0x41; *w++ = 0xBD;
    return emit_u32(w, imm);
}

/* mov %r13d, disp32(%r14)  (7 bytes) — write advance to chunk. */
static uint8_t *emit_mov_r13d_to_disp32_r14(uint8_t *w, int32_t disp) {
    *w++ = 0x45; *w++ = 0x89; *w++ = 0xAE;
    return emit_u32(w, (uint32_t)disp);
}

/* movabs $imm64, %rsi  (10 bytes) — generic 64-bit immediate to rsi. */
static uint8_t *emit_movabs_rsi(uint8_t *w, uint64_t imm) {
    *w++ = 0x48; *w++ = 0xBE;
    return emit_u64(w, imm);
}

/* cmp $imm32, %esi  (6 bytes) */
static uint8_t *emit_cmp_imm32_esi(uint8_t *w, uint32_t imm) {
    *w++ = 0x81; *w++ = 0xFE;
    return emit_u32(w, imm);
}

/* shr $48, %rsi  (4 bytes) */
static uint8_t *emit_shr_48_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xC1; *w++ = 0xEE; *w++ = 0x30; return w;
}

/* %rsi = the biased exponent of the double in %rsi: add %rsi,%rsi drops the
 * sign, shr $53 drops the mantissa. 0x7FF means inf or NaN (#2528). */
static uint8_t *emit_exponent_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x01; *w++ = 0xF6;              /* add %rsi, %rsi */
    *w++ = 0x48; *w++ = 0xC1; *w++ = 0xEE; *w++ = 0x35; /* shr $53, %rsi  */
    return w;
}

/* mov %rax, %rsi  (3 bytes) */
static uint8_t *emit_mov_rax_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xC6; return w;
}
/* mov %rdx, %rsi  (3 bytes) */
static uint8_t *emit_mov_rdx_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xD6; return w;
}

/* mov disp32(%rbx, %rcx, 8), %rdx  (8 bytes) — load stack slot to rdx. */
static uint8_t *emit_load_stack_to_rdx(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x94; *w++ = 0xCB;
    return emit_u32(w, (uint32_t)disp);
}

/* mov %rax, disp32(%rbx, %rcx, 8)  (8 bytes) — store at offset+sp*8. */
static uint8_t *emit_store_rax_at_disp_stack(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0x84; *w++ = 0xCB;
    return emit_u32(w, (uint32_t)disp);
}

/* movq %rax, %xmm0  (5 bytes): 66 48 0F 6E C0 */
static uint8_t *emit_movq_rax_xmm0(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x6E; *w++ = 0xC0; return w;
}
/* movq %rdx, %xmm1  (5 bytes): 66 48 0F 6E CA */
static uint8_t *emit_movq_rdx_xmm1(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x6E; *w++ = 0xCA; return w;
}
/* movq %xmm1, %rax  (5 bytes): 66 48 0F 7E C8 */
static uint8_t *emit_movq_xmm1_rax(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x7E; *w++ = 0xC8; return w;
}
/* addsd %xmm0, %xmm1  (4 bytes): F2 0F 58 C8  (xmm1 = xmm1 + xmm0) */
static uint8_t *emit_addsd_xmm0_xmm1(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x0F; *w++ = 0x58; *w++ = 0xC8; return w;
}
/* subsd %xmm0, %xmm1  (4 bytes): F2 0F 5C C8  (xmm1 = xmm1 - xmm0) */
static uint8_t *emit_subsd_xmm0_xmm1(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x0F; *w++ = 0x5C; *w++ = 0xC8; return w;
}
/* mulsd %xmm0, %xmm1  (4 bytes): F2 0F 59 C8  (xmm1 = xmm1 * xmm0) */
static uint8_t *emit_mulsd_xmm0_xmm1(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x0F; *w++ = 0x59; *w++ = 0xC8; return w;
}
/* divsd %xmm0, %xmm1  (4 bytes): F2 0F 5E C8  (xmm1 = xmm1 / xmm0) */
static uint8_t *emit_divsd_xmm0_xmm1(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x0F; *w++ = 0x5E; *w++ = 0xC8; return w;
}

/* cvttsd2si %xmm0, %rax  (5 bytes: F2 48 0F 2C C0) — truncating
 * double→int64. Used by INT_BINOP arms to mirror `(int64_t)d`. */
static uint8_t *emit_cvttsd2si_xmm0_rax(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x2C; *w++ = 0xC0; return w;
}
/* cvttsd2si %xmm1, %rdx  (5 bytes: F2 48 0F 2C D1) */
static uint8_t *emit_cvttsd2si_xmm1_rdx(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x2C; *w++ = 0xD1; return w;
}
/* #1740 exactness round-trip for the bitwise arms: cvtsi2sd the truncated
 * int64 back into %xmm2 and ucomisd it against the source operand. Unequal
 * (fractional, or out of range: cvttsd2si gave INT64_MIN) or unordered → the
 * caller jumps to a bail slot and the VM re-executes the op and raises. */
/* cvtsi2sd %rax, %xmm2  (5 bytes: F2 48 0F 2A D0) */
static uint8_t *emit_cvtsi2sd_rax_xmm2(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x2A; *w++ = 0xD0; return w;
}
/* cvtsi2sd %rdx, %xmm2  (5 bytes: F2 48 0F 2A D2) */
static uint8_t *emit_cvtsi2sd_rdx_xmm2(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x2A; *w++ = 0xD2; return w;
}
/* ucomisd %xmm0, %xmm2  (4 bytes: 66 0F 2E D0) */
static uint8_t *emit_ucomisd_xmm0_xmm2(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x0F; *w++ = 0x2E; *w++ = 0xD0; return w;
}
/* ucomisd %xmm1, %xmm2  (4 bytes: 66 0F 2E D1) */
static uint8_t *emit_ucomisd_xmm1_xmm2(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x0F; *w++ = 0x2E; *w++ = 0xD1; return w;
}
/* cvtsi2sd %rdx, %xmm0  (5 bytes: F2 48 0F 2A C2) — int64→double. */
static uint8_t *emit_cvtsi2sd_rdx_xmm0(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x2A; *w++ = 0xC2; return w;
}
/* movq %xmm0, %rax  (5 bytes: 66 48 0F 7E C0) — extract low qword of
 * xmm0 (which now holds the converted double result) into rax for
 * storage at stack[sp-2]. */
static uint8_t *emit_movq_xmm0_rax(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x7E; *w++ = 0xC0; return w;
}
/* and %rax, %rdx  (3 bytes: 48 21 C2) — rdx &= rax */
static uint8_t *emit_and_rax_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x21; *w++ = 0xC2; return w;
}
/* or %rax, %rdx  (3 bytes: 48 09 C2) — rdx |= rax */
static uint8_t *emit_or_rax_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x09; *w++ = 0xC2; return w;
}
/* xor %rax, %rdx  (3 bytes: 48 31 C2) — rdx ^= rax */
static uint8_t *emit_xor_rax_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x31; *w++ = 0xC2; return w;
}
/* mov %rax, %rcx  (3 bytes: 48 89 C1) — copy rax → rcx so cl carries
 * the shift count for shl/shr by %cl. Caller must push %rcx first
 * (we use %rcx as the sp cache) and pop after. */
static uint8_t *emit_mov_rax_rcx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xC1; return w;
}
/* shl %cl, %rdx  (3 bytes: 48 D3 E2) — rdx <<= cl */
static uint8_t *emit_shl_cl_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xD3; *w++ = 0xE2; return w;
}
/* sar %cl, %rdx  (3 bytes: 48 D3 FA) — arithmetic right shift, used
 * for OP_SHR. The VM's `INT_BINOP(SHR, >>)` casts to int64_t before
 * shifting, and GCC defines signed `>>` as arithmetic (sign-extending)
 * — so SAR is the correct match, not SHR. */
static uint8_t *emit_sar_cl_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xD3; *w++ = 0xFA; return w;
}

/* xor %rdx, %rax  (3 bytes: 48 31 D0) — rax ^= rdx. Used by OP_NEG to
 * flip the IEEE-754 sign bit (rdx holds 0x8000000000000000). */
static uint8_t *emit_xor_rdx_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x31; *w++ = 0xD0; return w;
}
/* btr $63, %rax  (5 bytes: 48 0F BA F0 3F) — clear sign bit of %rax.
 * Used by OP_NOT so ±0.0 both compare as zero. ModRM /6 = BTR; /7 is
 * BTC (flip), which is a subtle one-bit difference and a tempting trap. */
static uint8_t *emit_btr_63_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x0F; *w++ = 0xBA; *w++ = 0xF0; *w++ = 0x3F;
    return w;
}
/* test %rax, %rax  (3 bytes: 48 85 C0) — sets ZF=1 iff %rax == 0. */
static uint8_t *emit_test_rax_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x85; *w++ = 0xC0; return w;
}
/* cmove %rsi, %rdx  (4 bytes: 48 0F 44 D6) — if ZF=1, rdx ← rsi. */
static uint8_t *emit_cmove_rsi_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x0F; *w++ = 0x44; *w++ = 0xD6; return w;
}
/* not %rax  (3 bytes: 48 F7 D0) — rax = ~rax. */
static uint8_t *emit_not_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xF7; *w++ = 0xD0; return w;
}
/* cvtsi2sd %rax, %xmm0  (5 bytes: F2 48 0F 2A C0) — int64 → double,
 * the inverse of cvttsd2si. Used by OP_BNOT to box the integer back. */
static uint8_t *emit_cvtsi2sd_rax_xmm0(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x2A; *w++ = 0xC0; return w;
}
/* mov %rdx, disp32(%rbx, %rcx, 8)  — store rdx-typed result at
 * stack[sp-k]. Pair with disp = off_stack - k*8. (8 bytes) */
static uint8_t *emit_store_rdx_at_disp_stack(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0x94; *w++ = 0xCB;
    return emit_u32(w, (uint32_t)disp);
}

/* ucomisd %xmm0, %xmm1  (4 bytes: 66 0F 2E C8) — AT&T order: compares
 * %xmm1 (= a) with %xmm0 (= b). Sets ZF/PF/CF per IEEE-754 ordered
 * comparison. PF=1 if either is NaN; the comparison emitter bails on
 * that flag before materializing or committing a bool result. */
static uint8_t *emit_ucomisd_xmm0_xmm1(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x0F; *w++ = 0x2E; *w++ = 0xC8; return w;
}

/* movabs $imm64, %rdx  (10 bytes) */
static uint8_t *emit_movabs_rdx(uint8_t *w, uint64_t imm) {
    *w++ = 0x48; *w++ = 0xBA;
    return emit_u64(w, imm);
}

/* cmovcc %rdx, %rax  (4 bytes: 48 0F 4X C2) — conditional 64-bit move
 * of %rdx into %rax when CC holds. `cc_byte` is the second opcode
 * byte: 0x44=cmove, 0x45=cmovne, 0x42=cmovb, 0x43=cmovae,
 * 0x46=cmovbe, 0x47=cmova. */
static uint8_t *emit_cmovcc_rdx_rax(uint8_t *w, uint8_t cc_byte) {
    *w++ = 0x48; *w++ = 0x0F; *w++ = cc_byte; *w++ = 0xC2; return w;
}

/* jae rel32  (6 bytes): 0F 83 disp32. Returns patch pointer to disp32. */
static uint8_t *emit_jae_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0x0F; *w++ = 0x83; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* jmp rel32  (5 bytes): E9 disp32 — unconditional. */
static uint8_t *emit_jmp_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0xE9; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* je rel32  (6 bytes): 0F 84 disp32 — jump if ZF=1 (was zero / equal). */
static uint8_t *emit_je_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0x0F; *w++ = 0x84; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* jne rel32  (6 bytes): 0F 85 disp32 — jump if ZF=0 (non-zero). */
static uint8_t *emit_jne_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0x0F; *w++ = 0x85; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* Patch a previously-emitted rel32 conditional/unconditional jmp.
 * `patch` is the address of the 4-byte displacement (returned by the
 * emit_* function). `target` is the destination address. */
static void patch_rel32(uint8_t *patch, uint8_t *target) {
    int32_t disp = (int32_t)(target - (patch + 4));
    memcpy(patch, &disp, 4);
}

/* xor %r13d, %r13d  (3 bytes: 45 31 ED) — clear advance tracker. */
static uint8_t *emit_xor_r13d_r13d(uint8_t *w) {
    *w++ = 0x45; *w++ = 0x31; *w++ = 0xED; return w;
}

/* btr $63, %rdx  (5 bytes: 48 0F BA F2 3F) — clear sign bit of %rdx. */
static uint8_t *emit_btr_63_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x0F; *w++ = 0xBA; *w++ = 0xF2; *w++ = 0x3F;
    return w;
}
/* btr $63, %rsi  (5 bytes: 48 0F BA F6 3F) — clear sign bit of %rsi. */
static uint8_t *emit_btr_63_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x0F; *w++ = 0xBA; *w++ = 0xF6; *w++ = 0x3F;
    return w;
}
/* test %rsi, %rsi  (3 bytes: 48 85 F6) — ZF=1 iff %rsi == 0. */
static uint8_t *emit_test_rsi_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x85; *w++ = 0xF6; return w;
}
/* movq %rdx, %xmm0  (5 bytes: 66 48 0F 6E C2) — int64-to-double-bits
 * transfer used to set up the dividend (a) for fmod(a, b). */
static uint8_t *emit_movq_rdx_xmm0(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x6E; *w++ = 0xC2; return w;
}
/* movq %rax, %xmm1  (5 bytes: 66 48 0F 6E C8) — set up the divisor (b)
 * for fmod(a, b). */
static uint8_t *emit_movq_rax_xmm1(uint8_t *w) {
    *w++ = 0x66; *w++ = 0x48; *w++ = 0x0F; *w++ = 0x6E; *w++ = 0xC8; return w;
}

/* cmp %rsi, %rdx  (3 bytes: 48 39 F2) */
static uint8_t *emit_cmp_rsi_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x39; *w++ = 0xF2; return w;
}

/* Emit immediate-num type check: copy %rax (or %rdx) to %rsi, shift
 * down 48, compare to QNaN start (0xFFF8), and jae rel32 → bail patch.
 * (3 + 4 + 6 + 6 = 19 bytes.) */
static uint8_t *emit_immediate_num_check_rax(uint8_t *w, uint8_t **patch) {
    w = emit_mov_rax_rsi(w);
    w = emit_shr_48_rsi(w);
    w = emit_cmp_imm32_esi(w, 0xFFF8);
    return emit_jae_rel32(w, patch);
}
static uint8_t *emit_immediate_num_check_rdx(uint8_t *w, uint8_t **patch) {
    w = emit_mov_rdx_rsi(w);
    w = emit_shr_48_rsi(w);
    w = emit_cmp_imm32_esi(w, 0xFFF8);
    return emit_jae_rel32(w, patch);
}

/* Emit non-finite result check in %rax: clear sign in a copy and compare
 * magnitude to infinity bits; jae bails so the interpreter publishes math
 * status and opt-in strict errors. Every finite f64 remains native. */
static uint8_t *emit_overflow_check_rax(uint8_t *w, uint64_t max_bits,
                                        uint8_t **patch) {
    w = emit_mov_rax_rdx(w);
    w = emit_btr_63_rdx(w);
    w = emit_movabs_rsi(w, max_bits);
    w = emit_cmp_rsi_rdx(w);
    return emit_jae_rel32(w, patch);
}

/* emit_conditional_decref_rsi / emit_decref_tail_rdi live after the
 * je/jmp rel8 primitives below — the #307 hook arm they emit needs
 * emit_cmpl_imm32_disp32_rdi / emit_je_rel8 / emit_jmp_rel8 in scope. */

/* ---- Stage 5: inline fast-path encodings ---- */

/* push %r15 (2 bytes), pop %r15 (2 bytes). Frame-pointer cache. */
static uint8_t *emit_push_r15(uint8_t *w)  { *w++=0x41; *w++=0x57; return w; }
static uint8_t *emit_pop_r15(uint8_t *w)   { *w++=0x41; *w++=0x5F; return w; }

/* lea disp32(%rbx, %rax, 1), %r15  — &g_vm.frames[fc-1] (8 bytes). */
static uint8_t *emit_lea_rbx_rax_to_r15(uint8_t *w, int32_t disp) {
    *w++ = 0x4C; *w++ = 0x8D; *w++ = 0xBC; *w++ = 0x03;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%r15), %r12  (7 bytes) — derive fn_env from cached frame. */
static uint8_t *emit_mov_disp32_r15_to_r12(uint8_t *w, int32_t disp) {
    *w++ = 0x4D; *w++ = 0x8B; *w++ = 0xA7;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%r15), %rdx  (7 bytes) — load frame->env / frame->fn_env. */
static uint8_t *emit_mov_disp32_r15_to_rdx(uint8_t *w, int32_t disp) {
    *w++ = 0x49; *w++ = 0x8B; *w++ = 0x97;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%rbx, %rcx, 8), %rdi  (8 bytes) — stack slot → %rdi. */
static uint8_t *emit_load_stack_to_rdi(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0xBC; *w++ = 0xCB;
    return emit_u32(w, (uint32_t)disp);
}

/* mov disp32(%rbx, %rcx, 8), %r8  (8 bytes) — stack slot → %r8. */
static uint8_t *emit_load_stack_to_r8(uint8_t *w, int32_t disp) {
    *w++ = 0x4C; *w++ = 0x8B; *w++ = 0x84; *w++ = 0xCB;
    return emit_u32(w, (uint32_t)disp);
}

/* sub $imm8, %ecx  (3 bytes) — drop multiple stack slots at once. */
static uint8_t *emit_sub_imm8_ecx(uint8_t *w, uint8_t imm) {
    *w++ = 0x83; *w++ = 0xE9; *w++ = imm; return w;
}

/* cmpl $imm32, disp32(%rdi)  (10 bytes) — Value type check. */
static uint8_t *emit_cmpl_imm32_disp32_rdi(uint8_t *w, int32_t disp,
                                           uint32_t imm) {
    *w++ = 0x81; *w++ = 0xBF;
    w = emit_u32(w, (uint32_t)disp);
    return emit_u32(w, imm);
}

/* cvttsd2si %xmm0, %r8d  (5 bytes) — 32-bit truncation, matches the
 * interpreter's `(int)d` index cast. */
static uint8_t *emit_cvttsd2si_xmm0_r8d(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x44; *w++ = 0x0F; *w++ = 0x2C; *w++ = 0xC0; return w;
}
/* cvtsi2sd %r8d, %xmm1  (5 bytes) — 32-bit source, for the integrality
 * round-trip test ((double)(int)d == d). */
static uint8_t *emit_cvtsi2sd_r8d_xmm1(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x41; *w++ = 0x0F; *w++ = 0x2A; *w++ = 0xC8; return w;
}
/* jp rel32  (6 bytes): 0F 8A — jump if PF=1 (unordered ucomisd). */
static uint8_t *emit_jp_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0x0F; *w++ = 0x8A; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* cmp disp32(%rdi), %r8d  (7 bytes) — bounds check r8d vs count;
 * unsigned jae catches both i >= count and i < 0. */
static uint8_t *emit_cmp_disp32_rdi_r8d(uint8_t *w, int32_t disp) {
    *w++ = 0x44; *w++ = 0x3B; *w++ = 0x87;
    return emit_u32(w, (uint32_t)disp);
}
/* mov disp32(%rdi), %rsi  (7 bytes) — buffer data pointer. */
static uint8_t *emit_mov_disp32_rdi_to_rsi(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0xB7;
    return emit_u32(w, (uint32_t)disp);
}
/* movsd %xmm0, (%rsi, %r8, 8)  (6 bytes) — buffer element store. */
static uint8_t *emit_movsd_xmm0_to_rsi_r8_8(uint8_t *w) {
    *w++ = 0xF2; *w++ = 0x42; *w++ = 0x0F; *w++ = 0x11;
    *w++ = 0x04; *w++ = 0xC6; return w;
}

/* cmp %rdx, disp32(%rax)  (7 bytes) — IC starting_env identity check. */
static uint8_t *emit_cmp_rdx_disp32_rax(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x39; *w++ = 0x90;
    return emit_u32(w, (uint32_t)disp);
}
/* cmp %rdx, disp32(%r15) — active env versus the cached function/module home. */
static uint8_t *emit_cmp_rdx_disp32_r15(uint8_t *w, int32_t disp) {
    *w++ = 0x49; *w++ = 0x39; *w++ = 0x97;
    return emit_u32(w, (uint32_t)disp);
}
/* mov disp32(%rdx), %rsi  (7 bytes) — env->binding_version load.
 * #1674 round 2: binding_version is uint64 now, so this is a REX.W 64-bit load
 * (was a 32-bit `mov …, %esi`). A 32-bit load + compare against the widened
 * EnvIC.{starting,target}_ver would be a silent-wrong truncation. */
static uint8_t *emit_mov_disp32_rdx_to_rsi(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0xB2;
    return emit_u32(w, (uint32_t)disp);
}
/* cmp %rsi, disp32(%rax)  (7 bytes) — IC version compare.
 * #1674 round 2: REX.W 64-bit compare against EnvIC.{starting,target}_ver
 * (uint64), matching the 64-bit binding_version load above. */
static uint8_t *emit_cmp_rsi_disp32_rax(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x39; *w++ = 0xB0;
    return emit_u32(w, (uint32_t)disp);
}
/* cmpb $imm8, disp32(%rax)  (8 bytes) — IC walk_depth check. */
static uint8_t *emit_cmpb_imm8_disp32_rax(uint8_t *w, int32_t disp,
                                          uint8_t imm) {
    *w++ = 0x80; *w++ = 0xB8;
    w = emit_u32(w, (uint32_t)disp);
    *w++ = imm; return w;
}
/* mov disp32(%rdx), %rdx  (7 bytes) — env->parent chase. */
static uint8_t *emit_mov_disp32_rdx_to_rdx(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x92;
    return emit_u32(w, (uint32_t)disp);
}
/* test %rdx, %rdx  (3 bytes) — NULL-parent check. */
static uint8_t *emit_test_rdx_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x85; *w++ = 0xD2; return w;
}
/* mov disp32(%rax), %esi  (6 bytes) — IC slot_idx load (GET). */
static uint8_t *emit_mov_disp32_rax_to_esi(uint8_t *w, int32_t disp) {
    *w++ = 0x8B; *w++ = 0xB0;
    return emit_u32(w, (uint32_t)disp);
}
/* mov (%rdx, %rsi, 8), %rax  (4 bytes) — values[slot_idx] load. */
static uint8_t *emit_mov_rdx_rsi8_to_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x04; *w++ = 0xF2; return w;
}
/* mov disp32(%rax), %r9d  (7 bytes) — IC slot_idx load (SET). */
static uint8_t *emit_mov_disp32_rax_to_r9d(uint8_t *w, int32_t disp) {
    *w++ = 0x44; *w++ = 0x8B; *w++ = 0x88;
    return emit_u32(w, (uint32_t)disp);
}
/* mov disp32(%rdx), %r10  (7 bytes) — env->values base (SET). */
static uint8_t *emit_mov_disp32_rdx_to_r10(uint8_t *w, int32_t disp) {
    *w++ = 0x4C; *w++ = 0x8B; *w++ = 0x92;
    return emit_u32(w, (uint32_t)disp);
}
/* mov (%r10, %r9, 8), %rsi  (4 bytes) — old slot load. */
static uint8_t *emit_mov_r10_r9_8_to_rsi(uint8_t *w) {
    *w++ = 0x4B; *w++ = 0x8B; *w++ = 0x34; *w++ = 0xCA; return w;
}
/* mov %r8, (%r10, %r9, 8)  (4 bytes) — new slot store. */
static uint8_t *emit_mov_r8_to_r10_r9_8(uint8_t *w) {
    *w++ = 0x4F; *w++ = 0x89; *w++ = 0x04; *w++ = 0xCA; return w;
}
/* mov %r8, %rsi  (3 bytes) */
static uint8_t *emit_mov_r8_rsi(uint8_t *w) {
    *w++ = 0x4C; *w++ = 0x89; *w++ = 0xC6; return w;
}
/* mov %rdi, %rsi  (3 bytes) */
static uint8_t *emit_mov_rdi_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xFE; return w;
}
/* mov %r8, %rdi  (3 bytes) */
static uint8_t *emit_mov_r8_rdi(uint8_t *w) {
    *w++ = 0x4C; *w++ = 0x89; *w++ = 0xC7; return w;
}
/* mov disp32(%rdx), %rdi  (7 bytes) — env->assign_counts load. */
static uint8_t *emit_mov_disp32_rdx_to_rdi(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0xBA;
    return emit_u32(w, (uint32_t)disp);
}
/* test %rdi, %rdi  (3 bytes) */
static uint8_t *emit_test_rdi_rdi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x85; *w++ = 0xFF; return w;
}
/* incl (%rdi, %r9, 4)  (4 bytes) — assign_counts[slot_idx]++. */
static uint8_t *emit_incl_rdi_r9_4(uint8_t *w) {
    *w++ = 0x42; *w++ = 0xFF; *w++ = 0x04; *w++ = 0x8F; return w;
}
/* cmpl $0, (%rax)  (3 bytes) — g_trace_hist test via baked address. */
static uint8_t *emit_cmpl_0_mem_rax(uint8_t *w) {
    *w++ = 0x83; *w++ = 0x38; *w++ = 0x00; return w;
}
static uint8_t *emit_mov_disp32_rax_to_rax(uint8_t *w, int32_t disp);
static uint8_t *emit_cmpl_imm32_disp32_rax(uint8_t *w, int32_t disp, uint32_t imm);
static uint8_t *emit_jne_rel32(uint8_t *w, uint8_t **patch);
static uint8_t *emit_je_rel32(uint8_t *w, uint8_t **patch);
static void patch_rel32(uint8_t *patch, uint8_t *target);
/* #972: the observer gate, inline, ahead of an observe helper call.
 *
 *     mov    off_vm_owner(%rbx), %rax        ; EigsThread*
 *     mov    off_thread_state(%rax), %rax    ; EigsState*
 *     cmpl   $0, off_state_obs_needed(%rax)  ; compile-time half
 *     jne    .call
 *     movabs $&g_trace_obs_hist_storage, %rax
 *     cmpl   $0, (%rax)                      ; runtime half (a tape recording)
 *     je     .skip                           ; <- caller patches after the call
 * .call:
 *
 * Exactly eigs_obs_gate_open() (eigenscript.h), read live: the gate can open
 * mid-run (a runtime arming, SIGUSR1, a descriptor), so nothing is baked but
 * the trace flag's ADDRESS — the storage symbol, as the SET_NAME arms do.
 * The plain loads are relaxed atomics at ISA level on x86 (the recorded JIT
 * rule). Before this, a read-free program's OSR'd loop paid a full helper
 * call per assignment (call, TOS decode, slot/name resolution) only to
 * return at the helper's own gate test — the one residual #1034/#1024 left
 * on #972. %rax is scratch between ops; the stack is untouched, so last_imm
 * is the same on both arms of the merge. */
static uint8_t *emit_obs_gate_test(uint8_t *w, uint8_t **skip_patch) {
    uint8_t *call_p;
    w = emit_mov_disp32_rbx_to_rax(w, g_layout.off_vm_owner);
    w = emit_mov_disp32_rax_to_rax(w, g_layout.off_thread_state);
    w = emit_cmpl_imm32_disp32_rax(w, g_layout.off_state_obs_needed, 0);
    w = emit_jne_rel32(w, &call_p);
    w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&g_trace_obs_hist_storage);
    w = emit_cmpl_0_mem_rax(w);
    w = emit_je_rel32(w, skip_patch);
    patch_rel32(call_p, w);
    return w;
}
/* mov (%rax), %rax  (3 bytes) — deref a baked pointer-to-pointer (#410:
 * load the registered abort-flag pointer before testing the flag). */
static uint8_t *emit_mov_mem_rax_to_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x00; return w;
}
/* je rel8 (2 bytes) */
static uint8_t *emit_je_rel8(uint8_t *w, uint8_t **patch) {
    *w++ = 0x74; *patch = w; *w++ = 0x00; return w;
}
/* jmp rel8 (2 bytes) */
static uint8_t *emit_jmp_rel8(uint8_t *w, uint8_t **patch) {
    *w++ = 0xEB; *patch = w; *w++ = 0x00; return w;
}
/* #1637 bool fast paths. test $1, %al (2 bytes): ZF=1 iff the low bit is
 * clear — for a TAG_BOOL slot, iff it is false. */
static uint8_t *emit_test_1_al(uint8_t *w) {
    *w++ = 0xA8; *w++ = 0x01; return w;
}
/* xor $1, %rax (4 bytes): flips a TAG_BOOL slot between false and true. */
static uint8_t *emit_xor_1_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xF0; *w++ = 0x01; return w;
}
/* Resolve a rel8 placeholder to `target`; sets *abort on overflow (the
 * caller abandons the compile, as for every other rel8 site). */
static void patch_rel8_to(uint8_t *p, uint8_t *target, int *abort_flag) {
    long rel = (long)(target - (p + 1));
    if (rel > 127 || rel < -128) { *abort_flag = 1; return; }
    *p = (uint8_t)(int8_t)rel;
}
/* Branch to *patch unless %rax holds a TAG_BOOL slot. Clobbers %rsi. */
static uint8_t *emit_jump_unless_bool_rax(uint8_t *w, uint8_t **patch) {
    w = emit_mov_rax_rsi(w);
    w = emit_shr_48_rsi(w);
    w = emit_cmp_imm32_esi(w, 0xFFF9);           /* TAG_BOOL >> 48 */
    return emit_jnz_rel8(w, patch);
}
/* jle rel8 (2 bytes) — jump if signed less-or-equal (take the free_value
 * arm when the decremented refcount reached zero). */
static uint8_t *emit_jle_rel8(uint8_t *w, uint8_t **patch) {
    *w++ = 0x7E; *patch = w; *w++ = 0x00; return w;
}

/* Shared decref tail: %rdi = heap Value* (caller already peeled tags).
 * With with_hook, mirrors slot_decref (value_slot.h) INCLUDING the #307
 * possible-cycle-root hook — a LIST/DICT that lost a ref but stayed
 * alive may now root a garbage cycle. Without the hook, a cycle whose
 * registration was cleared by a collection (gc_collect_cycles unbuffers
 * live candidates) and whose last external ref is then dropped by
 * emitted code is invisible to the exit collector and leaks (#728; the
 * C paths re-buffer on every rc>0 decref, this path did not).
 *
 * with_hook=1 at the sites that drop ARBITRARY values: OP_POP, the
 * SET_LOCAL swap, and the inline SET_NAME old-binding decref. The binop
 * commit decrefs and INDEX_SET pass 0 — their type guards bail non-num
 * (non-buffer) operands to the interpreter BEFORE any commit decref
 * runs, so a list/dict can never reach those decrefs and the hook arm
 * would be pure I-cache bloat in the hottest templates (measured ~12%
 * on bench_dmg_shape when emitted unconditionally).
 *
 * Sequence (~76 bytes worst case with the hook arm):
 *   lock subl $1, off_refcount(%rdi);  jle .free
 *   cmpl $VAL_LIST, off_type(%rdi);  je .note
 *   cmpl $VAL_DICT, off_type(%rdi);  jne .skip
 *  .note:
 *   testb $1, off_gc_buffered(%rdi);  jnz .skip
 *   push %rcx;  movabs $gc_note_possible_root, %rax;  call *%rax;
 *   pop %rcx;  jmp .skip
 *  .free:
 *   push %rcx;  movabs $free_value, %rax;  call *%rax;  pop %rcx
 *  .skip:
 *
 * gc_note_possible_root re-checks enabled/in-gc/MT/buffered itself; the
 * inline type + buffered guards only keep the common case call-free.
 * gc_buffered is a 0/1 unsigned char, so testb $1 is exact. Both call
 * arms use the free_value push-%rcx alignment wrapper. Clobbers
 * %rax/%rdx/%rdi/%rsi. Sets *bail=1 on rel8 overflow. */
static uint8_t *emit_decref_tail_rdi(uint8_t *w, int *bail, int with_hook) {
    w = emit_lock_subl_1_disp32_rdi(w, (int32_t)offsetof(Value, refcount));

    if (!with_hook) {
        /* Pre-#728 shape: rc>0 skips straight past the free arm. */
        uint8_t *jg_p;
        w = emit_jg_rel8(w, &jg_p);
        uint8_t *jg_after = w;
        w = emit_push_rcx(w);
        w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&free_value);
        w = emit_call_rax(w);
        w = emit_pop_rcx(w);
        int jg_rel = (int)(w - jg_after);
        if (jg_rel > 127) { *bail = 1; return w; }
        *jg_p = (uint8_t)jg_rel;
        return w;
    }

    uint8_t *jle_p, *je_p, *jne_p, *jnz_buf_p, *jmp_p;
    w = emit_jle_rel8(w, &jle_p);
    uint8_t *jle_after = w;
    /* rc survived: #307 hook arm. */
    w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, type),
                                   (uint32_t)VAL_LIST);
    w = emit_je_rel8(w, &je_p);
    uint8_t *je_after = w;
    w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, type),
                                   (uint32_t)VAL_DICT);
    w = emit_jnz_rel8(w, &jne_p);   /* jne == jnz */
    uint8_t *jne_after = w;
    /* .note: */
    int je_rel = (int)(w - je_after);
    w = emit_testb_1_disp32_rdi(w, (int32_t)offsetof(Value, gc_buffered));
    w = emit_jnz_rel8(w, &jnz_buf_p);
    uint8_t *jnz_buf_after = w;
    w = emit_push_rcx(w);
    w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&gc_note_possible_root);
    w = emit_call_rax(w);
    w = emit_pop_rcx(w);
    w = emit_jmp_rel8(w, &jmp_p);
    uint8_t *jmp_after = w;
    /* .free: refcount hit 0 — free_value(%rdi). */
    int jle_rel = (int)(w - jle_after);
    w = emit_push_rcx(w);
    w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&free_value);
    w = emit_call_rax(w);
    w = emit_pop_rcx(w);
    /* .skip: */
    int jne_rel  = (int)(w - jne_after);
    int jnz_buf_rel = (int)(w - jnz_buf_after);
    int jmp_rel  = (int)(w - jmp_after);
    if (jle_rel > 127 || je_rel > 127 ||
        jne_rel > 127 || jnz_buf_rel > 127 || jmp_rel > 127) {
        *bail = 1; return w;
    }
    *jle_p = (uint8_t)jle_rel;
    *je_p  = (uint8_t)je_rel;
    *jne_p = (uint8_t)jne_rel;
    *jnz_buf_p = (uint8_t)jnz_buf_rel;
    *jmp_p = (uint8_t)jmp_rel;
    return w;
}

/* Emit inline conditional decref of a slot held in %rsi.
 *
 * Tag-peels the slot (immediates skip), masks the payload into %rdi,
 * then runs the shared decref tail above (~92 bytes worst case with
 * the #307 hook arm, ~66 without — see emit_decref_tail_rdi for when
 * with_hook is required). Uses %rax/%rdx/%rdi/%rsi as scratch — caller
 * must not depend on these surviving. Returns advanced write pointer;
 * sets *bail=1 on rel8 overflow. */
static uint8_t *emit_conditional_decref_rsi_hook(uint8_t *w, int *bail,
                                                 int with_hook) {
    w = emit_mov_rsi_rdx(w);
    w = emit_shr_48_rdx(w);
    w = emit_cmp_imm32_edx(w, 0xFFFB);
    uint8_t *jb_patch;
    w = emit_jb_rel8(w, &jb_patch);
    uint8_t *jb_after = w;
    w = emit_mov_rsi_rdi(w);
    w = emit_shl_16_rdi(w);
    w = emit_shr_16_rdi(w);
    w = emit_decref_tail_rdi(w, bail, with_hook);
    int jb_rel = (int)(w - jb_after);
    if (jb_rel > 127) { *bail = 1; return w; }
    *jb_patch = (uint8_t)jb_rel;
    return w;
}
/* Hookless variant: only for decrefs whose value is type-guarded away
 * from LIST/DICT before the decref can run (binop commit decrefs). */
static uint8_t *emit_conditional_decref_rsi(uint8_t *w, int *bail) {
    return emit_conditional_decref_rsi_hook(w, bail, 0);
}
/* add $16, %rsi  (4 bytes) — step to dict-cache way 1. */
static uint8_t *emit_add_16_rsi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x83; *w++ = 0xC6; *w++ = 0x10; return w;
}
/* shl $5, %rax  (4 bytes) — set index → byte offset, 2×16-byte ways. */
static uint8_t *emit_shl_5_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0xC1; *w++ = 0xE0; *w++ = 0x05; return w;
}

/* ---- Stage 5d: dict-cache inline encodings ---- */

/* mov %edi, %eax  (2 bytes) — low 32 bits of the dict pointer. */
static uint8_t *emit_mov_edi_eax(uint8_t *w) {
    *w++ = 0x89; *w++ = 0xF8; return w;
}
/* xor $imm32, %eax  (5 bytes) */
static uint8_t *emit_xor_imm32_eax(uint8_t *w, uint32_t imm) {
    *w++ = 0x35; return emit_u32(w, imm);
}
/* and $imm32, %eax  (5 bytes) */
static uint8_t *emit_and_imm32_eax(uint8_t *w, uint32_t imm) {
    *w++ = 0x25; return emit_u32(w, imm);
}
/* lea disp32(%rsi, %rax, 1), %rsi  (8 bytes) — dict-cache entry addr.
 * Phase 5: %rbx no longer carries tls_base (it now points at the
 * heap-allocated VM), so the probe loads tls_base into %rsi via
 * `mov %fs:0, %rsi` and addresses g_dict_cache_tpoff off that. */
static uint8_t *emit_lea_rsi_rax_to_rsi(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8D; *w++ = 0xB4; *w++ = 0x06;
    return emit_u32(w, (uint32_t)disp);
}
/* cmp %rdi, disp32(%rsi)  (7 bytes) — ce->dict == dict. */
static uint8_t *emit_cmp_rdi_disp32_rsi(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x39; *w++ = 0xBE;
    return emit_u32(w, (uint32_t)disp);
}
/* cmpl $imm32, disp32(%rsi)  (10 bytes) — ce->hash check. */
static uint8_t *emit_cmpl_imm32_disp32_rsi(uint8_t *w, int32_t disp,
                                           uint32_t imm) {
    *w++ = 0x81; *w++ = 0xBE;
    w = emit_u32(w, (uint32_t)disp);
    return emit_u32(w, imm);
}
/* mov disp32(%rsi), %edx  (6 bytes) — ce->index. */
static uint8_t *emit_mov_disp32_rsi_to_edx(uint8_t *w, int32_t disp) {
    *w++ = 0x8B; *w++ = 0x96;
    return emit_u32(w, (uint32_t)disp);
}
/* cmp disp32(%rdi), %edx  (6 bytes) — edx - dict->count, signed. */
static uint8_t *emit_cmp_disp32_rdi_edx(uint8_t *w, int32_t disp) {
    *w++ = 0x3B; *w++ = 0x97;
    return emit_u32(w, (uint32_t)disp);
}
/* jge rel32  (6 bytes): 0F 8D — index >= count → miss. */
static uint8_t *emit_jge_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0x0F; *w++ = 0x8D; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* mov disp32(%rdi), %rax  (7 bytes) — keys/vals array base. */
static uint8_t *emit_mov_disp32_rdi_to_rax(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x87;
    return emit_u32(w, (uint32_t)disp);
}
/* mov (%rax, %rdx, 8), %rax  (4 bytes) — keys[i] / vals[i]. */
static uint8_t *emit_mov_rax_rdx8_to_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x04; *w++ = 0xD0; return w;
}
/* cmp %rsi, %rax  (3 bytes) — interned-key pointer equality. */
static uint8_t *emit_cmp_rsi_rax(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x39; *w++ = 0xF0; return w;
}
/* cmpl $imm32, disp32(%rax)  (10 bytes) — Value type/refcount/obs_age. */
static uint8_t *emit_cmpl_imm32_disp32_rax(uint8_t *w, int32_t disp,
                                           uint32_t imm) {
    *w++ = 0x81; *w++ = 0xB8;
    w = emit_u32(w, (uint32_t)disp);
    return emit_u32(w, imm);
}
/* mov disp32(%rax), %rax  (7 bytes) — load data.num bits (== the
 * immediate slot encoding for an untracked number). */
static uint8_t *emit_mov_disp32_rax_to_rax(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x80;
    return emit_u32(w, (uint32_t)disp);
}
/* mov disp32(%r12), %rdi  (9 bytes) — fn_env values[slot] → %rdi. */
static uint8_t *emit_mov_disp32_r12_to_rdi(uint8_t *w, int32_t disp) {
    *w++ = 0x49; *w++ = 0x8B; *w++ = 0xBC; *w++ = 0x24;
    return emit_u32(w, (uint32_t)disp);
}

/* lea (%rax,%rdx,8), %r8  (4 bytes: 4C 8D 04 D0) — &vals[i]. */
static uint8_t *emit_lea_rax_rdx8_to_r8(uint8_t *w) {
    *w++ = 0x4C; *w++ = 0x8D; *w++ = 0x04; *w++ = 0xD0; return w;
}
/* mov (%r8), %rax  (3 bytes: 49 8B 00) — load the slot bits. */
static uint8_t *emit_mov_r8_mem_to_rax(uint8_t *w) {
    *w++ = 0x49; *w++ = 0x8B; *w++ = 0x00; return w;
}
/* mov %rdx, (%r8)  (3 bytes: 49 89 10) — store slot bits in place. */
static uint8_t *emit_mov_rdx_to_r8_mem(uint8_t *w) {
    *w++ = 0x49; *w++ = 0x89; *w++ = 0x10; return w;
}

/* Stage 5d: shared dict-cache-hit guard prefix for LOCAL_DOT_GET/SET.
 *
 * Mirrors vm_local_lift + the dict_get_cached hit test:
 *   slot = fn_env->values[slot]            (%r12 env cache)
 *   slot is heap ptr && target->type == VAL_DICT
 *   ce = &vm_dict_cache[(h ^ (u32)target) & mask]
 *   ce->dict == target && ce->hash == h && ce->index < count
 *   keys[ce->index] == key                 (interned pointer equality;
 *                                           strcmp-equal goes to helper)
 *
 * On success: %rdi = dict Value*, %rdx = entry index, %r8 = &vals[index],
 * %rax = vals[index] -- the EigsSlot BITS (#1665 arm D B10: dict values are
 * slot storage). There is no vacancy test: all-zero bits are the number
 * 0.0, a real value. `h` and `key` are compile-time constants. Guard-failure
 * jumps append to slow_p[] (8 entries). The dict cache is TLS in vm.c;
 * Phase 5: %rbx now holds &EigsThread.vm (heap), so the probe loads
 * tls_base into %rsi via `mov %fs:0, %rsi` and addresses
 * g_dict_cache_tpoff off that. */
static uint8_t *emit_dict_cache_probe(uint8_t *w, uint16_t slot,
                                      uint32_t h, const char *key,
                                      uint8_t **slow_p, int *slow_n) {
    w = emit_mov_disp32_r12_to_rdi(w, (int32_t)slot * 8);
    w = emit_mov_rdi_rsi(w);
    w = emit_shr_48_rsi(w);
    w = emit_cmp_imm32_esi(w, 0xFFFB);
    w = emit_jne_rel32(w, &slow_p[*slow_n]); (*slow_n)++;
    w = emit_shl_16_rdi(w);
    w = emit_shr_16_rdi(w);
    w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, type),
                                   (uint32_t)VAL_DICT);
    w = emit_jne_rel32(w, &slow_p[*slow_n]); (*slow_n)++;
    /* #1057: bail on a module namespace — see the header comment. */
    w = emit_testb_1_disp32_rdi(w, (int32_t)offsetof(Value, module_ns));
    w = emit_jne_rel32(w, &slow_p[*slow_n]); (*slow_n)++;
    w = emit_mov_edi_eax(w);
    w = emit_xor_imm32_eax(w, h);
    w = emit_and_imm32_eax(w, (uint32_t)g_layout.dcache_mask);
    w = emit_shl_5_rax(w);
    w = emit_load_fs_zero_rsi(w);
    w = emit_lea_rsi_rax_to_rsi(w, (int32_t)g_layout.g_dict_cache_tpoff);
    /* Stage 5h: 2-way probe. Way 0 mismatch falls through to way 1;
     * way 1 mismatch goes to the helper (which inserts via the C-side
     * LRU shift, so a settled alternating pair hits both ways here). */
    {
        uint8_t *try1_a, *try1_b, *hit_p;
        w = emit_cmp_rdi_disp32_rsi(w, g_layout.off_dcache_dict);
        w = emit_jnz_rel8(w, &try1_a);
        uint8_t *try1_a_after = w;
        w = emit_cmpl_imm32_disp32_rsi(w, g_layout.off_dcache_hash, h);
        w = emit_jnz_rel8(w, &try1_b);
        uint8_t *try1_b_after = w;
        w = emit_jmp_rel8(w, &hit_p);
        uint8_t *hit_after = w;
        *try1_a = (uint8_t)(w - try1_a_after);
        *try1_b = (uint8_t)(w - try1_b_after);
        w = emit_add_16_rsi(w);
        w = emit_cmp_rdi_disp32_rsi(w, g_layout.off_dcache_dict);
        w = emit_jne_rel32(w, &slow_p[*slow_n]); (*slow_n)++;
        w = emit_cmpl_imm32_disp32_rsi(w, g_layout.off_dcache_hash, h);
        w = emit_jne_rel32(w, &slow_p[*slow_n]); (*slow_n)++;
        *hit_p = (uint8_t)(w - hit_after);
    }
    w = emit_mov_disp32_rsi_to_edx(w, g_layout.off_dcache_index);
    w = emit_cmp_disp32_rdi_edx(w, (int32_t)offsetof(Value, data.dict.count));
    w = emit_jge_rel32(w, &slow_p[*slow_n]); (*slow_n)++;
    w = emit_mov_disp32_rdi_to_rax(w, (int32_t)offsetof(Value, data.dict.keys));
    w = emit_mov_rax_rdx8_to_rax(w);
    w = emit_movabs_rsi(w, (uint64_t)(uintptr_t)key);
    w = emit_cmp_rsi_rax(w);
    w = emit_jne_rel32(w, &slow_p[*slow_n]); (*slow_n)++;
    w = emit_mov_disp32_rdi_to_rax(w, (int32_t)offsetof(Value, data.dict.vals));
    w = emit_lea_rax_rdx8_to_r8(w);
    w = emit_mov_r8_mem_to_rax(w);
    return w;
}

/* ---- Stage 5e: tracked-num operand encodings ---- */

/* jl rel32  (6 bytes): 0F 8C — refcount < 2 → NUM_REUSE territory. */
static uint8_t *emit_jl_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0x0F; *w++ = 0x8C; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* jb rel32  (6 bytes): 0F 82. */
static uint8_t *emit_jb_rel32(uint8_t *w, uint8_t **patch) {
    *w++ = 0x0F; *w++ = 0x82; *patch = w;
    *w++ = 0; *w++ = 0; *w++ = 0; *w++ = 0;
    return w;
}
/* mov %rdx, %rdi  (3 bytes) */
static uint8_t *emit_mov_rdx_rdi(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0xD7; return w;
}

#ifdef EIGS_JIT_CHECKED
/* `make jit-checked`: a call to a slot witness (jit.h) before every emitted
 * direct env-slot access. Thunk bodies run at %rsp == 8 (mod 16), so the
 * pushes stay odd in number to keep the call aligned. Nothing here exists
 * in the default build: the emitter is unchanged there (byte-identical
 * jit.o). JIT_CHECKED_SITE packs (opcode << 24) | bytecode offset. */
#define JIT_CHECKED_SITE(op, off) (((uint32_t)(op) << 24) | ((uint32_t)(off) & 0xFFFFFFu))
/* JIT_CHECKED_BYTES (scanner, above) bounds either sequence below (37 and
 * 42 bytes). */
_Static_assert(JIT_CHECKED_BYTES >= 42, "checked-slot sequence size bound");
/* movabs $imm64, %rcx (10 bytes) */
static uint8_t *emit_checked_movabs_rcx(uint8_t *w, uint64_t imm) {
    *w++ = 0x48; *w++ = 0xB9; return emit_u64(w, imm);
}
/* %r12-based ops: jit_checked_local(%r12, slot, site, chunk). 37 bytes:
 * push %rcx; mov %r12,%rdi; mov $slot,%esi; mov $site,%edx;
 * movabs $chunk,%rcx; movabs $helper,%rax; call *%rax; pop %rcx. */
static uint8_t *emit_checked_local(uint8_t *w, uint32_t slot, uint32_t site,
                                   const struct EigsChunk *chunk) {
    w = emit_push_rcx(w);
    *w++ = 0x4C; *w++ = 0x89; *w++ = 0xE7;               /* mov %r12, %rdi */
    w = emit_mov_imm32_esi(w, slot);
    w = emit_mov_imm32_edx(w, site);
    w = emit_checked_movabs_rcx(w, (uint64_t)(uintptr_t)chunk);
    w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_checked_local);
    w = emit_call_rax(w);
    w = emit_pop_rcx(w);
    return w;
}
/* Inline EnvIC hit (%rdx = target env, %rax = ic):
 * jit_checked_env_slot(target, ic->slot_idx, site, chunk), preserving
 * %rax/%rdx for the hit path. 42 bytes. */
static uint8_t *emit_checked_env_slot(uint8_t *w, uint32_t site,
                                      const struct EigsChunk *chunk) {
    w = emit_push_rcx(w);
    *w++ = 0x50;                                         /* push %rax */
    *w++ = 0x52;                                         /* push %rdx */
    w = emit_mov_rdx_rdi(w);
    *w++ = 0x8B; *w++ = 0xB0;                            /* mov disp32(%rax), %esi */
    w = emit_u32(w, (uint32_t)offsetof(EnvIC, slot_idx));
    w = emit_mov_imm32_edx(w, site);
    w = emit_checked_movabs_rcx(w, (uint64_t)(uintptr_t)chunk);
    w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_checked_env_slot);
    w = emit_call_rax(w);
    *w++ = 0x5A;                                         /* pop %rdx */
    *w++ = 0x58;                                         /* pop %rax */
    w = emit_pop_rcx(w);
    return w;
}
#endif  /* EIGS_JIT_CHECKED */
/* or %rsi, %rdx  (3 bytes) — rdx |= rsi. */
static uint8_t *emit_or_rsi_rdx(uint8_t *w) {
    *w++ = 0x48; *w++ = 0x09; *w++ = 0xF2; return w;
}
/* mov %rax, %r8  (3 bytes) */
static uint8_t *emit_mov_rax_r8(uint8_t *w) {
    *w++ = 0x49; *w++ = 0x89; *w++ = 0xC0; return w;
}
/* or %rdx, %r8  (3 bytes) — r8 |= rdx. */
static uint8_t *emit_or_rdx_r8(uint8_t *w) {
    *w++ = 0x49; *w++ = 0x09; *w++ = 0xD0; return w;
}
/* mov %r8, %rdx  (3 bytes) */
static uint8_t *emit_mov_r8_rdx(uint8_t *w) {
    *w++ = 0x4C; *w++ = 0x89; *w++ = 0xC2; return w;
}
/* cmp $imm8, %eax  (3 bytes) — OP_CALL return-code triage. */
static uint8_t *emit_cmp_imm8_eax(uint8_t *w, uint8_t imm) {
    *w++ = 0x83; *w++ = 0xF8; *w++ = imm; return w;
}
/* mov %rax, disp32(%rdi)  (7 bytes) — SET_LOCAL in-place data.num. */
static uint8_t *emit_mov_rax_to_disp32_rdi(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x89; *w++ = 0x87;
    return emit_u32(w, (uint32_t)disp);
}
/* mov disp32(%rdi), %rdx  (7 bytes) — tracked operand data.num → %rdx. */
static uint8_t *emit_mov_disp32_rdi_to_rdx(uint8_t *w, int32_t disp) {
    *w++ = 0x48; *w++ = 0x8B; *w++ = 0x97;
    return emit_u32(w, (uint32_t)disp);
}

/* Stage 5e: numeric-operand loader for the arith/compare templates.
 *
 * Accepts what the interpreter's slot_f64_value accepts MINUS the
 * NUM_REUSE candidates: an immediate double, or a heap/tracked pointer
 * to a VAL_FLOAT with refcount >= 2 (refcount 1 would make the
 * interpreter's NUM_REUSE in-place branch fire, so it routes to the
 * interpreter to keep observer-value identity semantics exact).
 *
 * is_b != 0: operand slot in %rax → bits stay in %rax, value → %xmm0.
 * is_b == 0: operand slot in %rdx → bits stay in %rdx, value → %xmm1.
 * Guard-failure jumps append rel32 patch sites to lp[] (4 per call);
 * the caller routes them to its per-op bail trampoline. Clobbers
 * %rsi/%rdi. Sets *abort on rel8 overflow (caller abandons compile). */
static uint8_t *emit_load_numeric_operand(uint8_t *w, int is_b,
                                          uint8_t **lp, int *lp_n,
                                          int *abort_flag) {
    w = is_b ? emit_mov_rax_rsi(w) : emit_mov_rdx_rsi(w);
    w = emit_shr_48_rsi(w);
    w = emit_cmp_imm32_esi(w, 0xFFF8);
    uint8_t *imm_jb;
    w = emit_jb_rel8(w, &imm_jb);
    uint8_t *imm_after = w;
    /* Tag 0xFFF8-0xFFFA (null/bool/SMI-reserved): not numeric. */
    w = emit_cmp_imm32_esi(w, 0xFFFB);
    w = emit_jb_rel32(w, &lp[*lp_n]); (*lp_n)++;
    /* Tag 0xFFFD+ (reserved/sentinel): not a pointer we may chase. */
    w = emit_cmp_imm32_esi(w, 0xFFFD);
    w = emit_jae_rel32(w, &lp[*lp_n]); (*lp_n)++;
    /* Heap or tracked pointer: must be a non-REUSE VAL_FLOAT. */
    w = is_b ? emit_mov_rax_rdi(w) : emit_mov_rdx_rdi(w);
    w = emit_shl_16_rdi(w);
    w = emit_shr_16_rdi(w);
    w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, type),
                                   (uint32_t)VAL_FLOAT);
    w = emit_jne_rel32(w, &lp[*lp_n]); (*lp_n)++;
    w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, refcount), 2);
    w = emit_jl_rel32(w, &lp[*lp_n]); (*lp_n)++;
    w = is_b ? emit_mov_disp32_rdi_to_rax(w, (int32_t)VAL_F64_OFFSET)
             : emit_mov_disp32_rdi_to_rdx(w, (int32_t)VAL_F64_OFFSET);
    /* .imm: bits (immediate or loaded data.num) → xmm. */
    {
        int rel = (int)(w - imm_after);
        if (rel > 127) { *abort_flag = 1; return w; }
        *imm_jb = (uint8_t)rel;
    }
    w = is_b ? emit_movq_rax_xmm0(w) : emit_movq_rdx_xmm1(w);
    return w;
}

/* Stage 5e: operand decref for the 2-pop/1-push templates. Must run
 * AFTER the result store at stack[sp-2] and the sp decrement. The a
 * slot is overwritten by the store, so the caller captures it into
 * %rsi beforehand and calls this once; b's slot memory sits just above
 * the new TOS (old sp-1 == new sp) untouched, so it reloads here.
 *
 * Fast exit: OR the two slots' bits — a pointer tag (>= 0xFFFB) in
 * either operand keeps the high 16 bits >= 0xFFFB in the OR, so a
 * single compare skips both decrefs on the (overwhelmingly common)
 * imm/imm path. False positives (e.g. bool|smi tags OR-ing up to
 * 0xFFFB) just run the per-slot decrefs, which handle every tag
 * correctly. */
static uint8_t *emit_decref_binop_operands(uint8_t *w, int32_t off_stack,
                                           int *abort_flag) {
    w = emit_load_stack_to_rax(w, off_stack);          /* b at new sp */
    w = emit_mov_rax_rdx(w);
    w = emit_or_rsi_rdx(w);                            /* rdx = a|b bits */
    w = emit_shr_48_rdx(w);
    w = emit_cmp_imm32_edx(w, 0xFFFB);
    uint8_t *skip_p;
    w = emit_jb_rel32(w, &skip_p);
    w = emit_conditional_decref_rsi(w, abort_flag);    /* a (pre-captured) */
    if (*abort_flag) return w;
    w = emit_load_stack_to_rax(w, off_stack);          /* b again (decref a
                                                        * may call free_value,
                                                        * clobbering %rax) */
    w = emit_mov_rax_rsi(w);
    w = emit_conditional_decref_rsi(w, abort_flag);    /* b */
    patch_rel32(skip_p, w);
    return w;
}

/* Stage 5e: branched commit for ADD/SUB/MUL/DIV and the comparisons.
 * Result bits in %rax; operand slots still on the stack. %r8 holds the
 * OR of both operand slots' bits, snapshotted by the caller BEFORE the
 * loaders overwrote %rax/%rdx (it survives — nothing between load and
 * commit makes a call in these templates). When the OR's tag stays
 * below 0xFFFB neither operand is a pointer, so the commit is the
 * pre-5e two-instruction store+dec; otherwise capture a's slot before
 * the store overwrites it and decref both. False positives (bool|smi
 * tags OR-ing up to a pointer tag) just take the slow branch, whose
 * per-slot decrefs handle every tag correctly. */
static uint8_t *emit_commit_binop(uint8_t *w, int32_t off_stack,
                                  int *abort_flag) {
    w = emit_mov_r8_rdx(w);
    w = emit_shr_48_rdx(w);
    w = emit_cmp_imm32_edx(w, 0xFFFB);
    uint8_t *fast_p;
    w = emit_jb_rel32(w, &fast_p);
    /* Slow: a pointer operand needs its stack ref dropped. */
    w = emit_load_stack_to_rdx(w, off_stack - 16);     /* a slot */
    w = emit_mov_rdx_rsi(w);
    w = emit_store_rax_at_disp_stack(w, off_stack - 16);
    w = emit_dec_ecx(w);
    w = emit_conditional_decref_rsi(w, abort_flag);    /* a */
    if (*abort_flag) return w;
    w = emit_load_stack_to_rax(w, off_stack);          /* b at new sp */
    w = emit_mov_rax_rsi(w);
    w = emit_conditional_decref_rsi(w, abort_flag);    /* b */
    if (*abort_flag) return w;
    uint8_t *done_p;
    w = emit_jmp_rel32(w, &done_p);
    /* Fast: both immediates — identical to the pre-5e commit. */
    patch_rel32(fast_p, w);
    w = emit_store_rax_at_disp_stack(w, off_stack - 16);
    w = emit_dec_ecx(w);
    patch_rel32(done_p, w);
    return w;
}

/* Inline decref of the Value* in %rdi: the shared tail of
 * emit_conditional_decref_rsi without the slot tag check — caller
 * already proved %rdi is a heap Value*. Includes the #307 hook (see
 * emit_decref_tail_rdi). */
static uint8_t *emit_decref_value_rdi(uint8_t *w, int *bail) {
    /* Hookless: the only caller is INDEX_SET's inline fast path, whose
     * target is type-guarded VAL_BUFFER — never a LIST/DICT. */
    return emit_decref_tail_rdi(w, bail, 0);
}
#endif

/* Tiered-JIT hotness thresholds. A chunk qualifies for native code when
 * EITHER signal trips:
 *   - exec_count ≥ ENTRY_THRESHOLD: the chunk is called frequently
 *     (small worker called in a loop pattern). The original gate.
 *   - back_edge_count ≥ ITER_THRESHOLD: the chunk loops heavily internally
 *     even if called only a handful of times. Catches the "one big
 *     function with hot inner loops" shape (common in gauntlet, DMG,
 *     iLambdaAi training step) where the entry-count gate alone leaves
 *     hot work interpreted indefinitely.
 *
 * Caveat: jit_try_compile_chunk only runs at frame-entry sites (OP_CALL
 * and OP_DISPATCH). A back-edge-rich chunk that's never called again
 * after the iterations complete will still miss JIT — true OSR is the
 * fix for that, deferred. The current change unblocks chunks called ≥2
 * times where the first call did substantial loop work.
 *
 * Both thresholds can be overridden at runtime via EIGS_JIT_ENTRY_THRESHOLD
 * / EIGS_JIT_ITER_THRESHOLD for tuning without rebuilds. */
#define EIGS_JIT_ENTRY_THRESHOLD 50
#define EIGS_JIT_ITER_THRESHOLD  500
/* OSR: trigger an OSR compile attempt once a chunk's back_edge_count
 * crosses this. The gate fires mid-execution on the JUMP_BACK itself
 * (cf. the iter gate, which only fires on the *next* chunk entry —
 * useless for top-level / one-shot chunks).
 *
 * Default chosen at 5000 (10x the iter gate) for "hot-loop discovery":
 * back_edge_count is chunk-wide, so a setup loop that runs e.g. 600
 * times then exits will not race a much hotter loop for the OSR slot —
 * the hot loop's back-edges dominate the counter before threshold and
 * win the entry_offset at compile time. Lower thresholds (500) were
 * measured to lock onto small setup loops and regress vs OFF by ~7%
 * on a setup-then-hot probe; 5000 cleanly captures the hot loop. The
 * long-loop case (5M+ iterations) is insensitive to threshold values
 * in [200, 5000] — savings dwarf the 4500 extra interpreted iterations. */
#define EIGS_JIT_OSR_THRESHOLD   5000

/* g_entry/iter/osr_threshold now live on EigsState (Phase 9). Identifiers
 * are bridge macros from eigenscript.h. Initialization moved out of the
 * lazy load_thresholds path into jit_state_init_thresholds, called by
 * eigs_state_new so the values are populated before any execution. */
void jit_state_init_thresholds(EigsState *st) {
    const char *e = getenv("EIGS_JIT_ENTRY_THRESHOLD");
    st->jit_entry_threshold = e ? atoi(e) : EIGS_JIT_ENTRY_THRESHOLD;
    if (st->jit_entry_threshold < 1) st->jit_entry_threshold = 1;

    e = getenv("EIGS_JIT_ITER_THRESHOLD");
    st->jit_iter_threshold = e ? atoi(e) : EIGS_JIT_ITER_THRESHOLD;
    if (st->jit_iter_threshold < 1) st->jit_iter_threshold = 1;

    e = getenv("EIGS_JIT_OSR_THRESHOLD");
    st->jit_osr_threshold = e ? atoi(e) : EIGS_JIT_OSR_THRESHOLD;
    if (st->jit_osr_threshold < 1) st->jit_osr_threshold = 1;
}

#if EIGS_JIT_ENABLED
/* #2540: the helper, then the pending-error status; the emitted code leaves on
 * nonzero. They live here because changing the helpers' signatures in vm_jit.c
 * raised the instruction count of vm_run_ex. */
static int jit_status_get_name(EigsChunk *chunk, int idx) {
    jit_helper_get_name(chunk, idx); return g_has_error;
}
static int jit_status_dot_get(EigsChunk *chunk, int name_idx) {
    jit_helper_dot_get(chunk, name_idx); return g_has_error;
}
static int jit_status_dot_set(EigsChunk *chunk, int name_idx) {
    jit_helper_dot_set(chunk, name_idx); return g_has_error;
}
static int jit_status_local_dot_set(EigsChunk *chunk, int slot, int name_idx) {
    jit_helper_local_dot_set(chunk, slot, name_idx); return g_has_error;
}
static int jit_status_index_set(void) {
    jit_helper_index_set(); return g_has_error;
}
#endif

/* Phase 2b: the body of jit_try_compile_chunk is now this static helper,
 * parameterized on entry_offset and on output pointers for the
 * state/code/advance/stop_op slots so the same emitter can drive both
 * the from-zero thunk (chunk->jit_*) and the OSR thunk (chunk->jit_osr_*).
 *
 * The emitted native code itself stores r13d (the advance writeback) at
 * `advance_field_offset` bytes from &chunk via %r14 — the from-zero call
 * passes offsetof(EigsChunk, jit_advance); the OSR call passes
 * offsetof(EigsChunk, jit_osr_advance). All gating and idempotency
 * (state check, EIGS_JIT_OFF, threshold) live in the public wrappers. */
static void jit_compile_to_thunk(struct EigsChunk *chunk,
                                 int entry_offset,
                                 int advance_field_offset,
                                 uint8_t *out_state,
                                 void **out_code,
                                 int *out_advance,
                                 uint8_t *out_stop_op) {
    g_jit_scanned_chunks++;
#if !EIGS_JIT_ENABLED
    (void)chunk;
    (void)entry_offset; (void)advance_field_offset; (void)out_advance;
    (void)out_stop_op;
    *out_state = 1;
    *out_code = NULL;
    return;
#else
    ensure_layout();

    int needs_env_cache = 0;
    int has_bail_op = 0;
    int needs_frame_cache = 0;
    int extra_size = 0;
    uint8_t stop_op = OP_COUNT;
    int stop_offset = 0;
    int prefix = jit_supported_prefix(chunk, entry_offset,
                                      &needs_env_cache, &has_bail_op,
                                      &needs_frame_cache, &extra_size,
                                      &stop_op, &stop_offset);
    *out_stop_op = stop_op;
    /* Every scanned chunk contributes one stop_op tally, whether it
     * ultimately compiles or not. Compiled chunks also bump
     * g_jit_compiled_count, so total_stops - compiled = bailouts. */
    g_jit_stop_counts[stop_op]++;
    if (eigs_env_flag("EIGS_JIT_DUMP_BAIL") && prefix == 0 &&
        stop_op != OP_COUNT) {
        fprintf(stderr,
                "JIT bail: chunk='%s' stop_op=%s at offset %d (prefix=0 ops)\n",
                chunk->name ? chunk->name : "<anon>",
                op_name(stop_op), stop_offset);
    }
    /* EIGS_JIT_DUMP_PREFIX="name" dumps full bytecode + the prefix
     * scanner's stop point for chunks matching `name`. Use to see
     * exactly what op the scanner ran into for a partially-compiled
     * hot chunk (e.g. mem_read at 44/1240 bytes). */
    {
        const char *want = getenv("EIGS_JIT_DUMP_PREFIX");
        if (want && chunk->name && strcmp(want, chunk->name) == 0) {
            fprintf(stderr,
                    "=== JIT prefix dump: chunk='%s' len=%d prefix=%d "
                    "stop_op=%s stop_offset=%d ===\n",
                    chunk->name, chunk->code_len, prefix,
                    (stop_op == OP_COUNT) ? "<end>" : op_name(stop_op),
                    stop_offset);
            chunk_disassemble(chunk, chunk->name);
        }
    }
    /* "Didn't compile any ops" sentinel. For the from-zero call this
     * matches `prefix == 0`; for OSR (entry_offset > 0) the scanner
     * returns 0 only when it couldn't make progress past entry_offset
     * either, so the check is identical. */
    if (prefix == 0 || prefix <= entry_offset) {
        g_jit_stop_at_zero++;
        *out_state = 1;
        *out_code = NULL;
        return;
    }

    if (!g_jit_cache) {
        /* EIGS_JIT_CACHE_PAGES: probe knob for the exhaustion ceiling.
         * The default 1 MB fills on DMG (cache_used=1045769 of 1048576
         * after 39 compiles), and every chunk that gets hot afterwards
         * is marked permanently unsupported. */
        long pages = 256;
        { const char *e = getenv("EIGS_JIT_CACHE_PAGES");
          if (e) { long v = atol(e); if (v > 0) pages = v; } }
        g_jit_cache = jit_cache_new((size_t)pages); /* 256 pages = 1 MB */
        if (!g_jit_cache) {
            *out_state = 1;
            *out_code = NULL;
            return;
        }
    }
    if (jit_cache_unseal(g_jit_cache) != 0) {
        *out_state = 1;
        *out_code = NULL;
        return;
    }

    size_t size = jit_estimate_size(prefix - entry_offset, needs_env_cache,
                                    has_bail_op, needs_frame_cache,
                                    extra_size);
    uint8_t *code = jit_cache_alloc(g_jit_cache, size);
    if (!code) {
        g_jit_cache_full_rejects++;
        /* The prefix scanner succeeded, but no code was emitted. This is
         * neither an unsupported-bytecode verdict nor a stop-opcode sample:
         * cache capacity, not stop_op, decided the outcome. */
        g_jit_stop_counts[stop_op]--;
        *out_state = 3;
        *out_code = NULL;
        jit_reseal_cache(g_jit_cache, g_jit_cache->used != 0);
        return;
    }

    int publish = 0;
    uint8_t *w = code;

    /* R21-1: raise the bound with R2.2's clamp retirement. Infinity and
     * NaN still bail for interpreter status/strict handling, not clamping. */
    const uint64_t max_normal_bits = UINT64_C(0x7ff0000000000000);

    /* Bail-jump rel32 patch sites collected during body emission and
     * resolved against the epilogue once we know its address. */
    JitBailSlots bail_patches;
    JitReservation bail_table = {.name = "bail_patches", .capacity = JIT_PATCH_CAPACITY};

    /* Stage 4i: forward/backward intra-prefix jump bookkeeping.
     *   byte_to_native[i] = native offset (from `code`) where bytecode
     *                       byte i begins. -1 means not yet emitted (or
     *                       outside the prefix).
     *   pending[k]         = (target_bytecode_offset, rel32_patch_site).
     *                       Resolved after the body to point either into
     *                       compiled code or to the common epilogue.
     *
     * One entry per intra-prefix jump op. 256 is sufficient: each jump
     * is at least 3 bytecode bytes, so a 256-op prefix caps out before
     * we run out of slots. */
    /* Allocated `prefix` long (absolute indexing). For OSR the
     * [0, entry_offset) entries are never written or read but the
     * over-allocation is small (a few hundred bytes typical). */
    int *byte_to_native = NULL;
    JitPendingSlots pending;
    JitReservation pending_table = {.name = "pending", .capacity = JIT_PATCH_CAPACITY};
    if (prefix > 0) {
        byte_to_native = malloc((size_t)prefix * sizeof(int));
        if (!byte_to_native) goto finish_emission;
        for (int k = 0; k < prefix; k++) byte_to_native[k] = -1;
    }

    /* Prologue: preserve %rbx + %r12 (+ %r13/%r14 when has_bail_op),
     * point %rbx at &g_vm, cache sp.
     *
     * Register allocation across the thunk:
     *   %rbx = &g_vm                 (callee-saved, set once)
     *   %ecx = g_vm.sp               (live, mutates with pushes/pops)
     *   %r12 = current_frame->fn_env->values  (when needs_env_cache)
     *   %r13d = advance tracker      (when has_bail_op): bytecode offset
     *           just past last successful op. Written to
     *           chunk->jit_advance in the common epilogue.
     *   %r14 = &chunk                (when has_bail_op)
     *
     * %rdx/%rdi/%rsi/%rax are scratch for incref/decref/SSE logic.
     *
     * Stack alignment: on entry %rsp = 8 mod 16. We push 2 or 4 callee-
     * saved regs (16 or 32 bytes), so the body sees %rsp = 8 mod 16 in
     * both cases — `push %rcx` re-aligns to 0 mod 16 before external
     * calls (free_value via emit_conditional_decref_rsi). */
    w = emit_u8(w, 0x53);                                       /* push %rbx */
    w = emit_u8(w, 0x41); w = emit_u8(w, 0x54);                 /* push %r12 */
    if (has_bail_op) {
        w = emit_push_r13(w);
        w = emit_push_r14(w);
    }
    if (needs_frame_cache) {
        /* Stage 5b: %r15 = &g_vm.frames[frame_count-1], live for the
         * whole thunk (frame identity is stable: no supported op pushes
         * a frame — jit_helper_call's builtin path restores frame_count
         * before returning, and RETURN terminates the scan). Pushed
         * TWICE so the saved-register area stays a multiple of 16 and
         * the body keeps the %rsp ≡ 8 (mod 16) invariant that every
         * `push %rcx` call-alignment site depends on. */
        w = emit_push_r15(w);
        w = emit_push_r15(w);
    }
    /* Phase 5: %rbx = &eigs_current->vm. Two-instruction TLS-then-deref
     * resolves the VM heap pointer that all subsequent disp(%rbx)
     * accesses (sp, frames, ...) hang off. On Darwin/Mach-O the TLS
     * load goes through `eigs_jit_load_eigs_current` (TLV descriptor
     * call returns the eigs_current value, matching what the Linux
     * %fs:tpoff read yields); on Linux/ELF the inline read is cheapest. */
#if defined(__APPLE__)
    /* push %rcx aligns %rsp to ≡ 0 (mod 16) for the CALL — %rcx isn't
     * loaded with its sp-cache value until line 2261, so its prior
     * contents are throwaway. */
    w = emit_push_rcx(w);
    w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&eigs_jit_load_eigs_current);
    w = emit_call_rax(w);
    w = emit_pop_rcx(w);
    w = emit_mov_rax_to_rbx(w);
#else
    w = emit_mov_fs_disp32_to_rbx(w, (int32_t)g_layout.eigs_current_tpoff);
#endif
    w = emit_mov_disp32_rbx_to_rbx(w, g_layout.off_thread_vm);
    w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);         /* mov sp, %ecx */
    if (has_bail_op) {
        w = emit_movabs_r14(w, (uint64_t)(uintptr_t)chunk);
        w = emit_xor_r13d_r13d(w);
    }

    if (needs_frame_cache) {
        /* %r15 = &g_vm.frames[frame_count - 1]; when the env cache is
         * also requested, derive %r12 from it instead of recomputing. */
        w = emit_mov_disp32_rbx_to_eax(w, g_layout.off_frame_count);
        w = emit_dec_eax(w);
        w = emit_imul_imm32_rax(w, g_layout.sizeof_callframe);
        w = emit_lea_rbx_rax_to_r15(w, g_layout.off_frames);
        if (needs_env_cache) {
            w = emit_mov_disp32_r15_to_r12(w, g_layout.off_callframe_fn_env);
            w = emit_mov_disp32_r12_to_r12(w, g_layout.off_env_values);
        }
    } else if (needs_env_cache) {
        /* %r12 = &g_vm.frames[frame_count - 1]
         *      = &g_vm + off_frames + (fc-1)*sizeof_callframe
         * Then chase frame->fn_env then env->values into %r12. */
        w = emit_mov_disp32_rbx_to_eax(w, g_layout.off_frame_count);
        w = emit_dec_eax(w);
        w = emit_imul_imm32_rax(w, g_layout.sizeof_callframe);
        w = emit_lea_rbx_rax_to_r12(w, g_layout.off_frames);
        w = emit_mov_disp32_r12_to_r12(w, g_layout.off_callframe_fn_env);
        w = emit_mov_disp32_r12_to_r12(w, g_layout.off_env_values);
    }

    /* Body: inline native code per opcode. */
    int i = entry_offset;
    /* Emit-time mirror of the scanner's last_push_immediate tracker.
     * Required for OP_POP, which has two emission paths:
     *   - imm=1: `dec %ecx` peephole (slot_decref of immediate is no-op)
     *   - imm=0: load+dec+conditional_decref_rsi
     * Must transition the same way the scanner does — see jit_supported_prefix. */
    int last_imm = 0;
    while (i < prefix) {
        uint8_t op = chunk->code[i];
        int op_start = i;  /* saved for post-iteration last_imm update */
        /* Record the native entry point for this bytecode byte so that
         * later intra-prefix jumps can target it. We capture this BEFORE
         * emitting the op; backward JUMP_BACK to byte 0 thus lands at
         * the start of the body (after env-cache setup), not at the
         * thunk prologue — re-running the prologue would clobber %rcx. */
        if (byte_to_native) byte_to_native[i] = (int)(w - code);
        /* #231: the OP_POP `last_imm` peephole (`dec %ecx`, skipping the
         * slot_decref) is only valid for straight-line code, where the
         * textually-preceding op is the unique dynamic predecessor. At a
         * forward-jump target that invariant breaks: a different control-
         * flow edge can deliver a heap pointer to the merged slot even
         * though the byte just before pushed an immediate. The canonical
         * shape is an if-expression whose false arm pushes NULL and whose
         * true arm leaves a heap value (`if c: x is heap_val`), both
         * merging at a shared POP — the NULL sets last_imm=1, so the POP
         * `dec %ecx`'s away the true arm's pointer ref without decref'ing
         * (one leak per taken iteration; #211 saw this in OSR'd
         * genetic_optimize). Reset last_imm at every forward-jump target
         * so the merged POP uses the load+conditional_decref path. All
         * forward jumps that target this offset were emitted earlier and
         * are still resolvable in `pending` (resolved only after the loop),
         * so a scan here sees them. Over-resetting is always safe:
         * conditional_decref of an immediate slot is a no-op. */
        for (int pj = 0; pj < pending_table.count; pj++) {
            if (jit_pending_at(&pending, pj).target == i) { last_imm = 0; break; }
        }
#ifdef EIGS_JIT_CHECKED
        /* A reservation covers one op: what it left unused must not cover the
         * next op's write (#2546). */
        bail_table.limit = bail_table.count;
        pending_table.limit = pending_table.count;
#endif
        /* Unconditional jumps suppress the trailing `mov $i, %r13d`
         * advance writeback because the next bytes are unreachable. */
        int skip_post_op_advance = 0;
        if (op == OP_NULL || op == OP_NUM_ZERO || op == OP_NUM_ONE ||
            op == OP_TRUE || op == OP_FALSE) {
            uint64_t bits;
            if (op == OP_NULL) {
                bits = 0xFFF8000000000000ULL;       /* SLOT_NULL_BITS */
            } else if (op == OP_TRUE) {
                bits = SLOT_TRUE_BITS;               /* #1637 */
            } else if (op == OP_FALSE) {
                bits = SLOT_FALSE_BITS;
            } else if (op == OP_NUM_ZERO) {
                bits = 0;                            /* IEEE-754 +0.0 */
            } else {
                double d = 1.0;
                memcpy(&bits, &d, 8);                /* IEEE-754 1.0 */
            }
            w = emit_movabs_rax(w, bits);
            w = emit_store_rax_at_stack(w, g_layout.off_stack);
            w = emit_inc_ecx(w);
            i += 1;
        } else if (op == OP_CONST) {
            uint16_t idx = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            Value *v = chunk->constants[idx];
            uint64_t bits;
            int needs_incref = 0;
            if (v->type == VAL_FLOAT) {
                /* Immediate-num: same shape as NUM_ZERO. (#262 Step E: a
                 * constant num never carries observer state.) */
                /* R2.1: a host-provided constant may contain any NaN payload.
                 * The single writer prevents emitted tag-spelling doubles. */
                bits = slot_from_f64(VAL_F64_RAW(v)).u;
            } else {
                /* Heap slot: TAG_HEAP | payload. */
                bits = 0xFFFB000000000000ULL |
                       ((uint64_t)(uintptr_t)v & 0x0000FFFFFFFFFFFFULL);
                needs_incref = 1;
            }
            w = emit_movabs_rax(w, bits);
            w = emit_store_rax_at_stack(w, g_layout.off_stack);
            w = emit_inc_ecx(w);
            if (needs_incref) {
                w = emit_movabs_rdi(w, (uint64_t)(uintptr_t)v);
                w = emit_lock_addl_1_disp32_rdi(
                        w, (int32_t)offsetof(Value, refcount));
            }
            i += 3;
        } else if (op == OP_GET_LOCAL) {
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
#ifdef EIGS_JIT_CHECKED
            w = emit_checked_local(w, slot, JIT_CHECKED_SITE(op, i), chunk);
#endif
            /* %rax = values[slot]  (8-byte slot at slot*8 offset) */
            w = emit_mov_disp32_r12_to_rax(w, (int32_t)slot * 8);
            int bail = 0;
            w = emit_conditional_incref_rax(w, &bail);
            if (bail) {
                goto finish_emission;
            }
            w = emit_store_rax_at_stack(w, g_layout.off_stack);
            w = emit_inc_ecx(w);
            i += 3;
        } else if (op == OP_GET_NAME) {
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            /* Stage 5b: inline EnvIC fast path; helper only on IC miss.
             *
             * Mirrors jit_helper_get_name's hit branch:
             *   start = frame->env                      (%r15 frame cache)
             *   ic->starting_env == start
             *   && ic->starting_ver == start->binding_version
             *   target = walk_depth ? start->parent : start  (NULL-checked)
             *   && target->binding_version == ic->target_ver
             *   s = target->values[ic->slot_idx]; slot_incref(s); push
             *
             * The IC entry address is baked as an immediate: env_ic is
             * only realloc'd by chunk_add_constant, i.e. during compile —
             * by JIT time the pool is final (same lifetime argument as
             * the baked %r14 chunk pointer). Any guard failure jumps to
             * the Stage 4k helper sequence below, which also repopulates
             * the IC so the next iteration takes the inline path. */
            uint16_t idx = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            EnvIC *ic = &chunk->env_ic[idx];
#ifdef EIGS_IC_HITCOUNT
            uint8_t *slow_p[6];
#else
            uint8_t *slow_p[4];
#endif
            int slow_n = 0;
#ifdef EIGS_IC_HITCOUNT
            if (getenv("EIGS_IC_HELPER_ONLY")) {
                w = emit_jmp_rel32(w, &slow_p[slow_n]); slow_n++;
            }
#endif
            w = emit_mov_disp32_r15_to_rdx(w, (int32_t)offsetof(CallFrame, env));
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)ic);
            w = emit_cmp_rdx_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_env));
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            w = emit_mov_disp32_rdx_to_rsi(w, (int32_t)offsetof(Env, binding_version));
            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_ver));
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            /* target = walk_depth ? start->parent : start */
            w = emit_cmpb_imm8_disp32_rax(w, (int32_t)offsetof(EnvIC, walk_depth), 0);
            uint8_t *depth0_p;
            w = emit_je_rel8(w, &depth0_p);
            uint8_t *depth0_after = w;
            w = emit_mov_disp32_rdx_to_rdx(w, (int32_t)offsetof(Env, parent));
            w = emit_test_rdx_rdx(w);
            w = emit_je_rel32(w, &slow_p[slow_n]); slow_n++;
            *depth0_p = (uint8_t)(w - depth0_after);
            w = emit_mov_disp32_rdx_to_rsi(w, (int32_t)offsetof(Env, binding_version));
            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, target_ver));
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
#ifdef EIGS_JIT_CHECKED
            w = emit_checked_env_slot(w, JIT_CHECKED_SITE(op, i), chunk);
#endif
            /* Hit: load slot, incref, push. */
            w = emit_mov_disp32_rax_to_esi(w, (int32_t)offsetof(EnvIC, slot_idx));
            w = emit_mov_disp32_rdx_to_rdx(w, (int32_t)offsetof(Env, values));
            w = emit_mov_rdx_rsi8_to_rax(w);
            int bail = 0;
            w = emit_conditional_incref_rax(w, &bail);
            if (bail) {
                goto finish_emission;
            }
            w = emit_store_rax_at_stack(w, g_layout.off_stack);
            w = emit_inc_ecx(w);
#ifdef EIGS_IC_HITCOUNT
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&eigs_ic_hitcount[EIGS_IC_09]);
            w = emit_incl_disp32_rax(w, 0);
#endif
            uint8_t *done_p;
            w = emit_jmp_rel32(w, &done_p);
            /* Miss: the Stage 4k out-of-line call to
             * jit_helper_get_name(chunk, idx). Sync %ecx → g_vm.sp before
             * (helper pushes via vm_push_slot), aligned call, reload after.
             * chunk pointer from %r14 (has_bail_op forces the load). */
            for (int k = 0; k < slow_n; k++) patch_rel32(slow_p[k], w);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)idx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_status_get_name);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_cmp_imm8_eax(w, 0);
            uint8_t *ok_patch;
            w = emit_je_rel32(w, &ok_patch);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 3 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_patch, w);
            patch_rel32(done_p, w);
            i += 3;
        } else if (op == OP_SET_NAME || op == OP_SET_NAME_LOCAL ||
                   op == OP_SET_FN_NAME_LOCAL) {
#ifdef EIGS_IC_HITCOUNT
            /* The production compiler currently emits the LOCAL variants
             * only behind bytecodes that terminate the admitted JIT prefix.
             * Route an equivalent module-scope SET_NAME through each emitted
             * arm so the proof build executes, rather than merely generates,
             * those two machine-code paths. */
            const char *force_set_path = getenv("EIGS_IC_FORCE_SET_PATH");
            if (op == OP_SET_NAME && force_set_path) {
                if (strcmp(force_set_path, "11") == 0) op = OP_SET_NAME_LOCAL;
                if (strcmp(force_set_path, "12") == 0) op = OP_SET_FN_NAME_LOCAL;
            }
#endif
            /* Stage 5b: inline EnvIC SET fast path; helper on any guard
             * failure. Replicates the helpers' IC-hit branch:
             *
             *   g_trace_hist == 0                       (trace → helper,
             *                                            hook runs there)
             *   start = frame->env (fn_env for the FN_LOCAL variant)
             *   ic->starting_env == start
             *   && ic->starting_ver == start->binding_version
             *   SET_NAME:   target = walk_depth ? start->parent : start
             *               (NULL-checked), target->bv == ic->target_ver
             *   *_LOCAL:    walk_depth == 0, ic->target_ver == start->bv
             *   env_store_slot(target, ic->slot_idx, s):
             *     - s heap pointer → helper
             *     - slot_incref(s); old = values[idx]; values[idx] = s;
             *       slot_decref(old)  [decref last so free_value can't
             *       observe a half-done store; equivalent order]
             *   assign_counts bump when non-NULL (#908: no unobserved
             *   gate — an `unobserved:` assignment still happened)
             *
             * Value stays on TOS — sp untouched, matching the helpers.
             * All guards fire before any mutation, so the helper rerun
             * is always safe. */
            uint16_t sidx = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            void *helper = (op == OP_SET_NAME)       ? (void *)&jit_helper_set_name
                         : (op == OP_SET_NAME_LOCAL) ? (void *)&jit_helper_set_name_local
                                                     : (void *)&jit_helper_set_fn_name_local;
            int frame_env_off = (op == OP_SET_FN_NAME_LOCAL)
                ? (int)offsetof(CallFrame, fn_env)
                : (int)offsetof(CallFrame, env);
            EnvIC *ic = &chunk->env_ic[sidx];
#ifdef EIGS_IC_HITCOUNT
            uint8_t *slow_p[8];
#else
            uint8_t *slow_p[7];
#endif
            int slow_n = 0;
#ifdef EIGS_IC_HITCOUNT
            if (getenv("EIGS_IC_HELPER_ONLY")) {
                w = emit_jmp_rel32(w, &slow_p[slow_n]); slow_n++;
            }
#endif
            /* Trace gate: address baked, flag is process-global. The STORAGE
             * symbol, not the macro — the macro is an atomic load expression
             * (round 17), not an lvalue. The emitted cmp is a plain load,
             * which at ISA level on x86 is exactly a relaxed atomic load; and
             * emitted stores/loads are sanitizer-blind anyway (the recorded
             * JIT rule), so the C-side atomics are the only TSan-visible
             * accesses either way. */
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&g_trace_hist_storage);
            w = emit_cmpl_0_mem_rax(w);
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            /* IC identity + starting version. */
            w = emit_mov_disp32_r15_to_rdx(w, frame_env_off);
            /* #1056: an imported entry can acquire a nearer local without
             * changing fn_env's version (e.g. eval creates it mid-thunk).
             * Inline only when there is no intervening env. Otherwise the
             * shared bounded lookup in the helper decides the write target. */
            if (op == OP_SET_FN_NAME_LOCAL && chunk->module_scope_writes) {
                w = emit_cmp_rdx_disp32_r15(w, (int32_t)offsetof(CallFrame, env));
                w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            }
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)ic);
            w = emit_cmp_rdx_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_env));
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            w = emit_mov_disp32_rdx_to_rsi(w, (int32_t)offsetof(Env, binding_version));
            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_ver));
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            if (op == OP_SET_NAME) {
                /* target = walk_depth ? start->parent : start.  GET_NAME
                 * shares this IC and may have cached the sealed builtin
                 * parent, so reject that one target without sending every
                 * ordinary parent store through the helper. */
                w = emit_cmpb_imm8_disp32_rax(w, (int32_t)offsetof(EnvIC, walk_depth), 0);
                uint8_t *depth0_p;
                w = emit_je_rel8(w, &depth0_p);
                uint8_t *depth0_after = w;
                w = emit_mov_disp32_rdx_to_rdx(w, (int32_t)offsetof(Env, parent));
                w = emit_test_rdx_rdx(w);
                w = emit_je_rel32(w, &slow_p[slow_n]); slow_n++;
                w = emit_movabs_rsi(w, (uint64_t)(uintptr_t)g_builtin_env);
                w = emit_cmp_rsi_rdx(w);
                w = emit_je_rel32(w, &slow_p[slow_n]); slow_n++;
                w = emit_mov_disp32_rdx_to_rsi(w, (int32_t)offsetof(Env, binding_version));
                *depth0_p = (uint8_t)(w - depth0_after);
            } else {
                /* LOCAL variants pin walk_depth == 0; target == start and
                 * %rsi still holds start->binding_version. */
                w = emit_cmpb_imm8_disp32_rax(w, (int32_t)offsetof(EnvIC, walk_depth), 0);
                w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            }
            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, target_ver));
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            /* Hit. %rdx = target env, %rax = ic. */
#ifdef EIGS_JIT_CHECKED
            w = emit_checked_env_slot(w, JIT_CHECKED_SITE(op, i), chunk);
#endif
            w = emit_mov_disp32_rax_to_r9d(w, (int32_t)offsetof(EnvIC, slot_idx));
            w = emit_load_stack_to_r8(w, g_layout.off_stack - 8);   /* s */
            /* slot_incref(s): immediates skip, pointers get the lock-incref. */
            w = emit_mov_r8_rsi(w);
            w = emit_shr_48_rsi(w);
            w = emit_cmp_imm32_esi(w, 0xFFFB);
            uint8_t *imm_p;
            w = emit_jb_rel8(w, &imm_p);
            uint8_t *imm_after = w;
            w = emit_mov_r8_rdi(w);
            w = emit_shl_16_rdi(w);
            w = emit_shr_16_rdi(w);
            w = emit_lock_addl_1_disp32_rdi(w, (int32_t)offsetof(Value, refcount));
            {
                int imm_rel = (int)(w - imm_after);
                if (imm_rel > 127) {
                    goto finish_emission;
                }
                *imm_p = (uint8_t)imm_rel;
            }
            /* Swap the slot: old → %rsi, s → values[slot_idx]. */
            w = emit_mov_disp32_rdx_to_r10(w, (int32_t)offsetof(Env, values));
            w = emit_mov_r10_r9_8_to_rsi(w);
            w = emit_mov_r8_to_r10_r9_8(w);
            /* assign_counts bump — before the decref so %rdx/%r9 are
             * still live (free_value clobbers caller-saved registers).
             * #908: the emitted sequence used to re-read
             * EigsThread.unobserved_depth (via the VM.owner back-pointer)
             * and skip the bump inside an `unobserved:` block, mirroring
             * the interpreter's gate. Both gates are gone — the counter
             * `when is x` reports now counts every assignment, so this is
             * an unconditional increment behind the NULL check. */
            w = emit_mov_disp32_rdx_to_rdi(w, (int32_t)offsetof(Env, assign_counts));
            w = emit_test_rdi_rdi(w);
            uint8_t *nb1_p;
            w = emit_je_rel8(w, &nb1_p);
            uint8_t *nb1_after = w;
            w = emit_incl_rdi_r9_4(w);
            *nb1_p = (uint8_t)(w - nb1_after);
            /* Old-slot decref (immediate no-op / free at 0).
             * with_hook: the old binding can be any type (#728). */
            int set_bail = 0;
            w = emit_conditional_decref_rsi_hook(w, &set_bail, 1);
            if (set_bail) {
                goto finish_emission;
            }
#ifdef EIGS_IC_HITCOUNT
            {
                int counter = op == OP_SET_NAME ? EIGS_IC_10
                    : op == OP_SET_NAME_LOCAL ? EIGS_IC_11 : EIGS_IC_12;
                w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&eigs_ic_hitcount[counter]);
                w = emit_incl_disp32_rax(w, 0);
            }
#endif
            uint8_t *done_p;
            w = emit_jmp_rel32(w, &done_p);
            /* Miss: Stage 4x helper call — chunk in %rdi via %r14,
             * name_idx in %esi, sp synced/reloaded around the call. */
            for (int k = 0; k < slow_n; k++) patch_rel32(slow_p[k], w);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)sidx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)helper);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            patch_rel32(done_p, w);
            i += 3;
        } else if (op == OP_LOCAL_IDX_GET) {
            /* Stage 4l: out-of-line call to jit_helper_local_idx_get(slot, idx).
             * Helper resolves the frame's local, dispatches on container type,
             * and pushes the result via vm_push_slot/vm_push. Same sp sync/
             * reload pattern as OP_GET_NAME; %r14 not needed. */
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            uint16_t idx = (uint16_t)(chunk->code[i + 3] |
                                      ((uint16_t)chunk->code[i + 4] << 8));
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_imm32_edi(w, (uint32_t)slot);
            w = emit_mov_imm32_esi(w, (uint32_t)idx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_local_idx_get);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_test_rax_rax(w);
            uint8_t *ok_p;
            w = emit_je_rel32(w, &ok_p);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 5 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_p, w);
            i += 5;
        } else if (op == OP_LOCAL_DOT_GET) {
            /* Stage 5d: inline the dict-cache-hit + untracked-num path
             * of CASE(LOCAL_DOT_GET); anything else (immediate/non-dict
             * local, cache miss, strcmp-equal key, non-num or observed
             * field) routes to the Stage 4m helper, which repopulates
             * the dict cache so the next iteration hits inline. The hit
             * path pushes the field's immediate-number slot bits as loaded
             * (#1665 arm D B10), so there is no incref/decref or
             * allocation. Guards precede all
             * mutation (the fast path mutates nothing but the stack). */
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            uint16_t name_idx = (uint16_t)(chunk->code[i + 3] |
                                           ((uint16_t)chunk->code[i + 4] << 8));
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            const char *key = chunk->const_interns[name_idx];
            uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
            if (h == 0) {
                h = env_hash_name(key);
                if (chunk->const_hashes) chunk->const_hashes[name_idx] = h;
            }
            uint8_t *slow_p[10];
            int slow_n = 0;
#ifdef EIGS_JIT_CHECKED
            w = emit_checked_local(w, slot, JIT_CHECKED_SITE(op, i), chunk);
#endif
            uint8_t *done_p = NULL;
            /* Defensive: the shl $4 in the probe hard-codes the entry
             * size; fall back to helper-only emission if it ever moves. */
            if (g_layout.sizeof_dcache_entry == 16 && g_layout.dcache_ways == 2) {
                w = emit_dict_cache_probe(w, slot, h, key, slow_p, &slow_n);
                /* The field must be an immediate number: its slot bits ARE
                 * the stack encoding, so they are pushed as loaded (no
                 * refcount, no allocation). Anything else -> helper. */
                w = emit_immediate_num_check_rax(w, &slow_p[slow_n]); slow_n++;
                w = emit_store_rax_at_stack(w, g_layout.off_stack);
                w = emit_inc_ecx(w);
#ifdef EIGS_IC_HITCOUNT
                w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&eigs_ic_hitcount[EIGS_IC_27]);
                w = emit_incl_disp32_rax(w, 0);
#endif
                w = emit_jmp_rel32(w, &done_p);
                for (int k = 0; k < slow_n; k++) patch_rel32(slow_p[k], w);
            }
            /* Slow path / fallback: Stage 4m out-of-line call to
             *   jit_helper_local_dot_get(chunk, slot, name_idx).
             * chunk arrives in %rdi via %r14 (has_bail_op forces load);
             * slot in %esi, name_idx in %edx. Same sp sync/reload as 4k/4l. */
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)slot);
            w = emit_mov_imm32_edx(w, (uint32_t)name_idx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_local_dot_get);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_test_rax_rax(w);
            uint8_t *ok_p;
            w = emit_je_rel32(w, &ok_p);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 5 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_p, w);
            if (done_p) patch_rel32(done_p, w);
            i += 5;
        } else if (op == OP_LOCAL_IDX_DOT_GET) {
            /* Stage 4v: out-of-line call to
             *   jit_helper_local_idx_dot_get(chunk, slot, list_idx, name_idx).
             * 7-byte op [op][slot:16][list_idx:16][name_idx:16].
             * chunk → %rdi via %r14, slot → %esi, list_idx → %edx,
             * name_idx → %ecx (4th SysV arg). Since %ecx is our sp
             * cache, we sync first, then push %rcx for 16-byte align,
             * then load the arg regs (the name_idx → %ecx load clobbers
             * the cache but the sync already saved it), then call,
             * then reload sp from g_vm.sp. */
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            uint16_t list_idx = (uint16_t)(chunk->code[i + 3] |
                                           ((uint16_t)chunk->code[i + 4] << 8));
            uint16_t name_idx = (uint16_t)(chunk->code[i + 5] |
                                           ((uint16_t)chunk->code[i + 6] << 8));
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)slot);
            w = emit_mov_imm32_edx(w, (uint32_t)list_idx);
            w = emit_mov_imm32_ecx(w, (uint32_t)name_idx);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_local_idx_dot_get);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_test_rax_rax(w);
            uint8_t *ok_p;
            w = emit_je_rel32(w, &ok_p);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 7 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_p, w);
            i += 7;
        } else if (op == OP_DOT_GET) {
            /* Stage 4q-f: out-of-line call to
             *   jit_helper_dot_get(chunk, name_idx).
             * chunk via %r14 → %rdi, name_idx in %esi. Helper pops 1,
             * pushes 1 — sp neutral. Sync %ecx → g_vm.sp before call so
             * helper sees TOS; reload after to keep cache honest. */
            uint16_t name_idx = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)name_idx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_status_dot_get);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_cmp_imm8_eax(w, 0);
            uint8_t *ok_p;
            w = emit_je_rel32(w, &ok_p);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 3 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_p, w);
            i += 3;
        } else if (op == OP_DOT_SET) {
            /* Stage 5g: out-of-line call to
             *   jit_helper_dot_set(chunk, name_idx).
             * Helper pops 2, pushes 1 (net sp -1) — sync %ecx → g_vm.sp
             * before, reload after; chunk via %r14. Same wire-up as
             * OP_DOT_GET. */
            uint16_t name_idx = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)name_idx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_status_dot_set);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_cmp_imm8_eax(w, 0);
            uint8_t *ok_p;
            w = emit_je_rel32(w, &ok_p);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 3 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_p, w);
            i += 3;
        } else if (op == OP_LOCAL_DOT_SET) {
            /* Stage 5d: inline the dict_set_cached_immediate path of
             * CASE(LOCAL_DOT_SET) — cache hit where the existing field
             * and the incoming TOS are both immediate numbers: store the
             * TOS bits into the slot (#1665 arm D B10). No refcounts, no
             * allocation, sp and TOS untouched. Everything else (cache
             * miss, non-num field, heap TOS, non-dict target) routes to
             * the Stage 4q-d helper. Guards precede the single mutating
             * store. */
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            uint16_t name_idx = (uint16_t)(chunk->code[i + 3] |
                                           ((uint16_t)chunk->code[i + 4] << 8));
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            const char *key = chunk->const_interns[name_idx];
            uint32_t h = chunk->const_hashes ? chunk->const_hashes[name_idx] : 0;
            if (h == 0) {
                h = env_hash_name(key);
                if (chunk->const_hashes) chunk->const_hashes[name_idx] = h;
            }
            uint8_t *slow_p[13];
            int slow_n = 0;
            uint8_t *done_p = NULL;
#ifdef EIGS_JIT_CHECKED
            w = emit_checked_local(w, slot, JIT_CHECKED_SITE(op, i), chunk);
#endif
            if (g_layout.sizeof_dcache_entry == 16 && g_layout.dcache_ways == 2) {
                w = emit_dict_cache_probe(w, slot, h, key, slow_p, &slow_n);
                /* existing field: an immediate number (nothing to release). */
                w = emit_immediate_num_check_rax(w, &slow_p[slow_n]); slow_n++;
                /* TOS must be an immediate num (already guarded on the stack). */
                w = emit_load_stack_to_rdx(w, g_layout.off_stack - 8);
                w = emit_immediate_num_check_rdx(w, &slow_p[slow_n]); slow_n++;
                /* vals[index] = tos bits (%r8 = &vals[index] from the probe). */
                w = emit_mov_rdx_to_r8_mem(w);
#ifdef EIGS_IC_HITCOUNT
                w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&eigs_ic_hitcount[EIGS_IC_28]);
                w = emit_incl_disp32_rax(w, 0);
#endif
                w = emit_jmp_rel32(w, &done_p);
                for (int k = 0; k < slow_n; k++) patch_rel32(slow_p[k], w);
            }
            /* Slow path / fallback: Stage 4q-d out-of-line call to
             *   jit_helper_local_dot_set(chunk, slot, name_idx).
             * Mirrors LOCAL_DOT_GET wire-up: chunk via %r14, slot in
             * %esi, name_idx in %edx. Helper reads g_vm.stack[sp-1] —
             * sync %ecx → g_vm.sp before call. sp is unchanged on
             * return; reload %ecx for safety (matches existing pattern,
             * keeps the cache in sync if helper internals ever change). */
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)slot);
            w = emit_mov_imm32_edx(w, (uint32_t)name_idx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_status_local_dot_set);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_cmp_imm8_eax(w, 0);
            uint8_t *ok_p;
            w = emit_je_rel32(w, &ok_p);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 5 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_p, w);
            if (done_p) patch_rel32(done_p, w);
            i += 5;
        } else if (op == OP_OBSERVE_ASSIGN) {
            /* Stage 4o used to emit an out-of-line call to
             *   jit_helper_observe_assign(chunk, name_idx)
             * here. Since #262 Phase-3/E that helper (and the interpreter's
             * CASE(OBSERVE_ASSIGN)) is a no-op — a name binding is observed by
             * the OBSERVE_NAME_POST the compiler emits after its SET — so the
             * call was a full helper-call round trip per name assignment that
             * did nothing (#972). Emit nothing; the op still advances by its
             * 3 bytes, and last_imm falls through the switch's default (0)
             * exactly as it did around the call. The helper stays defined
             * (jit_smoke stubs it) for anything that still takes its address. */
            i += 3;
        } else if (op == OP_OBSERVE_ASSIGN_LOCAL) {
            /* Stage 4o: out-of-line call to
             *   jit_helper_observe_assign_local(slot).
             * No chunk needed; slot in %edi. Same sp sync/reload as
             * OBSERVE_NAME_POST. #972: guarded by the inline gate test — a
             * read-free program skips the call entirely. */
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            uint8_t *skip_p;
            w = emit_obs_gate_test(w, &skip_p);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_imm32_edi(w, (uint32_t)slot);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_observe_assign_local);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            patch_rel32(skip_p, w);
            i += 3;
        } else if (op == OP_REPORT_SLOT) {
            /* #262 C.2: jit_helper_report_slot(slot) — pushes the band string.
             * Sync sp before; the helper vm_push()es, so reload %ecx after to
             * pick up the new sp. slot in %edi; no chunk. */
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_imm32_edi(w, (uint32_t)slot);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_report_slot);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            i += 3;
        } else if (op == OP_OBSERVE_NAME_POST) {
            /* #262 C.2: jit_helper_observe_name_post(chunk, name_idx). chunk via
             * %r14 (has_bail_op); name_idx in %esi. Peeks TOS, no stack change;
             * sp synced before and reloaded after (the helper pattern). #972:
             * guarded by the inline gate test — a read-free program skips the
             * call (and the name resolution inside it) entirely. */
            uint16_t name_idx = (uint16_t)(chunk->code[i + 1] |
                                           ((uint16_t)chunk->code[i + 2] << 8));
            uint8_t *skip_p;
            w = emit_obs_gate_test(w, &skip_p);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)name_idx);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_observe_name_post);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            patch_rel32(skip_p, w);
            i += 3;
        } else if (op == OP_UNOBSERVED_BEGIN) {
            /* unobserved_depth now lives on EigsThread; reach it via
             * VM.owner (the back-pointer set in vm_init). Was a
             * %fs:tpoff TLS read until the macOS port; the
             * indirect-through-VM path is portable and one byte
             * shorter (7 vs 9 bytes). */
            w = emit_mov_disp32_rbx_to_rax(w, g_layout.off_vm_owner);
            w = emit_incl_disp32_rax(w, g_layout.off_thread_unobserved_depth);
            i += 1;
        } else if (op == OP_UNOBSERVED_END) {
            /* Symmetric decrement through VM.owner. */
            w = emit_mov_disp32_rbx_to_rax(w, g_layout.off_vm_owner);
            w = emit_decl_disp32_rax(w, g_layout.off_thread_unobserved_depth);
            i += 1;
        } else if (op == OP_DUP) {
            /* %rax = stack[sp-1] */
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            int bail = 0;
            w = emit_conditional_incref_rax(w, &bail);
            if (bail) {
                goto finish_emission;
            }
            w = emit_store_rax_at_stack(w, g_layout.off_stack);
            w = emit_inc_ecx(w);
            i += 1;
        } else if (op == OP_DUP2) {
            /* a b -> a b a b: copy stack[sp-2] to stack[sp],
             *                stack[sp-1] to stack[sp+1], sp += 2. */
            int bail = 0;
            /* Copy stack[sp-2] -> stack[sp]. */
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 16);
            w = emit_conditional_incref_rax(w, &bail);
            if (bail) {
                goto finish_emission;
            }
            w = emit_store_rax_at_stack(w, g_layout.off_stack);
            w = emit_inc_ecx(w);
            /* Copy stack[sp-2] (which was stack[sp-1] before inc) ->
             * stack[sp] (which is stack[sp+1] in original coords). */
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 16);
            w = emit_conditional_incref_rax(w, &bail);
            if (bail) {
                goto finish_emission;
            }
            w = emit_store_rax_at_stack(w, g_layout.off_stack);
            w = emit_inc_ecx(w);
            i += 1;
        } else if (op == OP_SET_LOCAL) {
            /* Stage 5e: mirror CASE(SET_LOCAL) exactly, including its
             * in-place branch — writing an immediate into a slot whose
             * existing Value is an exclusive non-observed VAL_FLOAT
             * rewrites data.num instead of swapping pointers. This is
             * load-bearing beyond speed: the observer's g_last_observer
             * can point at that Value, and the swap path would free it
             * (the interpreter never does in this situation, because
             * its in-place branch keeps it alive). Layout:
             *   tos imm?         no  → .swap
             *   old slot ptr?    no  → .plain   (imm/sentinel old:
             *                                    incref+decref both no-op)
             *   old is VAL_FLOAT && rc==1 && obs_age==0?
             *                    no  → .swap
             *   in-place: VAL_F64_RAW(old) = tos bits; → .done
             *   .plain: values[slot] = tos; → .done
             *   .swap:  values[slot] = tos; incref tos; decref old
             *   .done:                                            */
            uint16_t slot = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            int32_t off = (int32_t)slot * 8;
            uint8_t *swap_p[5], *plain_p[2], *done_p[2];
            int swap_n = 0, plain_n = 0, done_n = 0;
#ifdef EIGS_JIT_CHECKED
            w = emit_checked_local(w, slot, JIT_CHECKED_SITE(op, i), chunk);
#endif
            /* #1063: g_trace_hist armed -> out-of-line helper, exactly as
             * the SET_NAME* arms do. The inline path below cannot record
             * history, and a slot-bound interrogated name (a parameter, or
             * a local rebound by its own `for` binder) silently lost every
             * write after OSR. Same relaxed-load rationale as SET_NAME. */
            uint8_t *trace_p;
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&g_trace_hist_storage);
            w = emit_cmpl_0_mem_rax(w);
            w = emit_jne_rel32(w, &trace_p);
            /* %rax = stack[sp-1]   (tos, stays on stack) */
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            /* %rsi = old values[slot] */
            w = emit_mov_disp32_r12_to_rsi(w, off);
            /* tos immediate? */
            w = emit_mov_rax_rdx(w);
            w = emit_shr_48_rdx(w);
            w = emit_cmp_imm32_edx(w, 0xFFF8);
            w = emit_jae_rel32(w, &swap_p[swap_n]); swap_n++;
            /* old slot a heap/tracked pointer? */
            w = emit_mov_rsi_rdx(w);
            w = emit_shr_48_rdx(w);
            w = emit_cmp_imm32_edx(w, 0xFFFB);
            w = emit_jb_rel32(w, &plain_p[plain_n]); plain_n++;
            w = emit_cmp_imm32_edx(w, 0xFFFD);
            w = emit_jae_rel32(w, &plain_p[plain_n]); plain_n++;
            w = emit_mov_rsi_rdi(w);
            w = emit_shl_16_rdi(w);
            w = emit_shr_16_rdi(w);
            w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, type),
                                           (uint32_t)VAL_FLOAT);
            w = emit_jne_rel32(w, &swap_p[swap_n]); swap_n++;
            w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, refcount), 1);
            w = emit_jne_rel32(w, &swap_p[swap_n]); swap_n++;
            /* #262 Step E: obs_age guard removed — nums are never tracked. */
            /* in-place: VAL_F64_RAW(existing) = tos bits. */
            w = emit_mov_rax_to_disp32_rdi(w, (int32_t)VAL_F64_OFFSET);
            w = emit_jmp_rel32(w, &done_p[done_n]); done_n++;
            /* .plain: store only (both refcount sides are no-ops). */
            for (int k = 0; k < plain_n; k++) patch_rel32(plain_p[k], w);
            w = emit_mov_rax_to_disp32_r12(w, off);
            w = emit_jmp_rel32(w, &done_p[done_n]); done_n++;
            /* .swap: full pointer swap. */
            for (int k = 0; k < swap_n; k++) patch_rel32(swap_p[k], w);
            w = emit_mov_rax_to_disp32_r12(w, off);
            int bail = 0;
            w = emit_conditional_incref_rax(w, &bail);
            if (bail) {
                goto finish_emission;
            }
            /* Decref old (%rsi). Note: bounds check on slot < e->count
             * is omitted — compiler-emitted bytecode never overruns.
             * with_hook: the displaced local can be any type (#728). */
            w = emit_conditional_decref_rsi_hook(w, &bail, 1);
            if (bail) {
                goto finish_emission;
            }
            /* .done: */
            for (int k = 0; k < done_n; k++) patch_rel32(done_p[k], w);
            uint8_t *over_p;
            w = emit_jmp_rel32(w, &over_p);
            /* .traced: jit_helper_set_local(chunk, slot) -- chunk in %rdi
             * via %r14, slot in %esi, sp synced/reloaded around the call.
             * TOS stays on the stack on both paths, so the merge at .over
             * leaves the same value in the same place. */
            patch_rel32(trace_p, w);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)slot);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_set_local);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            patch_rel32(over_p, w);
            i += 3;
        } else if (op == OP_MOD) {
            /* fmod-based modulo. Diverges from add/sub/mul/div: a libm
             * call replaces the single SSE op, the divisor needs an
             * explicit zero check (the VM falls into the slow-path
             * error arm on b==0), and the call site needs to align
             * %rsp to 16. Four bail slots: two type checks, one zero
             * check, one overflow check on the result. */
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            uint8_t *lp[12];
            int lp_n = 0, ab = 0;
            /* %rax = b, %rdx = a. Stage 5e: loaders accept tracked
             * operands and leave the double BITS in rax/rdx either way
             * (their xmm0/xmm1 writes are recomputed below in fmod's
             * argument order). */
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            w = emit_load_stack_to_rdx(w, g_layout.off_stack - 16);
            w = emit_load_numeric_operand(w, 1, lp, &lp_n, &ab);
            if (ab) {
                goto finish_emission;
            }
            w = emit_load_numeric_operand(w, 0, lp, &lp_n, &ab);
            if (ab) {
                goto finish_emission;
            }
            /* Divisor zero check. The VM compares `VAL_F64_RAW(b) != 0.0`,
             * which under IEEE-754 treats +0.0 and -0.0 as equal — so
             * we must also bail when b == -0.0 (bits = 0x8000…0).
             * Strategy: copy b's bits to %rsi (dead scratch after the
             * loaders), clear the sign bit, test for zero. */
            w = emit_mov_rax_rsi(w);
            w = emit_btr_63_rsi(w);
            w = emit_test_rsi_rsi(w);
            w = emit_je_rel32(w, &lp[lp_n]);
            lp_n++;
            /* fmod(a, b) takes args in %xmm0, %xmm1. Set xmm0 = a
             * (from %rdx) and xmm1 = b (from %rax). */
            w = emit_movq_rdx_xmm0(w);
            w = emit_movq_rax_xmm1(w);
            /* Align %rsp from 8-mod-16 to 0-mod-16 by saving the sp
             * cache. movabs+call is the same indirect-call pattern
             * used for free_value. The call clobbers caller-saved
             * registers, but the operand SLOTS still live in stack
             * memory — the commit below reloads them from there. */
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&fmod);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            /* Result in %xmm0 → %rax → overflow check (catches NaN /
             * ±Inf, including fmod(±Inf, x) = NaN propagation). */
            w = emit_movq_xmm0_rax(w);
            w = emit_overflow_check_rax(w, max_normal_bits, &lp[lp_n]);
            lp_n++;
            /* Commit: capture a's slot, store result, dec sp, decref
             * both operand slots (imm = no-op). */
            w = emit_load_stack_to_rdx(w, g_layout.off_stack - 16);
            w = emit_mov_rdx_rsi(w);
            w = emit_store_rax_at_disp_stack(w, g_layout.off_stack - 16);
            w = emit_dec_ecx(w);
            w = emit_decref_binop_operands(w, g_layout.off_stack, &ab);
            if (ab) {
                goto finish_emission;
            }
            {
                uint8_t *skip;
                w = emit_jmp_rel32(w, &skip);
                for (int k = 0; k < lp_n; k++) patch_rel32(lp[k], w);
                uint8_t *tramp;
                w = emit_jmp_rel32(w, &tramp);
                *jit_bail_slot(&bail_table, &bail_patches) = tramp;
                patch_rel32(skip, w);
            }
            i += 1;
        } else if (op == OP_ADD || op == OP_SUB ||
                   op == OP_MUL || op == OP_DIV) {
            /* Stage 5e: operands may be immediates OR heap/tracked
             * VAL_FLOAT pointers with refcount >= 2 (the loader bails
             * the rc==1 case so the interpreter's NUM_REUSE branch
             * keeps its in-place semantics). All guard failures route
             * through one per-op trampoline so the epilogue patch
             * budget stays one slot per op. Commit replicates
             * ARITH_FAST's non-REUSE tail: decref both operand slots,
             * store the result as an immediate. The a slot is captured
             * into %rsi before the store overwrites it; b's slot
             * memory sits just above the new TOS, reloaded by
             * emit_decref_binop_operands. */
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            uint8_t *lp[12];
            int lp_n = 0, ab = 0;
            /* %rax = stack[sp-1] = b ; %rdx = stack[sp-2] = a.
             * %r8 = a|b bits, snapshotted for the branched commit. */
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            w = emit_load_stack_to_rdx(w, g_layout.off_stack - 16);
            w = emit_mov_rax_r8(w);
            w = emit_or_rdx_r8(w);
            /* xmm0 = b, xmm1 = a (immediate or via data.num). */
            w = emit_load_numeric_operand(w, 1, lp, &lp_n, &ab);
            if (ab) {
                goto finish_emission;
            }
            w = emit_load_numeric_operand(w, 0, lp, &lp_n, &ab);
            if (ab) {
                goto finish_emission;
            }
            /* xmm1 = xmm1 OP xmm0 (a OP b). divsd by-zero produces
             * ±Inf or NaN — the overflow check below catches both, so
             * we don't need a separate divisor check. */
            switch (op) {
            case OP_ADD: w = emit_addsd_xmm0_xmm1(w); break;
            case OP_SUB: w = emit_subsd_xmm0_xmm1(w); break;
            case OP_MUL: w = emit_mulsd_xmm0_xmm1(w); break;
            default:     w = emit_divsd_xmm0_xmm1(w); break;
            }
            /* Result -> %rax for storage + overflow check. */
            w = emit_movq_xmm1_rax(w);
            /* Non-finite result → status/strict fallback. Finite values above
             * the former 1e308 rail stay native. Stack is untouched, so bail
             * leaves the operands in place for the slow path. */
            w = emit_overflow_check_rax(w, max_normal_bits, &lp[lp_n]);
            lp_n++;
            w = emit_commit_binop(w, g_layout.off_stack, &ab);
            if (ab) {
                goto finish_emission;
            }
            /* Per-op bail trampoline: local guards land here, one
             * rel32 hop to the shared epilogue. */
            {
                uint8_t *skip;
                w = emit_jmp_rel32(w, &skip);
                for (int k = 0; k < lp_n; k++) patch_rel32(lp[k], w);
                uint8_t *tramp;
                w = emit_jmp_rel32(w, &tramp);
                *jit_bail_slot(&bail_table, &bail_patches) = tramp;
                patch_rel32(skip, w);
            }
            i += 1;
        } else if (op == OP_EQ || op == OP_NE || op == OP_LT ||
                   op == OP_GT || op == OP_LE || op == OP_GE) {
            /* Stage 5e: tracked/heap VAL_FLOAT operands accepted via the
             * shared loader (rc==1 bails — NUM_CMP/EQ/NE all have the
             * same NUM_REUSE branch as ARITH_FAST). One trampoline
             * slot. An unordered comparison must bail with its operands
             * untouched so the interpreter decides the IEEE result. */
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            uint8_t *lp[10];
            int lp_n = 0, ab = 0;
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            w = emit_load_stack_to_rdx(w, g_layout.off_stack - 16);
            /* %r8 = a|b bits for the branched commit. */
            w = emit_mov_rax_r8(w);
            w = emit_or_rdx_r8(w);
            /* xmm0 = b, xmm1 = a (immediate or via data.num). */
            w = emit_load_numeric_operand(w, 1, lp, &lp_n, &ab);
            if (ab) {
                goto finish_emission;
            }
            w = emit_load_numeric_operand(w, 0, lp, &lp_n, &ab);
            if (ab) {
                goto finish_emission;
            }
            /* Materialize the cmov operands (%rax=false, %rdx=true)
             * BEFORE ucomisd, so ucomisd is the only flag-affecting op
             * between them and cmovcc. The operand bit registers are dead here
             * (values live in xmm; slots reload from the stack at
             * commit). */
            /* #1637: the result is a bool, mirroring NUM_CMP/EQ/NE's
             * slot_from_bool. movabs leaves the flags alone. */
            w = emit_movabs_rax(w, SLOT_FALSE_BITS);  /* rax = false */
            w = emit_movabs_rdx(w, SLOT_TRUE_BITS);   /* rdx = true */
            w = emit_ucomisd_xmm0_xmm1(w);
            w = emit_jp_rel32(w, &lp[lp_n++]); /* R2.1 unordered: interpret */
            /* cmovcc %rdx → %rax when condition holds. */
            uint8_t cc_byte;
            switch (op) {
            case OP_EQ: cc_byte = 0x44; break; /* cmove */
            case OP_NE: cc_byte = 0x45; break; /* cmovne */
            case OP_LT: cc_byte = 0x42; break; /* cmovb */
            case OP_GT: cc_byte = 0x47; break; /* cmova */
            case OP_LE: cc_byte = 0x46; break; /* cmovbe */
            default:    cc_byte = 0x43; break; /* OP_GE → cmovae */
            }
            w = emit_cmovcc_rdx_rax(w, cc_byte);
            w = emit_commit_binop(w, g_layout.off_stack, &ab);
            if (ab) {
                goto finish_emission;
            }
            {
                uint8_t *skip;
                w = emit_jmp_rel32(w, &skip);
                for (int k = 0; k < lp_n; k++) patch_rel32(lp[k], w);
                uint8_t *tramp;
                w = emit_jmp_rel32(w, &tramp);
                *jit_bail_slot(&bail_table, &bail_patches) = tramp;
                patch_rel32(skip, w);
            }
            i += 1;
        } else if (op == OP_BAND || op == OP_BOR || op == OP_BXOR ||
                   op == OP_SHL || op == OP_SHR) {
            /* Bitwise INT_BINOP family: cast both doubles to int64,
             * apply the integer op, cast back. Two bail slots for the
             * type check, four for the #1740 exactness check: an
             * operand that is not an exact int64 bails, and the VM
             * re-executes the op and raises `value`. */
            if (!jit_reserve(&bail_table, 6)) {
                goto finish_emission;
            }
            uint8_t *p_b, *p_a;
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            w = emit_load_stack_to_rdx(w, g_layout.off_stack - 16);
            w = emit_immediate_num_check_rax(w, &p_b);
            *jit_bail_slot(&bail_table, &bail_patches) = p_b;
            w = emit_immediate_num_check_rdx(w, &p_a);
            *jit_bail_slot(&bail_table, &bail_patches) = p_a;
            /* xmm0 = (double)b, xmm1 = (double)a → rax = (int64)b,
             * rdx = (int64)a. */
            w = emit_movq_rax_xmm0(w);
            w = emit_movq_rdx_xmm1(w);
            w = emit_cvttsd2si_xmm0_rax(w);
            w = emit_cvtsi2sd_rax_xmm2(w);
            w = emit_ucomisd_xmm0_xmm2(w);
            w = emit_jp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            w = emit_jne_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            w = emit_cvttsd2si_xmm1_rdx(w);
            w = emit_cvtsi2sd_rdx_xmm2(w);
            w = emit_ucomisd_xmm1_xmm2(w);
            w = emit_jp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            w = emit_jne_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            /* Apply op: rdx = rdx OP rax. For SHL/SHR the shift count
             * must be in %cl, but %rcx holds our sp cache — save it,
             * move rax→rcx, shift, restore rcx. */
            if (op == OP_BAND) {
                w = emit_and_rax_rdx(w);
            } else if (op == OP_BOR) {
                w = emit_or_rax_rdx(w);
            } else if (op == OP_BXOR) {
                w = emit_xor_rax_rdx(w);
            } else {
                w = emit_push_rcx(w);
                w = emit_mov_rax_rcx(w);
                if (op == OP_SHL) w = emit_shl_cl_rdx(w);
                else              w = emit_sar_cl_rdx(w);
                w = emit_pop_rcx(w);
            }
            /* Cast back: xmm0 = (double)rdx, rax = xmm0 bits, store. */
            w = emit_cvtsi2sd_rdx_xmm0(w);
            w = emit_movq_xmm0_rax(w);
            w = emit_store_rax_at_disp_stack(w, g_layout.off_stack - 16);
            w = emit_dec_ecx(w);
            i += 1;
        } else if (op == OP_NEG || op == OP_NOT || op == OP_BNOT) {
            /* Unary: load TOS, type-check, compute in place, store
             * back at TOS. One bail slot (NEG: two; BNOT: three), sp
             * unchanged. */
            if (!jit_reserve(&bail_table, op == OP_BNOT ? 3 : op == OP_NEG ? 2 : 1)) {
                goto finish_emission;
            }
            uint8_t *p_t;
            uint8_t *not_num = NULL, *not_done = NULL;
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            if (op == OP_NOT) {
                /* #1637: a bool operand flips its low bit (CASE(NOT):
                 * slot_from_bool(!slot_truthy(s))). Anything else that is
                 * not an immediate num bails below, as before. */
                w = emit_jump_unless_bool_rax(w, &not_num);
                w = emit_xor_1_rax(w);
                w = emit_store_rax_at_disp_stack(w, g_layout.off_stack - 8);
                w = emit_jmp_rel8(w, &not_done);
                {
                    int ab8 = 0;
                    patch_rel8_to(not_num, w, &ab8);
                    if (ab8) { goto finish_emission; }
                }
            }
            w = emit_immediate_num_check_rax(w, &p_t);
            *jit_bail_slot(&bail_table, &bail_patches) = p_t;
            if (op == OP_NEG) {
                /* Sign-flipping canonical NaN would spell NULL. NaN and
                 * infinity defer to interpreter status/strict handling;
                 * every finite operand, including >1e308, stays native. */
                w = emit_overflow_check_rax(w, max_normal_bits,
                                            jit_bail_slot(&bail_table, &bail_patches));
                /* Flip the IEEE-754 sign bit: rax ^= 0x8000…0. */
                w = emit_movabs_rdx(w, 0x8000000000000000ULL);
                w = emit_xor_rdx_rax(w);
                w = emit_store_rax_at_disp_stack(w, g_layout.off_stack - 8);
            } else if (op == OP_NOT) {
                /* Logical not over an immediate num: the result is true
                 * iff the input is ±0.0, else false (#1637: bool bits).
                 * btr clears the sign bit so -0.0 and +0.0 both test as
                 * zero. movabs leaves the flags alone, so the test is
                 * what cmove sees. */
                w = emit_btr_63_rax(w);
                w = emit_movabs_rdx(w, SLOT_FALSE_BITS);  /* rdx = false */
                w = emit_movabs_rsi(w, SLOT_TRUE_BITS);   /* rsi = true */
                w = emit_test_rax_rax(w);         /* ZF=1 iff input was ±0 */
                w = emit_cmove_rsi_rdx(w);        /* rdx = ZF ? rsi : rdx */
                w = emit_store_rdx_at_disp_stack(w, g_layout.off_stack - 8);
                {
                    int ab8 = 0;
                    patch_rel8_to(not_done, w, &ab8);
                    if (ab8) { goto finish_emission; }
                }
            } else { /* OP_BNOT */
                /* (double)(~(int64_t)d): cvttsd2si, exactness check
                 * (#1740: bail so the VM raises), not, cvtsi2sd back. */
                w = emit_movq_rax_xmm0(w);
                w = emit_cvttsd2si_xmm0_rax(w);
                w = emit_cvtsi2sd_rax_xmm2(w);
                w = emit_ucomisd_xmm0_xmm2(w);
                w = emit_jp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
                w = emit_jne_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
                w = emit_not_rax(w);
                w = emit_cvtsi2sd_rax_xmm0(w);
                w = emit_movq_xmm0_rax(w);
                w = emit_store_rax_at_disp_stack(w, g_layout.off_stack - 8);
            }
            i += 1;
        } else if (op == OP_JUMP || op == OP_JUMP_BACK) {
            /* Unconditional intra-prefix jump. Compute the bytecode
             * target, set r13d (so an out-of-prefix target carries the
             * right jit_advance into the epilogue), then emit jmp rel32.
             * Backward targets resolve immediately from byte_to_native;
             * forward targets register a pending patch resolved at the
             * end of body emission. */
            if (!jit_reserve(&pending_table, 1) ||
                !jit_reserve(&bail_table, op == OP_JUMP_BACK ? 2 : 1)) {
                goto finish_emission;
            }
            uint16_t off = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            int target = (op == OP_JUMP) ? (i + 3 + (int)off)
                                         : (i + 3 - (int)off);
            if (op == OP_JUMP_BACK) {
                /* #1149: a thunk may have called spawn after passing the
                 * entry-time single-threaded gate. Poll its retained exit scope
                 * at native back-edges and bail at this opcode; the
                 * interpreter re-runs it and imports the exit code through
                 * POLL_STATE_EXIT. This is a plain acquire-equivalent load on
                 * x86 and only adds work to native loop back-edges. */
                w = emit_mov_disp32_rbx_to_rax(w, g_layout.off_vm_owner);
                w = emit_mov_disp32_rax_to_rax(w, g_layout.off_thread_exit_scope);
                w = emit_cmpl_imm32_disp32_rax(w,
                                               g_layout.off_exit_scope_latched,
                                               0);
                w = emit_jne_rel32(w, jit_bail_slot(&bail_table, &bail_patches));

                /* #410: poll the async abort flag on every native
                 * back-edge, mirroring CASE(JUMP_BACK). The pointer is
                 * never NULL (sentinel), so: load the registered pointer,
                 * test the flag, and on set bail to the interpreter AT
                 * this op (r13d still holds its offset) — the interpreter
                 * re-runs the back-edge, consumes the flag, and raises
                 * "aborted" through the normal error path. Unset costs a
                 * predicted-not-taken load+test per iteration. */
                w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&g_vm_abort_flag);
                w = emit_mov_mem_rax_to_rax(w);
                w = emit_cmpl_0_mem_rax(w);
                w = emit_jne_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            }
            /* r13d holds "bytes to advance from frame->ip on exit", and
             * frame->ip sits at entry_offset when the thunk is invoked.
             * The subtraction folds to identity when entry_offset == 0. */
            w = emit_mov_imm32_r13d(w, (uint32_t)(target - entry_offset));
            uint8_t *patch;
            w = emit_jmp_rel32(w, &patch);
            { JitPendingPatch *slot = jit_pending_slot(&pending_table, &pending);
                slot->target = target;
                slot->patch = patch;
            }
            /* Suppress the post-op `mov $i+3, %r13d` — the bytes after
             * this jmp are unreachable until a backward branch loops
             * back here. */
            skip_post_op_advance = 1;
            i += 3;
        } else if (op == OP_JUMP_IF_FALSE || op == OP_JUMP_IF_TRUE ||
                   op == OP_JUMP_IF_FALSE_PEEK ||
                   op == OP_JUMP_IF_TRUE_PEEK) {
            /* Conditional jump. Fast path handles only immediate-num
             * TOS: bail on any other tag so the interpreter can apply
             * the full slot_truthy rules. Layout:
             *   load TOS -> %rax
             *   type-check (bail if not immediate-num)
             *   [non-PEEK only] dec %ecx          ; pop
             *   btr $63, %rax                     ; clear sign bit
             *   test %rax, %rax                   ; ZF=1 iff ±0.0
             *   jne/je skip_taken                 ; falsy/truthy → skip
             *   mov $target, %r13d                ; advance writeback
             *   jmp <target or epilogue>          ; pending patch
             *  skip_taken:
             *
             * For JIF_*  (jump on falsy): take when ZF=1; skip when ZF=0 → jne
             * For JIT_*  (jump on truthy): take when ZF=0; skip when ZF=1 → je
             *
             * Type check fires before the pop, so the stack/IC state on
             * bail matches the interpreter's view at the start of the
             * op (r13d still holds the op's own bytecode offset). */
            if (!jit_reserve(&pending_table, 1) ||
                !jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            int is_peek = (op == OP_JUMP_IF_FALSE_PEEK ||
                           op == OP_JUMP_IF_TRUE_PEEK);
            int take_on_falsy = (op == OP_JUMP_IF_FALSE ||
                                 op == OP_JUMP_IF_FALSE_PEEK);
            uint16_t off = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            int target = i + 3 + (int)off;

            uint8_t *p_t;
            uint8_t *jif_num, *jif_decide;
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            /* #1637 bool fast path: every comparison now yields a bool,
             * so without this arm each compiled `if a < b` would bail.
             * ZF=1 iff the bool is false, the same falsy sense the
             * number arm computes. In both arms the pop (dec %ecx) comes
             * before the flag-setting test, so jne/je read the test. */
            w = emit_jump_unless_bool_rax(w, &jif_num);
            if (!is_peek) w = emit_dec_ecx(w);
            w = emit_test_1_al(w);
            w = emit_jmp_rel8(w, &jif_decide);
            {
                int ab8 = 0;
                patch_rel8_to(jif_num, w, &ab8);
                if (ab8) { goto finish_emission; }
            }
            w = emit_immediate_num_check_rax(w, &p_t);
            *jit_bail_slot(&bail_table, &bail_patches) = p_t;
            if (!is_peek) w = emit_dec_ecx(w);
            w = emit_btr_63_rax(w);
            w = emit_test_rax_rax(w);
            {
                int ab8 = 0;
                patch_rel8_to(jif_decide, w, &ab8);
                if (ab8) { goto finish_emission; }
            }

            uint8_t *skip_patch;
            if (take_on_falsy) {
                /* Take when ZF=1; skip taken-arm when ZF=0. */
                w = emit_jne_rel32(w, &skip_patch);
            } else {
                /* Take when ZF=0; skip taken-arm when ZF=1. */
                w = emit_je_rel32(w, &skip_patch);
            }
            /* Taken arm. Same entry-relative encoding as OP_JUMP above. */
            w = emit_mov_imm32_r13d(w, (uint32_t)(target - entry_offset));
            uint8_t *jump_patch;
            w = emit_jmp_rel32(w, &jump_patch);
            { JitPendingPatch *slot = jit_pending_slot(&pending_table, &pending);
                slot->target = target;
                slot->patch = jump_patch;
            }
            /* skip_taken: */
            patch_rel32(skip_patch, w);
            i += 3;
        } else if (op == OP_ITER_NEXT) {
            /* Stage 4q-a: ITER_NEXT via helper call.
             *
             * Layout:
             *   mov %ecx -> g_vm.sp     ; sync our sp cache so helper sees it
             *   push %rcx                ; align (body at 8-mod-16 -> 0-mod-16)
             *   movabs &jit_helper_iter_next, %rax
             *   call %rax                ; eax = 0 (pushed), 1 (done), 2 (error)
             *   pop %rcx                 ; (junk, will be reloaded)
             *   mov g_vm.sp -> %ecx      ; reload — helper may have pushed
             *   cmp $2, %eax
             *   je <epilogue>            ; with post-op advance, CHECK_ERROR next
             *   test %eax, %eax
             *   jz skip_taken            ; fall-through when not exhausted
             *   mov $(exit_target - entry_offset), %r13d
             *   jmp <pending patch>      ; resolved later (native or epilogue)
             *  skip_taken:
             *
             * Same pending-patch bookkeeping as OP_JUMP_IF_FALSE. */
            if (!jit_reserve(&pending_table, 1) ||
                !jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            uint16_t off = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            int target = i + 3 + (int)off;

            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_iter_next);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_cmp_imm8_eax(w, 2);
            uint8_t *no_error_patch;
            w = emit_jne_rel32(w, &no_error_patch);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 3 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(no_error_patch, w);
            w = emit_cmp_imm8_eax(w, 0);

            uint8_t *skip_patch;
            /* Take when ZF=0 (exhausted, eax != 0); skip taken arm when
             * ZF=1 (continue, eax == 0). */
            w = emit_je_rel32(w, &skip_patch);
            /* Taken arm: write target into r13d and jump. */
            w = emit_mov_imm32_r13d(w, (uint32_t)(target - entry_offset));
            uint8_t *jump_patch;
            w = emit_jmp_rel32(w, &jump_patch);
            { JitPendingPatch *slot = jit_pending_slot(&pending_table, &pending);
                slot->target = target;
                slot->patch = jump_patch;
            }
            /* skip_taken: */
            patch_rel32(skip_patch, w);
            i += 3;
        } else if (op == OP_INDEX_GET) {
            /* Stage 4q-c: INDEX_GET via helper call.
             *
             * Helper pops 2 slots, pushes 1 (net sp -1), reads sp from
             * g_vm.sp directly. Layout matches the ITER_NEXT call ABI:
             *
             *   mov %ecx -> g_vm.sp     ; sync sp cache
             *   push %rcx                ; align (body at 8-mod-16 -> 0-mod-16)
             *   movabs &jit_helper_index_get, %rax
             *   call %rax                ; eax = pending error status
             *   pop %rcx                 ; (junk, will be reloaded)
             *   mov g_vm.sp -> %ecx      ; reload — helper mutated sp
             *
             * A raised read has already completed this opcode's stack
             * effect. Exit at i+1, preserving its current line and live
             * frame for CHECK_ERROR instead of executing another opcode. */
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_index_get);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_cmp_imm8_eax(w, 0);
            uint8_t *ok_patch;
            w = emit_je_rel32(w, &ok_patch);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 1 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_patch, w);
            i += 1;
        } else if (op == OP_INDEX_SET) {
            /* Stage 5a: inline buffer-write fast path; helper on any
             * guard failure. Mirrors CASE(INDEX_SET)'s buffer arm:
             *
             *   val = stack[sp-1], idx = stack[sp-2], tgt = stack[sp-3]
             *   guards: idx imm-num, tgt heap ptr, tgt->type == VAL_BUFFER,
             *           idx integral ((double)(int)d == d, NaN via PF),
             *           0 <= i < count (one unsigned compare),
             *           val imm-num and finite
             *   commit: data[i] = val; stack[sp-3] = val;
             *           sp -= 2; slot_decref(tgt)   [idx/val imm: no-op]
             *
             * Guards all precede mutation, so the slow path re-executes
             * the op via jit_helper_index_set (full semantics including
             * runtime_error). Register plan: %rdx idx slot → scratch,
             * %rdi tgt Value*, %r8d index int, %rax val slot, %rsi
             * tag-check scratch then buffer base. */
            if (!jit_reserve(&bail_table, 1)) {
                goto finish_emission;
            }
            uint8_t *slow_p[8];
            int slow_n = 0;
            /* idx slot → %rdx; must be an immediate num. */
            w = emit_load_stack_to_rdx(w, g_layout.off_stack - 16);
            w = emit_immediate_num_check_rdx(w, &slow_p[slow_n]); slow_n++;
            /* tgt slot → %rdi; tag must be TAG_HEAP (0xFFFB). */
            w = emit_load_stack_to_rdi(w, g_layout.off_stack - 24);
            w = emit_mov_rdi_rsi(w);
            w = emit_shr_48_rsi(w);
            w = emit_cmp_imm32_esi(w, 0xFFFB);
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            /* Mask payload → Value*, then type check. */
            w = emit_shl_16_rdi(w);
            w = emit_shr_16_rdi(w);
            w = emit_cmpl_imm32_disp32_rdi(w, (int32_t)offsetof(Value, type),
                                           (uint32_t)VAL_BUFFER);
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            /* Integrality: %r8d = (int)idx; (double)%r8d == idx?
             * cvttsd2si saturates NaN/huge to INT_MIN, which either
             * compares unordered (PF, NaN) or unequal — both → helper,
             * which raises the "index must be an integer" error. An
             * exact INT_MIN index passes here and fails bounds below. */
            w = emit_movq_rdx_xmm0(w);
            w = emit_cvttsd2si_xmm0_r8d(w);
            w = emit_cvtsi2sd_r8d_xmm1(w);
            w = emit_ucomisd_xmm0_xmm1(w);
            w = emit_jp_rel32(w, &slow_p[slow_n]); slow_n++;
            w = emit_jne_rel32(w, &slow_p[slow_n]); slow_n++;
            /* Bounds: one unsigned compare covers i < 0 and i >= count. */
            w = emit_cmp_disp32_rdi_r8d(w, (int32_t)offsetof(Value, data.buffer.count));
            w = emit_jae_rel32(w, &slow_p[slow_n]); slow_n++;
            /* val slot → %rax; must be an immediate num. */
            w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
            w = emit_immediate_num_check_rax(w, &slow_p[slow_n]); slow_n++;
            /* val must be finite: the helper refuses inf and NaN (#2528). */
            w = emit_mov_rax_rsi(w);
            w = emit_exponent_rsi(w);
            w = emit_cmp_imm32_esi(w, 0x7FF);
            w = emit_je_rel32(w, &slow_p[slow_n]); slow_n++;
            /* Commit: data[i] = val — the raw double, matching the
             * interpreter and buf_set. (This used to round-trip through
             * cvttsd2si/cvtsi2sd, silently truncating fractional stores
             * to ints while buf_set kept them; both interpreter arms
             * carried the same (int) cast. Fixed together.) */
            w = emit_movq_rax_xmm0(w);
            w = emit_mov_disp32_rdi_to_rsi(w, (int32_t)offsetof(Value, data.buffer.data));
            w = emit_movsd_xmm0_to_rsi_r8_8(w);
            /* Stack: val replaces tgt's slot, sp -= 2 (val stays TOS). */
            w = emit_store_rax_at_disp_stack(w, g_layout.off_stack - 24);
            w = emit_sub_imm8_ecx(w, 2);
            /* slot_decref(tgt): idx and val are immediates (no-ops);
             * tgt is a proven heap pointer — refcounted decrement with
             * free_value at zero, matching the interpreter. */
            int ixs_bail = 0;
            w = emit_decref_value_rdi(w, &ixs_bail);
            if (ixs_bail) {
                goto finish_emission;
            }
            uint8_t *done_p;
            w = emit_jmp_rel32(w, &done_p);
            /* Slow path: Stage 4v helper call — same ABI as INDEX_GET
             * (sync sp, aligned call, reload sp), then tests its error status. */
            for (int k = 0; k < slow_n; k++) patch_rel32(slow_p[k], w);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_status_index_set);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_cmp_imm8_eax(w, 0);
            uint8_t *ok_patch;
            w = emit_je_rel32(w, &ok_patch);
            w = emit_mov_imm32_r13d(w, (uint32_t)(i + 1 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(ok_patch, w);
            patch_rel32(done_p, w);
            i += 1;
        } else if (op == OP_LOOP_STALL_NAMED || op == OP_LOOP_CAP_NAMED) {
            /* Stage 4w: LOOP_STALL_CHECK / LOOP_CAP_CHECK via helper —
             * ITER_NEXT call shape: sync sp, aligned call, reload sp, test
             * eax, conditional jump to the exit target via pending patch.
             * The helper is chosen by opcode (the compiler's classification),
             * so JIT and interpreter agree by construction. */
            if (!jit_reserve(&pending_table, 1)) {
                goto finish_emission;
            }
            uint16_t off = (uint16_t)(chunk->code[i + 1] |
                                      ((uint16_t)chunk->code[i + 2] << 8));
            uint16_t counter_idx = (uint16_t)(chunk->code[i + 3] |
                                              ((uint16_t)chunk->code[i + 4] << 8));
            int target = i + 5 + (int)off;
            void *loop_helper = (op == OP_LOOP_STALL_NAMED)
                                    ? (void *)&jit_helper_loop_stall_check
                                    : (void *)&jit_helper_loop_cap_check;

            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            w = emit_mov_imm32_edi(w, counter_idx);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)loop_helper);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_test_rax_rax(w);

            uint8_t *skip_patch;
            /* Take when ZF=0 (exit, eax != 0); skip when ZF=1. */
            w = emit_je_rel32(w, &skip_patch);
            w = emit_mov_imm32_r13d(w, (uint32_t)(target - entry_offset));
            uint8_t *jump_patch;
            w = emit_jmp_rel32(w, &jump_patch);
            { JitPendingPatch *slot = jit_pending_slot(&pending_table, &pending);
                slot->target = target;
                slot->patch = jump_patch;
            }
            patch_rel32(skip_patch, w);
            i += 5;
        } else if (op == OP_LOOP_ENTER_NAMED) {
            /* Sync the VM stack around the ABI call, like the loop-check
             * helpers.  The helper itself leaves the operand stack alone. */
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            uint16_t counter_idx = (uint16_t)(chunk->code[i + 1] |
                                              ((uint16_t)chunk->code[i + 2] << 8));
            w = emit_mov_imm32_edi(w, counter_idx);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_loop_enter);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            i += 3;
        } else if (op == OP_LOOP_EXIT_NAMED) {
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            uint16_t counter_depth = (uint16_t)(chunk->code[i + 1] |
                                                ((uint16_t)chunk->code[i + 2] << 8));
            w = emit_mov_imm32_edi(w, counter_depth);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_loop_exit);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            i += 3;
        } else if (op == OP_CALL) {
            /* Stage 4r/5f: OP_CALL via helper. The helper now also runs
             * compiled VAL_FN callees natively (frame push + callee
             * thunk invocation inside the helper) — return-code triage:
             *
             *   mov $op_start - entry_offset, %r13d   ; pre-set bail advance
             *   mov %ecx -> g_vm.sp                    ; sync sp cache
             *   mov %r14, %rdi                         ; caller chunk
             *   mov $argc, %esi
             *   mov $op_start+3, %edx                  ; absolute resume offset
             *   push %rcx                              ; align 8 -> 0 mod 16
             *   movabs &jit_helper_call, %rax
             *   call %rax
             *   pop %rcx                               ; (junk, reloaded)
             *   mov g_vm.sp -> %ecx                    ; reload
             *   test %eax, %eax ; je .continue         ; 0 → call done
             *   cmp $2, %eax    ; jne -> epilogue      ; 1 → re-execute CALL
             *   mov $-2, %r13d  ; jmp -> epilogue      ; 2 → deep bail:
             *                                          ;     frames already
             *                                          ;     consistent
             *  .continue:
             *
             * On eax==0 the loop-tail post-op writeback overwrites
             * %r13d with op_start+3 so a later exit resumes past the
             * CALL. On eax==1 the pre-set %r13d carries the interpreter
             * back to OP_CALL itself (helper touched nothing). On
             * eax==2 the -2 sentinel makes vm_run resync frame/ip/chunk
             * from g_vm (jit_helper_call fixed every ip already).
             *
             * r13 is callee-saved in SysV, so the pre-set survives the
             * helper call. */
            if (!jit_reserve(&bail_table, 3)) {
                goto finish_emission;
            }
            uint16_t argc = (uint16_t)(chunk->code[i + 1] |
                                       ((uint16_t)chunk->code[i + 2] << 8));
            w = emit_mov_imm32_r13d(w, (uint32_t)(op_start - entry_offset));
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_mov_r14_rdi(w);
            w = emit_mov_imm32_esi(w, (uint32_t)argc);
            w = emit_mov_imm32_edx(w, (uint32_t)(op_start + 3));
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_call);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            w = emit_test_rax_rax(w);
            uint8_t *cont_p;
            w = emit_je_rel32(w, &cont_p);
            w = emit_cmp_imm8_eax(w, 2);
            uint8_t *plain_p;
            w = emit_jne_rel32(w, &plain_p);
            *jit_bail_slot(&bail_table, &bail_patches) = plain_p;
            w = emit_mov_imm32_r13d(w, (uint32_t)-2);
            uint8_t *deep_p;
            w = emit_jmp_rel32(w, &deep_p);
            *jit_bail_slot(&bail_table, &bail_patches) = deep_p;
            patch_rel32(cont_p, w);
            /* #2540: a builtin that raised answers 0 like any completed call.
             * Leave past the CALL; CHECK_ERROR sees the latch. */
            w = emit_mov_disp32_rbx_to_rax(w, g_layout.off_vm_owner);
            w = emit_cmpl_imm32_disp32_rax(w, (int32_t)offsetof(EigsThread, has_error), 0);
            uint8_t *clean_p;
            w = emit_je_rel32(w, &clean_p);
            w = emit_mov_imm32_r13d(w, (uint32_t)(op_start + 3 - entry_offset));
            w = emit_jmp_rel32(w, jit_bail_slot(&bail_table, &bail_patches));
            patch_rel32(clean_p, w);
            i += 3;
        } else if (op == OP_RETURN) {
            /* Stage 4s: OP_RETURN via helper.
             *
             *   mov $-1, %r13d                      ; sentinel for vm_run
             *   mov %ecx -> g_vm.sp                 ; sync sp cache
             *   push %rcx                           ; 16-byte align
             *   movabs &jit_helper_return, %rax
             *   call %rax                           ; void, always OK
             *   pop %rcx
             *   mov g_vm.sp -> %ecx                 ; reload (helper pushed)
             *
             * skip_post_op_advance suppresses the loop-tail writeback
             * so the -1 sentinel survives to the epilogue. The scanner
             * already broke out of the loop after OP_RETURN, so there
             * are no following ops in this thunk anyway — but the
             * suppression is the load-bearing thing: without it, the
             * post-op writeback would overwrite %r13d with `i -
             * entry_offset` and the sentinel would be lost.
             *
             * No jne_bail: the helper is void and always succeeds.
             * Control falls through to the epilogue naturally (since
             * the scanner broke at OP_RETURN, the for-loop exits and
             * the epilogue is the next thing the writer emits). */
            w = emit_mov_imm32_r13d(w, (uint32_t)-1);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_return);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            skip_post_op_advance = 1;
            i += 1;
        } else if (op == OP_RETURN_NULL) {
            /* Stage 4t: OP_RETURN_NULL — same call sequence as OP_RETURN
             * but routes to the null-pushing helper. The -1 sentinel
             * still lands in chunk->jit_advance and vm_run's post-thunk
             * code does the same frame/ip resync (or top-level return
             * via slot_null → make_null). */
            w = emit_mov_imm32_r13d(w, (uint32_t)-1);
            w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&jit_helper_return_null);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_ecx(w, g_layout.off_sp);
            skip_post_op_advance = 1;
            i += 1;
        } else if (op == OP_POP) {
            if (last_imm) {
                /* Peephole: prior op pushed an immediate, whose slot_decref
                 * is a no-op. Just dec the cached sp. */
                w = emit_dec_ecx(w);
            } else {
                /* Non-immediate TOS — slot may hold a heap/tracked Value
                 * whose refcount must be decremented (and freed at zero).
                 *
                 * Sequence:
                 *   mov  stack[sp-1], %rax
                 *   mov  %rax, %rsi          ; conditional_decref reads %rsi
                 *   dec  %ecx                ; pop (sp-- in cache)
                 *   emit_conditional_decref_rsi
                 *
                 * The decref helper does its own %rcx preservation
                 * around the free_value call, so the %ecx-cache survives
                 * the call without further setup. */
                w = emit_load_stack_to_rax(w, g_layout.off_stack - 8);
                w = emit_mov_rax_rsi(w);
                w = emit_dec_ecx(w);
                int bail = 0;
                /* with_hook: a popped TOS can be any type (#728). */
                w = emit_conditional_decref_rsi_hook(w, &bail, 1);
                if (bail) {
                    goto finish_emission;
                }
            }
            i += 1;
        } else if (op == OP_BINARY_LINE_END) {
            w = emit_mov_disp32_rbx_to_eax(w, g_layout.off_binary_prev_line);
            w = emit_mov_eax_to_disp32_rbx(w, g_layout.off_current_line);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&trace_current_line_addr);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_mov_disp32_rbx_to_edx(w, g_layout.off_binary_prev_trace_line);
            *w++ = 0x89; *w++ = 0x10; /* mov %edx,(%rax) */
            /* The interpreter records the restored line too. Without this
             * hook native execution loses the scope-exit L event and can
             * incorrectly deduplicate the next stamp. */
            uint8_t *no_tape;
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&g_trace_enabled_storage);
            w = emit_cmpl_0_mem_rax(w);
            w = emit_je_rel32(w, &no_tape);
            w = emit_mov_disp32_rbx_to_eax(w, g_layout.off_current_line);
            *w++ = 0x89; *w++ = 0xC7; /* mov %eax,%edi */
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&trace_line);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            patch_rel32(no_tape, w);
            i += 1;
        } else { /* OP_LINE / OP_BINARY_LINE */
            if (op == OP_BINARY_LINE) {
                w = emit_mov_disp32_rbx_to_eax(w, g_layout.off_current_line);
                w = emit_mov_eax_to_disp32_rbx(w, g_layout.off_binary_prev_line);
                w = emit_push_rcx(w);
                w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&trace_current_line_addr);
                w = emit_call_rax(w);
                w = emit_pop_rcx(w);
                *w++ = 0x8B; *w++ = 0x00; /* mov (%rax),%eax */
                w = emit_mov_eax_to_disp32_rbx(w, g_layout.off_binary_prev_trace_line);
            }
            /* #630: 32-bit operand. */
            uint32_t line = (uint32_t)chunk->code[i + 1] |
                            ((uint32_t)chunk->code[i + 2] << 8) |
                            ((uint32_t)chunk->code[i + 3] << 16) |
                            ((uint32_t)chunk->code[i + 4] << 24);
            w = emit_movl_imm_at_disp32_rbx(w, g_layout.off_current_line,
                                            (int32_t)line);
            /* Also stamp g_trace_current_line (the line prev_record_assign
             * writes into the history tape), mirroring the interpreter's
             * CASE(LINE). Resolve its per-attached-thread address when the
             * thunk RUNS, not while it is compiled: chunks and their native
             * code can be shared by serialized evals on another attached
             * thread. %ecx is the cached VM sp and must survive the ABI call;
             * trace_current_line_addr returns the destination in %rax. */
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w,
                (uint64_t)(uintptr_t)&trace_current_line_addr);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            w = emit_movl_imm_at_rax(w, (int32_t)line);
            /* Mirror CASE(LINE)'s tape hook.  On x86 the plain load supplies
             * the acquire semantics used by g_trace_enabled; trace_line owns
             * deduplication and tape locking.  %ecx is the cached VM sp and
             * must survive the ABI call. */
            uint8_t *no_tape;
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&g_trace_enabled_storage);
            w = emit_cmpl_0_mem_rax(w);
            w = emit_je_rel32(w, &no_tape);
            w = emit_mov_imm32_edi(w, line);
            w = emit_push_rcx(w);
            w = emit_movabs_rax(w, (uint64_t)(uintptr_t)&trace_line);
            w = emit_call_rax(w);
            w = emit_pop_rcx(w);
            patch_rel32(no_tape, w);
            i += 1 + opcode_operand_bytes(op);
        }
        /* Update last_imm in lockstep with the scanner's last_push_immediate.
         * Consumed by OP_POP to decide between the `dec %ecx` peephole and
         * the load+conditional_decref path. Any new op added to the scanner
         * must also be handled here. */
        switch (op) {
        case OP_NULL: case OP_NUM_ZERO: case OP_NUM_ONE:
        case OP_TRUE: case OP_FALSE:
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD:
        case OP_EQ: case OP_NE: case OP_LT: case OP_GT: case OP_LE: case OP_GE:
        case OP_BAND: case OP_BOR: case OP_BXOR: case OP_SHL: case OP_SHR:
        case OP_NEG: case OP_NOT: case OP_BNOT:
            last_imm = 1; break;
        case OP_CONST: {
            uint16_t idx = (uint16_t)(chunk->code[op_start + 1] |
                                      ((uint16_t)chunk->code[op_start + 2] << 8));
            Value *v = chunk->constants[idx];
            last_imm = (v && v->type == VAL_FLOAT);
            break;
        }
        case OP_LINE: case OP_BINARY_LINE: case OP_BINARY_LINE_END:
        case OP_JUMP_IF_FALSE_PEEK: case OP_JUMP_IF_TRUE_PEEK:
            /* Pass-through. LINE touches no stack; the PEEK ops read the
             * condition but leave the operand on the stack (they don't push),
             * so last_imm must retain whatever the value-producing op set.
             * Forcing last_imm=1 here made the `and`/`or` fall-through OP_POP
             * take the `dec %ecx` peephole and skip slot_decref on a HEAP
             * left-operand (e.g. `node and node.next`) — one leaked ref per
             * truthy iteration once OSR-compiled. */
            break;
        default:
            last_imm = 0; break;
        }
        /* Update the advance tracker: if the next op bails, the caller
         * will resume at bytecode offset `i` (just past the op we just
         * emitted). Unconditional jumps already wrote r13d=target and
         * the bytes after them are unreachable until a backward branch
         * loops back — emitting another writeback would either be dead
         * code or worse, clobber the target-correct advance value. */
        if (has_bail_op && !skip_post_op_advance) {
            w = emit_mov_imm32_r13d(w, (uint32_t)(i - entry_offset));
        }
    }

    /* Common epilogue. All bail jumps land here. Order:
     *   1. (has_bail_op) write %r13d → chunk->jit_advance via %r14.
     *   2. write %ecx → g_vm.sp.
     *   3. (has_bail_op) pop %r14, %r13.
     *   4. pop %r12, %rbx, ret. */
    uint8_t *epilogue_start = w;
    if (has_bail_op) {
        /* For the from-zero thunk this writes chunk->jit_advance; for the
         * OSR thunk it writes chunk->jit_osr_advance. Caller passes the
         * correct offset via advance_field_offset. */
        w = emit_mov_r13d_to_disp32_r14(w, (int32_t)advance_field_offset);
    }
    w = emit_mov_ecx_to_disp32_rbx(w, g_layout.off_sp);
    if (needs_frame_cache) {
        w = emit_pop_r15(w);
        w = emit_pop_r15(w);
    }
    if (has_bail_op) {
        w = emit_pop_r14(w);
        w = emit_pop_r13(w);
    }
    w = emit_u8(w, 0x41); w = emit_u8(w, 0x5C);                 /* pop %r12 */
    w = emit_u8(w, 0x5B);                                       /* pop %rbx */
    w = emit_u8(w, 0xC3);                                       /* ret */

    /* Resolve all bail rel32 jumps to the common epilogue. */
    for (int j = 0; j < bail_table.count; j++) {
        patch_rel32(jit_bail_at(&bail_patches, j), epilogue_start);
    }

    /* Resolve intra-prefix jump patches. Targets inside the compiled
     * prefix patch to native code; out-of-prefix targets patch to the
     * epilogue so the runtime resumes via jit_advance = target. */
    for (int j = 0; j < pending_table.count; j++) {
        JitPendingPatch entry = jit_pending_at(&pending, j);
        int t = entry.target;
        uint8_t *target_native;
        if (t >= 0 && t < prefix && byte_to_native &&
            byte_to_native[t] >= 0) {
            target_native = code + byte_to_native[t];
        } else {
            target_native = epilogue_start;
        }
        patch_rel32(entry.patch, target_native);
    }

    publish = 1;
finish_emission:
    free(byte_to_native);
    if (!jit_finish_reservation(g_jit_cache, code, size, (size_t)(w - code), publish)) {
        *out_state = 1;
        *out_code = NULL;
        return;
    }
    *out_state = 2;
    *out_code = code;
    /* Default advance — number of bytes to advance frame->ip from its
     * entry position (entry_offset) if the thunk runs to completion
     * without writing r13d. For entry_offset == 0 this is just `prefix`. */
    *out_advance = prefix - entry_offset;
    g_jit_compiled_chunks++;
    g_jit_compiled_count++;
    if (eigs_env_flag("EIGS_JIT_DEBUG")) {
        fprintf(stderr, "[jit] compiled %s: entry=%d prefix=%d bytes (",
                chunk->name ? chunk->name : "?", entry_offset, prefix);
        for (int j = entry_offset; j < prefix; j++)
            fprintf(stderr, " %02x", chunk->code[j]);
        fprintf(stderr, " ) -> %zu bytes native\n", (size_t)(w - code));
        if (eigs_env_flag("EIGS_JIT_DUMP_NATIVE")) {
            fprintf(stderr, "[jit] native:");
            for (size_t j = 0; j < (size_t)(w - code); j++) {
                if (j % 16 == 0) fprintf(stderr, "\n  ");
                fprintf(stderr, " %02x", code[j]);
            }
            fprintf(stderr, "\n");
        }
    }
#endif
}

/* Public from-zero entry: gating + delegation to the compile helper.
 * Writes results into chunk->jit_{state,code,advance,stop_op}; the
 * native thunk's r13d epilogue stores its advance writeback at
 * offsetof(EigsChunk, jit_advance). */
void jit_try_compile_chunk(struct EigsChunk *chunk) {
    if (!chunk) return;
    if (chunk->jit_state != 0) return;
    /* #296: never JIT-compile while multithreaded. The native code is emitted
     * into the COMPILING thread's per-thread JIT arena (freed by
     * jit_thread_destroy at detach), but chunk->jit_code is a single pointer on
     * the SHARED chunk. A worker that compiles a hot shared chunk and then exits
     * leaves chunk->jit_code dangling into munmap'd memory; the next caller
     * jumps into it → SEGV. Leave jit_state at 0 so compilation resumes once the
     * program is single-threaded again. (Code main compiled before/after the MT
     * window lives in main's arena, alive until exit, and is MEMORY-safe to run
     * from a worker — but running it is gated off too, see #728: every thunk
     * epilogue writes the shared chunk->jit_advance, and the in-thunk name
     * helpers fill the shared env_ic/const_hashes caches ungated. vm_run's
     * invocation sites and jit_helper_call check g_vm_multithreaded, matching
     * the OSR gate.) */
    if (g_vm_multithreaded) return;
#if defined(EIGENSCRIPT_JIT_FORCE_OFF) && EIGENSCRIPT_JIT_FORCE_OFF
    /* Build-time JIT disable. macos-x86_64 binaries ship with this set
     * — JIT thunks SIGSEGV on first entry under macOS 15's hardened
     * runtime even with MAP_JIT (see CHANGELOG [0.14.2]). Interpreter
     * fallback is correct and ~3-5× slower; revisit when the runtime
     * issue is diagnosed. */
    chunk->jit_state = 1;
    chunk->jit_code = NULL;
    return;
#endif
    /* EIGS_JIT_OFF: hard-disable native compilation. Useful for bisecting
     * suspected JIT bugs against the interpreter. */
    if (eigs_env_flag("EIGS_JIT_OFF")) {
        chunk->jit_state = 1;
        chunk->jit_code = NULL;
        return;
    }
    jit_register_chunk(chunk);
    if (chunk->exec_count   < (uint64_t)g_entry_threshold &&
        chunk->back_edge_count < (uint32_t)g_iter_threshold) return;
    jit_compile_to_thunk(chunk, 0,
                         (int)offsetof(struct EigsChunk, jit_advance),
                         &chunk->jit_state, &chunk->jit_code,
                         &chunk->jit_advance, &chunk->jit_stop_op);
}

/* Public OSR entry: caller has already decided (via back-edge hotness
 * accounting or similar) that this chunk should get a native thunk
 * starting at `entry_offset`. We skip the exec_count/back_edge gating
 * here — the caller's gate is what's load-bearing. We do honor a
 * dedicated EIGS_JIT_OSR_OFF for bisection, plus the global JIT_OFF.
 * Writes results into chunk->jit_osr_*. */
void jit_try_compile_chunk_osr(struct EigsChunk *chunk, int entry_offset,
                               int slot) {
    if (!chunk) return;
    if (slot < 0 || slot >= JIT_OSR_SLOTS) return;
    if (chunk->jit_osr[slot].state != 0) return;
    if (g_vm_multithreaded) return;   /* #296: see jit_try_compile_chunk */
    /* Record the offset whatever the outcome — a state-1 slot must
     * remember WHICH loop header failed so vm_run's scan doesn't burn
     * another slot (or retry-storm) on the same offset. */
    chunk->jit_osr[slot].entry_offset = entry_offset;
    if (entry_offset < 0 || entry_offset >= chunk->code_len) {
        chunk->jit_osr[slot].state = 1;
        chunk->jit_osr[slot].code = NULL;
        return;
    }
#if defined(EIGENSCRIPT_JIT_FORCE_OFF) && EIGENSCRIPT_JIT_FORCE_OFF
    chunk->jit_osr[slot].state = 1;
    chunk->jit_osr[slot].code = NULL;
    return;
#endif
    if (eigs_env_flag("EIGS_JIT_OFF") || eigs_env_flag("EIGS_JIT_OSR_OFF")) {
        chunk->jit_osr[slot].state = 1;
        chunk->jit_osr[slot].code = NULL;
        return;
    }
    jit_register_chunk(chunk);
    jit_compile_to_thunk(chunk, entry_offset,
                         (int)(offsetof(struct EigsChunk, jit_osr[0].advance) +
                               (size_t)slot * sizeof(chunk->jit_osr[0])),
                         &chunk->jit_osr[slot].state,
                         &chunk->jit_osr[slot].code,
                         &chunk->jit_osr[slot].advance,
                         &chunk->jit_osr[slot].stop_op);
}
