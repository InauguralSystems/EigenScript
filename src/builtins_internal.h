/*
 * Cross-TU prototypes for builtin_* functions split out of builtins.c.
 * Keeps register_builtins wire-up declarative without adding every
 * tensor prototype to the public eigenscript.h.
 */

#ifndef EIGENSCRIPT_BUILTINS_INTERNAL_H
#define EIGENSCRIPT_BUILTINS_INTERNAL_H

#include "eigenscript.h"

/* The most levels of nesting a walk that recurses in C will follow, shared by
 * the JSON coders and the tensor builtins. A Value graph can be any depth and
 * can contain itself, so an unbounded walk ends in a SIGSEGV that no
 * `try`/`catch` or sandbox_run can contain. value_depth_error raises for it. */
#define VALUE_NEST_MAX 200
void value_depth_error(const char *who);

/* #2444: opt-in readers for arithmetic and numeric pass-throughs only.
 * Conversion/data readers keep their finite-only contract. These borrow the
 * argument and preserve its kind; callers stop on g_has_error. */
static inline EigsNum eigs_arithmetic_number(const Value *v, const char *who) {
    EigsNum n = { .is_int = 0, .value = { .f64 = 0.0 } };
    (void)eigs_number_read(v, &n, who);
    return n;
}
static inline double eigs_arithmetic_float(const Value *v, const char *who) {
    EigsNum n = eigs_arithmetic_number(v, who);
    return n.is_int ? (double)n.value.i64 : n.value.f64;
}

/* #1758 N9 — builtins_int.c, shared table-driven width engine. */
Value* builtin_i8_wrapping_add(Value *arg);
Value* builtin_i8_wrapping_sub(Value *arg);
Value* builtin_i8_wrapping_mul(Value *arg);
Value* builtin_i8_checked_add(Value *arg);
Value* builtin_i8_checked_sub(Value *arg);
Value* builtin_i8_checked_mul(Value *arg);
Value* builtin_i8_saturating_add(Value *arg);
Value* builtin_i8_saturating_sub(Value *arg);
Value* builtin_i8_saturating_mul(Value *arg);
Value* builtin_i16_wrapping_add(Value *arg);
Value* builtin_i16_wrapping_sub(Value *arg);
Value* builtin_i16_wrapping_mul(Value *arg);
Value* builtin_i16_checked_add(Value *arg);
Value* builtin_i16_checked_sub(Value *arg);
Value* builtin_i16_checked_mul(Value *arg);
Value* builtin_i16_saturating_add(Value *arg);
Value* builtin_i16_saturating_sub(Value *arg);
Value* builtin_i16_saturating_mul(Value *arg);
Value* builtin_i32_wrapping_add(Value *arg);
Value* builtin_i32_wrapping_sub(Value *arg);
Value* builtin_i32_wrapping_mul(Value *arg);
Value* builtin_i32_checked_add(Value *arg);
Value* builtin_i32_checked_sub(Value *arg);
Value* builtin_i32_checked_mul(Value *arg);
Value* builtin_i32_saturating_add(Value *arg);
Value* builtin_i32_saturating_sub(Value *arg);
Value* builtin_i32_saturating_mul(Value *arg);
Value* builtin_i64_wrapping_add(Value *arg);
Value* builtin_i64_wrapping_sub(Value *arg);
Value* builtin_i64_wrapping_mul(Value *arg);
Value* builtin_i64_checked_add(Value *arg);
Value* builtin_i64_checked_sub(Value *arg);
Value* builtin_i64_checked_mul(Value *arg);
Value* builtin_i64_saturating_add(Value *arg);
Value* builtin_i64_saturating_sub(Value *arg);
Value* builtin_i64_saturating_mul(Value *arg);
Value* builtin_u8_wrapping_add(Value *arg);
Value* builtin_u8_wrapping_sub(Value *arg);
Value* builtin_u8_wrapping_mul(Value *arg);
Value* builtin_u8_checked_add(Value *arg);
Value* builtin_u8_checked_sub(Value *arg);
Value* builtin_u8_checked_mul(Value *arg);
Value* builtin_u8_saturating_add(Value *arg);
Value* builtin_u8_saturating_sub(Value *arg);
Value* builtin_u8_saturating_mul(Value *arg);
Value* builtin_u16_wrapping_add(Value *arg);
Value* builtin_u16_wrapping_sub(Value *arg);
Value* builtin_u16_wrapping_mul(Value *arg);
Value* builtin_u16_checked_add(Value *arg);
Value* builtin_u16_checked_sub(Value *arg);
Value* builtin_u16_checked_mul(Value *arg);
Value* builtin_u16_saturating_add(Value *arg);
Value* builtin_u16_saturating_sub(Value *arg);
Value* builtin_u16_saturating_mul(Value *arg);
Value* builtin_u32_wrapping_add(Value *arg);
Value* builtin_u32_wrapping_sub(Value *arg);
Value* builtin_u32_wrapping_mul(Value *arg);
Value* builtin_u32_checked_add(Value *arg);
Value* builtin_u32_checked_sub(Value *arg);
Value* builtin_u32_checked_mul(Value *arg);
Value* builtin_u32_saturating_add(Value *arg);
Value* builtin_u32_saturating_sub(Value *arg);
Value* builtin_u32_saturating_mul(Value *arg);
Value* builtin_u64_wrapping_add(Value *arg);
Value* builtin_u64_wrapping_sub(Value *arg);
Value* builtin_u64_wrapping_mul(Value *arg);
Value* builtin_u64_checked_add(Value *arg);
Value* builtin_u64_checked_sub(Value *arg);
Value* builtin_u64_checked_mul(Value *arg);
Value* builtin_u64_saturating_add(Value *arg);
Value* builtin_u64_saturating_sub(Value *arg);
Value* builtin_u64_saturating_mul(Value *arg);
Value* builtin_u64_compare(Value *arg);
Value* builtin_u64_div(Value *arg);
Value* builtin_u64_rem(Value *arg);
Value* builtin_u64_to_string(Value *arg);
Value* builtin_fround(Value *arg);

/* Tensor builtins — implemented in builtins_tensor.c */
Value* builtin_tensor_add(Value *arg);
Value* builtin_tensor_subtract(Value *arg);
Value* builtin_tensor_multiply(Value *arg);
Value* builtin_tensor_divide(Value *arg);
Value* builtin_tensor_pow(Value *arg);
Value* builtin_tensor_sqrt(Value *arg);
Value* builtin_tensor_exp(Value *arg);
Value* builtin_tensor_expm1(Value *arg);
Value* builtin_tensor_log1p(Value *arg);
Value* builtin_tensor_log2(Value *arg);
Value* builtin_tensor_log10(Value *arg);
Value* builtin_tensor_log(Value *arg);
Value* builtin_tensor_negative(Value *arg);
Value* builtin_tensor_matmul(Value *arg);
Value* builtin_tensor_softmax(Value *arg);
Value* builtin_tensor_log_softmax(Value *arg);
Value* builtin_tensor_matmul_at(Value *arg);
Value* builtin_tensor_matmul_bt(Value *arg);
Value* builtin_tensor_scatter_add(Value *arg);
Value* builtin_tensor_relu(Value *arg);
Value* builtin_tensor_leaky_relu(Value *arg);
Value* builtin_tensor_mean(Value *arg);
Value* builtin_tensor_sum(Value *arg);
Value* builtin_tensor_norm(Value *arg);
Value* builtin_tensor_zeros(Value *arg);
Value* builtin_tensor_zeros_like(Value *arg);
Value* builtin_tensor_gather(Value *arg);
Value* builtin_tensor_shape(Value *arg);
Value* builtin_random_normal(Value *arg);
Value* builtin_numerical_grad(Value *arg);
Value* builtin_sgd_update(Value *arg);
Value* builtin_numerical_grad_rows(Value *arg);
Value* builtin_sgd_update_rows(Value *arg);
Value* builtin_numerical_grad_cols(Value *arg);
Value* builtin_sgd_update_cols(Value *arg);
Value* builtin_tensor_save(Value *arg);
Value* builtin_tensor_load(Value *arg);
Value* file_io_error(const char *fn, const char *path, int err);
Value* file_recorded_error(ErrKind kind, const char *fn, const char *path,
                           const char *defect);
int file_io_replay(const char *fn, Value **out);

/* builtins_buf.c (#744) — numeric buffers, the vectorized buf_* kernels,
 * the PCM16LE codecs and the DEFLATE codecs. Registered by builtins.c's
 * register_builtins, which is why the prototypes belong here. */
/* Return the checked element count, or -1 after raising. */
int builtin_matrix_count(int64_t rows, int64_t cols, const char *who);
Value* builtin_byte_buffer(Value *arg);
Value* builtin_buffer(Value *arg);
Value* builtin_reshape(Value *arg);
Value* builtin_buf_len(Value *arg);
Value* builtin_buf_get(Value *arg);
Value* builtin_buf_get_bits(Value *arg);
Value* builtin_buf_set(Value *arg);
Value* builtin_buf_set_bits(Value *arg);
Value* builtin_buf_from_list(Value *arg);
Value* builtin_str_from_bytes(Value *arg);
Value* builtin_f64_to_bytes(Value *arg);
Value* builtin_f64_from_bytes(Value *arg);
Value* builtin_f64_bits(Value *arg);
Value* builtin_f64_from_bits(Value *arg);
Value* builtin_buf_copy(Value *arg);
Value* builtin_buf_mix(Value *arg);
Value* builtin_buf_scale_range(Value *arg);
Value* builtin_buf_fill(Value *arg);
Value* builtin_buf_peak(Value *arg);
Value* builtin_buf_dot(Value *arg);
Value* builtin_buf_from_pcm16le(Value *arg);
Value* builtin_buf_to_pcm16le(Value *arg);
Value* builtin_buf_deinterleave(Value *arg);
Value* builtin_buf_resample_linear(Value *arg);
Value* builtin_inflate(Value *arg);

/* builtins_host.c (#741) — every builtin needing a real OS underneath.
 * Whole-TU gated: under EIGENSCRIPT_FREESTANDING this registers nothing. */
void register_host_builtins(Env *env);

/* builtins.c — shared with builtins_host.c's subprocess builtins: the #148
 * "fail loudly under EIGS_REPLAY" boundary check (channels use it too). */
int replay_blocks(const char *fn, const char *boundary);

/* builtins.c — the "is this name the language's?" predicate shared with
 * builtins_host.c. */
int eigs_is_registered_builtin(const char *name);
/* Failed VM/native-JIT full name resolution only; does not create a binding. */
void eigs_raise_missing_name(const char *name, int line, const char *module);

#endif /* EIGENSCRIPT_BUILTINS_INTERNAL_H */
