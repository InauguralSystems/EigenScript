/*
 * Trace-tape reader fuzz target (#2752): each input's bytes are handed to
 * eigs_set_replay_tape as a replay tape. When the tape installs, a fixed
 * program calls the nondeterministic builtins, which then take their values
 * from the tape instead of their live sources. Build: `make fuzz-targets`
 * (fuzz/fuzz_tape_stdin) or `make fuzz-libfuzzer-targets`
 * (fuzz/fuzz_tape_libfuzzer). Seeds: fuzz/corpus_tape/, tapes recorded with
 * EIGS_TRACE from fuzz/tape_program.eigs, which must be byte-identical to
 * PROGRAM below (`bash fuzz/run_fuzz.sh --target tape` checks it).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char PROGRAM[] =
    "try:\n"
    "    a is random of null\n"
    "    b is random_int of [1, 1000]\n"
    "    c is random_hex of 8\n"
    "    d is random_normal of [3, 1.0]\n"
    "    e is clock_unix of null\n"
    "    f is monotonic_ms of null\n"
    "    g is monotonic_ns of null\n"
    "    h is env_get of \"HOME\"\n"
    "    i is file_exists of \"fuzz\"\n"
    "    j is is_dir of \"fuzz\"\n"
    "    k is args of null\n"
    "    print of [a, b, c, d, e, f, g, h, i, j, k]\n"
    "catch fuzz_e:\n"
    "    print of fuzz_e\n";

/* `fuzz_tape_stdin --print-program` prints PROGRAM, so the smoke can check
 * that the seed tapes' program (fuzz/tape_program.eigs) is still this one. */
static void fuzz_tape_init(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--print-program") == 0) {
        fputs(PROGRAM, stdout);
        exit(0);
    }
}
#define FUZZ_INIT_HOOK fuzz_tape_init
#include "fuzz_embed_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > 65536) return 0;
    EigsState *st = fuzz_embed_open();
    if (!st) return 0;
    if (eigs_set_replay_tape((const char *)data, size, 0))
        fuzz_embed_eval(PROGRAM);
    eigs_clear_error();
    eigs_close(st);   /* the last state closing shuts the replay reader */
    return 0;
}
