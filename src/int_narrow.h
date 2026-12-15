/* #2639: checked integer narrowing.
 *
 * EIGS_NARROW(T, x) converts the integer x to the integer type T when x's
 * value fits T, and otherwise refuses through eigs_narrow_refuse, which names
 * the expression and the site and aborts. A value that does not fit is a
 * broken invariant of the caller, never a program's fault: a site that can
 * meet an out-of-range value from a program checks it first and raises.
 *
 * __builtin_add_overflow(x, 0, &out) computes x + 0 in infinite precision and
 * reports whether the result fits out's type, for any mix of widths and
 * signedness. When the compiler can bound x (two bytes composed into a
 * uint16_t, say) it folds the check away. */
#ifndef EIGS_INT_NARROW_H
#define EIGS_INT_NARROW_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* Keep the refusal path available to standalone tools and libc tests. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn, cold))
#endif
static inline void eigs_narrow_refuse(const char *what, const char *file, int line) {
    fprintf(stderr, "EigenScript FATAL: %s:%d: %s does not fit\n",
            file, line, what);
    abort();
}

#define EIGS_NARROW(T, x) \
    __extension__ ({ \
        T _eigs_nw_out; \
        if (__builtin_add_overflow((x), 0, &_eigs_nw_out)) \
            eigs_narrow_refuse(#T " from " #x, __FILE__, __LINE__); \
        _eigs_nw_out; \
    })

/* The bit operations and machine encodings consume two's-complement
 * patterns. Form the unsigned residue without narrowing a negative value. */
static inline uint64_t eigs_i64_bits(int64_t x) {
    return x < 0 ? UINT64_MAX - EIGS_NARROW(uint64_t, -(x + 1))
                 : EIGS_NARROW(uint64_t, x);
}

static inline uint32_t eigs_i32_bits(int32_t x) {
    return x < 0 ? UINT32_MAX - EIGS_NARROW(uint32_t, -(x + 1))
                 : EIGS_NARROW(uint32_t, x);
}

/* Strings store raw bytes even when plain char is signed. Copy their object
 * representation in either direction, including the high bit. */
static inline unsigned char eigs_char_byte(char c) {
    unsigned char byte;
    __builtin_memcpy(&byte, &c, 1);
    return byte;
}

static inline char eigs_byte_char(unsigned char byte) {
    char c;
    __builtin_memcpy(&c, &byte, 1);
    return c;
}

#endif
