# Heap accounting experiment

**Neither candidate meets the registered conditions for deployment.** Cumulative
allocation counts repeated reuse as growth. Live requests fail the RSS
criterion, and even the microbenchmark has a material bypass. Retain the
measurement hook and the sandbox's existing accounting. A separate hard
allocation failure can terminate without a core dump regardless of how a
soft limit is defined.

[Registration and expanded commands](https://github.com/InauguralSystems/EigenScript/issues/1319#issuecomment-7683947707)
preceded measurement. Linux x86-64, EigenScript a99f6836687c7b5d769be594739b4f36ba1780b7,
ouroboros 6b99a60b3a417ee9b33ec34d5da5449d64147ddb,
DMG 980ac621634a3a56a5c9cc5c37477f8a187cbdb8,
EigenMiniSat 9dfc85832615e113a70940180734e100b80846f4 and
Tidepool 4db48a74b1a6ae6a9dd4f04d2f84b47891ebc656.
The parked iLambdaAi trainer is outside the registered set.

### Readings in bytes

Each row uses one stats process and a separate interposed run of the same
program. The columns are independent high-water marks. Outside is the portion
of the interposer peak attributable to sites outside the wrappers. The CLI
empty program (`-e 0`) used 2,396,160 bytes of RSS.

| Program | Stats PID | Cumulative | Peak requested | Peak RSS | Interposed peak | Outside |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Suite, invariant_multi_agent.eigs | 379247 | 4945704989 | 1185215 | 4460544 | 1213925 | 28708 |
| Suite, test_sandbox_budget.eigs | 244463 | 1065088479 | 81645104 | 34291712 | 81792184 | 147078 |
| bench_perf.eigs | 193977 | 7622867 | 830117 | 3284992 | 905820 | 75709 |
| DMG, 20M cycles and disassembly oracle | 396 | 385026244 | 4001131 | 9486336 | 4114207 | 114178 |
| EigenMiniSat, proof benchmark size 1 | 207884 | 260359130 | 6064313 | 10903552 | 6253235 | 188928 |
| Tidepool, test_ui_hit.eigs | 67 | 341885151 | 8085841 | 23478272 | 8489469 | 403634 |
| handles_full.eigs, threaded | 193717 | 14480447 | 618187 | 6684672 | 1182657 | 78052 |
| ouroboros native bench_perf | — | 4428512 | 566076 | 17522688 | 570188 | 4112 |

### Decision tests

1. **T1, 100×.** The suite example allocates 4,173× its peak. The largest
   ratio among the three external consumers is only 96.23× (DMG). Native
   bench_perf is 7.82×. The prediction of a trip (0.95) holds for the long
   suite example, not for the external consumers alone. The example is
   evidence against treating a cumulative work limit as a heap limit.
2. **T2, 0.5–2× for every single-thread process with at least 16 MiB
   incremental RSS.** Failed (predicted pass 0.70). The sandbox test
   reaches 81,645,104 / (34,291,712 − 2,396,160) = 2.56. Rerunning it
   during formatting gives the same result. A requested zero-filled buffer
   need not have resident pages. Thread stacks and graphics dependencies
   introduce additional differences. No threaded run is needed to reject T2.
3. **T3, at most 5% outside.** Failed (predicted pass 0.60). On bench_perf
   75,709 / 905,820 = 8.36%. The fallible observer growth site alone accounts
   for 69,368 bytes. The remaining sites include JIT storage and libc. The
   graphics runs also include driver allocations. Moving observer storage
   to a tracked fallible resize addresses that site only.
4. **T4, failure handling.** Prefer a latch with a VM poll and precharge
   over jumping out of arbitrary allocation sites. The prediction of H1
   selection (0.70) is provisional. The prototype below supports H1 for
   this fixture, while T2 and T3 block adoption. Reject H2. Use a named
   immediate exit for an actual checked allocation failure.
5. **T5, disabled overhead at most 1%.** The original instrument passed.
   [Paired Callgrind Ir](cg-results) medians with JIT disabled were
   277,738,011 → 278,779,543 (+0.375%) on bench_perf and
   1,301,440,206 → 1,306,567,255 (+0.394%) on DMG
   (`dmg.eigs roms/cpu_instrs.gb --cycles 500000`). The counterless
   build removed the free macro, stats implementation and add/remove
   calls. These numbers apply to the measurement hook alone. A production
   implementation would need a fresh comparison.

### Failure experiment

The [isolated prototype](prototype.diff.txt) targets one single-threaded
VM invocation on the pinned source. It is unsuitable for recursive calls
or production use. Apply in a disposable checkout, build with GCC at -O0
with address, undefined and float-cast-overflow sanitizers, and place
[the fixture](fixture.txt) at `/tmp/heap-run/work.eigs`. Create
`/tmp/heap-run/sweep` and run [the driver](sweep.sh.txt) from the checkout.
The driver enables leak detection and disables JIT. The [run log](sweeps)
contains the status and first 130 output bytes per invocation.

The first latch implementation delivered a pending error twice at 174,250
bytes. Clearing the pending latch when precharge refuses the allocation
fixed that case. Across 401 limits from 160,000 to 260,000 in steps of
250, 378 caught the limit and 23 completed normally. All 401 printed
`continued` and exited zero with no tracked bytes left. With ASLR set to
2 and the limit at 210,000, recording and 20/20 replays stopped at bytecode
offset 72. This covers a VM dispatch poll and a buffer precharge. It does
not bound the front end, native code or overshoot between polls.

The same fixture executed ten checked allocations between VM entry and
return. Throwing at each ordinal in turn left seven runs with live bytes.
A tracking table can keep leaked objects reachable. Repeating each
`FAIL_AT=1` through `10` with `EIGS_ALLOC_STATS=0` and leak detection on
[confirmed seven leaks](lsan). Only ordinals 1, 4 and 6 continued cleanly.
The required 100% survival fails on this fixture alone.

### Launch paths

| Surface | Current boundary |
| --- | --- |
| EigenScript tests/run_all_tests.sh, test_bool_fuzz.sh, test_bool_lib_predicates.sh, test_temporal_memory.sh and ui_native_input.py | Child process, shell virtual-memory limit or Python RLIMIT_AS. Sanitizer shadow mappings make those limits unsuitable for ASan. |
| tools/strict_differential.sh, ui_surface_check.sh and selftests.sh | Shell or Python children with address-space guards. |
| DMG tests/run_debug_ui_oracle.sh, dynamics orbit.eigs and tests/test_bif_mem.sh, iLambdaAi lib/validate.eigs, ouroboros run_larger_ladder.py | External process launches from the issue census. The dynamics and parked iLambdaAi entries are historical census data, outside this run. |
| tools/jit_diff.sh and tools/consumer_acceptance.sh | CLI subprocesses. Environment configuration must reach both sides of a differential. |
| ouroboros aot/build.sh | Native program links runtime objects without passing through CLI main. |
| EigenOS | Freestanding C embedder, no ordinary process environment. |
| ext_http | Per-connection runtime states share a process. A process total cannot provide per-connection isolation. |

### Raw data and coverage

- [Requests](requests.tsv) holds 7,312 initial suite samples,
  1,455 resumed samples, 2,272 strict rerun samples, three core samples,
  the three consumer runs and the native reading. The release stats reporter
  appended PID, cumulative, live, peak and Linux getrusage(RUSAGE_SELF)
  ru_maxrss × 1024 at exit. Native RSS used GNU time. Program basenames and
  digests of the captured command prefix replace inline code and arguments.
  Processes without a normal stats exit are absent. RSS can include earlier
  process images, and stats table memory is outside requested bytes.
- [Peak breakdown](peaks.tsv) lists site bytes with module-relative return
  offsets, symbolized with addr2line for the executable. The [glibc probe](census.c.txt)
  intercepts malloc, calloc, realloc and free with LD_PRELOAD and stats
  disabled. Compile with `gcc -O2 -shared -fPIC -o census.so census.c -ldl -pthread`
  and set `EIGS_CENSUS_LOG` to an output path. DMG used 2^18 slots and
  a 46-bit hash shift to stay under the ROM runner's RSS limit. Its full
  rerun passed all 15 ROMs and the UI oracle. The probe excludes private
  allocator paths, direct mappings and stacks. Its own table perturbs RSS.
  Never subtract the two runs' independent peaks to infer bypasses.
- The instrumented suite was interrupted during the examples. The section
  planner resumed from section 97 through the end, repeating the examples.
  The strict differential required SDL_mixer and passed on a separate
  container rerun. The initial pass had harness failures, including the
  redirected stats diagnostic and memory-sensitive tests. Treat these as
  samples, not a suite pass. The [corpus rerun](corpus-status) covers the
  360 distinct direct
  test and example filenames recovered from the sample, with dummy SDL
  drivers, stdin closed and a 25-second timeout. Nonzero statuses and
  timeouts are retained. Some terminated processes lack a peak record. Temporary generated programs, inline evals,
  harnesses and command variants have no one-to-one interposer pairing.
  The full consumer commands passed separately. These coverage limits
  prevent claiming a complete production qualification.
