- `write` and `flush` now raise `io` when stdout fails. The CLI reports a
  failed final flush on stderr and exits 1 unless the program requested an
  explicit exit status (#3286).
