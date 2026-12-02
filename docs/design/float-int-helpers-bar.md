# Float-to-integer helpers and gate: the bar (#1763, box 3)

This file is the bar for #1763's box 3, as restated on the issue (comment 7005841975). It is written before any code, and a blind review must find it SOUND first. Revisions 2 and 3 answer the first two bar reviews on PR #2638, revision 4 applies the referee's ruling of 2026-12-02 on that PR, revision 5 applies that ruling's stop after a third destination-layer review, and revision 6 answers the review of revision 5 (the second strike on the coverage-exemption layer); section 7 lists how each was answered.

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
  - **Freestanding files** are compiled the way each `freestanding-check` row compiles them: clang stands in for the gcc and musl-gcc host rows, and `zig cc` compiles the riscv32 rows.
- **Branch coverage is the verdict. The configurations only build units.**
  - **The verdict.** A conditional group is one branch of an `#if`, `#ifdef`, `#ifndef`, `#elif` or `#else` chain, from its directive to the next directive of the same chain. Every group in a `src/` file or `src/` header that holds a line of code must be entered by at least one compiled unit. A group is entered when one of its own lines, or a line of a group nested in it, appears in that unit's `clang -E -fdirectives-only -dD -dI` output, mapped back to the file by the line markers. `-dD` makes `#define` and `#undef` lines appear, and `-dI` makes `#include` lines appear, so a group that only includes an already-included header still shows. `-fdirectives-only` leaves macro invocations unexpanded, so a group inside a macro invocation's arguments (such as `eigenscript.c:5966`) keeps its own lines. Blank and comment-only lines are not code. The only exemptions are section 8's list.
  - **The configurations.**
    - Every `SRC_V_*` profile.
    - Every `tools/freestanding_check.sh` row: the hosted RNG object check (every extension off, `EXT_GFX=0` included), the four host rows and the two riscv32 rows. The riscv32 rows are compiled the way the script compiles them, with `zig cc -target riscv32-linux-musl` (`ziglang==0.17.0`). The rows compile the hosted runtime with `-DEIGENSCRIPT_FREESTANDING=1`, which covers the 44 directive lines other than `#endif` that name `EIGENSCRIPT_FREESTANDING` in 16 hosted `.c` files.
    - For each file in no `SRC_V_*` list, every Makefile target whose `make -n` compiles it. The gate derives that target list from the Makefile's `.PHONY` targets and prints it.
    - **The gcc-emulation configuration.** CI builds with gcc (`CC := gcc`, the `linux / gcc` leg), and the census reads only Clang's AST. So every unit that gcc builds in CI (every unit above except the two riscv32 rows) is compiled a second time with clang and `-U__clang__ -U__llvm__ -D__GNUC__=<M> -D__GNUC_MINOR__=<m> -D__GNUC_PATCHLEVEL__=<p>`. The gate reads the three values from `gcc -dM -E -x c /dev/null` in the pinned dev/ci image at run time, and prints them. For the image pinned on `main` today they are 14, 2 and 0: the merge-queue log prints `gcc (Debian 14.2.0-19) 14.2.0`.
      - **System headers keep clang's identity.** This is the narrowest form that compiles. With the plain flags, every hosted unit fails: glibc's `sys/cdefs.h` turns on gcc-only attributes for gcc 11 or later, and clang rejects them (`'__malloc__' attribute takes no arguments`). Patching that one header only moves the failure to `_Float128` in `bits/floatn.h`.
      - **The wrappers.** The configuration puts a folder of wrappers first on the `<...>` search path. There is one wrapper per header that a file in `src/` or `tools/*.c` names in an `#include <...>`; there are 50 today, derived from the includes, not kept by hand. Each wrapper does four things:
        - it saves `__GNUC__`, `__GNUC_MINOR__`, `__GNUC_PATCHLEVEL__`, `__clang__` and `__llvm__` with `#pragma push_macro`;
        - it sets them to clang's own `-dM -E` values;
        - it does `#include_next` of the real header;
        - it restores them with `#pragma pop_macro`.
      - So code in `src/` sees gcc's identity, and system headers see clang's. A system macro that differs between gcc and clang (an attribute spelling, `HUGE_VAL`'s definition) keeps clang's form. Untested: a `src/` group that tests such a macro would see clang's form under this configuration. What was measured is that all 716 gcc-emulation units compile, and that the census finds the same 44 sites with and without the emulation (section 8).
      - The run in section 8 compiles every gcc-emulation unit with `-fsyntax-only`. On the critic's plant, it enters `#if defined(__GNUC__) && !defined(__clang__)` at `vm.c`, and the census reports the conversion inside it (section 8).
    - An added configuration for each group that no configuration above enters and that is not exempt. It sets the macros the group's condition tests so that clang enters the group. Examples are the other polarity of a tested macro, a defaulted switch left undefined, a macro that gcc predefines and clang does not (such as `__SANITIZE_ADDRESS__` under `-fsanitize=address`), or a feature flag (`-msse4.2`, or `+f+d` on a riscv32 row). A configuration that changes compiler identity uses the same wrappers as the gcc-emulation configuration. A header whose groups test `__cplusplus` is compiled as C++ (`clang -x c++`). Section 8 lists the added configurations measured on `main`.
  - **Defaulted switches.** A macro defined only inside an `#ifndef` of its own name is a defaulted switch. For example, `EIGENSCRIPT_EXT_HTTP`, `EXT_DB` and `EXT_AUTH` default to 1, and `EXT_GFX` and `EXT_NET` default to 0 (`eigenscript.h:30-45`). It counts as a knob: where no configuration above enters a group it controls, the added configuration sets it to its non-default, or leaves it undefined when every configuration defines it (for example `EIGENSCRIPT_VERSION` in `ext_http.c`).
  - **Include guards.** An include guard's macro (the header's first directive is its `#ifndef`, `#define` is next, and the matching `#endif` is last) is not a knob. Its group is entered whenever the header is included, so it needs no exemption.
  - **Failure.** An added configuration that does not compile fails the gate; it is not skipped.
- **The gate fails** if any file is never compiled, if any group outside section 8's exemptions is entered by no unit, or if any unit fails to compile. A missing header is a failure, never a skip.
- **Output.**
  - The gate prints `files=F configurations=C units=U groups=G entered=E exempt=P`, plus the list of (file, configuration) pairs it compiled. G counts every group that holds a line of code, nested groups included. It passes only if `E + P = G`.
  - U must equal the length of that list.
  - F must equal the number of `src/**/*.c` files found by a directory walk the gate prints.
  - It prints every exempt group with its file, its line, and the target set and assignment that enter it (section 8).
- **Exempt groups** are not compiled by the host gate. Section 8 lists them.

## 2. What counts as a conversion

The gate builds its list from Clang's JSON AST. The list holds every expression that turns a floating value into an integer value:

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
  - **Measured with a scratch script on the critic's `intr/i.c`.**
    - It reports exactly two sites: line 2 (`_mm_cvttsd_si32`, declared in `emmintrin.h`, result `int`) and line 3 (`__builtin_ia32_cvttsd2si64`, result `long long`). `_mm_set_sd` (result `double`) is listed as a callee, and is not a conversion.
    - With the header arm removed, line 2 is lost.
    - With the builtin arm removed, line 3 is still found in `i.c`, because the builtin's implicit declaration takes the location of `emmintrin.h`, which uses it. In a file that includes no intrinsic header, the same builtin call is found only by the builtin arm. Its plant is therefore written that way (section 5).
    - The NEON and wasm arms are untested on the host gate, which builds for neither.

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

**That a site's `T` equals its census row's Destination is not claimed here.** Destination pairing per site: #2639.

**Not claimed:** what code does with a helper's result afterwards. A copy into a narrower integer, an explicit cast of it, or a field, alias, call or return that narrows it is an integer-to-integer conversion, owned by #2639. Revision 2's sentence that typed macros make wider-then-narrow impossible was false. It is withdrawn, not replaced by a rule.

**`num_to_i64_exact`** stays as a one-line forwarder to `FLOAT_TO_INT_EXACT(x, int64_t, out)`.
- Its own row (`eigenscript.h:1907`) moves in the exact-or-raise PR.
- Its 17 call sites take an `int64_t` and are not census rows.
- Which rows may move to it: destination pairing per site, #2639.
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

**Declarations come first, in their own PR.** A site's action on 0, and every behaviour change, is written into its census row by a declaration PR that merges BEFORE the PR that moves the site.
- **What a declaration PR may change.** It changes census rows. It may also add `EIGS_TEST_HOOKS` entries in `src/` (see "Value sets and their floor" below). It moves no conversion, and changes no conversion's line.
- **The gate job checks this.** On the declaration PR's head, `--check` must pass with the same row keys, (file, line, kind), as at its base. Only the other cells of a row change. The job runs on such a PR because it touches the census file, `src/`, or both (section 5).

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

The gate is `tools/float_int_census.py --gate`. It builds the list in section 2 over the universe in section 1, and counts the conversions outside the bodies of the three core helper functions as `outside`. There are no exemptions, constants included.

**When it exits 0.** `--gate` exits 0 only if three things hold:
- section 1's universe checks and branch-coverage verdict pass;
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
- The gate prints `files=F configurations=C units=U conversions=N inside=K outside=O rows=R`, and exits 0 only if O = R, `--check` passes and section 1's checks pass.
- **Counting.** N counts unique locations (file, line, column, kind), deduplicated across units the way `--check` does today. K counts the unique locations inside the three helper bodies.
- **The fixed list.** The self-test pins the helper bodies' conversion locations as a list, which is updated only together with the helper code. The gate asserts that K equals that list's length.
- On any violation it fails and prints the file, line, function, kind and configuration.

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
  - a cast under `#if EIGENSCRIPT_EXT_NET` in `embed_smoke.c`, a file outside every `SRC_V_*` list;
  - a cast under `#ifdef EIGS_TEST_HOOKS`;
  - `_mm_cvttsd_si32(_mm_set_sd(x))` in a `src/` file that includes `<emmintrin.h>` (the header arm of section 2's intrinsic rule);
  - `__builtin_ia32_cvttsd2si64` in a `src/` file that includes no intrinsic header (the builtin arm; see section 2 for why the file must not include one);
  - a cast under `#if defined(__GNUC__) && !defined(__clang__)` in `vm.c`. The gcc-emulation configuration enters it, so the cast counts in `outside` with no row. Red through `--check` and `outside`, not through coverage.
- **Universe plants** must also go red. Each of these groups holds a cast, and the expected verdict is section 8's.
  - a new `src/` file that no configuration compiles;
  - `#if defined(EIGENSCRIPT_EXT_NET) && !defined(EIGENSCRIPT_EXT_NET)`: UNREACHABLE. Also `#if defined(__APPLE__) && defined(EIGENSCRIPT_EXT_NET) && !defined(EIGENSCRIPT_EXT_NET)`: it names a macro the macOS set defines, but no assignment enters it, so it is UNREACHABLE and not exempt;
  - `#if defined(__APPLE__) || defined(EIGS_CRITIC_KNOB)`: NEEDS-CONFIG, because the clang x86-64 set enters it with `EIGS_CRITIC_KNOB` defined (the critic's `||` plant);
  - `#if EIGS_PLANT_K == 7` (a knob's value, not its definedness): NEEDS-CONFIG with `EIGS_PLANT_K=7`;
  - a macro derived from a knob (`#if defined(EIGS_PLANT_K3)` then `#define VM_PLANT_DERIVED 1`) tested by `#if VM_PLANT_DERIVED`: NEEDS-CONFIG;
  - `#if defined(__GNUC__) && __GNUC__ >= 15`: UNREACHABLE (the image's gcc is 14; every clang set has 4);
  - `#ifdef __SSE4_2__` in `vm.c`: NEEDS-CONFIG, because the `-msse4.2` configuration covers `llhttp.c` only;
  - a new group under a new macro whose added configuration fails to compile: the gate must fail it, not skip it.
- **Universe controls**, which must NOT go red on coverage: `#if defined(__GNUC__) && __GNUC__ >= 13`, entered by the gcc-emulation configuration (counted in E); `#ifdef __APPLE__`, exempt by the macOS set; `#ifdef _MSC_VER`, exempt as MSVC. A cast inside the first still goes red through `outside`.

**Mutation bar.** Each rule of the gate is disabled in turn, and each disabled rule must turn at least one plant red. The rules are:
- each cast kind;
- the compound detector;
- typedef resolution;
- header location attribution;
- the convertvector detector;
- the rounding-family detector;
- each arm of the intrinsic detector (builtin name, intrinsic header);
- the helper-body test;
- the duplicate-definition test;
- each universe check (files, units);
- the K-count assertion;
- the branch-coverage verdict;
- the gcc-emulation configuration;
- the free-identifier sweep (section 8), its value domain (literals ±1), and the rule that an examined target set never exempts;
- the computed `undeclared` and floor checks;
- the `outside = rows` verdict.

Separately, removing each range check from each helper body must turn the boundary test red on both builds.

The self-test prints `mutants=N killed=N`, and that line is a pattern in `tools/selftests.txt`.

**Where it runs.**
- It runs in one dedicated job in `ci.yml`, using the pinned dev/ci image, which carries every extension header.
- That job runs on `pull_request` whenever `src/`, `docs/design/float-int-census.md` or `tools/float_int_census.py` changes, and in the merge queue. It is a required check. The census file is in the trigger because a declaration PR may change only the census, and `--check` must run on it.
- It runs nowhere else. In particular, there is no `tests/sections/` row, so a contributor without clang never meets it.
- The `database-worker` job does not run on ordinary PR events, so the census `--check` moves into this job too.

## 6. Done when (box 3)

- [ ] The three helpers and their typed macros exist as section 3 describes. They take `double`, and their bodies contain no `#if`. The boundary test passes with zero UBSan reports on x86-64 and in the macOS arm64 job, and `make freestanding-check` passes.
- [ ] Every floating-to-integer conversion in section 1's universe calls one of the three helpers, or is removed (as `AUDIO_MAX_DEVICE_RATE` is). The census table is empty (Total `0`), and `--gate` exits 0, which then means `outside=0`. Destination pairing per site: #2639. The declaration PRs merge before the moving PRs. Each moving PR's `undeclared=0` and floor come from the gate job's run. #2639 (integer narrowing) is filed and linked from #1763 before this bar is approved.
- [ ] #2640 (PR #2641, the dead guard in `value_slot.h`) is merged, and so is the removal of `vm.c`'s not-GNU switch fallback (section 8; an issue to be filed). `--gate` exits 0 on `main`, which means `--check` passes and `outside` equals the census rows. It runs in its own required job on every `pull_request` that touches `src/` or the census, and its self-test kills every mutant.
- [ ] A conversion planted in a throwaway PR turns the gate red through an ordinary `pull_request` run, linked from the issue. This must be shown twice: once in `src/freestanding/` and once under a feature `#if`.

## 7. Revisions 2 to 6: how each review's defects were answered

**Revision 6** answers the review of revision 5, which was DEFECTIVE. That is the second strike on the coverage-exemption layer; a third stops this PR. Each fix below was tested with runs on `main` and on a plant tree (section 8's measured paragraph).
1. **gcc-only groups were exempt, yet `CC := gcc` builds them.**
   - Compiler identity is off the exemption list, except `_MSC_VER`; MSVC is not a supported compiler.
   - Section 1 adds the gcc-emulation configuration in its place. It is clang with `-U__clang__ -U__llvm__` and gcc's three version macros, and system headers keep clang's identity through derived wrappers.
   - Every gcc-emulation unit compiles. It enters the critic's `#if defined(__GNUC__) && !defined(__clang__)` plant in `vm.c`, and the census reports the conversion inside it.
2. **A listed macro ORed with a project knob made a group exempt.**
   - A group that any examined target set enters, under any assignment of the free identifiers, now needs an added configuration (NEEDS-CONFIG, red).
   - The free identifiers include every `EIGENSCRIPT_*`/`EIGS_*` knob. They also include every other identifier no listed set predefines, such as a macro derived from a knob or a feature macro.
   - The values tried include each literal of the chain ±1, so `EIGS_K == 7` is reached.
   - The `||` plant is in section 5.
3. **"Changed" predefined macros had no defined values.**
   - The test now preprocesses the chain with `-undef` and the complete `-dM -E` set of one named target compiler.
   - The examined sets (clang x86-64 Linux, gcc x86-64 Linux, the gcc emulation, the two riscv32 rows) can only make a group red.
   - The exempting sets (clang arm64 macOS, clang wasm32) are the only ones that exempt.
   - Every exempt group prints its set and assignment.
   - The `__GNUC__ >= 13` plant has one verdict: the gcc-emulation configuration enters it, and it counts in E. `>= 15` is UNREACHABLE.
4. **Conversion intrinsics.** Section 2 adds them, read from `CallExpr`/`DeclRefExpr`/`referencedDecl.id` with the location replay. A scratch script finds exactly the critic's two sites in `intr/i.c`, and each arm is shown to be needed. Section 5 adds both plants.
5. **"Doc-only" declaration PRs versus test hooks in `src/`.** Section 4 redefines a declaration PR. It changes census rows, and may add `EIGS_TEST_HOOKS` entries. It moves no conversion and changes no conversion's line. The gate job checks this with `--check` and the same row keys on its head.
- **Line shifts.** Section 4 keeps the (file, line, kind) key. A moving PR leaves every remaining line unchanged, and `--check` on its head enforces that with no new check. Shifting edits go in an earlier renumbering PR. The ordinal key was rejected, with the reason given there.
- **The job between moving PRs.** `--gate` exits 0 while `outside` equals the census row count and `--check` passes. `outside=0` is required only once the table is empty. Section 5's rule, output, controls and mutant, and section 6's boxes 2 and 3, say "exits 0".
- **Routes for the groups the new rule strands.** Section 8 lists them.
  - Added configurations cover `__SSE4_2__`, `_WIN32`, `LLHTTP__TEST`, `__riscv_flen`, `__cplusplus` and the not-GNU `#else` groups in `container.h` and `value_slot.h`.
  - The not-GNU switch fallback in `vm.c` does not compile, so it has no route. Like #2640's guard, it must be removed before the gate lands.

**Revision 5** applies the stop that revision 4's ruling set (its "Next stop" below). The third destination-layer review was DEFECTIVE, and its largest gap was in that layer: section 4 paired deleted rows with added calls by (file, function, `T`), not by site, so `T` could swap between sites of one function. In `builtin_gfx_fb`, row 2639 is `int` and rows 2654 and 2658 are `int64_t`. That is the third strike, so:
- Box 3 shrinks to the helpers plus `outside=0`: every floating-to-integer conversion in section 1's universe calls one of the three helpers, or is removed (`AUDIO_MAX_DEVICE_RATE`). The shrink is recorded on PR #2638 (comment 7354700077).
- Destination pairing moves to #2639 (comment 7354700909). Every claim that `T` equals the row's Destination is withdrawn: section 3's anchoring rule and its example, section 4's pairing by `T`, `--check`'s Destination assertion, section 5's destination plants, control and two mutants, and section 6 box 2's wording. Each is replaced by the pointer "destination pairing per site: #2639".
- Kept, because they still decide behaviour: the helpers and their contracts, the `_RANGE` and `_BETWEEN` forms, the boundary test, declarations before moving PRs, the computed `undeclared` with its floor, and moving PRs deleting their own rows.
- Where pairing tied rows to calls, section 4 now says: the deleted rows' count equals the moved conversions' count per (file, function), and `--check`'s rows equal the conversions outside the helpers. It follows from `--check` on both trees; its plants are section 5's census plants.
- The branch-coverage verdict (section 1) is restated so `main` can be measured against it. Its unit is the conditional group, not the line; lines are read from `clang -E -fdirectives-only -dD -dI` output; the configurations add every Makefile target that compiles a file in no `SRC_V_*` list, and the macros gcc predefines that clang does not. Section 8's exemption list is now the only exemption, closed and exact: it adds `__cplusplus`, the compiler-identity groups and four CPU-feature macros to the platform macros, and exempts a group only if changing compiler-predefined macros, among them a listed one it names, enters it. The gate prints every exempt group and their count P. (Replaced in revision 6 by named target sets, the gcc-emulation configuration and the free-identifier sweep.)

**Revision 4** applies the referee's ruling of 2026-12-02 on PR #2638, given after the stop in comment 7353880940. The ruling chose a sharpened form of option (A):
- Integer narrowing after a correctly typed helper is out of box 3. #2639 holds it: integer-to-integer conversions, including narrowing a helper's correctly typed result. Revision 3's narrowing gate rule, its plants and its control are withdrawn.
- (Withdrawn in revision 5: destination pairing per site is #2639's.) At a moved site, `T` was anchored to the census row's Destination at the moving PR's base, and destination plants and a control replaced the narrowing ones.
- `num_to_i64_exact` stays, as a forwarder (section 3). It has 17 call sites, plus one comment at `vm.h:837`.
- Option (B), compiler `-W` flags, is rejected for box 3; those flags are #2639's tool.
- Rows `ext_gfx.c:1195` and `1196` get the runtime-bound `_BETWEEN` form (section 3).
- Section 4 now states which census lines a moving PR may change, the value sets and their floor, and that the gate job, not the author, computes `undeclared`.
- Section 1's knob derivation is replaced by a branch-coverage verdict.
- Two facts are corrected: `num_to_i64_exact` has 17 calls, and the census has ten `long double` rows, not two (section 3).
- The census edits the ruling lists (the `exact-or-raise` Rule summary text, and rows `embed_concurrent.c:845`, `850`, `1268` and `embed_smoke.c:502`, `503`, whose "step 2 reads it with `num_to_i64_exact`" text will name the direct helper) belong to a later declaration PR, not to this bar. (The `T = int` or `uint32_t` named there is withdrawn in revision 5: destination pairing per site, #2639.)
- **Next stop** (reached in revision 5). The destination layer had failed twice. One more defective review whose largest gap is "a moved site lands in a type other than its row's Destination" stopped it; box 3 then shrank to the helpers plus `outside=0`, and destination pairing moved to #2639. Each other layer has one strike so far and stops at its third. The expiry of 2026-12-09 holds.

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
- **Integer-to-integer conversions, including narrowing a helper's result, and destination pairing per site: #2639.** Box 3 requires each floating-to-integer conversion to call one of the three helpers or be removed. Revisions 2 to 4 claimed more than that: revisions 2 and 3 failed on narrowing, and revision 4 failed on the destination type.
- **Code outside `src/`:** `fuzz/`, `web/` and `extensions/`. Each builds in its own job.
- **The exemption list.** This is the only exemption from section 1's branch-coverage verdict. It is closed.
  - **The test.** A group that no unit enters is judged by its condition chain: its own condition and every earlier one in its chain. The chain is preprocessed alone, as `clang -E -undef -include <set>`. Here `<set>` is the complete `-dM -E` output of one target compiler on this closed, named list:
    - **Examined target sets.** The gate compiles their code, so they can only make a group red, never exempt it:
      - clang x86-64 Linux (`clang`);
      - gcc x86-64 Linux (the image's `gcc`);
      - the gcc-emulation set (the clang set with `__clang__` and `__llvm__` removed, and gcc's three version macros);
      - the two riscv32 rows (`zig cc -target riscv32-linux-musl -mcpu=generic_rv32+m+a`, and `+m+c`).
    - **Exempting target sets.** The gate cannot build for them:
      - clang arm64 macOS (`clang --target=arm64-apple-macos`);
      - clang wasm32 (`clang --target=wasm32-unknown-unknown -msimd128`). `-msimd128` is part of this set because the only `__wasm__` code in `src/` is vendored llhttp, whose wasm build uses it. EigenScript's own `web/` build compiles no llhttp.
  - **Free identifiers.** These are every identifier the chain names that no listed set predefines, except `_MSC_VER`:
    - every `EIGENSCRIPT_*`/`EIGS_*` knob;
    - a macro that the source derives from a knob;
    - a feature macro no listed set turns on, such as `__SSE4_2__`;
    - a library macro, such as `__GLIBC__`.

    Each free identifier takes the values undefined, `0` and `1`, and every integer literal L in the chain with L - 1 and L + 1. A chain with more than 20,000 assignments is red.
  - **The verdict**, in this order:
    1. The condition is literally `0`: exempt.
    2. **NEEDS-CONFIG (red).** Some examined set enters the group under some assignment. The group needs an added configuration (section 1), not an exemption.
    3. **EXEMPT.** Some exempting set enters the group under some assignment. The gate prints the set and the assignment.
    4. **EXEMPT (MSVC).** The chain names `_MSC_VER`, and the group is entered once `_MSC_VER` is free too. MSVC is not a supported compiler. `_MSC_VER` is the only macro listed this way, and only vendored llhttp tests it.
    5. Otherwise **UNREACHABLE (red)**.
  - **Nesting.** A group nested in an exempt group is exempt with it. A group nested in a red group is red with it.
  - **The `__GNUC__ >= 13` plant has one fixed verdict.** The gcc-emulation configuration enters it (14 on the image pinned today), so it counts in E and is never exempt. `__GNUC__ >= 15` is UNREACHABLE: the examined sets hold `__GNUC__` at 14 or 4, the exempting sets at 4, and `__GNUC__` is not free.
  - **The output.** The gate prints every exempt group with its file, line, set and assignment, and their count P. When the gate first lands, a one-time scan of the exempt groups for float-to-int conversions is recorded in the landing PR. Later changes there are review-only.

  **Measured on `main` (`c317be84`)**, on a `git archive` of it plus the generated `src/lsp_stdlib_index.h`, with a scratch probe that applies the rules above.
  - **The tools.** Clang 18.1.3 and Ubuntu's glibc are local. The image has clang 19.1.7, gcc 14.2.0 and Debian's glibc. The gcc x86-64 set was dumped from the local gcc 13.3.0, with its three version macros set to the image's 14.2.0. The riscv32 rows ran through `ziglang==0.17.0`.
  - **Units: 1,513.**
    - 547 profile units.
    - 19 units from the derived targets: `dap`, `embed-concurrent`, `embed-roads`, `embed-smoke`, `embed-smoke-asan`, `embed-smoke-asan-server`, `embed-smoke-gfx`, `freestanding-libc-diff`, `install`, `install-gfx`, `jit-checked-plant`, `jit-smoke`, `lsp`, `lsp-asan`.
    - 210 freestanding-check units, the riscv32 rows included.
    - 716 gcc-emulation units.
    - 21 added configurations.

    Each of the 47 `src/**/*.c` files is compiled.
  - **The compile check** used `-fsyntax-only`, or `zig cc -c` for riscv32. It covered 737 units: the 716 gcc-emulation units and the 21 added configurations. 736 compile.
    - The one that does not is the not-GNU configuration of `vm.c`. It gives 20 errors, starting with `call to undeclared function 'POLL_STATE_EXIT'` at line 3982 and `use of undeclared identifier 'CONST'` at 3987.
    - The cause is the switch-based dispatch fallback for a compiler without `__GNUC__`: `POLL_STATE_EXIT` is defined only in the computed-goto branch, and `CASE(op)` there expands to `case op`, while the opcodes are named `OP_*`. That fallback has rotted, and no supported compiler builds it.
    - A unit that does not compile enters nothing.
  - **Groups: G = 387.** E = 359 are entered, P = 25 are exempt, and 3 are red, so E + P = 384 and the verdict is red.
    - **Exempt by clang arm64 macOS (19 groups):**
      - `__APPLE__`: `builtins.c:5115`, `ext_http.c:1124`, `fsutil.c` (4 groups), `jit.c` (7), `vm.c:3497`;
      - `__aarch64__`: `eigs_embed.c:38`, `embed_smoke.c:313`;
      - `__ARM_NEON`: `llhttp.c:13`, `llhttp.c:2305`;
      - `mini_libc.c:479`'s `#elif !defined(__x86_64__)`.
    - **Exempt by clang wasm32 (4 groups):** `__wasm__` at `api.c:42`, `llhttp.c:17` and `llhttp.h:554`, and `__wasm_simd128__` at `llhttp.c:2346`.
    - **Exempt as MSVC (2 groups):** `llhttp.c:6` and `llhttp.c:21`.
    - No group is exempt by `__GNUC__`, `__clang__`, `__cplusplus`, `_WIN32`, `__SSE4_2__`, `__riscv_flen` or `LLHTTP__TEST` any more.
  - **The 3 red groups.**
    - `src/value_slot.h:35-38` is NEEDS-CONFIG: an `#ifndef` whose sentinel `eigenscript.h:335` always defines first. This is the dead guard of #2640. PR #2641 removes it; it is not merged yet.
    - `src/vm.c:3971-3979` (the `#else` of `#ifdef __GNUC__`) and `src/vm.c:7349-7355` (`#ifndef __GNUC__`) are UNREACHABLE. Every listed set defines `__GNUC__`, and the not-GNU configuration that would enter them does not compile (above).
    - So the gate lands after #2640 and after that fallback is removed (an issue to be filed). If the fallback is repaired instead, its not-GNU configuration must compile.
  - **The 21 added configurations.**
    - **Revision 5's 12:** `EIGENSCRIPT_VERSION` left undefined for `ext_http.c`, `eigenlsp.c` and `eigsdap.c`; `EIGENSCRIPT_JIT_FORCE_OFF=1` for `jit.c`, `main.c` and `jit_smoke.c` (two targets); `EIGS_TEST_FORCE_PORTABLE_GEOM`; `__SANITIZE_ADDRESS__` for `eigenscript.c` and `vm.c`; `EIGS_TEST_HOOKS`; `EIGENSCRIPT_EXT_ZLIB=1` for `embed_smoke.c`.
    - **Nine new:**
      - `-msse4.2` for `llhttp.c`;
      - `-D_WIN32 -fdeclspec` for llhttp's `api.c`;
      - `-DLLHTTP__TEST` for `http.c`, with `-include src/vendor/llhttp/llhttp.h -Dllparse_t=llhttp__internal_t` standing in for the prelude of llparse's test harness;
      - not-GNU for `eigenscript.c`, which enters `container.h:163` and `value_slot.h:63`;
      - not-GNU for `vm.c`, which fails (above);
      - C++ for `eigs_embed.h` and for `llhttp.h`;
      - riscv32 `+m+a+f+d` for `embed_smoke.c`. Its `#else` at line 325 (neither x86-64 nor AArch64) is entered by the riscv32 sets, and the rows do not compile `embed_smoke.c`;
      - riscv32 `+m+a+f+d` for `mini_libc.c` (`__riscv_flen`).
  - **The plant tree.** These are fifteen groups, each holding a cast, inserted after `vm.c:7530` (the critic's place) and run over `vm.c`'s 48 units.
    - **Entered by the gcc-emulation configuration:**
      - `#if defined(__GNUC__) && !defined(__clang__)`;
      - `&& !defined(__llvm__)`;
      - `#ifndef __clang__`;
      - `__GNUC__ >= 13`.
    - **NEEDS-CONFIG:**
      - `defined(__APPLE__) || defined(EIGS_CRITIC_KNOB)`;
      - `EIGS_PLANT_K == 7`, and the same ORed with `__APPLE__`;
      - the derived `VM_PLANT_DERIVED`, alone and ORed with `__APPLE__`;
      - `defined(EIGS_PLANT_K3)`;
      - `#ifdef __SSE4_2__`, alone and ORed with `__APPLE__`.
    - **UNREACHABLE:** `__GNUC__ >= 15`, and `defined(__APPLE__) && defined(EIGENSCRIPT_EXT_NET) && !defined(EIGENSCRIPT_EXT_NET)`.
    - **EXEMPT:** `#ifdef __APPLE__` (macOS) and `#ifdef _MSC_VER` (MSVC).
    - **The census.** The census's own detector (`census()` from the tree's `tools/float_int_census.py`, run with `CLANG` set to the gcc-emulation wrapper) reports the casts at 7533, 7536, 7539 and 7545 in `vm.c`. Plain clang reports none of the plant casts.
  - **Each rule, disabled in turn, changes a plant's verdict:**
    - **No gcc emulation.** The four gcc plants become NEEDS-CONFIG through the gcc x86-64 set. They are still red, never exempt, but no longer entered, so the census cannot see their casts.
    - **Values {undefined, 0, 1} only.** `defined(__APPLE__) || EIGS_PLANT_K == 7` becomes EXEMPT by macOS.
    - **Only `EIGENSCRIPT_*`/`EIGS_*` free.** `defined(__APPLE__) || VM_PLANT_DERIVED` and `defined(__APPLE__) || defined(__SSE4_2__)` become EXEMPT.
    - **Examined sets allowed to exempt.** Every NEEDS-CONFIG plant becomes EXEMPT, and P rises from 15 to 303 on those units.
  - **The census under gcc emulation on `main`.** Two runs of the census over all 40 of its units, one with plain clang and one with the gcc-emulation wrapper, find the same 44 sites, with identical (file, line, column, kind) keys. The gcc-only groups `builtins_tensor.c:63` and `:161` hold no conversion, so the count of 44 stands.
  - **The intrinsic rule on `main`'s files that use intrinsics.** These files are `embed_smoke.c`, `eigs_embed.c`, and `llhttp.c` with `-msse4.2`. The rule finds 0 conversion intrinsics in them. `embed_smoke.c`'s `_mm_getcsr` (12 calls) and `_mm_setcsr` (4) are listed callees that take no floating argument.

  These counts are evidence that the verdict can be met. The gate's self-test re-measures them.
- **riscv32 binary128 `long double`:** not involved, because the helpers take `double`.
- **Integer overflow after a helper returns.** For example, the `+ 1` at the poll waits, or the mix sum at `ext_gfx.c:1360`. The census rows size those clamps; this gate does not check them.
