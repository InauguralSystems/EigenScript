/*
 * Embed API fuzz target (#2752): each input is EigenScript source run with
 * eigs_eval_string in a fresh state that has a host function registered with
 * eigs_register_function. The seeds call `fuzz_host`, which reads its
 * argument through the value API and builds its result through it, and the
 * target reads the global `fuzz_out` back after the run.
 *
 * API functions covered: eigs_open, eigs_close, eigs_register_function,
 * eigs_eval_string, eigs_get_global, eigs_set_global, eigs_value_type,
 * eigs_value_as_num, eigs_value_as_string_len, eigs_value_list_len,
 * eigs_value_list_get, eigs_value_list_append, eigs_value_release,
 * eigs_value_new_* (num, string, list), eigs_has_error,
 * eigs_last_error_message, eigs_clear_error.
 *
 * Build: `make fuzz-targets` (fuzz/fuzz_embed_stdin) or
 * `make fuzz-libfuzzer-targets` (fuzz/fuzz_embed_libfuzzer).
 * Seeds: fuzz/corpus_embed/.
 */
#include "fuzz_embed_common.h"
#include <stdio.h>

/* Returns a value whose kind depends on the argument's: a number doubles, a
 * string becomes its length, a list becomes [its length, its first element
 * or "two"], null and anything else becomes the string "host". */
static EigsValue *fuzz_host(EigsValue *arg) {
    if (!arg) return eigs_value_new_string("host");
    switch (eigs_value_type(arg)) {
    case EIGS_TYPE_NUM:
        return eigs_value_new_num(eigs_value_as_num(arg) * 2);
    case EIGS_TYPE_STR: {
        size_t len = 0;
        (void)eigs_value_as_string_len(arg, &len);
        return eigs_value_new_num((double)len);
    }
    case EIGS_TYPE_LIST: {
        int n = eigs_value_list_len(arg);
        EigsValue *first = n > 0 ? eigs_value_list_get(arg, 0) : NULL;
        EigsValue *l = eigs_value_new_list(2);
        EigsValue *a = eigs_value_new_num(n), *b = eigs_value_new_string("two");
        eigs_value_list_append(l, a);
        eigs_value_list_append(l, first ? first : b);
        if (first) eigs_value_release(first);
        eigs_value_release(a);
        eigs_value_release(b);
        return l;
    }
    default:
        return eigs_value_new_string("host");
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > 65536) return 0;
    char *src = malloc(size + 1);
    if (!src) return 0;
    memcpy(src, data, size);
    src[size] = '\0';
    EigsState *st = fuzz_embed_open();
    if (st && eigs_register_function("fuzz_host", fuzz_host) == 0) {
        EigsValue *seed = eigs_value_new_num(21);
        eigs_set_global("fuzz_in", seed);
        eigs_value_release(seed);
        EigsValue *r = eigs_eval_string(src);
        if (r) eigs_value_release(r);
        if (eigs_has_error()) {
            const char *msg = eigs_last_error_message();
            if (msg) fprintf(stderr, "error: %s\n", msg);
            eigs_clear_error();
        }
        EigsValue *out = eigs_get_global("fuzz_out");
        if (out) {
            (void)eigs_value_type(out);
            eigs_value_release(out);
        }
    }
    if (st) eigs_close(st);
    free(src);
    return 0;
}
