/*
 * JSON fuzz target (#2752): each input's bytes are the string json_decode
 * reads. A decoded value is encoded again and decoded once more, so the
 * encoder sees every shape the decoder can build. Build: `make fuzz-targets`
 * (stdin driver, fuzz/fuzz_json_stdin) or `make fuzz-libfuzzer-targets`
 * (fuzz/fuzz_json_libfuzzer). Seeds: fuzz/corpus_json/.
 */
#include "fuzz_embed_common.h"

static const char *PROGRAM =
    "try:\n"
    "    fuzz_v is json_decode of fuzz_input\n"
    "    fuzz_s is json_encode of fuzz_v\n"
    "    fuzz_w is json_decode of fuzz_s\n"
    "catch fuzz_e:\n"
    "    fuzz_v is null\n";

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size > 65536) return 0;
    EigsState *st = fuzz_embed_open();
    if (!st) return 0;
    EigsValue *input = eigs_value_new_string_len((const char *)data, size);
    if (input && eigs_set_global("fuzz_input", input) == 0)
        fuzz_embed_eval(PROGRAM);
    if (input) eigs_value_release(input);
    eigs_close(st);
    return 0;
}
