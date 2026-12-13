- With `EIGS_STRICT=1`, `sgd_update`, `sgd_update_rows` and `sgd_update_cols`
  raise `value` on a non-finite result before writing any parameter. Repeated
  indices or shared rows can still leave earlier writes in place. Only
  selected cells with a matching gradient enter the calculation. A boolean
  learning rate raises `type_mismatch` and an out-of-range index raises
  `index_range` before arithmetic in every mode (#2495, #2547).
