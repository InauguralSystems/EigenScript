# Round 3 leave-one-out protocol

This is the registered descriptive ablation for #1758, comment 6430031838.
Nothing in this table is used to choose a test. The three predicates are
`converged`, `stable` and `improving`. No arm changes the window length,
the arithmetic of the input programs, the reference labels or the adoption
of the standard diameter, midrange and running-best tests.

## Fixed builds

INC is v0.47.0 (`3d8a14b49e88`). R3 is phase2-r3-final (`5b93b236720c`).
Each patch below is a single child of R3 on a never-merge branch named
`experiment/2410-<suffix>`. Inspect with `git diff phase2-r3-final SHA`.
All functions are in `src/eigenscript.c`.

| Omitted | Suffix and commit | Boundary |
| --- | --- | --- |
| O1 | o1, `0dbfc48c2ab91c893de7da990a98ac2bb3442bec` | Restore the parallel entropy fold for observed assignments in `observer_slot_update_numeric_locked`, expose it in `observer_slot_trajectory` and route interrogative readout through entropy in `observer_slot_snapshot`. Retain the value recorder and numeric predicate routing shared with INC, including the value window, exact flags and best state. Unobserved samples remain value-only. |
| Scale | R3 bytes | `obs_floor_scale` already returns the incumbent scale. See the scale experiment in `docs/design/phase2-numbers.md`, R3.3. |
| Conservative convergence | R3 bytes | R3 uses the standard diameter test. See `docs/design/phase2-numbers.md`, R3.1 and R3.3. |
| Integer path | integer, `4a7242105b45ffb5e38266fcc1c20cbbf03322e8` | Project to binary64 at the entrance to `observer_slot_record_num`. Retain the recorder, window and best/patience updates. All samples now use float comparison and subtraction, so no exact flag enables the zero noise floor or either exact diameter branch. Keep int64 input capability. |
| O2 | o2, `108f9a4cd6fc0b1708c41c578d56ba89376511bc` | Remove `obs_num_opposite_inf`, the NaN and opposite-infinity overrides of `obs_num_oscillating` and `obs_num_diverging`, and the undefined override in `obs_num_report`. Restore the single-sample report fallback and treat either infinity as saturation. Preserve IEEE inputs, all finite cases, recorder, values, flags, best and the standard tests' finite-window requirements. |

Build each distinct SHA with R3's `tools/observer_oracle/build_arm.sh SHA`.
In the R3 checkout run `make observer-anchor` then
`python3 tools/observer_oracle/score.py BINARY --floor tools/observer_oracle/floor.json`.
Report each exit and every lost key, capability error or tier split.
Exit 2 invalidates the run. Reuse R3 readings for both identical arms.

## Measurement and acceptance

Copy only corpus, labels and certificate from
`phase2-r3-reveal:reveal-r3/result/H1` and verify their SHA-256 digests
against the tagged manifest. Never redraw. Seal the copy with its own
manifest for the five builds using R3's judge. Capture the readings once
with `judge.run_arms` (seed 1758), retaining all six predicates. Refuse
tier splits and any absence except INC's int64 row `f14_7`. Publish the
manifest, readings and their hashes beside this protocol. Leave the
reveal record untouched.

For each predicate report BA = (sensitivity + specificity) / 2 over the
735 shared checkpoints. Use the judge's paired row bootstrap with 10,000
resamples and seed 1758, its subset stream for the 245 common rows and
its full stream for 246 rows. Resample whole rows with replacement.
Use linearly interpolated 2.5% and 97.5% quantiles of defined replicates.
Subtract each omitted-arm BA from R3 BA. Subtract the sum of these five
effects from R3 minus INC to get the residual, which includes adoption
of the standard tests and any interactions. Round only for display to
four decimal places.

Separately publish the native populations, 735 for INC and 738 for
every other build. Require INC and R3 to match the tagged H1-judge.log
at printed precision. A second party must recompute the table from the
sealed readings with its own script and agree at that precision. Post
both outputs on #1758 and record the table in docs/reference/PREDICATES.md.

## Reproduction

Fetch the tags phase2-r3-reveal and phase2-r3-final. From this branch run
`python3 reports/round3_loo/table.py` with Python 3.12. It checks the seals,
the populations and all INC/R3 disagreements against the tag. It reads the
TSV directly. Each line records the six Boolean outputs in the header's
order after the judge checked tier agreement. No binary or network is
needed for this calculation.

The capture command was `python3 -I /path/to/capture.py /new/output/path`
from a clean phase2-r3-final worktree with v0.47.0 and the three experiment
commits fetched. The tag supplies the instrument tree including its copy of
plants.py. The manifest checks all ten measurement files, the generated
programs and the three set files against the tag. The checked-in TSV is
the input for replication. Rebuilding a binary can change its informational
hash. Do not replace the record with a new capture.

All five distinct builds retained all 1,872 floor verdicts without a tier
split. INC, R3 and O1 exited 0. The other two exited 1 at the capability
gate in all four tiers.

* INT missed converged (expected false), stable (false) and diverging
  (true) on int64_count at 10 and 60, for 24 wrong answers.
* O2 missed oscillating (true) and diverging (false) on
  ieee_inf_alternating at 20 and 41, for 16 wrong answers.

The three checks for f14_7 are the only absent INC checkpoints. Removing
the integer path changes converged and stable there. The two unchanged
mechanisms reuse R3's floor and capability results as well as its readings.
