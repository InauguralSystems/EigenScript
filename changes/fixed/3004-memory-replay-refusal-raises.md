- A tape installed with `eigs_set_replay_tape` no longer ends the host
  process when replay meets a record it cannot serve: an `N` value that does
  not parse, the wrong kind for the taking builtin, a non-finite number, or a
  corrupt record read ahead. The take raises an `EK_IO` error naming the
  record, the tape is refused, and later takes raise the same error until
  the host installs another tape or clears it. File replay (`EIGS_REPLAY`,
  `--step`, DAP) still exits 3 on these records (#3004).
