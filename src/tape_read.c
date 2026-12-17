/* ================================================================
 * EigenScript tape reader — implementation. See tape_read.h.
 * ================================================================
 * Extracted verbatim from step.c for #539 v3 (the DAP server), so the
 * stepper and the DAP server share one model. The stderr wording keeps
 * the historical "step:" prefix — it is the tape-reader speaking,
 * whichever front-end drove it.
 */

#include "eigenscript.h"
#include "dict_hash.h"
#include "trace.h"
#include "tape_read.h"
#include <errno.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EIGENSCRIPT_VERSION
#define EIGENSCRIPT_VERSION "dev"
#endif

static char *read_whole_file_priv(const char *path, long *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0) { fclose(f); return NULL; }
    char *buf = malloc(EIGS_NARROW(size_t, len) + 1);
    if (!buf) { fclose(f); return NULL; }
    if (len > 0 && fread(buf, 1, EIGS_NARROW(size_t, len), f) != EIGS_NARROW(size_t, len)) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    buf[len] = '\0';
    if (out_len) *out_len = len;
    return buf;
}

NameHist *tape_hist_for_stream(Tape *t, const char *name,
                               uint32_t scope, uint64_t stream,
                               int create) {
    for (int i = 0; i < t->nnames; i++)
        if (t->names[i].scope == scope && t->names[i].stream == stream &&
            strcmp(t->names[i].name, name) == 0) return &t->names[i];
    if (!create) return NULL;
    if (t->nnames == t->namecap) {
        int nc = t->namecap ? t->namecap * 2 : 16;
        NameHist *nn = realloc(t->names, EIGS_NARROW(size_t, nc) * sizeof(NameHist));
        if (!nn) return NULL;
        t->names = nn;
        t->namecap = nc;
    }
    NameHist *h = &t->names[t->nnames++];
    h->name = name;
    h->scope = scope;
    h->stream = stream;
    h->a = NULL;
    h->n = h->cap = 0;
    return h;
}

NameHist *tape_hist_for(Tape *t, const char *name, uint32_t scope,
                        int create) {
    return tape_hist_for_stream(t, name, scope, 0, create);
}

static int hist_push(NameHist *h, Assign a) {
    if (h->n == h->cap) {
        int nc = h->cap ? h->cap * 2 : 8;
        Assign *na = realloc(h->a, EIGS_NARROW(size_t, nc) * sizeof(Assign));
        if (!na) return 0;
        h->a = na;
        h->cap = nc;
    }
    h->a[h->n++] = a;
    return 1;
}

/* Scope-instance table + reconstruction stack (parse time). On
 * S(fn, depth, serial): if the serial is already on the stack we are
 * RETURNING into that frame — pop to it. Otherwise this is a new frame
 * instance: pop everything at the same or deeper depth (frames the tape
 * silently returned out of — they never assigned again), then push with
 * parent = the new top. */
ScopeInfo *tape_scope_info(const Tape *t, uint32_t serial) {
    for (int i = 0; i < t->nscopes; i++)
        if (t->scopes[i].serial == serial) return (ScopeInfo *)&t->scopes[i];
    return NULL;
}


ScopeInfo *tape_scope_info_stream(const Tape *t, uint32_t serial,
                                  uint64_t stream) {
    for (int i = 0; i < t->nscopes; i++)
        if (t->scopes[i].serial == serial && t->scopes[i].stream == stream)
            return (ScopeInfo *)&t->scopes[i];
    return NULL;
}

static ScopeInfo *scope_add(Tape *t, uint32_t serial, const char *name,
                            int depth, uint32_t parent, uint64_t stream) {
    if (t->nscopes == t->scopecap) {
        int nc = t->scopecap ? t->scopecap * 2 : 16;
        ScopeInfo *ns = realloc(t->scopes, EIGS_NARROW(size_t, nc) * sizeof(ScopeInfo));
        if (!ns) return NULL;
        t->scopes = ns;
        t->scopecap = nc;
    }
    ScopeInfo *si = &t->scopes[t->nscopes++];
    si->serial = serial;
    si->stream = stream;
    si->name = name;
    si->depth = depth;
    si->parent = parent;
    return si;
}

/* #411 header check — the replay rule, with "step" wording. */
static int vline_ok(const char *p) {
    if (p[0] != 'V' || p[1] != ' ') {
        if (p[0] == 'V')
            fprintf(stderr, "step: malformed tape version header; "
                    "refusing to step (docs/reference/TRACE.md)\n");
        else
            fprintf(stderr, "step: tape has no version header — recorded by "
                    "a pre-versioning EigenScript or not a tape; refusing "
                    "to step (docs/reference/TRACE.md)\n");
        return 0;
    }
    char *end = NULL;
    long fmt = strtol(p + 2, &end, 10);
    if (p[2] < '0' || p[2] > '9' || (p[2] == '0' && end != p + 3) || *end != ' ') {
        fprintf(stderr, "step: malformed tape version header; "
                "refusing to step (docs/reference/TRACE.md)\n");
        return 0;
    }
    if (fmt != TRACE_FORMAT_VERSION && fmt != TRACE_CAPPED_FORMAT_VERSION) {
        fprintf(stderr, "step: tape format v%ld, this binary reads v%d or v%d — "
                "refusing to step; re-record on this version "
                "(docs/reference/TRACE.md)\n", fmt, TRACE_FORMAT_VERSION, TRACE_CAPPED_FORMAT_VERSION);
        return 0;
    }
    const char *ver = end + 1;
    const char *sep = strchr(ver, ' ');
    size_t width = sep ? EIGS_NARROW(size_t, sep - ver) : strlen(ver);
    if (width != strlen(EIGENSCRIPT_VERSION) || memcmp(ver, EIGENSCRIPT_VERSION, width)) {
        fprintf(stderr, "step: tape recorded on EigenScript %.*s, this binary is %s — refusing to step\n",
                EIGS_NARROW(int, width), ver, EIGENSCRIPT_VERSION);
        return 0;
    }
    uint64_t ignored[2];
    if (!sep || !dict_hash_parse(sep + 1, ignored)) {
        fprintf(stderr, "step: missing or malformed dictionary seed — refusing to step\n");
        return 0;
    }
    return 1;
}

typedef struct {
    uint64_t id;
    uint64_t key;              /* unique even when a later V restarts ids */
    uint32_t stack[256];
    int depth;
    uint32_t scope;
    int declared;
    TraceAssociation association;
} ParseStream;

static ParseStream *parse_stream(ParseStream **streams, int *count, int *cap,
                                 uint64_t *next_key, uint64_t id) {
    for (int i = 0; i < *count; i++)
        if ((*streams)[i].id == id) return &(*streams)[i];
    if (*count == *cap) {
        int nc = *cap ? *cap * 2 : 4;
        ParseStream *ns = realloc(*streams, EIGS_NARROW(size_t, nc) * sizeof(**streams));
        if (!ns) return NULL;
        *streams = ns;
        *cap = nc;
    }
    ParseStream *s = &(*streams)[(*count)++];
    memset(s, 0, sizeof(*s));
    s->id = id;
    s->key = (*next_key)++;
    return s;
}

/* Parse the NUL-split tape buffer into recs/steps/name histories.
 * Returns 0 on a malformed tape or allocation failure. */
static int tape_parse(Tape *t, long len) {
    /* Check the entire journal while sizing the arrays. Do this before
     * interpreting even the first session: the cutoff may be mid-record. */
    TraceSessions sessions = {.reader = "step", .require_end = 1};
    int nlines = 0;
    char *end = t->tape + len;
    for (char *p = t->tape; p < end; ) {
        char *nl = memchr(p, '\n', EIGS_NARROW(size_t, end - p));
        if (nl) *nl = '\0';
        if (nl && (!sessions.session_index || *p == 'V') && !vline_ok(p)) return 0;
        if (!trace_session_check(&sessions, p, EIGS_NARROW(size_t, ((nl ? nl : end) - p)), nl != NULL))
            return 0;
        if (nl) *nl = '\n';
        if (nlines == INT_MAX) {
            fprintf(stderr, "step: tape has too many records to index\n");
            return 0;
        }
        nlines++;
        p = nl ? nl + 1 : end;
    }
    if (!trace_session_check(&sessions, NULL, 0, 0)) return 0;
    t->recs  = calloc(nlines ? EIGS_NARROW(size_t, nlines) : 1, sizeof(StepRec));
    t->steps = calloc(nlines ? EIGS_NARROW(size_t, nlines) : 1, sizeof(int));
    if (!t->recs || !t->steps) return 0;

    ParseStream *streams = NULL;
    int nstreams = 0, streamcap = 0;
    uint64_t next_stream_key = 0;
    char *p = t->tape;
    while (p < end) {
        char *nl = memchr(p, '\n', EIGS_NARROW(size_t, end - p));
        if (nl) *nl = '\0';
        StepRec r = {0};
        r.kind = p[0];
        r.step = t->nsteps > 0 ? t->nsteps - 1 : 0;
        if (p[0] == 'V') nstreams = 0;
        if (p[0] == 'V' || p[0] == 'E' || p[0] == 'C') {
            p = nl ? nl + 1 : end;
            continue;
        }
        TraceRecord row;
        if (!trace_parse_record(p, &row, "step")) { free(streams); return 0; }
        uint64_t stream_id = row.id;
        char *body = p + row.payload;
        ParseStream *ps = parse_stream(&streams, &nstreams, &streamcap,
                                       &next_stream_key, stream_id);
        if (!ps) { free(streams); return 0; }
        if (p[0] == 'B') {
            TraceAssociation association = {0};
            int valid = !ps->declared && trace_parse_association(body, &association);
            if (valid && ((association.kind == 'r') != (stream_id == 0))) valid = 0;
            int parent_found = association.kind != 'c';
            for (int j = 0; valid && j < nstreams; j++) {
                ParseStream *old = &streams[j];
                if (!old->declared) continue;
                if (old->association.lifetime == association.lifetime ||
                    (old->association.key_hex && association.key_hex &&
                     strcmp(old->association.key_hex, association.key_hex) == 0)) valid = 0;
                if (association.kind == 'c') {
                    if (old->id == association.parent && old->id != stream_id &&
                        old->association.state == association.state) parent_found = 1;
                    if (old->association.kind == 'c' &&
                        old->association.parent == association.parent &&
                        old->association.occurrence == association.occurrence) valid = 0;
                }
            }
            if (!valid || !parent_found) {
                fprintf(stderr, "step: invalid stream association in '%s'; refusing to step\n", p);
                free(streams); return 0;
            }
            if (t->nstreams == t->streamcap) {
                int nc = t->streamcap ? t->streamcap * 2 : 4;
                TapeStreamInfo *ns = realloc(t->streams, EIGS_NARROW(size_t, nc) * sizeof(*ns));
                if (!ns) { free(streams); return 0; }
                t->streams = ns;
                t->streamcap = nc;
            }
            ps->declared = 1;
            ps->association = association;
            t->streams[t->nstreams++] = (TapeStreamInfo){ps->key, stream_id, association};
            p = nl ? nl + 1 : end;
            continue;                       /* metadata does not add a step */
        }
        if (!ps->declared) {
            fprintf(stderr, "step: stream %llu has no association; refusing to step\n",
                    (unsigned long long)stream_id);
            free(streams); return 0;
        }
        uint64_t stream_key = ps->key;
        r.stream = stream_key;
        r.scope = ps->scope;
        switch (p[0]) {
            case 'L':
                r.line = row.number;
                t->steps[t->nsteps] = t->nrecs;
                r.step = t->nsteps;
                t->nsteps++;
                break;
            case 'A': case 'N': {
                char *eq = p + row.separator;
                *eq = '\0';
                r.name  = body;
                r.value = eq + 1;
                if (r.kind == 'A') {
                    NameHist *h = tape_hist_for_stream(t, r.name, ps->scope,
                                                       stream_key, 1);
                    if (h) {
                        Assign a;
                        a.step = r.step;
                        a.value = r.value;
                        const char *ne = r.value;
                        a.num = 0.0;
                        a.is_num = trace_parse_float_token(&ne, &a.num) && *ne == '\0';
                        hist_push(h, a);
                    }
                }
                break;
            }
            case 'S': {                            /* #539 v2 scope transition */
                char *nm = body;
                p[row.separator] = '\0';
                int depth = row.number;
                uint32_t serial = row.serial;
                int on_stack = -1;
                for (int k = ps->depth - 1; k >= 0; k--)
                    if (ps->stack[k] == serial) { on_stack = k; break; }
                if (on_stack >= 0) {
                    ps->depth = on_stack + 1;      /* returned into it */
                } else {
                    while (ps->depth > 0) {
                        ScopeInfo *top = tape_scope_info_stream(
                            t, ps->stack[ps->depth - 1], stream_key);
                        if (top && top->depth < depth) break;
                        ps->depth--;               /* silently-exited frames */
                    }
                    uint32_t parent = ps->depth > 0
                                    ? ps->stack[ps->depth - 1] : 0;
                    scope_add(t, serial, nm, depth, parent, stream_key);
                    if (ps->depth < EIGS_NARROW(int, (sizeof(ps->stack)/sizeof(ps->stack[0]))))
                        ps->stack[ps->depth++] = serial;
                }
                ps->scope = serial;
                r.kind = 0;                        /* folded, not kept */
                break;
            }
            default:
                free(streams); return 0;
        }
        if (r.kind) t->recs[t->nrecs++] = r;
        p = nl ? nl + 1 : end;
    }
    free(streams);
    return 1;
}

static void load_source(Tape *t, const char *path) {
    long len = 0;
    t->srcbuf = read_whole_file_priv(path, &len);
    if (!t->srcbuf) {
        fprintf(stderr, "step: cannot read source '%s' (continuing without "
                "source display)\n", path);
        return;
    }
    int nlines = 1;
    for (long i = 0; i < len; i++)
        if (t->srcbuf[i] == '\n') nlines++;
    t->src = calloc(EIGS_NARROW(size_t, nlines) + 1, sizeof(char *));
    if (!t->src) return;
    char *p = t->srcbuf, *end = t->srcbuf + len;
    while (p < end && t->nsrc < nlines) {
        t->src[t->nsrc++] = p;
        char *nl = memchr(p, '\n', EIGS_NARROW(size_t, end - p));
        if (!nl) break;
        *nl = '\0';
        p = nl + 1;
    }
}

void tape_free(Tape *t) {
    free(t->tape); free(t->recs); free(t->steps);
    for (int i = 0; i < t->nnames; i++) free(t->names[i].a);
    free(t->names);
    free(t->scopes);
    free(t->streams);
    free(t->src); free(t->srcbuf);
    memset(t, 0, sizeof *t);
}

int tape_open(Tape *t, const char *tape_path, const char *src_path) {
    memset(t, 0, sizeof *t);
    long len = 0;
    t->tape = read_whole_file_priv(tape_path, &len);
    if (!t->tape) {
        fprintf(stderr, "step: cannot read tape '%s'\n", tape_path);
        return 1;
    }
    if (len == 0) {
        fprintf(stderr, "step: empty tape (cut tape session 1) — refusing to step "
                "(docs/reference/TRACE.md)\n");
        tape_free(t);
        return 3;
    }
    if (!tape_parse(t, len)) {
        tape_free(t);
        return 3;
    }
    if (t->nsteps == 0) {
        fprintf(stderr, "step: tape has no line events (L records) — "
                "nothing to step\n");
        tape_free(t);
        return 4;
    }
    if (src_path) load_source(t, src_path);
    return 0;
}

void tape_traj_begin(TapeTraj *tr) {
    memset(&tr->slot, 0, sizeof tr->slot);
}

const char *tape_traj_feed(TapeTraj *tr, const Assign *a) {
    if (!a->is_num) return NULL;
    /* Digit-only tape tokens preserve the exact int64 kind. */
    char *end;
    errno = 0;
    int64_t integer = strtoll(a->value, &end, 10);
    EigsSlot value = !errno && *end == '\0' && end != a->value
        ? slot_from_int(integer) : slot_from_f64(a->num);
    observer_slot_record_num(&tr->slot, value);
    slot_decref(value);
    return observer_slot_report_value(&tr->slot);
}

void tape_traj_end(TapeTraj *tr) {
    observer_slot_dispose(&tr->slot);
}

const char *tape_classify_at(const NameHist *h, int pos) {
    TapeTraj tr;
    tape_traj_begin(&tr);
    const char *label = NULL;
    for (int i = 0; i < h->n && h->a[i].step <= pos; i++) {
        const char *next = tape_traj_feed(&tr, &h->a[i]);
        if (next) label = next;
    }
    tape_traj_end(&tr);
    return label;   /* string literals outlive the slot */
}

const Assign *tape_latest_at(const NameHist *h, int pos) {
    const Assign *last = NULL;
    for (int i = 0; i < h->n && h->a[i].step <= pos; i++) last = &h->a[i];
    return last;
}

/* The frame instance current at a stop position = the scope of the
 * last record in that step's window (every stored record carries the
 * scope in force when it was parsed, so an assign-free stretch inherits
 * the last transition).  Do not search for a nonzero scope here: serial 0
 * is also an explicit scope, used when native code resumes after an
 * interpreted callback.  Skipping it resurrects the callback's dead frame. */
uint32_t tape_scope_at(const Tape *t, int pos) {
    int bound = (pos + 1 < t->nsteps) ? t->steps[pos + 1] : t->nrecs;
    uint64_t stream = t->recs[t->steps[pos]].stream;
    for (int i = bound - 1; i >= 0; i--)
        if (t->recs[i].stream == stream)
            return t->recs[i].scope;
    return 0;
}

const NameHist *tape_resolve_at(const Tape *t, int pos, const char *name) {
    uint32_t sc = tape_scope_at(t, pos);
    uint64_t stream = t->recs[t->steps[pos]].stream;
    for (;;) {
        const NameHist *h = tape_hist_for_stream((Tape *)t, name, sc, stream, 0);
        if (h && tape_latest_at(h, pos)) return h;
        if (sc == 0) return NULL;
        const ScopeInfo *si = tape_scope_info_stream(t, sc, stream);
        sc = si ? si->parent : 0;
    }
}
