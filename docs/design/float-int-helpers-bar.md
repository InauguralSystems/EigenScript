# Float-to-integer helpers and gate: the bar (#1763, box 3)

This file is the bar for #1763's box 3, as restated on the issue (comment 7005841975). It is written before the gate and helpers, and a blind review must find it SOUND first. Revision 7 applies the [referee ruling](https://github.com/InauguralSystems/EigenScript/pull/2638#issuecomment-7363810480) after the [written stop](https://github.com/InauguralSystems/EigenScript/pull/2638#issuecomment-7363620842). Section 7 records the withdrawals and the next stop.

The census `docs/design/float-int-census.md` (#2631, #2636) gives each of today's 44 sites a target rule. This bar fixes four things:
- what the helpers are;
- what the gate examines;
- what it allows;
- how a reviewer can decide each is done by running something.

## 1. The universe the gate examines

**The claim is over compiled units, never over source lines.** A unit is one (file, argv) compile. Clang compiles it with `-fsyntax-only -Xclang -ast-dump=json` on the pinned dev/ci image. Its argv is the one that a listed recipe below gives the file, with the recipe's compiler replaced by that clang.

**The units:**
- every `SRC_V_*` profile, for each file in its list, with that profile's flags;
- every Makefile target whose `make -n` compiles any `src/` file, for each `src/` file it compiles, with that recipe's flags. This includes targets that compile files already in a `SRC_V_*` list, such as `fsync-test-hooks` (`Makefile:741`, `-DEIGS_TEST_HOOKS`, built on the Linux PR path at `ci.yml:761-762`). The gate derives the target list from the Makefile's `.PHONY` targets and prints it;
- the hosted RNG object check and the four host rows of `tools/freestanding_check.sh`, with clang in place of gcc and musl-gcc.

Units with identical argv after the output path is removed are compiled once. The gate prints the list.

**Universe checks (the gate fails on any):**
- a `src/**/*.c` file, found by a printed directory walk, that no unit compiles;
- a unit that does not compile, including one with a missing header;
- U not equal to the length of the printed list.

**Not examined, so not claimed:** any other compiler or target. That covers gcc's own compile, `musl-gcc`, macOS arm64 and x86-64, emcc/wasm32, the riscv32 rows, `freestanding-env-version-riscv32`, and any `-D` that no listed recipe passes. A conversion that exists only under one of these is outside box 3 wherever its line is: in a group, or on an unconditional line whose meaning a group's `#define` or typedef changes. It belongs to #2644.

**Unentered groups (information only).** The gate prints every conditional group in a `src/` file or header that no unit enters, with its file and line, and their count. No verdict reads this list, and the gate's exit status never depends on it. It shows the reader what is unclaimed. It does not prove anything about those groups.

Target discovery starts with `.PHONY` and also reads explicit recipe targets from Make's database: on the measured tree `fuzz-libfuzzer`, for example, has a recipe but is absent from `.PHONY`. Shell loops such as `coverage` must yield each actual file and argv. This extends discovery without a hand-kept target list; it adds no other compiler or target to the claim.

## 2. What counts as a conversion

The gate builds its list from Clang's JSON AST for the printed units. Only expressions located in `src/`, including its headers, are sites; bodies outside `src/` are section 8's unclaimed code. Within those units and that source-location filter, the list holds every expression that turns a floating value into an integer value:

- an implicit or explicit cast whose kind is `FloatingToIntegral`, `FloatingComplexToIntegralComplex` or `FloatingComplexToIntegral`;
- a compound assignment whose computation type is floating and whose left-hand type is an integer;
- `__builtin_convertvector` from a floating element type to an integer element type;
- any reference (`DeclRefExpr`) to a function in the rounding family: `lrint lrintf lrintl llrint llrintf llrintl lround lroundf lroundl llround llroundf llroundl`, and their `__builtin_` spellings. This covers a call, taking the function's address, and a conditional between two of them. These do not cause UB, but their result is unspecified out of range, so they too belong only inside a helper;
- a call of a conversion intrinsic: a call whose callee is either a compiler builtin (`__builtin_ia32_*`, `__builtin_neon_*`) or a function declared in a system intrinsic header (`*mmintrin.h`, `arm_neon.h`, `wasm_simd128.h`), whose result type is an integer or integer-vector type, and which takes a floating or floating-vector argument.
  - **How it is read from the JSON AST.**
    - The node is a `CallExpr`. Its callee is the first `DeclRefExpr` under its first child. That `DeclRefExpr`'s `referencedDecl` gives the name, and its `id` gives the `FunctionDecl` node elsewhere in the same dump.
    - The declaration's header is that `FunctionDecl`'s `loc` (its `expansionLoc` when present). The file is recovered by replaying Clang's elided location state in output order, the same replay `--check` uses; `referencedDecl` carries no file.
    - Types are read from each node's `type.desugaredQualType` (or `qualType`). The result counts as integer when it names an integer type (`char`, `short`, `int`, `long`, `_Bool`, `__int128`, `unsigned`, `signed`, `enum`) and is neither floating nor a pointer. An argument counts as floating when its type names `float`, `double`, `long double`, `_Float16`, `__fp16` or `__bf16`. A vector type desugars to `__attribute__((__vector_size__(...))) <element>`, so the same words decide it.
    - Like every other kind, only a call located in `src/` is a site. The intrinsic header's own inline bodies are not sites.
  - **Separate plants for the two arms.** The header-arm plant calls `_mm_cvttsd_si32` with `<emmintrin.h>` included. The builtin-arm plant includes no intrinsic header, so attribution to a header cannot catch it instead. Section 5 requires each arm's mutant to fail the self-test. The NEON and wasm arms remain unverified here; neither target is a section 1 unit.

Each kind on that list is one rule of the gate (see section 5).

## 3. The helpers

Within the printed units, the three helpers are the only places where a listed conversion may appear once the census table is empty. They take a **`double`**, not a `long double`. The census has ten `long double` rows: `ext_gfx.c:1195` and `1196`, four at `2639`, two at `2654` and two at `2658`. Rows 1195 and 1196 use the runtime-bound form below, with a `double` source. At rows 2639, 2654 and 2658 the value is integral (`roundl`, or `ceill(...) - 1`) and in range by the test before the conversion, so passing it as a `double` is exact. Using `double` keeps the helpers off the soft-float `*tf*` and `*l` libm symbols, which the freestanding gate does not allow. The helpers call no libm function that is not in `tools/freestanding_allowlist.txt`, and `make freestanding-check` passes with them present.

| Rule | Call at a site | Contract |
|---|---|---|
| `exact-or-raise` | `FLOAT_TO_INT_EXACT(x, T, out)` | Returns 1 and stores `x` into `*out` only if `x` is finite, integral and in `[T_MIN, T_MAX]`. Otherwise it returns 0 and writes nothing. |
| `round-and-clamp` | `FLOAT_TO_INT_ROUND_CLAMP(x, T, out)` | Returns 0 for NaN and writes nothing. Otherwise it rounds half away from zero, clamps to `[T_MIN, T_MAX]` (`±inf` to the matching end), stores and returns 1. |
| `truncate-after-own-test` | `FLOAT_TO_INT_TRUNC_CHECKED(x, T, out)` | Returns 1 and stores the truncation toward zero only if `x` is finite and `T_MIN - 1 < x < T_MAX + 1` (exclusive). Then the truncation is in range, so `2147483647.5` gives `2147483647` for `int`. Otherwise it returns 0 and writes nothing. |

**`T` and its limits.**
- `out` must have type `T *`, checked with `__builtin_types_compatible_p`.
- `T`'s limits are derived from `sizeof(T)` and its signedness, not from a `_Generic` table on type names. That form works on x86-64 Linux, arm64 Darwin and riscv32.
- Every bound used in a comparison is exactly representable as a `double`:
  - for a 64-bit `T` (whether spelled `int64_t`, `long long` or `long`): `-0x1p63` (inclusive) and `0x1p63` (exclusive), or for unsigned, `0x1p64` (exclusive);
  - for narrower types: their limits, which are exact in binary64.

**`_RANGE` form.** A site that needs a range narrower than `T` uses `(x, T, lo, hi, out)`, with a `_Static_assert` that `T_MIN <= lo <= hi <= T_MAX`.

**Runtime-bound form: `FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, T, lo, hi, out)`.**
- `lo` and `hi` are expressions of type `T`, each evaluated once.
- It is a macro over the core round-and-clamp helper, not a fourth body. It calls the core with `T`, then clamps the integer result to `[lo, hi]` with integer comparisons only, so a 64-bit `T` never compares inexactly in `double`.
- NaN, or `lo > hi`, returns 0 and writes nothing.
- It adds no conversion location, so K is unchanged.

Rows `ext_gfx.c:1195` and `1196` use it with `T = int`, `lo = 0` and `hi = tw` (`th`). Their source becomes `double` (`shape.x - round(x)`). This is exact when the clip holds, because `round(x)` then lies in `[shape.x - tw, shape.x]`. If the clip were ever wrong, the result would still be clamped into `[0, tw]`.

The boundary test adds `lo > hi`, `lo == hi`, and `x` at `lo` and at `hi`, each ±0.5 with its neighbours. Removing the `lo > hi` test or the integer clamp must turn the boundary test red.

**That a site's `T` equals its census row's Destination is not claimed here.** Destination pairing per site: #2639.

**Not claimed:** what code does with a helper's result afterwards. A copy into a narrower integer, an explicit cast of it, or a field, alias, call or return that narrows it is an integer-to-integer conversion, owned by #2639. Revision 2's sentence that typed macros make wider-then-narrow impossible was false. It is withdrawn, not replaced by a rule.

**`num_to_i64_exact`** stays as a one-line forwarder to `FLOAT_TO_INT_EXACT(x, int64_t, out)`.
- Its own row (`eigenscript.h:1907`) moves in the exact-or-raise PR.
- Its 17 call sites take an `int64_t` and are not census rows.
- Which rows may move to it: destination pairing per site, #2639.
- Callers that narrow the `int64_t` afterwards are listed in #2639 (for example `vm.h:841-844` and `ext_store.c:398-403`).

**Helper bodies** contain no `#if`.

**The boundary test.** A suite section builds and runs its own UBSan (`float-cast-overflow`) test binary on x86-64. The merge-queue macOS arm64 suite job does the same.
- **Inputs:** for each destination type the census uses, and for every 64-bit spelling (`int64_t`, `long long`, `long`, unsigned):
  - `T_MIN` and `T_MAX`, each ±1 and ±0.5, and their `nextafter` neighbours;
  - ±0, NaN and ±inf;
  - `2^31`, `2^32 + k` and `2^63`, with their neighbours.
- **Oracle:** exact integer arithmetic on the input's `frexp` decomposition. The test makes no floating-to-integer cast and calls no `*l` function.
- **Must hold:** every result equals the oracle, `*out` is unchanged after a 0 return, and UBSan reports nothing on either job.

## 4. Moving the sites

The sites move one rule per PR, in this order:
1. `exact-or-raise` (9 sites);
2. `truncate-after-own-test` (13);
3. `round-and-clamp` (22).

Any conversion found in section 1's printed units beyond the census's 44 joins the PR for its rule. A row for it is added to the census first.

**Per site:**
- **Follow the row.** Each site does exactly what its row says. Before the site moves, the row gains its stated action on 0.
- **The constant at `ext_gfx.c:1497` and `1500`.** These rows are the macro `AUDIO_MAX_DEVICE_RATE = ((int)((double)INT_MAX / AUDIO_GENERATOR_MAX_SECONDS))`. It becomes an integer constant expression (`INT_MAX / AUDIO_GENERATOR_MAX_SECONDS` computed in integers, with the rounding direction stated). A `_Static_assert` beside it checks that it equals the floating computation's floor. The conversion goes away; it does not move into a helper.

**Declarations come first, in their own PR.** A site's action on 0, and every behaviour change, is written into its census row by a declaration PR that merges BEFORE the PR that moves the site.
- **What a declaration PR may change.** It changes census rows (including adding the newly measured rows before the gate lands). It may also add `EIGS_TEST_HOOKS` entries in `src/` (see "Value sets and their floor" below). It moves no conversion, and changes no conversion's line.
- **The gate job checks this.** On a declaration PR that changes existing rows, `--check` must pass with the same row keys, (file, line, kind), as at its base. Only the other cells of those rows change. The initial expansion adds rows for newly measured sites, moves no conversion, and must make `--check` agree with the expanded unit list before the gate lands. The job runs on such a PR because it touches the census file, `src/`, or both (section 5).

Examples of behaviour changes:
- the 1 ms rounding at the poll waits;
- `vm.c:1388`'s exclusive truncation bound, which newly accepts `INT_MAX + 0.5`;
- test failures replacing undefined behaviour in the `embed_*` tests.

**Rows and `--check`.**
- A moving PR deletes exactly the rows of the sites it moves, and updates the Rule summary counts and the Total line. It edits no other census text and no harness file.
- The gate job enforces this from `git diff <base>...<head> -- docs/design/float-int-census.md`. Every changed line must be a deleted canonical row, a summary-count cell, or the Total line.
- The deleted rows' count equals the moved conversions' count per (file, function), and `--check`'s rows equal the conversions outside the helpers.
  - A moved conversion is one that the gate finds outside the helper bodies at the base and not at the head. The gate counts them per (file, function) on both trees, from the AST, so the count is of conversions, not of helper calls: a call of `num_to_i64_exact` or of a helper adds nothing to it.
  - The count follows from `--check` passing on both trees, because a moving PR only deletes rows. It is printed, not a separate rule.
  - A row whose declared action is `removed` (`ext_gfx.c:1497`, `1500`) counts like any other moved conversion, and also requires its `_Static_assert`.
  - Destination pairing per site: #2639.
- The before/after comparison reads the deleted rows from the base, so deleting a row cannot delete a declaration.
- **Lines do not move.** The row key stays (file, line, kind), and a moving PR leaves every remaining site's (file, line) unchanged.
  - No new check is needed for this. A moving PR only deletes rows, so `--check` on its head compares the base's remaining rows with the head's conversions, and a shifted line fails it.
  - An edit that would shift lines, such as an added error branch for a site's action on 0, goes in an earlier renumbering PR. That PR changes `src/` so that the moving PR can rewrite the site's lines in place, and changes only the line cells of the rows it shifts. It moves no conversion, so `--check` stays green, with the same count per (file, function, kind) at its base and head.
  - A moving PR may also write the helper call and its action on the site's own line.
  - **Why not an ordinal key.** A key of (file, function, kind, ordinal within the function) was considered and rejected. When a site moves, its function's later sites of the same kind would change their ordinals, so a moving PR would have to edit rows other than the ones it deletes.
- `--check` asserts two things:
  - the rows equal the conversions outside the helper bodies;
  - the summary counts and Total equal the rows.
  - (Whether a Destination cell matches the type a moved site lands in: destination pairing per site, #2639.)
- After the last moving PR, the table is empty and Total is `0`.
- The helper bodies' own conversions are not rows. They are the pinned list behind K.

**Value sets and their floor.** Each declaration PR writes the site's value set into its row as a list a machine can read.
- **(a) Sites whose argument a script or the `embed_*` tests can drive.** The set is section 3's boundary list for the row's Destination, mapped to the argument. For `_RANGE` and `_BETWEEN`, it adds `lo` and `hi`, each ±1 and ±0.5, with their neighbours.
- **(b) Sites whose value the public path cannot push out of range.** These are the clock-bound waits `ext_http.c:2801` and `2881`, the volume-clamped `ext_gfx.c:1360`, the geometry rows bounded by construction (`eigenscript.c:2615`, `2651-2654`, `2696-2698`), and `ext_gfx.c:1195-1196`. For each one:
  - the reachable set its row's bound states is run through the path;
  - the helper call exactly as the site writes it (same macro, same `T`, same bounds) is run in the boundary-test binary on list (a).

  For example, at 1360: samples {-32768, -1, 0, 1, 32767} × volumes {0..4}, with `out[i]` at both extremes. Where even the reachable set needs a clock (the waits), the declaration PR adds an `EIGS_TEST_HOOKS` entry, following the pattern of `builtins_host.c:706`, that calls the site's function with a given `left`.
- **The floor.** The floor M is the length of the row's list. Old code is not run on inputs where it is undefined. Those inputs are counted as J, and each one's after-result must be the one the row declares.

**`undeclared=0` is computed by the job, not reported by the author.**
- On a PR that deletes census rows, the gate job builds the base and the head in the dev/ci image and runs the harness from the base tree.
- It compares observable results per input: the returned value, the raised error, and the side effect the row names. Each difference is checked against the row's Declared-changes cell at the base, written as `input -> result` pairs or as a named class the harness evaluates.
- It prints `site=<file:line> values=N floor=M ub-before=J declared-changes=K undeclared=U` and fails unless N ≥ M and U = 0.
- The PR body links the job run. A line with no run behind it is not evidence.

**Cost.** Where a site had no test before and now calls a helper, the PR states the delta from the instruction-count gate on the `bench/` rows that reach it. A delta beyond the gate's bounds blocks the PR.

## 5. The gate

The gate is `tools/float_int_census.py --gate`. It builds section 2's conversion list from section 1's printed compiled units, and counts the conversions outside the bodies of the three core helper functions as `outside`. Constants count too. This is the specification for the gate PR; the current tool has no `--gate` mode (see the measured run below).

**When it exits 0.** `--gate` exits 0 only if three things hold:
- section 1's universe checks pass;
- `--check` passes;
- `outside` equals the number of census rows.

Once the census table is empty (Total `0`), this means `outside=0`.
- **Between moving PRs** the gate passes while sites remain, as long as each one has its row.
- **What it lets through then:** a new conversion that arrives together with its own census row. Section 4 requires that row to be added first, by a reviewed PR.
- **What it refuses:** a new conversion without a row, because `--check` fails and `outside` no longer equals the row count.

**Which conversions count as inside a helper:**
- "Inside" is decided by the AST. The conversion's location, taken from Clang's location data as `--check` does today, must fall within the source range of one of the three core `FunctionDecl` bodies in `src/eigenscript.h`.
- A function with a helper's name anywhere else does not count.
- Neither does a second definition of a helper.

**Output.**
- The gate prints `files=F units=U conversions=N inside=K outside=O rows=R unentered=X`, and exits 0 only if O = R, `--check` passes and section 1's checks pass.
- **Counting.** N counts unique locations (file, line, column, kind), deduplicated across units with the spelling-location discriminator that `--check` uses today for multiple conversions in one macro expansion. K counts the unique locations inside the three helper bodies.
- **The fixed list.** The self-test pins the helper bodies' conversion locations as a list, which is updated only together with the helper code. The self-test asserts that K equals that list's length; this is not a fourth exit-0 condition.
- On any violation it fails and prints the file, line, function, kind and unit argv.

**Self-test.**
- **The clean control** contains a helper body with conversions inside it, and nothing outside. It must report `outside=0 rows=0`, with K matching, and exit 0.
- **The interim control** adds one conversion outside the helpers together with its census row. It must report `outside=1 rows=1` and exit 0. The same tree without the row must exit nonzero.
- **Census plants** (section 4). Each must go red:
  - a moving PR that edits a Destination cell, any other row text, or a harness file;
  - a moving PR that deletes a row whose conversion is still there, and moves a conversion in another function without deleting its row (`--check` on the head);
  - a moving PR that moves a conversion and deletes no row (`--check` on the head).
- Destination plants and their control: destination pairing per site, #2639.
- **The plants** are run after the control, and each one must go red. One plant is planted per conversion spelling:
  - explicit and implicit casts, at an assignment, an argument and a return;
  - compound assignments from `float`, `double` and `long double`;
  - casts through a typedef on either side, including enum, `_Bool`, `__int128` and `_BitInt`;
  - a cast in a header that is included twice;
  - a cast inside a macro;
  - a cast inside a function that is named like a helper;
  - a second definition of a helper;
  - each cast kind in section 2;
  - `__builtin_convertvector`;
  - each member of the rounding family: a call, its address, and a conditional between two of them;
  - the constants `(uint8_t)300.0` and `(int)1e100`;
  - a cast inside an `#if` that only one configuration turns on;
  - a cast in a `src/freestanding/` file;
  - `_mm_cvttsd_si32(_mm_set_sd(x))` in a `src/` file that includes `<emmintrin.h>` (the header arm of section 2's intrinsic rule);
  - `__builtin_ia32_cvttsd2si64` in a `src/` file that includes no intrinsic header (the builtin arm; see section 2 for why the file must not include one);
- **Universe plants** test the units, and each must go red:
  - a new `src/` file that no unit compiles (the file-walk check);
  - a cast under `#if EIGENSCRIPT_EXT_NET` in `embed_smoke.c`: red because `make -n embed-smoke-asan-server` passes `FLAGS_asan-server`, including `-DEIGENSCRIPT_EXT_NET=1`. The ordinary `embed-smoke` recipe does not enable it; no configuration is added for the plant;
  - a cast under `#ifdef EIGS_TEST_HOOKS` in a `SOURCES` file: red because `make -n fsync-test-hooks` passes `-DEIGS_TEST_HOOKS`;
  - a cast in `src/freestanding/mini_libm.c`, which the host rows compile.
- **Non-claim controls.** Run each separately in a throwaway tree, after the declaration of all measured rows has made its baseline `--gate` green. Append at EOF so existing census line numbers stay fixed. For each, run `python3 tools/float_int_census.py --gate` before and after, save both outputs and statuses, and require exit 0 both times with identical `outside`. The new group's file and opening directive line must appear under `unentered`. These controls show the scope of the claim; they do not add configurations or rows.

  The revision-6 control ([review comment 7363617619](https://github.com/InauguralSystems/EigenScript/pull/2638#issuecomment-7363617619)) is appended to `src/builtins.c`:

  ```sh
  set -e
  python3 tools/float_int_census.py --gate > /tmp/apple-before.txt
  cat >> src/builtins.c <<'C'
  #if defined(__APPLE__)
  #  define EIGS_PLANT_SLICE 0.5
  #else
  #  define EIGS_PLANT_SLICE 1
  #endif
  int eigs_plant_slice(int n);
  int eigs_plant_slice(int n) { return n * EIGS_PLANT_SLICE; }
  C
  python3 tools/float_int_census.py --gate > /tmp/apple-after.txt
  ```

  In a separate clean throwaway tree, append the gcc-only control to `src/builtins.c`:

  ```sh
  set -e
  python3 tools/float_int_census.py --gate > /tmp/gcc-before.txt
  cat >> src/builtins.c <<'C'
  #if defined(__GNUC__) && !defined(__clang__)
  int eigs_plant_gcc(double x);
  int eigs_plant_gcc(double x) { return (int)x; }
  #endif
  C
  python3 tools/float_int_census.py --gate > /tmp/gcc-after.txt
  ```

  The self-test asserts the statuses, equal `outside`, and the new `unentered` entry for each. A conversion present only in either control's other compiler or target is #2644's work, including the Apple control's conversion on the unconditional return line.

  With today's tool, replace `--gate` by `--check` in those commands to run the census-only controls. Its output reports `sites`; it cannot report the expanded `outside` or `unentered` assertions. The measured run distinguishes those current-tool results from the complete controls required of the gate PR.

**Mutation bar.** Each rule is disabled in turn. The self-test must then fail on at least one plant or control whose expected result that mutation breaks, and name it. The rules are:
- each cast kind;
- the compound detector;
- typedef resolution;
- header location attribution;
- the convertvector detector;
- the rounding-family detector;
- each arm of the intrinsic detector (builtin name, intrinsic header);
- the helper-body test;
- the duplicate-definition test;
- each universe check (file-walk membership, compilation failure including a missing header, and U equal to the printed-list length);
- unit deduplication: two otherwise identical argv with different output paths must print and compile one unit;
- the derived `make -n` target list: the test-hooks unit above must be discovered from the Makefile;
- the K-count assertion in the self-test;
- the computed `undeclared` and floor checks;
- the `outside = rows` verdict.

Separately, removing each range check from each helper body must turn the boundary test red on both builds.

The self-test prints `mutants=N killed=N`, and that line is a pattern in `tools/selftests.txt`.

**Measured run for revision 7.** Snapshot: `origin/main` at `fd9d23fcb36fff923a496fe7a10efe65ee642d43` (2026-12-02 local). All source compiles ran serially in a `git archive` under `/tmp`; no source in this worktree was changed. This box has Ubuntu clang 18.1.3, not the pinned Debian dev/ci image. There is no Docker executable here. These are local measurements, not a pinned-image or CI verdict.

Commands used (the disposable adapters and their full outputs are retained with the builder report in `/home/jon/src/wt/briefs/out/es1763-bar-r7/`). The archive operand below pins the commit that `origin/main` resolved to at launch:

```sh
uptime
git rev-parse origin/main
mkdir -p /tmp/es1763-r7/main
git archive fd9d23fcb36fff923a496fe7a10efe65ee642d43 -o /tmp/es1763-r7/main.tar
tar -xf /tmp/es1763-r7/main.tar -C /tmp/es1763-r7/main
bash /tmp/es1763-r7/main/tools/gen_lsp_stdlib_index.sh /tmp/es1763-r7/main/src/lsp_stdlib_index.h
python3 /tmp/es1763-r7/inventory.py > /tmp/es1763-r7/inventory.log
/usr/bin/time -v -o /tmp/es1763-r7/measure.time python3 /tmp/es1763-r7/measure_v2.py > /tmp/es1763-r7/measure.log 2>&1
/usr/bin/time -v -o /tmp/es1763-r7/supplement.time python3 /tmp/es1763-r7/supplement.py > /tmp/es1763-r7/supplement.log 2>&1
cd /tmp/es1763-r7/main
python3 tools/float_int_census.py --gate
```

The inventory adapter runs `make --no-print-directory -npRr print-VARIANTS`, each `make --no-print-directory print-SRC_V_<profile>` and `print-FLAGS_<profile>`, and `make --no-print-directory -n <target>` for every derived concrete target. The fresh archive has no objects that could suppress a recipe. It expands the `coverage` loop and records the freestanding script's host/RNG compile argv, without executing its symbol checks or target builds. It prints every candidate unit in `units.txt` and the directory walk, origin labels, full argv, target list and exclusions in `inventory.json`. The two zig targets are explicitly unclaimed under #2644; they are not changed into host compiles. The first AST pass froze 1,426 `src/` units; the supplemental pass measures the three distinct `tools/eigenos_consumer_check.c` units from the four host rows. The total below combines those serial passes. A fresh run of the final inventory and adapter measures all 1,429 together and needs no supplement.

Measured counts with the **existing census detector**, adapted to the printed argv and recursive `src/` paths:

```text
files=47 units=1429 conversions=49 inside=0 outside=49 rows=44 unentered=70
compiled=1399 failed=30
preprocess_failed=30
adapter_command_wall_seconds=3535.83
inventory_wall_seconds=89.8
component_wall_sum_seconds=3625.6
adapter_peak_rss_kbytes=1487368
```

`units` is the candidate-list length, not a claim that failed units compiled. The component wall times were measured separately; inventory discovery overlapped the AST pass, so their sum is a CI planning input, not a measured end-to-end gate time. The conversions are the shipped detector's observed sites from successful AST compiles; they are not the full section-2 count. The existing engine resolves the input file to an absolute archive path: `inventory.json` retains both the recipe argv and the actual `ast_argv`, and `units.txt` prints the latter. Preserving and executing the gate's printed recipe argv exactly remains gate-PR work. `inside=0` because none of the three new core helpers exists in this snapshot. The informational `unentered` observation uses a disposable VFS overlay with an unknown pragma at each branch opening, restoring `__LINE__`, then `clang -E -fdirectives-only` with each unit's flags. The actual AST compiles read the unmodified snapshot. The observed file/line list is in `measurement.json`; no verdict uses it, and an empty list would prove nothing.

**Current capability limits and failures.** `python3 tools/float_int_census.py --gate` exits **2**, with `unrecognized arguments: --gate`; its wall time is therefore not measurable as a gate run. The adapter's wall time above measures the expanded AST attempt plus the informational preprocessing pass. The shipped tool still needs recursive unit discovery and filtering, the additional conversion spellings in section 2 (including references to rounding functions and conversion intrinsics), counting of representable constant casts, helper-body attribution, and the gate/self-test machinery. Those are work for the gate PR, not capabilities claimed by this measurement. In particular, this is not an `outside=rows` or exit-0 gate verdict.

All 30 failures are the `pgo` recipe's profile-use units: clang reports `Error in reading profile /tmp/eigs-pgo: No such file or directory`. The profile input is absent in the fresh measurement. The unchanged argv and full per-file diagnostics are retained in `inventory.json` and `measurement.json`. Every one remains a failed unit; the gate PR must resolve this recipe input before an exit-0 run is possible. `-fprofile-correction` also produces an ignored-optimization warning, not the fatal error. No flag or unit was dropped.

**Additional observed sites.** A declaration PR must add these rows before the gate lands, then the moves in section 4 take them with their rules:

- `src/eigenscript.c:4190`: 2 observed occurrence(s), 1 current row(s), +1; columns 9, 50; function `eigs_num_text`.
- `src/freestanding/mini_libm.c:116`: 1 observed occurrence(s), 0 current row(s), +1; columns 13; function `eigs_exp`.
- `src/freestanding/mini_libm.c:227`: 1 observed occurrence(s), 0 current row(s), +1; columns 18; function `eigs_pow`.
- `src/freestanding/mini_libm.c:294`: 1 observed occurrence(s), 0 current row(s), +1; columns 35; function `eigs_pow`.
- `src/freestanding/mini_libm.c:348`: 1 observed occurrence(s), 0 current row(s), +1; columns 12; function `trig_reduce`.

At `eigenscript.c:4190`, the same written cast is reported at column 50 with `FLAGS_asan` and column 9 with `FLAGS_release`; two standalone AST runs confirmed that difference. The current expansion-location key retains both across the unit list. The declaration must represent the additional occurrence at this line and the four mini-libm locations before the gate lands. Replaying the existing `check_doc` validator over the 49 expanded observations failed with five missing occurrences and no stale rows; this was an actual validator run, not an inferred verdict.

**Current-tool non-claim controls.** The unmodified CLI's `--check` ran on baseline and separately on each appended control. Each exited 0 with `units=40 sites=44`. A disposable release-flag pragma observation listed the new Apple group at `src/builtins.c:7156` and the new gcc-only group at `src/builtins.c:7156` as unentered. The source was restored after each trial. These are census-only results; the full gate controls' expanded `outside` and `unentered` assertions remain unverified until `--gate` exists.

**Files from the directory walk:**

```text
src/alloc.c
src/builtins.c
src/builtins_buf.c
src/builtins_host.c
src/builtins_int.c
src/builtins_tensor.c
src/bundle.c
src/chunk.c
src/compiler.c
src/eigenlsp.c
src/eigenscript.c
src/eigs_embed.c
src/eigsdap.c
src/embed_concurrent.c
src/embed_roads.c
src/embed_smoke.c
src/ext_db.c
src/ext_gfx.c
src/ext_http.c
src/ext_net.c
src/ext_store.c
src/fmt.c
src/freestanding/mini_fmt.c
src/freestanding/mini_libc.c
src/freestanding/mini_libm.c
src/freestanding/mini_strtod.c
src/fsutil.c
src/hash.c
src/jit.c
src/jit_checked.c
src/jit_smoke.c
src/lexer.c
src/lint.c
src/lint_host.c
src/main.c
src/parser.c
src/repl.c
src/state.c
src/step.c
src/strbuf.c
src/tape_read.c
src/task.c
src/trace.c
src/vendor/llhttp/api.c
src/vendor/llhttp/http.c
src/vendor/llhttp/llhttp.c
src/vm.c
```

**Profiles and raw per-file entries** (before deduplication; the `asan-gfx` alias deduplicates with `asan`):

| `SRC_V_` suffix | Files |
|---|---:|
| `asan` | 31 |
| `asan-gfx` | 31 |
| `asan-pool-off` | 31 |
| `asan-server` | 36 |
| `ichit` | 31 |
| `jit-checked` | 31 |
| `poison` | 31 |
| `pool-off` | 31 |
| `pool-off-callenv` | 31 |
| `pool-off-num` | 31 |
| `release` | 31 |
| `server` | 36 |
| `server-db` | 37 |
| `smi-trap` | 31 |
| `tsan` | 30 |
| `tsan-server` | 36 |
| `valgrind` | 31 |
| `zlib` | 31 |

**Derived targets whose dry run compiles a `src/` file** (130, including dependencies):

```text
all arming-mt-test asan asan-gfx asan-http asan-pool-off asan-server build
build/asan-pool-off/eigenscript build/asan-server/eigenscript build/asan/eigenscript
build/asan/lsp/eigenlsp build/asan/lsp/eigenlsp.o build/asan/test_pool_poison
build/ichit/eigenscript build/jit-checked/eigenscript build/poison/eigenscript
build/pool-off-callenv/eigenscript build/pool-off-num/eigenscript build/pool-off/eigenscript
build/release/eigenscript build/release/embed_roads build/release/strict_shape_descriptor
build/release/test_arming_two_states build/release/test_container_slots
build/release/test_decoder_overflow build/release/test_embed_integer_freelist
build/release/test_embed_multiattach build/release/test_embed_nan build/release/test_embed_observer
build/release/test_embed_strict_calls build/release/test_error_line_fallback
build/release/test_generic_ops build/release/test_intern_owners
build/release/test_loop_counter_sequential build/release/test_lsp_arming
build/release/test_native_fn build/release/test_nonfinite_tape build/release/test_num_guard_value
build/release/test_sandbox_intern_lifetime build/release/test_sandbox_work_budget
build/release/test_sigpipe_contract build/release/test_sigpipe_partial
build/release/test_sigpipe_partial_fsutil.o build/release/test_task_handles
build/release/test_trace_context build/release/test_trace_correspondence
build/release/test_trace_history_boundary build/release/test_writer_json build/release/ui_sdl_input
build/server-db/eigenscript build/server-db/test_db_params build/server/eigenscript
build/smi-trap/eigenscript build/test/eigenscript_fsync_hooks build/tsan-server/eigenscript
build/tsan/eigenscript build/valgrind/eigenscript build/zlib/eigenscript container-slot-test
coverage dap db-params-test decoder-overflow-test embed-concurrent embed-int-freelist-test
embed-multiattach-test embed-nan-test embed-observer-test embed-roads embed-smoke embed-smoke-asan
embed-smoke-asan-server embed-smoke-gfx embed-strict-calls-test errline-test freestanding-libc-diff
fsync-test-hooks full fuzz fuzz-libfuzzer fuzz-run generic-ops-test gfx gfx-x11-regressions http
ichit install install-gfx intern-owner-test jit-checked jit-checked-plant jit-smoke
loop-counter-sequential-test lsp lsp-arming-test lsp-asan nativefn-test net nonfinite-tape-test
num-guard-value-test observer-oracle pgo poison pool-off pool-off-callenv pool-off-num
pool-poison-test sandbox-intern-test sandbox-work-test server server-db sigpipe-contract-test
sigpipe-partial-test smi-trap src/eigenlsp src/eigsdap task-handles-test test test-changed
trace-context-test trace-correspondence-test trace-history-boundary-test tsan tsan-http tsan-server
ui-sdl-input-gfx valgrind writer-json-test zlib
```

The host/RNG recipes contribute 150 raw compile entries: 30 RNG, and 29 `src/` files plus `tools/eigenos_consumer_check.c` for each of `gcc-O2`, `gcc-Os`, `gcc-O0` and `musl-O2`. These are all compiled with clang here. The clang substitutions for `gcc-O2` and `musl-O2` deduplicate; this is no statement about gcc or musl-gcc themselves. The consumer is compiled but its own code is outside section 2's `src/` site filter. The initial walk found 0 files absent from all candidate units.

**CI time and the pinned file split.** Planning estimate for the same work on the CI image is 90.6 minutes serial (the measured local adapter plus inventory time times a stated 1.5 planning margin, not a CI timing). That exceeds 20 minutes, so the gate PR starts with **8 file shards**. Sort the distinct input-file paths in the unit list by byte order (the 47 `src/` files plus the consumer); path at zero-based index `i` goes to shard `i % 8`, and all of that file's units follow it. The split at the measured snapshot is below. The self-test pins `shards=8` as an output pattern and verifies that each unit appears once across the shards. Aggregation unions census location keys, including the macro discriminator, before counting N, K and O, so a shared header site counts once. Informational group observations are combined across all units. The gate PR must time its real `--gate` on the pinned image after the compile failures and detector gaps are resolved; if any shard exceeds 20 minutes, it revises the pinned split and pattern before landing.

| Shard | Candidate units | Files |
|---|---:|---|
| 0 | 181 | `src/alloc.c`, `src/compiler.c`, `src/ext_db.c`, `src/freestanding/mini_libm.c`, `src/lint.c`, `src/tape_read.c` |
| 1 | 173 | `src/builtins.c`, `src/eigenlsp.c`, `src/ext_gfx.c`, `src/freestanding/mini_strtod.c`, `src/lint_host.c`, `src/task.c` |
| 2 | 228 | `src/builtins_buf.c`, `src/eigenscript.c`, `src/ext_http.c`, `src/fsutil.c`, `src/main.c`, `src/trace.c` |
| 3 | 196 | `src/builtins_host.c`, `src/eigs_embed.c`, `src/ext_net.c`, `src/hash.c`, `src/parser.c`, `src/vendor/llhttp/api.c` |
| 4 | 185 | `src/builtins_int.c`, `src/eigsdap.c`, `src/ext_store.c`, `src/jit.c`, `src/repl.c`, `src/vendor/llhttp/http.c` |
| 5 | 190 | `src/builtins_tensor.c`, `src/embed_concurrent.c`, `src/fmt.c`, `src/jit_checked.c`, `src/state.c`, `src/vendor/llhttp/llhttp.c` |
| 6 | 130 | `src/bundle.c`, `src/embed_roads.c`, `src/freestanding/mini_fmt.c`, `src/jit_smoke.c`, `src/step.c`, `src/vm.c` |
| 7 | 146 | `src/chunk.c`, `src/embed_smoke.c`, `src/freestanding/mini_libc.c`, `src/lexer.c`, `src/strbuf.c`, `tools/eigenos_consumer_check.c` |

**Where it runs.**
- It runs as a dedicated Linux clang gate in `ci.yml`, with the file shards above, using the pinned dev/ci image, which carries every extension header.
- That job runs on `pull_request` whenever `src/`, `docs/design/float-int-census.md`, `tools/float_int_census.py` or its helpers, `Makefile`, `tools/freestanding_check.sh`, `tools/werror_flags.txt`, or the pinned image and job definitions change, and in the merge queue. It is a required check. The census file is in the trigger because a declaration PR may change only the census, and `--check` must run on it. Recipe and image changes are inputs to the unit list too.
- It runs nowhere else. In particular, there is no `tests/sections/` row, so a contributor without clang never meets it.
- The `database-worker` job does not run on ordinary PR events, so the census `--check` moves into this job too.

## 6. Done when (box 3)

- [ ] The three helpers and their typed macros exist as section 3 describes. They take `double`, and their bodies contain no `#if`. The boundary test passes with zero UBSan reports on x86-64 and in the merge-queue macOS arm64 job, and `make freestanding-check` passes.
- [ ] Every floating-to-integer conversion that clang finds in the units of section 1 calls one of the three helpers, or is removed (as `AUDIO_MAX_DEVICE_RATE` is). The census table is empty (Total `0`), and `--gate` exits 0, which then means `outside=0`.

  Other targets and compilers are not claimed: #2644. Destination pairing per site: #2639.

  The declaration PRs merge before the moving PRs. Each moving PR's `undeclared=0` and floor come from the gate job's run. #2639 and #2644 are filed and linked from #1763 before this bar is approved.
- [ ] `--gate` exits 0 on `main`, which means section 1's universe checks pass, `--check` passes and `outside` equals the census rows. It runs in its own required Linux clang job on every `pull_request` that touches `src/`, the census or its tool, and in the merge queue; its self-test kills every mutant. #2642 is not a precondition: no not-GNU configuration is a unit. #2640 (PR #2641) is ordinary cleanup, already merged in the measured snapshot; no listed unit failed on that guard.
- [ ] A conversion planted in a throwaway PR turns the gate red through an ordinary `pull_request` run, linked from the issue. This must be shown twice: once in `src/freestanding/` and once under a feature `#if` enabled by a listed recipe.

## 7. Revision history and the next review

**Revision 7** applies the [referee ruling, comment 7363810480](https://github.com/InauguralSystems/EigenScript/pull/2638#issuecomment-7363810480), after the [coverage-exemption stop, comment 7363620842](https://github.com/InauguralSystems/EigenScript/pull/2638#issuecomment-7363620842). The coverage-exemption layer is retired, not repaired. Withdrawn: every verdict over source groups or lines, gcc emulation and its wrappers, target `-dM` sets, the free-identifier sweep and its value domain, the added configurations, the corresponding plants and controls, the false platform justification, and revision-6 numbers as evidence for this claim. The replacement is a printed list of clang-compiled Linux units. Other compilers and targets go to #2644. Unentered groups are information only, and the two non-claim controls stay green. Section 5 records this revision's measured evidence and its limits.

**Revisions 2 and 3** followed the first two reviews: they broadened the conversion spellings, made truncation bounds exclusive, changed the helpers to `double`, pinned exact bounds and the boundary oracle, and added per-rule plants and a dedicated job. Their source-line reach claims and all later attempts to classify source groups are withdrawn by revision 7.

**Revision 4** applied the earlier referee ruling after comment 7353880940: integer narrowing moved to #2639, `num_to_i64_exact` stayed as a forwarder, the runtime-bound `_BETWEEN` form was added, and section 4 gained declaration PRs, permitted census edits, value sets, and computed `undeclared` with its floor. It corrected the 17 call sites and ten `long double` rows. Its proposed destination pairing was withdrawn in revision 5.

**Revision 5** applied the third destination-layer stop (comments 7354700077 and 7354700909). Box 3 shrank to the helpers plus `outside=0` in its defined units. Destination pairing per site moved to #2639; the deleted-row/moved-conversion count became per (file, function), not a promise about each call's `T`. Helper contracts, boundary tests, declarations and the computed floor remained.

**Revision 6** added the intrinsic detector rule and plants, and clarified declaration hooks and the row-key/line-shift process. Its compiler and group classification approach then failed the review in comment 7363617619 and reached the written stop above. Those parts do not constrain revision 7.

**The fixed question for the next blind reviewer:**

> Is there a floating-to-integer conversion, in any of the compiled units the gate prints, that the gate does not count, or that it counts as inside a helper when it is not? Is any sentence of the bar a claim about code outside those units? Do the helpers, the census machinery and the self-test do what the bar says?

A conversion outside the printed units goes to #2644; it is a defect of this bar only if a sentence claims that code.

**Stop and expiry.** The replacement unit-claim layer gets one blind review. If that review is DEFECTIVE and its largest gap is a missed conversion in a printed unit or a sentence claiming beyond those units, the fallback applies immediately: box 3 becomes the helpers alone with the census moves, the gate becomes its own issue, and draft PR #2638 is closed with its findings moved there. A largest gap in another layer allows one more revision before expiry, retaining the earlier ruling's strike counts (each layer stops at its third). Expiry remains **2026-12-09**; without a SOUND blind review by then, the same fallback applies. #2644 is filed before the review whatever the outcome.

## 8. Not claimed by this bar

- **Whether each census row's chosen rule is right.** That was settled in #2636.
- **Integer-to-floating conversions.**
- **Integer-to-integer conversions, including narrowing a helper's result, and destination pairing per site: #2639.** Within section 1's printed units, box 3 requires each floating-to-integer conversion to call one of the three helpers or be removed. Revisions 2 to 4 claimed more than that: revisions 2 and 3 failed on narrowing, and revision 4 failed on the destination type.
- **Code outside `src/`:** `fuzz/`, `web/` and `extensions/`. Each builds in its own job.
- **Other compilers and targets:** #2644. Whether emcc, Apple clang or `zig cc` emits a usable JSON AST remains UNVERIFIED there.
- gcc's own compile is unclaimed; revision 6 measured the same 44 sites with and without a gcc emulation on `main`, which is a fact about `main` and not a guarantee.
- **riscv32 binary128 `long double`:** not involved, because the helpers take `double`.
- **Integer overflow after a helper returns.** For example, the `+ 1` at the poll waits, or the mix sum at `ext_gfx.c:1360`. The census rows size those clamps; this gate does not check them.
