/* #1763: typed integer wrappers for the out-of-line double-to-integer cores.
 * GCC/Clang statement expressions evaluate each argument once. Ordinary
 * 8/16/32/64-bit integers (including enum types) are supported. */
#ifndef EIGS_FLOAT_INT_H
#define EIGS_FLOAT_INT_H

#include "int_narrow.h"
#include <limits.h>
#include <math.h>
#include <stdint.h>

int eigs_fti_exact_i64(double x, int64_t lo, int64_t hi, int64_t *out);
int eigs_fti_exact_u64(double x, uint64_t lo, uint64_t hi, uint64_t *out);
int eigs_fti_round_clamp_i64(double x, int64_t lo, int64_t hi, int64_t *out);
int eigs_fti_round_clamp_u64(double x, uint64_t lo, uint64_t hi, uint64_t *out);
int eigs_fti_trunc_checked_i64(double x, int64_t lo, int64_t hi, int64_t *out);
int eigs_fti_trunc_checked_u64(double x, uint64_t lo, uint64_t hi, uint64_t *out);

/* Select integer constant expressions, including for compatible enums.
 * GCC overflow builtins require a non-enum result pointer. */
#define EIGS_FTI_SELECT(T, bound) _Generic(*(T *)0, \
    char: bound(char, CHAR), signed char: bound(signed char, SCHAR), \
    unsigned char: bound(unsigned char, UCHAR), short: bound(short, SHRT), \
    unsigned short: bound(unsigned short, USHRT), int: bound(int, INT), \
    unsigned int: bound(unsigned int, UINT), long: bound(long, LONG), \
    unsigned long: bound(unsigned long, ULONG), long long: bound(long long, LLONG), \
    unsigned long long: bound(unsigned long long, ULLONG))
#define EIGS_FTI_ZERO(type, prefix) (type){0}
#define EIGS_FTI_LIMIT(type, prefix) prefix##_MAX
#define EIGS_FTI_MAX(T) EIGS_FTI_SELECT(T, EIGS_FTI_LIMIT)
#define EIGS_FTI_SIGNED(T) (EIGS_FTI_MAX(T) >> (sizeof(T) * CHAR_BIT - 1) == 0)
#define EIGS_FTI_MIN(T) \
    __builtin_choose_expr(EIGS_FTI_SIGNED(T), -EIGS_FTI_MAX(T) - 1, 0)
#define EIGS_FTI_TYPES(T, out) \
    _Static_assert(CHAR_BIT == 8 && \
                   (sizeof(T) == 1 || sizeof(T) == 2 || \
                    sizeof(T) == 4 || sizeof(T) == 8) && \
                   __builtin_classify_type(*(T *)0) == 1 && \
                   __builtin_types_compatible_p(T *, __typeof__(EIGS_FTI_SELECT(T, EIGS_FTI_ZERO)) *), \
                   "float-to-int requires an 8/16/32/64-bit integer type"); \
    _Static_assert(__builtin_types_compatible_p(__typeof__(out), T *), \
                   "float-to-int out must have type T *")

/* Capture T before declaring temporaries. The core checks/clamps in W, then
 * this wrapper narrows an integer already inside the destination's bounds.
 * Both branches contain integer conversions only; no site TU compiles a
 * floating-to-integer conversion on behalf of a helper. */
#define EIGS_FTI_CALL(rule, x, T, lo, hi, out) \
    __extension__ ({ \
        typedef T _eigs_fw_type; \
        EIGS_FTI_TYPES(_eigs_fw_type, out); \
        typedef __typeof__(EIGS_FTI_SELECT(T, EIGS_FTI_ZERO)) _eigs_fw_integer; \
        double _eigs_fw_x = (x); \
        _eigs_fw_type _eigs_fw_lo = (lo), _eigs_fw_hi = (hi); \
        _eigs_fw_type *_eigs_fw_out = (out); \
        int _eigs_fw_ok; \
        if (EIGS_FTI_SIGNED(_eigs_fw_type)) { \
            int64_t _eigs_fw_w; \
            _eigs_fw_ok = eigs_fti_##rule##_i64(_eigs_fw_x, \
                EIGS_NARROW(int64_t, _eigs_fw_lo), EIGS_NARROW(int64_t, _eigs_fw_hi), &_eigs_fw_w); \
            if (_eigs_fw_ok) *_eigs_fw_out = EIGS_NARROW(_eigs_fw_integer, _eigs_fw_w); \
        } else { \
            uint64_t _eigs_fw_w; \
            _eigs_fw_ok = eigs_fti_##rule##_u64(_eigs_fw_x, \
                EIGS_NARROW(uint64_t, _eigs_fw_lo), EIGS_NARROW(uint64_t, _eigs_fw_hi), &_eigs_fw_w); \
            if (_eigs_fw_ok) *_eigs_fw_out = EIGS_NARROW(_eigs_fw_integer, _eigs_fw_w); \
        } \
        _eigs_fw_ok; \
    })

#define FLOAT_TO_INT_EXACT(x, T, out) \
    EIGS_FTI_CALL(exact, x, T, EIGS_FTI_MIN(T), EIGS_FTI_MAX(T), out)
#define FLOAT_TO_INT_ROUND_CLAMP(x, T, out) \
    EIGS_FTI_CALL(round_clamp, x, T, EIGS_FTI_MIN(T), EIGS_FTI_MAX(T), out)
#define FLOAT_TO_INT_TRUNC_CHECKED(x, T, out) \
    EIGS_FTI_CALL(trunc_checked, x, T, EIGS_FTI_MIN(T), EIGS_FTI_MAX(T), out)

/* Compare integer constant bounds without the usual signed/unsigned promotion
 * trap (e.g. -1 <= UINT64_MAX). No bound is converted to double. */
#define EIGS_FTI_NONNEG(a) ((a) > 0 || (a) == 0)
/* Reject wider constants first. Masking to 64 bits orders same-sign
 * bounds by their residues, including negative signed limits. */
#define EIGS_FTI_FITS64(a) \
    (EIGS_FTI_NONNEG(a) ? (a) <= UINT64_MAX : (a) >= INT64_MIN)
#define EIGS_FTI_LE(a, b) \
    (EIGS_FTI_NONNEG(a) != EIGS_FTI_NONNEG(b) ? EIGS_FTI_NONNEG(b) \
        : ((a) & UINT64_MAX) <= ((b) & UINT64_MAX))
#define EIGS_FTI_RANGE(T, lo, hi) \
    /* GCC warns on valid constant assertions such as 0 <= UINT64_MAX. */ \
    _Pragma("GCC diagnostic push") \
    _Pragma("GCC diagnostic ignored \"-Wtype-limits\"") \
    _Static_assert(__builtin_classify_type(lo) == 1 && \
                   __builtin_classify_type(hi) == 1 && \
                   EIGS_FTI_FITS64(lo) && EIGS_FTI_FITS64(hi) && \
                   EIGS_FTI_LE(EIGS_FTI_MIN(T), lo) && \
                   EIGS_FTI_LE(lo, hi) && \
                   EIGS_FTI_LE(hi, EIGS_FTI_MAX(T)), \
                   "float-to-int range requires T_MIN <= lo <= hi <= T_MAX"); \
    _Pragma("GCC diagnostic pop")

#define FLOAT_TO_INT_EXACT_RANGE(x, T, lo, hi, out) \
    __extension__ ({ \
        EIGS_FTI_RANGE(T, lo, hi); \
        EIGS_FTI_CALL(exact, x, T, lo, hi, out); \
    })
#define FLOAT_TO_INT_TRUNC_CHECKED_RANGE(x, T, lo, hi, out) \
    __extension__ ({ \
        EIGS_FTI_RANGE(T, lo, hi); \
        EIGS_FTI_CALL(trunc_checked, x, T, lo, hi, out); \
    })
#define FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, T, lo, hi, out) \
    __extension__ ({ \
        _Static_assert(__builtin_types_compatible_p(__typeof__(lo), T) && \
                       __builtin_types_compatible_p(__typeof__(hi), T), \
                       "float-to-int runtime bounds must have type T"); \
        EIGS_FTI_CALL(round_clamp, x, T, lo, hi, out); \
    })
#define FLOAT_TO_INT_ROUND_CLAMP_RANGE(x, T, lo, hi, out) \
    __extension__ ({ \
        EIGS_FTI_RANGE(T, lo, hi); \
        EIGS_FTI_CALL(round_clamp, x, T, lo, hi, out); \
    })

#endif /* EIGS_FLOAT_INT_H */
