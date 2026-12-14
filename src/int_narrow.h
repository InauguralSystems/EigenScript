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

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn, cold))
#endif
void eigs_narrow_refuse(const char *what, const char *file, int line);

#define EIGS_NARROW(T, x) \
    __extension__ ({ \
        T _eigs_nw_out; \
        if (__builtin_add_overflow((x), 0, &_eigs_nw_out)) \
            eigs_narrow_refuse(#T " from " #x, __FILE__, __LINE__); \
        _eigs_nw_out; \
    })

#endif
