/* #1575: ordinary direct-producer checks for the shared-history boundary.
 * Include the actual implementation, as test_lsp_arming.c does, to inspect
 * metadata without production test hooks. Count calls to real retention
 * helpers; all values are immediate numbers and all names remain live.
 * No descriptors, eval, resource workloads, concurrent producers or faults. */
#include "eigenscript.h"
#include "state.h"
#include "trace.h"
#include "vm.h"
#include <unistd.h>

static unsigned intern_calls, incref_calls;
static char *counted_intern(const char *name) {
    intern_calls++;
    return env_intern_name(name);
}
static void counted_incref(EigsSlot value) {
    incref_calls++;
    slot_incref(value);
}
#define env_intern_name counted_intern
#define slot_incref counted_incref
#include "../src/trace.c"
#undef slot_incref
#undef env_intern_name

static int passed, failed;
static void check(int ok, const char *name) {
    printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
    if (ok) passed++; else failed++;
}
static int number(EigsSlot value, double want) {
    return slot_is_f64(value) && SLOT_F64_RAW(value) == want;
}
static int host_values(const PrevEntry *e) {
    return e->has_current && number(e->current, 22) &&
           e->has_prev && number(e->prev, 11);
}
static int host_lines(const PrevEntry *e) {
    return e->hist_count == 2 && e->history &&
           e->history[0].line == 10 && number(e->history[0].value, 11) &&
           e->history[1].line == 20 && number(e->history[1].value, 22);
}
static int host_counts(const PrevEntry *e) {
    return e->lc_count == 2 && e->lc && e->lc[0].line == 10 &&
           e->lc[0].count == 1 && e->lc[1].line == 20 && e->lc[1].count == 1;
}
static int host_occurrences(const PrevEntry *e) {
    return e->occ_total == 2 && e->occ_count == 2 && e->occ &&
           number(e->occ[0].value, 11) && number(e->occ[1].value, 22);
}
/* R3.1 records one scalar snapshot; retain this fixture's nonnumeric
 * metadata control and its original boundary/retention assertions. */
static void record_entropy_obs(const char *name, double entropy, double dh,
                               double last_entropy) {
    ObsSnapshot snapshot = {0};
    snapshot.ent_entropy = entropy;
    snapshot.ent_dH = dh;
    snapshot.ent_last_entropy = last_entropy;
    trace_record_obs(name, snapshot);
}
static int host_observers(const PrevEntry *e) {
    return e->hist_count == 2 && e->history &&
           e->history[1].obs_valid && e->history[1].obs.ent_entropy == .5 &&
           e->history[1].obs.ent_dH == .25 && e->history[1].obs.ent_last_entropy == .125;
}
static int host_occ_observers(const PrevEntry *e) {
    return e->occ_count == 2 && e->occ && e->occ[1].obs_valid &&
           e->occ[1].obs.ent_entropy == .5 && e->occ[1].obs.ent_dH == .25 &&
           e->occ[1].obs.ent_last_entropy == .125;
}
typedef struct {
    char bytes[4096];
    size_t used;
    int assignments, overflow;
} Tape;
static void capture(const char *bytes, size_t len, void *userdata) {
    Tape *t = userdata;
    if (len >= 2 && bytes[0] == 'A' && bytes[1] == ' ') t->assignments++;
    if (len >= sizeof(t->bytes) - t->used) { t->overflow = 1; return; }
    memcpy(t->bytes + t->used, bytes, len);
    t->used += len;
    t->bytes[t->used] = '\0';
}

int main(void) {
    alarm(10);
    EigsState *state = eigs_state_new();
    if (!state) return 2;
    if (!eigs_thread_attach(state)) { eigs_state_destroy(state); return 2; }
    const char *fresh = env_intern_name("boundary_fresh");
    const char *host = env_intern_name("boundary_host");
    const char *unarmed = env_intern_name("boundary_unarmed");
    Tape tape = {{0}, 0, 0, 0};

    /* No history table exists yet. All four public assignment routes must
     * return before metadata or retention calls when the branch is active. */
    g_sandbox_active = 1;
    trace_assign(fresh, slot_from_f64(1));
    trace_assign_filtered(fresh, slot_from_f64(2));
    trace_assign_at_line(fresh, slot_from_f64(3), 10);
    trace_assign_filtered_at_line(fresh, slot_from_f64(4), 20);
    record_entropy_obs(fresh, .5, .25, .125);
    g_sandbox_active = 0;
    check(!g_prev_tab && g_prev_count == 0 && g_prev_cap == 0,
          "active boundary creates no history table or name entry");
    check(intern_calls == 0, "active boundary does not intern names");
    check(incref_calls == 0, "active boundary does not enter slot retention");

    /* Trusted unarmed producers still record; the ordinary filtered twin
     * still narrows. End this small control table before the host scenario. */
    trace_assign_at_line(fresh, slot_from_f64(11), 10);
    EigsSlot direct = slot_null();
    int direct_found = trace_query_at(0, fresh, 10, &direct);
    check(direct_found && number(direct, 11),
          "trusted unarmed producer records outside boundary");
    if (direct_found) slot_decref(direct);
    trace_assign_filtered_at_line(unarmed, slot_from_f64(22), 20);
    EigsSlot filtered = slot_null();
    int filtered_found = trace_query_at(0, unarmed, 20, &filtered);
    check(!filtered_found, "ordinary filtered producer still omits unarmed values");
    if (filtered_found) slot_decref(filtered);
    trace_thread_release();

    trace_arm_occurrences_name(host);
    trace_assign_at_line(host, slot_from_f64(11), 10);
    record_entropy_obs(host, .25, .125, .0625);
    trace_assign_filtered_at_line(host, slot_from_f64(22), 20);
    record_entropy_obs(host, .5, .25, .125);
    check(g_prev_tab && g_prev_count == 1, "host producer creates one entry");
    if (!g_prev_tab) goto done;
    PrevEntry *e = prev_lookup_slot(g_prev_tab, g_prev_cap, host);
    check(e->name == host, "host name has the expected pointer identity");
    if (!e->name) goto done;
    check(host_values(e), "host current and previous values record");
    check(host_lines(e), "host explicit line history records");
    check(host_counts(e), "host line counts record");
    check(host_occurrences(e), "host occurrence ring records");
    check(host_observers(e), "host history observer metadata records");
    check(host_occ_observers(e), "host occurrence observer metadata records");
    check(intern_calls > 0 && incref_calls > 0,
          "host control reaches real name and slot retention helpers");

    int count = g_prev_count, capacity = g_prev_cap;
    PrevEntry *table = g_prev_tab;
    unsigned interned = intern_calls, incremented = incref_calls;
    g_sandbox_active = 1;
    trace_assign(host, slot_from_f64(33));
    trace_assign_filtered_at_line(host, slot_from_f64(44), 30);
    record_entropy_obs(host, 9, 8, 7);
    g_sandbox_active = 0;
    check(g_prev_tab == table && g_prev_count == count && g_prev_cap == capacity,
          "active boundary preserves existing table metadata");
    check(host_values(e), "active boundary preserves host current and previous");
    check(host_lines(e), "active boundary preserves host line history");
    check(host_counts(e), "active boundary preserves host assignment counts");
    check(host_occurrences(e), "active boundary preserves host occurrence ring");
    check(host_observers(e), "active boundary preserves host observer snapshot");
    check(host_occ_observers(e), "active boundary preserves occurrence snapshot");
    check(intern_calls == interned, "existing-name boundary interns no names");
    check(incref_calls == incremented, "existing-name boundary retains no slots");

    /* Tape output alone cannot widen history and keep weak targets alive.
     * Explicitly arm the wildcard to exercise the strongest retention mode
     * at the sandbox boundary. */
    trace_set_sink(capture, &tape);
    int sink_kept_filter = !g_arm_all;
    trace_arm_history_all();
    g_sandbox_active = 1;
    trace_assign(fresh, slot_from_f64(5));
    trace_assign_filtered(fresh, slot_from_f64(6));
    trace_assign_at_line(fresh, slot_from_f64(7), 30);
    trace_assign_filtered_at_line(fresh, slot_from_f64(8), 40);
    record_entropy_obs(host, 9, 8, 7);
    g_sandbox_active = 0;
    check(!tape.overflow && tape.assignments == 4 &&
          strstr(tape.bytes, "A 0 boundary_fresh=5.0\n") &&
          strstr(tape.bytes, "A 0 boundary_fresh=6.0\n") &&
          strstr(tape.bytes, "A 0 boundary_fresh=7.0\n") &&
          strstr(tape.bytes, "A 0 boundary_fresh=8.0\n"),
          "all assignment routes retain exact ordinary tape records");
    check(sink_kept_filter && g_arm_all && g_prev_tab == table && g_prev_count == count &&
          g_prev_cap == capacity,
          "wildcard recording does not create a history name entry");
    check(intern_calls == interned && incref_calls == incremented,
          "wildcard recording does not enter history retention helpers");
    check(host_observers(e) && host_occ_observers(e),
          "wildcard recording preserves both host observer snapshots");

    trace_assign_at_line(host, slot_from_f64(33), 30);
    record_entropy_obs(host, .75, .5, .25);
    check(number(e->current, 33) && number(e->prev, 22),
          "host producer resumes after boundary ends");
    EigsSlot answer = slot_null();
    int found = trace_query_at(0, host, 20, &answer);
    check(found && number(answer, 22), "earlier explicit-line answer survives");
    if (found) slot_decref(answer);
    check(e->hist_count == 3 && e->history[2].obs_valid &&
          e->history[2].obs.ent_entropy == .75 && e->history[2].obs.ent_dH == .5,
          "host history observer recording resumes");
    check(e->occ_total == 3 && e->occ_count == 3 && e->occ[2].obs_valid &&
          e->occ[2].obs.ent_entropy == .75 && e->occ[2].obs.ent_dH == .5,
          "host occurrence observer recording resumes");
    trace_assign_tape_only(fresh, slot_from_f64(9));
    check(tape.assignments == 6 && strstr(tape.bytes, "A 0 boundary_fresh=9.0\n") &&
          g_prev_count == count,
          "explicit tape-only producer remains tape-only outside boundary");

    /* Code from another thread or a finished sandbox run passes copies of its
     * names that can go before this history does. */
    char other[] = "boundary_host", new_name[] = "boundary_new";
    trace_assign_at_line(other, slot_from_f64(44), 40);
    record_entropy_obs(other, 9, 8, 7);
    EigsSlot prev = slot_null(), at = slot_null(), where = slot_null();
    check(trace_query_prev(other, &prev) && number(prev, 33) &&
          trace_query_at(0, other, 40, &at) && number(at, 44) &&
          trace_query_when(3, other, 4, &where, NULL, NULL) == TRACE_WHEN_HIT && number(where, 9) &&
          e->name == host && number(e->current, 44) && g_prev_count == count,
          "another copy of a name has the same history");
    trace_assign_at_line(new_name, slot_from_f64(1), 50);
    e = prev_entry(new_name);
    check(g_prev_count == count + 1 && e->name && e->name != new_name &&
          e->name == env_interned("boundary_new"),
          "the history of a new name keeps a copy of this thread");

done:
    g_sandbox_active = 0;
    trace_set_sink(NULL, NULL);
    trace_shutdown();
    eigs_thread_detach();
    eigs_state_destroy(state);
    printf("history boundary: %d passed, %d failed (34 declared)\n", passed, failed);
    return passed == 34 && failed == 0 ? 0 : 1;
}
