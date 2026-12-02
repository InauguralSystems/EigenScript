# Float-to-integer helpers and gate: the bar (#1763, box 3)

This file is the bar for #1763's box 3, as the issue restated it (comment 7005841975). It is written before any code, and a blind review checks it first. The census `docs/design/float-int-census.md` (#2631, #2636) gives each of the 44 conversion sites a target rule. This bar fixes three things:
- the helpers those rules become;
- the gate that keeps every other conversion out;
- how a reviewer can tell either one is done.

## 1. The helpers

Three functions, declared `static inline` in `src/eigenscript.h`. They are the only places in `src/` where a floating value is converted to an integer type. Each takes the destination's limits as arguments (`lo`, `hi`, with `lo <= hi`), and each writes its result through `out` only when it returns 1.

| Rule | Signature | Contract |
|---|---|---|
| `exact-or-raise` | `int float_to_int_exact(long double x, int64_t lo, int64_t hi, int64_t *out)` | Returns 1 and writes `x` only if `x` is finite, integral and in `[lo, hi]`. Otherwise it returns 0 and writes nothing. The caller decides what 0 means: raise, fall back, or fail a test. |
| `round-and-clamp` | `int float_to_int_round_clamp(long double x, int64_t lo, int64_t hi, int64_t *out)` | Returns 0 for NaN and writes nothing. Otherwise it rounds half away from zero, clamps to `[lo, hi]` (`±inf` clamps to the matching end), writes the result and returns 1. |
| `truncate-after-own-test` | `int float_to_int_trunc_checked(long double x, int64_t lo, int64_t hi, int64_t *out)` | Returns 1 and writes `x` truncated toward zero only if `x` is finite and its truncation is in `[lo, hi]`. Otherwise it returns 0 and writes nothing. |

The existing `num_to_i64_exact` becomes a call to `float_to_int_exact` with the `int64_t` range, so its callers keep their behaviour. A site's narrower destination is passed as `lo` and `hi`. This makes the census rows' "plus a destination-range test" part of the helper call, not a separate test.

**Correctness of the helpers themselves.** Each helper has an exhaustive or boundary test in its own suite section, run under UBSan `float-cast-overflow`. The test covers:
- each destination width the census uses (`int`, `uint8_t`, `int32_t`, `uint32_t`, `long`, `int64_t`, `long long`);
- `lo`, `hi`, `lo - 1` and `hi + 1`;
- the values on either side of each limit (`nextafter`);
- ±0, NaN, ±inf, the half-way points, and `2^63` and its neighbours.

Two properties must hold, with zero UBSan reports:
- the result equals a reference written with `long double` arithmetic and no cast;
- `out` is untouched on a 0 return.

## 2. Moving the sites

Each rule moves in its own PR, in this order: `exact-or-raise` (9 sites), `truncate-after-own-test` (13), `round-and-clamp` (22).

At each site, the PR does what that site's census row says, word for word. That includes:
- the fallback or failure on 0;
- the clamp range;
- the behaviour changes the row declares. Examples are the 1 ms rounding at the `ext_http.c` poll waits, and test failures that replace undefined behaviour in the `embed_*` tests.

A site whose row declares no behaviour change must not change behaviour. The PR shows this with the existing suite, plus a differential run of the touched builtins on the census rows' boundary values: before against after, with no difference except where a row declares one.

**Cost.** Where a site needed no test before (its bound came by construction) and now calls a helper, the PR states the cost on the `bench/` rows that reach it: the instruction-count gate's delta, read against its bounds. A delta above the gate's bound blocks, as it does today.

When a rule's PR lands, the census rows for that rule name the helper call that replaced each conversion.

## 3. The gate

`tools/float_int_census.py --gate`. Its whole rule is this:

> The compiler's list of conversions of a floating value to an integer type in `src/` holds none outside the bodies of the three helpers, except a constant whose value the compiler evaluates and that fits its destination.

- **The list** is the census's existing enumeration: Clang's AST, every `FloatingToIntegral` cast and every compound assignment computed in a floating type with an integer destination. It covers every translation unit and every build profile the census already builds. It is the same code `--check` runs today; no second enumeration is written.
- **"Inside a helper"** means the conversion's location, resolved from Clang's own location data as `--check` already does, falls within the source range of one of the three helpers' `FunctionDecl` bodies. It is decided from the AST, never by matching text.
- **Constants:** a conversion whose operand Clang marks as a constant expression, and whose value fits the destination, is allowed. An unevaluable or out-of-range constant is not.
- **Output:** `examined=N inside=K constant=C outside=0`, with N > 0. Any conversion outside fails, and its file, line and function are printed.

Once the last rule's PR lands, `--gate` replaces the census table as the check. From then on the census doc is history (see #2637's supersession clause).

**Self-test.** The self-test runs the gate's own code on planted files: one clean control, then one plant for each spelling the reviews of #2435 and the census PRs used to get a conversion past a check. Each plant must go red. The spellings are:
- an explicit cast;
- an implicit conversion at an assignment, an argument and a return;
- a compound assignment from `float`, `double` and `long double`;
- through a typedef of each side, including enum, `_Bool`, `__int128` and `_BitInt`;
- in a header included twice;
- inside a macro;
- in a function named like a helper but not one of the three;
- in a second definition of a helper in another file;
- a constant that does not fit its destination.

**Mutation bar.** Disable each rule of the gate in turn: the enumeration, the helper-body test, the constant test and the `outside=0` verdict. Each disabled rule must turn at least one plant red. The self-test prints `mutants=N killed=N`, and that line is a `tools/selftests.txt` pattern.

**Where it runs.** It runs in the `ci.yml` job that already runs `float_int_census.py --check`, the `server-db` build job, where every extension header exists. It runs nowhere else: no `tests/sections/` row, and no row that a contributor without clang meets.

This differs from the issue's "Linux clang job" on purpose. #2631's review found that only the db job has every optional header. A gate run where headers are missing would skip units, and the gate would then measure less than it claims.

## 4. Done when (box 3)

- [ ] The three helpers exist with the contracts in section 1, and their boundary tests pass with zero UBSan reports.
- [ ] All 44 census sites call a helper, moved by rule in three PRs, each changing behaviour only where its rows say so.
- [ ] `--gate` prints `outside=0` on `main`, runs in the db job, and its self-test kills every mutant.
- [ ] A conversion planted in any `src/` file turns the gate red in CI. It is shown once on a throwaway PR, linked from the issue.

## 5. What this bar does not cover

- **Whether each census row's chosen rule is right.** That was settled by review in #2636 and is not re-decided here.
- **Integer-to-floating conversions,** and conversions between integer types.
- **Code outside `src/`.** `fuzz/`, `web/` and `extensions/` are built by their own jobs, so the gate does not see them. Bringing them in is its own issue, if wanted.
- **Overflow in integer arithmetic after a helper returns.** For example the `+ 1` at the poll waits and the mix sum at `ext_gfx.c:1360`. The census rows already size those clamps; the gate does not check them.
