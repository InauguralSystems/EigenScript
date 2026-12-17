/*
 * EigenScript tokenizer. Lexes source text into a token stream,
 * handling indentation, f-strings, comments, and keywords.
 */

#include "eigenscript.h"

/* Recursion depth guard for nested f-string tokenization. g_tokenize_depth
 * now lives on EigsThread (Phase 8); the identifier is a bridge macro. */
#define MAX_TOKENIZE_DEPTH 64
/* Token arrays grow with demand. Keeping the initial allocation small matters
 * because nested f-string tokenizers overlap in lifetime. */
#define INITIAL_TOKEN_CAPACITY 64

int eigs_measure_indent(const char *line, int *byte_count) {
    int width = 0;
    int bytes = 0;
    while (line[bytes] == ' ' || line[bytes] == '\t') {
        if (line[bytes] == '\t') width = (width / 4 + 1) * 4;
        else width++;
        bytes++;
    }
    if (byte_count) *byte_count = bytes;
    return width;
}

/* A lexer error always updates both the LSP's first diagnostic and the
 * parser's error tally, then shows the same source context as a parser error.
 * `caret_source` is the outer source even during recursive f-string lexing:
 * nested token positions are already expressed in that source's coordinates. */
static void lexer_error_span(const char *caret_source, int line, int col,
                             int len, const char *message) {
    eigs_record_lexer_error_at(line, col, len, message);
    g_parse_errors++;
    eigs_print_caret_src(eigs_diag_stream(), caret_source, line, col);
}

static void lexer_error_at(const char *caret_source, int line, int col,
                           const char *message) {
    lexer_error_span(caret_source, line, col, 1, message);
}

/* Diagnostics must not put literal control bytes in a terminal or protocol
 * message.  Keep ordinary printable escapes readable ("\\q"), and spell a
 * raw byte as hex otherwise. */
static void unknown_escape_message(char *out, size_t out_size, unsigned char c) {
    if (c >= 0x20 && c <= 0x7e)
        snprintf(out, out_size, "unknown escape '\\%c'", c);
    else
        snprintf(out, out_size, "unknown escape '\\x%02x'", c);
}

static int hex_digit_value(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* N1 and N10 share the same unsigned magnitude limit. A nonzero high nibble
 * would be lost on the next shift. Consume the whole token on error so the
 * remaining digits cannot turn into a second token during recovery. */
int eigs_scan_hex(const char **cursor, const char *end, int neg, int64_t *value) {
    const char *p = *cursor;
    uint64_t bits = 0;
    int digit, fits = 1;
    while ((!end || p < end) && (digit = hex_digit_value(eigs_char_byte(*p))) >= 0) {
        if (bits > UINT64_MAX / 16) fits = 0;
        else bits = bits * UINT64_C(16) + EIGS_NARROW(uint64_t, digit);
        p++;
    }
    *cursor = p;
    if (!fits) return 0;
    if (neg) bits = UINT64_C(0) - bits;
    /* Interpret the bit pattern without an implementation-defined cast. */
    *value = bits <= INT64_MAX ? EIGS_NARROW(int64_t, bits) : -1 - EIGS_NARROW(int64_t, UINT64_MAX - bits);
    return 1;
}

/* Enter just after the x or u. Consume only the escape's own bytes, leaving any
 * quote, newline or interpolation that follows it for the enclosing scanner.
 * The nested f-string boundary scan must skip the very same braces. */
static const char *read_numeric_escape(unsigned char kind, const char **next,
                                       unsigned int *value) {
    const char *p = *next;
    if (kind == 'x') {
        int hi = hex_digit_value(eigs_char_byte(*p));
        if (hi < 0) return "expected two hex digits after '\\x'";
        int lo = hex_digit_value(eigs_char_byte(p[1]));
        if (lo < 0) return "expected two hex digits after '\\x'";
        *next = p + 2;
        *value = EIGS_NARROW(unsigned int, hi * 16 + lo);
        return NULL;
    }
    const char *syntax = "expected hex digits in '\\u{...}'";
    if (*p != '{') return syntax;
    const char *digits = ++p;
    unsigned int cp = 0;
    int digit;
    while ((digit = hex_digit_value(eigs_char_byte(*p))) >= 0) {
        /* Keep scanning even after overflow, without wrapping back in range. */
        if (cp <= 0x10ffff) cp = cp * 16 + EIGS_NARROW(unsigned int, digit);
        p++;
    }
    int has_digits = p != digits;
    int closed = *p == '}';
    *next = p + closed;
    if (!has_digits || !closed) return syntax;
    if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
        return "expected a Unicode scalar value in '\\u{...}'";
    *value = cp;
    return NULL;
}

/* Decode at the backslash. Keep source columns in bytes, independently of
 * how many bytes the escape contributes to the decoded string. */
static const char *lex_string_escape(const char *p, strbuf *buf, int fstring,
                                     const char *source, int *line, int *col) {
    const char *next = p + 1;
    if (!*next) { /* The enclosing literal reports its missing closing quote. */
        (*col)++;
        return next;
    }
    unsigned char kind = eigs_char_byte(*next++);
    unsigned int value = kind;
    char unknown[64];
    const char *error = NULL;
    switch (kind) {
        case 'n': value = '\n'; break;
        case 't': value = '\t'; break;
        case 'r': value = '\r'; break;
        case '\\': case '"': break;
        case '0': value = 0; break;
        case 'x': case 'u':
            error = read_numeric_escape(kind, &next, &value);
            break;
        case '{': case '}':
            if (fstring) break;
            /* fall through */
        default:
            unknown_escape_message(unknown, sizeof(unknown), kind);
            error = unknown;
    }
    if (error) {
        EIGS_DIAG("Syntax error line %d:%d: %s\n", *line, *col + 1, error);
        lexer_error_at(source, *line, *col, error);
    } else if (kind == 'u') {
        strbuf_append_scalar(buf, value);
    } else {
        strbuf_append_char(buf, eigs_byte_char(EIGS_NARROW(unsigned char, value)));
    }
    if (kind == '\n') {
        (*line)++;
        *col = 0;
    } else {
        *col += EIGS_NARROW(int, next - p);
    }
    return next;
}

static void tok_add_len(TokenList *tl, TokType type, EigsNum number, const char *str, size_t len, int line, int col) {
    if (tl->count >= tl->capacity) {
        tl->capacity *= 2;
        tl->tokens = xrealloc_array(tl->tokens, tl->capacity, sizeof(Token));
    }
    Token *t = &tl->tokens[tl->count++];
    t->type = type;
    t->number = number;
    /* #3145: a refused copy leaves an empty token in a rejected unit. */
    if (str && eigs_front_end_copy_refused(len + 1)) {
        str = "";
        len = 0;
    }
    t->str_len = len;
    t->str_val = str ? xmalloc(len + 1) : NULL;
    if (str) memcpy(t->str_val, str, len + 1);
    t->line = line;
    t->col = col;
    /* Default span: exact for str-valued tokens (identifiers, keywords);
     * numbers and strings overwrite this with their true source length at
     * the emission site, since their lexeme differs from str_val. */
    t->len = str ? EIGS_NARROW(int, len) : 1;
    t->synth = 0;
}

static void tok_add(TokenList *tl, TokType type, EigsNum number, const char *str, int line, int col) {
    tok_add_len(tl, type, number, str, str ? strlen(str) : 0, line, col);
}

static void literal_span_add(TokenList *tl, size_t start, size_t end) {
    if (tl->literal_count >= tl->literal_capacity) {
        tl->literal_capacity = tl->literal_capacity ? tl->literal_capacity * 2 : 8;
        tl->literal_spans = xrealloc_array(tl->literal_spans,
                                           tl->literal_capacity,
                                           sizeof(*tl->literal_spans));
    }
    tl->literal_spans[tl->literal_count++] = (LexLiteralSpan){start, end};
}

static void line_depth_set(TokenList *tl, size_t *capacity, int line, int depth) {
    if (line > tl->line_depth_count) {
        int old = tl->line_depth_count;
        /* Reallocating at every statement copies a quadratic number of
         * bytes when the allocator always moves. Only expose initialized
         * lines to comment resolution and the formatter. */
        if (EIGS_NARROW(size_t, line) > *capacity) {
            *capacity = EIGS_NARROW(size_t, line) * 2;
            tl->line_depths = xrealloc_array(tl->line_depths, *capacity, sizeof(*tl->line_depths));
        }
        for (int i = old; i < line; i++) tl->line_depths[i] = -1;
        tl->line_depth_count = line;
    }
    tl->line_depths[line - 1] = depth;
}

/* Standalone comments do not participate in indentation parsing, but the
 * formatter still needs a stable depth for them.  A value below -1 encodes
 * the deepest block that was still open at the preceding statement and whose
 * body indentation is no wider than the comment's original indentation:
 * -(depth + 2).  Once tokenization has seen the following statement, retain
 * the deeper of that open block and the following statement.  This is Black's
 * rule: a comment before the first statement in a new block follows that
 * statement, while a trailing in-block comment survives a following dedent. */
static void resolve_comment_depths(TokenList *tl) {
    int next_depth = 0;
    for (int i = tl->line_depth_count - 1; i >= 0; i--) {
        if (tl->line_depths[i] >= 0) next_depth = tl->line_depths[i];
        else if (tl->line_depths[i] < -1) {
            int open_depth = -tl->line_depths[i] - 2;
            tl->line_depths[i] = next_depth > open_depth ? next_depth : open_depth;
        }
    }
}

/* Nested f-string boundary scanning (#1253). An interpolation's extent is
 * found before its text is re-tokenized, so the scanner must know every
 * lexical state that can hide a brace: a string literal, a comment, and a
 * nested f-string, whose literal text is not an ordinary string (its
 * interpolations may contain quotes of their own). Treating a nested
 * `f"..."` as a plain string ended the skip at the first inner quote and
 * exposed a brace inside an inner string literal to the outer depth count.
 * A `#` comment runs to end of line and its braces are comment text (#1252).
 * fstr_interp_end is the ONE function that decides where an interpolation
 * ends, at the top level and at every nesting level, so the two can never
 * disagree about which quote or `#` is live. Both helpers stop at NUL; the
 * caller reports the unterminated form. */
static int fstr_ident_char(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') || ch == '_';
}

const char *fstr_interp_end(const char *p, int nesting, int *too_deep);

/* At a backslash in f-string text, skip to the next literal byte. The
 * observer's source scan and the nested boundary scan both use this. */
const char *fstr_skip_escape(const char *p) {
    p++;
    if (*p == 'x' || *p == 'u') {
        unsigned int ignored;
        unsigned char kind = eigs_char_byte(*p++);
        read_numeric_escape(kind, &p, &ignored);
        return p;
    }
    return *p ? p + 1 : p;
}

/* p at the `f` of f"...": returns the position just past the closing quote. */
static const char *fstr_skip_fstring(const char *p, int nesting, int *too_deep) {
    p += 2; /* skip f" */
    while (*p && *p != '"') {
        if (*p == '\\') {
            p = fstr_skip_escape(p);
            continue;
        }
        if (*p == '{') {
            p = fstr_interp_end(p + 1, nesting, too_deep);
            if (*p == '}') p++;
            continue;
        }
        p++;
    }
    if (*p == '"') p++;
    return p;
}

/* p just past an interpolation's `{`: returns the position of its matching
 * `}` (or the NUL terminator). */
const char *fstr_interp_end(const char *p, int nesting, int *too_deep) {
    const char *start = p;
    int depth = 1;
    while (*p) {
        if (*p == 'f' && p[1] == '"' && (p == start || !fstr_ident_char(p[-1]))) {
            if (nesting >= MAX_TOKENIZE_DEPTH) {
                *too_deep = 1;
                return p + strlen(p);
            }
            p = fstr_skip_fstring(p, nesting + 1, too_deep);
            continue;
        }
        if (*p == '"') {
            p++;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                p++;
            }
            if (*p == '"') p++;
            continue;
        }
        if (*p == '#') {
            while (*p && *p != '\n') p++;
            continue;
        }
        if (*p == '{') depth++;
        else if (*p == '}' && --depth == 0) break;
        p++;
    }
    return p;
}

/* A token the f-string lowering synthesizes (the wrapper parens, `+`,
 * `_#fstr of`, the literal segments) has no source span of its own. `synth`
 * marks it, so position consumers (the LSP's rename, cursor lookup and
 * semantic tokens) never treat it as an editable source occurrence (#1244).
 * Its line/col/len stay as before: a parse error that lands on one still
 * reports the post-`}` column, since a zero length would read as
 * "column unknown" to the error recorder. */
static void tok_add_synth(TokenList *tl, TokType type, const char *str, int line, int col) {
    tok_add(tl, type, (EigsNum){0}, str, line, col);
    tl->tokens[tl->count - 1].synth = 1;
}

static TokType keyword_type(const char *word) {
    switch (word[0]) {
    case 'a':
        if (strcmp(word, "as") == 0) return TOK_AS;
        if (strcmp(word, "and") == 0) return TOK_AND;
        if (strcmp(word, "at") == 0) return TOK_AT;
        break;
    case 'b':
        if (strcmp(word, "break") == 0) return TOK_BREAK;
        break;
    case 'c':
        if (strcmp(word, "case") == 0) return TOK_CASE;
        if (strcmp(word, "catch") == 0) return TOK_CATCH;
        if (strcmp(word, "continue") == 0) return TOK_CONTINUE;
        if (strcmp(word, "chaotic") == 0) return TOK_CHAOTIC;
        if (strcmp(word, "converged") == 0) return TOK_CONVERGED;
        break;
    case 'd':
        if (strcmp(word, "define") == 0) return TOK_DEFINE;
        if (strcmp(word, "diverging") == 0) return TOK_DIVERGING;
        break;
    case 'e':
        if (strcmp(word, "else") == 0) return TOK_ELSE;
        if (strcmp(word, "elif") == 0) return TOK_ELIF;
        if (strcmp(word, "equilibrium") == 0) return TOK_EQUILIBRIUM;
        break;
    case 'f':
        if (strcmp(word, "for") == 0) return TOK_FOR;
        if (strcmp(word, "false") == 0) return TOK_FALSE;   /* #1637 */
        break;
    case 'h':
        if (strcmp(word, "how") == 0) return TOK_HOW;
        break;
    case 'i':
        if (strcmp(word, "if") == 0) return TOK_IF;
        if (strcmp(word, "is") == 0) return TOK_IS;
        if (strcmp(word, "in") == 0) return TOK_IN;
        if (strcmp(word, "import") == 0) return TOK_IMPORT;
        if (strcmp(word, "improving") == 0) return TOK_IMPROVING;
        break;
    case 'l':
        if (strcmp(word, "local") == 0) return TOK_LOCAL;
        if (strcmp(word, "loop") == 0) return TOK_LOOP;
        break;
    case 'm':
        if (strcmp(word, "match") == 0) return TOK_MATCH;
        break;
    case 'n':
        if (strcmp(word, "not") == 0) return TOK_NOT;
        if (strcmp(word, "null") == 0) return TOK_NULL;
        break;
    case 'o':
        if (strcmp(word, "of") == 0) return TOK_OF;
        if (strcmp(word, "or") == 0) return TOK_OR;
        if (strcmp(word, "oscillating") == 0) return TOK_OSCILLATING;
        break;
    case 'p':
        if (strcmp(word, "prev") == 0) return TOK_PREV;
        break;
    case 'r':
        if (strcmp(word, "report") == 0) return TOK_REPORT;
        if (strcmp(word, "report_value") == 0) return TOK_REPORT_VALUE;
        if (strcmp(word, "return") == 0) return TOK_RETURN;
        break;
    case 's':
        if (strcmp(word, "stable") == 0) return TOK_STABLE;
        break;
    case 't':
        if (strcmp(word, "try") == 0) return TOK_TRY;
        if (strcmp(word, "true") == 0) return TOK_TRUE;     /* #1637 */
        break;
    case 'u':
        if (strcmp(word, "unobserved") == 0) return TOK_UNOBSERVED;
        break;
    case 'w':
        if (strcmp(word, "while") == 0) return TOK_WHILE;
        if (strcmp(word, "what") == 0) return TOK_WHAT;
        if (strcmp(word, "who") == 0) return TOK_WHO;
        if (strcmp(word, "when") == 0) return TOK_WHEN;
        if (strcmp(word, "where") == 0) return TOK_WHERE;
        if (strcmp(word, "why") == 0) return TOK_WHY;
        break;
    }
    return TOK_IDENT;
}

int tok_base_string_id_count(void) {
    return (int)TOK_SLASH_SLASH_EQ + 1;
}

/* Recognised multi-char operators. Each operator is spelled once, as
 * characters. The table and both byte filters are that list. */
#define LEX_MULTI_OP_MAP(X2, X3) \
    X3(TOK_SHL_EQ, '<', '<', '=') \
    X3(TOK_SHR_EQ, '>', '>', '=') \
    X3(TOK_SLASH_SLASH_EQ, '/', '/', '=') \
    X2(TOK_EQ, '=', '=') \
    X2(TOK_NE, '!', '=') \
    X2(TOK_LE, '<', '=') \
    X2(TOK_GE, '>', '=') \
    X2(TOK_SHL, '<', '<') \
    X2(TOK_SHR, '>', '>') \
    X2(TOK_PLUS_EQ, '+', '=') \
    X2(TOK_MINUS_EQ, '-', '=') \
    X2(TOK_STAR_EQ, '*', '=') \
    X2(TOK_SLASH_EQ, '/', '=') \
    X2(TOK_SLASH_SLASH, '/', '/') \
    X2(TOK_PERCENT_EQ, '%', '=') \
    X2(TOK_AMP_EQ, '&', '=') \
    X2(TOK_BITOR_EQ, '|', '=') \
    X2(TOK_CARET_EQ, '^', '=') \
    X2(TOK_ARROW, '=', '>') \
    X2(TOK_PIPE, '|', '>')

static const struct {
    char sp[4];
    unsigned char len;
    TokType ty;
} LEX_MULTI_OPS[] = {
#define X3(ty, a, b, c) { {a, b, c, 0}, 3, ty },
#define X2(ty, a, b)    { {a, b, 0, 0}, 2, ty },
    LEX_MULTI_OP_MAP(X2, X3)
#undef X2
#undef X3
};

/* Several operators share a first or second byte, so a designator repeats.
 * The value is the same either way. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
static const unsigned char lex_multi_first[256] = {
#define X3(ty, a, b, c) [(unsigned char)(a)] = 1,
#define X2(ty, a, b)    [(unsigned char)(a)] = 1,
    LEX_MULTI_OP_MAP(X2, X3)
#undef X2
#undef X3
};
static const unsigned char lex_multi_second[256] = {
#define X3(ty, a, b, c) [(unsigned char)(b)] = 1,
#define X2(ty, a, b)    [(unsigned char)(b)] = 1,
    LEX_MULTI_OP_MAP(X2, X3)
#undef X2
#undef X3
};
#pragma GCC diagnostic pop

int lexer_operator_len(const char *s, TokType *ty) {
    int best = 0;
    TokType best_ty = 0;
    if (!s || !s[0] || !s[1]) return 0;
    if (!lex_multi_first[eigs_char_byte(s[0])]) return 0;
    if (!lex_multi_second[eigs_char_byte(s[1])]) return 0;
    for (size_t k = 0; k < sizeof LEX_MULTI_OPS / sizeof LEX_MULTI_OPS[0]; k++) {
        const char *op = LEX_MULTI_OPS[k].sp;
        int n = LEX_MULTI_OPS[k].len;
        if (op[0] != s[0]) continue;
        int i = 1;
        while (i < n && s[i] == op[i]) i++;
        if (i == n && n > best) {
            best = n;
            best_ty = LEX_MULTI_OPS[k].ty;
        }
    }
    if (best > 1 && ty) *ty = best_ty;
    return best > 1 ? best : 0;
}

/* Switch deliberately has no `default:` — -Wswitch (in -Wall) then warns
 * at compile time if a TokType is added without a placeholder here, which
 * is the load-bearing safety net for keeping the corpus stream and the
 * detokenizer in sync. */
const char* tok_base_string(TokType t) {
    switch (t) {
        case TOK_NUM:        return "0 ";
        case TOK_STR:        return "\"s\" ";
        case TOK_IDENT:      return "x ";
        case TOK_IS:         return "is ";
        case TOK_OF:         return "of ";
        case TOK_DEFINE:     return "define ";
        case TOK_AS:         return "as ";
        case TOK_IF:         return "if ";
        case TOK_ELSE:       return "else ";
        case TOK_ELIF:       return "elif ";
        case TOK_LOOP:       return "loop ";
        case TOK_WHILE:      return "while ";
        case TOK_RETURN:     return "return ";
        case TOK_AND:        return "and ";
        case TOK_OR:         return "or ";
        case TOK_NOT:        return "not ";
        case TOK_FOR:        return "for ";
        case TOK_IN:         return "in ";
        case TOK_NULL:       return "null ";
        case TOK_TRUE:       return "true ";
        case TOK_FALSE:      return "false ";
        case TOK_WHAT:       return "what ";
        case TOK_WHO:        return "who ";
        case TOK_WHEN:       return "when ";
        case TOK_WHERE:      return "where ";
        case TOK_WHY:        return "why ";
        case TOK_HOW:        return "how ";
        case TOK_PREV:       return "prev ";
        case TOK_AT:         return "at ";
        case TOK_CONVERGED:  return "converged ";
        case TOK_STABLE:     return "stable ";
        case TOK_IMPROVING:  return "improving ";
        case TOK_OSCILLATING:return "oscillating ";
        case TOK_DIVERGING:  return "diverging ";
        case TOK_CHAOTIC:    return "chaotic ";
        case TOK_EQUILIBRIUM:return "equilibrium ";
        case TOK_TRY:        return "try ";
        case TOK_CATCH:      return "catch ";
        case TOK_BREAK:      return "break ";
        case TOK_CONTINUE:   return "continue ";
        case TOK_IMPORT:     return "import ";
        case TOK_MATCH:      return "match ";
        case TOK_CASE:       return "case ";
        case TOK_UNOBSERVED: return "unobserved ";
        case TOK_REPORT:     return "report ";
        case TOK_REPORT_VALUE:return "report_value ";
        case TOK_LOCAL:      return "local ";
        case TOK_PLUS:       return "+ ";
        case TOK_MINUS:      return "- ";
        case TOK_STAR:       return "* ";
        case TOK_SLASH:      return "/ ";
        case TOK_SLASH_SLASH: return "// ";
        case TOK_SLASH_SLASH_EQ: return "//= ";
        case TOK_PERCENT:    return "% ";
        case TOK_LT:         return "< ";
        case TOK_GT:         return "> ";
        case TOK_LE:         return "<= ";
        case TOK_GE:         return ">= ";
        case TOK_EQ:         return "== ";
        case TOK_NE:         return "!= ";
        case TOK_ASSIGN:     return "= ";
        case TOK_LPAREN:     return "(";
        case TOK_RPAREN:     return ") ";
        case TOK_LBRACKET:   return "[";
        case TOK_RBRACKET:   return "] ";
        case TOK_COMMA:      return ", ";
        case TOK_COLON:      return ": ";
        case TOK_DOT:        return ".";
        case TOK_LBRACE:     return "{";
        case TOK_RBRACE:     return "} ";
        case TOK_PIPE:       return "|> ";
        case TOK_ARROW:      return "=> ";
        case TOK_AMP:        return "& ";
        case TOK_BITOR:      return "| ";
        case TOK_CARET:      return "^ ";
        case TOK_SHL:        return "<< ";
        case TOK_SHR:        return ">> ";
        case TOK_TILDE:      return "~ ";
        case TOK_PLUS_EQ:    return "+= ";
        case TOK_MINUS_EQ:   return "-= ";
        case TOK_STAR_EQ:    return "*= ";
        case TOK_SLASH_EQ:   return "/= ";
        case TOK_PERCENT_EQ: return "%= ";
        case TOK_AMP_EQ:     return "&= ";
        case TOK_BITOR_EQ:   return "|= ";
        case TOK_CARET_EQ:   return "^= ";
        case TOK_SHL_EQ:     return "<<= ";
        case TOK_SHR_EQ:     return ">>= ";
        case TOK_NEWLINE:    return "";
        case TOK_INDENT:     return "";
        case TOK_DEDENT:     return "";
        case TOK_EOF:        return "";
    }
    return "";
}

/* Step past one source byte inside a string literal or an f-string
 * interpolation. A physical newline there is still a physical line: advance
 * `line` and restart `col` (a byte offset) so every later token keeps its
 * true source position (#1251). */
#define LEX_STEP_IN_LITERAL() \
    do { if (*p == '\n') { line++; col = 0; } else col++; p++; } while (0)

/* `layout` is 0 for the spliced sub-lex of an f-string interpolation: the
 * text is an expression, never a block, so its newlines are plain whitespace
 * and its continuation lines carry no indentation meaning (#1337). */
static TokenList tokenize_at_line(const char *source, int initial_line, int initial_col,
                                  int layout, const char *caret_source) {
    TokenList tl = {0};

    /* Start of a fresh tokenize+parse pass (tokenize always runs first):
     * clear the captured first error so a consumer like the LSP sees only
     * this document's diagnostic. Nested f-string tokenization bumps
     * g_tokenize_depth, so only reset at the outermost pass. */
    if (g_tokenize_depth == 0) {
        g_first_error_code = "E002";
        g_first_error_line = 0;
        g_first_error_col = 0;
        g_first_error_len = 0;
        g_first_error_col_known = 0;
        g_first_error_msg[0] = '\0';
    }

    if (g_tokenize_depth >= MAX_TOKENIZE_DEPTH) {
        EIGS_DIAG("Error: f-string nesting too deep (max %d levels)\n", MAX_TOKENIZE_DEPTH);
        char msg[64];
        snprintf(msg, sizeof(msg), "f-string nesting too deep (max %d levels)",
                 MAX_TOKENIZE_DEPTH);
        lexer_error_at(caret_source, initial_line, initial_col, msg);
        /* Preserve the callers' error-list contract without reserving normal
         * token storage for a tokenizer invocation that will do no work. */
        tl.capacity = 1;
        tl.tokens = xmalloc_array(tl.capacity, sizeof(Token));
        tok_add(&tl, TOK_EOF, (EigsNum){0}, NULL, initial_line, initial_col);
        return tl;
    }
    g_tokenize_depth++;

    tl.capacity = INITIAL_TOKEN_CAPACITY;
    tl.tokens = xmalloc_array(tl.capacity, sizeof(Token));

    size_t depth_capacity = 0;
    int indent_stack[MAX_INDENT];
    int indent_top = 0;
    indent_stack[0] = 0;

    const char *p = source;
    int line = initial_line;
    int col = initial_col;
    int at_line_start = 1;
    int bracket_depth = 0;  /* inside [], {}, () — suppress newlines/indent */

    while (*p && !eigs_compile_exhausted()) {
        /* Keep room for trailing layout and EOF without a large resize
         * once a token array would consume the remaining allowance. */
        if (eigs_current && eigs_current->compile_remaining &&
            tl.capacity - tl.count <= MAX_INDENT + 2 &&
            EIGS_NARROW(size_t, tl.capacity) * 2 * sizeof(Token) >= eigs_current->compile_remaining &&
            tl.capacity > MAX_INDENT + 2) {
            eigs_current->compile_exhausted = 1;
            break;
        }
        /* Under a heap cap, check the next doubling of the token array
         * before it happens: one resize can be larger than the room. */
        if (tl.capacity - tl.count <= MAX_INDENT + 2 && eigs_current &&
            eigs_heap_compile_stop(EIGS_NARROW(size_t, tl.capacity) * sizeof(Token)))
            break;
        if (at_line_start && bracket_depth == 0 && layout) {
            int indent_bytes = 0;
            int spaces = eigs_measure_indent(p, &indent_bytes);
            /* #1343: `spaces` is indentation WIDTH; `col` is the token's BYTE
             * offset, which the LSP (utf-8 positions), the caret printer and
             * --lint --json all read. One byte, one col. */
            p += indent_bytes;
            col += indent_bytes;
            if (*p == '#') {
                int open_depth = indent_top;
                while (open_depth > 0 && indent_stack[open_depth] > spaces)
                    open_depth--;
                line_depth_set(&tl, &depth_capacity, line, -(open_depth + 2));
                while (*p && *p != '\n') { p++; col++; }
                if (*p == '\n') { p++; line++; col = 0; }
                continue;
            }
            /* #880: a CRLF blank line — swallow the CR so the '\n' below sees
             * an empty line rather than falling through to indent handling
             * with a stray carriage return as the first "real" character. */
            if (*p == '\r' && p[1] == '\n') p++;
            if (*p == '\n') {
                p++; line++; col = 0;
                continue;
            }
            if (*p == '\0') break;

            if (spaces > indent_stack[indent_top]) {
                if (indent_top >= MAX_INDENT - 1) {
                    EIGS_DIAG("Syntax error line %d: indent too deep (max %d levels)\n", line, MAX_INDENT);
                    char msg[64];
                    snprintf(msg, sizeof(msg), "indent too deep (max %d levels)",
                             MAX_INDENT);
                    lexer_error_at(caret_source, line, col, msg);
                    tl.indent_exceeded = 1;
                    break; /* no valid token stream can follow a missing INDENT */
                } else {
                    indent_top++;
                    indent_stack[indent_top] = spaces;
                    tok_add(&tl, TOK_INDENT, (EigsNum){0}, NULL, line, col);
                }
            } else {
                while (indent_top > 0 && spaces < indent_stack[indent_top]) {
                    indent_top--;
                    tok_add(&tl, TOK_DEDENT, (EigsNum){0}, NULL, line, col);
                }
                if (spaces != indent_stack[indent_top]) {
                    EIGS_DIAG("Syntax error line %d: indentation does not match any outer level\n", line);
                    lexer_error_at(caret_source, line, col,
                                   "indentation does not match any outer level");
                }
            }
            at_line_start = 0;
            line_depth_set(&tl, &depth_capacity, line, indent_top);
        }

        /* #880: EigenScript could not read a CRLF source file at all —
         * `eigenscript win.eigs` died with "unexpected character" on every
         * line, which also made the language server useless on any document
         * a Windows editor saved. The CR of a CRLF pair is skipped here so
         * the '\n' does the line break; a CR inside a string LITERAL is
         * untouched (that path scans its own bytes), so a program that
         * genuinely embeds one is unaffected. A lone CR as a line terminator
         * (classic Mac, pre-OS X) is deliberately not a line break. */
        if (*p == ' ' || *p == '\t' || (*p == '\r' && p[1] == '\n')) {
            p++; col++;
            continue;
        }

        if (*p == '#') {
            while (*p && *p != '\n') { p++; col++; }
            continue;
        }

        if (*p == '\n') {
            if (bracket_depth == 0 && layout) {
                if (tl.count > 0 && tl.tokens[tl.count-1].type != TOK_NEWLINE
                    && tl.tokens[tl.count-1].type != TOK_INDENT
                    && tl.tokens[tl.count-1].type != TOK_DEDENT) {
                    tok_add(&tl, TOK_NEWLINE, (EigsNum){0}, NULL, line, col);
                }
                at_line_start = 1;
            }
            p++; line++; col = 0;
            continue;
        }

        int tok_col = col;  /* save column at start of token */
        int tok_line = line;  /* a string literal may end on a later line */

        /* f-string: f"hello {expr}" expands to ("hello " + (str of (expr))) */
        if (*p == 'f' && *(p+1) == '"') {
            const char *literal_start = p;
            p += 2; col += 2; /* skip f" */
            strbuf buf;
            strbuf_init(&buf);
            int has_segments = 0;
            int fstr_scan_too_deep = 0;
            /* Wrap the entire concatenation in outer parens so the resulting
             * expression binds as one primary. Without this, `eval of f"..."`
             * parses as `(eval of <first-segment>) + <rest>` because `of`'s
             * RHS only consumes a unary-or-tighter expression. */
            tok_add_synth(&tl, TOK_LPAREN, NULL, tok_line, tok_col);

            while (*p && *p != '"') {
                if (*p == '\\') {
                    p = lex_string_escape(p, &buf, 1, caret_source, &line, &col);
                    continue;
                }
                if (*p == '{') {
                    /* Emit accumulated literal and + operator */
                    if (buf.len > 0 || !has_segments) {
                        if (has_segments) tok_add_synth(&tl, TOK_PLUS, NULL, tok_line, tok_col);
                        tok_add_len(&tl, TOK_STR, (EigsNum){0}, buf.data, buf.len, tok_line, tok_col);
                        tl.tokens[tl.count - 1].synth = 1;
                        has_segments = 1;
                    }
                    buf.len = 0;
                    buf.data[0] = '\0';
                    int expr_col = col + 1;
                    p++; col++; /* skip { */

                    /* Emit: + (_#fstr of (expr)). #1322: the conversion is
                     * called through EIGS_FSTR_CONV_NAME, a reserved name no
                     * user source can spell (it contains `#`), bound at
                     * startup to builtin_str. Calling `str` by name let any
                     * user binding of `str` hijack every f-string in scope.
                     * Chosen over a dedicated opcode (option b): same
                     * guarantee, no JIT/trace/AOT opcode ABI to extend. */
                    if (has_segments) tok_add_synth(&tl, TOK_PLUS, NULL, line, col);
                    else has_segments = 1;
                    tok_add_synth(&tl, TOK_LPAREN, NULL, line, col);
                    tok_add_synth(&tl, TOK_IDENT, EIGS_FSTR_CONV_NAME, line, col);
                    tok_add_synth(&tl, TOK_OF, NULL, line, col);
                    tok_add_synth(&tl, TOK_LPAREN, NULL, line, col);

                    /* Tokenize the expression inside braces. Its extent is
                     * decided by fstr_interp_end, the one scanner used at
                     * every nesting level (#1252/#1253): string literals,
                     * `#` comments and nested f-strings all hide braces. */
                    strbuf expr_buf;
                    strbuf_init(&expr_buf);
                    const char *expr_end = fstr_interp_end(p, 0, &fstr_scan_too_deep);
                    if (fstr_scan_too_deep) {
                        char msg[64];
                        snprintf(msg, sizeof(msg),
                                 "f-string nesting too deep (max %d levels)",
                                 MAX_TOKENIZE_DEPTH);
                        EIGS_DIAG("Error: %s\n", msg);
                        lexer_error_at(caret_source, tok_line, tok_col, msg);
                        strbuf_free(&expr_buf);
                        p = expr_end;
                        break;
                    }
                    int expr_line = line;
                    while (p < expr_end) {
                        strbuf_append_char(&expr_buf, *p);
                        LEX_STEP_IN_LITERAL();
                    }
                    if (*p == '}') { p++; col++; }
                    else {
                        EIGS_DIAG("Syntax error line %d: unterminated f-string expression\n", tok_line);
                        lexer_error_at(caret_source, tok_line, tok_col,
                                       "unterminated f-string expression");
                    }

                    /* Tokenize the inner expression and splice tokens in */
                    TokenList inner = tokenize_at_line(expr_buf.data, expr_line, expr_col, 0,
                                                       caret_source);
                    strbuf_free(&expr_buf);
                    for (int ti = 0; ti < inner.count; ti++) {
                        if (inner.tokens[ti].type == TOK_EOF) break;
                        /* Layout tokens from the sub-lex are meaningless
                         * inside a spliced expression — a leading space in
                         * `f"{ x }"` used to lex as line-start INDENT and
                         * break the parse (#334). */
                        if (inner.tokens[ti].type == TOK_NEWLINE ||
                            inner.tokens[ti].type == TOK_INDENT ||
                            inner.tokens[ti].type == TOK_DEDENT) continue;
                        /* Keep the inner token's own source position and
                         * span: it IS source text (#1244 — splicing it at
                         * the post-`}` column sent LSP rename edits onto
                         * the closing quote). */
                        Token *it = &inner.tokens[ti];
                        tok_add_len(&tl, it->type, it->number, it->str_val, it->str_len, it->line, it->col);
                        tl.tokens[tl.count - 1].len = it->len;
                        tl.tokens[tl.count - 1].synth = it->synth;
                    }
                    free_tokenlist(&inner);

                    tok_add_synth(&tl, TOK_RPAREN, NULL, line, col);
                    tok_add_synth(&tl, TOK_RPAREN, NULL, line, col);
                    continue;
                }
                strbuf_append_char(&buf, *p);
                LEX_STEP_IN_LITERAL();
            }
            /* Emit trailing literal */
            if (buf.len > 0) {
                if (has_segments) tok_add_synth(&tl, TOK_PLUS, NULL, tok_line, tok_col);
                tok_add_len(&tl, TOK_STR, (EigsNum){0}, buf.data, buf.len, tok_line, tok_col);
                tl.tokens[tl.count - 1].synth = 1;
            } else if (!has_segments) {
                /* empty f-string: f"" */
                tok_add_synth(&tl, TOK_STR, "", tok_line, tok_col);
            }
            /* Close the outer wrapper paren */
            tok_add_synth(&tl, TOK_RPAREN, NULL, tok_line, tok_col);
            if (*p == '"') { p++; col++; }
            else if (!fstr_scan_too_deep) {
                EIGS_DIAG("Syntax error line %d: unterminated f-string\n", tok_line);
                lexer_error_at(caret_source, tok_line, tok_col, "unterminated f-string");
            }
            strbuf_free(&buf);
            if (layout) literal_span_add(&tl, EIGS_NARROW(size_t, literal_start - source),
                                         EIGS_NARROW(size_t, p - source));
            continue;
        }

        if (*p == '"') {
            const char *str_start = p;  /* includes the opening quote */
            p++; col++;
            strbuf buf;
            strbuf_init(&buf);
            while (*p && *p != '"') {
                if (*p == '\\') {
                    p = lex_string_escape(p, &buf, 0, caret_source, &line, &col);
                    continue;
                }
                strbuf_append_char(&buf, *p);
                LEX_STEP_IN_LITERAL();
            }
            if (*p == '"') { p++; col++; }
            else {
                EIGS_DIAG("Syntax error line %d: unterminated string\n", tok_line);
                lexer_error_at(caret_source, tok_line, tok_col, "unterminated string");
            }
            tok_add_len(&tl, TOK_STR, (EigsNum){0}, buf.data, buf.len, tok_line, tok_col);
            tl.tokens[tl.count - 1].len = EIGS_NARROW(int, p - str_start);  /* true source span */
            if (layout) literal_span_add(&tl, EIGS_NARROW(size_t, str_start - source),
                                         EIGS_NARROW(size_t, p - source));
            strbuf_free(&buf);
            continue;
        }

        if (isdigit(*p) || (*p == '.' && isdigit(*(p+1)))) {
            const char *num_start = p;
            /* Hex is parsed here rather than by strtod, whose hex-float
             * grammar is wider than ours and absent from mini_strtod. */
            if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
                if (hex_digit_value(eigs_char_byte(p[2])) >= 0) {
                    int64_t value;
                    p += 2;
                    int fits = eigs_scan_hex(&p, NULL, 0, &value);
                    col += EIGS_NARROW(int, p - num_start);
                    if (!fits) {
                        char msg[160];
                        snprintf(msg, sizeof(msg), "hex integer exceeds 64 bits: %.*s%s",
                                 p - num_start > 120 ? 120 : EIGS_NARROW(int, p - num_start),
                                 num_start, p - num_start > 120 ? "..." : "");
                        EIGS_DIAG("Syntax error line %d:%d: %s\n", line, tok_col + 1, msg);
                        int len = EIGS_NARROW(int, p - num_start);
                        lexer_error_span(caret_source, line, tok_col, len, msg);
                        /* A recovery operand prevents a second parser error.
                         * Keep its span so the LSP won't hover a nearby token. */
                        tok_add(&tl, TOK_NULL, (EigsNum){0}, NULL, line, tok_col);
                        tl.tokens[tl.count - 1].len = len;
                        continue;
                    }
                    EigsNum number = { .is_int = 1, .value.i64 = value };
                    tok_add(&tl, TOK_NUM, number, NULL, line, tok_col);
                    tl.tokens[tl.count - 1].len = EIGS_NARROW(int, p - num_start);
                    continue;
                }
                /* A hex prefix without a digit lexes as `0` followed by
                 * invalid suffix tokens, on hosted and freestanding builds. */
                EigsNum zero = { .is_int = 1, .value.i64 = 0 };
                tok_add(&tl, TOK_NUM, zero, NULL, line, tok_col);
                tl.tokens[tl.count - 1].len = 1;
                p++; col++;
                continue;
            }
            char *end;
            double f = strtod(p, &end);
            EigsNum number = { .is_int = 0, .value.f64 = f };
            /* strtod determines the existing decimal grammar/span. Only a
             * digits-only token can be an int: `3.0` and `1e3` stay floats.
             * Parse the integer independently, so no double rounding occurs
             * above 2^53, and fall back to the float on decimal overflow. */
            int64_t integer = 0;
            int fits = 1;
            for (const char *q = p; q < end; q++) {
                if (*q < '0' || *q > '9' ||
                    integer > (INT64_MAX - (*q - '0')) / 10) {
                    fits = 0;
                    break;
                }
                integer = integer * 10 + (*q - '0');
            }
            if (fits) {
                number.is_int = 1;
                number.value.i64 = integer;
            }
            col += EIGS_NARROW(int, end - p);
            p = end;
            tok_add(&tl, TOK_NUM, number, NULL, line, tok_col);
            tl.tokens[tl.count - 1].len = EIGS_NARROW(int, end - num_start);
            continue;
        }

        if (isalpha(*p) || *p == '_') {
            /* #305: grow the identifier into a strbuf (like string literals)
             * instead of a fixed 256-byte stack array. The old cap silently
             * stopped at 255 chars WITHOUT consuming the rest, so the tail was
             * re-lexed as a second token — splitting one over-long identifier
             * into several. A strbuf lexes it as a single token of any length. */
            strbuf buf;
            strbuf_init(&buf);
            while (isalnum(*p) || *p == '_') {
                strbuf_append_char(&buf, *p++);
                col++;
            }
            TokType tt = keyword_type(buf.data);
            tok_add(&tl, tt, (EigsNum){0}, buf.data, line, tok_col);
            strbuf_free(&buf);
            continue;
        }

        if (lex_multi_first[eigs_char_byte(*p)] &&
            p[1] && lex_multi_second[eigs_char_byte(p[1])]) {
            TokType op_ty = 0;
            int op_n = lexer_operator_len(p, &op_ty);
            if (op_n > 1) {
                tok_add(&tl, op_ty, (EigsNum){0}, NULL, line, tok_col);
                p += op_n;
                col += op_n;
                continue;
            }
        }

        switch (*p) {
            case '+': tok_add(&tl, TOK_PLUS, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '-': tok_add(&tl, TOK_MINUS, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '*': tok_add(&tl, TOK_STAR, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '/': tok_add(&tl, TOK_SLASH, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '%': tok_add(&tl, TOK_PERCENT, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '(': tok_add(&tl, TOK_LPAREN, (EigsNum){0}, NULL, line, tok_col); p++; col++; bracket_depth++; break;
            case ')': tok_add(&tl, TOK_RPAREN, (EigsNum){0}, NULL, line, tok_col); p++; col++; if (bracket_depth > 0) bracket_depth--; break;
            case '[': tok_add(&tl, TOK_LBRACKET, (EigsNum){0}, NULL, line, tok_col); p++; col++; bracket_depth++; break;
            case ']': tok_add(&tl, TOK_RBRACKET, (EigsNum){0}, NULL, line, tok_col); p++; col++; if (bracket_depth > 0) bracket_depth--; break;
            case '{': tok_add(&tl, TOK_LBRACE, (EigsNum){0}, NULL, line, tok_col); p++; col++; bracket_depth++; break;
            case '}': tok_add(&tl, TOK_RBRACE, (EigsNum){0}, NULL, line, tok_col); p++; col++; if (bracket_depth > 0) bracket_depth--; break;
            case ',': tok_add(&tl, TOK_COMMA, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case ':': tok_add(&tl, TOK_COLON, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '.': tok_add(&tl, TOK_DOT, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '<': tok_add(&tl, TOK_LT, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '>': tok_add(&tl, TOK_GT, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '!':
                EIGS_DIAG("Syntax error line %d: expected '!=' after '!'\n", line);
                lexer_error_at(caret_source, line, tok_col, "expected '!=' after '!'");
                p++; col++;
                break;
            case '=': tok_add(&tl, TOK_ASSIGN, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '|': tok_add(&tl, TOK_BITOR, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '&': tok_add(&tl, TOK_AMP, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '^': tok_add(&tl, TOK_CARET, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            case '~': tok_add(&tl, TOK_TILDE, (EigsNum){0}, NULL, line, tok_col); p++; col++; break;
            default:
                {
                    /* Spell the offending byte, never echo it (#1048). A byte
                     * >= 0x80 is one piece of a multi-byte character, so
                     * quoting it raw put half a UTF-8 sequence into the error
                     * message — which `--lint --json` and the LSP then publish
                     * as a payload strict decoders reject. `\xNN` says which
                     * byte it was and is ASCII on every channel. */
                    unsigned char bad = eigs_char_byte(*p);
                    char shown[8];
                    if (bad >= 0x20 && bad < 0x7F) {
                        shown[0] = eigs_byte_char(EIGS_NARROW(unsigned char, bad)); shown[1] = '\0';
                    } else {
                        snprintf(shown, sizeof(shown), "\\x%02x", bad);
                    }
                    char m[64];
                    snprintf(m, sizeof(m), "unexpected character '%s'", shown);
                    EIGS_DIAG("Syntax error line %d: unexpected character '%s'\n", line, shown);
                    lexer_error_at(caret_source, line, tok_col, m);
                }
                p++; col++;
                break;
        }
    }

    while (indent_top > 0) {
        tok_add(&tl, TOK_DEDENT, (EigsNum){0}, NULL, line, col);
        indent_top--;
    }

    if (tl.count > 0 && tl.tokens[tl.count-1].type != TOK_NEWLINE) {
        tok_add(&tl, TOK_NEWLINE, (EigsNum){0}, NULL, line, col);
    }
    tok_add(&tl, TOK_EOF, (EigsNum){0}, NULL, line, col);

    g_tokenize_depth--;
    if (layout) resolve_comment_depths(&tl);
    return tl;
}

TokenList tokenize(const char *source) {
    /* Each unit starts without an earlier unit's heap-cap stop. */
    if (!eigs_current) return tokenize_at_line(source, 1, 0, 1, source);
    eigs_current->compile_heap_stop = 0;
    eigs_current->front_end_depth++;
    TokenList tl = tokenize_at_line(source, 1, 0, 1, source);
    eigs_current->front_end_depth--;
    return tl;
}
