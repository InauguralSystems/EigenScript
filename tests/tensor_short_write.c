/* #2501: return a partial count for just one tensor payload write. The real
 * stream stays writable, so fclose cannot mask an unchecked fwrite. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef __APPLE__
#include <dlfcn.h>
#endif

#ifdef __APPLE__
static size_t tensor_fwrite(const void *ptr, size_t size, size_t count, FILE *stream) {
    size_t (*real_write)(const void *, size_t, size_t, FILE *) = fwrite;
#else
size_t fwrite(const void *ptr, size_t size, size_t count, FILE *stream) {
    size_t (*real_write)(const void *, size_t, size_t, FILE *) = dlsym(RTLD_NEXT, "fwrite");
    if (!real_write) abort();
#endif
    static int injected;
    const char *target = getenv("TENSOR_SHORT_COUNT");
    if (!injected && stream != stdout && stream != stderr && size == sizeof(double)
        && target && count == (size_t)atoi(target) && count > 0) {
        injected = 1;
        size_t written = real_write(ptr, size, count - 1, stream);
        errno = ENOSPC;
        return written;
    }
    return real_write(ptr, size, count, stream);
}

#ifdef __APPLE__
__attribute__((used, section("__DATA,__interpose")))
static const struct {
    size_t (*replacement)(const void *, size_t, size_t, FILE *);
    size_t (*original)(const void *, size_t, size_t, FILE *);
} interpose = {tensor_fwrite, fwrite};
#endif
