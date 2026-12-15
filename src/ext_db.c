/*
 * EigenScript Database Extension
 * PostgreSQL client — connect, query, execute.
 */

#include "ext_db_internal.h"
#include "state.h"
#include "builtins_internal.h"
#include "ext_names.h"
#include "trace.h"
#if EIGENSCRIPT_EXT_DB


#define DB_MAX_PARAMS 16

/* Postgres's boolean type OID (pinned by the wire protocol; see the
 * DB_OID_* block below, which carries the same value). */
#define DB_PARAM_OID_BOOL 16

/* types[i] is each parameter's type OID: 0 lets the server infer it from the
 * SQL (strings and numbers, text format), DB_PARAM_OID_BOOL binds a bool as
 * an SQL boolean (#1637: a bool read from a boolean column must be writable
 * back, and must not become the text 'true'/'false' an untyped context
 * would keep). */
static int db_build_query(Value *arg, const char **sql, int *nparams,
                          const char **params, char numbuf[DB_MAX_PARAMS][64],
                          unsigned int types[DB_MAX_PARAMS]) {
    if (arg && arg->type == VAL_STR) {
        *sql = arg->data.str;
        *nparams = 0;
        return 1;
    }
    EIGS_VIEW(sql_view);
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 1 ||
        list_get_view(arg, 0, &sql_view)->type != VAL_STR) {
        /* #888: the callers used to turn this into "[]"/"" — the same value a
         * successful empty query returns. A malformed call is a program bug
         * and must not look like a result. */
        rt_error(EK_TYPE, 0, "db: expected [sql, params...] with a string SQL first element");
        return 0;
    }

    *sql = list_get_view(arg, 0, &sql_view)->data.str;
    *nparams = arg->data.list.count - 1;
    /* #356: raise instead of silently dropping params 17+ (Postgres would
     * error confusingly at exec time — or worse, not at all) or coercing
     * non-scalar params to "" (the #316 class). */
    if (*nparams > DB_MAX_PARAMS) {
        rt_error(EK_LIMIT, 0, "db: too many parameters (%d, max %d)",
                      *nparams, DB_MAX_PARAMS);
        return 0;
    }
    for (int i = 0; i < *nparams; i++) {
        EIGS_VIEW(param_view);
        Value *v = list_get_view(arg, i + 1, &param_view);
        types[i] = 0;
        if (v && v->type == VAL_BOOL) {
            params[i] = v->data.boolean ? "true" : "false";
            types[i] = DB_PARAM_OID_BOOL;
        } else if (v && v->type == VAL_STR) {
            params[i] = v->data.str;
        } else if (v && v->type == VAL_INT) {
            eigs_int_text(numbuf[i], 64, VAL_I64_RAW(v));
            params[i] = numbuf[i];
        } else if (v && v->type == VAL_FLOAT) {
            /* N6/N14: exact round-trip parameter text, shared with display/JSON. */
            double f = eigs_float_arg(v, __func__);
            if (g_has_error) return 0;
            eigs_num_text(numbuf[i], 64, f);
            params[i] = numbuf[i];
        } else {
            rt_error(EK_TYPE, 0, "db: parameter %d is not a string, number or bool (got %s)",
                          i + 1, v ? val_type_name(v->type) : "null");
            return 0;
        }
    }
    return 1;
}

/* Called under the lender lock at both loan boundaries. A reset replaces
 * an unusable session without retrying a possibly committed statement. */
static void db_clear_session(PGconn *conn) {
    PGresult *discard = PQexec(conn, "DISCARD ALL");
    if (PQresultStatus(discard) != PGRES_COMMAND_OK) PQreset(conn);
    PQclear(discard);
}

static PGresult* db_exec_from_arg(Value *arg, const char *what) {
    const char *sql = "";
    const char *params[DB_MAX_PARAMS];
    char numbuf[DB_MAX_PARAMS][64];
    unsigned int types[DB_MAX_PARAMS];
    int nparams = 0;

    if (!db_build_query(arg, &sql, &nparams, params, numbuf, types)) return NULL;
    /* A private connection wins. The lender outlives the request, and
     * only its own lock protects its PGconn, including reset and cleanup.
     * PGresult owns its data and can be decoded after returning the loan. */
    EigsState *owner = eigs_current_state();
    pthread_mutex_lock(&owner->ext_db_lock);
    int borrowed = !owner->ext_db_conn && owner->ext_db_lender;
    if (borrowed) {
        pthread_mutex_unlock(&owner->ext_db_lock);
        owner = owner->ext_db_lender;
        pthread_mutex_lock(&owner->ext_db_lock);
    }
    PGconn *conn = owner->ext_db_conn;
    if (!conn) {
        pthread_mutex_unlock(&owner->ext_db_lock);
        rt_error(EK_IO, 0, "db: not connected — call db_connect first");
        return NULL;
    }

    if (borrowed) {
        /* DISCARD would fail inside the lender's transaction and a
         * reconnect would silently roll it back. Leave even a failed
         * transaction for its owner to finish. */
        PGTransactionStatusType tx = PQtransactionStatus(conn);
        if (tx == PQTRANS_INTRANS || tx == PQTRANS_INERROR || tx == PQTRANS_ACTIVE) {
            pthread_mutex_unlock(&owner->ext_db_lock);
            rt_error(EK_IO, 0, "db: startup connection has an open transaction");
            return NULL;
        }
        db_clear_session(conn);
    }
    PGresult *res = NULL;
    if (PQstatus(conn) == CONNECTION_OK) {
        res = nparams == 0 ? PQexec(conn, sql)
            : PQexecParams(conn, sql, nparams, (const Oid *)types, params, NULL, NULL, 0);
    }
    char message[512];
    if (!res) {
        snprintf(message, sizeof message, "%s", PQerrorMessage(conn));
        message[strcspn(message, "\r\n")] = 0;
    }
    if (borrowed && PQtransactionStatus(conn) != PQTRANS_IDLE) {
        PGresult *rollback = PQexec(conn, "ROLLBACK");
        /* A failed rollback leaves DISCARD to trigger the reconnect. */
        PQclear(rollback);
    }
    if (borrowed) db_clear_session(conn);
    pthread_mutex_unlock(&owner->ext_db_lock);
    if (!res) rt_error(EK_IO, 0, "db: %s failed: %s", what, message);
    return res;
}

static Value *db_connect_error(const char *message) {
    strbuf sb;
    strbuf_init(&sb);
    strbuf_append(&sb, "{\"status\": \"error\", \"error\": ");
    eigs_json_escape_string(&sb, message);
    strbuf_append_char(&sb, '}');
    Value *result = make_str(sb.data);
    strbuf_free(&sb);
    return result;
}

Value* builtin_db_connect(Value *arg) {
    REQUIRE_NO_ARG(arg, "db_connect");
    if (replay_blocks("db_connect", "database")) return make_null();
    const char *url = getenv("DATABASE_URL");
    if (!url || !url[0]) {
        return make_str("{\"status\": \"no_database\", \"message\": \"DATABASE_URL not set\"}");
    }

    /* libpq owns both grammars (URI and keyword/value). Preserve its parsed
     * values, including an explicitly supplied timeout, without rewriting or
     * truncating the connection string. expand_dbname=0 keeps a parsed dbname
     * literal even when it contains '=' or looks like another connection URI. */
    char *parse_error = NULL;
    PQconninfoOption *options = PQconninfoParse(url, &parse_error);
    if (!options) {
        Value *result = db_connect_error(parse_error ? parse_error : "libpq could not parse DATABASE_URL");
        PQfreemem(parse_error);
        return result;
    }
    size_t count = 0;
    while (options[count].keyword) count++;
    const char **keywords = xcalloc(count + 2, sizeof(*keywords));
    const char **values = xcalloc(count + 2, sizeof(*values));
    size_t used = 0;
    int has_timeout = 0;
    for (size_t i = 0; i < count; i++) {
        if (!options[i].val) continue;
        keywords[used] = options[i].keyword;
        values[used++] = options[i].val;
        if (strcmp(options[i].keyword, "connect_timeout") == 0) has_timeout = 1;
    }
    if (!has_timeout) {
        keywords[used] = "connect_timeout";
        values[used++] = "3";
    }
    /* calloc supplies the terminating NULL pair, including after the default. */
    PGconn *conn = PQconnectdbParams(keywords, values, 0);
    free(keywords);
    free(values);
    PQconninfoFree(options);

    if (PQstatus(conn) != CONNECTION_OK) {
        Value *result = db_connect_error(PQerrorMessage(conn));
        PQfinish(conn);
        return result;
    }
    EigsState *owner = eigs_current_state();
    pthread_mutex_lock(&owner->ext_db_lock);
    PGconn *previous = owner->ext_db_conn;
    owner->ext_db_conn = conn;
    pthread_mutex_unlock(&owner->ext_db_lock);
    PQfinish(previous);

    return make_str("{\"status\": \"connected\", \"driver\": \"libpq\"}");
}

/* ---- #888: failures raise, they do not return a plausible success value ----
 *
 * Every DB failure used to be laundered into the same value the success path
 * returns for "no rows" ("[]" / "") — so a typo'd query, a dropped table, a
 * revoked permission and a genuinely empty table were one indistinguishable
 * outcome, and a reporting script kept printing "0 rows" forever after a
 * schema change. SPEC.md#errors says programs never "report
 * success on failure"; every other I/O surface in the runtime honors that.
 *
 * Kind is EK_IO ("the outside world failed") for both the connection and the
 * statement. Not EK_VALUE: libpq reports a syntax error, a permission denial,
 * a missing relation and a reset connection through one channel, so claiming
 * the runtime knows the failure was a bad argument would be a guess. No new
 * `db` kind either — DIAGNOSTICS.md's closed set classifies by the NATURE of
 * the failure, not by which subsystem raised it. Callers discriminate on the
 * message, which carries libpq's own text. */
static void db_raise_stmt(PGresult *res, const char *what) {
    const char *msg = NULL;
    if (res) msg = PQresultErrorMessage(res);
    if (!msg) msg = "";
    /* libpq messages are multi-line ("ERROR: ...\nLINE 1: ...\n   ^\n"); the
     * first line carries the diagnosis and a caught error's `message` must
     * stay one line. */
    char buf[512];
    size_t n = 0;
    while (msg[n] && msg[n] != '\n' && n + 1 < sizeof(buf)) { buf[n] = msg[n]; n++; }
    while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\r')) n--;
    buf[n] = '\0';
    rt_error(EK_IO, 0, "db: %s failed: %s", what, n ? buf : "no message from server");
}

/* ---- #887: SQL types survive the trip into EigenScript ----
 *
 * Every column used to be emitted with eigs_json_escape_string, i.e. as a
 * JSON string, because that is what libpq's text mode hands back. Three
 * silent consequences: SQL false arrived as "f" and "f" is a non-empty
 * string, so it is TRUTHY and `if row.is_admin:` passed for a non-admin;
 * NULL arrived as "" and was indistinguishable from an empty string; and
 * numbers compared lexicographically ('9' > '10').
 *
 * PostgreSQL type OIDs are pinned by the wire protocol and stable across
 * every server version, so they are spelled here rather than pulling in
 * server-side catalog headers that libpq does not ship. */
#define DB_OID_BOOL     16
#define DB_OID_INT8     20
#define DB_OID_INT2     21
#define DB_OID_INT4     23
#define DB_OID_OID      26
#define DB_OID_FLOAT4  700
#define DB_OID_FLOAT8  701
#define DB_OID_NUMERIC 1700

typedef enum { DBT_STR, DBT_INT, DBT_FLOAT, DBT_BOOL } DbColType;

/* ONE classifier, shared by db_query_json and db_query_value, so the two
 * cannot drift on what a column's type is.
 *
 * The mapping is a function of the column's SQL type ALONE and never of the
 * row's value: a column that decodes as a number for row 1 and a string for
 * row 100 is a landmine (`row.n + 1` works until it doesn't), so "emit a
 * number when this particular value happens to fit" is deliberately not what
 * this does.
 *
 * NUMERIC stays a string on purpose. It is PostgreSQL's arbitrary-precision
 * decimal — the money type — and converting it to a binary double is lossy
 * by construction (0.1 is not a double; numeric(38,10) is not a double).
 * Silently rounding money is the exact defect class this issue is about, so
 * the digits are preserved and `SELECT amount::float8` is the one-token opt
 * in to a number. int8 does NOT get that treatment: count(*), sum(int) and
 * every serial key are int8, so leaving it a string would leave the filed
 * bug unfixed for the majority of real numeric queries — instead it emits a
 * signed int64 without a conversion through double (N14, Q-DB253). */
static DbColType db_classify(unsigned int oid) {
    switch (oid) {
        case DB_OID_BOOL:   return DBT_BOOL;
        case DB_OID_INT2:
        case DB_OID_INT4:
        case DB_OID_OID:
        case DB_OID_INT8:   return DBT_INT;
        case DB_OID_FLOAT4:
        case DB_OID_FLOAT8: return DBT_FLOAT;
        default:            return DBT_STR;   /* numeric, text, date, json, ... */
    }
}

/* Emit one column value as JSON, retaining PostgreSQL's decimal text. */
static void db_emit_json_value(strbuf *sb, unsigned int oid, int isnull,
                              const char *text) {
    if (isnull) { strbuf_append(sb, "null"); return; }
    if (!text) text = "";
    switch (db_classify(oid)) {
        case DBT_BOOL:
            /* libpq text mode renders bool as exactly "t" or "f". */
            strbuf_append(sb, text[0] == 't' ? "true" : "false");
            return;
        case DBT_INT:
            /* PostgreSQL's integer types fit int64 and arrive as exact decimal
             * digits. Preserve that text; the N14 JSON reader produces ints. */
            strbuf_append(sb, text);
            return;
        case DBT_FLOAT:
            /* float8/float4 can be NaN / Infinity / -Infinity, which JSON has
             * no literal for. Emitting them as `null` would collide with SQL
             * NULL — the very confusion this issue removes — so they stay
             * quoted: a caller doing arithmetic gets a loud type error rather
             * than a value that is silently the wrong thing. */
            if (text[0] == 'N' || text[0] == 'I' ||
                (text[0] == '-' && text[1] == 'I')) {
                eigs_json_escape_string(sb, text);
                return;
            }
            strbuf_append(sb, text);   /* libpq's decimal text is valid JSON */
            return;
        case DBT_STR:
            break;
    }
    eigs_json_escape_string(sb, text);
}

/* ---- DB query builtins ---- */
Value* builtin_db_query_value(Value *arg) {
    if (reject_nul_args(arg, 0, INT_MAX, "db_query_value")) return make_null();
    if (replay_blocks("db_query_value", "database")) return make_null();
    /* Run a SQL query and return row 0 col 0, typed by its SQL type (#887).
     * Usage: db_query_value of "SELECT COUNT(*) FROM table"
     *    or: db_query_value of ["SELECT name FROM t WHERE id=$1", id]
     * Returns null for SQL NULL and "" for no rows; raises on failure (#888). */
    if (!arg || (arg->type != VAL_STR && arg->type != VAL_LIST)) {
        rt_error(EK_TYPE, 0, "db_query_value expects a string or [sql, params...] (got %s)",
                 arg ? val_type_name(arg->type) : "null");
        return make_str("");  /* the rt_error above is unconditional (not strict-guard-gated), so the error latch is already armed and the VM raises; "" is the never-consumed soft value */
    }
    PGresult *res = db_exec_from_arg(arg, "query");
    if (!res) return make_str("");           /* db_exec_from_arg raised before returning NULL. */
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        db_raise_stmt(res, "query");
        PQclear(res);
        return make_str("");  /* db_raise_stmt raised EK_IO before clearing the result */
    }
    if (PQntuples(res) == 0 || PQnfields(res) == 0) { PQclear(res); return make_str(""); }  /* an empty result is a successful query with no value to return */
    /* NULL is not "" — the two used to be the same value here, so a caller
     * could not tell "no value" from "empty value" for any column type. */
    if (PQgetisnull(res, 0, 0)) { PQclear(res); return make_null(); }

    unsigned int oid = (unsigned int)PQftype(res, 0);
    const char *text = PQgetvalue(res, 0, 0);
    if (!text) text = "";
    Value *result = NULL;
    switch (db_classify(oid)) {
        case DBT_BOOL:
            result = make_bool(text[0] == 't');   /* #1637 */
            break;
        case DBT_INT:
            /* PostgreSQL validates its int2/int4/int8/oid text and range before
             * sending it. Decode directly, including both int64 edges, rather
             * than rounding through strtod (N14, Q-DB253). */
            result = make_int((int64_t)strtoll(text, NULL, 10));
            break;
        case DBT_FLOAT:
            /* Preserve the existing DB boundary: non-finite float4/float8
             * columns are returned as text. R2.2 arithmetic does not change
             * this interface or the finite query-parameter policy. */
            if (text[0] == 'N' || text[0] == 'I' ||
                (text[0] == '-' && text[1] == 'I')) {
                result = make_str(text);
                break;
            }
            result = make_float(strtod(text, NULL));
            break;
        case DBT_STR:
            result = make_str(text);
            break;
    }
    PQclear(res);
    return result;
}

Value* builtin_db_execute(Value *arg) {
    if (reject_nul_args(arg, 0, INT_MAX, "db_execute")) return make_null();
    if (replay_blocks("db_execute", "database")) return make_null();
    /* Run a SQL command with optional params. Returns "ok"; raises on failure.
     * Usage: db_execute of "INSERT INTO ..." (no params)
     *    or: db_execute of ["INSERT INTO t (a) VALUES ($1)", param1] */
    if (!arg || (arg->type != VAL_STR && arg->type != VAL_LIST)) {
        rt_error(EK_TYPE, 0, "db_execute expects a string or [sql, params...] (got %s)",
                 arg ? val_type_name(arg->type) : "null");
        return make_str("error");
    }
    PGresult *res = db_exec_from_arg(arg, "execute");
    if (!res) return make_str("error");      /* db_exec_from_arg raised before returning NULL. */

    int ok = (PQresultStatus(res) == PGRES_COMMAND_OK || PQresultStatus(res) == PGRES_TUPLES_OK);
    if (!ok) db_raise_stmt(res, "execute");
    PQclear(res);
    return make_str(ok ? "ok" : "error");
}

Value* builtin_db_query_json(Value *arg) {
    if (reject_nul_args(arg, 0, INT_MAX, "db_query_json")) return make_null();
    if (replay_blocks("db_query_json", "database")) return make_null();
    /* Run SQL and return all rows as a JSON array of objects, each value
     * carrying its SQL type (#887).
     * Usage: db_query_json of "SELECT id, name FROM table"
     *    or: db_query_json of ["SELECT id, name FROM table WHERE id=$1", id]
     * Returns "[]" for a genuinely empty result; raises on failure (#888). */
    if (!arg || (arg->type != VAL_STR && arg->type != VAL_LIST)) {
        rt_error(EK_TYPE, 0, "db_query_json expects a string or [sql, params...] (got %s)",
                 arg ? val_type_name(arg->type) : "null");
        return make_str("[]");
    }
    PGresult *res = db_exec_from_arg(arg, "query");
    if (!res) return make_str("[]");         /* db_exec_from_arg raised before returning NULL. */
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        db_raise_stmt(res, "query");
        PQclear(res);
        return make_str("[]");
    }
    int nrows = PQntuples(res);
    int ncols = PQnfields(res);
    if (nrows == 0 || ncols == 0) { PQclear(res); return make_str("[]"); }

    strbuf sb;
    strbuf_init(&sb);
    strbuf_append_char(&sb, '[');
    for (int r = 0; r < nrows; r++) {
        if (r > 0) strbuf_append(&sb, ", ");
        strbuf_append_char(&sb, '{');
        for (int c = 0; c < ncols; c++) {
            if (c > 0) strbuf_append(&sb, ", ");
            eigs_json_escape_string(&sb, PQfname(res, c));
            strbuf_append(&sb, ": ");
            db_emit_json_value(&sb, (unsigned int)PQftype(res, c),
                               PQgetisnull(res, r, c), PQgetvalue(res, r, c));
        }
        strbuf_append_char(&sb, '}');
    }
    strbuf_append_char(&sb, ']');

    PQclear(res);
    Value *result = make_str(sb.data);
    strbuf_free(&sb);
    return result;
}

/* Only a private connection belongs to the state being destroyed. */
void ext_db_state_destroy(EigsState *st) {
    if (!st || !st->ext_db_conn) return;
    PQfinish((PGconn *)st->ext_db_conn);
    st->ext_db_conn = NULL;
}

void register_db_builtins(Env *env) {
    /* Expanded from ext_names.h — the shared name list the linter's E003
     * binding base also expands, so registration and name-resolution
     * cannot drift. Add a builtin there, not here. */
#define X(name, fn) env_set_local_owned(env, #name, make_builtin(fn));
    EIGS_DB_BUILTINS(X)
#undef X
}

#endif /* EIGENSCRIPT_EXT_DB */
