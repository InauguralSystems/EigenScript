/*
 * EigenScript host-only builtins (#741).
 *
 * Every builtin in this TU needs a real operating system underneath —
 * filesystem, subprocesses, a terminal, POSIX regex, /dev/urandom. The
 * whole TU is gated like ext_store.c: under EIGENSCRIPT_FREESTANDING it
 * compiles to the linkable no-op registrar (plus the resolver stub), so
 * builtins.c stays free of per-function #ifdef carve-outs and a builtin
 * that quietly grows a host dependency belongs HERE — the freestanding
 * symbol gate (tools/freestanding_check.sh) then names the leaked
 * builtin_* symbol instead of a stray libc import.
 *
 * Registration: register_builtins (builtins.c) calls
 * register_host_builtins unconditionally, inside the
 * [0, g_builtin_binding_count) builtin band.
 */

#include "eigenscript.h"
#include "env_flag.h"
#include "state.h"
#include "vm.h"
#include "builtins_internal.h"
#include "fsutil.h"
#include "trace.h"
#include <limits.h>

#if EIGENSCRIPT_FREESTANDING

/* Linkable no-op surface for the freestanding profile (the ext_store.c
 * pattern): registration registers nothing, and nothing resolves without
 * a filesystem. */
void register_host_builtins(Env *env) { (void)env; }

#else /* host profile */

#include <termios.h>

/* N5 followed by the range of the receiving hosted C API. */
static int builtin_host_c_int(const Value *v, const char *who) {
    int64_t n = 0;
    eigs_int_arg_range(v, INT_MIN, INT_MAX, &n, who);
    return EIGS_NARROW(int, n);
}

static int regex_compile(regex_t *re, const char *pattern, const char *who) {
    int rc = regcomp(re, pattern, REG_EXTENDED);
    if (!rc) return 1;
    if (rc == REG_ESPACE)
        rt_error(EK_LIMIT, 0, "%s: out of memory compiling pattern", who);
    else
        rt_error(EK_VALUE, 0, "%s: invalid pattern '%s'", who, pattern);
    return 0;
}

/* A failed search must not look like a complete result. In particular,
 * glibc can collapse REG_ESPACE into REG_NOMATCH while the failing
 * allocation leaves ENOMEM. Clear stale errno before *each* call (#3283). */
static int regex_search(const regex_t *re, const char *text, size_t slots,
                        regmatch_t *matches, int flags, const char *who) {
    errno = 0;
    int rc = regexec(re, text, slots, matches, flags);
    if (!rc) return 1;
    if (rc == REG_ESPACE || (rc == REG_NOMATCH && errno == ENOMEM))
        rt_error(EK_LIMIT, 0, "%s: out of memory matching pattern", who);
    else if (rc != REG_NOMATCH)
        rt_error(EK_VALUE, 0, "%s: regular expression search failed (%d)", who, rc);
    return 0;
}

/* ==== BUILTIN: match — regex match, return list of groups ==== */
/* match of [string, pattern] -> [full_match, group1, ...] or [] */
Value* builtin_match(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "regex_match");
    if (reject_nul_args(arg, 0, 2, "match")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "regex_match requires [string, pattern]");
        return make_list(0);
    }
    if (list_elem_type(arg, 0) != VAL_STR || list_elem_type(arg, 1) != VAL_STR) {
        rt_error(EK_TYPE, 0, "regex_match: string and pattern must be strings");
        return make_list(0);
    }
    const char *str = list_get_ref(arg, 0)->data.str;
    const char *pattern = list_get_ref(arg, 1)->data.str;

    regex_t re;
    /* #500: an invalid pattern used to return [] — indistinguishable from a
     * clean no-match. Raise so a broken pattern is visible. */
    if (!regex_compile(&re, pattern, "regex_match")) return make_null();

    /* #629: size the match array from the compiled pattern (full match + one
     * slot per capture group) rather than a fixed 16. A fixed cap silently
     * dropped groups past 15; a loop CONDITION of `rm_so >= 0` also terminated
     * emission at the first non-participating optional group, deleting every
     * later capture. re_nsub is bounded by POSIX pattern complexity;
     * the offsets and the list must both fit their native sizes. */
    size_t ng = re.re_nsub + 1;
    if (ng > INT_MAX || !vm_heap_charge(safe_size_mul(ng, sizeof(regmatch_t)))) {
        regfree(&re);
        if (!g_has_error) rt_error(EK_LIMIT, 0, "too many regex groups");
        return make_null();
    }
    regmatch_t *matches = xmalloc_array(ng, sizeof(regmatch_t));
    if (!regex_search(&re, str, ng, matches, 0, "regex_match")) {
        free(matches);
        regfree(&re);
        return g_has_error ? make_null() : make_list(0);
    }

    /* Overlapping captures each own their text. Check their combined
     * footprint while the offsets are live, before making any copies. */
    if (eigs_heap_capped()) {
        size_t slots = ng < 8 ? 8 : ng;
        size_t storage = safe_size_mul(slots, sizeof(EigsSlot));
        size_t total = storage > SIZE_MAX - sizeof(Value)
                     ? SIZE_MAX : sizeof(Value) + storage;
        for (size_t i = 0; i < ng; i++) {
            if (matches[i].rm_so < 0) continue;
            size_t len = EIGS_NARROW(size_t, matches[i].rm_eo - matches[i].rm_so);
            if (total > SIZE_MAX - sizeof(Value) - 1 ||
                len > SIZE_MAX - total - sizeof(Value) - 1) {
                total = SIZE_MAX;
                break;
            }
            total += sizeof(Value) + len + 1;
        }
        if (!vm_heap_charge(total)) {
            free(matches);
            regfree(&re);
            return make_null();
        }
    }
    Value *result = make_list(EIGS_NARROW(int, ng));
    for (size_t i = 0; i < ng && !g_has_error; i++) {
        /* POSIX sets rm_so = -1 for a group that didn't participate (e.g. an
         * unmatched optional (x)?). Emit null so positional indexing holds —
         * group n stays at index n — rather than stopping the loop (#629). */
        if (matches[i].rm_so < 0) {
            list_append_owned(result, make_null());
            continue;
        }
        size_t len = EIGS_NARROW(size_t, matches[i].rm_eo - matches[i].rm_so);
        list_append_owned(result, make_str_len(str + matches[i].rm_so, len));
    }
    free(matches);
    regfree(&re);
    return result;
}

/* Return offsets relative to p so both callers retain their empty-match
 * rules. Starting a new string at p invents a line and word boundary
 * there and makes libc measure the entire suffix each time (#3282, #3300). */
typedef struct {
    const char *text;
    size_t length;
#ifndef REG_STARTEND
    const char *pattern;
    regex_t continuation;
    int compiled;
#endif
} RegexSubject;

#ifndef REG_STARTEND
#include <wchar.h>

/* Consume one character of left context in every outer alternative.
 * Wrapping the pattern in a capture would renumber backreferences.
 * The host already compiled the ERE, so only locate its separators. */
static char *regex_with_context(const char *pattern) {
    size_t n = strlen(pattern);
    if (n > (SIZE_MAX - 2) / 2) return NULL;
    char *out = xmalloc(2 * n + 2);
    size_t used = 0, depth = 0;
    out[used++] = '.';
    for (size_t i = 0; i < n; i++) {
        char c = pattern[i];
        if (c == '[') {
            size_t start = i++;
            if (pattern[i] == '^') i++;
            if (pattern[i] == ']') i++;
            while (i < n && pattern[i] != ']') {
                /* A character class, collating element or equivalence class
                 * has a closing bracket of its own. */
                if (pattern[i] == '[' && i + 1 < n && strchr(":.=", pattern[i + 1])) {
                    char delim = pattern[i + 1];
                    i += 2;
                    while (i < n && !(pattern[i] == delim && pattern[i + 1] == ']')) i++;
                    if (i < n) i++;
                }
                if (i < n) i++;
            }
            if (i >= n) { free(out); return NULL; }
            memcpy(out + used, pattern + start, i - start + 1);
            used += i - start + 1;
            continue;
        }
        out[used++] = c;
        if (c == '\\' && i + 1 < n) out[used++] = pattern[++i];
        else if (c == '(') depth++;
        else if (c == ')' && depth) depth--;
        else if (c == '|' && !depth) out[used++] = '.';
    }
    out[used] = '\0';
    return out;
}
#endif

static int regex_next(RegexSubject *s, regex_t *re, const char *p, regmatch_t *m,
                      const char *who) {
    int flags = p == s->text ? 0 : REG_NOTBOL;
#ifdef REG_STARTEND
    /* glibc's regoff_t can be narrower than size_t. Never truncate the
     * range for a large subject. */
    regoff_t end;
    if (!__builtin_add_overflow(s->length, 0, &end)) {
        regoff_t start = EIGS_NARROW(regoff_t, p - s->text);
        m->rm_so = start;
        m->rm_eo = end;
        if (!regex_search(re, s->text, 1, m, flags | REG_STARTEND, who)) return 0;
        m->rm_so -= start;
        m->rm_eo -= start;
        return 1;
    }
#else
    /* musl has word assertions but no range argument. For these patterns
     * consume one preceding character before the requested match. The first
     * search still uses the original ERE, including a possible ^ match. */
    if (p != s->text && s->pattern) {
        if (!s->compiled) {
            char *wrapped = regex_with_context(s->pattern);
            if (!wrapped) {
                rt_error(EK_VALUE, 0, "cannot construct regex continuation");
                return 0;
            }
            int ok = regex_compile(&s->continuation, wrapped, who);
            free(wrapped);
            if (!ok) return 0;
            s->compiled = 1;
        }
        const char *prev = p - 1;
        /* musl's multibyte locale is UTF-8. Never back up more than one
         * character, even for a subject containing malformed bytes. */
        if (MB_CUR_MAX > 1)
            while (prev > s->text && p - prev < 4 && (*prev & 0xc0) == 0x80) prev--;
        if (!regex_search(&s->continuation, prev, 1, m, flags, who)) return 0;
        size_t width = 1;
        if (MB_CUR_MAX > 1) {
            mbstate_t state = {0};
            width = mbrlen(prev + m->rm_so, EIGS_NARROW(size_t, m->rm_eo - m->rm_so), &state);
            if (!width || width > MB_CUR_MAX) return 0;
        }
        regoff_t prefix = EIGS_NARROW(regoff_t, p - prev);
        m->rm_so += EIGS_NARROW(regoff_t, width);
        if (m->rm_so < prefix) return 0;
        m->rm_so -= prefix;
        m->rm_eo -= prefix;
        return 1;
    }
#endif
    return regex_search(re, p, 1, m, flags, who);
}

static void regex_subject_init(RegexSubject *s, const Value *text, const char *pattern) {
    s->text = text->data.str;
    s->length = val_str_len(text);
#ifdef REG_STARTEND
    (void)pattern;
#else
    s->compiled = 0;
    s->pattern = strstr(pattern, "\\b") || strstr(pattern, "\\B") ||
                 strstr(pattern, "\\<") || strstr(pattern, "\\>") ? pattern : NULL;
#endif
}

static void regex_subject_free(RegexSubject *s, regex_t *re) {
#ifndef REG_STARTEND
    if (s->compiled) regfree(&s->continuation);
#else
    (void)s;
#endif
    regfree(re);
}

/* ==== BUILTIN: match_all — find all matches of pattern ==== */
/* match_all of [string, pattern] -> [match1, match2, ...] */
Value* builtin_match_all(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "regex_find");
    if (reject_nul_args(arg, 0, 2, "match_all")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "regex_find requires [string, pattern]");
        return make_list(0);
    }
    if (list_elem_type(arg, 0) != VAL_STR || list_elem_type(arg, 1) != VAL_STR) {
        rt_error(EK_TYPE, 0, "regex_find: string and pattern must be strings");
        return make_list(0);
    }
    const char *str = list_get_ref(arg, 0)->data.str;
    const char *pattern = list_get_ref(arg, 1)->data.str;

    regex_t re;
    if (!regex_compile(&re, pattern, "regex_find")) return make_null();

    Value *result = make_list(16);
    RegexSubject subject;
    regex_subject_init(&subject, list_get_ref(arg, 0), pattern);
    regmatch_t m[1];
    const char *p = str;
    while (!g_has_error && regex_next(&subject, &re, p, m, "regex_find")) {
        size_t len = EIGS_NARROW(size_t, m[0].rm_eo - m[0].rm_so);
        list_append_owned(result, make_str_len(p + m[0].rm_so, len));
        p += m[0].rm_eo;
        if (len == 0 && *p) p++; /* step over an empty match, but not over the end */
        if (!*p) break;
    }
    regex_subject_free(&subject, &re);
    if (g_has_error) {
        val_decref(result);
        return make_null();
    }
    return result;
}

/* ==== BUILTIN: regex_replace — replace all matches ==== */
/* regex_replace of [string, pattern, replacement] -> string */
Value* builtin_regex_replace(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "regex_replace");
    if (reject_nul_args(arg, 0, 3, "regex_replace")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 3) {
        rt_error(EK_TYPE, 0, "regex_replace requires [string, pattern, replacement]");
        /* the rt_error above already raised on g_has_error (it is
         * unconditional, as every argument guard is since #2502), so this
         * builtin raises in every EIGS_STRICT state; the "" only satisfies the
         * C signature, and the VM discards it at the CHECK_ERROR seam. */
        return make_str("");
    }
    if (list_elem_type(arg, 0) != VAL_STR ||
        list_elem_type(arg, 1) != VAL_STR ||
        list_elem_type(arg, 2) != VAL_STR) {
        rt_error(EK_TYPE, 0, "regex_replace: string, pattern and replacement must be strings");
        /* same as above — the unconditional rt_error is the error
         * channel. ARG_GUARD would raise the same type_mismatch in every
         * EIGS_STRICT state (#2502); only the message would change. */
        return make_str("");
    }
    const char *str = list_get_ref(arg, 0)->data.str;
    const char *pattern = list_get_ref(arg, 1)->data.str;
    const char *replacement = list_get_ref(arg, 2)->data.str;

    regex_t re;
    /* #500: an invalid pattern used to return the input unchanged — a silent
     * no-op that hides the broken pattern. Raise. */
    if (!regex_compile(&re, pattern, "regex_replace")) return make_null();

    strbuf out;
    strbuf_init(&out);
    const char *p = str;
    regmatch_t m[1];
    size_t rep_len = strlen(replacement);
    RegexSubject subject;
    regex_subject_init(&subject, list_get_ref(arg, 0), pattern);
    while (!g_has_error && regex_next(&subject, &re, p, m, "regex_replace")) {
        strbuf_append_n(&out, p, EIGS_NARROW(size_t, m[0].rm_so));
        strbuf_append_n(&out, replacement, rep_len);
        p += m[0].rm_eo;
        if (m[0].rm_eo == m[0].rm_so) {
            if (*p) strbuf_append_char(&out, *p++);
            else break;
        }
    }
    regex_subject_free(&subject, &re);
    if (g_has_error) {
        strbuf_free(&out);
        return make_null();
    }
    strbuf_append(&out, p);
    /* #965: the strbuf payload is already charged (reserve growth + finish
     * shortfall); take ownership instead of copying (a copy would charge it twice). */
    Value *v = make_str_owned(strbuf_finish(&out));
    return v;
}

/* ================================================================
 * STREAMING BINARY WRITER — write tensor-format data incrementally
 * ================================================================
 * stream_open of ["path", count] — integral count 1..10000000; outside that range raises limit even with EIGS_STRICT=0; returns true on success, raises io on file errors
 * stream_write of value           → writes one float64, returns true on success, raises io on file errors or value if no stream is open
 * stream_close of null            → closes the stream file, returns true on success, raises io on file errors or value if no stream is open
 *
 * Format: [uint32 ndim=1][uint32 rows=1][uint32 cols=count][uint32 flags=0]
 *         then count × float64 values (written one at a time via stream_write)
 */

/* The close's implicit flush can be the first error. A short write that was
 * already reported stays the cause even if fclose succeeds or sets errno. */
int eigs_stream_finish(const char *operation) {
    EigsThread *th = eigs_current;
    if (!th->stream_file) return 1;
    int err = th->stream_write_errno;
    errno = 0;
    if (fclose(th->stream_file) != 0 && !err) err = errno ? errno : EIO;
    th->stream_file = NULL;
    th->stream_write_errno = 0;
    if (err) {
        if (operation)
            rt_error(EK_IO, 0, "%s: '%s': %s", operation, th->stream_path, strerror(err));
        else {
            fprintf(stderr, "stream_close: '%s': %s\n", th->stream_path, strerror(err));
            __atomic_store_n(&th->state->stream_teardown_failed, 1, __ATOMIC_RELAXED);
        }
    }
    free(th->stream_path);
    th->stream_path = NULL;
    return !err;
}

Value* builtin_stream_open(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "stream_open");
    if (reject_nul_args(arg, 0, 1, "stream_open")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "stream_open", "[path, count]", make_bool(0));
    EIGS_VIEW(path_val_view);
    Value *path_val = list_get_view(arg, 0, &path_val_view);
    EIGS_VIEW(count_val_view);
    Value *count_val = list_get_view(arg, 1, &count_val_view);
    ARG_GUARD(!path_val || path_val->type != VAL_STR || !count_val || !val_is_number(count_val),
              "stream_open", "[a string path, a number count]", make_bool(0));
    int64_t requested_count = eigs_int_arg(count_val, "stream_open");
    if (g_has_error) return make_bool(0);
    if (requested_count < 1 || requested_count > EIGS_TENSOR_MAX_ELEMENTS) {
        rt_error(EK_LIMIT, 0,
                 "stream_open: '%s' count %lld is outside the 1..%d element cap",
                 path_val->data.str, (long long)requested_count,
                 EIGS_TENSOR_MAX_ELEMENTS);
        return make_bool(0);
    }
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0, "stream_open: not replayable under EIGS_REPLAY "
                 "(filesystem boundary; see docs/reference/TRACE.md)");
        return make_bool(0);
    }
    if (!eigs_stream_finish("stream_open")) return make_null();
    const char *path = path_val->data.str;
    FILE *file = xfopen_write(path, "wb");
    if (!file) {
        rt_error(EK_IO, 0, "stream_open: '%s': %s", path, strerror(errno));
        return make_null();
    }
    uint32_t count = EIGS_NARROW(uint32_t, requested_count);
    uint32_t header[4] = { 1, 1, count, 0 };
    errno = 0;
    if (fwrite(header, sizeof(uint32_t), 4, file) != 4) {
        int err = errno ? errno : EIO;
        fclose(file);
        rt_error(EK_IO, 0, "stream_open: '%s': %s", path, strerror(err));
        return make_null();
    }
    eigs_current->stream_path = xstrdup(path);
    eigs_current->stream_file = file;
    return make_bool(1);
}

Value* builtin_stream_write(Value *arg) {
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0, "stream_write: not replayable under EIGS_REPLAY "
                 "(filesystem boundary; see docs/reference/TRACE.md)");
        return make_bool(0);
    }
    ARG_GUARD(!arg || !val_is_number(arg), "stream_write", "a number", make_bool(0));
    EigsThread *th = eigs_current;
    if (!th->stream_file) {
        rt_error(EK_VALUE, 0, "stream_write: no stream is open");
        return make_null();
    }
    if (!th->stream_write_errno) {
        double val = eigs_arithmetic_float(arg, "stream_write");
        if (g_has_error) return make_null();
        errno = 0;
        if (fwrite(&val, sizeof(double), 1, th->stream_file) != 1)
            th->stream_write_errno = errno ? errno : EIO;
    }
    if (th->stream_write_errno) {
        rt_error(EK_IO, 0, "stream_write: '%s': %s",
                 th->stream_path, strerror(th->stream_write_errno));
        return make_null();
    }
    return make_bool(1);
}

Value* builtin_stream_close(Value *arg) {
    REQUIRE_NO_ARG(arg, "stream_close");
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0, "stream_close: not replayable under EIGS_REPLAY "
                 "(filesystem boundary; see docs/reference/TRACE.md)");
        return make_bool(0);
    }
    if (!eigs_current->stream_file) {
        rt_error(EK_VALUE, 0, "stream_close: no stream is open");
        return make_null();
    }
    return make_bool(eigs_stream_finish("stream_close"));
}

/* ---- Filesystem ---- */


/* Forward declarations for the taped filesystem error representation shared
 * by mkdir/ls and the file readers below. */
Value *file_io_error(const char *fn, const char *path, int err);
int file_io_replay(const char *fn, Value **out);

/* mkdir of "path" → true on success; I/O failure raises EK_IO. Creates parents. */
/* #585/#1885: replay is side-effect-free: TAKE precedes mkdir(2), as it does
 * for every replayable filesystem mutation. */
Value* builtin_mkdir(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "mkdir")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "mkdir", "a string path", make_bool(0));
    Value *replayed = NULL;
    if (file_io_replay("mkdir", &replayed)) return replayed;
    /* Simple recursive mkdir */
    char *path = xstrdup(arg->data.str);
    size_t len = strlen(path);
    for (size_t i = 1; i <= len; i++) {
        if (path[i] == '/' || path[i] == '\0') {
            char saved = path[i];
            path[i] = '\0';
            if (mkdir(path, 0755) != 0 && errno != EEXIST) {
                int err = errno;
                free(path);
                return file_io_error("mkdir", arg->data.str, err);
            }
            path[i] = saved;
        }
    }
    free(path);
    struct stat st;
    if (stat(arg->data.str, &st) != 0)
        return file_io_error("mkdir", arg->data.str, errno);
    if (!S_ISDIR(st.st_mode))
        return file_io_error("mkdir", arg->data.str, ENOTDIR);
    TRACE_NONDET_RECORD("mkdir", make_bool(1));
}

static int ls_entry_cmp(const void *a, const void *b) {
    const Value *va = slot_as_ptr(*(const EigsSlot *)a);
    const Value *vb = slot_as_ptr(*(const EigsSlot *)b);
    return strcmp(va->data.str, vb->data.str);
}

/* ls of "path" → bytewise-sorted filenames; I/O failure raises EK_IO.
 * Matches `LC_ALL=C ls -1` default behavior: hidden entries (starting with '.')
 * are excluded and names are sorted bytewise. */
Value* builtin_ls(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "ls")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "ls", "a string path", make_list(0));
    /* #585: builds its return (a list) via readdir, so under EIGS_REPLAY the
     * TAKE short-circuits before opendir — the recorded listing is served and
     * the live directory is never read. */
    Value *replayed = NULL;
    if (file_io_replay("ls", &replayed)) {
        /* The tape also accepts synthetic lists. Only a listing of strings
         * satisfies the comparator's precondition. */
        if (replayed && replayed->type == VAL_LIST) {
            for (int i = 0; i < replayed->data.list.count; i++)
                if (list_elem_type(replayed, i) != VAL_STR) return replayed;
            list_sort(replayed, ls_entry_cmp);
        }
        return replayed;
    }
    Value *list = make_list(0);
    DIR *d = opendir(arg->data.str);
    if (!d) {
        int err = errno;
        val_decref(list);
        return file_io_error("ls", arg->data.str, err);
    }
    struct dirent *entry;
    while ((entry = readdir(d))) {
        if (entry->d_name[0] == '.') continue;
        list_append_owned(list, make_str(entry->d_name));
    }
    closedir(d);
    /* Growth charges depend on the lengths of the names already read.
     * Preserve construction order under a cap. On refusal, snapshot only
     * after the sort's scratch allocation has been released. */
    if (g_trace_enabled && eigs_heap_capped() && !g_has_error) {
        trace_nondet_value("ls", list);
        list_sort(list, ls_entry_cmp);
        return list;
    }
    list_sort(list, ls_entry_cmp);
    TRACE_NONDET_RECORD("ls", list);
}

/* getcwd of null → current working directory as string */
Value* builtin_getcwd(Value *arg) {
    REQUIRE_NO_ARG(arg, "getcwd");
    /* #585: the cwd is process environment, nondeterministic across
     * invocations and machines — taped so replay serves the recorded path. */
    TRACE_NONDET_TAKE("getcwd");
    char buf[4096];
    if (getcwd(buf, sizeof(buf))) TRACE_NONDET_RECORD("getcwd", make_str(buf));
    TRACE_NONDET_RECORD("getcwd", make_str(""));
}

/* exe_path of null → absolute path of the running interpreter binary.
 * Lets an EigenScript program re-invoke the same interpreter — e.g. a
 * test runner spawning `exec_capture of [exe_path of null, testfile]`,
 * which is more robust than assuming `eigenscript` is on PATH. The state
 * captures the host path before script code can change the cwd. */
Value* builtin_exe_path(Value *arg) {
    REQUIRE_NO_ARG(arg, "exe_path");
    /* #585: the interpreter path is machine-dependent — taped so replay
     * serves the recorded path without consulting the host anchor. */
    TRACE_NONDET_TAKE("exe_path");
    TRACE_NONDET_RECORD("exe_path", make_str(g_exe_path ? g_exe_path : "eigenscript"));
}

/* mktemp of null → path to a new temporary file */
Value* builtin_mktemp(Value *arg) {
    REQUIRE_NO_ARG(arg, "mktemp");
    /* A fresh pathname is host state and creating it is a side effect.  The
     * tape records neither, so replay must stop before mkstemp creates a file. */
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0,
                 "mktemp: not replayable under EIGS_REPLAY (filesystem "
                 "boundary; see docs/reference/TRACE.md)");
        return make_null();
    }
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir) dir = "/tmp";
    static const char suffix[] = "/eigen_XXXXXX";
    size_t len = strlen(dir);
    if (dir[len - 1] == '/') len--;
    if (!sandbox_charge(len + sizeof suffix)) return make_null();
    char *tmpl = xmalloc(len + sizeof suffix);
    memcpy(tmpl, dir, len);
    memcpy(tmpl + len, suffix, sizeof suffix);

    int fd = mkstemp(tmpl);
    if (fd < 0 || close(fd) != 0) {
        int err = errno;
        if (fd >= 0) unlink(tmpl);
        free(tmpl);
        /* Keep the reason visible even if a long directory fills the diagnostic. */
        rt_error(EK_IO, 0, "mktemp: %s (directory '%s')", strerror(err), dir);
        return make_null();
    }
    return make_str_owned(tmpl);
}

/* ================================================================
 * LOAD_FILE — include mechanism for .eigs modules
 * ================================================================ */

/* Tape identities are already canonical recording-time identities.  Resolving
 * them again would make replay depend on today's symlinks. The copy is
 * uncounted, as realpath's result is in eigs_file_directory. */
static char *recorded_file_directory(const char *path) {
    size_t bytes = strlen(path) + 1;
    char *dir = memcpy(eigs_tape_resize(NULL, bytes), path, bytes);
    char *slash = strrchr(dir, '/');
    if (slash == dir) dir[1] = '\0';
    else if (slash) *slash = '\0';
    else { free(dir); dir = xstrdup("."); }
    return dir;
}


Value* builtin_load_file(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "load_file")) return make_null();
    if (!arg || arg->type != VAL_STR) {
        rt_error(EK_TYPE, 0, "load_file requires a string path argument");
        return make_null();
    }
    char resolved[8192];
    const char *path = arg->data.str;
    long size = 0;
    char *source = NULL;
    char *tape_identity = NULL;
    char *tape_error = NULL;

    EIGS_HEAP_SOURCE_UNIT(unit);
    eigs_heap_unit_read_begin(unit);
    int replay_source = trace_source_replay("load_file_source", &source, &size,
                                             &tape_identity, &tape_error);
    if (replay_source < 0) {
        /* The tape reader already raised the precise structural error.  This
         * is not a cache miss: never resolve or read a live path after it. */
        return make_null();
    }
    if (replay_source > 0) {
        if (tape_error) {
            rt_error(EK_IO, 0, "%s", tape_error);
            free(tape_error);
            return make_null();
        }
        snprintf(resolved, sizeof resolved, "%s", tape_identity);
        free(tape_identity);
        tape_identity = NULL;
        path = resolved;
    } else {

        if (resolve_eigenscript_file(arg->data.str, resolved, sizeof(resolved))) {
            path = resolved;
            if (eigs_heap_capped() && vm_heap_text_past_stop(source_file_bytes(path))) {
                vm_heap_refuse_text("load_file_source");
                return make_null();
            }
            source = read_file_util(path, &size);
        }

        if (!source) {
        /* #490: match import's severity — a missing path is a catchable io
         * error, not a stderr-warn + silent null (rc=0). Callers that ignore
         * the return otherwise run on half-initialized state. */
            char *message = eigs_file_resolve_message("load_file", eigs_current_file_dir(),
                                                       arg->data.str);
            trace_source_record("load_file_source", NULL, 0, NULL, message);
            rt_error(EK_IO, 0, "%s", message);
            free(message);
            return make_null();
        }
        char canonical[8192];
        if (!realpath(path, canonical)) snprintf(canonical, sizeof canonical, "%s", path);
        if (!trace_source_record("load_file_source", source, EIGS_NARROW(size_t, size),
                                 canonical, NULL)) {
            free(source);
            return make_null();
        }
        snprintf(resolved, sizeof resolved, "%s", canonical);
        path = resolved;
    }
    eigs_heap_unit_read_end(unit, EIGS_NARROW(size_t, size));

    /* #496: circular-load guard. load_file has no module cache — it
     * re-executes every call — so a mutual load (a loads b, b loads a)
     * recurses through vm_execute to a C-stack SIGSEGV. Key on the
     * canonical path (shared with import's cycle stack) and raise if this
     * path's load is already on the stack. Sequential re-loads of the same
     * file stay legal: the entry pops when each load completes. */
    char abs_key[8192];
    if (replay_source > 0)
        snprintf(abs_key, sizeof(abs_key), "%s", path);
    else if (!realpath(path, abs_key))
        snprintf(abs_key, sizeof(abs_key), "%s", path);
    if (eigs_loading_active(abs_key)) {
        free(source);
        rt_error(EK_IO, 0,
            "load_file: circular dependency — '%s' is already being loaded",
            arg->data.str);
        return make_null();
    }

    /* #560: silent by default — no other successful builtin announces
     * itself, and shipped CLI tools built on load_file must be able to keep
     * stderr clean. Set EIGS_VERBOSE_LOAD=1 for the development banner. */
    if (eigs_env_flag("EIGS_VERBOSE_LOAD"))
        fprintf(stderr, "[load_file] Loading %s (%ld bytes)\n", path, size);

    /* A parse error in the loaded file must surface, not be silently run as a
     * partial/incorrect AST. Direct execution aborts on g_parse_errors; mirror
     * that here (and match builtin_eval) by raising a catchable runtime error.
     * Save/restore g_parse_errors so a recovered (try/catch'd) load doesn't
     * perturb a caller's count. */
    int saved_errors = g_parse_errors;
    g_parse_errors = 0;

    EigsStderrSilence parse_guard;
    eigs_json_parse_silence_begin(&parse_guard);
    eigs_current->compile_heap_stop = 0;
    TokenList tl = tokenize(source);
    ASTNode *ast = parse(&tl);
    eigs_json_parse_silence_end(&parse_guard);

    if (g_parse_errors > 0 || !ast) {
        g_parse_errors = saved_errors;
        free_ast(ast);
        free_tokenlist(&tl);
        free(source);
        if (eigs_current->compile_heap_stop) vm_heap_compile_refused();
        else rt_error(EK_PARSE, 0, "load_file: parse error in '%s'", arg->data.str);
        return make_null();
    }
    /* Compile-stage diagnostics must fail the load too (#337) — same
     * rationale as eval above. */
    /* A nested call may cross several imports. Follow the lexical chain
     * of the function making the call, skipping its transient locals. */
    Env *target = g_builtin_call_env;
    while (target && target->parent && target->parent != g_builtin_env)
        target = target->parent;
    if (!target || target->parent != g_builtin_env) target = g_global_env;
    int saved_boundary = g_compile_module_boundary;
    g_compile_module_boundary = 1;                       /* #373 */
    /* #915: the observer gate may have CLOSED on evidence gathered when this
     * unit's parent was compiled — the eager pre-pass resolved this literal
     * target and compiled it then. The file it read and the file being compiled
     * now are two separate reads with the whole program running in between, so
     * they can differ: the program can rewrite the module (`write_text` then
     * `load_file`), or create a nearer file that shadows the resolved target.
     * Both shapes can otherwise produce a silently wrong answer —
     * `report of x` read `equilibrium` under the gate and `moving` without it.
     *
     * ASK THE ACTUAL QUESTION. A first draft compared the observer bit before
     * and after the module's compile and raised on a 0 -> 1 transition. Two
     * blind-critic repros killed it:
     *
     *   - ONE-SHOT. The bit is monotonic, so that first transition leaves it at
     *     1 and every later load saw "already open" and skipped the check. The
     *     error is catchable, so a single `try:` around the first load disarmed
     *     the guard for the rest of the run and restored the exact silent-wrong
     *     answer the guard was written to stop.
     *   - OVER-BROAD. The bit flips for any of the eager pass's SIX conservative
     *     bail-outs, not just for staleness. One of them (`L.count > 0 &&
     *     g_vm_multithreaded`) is reachable at run time but not at the parent's
     *     compile time, so `spawn` + a module that itself loads a module became
     *     a hard error with every clause of the message false. That shape is
     *     used by examples/support/io.eigs, which does `load_file of "lib/string.eigs"`.
     *
     * So the predicate is the module's OWN verdict — does this chunk read
     * observer state? — and the precondition is "this program has bindings with
     * no recorded history", which is sticky rather than derived from a bit that
     * the detection itself changes. */
    /* ACQUIRE: this is the one read that pairs with eigs_obs_enable's
     * store ORDER (gap then needed) — see obs_flag_store in eigenscript.h. */
    int obs_before_module = obs_flag_load_acquire(obs_needed);
    char *saved_resolve_dir = xstrdup(g_import_resolve_dir);
    char *loaded_dir = replay_source > 0
        ? recorded_file_directory(abs_key) : eigs_file_directory(abs_key);
    snprintf(g_import_resolve_dir, sizeof(g_import_resolve_dir), "%s", loaded_dir);
    free(loaded_dir);
    EigsChunk *lf_chunk = compile_ast(ast, target, source, path);
    snprintf(g_import_resolve_dir, sizeof(g_import_resolve_dir), "%s", saved_resolve_dir);
    free(saved_resolve_dir);
    g_compile_module_boundary = saved_boundary;
    /* As in eval: the chunk owns all it needs. */
    free_ast(ast);
    free_tokenlist(&tl);
    free(source);
    int history_missing = lf_chunk && chunk_reads_observer(lf_chunk) &&
        (!obs_before_module || g_obs_history_gap);
    if (!history_missing) vm_heap_unit_publish(&unit, 1);
    if (eigs_current->compile_heap_stop) {
        g_parse_errors = saved_errors;
        chunk_free(lf_chunk);
        vm_heap_compile_refused();
        return make_null();
    }
    if (history_missing) {
        obs_flag_store(obs_history_gap, 1);
        g_parse_errors = saved_errors;
        chunk_free(lf_chunk);
        rt_error(EK_IO, 0,
            "load_file: '%s' reads observer state, but the observer gate was "
            "closed when this program's earlier assignments ran — they have no "
            "recorded history, so an observer query about them would answer a "
            "rest value rather than the truth. Re-run with EIGS_OBS_FORCE=1.",
            arg->data.str);
        return make_null();
    }
    if (g_parse_errors > 0) {
        g_parse_errors = saved_errors;
        chunk_free(lf_chunk);
        rt_error(EK_PARSE, 0, "load_file: compile error in '%s'", arg->data.str);
        return make_null();
    }
    g_parse_errors = saved_errors;
    eigs_loading_enter(abs_key);            /* #496 */
    Value *result = vm_execute(lf_chunk, target);
    eigs_loading_leave(abs_key);            /* #496 */
    chunk_free(lf_chunk);   /* creator ref; loaded fns hold their own */
    return result ? result : make_null();
}

Value* builtin_file_exists(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "file_exists")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "file_exists", "a string path", make_bool(0));
    /* #585: fs-dependent read — taped so replay serves the recorded answer.
     * TAKE short-circuits before the fopen probe under EIGS_REPLAY. */
    TRACE_NONDET_TAKE("file_exists");
    /* #1070: a stat() probe, not fopen(). fopen on a reader-less fifo (or a
     * device that blocks on open) never returned -- the program hung with no
     * diagnostic, while is_file on the same path answered 0 at once. stat
     * answers the question the name asks and never blocks; directories and
     * devices stay 1 as before. */
    struct stat st;
    int ex = (stat(arg->data.str, &st) == 0);
    TRACE_NONDET_RECORD("file_exists", make_bool(ex));
}

/* Both success and failure depend on every symlink along the path. */
static Value *builtin_realpath(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "realpath")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "realpath", "a string path", make_null());
    Value *replayed;
    if (file_io_replay("realpath", &replayed)) return replayed;
    char *path = realpath(arg->data.str, NULL);
    if (!path) return file_io_error("realpath", arg->data.str, errno);
    Value *result = make_str(path);
    free(path);
    TRACE_NONDET_RECORD("realpath", result);
}

/* is_dir of path — true if the path names a directory, false otherwise.
 * The directory check is recorded for replay (#576). */
Value* builtin_is_dir(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "is_dir")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "is_dir", "a string path", make_bool(0));
    struct stat st;
    TRACE_NONDET_RET("is_dir",
        make_bool(stat(arg->data.str, &st) == 0 && S_ISDIR(st.st_mode)));
}

/* #1058: `is_file of path` -- 1 iff the path names a REGULAR file (S_ISREG).
 * read_file_util admits only regular files (#314), and a driver that must
 * match that admission contract before reading had only file_exists (an
 * fopen probe: opens /dev/null, fifos, directories) and is_dir -- the
 * non-regular non-directory class passed both and read as "", so /dev/null
 * compiled to the empty program. Taped like is_dir. */
Value* builtin_is_file(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "is_file")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "is_file", "a string path", make_bool(0));
    struct stat st;
    TRACE_NONDET_RET("is_file",
        make_bool(stat(arg->data.str, &st) == 0 && S_ISREG(st.st_mode)));
}

Value *file_io_error(const char *fn, const char *path, int err);

/* rename of [old_path, new_path] — rename/replace a file. On POSIX rename(2) is
 * atomic: a crash leaves either the old file or the new file fully in place,
 * never a torn mix — the basis for crash-safe log compaction (write a new log to
 * a temp file, then atomically swap it in). Returns true on success; I/O
 * failure raises EK_IO. */
Value* builtin_rename(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "rename");
    if (reject_nul_args(arg, 0, 2, "rename")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "rename", "[old_path, new_path]", make_bool(0));
    EIGS_VIEW(from_view);
    Value *from = list_get_view(arg, 0, &from_view);
    EIGS_VIEW(to_view);
    Value *to = list_get_view(arg, 1, &to_view);
    ARG_GUARD(!from || from->type != VAL_STR || !to || to->type != VAL_STR,
              "rename", "two string paths", make_bool(0));
    Value *replayed = NULL;
    if (file_io_replay("rename", &replayed)) return replayed;
    int ok = rename(from->data.str, to->data.str) == 0;
    int err = ok ? 0 : errno;
    /* #1885: TAKE precedes rename(2); replay never mutates the filesystem. */
    if (!ok) {
        char path[3900];
        snprintf(path, sizeof(path), "%s' to '%s", from->data.str, to->data.str);
        return file_io_error("rename", path, err);
    }
    TRACE_NONDET_RECORD("rename", make_bool(1));
}

/* remove_file of path — delete a file. Returns true on success; I/O failure raises. */
Value* builtin_remove_file(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "remove_file")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "remove_file", "a string path", make_bool(0));
    Value *replayed = NULL;
    if (file_io_replay("remove_file", &replayed)) return replayed;
    int ok = remove(arg->data.str) == 0;
    int err = ok ? 0 : errno;
    if (!ok) return file_io_error("remove_file", arg->data.str, err);
    TRACE_NONDET_RECORD("remove_file", make_bool(1));
}

#ifdef EIGS_TEST_HOOKS
/* Supplied only by the dedicated fsync test binary.  Production builds have
 * neither the hook nor any runtime mechanism that can enable it. */
extern int eigs_test_fsync_hook(int fd, const char *kind);
#endif

static int eigs_sync_fd(int fd, const char *kind) {
#ifdef EIGS_TEST_HOOKS
    return eigs_test_fsync_hook(fd, kind);
#else
    (void)kind;
    return fsync(fd);
#endif
}

static Value *sync_path(Value *arg, const char *fn, int want_directory) {
    Value *replayed = NULL;
    if (file_io_replay(fn, &replayed)) return replayed;

    int fd = open(arg->data.str, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return file_io_error(fn, arg->data.str, errno);
    struct stat st;
    int ok = fstat(fd, &st) == 0;
    int err = ok ? 0 : errno;
    if (ok && ((want_directory && !S_ISDIR(st.st_mode)) ||
               (!want_directory && !S_ISREG(st.st_mode)))) {
        ok = 0;
        err = want_directory ? ENOTDIR : EISDIR;
    }
    if (ok && eigs_sync_fd(fd, fn) != 0) {
        ok = 0;
        err = errno;
    }
    if (close(fd) != 0 && ok) {
        ok = 0;
        err = errno;
    }
    if (!ok) return file_io_error(fn, arg->data.str, err);
    if (want_directory) TRACE_NONDET_RECORD("dir_sync", make_bool(1));
    TRACE_NONDET_RECORD("file_sync", make_bool(1));
}

/* file_sync of path — flush a regular file's data and metadata to storage. */
Value* builtin_file_sync(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "file_sync")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "file_sync", "a string path", make_bool(0));
    return sync_path(arg, "file_sync", 0);
}

/* dir_sync of path — flush directory-entry changes to storage. */
Value* builtin_dir_sync(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "dir_sync")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "dir_sync", "a string path", make_bool(0));
    return sync_path(arg, "dir_sync", 1);
}

/* ==== BUILTIN: read_text ==== */
/* Taped filesystem errors use a result shape that cannot be successful: a
 * one-string list for readers/mkdir, and [message, null] for ls (whose normal
 * result may itself be a one-string list). */
static Value *file_io_error_message(const char *fn, const char *message) {
    int taped = trace_core_kind_declared(fn);
    if (taped && __builtin_expect(g_trace_enabled, 0)) {
        trace_nondet_error(fn, NULL, message);
    }
    rt_error(EK_IO, 0, "%s", message);
    return make_null();
}

Value *file_io_error(const char *fn, const char *path, int err) {
    char message[3900];
    snprintf(message, sizeof(message), "%s: '%s': %s",
             fn, path, strerror(err));
    return file_io_error_message(fn, message);
}

Value *file_recorded_error(ErrKind kind, const char *fn, const char *path,
                           const char *defect) {
    char message[3900];
    snprintf(message, sizeof(message), "%s: '%s': %s", fn, path, defect);
    if (trace_core_kind_declared(fn) && __builtin_expect(g_trace_enabled, 0)) {
        trace_nondet_error(fn, err_kind_name(kind), message);
    }
    rt_error(kind, 0, "%s", message);
    return make_null();
}

/* Return zero only when replay is disabled.  Once replay is enabled every
 * result, including an unservable/corrupt record, short-circuits live I/O. */
int file_io_replay(const char *fn, Value **out) {
    *out = NULL;
    if (!__builtin_expect(g_replay_enabled, 0)) return 0;
    if (trace_replay_refuse_off_owner(fn)) { *out = make_null(); return 1; }
    Value *v = NULL;
    if (!trace_replay_take(fn, &v)) {
        if (!g_has_error) rt_error(EK_IO, 0, "%s: unservable replay record", fn);
        *out = make_null();
        return 1;
    }
    if (v && v->type == VAL_LIST && v->data.list.count >= 1 &&
        list_elem_type(v, 0) == VAL_STR &&
        ((strcmp(fn, "ls") != 0 && v->data.list.count == 1) ||
         (strcmp(fn, "ls") == 0 && v->data.list.count == 2 &&
          list_elem_type(v, 1) == VAL_NULL))) {
        const char *message = list_get_ref(v, 0)->data.str;
        rt_error(EK_IO, 0, "%s", message);
        val_decref(v);
        *out = make_null();
        return 1;
    }
    /* Only tensor_load records this tagged error form.  In particular, an
     * ls answer containing exactly two strings is an ordinary answer. */
    if (strcmp(fn, "tensor_load") == 0 && v && v->type == VAL_LIST &&
        v->data.list.count == 2 &&
        list_elem_type(v, 0) == VAL_STR && list_elem_type(v, 1) == VAL_STR) {
        const char *kind = list_get_ref(v, 0)->data.str;
        ErrKind ek = strcmp(kind, "value") == 0 ? EK_VALUE :
                     strcmp(kind, "limit") == 0 ? EK_LIMIT : EK_IO;
        rt_error(ek, 0, "%s", list_get_ref(v, 1)->data.str);
        val_decref(v);
        *out = make_null();
        return 1;
    }
    *out = v;
    return 1;
}

/* A size hint can exceed the bytes still available. A short read at EOF
 * succeeds, but no prefix is a result if stdio also reported an error.
 * Save the read error before closing the stream. */
static int reader_read_and_close(FILE *f, void *buf, size_t size, size_t *got) {
    errno = 0;
    *got = fread(buf, 1, size, f);
    int err = errno;
    int failed = ferror(f);
    fclose(f);
    return failed ? (err ? err : EIO) : 0;
}

/* A negative length selects read_stream_bounded. Return an errno on failure. */
static int reader_size_hint(FILE *f, long *len) {
    struct stat st;
    int stat_err = 0;
    if (fstat(fileno(f), &st) != 0) stat_err = errno ? errno : EIO;
    else if (S_ISDIR(st.st_mode)) return EISDIR;

    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (*len != 0) return 0;
    /* Without a file kind, neither assume EOF nor probe a possible device. */
    if (stat_err) return stat_err;
    if (!S_ISREG(st.st_mode)) return 0;

    /* Some regular files (e.g. /proc/self/status) report zero but have
     * data. Probe before allocating stream storage for a truly empty file.
     * Leave seekable devices alone and put back the first byte for fread. */
    clearerr(f);
    errno = 0;
    int first = fgetc(f);
    if (first == EOF) {
        if (ferror(f)) return errno ? errno : EIO;
        return 0;
    }
    if (ungetc(first, f) == EOF) return EIO;
    *len = -1;
    return 0;
}

#define READ_BYTES_BUF_DEFAULT_CAP (10LL * 1024 * 1024)
#define READ_BYTES_BUF_HARD_CAP    (512LL * 1024 * 1024)

/* File readers and captured stdout share the same N5 byte limit. */
static const char *parse_max_bytes(const char *fn, Value *args, int index,
                                   long long *cap) {
    EIGS_VIEW(mv_view);
    Value *mv = list_get_view(args, index, &mv_view);
    if (!mv || !val_is_number(mv)) {
        return "max_bytes to be a number";
    }
    int64_t exact = eigs_int_arg(mv, fn);
    if (g_has_error) return NULL;
    if (exact < 1) return "max_bytes to be a positive number";
    if (exact > READ_BYTES_BUF_HARD_CAP) {
        rt_error(EK_VALUE, 0,
                 "%s: max_bytes must be an exact integer in 1..%lld (got %lld)",
                 fn, READ_BYTES_BUF_HARD_CAP, (long long)exact);
        return NULL;
    }
    *cap = (long long)exact;
    return "";
}

/* Parse the cap before the tape boundary so live and replay calls use the
 * same policy. A nonempty result describes the expected argument for the
 * reader's type error. NULL means the parser already raised. */
static const char *reader_cap_parse(const char *fn, Value *arg, Value **path,
                                    long long *cap) {
    *path = arg;
    *cap = READ_BYTES_BUF_DEFAULT_CAP;
    if (arg && arg->type == VAL_LIST) {
        if (arg->data.list.count < 1) {
            rt_error(EK_TYPE, 0, "%s requires a path: %s of path, or %s of [path, max_bytes]",
                     fn, fn, fn);
            return NULL;
        }
        *path = list_get_ref(arg, 0);
        if (arg->data.list.count >= 2) {
            const char *guard = parse_max_bytes(fn, arg, 1, cap);
            if (!guard || *guard) return guard;
        }
    }
    if (!*path || (*path)->type != VAL_STR) {
        return "a string path";
    }
    return "";
}

/* A replay take already copied the size into any active recording. */
static void reader_cap_raise(const char *fn, const char *path, long long len,
                             long long cap, int live) {
    if (live && __builtin_expect(g_trace_enabled, 0)) {
        trace_nondet_integer(fn, EIGS_NARROW(int64_t, len));
    }
    rt_error(EK_IO, 0,
             "%s: '%s' is %lld bytes, over the %lld-byte cap — pass %s of "
             "[path, max_bytes] (hard ceiling %lld) to raise it",
             fn, path, len, cap, fn, READ_BYTES_BUF_HARD_CAP);
}

/* Without a reliable size, grow only as data arrives and stop after
 * cap+1 bytes: that is enough to distinguish success from the capped error
 * without turning an infinite stream into an unbounded allocation. */
static int read_stream_bounded(FILE *f, size_t cap, unsigned char **out,
                               size_t *out_len, int *read_err) {
    unsigned char *buf = NULL;
    size_t len = 0, alloc = 0;
    while (len <= cap) {
        size_t room = alloc - len;
        if (room == 0) {
            size_t next = alloc ? alloc * 2 : 65536;
            if (next > cap + 1) next = cap + 1;
            unsigned char *grown = realloc(buf, next ? next : 1);
            if (!grown) { free(buf); *read_err = ENOMEM; return 0; }
            buf = grown;
            alloc = next;
            room = alloc - len;
        }
        /* Do not mistake the preceding failed seek's ESPIPE for a read error
         * on implementations where stdio sets ferror without setting errno. */
        errno = 0;
        size_t got = fread(buf + len, 1, room, f);
        len += got;
        if (got < room) {
            if (ferror(f)) {
                *read_err = errno ? errno : EIO;
                free(buf);
                return 0;
            }
            break;
        }
        if (len == cap + 1) break;
    }
    *out = buf;
    *out_len = len;
    return 1;
}

static int replay_reader_size(const char *fn, Value *v, long long *out) {
    /* v8 records sizes as exact ints. A float-kind token, even an integral
     * one, is corrupt metadata; never round it through the numeric bridge. */
    if (!v || v->type != VAL_INT || VAL_I64_RAW(v) < 0) {
        rt_error(EK_IO, 0,
                 "%s: replay record size is not an exact integer in range; "
                 "refusing to replay", fn);
        return 0;
    }
    *out = (long long)VAL_I64_RAW(v);
    return 1;
}

/* read_text of "path" → file contents as string; I/O failure raises EK_IO. */
/* A refused list allocation can leave a partial result. The tape must
 * carry the full input so replay attempts the original allocation. */
static Value *finish_byte_list(unsigned char *buf, size_t nread) {
    Value *result = make_list(EIGS_NARROW(int, nread));
    for (size_t i = 0; i < nread; i++)
        list_append_owned(result, make_int(buf[i]));
    if (__builtin_expect(g_trace_enabled, 0)) trace_nondet_byte_list(buf, nread);
    free(buf);
    return result;
}

/* read_bytes of path — read binary file, return list of byte values (0-255) */
Value* builtin_read_bytes(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "read_bytes");
    if (reject_nul_args(arg, 0, 1, "read_bytes")) return make_null();
    Value *path;
    long long cap;
    const char *guard = reader_cap_parse("read_bytes", arg, &path, &cap);
    if (!guard) return make_null();
    ARG_GUARD(*guard, "read_bytes", guard, make_null());
    Value *replayed = NULL;
    if (file_io_replay("read_bytes", &replayed)) {
        if (replayed->type == VAL_INT || replayed->type == VAL_FLOAT) {
            long long len;
            if (!replay_reader_size("read_bytes", replayed, &len)) {
                val_decref(replayed);
                return make_null();
            }
            val_decref(replayed);
            reader_cap_raise("read_bytes", path->data.str, len, cap, 0);
            return make_null();
        }
        return replayed;
    }
    FILE *f = fopen(path->data.str, "rb");
    if (!f) return file_io_error("read_bytes", path->data.str, errno);
    long len;
    int err = reader_size_hint(f, &len);
    if (err) {
        fclose(f);
        return file_io_error("read_bytes", path->data.str, err);
    }
    if (len < 0) {
        clearerr(f);
        unsigned char *buf = NULL;
        size_t nread = 0;
        int read_err = 0;
        if (!read_stream_bounded(f, EIGS_NARROW(size_t, cap), &buf, &nread, &read_err)) {
            fclose(f);
            return file_io_error("read_bytes", path->data.str, read_err);
        }
        fclose(f);
        if (nread > EIGS_NARROW(size_t, cap)) {
            free(buf);
            reader_cap_raise("read_bytes", path->data.str, EIGS_NARROW(long long, nread), cap, 1);
            return make_null();
        }
        /* Stream growth uses raw scratch. At conversion hold exactly the
         * same tracked input as a regular file and its replay. */
        if (nread && eigs_heap_capped()) buf = xrealloc(buf, nread);
        return finish_byte_list(buf, nread);
    }
    if ((long long)len > cap) {
        fclose(f);
        reader_cap_raise("read_bytes", path->data.str, (long long)len, cap, 1);
        return make_null();
    }
    unsigned char *buf = xmalloc(len);
    if (!buf) { fclose(f); TRACE_NONDET_RECORD("read_bytes", make_null()); }
    size_t nread;
    err = reader_read_and_close(f, buf, EIGS_NARROW(size_t, len), &nread);
    if (err) {
        free(buf);
        return file_io_error("read_bytes", path->data.str, err);
    }
    return finish_byte_list(buf, nread);
}

/* read_bytes_buf of path — read binary file, return VAL_BUFFER of byte values.
 * read_bytes_buf of [path, max_bytes] — opt-in cap override (#601).
 * Zero per-element allocation; O(1) indexed access.
 *
 * Cap policy (#601): the 1-arg form keeps the historical 10 MB cap (the
 * security posture is unchanged — a script that never asks for more never
 * gets more). An over-cap file RAISES a catchable `io` error naming the
 * size and the active cap; the old behavior returned null, which was
 * indistinguishable from "file missing" and surfaced downstream as a
 * misleading diagnosis (DeslanStudio: a >10 MB WAV died as "not a WAV
 * file"). max_bytes is bounded by a 512 MB hard ceiling: a VAL_BUFFER
 * holds one double per byte (8x expansion — 512 MB of file is already
 * ~4 GiB resident), so the ceiling keeps the opt-in from becoming an
 * unbounded fs->RAM amplifier while blocking no realistic asset.
 * Missing/unopenable files raise EK_IO, like the other file readers. */
Value* builtin_read_bytes_buf(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "read_bytes_buf");
    if (reject_nul_args(arg, 0, 1, "read_bytes_buf")) return make_null();
    /* Deterministic argument parse, BEFORE the tape boundary: a bad call
     * shape takes the same path live and under replay, consuming no N
     * record either way. */
    Value *path;
    long long cap;
    const char *guard = reader_cap_parse("read_bytes_buf", arg, &path, &cap);
    if (!guard) return make_null();
    ARG_GUARD(*guard, "read_bytes_buf", guard, make_null());

    /* Tape boundary. Success records the VAL_BUFFER; unopenable file
     * records an impossible-success error list. Over-cap reads record the
     * known size or the stream's first excess byte count as a VAL_INT.
     * Replay serves this verdict without live filesystem I/O. */
    if (__builtin_expect(g_replay_enabled, 0)) {
        Value *tv = NULL;
        if (file_io_replay("read_bytes_buf", &tv)) {
            if (tv && (tv->type == VAL_INT || tv->type == VAL_FLOAT)) {
                long long len;
                if (!replay_reader_size("read_bytes_buf", tv, &len)) {
                    val_decref(tv);
                    return make_null();
                }
                val_decref(tv);
                reader_cap_raise("read_bytes_buf", path->data.str, len, cap, 0);
                return make_null();
            }
            return tv;
        }
    }
    FILE *f = fopen(path->data.str, "rb");
    if (!f) return file_io_error("read_bytes_buf", path->data.str, errno);
    long len;
    int err = reader_size_hint(f, &len);
    if (err) {
        fclose(f);
        return file_io_error("read_bytes_buf", path->data.str, err);
    }
    if (len < 0) {
        clearerr(f);
        unsigned char *buf = NULL;
        size_t nread = 0;
        int read_err = 0;
        if (!read_stream_bounded(f, EIGS_NARROW(size_t, cap), &buf, &nread, &read_err)) {
            fclose(f);
            return file_io_error("read_bytes_buf", path->data.str, read_err);
        }
        fclose(f);
        if (nread > EIGS_NARROW(size_t, cap)) {
            free(buf);
            reader_cap_raise("read_bytes_buf", path->data.str,
                             EIGS_NARROW(long long, nread), cap, 1);
            return make_null();
        }
        if (!vm_charge_byte_buffer(nread)) {
            free(buf);
            TRACE_NONDET_RECORD("read_bytes_buf", make_null());
        }
        /* Match the tracked conversion input used for seekable reads. */
        if (nread && eigs_heap_capped()) buf = xrealloc(buf, nread);
        Value *v = xcalloc(1, sizeof(Value));
        v->type = VAL_BUFFER;
        v->data.buffer.owner = value_owner();
        v->data.buffer.count = EIGS_NARROW(int, nread);
        v->data.buffer.data = xcalloc(nread ? nread : 1, sizeof(double));
        v->refcount = 1;
        for (size_t i = 0; i < nread; i++) v->data.buffer.data[i] = (double)buf[i];
        free(buf);
        TRACE_NONDET_RECORD("read_bytes_buf", v);
    }
    if ((long long)len > cap) {
        fclose(f);
        reader_cap_raise("read_bytes_buf", path->data.str, (long long)len, cap, 1);
        return make_null();
    }
    if (!vm_charge_byte_buffer(EIGS_NARROW(size_t, len))) {
        fclose(f);
        TRACE_NONDET_RECORD("read_bytes_buf", make_null());
    }
    unsigned char *buf = xmalloc(len);
    if (!buf) { fclose(f); TRACE_NONDET_RECORD("read_bytes_buf", make_null()); }
    size_t nread;
    err = reader_read_and_close(f, buf, EIGS_NARROW(size_t, len), &nread);
    if (err) {
        free(buf);
        return file_io_error("read_bytes_buf", path->data.str, err);
    }
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_BUFFER;
    v->data.buffer.owner = value_owner();
    v->data.buffer.count = EIGS_NARROW(int, nread);
    v->data.buffer.data = xcalloc(nread > 0 ? nread : 1, sizeof(double));
    v->refcount = 1;
    for (size_t i = 0; i < nread; i++)
        v->data.buffer.data[i] = (double)buf[i];
    free(buf);
    TRACE_NONDET_RECORD("read_bytes_buf", v);
}

Value* builtin_read_text(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "read_text");
    if (reject_nul_args(arg, 0, 1, "read_text")) return make_null();
    Value *path;
    long long cap;
    const char *guard = reader_cap_parse("read_text", arg, &path, &cap);
    if (!guard) return make_null();
    ARG_GUARD(*guard, "read_text", guard, make_str(""));
    Value *replayed = NULL;
    if (file_io_replay("read_text", &replayed)) {
        if (replayed->type == VAL_INT || replayed->type == VAL_FLOAT) {
            long long len;
            if (!replay_reader_size("read_text", replayed, &len)) {
                val_decref(replayed);
                return make_null();
            }
            val_decref(replayed);
            reader_cap_raise("read_text", path->data.str, len, cap, 0);
            return make_null();
        }
        return replayed;
    }
    FILE *f = fopen(path->data.str, "rb");
    if (!f) return file_io_error("read_text", path->data.str, errno);
    long len;
    int err = reader_size_hint(f, &len);
    if (err) {
        fclose(f);
        return file_io_error("read_text", path->data.str, err);
    }
    if (len < 0) {
        clearerr(f);
        unsigned char *stream = NULL;
        size_t nread = 0;
        int read_err = 0;
        if (!read_stream_bounded(f, EIGS_NARROW(size_t, cap), &stream, &nread, &read_err)) {
            fclose(f);
            return file_io_error("read_text", path->data.str, read_err);
        }
        fclose(f);
        if (nread > EIGS_NARROW(size_t, cap)) {
            free(stream);
            reader_cap_raise("read_text", path->data.str, EIGS_NARROW(long long, nread), cap, 1);
            return make_null();
        }
        Value *result = make_str_len(nread ? (const char *)stream : "", nread);
        free(stream);
        TRACE_NONDET_RECORD("read_text", result);
    }
    if ((long long)len > cap) {
        fclose(f);
        reader_cap_raise("read_text", path->data.str, (long long)len, cap, 1);
        return make_null();
    }
    /* Charge the string once, as replay's make_str_len does. Holding a
     * second tracked copy across that check moves the live crossing. */
    size_t size = EIGS_NARROW(size_t, len);
    (void)sandbox_charge(size + 1);
    char *buf = xmalloc(size + 1);
    size_t read;
    err = reader_read_and_close(f, buf, size, &read);
    if (err) {
        free(buf);
        return file_io_error("read_text", path->data.str, err);
    }
    buf[read] = '\0';
    if (read < size) buf = xrealloc(buf, read + 1);
    Value *result = make_str_owned_len(buf, read);
    TRACE_NONDET_RECORD("read_text", result);
}

/* ==== BUILTIN: read_line ==== */
/* read_line of null — blocking line read from stdin via getline(3):
 * returns the next line including its line terminator, or null at EOF.
 * Thus "\r\n" stays byte-exact and a terminated final line differs from
 * an unterminated one. An empty line is "\n" — distinguishable from EOF.
 * The line-oriented stdin primitive (#558). Unlike read_text of
 * "/dev/stdin", this returns one line per call rather than consuming the
 * stream through EOF. Nondeterministic input →
 * tape-first: TAKE/RECORD like read_bytes, so under EIGS_REPLAY the
 * recorded lines are served and no live stdin read runs. */
Value* builtin_read_line(Value *arg) {
    REQUIRE_NO_ARG(arg, "read_line");
    Value *replayed = NULL;
    if (file_io_replay("read_line", &replayed)) return replayed;
    char *line = NULL;
    size_t cap = 0;
    errno = 0;
    ssize_t n = getline(&line, &cap, stdin);
    int err = errno;
    /* A nonblocking stdin can deliver a prefix and set the error indicator
     * in the same call. Never publish that prefix as a complete line. */
    if (ferror(stdin) || (n < 0 && !feof(stdin))) {
        clearerr(stdin);
        free(line);
        return file_io_error("read_line", "stdin", err ? err : EIO);
    }
    if (n < 0) {
        free(line);
        TRACE_NONDET_RECORD("read_line", make_null());
    }
    Value *v = make_str_len(line, EIGS_NARROW(size_t, n));
    free(line);
    TRACE_NONDET_RECORD("read_line", v);
}

/* ==== BUILTIN: write_text ==== */
/* write_text of ["path", text] → true on success; I/O failure raises EK_IO. */
Value* builtin_write_text(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "write_text");
    if (reject_nul_args(arg, 0, 1, "write_text")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "write_text", "[path, text]", make_bool(0));
    EIGS_VIEW(path_val_view);
    Value *path_val = list_get_view(arg, 0, &path_val_view);
    EIGS_VIEW(text_val_view);
    Value *text_val = list_get_view(arg, 1, &text_val_view);
    ARG_GUARD(!path_val || path_val->type != VAL_STR ||
              !text_val || text_val->type != VAL_STR,
              "write_text", "two strings", make_bool(0));
    Value *replayed = NULL;
    if (file_io_replay("write_text", &replayed)) return replayed;
    FILE *f = xfopen_write(path_val->data.str, "wb");
    /* Both arguments were accepted by the guards above; a NULL FILE* is
     * xfopen_write failing (missing directory, permissions, sandbox), which
     * raises EK_IO with the path and the OS reason, as the header says (#1668). */
    if (!f) {
        int err = errno;
        return file_io_error("write_text", path_val->data.str, err);
    }
    size_t len = val_str_len(text_val);
    size_t written = fwrite(text_val->data.str, 1, len, f);
    int write_err = written == len ? 0 : errno;
    int close_ok = (fclose(f) == 0);
    int close_err = errno;
    if (written != len || !close_ok)
        return file_io_error("write_text", path_val->data.str,
                             write_err ? write_err : (close_err ? close_err : EIO));
    TRACE_NONDET_RECORD("write_text", make_bool(1));
}

/* ==== BUILTIN: exec_capture ==== */
/* A flat list is argv. The nested form adds seconds (null for no
 * deadline when setting a cap) and an optional stdout byte limit. */
static Value* exec_capture_result(int code, char *output, size_t len) {
    Value *result = make_list(2);
    list_append_owned(result, make_int(code));
    list_append_owned(result, output ? make_str_owned_len(output, len) : make_str(""));
    return result;
}

static int capture_remaining_ms(const struct timespec *deadline) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t ms = (deadline->tv_sec - now.tv_sec) * 1000LL
                 + (deadline->tv_nsec - now.tv_nsec) / 1000000;
    if (ms <= 0) return 0;
    return ms > INT_MAX ? INT_MAX : EIGS_NARROW(int, ms);
}

/* The pipe can close before the command exits. The same deadline
 * covers both reads and waiting for that child. Always reap on refusal. */
static int capture_finish(pid_t pid, int stop, const struct timespec *deadline) {
    int status, timed_out = 0;
    for (;;) {
        if (stop) {
            kill(pid, SIGKILL);
            deadline = NULL;
            stop = 0;
        }
        pid_t done = waitpid(pid, &status, deadline ? WNOHANG : 0);
        if (done == pid) {
            if (timed_out) return -2;
            return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }
        if (done < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        /* A zero result is possible only on the timed WNOHANG path. */
        if (!capture_remaining_ms(deadline)) {
            stop = timed_out = 1;
        } else {
            poll(NULL, 0, 1);
        }
    }
}

Value* builtin_exec_capture(Value *arg) {
    /* replay refuses the exec; the refusal belongs to the replay
     * layer and [-1, ""] is exec_capture's documented "did not run". */
    /* #1008: these launder through a HELPER, so no `return make_float(-1)`
     * appears and the classifier's matcher — which enumerates literal soft
     * returns — cannot see them at all. Since #2502 ARG_GUARD never
     * evaluates its soft argument, so the helper is never called here and
     * allocates nothing; a wrong-shaped argument raises type_mismatch in
     * every EIGS_STRICT state. */
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 1,
              "exec_capture", "[command, ...] or [[command, ...], timeout]",
              exec_capture_result(-1, NULL, 0));
    /* replay refuses the exec; the refusal belongs to the replay
     * layer and [-1, ""] is exec_capture's documented "did not run". #1072:
     * after the argument guard, so a wrong-typed call errs the same way in
     * both modes. */

    int64_t timeout_ms = -1;
    long long max_bytes = READ_BYTES_BUF_DEFAULT_CAP;
    Value *cmd_list = arg;
    if (arg->data.list.count >= 2 && list_elem_type(arg, 0) == VAL_LIST) {
        /* This bound applies only to the alternate outer shape; a plain
         * command list may contain any number of argv strings. */
        ARG_GUARD(arg->data.list.count > 3,
                  "exec_capture", "at most three command options", make_null());
        cmd_list = list_get_ref(arg, 0);
        if (arg->data.list.count == 3) {
            const char *guard = parse_max_bytes("exec_capture", arg, 2, &max_bytes);
            if (!guard) return make_null();
            ARG_GUARD(*guard, "exec_capture", guard, make_null());
        }
        if (arg->data.list.count != 3 || list_elem_type(arg, 1) != VAL_NULL) {
            ARG_GUARD(list_elem_type(arg, 1) != VAL_FLOAT && list_elem_type(arg, 1) != VAL_INT,
                      "exec_capture", "a numeric timeout", make_null());
            double seconds = eigs_list_float(arg, 1, "exec_capture");
            if (g_has_error) return make_null();
            /* The receiving API is poll(2), whose timeout is C int milliseconds.
             * Own the scaled temporary until the borrowing magnitude reader has
             * finished, including on its raise path. */
            Value *milliseconds = make_float(seconds * 1000.0);
            int ok = eigs_magnitude_arg(milliseconds, INT_MIN, INT_MAX, &timeout_ms,
                                        "exec_capture");
            val_decref(milliseconds);
            if (!ok || g_has_error) return make_null();
        }
    }
    ARG_GUARD(cmd_list->data.list.count < 1,
              "exec_capture", "a non-empty command list", exec_capture_result(-1, NULL, 0));

    int total = cmd_list->data.list.count;
    if (reject_nul_args(cmd_list, 0, total, "exec_capture")) return make_null();

    /* Validate every argv element before the replay boundary. A malformed
     * live call must raise the same argument error under replay, rather than
     * being hidden by the generic subprocess refusal. */
    for (int i = 0; i < total; i++) {
        if (list_elem_type(cmd_list, i) != VAL_STR) {
            ARG_GUARD(1, "exec_capture", "a list of strings",
                      exec_capture_result(-1, NULL, 0));
        }
    }
    if (replay_blocks("exec_capture", "subprocess/concurrency")) return exec_capture_result(-1, NULL, 0);

    /* Build argv array */
    char **argv = xmalloc_array(EIGS_NARROW(size_t, total) + 1, sizeof(char*));
    /* the allocation failed, so no command was run — a resource
     * outcome, not an argument the caller got wrong. */
    if (!argv) return exec_capture_result(-1, NULL, 0);
    for (int i = 0; i < total; i++) {
        EIGS_VIEW(v_view);
        Value *v = list_get_view(cmd_list, i, &v_view);
        if (!v || v->type != VAL_STR) {
            free(argv);
            ARG_GUARD(1, "exec_capture", "a list of strings", exec_capture_result(-1, NULL, 0));
        }
        argv[i] = v->data.str;
    }
    argv[total] = NULL;

    /* Create pipe for stdout capture. FD_CLOEXEC on both ends so the pipe
     * doesn't leak into siblings of subsequent exec_capture / proc_spawn
     * children — see issue #149. The child reroutes the write end into
     * stdout, clearing FD_CLOEXEC so stdout survives execvp. */
    int pipefd[2];
    /* pipe() failed (fd exhaustion), so the child was never
     * started — resource state, not a bad argument. */
    if (pipe(pipefd) != 0) { free(argv); return exec_capture_result(-1, NULL, 0); }
    (void)fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]); close(pipefd[1]);
        free(argv);
        /* fork() failed, so nothing ran. Resource state. */
        return exec_capture_result(-1, NULL, 0);
    }

    if (pid == 0) {
        /* Child: redirect stdout to pipe, stdin to /dev/null.
         * Reset SIGPIPE to SIG_DFL — a host may ignore it, and that
         * disposition survives exec; without an explicit reset here the
         * captured child silently no-ops on
         * broken-pipe writes instead of dying (issue #150). */
        signal(SIGPIPE, SIG_DFL);
#ifdef SIGXFSZ
        /* Ignored dispositions survive exec. Keep the CLI's file size
         * policy out of programs started by exec_capture (#3415). */
        if (signal(SIGXFSZ, SIG_DFL) == SIG_ERR) _exit(127);
#endif
        close(pipefd[0]);
        /* Hosts can start us with stdin and/or stdout closed. A pipe
         * endpoint can then be fd 1 already. dup2(1, 1) is a no-op,
         * including for FD_CLOEXEC. */
        if (pipefd[1] == STDOUT_FILENO) {
            if (fcntl(STDOUT_FILENO, F_SETFD, 0) < 0) _exit(127);
        } else {
            if (dup2(pipefd[1], STDOUT_FILENO) < 0) _exit(127);
            close(pipefd[1]);
        }
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull < 0) _exit(127);
        if (devnull != STDIN_FILENO) {
            if (dup2(devnull, STDIN_FILENO) < 0) _exit(127);
            close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127); /* exec failed */
    }

    /* Parent: read from pipe, close write end */
    close(pipefd[1]);
    free(argv);

    /* Compute deadline */
    struct timespec deadline;
    int has_timeout = (timeout_ms >= 0);
    if (has_timeout) {
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec += (time_t)(timeout_ms / 1000);
        deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
    }

    /* Read one byte beyond the limit to distinguish a complete result
     * from a truncated prefix. That byte also provides the terminator
     * on success. Only grow when a byte actually needs more space. */
    const size_t limit = EIGS_NARROW(size_t, max_bytes);
    size_t cap = limit < 4096 ? limit : 4096, len = 0;
    char *buf = eigs_try_resize(NULL, cap + 1);
    int timed_out = 0, read_error = 0, refused = !buf;
    while (!refused) {
        int poll_ms = has_timeout ? capture_remaining_ms(&deadline) : -1;
        if (!poll_ms) { timed_out = 1; break; }
        struct pollfd pfd = { .fd = pipefd[0], .events = POLLIN };
        int pr = poll(&pfd, 1, poll_ms);
        if (pr == 0) { timed_out = 1; break; }
        if (pr < 0) {
            if (errno == EINTR) continue;
            read_error = errno;
            break;
        }
        ssize_t n = read(pipefd[0], buf + len, cap + 1 - len);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            read_error = errno;
            break;
        }
        len += EIGS_NARROW(size_t, n);
        if (len > limit) break;
        if (len > cap) {
            size_t next = cap * 2 < limit ? cap * 2 : limit;
            char *grown = vm_heap_charge(next - cap) ? eigs_try_resize(buf, next + 1) : NULL;
            if (!grown) { refused = 1; break; }
            buf = grown;
            cap = next;
        }
    }
    close(pipefd[0]);
    int stop = timed_out || refused || read_error || len > limit;
    int code = capture_finish(pid, stop, has_timeout ? &deadline : NULL);
    if (refused || read_error || len > limit) {
        free(buf);
        if (refused) {
            if (!g_has_error) rt_error(EK_LIMIT, 0, "exec_capture: output allocation failed");
        } else if (read_error) {
            rt_error(EK_IO, 0, "exec_capture: reading stdout: %s", strerror(read_error));
        } else {
            rt_error(EK_IO, 0,
                     "exec_capture: stdout exceeds the %lld-byte cap, "
                     "pass [[command, ...], seconds, max_bytes] up to %lld bytes",
                     max_bytes, READ_BYTES_BUF_HARD_CAP);
        }
        return make_null();
    }

    /* Transfer the capture instead of making a second copy of up to
     * 512 MiB. Shrinking is optional, including after a timeout. */
    if (len < cap) {
        char *smaller = eigs_try_resize(buf, len + 1);
        if (smaller) buf = smaller;
    }
    buf[len] = '\0';
    return exec_capture_result(timed_out ? -2 : code, buf, len);
}

/* ==== BUILTIN: random_hex ==== */
/* random_hex of n → string of n random hex characters from /dev/urandom.
 * Capability builtin: provides randomness so .eigs libraries can generate tokens. */
Value* builtin_random_hex(Value *arg) {
    /* Only numeric lengths reach the tape, including zero. */
    ARG_GUARD(!arg || !val_is_number(arg), "random_hex", "a number of hex digits", make_str(""));
    int n = builtin_host_c_int(arg, "random_hex");
    if (g_has_error) return make_null();
    if (n <= 0 || n > 256) TRACE_NONDET_RET("random_hex", make_str(""));
    int bytes_needed = (n + 1) / 2;
    unsigned char raw[128];
    FILE *urand = fopen("/dev/urandom", "rb");
    if (!urand) TRACE_NONDET_RET("random_hex", make_str(""));
    size_t got = fread(raw, 1, bytes_needed, urand);
    fclose(urand);
    if (EIGS_NARROW(int, got) < bytes_needed) TRACE_NONDET_RET("random_hex", make_str(""));
    char hex[257];
    for (int i = 0; i < bytes_needed && i * 2 < n; i++)
        snprintf(hex + i * 2, 3, "%02x", raw[i]);
    hex[n] = '\0';
    TRACE_NONDET_RET("random_hex", make_str(hex));
}

/* write_bytes of [path, data, append?] — write raw bytes to a file.
 * `data` is a byte_buffer, list or numeric buffer of exact bytes in 0..255 (N5/Q1). `append`
 * (optional, default 0): 0 truncates the file, nonzero appends. Returns the
 * number of bytes written; I/O failure raises EK_IO. Unlike write_text this is
 * binary-clean — NUL bytes are written verbatim, not treated as terminators —
 * so it can carry CBOR / arbitrary binary. Surfaced by tidelog's append-only
 * log (write_text opens its target in truncate mode). */
Value* builtin_write_bytes(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "write_bytes");
    if (reject_nul_args(arg, 0, 1, "write_bytes")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "write_bytes", "[path, data] (optionally [path, data, append])", make_int(0));
    EIGS_VIEW(path_val_view);
    Value *path_val = list_get_view(arg, 0, &path_val_view);
    EIGS_VIEW(data_view);
    Value *data = list_get_view(arg, 1, &data_view);
    ARG_GUARD(!path_val || path_val->type != VAL_STR,
              "write_bytes", "a string path as its first argument", make_int(0));
    /* #1637: append is a flag -- a bool, or the older nonzero number. Any
     * other value raises rather than silently meaning "truncate". */
    int append = 0;
    if (arg->data.list.count >= 3) {
        EIGS_VIEW(fl_view);
        Value *fl = list_get_view(arg, 2, &fl_view);
        if (fl->type == VAL_BOOL) append = fl->data.boolean;
        else if (fl->type != VAL_NULL) append = (eigs_float_arg(fl, "write_bytes") != 0.0);
        if (g_has_error) return make_int(0);
    }

    int n = 0;
    if (data && data->type == VAL_LIST) {
        n = data->data.list.count;
    } else if (data && data->type == VAL_BYTES) {
        n = data->data.bytes.count;
    } else if (data && data->type == VAL_BUFFER) {
        n = data->data.buffer.count;
    } else {
        ARG_GUARD(1, "write_bytes",
                  "a list of byte values or a buffer as its second argument",
                  make_int(0));
    }

    unsigned char *out = xmalloc(EIGS_NARROW(size_t, n > 0 ? n : 1));
    for (int i = 0; i < n; i++) {
        /* Coercion, not a guard: a non-number element silently became 0.0 and
         * was written as a NUL byte, so `write_bytes of [p, ["a","b"]]` wrote
         * two zero bytes and reported success. Same class as join/str_replace
         * — no stand-in return, so invisible to the classifier. The free()
         * matters: the raise below returns, and `out` is already allocated. */
        if (data->type == VAL_LIST && (list_elem_type(data, i) != VAL_FLOAT && list_elem_type(data, i) != VAL_INT)) {   /* #1637/#2502: any non-number, a bool included, in every EIGS_STRICT state */
            free(out);
            rt_error(EK_TYPE, 0, "write_bytes: expected every element to be a number");
            return make_null();
        }
        if (data->type == VAL_BYTES)
            out[i] = data->data.bytes.data[i];
        else if (data->type == VAL_LIST)
            out[i] = eigs_slot_elem_byte(list_slot(data, i), "write_bytes");
        else
            buffer_byte_at(data, i, &out[i], "write_bytes");
        if (g_has_error) { free(out); return make_null(); }
    }
    Value *replayed = NULL;
    if (file_io_replay("write_bytes", &replayed)) { free(out); return replayed; }
    FILE *f = xfopen_write(path_val->data.str, append ? "ab" : "wb");
    /* The path was accepted by the guard above; a NULL FILE* is xfopen_write
     * failing, which raises EK_IO with the path and the OS reason, as the
     * header says (#1668). */
    if (!f) {
        int err = errno;
        free(out);
        return file_io_error("write_bytes", path_val->data.str, err);
    }
    size_t written = fwrite(out, 1, EIGS_NARROW(size_t, n), f);
    int write_err = written == EIGS_NARROW(size_t, n) ? 0 : errno;
    int close_ok = (fclose(f) == 0);
    int close_err = errno;
    free(out);
    if (!close_ok || written != EIGS_NARROW(size_t, n))
        return file_io_error("write_bytes", path_val->data.str,
                             write_err ? write_err : (close_err ? close_err : EIO));
    TRACE_NONDET_RECORD("write_bytes", make_int(EIGS_NARROW(int64_t, written)));
}

void register_host_builtins(Env *env) {
    /* @api {"name": "mkdir", "section": "file-i-o-load_file", "signature": "`mkdir of \"path\"`", "summary": "Create directory (and parents). `true` on success; I/O failure raises `io` with the path and OS reason. Trace-recorded: replay serves the recorded result and does not re-create the directory (#585).", "args": "`\"path\"`", "returns": "boolean", "example": "define example(path) as:\n    return mkdir of path"} */
    env_set_local_owned(env, "mkdir", make_builtin(builtin_mkdir));
    /* @api {"name": "ls", "section": "file-i-o-load_file", "signature": "`ls of \"path\"`", "summary": "List non-hidden directory entries as bytewise-sorted strings (the order of `LC_ALL=C ls -1`). I/O failure raises `io` with the path and OS reason. Trace-recorded, so replay is deterministic (#585).", "args": "`\"path\"`", "returns": "list", "example": "print of (ls of \".\")"} */
    env_set_local_owned(env, "ls", make_builtin(builtin_ls));
    /* @api {"name": "getcwd", "section": "file-i-o-load_file", "signature": "`getcwd of null`", "summary": "Current working directory as string. Trace-recorded, so replay is deterministic (#585)", "args": "`null`", "returns": "str", "example": "print of (getcwd of null)"} */
    env_set_local_owned(env, "getcwd", make_builtin(builtin_getcwd));
    /* @api {"name": "exe_path", "section": "file-i-o-load_file", "signature": "`exe_path of null`", "summary": "Absolute path of the running interpreter binary. Lets a script re-invoke the same interpreter (e.g. `exec_capture of [exe_path of null, file]`) without assuming `eigenscript` is on PATH. Trace-recorded, so replay is deterministic (#585)", "args": "`null`", "returns": "str", "example": "print of (exe_path of null)"} */
    env_set_local_owned(env, "exe_path", make_builtin(builtin_exe_path));
    /* @api {"name": "mktemp", "section": "file-i-o-load_file", "signature": "`mktemp of null`", "summary": "Create a temporary file in `TMPDIR` (or `/tmp` if unset or empty) and return its path. Failure raises a catchable `io` error with the directory and OS reason. Under `EIGS_REPLAY`, raises a filesystem-boundary error before creating a file.", "args": "`null`", "returns": "string", "example": "define example() as:\n    return mktemp of null"} */
    env_set_local_owned(env, "mktemp", make_builtin(builtin_mktemp));
    /* @api {"name": "stream_open", "section": "streaming-tensor-i-o-stream_open", "signature": "`stream_open of [\"path\", count]`", "summary": "Open file, write header for an integral `count` from 1 through 10,000,000 float64 values. Fractional counts raise `value` (N5); integral floats convert. Integral counts outside the cap raise a catchable `limit` error naming the path and cap, including under `EIGS_STRICT=0`. Returns `true` on success. Each thread owns one stream. Opening another closes the first before opening the replacement. A file error on the old stream, opening the file, or writing its header raises `io` with the failing path and system reason, leaving no stream open.", "args": "`[\"path\", count]`", "returns": "boolean", "example": "define example(path) as:\n    return stream_open of [path, 1]"} */
    env_set_local_owned(env, "stream_open", make_builtin(builtin_stream_open));
    /* @api {"name": "stream_write", "section": "streaming-tensor-i-o-stream_open", "signature": "`stream_write of value`", "summary": "Infinity and NaN pass through. Append one float64 to the open stream. Numeric inputs convert to float storage (Q2). Returns `true` on success and raises `value` if no stream is open. A short write raises `io` with the path and system reason. Further writes raise that first failure without writing.", "args": "`value`", "returns": "boolean", "example": "define example() as:\n    return stream_write of 3.5"} */
    env_set_local_owned(env, "stream_write", make_builtin(builtin_stream_write));
    /* @api {"name": "stream_close", "section": "streaming-tensor-i-o-stream_open", "signature": "`stream_close of null`", "summary": "Release the stream. Returns `true` on success and raises `value` if no stream is open. A prior write failure or a failed flush or close raises `io` with the path and first system reason. At thread end an unclosed stream closes automatically. A failure prints the path and reason on stderr and gives the CLI status 1 unless the program requested `exit of N`.", "args": "`null`", "returns": "boolean", "example": "define example() as:\n    return stream_close of null"} */
    env_set_local_owned(env, "stream_close", make_builtin(builtin_stream_close));
    /* @api {"name": "regex_match", "section": "regex-regex_match", "signature": "`regex_match of [s, pattern]`", "summary": "`[full_match, group1, ...]` or `[]`", "args": "`[s, pattern]`", "returns": "list", "example": "print of (regex_match of [\"abc\", \"a\"])"} */
    env_set_local_owned(env, "regex_match", make_builtin(builtin_match));
    /* @api {"name": "regex_find", "section": "regex-regex_match", "signature": "`regex_find of [s, pattern]`", "summary": "All matches as `[match1, match2, ...]`", "args": "`[s, pattern]`", "returns": "list", "example": "print of (regex_find of [\"abc\", \"a\"])"} */
    env_set_local_owned(env, "regex_find", make_builtin(builtin_match_all));
    /* @api {"name": "regex_replace", "section": "regex-regex_replace", "signature": "`regex_replace of [s, pattern, replacement]`", "summary": "Replace all matches", "args": "`[s, pattern, replacement]`", "returns": "str", "example": "print of (regex_replace of [\"abc\", \"a\", \"x\"])"} */
    env_set_local_owned(env, "regex_replace", make_builtin(builtin_regex_replace));
    /* @api {"name": "load_file", "section": "file-i-o-load_file", "signature": "`load_file of \"path.eigs\"`", "summary": "Execute a file in the current scope, yielding its top-level return value. Uses the same file-based resolution chain as `import` (below). A missing/unreadable path raises a catchable `io` error naming the roots tried; a parse/compile failure raises `parse`.", "args": "`\"path.eigs\"`", "returns": "top-level return value", "example": "define example() as:\n    return load_file of \"lib/string.eigs\""} */
    env_set_local_owned(env, "load_file", make_builtin(builtin_load_file));
    /* @api {"name": "file_exists", "section": "file-i-o-load_file", "signature": "`file_exists of \"path\"`", "summary": "`true` if the path exists (any kind: file, directory, device, fifo), `false` otherwise. A `stat` probe — never blocks (#1070: the old `fopen` probe hung on a reader-less fifo). Trace-recorded, so replay is deterministic (#585).", "args": "`\"path\"`", "returns": "bool", "example": "print of (file_exists of \"src/main.eigs\")"} */
    env_set_local_owned(env, "file_exists", make_builtin(builtin_file_exists));
    /* @api {"name": "is_dir", "section": "file-i-o-load_file", "signature": "`is_dir of \"path\"`", "summary": "`true` if the path names a directory, `false` for a plain file / missing path (#576 — replaces the `file_exists of \"path/.\"` probe). Trace-recorded, so replay is deterministic.", "args": "`\"path\"`", "returns": "bool", "example": "print of (is_dir of \"src/main.eigs\")"} */
    env_set_local_owned(env, "is_dir", make_builtin(builtin_is_dir));
    /* @api {"name": "realpath", "section": "file-i-o-load_file", "signature": "`realpath of \"path\"`", "summary": "Absolute physical path resolving symlinks, dot and parent components. Missing or inaccessible paths raise `io`. Embedded NUL raises `value`. Replay uses the recorded result.", "args": "`\"path\"`", "returns": "str", "example": "print of (realpath of \".\")"} */
    env_set_local_owned(env, "realpath", make_builtin(builtin_realpath));
    /* @api {"name": "is_file", "section": "file-i-o-load_file", "signature": "`is_file of \"path\"`", "summary": "`true` iff the path names a REGULAR file (`S_ISREG`); `false` for a directory, a device/fifo/socket or a missing path. `read_file_util` admits only regular files, so this is the probe a driver uses to match that contract (#1058). Trace-recorded, so replay is deterministic.", "args": "`\"path\"`", "returns": "bool", "example": "print of (is_file of \"src/main.eigs\")"} */
    env_set_local_owned(env, "is_file", make_builtin(builtin_is_file));
    /* @api {"name": "rename", "section": "buffers-byte_buffer", "signature": "`rename of [old, new]`", "summary": "Rename/replace a file. Atomic on POSIX (`rename(2)`) — a crash leaves either the old or the new file whole, never a mix; basis for crash-safe swaps. Returns `true`; I/O failure raises `io` with both paths and the OS reason. Trace-recorded result.", "args": "`[old, new]`", "returns": "boolean", "example": "define example(path) as:\n    return rename of [path, \"archive.txt\"]"} */
    env_set_local_owned(env, "rename", make_builtin(builtin_rename));
    /* @api {"name": "remove_file", "section": "buffers-byte_buffer", "signature": "`remove_file of path`", "summary": "Delete a file. Returns `true`; I/O failure raises `io` with the path and OS reason. Trace-recorded result.", "args": "`path`", "returns": "boolean", "example": "define example(path) as:\n    return remove_file of path"} */
    env_set_local_owned(env, "remove_file", make_builtin(builtin_remove_file));
    /* @api {"name": "file_sync", "section": "buffers-byte_buffer", "signature": "`file_sync of path`", "summary": "Flush a regular file's data and metadata with `fsync(2)`. A missing path or non-file raises `io`. Trace-recorded; replay returns the recorded result without opening or syncing the path.", "args": "`path`", "returns": "boolean", "example": "define example(path) as:\n    return file_sync of path"} */
    env_set_local_owned(env, "file_sync", make_builtin(builtin_file_sync));
    /* @api {"name": "dir_sync", "section": "buffers-byte_buffer", "signature": "`dir_sync of path`", "summary": "Flush directory-entry changes with `fsync(2)`. A missing path or non-directory raises `io`. Trace-recorded; replay returns the recorded result without opening or syncing the path.", "args": "`path`", "returns": "boolean", "example": "define example(path) as:\n    return dir_sync of path"} */
    env_set_local_owned(env, "dir_sync", make_builtin(builtin_dir_sync));
    /* @api {"name": "read_bytes", "section": "file-i-o-load_file", "signature": "`read_bytes of path` / `read_bytes of [path, max_bytes]`", "summary": "Read a file's or stream's raw bytes as a list of integers 0–255. The default cap is 10 MiB; `max_bytes` raises it up to the shared 512 MiB hard ceiling. Unseekable streams are read in chunks to EOF. Missing, unreadable, directory, and over-cap paths raise `io`; over-cap errors name the size, active cap, and `[path, max_bytes]` escape. An empty input returns `[]`. Trace-recorded, so replay is deterministic. The cap follows N5: integral floats convert; fractions raise `value`. Returned byte values are ints (N1/Q1). A failed read raises `io` and discards any bytes read before the error.", "args": "`path`", "returns": "list", "example": "define example(path) as:\n    return read_bytes of path"} */
    env_set_local_owned(env, "read_bytes", make_builtin(builtin_read_bytes));
    /* @api {"name": "read_bytes_buf", "section": "buffers-byte_buffer", "signature": "`read_bytes_buf of path` / `read_bytes_buf of [path, max_bytes]`", "summary": "Read binary file as a buffer. The default cap is 10 MiB; `max_bytes` raises it up to the shared 512 MiB hard ceiling. An over-cap `io` error names the size, active cap, and `[path, max_bytes]` escape. (A buffer stores one double per byte, so the ceiling bounds worst-case amplification.) Missing, unreadable, and directory paths raise `io` with the path and OS reason; an empty file returns an empty buffer. The cap follows N5: integral floats convert; fractions raise `value`. Byte data remains float buffer storage (Q2). A failed read raises `io` and discards any bytes read before the error.", "args": "`path`", "returns": "buffer", "example": "define example(path) as:\n    return read_bytes_buf of path"} */
    env_set_local_owned(env, "read_bytes_buf", make_builtin(builtin_read_bytes_buf));
    /* @api {"name": "read_text", "section": "file-i-o-load_file", "signature": "`read_text of path` / `read_text of [path, max_bytes]`", "summary": "Read file or stream contents as a string. The default cap is 10 MiB; `max_bytes` raises it up to the shared 512 MiB hard ceiling. Unseekable streams (including `/dev/stdin`, pipes, and FIFOs) are read in chunks to EOF. Missing, unreadable, directory, and over-cap paths raise `io`; over-cap errors name the size, active cap, and `[path, max_bytes]` escape. An empty input returns `\"\"`. The cap follows N5: integral floats convert; fractions raise `value`. A failed read raises `io` and discards any bytes read before the error.", "args": "`path`", "returns": "string", "example": "define example(path) as:\n    return read_text of path"} */
    env_set_local_owned(env, "read_text", make_builtin(builtin_read_text));
    /* @api {"name": "read_line", "section": "file-i-o-load_file", "signature": "`read_line of null`", "summary": "Blocking byte-exact line read from **stdin**: the returned string includes its line terminator (`\\n`, with a preceding `\\r` preserved), or `null` at EOF. Thus a terminated final line differs from an unterminated one, and an empty line is `\"\\n\"`. Pipes and redirected regular files have identical semantics. Trace-recorded, so replay is deterministic. A stdin error raises `io`, even partway through a line.", "args": "`null`", "returns": "string or null", "example": "define example() as:\n    return read_line of null"} */
    env_set_local_owned(env, "read_line", make_builtin(builtin_read_line));
    /* @api {"name": "write_text", "section": "file-i-o-load_file", "signature": "`write_text of [\"path\", text]`", "summary": "Write string to file (`true` on success); I/O failure raises `io` with the path and OS reason. Trace-recorded result. It opens the path for writing and truncates it, whatever kind of file it names: `write_text of [\"/dev/stderr\", s]` empties a log that stdout shares through `2>&1`. Use `eprint` for stderr.", "args": "`[\"path\", text]`", "returns": "boolean", "example": "define example(path) as:\n    return write_text of [path, \"Hello\"]"} */
    env_set_local_owned(env, "write_text", make_builtin(builtin_write_text));
    /* @api {"name": "write_bytes", "section": "buffers-byte_buffer", "signature": "`write_bytes of [path, <list\\|buffer\\|byte_buffer> {, append}]`", "summary": "Write raw bytes to a file. Binary-clean (NUL written verbatim, as in `write_text`). `append` (default 0): 0 truncates, nonzero appends. Returns bytes written; I/O failure raises `io` with the path and OS reason. Trace-recorded result. Every byte follows N5 then 0..255; fractions and out-of-range bytes raise `value` before I/O or replay. The written count is an int.", "args": "`[path, <list\\|buffer\\|byte_buffer> {, append}]`", "returns": "number", "example": "define example(path) as:\n    return write_bytes of [path, [65, 66]]"} */
    env_set_local_owned(env, "write_bytes", make_builtin(builtin_write_bytes));
    /* @api {"name": "exec_capture", "section": "file-i-o-load_file", "signature": "`exec_capture of [\"cmd\", \"arg1\", ...]`", "summary": "Run a command directly with stdin from /dev/null. The result is a list `[exit_code, stdout_text]`. An exec failure such as a missing program gives `[127, \"\"]`. Failure to start a child gives `[-1, \"\"]`. A signal gives `-1` with any captured output. Use `exec_capture of [[cmd, ...], seconds]` for a timeout (`[-2, partial_stdout]`). Seconds convert to milliseconds rounded half away from zero. An interval outside C int range raises `value` before launch (Q7 magnitude). Exactly 10 MiB of stdout is allowed by default. One byte more kills and reaps the child and raises `io` naming the cap. Set `exec_capture of [[cmd, ...], seconds, max_bytes]` for an exact integer limit from 1 to 536870912 bytes (512 MiB, N5). In this form `null` for seconds means no deadline.", "args": "`[\"cmd\", \"arg1\", ...]`", "returns": "list", "example": "define example() as:\n    return exec_capture of [\"echo\", \"hello\"]"} */
    env_set_local_owned(env, "exec_capture", make_builtin(builtin_exec_capture));
    /* @api {"name": "random_hex", "section": "file-i-o-load_file", "signature": "`random_hex of n`", "summary": "Generate n random hex characters from /dev/urandom (`\"\"` for `n <= 0` or `n > 256`). The count follows N5, then the C int range: integral floats convert; fractions raise `value` before replay or randomness.", "args": "`n`", "returns": "str", "example": "print of (random_hex of 4)"} */
    env_set_local_owned(env, "random_hex", make_builtin(builtin_random_hex));
    /* @api {"name": "tensor_save", "section": "persistence-tensor_save", "signature": "`tensor_save of [tensor, \"path\"]`", "summary": "Infinity and NaN pass through. Save a list or buffer tensor to a binary file and answer `true`. Empty tensors round-trip within those limits, including matrices with zero columns. Ragged rows raise `value` before the file is opened. A file that cannot be opened, written or closed raises a catchable `io` error with the system's reason; what was written before the failure is left on disk, as `write_text` leaves it. An over-cap tensor raises a catchable `limit` error before opening the file, including under `EIGS_STRICT=0`.", "args": "`[tensor, \"path\"]`", "returns": "boolean", "example": "define example(weights) as:\n    return tensor_save of [weights, \"weights.bin\"]"} */
    env_set_local_owned(env, "tensor_save", make_builtin(builtin_tensor_save));
    /* @api {"name": "tensor_load", "section": "persistence-tensor_save", "signature": "`tensor_load of \"path\"`", "summary": "Infinity and NaN pass through. Load a binary tensor. A zero-column matrix returns one empty list per row.", "args": "`\"path\"`", "returns": "loaded tensor", "example": "define example(path) as:\n    return tensor_load of path"} */
    env_set_local_owned(env, "tensor_load", make_builtin(builtin_tensor_load));
}

#endif /* EIGENSCRIPT_FREESTANDING */
