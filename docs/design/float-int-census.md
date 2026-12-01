# Float-to-integer conversion census

This compiler-derived inventory is step 1 of issue #1763. It records policy; it does not move conversions or gate `src/`. Run `python3 tools/float_int_census.py --check` to regenerate the AST census and assert that this table has exactly one row per site.

| Site | Function | Source type | Destination type | Rule and code justification |
|---|---|---|---|---|
| `src/builtins_buf.c:1051` | `builtin_buf_resample_linear` | `double` | `long long` | **truncate-after-own-test** — `src/builtins_buf.c:1044-1050`: construction keeps `pos` in `[0, n-1]`, and `floor` makes `lo_f` integral before this conversion; conversion is `long long lo = (long long)lo_f;`. |
| `src/compiler.c:668` | `literal_index_u16` | `double` | `int` | **exact-or-raise** — `src/compiler.c:667`: the immediately preceding test requires `d` to be integral and in `[0, 65535]`; conversion is `*out = (int)d;`. |
| `src/eigenscript.c:2043` | `observer_slot_from_trajectory` | `double` | `uint8_t` | **truncate-after-own-test** — `src/eigenscript.c:2042`: the range/integrality guard at `src/eigenscript.c:2042` precedes this conversion; conversion is `out->win_override = (uint8_t)n;`. |
| `src/eigenscript.c:2100` | `observer_slot_from_trajectory` | `double` | `uint8_t` | **truncate-after-own-test** — `src/eigenscript.c:2099`: the range/integrality guard at `src/eigenscript.c:2099` precedes this conversion; conversion is `out->since = (uint8_t)age;`. |
| `src/eigenscript.c:2598` | `eigs_geom_line` | `double` | `int` | **?** — `src/eigenscript.c:2598`: this line rounds, but the preceding intersection test does not establish a C-int bound for the un-clipped point; conversion is `out->x=out->x2=(int)round(x0); out->y=out->y2=(int)round(y0);`. |
| `src/eigenscript.c:2598` | `eigs_geom_line` | `double` | `int` | **?** — `src/eigenscript.c:2598`: this line rounds, but the preceding intersection test does not establish a C-int bound for the un-clipped point; conversion is `out->x=out->x2=(int)round(x0); out->y=out->y2=(int)round(y0);`. |
| `src/eigenscript.c:2634` | `eigs_geom_line` | `double` | `int` | **round-and-clamp** — `src/eigenscript.c:2634`: the expression explicitly rounds/scales into a bounded rendering or sample representation; conversion is `out->x=(int)round(eigs_geom_max(left,eigs_geom_min(right,ex)));`. |
| `src/eigenscript.c:2635` | `eigs_geom_line` | `double` | `int` | **round-and-clamp** — `src/eigenscript.c:2635`: the expression explicitly rounds/scales into a bounded rendering or sample representation; conversion is `out->y=(int)round(eigs_geom_max(top,eigs_geom_min(bottom,ey)));`. |
| `src/eigenscript.c:2636` | `eigs_geom_line` | `double` | `int` | **round-and-clamp** — `src/eigenscript.c:2636`: the expression explicitly rounds/scales into a bounded rendering or sample representation; conversion is `out->x2=(int)round(eigs_geom_max(left,eigs_geom_min(right,lx)));`. |
| `src/eigenscript.c:2637` | `eigs_geom_line` | `double` | `int` | **round-and-clamp** — `src/eigenscript.c:2637`: the expression explicitly rounds/scales into a bounded rendering or sample representation; conversion is `out->y2=(int)round(eigs_geom_max(top,eigs_geom_min(bottom,ly)));`. |
| `src/eigenscript.c:2662` | `eigs_geom_shape` | `double` | `int` | **round-after-bounds-test** — `src/eigenscript.c:2655-2661`: drawable bounds are checked against C-int limits and the point is rejected unless it lies within them; conversion is `out->x = (int)round(x); out->y = (int)round(y);`. |
| `src/eigenscript.c:2662` | `eigs_geom_shape` | `double` | `int` | **round-after-bounds-test** — `src/eigenscript.c:2655-2661`: drawable bounds are checked against C-int limits and the point is rejected unless it lies within them; conversion is `out->x = (int)round(x); out->y = (int)round(y);`. |
| `src/eigenscript.c:2679` | `eigs_geom_shape` | `double` | `int` | **round-after-clamp** — `src/eigenscript.c:2676-2678`: `x`, `y`, `x2`, and `y2` are clamped to the C-int-checked drawable before these conversions; conversion is `out->x = (int)round(x); out->y = (int)round(y);`. |
| `src/eigenscript.c:2679` | `eigs_geom_shape` | `double` | `int` | **round-after-clamp** — `src/eigenscript.c:2676-2678`: `x`, `y`, `x2`, and `y2` are clamped to the C-int-checked drawable before these conversions; conversion is `out->x = (int)round(x); out->y = (int)round(y);`. |
| `src/eigenscript.c:2680` | `eigs_geom_shape` | `double` | `int` | **round-after-clamp** — `src/eigenscript.c:2676-2678`: `x2` is clamped to the C-int-checked drawable before this conversion; conversion is `out->w = (int)round(x2) - out->x;`. |
| `src/eigenscript.c:2681` | `eigs_geom_shape` | `double` | `int` | **round-after-clamp** — `src/eigenscript.c:2676-2678`: `y2` is clamped to the C-int-checked drawable before this conversion; conversion is `out->h = (int)round(y2) - out->y;`. |
| `src/eigenscript.c:2701` | `eigs_bounded_arg` | `double` | `int` | **round-after-clamp-and-range-test** — `src/eigenscript.c:2694-2699`: `x` is clamped, rounded half away from zero, and then checked against C-int bounds before this conversion; conversion is `*out = (int)x;`. |
| `src/eigenscript.c:4172` | `eigs_num_text` | `double` | `int64_t` | **exact-or-format-fallback** — `src/eigenscript.c:4172`: the conversion is in a predicate requiring an integral value in the stated safe range; failure selects general float formatting; conversion is `if (fabs(n) < 1e16 && n == (int64_t)n) {`. |
| `src/eigenscript.c:4173` | `eigs_num_text` | `double` | `int64_t` | **exact-or-format-fallback** — `src/eigenscript.c:4172-4173`: the preceding predicate establishes integrality and range; failure selects general float formatting; conversion is `snprintf(buf, nbuf, "%lld.0", (long long)(int64_t)n);`. |
| `src/eigenscript.h:317` | `eigs_cmp_int_float` | `double` | `int64_t` | **truncate-after-range-test** — `src/eigenscript.h:316-317`: the preceding comparisons establish that `fl` lies strictly inside the `int64_t` range before truncation. |
| `src/eigenscript.h:1907` | `num_to_i64_exact` | `double` | `int64_t` | **exact-or-false** — `src/eigenscript.h:1906-1908`: this is the helper’s own conversion; the range test precedes it and the following equality test rejects fractional inputs. |
| `src/embed_concurrent.c:845` | `test_replay_take_serialized` | `double` | `int` | **?** — `src/embed_concurrent.c:845`: the surrounding code does not establish a unique failure or rounding contract; conversion is `int k = (int)a.v[i];`. |
| `src/embed_concurrent.c:850` | `test_replay_take_serialized` | `double` | `int` | **?** — `src/embed_concurrent.c:850`: the surrounding code does not establish a unique failure or rounding contract; conversion is `int k = (int)b.v[i];`. |
| `src/embed_concurrent.c:1268` | `test_sink_only_buffer_bounded` | `double` | `int` | **?** — `src/embed_concurrent.c:1268`: the surrounding code does not establish a unique failure or rounding contract; conversion is `int ran = v && (int)eigs_value_as_num(v) == SOB_ITERS;`. |
| `src/embed_smoke.c:502` | `test_worker_exit_lifecycle` | `double` | `int` | **?** — `src/embed_smoke.c:502`: the surrounding code does not establish a unique failure or rounding contract; conversion is `f.handle_id = (int)eigs_slot_float(dict_get_slot(handle, "_handle_id", &found_id), "embed_smoke");`. |
| `src/embed_smoke.c:503` | `test_worker_exit_lifecycle` | `double` | `uint32_t` | **?** — `src/embed_smoke.c:503`: the surrounding code does not establish a unique failure or rounding contract; conversion is `f.handle_gen = (uint32_t)eigs_slot_float(dict_get_slot(handle, "_handle_gen", &found_gen), "embed_smoke");`. |
| `src/ext_gfx.c:1179` | `builtin_gfx_text` | `double` | `int` | **truncate-after-own-test** — `src/ext_gfx.c:1176`: the range/integrality guard at `src/ext_gfx.c:1176` precedes this conversion; conversion is `void *font = ttf_font_for_scale((int)scale);`. |
| `src/ext_gfx.c:1195` | `builtin_gfx_text` | `long double` | `int` | **?** — `src/ext_gfx.c:1195`: the subtraction is rounded, but this line does not establish a C-int bound; conversion is `SDL_Rect src = {(int)((long double)shape.x-roundl(x)),`. |
| `src/ext_gfx.c:1196` | `builtin_gfx_text` | `long double` | `int` | **?** — `src/ext_gfx.c:1196`: the subtraction is rounded, but this line does not establish a C-int bound; conversion is `(int)((long double)shape.y-roundl(y)), shape.w, shape.h};`. |
| `src/ext_gfx.c:1360` | `audio_mix_callback` | `double` | `int32_t` | **?** — `src/ext_gfx.c:1360`: this conversion occurs before the integer clamp, with no cited floating range bound; conversion is `+ (int32_t)((double)ch->samples[ch->pos++] * ch->volume);`. |
| `src/ext_gfx.c:1497` | `builtin_audio_open` | `double` | `int` | **truncate-after-own-test** — `src/ext_gfx.c:1492`: the range/integrality guard at `src/ext_gfx.c:1492` precedes this conversion; conversion is `if (freq > AUDIO_MAX_DEVICE_RATE) {`. |
| `src/ext_gfx.c:1500` | `builtin_audio_open` | `double` | `int` | **truncate-after-own-test** — `src/ext_gfx.c:1492`: the range/integrality guard at `src/ext_gfx.c:1492` precedes this conversion; conversion is `AUDIO_MAX_DEVICE_RATE);`. |
| `src/ext_gfx.c:2639` | `builtin_gfx_fb` | `long double` | `int` | **round-after-area-bounds-test** — `src/ext_gfx.c:2625-2630`: the rounded rectangle is required to lie within the C-int `area`, and its dimensions are checked against `INT_MAX`, before this conversion; conversion is `SDL_Rect dst = {(int)rx, (int)ry, (int)rw, (int)rh};`. |
| `src/ext_gfx.c:2639` | `builtin_gfx_fb` | `long double` | `int` | **round-after-area-bounds-test** — `src/ext_gfx.c:2625-2630`: the rounded rectangle is required to lie within the C-int `area`, and its dimensions are checked against `INT_MAX`, before this conversion; conversion is `SDL_Rect dst = {(int)rx, (int)ry, (int)rw, (int)rh};`. |
| `src/ext_gfx.c:2639` | `builtin_gfx_fb` | `long double` | `int` | **round-after-area-bounds-test** — `src/ext_gfx.c:2625-2630`: the rounded rectangle is required to lie within the C-int `area`, and its dimensions are checked against `INT_MAX`, before this conversion; conversion is `SDL_Rect dst = {(int)rx, (int)ry, (int)rw, (int)rh};`. |
| `src/ext_gfx.c:2639` | `builtin_gfx_fb` | `long double` | `int` | **round-after-area-bounds-test** — `src/ext_gfx.c:2625-2630`: the rounded rectangle is required to lie within the C-int `area`, and its dimensions are checked against `INT_MAX`, before this conversion; conversion is `SDL_Rect dst = {(int)rx, (int)ry, (int)rw, (int)rh};`. |
| `src/ext_gfx.c:2654` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** — `src/ext_gfx.c:2649`: `sy` is required to lie in the source height before this conversion; conversion is `Uint32 pixel = pixels[(int64_t)sy*wi+(int64_t)sx];`. |
| `src/ext_gfx.c:2654` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** — `src/ext_gfx.c:2653`: `sx` is required to lie in the source width before this conversion; conversion is `Uint32 pixel = pixels[(int64_t)sy*wi+(int64_t)sx];`. |
| `src/ext_gfx.c:2658` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** — `src/ext_gfx.c:2649`: `sy` is required to lie in the source height before this conversion; conversion is `if (next < 0 &#124;&#124; next >= wi &#124;&#124; pixels[(int64_t)sy*wi+(int64_t)next] != pixel) break;`. |
| `src/ext_gfx.c:2658` | `builtin_gfx_fb` | `long double` | `int64_t` | **truncate-after-own-test** — `src/ext_gfx.c:2657-2658`: `next` is required to lie in the source width before this conversion; conversion is `if (next < 0 &#124;&#124; next >= wi &#124;&#124; pixels[(int64_t)sy*wi+(int64_t)next] != pixel) break;`. |
| `src/ext_http.c:1328` | `fetch_request_dict` | `double` | `long` | **ceil-after-range-test** — `src/ext_http.c:1326-1328`: `seconds` is range-checked and deliberately rounded upward to milliseconds before conversion; conversion is `r->timeout_ms = (long)ceil(seconds * 1000.0);`. |
| `src/ext_http.c:2794` | `door_linger` | `double` | `int` | **?** — `src/ext_http.c:2792-2794`: positivity is checked, but these lines do not establish a C-int upper bound for `left * 1000`; conversion is `int r = poll(&pfd, 1, (int)(left * 1000) + 1);`. |
| `src/ext_http.c:2874` | `door_read` | `double` | `int` | **?** — `src/ext_http.c:2869-2874`: expiration is checked, but these lines do not establish a C-int upper bound for `wait * 1000`; conversion is `int r = poll(&pfd, 1, (int)(wait * 1000) + 1);`. |
| `src/vm.c:1287` | `vm_iter_index` | `double` | `int` | **truncate-after-range-test** — `src/vm.c:1286-1287`: the preceding test establishes C-int range; fractional values are deliberately truncated; conversion is `*out = (int)f;`. |

## Rule summary

| Rule | Sites |
|---|---:|
| `?` | 12 |
| `ceil-after-range-test` | 1 |
| `exact-or-false` | 1 |
| `exact-or-format-fallback` | 2 |
| `exact-or-raise` | 1 |
| `round-after-area-bounds-test` | 4 |
| `round-after-bounds-test` | 2 |
| `round-after-clamp` | 4 |
| `round-after-clamp-and-range-test` | 1 |
| `round-and-clamp` | 4 |
| `truncate-after-own-test` | 10 |
| `truncate-after-range-test` | 2 |

Total: **44** sites in **40** translation units. The count is asserted by the tool rather than maintained independently.
