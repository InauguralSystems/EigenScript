- `--api` and lint hint W021 now discover library directories through the
  import resolver's candidate chain, including the checkout library when
  invoked through `build/<variant>/eigenscript` outside the checkout. Library
  indexing also follows the containing file and `eigs.json` project boundary
  instead of the old working-directory and one-parent fallbacks (#2822).
