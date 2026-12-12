- Tape format v11 ends each file session with `E`. Re-record older tapes.
  Replay, `--step` and DAP refuse incomplete files at load time. The CLI
  exits 3 if it cannot open the recording file or finish writing it. A
  recording failure during execution lets the program finish. Embedded
  sink journals still replay through `eigs_set_replay_tape` without `E`.
  Store writes, flushes and closes now raise `io` on failure and preserve
  previously saved records. A failed store reports the first error on
  later writes and close. Bundle extraction reports failed closes and
  exits 3 before running the script. (#2487)
