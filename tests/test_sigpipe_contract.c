#include <pthread.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include "eigs_embed.h"
#include "fsutil.h"

static volatile sig_atomic_t deliveries;
static void host_sigpipe(int signum) { (void)signum; deliveries++; }

static int disposition_is_host(void) {
    struct sigaction current;
#ifdef SIGXFSZ
    if (sigaction(SIGXFSZ, NULL, &current) != 0 || current.sa_handler != host_sigpipe)
        return 0;
#endif
    return sigaction(SIGPIPE, NULL, &current) == 0 && current.sa_handler == host_sigpipe;
}

static int run_eval(const char *source, const char *expected) {
    EigsState *state = eigs_open();
    if (!state) return 0;
    EigsValue *value = eigs_eval_string(source);
    const char *text = value ? eigs_value_as_string(value) : NULL;
    int ok = value != NULL && !eigs_has_error() && disposition_is_host() &&
             (!expected || (text && strcmp(text, expected) == 0));
    if (value) eigs_value_release(value);
    eigs_close(state);
    return disposition_is_host() && ok;
}

/* The calling thread's SIGPIPE mask bit and pending state, and the host
 * handler, are what the host installed; no SIGPIPE reached that handler. */
static int host_state_intact(const sigset_t *oldmask, int expect_pending) {
    sigset_t current, pending;
    int ok = sigpending(&pending) == 0 &&
             sigismember(&pending, SIGPIPE) == expect_pending;
    ok = pthread_sigmask(SIG_SETMASK, NULL, &current) == 0 &&
         sigismember(&current, SIGPIPE) == sigismember(oldmask, SIGPIPE) && ok;
    return disposition_is_host() && deliveries == 0 && ok;
}

/* Hold a host SIGPIPE pending (blocked) across `probe`, then check it is
 * still pending and consume it in test teardown only. */
static int with_host_pending(int (*probe)(void)) {
    sigset_t oldmask, block;
    int signum;
    sigemptyset(&block);
    sigaddset(&block, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &block, &oldmask) != 0) return 0;
    if (raise(SIGPIPE) != 0) return 0;
    sigset_t held = oldmask;
    sigaddset(&held, SIGPIPE);
    int ok = probe();
    ok = host_state_intact(&held, 1) && ok;
    /* No wait if the assertion failed and nothing is pending. */
    sigset_t pending;
    if (sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE))
        ok = sigwait(&block, &signum) == 0 && signum == SIGPIPE && ok;
    return pthread_sigmask(SIG_SETMASK, &oldmask, NULL) == 0 && ok;
}

/* eigs_send_no_sigpipe, the HTTP server's only write path: one byte, then a
 * send to a closed peer. Exact count and errno; no SIGPIPE generated. */
static int send_contract(void) {
    int fd[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fd) != 0) return 0;
    errno = EDOM;
    ssize_t n = eigs_send_no_sigpipe(fd[0], "x", 1, 0);
    int ok = n == 1 && errno == EDOM;
    char byte;
    ok = read(fd[1], &byte, 1) == 1 && byte == 'x' && ok;
    close(fd[1]);
    n = eigs_send_no_sigpipe(fd[0], "x", 1, 0);
    ok = n == -1 && errno == EPIPE && ok;
    close(fd[0]);
    return ok;
}

/* net_send's own send() (src/ext_net.c), reached through a real program. The
 * accepted end closes with an unread byte, so the peer resets: later sends
 * fail with ECONNRESET, then EPIPE -- the error that generates SIGPIPE when
 * a send does not suppress it. Bounded: at most 500 attempts. */
static const char net_reset_source[] =
    "lid is net_listen of 0\n"
    "cid is net_dial of [\"127.0.0.1\", net_port of lid]\n"
    "sid is net_accept of [lid, 2000]\n"
    "assert of [(not (cid == null)) and (not (sid == null)), \"loopback\"]\n"
    "assert of [(net_send of [cid, \"x\"]) == 1, \"send before the reset\"]\n"
    "net_close of sid\n"
    "net_close of lid\n"
    "failures is 0\n"
    "attempts is 0\n"
    "loop while failures < 3 and attempts < 500:\n"
    "    attempts is attempts + 1\n"
    "    if (net_send of [cid, \"x\"]) == -1:\n"
    "        failures is failures + 1\n"
    "    else:\n"
    "        usleep of 1000\n"
    "net_close of cid\n"
    "f\"failed sends={failures}\"\n";

static int net_send_once(void) { return run_eval(net_reset_source, "failed sends=3"); }

static int net_send_contract(void) {
    sigset_t oldmask;
    if (pthread_sigmask(SIG_SETMASK, NULL, &oldmask) != 0) return 0;
    int ok = net_send_once() && host_state_intact(&oldmask, 0);
    return with_host_pending(net_send_once) && ok;
}

static int socket_send_contract(void) {
    sigset_t oldmask;
    if (pthread_sigmask(SIG_SETMASK, NULL, &oldmask) != 0) return 0;
    int ok = send_contract() && host_state_intact(&oldmask, 0);
    return with_host_pending(send_contract) && ok;
}

static struct sockaddr_in server_addr;
static int server_output_fd = -1;
static void *check_while_serving(void *unused) {
    (void)unused;
    FILE *server_output = fdopen(server_output_fd, "r");
    char line[160];
    unsigned port = 0;
    if (!server_output) {
        fprintf(stderr, "setup could not bind: cannot read the server's output\n");
        _exit(2);
    }
    while (fgets(line, sizeof(line), server_output)) {
        if (sscanf(line, "EigenScript HTTP server listening on 0.0.0.0:%u", &port) == 1)
            break;
    }
    /* No listening line: http_serve returned (a failed bind) or printed none.
     * Say so here, because this _exit can win the race with main's message. */
    if (port == 0 || port > 65535) {
        fprintf(stderr, "setup could not bind: http_serve printed no listening port\n");
        _exit(2);
    }
    server_addr.sin_port = htons((unsigned short)port);
    /* A real response proves execution reached accept/handle_request, after
     * the old process-wide SIG_IGN site. A sleep alone could pass too early. */
    for (int attempt = 0; attempt < 100; attempt++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) _exit(2);
        if (connect(fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) == 0) {
            static const char request[] = "GET / HTTP/1.0\r\n\r\n";
            char reply[16];
            if (eigs_send_no_sigpipe(fd, request, sizeof(request) - 1, 0) !=
                (ssize_t)(sizeof(request) - 1)) _exit(2);
            ssize_t n = recv(fd, reply, sizeof(reply), 0);
            close(fd);
            _exit(n >= 5 && memcmp(reply, "HTTP/", 5) == 0 && disposition_is_host() ? 0 : 1);
        }
        close(fd);
        usleep(20000);
    }
    _exit(2);
}

int main(int argc, char **argv) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = host_sigpipe;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGPIPE, &action, NULL) != 0 || argc != 2) return 2;
#ifdef SIGXFSZ
    if (sigaction(SIGXFSZ, &action, NULL) != 0) return 2;
#endif
    /* Bound a stalled control without a platform-specific timeout tool. */
    alarm(10);

    if (strcmp(argv[1], "send") == 0) return socket_send_contract() ? 0 : 1;
    if (strcmp(argv[1], "net_send") == 0) return net_send_contract() ? 0 : 1;
    if (strcmp(argv[1], "exec_capture") == 0)
        return run_eval("r is exec_capture of [\"printf\", \"captured\"]\n"
                        "assert of [r[0] == 0, \"exec_capture failed\"]\n"
                        "r[1]\n", "captured") ? 0 : 1;
    if (strcmp(argv[1], "early") == 0)
        return run_eval("http_early_bind of 0\n", "bound") ? 0 : 1;
    if (strcmp(argv[1], "serve") == 0) {
        memset(&server_addr, 0, sizeof(server_addr));
        server_addr.sin_family = AF_INET;
        server_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int output[2];
        if (pipe(output) != 0) return 2;
        int saved_stdout = dup(STDOUT_FILENO);
        if (saved_stdout < 0 || dup2(output[1], STDOUT_FILENO) < 0) return 2;
        close(output[1]);
        server_output_fd = output[0];
        pthread_t checker;
        if (pthread_create(&checker, NULL, check_while_serving, NULL) != 0) return 2;
        EigsState *state = eigs_open();
        if (!state) return 2;
        (void)eigs_eval_string("http_serve of 0\n");
        fflush(stdout);
        (void)dup2(saved_stdout, STDOUT_FILENO);
        close(saved_stdout);
        fprintf(stderr, "setup could not bind: http_serve returned before accepting a response\n");
        return 2;
    }
    return 2;
}
