/* #2487, #3285: fail one operation on the selected file. */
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

/* Return the same short prefix with and without a stream error. This
 * distinguishes a failed read from an ordinary file that shrank. */
static _Thread_local FILE *failed_reader;

static size_t prefix_count(FILE *stream, size_t size, size_t count, int *fail) {
    if (size == 1 && count > 3) {
        *fail = fail_once(stream, "fread");
        if (*fail || fail_once(stream, "short")) return 3;
    }
    return count;
}

static size_t finish_read(FILE *stream, size_t n, int fail) {
    if (fail) {
        failed_reader = stream;
        errno = EIO;
    }
    return n;
}

size_t HOOK(fread)(void *ptr, size_t size, size_t count, FILE *stream) {
    size_t (*read_file)(void *, size_t, size_t, FILE *) = REAL(fread);
    if (!read_file) abort();
    int fail = 0;
    size_t take = prefix_count(stream, size, count, &fail);
    return finish_read(stream, read_file(ptr, size, take, stream), fail);
}

#ifdef __GLIBC__
/* Some fortified builds call the checked variant for a fixed-size buffer.
 * Retain its bound and pass oversized requests through unchanged. */
size_t __fread_chk(void *ptr, size_t bound, size_t size, size_t count, FILE *stream) {
    size_t (*read_checked)(void *, size_t, size_t, size_t, FILE *) = REAL(__fread_chk);
    if (!read_checked) abort();
    int fail = 0;
    size_t take = count <= bound ? prefix_count(stream, size, count, &fail) : count;
    return finish_read(stream, read_checked(ptr, bound, size, take, stream), fail);
}
#endif

#undef ferror
int HOOK(ferror)(FILE *stream) {
    int (*has_error)(FILE *) = REAL(ferror);
    if (!has_error) abort();
    return stream == failed_reader || has_error(stream);
}

int HOOK(fclose)(FILE *stream) {
    int (*close_file)(FILE *) = REAL(fclose);
    if (!close_file) abort();
    int fail = fail_once(stream, "fclose");
    if (stream == failed_reader) failed_reader = NULL;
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
INTERPOSE(fread);
INTERPOSE(ferror);
INTERPOSE(fflush);
INTERPOSE(fclose);
#endif
