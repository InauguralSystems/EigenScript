- `docs/reference/EMBEDDING.md` states the SIGPIPE boundary for embedders under "Threading and re-entrancy" (#1607): the
  runtime never changes the host's disposition, mask or pending signals; socket sends suppress SIGPIPE per call
  (`MSG_NOSIGNAL`); a failed `print` raises an `io` error when SIGPIPE is ignored or handled; `exec_capture` resets
  SIGPIPE to `SIG_DFL` in the child only and never writes to it. The runtime has no subprocess-pipe-write path and
  makes no promise about the origin or count of an asynchronously sent SIGPIPE. The uncalled pipe helpers
  `eigs_pipe_no_sigpipe` and `eigs_write_no_sigpipe` and their modeled partial-write test are removed; section
  [0f2] now checks `net_send` against a reset peer, that every remaining SIGPIPE helper has a caller, and that the
  documentation names every `src/` file that controls SIGPIPE. No behavior change.
