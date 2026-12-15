/*
 * EigenScript allocation helpers.
 */

#include "eigenscript.h"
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
int eigs_heap_exceeds(size_t growth) {
    return eigs_heap_exceeds_ex(growth, 0);
}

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

/* Called where a heap cap error is raised. The raising thread may grow
 * one room past the larger of live and the limit before it reports again.
 * A refused request raises with live still under the limit (#3070). */
void eigs_heap_arm_recovery(void) {
    if (!heap_limit || !eigs_current) return;
    pthread_mutex_lock(&g_alloc_stats_lock);
    uint64_t base = g_alloc_stats_live > heap_limit ? g_alloc_stats_live : heap_limit;
    if (eigs_current->heap_recovery < base + EIGS_HEAP_RECOVERY_ROOM)
        eigs_current->heap_recovery = base + EIGS_HEAP_RECOVERY_ROOM;
    pthread_mutex_unlock(&g_alloc_stats_lock);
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

static void alloc_stats_add_enabled(void *ptr, size_t size, size_t cumulative) {
    /* Always rendezvous with initialization on this slow path.  A caller can
     * observe -1 just before another thread publishes disabled (0); reloading
     * 0 here and skipping pthread_once used to enter an uninitialized table. */
    pthread_once(&g_alloc_stats_once, alloc_stats_init);
    if (!__atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_alloc_stats_lock);
    if ((g_alloc_stats_occupied + 1) * 10 >= g_alloc_stats_cap * 7)
        alloc_stats_grow();
    int found;
    /* Encoded keys keep the accounting table from rooting leaks in LSan. */
    ptr = (void *)~(uintptr_t)ptr;
    size_t pos = alloc_stats_find(ptr, &found);
    if (found) g_alloc_stats_live -= g_alloc_stats_tab[pos].size;
    else {
        if (!g_alloc_stats_tab[pos].ptr) g_alloc_stats_occupied++;
        g_alloc_stats_count++;
    }
    g_alloc_stats_tab[pos].ptr = ptr;
    g_alloc_stats_tab[pos].size = size;
    g_alloc_stats_live += size;
    /* Never unwind from an allocator: note the crossing for the next
     * dispatch. The error itself arms the recovery room (eigs_heap_arm_recovery),
     * so the catch handler can build its diagnostic and release retained
     * values; a crossing reports again only past that room.
     * #3070: withdraw the room only once live is a whole room under the
     * limit. Withdrawing it at the limit let a handler that released a value
     * and then grew raise a second error outside its try. */
    if (heap_limit && eigs_current) {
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
void alloc_stats_add(void *ptr, size_t size, size_t cumulative) {
    int enabled = __atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_RELAXED);
    if (__builtin_expect(enabled == 0, 1) || !ptr) return;
    alloc_stats_add_enabled(ptr, size, cumulative);
}

static size_t alloc_stats_remove_enabled(void *ptr) {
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
        g_alloc_stats_count--;
        g_alloc_stats_tab[pos].ptr = ALLOC_STATS_TOMB;
        g_alloc_stats_tab[pos].size = 0;
    }
    pthread_mutex_unlock(&g_alloc_stats_lock);
    return old_size;
}

static inline __attribute__((always_inline)) size_t alloc_stats_remove(void *ptr) {
    int enabled = __atomic_load_n(&eigs_alloc_stats_enabled, __ATOMIC_RELAXED);
    if (__builtin_expect(enabled == 0, 1) || !ptr) return 0;
    return alloc_stats_remove_enabled(ptr);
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
    void *p = malloc(size);
    if (!p) x_oom(size);
    alloc_stats_add(p, size, size);
    EIGS_POISON_MEM(p, size);
    return p;
}

void* xcalloc(size_t nmemb, size_t size) {
    void *p = calloc(nmemb, size);
    size_t total = safe_size_mul(nmemb, size);
    charge_compile(total);
    if (!p) x_oom(total);
    alloc_stats_add(p, total, total);
    return p;
}

void* xrealloc(void *p, size_t size) {
    charge_compile(size);
#if defined(EIGS_POISON) && defined(__GLIBC__)
    size_t old_usable = p ? malloc_usable_size(p) : 0;
#endif
    size_t old_size = alloc_stats_remove(p);
    void *q = realloc(p, size);
    if (!q && size) x_oom(size);
    alloc_stats_add(q, size, size > old_size ? size - old_size : 0);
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
    size_t old = alloc_stats_remove(p);
    void *q = realloc(p, size);
    if (!q && size) {
        if (old) alloc_stats_add(p, old, 0);
        return NULL;
    }
    alloc_stats_add(q, size, size > old ? size - old : 0);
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
    alloc_stats_remove(p);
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

