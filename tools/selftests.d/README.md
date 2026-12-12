# Gate self-tests

Add one file per command, named after its script with slashes replaced
by hyphens and a final `.txt`. Files run in byte order. Each holds one
nonblank row, optionally preceded by comments starting with `#`.

`trigger globs | timeout SECONDS command | optional JSON pins | requires: names`

Use `requires: none` for the base set alone, or list extra requirements
separated by spaces, for example `requires: linux sdl2`. See
`tools/host_probes.py` for the base set and allowed names. The runner
checks all selected requirements before execution. Only explicit local
`--allow-missing` counts unavailable rows separately as not run.

Globs match repository-relative paths (including /); include fixtures and sourced helpers.
@pull_request selects a row on every hosted PR. Other events and local prechecks use its path globs.
Bounds are measured locally with margin; command timeout rc 124 is FAIL.
Pins come from the former suite/CI callers; floor=true preserves an existing floor.
issue-triage.yml keeps its own advisory pins unchanged. Runtime mutation trains
(tools/mutants.sh) and builtin fixtures test the product, not a checker. Product inputs a self-test
also reads (lib/*, src/*, the binary) are not triggers: they change on most PRs, and nightly --all covers them.
selftests.sh enforces it (#1352): a trigger matching a tracked product file (src/ lib/ docs/ examples/,
the runner, top-level tests/test_* other than the row's own scripts, README, CHANGELOG) is refused unless the
row's timeout bound is <= 60s.
The runner-guard calibrations [99c]/[99d] stay in the suite: they exercise
the suite runner's own timeout and binary-fingerprint guards in their real calling context.
