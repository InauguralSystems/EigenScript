- `buffer`, `zeros` and `fill` raise `value` for negative counts or dimensions
  and `limit` when a request exceeds 10,000,000 elements after integer conversion.
  `eigs_value_new_buffer` returns `NULL` with the corresponding pending error (#2764).
