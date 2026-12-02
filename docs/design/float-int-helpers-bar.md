# Float-to-integer helpers and gate: the bar (#1763, box 3)

This file is the bar for #1763's box 3, as restated on the issue (comment 7005841975). It is written before any code, and a blind review must find it SOUND first. Revisions 2 and 3 answer the first two bar reviews on PR #2638, and revision 4 applies the referee's ruling of 2026-12-02 on that PR; section 7 lists how each was answered.

The census `docs/design/float-int-census.md` (#2631, #2636) gives each of today's 44 sites a target rule. This bar fixes four things:
- what the helpers are;
- what the gate examines;
- what it allows;
- how a reviewer can decide each is done by running something.

## 1. The universe the gate examines

The universe is stated here, not inherited from an earlier tool.

- **Files.** Every `*.c` file under `src/`, recursively, including `src/freestanding/`.
- **Configurations for each file.** A file is compiled under every Makefile profile whose source list (`SRC_V_*`) contains it, with that profile's flags.
  - **Files in no `SRC_V_*` list** (today: `eigenlsp.c`, `eigsdap.c`, `embed_*.c`, `jit_smoke.c` and `freestanding/*.c`) are compiled with the flags of the Makefile rule that builds them. The gate derives those flags with a command it prints, `make -n <target>`, and a file whose rule it cannot find fails the gate.
  - **Freestanding files** are compiled with clang, using the flags of the `freestanding-check` row that matches the host triple.
- **Branch coverage is the verdict. The knob list only builds configurations.**
  - **The verdict.** Every line of a `src/` file or `src/` header that lies inside a conditional group (`#if`, `#ifdef`, `#ifndef`, `#elif`, `#else`) must appear, by clang `-E` line markers, in the preprocessed output of at least one compiled unit. The only exceptions are groups whose condition names a platform macro on section 8's list, or is literally `0`. Those are printed and counted.
  - **The configurations.**
    - Every `SRC_V_*` profile.
    - Every `tools/freestanding_check.sh` row, which compiles the hosted runtime with `-DEIGENSCRIPT_FREESTANDING=1`. That covers the 44 directive lines other than `#endif` that name `EIGENSCRIPT_FREESTANDING` in 16 hosted `.c` files.
    - Both polarities of every tested macro.
  - **Defaulted switches.** A macro defined only inside an `#ifndef` of its own name is a defaulted switch. For example, `EIGENSCRIPT_EXT_HTTP`, `EXT_DB` and `EXT_AUTH` default to 1, and `EXT_GFX` and `EXT_NET` default to 0 (`eigenscript.h:30-45`). It counts as a knob. For each file that tests it, an added configuration sets it to its non-default.
  - **Include guards.** The only excluded `#ifndef`/`#define` pair is an include guard: the header's first directive, `#define` next, and the matching `#endif` last.
  - **Failure.** An added configuration that does not compile fails the gate; it is not skipped.
- **The gate fails** if any file is never compiled, if any guarded line outside the platform exemptions is in no unit's preprocessed output, or if any unit fails to compile. A missing header is a failure, never a skip.
- **Output.**
  - The gate prints `files=F configurations=C units=U guarded-lines=G covered=G platform-exempt=P`, plus the list of (file, configuration) pairs it compiled.
  - U must equal the length of that list.
  - F must equal the number of `src/**/*.c` files found by a directory walk the gate prints.
- **Platform branches** (`__APPLE__`, `_WIN32`, `__wasm__`, `__aarch64__` and the like) are not compiled by the host gate. Section 8 states that.

## 2. What counts as a conversion

The gate builds its list from Clang's JSON AST. The list holds every expression that turns a floating value into an integer value:

- an implicit or explicit cast whose kind is `FloatingToIntegral`, `FloatingComplexToIntegralComplex` or `FloatingComplexToIntegral`;
- a compound assignment whose computation type is floating and whose left-hand type is an integer;
- `__builtin_convertvector` from a floating element type to an integer element type;
- any reference (`DeclRefExpr`) to a function in the rounding family: `lrint lrintf lrintl llrint llrintf llrintl lround lroundf lroundl llround llroundf llroundl`, and their `__builtin_` spellings. This covers a call, taking the function's address, and a conditional between two of them. These do not cause UB, but their result is unspecified out of range, so they too belong only inside a helper.

Each kind on that list is one rule of the gate (see section 5).

## 3. The helpers

The three helpers are the only places in the universe where a listed conversion may appear. They take a **`double`**, not a `long double`. The census has ten `long double` rows: `ext_gfx.c:1195` and `1196`, four at `2639`, two at `2654` and two at `2658`. Rows 1195 and 1196 use the runtime-bound form below, with a `double` source. At rows 2639, 2654 and 2658 the value is integral (`roundl`, or `ceill(...) - 1`) and in range by the test before the conversion, so passing it as a `double` is exact. Using `double` keeps the helpers off the soft-float `*tf*` and `*l` libm symbols, which the freestanding gate does not allow. The helpers call no libm function that is not in `tools/freestanding_allowlist.txt`, and `make freestanding-check` passes with them present.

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

**The destination type comes from the census row, not from the moving PR.**
- At a moved site, `T` must equal the row's Destination at the moving PR's base. Types are compared in canonical form (`desugaredQualType`), so `int64_t`, `long` and `long long` compare as what they are on the gate's target.
- `T` is read from the AST as the pointee type of the core call's `out` argument.
- Destination is the type the conversion produced before the move. `--check` asserts it against the AST (section 5), so no PR chooses it.
- The `_RANGE` and `_BETWEEN` forms take the same `T`.

Example: row `embed_smoke.c:503` says `uint32_t`, so it moves as `FLOAT_TO_INT_EXACT(x, uint32_t, &f.handle_gen)`, and 4294967303.0 returns 0.

**Not claimed:** what code does with a correctly typed result afterwards. A copy into a narrower integer, an explicit cast of it, or a field, alias, call or return that narrows it is an integer-to-integer conversion, owned by #2639. Revision 2's sentence that typed macros make wider-then-narrow impossible was false. It is withdrawn, not replaced by a rule.

**`num_to_i64_exact`** stays as a one-line forwarder to `FLOAT_TO_INT_EXACT(x, int64_t, out)`.
- Its own row (`eigenscript.h:1907`) moves in the exact-or-raise PR.
- Its 17 call sites take an `int64_t` and are not census rows.
- Only a row whose Destination is `int64_t` may move to it.
- Callers that narrow the `int64_t` afterwards are listed in #2639 (for example `vm.h:841-844` and `ext_store.c:398-403`).

**Helper bodies** contain no `#if`.

**The boundary test.** A suite section builds and runs its own UBSan (`float-cast-overflow`) test binary on x86-64. The macOS arm64 suite job does the same.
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

Any conversion section 1's universe finds beyond the census's 44 joins the PR for its rule. A row for it is added to the census first.

**Per site:**
- **Follow the row.** Each site does exactly what its row says. Before the site moves, the row gains its stated action on 0.
- **The constant at `ext_gfx.c:1497` and `1500`.** These rows are the macro `AUDIO_MAX_DEVICE_RATE = ((int)((double)INT_MAX / AUDIO_GENERATOR_MAX_SECONDS))`. It becomes an integer constant expression (`INT_MAX / AUDIO_GENERATOR_MAX_SECONDS` computed in integers, with the rounding direction stated). A `_Static_assert` beside it checks that it equals the floating computation's floor. The conversion goes away; it does not move into a helper.

**Declarations come first, in their own PR.** A site's action on 0, and every behaviour change, is written into its census row by a doc-only PR that merges BEFORE the PR that moves the site. Examples of behaviour changes:
- the 1 ms rounding at the poll waits;
- `vm.c:1388`'s exclusive truncation bound, which newly accepts `INT_MAX + 0.5`;
- test failures replacing undefined behaviour in the `embed_*` tests.

**Rows and `--check`.**
- A moving PR deletes exactly the rows of the sites it moves, and updates the Rule summary counts and the Total line. It edits no other census text and no harness file.
- The gate job enforces this from `git diff <base>...<head> -- docs/design/float-int-census.md`. Every changed line must be a deleted canonical row, a summary-count cell, or the Total line.
- The deleted rows must pair one-to-one with the helper calls the PR adds. A pair is matched by (file, function), with the row's Destination equal to the call's `T`. An added helper call that pairs with no deleted row fails.
- A row whose declared action is `removed` (`ext_gfx.c:1497`, `1500`) pairs with no call and requires its `_Static_assert`.
- The before/after comparison reads the deleted rows from the base, so deleting a row cannot delete a declaration.
- `--check` asserts three things:
  - the rows equal the conversions outside the helper bodies;
  - each Destination cell equals the AST's canonical destination;
  - the summary counts and Total equal the rows.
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

The gate is `tools/float_int_census.py --gate`. Its rule is that the list built in section 2, over the universe in section 1, contains no conversion outside the bodies of the three core helper functions. There are no exemptions, constants included.

**Which conversions count as inside a helper:**
- "Inside" is decided by the AST. The conversion's location, taken from Clang's location data as `--check` does today, must fall within the source range of one of the three core `FunctionDecl` bodies in `src/eigenscript.h`.
- A function with a helper's name anywhere else does not count.
- Neither does a second definition of a helper.

**Output.**
- The gate prints `files=F configurations=C units=U conversions=N inside=K outside=0`.
- **Counting.** N counts unique locations (file, line, column, kind), deduplicated across units the way `--check` does today. K counts the unique locations inside the three helper bodies.
- **The fixed list.** The self-test pins the helper bodies' conversion locations as a list, which is updated only together with the helper code. The gate asserts that K equals that list's length.
- On any violation it fails and prints the file, line, function, kind and configuration.

**Self-test.**
- **The clean control** contains a helper body with conversions inside it, and nothing outside. The control must report `outside=0`, with K matching.
- **Destination plants** (section 3, section 4). Each must go red:
  - a moved row's call with `T = int64_t` where the base row says `uint32_t`;
  - `T = long` where the row says `int`;
  - a `_RANGE` or `_BETWEEN` call whose `T` differs from the row's;
  - a correctly typed decoy call next to an unpaired `int64_t` call;
  - a moving PR that edits a Destination cell, any other row text, or a harness file;
  - a Destination cell that disagrees with the AST.
- **The destination control** must stay green: `T` written as a typedef that desugars to the row's type.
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
  - a cast under `#if EIGENSCRIPT_EXT_NET` in `embed_smoke.c`, a file outside every `SRC_V_*` list;
  - a cast under `#ifdef EIGS_TEST_HOOKS`.
- **Universe plants** must also go red:
  - a new `src/` file that no configuration compiles;
  - a new conditional group whose condition no configuration can make true, e.g. `#if defined(EIGENSCRIPT_EXT_NET) && !defined(EIGENSCRIPT_EXT_NET)`, written so it is not literally `0` and names no platform macro. Its lines appear in no unit, so the branch-coverage verdict must go red. Also a new group under a new macro whose added configuration fails to compile: the gate must fail it, not skip it.

**Mutation bar.** Each rule of the gate is disabled in turn, and each disabled rule must turn at least one plant red. The rules are:
- each cast kind;
- the compound detector;
- typedef resolution;
- header location attribution;
- the convertvector detector;
- the rounding-family detector;
- the helper-body test;
- the duplicate-definition test;
- each universe check (files, units);
- the K-count assertion;
- the destination-pairing rule;
- the `--check` Destination assertion;
- the branch-coverage verdict;
- the computed `undeclared` and floor checks;
- the `outside=0` verdict.

Separately, removing each range check from each helper body must turn the boundary test red on both builds.

The self-test prints `mutants=N killed=N`, and that line is a pattern in `tools/selftests.txt`.

**Where it runs.**
- It runs in one dedicated job in `ci.yml`, using the pinned dev/ci image, which carries every extension header.
- That job runs on `pull_request` whenever `src/`, `docs/design/float-int-census.md` or `tools/float_int_census.py` changes, and in the merge queue. It is a required check. The census file is in the trigger because a declaration PR is doc-only, and `--check`'s Destination assertion must run on it.
- It runs nowhere else. In particular, there is no `tests/sections/` row, so a contributor without clang never meets it.
- The `database-worker` job does not run on ordinary PR events, so the census `--check` moves into this job too.

## 6. Done when (box 3)

- [ ] The three helpers and their typed macros exist as section 3 describes. They take `double`, and their bodies contain no `#if`. The boundary test passes with zero UBSan reports on x86-64 and in the macOS arm64 job, and `make freestanding-check` passes.
- [ ] Every conversion in section 1's universe either calls a helper whose `T` equals its base row's Destination, or is removed (as `AUDIO_MAX_DEVICE_RATE` is). The declaration PRs merge before the moving PRs. Each moving PR's `undeclared=0` and floor come from the gate job's run. #2639 (integer narrowing) is filed and linked from #1763 before this bar is approved.
- [ ] `--gate` prints `outside=0` on `main`, runs in its own required job on every `pull_request` that touches `src/`, and its self-test kills every mutant.
- [ ] A conversion planted in a throwaway PR turns the gate red through an ordinary `pull_request` run, linked from the issue. This must be shown twice: once in `src/freestanding/` and once under a feature `#if`.

## 7. Revisions 2 to 4: how each review's defects were answered

**Revision 4** applies the referee's ruling of 2026-12-02 on PR #2638, given after the stop in comment 7353880940. The ruling chose a sharpened form of option (A):
- Integer narrowing after a correctly typed helper is out of box 3. #2639 holds it: integer-to-integer conversions, including narrowing a helper's correctly typed result. Revision 3's narrowing gate rule, its plants and its control are withdrawn.
- At a moved site, `T` is anchored to the census row's Destination at the moving PR's base, not to anything the moving PR writes (sections 3 and 4). The destination plants and control replace the narrowing ones (section 5).
- `num_to_i64_exact` stays, as a forwarder (section 3). It has 17 call sites, plus one comment at `vm.h:837`.
- Option (B), compiler `-W` flags, is rejected for box 3; those flags are #2639's tool.
- Rows `ext_gfx.c:1195` and `1196` get the runtime-bound `_BETWEEN` form (section 3).
- Section 4 now states which census lines a moving PR may change, the value sets and their floor, and that the gate job, not the author, computes `undeclared`.
- Section 1's knob derivation is replaced by a branch-coverage verdict.
- Two facts are corrected: `num_to_i64_exact` has 17 calls, and the census has ten `long double` rows, not two (section 3).
- The census edits the ruling lists (the `exact-or-raise` Rule summary text, and rows `embed_concurrent.c:845`, `850`, `1268` and `embed_smoke.c:502`, `503`, whose "step 2 reads it with `num_to_i64_exact`" text will name the direct helper with `T = int` or `uint32_t`) belong to a later declaration PR, not to this bar.
- **Next stop.** The destination layer has failed twice. One more defective review whose largest gap is "a moved site lands in a type other than its row's Destination" stops it; box 3 then shrinks to the helpers plus `outside=0`, and destination pairing moves to #2639. Each other layer has one strike so far and stops at its third. The expiry of 2026-12-09 holds.

**Revision 3** answers bar review 2. The typed-macro claim was false and was replaced by a narrowing gate rule (itself withdrawn in revision 4). Truncation bounds are now exclusive. The helpers take `double`, which removes the freestanding `long double` symbols and `-mlong-double-64`. Section 1 defines each file's configurations and made the knob rule per file, with `EIGS_*` included (replaced in revision 4 by the branch-coverage verdict). N and K are deduplicated by location. Declarations of change merge before the moving PR. Revision 2 answered bar review 1 as follows:

1. **Reach.** The universe is now explicit (section 1): every `src/**/*.c` file, every profile, and (in revision 4) every guarded line compiled at least once. Unexamined files and uncovered guarded lines fail the gate. `mini_libm.c`'s four conversions join the move (section 4).
2. **Constants.** There is no constant exemption any more. `AUDIO_MAX_DEVICE_RATE` becomes an integer constant expression, checked by a `_Static_assert`. The type-name heuristic is gone.
3. **Blind spots.** Section 2 adds the complex cast kinds, `__builtin_convertvector`, and every reference to the rounding family, in any spelling. There is a plant for each.
4. **`long double` on binary64.** In revision 2, bounds became exactly representable. In revision 3 the helpers take `double`, so this concern is gone. The boundary oracle is integer arithmetic on `frexp`.
5. **Mutation is now per rule.** It covers each sub-detector and each helper's range checks. The clean control contains conversions inside a helper.
6. **Where it runs.** A dedicated required job runs on `pull_request` and in the queue, so box 4 can be shown through an ordinary PR.
7. **Decidability.**
   - Every site's value set is defined (section 3's boundary list; in revision 4, section 4's value sets and floor).
   - (withdrawn in revision 4: false, as review 2 showed)
   - Every row states its action on 0 before it moves.
   - N and K are tied to the universe and the helper bodies, so neither can drift without the gate noticing.

## 8. Not covered by this bar

- **Whether each census row's chosen rule is right.** That was settled in #2636.
- **Integer-to-floating conversions.**
- **Integer-to-integer conversions, including narrowing a correctly typed helper result: #2639.** Box 3 requires each floating-to-integer conversion to land in its destination's type. Revisions 2 and 3 claimed more than that, and failed on it.
- **Code outside `src/`:** `fuzz/`, `web/` and `extensions/`. Each builds in its own job.
- **Platform branches** (`__APPLE__`, `_WIN32`, `__wasm__`, `__aarch64__`): the host gate does not compile them. When the gate first lands, a one-time scan of those blocks for float-to-int conversions is recorded in the landing PR. Later changes there are review-only.
- **riscv32 binary128 `long double`:** not involved, because the helpers take `double`.
- **Integer overflow after a helper returns.** For example, the `+ 1` at the poll waits, or the mix sum at `ext_gfx.c:1360`. The census rows size those clamps; this gate does not check them.
