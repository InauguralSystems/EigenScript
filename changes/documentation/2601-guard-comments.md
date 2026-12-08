- The language server's hover text for `ord` no longer says that a non-string
  answers `-1`; it has raised `type_mismatch` since #2502. The source comments
  that still described the argument guards (`ARG_GUARD`, `STRICT_REQUIRE` and
  their siblings) as raising only under `EIGS_STRICT` now say they raise in
  every `EIGS_STRICT` state, and `tools/guard_comment_check.sh` (suite section
  [2601]) keeps that wording out of `src/` (#2601).
