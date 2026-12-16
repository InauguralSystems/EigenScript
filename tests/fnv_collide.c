/* fnv_collide.c -- emit keys that share one 32-bit FNV-1a hash (#3112).
 *
 *   fnv_collide N           N distinct keys, all with FNV-1a32 == TARGET
 *   fnv_collide N random    N distinct keys of the same shape, no shared hash
 *   fnv_collide N int       N distinct integers below 2^62 that share one
 *                           bucket under the old unkeyed constant-pool mix
 *   fnv_collide N intrandom N distinct random integers below 2^62
 *
 * Each key is 11 lowercase-alphanumeric bytes: a 4-byte counter prefix, a
 * 3-byte forward extension and a 4-byte suffix. The suffixes are every
 * string whose backward FNV-1a step lands on TARGET; a forward extension
 * whose state is in that set completes the key (meet in the middle).
 * The keys start with a letter, so a module namespace treats them as
 * public names. Output is one key per line and fully deterministic.
 *
 * The integer keys (#3143) invert the mix the constant pool used for integers
 * before it was keyed: bits ^= bits>>33; bits *= 0xff51afd7ed558ccd;
 * bits ^= bits>>33, low 32 bits taken. For k = 1, 2, ... the value
 * y = (k<<32) | TARGET is run backwards through that mix; every result maps
 * to TARGET in its low 32 bits, so all of them share one slot of any table
 * of up to 2^32 slots. A result is kept when it is below 2^62.
 *
 * The collision test (tests/test_hash_flood.sh) builds this so the runtime's
 * old unseeded hashes can be restored and shown to flood again. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OFFSET 2166136261u
#define PRIME 16777619u
#define TARGET 0x3112c0deu
#define KEYLEN 11

static const char ALPHA[] = "abcdefghijklmnopqrstuvwxyz0123456789";
#define NA 36u
#define NFWD (NA * NA * NA)            /* 3 forward bytes */
#define NBACK (NA * NA * NA * NA)      /* 4 backward bytes */
#define TBITS 22u                      /* table of 4M slots for 1.68M states */
#define TSIZE (1u << TBITS)

static uint32_t step(uint32_t h, unsigned char b) { return (h ^ b) * PRIME; }

#define MIX_MUL 0xff51afd7ed558ccdull
#define INT_LIMIT (1ull << 62)

static uint64_t old_mix(uint64_t y) {   /* the pre-#3143 integer constant hash */
    y ^= y >> 33;
    y *= MIX_MUL;
    y ^= y >> 33;
    return y;
}

static uint64_t inverse64(uint64_t a) { /* Newton iteration mod 2^64 */
    uint64_t x = a;
    for (int i = 0; i < 6; i++) x *= 2u - a * x;
    return x;
}

/* y ^= y >> 33 is its own inverse for a 64-bit word: the top 33 bits are
 * unchanged, and the low 31 bits are recovered from them in one step. */
static int int_keys(long want, int random_keys) {
    if (random_keys) {
        uint64_t s = 0x3143u;
        for (long k = 0; k < want; k++) {
            s = s * 6364136223846793005ull + 1442695040888963407ull;
            printf("%llu\n", (unsigned long long)(s >> 2));
        }
        return 0;
    }
    uint64_t minv = inverse64(MIX_MUL);
    if (minv * MIX_MUL != 1) { fprintf(stderr, "fnv_collide: no inverse\n"); return 1; }
    long made = 0;
    for (uint64_t k = 1; made < want; k++) {
        uint64_t y = (k << 32) | TARGET;
        y ^= y >> 33;
        y *= minv;
        y ^= y >> 33;
        if (y >= INT_LIMIT) continue;
        if ((uint32_t)old_mix(y) != TARGET) { fprintf(stderr, "fnv_collide: internal error\n"); return 1; }
        printf("%llu\n", (unsigned long long)y);
        made++;
    }
    return 0;
}

static uint32_t inverse(uint32_t a) {   /* Newton iteration mod 2^32 */
    uint32_t x = a;
    for (int i = 0; i < 5; i++) x *= 2u - a * x;
    return x;
}

/* Open addressing: state -> suffix index + 1 (0 = empty). The first suffix
 * stored for a state wins, so each forward state completes one key. */
static uint32_t tstate[TSIZE], tsuffix[TSIZE];

static uint32_t slot_of(uint32_t state) { return (state * 2654435761u) >> (32 - TBITS); }

static void put(uint32_t state, uint32_t suffix) {
    uint32_t i = slot_of(state);
    while (tsuffix[i]) {
        if (tstate[i] == state) return;
        i = (i + 1) & (TSIZE - 1);
    }
    tstate[i] = state;
    tsuffix[i] = suffix + 1;
}

static long find(uint32_t state) {
    uint32_t i = slot_of(state);
    while (tsuffix[i]) {
        if (tstate[i] == state) return (long)tsuffix[i] - 1;
        i = (i + 1) & (TSIZE - 1);
    }
    return -1;
}

static void prefix(uint32_t n, char out[4]) {
    out[0] = ALPHA[n % 26]; n /= 26;           /* a letter first */
    for (int i = 1; i < 4; i++) { out[i] = ALPHA[n % NA]; n /= NA; }
}

static void digits(uint32_t n, int count, char *out) {
    for (int i = 0; i < count; i++) { out[i] = ALPHA[n % NA]; n /= NA; }
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: fnv_collide N [random|int|intrandom]\n"); return 2; }
    long want = atol(argv[1]);
    const char *mode = argc > 2 ? argv[2] : "";
    if (want <= 0 || want > 1000000) { fprintf(stderr, "fnv_collide: N out of range\n"); return 2; }
    if (!strcmp(mode, "int") || !strcmp(mode, "intrandom"))
        return int_keys(want, !strcmp(mode, "intrandom"));
    if (*mode && strcmp(mode, "random")) { fprintf(stderr, "fnv_collide: unknown mode %s\n", mode); return 2; }
    int random_keys = !strcmp(mode, "random");
    if (random_keys) {
        uint64_t s = 0x3112u;
        for (long k = 0; k < want; k++) {
            char key[KEYLEN + 1];
            prefix((uint32_t)k, key);
            for (int i = 4; i < KEYLEN; i++) {
                s = s * 6364136223846793005ull + 1442695040888963407ull;
                key[i] = ALPHA[(s >> 33) % NA];
            }
            key[KEYLEN] = '\0';
            puts(key);
        }
        return 0;
    }
    uint32_t pinv = inverse(PRIME);
    for (uint32_t i = 0; i < NBACK; i++) {
        char sfx[4];
        digits(i, 4, sfx);
        uint32_t h = TARGET;
        for (int j = 3; j >= 0; j--) h = (h * pinv) ^ (unsigned char)sfx[j];
        put(h, i);
    }
    long made = 0;
    for (uint32_t n = 0; made < want; n++) {
        char key[KEYLEN + 1];
        prefix(n, key);
        uint32_t h0 = OFFSET;
        for (int i = 0; i < 4; i++) h0 = step(h0, (unsigned char)key[i]);
        for (uint32_t f = 0; f < NFWD && made < want; f++) {
            digits(f, 3, key + 4);
            uint32_t h = step(step(step(h0, (unsigned char)key[4]), (unsigned char)key[5]),
                              (unsigned char)key[6]);
            long at = find(h);
            if (at < 0) continue;
            digits((uint32_t)at, 4, key + 7);
            key[KEYLEN] = '\0';
            uint32_t check = OFFSET;
            for (int i = 0; i < KEYLEN; i++) check = step(check, (unsigned char)key[i]);
            if (check != TARGET) { fprintf(stderr, "fnv_collide: internal error\n"); return 1; }
            puts(key);
            made++;
        }
    }
    return 0;
}
