/* #1763: only this translation unit compiles the six conversion bodies.
 * Check the exact binary64 endpoints before converting to W. All narrower
 * range checks and clamps then use integers, including 64-bit endpoints. */
#include "float_int.h"

int eigs_fti_exact_i64(double x, int64_t lo, int64_t hi, int64_t *out) {
    if (lo > hi || !isfinite(x) || x < -0x1p63 || x >= 0x1p63 || floor(x) != x)
        return 0;
    int64_t w = (int64_t)x;
    if (w < lo || w > hi) return 0;
    *out = w;
    return 1;
}

int eigs_fti_exact_u64(double x, uint64_t lo, uint64_t hi, uint64_t *out) {
    if (lo > hi || !isfinite(x) || x < 0.0 || x >= 0x1p64 || floor(x) != x)
        return 0;
    uint64_t w = (uint64_t)x;
    if (w < lo || w > hi) return 0;
    *out = w;
    return 1;
}

int eigs_fti_round_clamp_i64(double x, int64_t lo, int64_t hi, int64_t *out) {
    if (lo > hi || isnan(x)) return 0;
    double r = round(x);
    int64_t w;
    if (r < -0x1p63) w = lo;
    else if (r >= 0x1p63) w = hi;
    else {
        w = (int64_t)r;
        if (w < lo) w = lo;
        if (w > hi) w = hi;
    }
    *out = w;
    return 1;
}

int eigs_fti_round_clamp_u64(double x, uint64_t lo, uint64_t hi, uint64_t *out) {
    if (lo > hi || isnan(x)) return 0;
    double r = round(x);
    uint64_t w;
    if (r < 0.0) w = lo;
    else if (r >= 0x1p64) w = hi;
    else {
        w = (uint64_t)r;
        if (w < lo) w = lo;
        if (w > hi) w = hi;
    }
    *out = w;
    return 1;
}

int eigs_fti_trunc_checked_i64(double x, int64_t lo, int64_t hi, int64_t *out) {
    /* No binary64 value lies strictly between INT64_MIN-1 and INT64_MIN. */
    if (lo > hi || !isfinite(x) || x < -0x1p63 || x >= 0x1p63) return 0;
    int64_t w = (int64_t)x;
    if (w < lo || w > hi) return 0;
    *out = w;
    return 1;
}

int eigs_fti_trunc_checked_u64(double x, uint64_t lo, uint64_t hi, uint64_t *out) {
    /* Negative fractions above -1 truncate to unsigned zero. */
    if (lo > hi || !isfinite(x) || x <= -1.0 || x >= 0x1p64) return 0;
    uint64_t w = (uint64_t)x;
    if (w < lo || w > hi) return 0;
    *out = w;
    return 1;
}
