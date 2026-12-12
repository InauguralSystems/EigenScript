/* Test-only observer for test_http_rss_growth.sh (#2364). This library is
 * loaded into the release server only. It overrides no symbols. A dedicated
 * thread waits on the test's private pipe so that taking a checkpoint neither
 * executes a route nor calls the allocator from a signal handler. */
#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static void *sample(void *unused) {
    (void)unused;
    char request;
    for (;;) {
        ssize_t n = read(7, &request, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n != 1) return NULL;
        /* The test checks the reading against a known live allocation at
         * every checkpoint. A constant, even a positive one, cannot pass. */
        size_t used = mallinfo2().uordblks;
        void *probe = malloc(16384);
        if (!probe) return NULL;
        size_t held = mallinfo2().uordblks;
        free(probe);
        if (dprintf(8, "%ld %zu %zu\n", (long)getpid(), used, held) < 0) return NULL;
    }
}

__attribute__((constructor)) static void start_sampler(void) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, sample, NULL) != 0) _exit(1);
    pthread_detach(thread);
}
