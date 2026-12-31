/* Compile the real host builtins against a failing regex library. All other
 * objects, including the CLI, belong to the variant under test. */
#include "eigenscript.h"
#include <errno.h>

static int failure, remaining;

static int test_compile(regex_t *re, const char *pattern, int flags) {
    failure = 0;
    remaining = 0;
    if (!strcmp(pattern, "compile")) return REG_ESPACE;
    if (!strcmp(pattern, "explicit")) failure = REG_ESPACE;
    if (!strcmp(pattern, "other")) failure = REG_BADPAT;
    if (!strcmp(pattern, "hidden")) failure = REG_NOMATCH;
    if (!strcmp(pattern, "partial")) {
        failure = REG_ESPACE;
        remaining = 1;
    }
    return regcomp(re, pattern, flags);
}

static int test_search(const regex_t *re, const char *text, size_t slots,
                       regmatch_t *matches, int flags) {
    if (failure && remaining-- == 0) {
        /* glibc can report allocation failure as REG_NOMATCH (#3283). */
        if (failure == REG_NOMATCH) errno = ENOMEM;
        return failure;
    }
    return regexec(re, text, slots, matches, flags);
}

#define regcomp test_compile
#define regexec test_search
#include "builtins_host.c"
