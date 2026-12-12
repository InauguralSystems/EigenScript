# Testing a conservative `converged` rule (#2724, #2428)

**Reject the proposed veto.** Balanced accuracy improved by 0.0050,
below the registered 0.05 margin. The 95% interval crossed zero. The
incumbent stays in place, including its known premature exit after a
repeated sample in tests HD1b and LE1b.

## What was fixed before the draw

The [preregistration](https://github.com/InauguralSystems/EigenScript/issues/2724#issuecomment-7645259760)
at 2026-12-12 05:19:24 UTC names
[dc3be8e](https://github.com/InauguralSystems/EigenScript/tree/dc3be8ecf7ab498dea7530b9cdf60daed11d8959)
as the source for both release builds. The incumbent uses the shipped v0.47.0
test on the current signal. The only difference in the candidate is
[candidate.patch](candidate.patch). It adds a veto after the incumbent
passes. Ignore zero steps for direction. If all nonzero relative steps have
one sign, take the maximum magnitude in each five-step half of the window.
Veto when the newer peak exceeds the squared deadband (1e−6) and reaches
at least 90% of the older peak. The peak prevents a single tiny last step
from hiding the other four.

The first subsequent public drand round was
[6720725](https://api.drand.sh/public/6720725), preserved in
[beacon.json](beacon.json). The portable generator from #2404 drew fresh
parameters from the H1 family split. All three checkpoints for a row stay
together in a paired bootstrap with 10,000 resamples, seed 2724. The metric
is balanced accuracy for the oracle's `converged` convention, the mean of
sensitivity and specificity. Adoption requires at least +0.05 and a strictly
positive lower 95% percentile bound, plus the calibration and floor checks.

## Paired result

| Build | True positives | False positives | False negatives | True negatives | Balanced accuracy |
|---|---:|---:|---:|---:|---:|
| Incumbent | 78 | 29 | 78 | 553 | 0.725086 |
| Candidate | 75 | 12 | 81 | 570 | 0.730075 |

The paired gain was +0.004989, with a 95% interval of
[−0.010055489, +0.018003642]. All 10,000 resamples contained both classes.
The candidate corrected 17 false positives but missed three real
convergences the incumbent detected (`f02_0@200`, `f16_2_2@191`,
`f16_2_3@191`). Both builds read all 738 checkpoints across 246 rows.
The four execution paths agreed, with no capability skips.

The [per-checkpoint readings](readings.csv) use 1 for true and 0 for false.
The [manifest](manifest.json) pins the binaries, code, programs and set.
The certifier accepted 94 symbolic rows, 8 exact rows and 144 rows
covered by the reviewed manual templates.
SHA-256 of `corpus.json` is
`fecc2cedb73fd458322251e6e350fd4bd64af3c58b8b54559573594944e90431` and
SHA-256 of `labels.json` is
`d1ea8df8f3f00daf29a75e8224409efae1941f487d809481a9a694d2bbbc986d`.

## Calibration and counterexamples

The incumbent answered true and the candidate false on `harmonic@300`,
`harmonic@2000`, `log_n@300` and `ml_loss_power@2000` in all four execution
paths (interpreter straight and loop, JIT loop and OSR loop). The same
change held on the 2,001 straight-line assignments through `sqrt_n@2000`.
The candidate retained all 1,872 required floor verdicts against the
v0.46.0 anchor. On #2428's repeated initial sample followed by +200,
the incumbent exited normally after 9 increments and the candidate
stalled after 100.

The original design-round-2 critic directory is outside the repository.
[probes.py](probes.py) reconstructs the examples from
[the design table](../../docs/design/phase2-numbers.md#candidate-arm-r3-deviations-from-std-not-scheduled).
A catch means the candidate refused to certify the indicated prefix.

| Probe | Incumbent | Candidate | Caught |
|---|---|---|---|
| F1 warm-up loss at 12 | false | false | Yes, already caught by the base test |
| F1 reversal and nine contracting steps | true | true | No |
| F2 harmonic plus uniform ±0.001, seed 2724 | 1,723 of 3,000 positive | 1,531 of 3,000 positive | Partly, 192 fewer |
| F3 ramp ×0.99 followed by a 1e−6 step | true | false | Yes |
| F4 newest ratio 0.99 after ×0.8 steps | true | true | No |
| F8 last window of 1 + 1/√n at 250,000 | true | true | No |

F4 isolates the proposed maximum-ratio check. Estimated travel is
0.008222 with the maximum and 0.000376 with the geometric mean alone,
on opposite sides of tolerance 0.001002. F8 still owes 0.002, twice the
tolerance. The veto stops applying once the peak steps reach 1e−6.

### Loop exits (#1990)

Calling the frozen harness's `one` directly on runs 110 and 114 shows
both bare and named forms changing from convergence at iteration 11 to
exhaustion (101 bare, 10,000 named). The unmodified full harness stops
on an unrelated named run, 101, on both builds. Its multiplier overflows
and JSON refuses to serialize infinity. For the full run, the scratch
copy below sends the final value as a string to the harness's existing
`float()` conversion. It leaves the stopping logic and original files
intact.

The [scratch replay](loops.json) passed all controls. In each of the
bare and named forms the candidate made zero wrong exits across 425 runs.
However, 10.57% of converging runs in the bare form exhausted their budgets
and the median iteration ratio to the standard Python loop was 2.36, above
the original experiment's 1.5 threshold. The replay thus does not support
the #1990 performance claim.

## Reproduction

Use Python 3.12 with SymPy 1.14.0 and SciPy 1.17.0. From the repository
root, check the published paired readings without compilation using
`python3 -I reports/conservative_convergence/paired.py reports/conservative_convergence/readings.csv`.
For a complete repeat, start at the root of an EigenScript checkout with
the `v0.46.0` tag. The commands below create a separate worktree at the
registered commit. Its `seal.py --next` selects #2910's portable generator.
Omitting `--next` selects the historical Round 3 generator and produces a
different corpus.

```sh
set -eu
registered=dc3be8ecf7ab498dea7530b9cdf60daed11d8959
git fetch --no-tags origin "$registered"
work="$(mktemp -d)/convergence"
git worktree add --detach "$work" "$registered"
cd "$work"
O=tools/observer_oracle
R=reports/conservative_convergence
D=build/H2
make observer-anchor
make build
cp build/release/eigenscript build/release/incumbent
git apply "$R/candidate.patch"
make build
git apply -R "$R/candidate.patch"
python3 "$O/score.py" build/release/eigenscript --floor "$O/floor.json"
python3 "$R/probes.py" build/release/incumbent
python3 "$R/probes.py" build/release/eigenscript
python3 -I "$O/seal.py" --next 6720725 --out "$D"
python3 "$O/certify.py" --corpus "$D/corpus.json"
python3 "$O/derive.py" --corpus "$D/corpus.json" --write
python3 -I "$O/judge.py" --write-manifest "$D" \
    --arm incumbent=build/release/incumbent --arm candidate=build/release/eigenscript
python3 -I "$R/paired.py" build/readings.csv --measure "$D" \
    build/release/incumbent build/release/eigenscript
```

The loop check uses a scratch copy to preserve the #1990 results.

```sh
mkdir -p build/loops
cp reports/convergence_loops/{gen1990.py,manifest.json,run1990.py} build/loops/
python3 build/loops/gen1990.py --noise build/loops/noise
sed 's/return \[x, exit_name, observed_iterations, it\]/return [str of x, exit_name, observed_iterations, it]/' \
    build/loops/run1990.py > build/loops/transport.py
python3 build/loops/transport.py --binary build/release/eigenscript
grep -E '^INC-[a-z]+,(110|114),' build/loops/results/INC-*.csv
```
