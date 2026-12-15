/* mini_libc.c — mem/str, ctype tables, strtol/strtoul, stable qsort,
 * rand48, glue. See mini_libc.h for the contracts. Freestanding-safe:
 * only the fatal invariant path and malloc/free from strdup and
 * the mergesort scratch buffer. Compiled with -fno-builtin so gcc can't
 * rewrite these loops back into calls to themselves. */
#include "mini_libc.h"
#include "../int_narrow.h"

/* The heap root — provided by glibc hosted, by the kernel freestanding. */
extern void *malloc(size_t);
extern void free(void *);

#define EIGS_ERANGE 34

/* ---- mem/str ---- */

void *eigs_memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *eigs_memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0) return dst;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}

void *eigs_memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    for (size_t i = 0; i < n; i++) d[i] = EIGS_NARROW(unsigned char, c & 255);
    return dst;
}

int eigs_memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i]) return EIGS_NARROW(int, x[i]) - EIGS_NARROW(int, y[i]);
    }
    return 0;
}

size_t eigs_strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return EIGS_NARROW(size_t, p - s);
}

int eigs_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return EIGS_NARROW(int, eigs_char_byte(*a)) - EIGS_NARROW(int, eigs_char_byte(*b));
}

int eigs_strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ca = eigs_char_byte(a[i]), cb = eigs_char_byte(b[i]);
        if (ca != cb) return EIGS_NARROW(int, ca) - EIGS_NARROW(int, cb);
        if (ca == 0) return 0;
    }
    return 0;
}

char *eigs_strchr(const char *s, int c) {
    char ch = eigs_byte_char(EIGS_NARROW(unsigned char, c & 255));
    for (;; s++) {
        if (*s == ch) return (char *)s;
        if (*s == 0) return NULL;
    }
}

char *eigs_strrchr(const char *s, int c) {
    char ch = eigs_byte_char(EIGS_NARROW(unsigned char, c & 255));
    const char *found = NULL;
    for (;; s++) {
        if (*s == ch) found = s;
        if (*s == 0) return (char *)found;
    }
}

char *eigs_strstr(const char *hay, const char *needle) {
    if (!needle[0]) return (char *)hay;
    size_t nlen = eigs_strlen(needle);
    for (; *hay; hay++) {
        if (*hay == needle[0] && eigs_strncmp(hay, needle, nlen) == 0)
            return (char *)hay;
    }
    return NULL;
}

char *eigs_strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++) dst[i] = src[i];
    for (; i < n; i++) dst[i] = 0;
    return dst;
}

char *eigs_strdup(const char *s) {
    size_t n = eigs_strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (!p) return NULL;
    return (char *)eigs_memcpy(p, s, n);
}

char *eigs_strtok_r(char *str, const char *delim, char **saveptr) {
    char *s = str ? str : *saveptr;
    if (!s) return NULL;
    while (*s && eigs_strchr(delim, *s)) s++;          /* skip leading delims */
    if (!*s) { *saveptr = NULL; return NULL; }
    char *tok = s;
    while (*s && !eigs_strchr(delim, *s)) s++;
    if (*s) { *s = 0; *saveptr = s + 1; }
    else    { *saveptr = NULL; }
    return tok;
}

const char *eigs_strerror(int errnum) {
    switch (errnum) {
    case 0:           return "Success";
    case EIGS_ERANGE: return "Numerical result out of range";
    default:          return "Unknown error";
    }
}

/* ---- ctype: glibc-ABI tables for the C locale (ASCII) ----
 *
 * glibc's isalpha()/tolower() macros index the arrays returned by
 * __ctype_b_loc()/__ctype_tolower_loc() with values in [-128, 255].
 * The flag bit layout is a fixed glibc ABI (bits/types.h _ISbit): for a
 * little-endian target, _ISupper=0x0100 _ISlower=0x0200 _ISalpha=0x0400
 * _ISdigit=0x0800 _ISxdigit=0x1000 _ISspace=0x2000 _ISprint=0x4000
 * _ISgraph=0x8000 _ISblank=0x0001 _IScntrl=0x0002 _ISpunct=0x0004
 * _ISalnum=0x0008. The differential harness asserts our tables equal
 * glibc's for every index, so an ABI mismatch cannot land silently. */
#define B_UPPER  0x0100
#define B_LOWER  0x0200
#define B_ALPHA  0x0400
#define B_DIGIT  0x0800
#define B_XDIGIT 0x1000
#define B_SPACE  0x2000
#define B_PRINT  0x4000
#define B_GRAPH  0x8000
#define B_BLANK  0x0001
#define B_CNTRL  0x0002
#define B_PUNCT  0x0004
#define B_ALNUM  0x0008

static unsigned short g_ctype_b[384];
static int g_ctype_lower[384];
static int g_ctype_upper[384];
static const unsigned short *g_ctype_b_ptr;
static const int *g_ctype_lower_ptr;
static const int *g_ctype_upper_ptr;
static int g_ctype_ready = 0;

static void ctype_init(void) {
    /* Idempotent — a racing double-init writes identical values. */
    for (int i = -128; i < 256; i++) {
        int idx = i + 128;
        int c = i & 0xFF ? i : i;   /* table domain includes EOF-adjacent negatives */
        unsigned short f = 0;
        c = i;
        if (c >= 0 && c < 256) {
            int ch = c;
            if (ch >= 'A' && ch <= 'Z') f |= B_UPPER | B_ALPHA | B_ALNUM;
            if (ch >= 'a' && ch <= 'z') f |= B_LOWER | B_ALPHA | B_ALNUM;
            if (ch >= '0' && ch <= '9') f |= B_DIGIT | B_ALNUM;
            if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F') ||
                (ch >= 'a' && ch <= 'f')) f |= B_XDIGIT;
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\v' ||
                ch == '\f' || ch == '\r') f |= B_SPACE;
            if (ch == ' ' || ch == '\t') f |= B_BLANK;
            if (ch < 32 || ch == 127) f |= B_CNTRL;
            if (ch >= 33 && ch <= 126 && !(f & B_ALNUM)) f |= B_PUNCT;
            if (ch >= 33 && ch <= 126) f |= B_GRAPH;
            if (ch >= 32 && ch <= 126) f |= B_PRINT;
        }
        g_ctype_b[idx] = f;
        /* glibc ABI: negative indices mirror the high chars (i + 256) for
         * signed-char callers, except EOF (-1) which passes through. */
        int lo, up;
        if (c < 0) {
            lo = up = (c == -1) ? -1 : c + 256;
        } else {
            lo = c; up = c;
            if (c >= 'A' && c <= 'Z') lo = c - 'A' + 'a';
            if (c >= 'a' && c <= 'z') up = c - 'a' + 'A';
        }
        g_ctype_lower[idx] = lo;
        g_ctype_upper[idx] = up;
    }
    g_ctype_b_ptr = g_ctype_b + 128;        /* index 0 sits at offset 128 */
    g_ctype_lower_ptr = g_ctype_lower + 128;
    g_ctype_upper_ptr = g_ctype_upper + 128;
    g_ctype_ready = 1;
}

const unsigned short **eigs_ctype_b_loc(void) {
    if (!g_ctype_ready) ctype_init();
    return &g_ctype_b_ptr;
}
const int **eigs_ctype_tolower_loc(void) {
    if (!g_ctype_ready) ctype_init();
    return &g_ctype_lower_ptr;
}
const int **eigs_ctype_toupper_loc(void) {
    if (!g_ctype_ready) ctype_init();
    return &g_ctype_upper_ptr;
}

/* ISO C's ctype functions accept EOF or an unsigned-char value.  Implement
 * that portable interface directly rather than relying on glibc's private
 * table macros; the tables above remain only for callers whose libc headers
 * expand ctype operations to the glibc ABI. */
int eigs_isalnum(int c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z');
}

int eigs_isxdigit(int c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
           (c >= 'a' && c <= 'f');
}

int eigs_tolower(int c) {
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

int eigs_toupper(int c) {
    return (c >= 'a' && c <= 'z') ? c - 'a' + 'A' : c;
}

/* ---- strtol / strtoul ---- */

static int digit_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

static int mini_isspace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

unsigned long eigs_strtoul(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    while (mini_isspace(*s)) s++;
    int neg = 0;
    if (*s == '+' || *s == '-') { neg = (*s == '-'); s++; }
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')
        && digit_val(s[2]) >= 0 && digit_val(s[2]) < 16) {
        s += 2;
        base = 16;
    } else if (base == 0) {
        base = (s[0] == '0') ? 8 : 10;
    }
    unsigned long acc = 0;
    int any = 0, overflow = 0;
    const unsigned long cutoff = (~0UL) / EIGS_NARROW(unsigned long, base);
    const int cutlim = EIGS_NARROW(int, ((~0UL) % EIGS_NARROW(unsigned long, base)));
    for (;; s++) {
        int d = digit_val(*s);
        if (d < 0 || d >= base) break;
        any = 1;
        if (acc > cutoff || (acc == cutoff && d > cutlim)) overflow = 1;
        else acc = acc * EIGS_NARROW(unsigned long, base) + EIGS_NARROW(unsigned long, d);
    }
    if (endptr) *endptr = (char *)(any ? s : nptr);
    if (overflow) {
        *eigs_errno_location() = EIGS_ERANGE;
        return (~0UL);
    }
    return neg ? (0UL - acc) : acc;   /* unsigned negation: defined for all acc */
}

long eigs_strtol(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    while (mini_isspace(*s)) s++;
    int neg = 0;
    if (*s == '+' || *s == '-') { neg = (*s == '-'); s++; }
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')
        && digit_val(s[2]) >= 0 && digit_val(s[2]) < 16) {
        s += 2;
        base = 16;
    } else if (base == 0) {
        base = (s[0] == '0') ? 8 : 10;
    }
    const unsigned long long_max = ~0UL >> 1;
    const unsigned long long_min_magnitude = long_max + 1UL;
    unsigned long limit = neg ? long_min_magnitude : long_max;
    unsigned long acc = 0;
    int any = 0, overflow = 0;
    for (;; s++) {
        int d = digit_val(*s);
        if (d < 0 || d >= base) break;
        any = 1;
        if (acc > (limit - EIGS_NARROW(unsigned long, d)) / EIGS_NARROW(unsigned long, base)) overflow = 1;
        else acc = acc * EIGS_NARROW(unsigned long, base) + EIGS_NARROW(unsigned long, d);
    }
    if (endptr) *endptr = (char *)(any ? s : nptr);
    if (overflow) {
        *eigs_errno_location() = EIGS_ERANGE;
        return neg ? -EIGS_NARROW(long, long_max) - 1L : EIGS_NARROW(long, long_max);
    }
    if (neg) {
        if (acc >= long_min_magnitude) return -EIGS_NARROW(long, long_max) - 1L;
        return -EIGS_NARROW(long, acc);
    }
    return EIGS_NARROW(long, acc);
}

int eigs_atoi(const char *nptr) {
    return EIGS_NARROW(int, eigs_strtol(nptr, NULL, 10));
}

/* ---- stable mergesort qsort ----
 * Deterministic tie order (equal elements keep input order) so a sort
 * driven by an EigenScript comparator gives identical output hosted and
 * freestanding. Falls back to in-place insertion sort (also stable) if
 * the scratch allocation fails. */

static void insertion_sort(unsigned char *base, size_t n, size_t size,
                           int (*cmp)(const void *, const void *),
                           unsigned char *tmp) {
    for (size_t i = 1; i < n; i++) {
        size_t j = i;
        eigs_memcpy(tmp, base + i * size, size);
        while (j > 0 && cmp(base + (j - 1) * size, tmp) > 0) {
            eigs_memcpy(base + j * size, base + (j - 1) * size, size);
            j--;
        }
        eigs_memcpy(base + j * size, tmp, size);
    }
}

void eigs_qsort(void *vbase, size_t nmemb, size_t size,
                int (*cmp)(const void *, const void *)) {
    if (nmemb < 2 || size == 0) return;
    unsigned char *base = (unsigned char *)vbase;
    unsigned char *scratch = (unsigned char *)malloc(nmemb * size);
    if (!scratch) {
        unsigned char small[256];
        if (size <= sizeof(small)) insertion_sort(base, nmemb, size, cmp, small);
        return;
    }
    /* Bottom-up merge sort, ping-ponging between base and scratch. */
    unsigned char *src = base, *dst = scratch;
    for (size_t width = 1; width < nmemb; width *= 2) {
        for (size_t lo = 0; lo < nmemb; lo += 2 * width) {
            size_t mid = lo + width < nmemb ? lo + width : nmemb;
            size_t hi  = lo + 2 * width < nmemb ? lo + 2 * width : nmemb;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (cmp(src + j * size, src + i * size) < 0) {
                    eigs_memcpy(dst + k * size, src + j * size, size); j++;
                } else {
                    eigs_memcpy(dst + k * size, src + i * size, size); i++;
                }
                k++;
            }
            while (i < mid) { eigs_memcpy(dst + k * size, src + i * size, size); i++; k++; }
            while (j < hi)  { eigs_memcpy(dst + k * size, src + j * size, size); j++; k++; }
        }
        unsigned char *t = src; src = dst; dst = t;
    }
    if (src != base) eigs_memcpy(base, src, nmemb * size);
    free(scratch);
}

/* ---- PRNG ----
 * drand48/lrand48/srand48/seed48 implement the POSIX-specified LCG exactly
 * (X' = (0x5DEECE66D*X + 0xB) mod 2^48) — the harness asserts sequence
 * equality with glibc. rand/srand/random are a documented divergence:
 * a SplitMix64-based generator, NOT glibc's additive generator (rand is
 * an entropy source, not a reproducibility surface — cross-profile
 * reproducibility rides srand48/drand48 and the trace/replay tape). */

static unsigned long long g_x48 = 0x1234ABCD330EULL;   /* POSIX initial */

static unsigned long long x48_step(void) {
    g_x48 = (0x5DEECE66DULL * g_x48 + 0xBULL) & 0xFFFFFFFFFFFFULL;
    return g_x48;
}

double eigs_drand48(void) {
    return (double)x48_step() / 281474976710656.0;   /* 2^48 */
}

long eigs_lrand48(void) {
    return EIGS_NARROW(long, (x48_step() >> 17));
}

void eigs_srand48(long seedval) {
    g_x48 = (((unsigned long long)EIGS_NARROW(unsigned int, seedval & UINT32_MAX)) << 16) | 0x330EULL;
}

unsigned short *eigs_seed48(unsigned short seed16v[3]) {
    static unsigned short old[3];
    for (int i = 0; i < 3; i++) old[i] = EIGS_NARROW(unsigned short, (g_x48 >> (16 * i)) & 65535);
    g_x48 = (unsigned long long)seed16v[0] | (unsigned long long)seed16v[1] << 16 |
            (unsigned long long)seed16v[2] << 32;
    return old;
}

static unsigned long long g_rand_state = 0x9E3779B97F4A7C15ULL;

static unsigned long long splitmix64(void) {
    unsigned long long z = (g_rand_state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

int eigs_rand(void) { return EIGS_NARROW(int, (splitmix64() & 0x7FFFFFFF)); }
void eigs_srand(unsigned seed) { g_rand_state = seed ? seed : 1; }
long eigs_random(void) { return EIGS_NARROW(long, (splitmix64() & 0x7FFFFFFF)); }

/* ---- glue ---- */

static int g_errno = 0;
int *eigs_errno_location(void) { return &g_errno; }

/* No environment on bare metal (yet — a kernel config table can back
 * this later). NULL means every EIGS_* toggle takes its default. */
char *eigs_getenv(const char *name) { (void)name; return NULL; }

int eigs_atexit(void (*fn)(void)) { (void)fn; return 0; }

/* ---- floating-point environment ----
 *
 * EigenScript's embedding boundary promises the IEEE default environment,
 * including on EigenOS (#1969). The system x86-64 <fenv.h> fenv_t is the
 * 28-byte image used by FNSTENV followed by the four-byte MXCSR image. */
#if defined(__riscv) && defined(__riscv_flen)
int eigs_fegetenv(fenv_t *envp) {
    unsigned int fcsr;
    __asm__ volatile ("frcsr %0" : "=r" (fcsr));
    *envp = fcsr;
    return 0;
}

int eigs_fesetenv(const fenv_t *envp) {
    unsigned int fcsr = (envp == FE_DFL_ENV) ? 0u : (unsigned int)*envp;
    __asm__ volatile ("fscsr %0" : : "r" (fcsr));
    return 0;
}

int eigs_feclearexcept(int excepts) {
    unsigned int flags;
    __asm__ volatile ("frflags %0" : "=r" (flags));
    flags &= ~(unsigned int)(excepts & FE_ALL_EXCEPT);
    __asm__ volatile ("fsflags %0" : : "r" (flags));
    return 0;
}
#elif defined(__riscv)
/* A soft-float target has no architectural FP state.  Its only environment
 * is therefore the default environment, which all three calls preserve. */
int eigs_fegetenv(fenv_t *envp) {
    eigs_memset(envp, 0, sizeof(*envp));
    return 0;
}

int eigs_fesetenv(const fenv_t *envp) {
    (void)envp;
    return 0;
}

int eigs_feclearexcept(int excepts) {
    (void)excepts;
    return 0;
}
#elif !defined(__x86_64__)
#error "#1969: the freestanding floating-point environment needs an architecture implementation"
#else
typedef union {
    fenv_t public_env;
    struct {
        unsigned char x87[28];
        unsigned int mxcsr;
    } machine;
} EigsFenvImage;

_Static_assert(sizeof(fenv_t) == 32, "#1969: unexpected x86-64 fenv_t layout");

int eigs_fegetenv(fenv_t *envp) {
    EigsFenvImage image;
    __asm__ volatile ("fnstenv %0" : "=m" (image.machine.x87));
    /* FNSTENV masks x87 traps as a side effect; FLDENV makes fegetenv a
     * pure observation, as required by C and as glibc behaves. */
    __asm__ volatile ("fldenv %0" : : "m" (image.machine.x87));
    __asm__ volatile ("stmxcsr %0" : "=m" (image.machine.mxcsr));
    eigs_memcpy(envp, &image.public_env, sizeof(*envp));
    return 0;
}

int eigs_fesetenv(const fenv_t *envp) {
    EigsFenvImage image;
    if (envp == FE_DFL_ENV) {
        eigs_memset(&image, 0, sizeof(image));
        image.machine.x87[0] = 0x7f;
        image.machine.x87[1] = 0x03;
        image.machine.mxcsr = 0x1f80u;
    } else {
        eigs_memcpy(&image.public_env, envp, sizeof(*envp));
    }
    __asm__ volatile ("fldenv %0" : : "m" (image.machine.x87));
    __asm__ volatile ("ldmxcsr %0" : : "m" (image.machine.mxcsr));
    return 0;
}

int eigs_feclearexcept(int excepts) {
    unsigned int mxcsr;
    if ((excepts & FE_ALL_EXCEPT) == FE_ALL_EXCEPT) {
        __asm__ volatile ("fnclex");
    } else {
        EigsFenvImage image;
        __asm__ volatile ("fnstenv %0" : "=m" (image.machine.x87));
        /* The 28-byte fnstenv image holds the control word at byte 0 and the
         * status word at byte 4; its low six bits are the FE_* flags. */
        image.machine.x87[4] &= EIGS_NARROW(unsigned char, ~excepts & 255);
        __asm__ volatile ("fldenv %0" : : "m" (image.machine.x87));
    }
    __asm__ volatile ("stmxcsr %0" : "=m" (mxcsr));
    mxcsr &= ~EIGS_NARROW(unsigned int, excepts & FE_ALL_EXCEPT);
    __asm__ volatile ("ldmxcsr %0" : : "m" (mxcsr));
    return 0;
}
#endif

#if EIGS_MINI_STANDARD_NAMES
void  *memcpy(void *, const void *, size_t) __attribute__((alias("eigs_memcpy")));
void  *memmove(void *, const void *, size_t) __attribute__((alias("eigs_memmove")));
void  *memset(void *, int, size_t) __attribute__((alias("eigs_memset")));
int    memcmp(const void *, const void *, size_t) __attribute__((alias("eigs_memcmp")));
size_t strlen(const char *) __attribute__((alias("eigs_strlen")));
int    strcmp(const char *, const char *) __attribute__((alias("eigs_strcmp")));
int    strncmp(const char *, const char *, size_t) __attribute__((alias("eigs_strncmp")));
char  *strchr(const char *, int) __attribute__((alias("eigs_strchr")));
char  *strrchr(const char *, int) __attribute__((alias("eigs_strrchr")));
char  *strstr(const char *, const char *) __attribute__((alias("eigs_strstr")));
char  *strncpy(char *, const char *, size_t) __attribute__((alias("eigs_strncpy")));
char  *strdup(const char *) __attribute__((alias("eigs_strdup")));
char  *strtok_r(char *, const char *, char **) __attribute__((alias("eigs_strtok_r")));
const char *strerror(int) __attribute__((alias("eigs_strerror")));
const unsigned short **__ctype_b_loc(void) __attribute__((alias("eigs_ctype_b_loc")));
const int **__ctype_tolower_loc(void) __attribute__((alias("eigs_ctype_tolower_loc")));
const int **__ctype_toupper_loc(void) __attribute__((alias("eigs_ctype_toupper_loc")));
int    isalnum(int) __attribute__((alias("eigs_isalnum")));
int    isxdigit(int) __attribute__((alias("eigs_isxdigit")));
int    tolower(int) __attribute__((alias("eigs_tolower")));
int    toupper(int) __attribute__((alias("eigs_toupper")));
int    atoi(const char *) __attribute__((alias("eigs_atoi")));
long          strtol(const char *, char **, int) __attribute__((alias("eigs_strtol")));
unsigned long strtoul(const char *, char **, int) __attribute__((alias("eigs_strtoul")));
void qsort(void *, size_t, size_t, int (*)(const void *, const void *)) __attribute__((alias("eigs_qsort")));
double eigs_drand48(void);
double drand48(void) __attribute__((alias("eigs_drand48")));
long   lrand48(void) __attribute__((alias("eigs_lrand48")));
void   srand48(long) __attribute__((alias("eigs_srand48")));
unsigned short *seed48(unsigned short[3]) __attribute__((alias("eigs_seed48")));
int    rand(void) __attribute__((alias("eigs_rand")));
void   srand(unsigned) __attribute__((alias("eigs_srand")));
long   random(void) __attribute__((alias("eigs_random")));
int   *__errno_location(void) __attribute__((alias("eigs_errno_location")));
char  *getenv(const char *) __attribute__((alias("eigs_getenv")));
int    atexit(void (*)(void)) __attribute__((alias("eigs_atexit")));
int fegetenv(fenv_t *) __attribute__((alias("eigs_fegetenv")));
int fesetenv(const fenv_t *) __attribute__((alias("eigs_fesetenv")));
int feclearexcept(int) __attribute__((alias("eigs_feclearexcept")));
#endif /* EIGS_MINI_STANDARD_NAMES */
