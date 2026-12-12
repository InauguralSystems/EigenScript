/* Exercise the real write loop with deterministic I/O and no wall-clock delay. */
#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>

static time_t now_sec = 100;
static int attempts, waits;

static int test_clock(clockid_t clock_id, struct timespec *ts) {
    assert(clock_id == CLOCK_MONOTONIC);
    *ts = (struct timespec){ .tv_sec = now_sec };
    return 0;
}

static ssize_t test_send(int fd, const void *buf, size_t len, int flags) {
    assert(fd == 42 && (flags & MSG_DONTWAIT) && len > 0);
    assert(attempts < 5);
    assert(*(const char *)buf == "Hhabc"[attempts]);
    if (++attempts == 5) {
        errno = EAGAIN;
        return -1;
    }
    now_sec += 7;
    return 1;
}

static int test_poll(struct pollfd *fds, nfds_t count, int timeout) {
    assert(count == 1 && fds[0].fd == 42 && fds[0].events == POLLOUT);
    assert(++waits == 1 && timeout == 2000);
    now_sec += timeout / 1000;
    return 0;
}

#define clock_gettime test_clock
#define eigs_send_no_sigpipe test_send
#define poll test_poll
#include "../src/ext_http.c"

int main(void) {
    /* A two-byte header completes in partial writes. Two more bytes of
     * progress in the body leave just two seconds of the original 30. */
    assert(write_all(42, "Hh", 2));
    assert(!write_all(42, "abc", 3));
    assert(attempts == 5 && waits == 1 && now_sec == 130);
    puts("PASS: partial writes share the response deadline");
    return 0;
}
