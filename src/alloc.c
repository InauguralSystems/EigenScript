/*
 * EigenScript allocation helpers.
 */

#include "eigenscript.h"
#include "vm.h"     /* struct VM frame_count: heap_native_can_raise */
#include <inttypes.h>

/* The public header routes runtime frees through the measurement hook.  Keep
 * that macro active: in the generated amalgamation it must also cover source
 * files emitted after this one.  The two allocator-internal libc releases use
 * (free)(p), which deliberately avoids expansion of the function-like macro. */

#if defined(EIGS_POISON) && defined(__GLIBC__)
#include <malloc.h>   /* malloc_usable_size, for xrealloc tail poisoning */
#endif

static void x_oom(size_t size) {
    fprintf(stderr, "eigenscript: out of memory (requested %zu bytes)\n", size);
    /* The stats table may be growing under its mutex. Running atexit
     * handlers here can re-enter the allocator or deadlock on that lock. */
#if EIGENSCRIPT_FREESTANDING
    exit(71);
#else
    fflush(stderr);
    _Exit(71);
#endif
}

/* Statistics and the optional soft limit share requested-byte accounting.
 * The normal allocator path pays one predictable branch.
 * A private open-addressed table records requested sizes without changing the
 * layout of allocations (important while the model is still being measured).
 * Table storage itself uses libc calloc/free and is therefore explicitly not
 * included in the reported numbers. */
typedef struct {
    void *ptr;
    size_t size;
} AllocStatSlot;

static pthread_once_t g_alloc_stats_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_alloc_stats_lock = PTHREAD_MUTEX_INITIALIZER;
/* -1 until pthread_once reads the environment, then 0/1.  The overwhelmingly
 * common disabled path is one relaxed load and branch, not a pthread_once call
 * at every allocation and release. */
int eigs_alloc_stats_enabled = -1;
static AllocStatSlot *g_alloc_stats_tab;
static size_t g_alloc_stats_cap;
static size_t g_alloc_stats_count;
/* Includes tombstones.  Growing on occupied slots, rather than only live
 * entries, guarantees every unsuccessful probe eventually reaches NULL. */
static size_t g_alloc_stats_occupied;
static uint64_t g_alloc_stats_cumulative;
static uint64_t g_alloc_stats_live;
static uint64_t heap_limit;
/* Native work (including collection) cannot unwind at an arbitrary
 * allocation. Bound even that transient storage before calling libc. */
#define HEAP_HARD_ROOM (8u * 1024 * 1024)
static uint64_t heap_reserved;
/* #3182: net tracked bytes allocated inside the source units that are
 * open now, summed over threads (eigs_heap_front_unit_begin). Read and
 * written under g_alloc_stats_lock with live bytes. */
static int64_t heap_front_bytes;
/* Likewise for in-flight reservations (heap_reserved) of open units. */
static int64_t heap_front_reserved;
static uint64_t heap_traffic;
static uint64_t last_collection;
static int64_t heap_scans;

static uint64_t g_alloc_stats_peak;
static char g_alloc_stats_tombstone;
#define ALLOC_STATS_TOMB ((void *)&g_alloc_stats_tombstone)

static size_t alloc_stats_hash(void *ptr) {
    uintptr_t x = (uintptr_t)ptr;
    x >>= 3;
    x ^= x >> 17;
    x *= UINT64_C(0x9e3779b97f4a7c15);
    return (size_t)x;
}

static void alloc_stats_report(void) {
    pthread_mutex_lock(&g_alloc_stats_lock);
    fprintf(stderr,
            "eigs-alloc-stats: cumulative=%" PRIu64 " live=%" PRIu64
            " peak=%" PRIu64 " tracked=%zu\n",
            g_alloc_stats_cumulative, g_alloc_stats_live,
            g_alloc_stats_peak, g_alloc_stats_count);
    pthread_mutex_unlock(&g_alloc_stats_lock);
}

static void alloc_stats_init(void) {
    const char *v = getenv("EIGS_ALLOC_STATS");
    int enabled = v && *v && strcmp(v, "0") != 0;
    const char *limit = getenv("EIGS_MAX_HEAP");
    for (const char *p = limit; p && *p; ++p) {
        if (*p < '0' || *p > '9' ||
            heap_limit > (UINT64_MAX - EIGS_NARROW(unsigned, *p - '0')) / 10) {
            fprintf(stderr, "EIGS_MAX_HEAP requires a decimal byte count\n");
            exit(2);
        }
        heap_limit = heap_limit * 10 + EIGS_NARROW(unsigned, *p - '0');
    }
    if (enabled || heap_limit) {
        g_alloc_stats_cap = 4096;
        g_alloc_stats_tab = calloc(g_alloc_stats_cap, sizeof(*g_alloc_stats_tab));
        if (!g_alloc_stats_tab) x_oom(g_alloc_stats_cap * sizeof(*g_alloc_stats_tab));
        if (enabled) atexit(alloc_stats_report);
        enabled = 1;
    }
    __atomic_store_n(&eigs_alloc_stats_enabled, enabled, __ATOMIC_RELEASE);
}

/* Initialization publishes the immutable limit with the stats flag.
 * No allocation or error reporting while holding the accounting lock. */
/* With use_room, a thread in recovery measures against its room instead of
 * the limit: a handler's own growth request within the room is allowed
 * like the small allocations around it (#3070). */
int eigs_heap_exceeds_ex(size_t growth, int use_room) {
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!heap_limit) return 0;
    uint64_t ceiling = heap_limit;
    if (use_room && eigs_current && eigs_current->heap_recovery > ceiling)
        ceiling = eigs_current->heap_recovery;
    pthread_mutex_lock(&g_alloc_stats_lock);
    int exceeded = growth > ceiling || g_alloc_stats_live > ceiling - growth;
    pthread_mutex_unlock(&g_alloc_stats_lock);
    return exceeded;
}

/* A new try starts at the ordinary cap. Consecutive raises while
 * unwinding through enclosing handlers get successive slices of the
 * same process allowance. Never use the live watermark as a new base. */
void eigs_heap_arm_recovery(void) {
    if (!heap_limit || !eigs_current) return;
    uint64_t base = eigs_current->heap_recovery;
    /* The dispatch that first reports a crossing may already be above
     * the limit. Leave one slice for that overshoot and one for cleanup. */
    if (!base) base = heap_limit > UINT64_MAX - EIGS_HEAP_RECOVERY_ROOM
        ? UINT64_MAX : heap_limit + EIGS_HEAP_RECOVERY_ROOM;
    if (base - heap_limit >= EIGS_HEAP_MAX_RECOVERY) return;
    eigs_current->heap_recovery = base > UINT64_MAX - EIGS_HEAP_RECOVERY_ROOM
        ? UINT64_MAX : base + EIGS_HEAP_RECOVERY_ROOM;
}

/* #3182: concurrent workers each compile under the shared stop level
 * (limit + 4 MiB), so the process total can stay several MiB above the
 * limit until their units finish. Measured against that total, a thread
 * that is not compiling was raised for storage it never made, and its
 * handler raised again (its room is only 128 KiB) outside the try.
 * Each open unit counts the net bytes its thread allocates inside it.
 * Every other thread measures live bytes minus those, so its own growth
 * is still raised at its ceiling. The units' storage keeps its own
 * bound, the front-end stop level. */
void eigs_heap_front_unit_begin(void) {
    if (!eigs_current || eigs_current->heap_front_unit) return;
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!heap_limit) return;
    pthread_mutex_lock(&g_alloc_stats_lock);
    eigs_current->heap_unit_bytes = 0;
    eigs_current->heap_unit_reserved = 0;
    eigs_current->heap_front_unit = 1;
    pthread_mutex_unlock(&g_alloc_stats_lock);
}

/* Idempotent: an explicit end before the unit runs, then scope exit.
 * What the unit still holds (a tree that runs) is ordinary from here. */
void eigs_heap_front_unit_end(void) {
    if (!eigs_current || !eigs_current->heap_front_unit) return;
    pthread_mutex_lock(&g_alloc_stats_lock);
    heap_front_bytes -= eigs_current->heap_unit_bytes;
    heap_front_reserved -= eigs_current->heap_unit_reserved;
    eigs_current->heap_unit_bytes = 0;
    eigs_current->heap_unit_reserved = 0;
    eigs_current->heap_front_unit = 0;
    pthread_mutex_unlock(&g_alloc_stats_lock);
}

/* Lock held. Live bytes less what other threads' open units hold. A
 * unit that frees storage made before it opened only lowers the sum,
 * which counts more against everyone (the safe direction). */
static uint64_t heap_live_own_locked(void) {
    int64_t front = heap_front_bytes;
    if (eigs_current && eigs_current->heap_front_unit)
        front -= eigs_current->heap_unit_bytes;
    uint64_t others = front > 0 ? (uint64_t)front : 0;
    return g_alloc_stats_live > others ? g_alloc_stats_live - others : 0;
}

/* Lock held. Reserved bytes less other threads' open units' share. */
static uint64_t heap_reserved_own_locked(void) {
    int64_t front = heap_front_reserved;
    if (eigs_current && eigs_current->heap_front_unit)
        front -= eigs_current->heap_unit_reserved;
    uint64_t others = front > 0 ? (uint64_t)front : 0;
    return heap_reserved > others ? heap_reserved - others : 0;
}

/* Lock held: this thread reserves (delta > 0) or settles (< 0). */
static inline void heap_reserved_note_locked(int64_t delta) {
    heap_reserved += (uint64_t)delta;
    if (eigs_current && eigs_current->heap_front_unit) {
        eigs_current->heap_unit_reserved += delta;
        heap_front_reserved += delta;
    }
}

/* Lock held: a tracked change of `delta` bytes by this thread. */
static inline void heap_unit_note_locked(int64_t delta) {
    if (heap_limit && eigs_current && eigs_current->heap_front_unit) {
        eigs_current->heap_unit_bytes += delta;
        heap_front_bytes += delta;
    }
}

/* eigs_heap_exceeds_ex(0, 1) for a crossing delivered at dispatch,
 * without other threads' open source units (heap_live_own_locked). One
 * lock reads them with live bytes, so a closed unit has already released
 * its storage. A single-threaded program is unchanged: its own unit is
 * never open at a dispatch. */
int eigs_heap_crossing_exceeds(void) {
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!heap_limit) return 0;
    uint64_t ceiling = heap_limit;
    if (eigs_current && eigs_current->heap_recovery > ceiling)
        ceiling = eigs_current->heap_recovery;
    pthread_mutex_lock(&g_alloc_stats_lock);
    int exceeded = heap_live_own_locked() > ceiling;
    pthread_mutex_unlock(&g_alloc_stats_lock);
    return exceeded;
}

/* A tape carries only the allowance above the cap. Never import an
 * absolute ceiling from a process with a different budget. */
int64_t eigs_heap_recovery_bytes(void) {
    uint64_t ceiling = eigs_current->heap_recovery;
    return ceiling ? EIGS_NARROW(int64_t, ceiling - heap_limit) : 0;
}

void eigs_heap_restore_recovery(uint64_t room) {
    if (!heap_limit || !room) eigs_current->heap_recovery = 0;
    else eigs_current->heap_recovery = heap_limit > UINT64_MAX - room
        ? UINT64_MAX : heap_limit + room;
}

/* Whether tracked live and reserved bytes are past the hard bound now. */
int eigs_heap_past_hard_bound(void) {
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!heap_limit) return 0;
    uint64_t hard = heap_limit > UINT64_MAX - HEAP_HARD_ROOM
        ? UINT64_MAX : heap_limit + HEAP_HARD_ROOM;
    pthread_mutex_lock(&g_alloc_stats_lock);
    /* #3182: without other threads' open source units, as heap_reserve. */
    int past = heap_live_own_locked() + heap_reserved_own_locked() > hard;
    pthread_mutex_unlock(&g_alloc_stats_lock);
    return past;
}

/* The hard bound (limit + 8 MiB) in bytes; SIZE_MAX when uncapped. */
size_t eigs_heap_hard_bound(void) {
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!heap_limit || heap_limit > SIZE_MAX - HEAP_HARD_ROOM) return SIZE_MAX;
    return (size_t)(heap_limit + HEAP_HARD_ROOM);
}

int eigs_heap_capped(void) {
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    return heap_limit != 0;
}

static size_t alloc_stats_find(void *ptr, int *found) {
    size_t mask = g_alloc_stats_cap - 1;
    size_t pos = alloc_stats_hash(ptr) & mask;
    size_t tomb = SIZE_MAX;
    for (size_t probes = 0; probes < g_alloc_stats_cap; probes++) {
        void *key = g_alloc_stats_tab[pos].ptr;
        if (!key) {
            *found = 0;
            return tomb == SIZE_MAX ? pos : tomb;
        }
        if (key == ptr) {
            *found = 1;
            return pos;
        }
        if (key == ALLOC_STATS_TOMB && tomb == SIZE_MAX) tomb = pos;
        pos = (pos + 1) & mask;
    }
    /* A table containing only live entries and tombstones has no empty
     * sentinel.  Insertions reuse the first tombstone; absent removals merely
     * report not found.  The occupied-load growth check normally prevents
     * this fallback, but keeping the probe bounded makes the invariant local. */
    *found = 0;
    return tomb;
}

static void alloc_stats_grow(void) {
    size_t old_cap = g_alloc_stats_cap;
    AllocStatSlot *old = g_alloc_stats_tab;
    /* Compact tombstones without growing on bounded allocation churn. */
    if (g_alloc_stats_count * 2 >= old_cap) g_alloc_stats_cap *= 2;
    g_alloc_stats_tab = calloc(g_alloc_stats_cap, sizeof(*g_alloc_stats_tab));
    if (!g_alloc_stats_tab) x_oom(g_alloc_stats_cap * sizeof(*g_alloc_stats_tab));
    for (size_t i = 0; i < old_cap; i++) {
        if (old[i].ptr && old[i].ptr != ALLOC_STATS_TOMB) {
            int found;
            size_t pos = alloc_stats_find(old[i].ptr, &found);
            g_alloc_stats_tab[pos] = old[i];
        }
    }
    g_alloc_stats_occupied = g_alloc_stats_count;
    (free)(old);
}

/* A front end allocates without dispatch and cannot unwind from the
 * allocator, so it polls between tokens and statements instead. Stop
 * once live bytes plus the next growth would pass the limit by half the
 * hard room: the other half covers one statement or token step. The stop
 * counts as a front-end error, so every caller rejects the partial unit,
 * and the callers that can raise report a heap cap error. */
static inline uint64_t heap_compile_stop_level(void) {
    return heap_limit > UINT64_MAX - HEAP_HARD_ROOM / 2
        ? UINT64_MAX : heap_limit + HEAP_HARD_ROOM / 2;
}

/* Latch once per unit: the parser polls on every token. Say why once,
 * for callers that only see a front-end error (REPL, embedding); the
 * partial unit's own syntax errors are muted from here on. */
static void compile_heap_latch(void) {
    if (eigs_current->compile_heap_stop) return;
    /* In --json mode the caller emits the one structured object. */
    FILE *diag = eigs_current->state && eigs_current->state->json_diagnostics
        ? NULL : eigs_diag_stream();
    if (diag) fprintf(diag, "heap cap exceeded while compiling (EIGS_MAX_HEAP=%" PRIu64 ")\n",
                      heap_limit);
    eigs_current->compile_heap_stop = 1;
    eigs_current->parse_errors++;
}

int eigs_heap_compile_stop(size_t growth) {
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!heap_limit || !eigs_current) return 0;
    uint64_t stop = heap_compile_stop_level();
    pthread_mutex_lock(&g_alloc_stats_lock);
    int over = growth > stop || g_alloc_stats_live > stop - growth;
    pthread_mutex_unlock(&g_alloc_stats_lock);
    if (over) compile_heap_latch();
    return over;
}

/* #3145: a front end checks each copy whose size follows the source
 * (a token's text, a literal in the tree or the constant pool, a growing
 * text buffer) before making it. On refusal the unit is already rejected
 * (eigs_heap_compile_stop latched), so the caller stores an empty copy.
 * This keeps a front end's own storage below the stop level whatever the
 * size of one token. */
int eigs_front_end_copy_refused(size_t bytes) {
    return bytes >= 4096 && eigs_current && eigs_current->front_end_depth &&
           eigs_heap_compile_stop(bytes);
}

/* Full scans cost a walk of the retained graph. Charge the interval
 * to new program allocation, never to the collector's scratch tables. */
int eigs_heap_collection_due(void) {
    pthread_mutex_lock(&g_alloc_stats_lock);
    int due = !heap_scans || heap_traffic - last_collection >= EIGS_HEAP_SCAN_INTERVAL;
    if (due) {
        if (heap_scans < INT64_MAX) heap_scans++;
        last_collection = heap_traffic;
    }
    pthread_mutex_unlock(&g_alloc_stats_lock);
    return due;
}

/* A failed native build can try growth repeatedly, even after setting
 * the error. Remember whether any attempt scanned, and the distance
 * from the last scan to the end of the build. Absolute traffic includes
 * different temporaries on replay and is never compared across runs. */
void eigs_heap_scan_state(int64_t *scans, int64_t *traffic) {
    pthread_mutex_lock(&g_alloc_stats_lock);
    *scans = heap_scans;
    uint64_t elapsed = heap_traffic - last_collection;
    *traffic = EIGS_NARROW(int64_t, elapsed < EIGS_HEAP_SCAN_INTERVAL ? elapsed : EIGS_HEAP_SCAN_INTERVAL);
    pthread_mutex_unlock(&g_alloc_stats_lock);
}

int eigs_heap_restore_scans(int64_t scans, int64_t traffic) {
    pthread_mutex_lock(&g_alloc_stats_lock);
    int ran = scans > heap_scans;
    heap_scans = scans;
    /* The due check uses unsigned subtraction, including across wrap. */
    last_collection = heap_traffic - EIGS_NARROW(uint64_t, traffic);
    pthread_mutex_unlock(&g_alloc_stats_lock);
    return ran;
}

/* #3145: whether a tracked request past the hard bound can become a
 * catchable error. That needs a bytecode frame on this thread (the next
 * dispatch delivers it), and neither collection (it declines its growth
 * instead, eigs_try_resize) nor a front end (it stops between tokens). */
static int heap_native_can_raise(void) {
    EigsThread *t = eigs_current;
    return t && !t->in_gc && !t->front_end_depth && !t->exit_requested &&
           (t->heap_host_render || (t->vm && t->vm->frame_count > 0));
}

/* A resize transfers its old charge to reserved before dropping the
 * table entry. Keep the larger size reserved until success or rollback,
 * so even concurrent resizes cannot spend one another's capacity. */
static inline int heap_reserve(size_t size, size_t old, int fallible) {
    if (!size || size <= old ||
        !__atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_RELAXED)) return 1;
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!heap_limit) return 1;
    uint64_t hard = heap_limit > UINT64_MAX - HEAP_HARD_ROOM
        ? UINT64_MAX : heap_limit + HEAP_HARD_ROOM;
    /* A front end cannot unwind here either, but it polls between tokens
     * and statements. Let it finish the current one past the hard bound
     * and stop it there, rather than exit (SPEC "Heap budget"). */
    int front = eigs_current && eigs_current->front_end_depth;
    pthread_mutex_lock(&g_alloc_stats_lock);
    /* A front end may have passed the bound: never let the room wrap. */
    /* #3182: other threads' open source units hold storage with its own
     * stop level (one statement's bytecode is checked only between
     * statements, so they can pass this bound). Leave it out for a thread
     * that is not compiling, as at dispatch: its own growth still meets
     * the hard bound. A front end keeps the process total. */
    uint64_t own = front ? g_alloc_stats_live + heap_reserved
                         : heap_live_own_locked() + heap_reserved_own_locked();
    int fits = own <= hard && size - old <= hard - own;
    /* #3145: native code running under a bytecode frame reaches a dispatch
     * that delivers the error to a try, sandbox_run, a server route or the
     * top level. Finish the native op instead of exiting; the crossing is
     * latched and raises at that dispatch. Thread-local reads only. */
    /* #3145: the deferred raise is bounded. Past limit + 8 MiB a request
     * may complete only while the process stays within one more 8 MiB
     * (limit + 16 MiB). That holds however many requests cross before the
     * raise is delivered, and on every thread, since `own` is the process
     * total (less other threads' open source units, #3182). A request
     * past it takes the out-of-memory path. Optional storage (fallible)
     * declines instead of using this room. */
    uint64_t room = hard > UINT64_MAX - HEAP_HARD_ROOM ? UINT64_MAX
        : hard + HEAP_HARD_ROOM;
    int within_room = own <= room && size - old <= room - own;
    int raise = !fits && !front && !fallible && within_room &&
                heap_native_can_raise();
    int lifted = !fits && eigs_current && eigs_current->heap_teardown;
    if (fits || front || raise || lifted)
        heap_reserved_note_locked((int64_t)(size - old));
    pthread_mutex_unlock(&g_alloc_stats_lock);
    if (!fits && front) {
        compile_heap_latch();
        return 1;
    }
    if (raise) {
        eigs_current->heap_hard_crossed = 1;
        eigs_current->heap_pending = 1;
        return 1;
    }
    return fits || lifted;
}

static void alloc_stats_add_enabled(void *ptr, size_t size, size_t cumulative,
                                    size_t reserved) {
    /* Always rendezvous with initialization on this slow path.  A caller can
     * observe -1 just before another thread publishes disabled (0); reloading
     * 0 here and skipping pthread_once used to enter an uninitialized table. */
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!__atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_alloc_stats_lock);
    if (heap_limit) {
        heap_reserved_note_locked(-(int64_t)reserved);
        if (!eigs_current || !g_in_gc) heap_traffic += cumulative;
    }
    if (!ptr) {
        pthread_mutex_unlock(&g_alloc_stats_lock);
        return;
    }
    if ((g_alloc_stats_occupied + 1) * 10 >= g_alloc_stats_cap * 7)
        alloc_stats_grow();
    int found;
    /* Encoded keys keep the accounting table from rooting leaks in LSan. */
    ptr = (void *)~(uintptr_t)ptr;
    size_t pos = alloc_stats_find(ptr, &found);
    if (found) {
        g_alloc_stats_live -= g_alloc_stats_tab[pos].size;
        heap_unit_note_locked(-(int64_t)g_alloc_stats_tab[pos].size);
    }
    else {
        if (!g_alloc_stats_tab[pos].ptr) g_alloc_stats_occupied++;
        g_alloc_stats_count++;
    }
    g_alloc_stats_tab[pos].ptr = ptr;
    g_alloc_stats_tab[pos].size = size;
    g_alloc_stats_live += size;
    heap_unit_note_locked((int64_t)size);
    /* Never unwind from an allocator: note the crossing for the next
     * dispatch. The error itself arms the recovery room (eigs_heap_arm_recovery),
     * so the catch handler can build its diagnostic and release retained
     * values; a crossing reports again only past that room.
     * Between try entries, withdraw the room only a whole slice below
     * the limit so releasing a temporary leaves space for cleanup. */
    if (heap_limit && eigs_current) {
        eigs_current->heap_over_stop = g_alloc_stats_live > heap_compile_stop_level();
        if (g_alloc_stats_live <= heap_limit) {
            if (heap_limit - g_alloc_stats_live >= EIGS_HEAP_RECOVERY_ROOM)
                eigs_current->heap_recovery = 0;
        } else if (g_alloc_stats_live > eigs_current->heap_recovery) {
            eigs_current->heap_pending = 1;
        }
    }
    g_alloc_stats_cumulative += cumulative;
    if (g_alloc_stats_live > g_alloc_stats_peak)
        g_alloc_stats_peak = g_alloc_stats_live;
    pthread_mutex_unlock(&g_alloc_stats_lock);
}

static inline __attribute__((always_inline))
void alloc_stats_add(void *ptr, size_t size, size_t cumulative, size_t reserved) {
    int enabled = __atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_RELAXED);
    if (__builtin_expect(enabled == 0, 1)) return;
    alloc_stats_add_enabled(ptr, size, cumulative, reserved);
}

static size_t alloc_stats_remove_enabled(void *ptr, int resizing) {
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!__atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_ACQUIRE)) return 0;
    pthread_mutex_lock(&g_alloc_stats_lock);
    int found;
    /* Encoded keys keep the accounting table from rooting leaks in LSan. */
    ptr = (void *)~(uintptr_t)ptr;
    size_t pos = alloc_stats_find(ptr, &found);
    size_t old_size = 0;
    if (found) {
        old_size = g_alloc_stats_tab[pos].size;
        g_alloc_stats_live -= old_size;
        heap_unit_note_locked(-(int64_t)old_size);
        if (heap_limit && resizing) heap_reserved_note_locked((int64_t)old_size);
        g_alloc_stats_count--;
        g_alloc_stats_tab[pos].ptr = ALLOC_STATS_TOMB;
        g_alloc_stats_tab[pos].size = 0;
    }
    if (heap_limit && eigs_current && !resizing)
        eigs_current->heap_over_stop = g_alloc_stats_live > heap_compile_stop_level();
    pthread_mutex_unlock(&g_alloc_stats_lock);
    return old_size;
}

static inline __attribute__((always_inline)) size_t alloc_stats_remove(void *ptr, int resizing) {
    int enabled = __atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_RELAXED);
    if (__builtin_expect(enabled == 0, 1) || !ptr) return 0;
    return alloc_stats_remove_enabled(ptr, resizing);
}

size_t safe_size_mul(size_t a, size_t b) {
    if (a == 0 || b == 0) return 0;
    if (a > SIZE_MAX / b) return SIZE_MAX;
    return a * b;
}

/* Charge complete requests, including replacement buffers. This bounds
 * allocation traffic without consulting allocator-specific usable sizes.
 * Never throw here: the caller must first take ownership of its buffer. */
static inline void charge_compile(size_t bytes) {
    if (!eigs_current || !eigs_current->compile_remaining) return;
    if (bytes >= eigs_current->compile_remaining) {
        eigs_current->compile_remaining = 0;
        eigs_current->compile_exhausted = 1;
    } else {
        eigs_current->compile_remaining -= bytes;
    }
}

void* xmalloc(size_t size) {
    charge_compile(size);
    if (!heap_reserve(size, 0, 0)) x_oom(size);
    void *p = malloc(size);
    if (!p) x_oom(size);
    alloc_stats_add(p, size, size, size);
    EIGS_POISON_MEM(p, size);
    return p;
}

void* xcalloc(size_t nmemb, size_t size) {
    size_t total = safe_size_mul(nmemb, size);
    charge_compile(total);
    if (!heap_reserve(total, 0, 0)) x_oom(total);
    void *p = calloc(nmemb, size);
    if (!p) x_oom(total);
    alloc_stats_add(p, total, total, total);
    return p;
}

void* xrealloc(void *p, size_t size) {
    charge_compile(size);
#if defined(EIGS_POISON) && defined(__GLIBC__)
    size_t old_usable = p ? malloc_usable_size(p) : 0;
#endif
    size_t old_size = alloc_stats_remove(p, 1);
    if (!heap_reserve(size, old_size, 0)) x_oom(size);
    void *q = realloc(p, size);
    if (!q && size) x_oom(size);
    alloc_stats_add(q, size, size > old_size ? size - old_size : 0,
                    size > old_size ? size : old_size);
#if defined(EIGS_POISON) && defined(__GLIBC__)
    /* Poison only the grown tail — the copied prefix is live data. */
    if (q && size > old_usable)
        memset((char *)q + old_usable, EIGS_POISON_BYTE, size - old_usable);
#endif
    return q;
}

void *eigs_tape_resize(void *p, size_t size) {
    void *q = realloc(p, size);
    if (!q && size) x_oom(size);
    return q;
}

/* Optional observer storage can decline growth. Preserve the old request
 * on failure and count only positive growth on success. Removing the old
 * address before realloc prevents a concurrent reuse from losing its entry. */
void *eigs_try_resize(void *p, size_t size) {
    size_t old = alloc_stats_remove(p, 1);
    if (!heap_reserve(size, old, 1)) {
        if (old) alloc_stats_add(p, old, 0, old);
        return NULL;
    }
    size_t reserved = size > old ? size : old;
    void *q = realloc(p, size);
    if (!q && size) {
        alloc_stats_add(p, old, 0, reserved);
        return NULL;
    }
    alloc_stats_add(q, size, size > old ? size - old : 0, reserved);
    return q;
}

char* xstrdup(const char *s) {
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *r = xmalloc(n);
    memcpy(r, s, n);
    return r;
}

void eigs_alloc_stats_free(void *p) {
    alloc_stats_remove(p, 0);
    (free)(p);
}

#if !EIGENSCRIPT_FREESTANDING
FILE* xfopen_write(const char *path, const char *mode) {
    /* Bare fopen("w"/"a") creates files with mode 0666 & ~umask; a permissive
     * umask leaves the file world-writable (CodeQL cpp/world-writable-file-creation).
     * Use explicit POSIX open + fdopen so the on-disk mode is pinned to 0644. */
    if (!path || !mode) return NULL;
    int has_w = 0, has_a = 0, plus = 0;
    for (const char *p = mode; *p; p++) {
        if (*p == 'w') has_w = 1;
        else if (*p == 'a') has_a = 1;
        else if (*p == '+') plus = 1;
        /* 'b' is a POSIX no-op; other chars ignored */
    }
    int flags;
    if (has_w) flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
    else if (has_a) flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
    else return fopen(path, mode);  /* read-only or unknown — defer */
    int fd = open(path, flags, 0644);
    if (fd < 0) return NULL;
    FILE *fp = fdopen(fd, mode);
    if (!fp) { close(fd); return NULL; }
    return fp;
}
#endif /* !EIGENSCRIPT_FREESTANDING */

void* xmalloc_array(size_t nmemb, size_t size) {
    size_t total = safe_size_mul(nmemb, size);
    if (total == SIZE_MAX) x_oom(SIZE_MAX);
    return xmalloc(total);
}

void* xcalloc_array(size_t nmemb, size_t size) {
    if (safe_size_mul(nmemb, size) == SIZE_MAX) x_oom(SIZE_MAX);
    return xcalloc(nmemb, size);
}

void* xrealloc_array(void *p, size_t nmemb, size_t size) {
    size_t total = safe_size_mul(nmemb, size);
    if (total == SIZE_MAX) x_oom(SIZE_MAX);
    return xrealloc(p, total);
}

