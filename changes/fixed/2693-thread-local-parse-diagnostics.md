- `try_parse`, `sandbox_run` and `--json` parses no longer hide other threads' error reports or fatal errors.
  A blocked `eprint` no longer stalls parsing at the open-file limit (#2693, #2710).
