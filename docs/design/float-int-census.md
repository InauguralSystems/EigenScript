# Float-to-integer conversion census

This compiler-derived inventory records the site policies for issue #1763.
Run `python3 tools/float_int_census.py --check` to compile every census unit
and assert that this table has exactly one row per site.

The units include all four tracked `src/freestanding/*.c` files. They are
compiled by Clang with the flags read directly from Makefile's
`freestanding-libc-diff` recipe: `-O2 -fno-builtin -ffp-contract=off -Wall
-Wextra $(WERROR_FLAGS)`. The self-test mutates a temporary copy of that
recipe and verifies that the parser observes its changed argv, so this policy
cannot silently drift from the build target. The gcc and musl-gcc host rows in
`tools/freestanding_check.sh` do not provide Clang ASTs and are not census units.

The six conversion bodies live in `src/float_int.c`. A detected conversion is
classified **K** only when its compiling translation unit is that file, both
range endpoints are plain file locations (expansion equals spelling), and its
range lies within one of the six named FunctionDecl body ranges in that
unit's Clang AST. The tool prints every K conversion with its unit, location,
types and core name; the K count is derived, not a fixed exemption baseline.
Every other detected conversion keeps the base detector's site location and
deduplication rule. In particular, a site TU that includes `float_int.c` still
owns sites for those conversions. The integer wrappers in `float_int.h` have
no floating-to-integer conversion of their own.

`--selftest` compiles the carried r1-r3 review corpus through `--check` with an
empty table, using the frozen 4c26cfe4 detector's counts on the same inputs as
its expected site scores. Its location plants also witness each K condition:
a direct include from another unit, macro conversions with either or both
endpoints expanded inside a core body, an ordinary conversion outside the core
bodies in the core unit, and a header conversion whose byte offsets overlap a
core body's range.
This census retains the base detector's coverage: it does not validate helper
semantics or integer narrowing, and does not recognize conversion mechanisms
the base detector cannot see (for example intrinsics), nor does it say what
other compilers or targets would diagnose (Refs #2644). Helper and build edits
are reviewed as such; the boundary test checks helper semantics.

| Site | Function | Source type | Destination type | RULE | Current behaviour and code justification |
|---|---|---|---|---|---|

## Rule summary

| Rule | Sites | Step 2–4 helper |
|---|---:|---|
| `exact-or-raise` | 0 | Migrated through `FLOAT_TO_INT_EXACT` and its range form. Narrower destinations use their own bounds. `eigs_num_text` keeps `fabs(n) < 1e16` before the helper and formats its integer result, with false selecting float formatting; the five embedding test reads count false as bad or fail the test. |
| `round-and-clamp` | 0 | `FLOAT_TO_INT_ROUND_CLAMP` and its range/between forms. |
| `truncate-after-own-test` | 0 | `FLOAT_TO_INT_TRUNC_CHECKED` and its range form. |

Every site has a target rule: `--check` fails on a census row whose RULE is `?`. The 15 rows that were `?` when the census merged (`9ff530b6`) were assigned in the follow-up PR, each with the bound it rests on. The per-rule counts in this summary are written by hand; `--check` does not check them.

Total: **0** sites in **49** translation units (45 hosted units plus the 4
tracked freestanding units derived by `git ls-files 'src/freestanding/*.c'`).
The tool asserts that the census table's 0 rows match the 0 sites the
compiler finds; it reads only rows written in the canonical form (a line
starting `` | `src/ ``).
