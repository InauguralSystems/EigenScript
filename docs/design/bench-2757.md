# Bench resolution in the pinned dev image

On 2026-12-13 the largest absolute A/A difference across 160 pairs was
**0.027064%** (`tests/bench_perf.eigs`, jit, pair 4). All 32 rows detected both added costs at a strict
0.5% upper bound. See [the raw counts](bench-2757.tsv) and
[issue #2757](https://github.com/InauguralSystems/EigenScript/issues/2757).

## Why the three timed workloads changed

The first pass missed one of 64 plants. In `tests/bench_idxset.eigs` with
the JIT on, 108 extra loop passes added 442,368 known instructions. The
process count moved from 88,086,211 to 88,517,633, only **+0.489772%**.
That is 10,946 fewer extra instructions than predicted. The maximum A/A
spread in the original run was 0.023512% on `tests/bench_perf.eigs` (jit).

The index, DMG and microbenchmarks formatted changing millisecond values
inside the measured process. They now print stable results by default.
Pass `time` after the script name to include elapsed time. In five
alternating JIT runs of the revised index workload on the same binary and
path, timed counts ranged from 88,188,069 to 88,199,033. Every default
run took 88,162,018 instructions. In the repeated plant the **same 108
passes** moved 88,169,466 to 88,611,834 (+0.5017%).

The TSV retains the six original rows from these workloads. The final set
combines all 26 unchanged rows with fresh measurements of the six revised
rows from [9745e8a6](https://github.com/InauguralSystems/EigenScript/commit/9745e8a6e9e4303ebbaff0cd8bb35b501f9aadfa).
Only the three benchmark scripts came from 9745e8a6. The gate and runtime
stayed at 061f6259 throughout. In all 64 final pairs
the measured increase equalled the predicted instruction count exactly.
The largest difference **between build paths** actually grew slightly.
Removing clock output stabilized the fixed-path measurements. Comparing
different paths still introduces variation.

## What the result means

The [#2072 decision rule](https://github.com/InauguralSystems/EigenScript/issues/2072)
requires the bound to be at least ten times the worst spread and to flag
each nominal +0.5% plant. The 0.5% floor meets both conditions here.
The +0.5% plants measured +0.500030% to +0.509508%.
The +1.0% plants measured +1.000041% to +1.006283%.
The comparison uses unrounded counts. A change of exactly +0.5% passes.

This measures sensitivity to fixed work on the same host and build path.
The added work runs after the workload and exercises the counting
and comparison path. It does not model a particular VM regression. The
[hosted cost policy](phase2-numbers.md) separately allows undeclared rows
up to +5% against both the candidate base and the named reference.
[PR #2933](https://github.com/InauguralSystems/EigenScript/pull/2933)
retired the last declarations before this run. The tracked
`tests/phase2/cost_expect.txt` was empty, so there were no 0.2-point
margins to revise. The 0.5% bound below exists only in the experiment.
A 1% regression against both references passes the current 5% rule.
The local file baseline, the manual cost report and CodSpeed have separate
rules and were not calibrated here.

## Reproduction

- Runtime and gate revision [061f6259](https://github.com/InauguralSystems/EigenScript/commit/061f62597c4369bb41b29a2543c7b6fc84775b76)
  from [#2940](https://github.com/InauguralSystems/EigenScript/pull/2940),
  including the integer string change for #1855. For the final run copy
  the three revised workloads from 9745e8a6 into the scratch trees below.
- Intel Xeon Platinum 8573C, Linux x86-64, GCC 14.2.0, glibc 2.41,
  Valgrind 3.24.0. One container using
  `ghcr.io/inauguralsystems/eigenscript-dev@sha256:56bc006e26180f2abacf995abb7e68763d1bdabd45a632d862443acf03cb7cd6`.
  `LC_ALL=C dpkg-query -W` matched `tools/dev_image_packages.txt`.
- Two worktrees under `/workspace`, A named `aa` and B named `bb-`
  followed by 66 zeroes. Run `./build.sh` in each. Both release executables
  had SHA-256 `0a8ee9a98e073aafa9dbaaca8ee8e70c9d261be3305de88a06ae22c96b0e8986`.

Derive the workload and tier pairs with
`bash tools/phase2_cost.sh --population`. To run workloads concurrently
without changing the gate, make a scratch Git tree per workload. Copy
`bench/check_regression.sh`, `tools/phase2_cost.sh`,
`tools/phase2_cost_declarations.py`, `bench/fixtures/` and the workload at
their original paths. The scratch roots were `/workspace/counts/00` through
`/workspace/counts/15` in sorted workload path order. The gate passes
`/workspace/counts/NN/bench/../<workload>` without normalizing the path.
Stage the workload. Give the scratch `codspeed.yml`
one line, `exec: ./src/eigenscript <workload>`. For each of its two tiers
put a tab-separated row in the scratch `tests/phase2/cost_expect.txt` with
fields `<workload>`, `<tier>`, `0.5`, `R5`, `calibration`. This selects a
single comparison against the named argument and exercises the gate's
actual decimal verdict at the experimental bound.

From the scratch root run
`EIGENSCRIPT="$A" bash bench/check_regression.sh --vs "$B" "$B"` with
absolute executable paths. Reverse A and B for the second and fourth
pairs. Read both raw counts from every row, including small negative
deltas labelled stale by the temporary declaration's lower bound of
zero. Only the upper bound tests for a regression. The TSV puts A first
in every pair regardless of order. For pair k the absolute spread is
`100 * abs(Bk - Ak) / Ak`.

## Fixed additions

Use a third build of the same revision with the following function appended
to `src/main.c` in the scratch build only. This adds a known number of
instructions after the workload without changing the program, its inputs
or its output. The x86-64 loop body has 4,094 no-ops, one decrement and
one conditional jump. Both arms use this same executable.

```c
__attribute__((destructor)) static void calibration_loop(void) {
    const char *s = getenv("CALIBRATION_PASSES");
    if (!s) return;
    unsigned long count = 0;
    for (int i = 0; i < 10; i++) count = 10*count + (s[i] - '0');
    __asm__ volatile("1:\n.rept 4094\n nop\n.endr\n dec %0\n jnz 1b" : "+r"(count) : : "cc");
}
```

Set `CALIBRATION_PASSES` to a positive count in ten zero-padded decimal
digits. First measure each row with one pass using
`valgrind --tool=cachegrind --cachegrind-out-file=/dev/null` and the
gate's tier setting (`EIGS_JIT_OFF=1` for off, unset for jit). Call this
count C, the TSV's `calibration` column. Before the paired measurements,
fix the number of additional passes to the smallest whole number that
exceeds the target, `1 + floor(C / (4096 * d))`, where d is 200 for half
a percent and 100 for one percent. This gives the `extra_half` and
`extra_one` columns. Each extra pass predicts 4,096 additional instructions.

Run the same `--vs` command with `EIGENSCRIPT=subject` and both arguments
set to `control`. Export `VALGRIND` pointing to a wrapper that selects one pass for
control and one plus the precomputed extra passes for subject by tier.
Export `OFF_COUNT` and `JIT_COUNT` to those positive subject counts, and use the
following executable wrapper with the scratch binary under `/workspace/plant`.

```bash
#!/bin/bash
set -eu
passes=1
if [[ $3 == subject ]]; then
    if [[ ${EIGS_JIT_OFF:-0} == 1 ]]; then passes=$OFF_COUNT; else passes=$JIT_COUNT; fi
else
    [[ $3 == control ]] || exit 2
fi
printf -v CALIBRATION_PASSES '%010d' "$passes"
export CALIBRATION_PASSES
exec valgrind "$1" "$2" /workspace/plant/src/eigenscript "$4"
```

For each plant the TSV gives the new control and subject counts as
`ref` and `cand`. Each row must print `REGRESSION` and satisfy
`200 * (cand - ref) > ref`. The range above uses
`100 * (cand - ref) / ref`.
