/*
 * EigenScript formatter — line-based source formatter.
 * Applies consistent indentation, operator spacing, and whitespace rules.
 *
 * Strategy: consume the lexer's literal spans and layout depths, normalize
 * each real block level to four spaces, and apply spacing only outside
 * literal bytes.
 */

#include "eigenscript.h"
#include "fsutil.h"
#include "state.h"

#define FMT_PLACEHOLDER_STEM "EIGSFMTOPAQUE"
#define FMT_PLACEHOLDER_PREFIX_SIZE \
    (sizeof(FMT_PLACEHOLDER_STEM) + sizeof(size_t) * CHAR_BIT + 1)
#define FMT_PLACEHOLDER_SIZE \
    (FMT_PLACEHOLDER_PREFIX_SIZE + sizeof(int) * CHAR_BIT + 1)

/* ---- helpers ---- */

/* True if s[i] (a '+' or '-') is the sign of a numeric literal's exponent, as
 * in 1.5e+10, where treating it as an operator would corrupt the literal.
 *
 * Requires a digit run (with at most one '.') before the 'e', not itself
 * preceded by an identifier character, and a digit after the sign — so `1.5e+1`
 * is an exponent while `a1e+1` (an identifier plus an operator) is not. */
static int is_exponent_sign(const char *s, int len, int i) {
    if (s[i] != '+' && s[i] != '-') return 0;
    if (i < 2 || i + 1 >= len) return 0;
    if (s[i - 1] != 'e' && s[i - 1] != 'E') return 0;
    if (!isdigit(eigs_char_byte(s[i + 1]))) return 0;

    int j = i - 2;
    int seen_digit = 0, seen_dot = 0;
    while (j >= 0) {
        if (isdigit(eigs_char_byte(s[j]))) { seen_digit = 1; j--; }
        else if (s[j] == '.' && !seen_dot) { seen_dot = 1; j--; }
        else break;
    }
    if (!seen_digit) return 0;
    if (j >= 0 && (isalnum(eigs_char_byte(s[j])) || s[j] == '_')) return 0;
    return 1;
}

/* Fix operator spacing on a literal-free source fragment.  Literal ranges are
 * supplied by the lexer and never enter this function. */
static void fix_spacing(const char *line, strbuf *out) {
    int len = EIGS_NARROW(int, strlen(line));
    if (len == 0) return;

    /* Work on a mutable copy */
    char *buf = xmalloc(len + 1);
    memcpy(buf, line, len + 1);

    /* First pass: collapse multiple spaces to single space (outside strings)
     * and ensure space after # in comments. */
    strbuf tmp;
    strbuf_init(&tmp);
    int in_comment = 0;

    for (int i = 0; i < len; i++) {
        if (in_comment) {
            strbuf_append_char(&tmp, buf[i]);
            continue;
        }
        if (buf[i] == '#') {
            in_comment = 1;
            strbuf_append_char(&tmp, '#');
            if (i + 1 < len && buf[i + 1] != ' ' && buf[i + 1] != '\0') {
                strbuf_append_char(&tmp, ' ');
            }
            continue;
        }
        /* Collapse multiple spaces */
        if (buf[i] == ' ' && tmp.len > 0 && tmp.data[tmp.len - 1] == ' ') {
            continue;
        }
        strbuf_append_char(&tmp, buf[i]);
    }
    free(buf);

    /* Second pass: fix comma and bracket spacing */
    strbuf tmp2;
    strbuf_init(&tmp2);
    in_comment = 0;
    const char *s = tmp.data;
    len = EIGS_NARROW(int, tmp.len);

    for (int i = 0; i < len; i++) {
        if (in_comment) {
            strbuf_append_char(&tmp2, s[i]);
            continue;
        }
        if (s[i] == '#') { in_comment = 1; strbuf_append_char(&tmp2, s[i]); continue; }

        /* No space before comma */
        if (s[i] == ',') {
            while (tmp2.len > 0 && tmp2.data[tmp2.len - 1] == ' ') {
                tmp2.len--;
                tmp2.data[tmp2.len] = '\0';
            }
            strbuf_append_char(&tmp2, ',');
            if (i + 1 < len && s[i + 1] != ' ' && s[i + 1] != '\0') {
                strbuf_append_char(&tmp2, ' ');
            }
            continue;
        }

        /* No space inside brackets/parens at open */
        if ((s[i] == '(' || s[i] == '[' || s[i] == '{') && i + 1 < len && s[i + 1] == ' ') {
            strbuf_append_char(&tmp2, s[i]);
            i++; /* skip the space */
            while (i + 1 < len && s[i + 1] == ' ') i++;
            continue;
        }

        /* No space inside brackets/parens at close */
        if (s[i] == ')' || s[i] == ']' || s[i] == '}') {
            while (tmp2.len > 0 && tmp2.data[tmp2.len - 1] == ' ') {
                tmp2.len--;
                tmp2.data[tmp2.len] = '\0';
            }
            strbuf_append_char(&tmp2, s[i]);
            continue;
        }

        strbuf_append_char(&tmp2, s[i]);
    }

    /* Third pass: fix symbolic operator spacing (==, !=, <=, >=, <, >, +, *, /, %) */
    strbuf tmp3;
    strbuf_init(&tmp3);
    in_comment = 0;
    s = tmp2.data;
    len = EIGS_NARROW(int, tmp2.len);

    for (int i = 0; i < len; i++) {
        if (in_comment) {
            strbuf_append_char(&tmp3, s[i]);
            continue;
        }
        if (s[i] == '#') { in_comment = 1; strbuf_append_char(&tmp3, s[i]); continue; }

        /* Multi-char operators, copied whole from the source. The length is
         * the lexer's; a spelling only the single-char branches know gets a
         * space inside it (#729). */
        {
            int oplen = lexer_operator_len(s + i, NULL);
            if (oplen > 1) {
                if (tmp3.len > 0 && tmp3.data[tmp3.len - 1] != ' ')
                    strbuf_append_char(&tmp3, ' ');
                strbuf_append_n(&tmp3, s + i, oplen);
                i += oplen - 1;
                if (i + 1 < len && s[i + 1] != ' ')
                    strbuf_append_char(&tmp3, ' ');
                continue;
            }
        }
        /* Single-char < > */
        if (s[i] == '<' || s[i] == '>') {
            if (tmp3.len > 0 && tmp3.data[tmp3.len - 1] != ' ')
                strbuf_append_char(&tmp3, ' ');
            strbuf_append_char(&tmp3, s[i]);
            if (i + 1 < len && s[i + 1] != ' ' && s[i + 1] != '=')
                strbuf_append_char(&tmp3, ' ');
            continue;
        }
        /* Arithmetic: +, *, /, % */
        if (s[i] == '+' || s[i] == '*' || s[i] == '/' || s[i] == '%') {
            /* ...but the '+' of 1.5e+10 is part of the literal, not an operator */
            if (is_exponent_sign(s, len, i)) {
                strbuf_append_char(&tmp3, s[i]);
                continue;
            }
            if (tmp3.len > 0 && tmp3.data[tmp3.len - 1] != ' ')
                strbuf_append_char(&tmp3, ' ');
            strbuf_append_char(&tmp3, s[i]);
            if (i + 1 < len && s[i + 1] != ' ')
                strbuf_append_char(&tmp3, ' ');
            continue;
        }

        strbuf_append_char(&tmp3, s[i]);
    }

    strbuf_append_n(out, tmp3.data, tmp3.len);

    strbuf_free(&tmp);
    strbuf_free(&tmp2);
    strbuf_free(&tmp3);
}

/* Strip trailing whitespace from a strbuf */
static void strip_trailing_ws(strbuf *b) {
    while (b->len > 0 && (b->data[b->len - 1] == ' ' || b->data[b->len - 1] == '\t')) {
        b->len--;
        b->data[b->len] = '\0';
    }
}

/* Choose a placeholder namespace without retrying whole-source searches.
 * An N-byte source has at most N candidate starts, so N+1 occupancy slots
 * guarantee a free nonce.  Parsing every candidate in one pass keeps an
 * attacker-controlled run of marker strings linear in the document size. */
static void select_placeholder_prefix(const char *source, size_t source_len,
                                      char *prefix, size_t prefix_size) {
    static const char stem[] = FMT_PLACEHOLDER_STEM;
    const size_t stem_len = sizeof(stem) - 1;
    unsigned char *occupied = xcalloc_array(source_len + 1, 1);

    for (size_t i = 0; i < source_len; i++) {
        size_t remaining = source_len - i;
        if (remaining < stem_len + 2 || memcmp(source + i, stem, stem_len) != 0)
            continue;

        size_t pos = i + stem_len;
        size_t nonce = 0;
        int in_range = 1;
        if (source[pos] < '0' || source[pos] > '9') continue;
        do {
            size_t digit = EIGS_NARROW(size_t, source[pos] - '0');
            if (in_range) {
                if (nonce > (source_len - digit) / 10) in_range = 0;
                else nonce = nonce * 10 + digit;
            }
            pos++;
        } while (pos < source_len && source[pos] >= '0' && source[pos] <= '9');

        if (in_range && pos < source_len && source[pos] == 'Z')
            occupied[nonce] = 1;
    }

    size_t nonce = 0;
    while (nonce <= source_len && occupied[nonce]) nonce++;
    snprintf(prefix, prefix_size, "%s%zuZ", stem, nonce);
    free(occupied);
}

/* Format one physical line while treating every lexer-owned literal slice as
 * a single identifier.  Running fix_spacing once is important: commas and
 * operators need to see the atoms on both sides of a literal boundary. */
static void fix_spacing_with_literals(const char *source, size_t start, size_t end,
                                      const TokenList *tl, int first_span,
                                      const char *placeholder_prefix, strbuf *out) {
    strbuf masked;
    strbuf_init(&masked);
    size_t pos = start;
    int si = first_span;

    while (pos < end) {
        while (si < tl->literal_count && tl->literal_spans[si].end <= pos) si++;
        if (si < tl->literal_count && tl->literal_spans[si].start <= pos &&
            pos < tl->literal_spans[si].end) {
            size_t stop = tl->literal_spans[si].end < end ?
                tl->literal_spans[si].end : end;
            char placeholder[FMT_PLACEHOLDER_SIZE];
            snprintf(placeholder, sizeof(placeholder), "%s%08d", placeholder_prefix, si);
            strbuf_append_n(&masked, placeholder, strlen(placeholder));
            pos = stop;
        } else {
            size_t stop = end;
            if (si < tl->literal_count && tl->literal_spans[si].start < stop)
                stop = tl->literal_spans[si].start;
            strbuf_append_n(&masked, source + pos, stop - pos);
            pos = stop;
        }
    }

    strbuf fixed;
    strbuf_init(&fixed);
    fix_spacing(masked.data, &fixed);
    strip_trailing_ws(&fixed);

    pos = 0;
    while (pos < fixed.len) {
        int restored = 0;
        for (si = first_span; si < tl->literal_count &&
             tl->literal_spans[si].start < end; si++) {
            size_t literal_start = tl->literal_spans[si].start > start ?
                tl->literal_spans[si].start : start;
            size_t literal_end = tl->literal_spans[si].end < end ?
                tl->literal_spans[si].end : end;
            if (literal_start >= literal_end) continue;
            char placeholder[FMT_PLACEHOLDER_SIZE];
            snprintf(placeholder, sizeof(placeholder), "%s%08d", placeholder_prefix, si);
            size_t placeholder_len = strlen(placeholder);
            if (placeholder_len <= fixed.len - pos &&
                memcmp(fixed.data + pos, placeholder, placeholder_len) == 0) {
                strbuf_append_n(out, source + literal_start, literal_end - literal_start);
                pos += placeholder_len;
                restored = 1;
                break;
            }
        }
        if (!restored) strbuf_append_char(out, fixed.data[pos++]);
    }

    strbuf_free(&masked);
    strbuf_free(&fixed);
}

/* ---- Main formatter ---- */

/* Format EigenScript source text. Returns a malloc'd formatted string
 * (caller frees). Pure string→string with no I/O, so it is shared by the
 * CLI (--fmt) and the LSP formatting provider. */
char* format_source_string(const char *source) {
    EigsState *temporary_state = NULL;
    if (!eigs_current) {
        temporary_state = eigs_state_new();
        eigs_thread_attach(temporary_state);
    }
    int errors_before = g_parse_errors;
    TokenList tl = tokenize(source);
    if (g_parse_errors != errors_before) {
        free_tokenlist(&tl);
        if (temporary_state) { eigs_thread_detach(); eigs_state_destroy(temporary_state); }
        return NULL;              /* lexer already printed its precise error */
    }

    int line_count = 1;
    for (const char *p = source; *p; p++) if (*p == '\n') line_count++;
    int *depth = xcalloc_array(line_count, sizeof(*depth));
    unsigned char *continuation = xcalloc_array(line_count, 1);

    /* The lexer records the block stack depth when it accepts each physical
     * code line. A -1 row is a blank/literal line or a bracket continuation;
     * continuations deliberately retain their original leading whitespace. */
    for (int line = 0; line < line_count; line++) {
        int lexer_depth = line < tl.line_depth_count ? tl.line_depths[line] : -1;
        if (lexer_depth >= 0) depth[line] = lexer_depth;
        else continuation[line] = 1;
    }

    strbuf output;
    strbuf_init(&output);
    size_t off = 0;
    int line_no = 0, span_i = 0;
    size_t source_len = strlen(source);
    char placeholder_prefix[FMT_PLACEHOLDER_PREFIX_SIZE];
    select_placeholder_prefix(source, source_len, placeholder_prefix,
                              sizeof(placeholder_prefix));
    while (off < source_len) {
        size_t end = off;
        while (end < source_len && source[end] != '\n') end++;
        size_t content_end = end;
        while (span_i < tl.literal_count && tl.literal_spans[span_i].end <= off) span_i++;
        int starts_literal = span_i < tl.literal_count &&
            tl.literal_spans[span_i].start <= off && off < tl.literal_spans[span_i].end;
        /* Normalize CRLF only in source syntax.  A CR immediately before a
         * physical LF can also be literal data, and every byte in a
         * lexer-owned literal span is sacrosanct. */
        if (content_end > off && source[content_end - 1] == '\r') {
            size_t cr = content_end - 1;
            int cr_is_literal = 0;
            for (int i = span_i; i < tl.literal_count && tl.literal_spans[i].start <= cr; i++) {
                if (cr < tl.literal_spans[i].end) { cr_is_literal = 1; break; }
            }
            if (!cr_is_literal) content_end--;
        }

        size_t first = off;
        if (!starts_literal) while (first < content_end && (source[first] == ' ' || source[first] == '\t')) first++;
        int blank = first == content_end;
        if (blank && !starts_literal) {
            /* Physical lines are observable through `at <line>` and token
             * diagnostics.  Safe formatting therefore preserves every blank
             * line rather than treating repeated blanks as cosmetic. */
            strbuf_append_char(&output, '\n');
            off = end < source_len ? end + 1 : end;
            line_no++;
            continue;
        }

        int level = depth[line_no];

        /* Bracket continuations deliberately retain their original leading
         * whitespace.  Other code lines are normalized to four per lexer
         * block.  A physical line beginning inside a literal is all data. */
        if (!starts_literal) {
            if (continuation[line_no]) strbuf_append_n(&output, source + off, first - off);
            else for (int j = 0; j < level * 4; j++) strbuf_append_char(&output, ' ');
        }

        fix_spacing_with_literals(source, starts_literal ? off : first, content_end,
                                  &tl, span_i, placeholder_prefix, &output);
        strbuf_append_char(&output, '\n');

        off = end < source_len ? end + 1 : end;
        line_no++;
    }
    while (output.len > 1 && output.data[output.len - 1] == '\n' && output.data[output.len - 2] == '\n') {
        output.data[--output.len] = '\0';
    }
    if (!output.len || output.data[output.len - 1] != '\n') strbuf_append_char(&output, '\n');
    free(depth); free(continuation); free_tokenlist(&tl);
    if (temporary_state) { eigs_thread_detach(); eigs_state_destroy(temporary_state); }
    return strbuf_finish(&output);
}

#if !EIGENSCRIPT_FREESTANDING
/* Verify the current source through a writable descriptor, without truncation.
 * Recheck the input bytes before staging their replacement. */
static int fmt_check_source(int dir, const char *name, const char *source, size_t len,
                            struct stat *st) {
    int fd = openat(dir, name, O_RDWR | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno;
    int error = 0;
    if (fstat(fd, st) < 0) error = errno;
    else if (!S_ISREG(st->st_mode) || EIGS_NARROW(uintmax_t, st->st_size) != len) error = ESTALE;
    else if (st->st_nlink > 1) error = EMLINK;
    while (!error && len) {
        char buf[8192];
        ssize_t n = read(fd, buf, len < sizeof(buf) ? len : sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            error = errno;
        } else if (!n || memcmp(buf, source, EIGS_NARROW(size_t, n)) != 0) {
            error = ESTALE;
        } else {
            source += n;
            len -= EIGS_NARROW(size_t, n);
        }
    }
    close(fd);
    return error;
}

/* All names are relative to the same open directory, including cleanup. */
static int fmt_stage_output(int dir, const char *name, const struct stat *original,
                            const char *text, size_t len) {
    char temp[64];
    int fd = -1;
    for (unsigned i = 0; i < 1024; i++) {
        snprintf(temp, sizeof(temp), ".eigs-fmt-%ld-%u", (long)getpid(), i);
        fd = openat(dir, temp, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) return errno;
    }
    if (fd < 0) return EEXIST;

    int error = 0;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        error = errno;
        close(fd);
    } else {
        struct stat staged;
        if (fwrite(text, 1, len, fp) != len || fflush(fp) == EOF) {
            error = errno;
        } else if (fstat(fd, &staged) < 0 ||
                   ((staged.st_uid != original->st_uid || staged.st_gid != original->st_gid) &&
                    fchown(fd, original->st_uid, original->st_gid) < 0) ||
                   fchmod(fd, original->st_mode & 07777) < 0) {
            error = errno;
        }
        if (fclose(fp) == EOF && !error) error = errno;
    }
    if (!error && renameat(dir, temp, dir, name) < 0) error = errno;
    if (error) unlinkat(dir, temp, 0);
    return error;
}

static int fmt_replace_file(char *target, const char *source, size_t src_len,
                            const char *text, size_t len) {
    char *slash = strrchr(target, '/');
    *slash = '\0';
    int dir = open(*target ? target : "/", O_RDONLY | O_DIRECTORY);
    if (dir < 0) return errno;
    struct stat original;
    int error = fmt_check_source(dir, slash + 1, source, src_len, &original);
    if (!error) error = fmt_stage_output(dir, slash + 1, &original, text, len);
    close(dir);
    return error;
}
#endif

int eigenscript_fmt(const char *path, int write_mode) {
#if EIGENSCRIPT_FREESTANDING
    (void)path; (void)write_mode;
    return 1;   /* --fmt is a host-CLI tool; no filesystem here */
#else
    long src_size = 0;
    char *source = read_file_util(path, &src_size);
    if (!source) {
        fprintf(stderr, "Error: cannot read file '%s'\n", path);
        return 1;
    }

    char *formatted = format_source_string(source);
    int failed = 1;
    if (formatted) {
        size_t flen = strlen(formatted);
        int error = 0;
        if (write_mode) {
            if (flen != EIGS_NARROW(size_t, src_size) || memcmp(source, formatted, flen) != 0) {
                char *target = realpath(path, NULL);
                error = target ? fmt_replace_file(target, source, EIGS_NARROW(size_t, src_size), formatted, flen)
                               : errno;
                free(target);
            }
        } else if (fwrite(formatted, 1, flen, stdout) != flen || fflush(stdout) == EOF) {
            error = errno;
        }
        if (error)
            fprintf(stderr, "Error: cannot write to '%s': %s\n",
                    write_mode ? path : "stdout", strerror(error));
        failed = error != 0;
    }
    free(formatted);
    free(source);
    return failed;
#endif /* !EIGENSCRIPT_FREESTANDING */
}
