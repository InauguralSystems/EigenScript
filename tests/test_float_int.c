/* Independent boundary oracle: frexp bits -> exact integer arithmetic.
 * No floating-to-integer cast, rounded floating oracle, or long-double libm. */
#include "float_int.h"
#include <float.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

_Static_assert(FLT_RADIX == 2 && DBL_MANT_DIG == 53, "binary64 test inputs");

enum policy { EXACT, TRUNC, ROUND };
struct answer { int ok; __int128 value; };
static unsigned checks, failures, types;

static struct answer oracle(double x, enum policy policy,
                            __int128 lo, __int128 hi) {
    struct answer no = {0, 0};
    if (lo > hi || isnan(x)) return no;
    int negative = signbit(x) != 0;
    if (isinf(x)) {
        if (policy != ROUND) return no;
        return (struct answer){1, negative ? lo : hi};
    }
    int exponent;
    double fraction = frexp(fabs(x), &exponent);
    uint64_t significand = 0;
    for (int i = 0; i < DBL_MANT_DIG; ++i) {
        fraction *= 2;
        significand <<= 1;
        if (fraction >= 1) {
            significand |= 1;
            fraction -= 1;
        }
    }
    /* Anything with exponent > 65 already exceeds every destination. */
    if (exponent > 65) {
        if (policy != ROUND) return no;
        return (struct answer){1, negative ? lo : hi};
    }
    unsigned __int128 magnitude;
    uint64_t remainder = 0;
    int half = 0;
    if (exponent >= DBL_MANT_DIG) {
        magnitude = (unsigned __int128)significand << (exponent - DBL_MANT_DIG);
    } else {
        int shift = DBL_MANT_DIG - exponent;
        magnitude = shift >= 64 ? 0 : significand >> shift;
        remainder = shift >= 64 ? significand : significand & ((UINT64_C(1) << shift) - 1);
        half = shift < 64 && remainder >= (UINT64_C(1) << (shift - 1));
    }
    if (policy == EXACT && remainder) return no;
    if (policy == ROUND && half) ++magnitude;
    __int128 value = negative ? -(__int128)magnitude : (__int128)magnitude;
    if (policy == ROUND) {
        if (value < lo) value = lo;
        if (value > hi) value = hi;
    } else if (value < lo || value > hi) {
        return no;
    }
    return (struct answer){1, value};
}

static void compare(const char *type, const char *rule, double x,
                    struct answer want, int ok, __int128 got, __int128 before) {
    ++checks;
    if (ok != want.ok || (ok ? got != want.value : got != before)) {
        if (failures++ < 12)
            fprintf(stderr, "FAIL: %s %s x=%a ok=%d want=%d got=%s%" PRIu64
                    " want=%s%" PRIu64 " unchanged=%d\n", type, rule, x, ok,
                    want.ok, got < 0 ? "-" : "", (uint64_t)(got < 0 ? -got : got),
                    want.value < 0 ? "-" : "",
                    (uint64_t)(want.value < 0 ? -want.value : want.value), got == before);
    }
}

static void neighbours(double *values, size_t *n, double centre) {
    if (*n + 3 > 1024) abort();
    values[(*n)++] = nextafter(centre, -INFINITY);
    values[(*n)++] = centre;
    values[(*n)++] = nextafter(centre, INFINITY);
}

static void boundary(double *values, size_t *n, double centre) {
    static const double offsets[] = {-1, -0.5, 0, 0.5, 1};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(*offsets); ++i)
        neighbours(values, n, centre + offsets[i]);
}

/* Limits come from the C implementation, independently of float_int.h. Every
 * census destination and each signed/unsigned 64-bit spelling is instantiated. */
#define DESTINATIONS(X) \
    X(i8, signed char, SCHAR_MIN, SCHAR_MAX) \
    X(u8, uint8_t, 0, UINT8_MAX) \
    X(i16, short, SHRT_MIN, SHRT_MAX) \
    X(u16, unsigned short, 0, USHRT_MAX) \
    X(i, int, INT_MIN, INT_MAX) \
    X(u, unsigned int, 0, UINT_MAX) \
    X(i32, int32_t, INT32_MIN, INT32_MAX) \
    X(u32, uint32_t, 0, UINT32_MAX) \
    X(i64, int64_t, INT64_MIN, INT64_MAX) \
    X(u64, uint64_t, 0, UINT64_MAX) \
    X(ll, long long, LLONG_MIN, LLONG_MAX) \
    X(ull, unsigned long long, 0, ULLONG_MAX) \
    X(l, long, LONG_MIN, LONG_MAX) \
    X(ul, unsigned long, 0, ULONG_MAX) \
    X(sz, size_t, 0, SIZE_MAX)

#define CHECK(rule, expression, policy, lo, hi) do { \
    T out = (T)42; \
    int ok = (expression); \
    compare(type, rule, x, oracle(x, policy, lo, hi), ok, out, (T)42); \
} while (0)

#define DEFINE_TEST(name, dest, minimum, maximum) \
static void test_##name(void) { \
    typedef dest T; \
    const char *type = #dest; \
    const __int128 tmin = minimum, tmax = maximum; \
    double values[1024]; \
    size_t n = 0; \
    boundary(values, &n, (double)(minimum)); \
    boundary(values, &n, (double)(maximum)); \
    static const double special[] = {0.0, -0.0, NAN, INFINITY, -INFINITY, \
        DBL_MAX, -DBL_MAX, DBL_MIN, -DBL_MIN, 0x1p-1074, -0x1p-1074}; \
    for (size_t i = 0; i < sizeof(special) / sizeof(*special); ++i) \
        neighbours(values, &n, special[i]); \
    static const double powers[] = {0, 0.5, 1, 2, 4, 6, 0x1p31, \
        0x1p32 - 65536, 0x1p32 - 1024, 0x1p32 - 1, 0x1p32, \
        0x1p32 + 1, 0x1p32 + 7, 0x1p32 + 1024, 0x1p32 + 65536, \
        0x1p53, 0x1p63, 0x1p64}; \
    for (size_t i = 0; i < sizeof(powers) / sizeof(*powers); ++i) { \
        boundary(values, &n, powers[i]); \
        boundary(values, &n, -powers[i]); \
    } \
    T ranges[][2] = {{2, 6}, {6, 2}, {4, 4}, \
        {(T)(minimum), (T)((minimum) + 3)}, \
        {(T)((maximum) - 3), (T)(maximum)}, \
        /* hi one below MAX (and lo one above MIN): a clamp compared in \
           double would round these bounds to MAX/MIN for 64-bit T. */ \
        {(T)((minimum) + 1), (T)((maximum) - 1)}}; \
    for (size_t j = 0; j < sizeof(ranges) / sizeof(*ranges); ++j) { \
        boundary(values, &n, (double)ranges[j][0]); \
        boundary(values, &n, (double)ranges[j][1]); \
    } \
    unsigned start = checks; \
    for (size_t i = 0; i < n; ++i) { \
        double x = values[i]; \
        CHECK("EXACT", FLOAT_TO_INT_EXACT(x, T, &out), EXACT, tmin, tmax); \
        CHECK("TRUNC_CHECKED", FLOAT_TO_INT_TRUNC_CHECKED(x, T, &out), TRUNC, tmin, tmax); \
        CHECK("ROUND_CLAMP", FLOAT_TO_INT_ROUND_CLAMP(x, T, &out), ROUND, tmin, tmax); \
        CHECK("EXACT_RANGE", FLOAT_TO_INT_EXACT_RANGE(x, T, 2, 6, &out), EXACT, 2, 6); \
        CHECK("TRUNC_RANGE", FLOAT_TO_INT_TRUNC_CHECKED_RANGE(x, T, 2, 6, &out), TRUNC, 2, 6); \
        CHECK("ROUND_RANGE", FLOAT_TO_INT_ROUND_CLAMP_RANGE(x, T, 2, 6, &out), ROUND, 2, 6); \
        CHECK("EXACT_RANGE full", FLOAT_TO_INT_EXACT_RANGE(x, T, minimum, maximum, &out), EXACT, tmin, tmax); \
        CHECK("TRUNC_RANGE full", FLOAT_TO_INT_TRUNC_CHECKED_RANGE(x, T, minimum, maximum, &out), TRUNC, tmin, tmax); \
        CHECK("ROUND_RANGE full", FLOAT_TO_INT_ROUND_CLAMP_RANGE(x, T, minimum, maximum, &out), ROUND, tmin, tmax); \
        for (size_t j = 0; j < sizeof(ranges) / sizeof(*ranges); ++j) { \
            T lo = ranges[j][0], hi = ranges[j][1]; \
            CHECK("BETWEEN", FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, T, lo, hi, &out), ROUND, lo, hi); \
        } \
    } \
    ++types; \
    printf("float-int: type=%s bits=%zu inputs=%zu checks=%u\n", type, sizeof(T) * CHAR_BIT, n, checks - start); \
}
DESTINATIONS(DEFINE_TEST)

static void evaluation(void) {
    int xs = 0, os = 0, ls = 0, hs = 0, out = 42;
#define ONCE(call) do { \
    xs = os = 0; \
    int ok = (call); \
    ++checks; \
    if (ok != 1 || xs != 1 || os != 1 || out != 4) { \
        ++failures; fprintf(stderr, "FAIL: evaluate once: %s\n", #call); \
    } \
} while (0)
    ONCE(FLOAT_TO_INT_EXACT((++xs, 4.0), int, (++os, &out)));
    ONCE(FLOAT_TO_INT_TRUNC_CHECKED((++xs, 4.0), int, (++os, &out)));
    ONCE(FLOAT_TO_INT_ROUND_CLAMP((++xs, 4.0), int, (++os, &out)));
    ONCE(FLOAT_TO_INT_EXACT_RANGE((++xs, 4.0), int, 2, 6, (++os, &out)));
    ONCE(FLOAT_TO_INT_TRUNC_CHECKED_RANGE((++xs, 4.0), int, 2, 6, (++os, &out)));
    ONCE(FLOAT_TO_INT_ROUND_CLAMP_RANGE((++xs, 4.0), int, 2, 6, (++os, &out)));
    ONCE(FLOAT_TO_INT_ROUND_CLAMP_BETWEEN((++xs, 4.0), int,
                                        (++ls, 2), (++hs, 6), (++os, &out)));
    ++checks;
    if (ls != 1 || hs != 1) { ++failures; fprintf(stderr, "FAIL: bounds evaluate once\n"); }
    /* Refused calls evaluate every argument once too and leave *out alone. */
#define REFUSED(call) do { \
    xs = os = ls = hs = 0; out = 42; \
    int ok = (call); \
    ++checks; \
    if (ok != 0 || xs != 1 || os != 1 || out != 42) { \
        ++failures; fprintf(stderr, "FAIL: refused call: %s\n", #call); \
    } \
} while (0)
    REFUSED(FLOAT_TO_INT_EXACT((++xs, NAN), int, (++os, &out)));
    REFUSED(FLOAT_TO_INT_TRUNC_CHECKED((++xs, NAN), int, (++os, &out)));
    REFUSED(FLOAT_TO_INT_ROUND_CLAMP((++xs, NAN), int, (++os, &out)));
    REFUSED(FLOAT_TO_INT_EXACT_RANGE((++xs, 7.0), int, 2, 6, (++os, &out)));
    REFUSED(FLOAT_TO_INT_TRUNC_CHECKED_RANGE((++xs, 7.0), int, 2, 6, (++os, &out)));
    REFUSED(FLOAT_TO_INT_ROUND_CLAMP_RANGE((++xs, NAN), int, 2, 6, (++os, &out)));
    REFUSED(FLOAT_TO_INT_ROUND_CLAMP_BETWEEN((++xs, NAN), int,
                                           (++ls, 2), (++hs, 6), (++os, &out)));
    ++checks;
    if (ls != 1 || hs != 1) { ++failures; fprintf(stderr, "FAIL: bounds evaluate once (NaN)\n"); }
    REFUSED(FLOAT_TO_INT_ROUND_CLAMP_BETWEEN((++xs, 4.0), int,
                                           (++ls, 6), (++hs, 2), (++os, &out)));
    ++checks;
    if (ls != 1 || hs != 1) { ++failures; fprintf(stderr, "FAIL: bounds evaluate once (lo > hi)\n"); }
#undef REFUSED
#undef ONCE
}

int main(void) {
#define RUN(name, T, lo, hi) test_##name();
    DESTINATIONS(RUN)
#undef RUN
    evaluation();
    printf("float-int: types=%u checks=%u failures=%u\n", types, checks, failures);
    return failures ? 1 : 0;
}
