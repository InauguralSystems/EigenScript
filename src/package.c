/* Hosted package compatibility (#1159, #2175). Neither the CLI nor import
 * needs to load a dependency to find out whether this binary can run it. */
#include "module_loader.h"

#if !EIGENSCRIPT_FREESTANDING
#include "fsutil.h"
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

char *eigs_package_requirements_error(const char *name, const char *path) {
    struct stat st;
    int found = lstat(path, &st);
    if (found < 0 && errno == ENOENT) return NULL;
    /* Follow manifest symlinks, but distinguish a dangling link from an
     * absent manifest. Refuse non-regular files before opening a FIFO. */
    if (found == 0 && S_ISLNK(st.st_mode)) found = stat(path, &st);
    strbuf errors;
    strbuf_init(&errors);
    long size = 0;
    char *text = found == 0 && S_ISREG(st.st_mode) && st.st_size < INT_MAX
               ? read_file_util(path, &size) : NULL;
    if (!text) {
        strbuf_append_fmt(&errors, "package %s: cannot read eigs.json", name);
    } else {
        int pos = 0;
        Value *manifest = size < INT_MAX && !memchr(text, 0, size)
                        ? eigs_json_parse_complete(text, &pos) : NULL;
        free(text);
        if (!manifest || manifest->type != VAL_DICT) {
            strbuf_append_fmt(&errors, "package %s: invalid eigs.json", name);
        } else {
            EigsView view;
            Value *req = dict_get_view(manifest, "requires", &view);
            if (req) check_requires(&errors, name, req);
        }
        if (manifest) val_decref(manifest);
    }
    if (errors.len) return strbuf_finish(&errors);
    strbuf_free(&errors);
    return NULL;
}
#endif
