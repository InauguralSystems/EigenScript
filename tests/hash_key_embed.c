/* hash_key_embed.c -- #3112: the process hash key at the embedding seam.
 *
 * Built by `make embed-smoke` against the amalgamation with EIGS_TEST_HOOKS,
 * linked with tests/fsync_test_hook.c, whose entropy hook fails while
 * EIGS_TEST_ENTROPY=fail. Checks, in order, in one process:
 *   1. entropy failure: eigs_open and eigs_state_new return NULL; no abort.
 *   2. the host supplies a key (the freestanding flow): eigs_open works and
 *      dictionaries and module-free programs run.
 *   3. the key is fixed: a second eigs_set_hash_key returns -1, as does NULL.
 * Prints PASS:/FAIL: lines and exits nonzero on any failure. */
#include "eigs_embed.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void check(int cond, const char *what) {
    printf("%s: %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) failures++;
}

int main(void) {
    setenv("EIGS_TEST_ENTROPY", "fail", 1);
    check(eigs_open() == NULL, "eigs_open returns NULL when entropy fails");
    check(eigs_state_new() == NULL, "eigs_state_new returns NULL when entropy fails");
    check(eigs_set_hash_key(NULL) == -1, "eigs_set_hash_key refuses NULL");

    static const unsigned char key[16] = {
        0x31, 0x12, 0xa5, 0x5a, 0x01, 0x23, 0x45, 0x67,
        0x89, 0xab, 0xcd, 0xef, 0xfe, 0xdc, 0xba, 0x98,
    };
    check(eigs_set_hash_key(key) == 0, "a host-supplied key is accepted before the first state");
    EigsState *st = eigs_open();
    check(st != NULL, "eigs_open succeeds with the host key while OS entropy still fails");
    if (st) {
        EigsValue *v = eigs_eval_string(
            "d is {}\n"
            "i is 0\n"
            "loop while i < 500:\n"
            "    d[\"k\" + (str of i)] is i\n"
            "    i is i + 1\n"
            "local_total is d[\"k499\"] + (len of (keys of d))\n"
            "local_total\n");
        check(v != NULL && !eigs_has_error() && eigs_value_as_num(v) == 999.0,
              "a program runs under the host key");
        if (v) eigs_value_release(v);
    }
    check(eigs_set_hash_key(key) == -1, "the key cannot change once a state exists");
    if (st) eigs_close(st);
    check(eigs_set_hash_key(key) == -1, "the key stays fixed after the last state closes");
    printf("HASH_KEY_EMBED: %d failed\n", failures);
    return failures ? 1 : 0;
}
