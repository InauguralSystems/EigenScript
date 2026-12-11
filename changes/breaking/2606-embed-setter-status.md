- The C embedding API now returns an `int` from `eigs_value_list_append`,
  `eigs_value_dict_set`, `eigs_value_buffer_set`, `eigs_set_global` and
  `eigs_register_function`. Each returns 0 on success or -1 on failure.
  Invalid arguments leave a pending error on the attached state (#2606, #2763).
