// Compile once per kernel with -DFUNCTION=sin etc. Define BINARY for pow and atan2.
#include <math.h>
#include <mpfr.h>
#include <stdint.h>
#include <stdio.h>

#define CONCAT_(a, b) a##b
#define CONCAT(a, b) CONCAT_(a, b)
#define kernel CONCAT(cr_, FUNCTION)
#define reference CONCAT(mpfr_, FUNCTION)
#ifdef BINARY
extern double kernel(double, double);
#else
extern double kernel(double);
#endif

static double sample(void) {
    static uint64_t state = 1854;
    union { uint64_t bits; double value; } x;
    do {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        x.bits = state;
    } while (!isfinite(x.value));
    return x.value;
}

int main(void) {
    mpfr_t a, b, r;
    mpfr_inits2(53, a, b, r, (mpfr_ptr)0);
    // Round directly to binary64, including the reduced precision at underflow.
    if (mpfr_set_emin(-1073) || mpfr_set_emax(1024)) return 2;
    int misses = 0, large = 0;
    int seen[2047] = {0};
    for (int i = 0; i < 10000000; ++i) {
        double x = sample();
        double y = sample();
        union { double value; uint64_t bits; } input = {x};
        seen[(input.bits >> 52) & 2047] = 1;
        large += fabs(x) > 1.6e6;
        mpfr_set_d(a, x, MPFR_RNDN);
#ifdef BINARY
        double got = kernel(x, y);
        mpfr_set_d(b, y, MPFR_RNDN);
        int inexact = reference(r, a, b, MPFR_RNDN);
#else
        double got = kernel(x);
        int inexact = reference(r, a, MPFR_RNDN);
#endif
        mpfr_subnormalize(r, inexact, MPFR_RNDN);
        double want = mpfr_get_d(r, MPFR_RNDN);
        // NaN payload is unspecified. Signed zeros must agree.
        if (!(isnan(got) && isnan(want)) &&
            (got != want || signbit(got) != signbit(want))) {
            if (misses++ < 3)
                fprintf(stderr, "%a %a got %a expected %a\n", x, y, got, want);
        }
        if (i < 1000000 && fwrite(&got, sizeof got, 1, stdout) != 1) return 2;
    }
    if (fflush(stdout)) return 2;
    mpfr_clears(a, b, r, (mpfr_ptr)0);
    for (int i = 0; i < 2047; ++i)
        if (!seen[i]) return 2;
    fprintf(stderr, "%d misses, %d large\n", misses, large);
    return misses != 0;
}
