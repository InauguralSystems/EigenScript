#include <stdio.h>
#include <errno.h>
#include <unistd.h>

/* Link-time implementation for EIGS_TEST_HOOKS builds only.  stderr makes the
 * proof observable without adding a filesystem effect to the runtime seam. */
int eigs_test_fsync_hook(int fd, const char *kind) {
    int result = fsync(fd);
    int saved_errno = errno;
    fprintf(stderr, "EIGS_TEST_FSYNC: %s\n", kind);
    errno = saved_errno;
    return result;
}

/* #3112: EIGS_TEST_ENTROPY=fail makes the OS entropy source fail, so a test
 * can see the runtime report it instead of aborting. Any other value (or
 * none) defers to /dev/urandom. Returns 0 = failed, -1 = not hooked. */
#include <stdlib.h>
#include <string.h>
int eigs_test_entropy_hook(unsigned char out[16]) {
    const char *mode = getenv("EIGS_TEST_ENTROPY");
    (void)out;
    if (mode && !strcmp(mode, "fail")) return 0;
    return -1;
}
