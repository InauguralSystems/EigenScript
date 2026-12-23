/* Hosted package compatibility (#1159, #2175). Neither the CLI nor import
 * needs to load a dependency to find out whether this binary can run it. */
#include "module_loader.h"

#if !EIGENSCRIPT_FREESTANDING
#include "fsutil.h"
#include "vm.h"
#include <limits.h>

#ifndef EIGENSCRIPT_VERSION
#define EIGENSCRIPT_VERSION "dev"
#endif

/* These are the switches that compile the implementations. In particular,
 * the presence of the inflate name does not imply zlib support. */
static const struct {
    const char *name, *target;
    int enabled;
} package_features[] = {
    {"audio","gfx",       EIGENSCRIPT_EXT_GFX},
    {"gfx",  "gfx",       EIGENSCRIPT_EXT_GFX},
    {"http", "server",    EIGENSCRIPT_EXT_HTTP},
    {"net",  "server",    EIGENSCRIPT_EXT_NET},
    {"db",   "server-db", EIGENSCRIPT_EXT_DB},
    {"zlib", "zlib",      EIGENSCRIPT_EXT_ZLIB},
    {NULL, NULL, 0}
};

/* Compare three decimal components without a machine-integer limit.
 * Advance *range up to (but not over) any following separator. */
static int compare_version(const char **range, int *order) {
    const char *actual = EIGENSCRIPT_VERSION;
    const char *wanted = *range;
    *order = 0;
    for (int i = 0; i < 3; ++i) {
        size_t a = strspn(actual, "0123456789");
        size_t b = strspn(wanted, "0123456789");
        if (!a || !b || (b > 1 && *wanted == '0')) return 0;
        if (!*order) *order = a == b ? memcmp(actual, wanted, a) : (a < b ? -1 : 1);
        actual += a;
        wanted += b;
        if (i != 2 && (*actual++ != '.' || *wanted++ != '.')) return 0;
    }
    *range = wanted;
    return !*actual;
}

static int version_satisfies(const char *s) {
    const char *space = " \t\r\n";
    for (;;) {
        s += strspn(s, space);
        int direction = *s == '<' ? -1 : *s == '>' ? 1 : 0;
        if (direction) ++s;
        int equal = *s == '=';
        if (equal) ++s;
        s += strspn(s, space);
        int order;
        if (!compare_version(&s, &order)) return 0;
        if (order == 0 && direction && !equal) return 0;
        if (order < 0 && direction != -1) return 0;
        if (order > 0 && direction != 1) return 0;
        s += strspn(s, space);
        if (!*s) return 1;
        if (*s++ != ',') return 0;
    }
}

static void describe_runtime(strbuf *errors) {
    strbuf_append(errors, ", running EigenScript " EIGENSCRIPT_VERSION " (capabilities: ");
    int any = 0;
    for (int i = 0; package_features[i].name; ++i) {
        if (!package_features[i].enabled) continue;
        if (any) strbuf_append(errors, ", ");
        strbuf_append(errors, package_features[i].name);
        any = 1;
    }
    if (!any) strbuf_append(errors, "none");
    strbuf_append_char(errors, ')');
}

static void check_requires(strbuf *errors, const char *name, Value *req) {
    EigsView version_view, caps_view;
    Value *version = NULL;
    Value *caps = req;
    if (req->type == VAL_DICT) {
        version = dict_get_view(req, "eigenscript", &version_view);
        caps = dict_get_view(req, "capabilities", &caps_view);
        if (req->data.dict.count != (version != NULL) + (caps != NULL)) {
            strbuf_append_fmt(errors, "package %s: unknown field in requires", name);
            return;
        }
    }
    if ((caps && caps->type != VAL_LIST) || (version && version->type != VAL_STR)) {
        strbuf_append_fmt(errors, "package %s: invalid requires in eigs.json", name);
        return;
    }
    if (version && !version_satisfies(version->data.str)) {
        strbuf_append_fmt(errors, "package %s requires eigenscript %s", name, version->data.str);
        describe_runtime(errors);
    }
    for (int i = 0; caps && i < caps->data.list.count; ++i) {
        if (list_elem_type(caps, i) != VAL_STR) {
            if (errors->len) strbuf_append_char(errors, '\n');
            strbuf_append_fmt(errors, "package %s: requires capabilities must be strings", name);
            return;
        }
        const char *cap = list_get_ref(caps, i)->data.str;
        int j = 0;
        while (package_features[j].name && strcmp(package_features[j].name, cap)) ++j;
        if (package_features[j].enabled) continue;
        if (errors->len) strbuf_append_char(errors, '\n');
        strbuf_append_fmt(errors, "package %s requires %s", name, cap);
        if (package_features[j].target)
            strbuf_append_fmt(errors, " (make %s)", package_features[j].target);
        else
            strbuf_append(errors, " (unknown capability)");
        describe_runtime(errors);
    }
}

/* --pkg check and import read a package's own manifest directly, without
 * loading lib/pkg.eigs. A dependency must be in just one group (#2213). */
static void check_manifest(strbuf *errors, const char *name, Value *manifest) {
    EigsView deps_view, dev_view, req_view;
    Value *deps = dict_get_view(manifest, "deps", &deps_view);
    Value *dev = dict_get_view(manifest, "dev_deps", &dev_view);
    if ((deps && deps->type != VAL_DICT) || (dev && dev->type != VAL_DICT)) {
        strbuf_append_fmt(errors, "package %s: deps and dev_deps must be objects", name);
        return;
    }
    if (deps && dev) {
        DICT_FOR_EACH(dev, i) {
            const char *key = dev->data.dict.keys[i];
            int found;
            dict_get_slot(deps, key, &found);
            if (found) {
                strbuf_append_fmt(errors, "package %s: %s appears in both deps and dev_deps", name, key);
                return;
            }
        }
    }
    Value *req = dict_get_view(manifest, "requires", &req_view);
    if (req) check_requires(errors, name, req);
}

/* #3182: under a heap cap this stops where a front end does. The caller looks
 * at compile_heap_stop: set, the manifest does not fit and nothing is known
 * about the package. */
char *eigs_package_requirements_error(const char *name, const char *path) {
    struct stat st;
    eigs_current->compile_heap_stop = 0;
    int found = lstat(path, &st);
    if (found < 0 && errno == ENOENT) return NULL;
    /* Follow manifest symlinks, but distinguish a dangling link from an
     * absent manifest. Refuse non-regular files before opening a FIFO. */
    if (found == 0 && S_ISLNK(st.st_mode)) found = stat(path, &st);
    strbuf errors;
    strbuf_init(&errors);
    int parse_errors = g_parse_errors;
    EIGS_HEAP_SOURCE_UNIT(unit);        /* 0 beside the unit of an import */
    eigs_heap_unit_read_begin(unit);
    eigs_current->front_end_depth++;
    eigs_diag_suppress_begin();
    long size = 0;
    char *text = found == 0 && S_ISREG(st.st_mode) && st.st_size < INT_MAX &&
                 !eigs_heap_compile_stop(EIGS_NARROW(size_t, st.st_size) + 1)
               ? read_file_util(path, &size) : NULL;
    if (!text) {
        strbuf_append_fmt(&errors, "package %s: cannot read eigs.json", name);
    } else {
        /* A replay reads no manifest, so whatever stayed of it would only count
         * in the recording. Its keys and number boxes go with it, and its parts
         * at once: a JSON tree has no cycles for which the collector should
         * keep them. */
        EnvInternTable *names = eigs_current->intern_tbl;
        eigs_current->intern_tbl = env_intern_table_new();
        eigs_current->intern_tbl->temporary = 1;
        EigsNumberPools pools = eigs_number_pools();
        int collects = g_gc_enabled;
        g_gc_enabled = 0;
        int pos = 0;
        Value *manifest = size < INT_MAX && !memchr(text, 0, size)
                        ? eigs_json_parse_complete(text, &pos) : NULL;
        free(text);
        if (!manifest || manifest->type != VAL_DICT) {
            strbuf_append_fmt(&errors, "package %s: invalid eigs.json", name);
        } else {
            check_manifest(&errors, name, manifest);
        }
        if (manifest) val_decref(manifest);
        g_gc_enabled = collects;
        eigs_number_pools_trim(pools);
        env_intern_table_unref(eigs_current->intern_tbl);
        eigs_current->intern_tbl = names;
    }
    eigs_diag_suppress_end();
    eigs_current->front_end_depth--;
    g_parse_errors = parse_errors;
    if (eigs_current->compile_heap_stop) {
        strbuf_free(&errors);
        strbuf_init(&errors);
        strbuf_append_fmt(&errors, "package %s: eigs.json does not fit under EIGS_MAX_HEAP", name);
    }
    if (errors.len) return strbuf_finish(&errors);
    strbuf_free(&errors);
    return NULL;
}
#endif
