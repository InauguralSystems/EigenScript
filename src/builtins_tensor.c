/*
 * EigenScript tensor builtins.
 * Extracted from builtins.c as part of the v0.8.0 reorganization.
 * All builtin_tensor_* functions plus their private helpers live here.
 * Registered via register_builtins in builtins.c.
 */

#include "eigenscript.h"
#include "builtins_internal.h"
#include "vm.h"
#include "trace.h"

/* TRACE_NONDET_RET lives in trace.h. */

/* Forward decls for helpers shared with the allocation/observer machinery. */

/* Shared double-precision tensor kernels for the core tensor builtins and the
 * autograd rules. NE_TENSOR_TILE_SIZE is the cache tile of the tiled kernels. */
#define NE_TENSOR_TILE_SIZE 32

void ne_softmax_buf(double *data, int64_t rows, int64_t cols) {
    for (int64_t i = 0; i < rows; i++) {
        double *row = data + i * cols;
        if (cols <= 0) continue;
        double max_val = row[0];
        for (int64_t j = 1; j < cols; j++) {
            if (row[j] > max_val) max_val = row[j];
        }
        double sum = 0.0;
        for (int64_t j = 0; j < cols; j++) {
            row[j] = exp(row[j] - max_val);
            sum += row[j];
        }
        for (int64_t j = 0; j < cols; j++) {
            row[j] /= sum;
        }
    }
}

/* #2444: keep the logits until the final subtraction. Taking log of a
 * normalized probability loses finite tails when exp underflows to zero. */
static void ne_log_softmax_buf(double *data, int64_t rows, int64_t cols) {
    for (int64_t i = 0; i < rows; i++) {
        double *row = data + i * cols;
        if (cols <= 0) continue;
        double max_val = row[0];
        for (int64_t j = 1; j < cols; j++) {
            if (row[j] > max_val) max_val = row[j];
        }
        double sum = 0.0;
        for (int64_t j = 0; j < cols; j++) sum += exp(row[j] - max_val);
        double log_sum = log(sum);
        for (int64_t j = 0; j < cols; j++) row[j] = (row[j] - max_val) - log_sum;
    }
}

/* #1131: each product must round to binary64 before accumulation. Fusing
 * the multiply-add changes finite rounding and turns inf + (-inf) into inf
 * when the second product would overflow, bypassing matmul's NaN guard.
 * Keep this policy at the shared kernels for every build/storage road and
 * all three transpose forms. GCC uses scoped optimization options; Clang's
 * contract pragma is scoped to each function body below. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC push_options
#pragma GCC optimize ("fp-contract=off")
#endif

void ne_matmul_buf(
    double *a, int64_t m, int64_t k,
    double *b, int64_t n,
    double *out
) {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    memset(out, 0, m * n * sizeof(double));
    for (int64_t i0 = 0; i0 < m; i0 += NE_TENSOR_TILE_SIZE) {
        for (int64_t j0 = 0; j0 < n; j0 += NE_TENSOR_TILE_SIZE) {
            for (int64_t k0 = 0; k0 < k; k0 += NE_TENSOR_TILE_SIZE) {
                int64_t i_end = i0 + NE_TENSOR_TILE_SIZE < m ? i0 + NE_TENSOR_TILE_SIZE : m;
                int64_t j_end = j0 + NE_TENSOR_TILE_SIZE < n ? j0 + NE_TENSOR_TILE_SIZE : n;
                int64_t k_end = k0 + NE_TENSOR_TILE_SIZE < k ? k0 + NE_TENSOR_TILE_SIZE : k;
                for (int64_t i = i0; i < i_end; i++) {
                    for (int64_t kk = k0; kk < k_end; kk++) {
                        double a_ik = a[i * k + kk];
                        for (int64_t j = j0; j < j_end; j++) {
                            out[i * n + j] += a_ik * b[kk * n + j];
                        }
                    }
                }
            }
        }
    }
}

/* Transposed-operand kernels for the autograd vjp rules (#973): the two
 * matmul gradients are dA = dY.B^T and dB = A^T.dY, and materialising the
 * transpose costs a copy per backward step. Same i-k-j tiling as
 * ne_matmul_buf, so out[i][j] accumulates over kk in the same ascending
 * order — byte-identical to `matmul` of the explicitly transposed operand
 * (pinned by tests/test_autograd.eigs). */

/* out(k x n) = a^T . b  where a is (m x k), b is (m x n) */
void ne_matmul_at_buf(
    double *a, int64_t m, int64_t k,
    double *b, int64_t n,
    double *out
) {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    memset(out, 0, k * n * sizeof(double));
    for (int64_t i0 = 0; i0 < k; i0 += NE_TENSOR_TILE_SIZE) {
        for (int64_t j0 = 0; j0 < n; j0 += NE_TENSOR_TILE_SIZE) {
            for (int64_t k0 = 0; k0 < m; k0 += NE_TENSOR_TILE_SIZE) {
                int64_t i_end = i0 + NE_TENSOR_TILE_SIZE < k ? i0 + NE_TENSOR_TILE_SIZE : k;
                int64_t j_end = j0 + NE_TENSOR_TILE_SIZE < n ? j0 + NE_TENSOR_TILE_SIZE : n;
                int64_t k_end = k0 + NE_TENSOR_TILE_SIZE < m ? k0 + NE_TENSOR_TILE_SIZE : m;
                for (int64_t i = i0; i < i_end; i++) {
                    for (int64_t kk = k0; kk < k_end; kk++) {
                        double a_ki = a[kk * k + i];
                        for (int64_t j = j0; j < j_end; j++) {
                            out[i * n + j] += a_ki * b[kk * n + j];
                        }
                    }
                }
            }
        }
    }
}

/* out(m x n) = a . b^T  where a is (m x k), b is (n x k) */
void ne_matmul_bt_buf(
    double *a, int64_t m, int64_t k,
    double *b, int64_t n,
    double *out
) {
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
    memset(out, 0, m * n * sizeof(double));
    for (int64_t i0 = 0; i0 < m; i0 += NE_TENSOR_TILE_SIZE) {
        for (int64_t j0 = 0; j0 < n; j0 += NE_TENSOR_TILE_SIZE) {
            for (int64_t k0 = 0; k0 < k; k0 += NE_TENSOR_TILE_SIZE) {
                int64_t i_end = i0 + NE_TENSOR_TILE_SIZE < m ? i0 + NE_TENSOR_TILE_SIZE : m;
                int64_t j_end = j0 + NE_TENSOR_TILE_SIZE < n ? j0 + NE_TENSOR_TILE_SIZE : n;
                int64_t k_end = k0 + NE_TENSOR_TILE_SIZE < k ? k0 + NE_TENSOR_TILE_SIZE : k;
                for (int64_t i = i0; i < i_end; i++) {
                    for (int64_t kk = k0; kk < k_end; kk++) {
                        double a_ik = a[i * k + kk];
                        for (int64_t j = j0; j < j_end; j++) {
                            out[i * n + j] += a_ik * b[j * k + kk];
                        }
                    }
                }
            }
        }
    }
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC pop_options
#endif

/* ---- flat-buffer tensors -------------------------------------------------
 * A VAL_BUFFER carries an optional 2-D shape (rows/cols; rows==0 => 1-D, length
 * = count). The tensor builtins gain a fast path that computes directly on the
 * flat double[] — no flatten/rebuild — eliminating F-OURO-15's flatten tax.
 * Same kernels (ne_matmul_buf i-k-j, IEEE elementwise operations) so the result is
 * byte-identical to the nested-list path. */
static void buf_dims(Value *v, int *r, int *c) {
    if (v->data.buffer.rows > 0) { *r = v->data.buffer.rows; *c = v->data.buffer.cols; }
    else { *r = 1; *c = v->data.buffer.count; }   /* 1-D treated as a row vector */
}
static Value* make_shaped_buffer(int rows, int cols, const char *who) {
    /* Callers write rows * cols elements, so a shape that gets no storage for
     * them is refused here: NULL, with `limit` raised in the name of `who`.
     * An operand can be over the cap (buf_resample_linear, read_bytes_buf). */
    int64_t count64 = (rows > 0) ? (int64_t)rows * cols : cols;
    if (!eigs_tensor_count_valid(count64, who)) return NULL;
    int count = EIGS_NARROW(int, count64);
    /* An outer product can turn two short inputs into a large matrix.
     * Charge the output independently. On refusal callers receive NULL
     * with a sandbox error pending. */
    if (!sandbox_charge((count > 0 ? EIGS_NARROW(size_t, count) : 1) * sizeof(double)))
        return NULL;
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_BUFFER;
    v->data.buffer.owner = value_owner();
    v->data.buffer.count = count;
    v->data.buffer.rows = (rows > 0) ? rows : 0;
    v->data.buffer.cols = (rows > 0) ? cols : 0;
    v->data.buffer.data = xcalloc(count > 0 ? EIGS_NARROW(size_t, count) : 1, sizeof(double));
    v->refcount = 1;
    return v;
}
static Value* make_buffer_like(Value *a) {   /* same count + shape as a */
    int n = a->data.buffer.count;
    /* Same chokepoint as make_shaped_buffer: no amplification here (output
     * = input size) but an uncharged aggregate across a loop. */
    if (!sandbox_charge((n > 0 ? EIGS_NARROW(size_t, n) : 1) * sizeof(double)))
        return NULL;
    Value *v = xcalloc(1, sizeof(Value));
    v->type = VAL_BUFFER;
    v->data.buffer.owner = value_owner();
    v->data.buffer.count = n;
    v->data.buffer.rows = a->data.buffer.rows;
    v->data.buffer.cols = a->data.buffer.cols;
    v->data.buffer.data = xcalloc(n > 0 ? EIGS_NARROW(size_t, n) : 1, sizeof(double));
    v->refcount = 1;
    return v;
}


/* ====================================================================
 * TENSOR SUBSTRATE BUILTINS
 * Expose tensor operations so the .eigs standard library can run natively.
 * Tensors are nested numeric VAL_LIST values (1D or 2D), or float buffers.
 * ==================================================================== */

/* --- Tensor helper: detect dimensions --- */
typedef enum { TENSOR_STORAGE, TENSOR_ARITHMETIC } TensorReadMode;
static int tensor_dims(Value *v, int *rows, int *cols, TensorReadMode mode) {
    /* #1093: a VAL_BUFFER is a flat numeric tensor — shaped (rows>0) reads as
     * a rows x cols 2-D tensor, unshaped as a 1-D row vector. Same reading
     * buf_dims uses, so the buffer fast paths and this generic path agree. */
    if (v && v->type == VAL_BUFFER) {
        if (v->data.buffer.count == 0 && mode == TENSOR_ARITHMETIC) return 0;
        if (v->data.buffer.rows > 0 ||
            (v->data.buffer.count == 0 && v->data.buffer.cols > 0)) {
            *rows = v->data.buffer.rows; *cols = v->data.buffer.cols; return 2;
        }
        *rows = 1; *cols = v->data.buffer.count; return 1;
    }
    if (!v || v->type != VAL_LIST) return 0;
    if (v->data.list.count == 0) {
        if (mode == TENSOR_ARITHMETIC) return 0;
        *rows = 1; *cols = 0; return 1;
    }
    if ((list_elem_type(v, 0) == VAL_FLOAT || list_elem_type(v, 0) == VAL_INT)) {
        /* 1D tensor */
        *rows = 1;
        *cols = v->data.list.count;
        return 1;
    }
    Value *first = list_get_ref(v, 0);
    if (first && first->type == VAL_LIST) {
        /* 2D tensor */
        *rows = v->data.list.count;
        *cols = first->data.list.count;
        return 2;
    }
    return 0;
}

/* --- Tensor helper: flatten nested list to double* (caller must free) ---
 * #1416 callers (kept explicit so strict_differential can enumerate them):
 * matmul (two operands), matmul_at (two), matmul_bt (two), softmax,
 * log_softmax, relu, leaky_relu, and tensor_save. Both modes accept IEEE
 * cells. Storage also preserves the dimensions of empty tensors. */
static double* tensor_to_flat(Value *v, int *rows, int *cols,
                              const char *who,
                              TensorReadMode mode) {
    int ndim = tensor_dims(v, rows, cols, mode);
    /* Validate every consumed cell before allocating or writing (#2502). */
#define FLAT_BAD(t) ((t) != VAL_FLOAT && (t) != VAL_INT)
    if (v && v->type == VAL_LIST) {
        int bad = 0;
        if (ndim == 1) {
            for (int i = 0; i < v->data.list.count; i++) {
                ValType t = list_elem_type(v, i);
                /* A row among scalars is the same structural mismatch as
                 * a scalar among rows, regardless of which occurs first. */
                if (FLAT_BAD(t)) { bad = 1; break; }
            }
        } else {
            for (int r = 0; r < v->data.list.count && !bad; r++) {
                /* list_get_ref is NULL for an immediate number (a double or a small int), not for a boxed int: test the type first. */
                ValType rt = list_elem_type(v, r);
                /* A scalar where a row belongs is a structural error,
                 * independent of the arithmetic/legacy coercion mode. */
                if (rt != VAL_LIST) { bad = 1; break; }
                Value *row = list_get_ref(v, r);
                for (int c = 0; c < row->data.list.count; c++)
                    if (FLAT_BAD(list_elem_type(row, c))) { bad = 1; break; }
            }
        }
#undef FLAT_BAD
        if (bad) {
            rt_error(EK_TYPE, 0, "%s: expected a tensor containing only numbers", who);
            return NULL;
        }
        if (ndim == 2) {
            /* Report invalid cells first, even when their row is ragged. */
            for (int r = 1; r < *rows; r++) {
                int width = list_get_ref(v, r)->data.list.count;
                if (width != *cols) {
                    rt_error(EK_VALUE, 0, "%s: ragged tensor: row %d has %d columns, expected %d",
                             who, r, width, *cols);
                    return NULL;
                }
            }
        }
    }
    if (ndim == 0 || *rows <= 0 || *cols <= 0) return NULL;
    size_t total = safe_size_mul(EIGS_NARROW(size_t, *rows), EIGS_NARROW(size_t, *cols));
    if (!eigs_tensor_count_valid(EIGS_NARROW(int64_t, total), who)) return NULL;
    double *out = xcalloc_array(total, sizeof(double));
    if (v->type == VAL_BUFFER) {          /* #1093: already flat */
        memcpy(out, v->data.buffer.data, total * sizeof(double));
        return out;
    }
    if (ndim == 1) {
        for (int i = 0; i < *cols; i++) {
            EIGS_VIEW(cell);
            out[i] = eigs_arithmetic_float(list_get_view(v, i, &cell), who);
            if (g_has_error) { free(out); return NULL; }
        }
    } else {
        for (int r = 0; r < *rows; r++) {
            /* list_get_ref is NULL for an immediate number (a double or a small int), not for a boxed int: test the type first. */
            Value *row = (list_elem_type(v, r) == VAL_LIST) ? list_get_ref(v, r) : NULL;
            int rc = row ? row->data.list.count : 0;
            for (int c = 0; c < *cols && c < rc; c++) {
                EIGS_VIEW(cell);
                out[r * (*cols) + c] = eigs_arithmetic_float(list_get_view(row, c, &cell), who);
                if (g_has_error) { free(out); return NULL; }
            }
        }
    }
    return out;
}

/* --- Tensor helper: flat double* to 2D nested list --- */
static Value* flat_to_tensor_2d(double *data, int rows, int cols) {
    Value *outer = make_list(rows);
    if (g_has_error) goto fail_outer;
    for (int r = 0; r < rows; r++) {
        Value *row = make_list(cols);
        if (g_has_error) {
            val_decref(row);
            goto fail_outer;
        }
        for (int c = 0; c < cols; c++) {
            Value *item = make_float(data[r * cols + c]);
            if (g_has_error) {
                val_decref(item); val_decref(row);
                goto fail_outer;
            }
            list_append_owned(row, item);
        }
        list_append_owned(outer, row);
    }
    return outer;

fail_outer:
    val_decref(outer);
    return make_null();
}

/* --- Tensor helper: flat double* to 1D list --- */
static Value* flat_to_tensor_1d(double *data, int len) {
    Value *out = make_list(len);
    for (int i = 0; i < len; i++) {
        Value *item = make_float(data[i]);
        if (g_has_error) {
            val_decref(item); val_decref(out);
            return make_null();
        }
        list_append_owned(out, item);
    }
    return out;
}

/* --- Tensor helper (#1093): rebuild a shape-preserving result in the SAME
 * container the input arrived in. A buffer input yields a buffer (1-D stays
 * 1-D, shaped stays shaped); anything else yields the nested-list tensor the
 * builtins have always produced. Returns NULL only when make_shaped_buffer
 * refuses the buffer (callers hand back make_null). --- */
static Value* flat_to_like(Value *src, double *data, int rows, int cols, const char *who) {
    if (src && src->type == VAL_BUFFER) {
        Value *out = (src->data.buffer.rows > 0) ? make_shaped_buffer(rows, cols, who)
                                                 : make_shaped_buffer(0, cols, who);
        if (!out) return NULL;
        int n = out->data.buffer.count;
        if (n > rows * cols) n = rows * cols;
        memcpy(out->data.buffer.data, data, EIGS_NARROW(size_t, n) * sizeof(double));
        return out;
    }
    return (rows == 1) ? flat_to_tensor_1d(data, cols)
                       : flat_to_tensor_2d(data, rows, cols);
}

/* Result checking belongs to the arithmetic caller, including raw buffer
 * outputs. Never publish a partially checked result after a strict raise. */
static int tensor_math_results(double *data, int64_t count, const char *who) {
    for (int64_t i = 0; i < count; i++) {
        data[i] = eigs_math_result_named(data[i], who);
        if (g_has_error) return 0;
    }
    return 1;
}

/* --- Reduction helper: validate and count scalar elements recursively.
 * `index` is the zero-based flattened element index, matching the order in
 * which the reduction consumes nested tensors.  Validation belongs in this
 * first pass so arithmetic never begins for a malformed input. A list can
 * hold one buffer many times, so the count does not fit an int. It also
 * bounds the depth, for itself and for the walks that only run after it
 * returned without an error: tensor_accumulate, tensor_sum_has_float and
 * tensor_sum_into. */
static int64_t tensor_total(Value *v, const char *who, int64_t *index, int depth) {
    if (!v) return 0;
    if (val_is_number(v)) { (*index)++; return 1; }
    if (v->type == VAL_BUFFER) {
        *index += v->data.buffer.count;
        return v->data.buffer.count;                         /* #1093 */
    }
    if (v->type != VAL_LIST) {
        if (!g_has_error)
            rt_error(EK_TYPE, 0, "%s: element %lld is %s (expected a number)",
                     who, (long long)*index, val_type_name(v->type));
        return 0;
    }
    if (depth >= VALUE_NEST_MAX) { value_depth_error(who); return 0; }
    int64_t total = 0;
    for (int i = 0; i < v->data.list.count; i++) {
        EIGS_VIEW(child_view);
        total += tensor_total(list_get_view(v, i, &child_view), who, index, depth + 1);
        if (g_has_error) break;
    }
    return total;
}

/* --- Reduction helper: the element count for mean and norm, or -1 with an
 * error raised. --- */
static int64_t tensor_reduction_count(Value *arg, const char *who) {
    int64_t index = 0;
    int64_t total = tensor_total(arg, who, &index, 0);
    if (g_has_error) return -1;
    if (total > INT_MAX) {
        rt_error(EK_LIMIT, 0, "%s: %lld elements, over the limit of %d",
                 who, (long long)total, INT_MAX);
        return -1;
    }
    return total;
}

/* --- Reduction helper: add up the elements (`square`: their squares) of any
 * depth in flattened order. There is no flat copy: a few bytes of list can
 * name gigabytes of elements. Returns 0 with an error raised. mean checks its
 * final result only; norm checks each step. --- */
static int tensor_accumulate(Value *v, int square, double *acc) {
    if (!v) return 1;
    int is_buffer = v->type == VAL_BUFFER;
    if (is_buffer || val_is_number(v)) {
        int count = is_buffer ? v->data.buffer.count : 1;
        for (int i = 0; i < count; i++) {
            double x = is_buffer ? buffer_read_f64(v, i) : eigs_arithmetic_float(v, __func__);
            if (g_has_error) return 0;
            *acc = square ? eigs_math_result(*acc + eigs_math_result(x * x)) : *acc + x;
            if (g_has_error) return 0;
        }
        return 1;
    }
    if (v->type != VAL_LIST) return 1;
    for (int i = 0; i < v->data.list.count; i++) {
        EIGS_VIEW(child_view);
        if (!tensor_accumulate(list_get_view(v, i, &child_view), square, acc)) return 0;
    }
    return 1;
}

/* ---- Element-wise binary op on two tensors (or scalar broadcast) ---- */
typedef double (*BinOpFn)(double, double);
static double op_add(double a, double b) { return eigs_math_result(a + b); }
static double op_sub(double a, double b) { return eigs_math_result(a - b); }
static double op_mul(double a, double b) { return eigs_math_result(a * b); }
/* IEEE arithmetic has the same result for scalar and tensor forms. */
static double op_div(double a, double b) {
    STRICT_DOMAIN(b == 0.0, "divide", "division by zero");
    return eigs_math_result_named(a / b, "divide");
}
static double op_pow(double a, double b) {
    return eigs_math_result_named(pow(a, b), "pow");
}

static const char *binop_name(BinOpFn fn) {
    return fn == op_add ? "add" : fn == op_sub ? "subtract" :
           fn == op_mul ? "multiply" : fn == op_div ? "divide" : "pow";
}

/* #1093: materialise a buffer as the nested-list tensor of the same shape, so
 * a MIXED buffer/list pair falls back to the list path (and yields a list). */
static Value* buf_as_tensor_list(Value *b) {
    if (b->data.buffer.rows > 0)
        return flat_to_tensor_2d(b->data.buffer.data,
                                 b->data.buffer.rows, b->data.buffer.cols);
    return flat_to_tensor_1d(b->data.buffer.data, b->data.buffer.count);
}

/* #1093: elementwise over two buffers. The broadcast cases and their
 * precedence mirror the nested-list branch below (a row vector matching cols
 * wins over one matching rows), so a shaped buffer and the equivalent nested
 * list produce byte-identical numbers. */
static Value* buf_elementwise(Value *a, Value *b, BinOpFn fn) {
    double *ad = a->data.buffer.data, *bd = b->data.buffer.data;
    int an = a->data.buffer.count, bn = b->data.buffer.count;
    int a_mat = a->data.buffer.rows > 0, b_mat = b->data.buffer.rows > 0;

    if (a_mat && !b_mat) {
        int rows = a->data.buffer.rows, cols = a->data.buffer.cols;
        if (bn == cols || bn == rows) {
            Value *out = make_shaped_buffer(rows, cols, binop_name(fn));
            if (!out) return make_null();
            for (int r = 0; r < rows; r++)
                for (int c = 0; c < cols; c++) {
                    out->data.buffer.data[r * cols + c] =
                        fn(ad[r * cols + c], (bn == cols) ? bd[c] : bd[r]);
                    if (g_has_error) { val_decref(out); return make_null(); }
                }
            return out;
        }
    }
    if (!a_mat && b_mat) {
        int rows = b->data.buffer.rows, cols = b->data.buffer.cols;
        if (an == cols || an == rows) {
            Value *out = make_shaped_buffer(rows, cols, binop_name(fn));
            if (!out) return make_null();
            for (int r = 0; r < rows; r++)
                for (int c = 0; c < cols; c++) {
                    out->data.buffer.data[r * cols + c] =
                        fn((an == cols) ? ad[c] : ad[r], bd[r * cols + c]);
                    if (g_has_error) { val_decref(out); return make_null(); }
                }
            return out;
        }
    }
    if (an == bn) {                      /* same length: keep a's shape */
        Value *out = make_buffer_like(a);
        if (!out) return make_null();
        for (int i = 0; i < an; i++) {
            out->data.buffer.data[i] = fn(ad[i], bd[i]);
            if (g_has_error) { val_decref(out); return make_null(); }
        }
        return out;
    }
    /* Mismatched lengths truncate to the shorter operand, as the list path does. */
    int n = an < bn ? an : bn;
    Value *out = make_shaped_buffer(0, n, binop_name(fn));
    if (!out) return make_null();
    for (int i = 0; i < n; i++) {
        out->data.buffer.data[i] = fn(ad[i], bd[i]);
        if (g_has_error) { val_decref(out); return make_null(); }
    }
    return out;
}

static Value* buf_scalar_elementwise(Value *buf, double sc, BinOpFn fn, int buf_left) {
    Value *out = make_buffer_like(buf);
    if (!out) return make_null();
    for (int i = 0; i < buf->data.buffer.count; i++) {
        out->data.buffer.data[i] = buf_left ? fn(buf->data.buffer.data[i], sc)
                                            : fn(sc, buf->data.buffer.data[i]);
        if (g_has_error) { val_decref(out); return make_null(); }
    }
    return out;
}

static Value* tensor_elementwise_slots(EigsSlot a, EigsSlot b, BinOpFn fn, int depth);
/* `depth` counts the lists entered so far, which is the depth of the result: a
 * broadcast can descend one operand and then the other. */
static Value* tensor_elementwise(Value *a, Value *b, BinOpFn fn, int depth) {
    /* Shared by add/subtract/multiply/divide/pow (and by its own recursion on
     * nested elements), so the guard names that surface rather than one call.
     * `arg` is what the guard macros test for a bool (#1637): either operand. */
    ARG_GUARD(!a || !b, "add/subtract/multiply/divide/pow",
              "two tensor operands", make_float(0.0));

    /* scalar op scalar */
    if (val_is_number(a) && val_is_number(b)) {
        const char *who = fn == op_add ? "add" : fn == op_sub ? "subtract" :
                          fn == op_mul ? "multiply" : "divide/pow";
        EigsNum x = eigs_arithmetic_number(a, who);
        if (g_has_error) return make_null();
        EigsNum y = eigs_arithmetic_number(b, who);
        if (g_has_error) return make_null();
        if (x.is_int && y.is_int && (fn == op_add || fn == op_sub || fn == op_mul)) {
            int64_t result;
            int overflow = fn == op_add ? __builtin_add_overflow(x.value.i64, y.value.i64, &result) :
                           fn == op_sub ? __builtin_sub_overflow(x.value.i64, y.value.i64, &result) :
                                          __builtin_mul_overflow(x.value.i64, y.value.i64, &result);
            if (overflow) {
                rt_error(EK_VALUE, 0, "%s: int64 overflow in '%s'", who,
                         fn == op_add ? "+" : fn == op_sub ? "-" : "*");
                return make_null();
            }
            return make_int(result);
        }
        double xd = x.is_int ? (double)x.value.i64 : x.value.f64;
        double yd = y.is_int ? (double)y.value.i64 : y.value.f64;
        double result = fn(xd, yd);
        return g_has_error ? make_null() : make_float(result);
    }

    if ((a->type == VAL_LIST || b->type == VAL_LIST) && depth >= VALUE_NEST_MAX) {
        value_depth_error(binop_name(fn));
        return make_null();
    }

    /* #1093 buffers are flat numeric tensors. Buffer-only operands compute on
     * the flat doubles and return a buffer; a buffer MIXED with a list is
     * materialised as a list first, so the result follows the list container
     * (the rule: a buffer out iff every tensor operand was a buffer). */
    if (a->type == VAL_BUFFER && b->type == VAL_BUFFER)
        return buf_elementwise(a, b, fn);
    if (a->type == VAL_BUFFER && val_is_number(b)) {
        double scalar = eigs_arithmetic_float(b, __func__);
        if (g_has_error) return make_null();
        return buf_scalar_elementwise(a, scalar, fn, 1);
    }
    if (val_is_number(a) && b->type == VAL_BUFFER) {
        double scalar = eigs_arithmetic_float(a, __func__);
        if (g_has_error) return make_null();
        return buf_scalar_elementwise(b, scalar, fn, 0);
    }
    if (a->type == VAL_BUFFER && b->type == VAL_LIST) {
        Value *al = buf_as_tensor_list(a);
        if (g_has_error) { val_decref(al); return make_null(); }
        Value *res = tensor_elementwise(al, b, fn, depth);
        val_decref(al);
        return res;
    }
    if (a->type == VAL_LIST && b->type == VAL_BUFFER) {
        Value *bl = buf_as_tensor_list(b);
        if (g_has_error) { val_decref(bl); return make_null(); }
        Value *res = tensor_elementwise(a, bl, fn, depth);
        val_decref(bl);
        return res;
    }

    /* scalar broadcast to list */
    if (val_is_number(a) && b->type == VAL_LIST) {
        Value *out = make_list(b->data.list.count);
        for (int i = 0; i < b->data.list.count; i++) {
            Value *item = tensor_elementwise_slots(slot_from_heap(a), list_slot(b, i), fn, depth + 1);
            if (g_has_error) {
                val_decref(item); val_decref(out); return make_null();
            }
            list_append_owned(out, item);
        }
        return out;
    }
    if (a->type == VAL_LIST && val_is_number(b)) {
        Value *out = make_list(a->data.list.count);
        for (int i = 0; i < a->data.list.count; i++) {
            Value *item = tensor_elementwise_slots(list_slot(a, i), slot_from_heap(b), fn, depth + 1);
            if (g_has_error) {
                val_decref(item); val_decref(out); return make_null();
            }
            list_append_owned(out, item);
        }
        return out;
    }

    /* Matrix/vector broadcasting:
     *   matrix(rows x cols) op vector(cols) -> vector applied to every row
     *   matrix(rows x cols) op vector(rows) -> scalar per row
     * Row-vector bias takes priority for square matrices, matching neural
     * layer convention: add of [batch @ weights, bias]. */
    if (a->type == VAL_LIST && b->type == VAL_LIST) {
        int a_is_matrix = a->data.list.count > 0 && list_elem_type(a, 0) == VAL_LIST;
        int b_is_matrix = b->data.list.count > 0 && list_elem_type(b, 0) == VAL_LIST;

        if (a_is_matrix && !b_is_matrix) {
            int rows = a->data.list.count;
            int cols = list_get_ref(a, 0)->data.list.count;
            if (b->data.list.count == cols) {
                Value *out = make_list(rows);
                for (int i = 0; i < rows; i++) {
                    EIGS_VIEW(ai_view);   /* a ragged row may be a number: view, not get_ref (NULL) */
                    Value *row = tensor_elementwise(list_get_view(a, i, &ai_view), b, fn, depth + 1);
                    if (g_has_error) {
                        val_decref(row); val_decref(out); return make_null();
                    }
                    list_append(out, row);
                    val_decref(row);
                }
                return out;
            }
            if (b->data.list.count == rows) {
                Value *out = make_list(rows);
                for (int i = 0; i < rows; i++) {
                    Value *row = tensor_elementwise_slots(list_slot(a, i), list_slot(b, i), fn, depth + 1);
                    if (g_has_error) {
                        val_decref(row); val_decref(out); return make_null();
                    }
                    list_append(out, row);
                    val_decref(row);
                }
                return out;
            }
        }

        if (!a_is_matrix && b_is_matrix) {
            int rows = b->data.list.count;
            int cols = list_get_ref(b, 0)->data.list.count;
            if (a->data.list.count == cols) {
                Value *out = make_list(rows);
                for (int i = 0; i < rows; i++) {
                    EIGS_VIEW(bi_view);   /* a ragged row may be a number: view, not get_ref (NULL) */
                    Value *row = tensor_elementwise(a, list_get_view(b, i, &bi_view), fn, depth + 1);
                    if (g_has_error) {
                        val_decref(row); val_decref(out); return make_null();
                    }
                    list_append(out, row);
                    val_decref(row);
                }
                return out;
            }
            if (a->data.list.count == rows) {
                Value *out = make_list(rows);
                for (int i = 0; i < rows; i++) {
                    Value *row = tensor_elementwise_slots(list_slot(a, i), list_slot(b, i), fn, depth + 1);
                    if (g_has_error) {
                        val_decref(row); val_decref(out); return make_null();
                    }
                    list_append(out, row);
                    val_decref(row);
                }
                return out;
            }
        }

        /* list op list (element-wise, matching shapes) */
        int n = a->data.list.count < b->data.list.count ? a->data.list.count : b->data.list.count;
        Value *out = make_list(n);
        for (int i = 0; i < n; i++) {
            Value *item = tensor_elementwise_slots(list_slot(a, i), list_slot(b, i), fn, depth + 1);
            if (g_has_error) {
                val_decref(item); val_decref(out); return make_null();
            }
            list_append_owned(out, item);
        }
        return out;
    }
    /* Every NUM/LIST combination exits above, so reaching here means an
     * operand is neither a number, a list nor a buffer — a string, a dict, a
     * function. That is the wrong-type case, and 0.0 was indistinguishable
     * from a real elementwise result. */
    ARG_GUARD(1, "add/subtract/multiply/divide/pow",
              "numbers, lists or buffers as operands", make_float(0.0));
}

static Value* tensor_elementwise_slots(EigsSlot a, EigsSlot b, BinOpFn fn, int depth) {
    EIGS_VIEW(av);
    EIGS_VIEW(bv);
    return tensor_elementwise(slot_view(a, &av), slot_view(b, &bv), fn, depth);
}

/* ==== BUILTIN: add ==== */
Value* builtin_tensor_add(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "add");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "add", "[left, right]", make_null());
    /* #1093: the buffer fast path moved into tensor_elementwise, so all five
     * elementwise builtins share one implementation. #973 arrived with a
     * second one (`buffer_elementwise`, called ahead of this); reconciled at
     * integration by keeping THIS one — a builtin must not have two buffer
     * paths, and this is the one whose shape rules are the list path's,
     * container for container. */
    return tensor_elementwise_slots(list_slot(arg, 0), list_slot(arg, 1), op_add, 0);
}

/* ==== BUILTIN: subtract ==== */
Value* builtin_tensor_subtract(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "subtract");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "subtract", "[left, right]", make_null());
    return tensor_elementwise_slots(list_slot(arg, 0), list_slot(arg, 1), op_sub, 0);
}

/* ==== BUILTIN: multiply ==== */
Value* builtin_tensor_multiply(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "multiply");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "multiply", "[left, right]", make_null());
    return tensor_elementwise_slots(list_slot(arg, 0), list_slot(arg, 1), op_mul, 0);
}

/* ==== BUILTIN: divide ==== */
Value* builtin_tensor_divide(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "divide");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "divide", "[left, right]", make_null());
    return tensor_elementwise_slots(list_slot(arg, 0), list_slot(arg, 1), op_div, 0);
}

/* ==== BUILTIN: pow ==== */
Value* builtin_tensor_pow(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "pow");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "pow", "[left, right]", make_null());
    return tensor_elementwise_slots(list_slot(arg, 0), list_slot(arg, 1), op_pow, 0);
}

/* ---- Element-wise unary op ---- */
typedef double (*UnaryOpFn)(double);
static double op_neg(double x);
static double op_expm1(double x);
static double op_log1p(double x);
static double op_log2(double x);
static double op_log10(double x);
static Value* tensor_unary(Value *v, UnaryOpFn fn, const char *who, int depth) {
    if (val_is_number(v)) {
        EigsNum n = eigs_arithmetic_number(v, fn == op_neg ? "negative" : "sqrt/exp/log");
        if (g_has_error) return make_null();
        if (fn == op_neg && n.is_int) {
            if (n.value.i64 == INT64_MIN) {
                rt_error(EK_VALUE, 0, "negative: int64 overflow in '-'");
                return make_null();
            }
            return make_int(-n.value.i64);
        }
        double result = fn(n.is_int ? (double)n.value.i64 : n.value.f64);
        return g_has_error ? make_null() : make_float(result);
    }
    /* #1093: a buffer is a flat numeric tensor — same kernel, buffer out. */
    if (v->type == VAL_BUFFER) {
        Value *out = make_buffer_like(v);
        if (!out) return make_null();
        for (int i = 0; i < v->data.buffer.count; i++) {
            out->data.buffer.data[i] = fn(v->data.buffer.data[i]);
            if (g_has_error) { val_decref(out); return make_null(); }
        }
        return out;
    }
    if (v->type == VAL_LIST) {
        if (depth >= VALUE_NEST_MAX) { value_depth_error(who); return make_null(); }
        Value *out = make_list(v->data.list.count);
        for (int i = 0; i < v->data.list.count; i++) {
            EIGS_VIEW(child_view);
            Value *item = tensor_unary(list_get_view(v, i, &child_view), fn, who, depth + 1);
            if (g_has_error) {
                val_decref(item); val_decref(out); return make_null();
            }
            list_append_owned(out, item);
        }
        return out;
    }
    /* Both handled types exit above, so `v` is neither a number nor a
     * list — `sqrt of "hello"` was 0, the exact laundering #971 names. Shared
     * by sqrt/exp/log/negative and by its own recursion, so the guard names
     * that surface rather than one call. */
    /* Keep the released siblings' diagnostic stable; new names report themselves. */
    if (fn == op_expm1) {
        ARG_GUARD(1, "expm1", "a number, a list or a buffer", make_float(0.0));
    }
    if (fn == op_log1p) {
        ARG_GUARD(1, "log1p", "a number, a list or a buffer", make_float(0.0));
    }
    if (fn == op_log2) {
        ARG_GUARD(1, "log2", "a number, a list or a buffer", make_float(0.0));
    }
    if (fn == op_log10) {
        ARG_GUARD(1, "log10", "a number, a list or a buffer", make_float(0.0));
    }
    ARG_GUARD(1, "sqrt/exp/log/negative", "a number, a list or a buffer",
              make_float(0.0));
}

static double op_sqrt(double x) {
    STRICT_DOMAIN(x < 0.0, "sqrt", "argument out of domain (negative)");
    return eigs_math_result_named(sqrt(x), "sqrt");
}
static double op_exp(double x) { return eigs_math_result_named(exp(x), "exp"); }
static double op_expm1(double x) { return eigs_math_result_named(expm1(x), "expm1"); }
static double op_log_safe(double x) {
    STRICT_DOMAIN(!(x > 0.0), "log", "argument out of domain (must be > 0)");
    return eigs_math_result_named(log(x), "log");
}
static double op_log2(double x) {
    STRICT_DOMAIN(!(x > 0.0), "log2", "argument out of domain (must be > 0)");
    return eigs_math_result_named(log2(x), "log2");
}
static double op_log10(double x) {
    STRICT_DOMAIN(!(x > 0.0), "log10", "argument out of domain (must be > 0)");
    return eigs_math_result_named(log10(x), "log10");
}
static double op_log1p(double x) {
    /* Match log(0): -1 returns -inf by default and is a domain error in strict mode. */
    STRICT_DOMAIN(!(x > -1.0), "log1p", "argument out of domain (must be > -1)");
    return eigs_math_result_named(log1p(x), "log1p");
}
static double op_neg(double x) { return eigs_math_result_named(-x, "negative"); }

/* ==== BUILTIN: sqrt ==== */
Value* builtin_tensor_sqrt(Value *arg) { return tensor_unary(arg, op_sqrt, "sqrt", 0); }

/* ==== BUILTIN: exp ==== */
Value* builtin_tensor_exp(Value *arg) { return tensor_unary(arg, op_exp, "exp", 0); }

/* ==== BUILTIN: expm1 ==== */
Value* builtin_tensor_expm1(Value *arg) { return tensor_unary(arg, op_expm1, "expm1", 0); }

/* ==== BUILTIN: log1p ==== */
Value* builtin_tensor_log1p(Value *arg) { return tensor_unary(arg, op_log1p, "log1p", 0); }

/* ==== BUILTIN: log ==== */
Value* builtin_tensor_log(Value *arg) { return tensor_unary(arg, op_log_safe, "log", 0); }

/* ==== BUILTIN: log2 ==== */
Value* builtin_tensor_log2(Value *arg) { return tensor_unary(arg, op_log2, "log2", 0); }

/* ==== BUILTIN: log10 ==== */
Value* builtin_tensor_log10(Value *arg) { return tensor_unary(arg, op_log10, "log10", 0); }

/* ==== BUILTIN: negative ==== */
Value* builtin_tensor_negative(Value *arg) { return tensor_unary(arg, op_neg, "negative", 0); }

/* ==== BUILTIN: matmul ==== */
Value* builtin_tensor_matmul(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "matmul");
    /* #512: invalid shapes/types raise instead of returning a silent null —
     * a null in a numeric pipeline (training, games) is hard to spot.
     * type_mismatch for non-matrix operands, value for incompatible shapes,
     * limit for an oversized result. */
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "matmul requires [A, B]");
        return make_null();
    }
    EIGS_VIEW(a_view);
    Value *a = list_get_view(arg, 0, &a_view);
    EIGS_VIEW(b_view);
    Value *b = list_get_view(arg, 1, &b_view);
    /* flat-buffer fast path: compute in place, no flatten/rebuild */
    if (a->type == VAL_BUFFER && b->type == VAL_BUFFER) {
        int ar, ac, br, bc;
        buf_dims(a, &ar, &ac); buf_dims(b, &br, &bc);
        if (ac != br) {
            rt_error(EK_VALUE, 0, "matmul: incompatible shapes "
                     "(%dx%d · %dx%d)", ar, ac, br, bc);
            return make_null();
        }
        /* Reject an oversized result before the kernel writes ar*bc doubles —
         * ar*bc overflowed int into a tiny allocation, then OOB heap writes. */
        if ((int64_t)ar * bc > EIGS_TENSOR_MAX_ELEMENTS) {
            rt_error(EK_LIMIT, 0, "matmul: result too large (%dx%d)", ar, bc);
            return make_null();
        }
        /* a 1-D left operand yields a 1-D result (mirrors flat_to_tensor_1d) */
        Value *res = (a->data.buffer.rows == 0) ? make_shaped_buffer(0, bc, "matmul")
                                                : make_shaped_buffer(ar, bc, "matmul");
        if (!res) return make_null();
        ne_matmul_buf(a->data.buffer.data, ar, ac, b->data.buffer.data, bc, res->data.buffer.data);
        /* Retain every work-area IEEE payload. Arithmetic status and the
         * opt-in trap are reported without rewriting the kernel's output. */
        for (int i = 0; i < res->data.buffer.count; i++) {
            (void)eigs_math_result_named(res->data.buffer.data[i], "matmul");
            if (g_has_error) { val_decref(res); return make_null(); }
        }
        return res;
    }
    int ar, ac, br, bc;
    double *af = tensor_to_flat(a, &ar, &ac, "matmul", TENSOR_ARITHMETIC);
    double *bf = tensor_to_flat(b, &br, &bc, "matmul", TENSOR_ARITHMETIC);
    if (!af || !bf) {
        free(af); free(bf);
        if (!g_has_error)
            rt_error(EK_TYPE, 0, "matmul: expected matrices (got %s, %s)",
                     val_type_name(a->type), val_type_name(b->type));
        return make_null();
    }
    if (ac != br) {
        free(af); free(bf);
        rt_error(EK_VALUE, 0, "matmul: incompatible shapes "
                 "(%dx%d · %dx%d)", ar, ac, br, bc);
        return make_null();
    }
    if ((int64_t)ar * bc > EIGS_TENSOR_MAX_ELEMENTS) {
        free(af); free(bf);
        rt_error(EK_LIMIT, 0, "matmul: result too large (%dx%d)", ar, bc);
        return make_null();
    }
    double *out = xcalloc(EIGS_NARROW(size_t, ar) * bc, sizeof(double));
    ne_matmul_buf(af, ar, ac, bf, bc, out);
    /* #971: same IEEE result handling as the buffer path, so the strict raise names
     * matmul instead of the generic result check inside make_float. */
    for (int64_t i = 0; i < (int64_t)ar * bc; i++) {
        out[i] = eigs_math_result_named(out[i], "matmul");
        if (g_has_error) { free(af); free(bf); free(out); return make_null(); }
    }
    Value *result;
    if (ar == 1)
        result = flat_to_tensor_1d(out, bc);
    else
        result = flat_to_tensor_2d(out, ar, bc);
    free(af); free(bf); free(out);
    return result;
}

/* ---- transposed-operand matmuls (#973) -------------------------------------
 * Shared argument discipline with `matmul` (#512): raise on non-matrix
 * operands (type), incompatible shapes (value), oversized results (limit).
 * Buffers compute on the flat data; nested lists go through the same flat
 * kernels, so both forms agree byte-for-byte with `matmul` of the
 * explicitly transposed operand. */

/* matmul_at of [a, b] → aᵀ·b: a is (m x k), b is (m x n), result (k x n).
 * The weight gradient dW = Xᵀ·dY of a linear layer, without materialising Xᵀ. */
Value* builtin_tensor_matmul_at(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "matmul_at");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "matmul_at requires [A, B]");
        return make_null();
    }
    EIGS_VIEW(a_view);
    Value *a = list_get_view(arg, 0, &a_view);
    EIGS_VIEW(b_view);
    Value *b = list_get_view(arg, 1, &b_view);
    if (a->type == VAL_BUFFER && b->type == VAL_BUFFER) {
        int ar, ac, br, bc;
        buf_dims(a, &ar, &ac); buf_dims(b, &br, &bc);
        if (ar != br) {
            rt_error(EK_VALUE, 0, "matmul_at: incompatible shapes "
                     "(%dx%d transposed · %dx%d)", ar, ac, br, bc);
            return make_null();
        }
        if ((int64_t)ac * bc > EIGS_TENSOR_MAX_ELEMENTS) {
            rt_error(EK_LIMIT, 0, "matmul_at: result too large (%dx%d)", ac, bc);
            return make_null();
        }
        /* The result is aᵀ·b = (k x n): always 2-D, since k is the column
         * count of `a` (its length when 1-D) — the shape of a weight matrix. */
        Value *res = make_shaped_buffer(ac, bc, "matmul_at");
        if (!res) return make_null();
        ne_matmul_at_buf(a->data.buffer.data, ar, ac, b->data.buffer.data, bc, res->data.buffer.data);
        for (int i = 0; i < res->data.buffer.count; i++) {
            (void)eigs_math_result(res->data.buffer.data[i]);
            if (g_has_error) { val_decref(res); return make_null(); }
        }
        return res;
    }
    int ar, ac, br, bc;
    double *af = tensor_to_flat(a, &ar, &ac, "matmul_at", TENSOR_ARITHMETIC);
    double *bf = tensor_to_flat(b, &br, &bc, "matmul_at", TENSOR_ARITHMETIC);
    if (!af || !bf) {
        free(af); free(bf);
        if (!g_has_error)
            rt_error(EK_TYPE, 0, "matmul_at: expected matrices (got %s, %s)",
                     val_type_name(a->type), val_type_name(b->type));
        return make_null();
    }
    if (ar != br) {
        free(af); free(bf);
        rt_error(EK_VALUE, 0, "matmul_at: incompatible shapes "
                 "(%dx%d transposed · %dx%d)", ar, ac, br, bc);
        return make_null();
    }
    if ((int64_t)ac * bc > EIGS_TENSOR_MAX_ELEMENTS) {
        free(af); free(bf);
        rt_error(EK_LIMIT, 0, "matmul_at: result too large (%dx%d)", ac, bc);
        return make_null();
    }
    double *out = xcalloc(EIGS_NARROW(size_t, ac) * bc, sizeof(double));
    ne_matmul_at_buf(af, ar, ac, bf, bc, out);
    for (int64_t i = 0; i < (int64_t)ac * bc; i++) {
        (void)eigs_math_result(out[i]);
        if (g_has_error) { free(af); free(bf); free(out); return make_null(); }
    }
    Value *result = flat_to_tensor_2d(out, ac, bc);
    free(af); free(bf); free(out);
    return result;
}

/* matmul_bt of [a, b] → a·bᵀ: a is (m x k), b is (n x k), result (m x n).
 * The input gradient dX = dY·Wᵀ of a linear layer, without materialising Wᵀ.
 * Like `matmul`, a 1-D left operand is a row vector and yields a 1-D result. */
Value* builtin_tensor_matmul_bt(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "matmul_bt");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 2) {
        rt_error(EK_TYPE, 0, "matmul_bt requires [A, B]");
        return make_null();
    }
    EIGS_VIEW(a_view);
    Value *a = list_get_view(arg, 0, &a_view);
    EIGS_VIEW(b_view);
    Value *b = list_get_view(arg, 1, &b_view);
    if (a->type == VAL_BUFFER && b->type == VAL_BUFFER) {
        int ar, ac, br, bc;
        buf_dims(a, &ar, &ac); buf_dims(b, &br, &bc);
        if (ac != bc) {
            rt_error(EK_VALUE, 0, "matmul_bt: incompatible shapes "
                     "(%dx%d · %dx%d transposed)", ar, ac, br, bc);
            return make_null();
        }
        if ((int64_t)ar * br > EIGS_TENSOR_MAX_ELEMENTS) {
            rt_error(EK_LIMIT, 0, "matmul_bt: result too large (%dx%d)", ar, br);
            return make_null();
        }
        Value *res = (a->data.buffer.rows == 0) ? make_shaped_buffer(0, br, "matmul_bt")
                                                : make_shaped_buffer(ar, br, "matmul_bt");
        if (!res) return make_null();
        ne_matmul_bt_buf(a->data.buffer.data, ar, ac, b->data.buffer.data, br, res->data.buffer.data);
        for (int i = 0; i < res->data.buffer.count; i++) {
            (void)eigs_math_result(res->data.buffer.data[i]);
            if (g_has_error) { val_decref(res); return make_null(); }
        }
        return res;
    }
    int ar, ac, br, bc;
    double *af = tensor_to_flat(a, &ar, &ac, "matmul_bt", TENSOR_ARITHMETIC);
    double *bf = tensor_to_flat(b, &br, &bc, "matmul_bt", TENSOR_ARITHMETIC);
    if (!af || !bf) {
        free(af); free(bf);
        if (!g_has_error)
            rt_error(EK_TYPE, 0, "matmul_bt: expected matrices (got %s, %s)",
                     val_type_name(a->type), val_type_name(b->type));
        return make_null();
    }
    if (ac != bc) {
        free(af); free(bf);
        rt_error(EK_VALUE, 0, "matmul_bt: incompatible shapes "
                 "(%dx%d · %dx%d transposed)", ar, ac, br, bc);
        return make_null();
    }
    if ((int64_t)ar * br > EIGS_TENSOR_MAX_ELEMENTS) {
        free(af); free(bf);
        rt_error(EK_LIMIT, 0, "matmul_bt: result too large (%dx%d)", ar, br);
        return make_null();
    }
    double *out = xcalloc(EIGS_NARROW(size_t, ar) * br, sizeof(double));
    ne_matmul_bt_buf(af, ar, ac, bf, br, out);
    for (int64_t i = 0; i < (int64_t)ar * br; i++) {
        (void)eigs_math_result(out[i]);
        if (g_has_error) { free(af); free(bf); free(out); return make_null(); }
    }
    Value *result = (ar == 1) ? flat_to_tensor_1d(out, br) : flat_to_tensor_2d(out, ar, br);
    free(af); free(bf); free(out);
    return result;
}

/* scatter_add of [dst, indices, values] → dst, accumulated IN PLACE (#973).
 * The gradient of `gather`. Two forms, keyed on dst's shape:
 *   dst [rows x cols] (shaped): dst[i][indices[i]] += values[i]  (per row)
 *   dst 1-D (unshaped):        dst[indices[j]]    += values[j]  (flat)
 * `indices` is a list or buffer of integers; `values` a buffer, a list of
 * numbers, or one number broadcast to every index. Repeated indices
 * accumulate. An out-of-range index RAISES (index_range) — a dropped
 * gradient is a silent wrong number — and so does a length mismatch
 * (value): indices/values counts must be equal, and the per-row form needs
 * one index per row. Wrong types raise (type). */
Value* builtin_tensor_scatter_add(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "scatter_add");
    if (!arg || arg->type != VAL_LIST || arg->data.list.count < 3) {
        rt_error(EK_TYPE, 0, "scatter_add requires [dst, indices, values]");
        return make_null();
    }
    EIGS_VIEW(dst_view);
    Value *dst = list_get_view(arg, 0, &dst_view);
    EIGS_VIEW(indices_view);
    Value *indices = list_get_view(arg, 1, &indices_view);
    EIGS_VIEW(values_view);
    Value *values = list_get_view(arg, 2, &values_view);
    if (dst->type != VAL_BUFFER) {
        rt_error(EK_TYPE, 0, "scatter_add: dst must be a buffer, got %s", val_type_name(dst->type));
        return make_null();
    }
    if (indices->type != VAL_LIST && indices->type != VAL_BUFFER) {
        rt_error(EK_TYPE, 0, "scatter_add: indices must be a list or buffer, got %s", val_type_name(indices->type));
        return make_null();
    }
    if (values->type != VAL_LIST && values->type != VAL_BUFFER && !val_is_number(values)) {
        rt_error(EK_TYPE, 0, "scatter_add: values must be a buffer, a list of numbers, or a number, got %s", val_type_name(values->type));
        return make_null();
    }
    int ni = (indices->type == VAL_LIST) ? indices->data.list.count : indices->data.buffer.count;
    int nv = (values->type == VAL_LIST) ? values->data.list.count
           : (values->type == VAL_BUFFER) ? values->data.buffer.count : ni;
    /* Lengths must line up exactly. Truncating to the shorter side would drop
     * gradient entries with no diagnostic — the same silent-wrong-number that
     * makes an out-of-range index raise below (#973). A scalar `values` is the
     * one broadcast form, and it is explicit. */
    if (nv != ni) {
        rt_error(EK_VALUE, 0, "scatter_add: %d indices but %d values", ni, nv);
        return make_null();
    }
    int n = ni;
    int per_row = dst->data.buffer.rows > 0;
    int rows = per_row ? dst->data.buffer.rows : 0;
    int cols = per_row ? dst->data.buffer.cols : 0;
    if (per_row && rows != n) {
        rt_error(EK_VALUE, 0, "scatter_add: dst has %d rows but %d indices", rows, n);
        return make_null();
    }
    double *d = dst->data.buffer.data;
    /* Two passes: validate every index and value first, then accumulate —
     * so a raise leaves dst untouched instead of half-updated. */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            int64_t di;
            double v;
            if (indices->type == VAL_LIST) {
                ValType it = list_elem_type(indices, i);
                if ((it != VAL_FLOAT && it != VAL_INT)) {
                    rt_error(EK_TYPE, 0, "scatter_add: index %d is %s (expected a number)", i, val_type_name(it));
                    return make_null();
                }
                di = eigs_slot_int(list_slot(indices, i), "scatter_add");
                if (g_has_error) return make_null();
            } else {
                /* N5: require an exact finite index before bounds checking.
                 * Fractional and non-finite cells raise value in both modes. */
                if (!buffer_index_at(indices, i, &di, "scatter_add")) return make_null();
                if (g_has_error) return make_null();
            }
            if (values->type == VAL_LIST) {
                ValType vt = list_elem_type(values, i);
                if ((vt != VAL_FLOAT && vt != VAL_INT)) {
                    rt_error(EK_TYPE, 0, "scatter_add: value %d is %s (expected a number)", i, val_type_name(vt));
                    return make_null();
                }
                EIGS_VIEW(cell);
                v = eigs_arithmetic_float(list_get_view(values, i, &cell), "scatter_add");
            } else if (values->type == VAL_BUFFER) {
                v = values->data.buffer.data[i];
            } else {
                v = eigs_arithmetic_float(values, "scatter_add");
            }
            /* N5 has established int64 exactness; check bounds before narrowing. */
            int index_limit = per_row ? cols : dst->data.buffer.count;
            if (g_has_error) return make_null();
            int valid_index = di >= 0 && di < index_limit;
            int idx = 0;
            if (valid_index) {
                /* Bounds prove that the storage offset fits int. */
                idx = EIGS_NARROW(int, di);
                valid_index = di == idx;
            }
            if (!valid_index) {
                if (per_row) {
                    rt_error(EK_INDEX, 0, "scatter_add: column index %lld out of range for row %d (cols %d)",
                             (long long)di, i, cols);
                } else {
                    rt_error(EK_INDEX, 0, "scatter_add: index %lld out of range (length %d)",
                             (long long)di, index_limit);
                }
                return make_null();
            }
            if (pass || g_strict_arithmetic) {
                int64_t at = per_row ? (int64_t)i * cols + idx : idx;
                double next = eigs_math_result(d[at] + v);
                if (g_has_error) return make_null();
                if (pass) d[at] = next;
            }
        }
    }
    return list_get_return(arg, 0);   /* borrowed, like copy_into — the VM's borrow scan compensates */
}

/* ==== BUILTIN: softmax ==== */
Value* builtin_tensor_softmax(Value *arg) {
    BOOL_REFUSE(arg, "softmax");
    ARG_GUARD(arg && !val_is_number(arg) && arg->type != VAL_LIST && arg->type != VAL_BUFFER,
              "softmax", "a number or tensor", make_null());
    /* A scalar is a one-element row, including its IEEE arithmetic. */
    if (arg && val_is_number(arg)) {
        double x = eigs_arithmetic_float(arg, "softmax");
        if (g_has_error) return make_null();
        ne_softmax_buf(&x, 1, 1);
        x = eigs_math_result_named(x, "softmax");
        return g_has_error ? make_null() : make_float(x);
    }
    /* flat-buffer fast path (#973): row-wise on the shape, 1-D is one row;
     * same ne_softmax_buf kernel as the list path, so byte-identical. */
    if (arg && arg->type == VAL_BUFFER) {
        Value *res = make_buffer_like(arg);
        if (!res) return make_null();
        int br, bc;
        buf_dims(arg, &br, &bc);
        memcpy(res->data.buffer.data, arg->data.buffer.data, EIGS_NARROW(size_t, arg->data.buffer.count) * sizeof(double));
        ne_softmax_buf(res->data.buffer.data, br, bc);
        if (!tensor_math_results(res->data.buffer.data, arg->data.buffer.count, "softmax")) {
            val_decref(res); return make_null();
        }
        return res;
    }
    int rows, cols;
    double *flat = tensor_to_flat(arg, &rows, &cols, "softmax", TENSOR_ARITHMETIC);
    if (!flat) return make_null();
    ne_softmax_buf(flat, rows, cols);
    if (!tensor_math_results(flat, (int64_t)rows * cols, "softmax")) {
        free(flat); return make_null();
    }
    Value *result = flat_to_like(arg, flat, rows, cols, "softmax");   /* #1093 */
    free(flat);
    return result ? result : make_null();
}

/* ==== BUILTIN: log_softmax ==== */
Value* builtin_tensor_log_softmax(Value *arg) {
    BOOL_REFUSE(arg, "log_softmax");
    ARG_GUARD(arg && !val_is_number(arg) && arg->type != VAL_LIST && arg->type != VAL_BUFFER,
              "log_softmax", "a number or tensor", make_null());
    /* Accept: log_softmax of tensor  OR  log_softmax of [tensor, dim].
     * #973: the [tensor, dim] form is recognised only as exactly [list, num].
     * The old test ("first element is a list") was satisfied by EVERY 2-D
     * tensor, so `log_softmax of [[1, 2], [3, 4]]` silently answered for row
     * 0 alone (a 1-D result of 2) — caught by the buffer/list differential
     * in tests/test_tensor_buffer_ops.eigs. A 2-D tensor's second element is
     * a row (a list), never a number, so the two forms no longer collide. */
    Value *tensor = arg;
    if (arg && arg->type == VAL_LIST && arg->data.list.count == 2 &&
        list_elem_type(arg, 0) == VAL_LIST &&
        (list_elem_type(arg, 1) == VAL_FLOAT || list_elem_type(arg, 1) == VAL_INT))
        tensor = list_get_ref(arg, 0);   /* [tensor, dim] form */
    /* #632/#2444: a number is a valid one-element row. Use the same
     * formula, so a non-finite scalar gives NaN rather than a finite default. */
    if (tensor && val_is_number(tensor)) {
        double x = eigs_arithmetic_float(tensor, "log_softmax");
        if (g_has_error) return make_null();
        ne_log_softmax_buf(&x, 1, 1);
        x = eigs_math_result_named(x, "log_softmax");
        return g_has_error ? make_null() : make_float(x);
    }
    /* Flat-buffer fast path: the same max-subtracted log formula. */
    if (tensor && tensor->type == VAL_BUFFER) {
        Value *res = make_buffer_like(tensor);
        if (!res) return make_null();
        int br, bc;
        buf_dims(tensor, &br, &bc);
        double *d = res->data.buffer.data;
        memcpy(d, tensor->data.buffer.data, EIGS_NARROW(size_t, tensor->data.buffer.count) * sizeof(double));
        ne_log_softmax_buf(d, br, bc);
        if (!tensor_math_results(d, tensor->data.buffer.count, "log_softmax")) {
            val_decref(res); return make_null();
        }
        return res;
    }
    int rows, cols;
    double *flat = tensor_to_flat(tensor, &rows, &cols, "log_softmax", TENSOR_ARITHMETIC);
    if (!flat) return make_null();
    ne_log_softmax_buf(flat, rows, cols);
    if (!tensor_math_results(flat, (int64_t)rows * cols, "log_softmax")) {
        free(flat); return make_null();
    }
    Value *result = flat_to_like(tensor, flat, rows, cols, "log_softmax");   /* #1093 */
    free(flat);
    return result ? result : make_null();
}

static Value* tensor_zeros_like(Value *arg, int depth);

/* ==== BUILTIN: relu ==== */
/* relu of tensor → x < 0 ? 0 : x (preserving NaN). Works on 1D or 2D. */
Value* builtin_tensor_relu(Value *arg) {
    BOOL_REFUSE(arg, "relu");
    ARG_GUARD(arg && !val_is_number(arg) && arg->type != VAL_LIST && arg->type != VAL_BUFFER,
              "relu", "a number or tensor", make_null());
    /* #632: a scalar is the degenerate element-wise case, like sqrt/exp/log. */
    if (arg && val_is_number(arg)) {
        double x = eigs_arithmetic_float(arg, "relu");
        if (g_has_error) return make_null();
        double result = eigs_math_result_named(x < 0.0 ? 0.0 : x, "relu");
        return g_has_error ? make_null() : make_float(result);
    }
    /* #1093: buffers go through the same flatten path and come back as
     * buffers via flat_to_like — one implementation, not two. */
    int rows, cols;
    double *flat = tensor_to_flat(arg, &rows, &cols, "relu", TENSOR_ARITHMETIC);
    /* #3344: after validation, no flat data and no error means zero cells.
     * Mirror the input to keep buffer dimensions and create fresh empty rows. */
    if (!flat) return g_has_error ? make_null() : tensor_zeros_like(arg, 0);
    for (int i = 0; i < rows * cols; i++)
        if (flat[i] < 0.0) flat[i] = 0.0;
    if (!tensor_math_results(flat, (int64_t)rows * cols, "relu")) {
        free(flat); return make_null();
    }
    Value *result = flat_to_like(arg, flat, rows, cols, "relu");
    free(flat);
    return result ? result : make_null();
}

/* ==== BUILTIN: leaky_relu ==== */
/* leaky_relu of tensor → x < 0 ? 0.01*x : x. Works on 1D or 2D. */
Value* builtin_tensor_leaky_relu(Value *arg) {
    BOOL_REFUSE(arg, "leaky_relu");
    ARG_GUARD(arg && !val_is_number(arg) && arg->type != VAL_LIST && arg->type != VAL_BUFFER,
              "leaky_relu", "a number or tensor", make_null());
    /* #632: scalar is the degenerate element-wise case. */
    if (arg && val_is_number(arg)) {
        double x = eigs_arithmetic_float(arg, "leaky_relu");
        if (g_has_error) return make_null();
        double result = eigs_math_result_named(x < 0.0 ? 0.01 * x : x, "leaky_relu");
        return g_has_error ? make_null() : make_float(result);
    }
    /* flat-buffer fast path (#973), the twin of relu's. */
    if (arg && arg->type == VAL_BUFFER) {
        Value *res = make_buffer_like(arg);
        if (!res) return make_null();
        for (int i = 0; i < arg->data.buffer.count; i++) {
            double x = arg->data.buffer.data[i];
            res->data.buffer.data[i] = eigs_math_result_named((x < 0.0) ? 0.01 * x : x, "leaky_relu");
            if (g_has_error) { val_decref(res); return make_null(); }
        }
        return res;
    }
    int rows, cols;
    double *flat = tensor_to_flat(arg, &rows, &cols, "leaky_relu", TENSOR_ARITHMETIC);
    /* As in relu, preserve empty lists only after validating every row. */
    if (!flat) return g_has_error ? make_null() : tensor_zeros_like(arg, 0);
    for (int i = 0; i < rows * cols; i++)
        if (flat[i] < 0.0) flat[i] *= 0.01;
    if (!tensor_math_results(flat, (int64_t)rows * cols, "leaky_relu")) {
        free(flat); return make_null();
    }
    Value *result = flat_to_like(arg, flat, rows, cols, "leaky_relu");   /* #1093 */
    free(flat);
    return result ? result : make_null();
}

/* ==== BUILTIN: mean ==== */
Value* builtin_tensor_mean(Value *arg) {
    /* flat-buffer path (#973): the twin of sum's. An empty buffer averages
     * to 0.0 like an empty list (no 0/0). */
    if (arg && arg->type == VAL_BUFFER) {
        int n = arg->data.buffer.count;
        /* the mean over zero elements, as for `mean of []` below;
         * the division would be 0/0. A buffer is a valid argument, so this
         * is not a type guard and strict must not raise. */
        if (n == 0) return make_float(0.0);
        double s = 0.0;
        for (int i = 0; i < n; i++) {
            double x = buffer_read_f64(arg, i);
            if (g_has_error) return make_null();
            s = eigs_math_result(s + x);
        }
        return make_float(eigs_math_result(s / n));
    }
    /* tensor_total returns zero for both empty tensors and non-tensors.
     * Check the type first so only an empty tensor gets the identity. */
    ARG_GUARD(arg && !val_is_number(arg) && arg->type != VAL_LIST
              && arg->type != VAL_BUFFER,   /* #1093 */
              "mean", "a number, a list of numbers or a buffer", make_float(0.0));
    int64_t total = tensor_reduction_count(arg, "mean");
    if (total < 0) return make_null();
    /* nothing to average, and the division below would be 0/0. The
     * non-tensor case is gone (guarded above), so this line now carries one
     * verdict only: `mean of []` is the empty mean and strict must not raise. */
    if (total == 0) return make_float(0.0);
    double sum = 0.0;
    if (!tensor_accumulate(arg, 0, &sum)) return make_null();
    return make_float(eigs_math_result(sum / (double)total));
}

/* ==== BUILTIN: sum ==== */
/* List reductions consume doubles from left to right (#2444); retain the
 * existing exact-integer sum and the buffer data boundary. */
/* C2/C4 and (A): decide the reduction kind before adding. A later float
 * makes the whole reduction floating, so an int prefix must not overflow. */
static int tensor_sum_has_float(Value *v) {
    if (!v) return 0;
    if (v->type == VAL_FLOAT || v->type == VAL_BUFFER) return 1;
    if (v->type != VAL_LIST) return 0;
    int has_float = 0;
    for (int i = 0; i < v->data.list.count; i++) {
        EIGS_VIEW(child);
        has_float |= tensor_sum_has_float(list_get_view(v, i, &child));
    }
    return has_float;
}

static int tensor_sum_into(Value *v, EigsNum *sum) {
    if (!v) return 1;
    if (val_is_number(v)) {
        EigsNum n = eigs_arithmetic_number(v, "sum");
        if (g_has_error) return 0;
        if (sum->is_int) {
            int64_t result;
            if (__builtin_add_overflow(sum->value.i64, n.value.i64, &result)) {
                rt_error(EK_VALUE, 0, "sum: int64 overflow in '+'");
                return 0;
            }
            sum->value.i64 = result;
        } else {
            double d = n.is_int ? (double)n.value.i64 : n.value.f64;
            sum->value.f64 = eigs_math_result(sum->value.f64 + d);
            if (g_has_error) return 0;
        }
    } else if (v->type == VAL_BUFFER) {
        for (int i = 0; i < v->data.buffer.count; i++) {
            double d = buffer_read_f64(v, i);
            if (g_has_error) return 0;
            sum->value.f64 = eigs_math_result(sum->value.f64 + d);
            if (g_has_error) return 0;
        }
    } else if (v->type == VAL_LIST) {
        for (int i = 0; i < v->data.list.count; i++) {
            EIGS_VIEW(child);
            if (!tensor_sum_into(list_get_view(v, i, &child), sum)) return 0;
        }
    }
    return 1;
}

Value* builtin_tensor_sum(Value *arg) {
    ARG_GUARD(arg && !val_is_number(arg) && arg->type != VAL_LIST && arg->type != VAL_BUFFER,
              "sum", "a number, a list of numbers or a buffer", make_float(0.0));
    /* #1649: validate every leaf before either kind selection or arithmetic,
     * so a malformed tail cannot be hidden by an overflowing int prefix. */
    int64_t element_index = 0;
    (void)tensor_total(arg, "sum", &element_index, 0);
    if (g_has_error) return make_null();
    EigsNum sum = { .is_int = !tensor_sum_has_float(arg), .value = { .i64 = 0 } };
    if (g_has_error) return make_null();
    /* Explicitly initialize the active union arm rather than assuming all-bits
     * zero is the floating identity on every target. */
    if (!sum.is_int) sum.value.f64 = 0.0;
    if (!tensor_sum_into(arg, &sum)) return make_null();
    return sum.is_int ? make_int(sum.value.i64) : make_float(sum.value.f64);
}

/* norm of a → L2 (Euclidean) norm = sqrt(sum_i a[i]^2). Buffers and tensors. */
Value* builtin_tensor_norm(Value *arg) {
    if (arg && arg->type == VAL_BUFFER) {
        int n = arg->data.buffer.count;
        double s = 0.0;
        for (int i = 0; i < n; i++) {
            double x = buffer_read_f64(arg, i);
            s = eigs_math_result(s + eigs_math_result(x * x));
            if (g_has_error) return make_null();
        }
        return make_float(eigs_math_result(sqrt(s)));
    }
    /* tensor_total returns zero for both empty tensors and non-tensors.
     * Check the type first so only an empty tensor gets the identity. */
    ARG_GUARD(arg && !val_is_number(arg) && arg->type != VAL_LIST
              && arg->type != VAL_BUFFER,   /* #1093 */
              "norm", "a number, a list of numbers or a buffer", make_float(0.0));
    int64_t total = tensor_reduction_count(arg, "norm");
    if (total < 0) return make_null();
    /* the L2 norm over zero elements is sqrt(0) = 0, exactly what the
     * loop below would produce. The non-tensor case is guarded above. */
    if (total == 0) return make_float(0.0);
    double s = 0.0;
    if (!tensor_accumulate(arg, 1, &s)) return make_null();
    return make_float(eigs_math_result(sqrt(s)));
}

/* #292: bytes a list-of-fresh-numbers tensor of `n` elements costs — one Value
 * per number plus its slot pointer. Used to charge the sandbox budget. */
#define TENSOR_LIST_ELEM_BYTES (sizeof(Value) + sizeof(Value *))

/* ==== BUILTIN: zeros ==== */
/* zeros of n → a BUFFER of n zeros (#1093); zeros of [rows, cols] → 2D list */
Value* builtin_tensor_zeros(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "zeros");
    BOOL_REFUSE(arg, "zeros");
    if (!arg) return make_null();
    /* #1093 (breaking, documented): `zeros of n` is the FLAT numeric
     * container — a VAL_BUFFER of n doubles, not a list of n boxed numbers.
     * `zeros of [rows, cols]` below is unchanged and still builds the nested
     * list tensor. Consumers reach for `zeros` because it is the natural name
     * (dynamics' `x is zeros of n`, iLambdaAi's `b is zeros of (w * w)`), and
     * the list cost a Value per element on the VM and 12.4x on the AOT
     * (ouroboros#170). make_shaped_buffer carries the sandbox charge, which
     * is now 8 bytes/element instead of TENSOR_LIST_ELEM_BYTES. */
    if (val_is_number(arg)) {
        int64_t n64 = eigs_int_arg(arg, "zeros");
        if (g_has_error) return make_null();
        if (!eigs_tensor_count_valid(n64, "zeros")) return make_null();
        Value *out = make_shaped_buffer(0, EIGS_NARROW(int, n64), "zeros");
        return out ? out : make_null();
    }
    /* zeros of [rows, cols] → 2D */
    if (arg->type == VAL_LIST && arg->data.list.count >= 2
        && (list_elem_type(arg, 0) == VAL_FLOAT || list_elem_type(arg, 0) == VAL_INT)
        && (list_elem_type(arg, 1) == VAL_FLOAT || list_elem_type(arg, 1) == VAL_INT)) {
        int64_t rows64 = eigs_list_int(arg, 0, "zeros");
        int64_t cols64 = eigs_list_int(arg, 1, "zeros");
        if (g_has_error) return make_null();
        int total = builtin_matrix_count(rows64, cols64, "zeros");
        if (total < 0) return make_null();
        /* An empty dimension makes the product zero. Keep the independent
         * dimension bound for the nested-list representation in that case. */
        if (rows64 > EIGS_TENSOR_MAX_ELEMENTS || cols64 > EIGS_TENSOR_MAX_ELEMENTS) {
            rt_error(EK_LIMIT, 0, "zeros: dimension %lld is over the %d-element cap",
                     (long long)(rows64 > cols64 ? rows64 : cols64), EIGS_TENSOR_MAX_ELEMENTS);
            return make_null();
        }
        if (!sandbox_charge(EIGS_NARROW(size_t, total) * TENSOR_LIST_ELEM_BYTES)) return make_null();
        int rows = EIGS_NARROW(int, rows64), cols = EIGS_NARROW(int, cols64);
        Value *outer = make_list(rows);
        for (int r = 0; r < rows; r++) {
            Value *row = make_list(cols);
            for (int c = 0; c < cols; c++) list_append_owned(row, make_float(0.0));
            list_append_owned(outer, row);
        }
        return outer;
    }
    ARG_GUARD(1, "zeros", "a number or [rows, columns]", make_null());
}

/* ==== BUILTIN: zeros_like ==== */
/* zeros_like of t → zeros matching t's shape AND container (buffer→buffer) */
static Value* tensor_zeros_like(Value *arg, int depth) {
    if (!arg) return make_null();
    /* a number is a valid argument and this IS the value being
     * constructed — the zero of the same shape, which for a scalar is 0.0.
     * It is the scalar leaf of the recursion below, not a guard. */
    if (val_is_number(arg)) return make_float(0.0);
    if (arg->type == VAL_LIST) {
        if (depth >= VALUE_NEST_MAX) { value_depth_error("zeros_like"); return make_null(); }
        Value *out = make_list(arg->data.list.count);
        for (int i = 0; i < arg->data.list.count; i++) {
            EIGS_VIEW(child_view);
            list_append_owned(out, tensor_zeros_like(list_get_view(arg, i, &child_view), depth + 1));
            if (g_has_error) { val_decref(out); return make_null(); }
        }
        return out;
    }
    /* #1093: a buffer's zero is a zero BUFFER of the same shape, not the
     * scalar 0.0 the guard below used to hand back. */
    if (arg->type == VAL_BUFFER) {
        Value *out = make_buffer_like(arg);
        return out ? out : make_null();
    }
    /* Every shape zeros_like can mirror exits above, so `arg` is none of them
     * (a string, a dict, a function). */
    ARG_GUARD(1, "zeros_like", "a number, a list or a buffer", make_float(0.0));
}

Value* builtin_tensor_zeros_like(Value *arg) { return tensor_zeros_like(arg, 0); }

/* Index vectors accept lists and buffers. N5 checks exactness before the
 * caller applies its bounds policy; retain int64 until that check. */
static int flat_count(Value *v) {
    if (!v) return 0;
    if (v->type == VAL_LIST) return v->data.list.count;
    if (v->type == VAL_BUFFER) return v->data.buffer.count;
    return 0;
}
static int flat_is_vector(Value *v) {
    return v && (v->type == VAL_LIST || v->type == VAL_BUFFER);
}
static int64_t flat_index_at(Value *v, int i, const char *who) {
    if (v->type == VAL_LIST)
        return eigs_slot_int(list_slot(v, i), who);
    int64_t index = 0;
    if (!buffer_index_at(v, i, &index, who)) return 0;
    return index;
}
/* #973: a non-numeric element of an index LIST has no index, and reporting it
 * as "index -1 out of range" would name the wrong fault. Buffers hold doubles,
 * so every element is a number by construction. */
static int flat_index_is_num(Value *v, int i) {
    return v->type != VAL_LIST || (list_elem_type(v, i) == VAL_FLOAT || list_elem_type(v, i) == VAL_INT);
}

/* Validate and copy selectors in one pass. Sparse writers and numerical-loss
 * callbacks may mutate the selector's backing value, so validation alone is
 * not a stable guarantee for later reads. The caller owns *snapshot_out. */
static int snapshot_flat_indices(Value *indices, int limit, const char *name,
                                 const char *axis, int **snapshot_out,
                                 int *count_out) {
    int count = flat_count(indices);
    int *snapshot = xcalloc(count > 0 ? count : 1, sizeof(*snapshot));
    for (int i = 0; i < count; i++) {
        if (!flat_index_is_num(indices, i)) {
            rt_error(EK_TYPE, 0, "%s: index %d is %s (expected a number)",
                     name, i, val_type_name(list_elem_type(indices, i)));
            free(snapshot);
            return 0;
        }
        int64_t index = flat_index_at(indices, i, name);
        if (g_has_error) {
            free(snapshot);
            return 0;
        }
        if (index < 0 || index >= limit) {
            rt_error(EK_INDEX, 0, "%s: %s index %lld out of range (length %d)",
                     name, axis, (long long)index, limit);
            free(snapshot);
            return 0;
        }
        snapshot[i] = EIGS_NARROW(int, index);
    }
    *snapshot_out = snapshot;
    *count_out = count;
    return 1;
}

static int validate_list_columns_snapshot(const int *indices, int count,
                                          Value *matrix, const char *name,
                                          const char *operand) {
    for (int i = 0; i < count; i++) {
        int column = indices[i];
        for (int row = 0; row < matrix->data.list.count; row++) {
            Value *values = list_get_ref(matrix, row);
            if (values && values->type == VAL_LIST &&
                column >= values->data.list.count) {
                rt_error(EK_INDEX, 0,
                    "%s: column index %d out of range for %s row %d (length %d)",
                    name, column, operand, row, values->data.list.count);
                return 0;
            }
        }
    }
    return 1;
}

/* ==== BUILTIN: gather ==== */
/* gather of [tensor, indices, dim] -> select one element per row by index.
 *
 * An out-of-range index RAISES `index_range`, in EVERY form: list or buffer,
 * per-row vector of indices or a scalar index into a 1-D tensor.
 *
 * Reconciled at integration (#973 vs #1093). #1093 folded an out-of-range
 * index on the new buffer path to 0.0 because the list path did; #973 raised
 * on it, because "a 0 in a Q-value or a log-prob is indistinguishable from a
 * real 0". Both cannot be true of one builtin, and the answer must not depend
 * on the container — #1093's whole contract is that a buffer is accepted
 * WHEREVER a flat numeric list is, so one logical input has one answer.
 * Settled on the raise, and the list path moves with it:
 *   - there is no element at an out-of-range index, so 0.0 is a stand-in for
 *     a rejected input, which is the fail-soft class #971/#975 are removing;
 *   - `gather`'s own dual `scatter_add` (#973) raises on exactly this index,
 *     so folding here would make the forward pass quiet and the backward pass
 *     loud for the same bad index;
 *   - the `[]` operator and `matmul`'s #512 discipline already raise.
 * A per-row raise is unconditional, not strict-gated, for the same reason
 * matmul's shape refusal is: it reports an argument that has no answer, not
 * a documented soft answer.
 *
 * Per-row selection raises type_mismatch at the first selected position
 * without a row (#2799). Only positions paired with an index are read. */
Value* builtin_tensor_gather(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "gather");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "gather", "[tensor, indices]", make_null());
    EIGS_VIEW(tensor_view);
    Value *tensor = list_get_view(arg, 0, &tensor_view);
    EIGS_VIEW(indices_view);
    Value *indices = list_get_view(arg, 1, &indices_view);
    /* #1093 + #973: a buffer tensor. A shaped (2-D) buffer with one index per
     * row selects one element per row and yields a buffer; an unshaped (1-D)
     * buffer with a scalar index yields that element. */
    if (tensor->type == VAL_BUFFER) {
        if (val_is_number(indices) && tensor->data.buffer.rows == 0) {
            int64_t idx = eigs_int_arg(indices, "gather");
            if (g_has_error) return make_null();
            if (idx < 0 || idx >= tensor->data.buffer.count) {
                rt_error(EK_INDEX, 0, "gather: index %lld out of range (length %d)",
                         (long long)idx, tensor->data.buffer.count);
                return make_null();
            }
            return make_float(buffer_read_f64(tensor, idx));
        } else if (flat_is_vector(indices)) {
            int shaped = tensor->data.buffer.rows > 0;
            int rows = shaped ? tensor->data.buffer.rows : tensor->data.buffer.count;
            int cols = tensor->data.buffer.cols;
            int icount = flat_count(indices);
            int n = rows < icount ? rows : icount;
            if (!shaped && n > 0) {
                rt_error(EK_TYPE, 0, "gather: row 0 requires a matrix (got a 1-D buffer)");
                return make_null();
            }
            Value *out = make_shaped_buffer(0, n, "gather");
            if (!out) return make_null();
            for (int i = 0; i < n; i++) {
                if (!flat_index_is_num(indices, i)) {
                    val_decref(out);
                    rt_error(EK_TYPE, 0, "gather: index %d is %s (expected a number)",
                             i, val_type_name(list_elem_type(indices, i)));
                    return make_null();
                }
                int64_t idx = flat_index_at(indices, i, "gather");
                if (g_has_error) { val_decref(out); return make_null(); }
                if (idx < 0 || idx >= cols) {
                    val_decref(out);
                    rt_error(EK_INDEX, 0,
                             "gather: column index %lld out of range for row %d (cols %d)",
                             (long long)idx, i, cols);
                    return make_null();
                }
                out->data.buffer.data[i] = tensor->data.buffer.data[(int64_t)i * cols + idx];
            }
            return out;
        }
    }
    /* Simple case: 2D tensor, 1D indices → select one element per row */
    if (tensor->type == VAL_LIST && flat_is_vector(indices)) {
        int icount = flat_count(indices);
        int n = tensor->data.list.count < icount
              ? tensor->data.list.count : icount;
        Value *out = make_list(n);
        for (int i = 0; i < n; i++) {
            /* list_get_ref is NULL for an immediate number (a double or a small int), not for a boxed int: test the type first. */
            ValType row_t = list_elem_type(tensor, i);
            if (row_t != VAL_LIST) {
                val_decref(out);
                rt_error(EK_TYPE, 0, "gather: row %d is %s (expected a list)",
                         i, val_type_name(row_t));
                return make_null();
            }
            Value *row = list_get_ref(tensor, i);
            if (!flat_index_is_num(indices, i)) {
                val_decref(out);
                rt_error(EK_TYPE, 0, "gather: index %d is %s (expected a number)",
                         i, val_type_name(list_elem_type(indices, i)));
                return make_null();
            }
            int64_t idx = flat_index_at(indices, i, "gather");
            if (g_has_error) { val_decref(out); return make_null(); }
            if (idx < 0 || idx >= row->data.list.count) {
                val_decref(out);
                rt_error(EK_INDEX, 0,
                         "gather: column index %lld out of range for row %d (cols %d)",
                         (long long)idx, i, row->data.list.count);
                return make_null();
            }
            /* #1637 round 4: the selected cell is read as a number -- a
             * bool there raised nothing and read as 0 (critic r3). */
            EigsNum cell = eigs_slot_elem_number(list_slot(row, EIGS_NARROW(int, idx)), "gather");
            if (g_has_error) { val_decref(out); return make_null(); }
            list_append_owned(out, cell.is_int ? make_int(cell.value.i64) : make_float(cell.value.f64));
        }
        return out;
    }
    /* 1D tensor, scalar index */
    if (tensor->type == VAL_LIST && val_is_number(indices)) {
        int64_t idx = eigs_int_arg(indices, "gather");
        if (g_has_error) return make_null();
        if (idx < 0 || idx >= tensor->data.list.count) {
            rt_error(EK_INDEX, 0, "gather: index %lld out of range (length %d)",
                     (long long)idx, tensor->data.list.count);
            return make_null();
        }
        EigsNum cell = eigs_slot_elem_number(list_slot(tensor, EIGS_NARROW(int, idx)), "gather");   /* #1637 round 4 */
        if (g_has_error) return make_null();
        return cell.is_int ? make_int(cell.value.i64) : make_float(cell.value.f64);
    }
    /* Bounds errors raise above. Only an invalid tensor or index type
     * reaches this guard, regardless of strict mode. */
    ARG_GUARD(1, "gather", "a tensor and an index or index vector", make_float(0.0));
    return make_null();   /* unreachable: the guard above always returns, but
                           * -O0 does not fold its constant test (#1775) */
}

/* ==== Helper: call a user-defined EigenScript function from C ====
 *
 * Contract: `arg` is BORROWED (every caller — sort_by's list element, the
 * gradient helpers' `nul` — keeps its own ref), and the returned value is
 * OWNED by the caller. The VAL_FN path satisfies that naturally; the
 * VAL_BUILTIN path must run the borrow protocol with caller_owns_arg=0
 * (#720), or `sort_by of [xs, num]` frees every element of xs. */
Value* call_eigs_fn(Value *fn, Value *arg) {
    if (fn->type == VAL_BUILTIN) {
        /* free_val CONSUMES a reference. Our caller only lends us `arg`, so
         * hand the builtin one of our own making — otherwise it drops the
         * caller's, and `sort_by of [xs, free_val]` leaves xs pointing at
         * freed elements. `arg` is gone afterwards either way, so never
         * read it below (the VM sites guard the same way). */
        Value *result = eigs_call_builtin(fn, arg);
        if (!result) return make_null();
        vm_borrow_compensate(arg, result, 0, fn, NULL);
        return result;
    }
    if (fn->type != VAL_FN) return make_null();
    /* Only a multi-parameter callback spreads a list element. Use the
     * same count for the arity check and the default-parameter prologue. */
    int pc = fn->data.fn.param_count;
    int spread = pc > 1 && arg && arg->type == VAL_LIST;
    int supplied = spread ? arg->data.list.count : (pc >= 1 && arg ? 1 : 0);
    if (!vm_check_arity(fn, supplied, 0)) return make_null();
    Env *call_env = env_new(fn->data.fn.closure);
    if (spread) {
        int n = arg->data.list.count;
        for (int pi = 0; pi < pc && pi < n; pi++)
            env_set_local_owned(call_env, fn->data.fn.params[pi], list_get_owned(arg, pi));
        /* Bind defaulted slots by name before running the prologue. */
#ifdef EIGS_TEST_HOOK_UNDERARITY
        if (n < pc) eigs_underarity_hook_skip(pc - n, 0);   /* #2754 fixture */
#else
        for (int pi = n; pi < pc; pi++)
            env_set_local_owned(call_env, fn->data.fn.params[pi], make_null());
#endif
    } else if (pc == 1) {
        env_set_local(call_env, fn->data.fn.params[0], arg);
    } else if (pc > 1) {
        /* A scalar supplies one argument. Every later slot has a default. */
        env_set_local(call_env, fn->data.fn.params[0], arg);
#ifdef EIGS_TEST_HOOK_UNDERARITY
        eigs_underarity_hook_skip(pc - 1, 0);   /* #2754 fixture */
#else
        for (int pi = 1; pi < pc; pi++)
            env_set_local_owned(call_env, fn->data.fn.params[pi], make_null());
#endif
    }
    /* param_count == 0: no params to bind */
    if (fn->data.fn.body_count == -1) {
        /* Bytecode function */
        EigsChunk *chunk = (EigsChunk *)fn->data.fn.body;
        Value *result = vm_execute_argc(chunk, call_env, supplied);
        env_decref(call_env);
        return result ? result : make_null();
    }
    /* AST-based function — should not happen after bytecode migration */
    env_decref(call_env);
    return make_null();
}

/* ==== BUILTIN: random_normal ==== */
/* random_normal of [rows, cols, scale] → 2D, or random_normal of [len, scale] → 1D */
Value* builtin_random_normal(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "random_normal");
    /* #1750: every dimension and scale reader precedes the tape seam. */
    BOOL_REFUSE(arg, "random_normal");
    ARG_GUARD(!arg || arg->type != VAL_LIST ||
              (arg->data.list.count != 2 && arg->data.list.count != 3),
              "random_normal", "[length, scale] or [rows, columns, scale]", make_null());
    int argc = arg->data.list.count;
    int rows = 0, cols = 0;
    double scale = 1.0;
    if (argc == 2 || argc == 3) {
        int64_t r, c = 1;
        if (!eigs_list_int_range(arg, 0, INT_MIN, INT_MAX, &r, "random_normal"))
            return make_null();
        if (argc == 3 && !eigs_list_int_range(arg, 1, INT_MIN, INT_MAX, &c, "random_normal"))
            return make_null();
        scale = eigs_list_float(arg, argc - 1, "random_normal");
        if (g_has_error) return make_null();
        rows = EIGS_NARROW(int, r);
        cols = EIGS_NARROW(int, c);
    }
    TRACE_NONDET_TAKE("random_normal");
    /* Keep the full shape even if the cap refuses a list and only a
     * prefix survives. Replay must attempt the same initial allocation. */
    TraceSamples samples = {0};
    int recording = g_trace_enabled && !trace_host_depth;
    int matrix = argc == 3;
    Value *out = make_list(rows);
    if (recording) trace_samples_open(&samples);
    for (int r = 0; r < (matrix ? rows : 1); r++) {
        Value *row = matrix ? make_list(cols) : out;
        if (recording && matrix) trace_samples_open(&samples);
        for (int c = 0; c < (matrix ? cols : rows); c++) {
            double u1 = 1.0 - eigs_random_double();
            double u2 = eigs_random_double();
            double z = sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
            double sample = eigs_math_result(z * scale);
            list_append_owned(row, make_float(sample));
            if (recording) trace_samples_add(&samples, sample);
        }
        if (matrix) {
            list_append_owned(out, row);
            if (recording) trace_samples_close(&samples, NULL);
        }
    }
    if (recording) trace_samples_close(&samples, "random_normal");
    return out;
}

/* ==== BUILTIN: shape ==== */
/* shape of tensor → [rows, cols] for 2D, [len] for 1D */
Value* builtin_tensor_shape(Value *arg) {
    if (!arg) return make_null();
    if (val_is_number(arg)) {
        Value *out = make_list(0);
        return out; /* scalar: empty shape */
    }
    if (arg->type == VAL_BUFFER) {
        /* shaped buffer -> [rows, cols]; unshaped -> [count] */
        if (arg->data.buffer.rows > 0) {
            Value *out = make_list(2);
            list_append_owned(out, make_int(arg->data.buffer.rows));
            list_append_owned(out, make_int(arg->data.buffer.cols));
            return out;
        }
        Value *out = make_list(1);
        list_append_owned(out, make_int(arg->data.buffer.count));
        return out;
    }
    ARG_GUARD(arg->type != VAL_LIST, "shape", "a number, buffer, or list tensor", make_null());
    if (arg->data.list.count == 0) {
        Value *out = make_list(1);
        list_append_owned(out, make_int(0));
        return out;
    }
    if (list_elem_type(arg, 0) == VAL_LIST) {
        EIGS_VIEW(first_view);
        Value *first = list_get_view(arg, 0, &first_view);
        /* 2D */
        Value *out = make_list(2);
        list_append_owned(out, make_int(arg->data.list.count));
        list_append_owned(out, make_int(first->data.list.count));
        return out;
    }
    /* 1D */
    Value *out = make_list(1);
    list_append_owned(out, make_int(arg->data.list.count));
    return out;
}

/* ==== BUILTIN: numerical_grad ==== */
static double numerical_loss(Value *loss_fn, Value *arg, const char *who,
                             int *loss_valid) {
    if (!*loss_valid) return 0.0;
    Value *loss = call_eigs_fn(loss_fn, arg);
    if (loss && val_is_number(loss)) {
        double result = eigs_float_arg(loss, who);
        val_decref(loss);
        return result;
    }
    if (loss) val_decref(loss);
    if (!g_has_error)
        rt_error(EK_TYPE, 0, "%s: expected loss function to return a number", who);
    *loss_valid = 0;
    return 0.0;
}

/* Always restore the perturbed cell, including on a callback or math error. */
static double buffer_gradient(double *cell, double eps, Value *fn, Value *arg,
                              const char *who, int *valid) {
    double saved = *cell;
    double plus = eigs_math_result(saved + eps);
    if (g_has_error) { *valid = 0; return 0.0; }
    *cell = plus;
    double lp = numerical_loss(fn, arg, who, valid);
    if (!g_has_error) *cell = eigs_math_result(saved - eps);
    double lm = g_has_error ? 0.0 : numerical_loss(fn, arg, who, valid);
    *cell = saved;
    if (g_has_error) { *valid = 0; return 0.0; }
    double result = eigs_math_result((lp - lm) / (2.0 * eps));
    if (g_has_error) *valid = 0;
    return result;
}

/* A loss callback is arbitrary user code.  Validate the complete loop-bound
 * invariant before using any slot after it returns, not merely the cell that
 * was just perturbed.  For matrix rows, also validate the parent shape and
 * identity.  The caller retains container so restoration never targets a
 * callback's replacement row. */
/* Store a checked arithmetic perturbation and return its exact IEEE value
 * for restoration checks after an arbitrary callback. Transport is pure. */
static double gradient_perturb(Value *container, int index, double value, int *valid) {
    if (g_has_error) {
        /* A strict math trap suppresses the loss call. A pre-existing
         * allocation refusal retains the #2623 callback contract. */
        if (!isfinite(value)) *valid = 0;
        return value;
    }
    list_set_f64(container, index, value);
    double stored = value;
    list_get_f64(container, index, &stored);
    return stored;
}

/* Restore the exact owned numeric slot saved before a perturbation.  Copy it
 * into the container so the caller can release its pin on every exit path. */
static void gradient_restore(Value *container, int index, EigsSlot old_slot) {
    list_set_slot_owned(container, index, slot_read_owned(old_slot));
}

static int gradient_container_unchanged(Value *container, int expected_len,
                                        const Value *parent, int expected_parent_len,
                                        int row, int index, EigsSlot old_slot,
                                        double written_val) {
    int unchanged = container && container->type == VAL_LIST &&
                    container->data.list.count == expected_len;
    if (parent) {
        unchanged = unchanged && parent->type == VAL_LIST &&
                    parent->data.list.count == expected_parent_len &&
                    row >= 0 && row < parent->data.list.count &&
                    list_get_ref(parent, row) == container;
    }
    if (unchanged) return 1;

    /* Restore only when the old index still contains exactly the value this
     * perturbation wrote.  A callback can insert or remove before the index,
     * in which case that index names a different cell and must be left alone. */
    double current_val;
    if (container && container->type == VAL_LIST && index >= 0 &&
        index < container->data.list.count &&
        list_get_f64(container, index, &current_val) && current_val == written_val)
        gradient_restore(container, index, old_slot);
    rt_error(EK_VALUE, 0, "param mutated during gradient");
    return 0;
}

/* numerical_grad of [loss_fn, param, eps]
 * Computes central finite-difference gradient for every element of param.
 * loss_fn is a VAL_FN that takes null and returns a scalar loss.
 * param is a 1D or 2D tensor (VAL_LIST).
 * Returns gradient tensor matching param shape. */
/* #1637: the cells a numeric-gradient / SGD builtin reads (and, for the
 * numerical_grad family, writes in place) must be numbers. A bool cell used
 * to read as 0, and numerical_grad_rows/_cols then wrote the perturbed value
 * into it in place -- into the immortal true/false singleton. So every cell
 * and every row is checked up front, before anything is mutated, and ANY
 * non-number -- a bool, a string, or a null where a row or cell belongs --
 * raises a type error in EVERY strict mode, EIGS_STRICT=0 included (owner
 * decision, round 5: fail loud, the #975 direction; v0.44.0 skipped null
 * rows and read non-number cells as 0). Index lists get the same check, so
 * a bool index is refused, never skipped as "-1". */
static int tensor_cells_numeric(const Value *v, const char *who) {
    if (!v || v->type != VAL_LIST) return 1;
    for (int i = 0; i < v->data.list.count; i++) {
        ValType et = list_elem_type(v, i);
        const Value *e = et == VAL_LIST ? list_get_ref(v, i) : NULL;
        if (et == VAL_LIST) {
            for (int c = 0; c < e->data.list.count; c++)
                if ((list_elem_type(e, c) != VAL_FLOAT && list_elem_type(e, c) != VAL_INT)) {
                    eigs_slot_float(list_slot(e, c), who);
                    return 0;
                }
        } else if ((et != VAL_FLOAT && et != VAL_INT)) {
            eigs_slot_float(list_slot(v, i), who);
            return 0;
        }
    }
    return 1;
}

Value* builtin_numerical_grad(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "numerical_grad");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "numerical_grad", "a 3-argument list", make_null());
    EIGS_VIEW(loss_fn_view);
    Value *loss_fn = list_get_view(arg, 0, &loss_fn_view);
    EIGS_VIEW(param_view);
    Value *param = list_get_view(arg, 1, &param_view);
    ARG_GUARD(!param || (param->type != VAL_LIST && param->type != VAL_BUFFER),
              "numerical_grad", "a list or buffer parameter tensor", make_null());
    /* #1637: the optional eps: null keeps the default, a number sets it,
     * anything else (a bool) raises instead of silently meaning the default. */
    double eps = 0.001;
    eigs_slot_opt_float(list_slot(arg, 2), &eps, __func__);
    if (g_has_error) return make_null();
    if (!tensor_cells_numeric(param, "numerical_grad")) return make_null();
    if (eps <= 0) eps = 0.001;
    int loss_valid = 1;

    /* #1093: a buffer param is a flat numeric tensor — perturb the doubles in
     * place and return a gradient buffer of the same shape. */
    if (param->type == VAL_BUFFER) {
        Value *grad = make_buffer_like(param);
        if (!grad) return make_null();
        Value *bnul = make_null();
        for (int i = 0; i < param->data.buffer.count; i++) {
            grad->data.buffer.data[i] = buffer_gradient(&param->data.buffer.data[i], eps,
                    loss_fn, bnul, "numerical_grad", &loss_valid);
            if (!loss_valid) break;
        }
        val_decref(bnul);
        if (!loss_valid) { val_decref(grad); return make_null(); }
        return grad;
    }
    if (param->type != VAL_LIST) return make_null();
    Value *nul = make_null();   /* shared arg for loss_fn calls */

    /* Check if 1D or 2D */
    int is_2d = (param->data.list.count > 0 && list_elem_type(param, 0) == VAL_LIST);

    if (!is_2d) {
        /* 1D param */
        int len = param->data.list.count;
        Value *grad = make_list(len);
        for (int i = 0; i < len; i++) {
            EigsSlot old_slot = slot_read_owned(list_slot(param, i));
            EIGS_VIEW(cell);
            double old_val = eigs_arithmetic_float(list_get_view(param, i, &cell), __func__);
            double written = gradient_perturb(param, i, eigs_math_result(old_val + eps), &loss_valid);
            double lp = numerical_loss(loss_fn, nul, "numerical_grad", &loss_valid);
            if (!gradient_container_unchanged(param, len, NULL, 0, -1, i, old_slot, written)) {
                slot_decref(old_slot);
                goto list_grad_failed;
            }
            written = gradient_perturb(param, i, eigs_math_result(old_val - eps), &loss_valid);
            double lm = numerical_loss(loss_fn, nul, "numerical_grad", &loss_valid);
            if (!gradient_container_unchanged(param, len, NULL, 0, -1, i, old_slot, written)) {
                slot_decref(old_slot);
                goto list_grad_failed;
            }
            gradient_restore(param, i, old_slot);
            slot_decref(old_slot);
            /* Central difference */
            list_append_owned(grad, make_float(eigs_math_result((lp - lm) / (2.0 * eps))));
        }
        val_decref(nul);
        if (!loss_valid) { val_decref(grad); return make_null(); }
        return grad;
list_grad_failed:
        val_decref(nul);
        val_decref(grad);
        return make_null();
    }

    /* 2D param */
    int rows = param->data.list.count;
    Value *grad = make_list(rows);
    Value *unfinished_grad_row = NULL;
    for (int r = 0; r < rows; r++) {
        Value *row = list_get_ref(param, r);
        if (!row || row->type != VAL_LIST) { list_append_owned(grad, make_list(0)); continue; }
        int cols = row->data.list.count;
        Value *grad_row = make_list(cols);
        unfinished_grad_row = grad_row;
        for (int c = 0; c < cols; c++) {
            EigsSlot old_slot = slot_read_owned(list_slot(row, c));
            EIGS_VIEW(cell);
            double old_val = eigs_arithmetic_float(list_get_view(row, c, &cell), __func__);
            val_incref(row);
            double written = gradient_perturb(row, c, eigs_math_result(old_val + eps), &loss_valid);
            double lp = numerical_loss(loss_fn, nul, "numerical_grad", &loss_valid);
            if (!gradient_container_unchanged(row, cols, param, rows, r, c, old_slot, written)) {
                slot_decref(old_slot); val_decref(row); goto matrix_grad_failed;
            }
            written = gradient_perturb(row, c, eigs_math_result(old_val - eps), &loss_valid);
            double lm = numerical_loss(loss_fn, nul, "numerical_grad", &loss_valid);
            if (!gradient_container_unchanged(row, cols, param, rows, r, c, old_slot, written)) {
                slot_decref(old_slot); val_decref(row); goto matrix_grad_failed;
            }
            gradient_restore(row, c, old_slot);
            slot_decref(old_slot);
            val_decref(row);
            list_append_owned(grad_row, make_float(eigs_math_result((lp - lm) / (2.0 * eps))));
        }
        list_append_owned(grad, grad_row);
        unfinished_grad_row = NULL;
    }
    val_decref(nul);
    if (!loss_valid) { val_decref(grad); return make_null(); }
    return grad;
matrix_grad_failed:
    val_decref(nul);
    if (unfinished_grad_row) val_decref(unfinished_grad_row);
    val_decref(grad);
    return make_null();
}

/* #2495, #2444: the cells are arithmetic operands. Only the learning rate
 * uses the finite-only reader. In strict mode check all selected results
 * before writing any of them. Check again during the write pass because a
 * repeated index or aliased row can read a result written earlier in that
 * pass. If that raises, the earlier writes stand. */
static int sgd_cell(Value *prow, int pi, Value *grow, int gi, double lr, const char *who, int write) {
    EIGS_VIEW(cell);
    double pv = eigs_arithmetic_float(list_get_view(prow, pi, &cell), who);
    if (g_has_error) return 0;
    double gv = eigs_arithmetic_float(list_get_view(grow, gi, &cell), who);
    if (g_has_error) return 0;
    double out = eigs_math_result(pv - lr * gv);
    if (g_has_error) return 0;
    if (write) list_set_f64(prow, pi, out);
    return 1;
}

static int sgd_buffer_cell(double *param, double grad, double lr, int write) {
    double out = eigs_math_result(*param - lr * grad);
    if (g_has_error) return 0;
    if (write) *param = out;
    return 1;
}

/* ==== BUILTIN: sgd_update ==== */
/* sgd_update of [param, grad, lr] — in-place param = param - lr * grad */
/* #2517: the container kind named in a refused SGD pairing. */
static const char *sgd_pair_kind(const Value *v) {
    if (v->type == VAL_LIST) return "a list";
    if (v->type == VAL_BUFFER) return v->data.buffer.rows > 0 ? "a 2-D buffer" : "a 1-D buffer";
    return val_type_name(v->type);
}

static const char *sgd_row_kind(ValType type) {
    if (type == VAL_LIST) return "list";
    if (type == VAL_INT || type == VAL_FLOAT) return "number";
    return val_type_name(type);
}

/* A list's shape for sgd_update's messages (#2523): "[n]" for a flat list;
 * "[r rows: c0, c1, ...]" when any row is a list, with scalar rows shown by
 * their actual kind.  Invalid kinds are diagnosed before this is called.
 * Rows past the sixth are elided with "...". */
static void sgd_list_shape(Value *v, char *out, size_t cap) {
    int n = v->data.list.count;
    int has_list = 0;
    for (int r = 0; r < n; r++) has_list |= list_elem_type(v, r) == VAL_LIST;
    if (n == 0 || !has_list) { snprintf(out, cap, "[%d]", n); return; }
    size_t k = EIGS_NARROW(size_t, snprintf(out, cap, "[%d rows:", n));
    for (int r = 0; r < n && k < cap; r++) {
        if (r == 6) { k += EIGS_NARROW(size_t, snprintf(out + k, cap - k, " ...")); break; }
        Value *row = list_get_ref(v, r);
        ValType row_type = list_elem_type(v, r);
        if (row_type == VAL_LIST && row)
            k += EIGS_NARROW(size_t, snprintf(out + k, cap - k, "%s %d", r ? "," : "", row->data.list.count));
        else k += EIGS_NARROW(size_t, snprintf(out + k, cap - k, "%s %s", r ? "," : "",
                                   sgd_row_kind(row_type)));
    }
    if (k < cap) snprintf(out + k, cap - k, "]");
}

/* A numeric list is either a vector (all number rows) or a matrix (all list
 * rows).  Mixing the two is not a tensor.  Keep this separate from
 * tensor_cells_numeric so its long-standing leaf-kind error still wins. */
static int sgd_list_mixes_row_kinds(Value *v) {
    int has_list = 0, has_number = 0;
    for (int r = 0; r < v->data.list.count; r++) {
        ValType type = list_elem_type(v, r);
        has_list |= type == VAL_LIST;
        has_number |= type == VAL_INT || type == VAL_FLOAT;
    }
    return has_list && has_number;
}

Value* builtin_sgd_update(Value *arg) {
    STRICT_LIST_MAX(arg, 3, "sgd_update");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 3,
              "sgd_update", "[parameter tensor, gradient tensor, learning rate]", make_null());
    EIGS_VIEW(param_view);
    Value *param = list_get_view(arg, 0, &param_view);
    EIGS_VIEW(grad_view);
    Value *grad = list_get_view(arg, 1, &grad_view);
    ARG_GUARD(!param || (param->type != VAL_LIST && param->type != VAL_BUFFER) ||
              !grad || (grad->type != VAL_LIST && grad->type != VAL_BUFFER),
              "sgd_update", "params and grad of the same kind (a list or a buffer)", make_null());
    if (param->type != grad->type) {
        rt_error(EK_TYPE, 0, "sgd_update: expected params and grad of the same kind (a list or a buffer), "
                 "got %s params and %s grad", sgd_pair_kind(param), sgd_pair_kind(grad));
        return make_null();
    }
    if (param->type == VAL_LIST) {
        /* Preserve #1637's pinned leaf-kind diagnostic.  Shape comparison is
         * meaningful only after every row/cell is known to be numeric/list. */
        if (!tensor_cells_numeric(param, "sgd_update") ||
            !tensor_cells_numeric(grad, "sgd_update")) return make_null();
        int pn = param->data.list.count, gn = grad->data.list.count;
        char ps[160], gs[160];
        sgd_list_shape(param, ps, sizeof ps);
        sgd_list_shape(grad, gs, sizeof gs);
        if (sgd_list_mixes_row_kinds(param)) {
            rt_error(EK_TYPE, 0, "sgd_update: params shape %s mixes list and number rows", ps);
            return make_null();
        }
        if (sgd_list_mixes_row_kinds(grad)) {
            rt_error(EK_TYPE, 0, "sgd_update: grad shape %s mixes list and number rows", gs);
            return make_null();
        }
        if (pn != gn) {
            rt_error(EK_VALUE, 0, "sgd_update: params shape %s does not match grad shape %s", ps, gs);
            return make_null();
        }
        for (int r = 0; r < pn; r++) {
                Value *row = list_get_ref(param, r);
                Value *grow = list_get_ref(grad, r);
                ValType row_type = list_elem_type(param, r);
                ValType grow_type = list_elem_type(grad, r);
                int row_list = row_type == VAL_LIST;
                int grow_list = grow_type == VAL_LIST;
                if (row_list != grow_list) {
                    rt_error(EK_TYPE, 0, "sgd_update: params shape %s and grad shape %s differ at row %d: %s against %s",
                             ps, gs, r, sgd_row_kind(row_type), sgd_row_kind(grow_type));
                    return make_null();
                }
                if (row_list && row && grow && row->data.list.count != grow->data.list.count) {
                    rt_error(EK_VALUE, 0, "sgd_update: params shape %s and grad shape %s differ at row %d: %d against %d",
                             ps, gs, r, row->data.list.count, grow->data.list.count);
                    return make_null();
                }
        }
    } else if ((param->data.buffer.rows > 0) != (grad->data.buffer.rows > 0) ||
               (param->data.buffer.rows > 0
                ? (param->data.buffer.rows != grad->data.buffer.rows ||
                   param->data.buffer.cols != grad->data.buffer.cols)
                : param->data.buffer.count != grad->data.buffer.count)) {
        char ps[64], gs[64];
        if (param->data.buffer.rows > 0)
            snprintf(ps, sizeof ps, "%d x %d", param->data.buffer.rows, param->data.buffer.cols);
        else snprintf(ps, sizeof ps, "count %d", param->data.buffer.count);
        if (grad->data.buffer.rows > 0)
            snprintf(gs, sizeof gs, "%d x %d", grad->data.buffer.rows, grad->data.buffer.cols);
        else snprintf(gs, sizeof gs, "count %d", grad->data.buffer.count);
        rt_error(EK_VALUE, 0, "sgd_update: params shape %s does not match grad shape %s", ps, gs);
        return make_null();
    }
    /* #1637: the optional lr: null keeps the default, a number sets it,
     * anything else (a bool) raises instead of silently meaning the default. */
    double lr = 0.01;
    eigs_slot_opt_float(list_slot(arg, 2), &lr, __func__);
    if (g_has_error) return make_null();
    if (param->type != VAL_LIST &&
        (!tensor_cells_numeric(param, "sgd_update") || !tensor_cells_numeric(grad, "sgd_update"))) return make_null();

    /* #1093: both operands flat buffers — update the doubles in place. */
    if (param->type == VAL_BUFFER && grad->type == VAL_BUFFER) {
        int len = param->data.buffer.count < grad->data.buffer.count
                ? param->data.buffer.count : grad->data.buffer.count;
        for (int write = !g_strict_arithmetic; write < 2; write++)
            for (int i = 0; i < len; i++)
                if (!sgd_buffer_cell(&param->data.buffer.data[i], grad->data.buffer.data[i], lr, write))
                    return make_null();
        return list_get_return(arg, 0);
    }
    ARG_GUARD(param->type != VAL_LIST || grad->type != VAL_LIST,
              "sgd_update", "list or buffer tensors", make_null());

    int is_2d = (param->data.list.count > 0 && list_elem_type(param, 0) == VAL_LIST);

    if (!is_2d) {
        /* 1D */
        int len = param->data.list.count < grad->data.list.count
                ? param->data.list.count : grad->data.list.count;
        for (int write = !g_strict_arithmetic; write < 2; write++)
            for (int i = 0; i < len; i++)
                if (!sgd_cell(param, i, grad, i, lr, __func__, write)) return make_null();
    } else {
        /* 2D */
        int rows = param->data.list.count < grad->data.list.count
                 ? param->data.list.count : grad->data.list.count;
        for (int write = !g_strict_arithmetic; write < 2; write++) {
            for (int r = 0; r < rows; r++) {
                Value *pr = list_get_ref(param, r);
                Value *gr = list_get_ref(grad, r);
                if (!pr || pr->type != VAL_LIST || !gr || gr->type != VAL_LIST) continue;
                int cols = pr->data.list.count < gr->data.list.count
                         ? pr->data.list.count : gr->data.list.count;
                for (int c = 0; c < cols; c++)
                    if (!sgd_cell(pr, c, gr, c, lr, __func__, write)) return make_null();
            }
        }
    }
    return list_get_return(arg, 0);
}

/* ==== BUILTIN: numerical_grad_rows ==== */
/* numerical_grad_rows of [loss_fn, matrix, row_indices, eps]
 * Computes numerical gradient only for the specified rows of a 2D matrix.
 * row_indices is a 1D list of integer row indices (pre-deduplicated by caller).
 * Returns a gradient matrix of the same shape, with zero rows for untouched rows. */
/* #2509: a matrix argument is a non-empty list whose EVERY row is a list.
 * Testing row 0 alone let a number in a later row through silently. */
static int tensor_rows_all_lists(Value *m) {
    if (!m || m->type != VAL_LIST || m->data.list.count == 0) return 0;
    for (int i = 0; i < m->data.list.count; i++)
        if (list_elem_type(m, i) != VAL_LIST) return 0;
    return 1;
}

Value* builtin_numerical_grad_rows(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "numerical_grad_rows");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 4,
              "numerical_grad_rows", "a 4-argument list", make_null());
    EIGS_VIEW(loss_fn_view);
    Value *loss_fn = list_get_view(arg, 0, &loss_fn_view);
    EIGS_VIEW(matrix_view);
    Value *matrix = list_get_view(arg, 1, &matrix_view);
    EIGS_VIEW(row_indices_view);
    Value *row_indices = list_get_view(arg, 2, &row_indices_view);
    ARG_GUARD(!matrix || (matrix->type != VAL_LIST && matrix->type != VAL_BUFFER) ||
              !row_indices || (row_indices->type != VAL_LIST && row_indices->type != VAL_BUFFER),
              "numerical_grad_rows", "a list or buffer matrix and index vector", make_null());
    ARG_GUARD(matrix->type == VAL_LIST && matrix->data.list.count == 0,
              "numerical_grad_rows", "a non-empty parameter matrix", make_null());
    /* #1637: the optional eps: null keeps the default, a number sets it,
     * anything else (a bool) raises instead of silently meaning the default. */
    double eps = 0.001;
    eigs_slot_opt_float(list_slot(arg, 3), &eps, __func__);
    if (g_has_error) return make_null();
    if (!tensor_cells_numeric(matrix, "numerical_grad_rows") || !tensor_cells_numeric(row_indices, "numerical_grad_rows")) return make_null();
    ARG_GUARD(matrix->type == VAL_LIST &&
              !tensor_rows_all_lists(matrix),
              "numerical_grad_rows", "a matrix with list rows", make_null());
    if (eps <= 0) eps = 0.001;
    int loss_valid = 1;

    /* #1093: a shaped buffer is the flat 2-D matrix and the index vector may
     * be a list or a buffer. The gradient comes back in the same container,
     * zero for every row not named. */
    if (matrix->type == VAL_BUFFER && matrix->data.buffer.rows > 0
        && flat_is_vector(row_indices)) {
        int brows = matrix->data.buffer.rows, bcols = matrix->data.buffer.cols;
        int *row_snapshot = NULL, nidx = 0;
        if (!snapshot_flat_indices(row_indices, brows, "numerical_grad_rows", "row",
                                   &row_snapshot, &nidx))
            return make_null();
        Value *bgrad = make_buffer_like(matrix);
        if (!bgrad) { free(row_snapshot); return make_null(); }
        Value *bnul = make_null();
        for (int ri = 0; ri < nidx && loss_valid; ri++) {
            int r = row_snapshot[ri];
            for (int c = 0; c < bcols; c++) {
                int64_t k = (int64_t)r * bcols + c;
                bgrad->data.buffer.data[k] = buffer_gradient(&matrix->data.buffer.data[k], eps,
                        loss_fn, bnul, "numerical_grad_rows", &loss_valid);
                if (!loss_valid) break;
            }
        }
        free(row_snapshot);
        val_decref(bnul);
        if (!loss_valid) { val_decref(bgrad); return make_null(); }
        return bgrad;
    }
    if (matrix->type != VAL_LIST || !flat_is_vector(row_indices)) return make_null();

    int rows = matrix->data.list.count;
    if (rows == 0 || list_elem_type(matrix, 0) != VAL_LIST) return make_null();
    int cols = list_get_ref(matrix, 0)->data.list.count;
    int *row_snapshot = NULL, nidx = 0;
    if (!snapshot_flat_indices(row_indices, rows, "numerical_grad_rows", "row",
                               &row_snapshot, &nidx))
        return make_null();
    Value *nul = make_null();   /* shared arg for loss_fn calls */

    /* Build zero gradient matrix */
    Value *grad = make_list(rows);
    for (int r = 0; r < rows; r++) {
        Value *grow = make_list(cols);
        for (int c = 0; c < cols; c++)
            list_append_owned(grow, make_float(0.0));
        list_append_owned(grad, grow);
    }
    /* #1722: make_list caps capacity at its 8-slot fallback when the sandbox
     * refuses the allocation (and list_reserve_one then drops the appends),
     * so a matrix wider or taller than 8 leaves grad/grad_row shorter than
     * rows/cols. A raise does not unwind this direct C call, so stop after the
     * refusal instead of indexing grad[r] / grad_row[c] past the real count
     * (heap OOB). Matches list_reserve_one's drop and the SLICE_GET fix. */
    if (g_has_error) goto rows_grad_failed;

    /* Only compute gradients for specified rows */
    for (int ri = 0; ri < nidx; ri++) {
        int r = row_snapshot[ri];

        Value *row = list_get_ref(matrix, r);
        if (!row || row->type != VAL_LIST) continue;
        int row_len = row->data.list.count;
        Value *grad_row = list_get_ref(grad, r);

        for (int c = 0; c < cols && c < row->data.list.count; c++) {
            EigsSlot old_slot = slot_read_owned(list_slot(row, c));
            EIGS_VIEW(cell);
            double old_val = eigs_arithmetic_float(list_get_view(row, c, &cell), __func__);
            val_incref(row);
            double written = gradient_perturb(row, c, eigs_math_result(old_val + eps), &loss_valid);
            double loss_plus = numerical_loss(loss_fn, nul, "numerical_grad_rows", &loss_valid);
            if (!gradient_container_unchanged(row, row_len, matrix, rows, r, c, old_slot, written)) {
                slot_decref(old_slot); val_decref(row); goto rows_grad_failed;
            }
            written = gradient_perturb(row, c, eigs_math_result(old_val - eps), &loss_valid);
            double loss_minus = numerical_loss(loss_fn, nul, "numerical_grad_rows", &loss_valid);
            if (!gradient_container_unchanged(row, row_len, matrix, rows, r, c, old_slot, written)) {
                slot_decref(old_slot); val_decref(row); goto rows_grad_failed;
            }
            gradient_restore(row, c, old_slot);
            slot_decref(old_slot);
            val_decref(row);
            /* gradient — release the zero placeholder this slot held */
            list_set_f64(grad_row, c, eigs_math_result((loss_plus - loss_minus) / (2.0 * eps)));
        }
    }
    free(row_snapshot);
    val_decref(nul);
    if (!loss_valid) { val_decref(grad); return make_null(); }
    return grad;
rows_grad_failed:
    free(row_snapshot);
    val_decref(nul);
    val_decref(grad);
    return make_null();
}

/* ==== BUILTIN: sgd_update_rows ==== */
/* sgd_update_rows of [matrix, grad, row_indices, lr]
 * Updates only the specified rows of matrix in-place: row -= lr * grad_row */
/* #2517: a mixed parameter/gradient pairing raises, naming what was passed. */
static int sgd_pair_refused(const char *who, const Value *matrix, const Value *grad) {
    if (matrix->type == grad->type && !(matrix->type == VAL_BUFFER && matrix->data.buffer.rows <= 0))
        return 0;
    rt_error(EK_TYPE, 0, "%s: expected params and grad of the same kind (a list of rows or a 2-D buffer), "
             "got %s params and %s grad", who, sgd_pair_kind(matrix), sgd_pair_kind(grad));
    return 1;
}

Value* builtin_sgd_update_rows(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "sgd_update_rows");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 4,
              "sgd_update_rows", "a 4-argument list", make_null());
    EIGS_VIEW(matrix_view);
    Value *matrix = list_get_view(arg, 0, &matrix_view);
    EIGS_VIEW(grad_view);
    Value *grad = list_get_view(arg, 1, &grad_view);
    EIGS_VIEW(row_indices_view);
    Value *row_indices = list_get_view(arg, 2, &row_indices_view);
    ARG_GUARD(!matrix || (matrix->type != VAL_LIST && matrix->type != VAL_BUFFER) ||
              !grad || (grad->type != VAL_LIST && grad->type != VAL_BUFFER) ||
              !row_indices || (row_indices->type != VAL_LIST && row_indices->type != VAL_BUFFER),
              "sgd_update_rows", "list or buffer parameter, gradient, and indices", make_null());
    /* #2517: a pairing of different kinds is refused first, naming both kinds,
     * before the learning rate, the cells or the row shapes are read. */
    if (sgd_pair_refused("sgd_update_rows", matrix, grad)) return make_null();
    /* #1637: the optional lr: null keeps the default, a number sets it,
     * anything else (a bool) raises instead of silently meaning the default. */
    double lr = 0.01;
    eigs_slot_opt_float(list_slot(arg, 3), &lr, __func__);
    if (g_has_error) return make_null();
    if (!tensor_cells_numeric(matrix, "sgd_update_rows") || !tensor_cells_numeric(grad, "sgd_update_rows") || !tensor_cells_numeric(row_indices, "sgd_update_rows")) return make_null();
    ARG_GUARD((matrix->type == VAL_LIST && !tensor_rows_all_lists(matrix)) ||
              (grad->type == VAL_LIST && !tensor_rows_all_lists(grad)),
              "sgd_update_rows", "parameter and gradient matrices with list rows", make_null());

    /* #1093: shaped-buffer matrix + shaped-buffer gradient, index vector as a
     * list or a buffer — update the named rows' doubles in place. */
    if (matrix->type == VAL_BUFFER && grad->type == VAL_BUFFER
        && matrix->data.buffer.rows > 0 && flat_is_vector(row_indices)) {
        int brows = matrix->data.buffer.rows, bcols = matrix->data.buffer.cols;
        int row_limit = brows < grad->data.buffer.rows ? brows : grad->data.buffer.rows;
        int *row_snapshot = NULL, nidx = 0;
        if (!snapshot_flat_indices(row_indices, row_limit, "sgd_update_rows", "row",
                                   &row_snapshot, &nidx))
            return make_null();
        if (grad->data.buffer.cols < bcols) bcols = grad->data.buffer.cols;
        for (int write = !g_strict_arithmetic; write < 2; write++) {
            for (int ri = 0; ri < nidx; ri++) {
                int r = row_snapshot[ri];
                for (int c = 0; c < bcols; c++) {
                    double *p = &matrix->data.buffer.data[(int64_t)r * matrix->data.buffer.cols + c];
                    double g = grad->data.buffer.data[(int64_t)r * grad->data.buffer.cols + c];
                    if (!sgd_buffer_cell(p, g, lr, write)) {
                        free(row_snapshot);
                        return make_null();
                    }
                }
            }
        }
        free(row_snapshot);
        return list_get_return(arg, 0);
    }
    if (matrix->type != VAL_LIST || grad->type != VAL_LIST)
        return list_get_return(arg, 0);

    int row_limit = matrix->data.list.count < grad->data.list.count
                  ? matrix->data.list.count : grad->data.list.count;
    int *row_snapshot = NULL, nidx = 0;
    if (!snapshot_flat_indices(row_indices, row_limit,
                               "sgd_update_rows", "row", &row_snapshot, &nidx))
        return make_null();

    for (int write = !g_strict_arithmetic; write < 2; write++) {
        for (int ri = 0; ri < nidx; ri++) {
            int r = row_snapshot[ri];
            Value *mrow = list_get_ref(matrix, r);
            Value *grow = list_get_ref(grad, r);
            if (!mrow || mrow->type != VAL_LIST || !grow || grow->type != VAL_LIST) continue;

            int cols = mrow->data.list.count < grow->data.list.count
                     ? mrow->data.list.count : grow->data.list.count;
            for (int c = 0; c < cols; c++) {
                if (!sgd_cell(mrow, c, grow, c, lr, __func__, write)) {
                    free(row_snapshot);
                    return make_null();
                }
            }
        }
    }
    free(row_snapshot);
    return list_get_return(arg, 0);
}

/* ==== BUILTIN: numerical_grad_cols ==== */
/* numerical_grad_cols of [loss_fn, matrix, col_indices, eps]
 * Computes numerical gradient only for the specified columns of a 2D matrix.
 * col_indices is a 1D list of integer column indices.
 * Returns a gradient matrix of the same shape, with zero columns for untouched cols. */
Value* builtin_numerical_grad_cols(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "numerical_grad_cols");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 4,
              "numerical_grad_cols", "a 4-argument list", make_null());
    EIGS_VIEW(loss_fn_view);
    Value *loss_fn = list_get_view(arg, 0, &loss_fn_view);
    EIGS_VIEW(matrix_view);
    Value *matrix = list_get_view(arg, 1, &matrix_view);
    EIGS_VIEW(col_indices_view);
    Value *col_indices = list_get_view(arg, 2, &col_indices_view);
    ARG_GUARD(!matrix || (matrix->type != VAL_LIST && matrix->type != VAL_BUFFER) ||
              !col_indices || (col_indices->type != VAL_LIST && col_indices->type != VAL_BUFFER),
              "numerical_grad_cols", "a list or buffer matrix and index vector", make_null());
    ARG_GUARD(matrix->type == VAL_LIST && matrix->data.list.count == 0,
              "numerical_grad_cols", "a non-empty parameter matrix", make_null());
    /* #1637: the optional eps: null keeps the default, a number sets it,
     * anything else (a bool) raises instead of silently meaning the default. */
    double eps = 0.001;
    eigs_slot_opt_float(list_slot(arg, 3), &eps, __func__);
    if (g_has_error) return make_null();
    if (!tensor_cells_numeric(matrix, "numerical_grad_cols") || !tensor_cells_numeric(col_indices, "numerical_grad_cols")) return make_null();
    ARG_GUARD(matrix->type == VAL_LIST &&
              !tensor_rows_all_lists(matrix),
              "numerical_grad_cols", "a matrix with list rows", make_null());
    if (eps <= 0) eps = 0.001;
    int loss_valid = 1;

    /* #1093: shaped-buffer matrix, list-or-buffer index vector. */
    if (matrix->type == VAL_BUFFER && matrix->data.buffer.rows > 0
        && flat_is_vector(col_indices)) {
        int brows = matrix->data.buffer.rows, bcols = matrix->data.buffer.cols;
        int *col_snapshot = NULL, nidx = 0;
        if (!snapshot_flat_indices(col_indices, bcols, "numerical_grad_cols", "column",
                                   &col_snapshot, &nidx))
            return make_null();
        Value *bgrad = make_buffer_like(matrix);
        if (!bgrad) { free(col_snapshot); return make_null(); }
        Value *bnul = make_null();
        for (int ci = 0; ci < nidx && loss_valid; ci++) {
            int col = col_snapshot[ci];
            for (int r = 0; r < brows; r++) {
                int64_t k = (int64_t)r * bcols + col;
                bgrad->data.buffer.data[k] = buffer_gradient(&matrix->data.buffer.data[k], eps,
                        loss_fn, bnul, "numerical_grad_cols", &loss_valid);
                if (!loss_valid) break;
            }
        }
        free(col_snapshot);
        val_decref(bnul);
        if (!loss_valid) { val_decref(bgrad); return make_null(); }
        return bgrad;
    }
    if (matrix->type != VAL_LIST || !flat_is_vector(col_indices)) return make_null();

    int rows = matrix->data.list.count;
    if (rows == 0 || list_elem_type(matrix, 0) != VAL_LIST) return make_null();
    int cols = list_get_ref(matrix, 0)->data.list.count;
    int *col_snapshot = NULL, nidx = 0;
    if (!snapshot_flat_indices(col_indices, cols, "numerical_grad_cols", "column",
                               &col_snapshot, &nidx))
        return make_null();
    if (!validate_list_columns_snapshot(col_snapshot, nidx, matrix,
                                        "numerical_grad_cols", "matrix")) {
        free(col_snapshot);
        return make_null();
    }
    Value *nul = make_null();   /* shared arg for loss_fn calls */

    /* Build zero gradient matrix */
    Value *grad = make_list(rows);
    for (int r = 0; r < rows; r++) {
        Value *grow = make_list(cols);
        for (int c = 0; c < cols; c++)
            list_append_owned(grow, make_float(0.0));
        list_append_owned(grad, grow);
    }
    /* #1722: see numerical_grad_rows — a refused make_list caps grad/grad_row
     * at 8 slots, so stop after the refusal instead of indexing grad[r] /
     * grad_row[col] past the real count (heap OOB). */
    if (g_has_error) goto cols_grad_failed;

    /* Only compute gradients for specified columns, across all rows */
    for (int ci = 0; ci < nidx; ci++) {
        int col = col_snapshot[ci];

        for (int r = 0; r < rows; r++) {
            Value *row = list_get_ref(matrix, r);
            if (!row || row->type != VAL_LIST || col >= row->data.list.count) continue;
            int row_len = row->data.list.count;

            EigsSlot old_slot = slot_read_owned(list_slot(row, col));
            EIGS_VIEW(cell);
            double old_val = eigs_arithmetic_float(list_get_view(row, col, &cell), __func__);
            val_incref(row);
            /* +eps */
            double written = gradient_perturb(row, col, eigs_math_result(old_val + eps), &loss_valid);
            double loss_plus = numerical_loss(loss_fn, nul, "numerical_grad_cols", &loss_valid);
            if (!gradient_container_unchanged(row, row_len, matrix, rows, r, col, old_slot, written)) {
                slot_decref(old_slot); val_decref(row); goto cols_grad_failed;
            }
            /* -eps */
            written = gradient_perturb(row, col, eigs_math_result(old_val - eps), &loss_valid);
            double loss_minus = numerical_loss(loss_fn, nul, "numerical_grad_cols", &loss_valid);
            if (!gradient_container_unchanged(row, row_len, matrix, rows, r, col, old_slot, written)) {
                slot_decref(old_slot); val_decref(row); goto cols_grad_failed;
            }
            /* restore */
            gradient_restore(row, col, old_slot);
            slot_decref(old_slot);
            val_decref(row);
            /* gradient — release the zero placeholder this slot held */
            Value *grad_row = list_get_ref(grad, r);
            list_set_f64(grad_row, col, eigs_math_result((loss_plus - loss_minus) / (2.0 * eps)));
        }
    }
    free(col_snapshot);
    val_decref(nul);
    if (!loss_valid) { val_decref(grad); return make_null(); }
    return grad;
cols_grad_failed:
    free(col_snapshot);
    val_decref(nul);
    val_decref(grad);
    return make_null();
}

/* ==== BUILTIN: sgd_update_cols ==== */
/* sgd_update_cols of [matrix, grad, col_indices, lr]
 * Updates only the specified columns of matrix in-place: elem -= lr * grad_elem */
Value* builtin_sgd_update_cols(Value *arg) {
    STRICT_LIST_MAX(arg, 4, "sgd_update_cols");
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 4,
              "sgd_update_cols", "a 4-argument list", make_null());
    EIGS_VIEW(matrix_view);
    Value *matrix = list_get_view(arg, 0, &matrix_view);
    EIGS_VIEW(grad_view);
    Value *grad = list_get_view(arg, 1, &grad_view);
    EIGS_VIEW(col_indices_view);
    Value *col_indices = list_get_view(arg, 2, &col_indices_view);
    ARG_GUARD(!matrix || (matrix->type != VAL_LIST && matrix->type != VAL_BUFFER) ||
              !grad || (grad->type != VAL_LIST && grad->type != VAL_BUFFER) ||
              !col_indices || (col_indices->type != VAL_LIST && col_indices->type != VAL_BUFFER),
              "sgd_update_cols", "list or buffer parameter, gradient, and indices", make_null());
    /* #2517: a pairing of different kinds is refused first, naming both kinds,
     * before the learning rate, the cells or the row shapes are read. */
    if (sgd_pair_refused("sgd_update_cols", matrix, grad)) return make_null();
    /* #1637: the optional lr: null keeps the default, a number sets it,
     * anything else (a bool) raises instead of silently meaning the default. */
    double lr = 0.01;
    eigs_slot_opt_float(list_slot(arg, 3), &lr, __func__);
    if (g_has_error) return make_null();
    if (!tensor_cells_numeric(matrix, "sgd_update_cols") || !tensor_cells_numeric(grad, "sgd_update_cols") || !tensor_cells_numeric(col_indices, "sgd_update_cols")) return make_null();
    ARG_GUARD((matrix->type == VAL_LIST && !tensor_rows_all_lists(matrix)) ||
              (grad->type == VAL_LIST && !tensor_rows_all_lists(grad)),
              "sgd_update_cols", "parameter and gradient matrices with list rows", make_null());

    /* #1093: shaped-buffer matrix + gradient, list-or-buffer index vector. */
    if (matrix->type == VAL_BUFFER && grad->type == VAL_BUFFER
        && matrix->data.buffer.rows > 0 && flat_is_vector(col_indices)) {
        int col_limit = matrix->data.buffer.cols < grad->data.buffer.cols
                      ? matrix->data.buffer.cols : grad->data.buffer.cols;
        int *col_snapshot = NULL, nidx = 0;
        if (!snapshot_flat_indices(col_indices, col_limit,
                                   "sgd_update_cols", "column", &col_snapshot, &nidx))
            return make_null();
        int brows = matrix->data.buffer.rows;
        if (grad->data.buffer.rows < brows) brows = grad->data.buffer.rows;
        for (int write = !g_strict_arithmetic; write < 2; write++) {
            for (int ci = 0; ci < nidx; ci++) {
                int col = col_snapshot[ci];
                for (int r = 0; r < brows; r++) {
                    double *p = &matrix->data.buffer.data[(int64_t)r * matrix->data.buffer.cols + col];
                    double g = grad->data.buffer.data[(int64_t)r * grad->data.buffer.cols + col];
                    if (!sgd_buffer_cell(p, g, lr, write)) {
                        free(col_snapshot);
                        return make_null();
                    }
                }
            }
        }
        free(col_snapshot);
        return list_get_return(arg, 0);
    }
    if (matrix->type != VAL_LIST || grad->type != VAL_LIST)
        return list_get_return(arg, 0);

    int rows = matrix->data.list.count < grad->data.list.count
             ? matrix->data.list.count : grad->data.list.count;
    int matrix_cols = matrix->data.list.count > 0 &&
                      list_elem_type(matrix, 0) == VAL_LIST
                    ? list_get_ref(matrix, 0)->data.list.count : 0;
    int grad_cols = grad->data.list.count > 0 &&
                    list_elem_type(grad, 0) == VAL_LIST
                  ? list_get_ref(grad, 0)->data.list.count : 0;
    int col_limit = matrix_cols < grad_cols ? matrix_cols : grad_cols;
    int *col_snapshot = NULL, nidx = 0;
    if (!snapshot_flat_indices(col_indices, col_limit,
                               "sgd_update_cols", "column", &col_snapshot, &nidx))
        return make_null();
    if (!validate_list_columns_snapshot(col_snapshot, nidx, matrix,
                                        "sgd_update_cols", "matrix") ||
        !validate_list_columns_snapshot(col_snapshot, nidx, grad,
                                        "sgd_update_cols", "gradient")) {
        free(col_snapshot);
        return make_null();
    }

    for (int write = !g_strict_arithmetic; write < 2; write++) {
        for (int ci = 0; ci < nidx; ci++) {
            int col = col_snapshot[ci];
            for (int r = 0; r < rows; r++) {
                Value *mrow = list_get_ref(matrix, r);
                Value *grow = list_get_ref(grad, r);
                if (!mrow || mrow->type != VAL_LIST || col >= mrow->data.list.count) continue;
                if (!grow || grow->type != VAL_LIST || col >= grow->data.list.count) continue;

                if (!sgd_cell(mrow, col, grow, col, lr, __func__, write)) {
                    free(col_snapshot);
                    return make_null();
                }
            }
        }
    }
    free(col_snapshot);
    return list_get_return(arg, 0);
}
#if !EIGENSCRIPT_FREESTANDING
#define TENSOR_FILE_MAX_ROW_OBJECTS 100000u
#define TENSOR_FILE_MAX_STRUCTURE_BYTES (EIGS_NARROW(size_t, 128) * 1024 * 1024)

/* tensor_load materializes files as nested lists.  Budget that persistent
 * representation before either side accepts the shape: the outer node and
 * slots, then one row node and at least eight slots per row. */
static size_t tensor_file_structure_bytes(int ndim, uint32_t rows,
                                          uint32_t cols) {
    size_t outer_count = ndim == 1 ? (size_t)cols : (size_t)rows;
    size_t outer_capacity = outer_count < 8 ? 8 : outer_count;
    size_t outer_slots = safe_size_mul(outer_capacity, sizeof(EigsSlot));
    if (outer_slots == SIZE_MAX || outer_slots > SIZE_MAX - sizeof(Value))
        return SIZE_MAX;
    size_t bytes = sizeof(Value) + outer_slots;

    if (ndim == 2 && rows) {
        size_t row_capacity = cols < 8 ? 8 : (size_t)cols;
        size_t row_slots = safe_size_mul(row_capacity, sizeof(EigsSlot));
        if (row_slots == SIZE_MAX || row_slots > SIZE_MAX - sizeof(Value))
            return SIZE_MAX;
        size_t all_rows = safe_size_mul((size_t)rows,
                                        sizeof(Value) + row_slots);
        if (all_rows == SIZE_MAX || all_rows > SIZE_MAX - bytes)
            return SIZE_MAX;
        bytes += all_rows;
    }
    return bytes;
}

typedef enum {
    TENSOR_FILE_SHAPE_OK,
    TENSOR_FILE_TOO_MANY_ROWS,
    TENSOR_FILE_TOO_MUCH_STRUCTURE
} TensorFileShapeLimit;

static TensorFileShapeLimit tensor_file_shape_limit(int ndim, uint32_t rows,
                                                    uint32_t cols,
                                                    size_t *structure_bytes) {
    *structure_bytes = 0;
    if (ndim == 2 && rows > TENSOR_FILE_MAX_ROW_OBJECTS)
        return TENSOR_FILE_TOO_MANY_ROWS;
    *structure_bytes = tensor_file_structure_bytes(ndim, rows, cols);
    return *structure_bytes > TENSOR_FILE_MAX_STRUCTURE_BYTES
         ? TENSOR_FILE_TOO_MUCH_STRUCTURE : TENSOR_FILE_SHAPE_OK;
}

static void tensor_file_shape_limit_raise(const char *who, const char *path,
                                          TensorFileShapeLimit limit,
                                          uint32_t rows,
                                          size_t structure_bytes) {
    if (limit == TENSOR_FILE_TOO_MANY_ROWS) {
        rt_error(EK_LIMIT, 0,
                 "%s: '%s' has rows=%u, over the %u-row-object cap",
                 who, path, rows, TENSOR_FILE_MAX_ROW_OBJECTS);
    } else {
        rt_error(EK_LIMIT, 0,
                 "%s: '%s' nested-list representation requires %zu bytes, "
                 "over the %zu-byte cap",
                 who, path, structure_bytes,
                 TENSOR_FILE_MAX_STRUCTURE_BYTES);
    }
}

static Value *tensor_save_io_error(const char *path, int err, int short_write) {
    rt_error(EK_IO, 0, "tensor_save: '%s': %s", path,
             err ? strerror(err) : (short_write ? "short write" : strerror(EIO)));
    return make_null();
}

Value* builtin_tensor_save(Value *arg) {
    STRICT_LIST_MAX(arg, 2, "tensor_save");
    if (reject_nul_args(arg, 1, 2, "tensor_save")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_LIST || arg->data.list.count < 2,
              "tensor_save", "[tensor, path]", make_bool(0));
    EIGS_VIEW(tensor_view);
    Value *tensor = list_get_view(arg, 0, &tensor_view);
    EIGS_VIEW(path_val_view);
    Value *path_val = list_get_view(arg, 1, &path_val_view);
    ARG_GUARD(!tensor || (tensor->type != VAL_LIST && tensor->type != VAL_BUFFER)
              || !path_val || path_val->type != VAL_STR,   /* #1093 */
              "tensor_save", "[a list or buffer tensor, a string path]", make_bool(0));

    /* Unlike the small mutation builtins, tensor_save's durable binary payload
     * is not represented on the tape.  Refuse the boundary rather than claim
     * a recorded boolean while silently omitting (or performing) the write. */
    if (__builtin_expect(g_replay_enabled, 0)) {
        rt_error(EK_IO, 0,
                 "tensor_save: not replayable under EIGS_REPLAY "
                 "(file-write boundary; see docs/reference/TRACE.md)");
        return make_bool(0);
    }

    int rows, cols;
    int ndim = tensor_dims(tensor, &rows, &cols, TENSOR_STORAGE);
    ARG_GUARD(ndim == 0, "tensor_save", "a 1D or 2D tensor", make_bool(0));
    /* The loader materializes one list per row even when there are no cells. */
    if (cols == 0 && rows > EIGS_TENSOR_MAX_ELEMENTS) {
        rt_error(EK_LIMIT, 0,
                 "tensor_save: '%s' has rows=%d, over the %d-element cap",
                 path_val->data.str, rows, EIGS_TENSOR_MAX_ELEMENTS);
        return make_bool(0);
    }
    if ((int64_t)rows * (int64_t)cols > EIGS_TENSOR_MAX_ELEMENTS) {
        rt_error(EK_LIMIT, 0,
                 "tensor_save: '%s' has %lld elements, over the %d-element cap",
                 path_val->data.str, (long long)rows * cols,
                 EIGS_TENSOR_MAX_ELEMENTS);
        return make_bool(0);
    }
    size_t structure_bytes;
    TensorFileShapeLimit shape_limit = tensor_file_shape_limit(
        ndim, EIGS_NARROW(uint32_t, rows), EIGS_NARROW(uint32_t, cols), &structure_bytes);
    if (shape_limit != TENSOR_FILE_SHAPE_OK) {
        tensor_file_shape_limit_raise("tensor_save", path_val->data.str,
                                      shape_limit, EIGS_NARROW(uint32_t, rows),
                                      structure_bytes);
        return make_bool(0);
    }

    /* Flatten before opening the file: a strict #1416 rejection must not
     * leave a partial file behind, and a direct C helper raise does not
     * unwind this builtin by itself. */
    double *flat = tensor_to_flat(tensor, &rows, &cols, "tensor_save", TENSOR_STORAGE);
    /* Empty rectangular tensors have a header and no payload. */
    if (!flat && (g_has_error || (rows != 0 && cols != 0))) return make_bool(0);

    FILE *f = xfopen_write(path_val->data.str, "wb");
    if (!f) {
        int err = errno;
        free(flat);
        return tensor_save_io_error(path_val->data.str, err, 0);
    }

    uint32_t header[4] = { EIGS_NARROW(uint32_t, ndim), EIGS_NARROW(uint32_t, rows), EIGS_NARROW(uint32_t, cols), 1 /* flags: has observer */ };
    int write_failed = fwrite(header, sizeof(uint32_t), 4, f) != 4;
    int write_err = write_failed ? errno : 0;

    int total = rows * cols;

    /* Write numeric data */
    if (!write_failed && total > 0 &&
        fwrite(flat, sizeof(double), EIGS_NARROW(size_t, total), f) != EIGS_NARROW(size_t, total)) {
        write_failed = 1;
        write_err = errno;
    }
    free(flat);

    /* #262 Step E: tensor elements are list items, not bindings, so they never
     * carry observer state under the slot model. Keep the on-disk format (5
     * observer doubles per element) for compatibility, but write zeros. */
    {
        double obs[5] = {0, 0, 0, 0, 0};
        int n = (ndim == 1) ? cols : rows * cols;
        for (int i = 0; i < n && !write_failed; i++) {
            if (fwrite(obs, sizeof(double), 5, f) != 5) {
                write_failed = 1;
                write_err = errno;
            }
        }
    }

    int close_ok = fclose(f) == 0;
    int close_err = close_ok ? 0 : errno;
    if (write_failed || !close_ok)
        return tensor_save_io_error(path_val->data.str,
                                    write_err ? write_err : close_err,
                                    write_failed);
    return make_bool(1);
}
#endif /* !EIGENSCRIPT_FREESTANDING */

/* ==== BUILTIN: tensor_load ==== */
/* tensor_load of path — load 1D or 2D tensor from binary file.
 * Reads legacy observer blocks without restoring observation history. */
#if !EIGENSCRIPT_FREESTANDING
static void tensor_load_limit_raise(const char *path, uint32_t rows,
                                    uint32_t cols) {
    uint64_t total = (uint64_t)rows * (uint64_t)cols;
    const char *dimension = rows > EIGS_TENSOR_MAX_ELEMENTS ? "rows" :
                            cols > EIGS_TENSOR_MAX_ELEMENTS ? "columns" :
                            "elements";
    unsigned long long offending = rows > EIGS_TENSOR_MAX_ELEMENTS ? rows :
                                   cols > EIGS_TENSOR_MAX_ELEMENTS ? cols : total;
    rt_error(EK_LIMIT, 0,
             "tensor_load: '%s' has %s=%llu, over the %d-element cap",
             path, dimension, offending, EIGS_TENSOR_MAX_ELEMENTS);
}

/* tensor_load predates the tape and successful tensors can be much larger
 * than an N record.  Record one small verdict for every valid call instead:
 * null means the live loader continues, while [rows, cols] reconstructs the
 * new filesystem-dependent over-cap raise without reopening the file. */
static void tensor_load_record_verdict(uint32_t rows, uint32_t cols) {
    if (!__builtin_expect(g_trace_enabled, 0)) return;
    if (rows || cols) trace_nondet_pair("tensor_load", rows, cols);
    else trace_nondet_value("tensor_load", NULL);
}

Value* builtin_tensor_load(Value *arg) {
    if (reject_nul_args(arg, 0, 1, "tensor_load")) return make_null();
    ARG_GUARD(!arg || arg->type != VAL_STR, "tensor_load", "a path string", make_null());

    if (__builtin_expect(g_replay_enabled, 0)) {
        /* Consume and structurally validate the v8 verdict so stream order and
         * corrupt-tape diagnostics stay intact, but never use it as permission
         * to open the payload: tensor bytes themselves were never taped. */
        Value *verdict = NULL;
        if (file_io_replay("tensor_load", &verdict)) {
            if (g_has_error) return make_null();
        } else {
            rt_error(EK_IO, 0, "tensor_load: unservable replay record");
            return make_null();
        }
        int taken = verdict != NULL;
        int valid = taken && verdict &&
            (verdict->type == VAL_NULL ||
             (verdict->type == VAL_LIST && verdict->data.list.count == 2 &&
              list_elem_type(verdict, 0) == VAL_INT &&
              list_elem_type(verdict, 1) == VAL_INT));
        if (!valid && !g_has_error)
            rt_error(EK_IO, 0, "tensor_load: malformed replay verdict");
        val_decref(verdict);
        if (!valid) return make_null();
        rt_error(EK_IO, 0, "tensor_load: not replayable under EIGS_REPLAY "
                 "(file-read boundary; see docs/reference/TRACE.md)");
        return make_null();
    }

    FILE *f = fopen(arg->data.str, "rb");
    if (!f) {
        int err = errno;
        return file_io_error("tensor_load", arg->data.str, err);
    }
    struct stat load_st;
    if (fstat(fileno(f), &load_st) == 0 && S_ISDIR(load_st.st_mode)) {
        fclose(f);
        return file_io_error("tensor_load", arg->data.str, EISDIR);
    }

    /* Try new format (4-word header with flags) */
    uint32_t header[4];
    if (fread(header, sizeof(uint32_t), 4, f) != 4) {
        fclose(f); return file_recorded_error(EK_IO, "tensor_load", arg->data.str, "short four-word header");
    }

    uint32_t ndim_raw = header[0];
    uint32_t rows_raw = header[1];
    uint32_t cols_raw = header[2];
    uint32_t flags = header[3];

    /* R1 (#2533): flags are a header word, never payload detection. */
    if (flags > 1) {
        fclose(f);
        return file_recorded_error(EK_VALUE, "tensor_load", arg->data.str,
                                   "flags word is not 0 or 1; the three-word format is not read");
    }
    int has_observer = (flags & 1);

    if (ndim_raw != 1 && ndim_raw != 2) {
        fclose(f); return file_recorded_error(EK_VALUE, "tensor_load", arg->data.str, "ndim is not 1 or 2");
    }
    /* R2 (#2534): both writers encode a 1-D tensor with rows=1. */
    if (ndim_raw == 1 && rows_raw != 1) {
        char detail[96];
        snprintf(detail, sizeof detail, "1-D rows=%u, expected 1", rows_raw);
        fclose(f);
        return file_recorded_error(EK_VALUE, "tensor_load", arg->data.str, detail);
    }

    uint64_t total64 = (uint64_t)rows_raw * (uint64_t)cols_raw;
    if (total64 > EIGS_TENSOR_MAX_ELEMENTS || rows_raw > EIGS_TENSOR_MAX_ELEMENTS) {
        fclose(f);
        tensor_load_record_verdict(rows_raw, cols_raw);
        tensor_load_limit_raise(arg->data.str, rows_raw, cols_raw);
        return make_null();
    }
    size_t structure_bytes;
    TensorFileShapeLimit shape_limit = tensor_file_shape_limit(
        EIGS_NARROW(int, ndim_raw), rows_raw, cols_raw, &structure_bytes);
    if (shape_limit != TENSOR_FILE_SHAPE_OK) {
        fclose(f);
        tensor_load_record_verdict(rows_raw, cols_raw);
        tensor_file_shape_limit_raise("tensor_load", arg->data.str,
                                      shape_limit, rows_raw,
                                      structure_bytes);
        return make_null();
    }

    int ndim = EIGS_NARROW(int, ndim_raw);
    int rows = EIGS_NARROW(int, rows_raw);
    /* A zero-row header can have any unsigned width; no row consumes it. */
    int cols = rows ? EIGS_NARROW(int, cols_raw) : 0;
    int total = EIGS_NARROW(int, total64);

    /* Read numeric data */
    /* The header is untrusted.  Unlike xmalloc_array, malloc lets this
     * boundary turn address-space exhaustion into the documented error. */
    double *data = total ? malloc(EIGS_NARROW(size_t, total) * sizeof(double)) : NULL;
    if (total && !data) {
        char detail[96];
        snprintf(detail, sizeof detail, "payload allocation of %zu bytes failed",
                 EIGS_NARROW(size_t, total) * sizeof(double));
        fclose(f); return file_recorded_error(EK_LIMIT, "tensor_load", arg->data.str, detail);
    }
    if (total && EIGS_NARROW(int, fread(data, sizeof(double), total, f)) != total) {
        free(data); fclose(f); return file_recorded_error(EK_IO, "tensor_load", arg->data.str, "short tensor payload");
    }
    /* Tensor payloads are doubles. The list writer canonicalizes NaNs. */
    /* R3 (#2529): read the legacy observer bytes to detect truncation. The
     * values are discarded, so scratch space need not grow with the tensor. */
    if (has_observer) {
        unsigned char scratch[1024];
        size_t remaining = EIGS_NARROW(size_t, total) * 5 * sizeof(double);
        while (remaining > 0) {
            size_t chunk = remaining < sizeof(scratch) ? remaining : sizeof(scratch);
            if (fread(scratch, 1, chunk, f) != chunk) {
                free(data); fclose(f);
                return file_recorded_error(EK_IO, "tensor_load", arg->data.str, "short observer block");
            }
            remaining -= chunk;
        }
    }

    fclose(f);

    /* Build tensor */
    Value *result;
    if (ndim == 1)
        result = flat_to_tensor_1d(data, cols);
    else
        result = flat_to_tensor_2d(data, rows, cols);
    free(data);

    if (g_has_error) {
        val_decref(result); tensor_load_record_verdict(0, 0);
        return make_null();
    }

    tensor_load_record_verdict(0, 0);
    return result;
}
#endif /* !EIGENSCRIPT_FREESTANDING */
