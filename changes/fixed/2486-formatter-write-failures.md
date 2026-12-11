- `--fmt --write` preserves the original source on a failed write and leaves
  already formatted files untouched. It follows symlinks and reports an error
  for a changed file with multiple hard links, preserving all names.
  `--fmt` also reports a failed write to standard output and exits nonzero.
