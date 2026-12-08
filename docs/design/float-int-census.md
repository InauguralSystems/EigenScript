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
| `src/builtins_buf.c:1051` | `builtin_buf_resample_linear` | `double` | `long long` | **truncate-after-own-test** | **truncate-after-own-test** — `src/builtins_buf.c:1044-1050`: construction keeps `pos` in `[0, n-1]`, and `floor` makes `lo_f` integral before this conversion; conversion is `long long lo = (long long)lo_f;`. |
| `src/eigenscript.c:2184` | `observer_slot_from_trajectory` | `double` | `uint8_t` | **truncate-after-own-test** | **truncate-after-own-test** — `src/eigenscript.c:2183`: the range/integrality guard at `src/eigenscript.c:2183` precedes this conversion; conversion is `out->win_override = (uint8_t)n;`. |
| `src/eigenscript.c:2241` | `observer_slot_from_trajectory` | `double` | `uint8_t` | **truncate-after-own-test** | **truncate-after-own-test** — `src/eigenscript.c:2240`: the range/integrality guard at `src/eigenscript.c:2240` precedes this conversion; conversion is `out->since = (uint8_t)age;`. |
| `src/eigenscript.h:317` | `eigs_cmp_int_float` | `double` | `int64_t` | **truncate-after-own-test** | **truncate-after-range-test** — `src/eigenscript.h:316-317`: the preceding comparisons establish that `fl` lies strictly inside the `int64_t` range before truncation. |
| `src/ext_gfx.c:1179` | `builtin_gfx_text` | `double` | `int` | **truncate-after-own-test** | **truncate-after-own-test** — `src/ext_gfx.c:1176`: the range/integrality guard at `src/ext_gfx.c:1176` precedes this conversion; conversion is `void *font = ttf_font_for_scale((int)scale);`. |
| `src/ext_gfx.c:1502` | `builtin_audio_open` | `double` | `int` | **truncate-after-own-test** | **truncate-after-own-test** — `src/ext_gfx.c:1497`: the range/integrality guard at `src/ext_gfx.c:1497` precedes this conversion; conversion is `if (freq > AUDIO_MAX_DEVICE_RATE) {`. |
| `src/ext_gfx.c:1505` | `builtin_audio_open` | `double` | `int` | **truncate-after-own-test** | **truncate-after-own-test** — `src/ext_gfx.c:1497`: the range/integrality guard at `src/ext_gfx.c:1497` precedes this conversion; conversion is `AUDIO_MAX_DEVICE_RATE);`. |
| `src/ext_gfx.c:2664` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** | **truncate-after-own-test** — `src/ext_gfx.c:2659`: `sy` is required to lie in the source height before this conversion; conversion is `Uint32 pixel = pixels[(int64_t)sy*wi+(int64_t)sx];`. |
| `src/ext_gfx.c:2664` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** | **truncate-after-own-test** — `src/ext_gfx.c:2663`: `sx` is required to lie in the source width before this conversion; conversion is `Uint32 pixel = pixels[(int64_t)sy*wi+(int64_t)sx];`. |
| `src/ext_gfx.c:2668` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** | **truncate-after-own-test** — `src/ext_gfx.c:2659`: `sy` is required to lie in the source height before this conversion; conversion is `if (next < 0 \|\| next >= wi \|\| pixels[(int64_t)sy*wi+(int64_t)next] != pixel) break;`. |
| `src/ext_gfx.c:2668` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** | **truncate-after-own-test** — `src/ext_gfx.c:2667-2668`: `next` is required to lie in the source width before this conversion; conversion is `if (next < 0 \|\| next >= wi \|\| pixels[(int64_t)sy*wi+(int64_t)next] != pixel) break;`. |
| `src/ext_http.c:1328` | `fetch_request_dict` | `double` | `long` | **truncate-after-own-test** | **ceil-after-range-test** — `src/ext_http.c:1326-1328`: `seconds` is required finite and in `[0.001, 300]`, so `ceil(seconds * 1000)` lies in `[1, 300000]`; the rounding up to whole milliseconds is deliberate; conversion is `r->timeout_ms = (long)ceil(seconds * 1000.0);`. |
| `src/freestanding/mini_libm.c:117` | `eigs_exp` | `double` | `int` | **truncate-after-own-test** | **round-after-range-test** — `src/freestanding/mini_libm.c:114-117` returns outside `[-745.2, 709.79]`; multiplication by `INV_LN2` and rounding therefore bounds `k` within about `[-1076, 1025]`, safely inside `int`; conversion is `int k = (int)eigs_round(x * INV_LN2);`. |
| `src/freestanding/mini_libm.c:254` | `eigs_pow` | `double` | `long` | **truncate-after-own-test** | **exact-after-range-test** — `src/freestanding/mini_libm.c:237-254` establishes that `y` is integral and `abs(y) <= 4.0`, so the result is in `[-4,4]`; conversion is `long n = (long)y;`. |
| `src/freestanding/mini_libm.c:321` | `eigs_pow` | `double` | `int` | **truncate-after-own-test** | **round-after-range-test** — `src/freestanding/mini_libm.c:311-321` returns infinity above `1025` and zero below `-1075`, then rounds `th`; `n` is consequently bounded near `[-1075,1025]`, safely inside `int`; conversion is `scale_2k(..., (int)n);`. |
| `src/vm.c:1389` | `vm_iter_index` | `double` | `int` | **truncate-after-own-test** | **truncate-after-range-test** — `src/vm.c:1388-1389`: the preceding test establishes C-int range; fractional values are deliberately truncated; conversion is `*out = (int)f;`. |

## Rule summary

| Rule | Sites | Step 2–4 helper |
|---|---:|---|
| `exact-or-raise` | 0 | Migrated through `FLOAT_TO_INT_EXACT` and its range form. Narrower destinations use their own bounds. `eigs_num_text` keeps `fabs(n) < 1e16` before the helper and formats its integer result, with false selecting float formatting; the five embedding test reads count false as bad or fail the test. |
| `round-and-clamp` | 0 | `FLOAT_TO_INT_ROUND_CLAMP` and its range/between forms. |
| `truncate-after-own-test` | 16 | `FLOAT_TO_INT_TRUNC_CHECKED` and its range form. |

Every site has a target rule: `--check` fails on a census row whose RULE is `?`. The 15 rows that were `?` when the census merged (`9ff530b6`) were assigned in the follow-up PR, each with the bound it rests on. The per-rule counts in this summary are written by hand; `--check` does not check them.

Total: **16** sites in **45** translation units (41 hosted units plus the 4
tracked freestanding units derived by `git ls-files 'src/freestanding/*.c'`).
The tool asserts that the census table's 16 rows match the 16 sites the
compiler finds; it reads only rows written in the canonical form (a line
starting `` | `src/ ``).
