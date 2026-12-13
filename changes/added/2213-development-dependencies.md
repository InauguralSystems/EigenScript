- Use `--pkg add --dev` to put test dependencies in `dev_deps`.
  `--pkg install` and `--pkg verify` include them by default and accept
  `--no-dev` to skip them. `--pkg list` marks them with `[dev]` (#2213).
