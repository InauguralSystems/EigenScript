# Float-to-integer helpers and gate: the bar (#1763, box 3)

This file is the bar for #1763's box 3, as restated on the issue (comment 7005841975). It is written before any code, and a blind review must find it SOUND first. Revision 2 answers the first bar review (PR #2638), which found seven defects; section 7 lists how each was answered.

The census `docs/design/float-int-census.md` (#2631, #2636) gives each of today's 44 sites a target rule. This bar fixes four things:
- what the helpers are;
- what the gate examines;
- what it allows;
- how a reviewer can decide each is done by running something.

## 1. The universe the gate examines

The gate's universe is stated, not inherited.

- **Files:** every `*.c` file under `src/`, recursively. That includes `src/freestanding/`.
- **Configurations:** every Makefile profile, using that profile's own `FLAGS_*`. The freestanding profile is built with the flags `make freestanding-check` uses.
- **Feature macros:** the gate derives the list of every `EIGENSCRIPT_*` macro that appears in an `#if`, `#ifdef` or `#elif` anywhere in `src/`, using a command it prints. Every macro on that list must be defined to a true value in at least one examined configuration. A macro that no profile turns on, such as a debug or checked build, gets an extra configuration of its own.
- **The gate fails if:**
  - any `src/**/*.c` file is not compiled in at least one configuration;
  - any listed macro is never true in an examined configuration;
  - any unit fails to compile.

  Missing extension headers fail the run. They are never skipped.
- **Output:** the gate prints `files=F configurations=C macros=M units=U`. It asserts that U equals the number of (file, configuration) pairs the configurations select, and that M equals the derived macro count. These are not maintained by hand.

## 2. What counts as a conversion

The gate builds its list from Clang's JSON AST. The list holds every expression that turns a floating value into an integer value:

- an implicit or explicit cast whose kind is `FloatingToIntegral`, `FloatingComplexToIntegralComplex` or `FloatingComplexToIntegral`;
- a compound assignment whose computation type is floating and whose left-hand type is an integer;
- `__builtin_convertvector` from a floating element type to an integer element type;
- any reference (`DeclRefExpr`) to a function in the rounding family: `lrint lrintf lrintl llrint llrintf llrintl lround lroundf lroundl llround llroundf llroundl`, and their `__builtin_` spellings. This covers a call, taking the function's address, and a conditional between two of them. These do not cause UB, but their result is unspecified out of range, so they too belong only inside a helper.

Each kind on that list is one rule of the gate (see section 5).

## 3. The helpers

The helpers are the only places in the universe where any listed conversion may appear. Each one is a typed macro over a single core function:

| Rule | Call at a site | Contract |
|---|---|---|
| `exact-or-raise` | `FLOAT_TO_INT_EXACT(x, T, out)` | Returns 1 and stores `x` into `*out` (of type `T *`) only if `x` is finite, integral and inside `T`'s range. Otherwise it returns 0 and writes nothing. |
| `round-and-clamp` | `FLOAT_TO_INT_ROUND_CLAMP(x, T, out)` | Returns 0 for NaN and writes nothing. Otherwise it rounds half away from zero, clamps to `T`'s range (`±inf` goes to the matching end), stores the result and returns 1. |
| `truncate-after-own-test` | `FLOAT_TO_INT_TRUNC_CHECKED(x, T, out)` | Returns 1 and stores the truncation toward zero only if `x` is finite and its truncation is inside `T`'s range. Otherwise it returns 0 and writes nothing. |

**Rules shared by all three helpers:**
- **Range and out type:** `T`'s range comes from `T` itself. The macro checks at compile time that `out` has type `T *`, using `_Generic` or `__builtin_types_compatible_p`. This makes it impossible to pass a wider range and then narrow the result afterwards. That was the `2^32 + SOB_ITERS` hazard in the census rows.
- **Narrower range:** a site that needs a range narrower than `T` uses the `_RANGE` form, `(x, T, lo, hi, out)`. A `_Static_assert` there checks that `T_MIN <= lo <= hi <= T_MAX`.
- **Argument type:** the argument is `long double`. All comparisons are made against bounds that are exactly representable in every `long double` format the runtime builds for:
  - for `int64_t`, the bounds are `-0x1p63L` (inclusive) and `0x1p63L` (exclusive);
  - for narrower types, the destination's limits, which are exact in binary64.

  `(long double)hi` with `hi = INT64_MAX` is never used as a bound.
- **Return value:** a site must act on a 0 return. Before each site moves, its census row states what that site does on 0: raise, fall back, fail the test, or draw nothing. Section 4's PR adds that text to the row.
- **`num_to_i64_exact`:** the existing function becomes `FLOAT_TO_INT_EXACT(x, int64_t, out)`, so its callers keep their current behaviour.

**Testing the helpers.** A suite section runs an exhaustive boundary test under UBSan `float-cast-overflow`:
- **Targets:** it runs on x86-64, and also in a second build with `-mlong-double-64`, which emulates binary64 `long double`. The macOS arm64 suite, where `long double` is binary64 natively, runs the section as well.
- **Inputs:** for each destination type the census uses, and for `int64_t`:
  - `T_MIN`, `T_MAX`, and each of those plus or minus 1, plus or minus 0.5, and their `nextafter` neighbours;
  - ±0, NaN, ±inf;
  - `2^31`, `2^32 + k` and `2^63`, each with its neighbours.
- **Oracle:** the expected result comes from exact integer arithmetic on the input's `frexp` decomposition (mantissa and exponent as integers). No floating-to-integer cast is used anywhere in the test.
- **What must hold:**
  - every result equals the oracle;
  - `*out` is unchanged after a 0 return;
  - UBSan reports nothing, on both builds.

## 4. Moving the sites

The sites move one rule per PR, in this order:
1. `exact-or-raise` (9 sites);
2. `truncate-after-own-test` (13);
3. `round-and-clamp` (22).

Any conversion section 1's universe finds beyond the census's 44 joins the PR for its rule. A row for it is added to the census first.

**Per site:**
- **Follow the row.** Each site does exactly what its row says. Before the site moves, the row gains its stated action on 0.
- **The constant at `ext_gfx.c:1497` and `1500`.** These rows are the macro `AUDIO_MAX_DEVICE_RATE = ((int)((double)INT_MAX / AUDIO_GENERATOR_MAX_SECONDS))`. It becomes an integer constant expression (`INT_MAX / AUDIO_GENERATOR_MAX_SECONDS` computed in integers, with the rounding direction stated). A `_Static_assert` beside it checks that it equals the floating computation's floor. The conversion goes away; it does not move into a helper.

**Proof of no unintended change.** Each PR's differential runs the touched builtin or code path on that site's value set, before and after, with section 3's boundary list mapped to the site's argument. Every value whose outcome differs must be one the site's row declares. The PR prints `site=<file:line> values=N declared-changes=K undeclared=0`.

**Cost.** Where a site had no test before and now calls a helper, the PR states the delta from the instruction-count gate on the `bench/` rows that reach it. A delta beyond the gate's bounds blocks the PR.

## 5. The gate

The gate is `tools/float_int_census.py --gate`. Its rule is that the list built in section 2, over the universe in section 1, contains no conversion outside the bodies of the three core helper functions. There are no exemptions, constants included.

**Which conversions count as inside a helper:**
- "Inside" is decided by the AST. The conversion's location, taken from Clang's location data as `--check` does today, must fall within the source range of one of the three core `FunctionDecl` bodies in `src/eigenscript.h`.
- A function with a helper's name anywhere else does not count.
- Neither does a second definition of a helper.

**Output.**
- The gate prints `files=F configurations=C macros=M units=U conversions=N inside=K outside=0`.
- It asserts that K equals the number of conversions written in the three helper bodies, multiplied by the number of units that include `eigenscript.h`. N and K therefore cannot drift silently.
- On any violation it fails and prints the file, line, function, kind and configuration.

**Self-test.**
- **The clean control** contains a helper body with conversions inside it, and nothing outside. The control must report `outside=0`, with K matching.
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
  - a cast in a `src/freestanding/` file.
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
- the `outside=0` verdict.

Separately, removing each range check from each helper body must turn the boundary test red on both builds.

The self-test prints `mutants=N killed=N`, and that line is a pattern in `tools/selftests.txt`.

**Where it runs.**
- It runs in one dedicated job in `ci.yml`, using the pinned dev/ci image, which carries every extension header.
- That job runs on `pull_request` whenever `src/` changes, and in the merge queue. It is a required check.
- It runs nowhere else. In particular, there is no `tests/sections/` row, so a contributor without clang never meets it.
- The `database-worker` job does not run on ordinary PR events, so the census `--check` moves into this job too.

## 6. Done when (box 3)

- [ ] The three helpers and their typed macros exist as section 3 describes. The boundary test passes with zero UBSan reports on x86-64, on the `-mlong-double-64` build and on the macOS arm64 suite.
- [ ] Every conversion in section 1's universe calls a helper, or is removed, as in the `AUDIO_MAX_DEVICE_RATE` case. The three rule PRs each print `undeclared=0` for every site they move.
- [ ] `--gate` prints `outside=0` on `main`, runs in its own required job on every `pull_request` that touches `src/`, and its self-test kills every mutant.
- [ ] A conversion planted in a throwaway PR turns the gate red through an ordinary `pull_request` run, linked from the issue. This must be shown twice: once in `src/freestanding/` and once under a feature `#if`.

## 7. Revision 2: how each defect from bar review 1 was answered

1. **Reach.** The universe is now explicit (section 1): every `src/**/*.c` file, every profile, and every derived feature macro turned on at least once. Unexamined files and macros fail the gate. `mini_libm.c`'s four conversions join the move (section 4).
2. **Constants.** There is no constant exemption any more. `AUDIO_MAX_DEVICE_RATE` becomes an integer constant expression, checked by a `_Static_assert`. The type-name heuristic is gone.
3. **Blind spots.** Section 2 adds the complex cast kinds, `__builtin_convertvector`, and every reference to the rounding family, in any spelling. There is a plant for each.
4. **`long double` on binary64.** Bounds must be exactly representable (`0x1p63L`, never `(long double)INT64_MAX`). The boundary test runs with `-mlong-double-64` and on macOS arm64. Its oracle is integer arithmetic on `frexp`, not a `long double` cast.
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
- **Integer overflow after a helper returns.** For example, the `+ 1` at the poll waits, or the mix sum at `ext_gfx.c:1360`. The census rows size those clamps; this gate does not check them.
