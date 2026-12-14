# EigenCore-0 Lean reference frontend

This directory contains the current EigenCore-0 model developed by [issue #2018](https://github.com/InauguralSystems/EigenScript/issues/2018). T1 (`record_replay`), T2 (`replay_sound`) and T3 (`record_transparent`) are proved. T4 and T5 are deferred with #2018.

The `spec Lean` CI job checks `lake build`. Do not run this build on the reference dev box (two cores and 4 GB of memory).

On a machine with enough memory, from this directory:

```bash
lake build
../../tools/spec_lean_no_sorry.py
../../tools/spec_lean_axioms.py
../../tools/spec_lean_corpus.py
.lake/build/bin/eigs-ref --classify FILE
.lake/build/bin/eigs-ref --version "$(cat ../../VERSION)" --trace TAPE FILE
```

The model contains the EigenCore-0 AST, subset classifiers/parser, values, byte-compatible value printer, execution semantics, environments, fuel, nondeterministic oracles, and tape records. Unsupported syntax is rejected rather than recovered or reinterpreted.

The tape format (`tapeFormat` in `EigenCore/Tape.lean`) is a model constant, but the EigenScript runtime version is deliberately not. For record and replay, callers supply the version with `--version VERSION`; parity and differential tools obtain that value from the C binary under test using `eigenscript --version`. Lean-only fixtures use the non-release sentinel `0.0.0-model`.

## Parity coverage

The corpus classifier requires at least 127 accepted programs before adding parity cases.
From the repository root, after building both executables, run `python3 tools/spec_lean_parity.py`.
The driver checks `parity_inventory.tsv` as a multiset of program text SHA-256,
source path and outcome. Repeated examples count separately. Moving a fence
within its file leaves its identity intact. Every step-one acceptance needs
a comparison or the model's specific refusal reason.

For an intentional population change, run `python3 tools/spec_lean_parity.py --print-inventory > /tmp/parity.tsv`
and diff it against the committed file. Review each loss of coverage before
updating the inventory and rerun the normal comparison. The separate
disagreement ledger still requires triage for each mismatch.
