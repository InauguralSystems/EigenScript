/*
 * Shared per-input lifecycle for the fuzz targets that drive the runtime
 * through the embed API (fuzz_json.c, fuzz_tape.c, fuzz_embed.c; #2752).
 *
 * Each input opens its own EigsState and closes it before returning, so
 * nothing one input binds can reach the next one, and every allocation an
 * input makes is either freed by eigs_close or reported by LeakSanitizer at
 * exit. The program target (fuzz_eigenscript.c) keeps one process-lifetime
 * state instead because it drives the internal pipeline directly.
 *
 * The same two positive controls as the program target are compiled in and
 * bound only by their switches, which `fuzz/run_fuzz.sh --plant-leak` and
 * `--plant-ubsan` set: a dict whose only pointer is dropped, and a signed
 * overflow. A fuzzing run never sets either.
 *
 * Every one of these targets is linked with the stdin driver
 * (fuzz/fuzz_stdin.c) for the CI smoke and with libFuzzer for long runs.
 */
#ifndef FUZZ_EMBED_COMMON_H
#define FUZZ_EMBED_COMMON_H

#include "../src/eigs_embed.h"
#include "../src/eigenscript.h"
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* A target may define FUZZ_INIT_HOOK(argc, argv) before including this file
 * to read its own command-line switches (fuzz_tape.c's --print-program). */
int LLVMFuzzerInitialize(int *argc, char ***argv) {
    (void)argc; (void)argv;
#ifdef FUZZ_INIT_HOOK
    FUZZ_INIT_HOOK(*argc, *argv);
#endif
    srand(0);
    return 0;
}

static void fuzz_embed_plants(void) {
    if (getenv("EIGS_FUZZ_LEAK_PLANT"))
        (void)make_dict(4);
    if (getenv("EIGS_FUZZ_UBSAN_PLANT")) {
        volatile int value = INT_MAX;
        value += 1;
        (void)value;
    }
}

/* Open the input's state and arm the same loop budget the program target
 * arms: a program from the input may loop forever, and libFuzzer would file
 * that as a timeout. NULL when the state cannot open. */
static EigsState *fuzz_embed_open(void) {
    EigsState *st = eigs_open();
    if (!st) return NULL;
    g_sandbox_loop_max = 200000;
    g_sandbox_cap_hit = 0;
    g_loop_iterations = 0;
    g_sandbox_loop_iterations = 0;
    g_loop_backedge_count = 0;
    fuzz_embed_plants();
    return st;
}

/* Run a fixed program in the input's state and drop its result. */
static void fuzz_embed_eval(const char *program) {
    EigsValue *r = eigs_eval_string(program);
    if (r) eigs_value_release(r);
    eigs_clear_error();
}

#endif
