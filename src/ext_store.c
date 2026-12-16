/*
 * EigenStore — native embedded database for EigenScript.
 * Zero external dependencies. Page-based storage with linked-list collections.
 */

#include "ext_store_internal.h"
#include "int_narrow.h"
#include "builtins_internal.h"
#include "trace.h"
#include <errno.h>

#if EIGENSCRIPT_FREESTANDING
/* The page store is file-backed end to end — carved out of the
 * freestanding profile. Registration stays linkable (eigs_embed.c calls
 * it unconditionally) and registers nothing. */
void register_store_builtins(Env *env) { (void)env; }
void store_drain_handle(EigsState *st, void *ptr) { (void)st; (void)ptr; }
#else

/* Store dictionaries are ordinary runtime dictionaries (never module
 * namespace projections).  Keep named reads on the slot boundary: callers
 * supply the short-lived view storage used when the selected value is an
 * inline number in slot storage. */
static Value *store_dict_get_view(Value *dict, const char *key, EigsView *view) {
    int idx = env_hash_find_dict(dict, key, env_hash_name(key));
    return idx < 0 ? NULL : dict_value_get_view(dict, idx, view);
}

/* ================================================================
 * Bounded record iteration — validates all on-disk lengths before use.
 *
 * Record format within a page:
 *   [key_len:2][key:key_len][json_len:4][json:json_len]
 * Deleted records: key_len=0, followed by [json_len:4][json:json_len]
 *
 * store_record_next() advances offset safely, returning -1 on corruption.
 * ================================================================ */

typedef struct {
    uint16_t key_len;       /* 0 = deleted */
    int key_offset;         /* offset of key data within page.data */
    uint32_t json_len;
    int json_offset;        /* offset of json data within page.data */
    int next_offset;        /* offset after this record */
} StoreRecord;

static uint32_t store_read_u32le(const unsigned char *bytes) {
    return (uint32_t)bytes[0]
         | ((uint32_t)bytes[1] << 8)
         | ((uint32_t)bytes[2] << 16)
         | ((uint32_t)bytes[3] << 24);
}

/* Parse one record from page.data starting at *offset.
 * Returns 0 on success (fills rec), -1 on bounds violation. */
static int store_record_next(const Page *page, int *offset, StoreRecord *rec) {
    int off = *offset;
    int limit = STORE_PAGE_DATA_SIZE;

    /* Read key_len (2 bytes) */
    if (off + 2 > limit) return -1;
    rec->key_len = EIGS_NARROW(uint16_t, (eigs_char_byte(page->data[off]) |
                               (eigs_char_byte(page->data[off + 1]) << 8)));
    off += 2;

    if (rec->key_len == 0) {
        /* Deleted record: skip json_len + json */
        if (off + 4 > limit) return -1;
        rec->json_len = store_read_u32le((const unsigned char *)page->data + off);
        off += 4;
        rec->key_offset = 0;
        rec->json_offset = off;
        if (rec->json_len > EIGS_NARROW(uint32_t, limit - off)) return -1;
        off += rec->json_len;
    } else {
        /* Live record: key + json_len + json */
        if (rec->key_len > EIGS_NARROW(uint32_t, limit - off)) return -1;
        rec->key_offset = off;
        off += rec->key_len;

        if (off + 4 > limit) return -1;
        rec->json_len = store_read_u32le((const unsigned char *)page->data + off);
        off += 4;
        rec->json_offset = off;
        if (rec->json_len > EIGS_NARROW(uint32_t, limit - off)) return -1;
        off += rec->json_len;
    }

    rec->next_offset = off;
    *offset = off;
    return 0;
}

/* ================================================================
 * JSON helpers for dicts (the core json_encode doesn't handle VAL_DICT)
 * ================================================================ */

static int store_json_encode(Value *v, strbuf *out);

static int page_data_used(Page *page);

/* ---- Tagged VAL_BUFFER encoding (#805) ---------------------------------
 *
 * JSON has no buffer type, so a stored buffer used to encode as `null` and a
 * load returned null where bytes were saved — silent data loss. A buffer now
 * rides as a two-key object:
 *
 *     {"_eigs_buffer":[<elements>],"_eigs_shape":[rows,cols]}
 *
 * The encoder always writes both keys in that order; the decoder looks them
 * up by name, so key order is not load-bearing. `_eigs_shape` carries the
 * value's own rows/cols ([0,0] for an unshaped 1-D buffer — `shape of` reads
 * those back, so dropping them would be data loss of the same class).
 * Encoding as a bare numeric array was the alternative; it round-trips as a
 * VAL_LIST, and a store that silently changes a value's type is the bug being
 * fixed.
 *
 * A stored buffer now costs real bytes, where before it cost four (`null`),
 * so a large buffer can push a record past STORE_MAX_RECORD_SIZE and make
 * store_put raise "record exceeds page size". That is the same per-record
 * limit a long list already hits, and a raise is the outcome this issue is
 * about: a loud refusal instead of a silent null.
 *
 * There is no pre-existing type-tag convention in this file to follow: the
 * only reserved names are the `_`-prefixed handle/record fields (`_id`,
 * `_store`, `_store_id`, `_type`), and trace.c's `b[...]` buffer form belongs
 * to the tape's own non-JSON grammar. The `_eigs_` prefix is new here and
 * matches that `_`-prefixed reserved-name shape.
 *
 * A plain two-key dict can spell that same object.  The dict encoder therefore
 * writes `_eigs_shape` a second time for every dict with exactly these keys.
 * Duplicate keys cannot be produced by a VAL_DICT, but JSON permits them and
 * our parser can observe them before dict insertion coalesces them.  One shape
 * key means buffer; two means user dict.  This makes the tag unforgeable by
 * user data without reserving either key or changing the record format.
 *
 * BACKWARD COMPATIBILITY — the store is a file (`store_open of path`), so
 * databases written by older builds do exist. The old encoder never emitted
 * this shape (buffers became `null`), so old records decode exactly as
 * before. STORE_VERSION is deliberately NOT
 * bumped: store_read_header rejects any other version outright, so a bump
 * would make every existing database unopenable to fix a value that was
 * already lost. An older binary reading a new file sees the tag as a plain
 * dict rather than failing.
 */
#define STORE_BUF_TAG   "_eigs_buffer"
#define STORE_SHAPE_TAG "_eigs_shape"

/* Non-finite buffer elements. JSON has no nan/infinity literal, and emitting
 * a bare `nan` would make the whole record unparseable — turning one lost
 * buffer into one lost record. They ride as these three strings, which are
 * meaningful only inside a tag body. Returns 1 and (if `out`) the value. */
static int store_nonfinite_sentinel(const char *s, double *out) {
    if (strcmp(s, "nan") == 0)  { if (out) *out = (double)NAN; return 1; }
    if (strcmp(s, "inf") == 0)  { if (out) *out = (double)INFINITY; return 1; }
    if (strcmp(s, "-inf") == 0) { if (out) *out = -(double)INFINITY; return 1; }
    return 0;
}

/* N13: every persisted double is refused here before any bytes are committed.
 * Old quoted sentinel reads remain supported by store_nonfinite_sentinel. */
static int store_json_encode_f64(strbuf *out, double d) {
    if (!isfinite(d)) {
        rt_error(EK_VALUE, 0, "store: cannot encode a non-finite number");
        return -1;
    }
    char nb[32];
    eigs_num_text(nb, sizeof nb, d);
    strbuf_append(out, nb);
    return 0;
}

static int store_json_encode(Value *v, strbuf *out);
static int store_json_encode_dict(Value *v, strbuf *out, const char *record_id);

/* Recursive walks consume slots directly, without temporary boxed floats. */
static int store_json_encode_slot(EigsSlot slot, strbuf *out) {
    if (slot_is_f64(slot))
        return store_json_encode_f64(out, SLOT_F64_RAW(slot));
    if (slot_is_smi(slot)) {
        char nb[24];
        eigs_int_text(nb, sizeof nb, slot_smi_val(slot));
        strbuf_append(out, nb);
        return 0;
    }
    return store_json_encode(eigs_slot_ref(slot), out);
}

static int store_json_encode(Value *v, strbuf *out) {
    if (!v || v->type == VAL_NULL || v->type == VAL_FN || v->type == VAL_BUILTIN) {
        strbuf_append(out, "null");
        return 0;
    }
    switch (v->type) {
        case VAL_FLOAT:
            return store_json_encode_f64(out, VAL_F64_RAW(v));
        case VAL_INT: {
            char nb[24];
            eigs_int_text(nb, sizeof nb, VAL_I64_RAW(v));
            strbuf_append(out, nb);
            break;
        }
        case VAL_STR:
            eigs_json_escape_bytes(out, v->data.str, val_str_len(v));
            break;
        case VAL_BOOL:
            strbuf_append(out, v->data.boolean ? "true" : "false");
            break;
        case VAL_LIST:
            strbuf_append_char(out, '[');
            for (int i = 0; i < v->data.list.count; i++) {
                if (i > 0) strbuf_append_char(out, ',');
                if (store_json_encode_slot(list_slot(v, i), out) != 0) return -1;
            }
            strbuf_append_char(out, ']');
            break;
        case VAL_DICT:
            return store_json_encode_dict(v, out, NULL);
        case VAL_BUFFER:
            strbuf_append(out, "{\"" STORE_BUF_TAG "\":[");
            for (int i = 0; i < v->data.buffer.count; i++) {
                if (i > 0) strbuf_append_char(out, ',');
                if (store_json_encode_f64(out, v->data.buffer.data[i]) != 0) return -1;
            }
            strbuf_append_fmt(out, "],\"" STORE_SHAPE_TAG "\":[%d,%d]}",
                              v->data.buffer.rows, v->data.buffer.cols);
            break;
        case VAL_NULL:
        case VAL_FN:
        case VAL_BUILTIN:
        case VAL_WEAK:
        case VAL_BYTES:
        case VAL_TEXT_BUILDER:
            strbuf_append(out, "null");
            break;
    }
    return 0;
}

/* A record's selected key is encoded in the same walk without first changing
 * the caller's dict. Recursive dicts and the catalog use record_id == NULL. */
static int store_json_encode_dict(Value *v, strbuf *out, const char *record_id) {
    strbuf_append_char(out, '{');
    int first = 1, id_seen = 0;
    DICT_FOR_EACH(v, i) {
        const char *key = v->data.dict.keys[i];
        if (key[0] == '_' && strcmp(key, "_store") == 0) continue;
        if (!first) strbuf_append_char(out, ',');
        first = 0;
        eigs_json_escape_string(out, key);
        strbuf_append_char(out, ':');
        if (record_id && strcmp(key, "_id") == 0) {
            eigs_json_escape_string(out, record_id);
            id_seen = 1;
        } else if (store_json_encode_slot(dict_value_slot(v, i), out) != 0) {
            return -1;
        }
    }
    if (record_id && !id_seen) {
        if (!first) strbuf_append_char(out, ',');
        eigs_json_escape_string(out, "_id");
        strbuf_append_char(out, ':');
        eigs_json_escape_string(out, record_id);
    }
    /* Preserve the existing escape of user dicts resembling native buffers.
     * An injected record _id contributes to the effective dict size exactly
     * as it did when store_put inserted it before serializing. */
    int count = v->data.dict.count + (record_id && !id_seen);
    if (count == 2 &&
        store_dict_get_view(v, STORE_BUF_TAG, &(EigsView){{0}}) &&
        store_dict_get_view(v, STORE_SHAPE_TAG, &(EigsView){{0}})) {
        strbuf_append(out, ",\"" STORE_SHAPE_TAG "\":");
        if (store_json_encode(store_dict_get_view(v, STORE_SHAPE_TAG, &(EigsView){{0}}), out) != 0)
            return -1;
    }
    strbuf_append_char(out, '}');
    return 0;
}

static char* store_dict_to_json(Value *dict, const char *record_id) {
    strbuf out;
    strbuf_init(&out);
    if (store_json_encode_dict(dict, &out, record_id) != 0) {
        strbuf_free(&out);
        return NULL;
    }
    char *result = xstrdup(out.data);
    strbuf_free(&out);
    return result;
}

/* JSON decode that produces dicts (not the core alternating-list format) */
static void store_json_skip_ws(const char *s, int *pos) {
    while (s[*pos] && (s[*pos] == ' ' || s[*pos] == '\t' || s[*pos] == '\n' || s[*pos] == '\r'))
        (*pos)++;
}

static Value* store_json_parse_value(const char *s, int *pos);

/* Strict JSON parser for on-disk store data.
 * Returns NULL on any malformed input — missing separators, unterminated
 * strings, trailing garbage, unknown tokens. */

static Value* store_json_parse_string(const char *s, int *pos) {
    if (s[*pos] != '"') return NULL;
    (*pos)++;
    strbuf buf;
    strbuf_init(&buf);
    while (s[*pos] && s[*pos] != '"') {
        if (s[*pos] == '\\') {
            (*pos)++;
            switch (s[*pos]) {
                case '"': strbuf_append_char(&buf, '"'); break;
                case '\\': strbuf_append_char(&buf, '\\'); break;
                case 'n': strbuf_append_char(&buf, '\n'); break;
                case 'r': strbuf_append_char(&buf, '\r'); break;
                case 't': strbuf_append_char(&buf, '\t'); break;
                case '/': strbuf_append_char(&buf, '/'); break;
                case 'u': {
                    /* Decode every control escape emitted by eigs_json_escape_bytes. */
                    const char *digits = "0123456789abcdef";
                    const char *hex = s + *pos;
                    if (strncmp(hex, "u00", 3) || (hex[3] != '0' && hex[3] != '1')
                            || !hex[4] || !strchr(digits, hex[4])) {
                        strbuf_free(&buf);
                        return NULL;
                    }
                    strbuf_append_char(&buf, eigs_byte_char(EIGS_NARROW(unsigned char, ((hex[3] - '0') * 16 + (strchr(digits, hex[4]) - digits)))));
                    *pos += 4;
                    break;
                }
                default: strbuf_free(&buf); return NULL;  /* invalid escape */
            }
        } else {
            strbuf_append_char(&buf, s[*pos]);
        }
        (*pos)++;
    }
    if (s[*pos] != '"') { strbuf_free(&buf); return NULL; }  /* unterminated */
    (*pos)++;
    Value *v = make_str_len(buf.data, buf.len);
    strbuf_free(&buf);
    return v;
}

static Value* store_json_parse_number(const char *s, int *pos) {
    const char *start = s + *pos;
    char *end = NULL;
    double val = strtod(start, &end);
    if (end == start) return NULL;  /* no digits consumed */
    *pos = EIGS_NARROW(int, end - s);
    /* N14/R2.5: records use JSON numbers, never decimal overflow to inf.
     * Legacy quoted buffer sentinels have their separate reader below. */
    if (!isfinite(val)) {
        rt_error(EK_VALUE, 0, "store JSON number is outside the finite float range");
        return NULL;
    }

    /* #1758 N14: decimal integer text within int64 decodes exactly. A
     * decimal point or exponent keeps the float kind even for a whole value.
     * Keep strtod's existing token span and float fallback (including the
     * guard in make_float); float text itself changes in R1.7, not here. */
    char *int_end = NULL;
    errno = 0;
    long long integer = strtoll(start, &int_end, 10);
    if (int_end == end && errno != ERANGE &&
        integer >= INT64_MIN && integer <= INT64_MAX)
        return make_int((int64_t)integer);
    return make_float(val);
}

static Value* store_json_parse_array(const char *s, int *pos) {
    if (s[*pos] != '[') return NULL;
    (*pos)++;
    Value *list = make_list(8);
    store_json_skip_ws(s, pos);
    if (s[*pos] == ']') { (*pos)++; return list; }
    while (1) {
        store_json_skip_ws(s, pos);
        Value *val = store_json_parse_value(s, pos);
        if (!val) { val_decref(list); return NULL; }
        list_append_owned(list, val);  /* adopt: parser's ref transfers to list */
        store_json_skip_ws(s, pos);
        if (s[*pos] == ',') { (*pos)++; continue; }
        if (s[*pos] == ']') { (*pos)++; return list; }
        val_decref(list); return NULL;  /* expected , or ] */
    }
}

/* If `dict` is exactly the STORE_BUF_TAG shape, build the VAL_BUFFER it
 * encodes; otherwise return NULL and leave `dict` alone. Every clause here is
 * a corruption guard.  The object parser separately rejects the duplicated
 * shape key used to escape user dicts (see the STORE_BUF_TAG block).
 * Ownership: the returned buffer is a fresh owned ref; the caller drops the
 * dict. */
static Value* store_buffer_from_tag(Value *dict) {
    if (dict->data.dict.count != 2) return NULL;
    Value *body  = store_dict_get_view(dict, STORE_BUF_TAG, &(EigsView){{0}});
    Value *shape = store_dict_get_view(dict, STORE_SHAPE_TAG, &(EigsView){{0}});
    if (!body || body->type != VAL_LIST) return NULL;
    if (!shape || shape->type != VAL_LIST || shape->data.list.count != 2) return NULL;

    Value *rv = list_get_view(shape, 0, &(EigsView){{0}});
    Value *cv = list_get_view(shape, 1, &(EigsView){{0}});
    if (!rv || !val_is_number(rv) || !cv || !val_is_number(cv)) return NULL;

    /* This is an untrusted codec tag, so an invalid dimension leaves it a
     * user dict, as before. Read integer text without passing through double;
     * float dimensions must convert exactly before the C int range check. */
    EigsNum rn = eigs_number_arg(rv, __func__);
    EigsNum cn = eigs_number_arg(cv, __func__);
    if (g_has_error) return NULL;
    int64_t ri, ci;
    if (rn.is_int) ri = rn.value.i64;
    else if (!num_to_i64_exact(rn.value.f64, &ri)) return NULL;
    if (cn.is_int) ci = cn.value.i64;
    else if (!num_to_i64_exact(cn.value.f64, &ci)) return NULL;
    if (ri < 0 || ri > INT_MAX || ci < 0 || ci > INT_MAX) return NULL;
    int rows = EIGS_NARROW(int, ri), cols = EIGS_NARROW(int, ci);

    /* Accept exactly the (rows, cols, count) triples the buffer constructors
     * can produce, no more. rows>0 is a real 2-D shape, so rows*cols must be
     * the element count. rows==0 with cols>0 is `buffer of [0, n]` — a
     * degenerate shape that yields an empty buffer, so the count must be 0.
     * rows==0 && cols==0 is the unshaped 1-D buffer, any count. */
    int count = body->data.list.count;
    if (rows > 0) {
        if ((int64_t)rows * (int64_t)cols != (int64_t)count) return NULL;
    } else if (cols > 0) {
        if (count != 0) return NULL;
    }
    for (int i = 0; i < count; i++) {
        Value *e = list_get_view(body, i, &(EigsView){{0}});
        if (!e) return NULL;
        if (val_is_number(e)) continue;
        if (e->type == VAL_STR && !val_str_has_nul(e) && store_nonfinite_sentinel(e->data.str, NULL)) continue;
        return NULL;
    }

    Value *buf = xcalloc(1, sizeof(Value));
    buf->type = VAL_BUFFER;
    buf->data.buffer.owner = value_owner();
    buf->refcount = 1;
    buf->data.buffer.count = count;
    buf->data.buffer.rows = rows;
    buf->data.buffer.cols = cols;
    buf->data.buffer.data = xcalloc(count > 0 ? EIGS_NARROW(size_t, count) : 1, sizeof(double));
    for (int i = 0; i < count; i++) {
        Value *e = list_get_view(body, i, &(EigsView){{0}});
        double d = 0;
        if (val_is_number(e)) d = eigs_float_arg(e, __func__);
        else store_nonfinite_sentinel(e->data.str, &d);
        buf->data.buffer.data[i] = d;
    }
    return buf;
}

static Value* store_json_parse_object(const char *s, int *pos) {
    if (s[*pos] != '{') return NULL;
    (*pos)++;
    Value *dict = make_dict(8);
    int shape_key_count = 0;
    store_json_skip_ws(s, pos);
    if (s[*pos] == '}') { (*pos)++; return dict; }
    while (1) {
        store_json_skip_ws(s, pos);
        Value *key = store_json_parse_string(s, pos);
        if (!key || val_str_has_nul(key)) { if (key) val_decref(key); val_decref(dict); return NULL; }
        if (strcmp(key->data.str, STORE_SHAPE_TAG) == 0) shape_key_count++;
        store_json_skip_ws(s, pos);
        if (s[*pos] != ':') { val_decref(key); val_decref(dict); return NULL; }  /* require colon */
        (*pos)++;
        store_json_skip_ws(s, pos);
        Value *val = store_json_parse_value(s, pos);
        if (!val) { val_decref(key); val_decref(dict); return NULL; }
        /* dict_set_owned adopts val; dict interns its own copy of the key
         * string (env_intern_name), so the parsed `key` Value is just a
         * carrier and must be freed — this was the per-key leak (#211-adjacent
         * JSON-parse leak; test_lab/store/handle_forge). */
        dict_set_owned(dict, key->data.str, val);
        val_decref(key);
        store_json_skip_ws(s, pos);
        if (s[*pos] == ',') { (*pos)++; continue; }
        if (s[*pos] == '}') {
            (*pos)++;
            /* A completed object may be the buffer tag (#805) — at any depth,
             * so the check lives here rather than at the record root. */
            Value *buf = shape_key_count == 1 ? store_buffer_from_tag(dict) : NULL;
            if (buf) { val_decref(dict); return buf; }
            return dict;
        }
        val_decref(dict); return NULL;  /* expected , or } */
    }
}

static Value* store_json_parse_value(const char *s, int *pos) {
    store_json_skip_ws(s, pos);
    if (!s[*pos]) return NULL;
    if (s[*pos] == '"') return store_json_parse_string(s, pos);
    if (s[*pos] == '[') return store_json_parse_array(s, pos);
    if (s[*pos] == '{') return store_json_parse_object(s, pos);
    if (s[*pos] == '-' || isdigit(s[*pos])) return store_json_parse_number(s, pos);
    if (strncmp(s + *pos, "null", 4) == 0) { *pos += 4; return make_null(); }
    /* #1637: JSON true/false decode to the bool values. */
    if (strncmp(s + *pos, "true", 4) == 0) { *pos += 4; return make_bool(1); }
    /* the JSON token `false` decodes to the bool false — this is the
     * value being constructed, not a guard; no argument is being rejected. */
    if (strncmp(s + *pos, "false", 5) == 0) { *pos += 5; return make_bool(0); }
    return NULL;  /* unknown token */
}

/* Strict decode: parse value, then require only whitespace/end remaining */
static Value* store_json_decode(const char *s) {
    int pos = 0;
    Value *v = store_json_parse_value(s, &pos);
    if (!v) return NULL;
    store_json_skip_ws(s, &pos);
    if (s[pos] != '\0') return NULL;  /* trailing garbage */
    return v;
}

/* ================================================================
 * Page I/O helpers
 * ================================================================ */

/* A store page number is uint32_t, so this ceiling division cannot overflow
 * size_t on any supported host. Keep all validation bitmaps on this helper:
 * adding seven in page_count's own type wraps for counts near UINT32_MAX. */
static size_t store_page_bitmap_size(uint32_t page_count) {
    return (size_t)(page_count / 8u) + (page_count % 8u != 0u);
}

_Static_assert((size_t)(UINT32_MAX / 8u) + 1u == 536870912u,
               "uint32 page bitmap size must be representable");

static uint8_t *store_page_bitmap_new(uint32_t page_count, size_t *bitmap_size) {
    *bitmap_size = store_page_bitmap_size(page_count);
    if (*bitmap_size == 0) return NULL;
    /* This size comes from the file. Allocation failure rejects the file;
     * unlike xcalloc, it must not terminate the embedding process. */
    return calloc(*bitmap_size, 1);
}

/* Returns one for an already visited page, zero after marking a new page,
 * and minus one instead of indexing beyond the allocated bitmap. */
static int store_page_bitmap_visit(uint8_t *bitmap, size_t bitmap_size,
                                   uint32_t page_num) {
    size_t byte = (size_t)(page_num / 8u);
    if (byte >= bitmap_size) return -1;
    uint8_t bit = EIGS_NARROW(uint8_t, (1u << (page_num % 8u)));
    if ((bitmap[byte] & bit) != 0) return 1;
    bitmap[byte] |= bit;
    return 0;
}

/* #2487. One mutation can overwrite the same page several times, change
 * the free list and grow the file. Keep its before-images in reverse order,
 * including a partially written last page. New pages need only truncation.
 * This protects against reported I/O failures, not power loss. */
typedef struct StoreUndo {
    struct StoreUndo *next;
    off_t offset;
    size_t written;
    unsigned char bytes[];
} StoreUndo;

static int store_io_error(Store *store) {
    if (!store->write_errno) store->write_errno = errno ? errno : EIO;
    return -1;
}

static int store_failed(Store *store, const char *operation) {
    if (!store->write_errno) return 0;
    rt_error(EK_IO, 0, "%s: '%s': %s", operation, store->path, strerror(store->write_errno));
    return 1;
}

static int store_write(Store *store, off_t offset, const void *bytes, size_t size) {
    if (store->write_errno) return -1;
    errno = 0;
    if (fseeko(store->fp, offset, SEEK_SET) != 0) return store_io_error(store);
    StoreUndo *undo = NULL;
    if (offset < store->original_size) {
        undo = xmalloc(sizeof *undo + size);
        errno = 0;
        if (fread(undo->bytes, 1, size, store->fp) != size ||
            fseeko(store->fp, offset, SEEK_SET) != 0) {
            store_io_error(store);
            free(undo);
            return -1;
        }
        undo->offset = offset;
        undo->next = store->undo;
        store->undo = undo;
    }
    errno = 0;
    size_t written = fwrite(bytes, 1, size, store->fp);
    if (undo) undo->written = written;
    if (written != size || ferror(store->fp)) return store_io_error(store);
    errno = 0;
    if (fflush(store->fp) != 0) return store_io_error(store);
    return 0;
}

static Value *store_copy_dict(Value *dict, const char *omit) {
    Value *copy = make_dict(dict->data.dict.count);
    DICT_FOR_EACH(dict, i) {
        const char *key = dict->data.dict.keys[i];
        if (!omit || strcmp(key, omit) != 0)
            dict_set_owned(copy, key, dict_value_get_owned(dict, i));
    }
    return copy;
}

/* The file is shared, but the catalog and page counters are published only
 * on success. The one nested entry changed by an automatic id is copied too. */
static int store_begin(Store *store, Store *change, const char *omit, const char *operation) {
    /* Another handle may have grown this file since open. In that case
     * neither the next free offset nor a rollback to our cached length is
     * safe. Refuse before overwriting another handle's acknowledged page. */
    struct stat info;
    if (fstat(fileno(store->fp), &info) != 0) {
        store_io_error(store);
    } else if (info.st_size != STORE_HEADER_SIZE + EIGS_NARROW(off_t, store->page_count) * STORE_PAGE_SIZE) {
        store->write_errno = EIO;
    }
    if (store_failed(store, operation)) return 0;
    *change = *store;
    change->catalog = store_copy_dict(store->catalog, omit);
    change->original_size = info.st_size;
    return 1;
}

static int store_finish(Store *store, Store *change, int ok, const char *operation) {
    int rollback_error = 0;
    int fd = fileno(store->fp);
    if (!ok) clearerr(store->fp);
    while (change->undo) {
        StoreUndo *u = change->undo;
        change->undo = u->next;
        /* The file is unbuffered. Restore exactly the modified prefix even
         * if a new file-size limit cuts through an existing page. */
        if (!ok && u->written) {
            size_t done = 0;
            while (done < u->written) {
                ssize_t n = pwrite(fd, u->bytes + done, u->written - done, u->offset + done);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) {
                    rollback_error = 1;
                    break;
                }
                done += EIGS_NARROW(size_t, n);
            }
        }
        free(u);
    }
    if (ok) {
        val_decref(store->catalog);
        store->catalog = change->catalog;
        store->page_count = change->page_count;
        store->free_page = change->free_page;
        return 1;
    }
    if (change->page_count != store->page_count && ftruncate(fd, change->original_size) != 0)
        rollback_error = 1;
    val_decref(change->catalog);
    if (change->write_errno || rollback_error || !g_has_error) {
        store->write_errno = change->write_errno ? change->write_errno : EIO;
        rt_error(EK_IO, 0, "%s: '%s': %s%s", operation, store->path,
                 strerror(store->write_errno), rollback_error ? " (rollback failed)" : "");
    }
    return 0;
}

static int store_read_page(Store *store, uint32_t page_num, Page *page) {
    off_t offset = STORE_HEADER_SIZE + EIGS_NARROW(off_t, page_num) * STORE_PAGE_SIZE;
    if (fseeko(store->fp, offset, SEEK_SET) != 0) return -1;
    /* Read page header: type(1) + count(2) + next(4) = 7 bytes */
    unsigned char hdr[7];
    if (fread(hdr, 1, 7, store->fp) != 7) return -1;
    page->type = hdr[0];
    page->count = EIGS_NARROW(uint16_t, (hdr[1] | (hdr[2] << 8)));
    page->next_page = store_read_u32le(&hdr[3]);
    /* Read data area */
    if (fread(page->data, 1, STORE_PAGE_DATA_SIZE, store->fp) != STORE_PAGE_DATA_SIZE) return -1;
    return 0;
}

static int store_write_page(Store *store, uint32_t page_num, Page *page) {
    off_t offset = STORE_HEADER_SIZE + EIGS_NARROW(off_t, page_num) * STORE_PAGE_SIZE;
    unsigned char hdr[STORE_PAGE_SIZE];
    hdr[0] = page->type;
    hdr[1] = EIGS_NARROW(uint8_t, page->count & 0xFF);
    hdr[2] = EIGS_NARROW(uint8_t, ((page->count >> 8) & 0xFF));
    hdr[3] = EIGS_NARROW(uint8_t, page->next_page & 0xFF);
    hdr[4] = EIGS_NARROW(uint8_t, ((page->next_page >> 8) & 0xFF));
    hdr[5] = EIGS_NARROW(uint8_t, ((page->next_page >> 16) & 0xFF));
    hdr[6] = EIGS_NARROW(uint8_t, ((page->next_page >> 24) & 0xFF));
    memcpy(hdr + 7, page->data, STORE_PAGE_DATA_SIZE);
    return store_write(store, offset, hdr, sizeof hdr);
}

/* Reserve the page number only. Its caller writes the initialized page. */
static int store_alloc_page(Store *store, uint32_t *pg) {
    if (store->free_page != 0) {
        Page page;
        *pg = store->free_page;
        if (store_read_page(store, *pg, &page) != 0) return store_io_error(store);
        store->free_page = page.next_page;
    } else {
        *pg = store->page_count++;
    }
    return 0;
}

static int store_write_header(Store *store) {
    unsigned char hdr[STORE_HEADER_SIZE];
    memset(hdr, 0, STORE_HEADER_SIZE);
    memcpy(hdr, STORE_MAGIC, 4);
    /* version (LE) */
    hdr[4] = STORE_VERSION & 0xFF;
    hdr[5] = (STORE_VERSION >> 8) & 0xFF;
    hdr[6] = (STORE_VERSION >> 16) & 0xFF;
    hdr[7] = (STORE_VERSION >> 24) & 0xFF;
    /* page_size */
    hdr[8]  = STORE_PAGE_SIZE & 0xFF;
    hdr[9]  = (STORE_PAGE_SIZE >> 8) & 0xFF;
    hdr[10] = (STORE_PAGE_SIZE >> 16) & 0xFF;
    hdr[11] = (STORE_PAGE_SIZE >> 24) & 0xFF;
    /* page_count */
    hdr[12] = store->page_count & 0xFF;
    hdr[13] = (store->page_count >> 8) & 0xFF;
    hdr[14] = (store->page_count >> 16) & 0xFF;
    hdr[15] = (store->page_count >> 24) & 0xFF;
    /* free_page */
    hdr[16] = store->free_page & 0xFF;
    hdr[17] = (store->free_page >> 8) & 0xFF;
    hdr[18] = (store->free_page >> 16) & 0xFF;
    hdr[19] = (store->free_page >> 24) & 0xFF;
    return store_write(store, 0, hdr, sizeof hdr);
}

static int store_read_header(Store *store) {
    if (fseeko(store->fp, 0, SEEK_SET) != 0) return -1;
    unsigned char hdr[STORE_HEADER_SIZE];
    if (fread(hdr, 1, STORE_HEADER_SIZE, store->fp) != STORE_HEADER_SIZE) return -1;

    /* Magic, version, page size */
    if (memcmp(hdr, STORE_MAGIC, 4) != 0) return -1;
    uint32_t version = store_read_u32le(&hdr[4]);
    if (version != STORE_VERSION) {
        fprintf(stderr, "store_open: version %u, expected %d\n", version, STORE_VERSION);
        return -1;
    }
    uint32_t page_size = store_read_u32le(&hdr[8]);
    if (page_size != STORE_PAGE_SIZE) {
        fprintf(stderr, "store_open: page_size %u, expected %d\n", page_size, STORE_PAGE_SIZE);
        return -1;
    }

    store->page_count = store_read_u32le(&hdr[12]);
    store->free_page = store_read_u32le(&hdr[16]);

    /* Exact file size validation */
    struct stat info;
    if (fstat(fileno(store->fp), &info) != 0) return -1;
    off_t file_size = info.st_size;
    if (file_size < (off_t)STORE_HEADER_SIZE) return -1;
    off_t data_size = file_size - STORE_HEADER_SIZE;
    if (data_size % STORE_PAGE_SIZE != 0) {
        fprintf(stderr, "store_open: file not page-aligned (page_size=%d)\n",
            STORE_PAGE_SIZE);
        return -1;
    }
    uintmax_t wide_file_pages = EIGS_NARROW(uintmax_t, data_size / STORE_PAGE_SIZE);
    if (wide_file_pages > UINT32_MAX) {
        fprintf(stderr, "store_open: file has more than %u pages\n", UINT32_MAX);
        return -1;
    }
    uint32_t file_pages = EIGS_NARROW(uint32_t, wide_file_pages);
    if (store->page_count < 1 || store->page_count != file_pages) {
        fprintf(stderr, "store_open: page_count %u != file pages %u\n",
            store->page_count, file_pages);
        return -1;
    }

    if (store->free_page != 0 && store->free_page >= store->page_count) {
        fprintf(stderr, "store_open: free_page %u out of range\n", store->free_page);
        return -1;
    }

    /* Validate free-list chain with visited bitmap */
    size_t visited_size;
    uint8_t *visited = store_page_bitmap_new(store->page_count, &visited_size);
    if (!visited) {
        fprintf(stderr, "store_open: cannot allocate free-list validation bitmap\n");
        return -1;
    }
    uint32_t fp = store->free_page;
    while (fp != 0) {
        if (fp >= store->page_count) { free(visited); return -1; }
        int visit = store_page_bitmap_visit(visited, visited_size, fp);
        if (visit < 0) {
            fprintf(stderr, "store_open: free-list page %u exceeds validation bitmap\n", fp);
            free(visited);
            return -1;
        }
        if (visit > 0) {
            fprintf(stderr, "store_open: cycle in free-list at page %u\n", fp);
            free(visited);
            return -1;
        }
        Page page;
        if (store_read_page(store, fp, &page) != 0) { free(visited); return -1; }
        if (page.type != PAGE_FREE) {
            fprintf(stderr, "store_open: free-list page %u has type %d\n", fp, page.type);
            free(visited);
            return -1;
        }
        fp = page.next_page;
    }
    free(visited);
    return 0;
}

/* ================================================================
 * Catalog I/O — stored as JSON in page 0 (catalog page)
 * ================================================================ */

static int store_flush_catalog(Store *store) {
    char *json = store_dict_to_json(store->catalog, NULL);
    if (!json) return -1;
    size_t json_len = strlen(json);

    /* Write catalog across page 0 (and overflow pages if needed) */
    size_t written = 0;
    uint32_t pg = 0; /* catalog always starts at page 0 */

    int new_page = 0;
    while (written < json_len) {
        Page page;
        memset(&page, 0, sizeof(Page));
        page.type = PAGE_CATALOG;
        size_t chunk = json_len - written;
        if (chunk > STORE_PAGE_DATA_SIZE) chunk = STORE_PAGE_DATA_SIZE;
        memcpy(page.data, json + written, chunk);
        written += chunk;

        if (written < json_len) {
            /* An overflow page just reserved has no existing link to follow. */
            Page old;
            if (!new_page && store_read_page(store, pg, &old) != 0) {
                store_io_error(store);
                goto fail;
            }
            if (new_page || !old.next_page) {
                if (store_alloc_page(store, &page.next_page) != 0) goto fail;
                new_page = 1;
            } else {
                page.next_page = old.next_page;
            }
        }
        page.count = EIGS_NARROW(uint16_t, chunk);
        if (store_write_page(store, pg, &page) != 0) goto fail;
        pg = page.next_page;
    }
    free(json);
    return store_write_header(store);
fail:
    free(json);
    return -1;
}

static int store_load_catalog(Store *store) {
    strbuf buf;
    strbuf_init(&buf);
    uint32_t pg = 0;
    size_t bmp_size;
    uint8_t *cat_visited = store_page_bitmap_new(store->page_count, &bmp_size);
    if (!cat_visited) {
        fprintf(stderr, "store_open: cannot allocate catalog validation bitmap\n");
        strbuf_free(&buf);
        return -1;
    }

    while (1) {
        if (pg >= store->page_count) {
            fprintf(stderr, "store_open: catalog page %u out of range\n", pg);
            goto cat_fail;
        }
        int visit = store_page_bitmap_visit(cat_visited, bmp_size, pg);
        if (visit < 0) {
            fprintf(stderr, "store_open: catalog page %u exceeds validation bitmap\n", pg);
            goto cat_fail;
        }
        if (visit > 0) {
            fprintf(stderr, "store_open: cycle in catalog chain at page %u\n", pg);
            goto cat_fail;
        }

        Page page;
        if (store_read_page(store, pg, &page) != 0) {
            fprintf(stderr, "store_open: cannot read catalog page %u\n", pg);
            goto cat_fail;
        }
        if (page.type != PAGE_CATALOG) {
            fprintf(stderr, "store_open: page %u is type %d, expected catalog\n", pg, page.type);
            goto cat_fail;
        }
        if (page.count > STORE_PAGE_DATA_SIZE) {
            fprintf(stderr, "store_open: catalog page %u has invalid count %u\n", pg, page.count);
            goto cat_fail;
        }
        if (page.count > 0) {
            strbuf_append_n(&buf, page.data, page.count);
        }
        if (page.next_page == 0) break;
        pg = page.next_page;
    }
    free(cat_visited);

    if (buf.len == 0) {
        fprintf(stderr, "store_open: empty catalog\n");
        strbuf_free(&buf);
        return -1;
    }

    store->catalog = store_json_decode(buf.data);
    strbuf_free(&buf);
    if (!store->catalog || store->catalog->type != VAL_DICT) {
        fprintf(stderr, "store_open: catalog is not valid JSON dict\n");
        return -1;
    }

    /* Validate every collection: strict schema + walk record chains */
    uint8_t *visited = store_page_bitmap_new(store->page_count, &bmp_size);
    if (!visited) {
        fprintf(stderr, "store_open: cannot allocate record validation bitmap\n");
        return -1;
    }
    /* Mark page 0 (catalog) as owned */
    if (store_page_bitmap_visit(visited, bmp_size, 0) != 0) {
        fprintf(stderr, "store_open: catalog page exceeds record validation bitmap\n");
        free(visited);
        return -1;
    }

    DICT_FOR_EACH(store->catalog, i) {
        const char *name = store->catalog->data.dict.keys[i];
        Value *col = dict_value_get_view(store->catalog, i, &(EigsView){{0}});

        /* Strict schema: must be dict with numeric "root" and "next_id" */
        if (!col || col->type != VAL_DICT) {
            fprintf(stderr, "store_open: collection '%s' is not a dict\n", name);
            free(visited);
            return -1;
        }
        Value *rv = store_dict_get_view(col, "root", &(EigsView){{0}});
        Value *nv = store_dict_get_view(col, "next_id", &(EigsView){{0}});
        if (!rv || !val_is_number(rv) || !nv || !val_is_number(nv)) {
            fprintf(stderr, "store_open: collection '%s' missing root or next_id\n", name);
            free(visited);
            return -1;
        }
        int64_t root_id;
        if (!eigs_int_arg_range(rv, 0, UINT32_MAX, &root_id, "store_open")) {
            free(visited);
            return -1;
        }
        uint32_t root = EIGS_NARROW(uint32_t, root_id);
        if (root == 0 || root >= store->page_count) {
            fprintf(stderr, "store_open: collection '%s' has invalid root %u\n", name, root);
            free(visited);
            return -1;
        }

        /* Walk the record chain: validate page types, records, no cycles */
        uint32_t pg = root;
        while (pg != 0) {
            if (pg >= store->page_count) {
                fprintf(stderr, "store_open: collection '%s' page %u out of range\n", name, pg);
                free(visited);
                return -1;
            }
            int visit = store_page_bitmap_visit(visited, bmp_size, pg);
            if (visit < 0) {
                fprintf(stderr, "store_open: collection '%s' page %u exceeds validation bitmap\n",
                    name, pg);
                free(visited);
                return -1;
            }
            if (visit > 0) {
                fprintf(stderr, "store_open: collection '%s' page %u already owned\n", name, pg);
                free(visited);
                return -1;
            }

            Page page;
            if (store_read_page(store, pg, &page) != 0) {
                fprintf(stderr, "store_open: collection '%s' cannot read page %u\n", name, pg);
                free(visited);
                return -1;
            }
            if (page.type != PAGE_RECORDS) {
                fprintf(stderr, "store_open: collection '%s' page %u type %d, expected RECORDS\n",
                    name, pg, page.type);
                free(visited);
                return -1;
            }
            if (page_data_used(&page) < 0) {
                fprintf(stderr, "store_open: collection '%s' page %u has corrupt records\n", name, pg);
                free(visited);
                return -1;
            }
            pg = page.next_page;
        }
    }

    free(visited);
    return 0;

cat_fail:
    free(cat_visited);
    strbuf_free(&buf);
    return -1;
}

/* ================================================================
 * Store handle extraction (same pattern as get_channel)
 * ================================================================ */

/* #1146 (2): generation-checked, like every other handle. store_close DOES
 * release its slot, so a store handle held across 255 opens named a different
 * store's slot; a forged handle (tests/test_handle_forge.eigs) carries no
 * generation and reads as gen 0, which no live slot ever has. `out_id` is set
 * even on failure so the refusal can name the slot. */
/* R1.6f-D1: this reader owns all nine store_arg callers, including the
 * already-b key/record operations. Refuse numeric fields before handle lookup. */
static Store* get_store_why(Value *v, int *why, int *out_id, const char *who) {
    *why = HANDLE_CLAIM_BADVALUE;
    *out_id = 0;
    if (!v || v->type != VAL_DICT) return NULL;
    Value *sv = store_dict_get_view(v, "_store_id", &(EigsView){{0}});
    if (!sv || !val_is_number(sv)) return NULL;
    int64_t id, generation = 0;
    if (!eigs_int_arg_range(sv, INT_MIN, INT_MAX, &id, who)) return NULL;
    *out_id = EIGS_NARROW(int, id);
    Value *gv = store_dict_get_view(v, "_store_gen", &(EigsView){{0}});
    if (gv && val_is_number(gv)
        && !eigs_int_arg_range(gv, 0, UINT32_MAX, &generation, who)) return NULL;
    uint32_t gen = EIGS_NARROW(uint32_t, generation);
    return (Store*)handle_lookup(*out_id, gen, HANDLE_STORE, why);
}

/* ROUND 2 (#1146 G1): resolve or RAISE. A blind critic executed the gap this
 * closes: the generation check landed in round 1 and CAUGHT a stale store
 * handle, and then `builtin_store_get` turned the NULL into `make_null()` with
 * no error — so the ABA went from "silently returns the WRONG record" to
 * "silently returns null", at exit status 0. That is the same silent-null
 * class this issue exists to remove, one builtin short of removed. Every
 * store builtin that resolves a handle now goes through here, so adding a
 * tenth cannot re-open the hole by forgetting to check. */
static Store* store_arg(Value *v, const char *who) {
    int why = 0, id = 0;
    Store *st = get_store_why(v, &why, &id, who);
    if (!st && !g_has_error) handle_raise_unresolved(who, "store", id, why, "closed");
    return st;
}

/* ================================================================
 * Data offset helper: compute used bytes in a record page
 * ================================================================ */

/*
 * Deleted record format: [key_len=0 : 2 bytes][skip_len : 4 bytes][skip_len bytes of dead data]
 * skip_len = original_key_len + original_json_len  (key data + json data; the 4-byte json_len header is replaced by skip_len)
 *
 * Live record format:    [key_len : 2 bytes][key_data : key_len bytes][json_len : 4 bytes][json_data : json_len bytes]
 */

/* Compute bytes used by records in a page. Uses store_record_next for safe bounds checking.
 * Returns -1 if corrupt data is encountered. */
static int page_data_used(Page *page) {
    int offset = 0;
    for (int i = 0; i < EIGS_NARROW(int, page->count); i++) {
        StoreRecord rec;
        if (store_record_next(page, &offset, &rec) != 0) return -1;
    }
    return offset;
}

/* ================================================================
 * Builtins
 * ================================================================ */

/* A store handle names live file state, and writes affect a world that the
 * trace tape does not reconstruct.  Refuse the whole family rather than
 * recording a handle id or allowing any operation to consult live storage. */
/* Free a Store and its one owned Value (the parsed catalog dict). Every
 * free(store) must go through here — the catalog is a make_dict / decoded-JSON
 * Value that leaks otherwise (test_store/lab/handle_forge). */
static void store_free(Store *store) {
    if (!store) return;
    if (store->catalog) val_decref(store->catalog);
    free(store->path);
    free(store);
}

/* Each change already flushed its pages and metadata. Close must neither
 * rewrite the catalog nor let a later fclose mask the first failure. */
static void store_close_file(Store *store) {
    errno = 0;
    if (fclose(store->fp) != 0) store_io_error(store);
    store->fp = NULL;
}

void store_drain_handle(EigsState *st, void *ptr) {
    Store *store = (Store*)ptr;
    if (!store) return;
    store_close_file(store);
    if (store->write_errno) {
        fprintf(stderr, "store_close: '%s': %s\n", store->path, strerror(store->write_errno));
        __atomic_store_n(&st->stream_teardown_failed, 1, __ATOMIC_RELAXED);
    }
    store_free(store);
}

/* store_open(path) -> handle dict */
static Value* builtin_store_open(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "store_open")) return make_null();
    if (!arg || arg->type != VAL_STR) {
        rt_error(EK_TYPE, 0, "store_open requires a string path\n");
        return make_null();
    }
    if (replay_blocks("store_open", "store")) return make_null();
    const char *path = arg->data.str;

    FILE *fp = fopen(path, "r+b");
    int creating = !fp && errno == ENOENT;
    if (creating) {
        /* Never truncate an existing database after an unsuccessful open. */
        int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0644);
        if (fd >= 0) {
            fp = fdopen(fd, "w+b");
            if (!fp) {
                int err = errno;
                close(fd);
                unlink(path);
                errno = err;
            }
        }
    }
    if (!fp) {
        rt_error(EK_IO, 0, "store_open: '%s': %s", path, strerror(errno));
        return make_null();
    }

    Store *store = xcalloc(1, sizeof(Store));
    store->path = xstrdup(path);
    store->fp = fp;
    /* No buffered tail may be written over the restored pages by fclose. */
    errno = 0;
    if (setvbuf(fp, NULL, _IONBF, 0) != 0) {
        store_io_error(store);
        goto fail;
    }
    if (creating) {
        store->page_count = 1;
        store->catalog = make_dict(8);
        Page page = { .type = PAGE_CATALOG, .count = 2, .data = "{}" };
        if (store_write_header(store) != 0 || store_write_page(store, 0, &page) != 0)
            goto fail;
    } else {
        if (store_read_header(store) != 0) {
            rt_error(EK_IO, 0, "store_open: invalid database file '%s'", path);
            goto fail;
        }
        if (store_load_catalog(store) != 0) {
            if (!g_has_error)
                rt_error(EK_IO, 0, "store_open: corrupt catalog in '%s'", path);
            goto fail;
        }
    }

    uint32_t sgen = 0;
    int hid = handle_register(store, HANDLE_STORE, &sgen);
    if (hid < 0) {
        rt_error(EK_LIMIT, 0,
                 "store_open: handle table full (max %d live threads/channels/"
                 "tasks/sockets/stores)", HANDLE_TABLE_SIZE - 1);
        goto fail;
    }
    return make_resource_handle(HANDLE_STORE, hid, sgen);
fail:
    store_close_file(store);
    if (creating) unlink(path);
    store_failed(store, "store_open");
    store_free(store);
    return make_null();
}

/* The handle table protects lookup, but the page cursor and catalog
 * stay live until the operation returns. Keep close and every store
 * operation in the same per-state critical section, including errors.
 * No store operation executes user code while holding this lock. */
static void store_unlock(pthread_mutex_t **lock) {
    pthread_mutex_unlock(*lock);
}
#define STORE_GUARD() \
    pthread_mutex_t *store_lock __attribute__((cleanup(store_unlock))) = \
        &eigs_current->state->store_mutex; \
    pthread_mutex_lock(store_lock)

/* store_close(handle) -> null */
static Value* builtin_store_close(Value *arg) {
    STORE_GUARD();
    Store *store = store_arg(arg, "store_close");
    if (!store) return make_null();
    if (replay_blocks("store_close", "store")) return make_null();
    /* Withdraw the handle before releasing the store lock so later
     * operations observe the stale generation. */
    Value *id_val = (arg && arg->type == VAL_DICT) ? store_dict_get_view(arg, "_store_id", &(EigsView){{0}}) : NULL;
    int64_t hid;
    if (!eigs_int_arg_range(id_val, INT_MIN, INT_MAX, &hid, "store_close")) return make_null();
    Value *g_val = (arg && arg->type == VAL_DICT) ? store_dict_get_view(arg, "_store_gen", &(EigsView){{0}}) : NULL;
    int64_t hgen;
    if (!eigs_int_arg_range(g_val, 0, UINT32_MAX, &hgen, "store_close")) return make_null();
    handle_release(EIGS_NARROW(int, hid), EIGS_NARROW(uint32_t, hgen));
    store_close_file(store);
    store_failed(store, "store_close");
    store_free(store);
    /* ROUND 2: do NOT blank `_store_id`. The slot is released above, so the
     * generation check already refuses this handle — and it refuses it with
     * "store handle N has already been closed", which is the diagnosis.
     * Blanking the id threw that away and downgraded every later use to the
     * generic "invalid store". */
    return make_null();
}

/* Takes ownership of json. No encoder runs after mutation starts; update
 * passes the same successful serialization through its tombstone/put path. */
static Value* store_put_encoded(Store *store, const char *collection,
                                Value *record, const char *key_buf,
                                char *json, int automatic_id) {
    size_t json_len = strlen(json);
    size_t key_len = strlen(key_buf);

    if (key_len > 0xFFFF || json_len > 0xFFFFFFFF) {
        rt_error(EK_LIMIT, 0, "store_put: record too large\n");
        free(json);
        return make_null();
    }

    size_t record_size = 2 + key_len + 4 + json_len;
    if (record_size > STORE_PAGE_DATA_SIZE) {
        rt_error(EK_LIMIT, 0, "store_put: record exceeds page size\n");
        free(json);
        return make_null();
    }

    Value *col_info = store_dict_get_view(store->catalog, collection, &(EigsView){{0}});
    uint32_t pg;
    Page page;
    int64_t next = 1;
    if (!col_info || col_info->type != VAL_DICT) {
        if (store_alloc_page(store, &pg) != 0) goto fail;
        memset(&page, 0, sizeof page);
        page.type = PAGE_RECORDS;
        col_info = make_dict(4);
        dict_set_owned(col_info, "root", make_int(pg));
        dict_set_owned(col_info, "next_id", make_int(next));
        dict_set_owned(store->catalog, collection, col_info);
    } else {
        Value *rv = store_dict_get_view(col_info, "root", &(EigsView){{0}});
        Value *nv = store_dict_get_view(col_info, "next_id", &(EigsView){{0}});
        int64_t root;
        if (!rv || !eigs_int_arg_range(rv, 0, UINT32_MAX, &root, "store_put")) goto fail;
        if (nv && !eigs_int_arg_range(nv, INT_MIN, INT_MAX, &next, "store_put")) goto fail;
        pg = EIGS_NARROW(uint32_t, root);

        /* Find a page with room, extending the chain when necessary. The
         * link and the new page are part of the same rollback unit. */
        for (int hops = 0; ; hops++) {
            if (hops >= STORE_MAX_PAGE_HOPS) {
                rt_error(EK_LIMIT, 0, "store_put: collection page limit reached");
                goto fail;
            }
            if (store_read_page(store, pg, &page) != 0) {
                store_io_error(store);
                goto fail;
            }
            if (page.type != PAGE_RECORDS) goto fail;
            int used = page_data_used(&page);
            if (used < 0) goto fail;
            if (EIGS_NARROW(size_t, used) + record_size <= STORE_PAGE_DATA_SIZE) break;
            if (!page.next_page) {
                if (hops + 1 >= STORE_MAX_PAGE_HOPS) {
                    rt_error(EK_LIMIT, 0, "store_put: collection page limit reached");
                    goto fail;
                }
                if (store_alloc_page(store, &page.next_page) != 0 ||
                    store_write_page(store, pg, &page) != 0) goto fail;
                pg = page.next_page;
                memset(&page, 0, sizeof page);
                page.type = PAGE_RECORDS;
                break;
            }
            pg = page.next_page;
        }
        if (automatic_id) {
            col_info = store_copy_dict(col_info, NULL);
            dict_set_owned(store->catalog, collection, col_info);
        }
    }
    if (automatic_id) dict_set_owned(col_info, "next_id", make_int(next + 1));

    int off = page_data_used(&page);
    page.data[off] = eigs_byte_char(EIGS_NARROW(unsigned char, (key_len & 0xFF)));
    page.data[off + 1] = eigs_byte_char(EIGS_NARROW(unsigned char, ((key_len >> 8) & 0xFF)));
    off += 2;
    memcpy(page.data + off, key_buf, key_len);
    off += key_len;
    page.data[off] = eigs_byte_char(EIGS_NARROW(unsigned char, (json_len & 0xFF)));
    page.data[off + 1] = eigs_byte_char(EIGS_NARROW(unsigned char, ((json_len >> 8) & 0xFF)));
    page.data[off + 2] = eigs_byte_char(EIGS_NARROW(unsigned char, ((json_len >> 16) & 0xFF)));
    page.data[off + 3] = eigs_byte_char(EIGS_NARROW(unsigned char, ((json_len >> 24) & 0xFF)));
    off += 4;
    memcpy(page.data + off, json, json_len);
    page.count++;
    if (store_write_page(store, pg, &page) != 0 || store_flush_catalog(store) != 0)
        goto fail;
    free(json);
    dict_set_owned(record, "_id", make_str(key_buf));
    return make_str(key_buf);
fail:
    free(json);
    return make_null();
}

/* store_put([handle, collection, record]) -> key string */
static Value* builtin_store_put(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "store_put");
    STORE_GUARD();
    if (reject_nul_args(arg, 1, 3, "store_put")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 3) {
        rt_error(EK_TYPE, 0, "store_put requires [handle, collection, record]\n");
        return make_null();
    }
    Store *store = store_arg(list_get_view(arg, 0, &(EigsView){{0}}), "store_put");
    if (!store) return make_null();
    if (store_failed(store, "store_put")) return make_null();
    if (replay_blocks("store_put", "store")) return make_null();
    Value *col_val = list_get_view(arg, 1, &(EigsView){{0}});
    Value *record = list_get_view(arg, 2, &(EigsView){{0}});
    if (!col_val || col_val->type != VAL_STR) {
        rt_error(EK_VALUE, 0, "store_put: invalid handle or collection\n");
        return make_null();
    }
    if (!record || record->type != VAL_DICT) {
        rt_error(EK_TYPE, 0, "store_put: record must be a dict\n");
        return make_null();
    }
    const char *collection = col_val->data.str;

    /* Select the prospective key without creating a collection, advancing an
     * id, or changing the caller's record. Refusal must precede all of them. */
    char key_buf[STORE_MAX_KEY_LEN];
    Value *id_val = store_dict_get_view(record, "_id", &(EigsView){{0}});
    if (val_str_has_nul(id_val)) {
        rt_error(EK_VALUE, 0, "store_put: id contains NUL");
        return make_null();
    }
    int automatic_id = !(id_val && id_val->type == VAL_STR && id_val->data.str[0] != '\0');
    if (!automatic_id) {
        strncpy(key_buf, id_val->data.str, STORE_MAX_KEY_LEN - 1);
        key_buf[STORE_MAX_KEY_LEN - 1] = '\0';
    } else {
        int64_t next = 1;
        Value *col_info = store_dict_get_view(store->catalog, collection, &(EigsView){{0}});
        if (col_info && col_info->type == VAL_DICT) {
            Value *nv = store_dict_get_view(col_info, "next_id", &(EigsView){{0}});
            if (nv && !eigs_int_arg_range(nv, INT_MIN, INT_MAX, &next, "store_put"))
                return make_null();
        }
        snprintf(key_buf, sizeof key_buf, "%d", EIGS_NARROW(int, next));
    }
    char *json = store_dict_to_json(record, key_buf);
    if (!json) return make_null();
    Store change;
    if (!store_begin(store, &change, NULL, "store_put")) {
        free(json);
        return make_null();
    }
    Value *result = store_put_encoded(&change, collection, record, key_buf, json, automatic_id);
    store_finish(store, &change, result->type == VAL_STR, "store_put");
    return result;
}

/* store_get([handle, collection, key]) -> record dict or null */
static Value* builtin_store_get(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "store_get");
    STORE_GUARD();
    if (reject_nul_args(arg, 1, 3, "store_get")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 3) {
        rt_error(EK_TYPE, 0, "store_get requires [handle, collection, key]\n");
        return make_null();
    }
    Store *store = store_arg(list_get_view(arg, 0, &(EigsView){{0}}), "store_get");
    if (!store) return make_null();
    if (replay_blocks("store_get", "store")) return make_null();
    Value *col_val = list_get_view(arg, 1, &(EigsView){{0}});
    Value *key_val = list_get_view(arg, 2, &(EigsView){{0}});
    ARG_GUARD(!col_val || col_val->type != VAL_STR,
              "store_get", "[store handle, string collection, key]", make_null());

    const char *collection = col_val->data.str;
    char key_buf[STORE_MAX_KEY_LEN];
    if (key_val->type == VAL_STR) {
        strncpy(key_buf, key_val->data.str, STORE_MAX_KEY_LEN - 1);
        key_buf[STORE_MAX_KEY_LEN - 1] = '\0';
    } else if (val_is_number(key_val)) {
        int64_t key = eigs_int_arg(key_val, "store_get");
        if (g_has_error) return make_null();
        eigs_int_text(key_buf, sizeof(key_buf), key);
    } else {
        ARG_GUARD(1, "store_get", "a string or integer key", make_null());
    }

    Value *col_info = store_dict_get_view(store->catalog, collection, &(EigsView){{0}});
    if (!col_info || col_info->type != VAL_DICT) return make_null();
    Value *rv = store_dict_get_view(col_info, "root", &(EigsView){{0}});
    if (!rv) return make_null();
    int64_t root;
    if (!eigs_int_arg_range(rv, 0, UINT32_MAX, &root, "store_get")) return make_null();
    uint32_t pg = EIGS_NARROW(uint32_t, root);

    size_t target_key_len = strlen(key_buf);

    for (int _hops = 0; pg != 0 && _hops < STORE_MAX_PAGE_HOPS; _hops++) {
        Page page;
        if (store_read_page(store, pg, &page) != 0) break;
        if (page.type != PAGE_RECORDS) break;

        int offset = 0;
        for (int i = 0; i < EIGS_NARROW(int, page.count); i++) {
            StoreRecord rec;
            if (store_record_next(&page, &offset, &rec) != 0) return make_null();
            if (rec.key_len == 0) continue;  /* deleted */

            if (rec.key_len == target_key_len &&
                memcmp(page.data + rec.key_offset, key_buf, rec.key_len) == 0) {
                char *json = xmalloc(rec.json_len + 1);
                memcpy(json, page.data + rec.json_offset, rec.json_len);
                json[rec.json_len] = '\0';
                Value *result = store_json_decode(json);
                free(json);
                return result;
            }
        }
        pg = page.next_page; if (pg >= store->page_count) break;
    }
    return make_null();
}

/* ================================================================
 * Locate / tombstone — the record-level primitives shared by
 * store_delete and store_update. The page-level undo covers a rejected
 * replacement (#1006), including a torn write to the tombstone itself.
 * ================================================================ */

typedef struct {
    uint32_t pg;        /* page holding the record */
    int kl_offset;      /* offset of its key_len field within page.data */
    uint16_t key_len;
    uint32_t json_len;
} StoreLoc;

/* Find the live record carrying key_buf in a collection's page chain.
 * Returns 1 and fills *loc when found, 0 when no live record carries the key
 * (which includes a corruption abort — the scan stops having changed nothing). */
static int store_locate(Store *store, const char *collection,
                        const char *key_buf, StoreLoc *loc) {
    Value *col_info = store_dict_get_view(store->catalog, collection, &(EigsView){{0}});
    if (!col_info || col_info->type != VAL_DICT) return 0;
    Value *rv = store_dict_get_view(col_info, "root", &(EigsView){{0}});
    if (!rv) return 0;
    int64_t root;
    if (!eigs_int_arg_range(rv, 0, UINT32_MAX, &root, "store_locate")) return 0;
    uint32_t pg = EIGS_NARROW(uint32_t, root);
    size_t target_key_len = strlen(key_buf);

    for (int _hops = 0; pg != 0 && _hops < STORE_MAX_PAGE_HOPS; _hops++) {
        Page page;
        if (store_read_page(store, pg, &page) != 0) break;
        if (page.type != PAGE_RECORDS) break;

        int offset = 0;
        for (int i = 0; i < EIGS_NARROW(int, page.count); i++) {
            int kl_offset = offset;
            StoreRecord rec;
            if (store_record_next(&page, &offset, &rec) != 0) return 0;
            if (rec.key_len == 0) continue;  /* deleted */

            if (rec.key_len == target_key_len &&
                memcmp(page.data + rec.key_offset, key_buf, rec.key_len) == 0) {
                loc->pg = pg;
                loc->kl_offset = kl_offset;
                loc->key_len = rec.key_len;
                loc->json_len = rec.json_len;
                return 1;
            }
        }
        pg = page.next_page; if (pg >= store->page_count) break;
    }
    return 0;
}

/* Mark a located record deleted: key_len := 0, and the 4 bytes that follow
 * become the skip length so store_record_next steps over the body. The body
 * itself is left in place — deletion is a tombstone, not a compaction.
 * Returns 0 on success, -1 if the page could not be read back or written. */
static int store_tombstone(Store *store, const StoreLoc *loc) {
    Page page;
    if (store_read_page(store, loc->pg, &page) != 0) return store_io_error(store);
    uint32_t skip = (uint32_t)loc->key_len + loc->json_len;
    int o = loc->kl_offset;
    page.data[o]     = 0;
    page.data[o + 1] = 0;
    page.data[o + 2] = eigs_byte_char(EIGS_NARROW(unsigned char, (skip & 0xFF)));
    page.data[o + 3] = eigs_byte_char(EIGS_NARROW(unsigned char, ((skip >> 8) & 0xFF)));
    page.data[o + 4] = eigs_byte_char(EIGS_NARROW(unsigned char, ((skip >> 16) & 0xFF)));
    page.data[o + 5] = eigs_byte_char(EIGS_NARROW(unsigned char, ((skip >> 24) & 0xFF)));
    return store_write_page(store, loc->pg, &page);
}

/* store_delete([handle, collection, key]) -> 1 or 0 */
static Value* builtin_store_delete(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "store_delete");
    STORE_GUARD();
    if (reject_nul_args(arg, 1, 3, "store_delete")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 3) {
        rt_error(EK_TYPE, 0, "store_delete requires [handle, collection, key]\n");
        /* the arity/type failure is already signalled by the
         * unconditional rt_error above (EK_TYPE latch, catchable — asserted by
         * CV2-68); this return is the post-raise placeholder, not the answer. */
        return make_bool(0);
    }
    Store *store = store_arg(list_get_view(arg, 0, &(EigsView){{0}}), "store_delete");
    /* store_arg resolves or raises: it has already
     * rt_error'd — "invalid store", "stale store handle", "already been
     * closed" — by the time it returns NULL, and rt_error LATCHES rather
     * than unwinding, so this return is the post-raise placeholder, not
     * "deleted nothing". Same shape as the arity guard above. */
    if (!store) return make_bool(0);
    if (store_failed(store, "store_delete")) return make_null();
    if (replay_blocks("store_delete", "store")) return make_bool(0);
    Value *col_val = list_get_view(arg, 1, &(EigsView){{0}});
    Value *key_val = list_get_view(arg, 2, &(EigsView){{0}});
    ARG_GUARD(!col_val || col_val->type != VAL_STR,
              "store_delete", "[store handle, string collection, key]", make_bool(0));

    const char *collection = col_val->data.str;
    char key_buf[STORE_MAX_KEY_LEN];
    if (key_val->type == VAL_STR) {
        strncpy(key_buf, key_val->data.str, STORE_MAX_KEY_LEN - 1);
        key_buf[STORE_MAX_KEY_LEN - 1] = '\0';
    } else if (val_is_number(key_val)) {
        int64_t key = eigs_int_arg(key_val, "store_delete");
        if (g_has_error) return make_bool(0);
        eigs_int_text(key_buf, sizeof(key_buf), key);
    } else {
        /* Reaching the else arm IS the rejection: the key is neither a string
         * nor a number. Guarded in place with a constant condition so the
         * if/else chain's control flow is provably unchanged. */
        ARG_GUARD(1, "store_delete", "a string or number key", make_bool(0));
    }

    StoreLoc loc;
    /* the page chain holds no live record carrying this key (an
     * absent collection, a catalog entry with no root page, a scan that ran
     * to the end, or on-disk corruption that aborted the scan without having
     * marked anything deleted) — 0 is store_delete's documented "deleted
     * nothing", the value CV2-69 pins for a missing key. */
    if (!store_locate(store, collection, key_buf, &loc)) return make_bool(0);

    Store change;
    if (!store_begin(store, &change, NULL, "store_delete")) return make_null();
    int ok = store_tombstone(&change, &loc) == 0;
    return make_bool(store_finish(store, &change, ok, "store_delete"));
}

/* store_query([handle, collection]) -> list of all records */
static Value* builtin_store_query(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "store_query");
    STORE_GUARD();
    if (reject_nul_args(arg, 1, 3, "store_query")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "store_query requires [handle, collection]\n");
        return make_list(0);
    }
    Store *store = store_arg(list_get_view(arg, 0, &(EigsView){{0}}), "store_query");
    if (!store) return make_list(0);
    if (replay_blocks("store_query", "store")) return make_list(0);
    Value *col_val = list_get_view(arg, 1, &(EigsView){{0}});
    ARG_GUARD(!col_val || col_val->type != VAL_STR,
              "store_query", "[store handle, string collection]", make_list(0));

    const char *collection = col_val->data.str;
    Value *col_info = store_dict_get_view(store->catalog, collection, &(EigsView){{0}});
    if (!col_info || col_info->type != VAL_DICT) return make_list(0);
    Value *rv = store_dict_get_view(col_info, "root", &(EigsView){{0}});
    if (!rv) return make_list(0);
    int64_t root;
    if (!eigs_int_arg_range(rv, 0, UINT32_MAX, &root, "store_query")) return make_list(0);
    uint32_t pg = EIGS_NARROW(uint32_t, root);

    Value *results = make_list(16);

    for (int _hops = 0; pg != 0 && _hops < STORE_MAX_PAGE_HOPS; _hops++) {
        Page page;
        if (store_read_page(store, pg, &page) != 0) break;
        if (page.type != PAGE_RECORDS) break;

        int offset = 0;
        for (int i = 0; i < EIGS_NARROW(int, page.count); i++) {
            StoreRecord rec;
            if (store_record_next(&page, &offset, &rec) != 0) return results;
            if (rec.key_len == 0) continue;  /* deleted */

            char *json = xmalloc(rec.json_len + 1);
            memcpy(json, page.data + rec.json_offset, rec.json_len);
            json[rec.json_len] = '\0';
            Value *val = store_json_decode(json);
            free(json);
            if (g_has_error) {
                val_decref(val);
                val_decref(results);
                return make_null();
            }
            if (val) list_append_owned(results, val);  /* adopt parser's ref */
        }
        pg = page.next_page; if (pg >= store->page_count) break;
    }
    return results;
}

/* store_count([handle, collection]) -> number */
static Value* builtin_store_count(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "store_count");
    STORE_GUARD();
    if (reject_nul_args(arg, 1, 3, "store_count")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "store_count requires [handle, collection]\n");
        /* the arity/type failure is already signalled by the
         * unconditional rt_error above (EK_TYPE latch, catchable — asserted by
         * CV2-71); this return is the post-raise placeholder, not a count. */
        return make_int(0);
    }
    Store *store = store_arg(list_get_view(arg, 0, &(EigsView){{0}}), "store_count");
    /* store_arg resolves or raises: it has already
     * rt_error'd by the time it returns NULL, and rt_error latches rather
     * than unwinding, so this return is the post-raise placeholder, not a
     * count of 0. Distinct from the two documented-answer zeros below, which
     * are store_count's real result for an unknown collection. */
    if (!store) return make_int(0);
    if (replay_blocks("store_count", "store")) return make_int(0);
    Value *col_val = list_get_view(arg, 1, &(EigsView){{0}});
    ARG_GUARD(!col_val || col_val->type != VAL_STR,
              "store_count", "[store handle, string collection]", make_int(0));

    const char *collection = col_val->data.str;
    Value *col_info = store_dict_get_view(store->catalog, collection, &(EigsView){{0}});
    /* a collection that is not in the catalog holds no records, so
     * its count is 0 — the documented result for an unknown collection. */
    if (!col_info || col_info->type != VAL_DICT) return make_int(0);
    Value *rv = store_dict_get_view(col_info, "root", &(EigsView){{0}});
    /* a catalog entry with no root page has no record pages, so the
     * count is 0. */
    if (!rv) return make_int(0);
    int64_t page_id;
    if (!eigs_int_arg_range(rv, 0, UINT32_MAX, &page_id, "store_count")) return make_null();
    uint32_t pg = EIGS_NARROW(uint32_t, page_id);

    int64_t count = 0;
    for (int _hops = 0; pg != 0 && _hops < STORE_MAX_PAGE_HOPS; _hops++) {
        Page page;
        if (store_read_page(store, pg, &page) != 0) break;
        if (page.type != PAGE_RECORDS) break;

        int offset = 0;
        for (int i = 0; i < EIGS_NARROW(int, page.count); i++) {
            StoreRecord rec;
            if (store_record_next(&page, &offset, &rec) != 0) return make_int(count);
            if (rec.key_len == 0) continue;  /* deleted */
            count++;
        }
        pg = page.next_page; if (pg >= store->page_count) break;
    }
    return make_int(count);
}

/* store_update([handle, collection, key, record]) -> 1 or 0 */
static Value* builtin_store_update(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "store_update");
    STORE_GUARD();
    if (reject_nul_args(arg, 1, 3, "store_update")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 4) {
        rt_error(EK_TYPE, 0, "store_update requires [handle, collection, key, record]\n");
        /* the arity/type failure is already signalled by the
         * unconditional rt_error above (EK_TYPE latch, catchable); this return
         * is the post-raise placeholder, not "updated nothing". */
        return make_bool(0);
    }
    Value *handle = list_get_view(arg, 0, &(EigsView){{0}});
    Value *col_val = list_get_view(arg, 1, &(EigsView){{0}});
    Value *key_val = list_get_view(arg, 2, &(EigsView){{0}});
    Value *record = list_get_view(arg, 3, &(EigsView){{0}});

    Store *store = store_arg(handle, "store_update");
    /* store_arg resolves or raises: it has already
     * rt_error'd by the time it returns NULL, and rt_error latches rather
     * than unwinding, so this return is the post-raise placeholder, not
     * "no record updated". */
    if (!store) return make_bool(0);
    if (store_failed(store, "store_update")) return make_null();
    if (replay_blocks("store_update", "store")) return make_bool(0);
    ARG_GUARD(!col_val || col_val->type != VAL_STR,
              "store_update", "[store handle, string collection, key, record]",
              make_bool(0));
    const char *collection = col_val->data.str;

    char key_buf[STORE_MAX_KEY_LEN];
    if (key_val->type == VAL_STR) {
        strncpy(key_buf, key_val->data.str, STORE_MAX_KEY_LEN - 1);
        key_buf[STORE_MAX_KEY_LEN - 1] = '\0';
    } else if (val_is_number(key_val)) {
        int64_t key = eigs_int_arg(key_val, "store_update");
        if (g_has_error) return make_bool(0);
        eigs_int_text(key_buf, sizeof(key_buf), key);
    } else {
        /* Reaching the else arm IS the rejection: the key is neither a string
         * nor a number. Guarded in place with a constant condition so the
         * if/else chain's control flow is provably unchanged. */
        ARG_GUARD(1, "store_update", "a string or number key", make_bool(0));
    }

    /* Validate the key and replacement before touching the old record. */
    StoreLoc loc;
    /* no live record carries this key, so there was nothing to
     * update — 0 is store_update's documented "no row updated"; 1 is produced
     * only when the replacement actually landed. */
    if (!store_locate(store, collection, key_buf, &loc)) return make_bool(0);

    /* Reject a non-dict record BEFORE anything is removed. store_put raises
     * the same EK_TYPE for it, but by then the old record was already gone
     * (#1006) — the check has to happen while the store is still untouched.
     * It sits AFTER the locate deliberately: the pre-#1006 function reached
     * store_put's version of this check only when the delete had found a
     * record, so an absent key with a bad record answered a silent 0 and
     * never looked at the record at all. Checking earlier would raise on an
     * argument shape that used to be quiet, which is a behaviour change with
     * the strict flag OFF. */
    if (!record || record->type != VAL_DICT) {
        rt_error(EK_TYPE, 0, "store_update: record must be a dict\n");
        /* the type failure is signalled by the unconditional
         * rt_error above (EK_TYPE latch, catchable); this return is the
         * post-raise placeholder, not "no row updated". */
        return make_bool(0);
    }

    char *json = store_dict_to_json(record, key_buf);
    if (!json) return make_bool(0);

    Store change;
    if (!store_begin(store, &change, NULL, "store_update")) {
        free(json);
        return make_null();
    }
    if (store_tombstone(&change, &loc) != 0) {
        free(json);
        store_finish(store, &change, 0, "store_update");
        return make_bool(0);
    }

    /* A direct C call does not unwind on a raise. Only a returned key
     * commits the replacement, including the old record's tombstone. */
    Value *result = store_put_encoded(&change, collection, record, key_buf, json, 0);
    int ok = result->type == VAL_STR;
    val_decref(result);
    return make_bool(store_finish(store, &change, ok, "store_update"));
}

/* store_collections(handle) -> list of collection names */
static Value* builtin_store_collections(Value *arg) {
    STORE_GUARD();
    Store *store = store_arg(arg, "store_collections");
    if (!store) return make_list(0);
    if (replay_blocks("store_collections", "store")) return make_list(0);
    Value *list = make_list(store->catalog->data.dict.count);
    DICT_FOR_EACH(store->catalog, i) {
        list_append_owned(list, make_str(store->catalog->data.dict.keys[i]));
    }
    return list;
}

/* store_drop([handle, collection]) -> 1 or 0 */
static Value* builtin_store_drop(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "store_drop");
    STORE_GUARD();
    if (reject_nul_args(arg, 1, 3, "store_drop")) return make_null();
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "store_drop requires [handle, collection]\n");
        /* the arity/type failure is already signalled by the
         * unconditional rt_error above (EK_TYPE latch, catchable — asserted by
         * CV2-74); this return is the post-raise placeholder, not "not dropped". */
        return make_bool(0);
    }
    Store *store = store_arg(list_get_view(arg, 0, &(EigsView){{0}}), "store_drop");
    /* store_arg resolves or raises: it has already
     * rt_error'd by the time it returns NULL, and rt_error latches rather
     * than unwinding, so this return is the post-raise placeholder, not
     * store_drop's documented "no" (that is the documented-answer zero
     * below). */
    if (!store) return make_bool(0);
    if (store_failed(store, "store_drop")) return make_null();
    if (replay_blocks("store_drop", "store")) return make_bool(0);
    Value *col_val = list_get_view(arg, 1, &(EigsView){{0}});
    ARG_GUARD(!col_val || col_val->type != VAL_STR,
              "store_drop", "[store handle, string collection]", make_bool(0));

    const char *collection = col_val->data.str;
    Value *col_info = store_dict_get_view(store->catalog, collection, &(EigsView){{0}});
    /* there is no such collection to drop, so nothing was dropped —
     * 0 is store_drop's documented "no" against the 1 produced on success. */
    if (!col_info || col_info->type != VAL_DICT) return make_bool(0);

    Value *rv = store_dict_get_view(col_info, "root", &(EigsView){{0}});
    int64_t page_id;
    if (!rv || !eigs_int_arg_range(rv, 0, UINT32_MAX, &page_id, "store_drop")) return make_null();

    Store change;
    if (!store_begin(store, &change, collection, "store_drop")) return make_null();
    uint32_t pg = EIGS_NARROW(uint32_t, page_id);
    for (int hops = 0; pg != 0 && hops < STORE_MAX_PAGE_HOPS; hops++) {
        Page page;
        if (store_read_page(&change, pg, &page) != 0) {
            store_io_error(&change);
            break;
        }
        uint32_t next = page.next_page;
        memset(&page, 0, sizeof page);
        page.type = PAGE_FREE;
        page.next_page = change.free_page;
        if (store_write_page(&change, pg, &page) != 0) break;
        change.free_page = pg;
        pg = next;
    }
    int ok = !pg && store_flush_catalog(&change) == 0;
    return make_bool(store_finish(store, &change, ok, "store_drop"));
}

/* ================================================================
 * Registration
 * ================================================================ */

void register_store_builtins(Env *env) {
    /* @api {"name": "store_open", "section": "eigenstore-store_open", "signature": "`store_open of path`", "summary": "Open or create a store and return a handle dict with integer id/generation fields. An open or initialization failure raises `io`.", "args": "`path`", "returns": "dictionary", "example": "define example(path) as:\n    return store_open of path"} */
    env_set_local_owned(env, "store_open",        make_builtin(builtin_store_open));
    /* @api {"name": "store_close", "section": "eigenstore-store_open", "signature": "`store_close of handle`", "summary": "Flush and release the handle. Return `null` on success, raise `io` on failure or `value` for an invalid or closed handle.", "args": "`handle`", "returns": "null", "example": "define example(db) as:\n    return store_close of db"} */
    env_set_local_owned(env, "store_close",       make_builtin(builtin_store_close));
    /* @api {"name": "store_put", "section": "eigenstore-store_open", "signature": "`store_put of [handle, collection, record]`", "summary": "Write a record dict, add its `_id` field, and return the string key. Int64 fields are stored exactly. Raises `value` for an invalid handle or a non-string collection name and `io` on a write or flush failure.", "args": "`[handle, collection, record]`", "returns": "string", "example": "define example(db) as:\n    return store_put of [db, \"notes\", {\"title\": \"Hello\"}]"} */
    env_set_local_owned(env, "store_put",         make_builtin(builtin_store_put));
    /* @api {"name": "store_get", "section": "eigenstore-store_open", "signature": "`store_get of [handle, collection, key]`", "summary": "Return the record dict, or `null` for an absent key. Numeric keys convert exactly to int64 and use their full decimal digits. The documented operation can report `value`.", "args": "`[handle, collection, key]`", "returns": "record or null", "example": "define example(db) as:\n    return store_get of [db, \"notes\", \"a\"]"} */
    env_set_local_owned(env, "store_get",         make_builtin(builtin_store_get));
    /* @api {"name": "store_delete", "section": "eigenstore-store_open", "signature": "`store_delete of [handle, collection, key]`", "summary": "Delete the record and return `true`, or `false` when absent. Numeric keys follow the same rule as `store_get`. Raises `value` for an invalid handle and `io` on a write or flush failure.", "args": "`[handle, collection, key]`", "returns": "boolean", "example": "define example(db) as:\n    return store_delete of [db, \"notes\", \"a\"]"} */
    env_set_local_owned(env, "store_delete",      make_builtin(builtin_store_delete));
    /* @api {"name": "store_query", "section": "eigenstore-store_open", "signature": "`store_query of [handle, collection]`", "summary": "Return the collection's records as a list of dicts. The documented operation can report `value`.", "args": "`[handle, collection]`", "returns": "list", "example": "define example(db) as:\n    return store_query of [db, \"notes\"]"} */
    env_set_local_owned(env, "store_query",       make_builtin(builtin_store_query));
    /* @api {"name": "store_count", "section": "eigenstore-store_open", "signature": "`store_count of [handle, collection]`", "summary": "Return the integer live-record count (zero for an unknown collection). The documented operation can report `value`.", "args": "`[handle, collection]`", "returns": "number", "example": "define example(db) as:\n    return store_count of [db, \"notes\"]"} */
    env_set_local_owned(env, "store_count",       make_builtin(builtin_store_count));
    /* @api {"name": "store_update", "section": "eigenstore-store_open", "signature": "`store_update of [handle, collection, key, record]`", "summary": "Replace the record and return `true`, or `false` when absent. Numeric keys follow the same rule as `store_get`. An oversized or non-dict replacement leaves the old record intact. Raises `value` for an invalid handle and `io` on a write or flush failure.", "args": "`[handle, collection, key, record]`", "returns": "boolean", "example": "define example(db) as:\n    return store_update of [db, \"notes\", \"a\", {\"title\": \"Revised\"}]"} */
    env_set_local_owned(env, "store_update",      make_builtin(builtin_store_update));
    /* @api {"name": "store_collections", "section": "eigenstore-store_open", "signature": "`store_collections of handle`", "summary": "Return collection names for the exact handle. The documented operation can report `value`.", "args": "`handle`", "returns": "list", "example": "define example(db) as:\n    return store_collections of db"} */
    env_set_local_owned(env, "store_collections", make_builtin(builtin_store_collections));
    /* @api {"name": "store_drop", "section": "eigenstore-store_open", "signature": "`store_drop of [handle, collection]`", "summary": "Drop a collection; return whether it existed. Raises `value` for an invalid handle and `io` on a write or flush failure.", "args": "`[handle, collection]`", "returns": "boolean", "example": "define example(db) as:\n    return store_drop of [db, \"notes\"]"} */
    env_set_local_owned(env, "store_drop",        make_builtin(builtin_store_drop));
}
#endif /* !EIGENSCRIPT_FREESTANDING */
