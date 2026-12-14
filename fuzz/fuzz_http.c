/*
 * HTTP request fuzz target (#2348): each input is the bytes of one request,
 * read by the server's own connection worker (http_conn_thread ->
 * handle_request: the door over llhttp, the head and body limits, the route
 * match, authentication, code routes and the static-file path) from one end
 * of a socketpair, with no listening socket. The harness writes the input to
 * the other end, closes that end for writing, reads the whole response, and
 * joins the worker.
 *
 * This file includes src/ext_http.c so that it can call the server's static
 * functions; the runtime it links (the fuzz-http-pool-off objdir) is built
 * with -DEIGENSCRIPT_EXT_HTTP=1 and without ext_http.c's own object.
 *
 * Build: `make fuzz-targets` (fuzz/fuzz_http_stdin) or
 * `make fuzz-libfuzzer-targets` (fuzz/fuzz_http_libfuzzer).
 * Seeds: fuzz/corpus_http/, one request per file. Run from the repo root:
 * the static route serves fuzz/corpus_http_static/.
 */
#include "../src/ext_http.c"
#include "../src/eigs_embed.h"
#include "fuzz_lsan.h"

#include <sys/socket.h>

/* The server state lives for the process: the routes are registered once,
 * as a startup script would. */
static const char *ROUTES =
    "http_route of [\"GET\", \"/\", \"index\"]\n"
    "http_route of [\"POST\", \"/echo\", \"code\", \"http_request_body of null\"]\n"
    "http_route of [\"GET\", \"/hdr\", \"code\", \"http_request_header of \\\"x-a\\\"\"]\n"
    "http_route of [\"PUT\", \"/put\", \"static\", \"{\\\"ok\\\": true}\"]\n"
    "http_route_authed of [\"GET\", \"/private\", \"secret\"]\n"
    "shared_set of [\"require_auth\", \"\\\"\\\"\"]\n"
    "http_static of [\"/static\", \"fuzz/corpus_http_static\"]\n";

static EigsState *g_main_state;

static void fuzz_http_init(int argc, char **argv) {
    (void)argc; (void)argv;
    /* Small limits, so a seed of a few KiB reaches the head and body refusals
     * (431, 413) that the defaults would put past the 64 KiB input cap. */
    setenv("EIGS_HTTP_MAX_HEAD", "8192", 1);
    setenv("EIGS_HTTP_MAX_BODY", "4096", 1);
    /* The startup state and its route table live for the process, like the
     * program target's state: LeakSanitizer must not count them. */
    FUZZ_LSAN_DISABLE();
    g_main_state = eigs_open();
    if (!g_main_state) abort();
    EigsValue *r = eigs_eval_string(ROUTES);
    if (!r || eigs_has_error()) {
        fprintf(stderr, "fuzz_http: route setup failed: %s\n",
                eigs_last_error_message() ? eigs_last_error_message() : "?");
        abort();
    }
    eigs_value_release(r);
    http_prime_config_caches();
    FUZZ_LSAN_ENABLE();
}
#define FUZZ_INIT_HOOK fuzz_http_init
#include "fuzz_embed_common.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > 65536) return 0;
    fuzz_embed_plants();
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return 0;
    ConnArg *ca = malloc(sizeof *ca);
    if (!ca) { close(sv[0]); close(sv[1]); return 0; }
    ca->fd = sv[1];
    ca->server = eigs_http_active;
    ca->client_addr = 0x7f000001u;
    /* What the accept loop does before it hands a connection to a worker. */
    __atomic_add_fetch(&g_conn_count, 1, __ATOMIC_RELAXED);
    (void)ip_conn_acquire(ca->client_addr);
    pthread_t worker;
    if (pthread_create(&worker, NULL, http_conn_thread, ca) != 0) {
        __atomic_sub_fetch(&g_conn_count, 1, __ATOMIC_RELAXED);
        ip_conn_release(ca->client_addr);
        free(ca);
        close(sv[0]); close(sv[1]);
        return 0;
    }
    /* The request is at most 64 KiB, which a socketpair's buffer holds, so
     * the write does not wait on the worker. */
    size_t off = 0;
    while (off < size) {
        ssize_t n = write(sv[0], data + off, size - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
    shutdown(sv[0], SHUT_WR);
    /* FUZZ_HTTP_SHOW=1 copies the response to stdout, to read what a seed
     * reached; a fuzzing run discards it. */
    int show = getenv("FUZZ_HTTP_SHOW") != NULL;
    char buf[4096];
    ssize_t got;
    while ((got = read(sv[0], buf, sizeof buf)) > 0)
        if (show) fwrite(buf, 1, (size_t)got, stdout);
    pthread_join(worker, NULL);
    close(sv[0]);
    return 0;
}
