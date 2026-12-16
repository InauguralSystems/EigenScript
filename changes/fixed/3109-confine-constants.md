- Thread confinement now covers containers that reach a worker without a binding read. A list, dict or buffer
  in the constant pool of a `vm_run_bytecode` function, and a container returned by a host function
  (`eigs_register_function`), raise the `value` "belongs to owner thread" error in a worker, in the
  interpreter and the JIT. Before, two workers appending through such a constant could corrupt the heap. The
  `eigs_value_*` container accessors apply the same check on a spawn worker.
  `keys of M` and `len of M` in a worker no longer raise because module `M` exports a container.
