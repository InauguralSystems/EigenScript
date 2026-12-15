/* Exercise the actual status reader and callback, including their call
 * boundary, without requiring a particular curl parser to accept the line. */
#include "ext_http.c"
#include <stdarg.h>

/* This standalone driver pairs libc allocations with libc releases.
 * Mach-O requires definitions even for the allocator's weak hooks. */
int eigs_alloc_stats_enabled = 0;
void eigs_alloc_stats_free(void *p) { (free)(p); }

void *xmalloc(size_t n) { return malloc(n); }

static int report_code(void *easy, int info, ...) {
    if (info != FETCH_CURLINFO_RESPONSE_CODE) return 1;
    va_list args;
    va_start(args, info);
    *va_arg(args, long *) = *(long *)easy;
    va_end(args);
    return 0;
}

__attribute__((visibility("default")))
size_t status_reader_many(char *lines, const size_t *ends, size_t count,
                          const int *codes, int *said, int *accepted) {
    fetch_curl.easy_getinfo = report_code;
    size_t start = 0, checked = 0;
    for (size_t i = 0; i < count; i++) {
        char *line = lines + start;
        size_t n = ends[i] - start;
        start = ends[i] + 2;
        said[i] = fetch_status_said(line, n);
        long code = 100;
        FetchAnswer a = {.easy = &code};
        char interim[] = "HTTP/1.1 100 Continue\r\n", empty[] = "\r\n";
        fetch_header_write(interim, 1, sizeof interim - 1, &a);
        fetch_header_write(empty, 1, 2, &a);
        code = codes[i];
        size_t first = fetch_header_write(line, 1, n, &a);
        size_t last = fetch_header_write(empty, 1, 2, &a);
        if (first == n && a.final_complete && last == (a.unsaid ? 0u : 2u)) {
            accepted[i] = !a.unsaid;
            checked++;
        }
        free(a.headers);
    }
    return checked;
}
