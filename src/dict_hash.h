/* Private runtime and tape plumbing. Never expose the key as a Value. */
#ifndef EIGS_DICT_HASH_H
#define EIGS_DICT_HASH_H
#include "int_narrow.h"
#include <stdint.h>
#include <string.h>

void dict_hash_snapshot(uint64_t key[2]);
void dict_hash_replay(const uint64_t key[2]);

/* The tape uses two fixed-width words, independent of host byte order. */
static inline int dict_hash_parse(const char *s, uint64_t key[2]) {
    if (!s || strlen(s) != 32) return 0;
    for (int i = 0; i < 2; i++) {
        uint64_t word = 0;
        for (int j = 0; j < 16; j++) {
            char c = *s++;
            if (c >= '0' && c <= '9') word = word * 16 + EIGS_NARROW(uint64_t, c - '0');
            else if (c >= 'a' && c <= 'f') word = word * 16 + EIGS_NARROW(uint64_t, c - 'a' + 10);
            else return 0;
        }
        key[i] = word;
    }
    return 1;
}
#endif
