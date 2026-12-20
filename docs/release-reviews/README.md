# Release legibility reviews

Before each release, the documentation and configuration that changed since the previous release are reviewed. Then the released state means what it says. One record per version, `vX.Y.Z.md`, is committed in the cut PR. The Release workflow (`.github/workflows/release.yml`) refuses to tag a version without its record.

The records are listed in [`docs/release-reviews/` on GitHub](https://github.com/InauguralSystems/EigenScript/tree/main/docs/release-reviews/). The documentation map links this page rather than each record, because a cut PR may change only the record, `CHANGELOG.md`, `VERSION` and the consumed fragments (#3202).

## What the review covers

Over the range `<previous-tag>..<candidate>`:

- **Docs drift:** claims in BUILTINS, SPEC, COMPARISON, README, llms.txt and EMBEDDING against actual behaviour, and a `changes/` fragment for every user-visible change. Run `tools/docs_claims_check.sh`, `tools/stdlib_index_check.sh` and the executed doc fences.
- **Stale references:** names the range deleted (files, builtins, flags, make targets), references to issues now closed in text that says they are open, version prose and pins, and dead links.
- **Config drift:** Makefile targets, CI steps, `.github/actions/` and `tools/selftests.d/` rows that point at something removed or renamed. Run `tools/workflow_yaml_check.sh`, `tools/ci_tier_check.sh`, `tools/enrolment_check.sh` and `tools/codspeed_targets_check.sh`.
- **Duplicated logic:** two implementations of one rule added in the range, and temporary shims whose reason is gone.
- **Dead code:** functions, scripts, fixtures and flags with no remaining user.

## Record format

The workflow reads the whole record. It checks the `Range:` line and the first `Verdict:` line outside fenced blocks, and it refuses any unfilled token of the form `[A-Z][A-Z0-9]*_[A-Z0-9_]+` outside code. Put names such as opcodes or environment variables in backticks.

- `Range: <previous-tag>..<candidate-sha>`
- one row per finding: `| category | location | FIXED #<PR> |` or `| category | location | FLAGGED #<issue> |`. A FIXED row names the pull request that carries the fix, usually the review PR itself. It does not name a branch commit: the merge queue squashes a PR's commits into one, so a branch SHA is not on main after the merge (#1950)
- the instruments run, each with its result
- `Verdict: PASS ...`, one line that must start with `PASS`, for example `Verdict: PASS, 4 fixed, 2 flagged`

## Local instruction counts at every cut

Build the candidate with `make` and run `bash bench/check_regression.sh`
with Valgrind installed. Record the revision, compiler, Valgrind version and
verdict in the release review. Investigate drift on the same host before
refreshing with `--update`. Re-measure all four observer arms five times
with Callgrind on that build and regenerate the tables as described in
[Performance](../explanation/PERFORMANCE.md#the-observer-overhead-measured).
