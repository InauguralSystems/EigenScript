/* #2487: fail exactly one operation on the output file. Subsequent writes
 * succeed, exposing a writer that keeps going after the first failure. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef __APPLE__
#define HOOK(name) test_##name
#define REAL(name) name
#else
#include <dlfcn.h>
#define HOOK(name) name
#define REAL(name) dlsym(RTLD_NEXT, #name)
#endif

static int fail_once(FILE *stream, const char *op) {
    static int calls;
    int saved = errno;
    const char *file = getenv("FAIL_IO_FILE");
    const char *call = getenv("FAIL_IO_CALL");
    const char *nth = getenv("FAIL_IO_NTH");
    struct stat target, actual;
    int match = stream && stream != stdout && stream != stderr &&
                call && !strcmp(call, op) && file && !stat(file, &target) &&
                !fstat(fileno(stream), &actual) && target.st_dev == actual.st_dev &&
                target.st_ino == actual.st_ino;
    if (match) match = ++calls == (nth ? atoi(nth) : 1);
    errno = saved;
    return match;
}

int HOOK(fclose)(FILE *stream) {
    int (*close_file)(FILE *) = REAL(fclose);
    if (!close_file) abort();
    int fail = fail_once(stream, "fclose");
    int rc = close_file(stream);
    if (fail) { errno = EIO; return EOF; }
    return rc;
}

int HOOK(fflush)(FILE *stream) {
    int (*flush_file)(FILE *) = REAL(fflush);
    if (!flush_file) abort();
    int rc = flush_file(stream);
    if (fail_once(stream, "fflush")) { errno = EIO; return EOF; }
    return rc;
}

size_t HOOK(fwrite)(const void *ptr, size_t size, size_t count, FILE *stream) {
    size_t (*write_file)(const void *, size_t, size_t, FILE *) = REAL(fwrite);
    if (!write_file) abort();
    if (count > 0 && fail_once(stream, "fwrite")) {
        size_t written = write_file(ptr, size, count - 1, stream);
        errno = EIO;
        return written;
    }
    return write_file(ptr, size, count, stream);
}

#ifdef __APPLE__
#define INTERPOSE(name) \
    __attribute__((used, section("__DATA,__interpose"))) \
    static const struct { __typeof__(&name) replacement, original; } \
        interpose_##name = {test_##name, name}
INTERPOSE(fwrite);
INTERPOSE(fflush);
INTERPOSE(fclose);
#endif
