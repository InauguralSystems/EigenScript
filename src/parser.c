/*
 * EigenScript parser. Recursive-descent AST construction from
 * the token stream produced by the lexer.
 */

#include "eigenscript.h"

const char* tok_type_name(TokType t);


typedef struct { ASTNode *expr; int end, chain_depth; } Group;
typedef struct {
    Group *groups;
    int base, group_end, limit, arms;
    TokenList *tl;
    int pos;
} Parser;

/* A front end stopped at the heap cap (eigs_compile_exhausted) reads EOF
 * from here on, so a statement of any size unwinds through the ordinary
 * end-of-input paths before its next allocation. */
static Token* p_cur(Parser *p) {
    if (p->pos >= p->tl->count || eigs_compile_exhausted())
        return &p->tl->tokens[p->tl->count - 1];
    return &p->tl->tokens[p->pos];
}

static Token* p_peek(Parser *p, int offset) {
    int idx = p->pos + offset;
    if (idx >= p->tl->count || eigs_compile_exhausted())
        return &p->tl->tokens[p->tl->count - 1];
    return &p->tl->tokens[idx];
}

static Token* p_advance(Parser *p) {
    Token *t = p_cur(p);
    if (p->pos < p->tl->count) p->pos++;
    return t;
}

static int p_match(Parser *p, TokType type) {
    if (p_cur(p)->type == type) {
        p_advance(p);
        return 1;
    }
    return 0;
}

/* Require the statement to end HERE: a NEWLINE (consumed), or EOF/DEDENT
 * (left for the enclosing loop). Anything else is a parse error (#326) —
 * the old tolerant p_match(TOK_NEWLINE) let leftover tokens run as a
 * second statement on the same line: `x is 2 x is 3` set x to 3, and a
 * typo'd `throw "boom"` (missing `of`) silently dropped the raise.
 * Recovery skips to end of line so one bad line yields one diagnostic. */
/* #407 increment 2: one-line source excerpt + caret under the offending
 * column, printed after a column-carrying parse-error message when the
 * caller registered the unit's raw source. Additive — every existing
 * "Parse error line N[:C]: ..." line is byte-unchanged, so substring
 * assertions and tools that grep the message keep working. */
static __thread const char *g_parse_caret_src = NULL;

void parser_set_caret_source(const char *src) {
    g_parse_caret_src = src;
}

/* Shared with the runtime-error printer (#407 residual): identical excerpt
 * + caret format for parse-time and runtime diagnostics. */
void eigs_print_caret_src(FILE *out, const char *src, int line, int col) {
    const char *s = src;
    if (!out || !s || line < 1 || col < 0) return;
    for (int l = 1; l < line; l++) {
        s = strchr(s, '\n');
        if (!s) return;
        s++;
    }
    const char *e = strchr(s, '\n');
    size_t len = e ? EIGS_NARROW(size_t, e - s) : strlen(s);
    if (len > 200) len = 200;              /* pathological lines stay sane */
    if (EIGS_NARROW(size_t, col) > len) return;
    /* #1048: the excerpt is raw SOURCE, so a file that is not valid UTF-8
     * would put a malformed byte on stderr (and, for `--lint`, into output a
     * consumer decodes). Show each such byte as `?` — one byte in, one byte
     * out, so the caret below still lines up with the column the parser
     * reported. Well-formed characters, multi-byte ones included, pass
     * through untouched, so every excerpt of a valid source is unchanged. */
    char shown[201];
    {
        size_t o = 0, i = 0;
        while (i < len) {
            int step = eigs_utf8_step((const unsigned char *)s + i, len - i);
            if (step > 0) {
                memcpy(shown + o, s + i, EIGS_NARROW(size_t, step));
                o += EIGS_NARROW(size_t, step); i += EIGS_NARROW(size_t, step);
            } else {
                shown[o++] = '?';   /* invalid byte, or a sequence the line cuts */
                i++;
            }
        }
        shown[o] = '\0';
        len = o;
    }
    fprintf(out, "  %4d | %.*s\n", line, EIGS_NARROW(int, len), shown);
    /* Columns are byte offsets (#881), but terminal cells are not: emit one
     * space per UTF-8 character before the token.  Preserve whitespace bytes
     * themselves so tabs (and the less common source whitespace accepted by
     * the lexer) expand exactly as they do in the excerpt above.  Treat each
     * malformed byte as one displayed character, matching shown[]'s '?'.
     * Use a buffer, not fputc: the freestanding mini-libc has fprintf but no
     * fputc (the symbol gate rejects it). */
    char pad[201];
    size_t po = 0;
    for (size_t i = 0; i < EIGS_NARROW(size_t, col);) {
        unsigned char c = eigs_char_byte(s[i]);
        if (isspace(c)) {
            pad[po++] = eigs_byte_char(EIGS_NARROW(unsigned char, c));
            i++;
            continue;
        }
        int step = eigs_utf8_step((const unsigned char *)s + i,
                                  EIGS_NARROW(size_t, col) - i);
        pad[po++] = ' ';
        i += step > 0 ? EIGS_NARROW(size_t, step) : 1;
    }
    pad[po] = '\0';
    fprintf(out, "       | %s^\n", pad);
}

static void p_print_caret(int line, int col) {
    eigs_print_caret_src(eigs_diag_stream(), g_parse_caret_src, line, col);
}

/* #732: statement-entry snapshots, set by parse_statement_inner.
 * g_stmt_err_base lets p_end_statement tell "this statement already
 * reported" (suppress the cascade); g_stmt_start_pos lets it tell "the
 * whole statement was one bare identifier" (the `say x` / `def f(a):`
 * shapes). __thread like the lexer/JSON parser state — eval can run on
 * worker threads. */
static __thread int g_stmt_err_base  = 0;
static __thread int g_stmt_start_pos = -1;

/* Record a parse error located at token `t`. A synthesized f-string token
 * (#1244) reports its real column but does not displace a lexer error on
 * its line: see record_first_error in eigenscript.c. */
static void p_record_tok_error(const Token *t, const char *code, const char *msg) {
    if (t->synth) eigs_record_synth_error_code_at(t->line, t->col, t->len, code, msg);
    else eigs_record_first_error_code_at(t->line, t->col, t->len, code, msg);
}

static void p_end_statement(Parser *p) {
    if (p_match(p, TOK_NEWLINE)) return;
    TokType t = p_cur(p)->type;
    if (t == TOK_EOF || t == TOK_DEDENT) return;
    Token *tok = p_cur(p);
    /* #732: if this statement already reported a parse error, the leftover
     * tokens are that error's debris, not a second statement — resync
     * silently instead of stacking a spurious "unexpected X after
     * statement" on top (the `add2 of (1, 2)` shape: "expected ')', got
     * ','" was followed by exactly that). */
    if (g_parse_errors > g_stmt_err_base) {
        while (p_cur(p)->type != TOK_NEWLINE && p_cur(p)->type != TOK_EOF &&
               p_cur(p)->type != TOK_DEDENT)
            p_advance(p);
        p_match(p, TOK_NEWLINE);
        return;
    }
    /* #732: specialize the hint on what is actually in hand. The four most
     * likely model-generated mistakes (paren calls, `def`, bare-word
     * statements, unparenthesized lambda params) all land here, and the
     * blanket "one statement per line" named a rule none of them broke —
     * while docs/llms.txt taught the same misdiagnosis, so the reference
     * and the diagnostic wrongly confirmed each other. */
    Token *prev = (p->pos > 0) ? &p->tl->tokens[p->pos - 1] : NULL;
    const char *prev_name = (prev && prev->type == TOK_IDENT && prev->str_val)
                                ? prev->str_val : NULL;
    int lone_ident_stmt = prev_name && (p->pos == g_stmt_start_pos + 1);
    char hint[192];
    if (t == TOK_LPAREN && prev_name) {
        snprintf(hint, sizeof hint,
                 " — calls use 'of', not parentheses: write %.32s of x "
                 "(or %.32s of [a, b] for several arguments)",
                 prev_name, prev_name);
    } else if (t == TOK_ARROW) {
        snprintf(hint, sizeof hint,
                 " — lambda parameters need parentheses: (x) => ...");
    } else if (t == TOK_IDENT && lone_ident_stmt &&
               strcmp(prev_name, "def") == 0) {
        snprintf(hint, sizeof hint,
                 " — function definitions are written 'define %.32s(...) as:'",
                 tok->str_val ? tok->str_val : "name");
    } else if (t == TOK_IDENT && lone_ident_stmt) {
        snprintf(hint, sizeof hint,
                 " — '%.32s' is not a statement keyword; a call is written "
                 "'%.32s of %.32s', and check the name for typos",
                 prev_name, prev_name, tok->str_val ? tok->str_val : "x");
    } else {
        snprintf(hint, sizeof hint, " — one statement per line");
    }
    EIGS_DIAG("Parse error line %d:%d: unexpected %s after statement",
            tok->line, tok->col + 1, tok_type_name(tok->type));
    if (tok->str_val) EIGS_DIAG(" ('%s')", tok->str_val);
    EIGS_DIAG("%s\n", hint);
    {
        /* The recorded (--lint --json / LSP) message stays the stable
         * "unexpected X after statement" — the hint is display-layer. */
        char m[160];
        snprintf(m, sizeof(m), "unexpected %s after statement",
                 tok_type_name(tok->type));
        p_record_tok_error(tok, "E002", m);
    }
    p_print_caret(tok->line, tok->col);
    g_parse_errors++;
    while (p_cur(p)->type != TOK_NEWLINE && p_cur(p)->type != TOK_EOF &&
           p_cur(p)->type != TOK_DEDENT)
        p_advance(p);
    p_match(p, TOK_NEWLINE);
}

/* #1102: one reservation rule for every parser entry point. These word
 * tokens are never identifiers; only the observer-call and dot-key grammar
 * consume them successfully. Keep the diagnostic on the name token, including
 * multiline parameter lists and patterns. */
static int tok_is_report(TokType type) {
    return type == TOK_REPORT || type == TOK_REPORT_VALUE;
}

static int p_report_error(Token *t, int operand) {
    if (!tok_is_report(t->type)) return 0;
    char msg[192];
    snprintf(msg, sizeof(msg), "'%s' is a reserved observer form; %s",
        t->str_val, operand ? "requires a variable name operand"
                             : "use it with 'of variable', never as a binding");
    EIGS_DIAG("Parse error line %d:%d: %s [E005]\n",
            t->line, t->col + 1, msg);
    p_record_tok_error(t, "E005", msg);
    p_print_caret(t->line, t->col);
    g_parse_errors++;
    return 1;
}

/* #1908: dunder names are runtime-owned. Keep this spelling test in one
 * place; every source-token binder below calls it before constructing its
 * AST node. Reads and dot keys deliberately do not pass through here. */
static int is_reserved_dunder(const char *name) {
    size_t n = name ? strlen(name) : 0;
    return n >= 5 && name[0] == '_' && name[1] == '_' &&
           name[n - 2] == '_' && name[n - 1] == '_';
}

static int p_dunder_error(Token *t) {
    if (!t || !is_reserved_dunder(t->str_val)) return 0;
    char msg[256];
    snprintf(msg, sizeof(msg),
        "'%s' is reserved for the runtime (names of the form __name__ are "
        "hidden from state_at and --step); choose another name", t->str_val);
    EIGS_DIAG("Parse error line %d:%d: %s [E006]\n",
            t->line, t->col + 1, msg);
    p_record_tok_error(t, "E006", msg);
    p_print_caret(t->line, t->col);
    g_parse_errors++;
    return 1;
}

static void p_expect(Parser *p, TokType type) {
    if (p->limit) return;
    if (p_cur(p)->type != type) {
        if (p_report_error(p_cur(p), 0)) {
            p_advance(p);
            return;
        }
        EIGS_DIAG("Parse error line %d:%d: expected %s, got %s",
                p_cur(p)->line, p_cur(p)->col + 1, tok_type_name(type), tok_type_name(p_cur(p)->type));
        if (p_cur(p)->str_val) EIGS_DIAG(" ('%s')", p_cur(p)->str_val);
        EIGS_DIAG("\n");
        {
            char m[160];
            snprintf(m, sizeof(m), "expected %s, got %s",
                     tok_type_name(type), tok_type_name(p_cur(p)->type));
            p_record_tok_error(p_cur(p), "E002", m);
        }
        p_print_caret(p_cur(p)->line, p_cur(p)->col);
        g_parse_errors++;
    }
    p_advance(p);
}

/* Soft keywords usable as ordinary identifiers in a binding position (params,
 * loop vars, catch names, `local`): TOK_IDENT plus prev/at and the six
 * interrogatives. An explicit binding context disambiguates them from their
 * special forms (`prev of`, `... at e`, `what is e`). See docs/reference/SPEC.md#formal-grammar. */
static int tok_is_ident_like(TokType type) {
    return type == TOK_IDENT || type == TOK_PREV || type == TOK_AT ||
           (type >= TOK_WHAT && type <= TOK_HOW);
}

/* Targets for a bare `X is ...` assignment specifically: identifier-like minus
 * the question words, because `what is e` is the interrogative form. prev/at
 * have no `is` special form, so they qualify. Compound assignment (`X += ...`)
 * is never interrogative and uses the full tok_is_ident_like set instead. */
static int tok_is_assign_name(TokType type) {
    return type == TOK_IDENT || type == TOK_PREV || type == TOK_AT;
}

/* Consume an identifier-like token in a binding position; on a non-matching
 * token, raise the same "expected identifier" diagnostic p_expect does. The
 * current token (the name) is returned for callers that captured it. */
static void p_expect_ident_like(Parser *p) {
    if (!tok_is_ident_like(p_cur(p)->type)) {
        p_expect(p, TOK_IDENT);   /* raises + advances */
        return;
    }
    p_advance(p);
}

/* Dot keys: after `.` nothing but a field name can appear, so the position is
 * unambiguous and ANY word may serve as a key — TOK_IDENT plus every word
 * keyword (the contiguous TOK_IS..TOK_LOCAL run; all are lexed through the
 * identifier path, so str_val always carries the source word). Keys like
 * "loop"/"in"/"when" are creatable via literals, dict_set, and json_decode;
 * rejecting them here made those fields reachable only by bracket (#542). */
static int tok_is_dot_key(TokType type) {
    return type == TOK_IDENT || (type >= TOK_IS && type <= TOK_LOCAL);
}

static void p_expect_dot_key(Parser *p) {
    if (!tok_is_dot_key(p_cur(p)->type)) {
        p_expect(p, TOK_IDENT);   /* raises + advances */
        return;
    }
    p_advance(p);
}

/* #3328: remember the first repeated name in this signature. Wait until
 * the closing paren so missing commas and parameter limits take priority. */
static void p_add_param(Parser *p, char **params, int slot, const Token **duplicate) {
    const Token *t = p_advance(p);
    params[slot] = xstrdup(t->str_val);
    for (int i = 0; i < slot && !*duplicate; i++)
        if (strcmp(params[i], params[slot]) == 0) *duplicate = t;
}

static void p_duplicate_param_error(const Token *t, int sig_err_base) {
    if (!t || g_parse_errors != sig_err_base) return;
    char msg[sizeof(g_first_error_msg)];
    snprintf(msg, sizeof(msg), "duplicate parameter '%s'", t->str_val);
    EIGS_DIAG("Parse error line %d:%d: duplicate parameter '%s'\n",
              t->line, t->col + 1, t->str_val);
    p_record_tok_error(t, "E002", msg);
    p_print_caret(t->line, t->col);
    g_parse_errors++;
}

/* #1254: parameters are `param { ',' param }` (docs/reference/SPEC.md#formal-grammar). After a
 * parameter (and its default), consume the comma; if the next token would
 * start another parameter with no comma between, report it here. Each
 * malformed signature reports ONCE: `sig_err_base` is g_parse_errors at the
 * signature's start, and nothing is reported once it has moved. A reserved
 * observer form in that position is left to the loop's own E005 (the stable
 * diagnostic for `define f(a report)`), and any other token is left for the
 * caller's closing-paren expectation. */
static void p_param_separator(Parser *p, const char *prev, int sig_err_base) {
    if (p_cur(p)->type == TOK_COMMA) { p_advance(p); return; }
    Token *nt = p_cur(p);
    if (!tok_is_ident_like(nt->type)) return;
    if (g_parse_errors != sig_err_base) return;
    char m[192];
    snprintf(m, sizeof(m), "expected ',' between parameters '%s' and '%s'",
             prev ? prev : "", nt->str_val ? nt->str_val : "");
    EIGS_DIAG("Parse error line %d:%d: %s\n", nt->line, nt->col + 1, m);
    eigs_record_first_error_at(nt->line, nt->col, nt->len, m);
    p_print_caret(nt->line, nt->col);
    g_parse_errors++;
}

static void p_skip_newlines(Parser *p) {
    while (p_cur(p)->type == TOK_NEWLINE) p_advance(p);
}

ASTNode* make_node_col(ASTType type, int line, int col) {
    ASTNode *n = xcalloc(1, sizeof(ASTNode));
    n->type = type;
    n->line = line;
    n->col = col;
    return n;
}

/* A node's line is the line of its OWN first token, never p_cur(p) after the
 * node's tokens were consumed: that is the NEXT token, which sits on a later
 * line after a multi-line string or a bracket continuation, and the compiler
 * stamps OP_LINE from node->line, so the statement would be filed (history,
 * `at`, tape) under the wrong line (#1251 round 2). */
ASTNode* make_node(ASTType type, int line) {
    return make_node_col(type, line, 0);
}

static void set_name_hash(ASTNode *node, const char *name) {
    if (node)
        node->name_hash = env_name_hash(name ? name : "");
}

/* Recursively free an AST tree. */
void free_ast(ASTNode *node) {
next_node:
    if (!node) return;
    switch (node->type) {
        case AST_STR:
            if (node->data.str) free(node->data.str);
            break;
        case AST_IDENT:
            if (node->data.ident.name) free(node->data.ident.name);
            break;
        case AST_BINOP:
            free_ast(node->data.binop.left);
            free_ast(node->data.binop.right);
            break;
        case AST_UNARY:
            free_ast(node->data.unary.operand);
            break;
        case AST_ASSIGN:
            if (node->data.assign.name) free(node->data.assign.name);
            free_ast(node->data.assign.expr);
            break;
        case AST_RELATION:
            free_ast(node->data.relation.left);
            free_ast(node->data.relation.right);
            break;
        case AST_IF:
            free_ast(node->data.cond.cond);
            for (int i = 0; i < node->data.cond.if_count; i++) free_ast(node->data.cond.if_body[i]);
            if (node->data.cond.if_body) free(node->data.cond.if_body);
            if (node->data.cond.else_count == 1) {
                ASTNode *next = node->data.cond.else_body[0];
                free(node->data.cond.else_body);
                free(node);
                node = next;
                goto next_node;
            }
            for (int i = 0; i < node->data.cond.else_count; i++) free_ast(node->data.cond.else_body[i]);
            if (node->data.cond.else_body) free(node->data.cond.else_body);
            break;
        case AST_LOOP:
            free_ast(node->data.loop.cond);
            for (int i = 0; i < node->data.loop.body_count; i++) free_ast(node->data.loop.body[i]);
            if (node->data.loop.body) free(node->data.loop.body);
            break;
        case AST_FUNC:
            if (node->data.func.name) free(node->data.func.name);
            for (int i = 0; i < node->data.func.param_count; i++)
                free(node->data.func.params[i]);
            free(node->data.func.params);
            free(node->data.func.param_lines);
            free(node->data.func.param_cols);
            if (node->data.func.param_defaults) {
                for (int i = 0; i < node->data.func.param_count; i++)
                    if (node->data.func.param_defaults[i])
                        free_ast(node->data.func.param_defaults[i]);
                free(node->data.func.param_defaults);
            }
            for (int i = 0; i < node->data.func.body_count; i++) free_ast(node->data.func.body[i]);
            if (node->data.func.body) free(node->data.func.body);
            break;
        case AST_RETURN:
            free_ast(node->data.ret.expr);
            break;
        case AST_TRY:
            for (int i = 0; i < node->data.trycatch.try_count; i++) free_ast(node->data.trycatch.try_body[i]);
            free(node->data.trycatch.try_body);
            for (int i = 0; i < node->data.trycatch.catch_count; i++) free_ast(node->data.trycatch.catch_body[i]);
            free(node->data.trycatch.catch_body);
            free(node->data.trycatch.err_name);
            break;
        case AST_LAMBDA:
            for (int i = 0; i < node->data.lambda.param_count; i++)
                free(node->data.lambda.params[i]);
            free(node->data.lambda.params);
            free_ast(node->data.lambda.body);
            break;
        case AST_MATCH:
            free_ast(node->data.match.expr);
            for (int i = 0; i < node->data.match.case_count; i++) {
                if (node->data.match.patterns[i]) free_ast(node->data.match.patterns[i]);
                for (int j = 0; j < node->data.match.body_counts[i]; j++)
                    free_ast(node->data.match.bodies[i][j]);
                free(node->data.match.bodies[i]);
            }
            free(node->data.match.patterns);
            free(node->data.match.bodies);
            free(node->data.match.body_counts);
            break;
        case AST_DICT:
            for (int i = 0; i < node->data.dict.count; i++) {
                free_ast(node->data.dict.keys[i]);
                free_ast(node->data.dict.vals[i]);
            }
            free(node->data.dict.keys);
            free(node->data.dict.vals);
            break;
        case AST_DOT:
            free_ast(node->data.dot.target);
            free(node->data.dot.key);
            break;
        case AST_DOT_ASSIGN:
            free_ast(node->data.dot_assign.target);
            free(node->data.dot_assign.key);
            free_ast(node->data.dot_assign.expr);
            break;
        case AST_BLOCK:
        case AST_UNOBSERVED:
            for (int i = 0; i < node->data.block.count; i++) free_ast(node->data.block.stmts[i]);
            if (node->data.block.stmts) free(node->data.block.stmts);
            break;
        case AST_LIST:
            for (int i = 0; i < node->data.list.count; i++) free_ast(node->data.list.elems[i]);
            if (node->data.list.elems) free(node->data.list.elems);
            break;
        case AST_INDEX:
            free_ast(node->data.index.target);
            free_ast(node->data.index.index);
            break;
        case AST_INDEX_ASSIGN:
            free_ast(node->data.index_assign.target);
            free_ast(node->data.index_assign.index);
            free_ast(node->data.index_assign.expr);
            break;
        case AST_LIST_PATTERN_ASSIGN:
            for (int i = 0; i < node->data.list_pattern_assign.name_count; i++)
                free(node->data.list_pattern_assign.names[i]);
            free(node->data.list_pattern_assign.names);
            free(node->data.list_pattern_assign.name_hashes);
            free_ast(node->data.list_pattern_assign.expr);
            break;
        case AST_SLICE:
            free_ast(node->data.slice.target);
            free_ast(node->data.slice.start);
            free_ast(node->data.slice.end);
            break;
        case AST_LISTCOMP:
            free_ast(node->data.listcomp.expr);
            if (node->data.listcomp.var) free(node->data.listcomp.var);
            free_ast(node->data.listcomp.iter);
            free_ast(node->data.listcomp.filter);
            break;
        case AST_FOR:
            if (node->data.forloop.var) free(node->data.forloop.var);
            free_ast(node->data.forloop.iter);
            for (int i = 0; i < node->data.forloop.body_count; i++) free_ast(node->data.forloop.body[i]);
            if (node->data.forloop.body) free(node->data.forloop.body);
            break;
        case AST_PROGRAM:
            for (int i = 0; i < node->data.program.count; i++) free_ast(node->data.program.stmts[i]);
            if (node->data.program.stmts) free(node->data.program.stmts);
            break;
        case AST_INTERROGATE:
            free_ast(node->data.interrogate.expr);
            free_ast(node->data.interrogate.at_expr);
            free_ast(node->data.interrogate.when_expr);
            break;
        case AST_IMPORT:
            free(node->data.import.module_name);
            break;
        /* No owned memory. Enumerated rather than covered by a `default:` so
         * that -Werror=switch (Makefile CFLAGS) makes a new ASTType a build
         * error here instead of a silently leaked child. */
        case AST_NUM:
        case AST_NULL:
        case AST_BOOL:
        case AST_PREDICATE:
        case AST_BREAK:
        case AST_CONTINUE:
            break;
    }
    free(node);
}

static int is_compound_assign(TokType t) {
    return (t >= TOK_PLUS_EQ && t <= TOK_SHR_EQ) || t == TOK_SLASH_SLASH_EQ;
}

static void compound_to_op(TokType t, char op[4]) {
    memset(op, 0, 4);
    switch (t) {
        case TOK_PLUS_EQ:    op[0] = '+'; break;
        case TOK_MINUS_EQ:   op[0] = '-'; break;
        case TOK_STAR_EQ:    op[0] = '*'; break;
        case TOK_SLASH_EQ:   op[0] = '/'; break;
        case TOK_SLASH_SLASH_EQ: op[0] = '/'; op[1] = '/'; break;
        case TOK_PERCENT_EQ: op[0] = '%'; break;
        case TOK_AMP_EQ:     op[0] = '&'; break;
        case TOK_BITOR_EQ:   op[0] = '|'; break;
        case TOK_CARET_EQ:   op[0] = '^'; break;
        case TOK_SHL_EQ:     op[0] = '<'; op[1] = '<'; break;
        case TOK_SHR_EQ:     op[0] = '>'; op[1] = '>'; break;
        default: break;
    }
}

static ASTNode* parse_expression(Parser *p);
static ASTNode* parse_unary(Parser *p);   /* #634: parse_primary's `prev of` operand */
static ASTNode* parse_statement(Parser *p);
static int chain_too_deep(Parser *p);

/* Recursion-depth guard for the recursive-descent parser. Nested expressions
 * (parens, lists, dicts, call args) and nested blocks each add a C-recursion
 * level; without a bound, deeply nested source — e.g. via `eval` of untrusted
 * input — would exhaust the C stack and crash. 256 levels is far beyond any
 * human-written program. */
#define PARSE_MAX_DEPTH 256
/* g_parse_depth now lives on EigsThread (Phase 8); the identifier is a
 * bridge macro from eigenscript.h. */

static ASTNode** parse_block(Parser *p, int *count) {
    /* The statement vector grows independently of nesting depth. */
    int cap = 16;
    ASTNode **stmts = xmalloc_array(cap, sizeof(ASTNode*));
    *count = 0;

    /* Nested blocks recurse (parse_block -> parse_statement -> parse_block);
     * bound the depth to keep deeply nested source from exhausting the C
     * stack. Shares the counter with parse_expression. */
    if (g_parse_depth >= PARSE_MAX_DEPTH) {
        EIGS_DIAG("Parse error line %d: block nesting too deep\n",
                p_cur(p)->line);
        p_record_tok_error(p_cur(p), "E002", "block nesting too deep");
        g_parse_errors++;
        return stmts;
    }
    g_parse_depth++;

    p_expect(p, TOK_INDENT);
    p_skip_newlines(p);

    while (p_cur(p)->type != TOK_DEDENT && p_cur(p)->type != TOK_EOF) {
        p_skip_newlines(p);
        if (p_cur(p)->type == TOK_DEDENT || p_cur(p)->type == TOK_EOF) break;
        int before = p->pos;
        ASTNode *stmt = parse_statement(p);
        if (stmt) {
            if (*count == cap) {
                cap *= 2;
                stmts = xrealloc_array(stmts, cap, sizeof(ASTNode*));
            }
            stmts[(*count)++] = stmt;
        }
        if (p->pos == before) {
            EIGS_DIAG("Parse error line %d: unexpected %s, cannot parse statement",
                    p_cur(p)->line, tok_type_name(p_cur(p)->type));
            if (p_cur(p)->str_val) EIGS_DIAG(" ('%s')", p_cur(p)->str_val);
            EIGS_DIAG("\n");
            {
                char m[160];
                snprintf(m, sizeof(m), "unexpected %s, cannot parse statement",
                         tok_type_name(p_cur(p)->type));
                eigs_record_first_error(p_cur(p)->line, m);
            }
            g_parse_errors++;
            p_advance(p);
        }
    }

    if (p_cur(p)->type == TOK_DEDENT) p_advance(p);

    g_parse_depth--;
    return stmts;
}

/* Consume a single `[ ... ]` postfix and return either AST_INDEX or
 * AST_SLICE wrapping `target`. Caller has already confirmed the current
 * token is TOK_LBRACKET. Slice forms: [:], [:end], [start:], [start:end].
 * The bare [expr] form remains AST_INDEX. */
static ASTNode* parse_subscript_suffix(Parser *p, ASTNode *target) {
    int line = p_cur(p)->line;
    int col  = p_cur(p)->col;   /* the '[' — runtime caret anchor (#407) */
    p_advance(p); /* skip '[' */

    ASTNode *start = NULL, *end = NULL;
    int is_slice = 0;

    if (p_cur(p)->type == TOK_COLON) {
        is_slice = 1;
        p_advance(p); /* skip ':' */
        if (p_cur(p)->type != TOK_RBRACKET) end = parse_expression(p);
    } else {
        start = parse_expression(p);
        if (p_cur(p)->type == TOK_COLON) {
            is_slice = 1;
            p_advance(p);
            if (p_cur(p)->type != TOK_RBRACKET) end = parse_expression(p);
        }
    }
    p_expect(p, TOK_RBRACKET);

    if (is_slice) {
        ASTNode *n = make_node_col(AST_SLICE, line, col);
        n->data.slice.target = target;
        n->data.slice.start  = start;
        n->data.slice.end    = end;
        return n;
    }
    ASTNode *n = make_node_col(AST_INDEX, line, col);
    n->data.index.target = target;
    n->data.index.index  = start;
    return n;
}

/* Shared postfix chain: `[idx]` / `[a:b]` / `.key`, applied after a primary.
 * Used by the IDENT branch and the soft-keyword identifier fallbacks
 * (prev/at/question words) — the fallbacks used to return a bare IDENT with
 * no postfix, so `prev[0]` was a parse error while `prev + 1` worked (#328).
 * (The dict/paren branches keep their own inline copies: they attribute
 * AST_DOT lines slightly differently and aren't part of this fix.) */
static ASTNode* parse_postfix_chain(Parser *p, ASTNode *n) {
    while (p_cur(p)->type == TOK_LBRACKET || p_cur(p)->type == TOK_DOT) {
        if (chain_too_deep(p)) break;
        if (p_cur(p)->type == TOK_DOT) {
            p_advance(p);
            Token *key_tok = p_cur(p);
            p_expect_dot_key(p);
            ASTNode *dot = make_node_col(AST_DOT, key_tok->line, key_tok->col);
            dot->data.dot.target = n;
            dot->data.dot.key = xstrdup(key_tok->str_val);
            set_name_hash(dot, dot->data.dot.key);
            n = dot;
        } else {
            n = parse_subscript_suffix(p, n);
    }
    }
    return n;
}

/* Literal children are siblings, not an operator chain. Parse each from the
 * same entry depth and retain the largest child charge, rather than adding
 * all their charges together. The caller restores that maximum before any
 * enclosing postfix/operator extends the AST: discarding it would let a deep
 * child hide its chain depth inside a list or dict. */
static ASTNode* parse_sibling_expression(Parser *p, int *max_depth) {
    int saved_depth = g_parse_depth;
    ASTNode *n = parse_expression(p);
    if (g_parse_depth > *max_depth) *max_depth = g_parse_depth;
    g_parse_depth = saved_depth;
    return n;
}

/* Resolve deeply grouped expressions from the inside out. A cached child
 * contributes a primary to its parent without retaining the precedence
 * parser's C frames. Lambda parameter lists are not expressions. */
static ASTNode *parse_group(Parser *p) {
    int start = p->pos;
    if (p->groups) {
        if (start > p->group_end || start < p->base) return parse_expression(p);
        Group *g = &p->groups[start - p->base];
        if (g->expr) {
            ASTNode *expr = g->expr;
            g->expr = NULL;
            /* Parentheses need no AST node. Operators inside them still
             * consume the same tree-depth budget as ungrouped chains. */
            g_parse_depth += g->chain_depth;
            p->pos = g->end;
            return expr;
        }
        return parse_expression(p);
    }
    int depth = 1, peak = 1, end = start;
    for (; end < p->tl->count; end++) {
        TokType type = p->tl->tokens[end].type;
        if (type == TOK_LPAREN && ++depth > peak) peak = depth;
        if (type == TOK_RPAREN && --depth == 0) break;
        if (type == TOK_EOF || type == TOK_NEWLINE) break;
        if (peak > 200) {
            Token *bad = &p->tl->tokens[end];
            EIGS_DIAG("Parse error line %d: expression nesting too deep\n", bad->line);
            p_record_tok_error(bad, "E002", "expression nesting too deep");
            g_parse_errors++;
            p->limit = 1;
            p->pos = p->tl->count - 1;
            return make_node(AST_NULL, bad->line);
        }
    }
    if (peak < 8 || depth) return parse_expression(p);
    /* One table for the whole span: check it against the heap cap first,
     * like the lexer's token array. A stop makes the cursor read EOF. */
    if (eigs_heap_compile_stop(EIGS_NARROW(size_t, end - start + 1) * sizeof(Group)))
        return parse_expression(p);
    p->base = start;
    p->group_end = end;
    p->groups = xcalloc(EIGS_NARROW(size_t, end - start + 1), sizeof(Group));
    int *opens = xmalloc_array(peak, sizeof(int));
    int before = g_parse_errors;
    for (int i = start; i < end && g_parse_errors == before; i++) {
        TokType type = p->tl->tokens[i].type;
        if (type == TOK_LPAREN) opens[depth++] = i + 1;
        if (type != TOK_RPAREN) continue;
        int child = opens[--depth];
        if (p->tl->tokens[i+1].type == TOK_ARROW) continue;
        p->pos = child;
        int saved = g_parse_depth;
        ASTNode *expr = parse_expression(p);
        int chain_depth = g_parse_depth - saved;
        g_parse_depth = saved;
        if (p->pos != i) {
            free_ast(expr);
            break;
        }
        p->groups[child - start] = (Group){expr, i, chain_depth};
    }
    free(opens);
    p->pos = p->limit ? p->tl->count - 1 : start;
    ASTNode *result = p->limit ? make_node(AST_NULL, p_cur(p)->line) : parse_expression(p);
    for (int i = 0; i <= end - start; i++) free_ast(p->groups[i].expr);
    free(p->groups);
    p->groups = NULL;
    return result;
}

static ASTNode* parse_primary(Parser *p) {
    Token *t = p_cur(p);

    if (t->type >= TOK_WHAT && t->type <= TOK_HOW) {
        int kind = t->type - TOK_WHAT;
        p_advance(p);
        if (p_cur(p)->type == TOK_IS) {
            p_advance(p);
            ASTNode *expr = parse_expression(p);
            ASTNode *at_expr = NULL, *when_expr = NULL;
            if (p_cur(p)->type == TOK_AT) {
                p_advance(p);
                at_expr = parse_expression(p);
            } else if (p_cur(p)->type == TOK_WHEN) {
                /* #868: `<kw> is x when <N>` — the Nth recorded assignment.
                 * Unambiguous against the nested-interrogative reading
                 * (`what is (when is y)`): that one is reached through
                 * parse_expression above and consumes TOK_WHEN before we get
                 * here, so arriving with TOK_WHEN current means the operand
                 * is already complete and this `when` is a qualifier. */
                p_advance(p);
                when_expr = parse_expression(p);
            }
            ASTNode *n = make_node(AST_INTERROGATE, t->line);
            n->data.interrogate.kind = kind;
            n->data.interrogate.expr = expr;
            n->data.interrogate.at_expr = at_expr;
            n->data.interrogate.when_expr = when_expr;
            return n;
        }
        ASTNode *n = make_node_col(AST_IDENT, t->line, t->col);
        n->data.ident.name = xstrdup(t->str_val);
        set_name_hash(n, n->data.ident.name);
        return parse_postfix_chain(p, n);
    }

    /* `prev of x` — the value bound to x just before its most recent
     * assignment. Always uses the named form: prev requires a binding
     * to look back through, so only IDENT operands are meaningful.
     * Optional `at <expr>` suffix queries past-line state. */
    if (t->type == TOK_PREV) {
        p_advance(p);
        if (p_cur(p)->type == TOK_OF) {
            p_advance(p);
            /* #634: unary-or-tighter, like every other `of` (parse_unary at
             * the OF handler) — so `prev of x + 1` is `(prev of x) + 1`, not
             * `prev of (x + 1)` (which silently returned null). The `at`
             * suffix below still takes a full expression. */
            ASTNode *expr = parse_unary(p);
            /* #634: prev looks back through a variable's assignment history, so
             * the operand must be a bare name. A literal, index, dot, or
             * parenthesised expression has no trajectory — it used to return
             * null silently (the parser's own "only IDENT operands are
             * meaningful" comment). Raise instead of tolerating it. */
            if (expr && expr->type != AST_IDENT) {
                EIGS_DIAG(
                    "Parse error line %d: 'prev of' requires a variable name\n",
                    t->line);
                eigs_record_first_error(t->line,
                    "'prev of' requires a variable name");
                g_parse_errors++;
            }
            ASTNode *at_expr = NULL, *when_expr = NULL;
            if (p_cur(p)->type == TOK_AT) {
                p_advance(p);
                at_expr = parse_expression(p);
            } else if (p_cur(p)->type == TOK_WHEN) {
                p_advance(p);                        /* #868 — see parse_primary */
                when_expr = parse_expression(p);
            }
            ASTNode *n = make_node(AST_INTERROGATE, t->line);
            n->data.interrogate.kind = 6;
            n->data.interrogate.expr = expr;
            n->data.interrogate.at_expr = at_expr;
            n->data.interrogate.when_expr = when_expr;
            return n;
        }
        ASTNode *n = make_node_col(AST_IDENT, t->line, t->col);
        n->data.ident.name = xstrdup(t->str_val);
        set_name_hash(n, n->data.ident.name);
        return parse_postfix_chain(p, n);
    }

    /* Bare `at` outside an interrogative falls back to IDENT, like
     * the question-word soft-keyword path. */
    if (t->type == TOK_AT) {
        p_advance(p);
        ASTNode *n = make_node_col(AST_IDENT, t->line, t->col);
        n->data.ident.name = xstrdup(t->str_val);
        set_name_hash(n, n->data.ident.name);
        return parse_postfix_chain(p, n);
    }

    if (t->type >= TOK_CONVERGED && t->type <= TOK_CHAOTIC) {
        int kind = t->type - TOK_CONVERGED;
        p_advance(p);
        ASTNode *n = make_node(AST_PREDICATE, t->line);
        n->data.predicate.kind = kind;
        return n;
    }

    if (t->type == TOK_NUM) {
        p_advance(p);
        ASTNode *n = make_node(AST_NUM, t->line);
        n->data.number = t->number;
        while (p_cur(p)->type == TOK_LBRACKET) {
            if (chain_too_deep(p)) break;
            n = parse_subscript_suffix(p, n);
        }
        return n;
    }

    if (t->type == TOK_STR) {
        p_advance(p);
        ASTNode *n = make_node(AST_STR, t->line);
        /* #3145: a refused copy leaves an empty literal in a rejected unit. */
        int refused = eigs_front_end_copy_refused(t->str_len + 1);
        n->str_len = refused ? 0 : t->str_len;
        n->data.str = xmalloc(n->str_len + 1);
        memcpy(n->data.str, refused ? "" : t->str_val, n->str_len + 1);
        while (p_cur(p)->type == TOK_LBRACKET) {
            if (chain_too_deep(p)) break;
            n = parse_subscript_suffix(p, n);
        }
        return n;
    }

    if (t->type == TOK_NULL) {
        p_advance(p);
        return make_node(AST_NULL, t->line);
    }

    if (t->type == TOK_TRUE || t->type == TOK_FALSE) {   /* #1637 */
        p_advance(p);
        ASTNode *b = make_node(AST_BOOL, t->line);
        b->data.boolean = (t->type == TOK_TRUE);
        return b;
    }

    if (tok_is_report(t->type)) {
        p_advance(p);
        if (p_cur(p)->type != TOK_OF) p_report_error(t, 0);
        ASTNode *n = make_node_col(AST_IDENT, t->line, t->col);
        n->data.ident.name = xstrdup(t->str_val);
        set_name_hash(n, n->data.ident.name);
        return n;
    }

    if (t->type == TOK_IDENT) {
        p_advance(p);
        ASTNode *n = make_node_col(AST_IDENT, t->line, t->col);
        n->data.ident.name = xstrdup(t->str_val);
        set_name_hash(n, n->data.ident.name);
        return parse_postfix_chain(p, n);
    }

    if (t->type == TOK_LPAREN) {
        /* Check if this is a lambda: (params) => expr */
        int saved = p->pos;
        int is_lambda = 0;
        p_advance(p); /* skip ( */
        /* Scan forward: if we see IDENT [, IDENT]* ) => then it's a lambda */
        if (tok_is_ident_like(p_cur(p)->type) || tok_is_report(p_cur(p)->type) || p_cur(p)->type == TOK_RPAREN) {
            int scan = p->pos;
            while (scan < p->tl->count &&
                   (tok_is_ident_like(p->tl->tokens[scan].type) || tok_is_report(p->tl->tokens[scan].type) || p->tl->tokens[scan].type == TOK_COMMA))
                scan++;
            if (scan + 1 < p->tl->count &&
                p->tl->tokens[scan].type == TOK_RPAREN && p->tl->tokens[scan+1].type == TOK_ARROW)
                is_lambda = 1;
        }
        p->pos = saved;

        if (is_lambda) {
            p_advance(p); /* skip ( */
            char **params = xmalloc_array(MAX_PARAMS, sizeof(char*));
            int param_count = 0;
            int lambda_cap_reported = 0;
            int sig_err_base = g_parse_errors;
            const Token *duplicate = NULL;
            while (tok_is_ident_like(p_cur(p)->type) || tok_is_report(p_cur(p)->type)) {
                p_report_error(p_cur(p), 0);
                p_dunder_error(p_cur(p));
                if (param_count >= MAX_PARAMS) {
                    /* #354: one loud diagnostic, then drain (see match). */
                    if (!lambda_cap_reported) {
                        char msg[96];
                        snprintf(msg, sizeof(msg), "lambda exceeds %d parameters", MAX_PARAMS);
                        EIGS_DIAG("Parse error line %d: lambda exceeds %d parameters\n",
                                p_cur(p)->line, MAX_PARAMS);
                        p_record_tok_error(p_cur(p), "E002", msg);
                        g_parse_errors++;
                        lambda_cap_reported = 1;
                    }
                    p_advance(p);
                    if (p_cur(p)->type == TOK_COMMA) p_advance(p);
                    continue;
                }
                p_add_param(p, params, param_count++, &duplicate);
                p_param_separator(p, params[param_count - 1], sig_err_base);
            }
            if (param_count == 0) {
                params[0] = xstrdup("n");
                param_count = 1;
            }
            p_expect(p, TOK_RPAREN);
            p_duplicate_param_error(duplicate, sig_err_base);
            p_expect(p, TOK_ARROW); /* => */
            ASTNode *body = parse_expression(p);
            ASTNode *n = make_node(AST_LAMBDA, t->line);
            n->data.lambda.params = params;
            n->data.lambda.param_count = param_count;
            n->data.lambda.body = body;
            return n;
        }

        /* Regular grouping */
        p_advance(p);
        ASTNode *expr = parse_group(p);
        p_expect(p, TOK_RPAREN);
        /* #355: parens make any expression — including a literal list —
         * a single call argument; the compiler's spread check honors it. */
        if (expr) expr->parenthesized = 1;
        while (p_cur(p)->type == TOK_LBRACKET || p_cur(p)->type == TOK_DOT) {
            if (chain_too_deep(p)) break;
            if (p_cur(p)->type == TOK_DOT) {
                p_advance(p);
                Token *key_tok = p_cur(p);
                p_expect_dot_key(p);
                ASTNode *dot = make_node_col(AST_DOT, key_tok->line, key_tok->col);
                dot->data.dot.target = expr;
                dot->data.dot.key = xstrdup(key_tok->str_val);
                set_name_hash(dot, dot->data.dot.key);
                expr = dot;
            } else {
                expr = parse_subscript_suffix(p, expr);
            }
        }
        return expr;
    }

    if (t->type == TOK_LBRACKET) {
        p_advance(p);
        if (p_cur(p)->type == TOK_RBRACKET) {
            p_advance(p);
            ASTNode *n = make_node(AST_LIST, t->line);
            n->data.list.elems = NULL;
            n->data.list.count = 0;
            return n;
        }

        int max_depth = g_parse_depth;
        ASTNode *first = parse_sibling_expression(p, &max_depth);

        if (p_cur(p)->type == TOK_FOR) {
            p_advance(p);
            Token *var_tok = p_cur(p);
            p_dunder_error(var_tok);
            p_expect_ident_like(p);
            p_expect(p, TOK_IN);
            ASTNode *iter = parse_sibling_expression(p, &max_depth);
            ASTNode *filter = NULL;
            if (p_cur(p)->type == TOK_IF) {
                p_advance(p);
                filter = parse_sibling_expression(p, &max_depth);
            }
            p_expect(p, TOK_RBRACKET);
            ASTNode *n = make_node(AST_LISTCOMP, t->line);
            n->data.listcomp.expr = first;
            n->data.listcomp.var = xstrdup(var_tok->str_val);
            set_name_hash(n, n->data.listcomp.var);
            n->data.listcomp.iter = iter;
            n->data.listcomp.filter = filter;
            g_parse_depth = max_depth;
            return n;
        }

        int capacity = 8;
        ASTNode **elems = xmalloc_array(capacity, sizeof(ASTNode*));
        int count = 0;
        elems[count++] = first;
        while (p_cur(p)->type == TOK_COMMA) {
            p_advance(p);
            if (p_cur(p)->type == TOK_RBRACKET) break;
            if (count >= MAX_LIST) {
                char msg[96];
                snprintf(msg, sizeof(msg), "list literal exceeds %d elements", MAX_LIST);
                EIGS_DIAG("Parse error line %d: list literal exceeds %d elements\n", p_cur(p)->line, MAX_LIST);
                p_record_tok_error(p_cur(p), "E002", msg);
                g_parse_errors++;
                p->limit = 1;
                p->pos = p->tl->count - 1;
                break;
            }
            if (count == capacity) {
                capacity *= 2;
                elems = xrealloc_array(elems, capacity, sizeof(ASTNode*));
            }
            elems[count++] = parse_sibling_expression(p, &max_depth);
        }
        p_expect(p, TOK_RBRACKET);

        ASTNode *n = make_node(AST_LIST, t->line);
        n->data.list.elems = elems;
        n->data.list.count = count;

        g_parse_depth = max_depth;
        while (p_cur(p)->type == TOK_LBRACKET) {
            if (chain_too_deep(p)) break;
            n = parse_subscript_suffix(p, n);
        }
        return n;
    }

    /* Dict literal: {"key": value, ...} */
    if (t->type == TOK_LBRACE) {
        p_advance(p);
        int capacity = 8;
        ASTNode **keys = xmalloc_array(capacity, sizeof(ASTNode*));
        ASTNode **vals = xmalloc_array(capacity, sizeof(ASTNode*));
        int count = 0;
        int max_depth = g_parse_depth;
        if (p_cur(p)->type != TOK_RBRACE) {
            keys[count] = parse_sibling_expression(p, &max_depth);
            p_expect(p, TOK_COLON);
            vals[count] = parse_sibling_expression(p, &max_depth);
            count++;
            while (p_cur(p)->type == TOK_COMMA) {
                p_advance(p);
                if (p_cur(p)->type == TOK_RBRACE) break;
                if (count >= MAX_LIST) {
                    char msg[96];
                    snprintf(msg, sizeof(msg), "dict literal exceeds %d entries", MAX_LIST);
                    EIGS_DIAG("Parse error line %d: dict literal exceeds %d entries\n", p_cur(p)->line, MAX_LIST);
                    p_record_tok_error(p_cur(p), "E002", msg);
                    g_parse_errors++;
                    p->limit = 1;
                    p->pos = p->tl->count - 1;
                    break;
                }
                if (count == capacity) {
                    capacity *= 2;
                    keys = xrealloc_array(keys, capacity, sizeof(ASTNode*));
                    vals = xrealloc_array(vals, capacity, sizeof(ASTNode*));
                }
                keys[count] = parse_sibling_expression(p, &max_depth);
                p_expect(p, TOK_COLON);
                vals[count] = parse_sibling_expression(p, &max_depth);
                count++;
            }
        }
        p_expect(p, TOK_RBRACE);
        ASTNode *n = make_node(AST_DICT, t->line);
        n->data.dict.keys = keys;
        n->data.dict.vals = vals;
        n->data.dict.count = count;
        /* Handle postfix .key and [idx] */
        g_parse_depth = max_depth;
        while (p_cur(p)->type == TOK_DOT || p_cur(p)->type == TOK_LBRACKET) {
            if (chain_too_deep(p)) break;
            if (p_cur(p)->type == TOK_DOT) {
                p_advance(p);
                Token *key_tok = p_cur(p);
                p_expect_dot_key(p);
                ASTNode *dot = make_node_col(AST_DOT, key_tok->line, key_tok->col);
                dot->data.dot.target = n;
                dot->data.dot.key = xstrdup(key_tok->str_val);
                set_name_hash(dot, dot->data.dot.key);
                n = dot;
            } else {
                n = parse_subscript_suffix(p, n);
            }
        }
        return n;
    }

    ASTNode *n = make_node(AST_NULL, p_cur(p)->line);
    if (t->type == TOK_EOF || t->type == TOK_NEWLINE || t->type == TOK_DEDENT) {
        /* #494: an expression was required but the statement ended. Previously
         * this "empty expression" silently became null, so truncated input
         * (`x is`, `print of`, `throw of`, `eval of "x is "`) ran with rc=0 and
         * wrong nulls — the silent-tolerance class. The one legitimate empty
         * position, bare `return`, checks the terminator itself before calling
         * parse_expression and never reaches here. Don't advance: consuming the
         * NEWLINE/DEDENT would desync statement framing. */
        EIGS_DIAG("Parse error line %d: expected expression\n", t->line);
        eigs_record_first_error(t->line, "expected expression");
        g_parse_errors++;
    } else {
        EIGS_DIAG("Parse error line %d: unexpected %s in expression",
                t->line, tok_type_name(t->type));
        if (t->str_val) EIGS_DIAG(" ('%s')", t->str_val);
        if (t->type == TOK_NOT)
            EIGS_DIAG("; `not` binds below comparisons and `of`; parenthesize it: (not x)");
        EIGS_DIAG("\n");
        {
            char m[160];
            if (t->type == TOK_NOT)
                snprintf(m, sizeof(m),
                         "unexpected not in expression; not binds below comparisons and of; parenthesize it: (not x)");
            else
                snprintf(m, sizeof(m), "unexpected %s in expression",
                         tok_type_name(t->type));
            p_record_tok_error(t, "E002", m);
        }
        g_parse_errors++;
        p_advance(p);
    }
    return n;
}

static ASTNode* parse_unary(Parser *p);
static ASTNode* parse_unary_body(Parser *p);

/* Charge one element of a left-associative / postfix operator chain against
 * the shared parse-depth guard. These chains are built ITERATIVELY (while
 * loops), so they bypass the recursive-descent depth guard and could otherwise
 * build an AST too deep for the recursive compiler / free_ast walkers to handle
 * without overflowing the C stack (e.g. `1+1+1+…` or `a[0][0]…`). The charged
 * depth is released per top-level statement (parse_statement save/restores
 * g_parse_depth), so a function with many separate short expressions is not
 * penalized — only depth WITHIN one expression is bounded. Returns 1 (caller
 * must stop extending the chain) when the limit is reached. */
static int chain_too_deep(Parser *p) {
    if (g_parse_depth >= PARSE_MAX_DEPTH) {
        p_record_tok_error(p_cur(p), "E002", "expression too deeply nested");
        g_parse_errors++;
        return 1;
    }
    g_parse_depth++;
    return 0;
}

static ASTNode* parse_relation(Parser *p) {
    Token *callee = p_cur(p);
    ASTNode *left = parse_primary(p);

    if (p_cur(p)->type == TOK_OF) {
        Token *op_tok = p_advance(p);
        /* RHS is a single unary-or-tighter expression. This preserves
         * `f of -x` (unary minus) and right-associative `f of g of x`
         * (unary falls through to relation), but stops `of` from
         * absorbing trailing infix arithmetic: `len of xs - 1` now
         * parses as `(len of xs) - 1`, not `len of (xs - 1)`. */
        ASTNode *right = parse_unary(p);
        if (tok_is_report(callee->type) && right && right->type != AST_IDENT)
            p_report_error(callee, 1);
        ASTNode *n = make_node_col(AST_RELATION, op_tok->line, op_tok->col);
        n->data.relation.left = left;
        n->data.relation.right = right;
        return n;
    }

    return left;
}

/* Depth-guard wrapper. parse_unary self-recurses on prefix `-`/`~`
 * and, via parse_relation's `of` RHS, on `f of g of ...` — neither path
 * touched the parse-depth guard before, so either could overflow the C
 * stack on a single malformed line (SIGSEGV). Bounding parse_unary bounds
 * both chains, since every level of each passes through here. */
static ASTNode* parse_unary(Parser *p) {
    if (g_parse_depth >= PARSE_MAX_DEPTH) {
        EIGS_DIAG("Parse error line %d: expression nesting too deep\n",
                p_cur(p)->line);
        p_record_tok_error(p_cur(p), "E002", "expression nesting too deep");
        g_parse_errors++;
        p->limit = 1;
        p->pos = p->tl->count - 1;
        return make_node(AST_NULL, p_cur(p)->line);
    }
    g_parse_depth++;
    ASTNode *r = parse_unary_body(p);
    g_parse_depth--;
    return r;
}

static ASTNode* parse_unary_body(Parser *p) {
    if (p_cur(p)->type == TOK_MINUS) {
        Token *op_tok = p_advance(p);
        ASTNode *operand = parse_unary(p);
        ASTNode *n = make_node_col(AST_UNARY, op_tok->line, op_tok->col);
        snprintf(n->data.unary.op, sizeof(n->data.unary.op), "-");
        n->data.unary.operand = operand;
        return n;
    }
    if (p_cur(p)->type == TOK_TILDE) {
        Token *op_tok = p_advance(p);
        ASTNode *operand = parse_unary(p);
        ASTNode *n = make_node_col(AST_UNARY, op_tok->line, op_tok->col);
        snprintf(n->data.unary.op, sizeof(n->data.unary.op), "~");
        n->data.unary.operand = operand;
        return n;
    }
    return parse_relation(p);
}

static ASTNode* parse_multiply(Parser *p) {
    ASTNode *left = parse_unary(p);
    while (p_cur(p)->type == TOK_STAR || p_cur(p)->type == TOK_SLASH ||
           p_cur(p)->type == TOK_SLASH_SLASH || p_cur(p)->type == TOK_PERCENT) {
        if (chain_too_deep(p)) break;
        char op[4] = {0};
        if (p_cur(p)->type == TOK_STAR) op[0] = '*';
        else if (p_cur(p)->type == TOK_SLASH) op[0] = '/';
        else if (p_cur(p)->type == TOK_SLASH_SLASH) { op[0] = '/'; op[1] = '/'; }
        else op[0] = '%';
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_unary(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "%s", op);
        n->data.binop.left = left;
        n->data.binop.right = right;
        left = n;
    }
    return left;
}

static ASTNode* parse_addition(Parser *p) {
    ASTNode *left = parse_multiply(p);
    while (p_cur(p)->type == TOK_PLUS || p_cur(p)->type == TOK_MINUS) {
        if (chain_too_deep(p)) break;
        char op[4] = {0};
        op[0] = (p_cur(p)->type == TOK_PLUS) ? '+' : '-';
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_multiply(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "%s", op);
        n->data.binop.synth = op_tok->synth;   /* f-string `+` (#1425) */
        n->data.binop.left = left;
        n->data.binop.right = right;
        left = n;
    }
    return left;
}

static ASTNode* parse_shift(Parser *p) {
    ASTNode *left = parse_addition(p);
    while (p_cur(p)->type == TOK_SHL || p_cur(p)->type == TOK_SHR) {
        if (chain_too_deep(p)) break;
        char op[4] = {0};
        if (p_cur(p)->type == TOK_SHL) { op[0] = '<'; op[1] = '<'; }
        else { op[0] = '>'; op[1] = '>'; }
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_addition(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "%s", op);
        n->data.binop.left = left;
        n->data.binop.right = right;
        left = n;
    }
    return left;
}

static ASTNode* parse_bitand(Parser *p) {
    ASTNode *left = parse_shift(p);
    while (p_cur(p)->type == TOK_AMP) {
        if (chain_too_deep(p)) break;
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_shift(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "&");
        n->data.binop.left = left;
        n->data.binop.right = right;
        left = n;
    }
    return left;
}

static ASTNode* parse_bitxor(Parser *p) {
    ASTNode *left = parse_bitand(p);
    while (p_cur(p)->type == TOK_CARET) {
        if (chain_too_deep(p)) break;
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_bitand(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "^");
        n->data.binop.left = left;
        n->data.binop.right = right;
        left = n;
    }
    return left;
}

static ASTNode* parse_bitor(Parser *p) {
    ASTNode *left = parse_bitxor(p);
    while (p_cur(p)->type == TOK_BITOR) {
        if (chain_too_deep(p)) break;
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_bitxor(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "|");
        n->data.binop.left = left;
        n->data.binop.right = right;
        left = n;
    }
    return left;
}

static ASTNode* parse_comparison(Parser *p) {
    ASTNode *left = parse_bitor(p);
    TokType tt = p_cur(p)->type;
    if (tt == TOK_LT || tt == TOK_GT || tt == TOK_LE || tt == TOK_GE || tt == TOK_EQ || tt == TOK_NE) {
        char op[4] = {0};
        switch (tt) {
            case TOK_LT: snprintf(op, sizeof(op), "<"); break;
            case TOK_GT: snprintf(op, sizeof(op), ">"); break;
            case TOK_LE: snprintf(op, sizeof(op), "<="); break;
            case TOK_GE: snprintf(op, sizeof(op), ">="); break;
            case TOK_EQ: snprintf(op, sizeof(op), "="); break;
            case TOK_NE: snprintf(op, sizeof(op), "!="); break;
            default: break;
        }
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_bitor(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "%s", op);
        n->data.binop.left = left;
        n->data.binop.right = right;
        return n;
    }
    return left;
}

static ASTNode* parse_and(Parser *p) {
    ASTNode *left = NULL;
    Token *and_tok = NULL;

    for (;;) {
        /* Word-form `not` sits between comparisons and `and`/`or` (#1648).
         * Build its right-associated prefix chain from the outside in, then
         * fill the final operand slot with the comparison. Keeping this in
         * the iterative and-operand path is important: a separate parse_not
         * call adds a C frame at EVERY parenthesized nesting level, and its
         * former PARSE_MAX_DEPTH-sized token array made that frame large
         * enough to overflow a 256 KiB freestanding stack before the shared
         * depth guard fired. Each node is still charged through
         * chain_too_deep, so huge flat `not` chains remain bounded too. */
        ASTNode *not_head = NULL;
        ASTNode **not_operand = &not_head;
        while (p_cur(p)->type == TOK_NOT) {
            if (chain_too_deep(p)) break;
            Token *op_tok = p_advance(p);
            ASTNode *n = make_node_col(AST_UNARY, op_tok->line, op_tok->col);
            snprintf(n->data.unary.op, sizeof(n->data.unary.op), "not");
            *not_operand = n;
            not_operand = &n->data.unary.operand;
        }
        ASTNode *right = parse_comparison(p);
        *not_operand = right;
        if (not_head) right = not_head;

        if (!left) {
            left = right;
        } else {
            ASTNode *n = make_node_col(AST_BINOP, and_tok->line, and_tok->col);
            snprintf(n->data.binop.op, sizeof(n->data.binop.op), "and");
            n->data.binop.left = left;
            n->data.binop.right = right;
            left = n;
        }

        if (p_cur(p)->type != TOK_AND || chain_too_deep(p)) break;
        and_tok = p_advance(p);
    }
    return left;
}

static ASTNode* parse_or(Parser *p) {
    ASTNode *left = parse_and(p);
    while (p_cur(p)->type == TOK_OR) {
        if (chain_too_deep(p)) break;
        Token *op_tok = p_advance(p);
        ASTNode *right = parse_and(p);
        ASTNode *n = make_node_col(AST_BINOP, op_tok->line, op_tok->col);
        snprintf(n->data.binop.op, sizeof(n->data.binop.op), "or");
        n->data.binop.left = left;
        n->data.binop.right = right;
        left = n;
    }
    return left;
}

static ASTNode* parse_pipe(Parser *p) {
    ASTNode *left = parse_or(p);
    while (p_cur(p)->type == TOK_PIPE) {
        if (chain_too_deep(p)) break;
        Token *op_tok = p_advance(p);
        ASTNode *fn = parse_or(p);
        /* a |> b desugars to b of a */
        ASTNode *n = make_node_col(AST_RELATION, op_tok->line, op_tok->col);
        n->data.relation.left = fn;
        n->data.relation.right = left;
        left = n;
    }
    return left;
}

static ASTNode* parse_expression(Parser *p) {
    if (g_parse_depth >= PARSE_MAX_DEPTH) {
        EIGS_DIAG("Parse error line %d: expression nesting too deep\n",
                p_cur(p)->line);
        p_record_tok_error(p_cur(p), "E002", "expression nesting too deep");
        g_parse_errors++;
        p->limit = 1;
        p->pos = p->tl->count - 1;
        return make_node(AST_NULL, p_cur(p)->line);
    }
    g_parse_depth++;
    ASTNode *r = parse_pipe(p);
    g_parse_depth--;
    return r;
}

static ASTNode* parse_statement_inner(Parser *p);

static ASTNode* parse_statement(Parser *p) {
    /* Release any chain-charged depth (chain_too_deep) accumulated while
     * parsing this statement, so the bound is per-statement, not cumulative
     * across a whole function body. Each conditional arm also starts at the same enclosing depth. */
    int saved_depth = g_parse_depth;
    ASTNode *r = parse_statement_inner(p);
    g_parse_depth = saved_depth;
    return r;
}

static ASTNode* parse_statement_inner(Parser *p) {
    p_skip_newlines(p);
    Token *t = p_cur(p);

    if (t->type == TOK_EOF || t->type == TOK_DEDENT) return NULL;

    /* #732: snapshots for p_end_statement's cascade guard + hint
     * specialization. Nested statements (block bodies) overwrite these;
     * that is fine — each p_end_statement call belongs to the innermost
     * statement being terminated, and a stale-low err_base after an
     * erroring nested block only suppresses a lower-confidence cascade. */
    g_stmt_err_base  = g_parse_errors;
    g_stmt_start_pos = p->pos;

    if (t->type == TOK_DEFINE) {
        p_advance(p);
        Token *name_tok = p_cur(p);
        p_dunder_error(name_tok);
        p_expect(p, TOK_IDENT);

        /* Parse optional named parameters: define add(a, b) as:
         * Each param may carry a default: define f(a, b is 10): */
        char **params = NULL;
        int *param_lines = NULL;
        int *param_cols = NULL;
        ASTNode **defaults = NULL;
        int param_count = 0;
        int first_default = -1;
        if (p_cur(p)->type == TOK_LPAREN) {
            p_advance(p); /* skip ( */
            params = xmalloc_array(MAX_PARAMS, sizeof(char*));
            param_lines = xcalloc(MAX_PARAMS, sizeof(int));
            param_cols = xcalloc(MAX_PARAMS, sizeof(int));
            defaults = xcalloc(MAX_PARAMS, sizeof(ASTNode*));
            int param_cap_reported = 0;
            int sig_err_base = g_parse_errors;
            const Token *duplicate = NULL;
            while (tok_is_ident_like(p_cur(p)->type) || tok_is_report(p_cur(p)->type)) {
                p_report_error(p_cur(p), 0);
                p_dunder_error(p_cur(p));
                if (param_count >= MAX_PARAMS) {
                    /* #354: one loud diagnostic, then drain (see match). */
                    if (!param_cap_reported) {
                        char msg[96];
                        snprintf(msg, sizeof(msg), "function exceeds %d parameters", MAX_PARAMS);
                        EIGS_DIAG("Parse error line %d: function exceeds %d parameters\n",
                                p_cur(p)->line, MAX_PARAMS);
                        p_record_tok_error(p_cur(p), "E002", msg);
                        g_parse_errors++;
                        param_cap_reported = 1;
                    }
                    p_advance(p);
                    if (p_cur(p)->type == TOK_IS) {
                        p_advance(p);
                        ASTNode *xd = parse_expression(p);
                        if (xd) free_ast(xd);
                    }
                    if (p_cur(p)->type == TOK_COMMA) p_advance(p);
                    continue;
                }
                int slot = param_count;
                param_lines[slot] = p_cur(p)->line;
                param_cols[slot] = p_cur(p)->col;
                p_add_param(p, params, param_count++, &duplicate);
                if (p_cur(p)->type == TOK_IS) {
                    p_advance(p);
                    defaults[slot] = parse_expression(p);
                    if (first_default < 0) first_default = slot;
                } else if (first_default >= 0 && !duplicate && g_parse_errors == sig_err_base) {
                    EIGS_DIAG(
                        "Parse error line %d: required parameter '%s' cannot follow a parameter with a default\n",
                        p_cur(p)->line, params[slot]);
                    g_parse_errors++;
                }
                p_param_separator(p, params[slot], sig_err_base);
            }
            p_expect(p, TOK_RPAREN);
            p_duplicate_param_error(duplicate, sig_err_base);
        }
        if (param_count == 0) {
            /* No explicit params: default to single param "n" */
            free(params);
            free(param_lines);
            free(param_cols);
            free(defaults);
            params = xmalloc(sizeof(char*));
            param_lines = xcalloc(1, sizeof(int));
            param_cols = xcalloc(1, sizeof(int));
            params[0] = xstrdup("n");
            defaults = xcalloc(1, sizeof(ASTNode*));
            param_count = 1;
        }
        if (first_default < 0) first_default = param_count;

        if (p_cur(p)->type == TOK_AS) p_advance(p);
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        int body_count;
        ASTNode **body = parse_block(p, &body_count);
        /* #556: the node's line is the `define` line (t), NOT p_cur(p) —
         * after parse_block the cursor sits on the first statement AFTER
         * the body, so diagnostics (lint W013) were attributed to innocent
         * following code and same-line `# lint: allow` pragmas never matched. */
        ASTNode *n = make_node(AST_FUNC, t->line);
        n->data.func.name = xstrdup((name_tok && name_tok->str_val) ? name_tok->str_val : "");
        set_name_hash(n, n->data.func.name);
        n->data.func.params = params;
        n->data.func.param_lines = param_lines;
        n->data.func.param_cols = param_cols;
        n->data.func.param_defaults = defaults;
        n->data.func.param_count = param_count;
        n->data.func.first_default = first_default;
        n->data.func.body = body;
        n->data.func.body_count = body_count;
        return n;
    }

    if (t->type == TOK_TRY) {
        p_advance(p);
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        int try_count;
        ASTNode **try_body = parse_block(p, &try_count);
        p_skip_newlines(p);
        /* Expect: catch err_name: */
        p_expect(p, TOK_CATCH);
        Token *err_tok = p_cur(p);
        char *err_name = "err";
        if (tok_is_ident_like(err_tok->type)) {
            p_dunder_error(err_tok);
            err_name = err_tok->str_val;
            p_advance(p);
        }
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        int catch_count;
        ASTNode **catch_body = parse_block(p, &catch_count);
        ASTNode *n = make_node(AST_TRY, t->line);
        n->data.trycatch.try_body = try_body;
        n->data.trycatch.try_count = try_count;
        n->data.trycatch.err_name = xstrdup(err_name);
        set_name_hash(n, n->data.trycatch.err_name);
        n->data.trycatch.catch_body = catch_body;
        n->data.trycatch.catch_count = catch_count;
        n->data.trycatch.catch_line = err_tok->line;  /* the `catch` line (#1381) */
        return n;
    }

    if (t->type == TOK_MATCH) {
        p_advance(p);
        ASTNode *expr = parse_expression(p);
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        p_expect(p, TOK_INDENT);
        p_skip_newlines(p);

        /* Parse case branches */
        ASTNode **patterns = xmalloc_array(MAX_MATCH_CASES, sizeof(ASTNode*));
        ASTNode ***bodies = xmalloc_array(MAX_MATCH_CASES, sizeof(ASTNode**));
        int *body_counts = xmalloc_array(MAX_MATCH_CASES, sizeof(int));
        int case_count = 0;

        int match_cap_reported = 0;
        while (p_cur(p)->type == TOK_CASE) {
            if (case_count >= MAX_MATCH_CASES) {
                /* #354: report the cap once, then drain the excess cases so
                 * the diagnostic stands alone instead of the stray-token
                 * error cascade that never mentioned the cap. */
                if (!match_cap_reported) {
                    char msg[96];
                    snprintf(msg, sizeof(msg), "match exceeds %d cases", MAX_MATCH_CASES);
                    EIGS_DIAG("Parse error line %d: match exceeds %d cases\n",
                            p_cur(p)->line, MAX_MATCH_CASES);
                    p_record_tok_error(p_cur(p), "E002", msg);
                    g_parse_errors++;
                    match_cap_reported = 1;
                }
                p_advance(p);
                if (p_cur(p)->type == TOK_IDENT && p_cur(p)->str_val &&
                    strcmp(p_cur(p)->str_val, "_") == 0) {
                    p_advance(p);
                } else {
                    ASTNode *xp = parse_expression(p);
                    if (xp) free_ast(xp);
                }
                p_expect(p, TOK_COLON);
                p_skip_newlines(p);
                int xbc;
                ASTNode **xbody = parse_block(p, &xbc);
                if (xbody) {
                    for (int xi = 0; xi < xbc; xi++) free_ast(xbody[xi]);
                    free(xbody);
                }
                p_skip_newlines(p);
                continue;
            }
            p_advance(p); /* skip 'case' */
            /* Parse pattern — _ is wildcard (null pattern) */
            ASTNode *pattern = NULL;
            if (p_cur(p)->type == TOK_IDENT && p_cur(p)->str_val &&
                strcmp(p_cur(p)->str_val, "_") == 0) {
                p_advance(p); /* wildcard */
            } else {
                pattern = parse_expression(p);
            }
            p_expect(p, TOK_COLON);
            p_skip_newlines(p);

            int bc;
            ASTNode **body = parse_block(p, &bc);

            patterns[case_count] = pattern;
            bodies[case_count] = body;
            body_counts[case_count] = bc;
            case_count++;
            p_skip_newlines(p);
        }

        if (p_cur(p)->type == TOK_DEDENT) p_advance(p);

        ASTNode *n = make_node(AST_MATCH, t->line);
        n->data.match.expr = expr;
        n->data.match.patterns = patterns;
        n->data.match.bodies = bodies;
        n->data.match.body_counts = body_counts;
        n->data.match.case_count = case_count;
        return n;
    }

    if (t->type == TOK_IF) {
        ASTNode *head = NULL, *arm = NULL;
        int depth = g_parse_depth, saved_arms = p->arms;
        do {
            g_parse_depth = depth;
            if (++p->arms > 1024) {
                p_record_tok_error(p_cur(p), "E002", "too many elif branches");
                EIGS_DIAG("Parse error line %d: too many elif branches\n", p_cur(p)->line);
                g_parse_errors++;
                p->limit = 1;
                p->pos = p->tl->count - 1;
                break;
            }
            ASTNode *next = make_node(AST_IF, p_advance(p)->line);
            if (arm) {
                arm->data.cond.else_body = xmalloc(sizeof(ASTNode*));
                arm->data.cond.else_body[0] = next;
                arm->data.cond.else_count = 1;
            } else head = next;
            arm = next;
            arm->data.cond.cond = parse_expression(p);
            p_expect(p, TOK_COLON);
            p_skip_newlines(p);
            arm->data.cond.if_body = parse_block(p, &arm->data.cond.if_count);
            p_skip_newlines(p);
        } while (p_cur(p)->type == TOK_ELIF);
        if (p_match(p, TOK_ELSE)) {
            p_expect(p, TOK_COLON);
            p_skip_newlines(p);
            arm->data.cond.else_body = parse_block(p, &arm->data.cond.else_count);
        }
        g_parse_depth = depth;
        p->arms = saved_arms;
        return head;
    }

    if (t->type == TOK_LOOP) {
        p_advance(p);
        if (p_cur(p)->type == TOK_WHILE) p_advance(p);
        ASTNode *cond = parse_expression(p);
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        int body_count;
        ASTNode **body = parse_block(p, &body_count);
        ASTNode *n = make_node(AST_LOOP, t->line);
        n->data.loop.cond = cond;
        n->data.loop.body = body;
        n->data.loop.body_count = body_count;
        return n;
    }

    if (t->type == TOK_WHILE) {
        /* #2194: a bare Python/JS `while cond:` is the commonest habit in
         * generated code. Name the fix once, then recover by parsing the rest
         * exactly as `loop while`, so the indented body is consumed as a
         * block (no "unexpected indent" cascade) and real errors inside the
         * condition or body are still reported. Unlike the #732 hints, the
         * recorded --lint --json message carries the hint too. */
        const char *msg = "unexpected 'while'; loops are written 'loop while cond:'";
        EIGS_DIAG("Parse error line %d:%d: unexpected 'while' — loops "
                "are written 'loop while cond:'\n", t->line, t->col + 1);
        p_record_tok_error(t, "E002", msg);
        p_print_caret(t->line, t->col);
        g_parse_errors++;
        p_advance(p);
        ASTNode *cond = parse_expression(p);
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        int body_count;
        ASTNode **body = parse_block(p, &body_count);
        ASTNode *n = make_node(AST_LOOP, t->line);
        n->data.loop.cond = cond;
        n->data.loop.body = body;
        n->data.loop.body_count = body_count;
        return n;
    }

    if (t->type == TOK_UNOBSERVED) {
        p_advance(p);
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        int body_count;
        ASTNode **body = parse_block(p, &body_count);
        ASTNode *n = make_node(AST_UNOBSERVED, t->line);
        n->data.block.stmts = body;
        n->data.block.count = body_count;
        return n;
    }

    if (t->type == TOK_FOR) {
        p_advance(p);
        Token *var_tok = p_cur(p);
        p_dunder_error(var_tok);
        p_expect_ident_like(p);
        p_expect(p, TOK_IN);
        ASTNode *iter = parse_expression(p);
        p_expect(p, TOK_COLON);
        p_skip_newlines(p);
        int body_count;
        ASTNode **body = parse_block(p, &body_count);
        ASTNode *n = make_node(AST_FOR, t->line);
        n->data.forloop.var = xstrdup((var_tok && var_tok->str_val) ? var_tok->str_val : "");
        /* The `for` keyword's line: the loop variable's stores are filed
         * under it (#1381). */
        n->data.forloop.header_line = t->line;
        set_name_hash(n, n->data.forloop.var);
        n->data.forloop.iter = iter;
        n->data.forloop.body = body;
        n->data.forloop.body_count = body_count;
        return n;
    }

    if (t->type == TOK_RETURN) {
        p_advance(p);
        /* Bare `return` yields null. This is the only legitimate empty-
         * expression position (#494): check the terminator here rather than
         * letting parse_expression bottom out in parse_primary, which now
         * raises "expected expression". */
        Token *rt = p_cur(p);
        ASTNode *expr;
        if (rt->type == TOK_NEWLINE || rt->type == TOK_EOF ||
            rt->type == TOK_DEDENT) {
            expr = make_node(AST_NULL, rt->line);
        } else {
            expr = parse_expression(p);
        }
        p_end_statement(p);
        ASTNode *n = make_node(AST_RETURN, t->line);
        n->data.ret.expr = expr;
        return n;
    }

    if (t->type == TOK_IMPORT) {
        p_advance(p);
        Token *name_tok = p_cur(p);
        p_dunder_error(name_tok);
        p_expect(p, TOK_IDENT);
        ASTNode *n = make_node(AST_IMPORT, t->line);
        n->data.import.module_name = xstrdup(name_tok->str_val);
        set_name_hash(n, n->data.import.module_name);
        p_end_statement(p);
        return n;
    }

    if (t->type == TOK_BREAK) {
        p_advance(p);
        p_end_statement(p);
        return make_node(AST_BREAK, t->line);
    }

    if (t->type == TOK_CONTINUE) {
        p_advance(p);
        p_end_statement(p);
        return make_node(AST_CONTINUE, t->line);
    }

    /* Destructuring assignment: [a, b, c] is rhs (0.13.0).
     * Lookahead: bracket-count to find the matching ']' and check if the
     * next token is 'is'. If so, we're committed to a destructure pattern
     * and emit destructure-specific errors instead of falling through to
     * list-literal expression parsing (issue #157). */
    if (t->type == TOK_LBRACKET) {
        int is_destructure = 0;
        {
            int i = p->pos + 1;
            int depth = 0;
            while (i < p->tl->count) {
                TokType tt = p->tl->tokens[i].type;
                if (tt == TOK_LBRACKET) depth++;
                else if (tt == TOK_RBRACKET) {
                    if (depth == 0) {
                        if (i + 1 < p->tl->count &&
                            p->tl->tokens[i+1].type == TOK_IS)
                            is_destructure = 1;
                        break;
                    }
                    depth--;
                } else if (tt == TOK_EOF) {
                    break;
                }
                i++;
            }
        }
        if (is_destructure) {
            int line = t->line;
            p_advance(p); /* skip '[' */
            int n = 0;
            char *names_tmp[64];
            for (;;) {
                if (p_cur(p)->type != TOK_IDENT) {
                    if (!p_report_error(p_cur(p), 0)) {
                        EIGS_DIAG(
                            "Parse error line %d: destructuring pattern requires "
                            "identifiers (index/field targets like a[0] or a.x "
                            "are not supported)\n", p_cur(p)->line);
                        g_parse_errors++;
                    }
                    for (int k = 0; k < n; k++) free(names_tmp[k]);
                    while (p_cur(p)->type != TOK_NEWLINE &&
                           p_cur(p)->type != TOK_EOF) p_advance(p);
                    return make_node(AST_NULL, line);
                }
                if (n >= 64) {
                    const char *msg = "destructuring pattern exceeds 64 names";
                    EIGS_DIAG(
                        "Parse error line %d: destructuring pattern exceeds "
                        "64 names\n", p_cur(p)->line);
                    p_record_tok_error(p_cur(p), "E002", msg);
                    g_parse_errors++;
                    for (int k = 0; k < n; k++) free(names_tmp[k]);
                    while (p_cur(p)->type != TOK_NEWLINE &&
                           p_cur(p)->type != TOK_EOF) p_advance(p);
                    return make_node(AST_NULL, line);
                }
                p_dunder_error(p_cur(p));
                names_tmp[n++] = xstrdup(p_cur(p)->str_val);
                p_advance(p);
                if (p_cur(p)->type == TOK_RBRACKET) break;
                if (p_cur(p)->type == TOK_COMMA) {
                    p_advance(p);
                    if (p_cur(p)->type == TOK_RBRACKET) {
                        EIGS_DIAG(
                            "Parse error line %d: trailing comma in "
                            "destructuring pattern\n", p_cur(p)->line);
                        g_parse_errors++;
                        for (int k = 0; k < n; k++) free(names_tmp[k]);
                        while (p_cur(p)->type != TOK_NEWLINE &&
                               p_cur(p)->type != TOK_EOF) p_advance(p);
                        return make_node(AST_NULL, line);
                    }
                    continue;
                }
                if (p_cur(p)->type == TOK_LBRACKET ||
                    p_cur(p)->type == TOK_DOT) {
                    EIGS_DIAG(
                        "Parse error line %d: destructuring pattern "
                        "requires identifiers (index/field targets like "
                        "a[0] or a.x are not supported)\n",
                        p_cur(p)->line);
                } else {
                    EIGS_DIAG(
                        "Parse error line %d: expected ',' or ']' in "
                        "destructuring pattern, got %s\n",
                        p_cur(p)->line, tok_type_name(p_cur(p)->type));
                }
                g_parse_errors++;
                for (int k = 0; k < n; k++) free(names_tmp[k]);
                while (p_cur(p)->type != TOK_NEWLINE &&
                       p_cur(p)->type != TOK_EOF) p_advance(p);
                return make_node(AST_NULL, line);
            }
            p_advance(p); /* skip ']' */
            p_advance(p); /* skip 'is' (scan verified) */
            ASTNode *rhs = parse_expression(p);
            p_end_statement(p);
            ASTNode *node = make_node(AST_LIST_PATTERN_ASSIGN, line);
            node->data.list_pattern_assign.name_count = n;
            node->data.list_pattern_assign.names = xmalloc_array(n, sizeof(char*));
            node->data.list_pattern_assign.name_hashes = xmalloc_array(n, sizeof(uint32_t));
            for (int k = 0; k < n; k++) {
                node->data.list_pattern_assign.names[k] = names_tmp[k];
                node->data.list_pattern_assign.name_hashes[k] = env_name_hash(names_tmp[k]);
            }
            node->data.list_pattern_assign.expr = rhs;
            return node;
        }
    }

    /* Bare `X is ...` excludes question words (that's the interrogative form);
     * compound `X += ...` etc. is never interrogative, so it accepts the full
     * identifier-like set including question words. */
    if ((tok_is_assign_name(t->type) && p_peek(p, 1)->type == TOK_IS) ||
        (tok_is_ident_like(t->type) && is_compound_assign(p_peek(p, 1)->type))) {
        Token *name_tok = p_advance(p);
        p_dunder_error(name_tok);
        int compound = is_compound_assign(p_cur(p)->type);
        char cop[4];
        if (compound) compound_to_op(p_cur(p)->type, cop);
        p_advance(p);
        ASTNode *expr = parse_expression(p);
        if (compound) {
            /* Desugar x += expr → x is x + expr */
            ASTNode *ident = make_node_col(AST_IDENT, name_tok->line, name_tok->col);
            ident->data.ident.name = xstrdup(name_tok->str_val);
            set_name_hash(ident, ident->data.ident.name);
            ASTNode *binop = make_node_col(AST_BINOP, t->line, t->col);
            memcpy(binop->data.binop.op, cop, 4);
            binop->data.binop.left = ident;
            binop->data.binop.right = expr;
            expr = binop;
        }
        p_end_statement(p);
        /* Line/col come from the name token — the statement's real start.
         * Using p_cur here read the NEXT statement's line (p_match above
         * already consumed this line's newline), offsetting every
         * assignment by one for lint/LSP/go-to-definition. */
        ASTNode *n = make_node_col(AST_ASSIGN, name_tok->line, name_tok->col);
        n->data.assign.name = xstrdup((name_tok && name_tok->str_val) ? name_tok->str_val : "");
        set_name_hash(n, n->data.assign.name);
        n->data.assign.expr = expr;
        return n;
    }

    if (t->type == TOK_LOCAL) {
        Token *local_tok = p_advance(p);
        Token *name_tok = p_cur(p);
        p_dunder_error(name_tok);
        p_expect_ident_like(p);
        p_expect(p, TOK_IS);
        ASTNode *expr = parse_expression(p);
        p_end_statement(p);

        ASTNode *n = make_node_col(AST_ASSIGN, local_tok->line, local_tok->col);
        n->data.assign.name = xstrdup((name_tok && name_tok->str_val) ? name_tok->str_val : "");
        n->data.assign.expr = expr;
        n->data.assign.local_only = 1;
        set_name_hash(n, n->data.assign.name);
        return n;
    }

    /* Parse expression statements once. Only a final access can be
     * converted into a store, so a call itself remains a value. */
    ASTNode *target = parse_expression(p);
    if (t->type == TOK_IDENT || t->type == TOK_LPAREN) {
        if (target->type == AST_DOT && (p_cur(p)->type == TOK_IS || is_compound_assign(p_cur(p)->type))) {
            int compound = is_compound_assign(p_cur(p)->type);
            char cop[4] = {0};
            if (compound) compound_to_op(p_cur(p)->type, cop);
            p_advance(p); /* skip IS or compound op */
            ASTNode *rhs = parse_expression(p);
            /* Compound `obj.f += expr` keeps its operator on the node (like
             * AST_INDEX_ASSIGN) so the compiler evaluates the target ONCE and
             * reuses it for the read and the write (#1250). Desugaring to
             * `obj.f is obj.f + expr` ran a side-effecting target twice. */
            ASTNode *n = make_node_col(AST_DOT_ASSIGN, t->line, t->col);
            n->data.dot_assign.target = target->data.dot.target;
            n->data.dot_assign.key = xstrdup(target->data.dot.key);
            n->name_hash = target->name_hash;
            n->data.dot_assign.expr = rhs;
            memcpy(n->data.dot_assign.compound_op, cop, 4);
            free(target->data.dot.key);
            free(target);
            p_end_statement(p);   /* #351: this path missed the #326 check */
            return n;
        }
        /* Index-assignment: grid[0][1] is value, items[i] is value */
        if (target->type == AST_INDEX && (p_cur(p)->type == TOK_IS || is_compound_assign(p_cur(p)->type))) {
            int compound = is_compound_assign(p_cur(p)->type);
            char cop[4] = {0};
            if (compound) compound_to_op(p_cur(p)->type, cop);
            p_advance(p); /* skip IS or compound op */
            ASTNode *rhs = parse_expression(p);
            ASTNode *n = make_node_col(AST_INDEX_ASSIGN, t->line, t->col);
            n->data.index_assign.target = target->data.index.target;
            n->data.index_assign.index = target->data.index.index;
            n->data.index_assign.expr = rhs;
            memcpy(n->data.index_assign.compound_op, cop, 4);
            free(target);
            p_end_statement(p);   /* #351: this path missed the #326 check */
            return n;
        }
    }
    p_end_statement(p);
    return target;
}

static ASTNode *parse_unit(TokenList *tl);

ASTNode* parse(TokenList *tl) {
    if (eigs_current) eigs_current->front_end_depth++;
    ASTNode *ast = parse_unit(tl);
    if (eigs_current) eigs_current->front_end_depth--;
    return ast;
}

static ASTNode *parse_unit(TokenList *tl) {
    Parser p = {0};
    p.tl = tl;
    p.pos = 0;
    g_parse_depth = 0;  /* reset depth guard for this parse */

    /* Grown on demand — a fixed MAX_STMTS cap here silently DROPPED every
     * top-level statement past 4096, rc=0 (#327). */
    int cap = 64;
    ASTNode **stmts = xmalloc_array(cap, sizeof(ASTNode*));
    int count = 0;

    if (tl->indent_exceeded) p.pos = tl->count - 1;
    p_skip_newlines(&p);

    while (!eigs_compile_exhausted() && p_cur(&p)->type != TOK_EOF) {
        p_skip_newlines(&p);
        if (p_cur(&p)->type == TOK_EOF) break;
        int before = p.pos;
        ASTNode *stmt = parse_statement(&p);
        if (stmt) {
            if (count == cap) {
                cap *= 2;
                stmts = xrealloc_array(stmts, cap, sizeof(ASTNode*));
            }
            stmts[count++] = stmt;
        }
        if (p.pos == before) {
            g_parse_errors++;
            p_advance(&p);
        }
    }

    ASTNode *prog = make_node(AST_PROGRAM, p_cur(&p)->line);
    prog->data.program.stmts = stmts;
    prog->data.program.count = count;
    return prog;
}
