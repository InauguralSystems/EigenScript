/* #1763: call the production readers directly. No display, clock or network
 * is required, even for the framebuffer and fetch timeout boundaries. */
#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include "vm_internal.h"
#include "ext_gfx.c"
#include "ext_http.c"

int main(void) {
    /* The comparison must preserve the sign of fractions and compare in
     * integer space when the integer is too large to represent in double. */
    assert(eigs_cmp_int_float(0, -0.5) == 1);
    assert(eigs_cmp_int_float(0, 0.5) == -1);
    /* The first integer above 2^53 and its negative both round to
     * the adjacent power of two. Ties in either direction are ordered. */
    const int64_t edge = INT64_C(9007199254740992);
    assert(eigs_cmp_int_float(edge, 0x1p53) == 0);
    assert(eigs_cmp_int_float(edge + 1, 0x1p53) == 1);
    assert(eigs_cmp_int_float(edge + 2, 0x1p53 + 2) == 0);
    assert(eigs_cmp_int_float(edge + 3, 0x1p53 + 4) == -1);
    assert(eigs_cmp_int_float(-edge - 1, -0x1p53) == -1);
    assert(eigs_cmp_int_float(-edge - 3, -0x1p53 - 4) == 1);
    assert(eigs_cmp_int_float(INT64_MIN, -0x1p63) == 0);
    assert(eigs_cmp_int_float(INT64_MIN, nextafter(-0x1p63, -INFINITY)) == 1);
    assert(eigs_cmp_int_float(INT64_MAX, nextafter(0x1p63, 0)) == 1);
    assert(eigs_cmp_int_float(INT64_MAX, 0x1p63) == -1);
    assert(eigs_cmp_int_float(0, NAN) == 2);
    assert(eigs_cmp_int_float(0, INFINITY) == -1);
    assert(eigs_cmp_int_float(0, -INFINITY) == 1);

    /* Raw iterator metadata must fit before truncation. */
    int i;
    assert(vm_iter_index(slot_from_f64(-1.75), &i) && i == -1);
    assert(vm_iter_index(slot_from_f64(1.75), &i) && i == 1);
    assert(vm_iter_index(slot_from_f64(INT_MAX), &i) && i == INT_MAX);
    assert(!vm_iter_index(slot_from_f64(INT_MAX + 0.5), &i) && i == INT_MAX);
    assert(vm_iter_index(slot_from_f64(INT_MIN), &i) && i == INT_MIN);
    assert(!vm_iter_index(slot_from_f64(INT_MIN - 0.5), &i) && i == INT_MIN);

    long ms;
    assert(fetch_timeout_ms(0.001, &ms) && ms == 1);
    assert(fetch_timeout_ms(0.0011, &ms) && ms == 2);
    assert(fetch_timeout_ms(300, &ms) && ms == 300000);
    assert(!fetch_timeout_ms(nextafter(300, INFINITY), &ms) && ms == 300000);
    assert(!fetch_timeout_ms(nextafter(0.001, 0), &ms) && ms == 300000);
    assert(!fetch_timeout_ms(NAN, &ms) && ms == 300000);

    /* At a source boundary, a pixel centre belongs to the preceding cell. */
    int64_t j;
    assert(gfx_fb_source_index(1, 0, 0.5, 3, &j) && j == 2);
    assert(gfx_fb_source_index(1, 0, 1.5, 3, &j) && j == 0);
    assert(gfx_fb_source_index(1, 0, nextafter(1.5, 0), 3, &j) && j == 1);
    assert(!gfx_fb_source_index(1, 0, 0.5, 2, &j) && j == 1);
    assert(!gfx_fb_source_index(1, 1.5, 1, 2, &j) && j == 1);
    assert(!gfx_fb_source_index(1, 0, 1e-300, 2, &j) && j == 1);
    assert(AUDIO_MAX_DEVICE_RATE == INT_MAX / 30);
    puts("PASS: checked truncation at runtime boundaries");
    return 0;
}
