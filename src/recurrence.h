#ifndef EIGS_RECURRENCE_H
#define EIGS_RECURRENCE_H

/* Compiler side of the opt-in recurrence path. Inspect the complete body
 * after slot allocation. Borrow AST pointers only during compilation and
 * retain just the integer plan. Each walk is bounded by the plan order. */

static int rec_ident(const ASTNode *node, const char *name) {
    return node && node->type == AST_IDENT && !strcmp(node->data.ident.name, name);
}

static int rec_op(const ASTNode *node, const char *op) {
    return node && node->type == AST_BINOP && !node->data.binop.synth &&
           !strcmp(node->data.binop.op, op);
}

static int rec_literal(const ASTNode *node, int *out) {
    int neg = node && node->type == AST_UNARY && !strcmp(node->data.unary.op, "-");
    if (neg) node = node->data.unary.operand;
    if (!node || node->type != AST_NUM || !node->data.number.is_int) return 0;
    int64_t v = node->data.number.value.i64;
    if (v < 0 || v > INT_MAX) return 0;
    *out = EIGS_NARROW(int, neg ? -v : v);
    return 1;
}

static int rec_equals(const ASTNode *node, int expected) {
    int v;
    return rec_literal(node, &v) && v == expected;
}

/* Requiring the next fresh slot excludes reassignments, parameter writes
 * and by-name bindings. A local must never hide the recursive function. */
static int rec_local(const ASTNode *stmt, const EigsChunk *chunk, int slot,
                     const char *fn) {
    return stmt->type == AST_ASSIGN && stmt->data.assign.local_only &&
           slot < chunk->local_count && chunk->local_names[slot] &&
           !strcmp(stmt->data.assign.name, chunk->local_names[slot]) &&
           strcmp(stmt->data.assign.name, fn);
}

/* Each arm must return its value or set the same verified result slot. */
static const ASTNode *rec_value(const ASTNode *stmt, const char *dest) {
    if (!dest) return stmt->type == AST_RETURN ? stmt->data.ret.expr : NULL;
    if (stmt->type != AST_ASSIGN || stmt->data.assign.local_only ||
        strcmp(stmt->data.assign.name, dest)) return NULL;
    return stmt->data.assign.expr;
}

typedef struct {
    ASTNode *const *body;
    int count;
    const char *dest;
} RecUpdate;

/* Lower contiguous seeds 0 through k-1 and leave the entire remaining
 * block for arithmetic validation. No arm or statement may be skipped. */
static int rec_branches(const ASTNode *def, const EigsChunk *chunk,
                        RecurrencePlan *plan, RecUpdate *update) {
    const char *n = def->data.func.params[0];
    ASTNode *const *body = def->data.func.body;
    int count = def->data.func.body_count;

    /* Compact identity seeds followed by an unconditional return. */
    if (count == 2) {
        const ASTNode *arm = body[0];
        if (arm->type != AST_IF || arm->data.cond.if_count != 1 ||
            arm->data.cond.else_count != 0) return 0;
        const ASTNode *cond = arm->data.cond.cond;
        int last;
        if (!rec_op(cond, "<=") || !rec_ident(cond->data.binop.left, n) ||
            !rec_literal(cond->data.binop.right, &last) || last < 1 || last > 3 ||
            !rec_ident(rec_value(arm->data.cond.if_body[0], NULL), n)) return 0;
        plan->order = last + 1;
        for (int i = 0; i <= last; i++) plan->seed[i] = i;
        update->body = body + 1;
        update->count = 1;
        return 1;
    }

    if (count == 3) {
        if (!rec_local(body[0], chunk, 1, def->data.func.name) ||
            !rec_equals(body[0]->data.assign.expr, 0)) return 0;
        update->dest = body[0]->data.assign.name;
        if (!rec_ident(rec_value(body[2], NULL), update->dest)) return 0;
        body++;
    } else if (count != 1) return 0;

    const ASTNode *arm = body[0];
    if (arm->type == AST_MATCH) {
        int k = arm->data.match.case_count - 1;
        if (k < 2 || k > 4 || !rec_ident(arm->data.match.expr, n) ||
            arm->data.match.patterns[k] != NULL) return 0;
        for (int i = 0; i < k; i++) {
            if (!rec_equals(arm->data.match.patterns[i], i) ||
                arm->data.match.body_counts[i] != 1 ||
                !rec_literal(rec_value(arm->data.match.bodies[i][0], update->dest),
                             &plan->seed[i])) return 0;
        }
        plan->order = k;
        update->body = arm->data.match.bodies[k];
        update->count = arm->data.match.body_counts[k];
        return 1;
    }

    /* elif is represented as an if alone in the preceding else block. */
    while (arm->type == AST_IF) {
        int i = plan->order;
        const ASTNode *cond = arm->data.cond.cond;
        if (i >= 4 || arm->data.cond.if_count != 1 ||
            !rec_op(cond, "=") || !rec_ident(cond->data.binop.left, n) ||
            !rec_equals(cond->data.binop.right, i) ||
            !rec_literal(rec_value(arm->data.cond.if_body[0], update->dest),
                         &plan->seed[i])) return 0;
        plan->order++;
        update->body = arm->data.cond.else_body;
        update->count = arm->data.cond.else_count;
        if (update->count != 1) break;
        arm = update->body[0];
    }
    return plan->order >= 2;
}

/* Accept only optional literal weights on direct self calls at n - lag. */
static int rec_term(const ASTNode *term, const char *fn, const char *n,
                    int lag, int *weight) {
    *weight = 1;
    if (rec_op(term, "*")) {
        if (!rec_literal(term->data.binop.left, weight)) return 0;
        term = term->data.binop.right;
    }
    if (!term || term->type != AST_RELATION ||
        !rec_ident(term->data.relation.left, fn)) return 0;
    const ASTNode *arg = term->data.relation.right;
    return rec_op(arg, "-") && rec_ident(arg->data.binop.left, n) &&
           rec_equals(arg->data.binop.right, lag);
}

/* Peel a left-associated sum without flattening or reordering additions.
 * Index zero holds the optional bias + slope * n prefix. */
static int rec_update(const ASTNode *def, const EigsChunk *chunk,
                      RecurrencePlan *plan, const RecUpdate *update) {
    int k = plan->order;
    int count = update->count;
    int first_slot = update->dest ? 2 : 1;
    if (count < 1 || count > k + 2 ||
        chunk->local_count != first_slot + count - 1) return 0;
    const char *fn = def->data.func.name;
    const char *n = def->data.func.params[0];
    const ASTNode *sum = rec_value(update->body[count - 1], update->dest);
    const ASTNode *terms[5];
    for (int lag = k; lag >= 1; lag--) {
        if (rec_op(sum, "+")) {
            terms[lag] = sum->data.binop.right;
            sum = sum->data.binop.left;
        } else {
            if (lag != 1) return 0;
            terms[lag] = sum;
            sum = NULL;
        }
    }
    terms[0] = sum;

    /* Local form must name every term exactly once in definition order.
     * Substitute just one level. All right sides face the same checks as
     * inline expressions, so even a discarded effect rejects the plan. */
    if (count > 1) {
        int first = terms[0] ? 0 : 1;
        if (count - 1 != k + 1 - first) return 0;
        for (int i = 0; i < count - 1; i++) {
            const ASTNode *stmt = update->body[i];
            if (!rec_local(stmt, chunk, first_slot + i, fn) ||
                !rec_ident(terms[first + i], stmt->data.assign.name)) return 0;
            terms[first + i] = stmt->data.assign.expr;
        }
    }
    if (terms[0]) {
        if (!rec_op(terms[0], "+") ||
            !rec_literal(terms[0]->data.binop.left, &plan->bias)) return 0;
        const ASTNode *product = terms[0]->data.binop.right;
        if (!rec_op(product, "*") || !rec_literal(product->data.binop.left, &plan->slope) ||
            !rec_ident(product->data.binop.right, n)) return 0;
    }
    for (int lag = 1; lag <= k; lag++)
        if (!rec_term(terms[lag], fn, n, lag, &plan->weight[lag - 1])) return 0;
    return 1;
}

/* Keep the temporary arrays off recursive compiler frames. The caller
 * supplies a zeroed plan and discards it on any mismatch. */
static __attribute__((noinline)) int recurrence_analyze(const ASTNode *def,
                                                       const EigsChunk *chunk,
                                                       RecurrencePlan *out) {
    if (def->type != AST_FUNC || def->data.func.param_count != 1 ||
        def->data.func.first_default != 1 ||
        (def->data.func.param_defaults && def->data.func.param_defaults[0]) ||
        !strcmp(def->data.func.name, def->data.func.params[0]) ||
        !chunk->local_count || !chunk->local_names[0] ||
        strcmp(chunk->local_names[0], def->data.func.params[0])) return 0;
    RecUpdate update = {0};
    return rec_branches(def, chunk, out, &update) && rec_update(def, chunk, out, &update);
}

#endif
