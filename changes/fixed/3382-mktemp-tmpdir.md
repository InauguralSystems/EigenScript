- `mktemp` and `--test --trace-on-fail` now use `TMPDIR`, falling back to
  `/tmp` only when it is unset or empty. If creation fails, `mktemp` raises
  `io` with the directory and system reason.
