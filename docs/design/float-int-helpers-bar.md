# Float-to-integer helpers and gate: the bar (#1763, box 3)

This file is the bar for #1763's box 3, as restated on the issue (comment 7005841975). It is written before any code, and a blind review must find it SOUND first. Revision 2 answers the first bar review (PR #2638), which found seven defects; section 7 lists how each was answered.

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
- **Knobs.**
  - **The list.** The gate derives the list of build knobs: every `EIGENSCRIPT_*` or `EIGS_*` macro that appears in an `#if`, `#ifdef`, `#ifndef` or `#elif` in `src/`, minus every macro that some file in `src/` `#define`s. Those are include guards and internal names, not build knobs. Both the list and the excluded names are printed.
  - **Per-file rule.** For EACH file, every knob that appears in that file or in a `src/` header it includes must be true in at least one configuration that compiles that file. Where no profile does that, the gate adds a configuration for that file, with the knob defined, to the gate's own list. Today that covers, for example, `EIGS_TEST_HOOKS`, `EIGS_JIT_CHECKED` and `EIGENSCRIPT_EXT_NET` in `embed_smoke.c`.
- **The gate fails** if any file is never compiled, if any knob is unsatisfied for any file that uses it, or if any unit fails to compile. A missing header is a failure, never a skip.
- **Output.**
  - The gate prints `files=F knobs=M units=U`, plus the list of (file, configuration) pairs it compiled.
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

The three helpers are the only places in the universe where a listed conversion may appear. They take a **`double`**, not a `long double`. The two `long double` sites (`ext_gfx.c:1195`, `1196`) convert an integral value in `[0, tw]` to `double` first; that is exact, and their row says so. Using `double` keeps the helpers off the soft-float `*tf*` and `*l` libm symbols, which the freestanding gate does not allow. The helpers call no libm function that is not in `tools/freestanding_allowlist.txt`, and `make freestanding-check` passes with them present.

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

**No narrowing after the call: a gate rule, not a type claim.** A typed out-pointer does NOT prevent `int64_t tmp; FLOAT_TO_INT_EXACT(x, int64_t, &tmp); int k = tmp;`. The second bar review compiled exactly that: 4294967303.0 became 7. So the gate (section 5) also enforces this: the object passed as `out` must not appear as the operand of an integral conversion to a type of smaller width, or different signedness, anywhere in the enclosing function. The census rows that today say "`num_to_i64_exact` plus a range test" become calls with `T` set to the row's own destination type, or the `_RANGE` form.

**`num_to_i64_exact`** becomes `FLOAT_TO_INT_EXACT(x, int64_t, out)`, so its callers keep their behaviour.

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

The moving PR may not edit those rows.

**Proof of no unintended change.**
- Each moving PR runs the touched builtin or code path on the site's value set, before and after. The value set is section 3's boundary list, mapped to the site's argument.
- Before and after are compared as observable results, not just as raw values: the returned value, the raised error, and the side effect the row names. For example, a narrowed handle generation of 7 is observed as joining the wrong slot, which the `embed_smoke` test already checks.
- Every difference must be one the row at the PR's BASE declares. The PR prints `site=<file:line> values=N declared-changes=K undeclared=0`.

**Cost.** Where a site had no test before and now calls a helper, the PR states the delta from the instruction-count gate on the `bench/` rows that reach it. A delta beyond the gate's bounds blocks the PR.

## 5. The gate

The gate is `tools/float_int_census.py --gate`. Its rule is that the list built in section 2, over the universe in section 1, contains no conversion outside the bodies of the three core helper functions. There are no exemptions, constants included.

**Which conversions count as inside a helper:**
- "Inside" is decided by the AST. The conversion's location, taken from Clang's location data as `--check` does today, must fall within the source range of one of the three core `FunctionDecl` bodies in `src/eigenscript.h`.
- A function with a helper's name anywhere else does not count.
- Neither does a second definition of a helper.

**Output.**
- The gate prints `files=F configurations=C macros=M units=U conversions=N inside=K outside=0`.
- **Counting.** N counts unique locations (file, line, column, kind), deduplicated across units the way `--check` does today. K counts the unique locations inside the three helper bodies.
- **The fixed list.** The self-test pins the helper bodies' conversion locations as a list, which is updated only together with the helper code. The gate asserts that K equals that list's length.
- On any violation it fails and prints the file, line, function, kind and configuration.

**Self-test.**
- **The clean control** contains a helper body with conversions inside it, and nothing outside. The control must report `outside=0`, with K matching.
- **Narrowing plants** for the narrowing rule (section 3). Each of these must go red:
  - `int k = tmp;` after an `int64_t` call;
  - `(uint32_t)tmp`;
  - narrowing tmp by passing it as an `int` argument;
  - narrowing tmp by returning it from an `int` function.
- **A narrowing control** must stay green: `int64_t` stored in an `int64_t`.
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
  - a new `EIGENSCRIPT_*` macro that no configuration turns on.

**Mutation bar.** Each rule of the gate is disabled in turn, and each disabled rule must turn at least one plant red. The rules are:
- each cast kind;
- the compound detector;
- typedef resolution;
- header location attribution;
- the convertvector detector;
- the rounding-family detector;
- the helper-body test;
- the duplicate-definition test;
- each universe check (files, macros, units);
- the K-count assertion;
- the narrowing rule;
- the per-file knob rule;
- the `outside=0` verdict.

Separately, removing each range check from each helper body must turn the boundary test red on both builds.

The self-test prints `mutants=N killed=N`, and that line is a pattern in `tools/selftests.txt`.

**Where it runs.**
- It runs in one dedicated job in `ci.yml`, using the pinned dev/ci image, which carries every extension header.
- That job runs on `pull_request` whenever `src/` changes, and in the merge queue. It is a required check.
- It runs nowhere else. In particular, there is no `tests/sections/` row, so a contributor without clang never meets it.
- The `database-worker` job does not run on ordinary PR events, so the census `--check` moves into this job too.

## 6. Done when (box 3)

- [ ] The three helpers and their typed macros exist as section 3 describes. They take `double`, and their bodies contain no `#if`. The boundary test passes with zero UBSan reports on x86-64 and in the macOS arm64 job, and `make freestanding-check` passes.
- [ ] Every conversion in section 1's universe calls a helper with `T` set to the row's destination type, or is removed (as `AUDIO_MAX_DEVICE_RATE` is). The declaration PRs merge before the moving PRs. Each moving PR prints `undeclared=0` against the rows at its base.
- [ ] `--gate` prints `outside=0` on `main`, runs in its own required job on every `pull_request` that touches `src/`, and its self-test kills every mutant.
- [ ] A conversion planted in a throwaway PR turns the gate red through an ordinary `pull_request` run, linked from the issue. This must be shown twice: once in `src/freestanding/` and once under a feature `#if`.

## 7. Revisions 2 and 3: how each review's defects were answered

Revision 3 answers bar review 2. The typed-macro claim was false and is replaced by a narrowing gate rule. Truncation bounds are now exclusive. The helpers take `double`, which removes the freestanding `long double` symbols and `-mlong-double-64`. Section 1 defines each file's configurations and makes the knob rule per file, with `EIGS_*` included. N and K are deduplicated by location. Declarations of change merge before the moving PR. Revision 2 answered bar review 1 as follows:

1. **Reach.** The universe is now explicit (section 1): every `src/**/*.c` file, every profile, and every derived feature macro turned on at least once. Unexamined files and macros fail the gate. `mini_libm.c`'s four conversions join the move (section 4).
2. **Constants.** There is no constant exemption any more. `AUDIO_MAX_DEVICE_RATE` becomes an integer constant expression, checked by a `_Static_assert`. The type-name heuristic is gone.
3. **Blind spots.** Section 2 adds the complex cast kinds, `__builtin_convertvector`, and every reference to the rounding family, in any spelling. There is a plant for each.
4. **`long double` on binary64.** In revision 2, bounds became exactly representable. In revision 3 the helpers take `double`, so this concern is gone. The boundary oracle is integer arithmetic on `frexp`.
5. **Mutation is now per rule.** It covers each sub-detector and each helper's range checks. The clean control contains conversions inside a helper.
6. **Where it runs.** A dedicated required job runs on `pull_request` and in the queue, so box 4 can be shown through an ordinary PR.
7. **Decidability.**
   - Every site's value set is defined (section 3's boundary list).
   - The typed macros make a wider range followed by narrowing impossible.
   - Every row states its action on 0 before it moves.
   - N and K are tied to the universe and the helper bodies, so neither can drift without the gate noticing.

## 8. Not covered by this bar

- **Whether each census row's chosen rule is right.** That was settled in #2636.
- **Integer-to-floating conversions and integer narrowing.** Integer-to-integer narrowing outside the helpers' typed outputs is out of scope here; that is a separate issue if wanted.
- **Code outside `src/`:** `fuzz/`, `web/` and `extensions/`. Each builds in its own job.
- **Platform branches** (`__APPLE__`, `_WIN32`, `__wasm__`, `__aarch64__`): the host gate does not compile them. When the gate first lands, a one-time scan of those blocks for float-to-int conversions is recorded in the landing PR. Later changes there are review-only.
- **riscv32 binary128 `long double`:** not involved, because the helpers take `double`.
- **Integer overflow after a helper returns.** For example, the `+ 1` at the poll waits, or the mix sum at `ext_gfx.c:1360`. The census rows size those clamps; this gate does not check them.
