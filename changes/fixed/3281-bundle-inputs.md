- `--bundle` checks the script and optional tape before writing. A missing
  input leaves the previous build intact, and using an input as the output
  is refused even through a link (#3281).
