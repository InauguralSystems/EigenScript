/* #1763: the three double-to-integer policies. Keep their conversion bodies
 * together here so the conversion census/gate can name one header.
 * GCC/Clang statement expressions preserve the destination type and evaluate
 * each argument once. Ordinary 8/16/32/64-bit integer types are supported. */
#ifndef EIGS_FLOAT_INT_H
#define EIGS_FLOAT_INT_H

#include <limits.h>
#include <math.h>
#include <stdint.h>

#define EIGS_FTI_SIGNED(T) ((T)-1 < (T)1)
#define EIGS_FTI_MAX(T) \
    ((T)(UINT64_MAX >> (64 - sizeof(T) * CHAR_BIT + EIGS_FTI_SIGNED(T))))
#define EIGS_FTI_MIN(T) \
    (EIGS_FTI_SIGNED(T) ? (T)(-EIGS_FTI_MAX(T) - 1) : (T)0)
/* The upper endpoint is exclusive. Never compare against (double)INT64_MAX
 * or (double)UINT64_MAX: those round up to these powers of two. */
#define EIGS_FTI_UPPER(T) \
    (sizeof(T) == 8 ? (EIGS_FTI_SIGNED(T) ? 0x1p63 : 0x1p64) \
                    : (double)EIGS_FTI_MAX(T) + 1.0)
#define EIGS_FTI_LOWER(T) \
    (EIGS_FTI_SIGNED(T) ? -EIGS_FTI_UPPER(T) : 0.0)
#define EIGS_FTI_TYPES(T, out) \
    _Static_assert(CHAR_BIT == 8 && \
                   (sizeof(T) == 1 || sizeof(T) == 2 || \
                    sizeof(T) == 4 || sizeof(T) == 8) && \
                   __builtin_classify_type((T)0) == 1 && \
                   !__builtin_types_compatible_p(T, _Bool), \
                   "float-to-int requires an 8/16/32/64-bit integer type"); \
    _Static_assert(__builtin_types_compatible_p(__typeof__(out), T *), \
                   "float-to-int out must have type T *")

#define FLOAT_TO_INT_EXACT(x, T, out) \
    __extension__ ({ \
        EIGS_FTI_TYPES(T, out); \
        double _eigs_fe_x = (x); \
        T *_eigs_fe_out = (out); \
        int _eigs_fe_ok = 0; \
        if (isfinite(_eigs_fe_x) && \
            _eigs_fe_x >= EIGS_FTI_LOWER(T) && \
            _eigs_fe_x < EIGS_FTI_UPPER(T) && \
            floor(_eigs_fe_x) == _eigs_fe_x) { \
            *_eigs_fe_out = (T)_eigs_fe_x; \
            _eigs_fe_ok = 1; \
        } \
        _eigs_fe_ok; \
    })

#define FLOAT_TO_INT_ROUND_CLAMP(x, T, out) \
    __extension__ ({ \
        EIGS_FTI_TYPES(T, out); \
        double _eigs_fr_x = (x); \
        T *_eigs_fr_out = (out); \
        int _eigs_fr_ok = 0; \
        if (!isnan(_eigs_fr_x)) { \
            double _eigs_fr_r = round(_eigs_fr_x); \
            if (_eigs_fr_r < EIGS_FTI_LOWER(T)) \
                *_eigs_fr_out = EIGS_FTI_MIN(T); \
            else if (_eigs_fr_r >= EIGS_FTI_UPPER(T)) \
                *_eigs_fr_out = EIGS_FTI_MAX(T); \
            else \
                *_eigs_fr_out = (T)_eigs_fr_r; \
            _eigs_fr_ok = 1; \
        } \
        _eigs_fr_ok; \
    })

#define FLOAT_TO_INT_TRUNC_CHECKED(x, T, out) \
    __extension__ ({ \
        EIGS_FTI_TYPES(T, out); \
        double _eigs_ft_x = (x); \
        T *_eigs_ft_out = (out); \
        int _eigs_ft_ok = 0; \
        /* For signed 64-bit T, no double lies between MIN-1 and MIN. */ \
        if (isfinite(_eigs_ft_x) && \
            ((sizeof(T) == 8 && EIGS_FTI_SIGNED(T)) \
                ? _eigs_ft_x >= EIGS_FTI_LOWER(T) \
                : _eigs_ft_x > EIGS_FTI_LOWER(T) - 1.0) && \
            _eigs_ft_x < EIGS_FTI_UPPER(T)) { \
            *_eigs_ft_out = (T)_eigs_ft_x; \
            _eigs_ft_ok = 1; \
        } \
        _eigs_ft_ok; \
    })

/* Compare integer constant bounds without the usual signed/unsigned promotion
 * trap (e.g. -1 <= UINT64_MAX). No bound is converted to double. */
#define EIGS_FTI_NONNEG(a) ((a) > 0 || (a) == 0)
/* Check in the constant's original type before any uint64_t cast. A wider
 * constant must not wrap into an apparently valid bound. */
#define EIGS_FTI_FITS64(a) \
    (EIGS_FTI_NONNEG(a) ? (a) <= UINT64_MAX : (a) >= INT64_MIN)
#define EIGS_FTI_LE(a, b) \
    (EIGS_FTI_NONNEG(a) != EIGS_FTI_NONNEG(b) ? EIGS_FTI_NONNEG(b) \
        : (uint64_t)(a) <= (uint64_t)(b))
/* Unsigned subtraction handles even [INT64_MIN, INT64_MAX] without overflow
 * and avoids tautological unsigned >= 0 comparisons in instantiated macros. */
#define EIGS_FTI_CONTAINS(value, lo, hi) \
    ((uint64_t)(value) - (uint64_t)(lo) <= (uint64_t)(hi) - (uint64_t)(lo))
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
        EIGS_FTI_TYPES(T, out); \
        EIGS_FTI_RANGE(T, lo, hi); \
        T *_eigs_fer_out = (out), _eigs_fer_value; \
        int _eigs_fer_ok = FLOAT_TO_INT_EXACT(x, T, &_eigs_fer_value); \
        if (_eigs_fer_ok) { \
            _eigs_fer_ok = EIGS_FTI_CONTAINS(_eigs_fer_value, lo, hi); \
            if (_eigs_fer_ok) *_eigs_fer_out = _eigs_fer_value; \
        } \
        _eigs_fer_ok; \
    })

#define FLOAT_TO_INT_TRUNC_CHECKED_RANGE(x, T, lo, hi, out) \
    __extension__ ({ \
        EIGS_FTI_TYPES(T, out); \
        EIGS_FTI_RANGE(T, lo, hi); \
        T *_eigs_ftr_out = (out), _eigs_ftr_value; \
        int _eigs_ftr_ok = FLOAT_TO_INT_TRUNC_CHECKED(x, T, &_eigs_ftr_value); \
        if (_eigs_ftr_ok) { \
            _eigs_ftr_ok = EIGS_FTI_CONTAINS(_eigs_ftr_value, lo, hi); \
            if (_eigs_ftr_ok) *_eigs_ftr_out = _eigs_ftr_value; \
        } \
        _eigs_ftr_ok; \
    })

#define FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, T, lo, hi, out) \
    __extension__ ({ \
        EIGS_FTI_TYPES(T, out); \
        _Static_assert(__builtin_types_compatible_p(__typeof__(lo), T) && \
                       __builtin_types_compatible_p(__typeof__(hi), T), \
                       "float-to-int runtime bounds must have type T"); \
        /* x is evaluated before the order test, so a refused call \
           (lo > hi) still evaluates every argument exactly once. */ \
        double _eigs_fb_x = (x); \
        T _eigs_fb_lo = (lo), _eigs_fb_hi = (hi); \
        T *_eigs_fb_out = (out), _eigs_fb_value; \
        int _eigs_fb_ok = 0; \
        if (_eigs_fb_lo <= _eigs_fb_hi) { \
            _eigs_fb_ok = FLOAT_TO_INT_ROUND_CLAMP(_eigs_fb_x, T, &_eigs_fb_value); \
            if (_eigs_fb_ok) { \
                if (_eigs_fb_value < _eigs_fb_lo) _eigs_fb_value = _eigs_fb_lo; \
                if (_eigs_fb_value > _eigs_fb_hi) _eigs_fb_value = _eigs_fb_hi; \
                *_eigs_fb_out = _eigs_fb_value; \
            } \
        } \
        _eigs_fb_ok; \
    })

#define FLOAT_TO_INT_ROUND_CLAMP_RANGE(x, T, lo, hi, out) \
    __extension__ ({ \
        EIGS_FTI_RANGE(T, lo, hi); \
        FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, T, (T)(lo), (T)(hi), out); \
    })

#endif /* EIGS_FLOAT_INT_H */
