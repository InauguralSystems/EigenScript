# EigenScript Standard Library

The standard library lives in `lib/`. Libraries are pure EigenScript — no C
extensions required. This file documents **every module and its public
functions**. Its module tables are the gate: `tools/stdlib_index_check.sh`
(suite section [98]) requires a heading here, a [module disposition](../design/stdlib-dispositions.md) and a core rationale for new builtins.

> **Builtins vs. library.** File I/O, subprocess, tensor math, JSON
> encode/decode, regex, channels/tasks, and the six interrogatives are
> **built into the binary** — see **[BUILTINS.md](BUILTINS.md)**. This file
> covers the pure-EigenScript `lib/` layer you `import`/`load_file`. If you
> can't find something here, it is almost certainly a builtin: check
> BUILTINS.md.

## Finding Things — "I need to..." → module

Check this table **before hand-rolling.** The library is broad; the failure
mode is re-inventing what already ships (see "Before you hand-roll" below).

| I need to... | Use | Where |
|---|---|---|
| average / median / stddev / quantiles / correlation | `stats.stats_mean`, `stats.median`, `stats.std_dev`, `stats.quantile`, `stats.correlation`, `stats.describe` | `lib/stats.eigs` |
| tables, CSV, group-by, join, select/where | `data.df_from_csv`, `df_where`, `df_group_by`, `df_join`, `df_select` | `lib/data.eigs` |
| probability distributions, combinatorics, Bayes | `probability.normal_pdf`, `binomial_pmf`, `combinations`, `bayes` | `lib/probability.eigs` |
| matrices / vectors / solve Ax=b / eigenvalues | `linalg.mat_mul`, `mat_inverse`, `solve_linear`, `charpoly`, `eigenvalues` | `lib/linalg.eigs` |
| complex arithmetic, polar form, polynomial roots | `complex.mul`, `complex.div`, `complex.to_polar`, `complex.poly_roots` | `lib/complex.eigs` |
| element-wise / GPU-style tensor math (matmul, softmax) | `matmul`, `softmax`, `add`, `mean` (**builtins**) | BUILTINS.md → Tensor Math |
| derivatives / integrals / root-finding / ODEs | `calculus.derivative`, `integrate_simpson`, `newton_raphson`, `rk4_method` | `lib/calculus.eigs` |
| minimize a function (gradient descent, annealing, GA) | `optimize.gradient_descent`, `simulated_annealing`, `genetic_optimize` | `lib/optimize.eigs` |
| iterative linear solvers / power iteration | `numerics.jacobi_solve`, `gauss_seidel_solve`, `power_iteration` | `lib/numerics.eigs` |
| sort / dedup / sort-by-key / argsort | `sort.sort_asc`, `unique`, `sorted_indices`; `sort_by` (**builtin**) | `lib/sort.eigs`; BUILTINS.md |
| set operations (union, intersect, membership) | `set.set_from`, `union`, `intersect`, `set_has` | `lib/set.eigs` |
| map / filter / reduce / zip / group_by / frequencies | `list.map`, `filter`, `reduce`, `group_by`, `frequencies` | `lib/list.eigs` |
| function composition / pipelines / retry | `functional.chain`, `compose`, `complement`, `wait_until` | `lib/functional.eigs` |
| key/value structure (assoc list) | `map.map_new`, `map_get`, `map_set` | `lib/map.eigs` |
| queue / stack / priority queue | `queue.enqueue`, `push`, `pq_push` | `lib/queue.eigs` |
| finite state machine | `state.sm_new`, `sm_add_transition`, `sm_send` | `lib/state.eigs` |
| parse a number / hex / codepoint | `num`, `hex`, `ord`, `chr`, `utf8_encode` (**builtins** / `lib/utf8.eigs`) | BUILTINS.md, `lib/utf8.eigs` |
| pad / format numbers / aligned tables / progress bars | `format.fmt_num`, `fmt_padded`, `fmt_table`, `fmt_bar`, `hexdump` | `lib/format.eigs` |
| join / repeat / capitalize / replace-all strings | `string.string_join`, `repeat`, `capitalize`, `replace_all` | `lib/string.eigs` |
| build a big string efficiently | `text_builder_new`, `text_builder_append` (**builtins**) | `lib/text_builder.eigs` |
| Unicode codepoints over byte strings | `utf8.utf8_len`, `utf8_at`, `utf8_encode` | `lib/utf8.eigs` |
| checksums (CRC-32, Adler-32) | `checksum.crc32`, `adler32`, `sum8` | `lib/checksum.eigs` |
| packed BCD (RTC / DAA) | `bcd.from_bcd`, `to_bcd` | `lib/bcd.eigs` |
| dates / durations / civil-calendar math | `datetime.now`, `elapsed`, `days_from_civil` | `lib/datetime.eigs` |
| read/write files, CSV, lines | `io.read_lines`, `read_csv`, `write_csv`, `slurp` | `lib/io.eigs` |
| load .env / INI config | `config.load_env_file`, `load_ini`, `config_get` | `lib/config.eigs` |
| parse CLI args / flags / options | `args.parse_args`, `get_flag`, `get_opt` | `lib/args.eigs` |
| structured logging with levels | `log.log_info`, `log_warn`, `log_level` | `lib/log.eigs` |
| validate input (email, number, range) | `validate.is_email`, `is_number`, `in_range` | `lib/validate.eigs` |
| render a <!-- {% raw %} -->`{{template}}`<!-- {% endraw %} --> string | `template.render`, `render_file`, `template_fill` | `lib/template.eigs` |
| manipulate JSON (get path, merge, pretty) | `json.json_get_path`, `json_merge`, `json_pretty` | `lib/json.eigs` |
| an embedded document store / DB | `store.open`, `put`, `find`, `upsert` | `lib/store.eigs` |
| a lock across cooperative tasks | `sync.lock_new`, `with_lock` | `lib/sync.eigs` |
| parallel threads (future, worker pool, parallel_map) | `concurrent.future`, `parallel_map`, `worker_pool` | `lib/concurrent.eigs` |
| supervise & restart wedged/crashed workers | `supervise.supervisor_new`, `supervise`, `supervise_run` | `lib/supervise.eigs` |
| read observer state programmatically | `observer.entropy_of`, `is_converged`, `snapshot` | `lib/observer.eigs` |
| observe a dynamic collection by index | `observer_slots.feed`, `verdict` | `lib/observer_slots.eigs` |
| assert convergence/stability contracts | `contract.expect_converging`, `invariant_stable`, `require` | `lib/contract.eigs` |
| runtime invariant descent/preservation | `invariant.make_invariant`, `run_descent` | `lib/invariant.eigs` |
| write tests with pass/fail tally | `test.assert_eq`, `test_summary`; `harness.start`/`check`/`finish` | `lib/test.eigs`, `lib/harness.eigs` |
| neural-net helpers (init, loss, accuracy) | `tensor.xavier_init`, `linear`, `mse_loss`, `cross_entropy_loss` | `lib/tensor.eigs` |
| gradients / backprop (reverse-mode autograd on a tape) | `autograd.ag_tape`, `ag_leaf`, `ag_matmul`, `ag_softmax_ce`, `ag_backward`, `ag_grad` | `lib/autograd.eigs` |
| fixed-size integer vectors (buffer-backed) | `int_vector.int_vector_new`, `int_vector_from_list` | `lib/int_vector.eigs` |
| a GUI (windows, widgets, charts) | `ui.panel`, `ui.button`, `ui.app_loop` + `ui_w_*` families | `lib/ui*.eigs` |
| synthesize / play audio | `audio.play_note`, `note_freq`, `play_chord` | `lib/audio.eigs` |
| encode or decode Base64 | `base64.b64encode`, `b64decode`, `urlsafe_b64encode`, `urlsafe_b64decode` | `lib/base64.eigs` |
| escape a URL component or read and write form data | `url.quote`, `unquote`, `quote_plus`, `unquote_plus`, `urlencode`, `parse_query` | `lib/url.eigs` |
| HTTP server helpers | `http.route_get`, `start_server` | `lib/http.eigs` |
| physics / chemistry / biology / engineering / earth-science formulae | STEM shelf | `lib/physics.eigs` etc. |
| 2D/3D geometry (triangles, polygons, hull) | `geometry.triangle_area`, `convex_hull`, `point_in_polygon` | `lib/geometry.eigs` |
| run/record a lab experiment with observer feedback | `lab.new_experiment`, `record`, `find_outliers` | `lib/lab.eigs` |
| interpret EigenScript from EigenScript | `eigen.eigen_run`, `eigen_tokenize` | `lib/eigen.eigs` |
| the package manager runtime | `pkg.*` (via `eigenscript --pkg`) | `lib/pkg.eigs` |

### Before you hand-roll

These have each been re-invented in a consumer project (or nearly so).
They already ship — reach for them first:

| You were about to write... | It already exists as |
|---|---|
| `_pr_median` / your own mean | `stats.median`, `stats.stats_mean` (`lib/stats.eigs`) |
| `hex4` / `pad2` (fixed-width hex) | `hex of [n, nibbles]` (**builtin** — zero-padded, never truncates) |
| a byte-to-int / char-code helper | `ord` (read), `chr` / `str_from_bytes` (write) — **builtins** |
| `_log10` / a log-base helper | Use the `log2` or `log10` builtin. Both are also available through `import math`. |
| a clamp / lerp | `math.clamp of [v, lo, hi]`, `math.lerp of [a, b, t]` (`lib/math.eigs`) |
| a CSV reader/writer | `io.read_csv` / `write_csv`, or `data.df_from_csv` for typed columns |
| a "wait until ready" poll loop | `functional.wait_until of [pred, tries, sleep_fn]` |
| a group-by / frequency count | `list.group_by`, `list.frequencies` |
| an aligned text table | `format.fmt_table of [headers, rows]` |
| a CRC / checksum | `checksum.crc32`, `checksum.adler32` |

## Loading Libraries

```eigenscript fragment
load_file of "lib/math.eigs"
load_file of "lib/list.eigs"
```

`load_file` and `import` share this path resolution order:

1. Absolute paths are used as-is.
2. Relative to the **containing file's directory**, including nested loaded
   files and functions called later. Symlinks and `..` are canonicalized.
3. Walk upward for `eigs_modules/<name>/<name>.eigs` (bare module names),
   stopping after checking the nearest directory containing `eigs.json`.
4. Relative to that **project root**, if there is one: the nearest ancestor
   (including the containing directory) with an `eigs.json`.
5. `<exe>/../<path>`, then `<exe>/../lib/eigenscript/<path>`, then the latter
   with a leading `lib/` stripped; `<exe>` means the executable's directory.
6. `$HOME/.local/lib/eigenscript/<path>`, then with leading `lib/` stripped.

There is no process cwd lookup and no containing-file-parent fallback. The
REPL (including piped input) and the embed API without a file path use their
working directory as the containing directory. Add an `eigs.json` at the root of a
project whose subdirectory files use root-relative paths. Failure raises an
`io` error listing the containing directory, project root (or its absence),
and stdlib roots tried. Import tries `name.eigs` before `lib/name.eigs` and
warns when a project file shadows a stdlib module.

This means `load_file of "lib/math.eigs"` works whether you run the
script from the project root, from an external project while using a source
tree binary, or from an installed binary.

## Calling Convention

EigenScript functions take one argument, `n`. Libraries follow two patterns:

**Single argument** — `n` is the value directly:
```eigenscript fragment
import list
abs of -5                  # n is -5
list.reverse of [1, 2, 3]  # n is the list [1, 2, 3]
```

**Multiple arguments** — pass a list, unpack `n[0]`, `n[1]`:
```eigenscript fragment items=[1,2,3] double_fn='(v) => v * 2'
import math
import list
math.clamp of [15, 0, 10]       # n[0]=15, n[1]=0, n[2]=10
list.map of [items, double_fn]  # n[0]=items, n[1]=double_fn
```

Check the signature above the definition to see whether the function takes
one value or several, as in `clamp of [val, lo, hi]`.

## Module Index

### lib/math.eigs — Numeric Utilities

<!-- api:begin math -->

| Name | Signature | Description |
|------|-----------|-------------|
| `argmax` | `argmax of items` | Index of the largest element (first on ties, -1 if empty) |
| `argmin` | `argmin of items` | Index of the smallest element (first on ties, -1 if empty) |
| `clamp` | `clamp of [val, lo, hi]` | Restrict to range |
| `gcd` | `gcd of [a, b]` | Greatest common divisor |
| `lcm` | `lcm of [a, b]` | Least common multiple |
| `lerp` | `lerp of [a, b, t]` | Linear interpolation |
| `math_abs` | `math_abs of x` | Absolute value |
| `math_dot` | `math_dot of [a, b]` | Dot product |
| `max_val` | `max_val of items` | Maximum element |
| `min_val` | `min_val of items` | Minimum element |
| `sign` | `sign of x` | Returns -1, 0, or 1 |

**`argmax`** · `items` → index or -1

```eigenscript fragment
import math
xs is [-1, 2]
print of math.argmax of xs
```

**`argmin`** · `items` → index or -1

```eigenscript fragment
import math
xs is [-1, 2]
print of math.argmin of xs
```

**`clamp`** · `[val, lo, hi]` → bounded value

```eigenscript fragment
import math
print of math.clamp of [7, 1, 5]
```

**`gcd`** · `[a, b]` → greatest common divisor

```eigenscript fragment
import math
print of math.gcd of [12, 8]
```

**`lcm`** · `[a, b]` → least common multiple

```eigenscript fragment
import math
print of math.lcm of [12, 8]
```

**`lerp`** · `[a, b, t]` → interpolated value

```eigenscript fragment
import math
print of math.lerp of [2, 4, 0.5]
```

**`math_abs`** · `x` → magnitude

```eigenscript fragment
import math
print of math.math_abs of -3
```

**`math_dot`** · `[a, b]` → dot product

```eigenscript fragment
import math
xs is [-1, 2]
print of math.math_dot of [xs, [3, 4]]
```

**`max_val`** · `items` → maximum or zero

```eigenscript fragment
import math
xs is [-1, 2]
print of math.max_val of xs
```

**`min_val`** · `items` → minimum or zero

```eigenscript fragment
import math
xs is [-1, 2]
print of math.min_val of xs
```

**`sign`** · `x` → -1, 0 or 1

```eigenscript fragment
import math
print of math.sign of -3
```

<!-- api:end -->

| Builtin | Signature | Description |
|---------|-----------|-------------|
| `log2` | `log2 of value` | Base-2 logarithm; exact powers of two return their integer exponent exactly; element-wise over lists and buffers (zero gives `-inf` and negative input gives NaN by default; `EIGS_STRICT=1` traps, like `log`) |
| `log10` | `log10 of value` | Base-10 logarithm; exact powers of ten return their integer exponent exactly; element-wise over lists and buffers (zero gives `-inf` and negative input gives NaN by default; `EIGS_STRICT=1` traps, like `log`) |

### lib/list.eigs — Functional List Operations

<!-- api:begin list -->

| Name | Signature | Description |
|------|-----------|-------------|
| `all` | `all of [items, fn]` | `true` if fn is truthy for every element, else `false` (empty: `true`) |
| `any` | `any of [items, fn]` | `true` if fn is truthy for some element, else `false` (empty: `false`) |
| `count_of` | `count_of of [items, val]` | Count occurrences of a value (`==` equality) |
| `deep_flatten` | `deep_flatten of items` | Fully flatten nested lists (recursive) |
| `drop` | `drop of [items, n]` | All but the first n elements |
| `filter` | `filter of [items, fn]` | Keep elements where fn is truthy |
| `find_index` | `find_index of [items, fn]` | Index of first element where fn is truthy, or -1 |
| `flatten` | `flatten of items` | Flatten one level of nesting |
| `frequencies` | `frequencies of items` | Distribution of values as a dict (stringified keys) |
| `group_by` | `group_by of [items, key_fn]` | Bucket elements into a dict by stringified key |
| `map` | `map of [items, fn]` | Apply fn to each element |
| `partition` | `partition of [items, fn]` | Split into `[passing, failing]` in one pass |
| `reduce` | `reduce of [items, fn, acc]` | Fold left with initial value |
| `reverse` | `reverse of items` | Reverse a list |
| `take` | `take of [items, n]` | First n elements (clamps to length) |
| `zip` | `zip of [list_a, list_b]` | Pair elements from two lists |

**`all`** · `[items, fn]` → boolean

```eigenscript fragment
import list
xs is [-1, 2]
define positive(x) as:
    return x > 0
print of list.all of [xs, positive]
```

**`any`** · `[items, fn]` → boolean

```eigenscript fragment
import list
xs is [-1, 2]
define positive(x) as:
    return x > 0
print of list.any of [xs, positive]
```

**`count_of`** · `[items, val]` → count

```eigenscript fragment
import list
xs is [-1, 2]
print of list.count_of of [xs, 2]
```

**`deep_flatten`** · `items` → list

```eigenscript fragment
import list
nested is [[1], [2]]
print of list.deep_flatten of nested
```

**`drop`** · `[items, n]` → suffix

```eigenscript fragment
import list
xs is [-1, 2]
print of list.drop of [xs, 1]
```

**`filter`** · `[items, fn]` → matching items

```eigenscript fragment
import list
xs is [-1, 2]
define positive(x) as:
    return x > 0
print of list.filter of [xs, positive]
```

**`find_index`** · `[items, fn]` → index or -1

```eigenscript fragment
import list
xs is [-1, 2]
define positive(x) as:
    return x > 0
print of list.find_index of [xs, positive]
```

**`flatten`** · `items` → list

```eigenscript fragment
import list
nested is [[1], [2]]
print of list.flatten of nested
```

**`frequencies`** · `items` → counts by value

```eigenscript fragment
import list
xs is [-1, 2]
print of list.frequencies of xs
```

**`group_by`** · `[items, key_fn]` → groups

```eigenscript fragment
import list
xs is [-1, 2]
print of list.group_by of [xs, abs]
```

**`map`** · `[items, fn]` → mapped list

```eigenscript fragment
import list
xs is [-1, 2]
print of list.map of [xs, abs]
```

**`partition`** · `[items, fn]` → matching and remaining items

```eigenscript fragment
import list
xs is [-1, 2]
define positive(x) as:
    return x > 0
print of list.partition of [xs, positive]
```

**`reduce`** · `[items, fn, acc]` → accumulator

```eigenscript fragment
import list
xs is [-1, 2]
define plus(x, y) as:
    return x + y
print of list.reduce of [xs, plus, 0]
```

**`reverse`** · `items` → reversed list

```eigenscript fragment
import list
xs is [-1, 2]
print of list.reverse of xs
```

**`take`** · `[items, n]` → prefix

```eigenscript fragment
import list
xs is [-1, 2]
print of list.take of [xs, 1]
```

**`zip`** · `[list_a, list_b]` → list of [a, b] pairs

```eigenscript fragment
import list
xs is [-1, 2]
print of list.zip of [xs, [3, 4]]
```

<!-- api:end -->

Higher-order functions take EigenScript functions as arguments:

```eigenscript
load_file of "lib/list.eigs"

define double as:
    return n * 2

define is_even as:
    return (n % 2) == 0

define add_fn as:
    return n[0] + n[1]

doubled is map of [[1,2,3], double]
evens is filter of [[1,2,3,4], is_even]
total is reduce of [[1,2,3], add_fn, 0]
print of doubled
print of evens
print of total
```
```output
[2, 4, 6]
[2, 4]
6
```

### lib/string.eigs — String Utilities

<!-- api:begin string -->

| Name | Signature | Description |
|------|-----------|-------------|
| `capitalize` | `capitalize of s` | Uppercase the first character, leave the rest |
| `pad_left` | `pad_left of [s, width, ch]` | Left-pad to width by repeating the pad string and truncating it on the right to fit exactly. Fractional widths are floored; widths above the maximum string length raise. An empty pad string returns the input unchanged |
| `pad_right` | `pad_right of [s, width, ch]` | Right-pad to width by repeating the pad string and truncating it on the right to fit exactly. Fractional widths are floored; widths above the maximum string length raise. An empty pad string returns the input unchanged |
| `repeat` | `repeat of [s, count]` | Repeat string n times |
| `replace_all` | `replace_all of [s, find, repl]` | Replace every occurrence of `find` |
| `string_join` | `string_join of [items, sep]` | Join elements with separator |

**`capitalize`** · `s` → capitalized string

```eigenscript fragment
import string
print of string.capitalize of "hello"
```

**`pad_left`** · `[s, width, ch]` → padded string

```eigenscript fragment
import string
print of string.pad_left of ["7", 3, "0"]
```

**`pad_right`** · `[s, width, ch]` → padded string

```eigenscript fragment
import string
print of string.pad_right of ["7", 3, "."]
```

**`repeat`** · `[s, count]` → repeated string

```eigenscript fragment
import string
print of string.repeat of ["ha", 2]
```

**`replace_all`** · `[s, find, repl]` → updated string

```eigenscript fragment
import string
print of string.replace_all of ["abba", "b", "c"]
```

**`string_join`** · `[items, sep]` → joined string

```eigenscript fragment
import string
print of string.string_join of [["a", "b"], ","]
```

<!-- api:end -->

### lib/text_builder.eigs — Buffered Text Assembly

`text_builder_*` functions are root-backed builtins exposed through this
load-compatible stdlib module. Builders use a native growable text buffer while
keeping the original stdlib API.

| Function | Signature | Description |
|----------|-----------|-------------|
| `text_builder_new` | `text_builder_new of null` | Create a native mutable text builder |
| `text_builder_append` | `text_builder_append of [builder, value]` | Append one value as text |
| `text_builder_append_line` | `text_builder_append_line of [builder, value]` | Append one value and a newline |
| `text_builder_to_string` | `text_builder_to_string of builder` | Render buffered text |

### lib/int_vector.eigs - Fixed-Size Integer Vectors

`int_vector` functions return EigenScript buffers, so vectors support direct
indexing (`vec[i]`), indexed assignment (`vec[i] is value`), `len`, and
iteration.

<!-- api:begin int_vector -->

| Name | Signature | Description |
|------|-----------|-------------|
| `int_vector_clone` | `int_vector_clone of vec` | Copy a vector into a new buffer |
| `int_vector_copy` | `int_vector_copy of [src, src_off, dst, dst_off, count]` | Copy a range between vectors |
| `int_vector_fill` | `int_vector_fill of [vec, value]` | Overwrite every slot with one value |
| `int_vector_filled` | `int_vector_filled of [count, value]` | Create an integer vector filled with one value |
| `int_vector_from_list` | `int_vector_from_list of values` | Convert a numeric list to an integer vector |
| `int_vector_get` | `int_vector_get of [vec, index]` | Explicit indexed read |
| `int_vector_len` | `int_vector_len of vec` | Return vector length |
| `int_vector_new` | `int_vector_new of count` | Create a zero-filled integer vector |
| `int_vector_set` | `int_vector_set of [vec, index, value]` | Explicit indexed write |
| `int_vector_to_list` | `int_vector_to_list of vec` | Convert an integer vector to a list |

**`int_vector_clone`** · `vec` → new vector

```eigenscript fragment
import int_vector
v is int_vector.int_vector_new of 2
print of int_vector.int_vector_clone of v
```

**`int_vector_copy`** · `[src, src_off, dst, dst_off, count]` → destination vector

```eigenscript fragment
import int_vector
v is int_vector.int_vector_new of 2
dst is int_vector.int_vector_new of 2
print of int_vector.int_vector_copy of [v, 0, dst, 0, 2]
```

**`int_vector_fill`** · `[vec, value]` → updated vector

```eigenscript fragment
import int_vector
v is int_vector.int_vector_new of 2
print of int_vector.int_vector_fill of [v, 7]
```

**`int_vector_filled`** · `[count, value]` → filled vector

```eigenscript fragment
import int_vector
print of int_vector.int_vector_filled of [3, 9]
```

**`int_vector_from_list`** · `values` → vector

```eigenscript fragment
import int_vector
xs is [-1, 2]
print of int_vector.int_vector_from_list of xs
```

**`int_vector_get`** · `[vec, index]` → integer

```eigenscript fragment
import int_vector
v is int_vector.int_vector_new of 2
print of int_vector.int_vector_get of [v, 0]
```

**`int_vector_len`** · `vec` → length

```eigenscript fragment
import int_vector
v is int_vector.int_vector_new of 2
print of int_vector.int_vector_len of v
```

**`int_vector_new`** · `count` → zeroed vector

```eigenscript fragment
import int_vector
print of int_vector.int_vector_new of 3
```

**`int_vector_set`** · `[vec, index, value]` → updated vector

```eigenscript fragment
import int_vector
v is int_vector.int_vector_new of 2
print of int_vector.int_vector_set of [v, 0, 7]
```

**`int_vector_to_list`** · `vec` → list

```eigenscript fragment
import int_vector
v is int_vector.int_vector_new of 2
print of int_vector.int_vector_to_list of v
```

<!-- api:end -->

### lib/sanitize.eigs — Text Validation

| Function | Signature | Description |
|----------|-----------|-------------|
| `sanitize_text` | `sanitize_text of string` | Trim whitespace |
| `is_garble` | `is_garble of string` | `true` if text looks like nonsense |
| `clean_response` | `clean_response of string` | Trim at "User:" marker |
| `check_openai` | `check_openai of null` | `true` if OpenAI API key available |

### lib/auth.eigs — Token Authentication

| Function | Signature | Description |
|----------|-----------|-------------|
| `auth_login` | `auth_login of password` | Verify password, set session token |
| `auth_check` | `auth_check of null` | Read the bearer token from the request's one `Authorization` field; return JSON with `status: "ok"`, or `status: "error"` and an error message |
| `auth_logout` | `auth_logout of null` | Clear session |
| `auth_get_token` | `auth_get_token of null` | Return current token |
| `require_auth` | `require_auth of null` | Check the bearer token from the request's one `Authorization` field |

The token is read from the request's one `Authorization` field with
`http_request_header of "authorization"`, never from the request's text. The
field's value must be `Bearer` in any case, one or more spaces, then the token.
No `Authorization` field, two of them, or another scheme is refused with the
same answer as a missing token (#2374).

Requires: `env_get`, `random_hex`, `http_request_header` builtins.

### lib/observer.eigs — Observer Utilities

| Function | Signature | Description |
|----------|-----------|-------------|
| `entropy_of` | `entropy_of of value` | Routed `where` (numeric value; non-numeric entropy), retaining the compatibility name |
| `delta_of` | `delta_of of value` | Routed last displacement / dH; numeric null before a step |
| `prev_delta_of` | `prev_delta_of of value` | Previous routed displacement / dH; numeric null before a previous step |
| `is_converged` | `is_converged of value` | `true` if converged |
| `is_stable` | `is_stable of value` | `true` if stable or converged |
| `is_improving` | `is_improving of value` | `true` if the report label is improving |
| `is_diverging` | `is_diverging of value` | `true` if the report label is diverging |
| `is_oscillating` | `is_oscillating of value` | `true` if the report label is oscillating |
| `wait_until_converged` | `wait_until_converged of [val, fn, max]` | Run fn until convergence |
| `track_regimes` | `track_regimes of [val, fn, max]` | Log regime transitions |
| `threshold_alert` | `threshold_alert of [val, lo, hi]` | "below", "above", or "ok" |
| `snapshot` | `snapshot of value` | `[value, status, where, why, previous why]` |

These ordinary wrappers observe their own parameter bindings; passing a value
does not transfer the caller's history. Use `trajectory of x` and `classify`
to carry a history across a call. Numeric snapshots retain exact-step flags
and D2's running `best`/`since`, and refuse an explicit entropy-channel
classification. The compatibility names `entropy_of` and fields called
`entropy`/`dH` in older wrapper records refer to routed value/displacement
for numeric inputs, not a computed numeric entropy.

### lib/tensor.eigs — Tensor Convenience Wrappers

| Function | Signature | Description |
|----------|-----------|-------------|
| `xavier_init` | `xavier_init of [rows, cols]` | Xavier/Glorot initialization |
| `he_init` | `he_init of [rows, cols]` | He/Kaiming initialization |
| `ones` | `ones of [rows, cols]` | Tensor of ones |
| `linear` | `linear of [input, W, bias]` | Affine transform x@W + b |
| `mse_loss` | `mse_loss of [pred, target]` | Mean squared error |
| `cross_entropy_loss` | `cross_entropy_loss of [logits, idx]` | Cross-entropy loss |
| `accuracy` | `accuracy of [logits_list, labels]` | Classification accuracy |
| `normalize` | `normalize of tensor` | Zero-mean, unit-variance |
| `clip` | `clip of [tensor, lo, hi]` | Clamp elements |
| `l2_norm` | `l2_norm of tensor` | Euclidean norm |
| `scale` | `scale of [tensor, scalar]` | Scalar multiplication |

### lib/autograd.eigs — Reverse-Mode Autograd (tape)

| Function | Signature | Description |
|----------|-----------|-------------|
| `ag_tape` | `ag_tape of []` | New empty tape |
| `ag_leaf` | `ag_leaf of [t, buf]` | Parameter node — gradient tracked |
| `ag_const` | `ag_const of [t, buf]` | Data node — no gradient (inputs, targets) |
| `ag_value` / `ag_grad` | `ag_value of node`, `ag_grad of node` | The node's value; its gradient (`null` until `ag_backward` reaches it) |
| `ag_matmul` | `ag_matmul of [t, a, b]` | `matmul`; vjp `dA = dY·Bᵀ` (`matmul_bt`), `dB = Aᵀ·dY` (`matmul_at`) |
| `ag_add` / `ag_sub` | `ag_add of [t, a, b]` | Same shape, or a broadcast operand (see below); a broadcast operand's gradient sums over the broadcast axis |
| `ag_mul` | `ag_mul of [t, a, b]` | Elementwise product, same broadcast rule as `ag_add` |
| `ag_scale` | `ag_scale of [t, a, k]` | Multiply by a number; a tensor `k` throws (use `ag_mul` with a node) |
| `ag_relu` / `ag_leaky_relu` | `ag_relu of [t, a]` | Mask by pre-activation sign (0.01 on the negative side for leaky) |
| `ag_gelu` | `ag_gelu of [t, a]` | Elementwise GELU (standard tanh approximation) and analytic vjp |
| `ag_transpose` | `ag_transpose of [t, a]` | Transpose a 2-D node; vjp transposes the incoming gradient |
| `ag_causal_softmax` | `ag_causal_softmax of [t, a]` | Row-wise softmax over columns at or before the row index; masked entries and gradients are zero |
| `ag_layernorm` | `ag_layernorm of [t, a, eps]` | Normalize each row over its columns, with an analytic vjp |
| `ag_softmax` / `ag_log_softmax` | `ag_softmax of [t, a]` | Row-wise; vjp `p·(dY − Σ dY·p)` / `dY − p·Σ dY` |
| `ag_gather` | `ag_gather of [t, a, idx]` | `out[i] = a[i][idx[i]]` (1-D); vjp `scatter_add` |
| `ag_norm` / `ag_sum` / `ag_mean` | `ag_norm of [t, a]` | Reductions to a scalar node (value is a num) |
| `ag_softmax_ce` | `ag_softmax_ce of [t, logits, targets]` | Mean cross-entropy from logits and class indices; vjp `(p − onehot) / rows` |
| `ag_backward` | `ag_backward of [t, node]` | Seed `node` with 1 (a ones-buffer for a tensor node) and sweep the tape |
| `ag_sgd_step` | `ag_sgd_step of [node, lr]` | `value -= lr · grad`, in place on the caller's buffer; throws if the gradient's element count is not the parameter's |
| `ag_sgd_step_clipped` | `ag_sgd_step_clipped of [node, lr, clip]` | As above with each gradient element clipped to ±clip (the DQN rule) |

**Broadcasting.** `ag_add`, `ag_sub` and `ag_mul` inherit the elementwise
builtins' broadcast rules: `[rows × cols]` against `[cols]` with either
operand in either position, and a tensor against a scalar node (one whose
value came from `ag_sum` / `ag_mean` / `ag_norm` / `ag_softmax_ce`). A
broadcast operand contributed to every row of the result, so its gradient is
the **sum of the result's gradient over the broadcast axis** — every rule
does that reduction, so `ag_grad` always has its parameter's shape and
`ag_sgd_step` always steps the parameter it was handed. A shape combination
that is not one of the builtins' broadcast forms refuses: the forward pass
raises from the builtin, and both step functions throw rather than stepping a
parameter with a differently-shaped gradient.

```eigenscript
import autograd
x is buffer of [2, 3]
for i in range of 6:
    x[i] is i + 1
s is buffer of 3
s[0] is 2
s[1] is 3
s[2] is 4
t is autograd.ag_tape of []
sn is autograd.ag_leaf of [t, s]
y is autograd.ag_mul of [t, (autograd.ag_const of [t, x]), sn]
autograd.ag_backward of [t, (autograd.ag_sum of [t, y])]
g is autograd.ag_grad of sn
print of (len of g)
print of g[0]
print of g[1]
print of g[2]
```
```output
3
5.0
7.0
9.0
```

`x` is `[[1, 2, 3], [4, 5, 6]]` and `s` scales each column, so the gradient
of `sum(x * s)` with respect to `s` is the column sum of `x` — `[5, 7, 9]`,
three numbers for a three-element parameter, not the six of the unreduced
product.

```eigenscript
import autograd
x is buffer of [2, 2]
x[0] is 1
x[1] is 2
x[2] is 3
x[3] is 4
w is buffer of [2, 1]
w[0] is 1
w[1] is 0.5
t is autograd.ag_tape of []
wn is autograd.ag_leaf of [t, w]
y is autograd.ag_matmul of [t, (autograd.ag_const of [t, x]), wn]
loss is autograd.ag_sum of [t, (autograd.ag_relu of [t, y])]
autograd.ag_backward of [t, loss]
g is autograd.ag_grad of wn
print of (autograd.ag_value of loss)
print of g[0]
print of g[1]
autograd.ag_sgd_step of [wn, 0.1]
print of w[0]
```
```output
7.0
4.0
6.0
0.6
```

The gradient of `sum(relu(x·w))` with respect to `w` is the column sum of
`x` (both rows are active): `[4, 6]`; the step then moves `w[0]` from 1 to
`1 − 0.1·4 = 0.6` in the caller's buffer.

### lib/bcd.eigs — Packed BCD Codec

`from_bcd of 0x26` → 26, `to_bcd of 59` → 0x59, each hex nibble a
decimal digit. Invalid nibbles, negatives, and fractions raise (a torn
RTC register read must fail loudly, not decode to a plausible number).
Consumers: CMOS RTC registers, the Game Boy's DAA.

The packed value is a non-negative int64, so it holds up to 16 digits,
and a 16-digit value must start with a digit from 0 to 7: `to_bcd` takes
0 through 7999999999999999 and `from_bcd` takes 0 through
0x7999999999999999. Both use exact integer arithmetic and return ints;
a larger `to_bcd` input raises instead of overflowing or rounding. An
integral float input is accepted up to 2^53 − 1 (9007199254740991);
above that `from_bcd` raises, because such a float may already have
been rounded (#2238). Pass an int for wider packed values.

### lib/harness.eigs — Count-and-Continue Test Scaffolding

<!-- api:begin harness -->

| Name | Signature | Description |
|------|-----------|-------------|
| `check` | `check of [tag, got, want]` | Compare values and count a mismatch |
| `check_true` | `check_true of [tag, cond]` | Count a failed condition |
| `fail` | `fail of tag` | Record an unconditional failure |
| `finish` | `finish of null` | Report the final tally and stop on failure |
| `start` | `start of marker` | Reset counters and choose a completion marker |

**`check`** · `[tag, got, want]` → no result

```eigenscript fragment
import harness
harness.check of ["sum", 1 + 1, 2]
```

**`check_true`** · `[tag, cond]` → no result

```eigenscript fragment
import harness
harness.check_true of ["order", 1 < 2]
```

**`fail`** · `tag` → no result

```eigenscript fragment
import harness
define example() as:
    harness.fail of "missing"
```

**`finish`** · No arguments → check count on success

```eigenscript fragment
import harness
harness.finish of null
```

**`start`** · `marker` → no result

```eigenscript fragment
import harness
harness.start of "SMOKE"
```

<!-- api:end -->

`harness.start of "MARKER"` / `harness.check of [tag, got, want]` /
`harness.check_true` / `harness.finish of []` — every check prints and
COUNTS (one failure never hides the rest), finish prints
`MARKER_ALL_PASS` on success or throws with the tally. The twin-gate
pattern extracted from six hand-rolled EigenOS harnesses.

### lib/observer_slots.eigs — Observe a Dynamic Collection

`observer_slots.feed of [i, v]` / `is_stable of i` / `is_diverging of
i` / `verdict of i` (the full regime string) — eight NAMED scalar slots
behind index dispatch, because observer
trajectories key to named bindings and `stable of xs[i]` can never
accumulate one (#262). Feed forces fresh values; slot 9 throws
(silently-unobserved is the failure mode this prevents). Feed bounded
signatures when that is the quantity to track. Slots use the numeric value
channel. This wrapper retains its `v + 0.0` writes, so its trajectories are
floating and keep the documented floating-window limitations. Each slot
starts at `0.0`, and D2 keeps that baseline as its earlier best; feeding
positive values that fall toward zero does not reset that running best.

### lib/datetime.eigs — Dates, Times, Durations

Two halves. The **clock/timer** functions shell out to system `date` and are
host-profile only:

<!-- api:begin datetime -->

| Name | Signature | Description |
|------|-----------|-------------|
| `civil_from_days` | `civil_from_days of days` | Convert a Unix day number to a calendar date |
| `civil_from_epoch` | `civil_from_epoch of secs` | Split Unix seconds into UTC date and time fields |
| `day` | `day of null` | Read the day of the month |
| `days_from_civil` | `days_from_civil of [y, m, d]` | Count days since the Unix epoch |
| `elapsed` | `elapsed of [start, finish]` | Human-readable duration |
| `elapsed_ms` | `elapsed_ms of [start, finish]` | Duration in milliseconds |
| `epoch_from_civil` | `epoch_from_civil of [y, m, d, hh, mm, ss]` | Convert UTC date and time to Unix seconds |
| `format_date` | `format_date of fmt` | Format the date using a + prefixed strftime pattern |
| `iso_date` | `iso_date of null` | ISO 8601 timestamp |
| `month` | `month of null` | Read the current month number |
| `now` | `now of null` | Current date and time string |
| `sleep_ms` | `sleep_ms of ms` | Pause execution |
| `timer_elapsed` | `timer_elapsed of start_ts` | Seconds since start |
| `timer_start` | `timer_start of null` | Capture start timestamp |
| `timestamp` | `timestamp of null` | Unix epoch seconds |
| `today` | `today of null` | Current date string |
| `weekday` | `weekday of null` | Day-of-week name |
| `weekday_from_days` | `weekday_from_days of days` | Get the weekday number for a Unix day |
| `year` | `year of null` | Read the current year |

**`civil_from_days`** · `days` → year, month and day

```eigenscript fragment
import datetime
print of datetime.civil_from_days of 1
```

**`civil_from_epoch`** · `secs` → year, month, day, hour, minute and second

```eigenscript fragment
import datetime
print of datetime.civil_from_epoch of 1
```

**`day`** · No arguments → day number

```eigenscript fragment
import datetime
print of datetime.day of null
```

**`days_from_civil`** · `[y, m, d]` → day number

```eigenscript fragment
import datetime
print of datetime.days_from_civil of [1970, 1, 2]
```

**`elapsed`** · `[start, finish]` → elapsed time text

```eigenscript fragment
import datetime
print of datetime.elapsed of [1, 2]
```

**`elapsed_ms`** · `[start, finish]` → milliseconds

```eigenscript fragment
import datetime
print of datetime.elapsed_ms of [1, 2]
```

**`epoch_from_civil`** · `[y, m, d, hh, mm, ss]` → Unix seconds

```eigenscript fragment
import datetime
print of datetime.epoch_from_civil of [1970, 1, 1, 0, 0, 1]
```

**`format_date`** · `fmt` → formatted date

```eigenscript fragment
import datetime
print of datetime.format_date of "+%Y"
```

**`iso_date`** · No arguments → ISO date

```eigenscript fragment
import datetime
print of datetime.iso_date of null
```

**`month`** · No arguments → month number

```eigenscript fragment
import datetime
print of datetime.month of null
```

**`now`** · No arguments → date and time text

```eigenscript fragment
import datetime
print of datetime.now of null
```

**`sleep_ms`** · `ms` → no result

```eigenscript fragment
import datetime
datetime.sleep_ms of 1
```

**`timer_elapsed`** · `start_ts` → seconds

```eigenscript fragment
import datetime
print of datetime.timer_elapsed of 0
```

**`timer_start`** · No arguments → start time

```eigenscript fragment
import datetime
print of datetime.timer_start of null
```

**`timestamp`** · No arguments → Unix seconds

```eigenscript fragment
import datetime
print of datetime.timestamp of null
```

**`today`** · No arguments → date text

```eigenscript fragment
import datetime
print of datetime.today of null
```

**`weekday`** · No arguments → weekday text

```eigenscript fragment
import datetime
print of datetime.weekday of null
```

**`weekday_from_days`** · `days` → weekday number

```eigenscript fragment
import datetime
print of datetime.weekday_from_days of 1
```

**`year`** · No arguments → year number

```eigenscript fragment
import datetime
print of datetime.year of null
```

<!-- api:end -->

The **civil-math** functions are pure and run on every profile:
`days_from_civil of [y, m, d]` / `civil_from_days of days` (day 0 =
1970-01-01, proleptic Gregorian), `weekday_from_days of days`
(0=Sunday), `epoch_from_civil of [y, m, d, hh, mm, ss]` /
`civil_from_epoch of secs`. A bare-metal RTC driver turns CMOS
registers into epoch seconds with these and no host clock.

### lib/io.eigs — File and Data Helpers

| Function | Signature | Description |
|----------|-----------|-------------|
| `read_lines` | `read_lines of "path"` | File to list of lines; a final newline does not add a trailing empty line |
| `write_lines` | `write_lines of ["path", lines]` | List of lines to file |
| `read_csv` | `read_csv of "path.csv"` | CSV to list of lists |
| `write_csv` | `write_csv of ["path.csv", rows]` | List of lists to CSV |
| `file_copy` | `file_copy of ["src", "dst"]` | Copy file contents |
| `slurp` | `slurp of "path"` | Read with existence check |

### lib/json.eigs — JSON Manipulation

| Function | Signature | Description |
|----------|-----------|-------------|
| `json_get` | `json_get of [json, "key"]` | Extract top-level value |
| `json_get_path` | `json_get_path of [json, "a.b"]` | Extract nested value |
| `json_has` | `json_has of [json, "key"]` | `true` if the key or dotted path exists, including through decimal list indices and when its value is JSON `null`; `false` when a key is absent or a list index is invalid/out of range |
| `json_from_pairs` | `json_from_pairs of pairs` | [[k,v],...] to JSON |
| `json_merge` | `json_merge of [json_a, json_b]` | Flat-merge two objects (keys of `json_b` win; nested values replace whole); raises if either is not an object |
| `json_pretty` | `json_pretty of json_str` | Indented output; layout is added only outside string tokens, so string values come through byte-for-byte |

### lib/test.eigs — Test Runner

<!-- api:begin test -->

| Name | Signature | Description |
|------|-----------|-------------|
| `assert_eq` | `assert_eq of [actual, expected, desc]` | Exact equality |
| `assert_false` | `assert_false of [cond, desc]` | Falsy check |
| `assert_near` | `assert_near of [actual, expected, tol, desc]` | Approximate equality |
| `assert_true` | `assert_true of [cond, desc]` | Truthy check |
| `test_summary` | `test_summary of null` | Print results, exit on failure |

**`assert_eq`** · `[actual, expected, desc]` → no result

```eigenscript fragment
import test
test.assert_eq of [2, 2, "equal"]
```

**`assert_false`** · `[cond, desc]` → no result

```eigenscript fragment
import test
test.assert_false of [false, "empty"]
```

**`assert_near`** · `[actual, expected, tol, desc]` → no result

```eigenscript fragment
import test
test.assert_near of [1.0, 1.01, 0.1, "close"]
```

**`assert_true`** · `[cond, desc]` → no result

```eigenscript fragment
import test
test.assert_true of [true, "ready"]
```

**`test_summary`** · No arguments → no result

```eigenscript fragment
import test
test.test_summary of null
```

<!-- api:end -->

### lib/format.eigs — Number Formatting and Tables

<!-- api:begin format -->

| Name | Signature | Description |
|------|-----------|-------------|
| `fmt_bar` | `fmt_bar of [value, max_val, width]` | Text progress bar |
| `fmt_num` | `fmt_num of [value, decimals]` | Fixed decimal places, always using plain digits (never exponent notation) |
| `fmt_padded` | `fmt_padded of [value, width]` | Right-aligned field |
| `fmt_percent` | `fmt_percent of [value, decimals]` | Format as percentage |
| `fmt_table` | `fmt_table of [headers, rows]` | Aligned text table |
| `hexdump` | `hexdump of data` | Render bytes in hexadecimal and printable text |

**`fmt_bar`** · `[value, max_val, width]` → bar text

```eigenscript fragment
import format
print of format.fmt_bar of [3, 5, 10]
```

**`fmt_num`** · `[value, decimals]` → decimal text

```eigenscript fragment
import format
print of format.fmt_num of [3.14, 1]
```

**`fmt_padded`** · `[value, width]` → padded text

```eigenscript fragment
import format
print of format.fmt_padded of [42, 4]
```

**`fmt_percent`** · `[value, decimals]` → percentage text

```eigenscript fragment
import format
print of format.fmt_percent of [0.5, 1]
```

**`fmt_table`** · `[headers, rows]` → table text

```eigenscript fragment
import format
print of format.fmt_table of [["x"], [[1]]]
```

**`hexdump`** · `data` → hex dump

```eigenscript fragment
import format
print of format.hexdump of "abc"
```

<!-- api:end -->

### lib/checksum.eigs — Byte Integrity

`crc32 of data`, `adler32 of data`, `sum8 of data` — over a string or a
buffer (bytes 0..255); results are unsigned 32-bit numbers. CRC-32 is
the reflected 0xEDB88320 polynomial (zlib/PNG/ethernet), Adler-32 is
zlib's. Written once so storage layers, cartridge headers, and network
frames stop hand-rolling integrity math.

```eigenscript
load_file of "lib/checksum.eigs"
print of (crc32 of "123456789")
print of (adler32 of "Wikipedia")
```
```output
3421780262
300286872
```

`format.eigs` also ships `hexdump of data` (string or buffer → classic
offset/hex/ascii rows), and `functional.eigs` ships
`wait_until of [pred, tries, sleep_fn]` — the bounded-poll shape every
IRQ drain and readiness check re-derives. `sleep_fn` runs only *between*
attempts: a timeout after `tries` attempts costs `tries - 1` delays, and
success on the first attempt costs none.

### lib/sort.eigs — Sorting Utilities

`sort_by of [list, key_fn]` is a builtin, not a member of the `sort` module.
After `import sort`, call it as `sort_by`, not `sort.sort_by`.

| Function | Signature | Description |
|----------|-----------|-------------|
| `sort_asc` | `sort_asc of list` | Sort ascending |
| `sort_desc` | `sort_desc of list` | Sort descending |
| `sorted_indices` | `sorted_indices of list` | Indices that would sort the list |
| `is_sorted` | `is_sorted of list` | `true` if ascending order |
| `unique` | `unique of list` | Sorted, deduplicated list |

### lib/map.eigs — Key-Value Data Structure

Maps are lists of `[key, value]` pairs. Keys are compared with `==`.

| Function | Signature | Description |
|----------|-----------|-------------|
| `map_new` | `map_new of null` | Create empty map |
| `map_get` | `map_get of [map, key]` | Get value or null |
| `map_get_default` | `map_get_default of [map, key, default]` | Get value or default |
| `map_has` | `map_has of [map, key]` | `true` if key exists |
| `map_set` | `map_set of [map, key, value]` | Set key (returns new map) |
| `map_remove` | `map_remove of [map, key]` | Remove key (returns new map) |
| `map_keys` | `map_keys of map` | List all keys |
| `map_values` | `map_values of map` | List all values |
| `map_size` | `map_size of map` | Number of entries |
| `map_from_lists` | `map_from_lists of [keys, values]` | Build from parallel lists; last value wins for duplicate keys |
| `map_merge` | `map_merge of [map_a, map_b]` | Merge (second wins) |
| `map_entries` | `map_entries of map` | List of [key, value] pairs |

```eigenscript
load_file of "lib/map.eigs"

m is map_new of null
m is map_set of [m, "lang", "EigenScript"]
m is map_set of [m, "version", "0.5"]
print of (map_get of [m, "lang"])
print of (map_keys of m)
```
```output
EigenScript
["lang", "version"]
```

### lib/functional.eigs — Composition and Higher-Order Utilities

| Function | Signature | Description |
|----------|-----------|-------------|
| `identity` | `identity of x` | Return argument unchanged |
| `constantly` | `constantly of x` | Return value (sentinel pattern) |
| `compose` | `compose of [f, g]` | Return a callable computing `f(g(x))` |
| `chain` | `chain of [fn_list, value]` | Pipeline: apply left to right |
| `apply_all` | `apply_all of [fn_list, value]` | Apply each fn, collect results |
| `juxt` | `juxt of [fn_list, value]` | Alias for apply_all |
| `complement` | `complement of [pred, value]` | Negate predicate result |
| `apply_when` | `apply_when of [pred, fn, value]` | Apply fn if pred is truthy |
| `unless` | `unless of [pred, fn, value]` | Apply fn if pred is falsy |
| `times` | `times of [count, fn]` | Call fn(i) for i in 0..count-1 |
| `iterate` | `iterate of [fn, value, count]` | Apply fn n times |

```eigenscript
load_file of "lib/functional.eigs"

define double as:
    return n * 2

define square as:
    return n * n

# Pipeline: double then square
result is chain of [[double, square], 3]   # square(double(3)) = 36

# Apply multiple functions to same value
results is apply_all of [[double, square], 5]
print of results
```
```output
[10, 25]
```

### The UI Toolkit — lib/ui*.eigs

A widget toolkit over the gfx extension, split across focused modules:
`lib/ui.eigs` (core + the `_ui` shared-state dict — the reference
pattern for cross-file module state), `lib/ui_layout.eigs`,
`lib/ui_draw.eigs`, `lib/ui_theme.eigs`, `lib/ui_focus.eigs`,
`lib/ui_anim.eigs`, `lib/ui_dnd.eigs`, `lib/ui_registry.eigs`, and the
widget families `lib/ui_w_basic.eigs`, `lib/ui_w_button.eigs`,
`lib/ui_w_container.eigs`, `lib/ui_w_data.eigs`,
`lib/ui_w_dialog.eigs`, `lib/ui_w_input.eigs`, `lib/ui_w_menu.eigs`,
`lib/ui_w_slider.eigs`, `lib/ui_w_special.eigs`, `lib/ui_w_viz.eigs`,
`lib/ui_w_dock.eigs`.
Start from `lib/ui.eigs`'s header; the modules document their own
widget signatures.

**Core (`lib/ui.eigs`):** `panel`, `add_child`, `find_by_id`,
`stack_vertical`, `stack_horizontal`, `show_toast`, `register_hotkey`,
`push_modal`/`pop_modal`, `show_menu`, `show_dialog`, `claim_drag`/
`release_drag`, `ui_dispatch`, `handle_key`, `request_quit`, `app_loop`.
Theme (`lib/ui_theme.eigs`):
`theme`, `theme_color`, `set_theme`, `theme_dark`/`theme_light`/`theme_high_contrast`.
`theme_color(key, fallback)` returns the active theme value, or `fallback` when
the key is absent, so applications remain compatible with legacy and custom
theme dictionaries. The built-ins provide generic `highlight_bg`,
`highlight_alt_bg`, and `highlight_active_bg` background roles. The
high-contrast palette keeps these backgrounds dark against its bright text,
following that theme's bright-on-dark contrast convention.
Animation (`lib/ui_anim.eigs`): `tween`, `cancel_tweens`. Text metrics
(`lib/ui_draw.eigs`): `text_width`, `text_height`. Clip stack
(`lib/ui_draw.eigs`, #823): `ui_clip_push of [x, y, w, h]` /
`ui_clip_pop` — a nesting clip over `gfx_clip` where each push
INTERSECTS with the current clip and pop restores the parent clip
instead of clearing it. `render` wraps every widget's draw in a push of
its own rect, so **widget drawing is contained**: a `canvas` `on_paint`
cannot spill over surrounding chrome, and a child wider than its parent
(the classic overflowing side-panel label) crops at the parent's edge.
A custom paint routine that needs a tighter clip pushes its own — it
composes with the widget clip automatically. Exactly two widgets opt out
via their registry entry (`"clip": 0`), and both are positioned in window
coordinates rather than inside a parent: `menu` (a floating popup placed
by `show_menu`) and `dialog` (a full-screen dim behind a centred panel).
Everything else is contained. A widget that must paint past its own rect
draws in the **overlay pass** instead of opting out — `_render_popups`
runs after the whole tree walk, with no clip active, so an open
`dropdown`/`combobox` list and a `menu_bar` pull-down sit above later
siblings and past a clipped ancestor's edge (#565, #859). `app_loop` runs
that pass for the root and for each visible modal; a hand-rolled render
loop must call `_render_popups` itself or open lists will not appear.

**Widget constructors, by family** (each returns a plain dict; see the
module header for the full argument list):

| Family (`lib/…`) | Widgets |
|---|---|
| `ui_w_basic` | `label`, `separator`, `section`, `color_dot`, `badge`, `progress_bar` |
| `ui_w_button` | `button`, `toggle_button`, `checkbox`, `toggle` |
| `ui_w_container` | `panel`, `hbox`, `vbox`, `toolbar`, `statusbar`, `scroll_panel` |
| `ui_w_input` | `text_input`, `editable_label`, `spinbox`, `combobox` |
| `ui_w_slider` | `slider`, `vslider`, `knob`, `scrollbar` |
| `ui_w_menu` | `dropdown`, `menu`, `menu_bar`, `radio_group`, `tabs` |
| `ui_w_data` | `table`, `tree`, `item_list`, `grid`, `hex_view` |
| `ui_w_viz` | `chart`, `bar_chart`, `gauge`, `meter`, `canvas`, `waveform_view`, `code_view`, `timeline` |
| `ui_w_dialog` | `dialog`, `file_dialog`, `color_picker`, `property_editor` |
| `ui_w_special` | `splitter`, `piano_keyboard` |
| `ui_w_dock` | `dock`, `dock_panel`, `dock_add`, `dock_set_center`, `dock_set_collapsed`, `dock_view` |

**`dialog` is a container** (#575): `add_child of [dlg, w]` mounts any
widget inside it, positioned relative to the dialog's own top-left. The
modal machinery carries it — `show_dialog`/`push_modal` centres and lays
it out, `app_loop` renders it above everything, and `ui_dispatch` treats the
top modal as the root for each event, so children hit-test, hover, drag
and take keyboard focus exactly as they do anywhere else, while clicks
outside the dialog reach nothing behind it.

**`file_dialog(id, w, h, title, start_dir, on_ok)`** is a path picker
built on that. `start_dir` null means `getcwd`; `on_ok(fd, path)` fires
with the full path when Open is clicked, Cancel just closes. The listing
shows `..` first, then directories (trailing `/`), then files, each group
sorted; clicking a directory navigates into it, clicking a file puts it
in the path box, and the chosen path is on `fd.path_input.text`. A
directory it cannot read lists empty rather than throwing.
`file_dialog_refresh of fd` re-reads `fd.dir` if the tree changed under
it.

**`menu_bar(id, x, y, w, menus)`** is the desktop File/Edit/View strip.
`menus` is a list of `{"title", "items", "on_select"}`, where `items`
takes `menu`'s shapes — `"Label"`, `["Label", "Ctrl+S"]`, or `"-"` for a
separator — and `on_select` is `fn(menu, index)`. It owns the title
strip, the pull-down placement (clamped so a menu near the right edge
opens inward), and the open/close state, including hovering across
titles while open. Its pull-down is drawn by an overlay pass *after* the
tree walk and hit-tested before it, so it sits above whatever it covers
no matter where the bar lives in the tree — the z-order a shell used to
hand-roll by adding every `menu` last to the root. `dropdown` and
`combobox` open lists ride the same pass (#859), so a list opened inside
a `scroll_panel` or a dock region is no longer cropped at that
ancestor's edge and no longer painted over by a later sibling.

**`chart(id, x, y, w, h)` is an x-y plot** (#819) — data coordinates on
both axes, not y-vs-index. Everything else is set on the returned dict.

| Call | What it does |
|---|---|
| `chart_series(label, xs, ys, color)` | Build a series. `xs` null keeps index-x, so a bare y-list plots as before. `color` null takes the theme's `plot_series` palette by position. Set `.style` to `"line"` (default), `"points"` or `"both"`, and `.point_r` for the mark size |
| `chart_add_series(ch, s)` | Append a series; returns its index |
| `chart_marker(kind, x, y, label, color)` | Build an overlay marker: `"vline"` at a data x, `"hline"` at a data y, `"point"` at (x, y). `label` may be `""` |
| `chart_vline(x, label, color)` / `chart_hline(y, label, color)` | The same markers without the coordinate their kind ignores (#828) — `chart_marker`'s generic form makes the caller invent a dead `y`/`x`, silently accepted. Same representation; add with `chart_add_marker` |
| `chart_add_marker(ch, m)` | Append a marker; returns its index |
| `add_point(ch, si, y)` | Append one sample at the next index-x position |
| `add_xy(ch, si, x, y)` | Append one sample at a data coordinate (promotes an index-x series, backfilling its positions) |
| `chart_trim(ch, si, max_n)` | Keep only the newest `max_n` samples — the rolling window for a live plot |
| `chart_invalidate(ch)` | Forget the bounds cache (see below) |
| `chart_bounds(ch)` | The resolved DATA range `{x0, x1, y0, y1}` — auto-scale plus explicit overrides, before fixed-aspect and pan/zoom |
| `chart_view(ch)` | The VISIBLE window plus the plot rect: `{x0, x1, y0, y1, px, py, pw, ph}`. This is the seam to read instead of re-deriving the geometry |
| `chart_to_pixel(ch, dx, dy)` / `chart_from_pixel(ch, sx, sy)` | Data ⇄ absolute screen pixel, unrounded |
| `chart_ticks(v0, v1, target)` | Round tick values covering `[v0, v1]` at a 1/2/5×10ⁿ step |
| `chart_pan_by(ch, dpx, dpy)` / `chart_zoom_at(ch, factor, sx, sy)` / `chart_reset_view(ch)` | The view transform, by pixel delta and about an anchor pixel |

Range: an explicit non-null `x_min`/`x_max`/`y_min`/`y_max` always wins;
otherwise `auto_scale` true (the default) derives the range from the data,
padding y by `pad_frac` (0.1). `fixed_aspect` true makes one data unit the
same number of pixels on both axes — a circle stays circular — by
*growing* the denser axis, so nothing is pushed out of view.

**Interaction is built in.** `interactive` (default true) gives drag-to-pan
and wheel-to-zoom-about-the-cursor. The widget reads the pointer out of
the toolkit's own state, so a consumer never has to shadow `mousemove`
to answer "where was the cursor when the user scrolled?" (#822).
`hover_index`/`hover_series` report the nearest sample *in pixel space*
(data-coordinate samples are not evenly spaced, so an index-from-x
formula would pick the wrong one); that scan is one pass over the
plotted points, so a long live history sets `hover_enabled` to false.

**Live data is incremental.** `add_point`/`add_xy` widen the cached data
bounds in O(1) and the render-time scan only visits samples appended
since the last frame — appending at frame rate never re-walks the
history. A series that is new, has shrunk, or no longer ends where the
cache last saw it forces one full rescan, which covers `ch.series is
[…]`, `s.data is […]`, and `chart_trim`. The one case that cannot be
detected in O(1) is rewriting a data list in place with the same length
*and* the same final sample — call `chart_invalidate of ch` there.

**It is clipped and theme-keyed by construction.** No data, at any pan or
zoom, can paint outside the widget rect: segments are clipped to the plot
rect before they are drawn (so the containment is a property of the
render code, not of the renderer) and `gfx_clip` is set as well; tick,
legend and marker text that does not fit its measured width ends in
`...`, or is not drawn when not even `...` fits (#1714), rather than
overflowing. Colors come from the theme keys `plot_bg`, `plot_grid`,
`plot_axis`, `plot_border` and the `plot_series` palette — shared with
`bar_chart`, while `waveform_view` uses `wave_bg`/`wave_center`/
`wave_border` (#820). A theme dict predating those keys falls back to the
built-in defaults instead of failing.

**Scrolling a `code_view`.** Horizontal wheel input and the focused left
and right arrow keys move `cv.scroll_x` in pixels. It starts at zero and
stops when the widest line reaches the right edge. A horizontal thumb
shows the visible fraction. Line numbers stay fixed while the text scrolls.

**`code_view` takes styled spans** (#838): set `cv.spans` to a list of
`{"start", "end", "bg", "fg"}` dicts — absolute half-open byte offsets
into `cv.text` — and the range gets a background rect behind its glyphs
and/or a foreground recolor over them (either color may be null; a span
crossing lines clips per line). An empty list renders exactly as before,
so the field is inert on consumers that never set it. This is the
match/syntax-highlighting seam for the EigenRegex tester and eigen-edit.

**`timeline(id, x, y, w, h)` is a lane-based event timeline** (#842) — N
horizontal labelled lanes over a shared time axis, built for event
streams and schedules (the liferaft cluster visualizer and eddy's
interleaving explorer are the two contract consumers). Items are plain
dicts: **markers** `{t, lane, kind}` are point events, **spans**
`{t0, t1, lane, kind}` are extents (a role held from t0..t1, a task
running). Items address lanes by lane **id** — numeric node ids and
task-name strings both work — and any extra fields on a lane or item
dict pass through untouched, so a consumer can carry its whole source
record on the item and read it back from `tl.hover_item`. The widget
renders lanes/marks/spans/cursor, period: deriving spans from a domain's
event stream is the consumer's mapping.

| Call | What it does |
|---|---|
| `timeline_lane(id, label)` / `timeline_add_lane(tl, lane)` | Build/append a lane; add returns its index. `label` null falls back to the id |
| `timeline_lane_index(tl, lane_id)` | Lane id → index, `-1` when unknown |
| `timeline_marker(t, lane, kind)` / `timeline_add_marker(tl, m)` | Build/append a point event; add returns its index and widens the cached time range in O(1) |
| `timeline_span(t0, t1, lane, kind)` / `timeline_add_span(tl, s)` | Build/append an extent; same O(1) bounds behavior |
| `timeline_style(tl, kind, style)` | Key an item KIND to a color: a **theme key string** (resolved through the active theme at render time, so theme switches restyle the kinds) or an `[r, g, b]` literal. An explicit `item.color` wins; an unstyled kind takes a stable slot off the theme's `tl_kinds` palette |
| `timeline_set_cursor(tl, t)` | Move the scrubber (`null` hides it); read it back from `tl.cursor`. Programmatic moves do NOT fire `on_scrub` — that callback reports the user gesture |
| `timeline_bounds(tl)` | The resolved DATA time range `{t0, t1}` — auto from the items, explicit `t_min`/`t_max` override |
| `timeline_view(tl)` | The VISIBLE window plus the geometry it maps onto: `{t0, t1, px, py, pw, ph, rx, ry, rw, rh, lane_h}` (body rect, ruler strip, per-lane height). The seam to read instead of re-deriving the transform |
| `timeline_to_pixel(tl, t)` / `timeline_from_pixel(tl, sx)` | Time ⇄ absolute screen x, unrounded |
| `timeline_lane_at(tl, sy)` | Absolute screen y → lane index, `-1` outside every lane band |
| `timeline_pan_by(tl, dpx)` / `timeline_zoom_at(tl, factor, sx)` / `timeline_reset_view(tl)` | The view transform, by pixel delta and about an anchor pixel |
| `timeline_invalidate(tl)` | Forget the time-bounds cache — the escape hatch for in-place item edits (replaced/shrunk item lists are detected without it) |

**Interaction is the chart idiom** (#819/#822): drag in the lane BODY
pans, wheel zooms about the pointer (read from the event or the
toolkit's cached position — never consumer-shadowed state), and drag in
the time RULER strip **scrubs** — `tl.cursor` follows the pointer
(clamped to the visible window) and `on_scrub(tl, t)` fires per move.
That ruler-scrub/cursor seam is what a seed-replay or anomaly scrubber
sits on. `interactive` false disables all three gestures. Hover sets
`tl.hover_item` to the item dict under the pointer (markers win over
spans); `hover_enabled` false skips the scan for a long history.

**It is clipped, theme-keyed and allocation-lean by construction.** No
item, at any pan or zoom, paints outside the widget rect — every
primitive is software-intersected with the body rect before it is drawn,
plus `gfx_clip` for the real renderer (#823 discipline). Colors come
from the theme keys `tl_bg`, `tl_ruler_bg`, `tl_lane_alt`,
`tl_lane_line`, `tl_label`, `tl_cursor`, `tl_border` and the `tl_kinds`
palette, with fallbacks so a theme dict predating those keys still
renders (#820). The render path computes the time→pixel scale once per
frame and places items with inline arithmetic — no per-item list
allocation per frame, and appends never re-walk the history (#828
awareness); a few-thousand-item timeline renders headlessly in the
suite.

Notes on widget state, where the toolkit could otherwise shadow yours:

- **`label` measures itself.** Its `w`/`h` come from its text and scale,
  at construction and again on every `_layout` pass — so a caption whose
  text changes each frame (a BPM or time display) keeps a box matching
  what is drawn. `render` runs this pass over the tree it draws, so a loop
  drawing its root with `render` alone needs no separate `_layout` call.
  When drawing a subtree separately, `render` keeps the box its container
  assigned and lays out its children at their position in the parent tree.
  A label draws no chrome, so its box is exactly its text;
  space between labels in an `hbox`/`toolbar` comes from the container's
  `gap`. Set **`auto_size`** to false to own the box yourself — a fixed-width
  slot for changing text, a padded caption, or a label used as a plain
  sized rect (an invisible full-window click-catcher backing an overlay,
  since containers are hit-transparent where no child sits). The
  constructor measures once either way, so a `null` size never reaches
  the layout engine. **Overflow is defined (#823, #1683)**: text wider
  than the label's OWN box (an app-owned box, or one a dock stamped)
  wraps at spaces into the lines the box height holds, and the last line
  ends in `...` when non-whitespace text remains and the ellipsis fits.
  Inside a dock body or its center, nested labels use the intersection
  with their containers for fitting, so a register stays whole or ends
  in an ellipsis. Horizontally scrollable content keeps its own width.
  A box too narrow for `...` where a line needs it draws none of the
  text, rather than the words around the part it cannot show.
  A box shorter than the line height can still show a whole line. The label
  measures the ink of the text it would draw, including any ellipsis, and
  draws the line only when all of its ink fits vertically. This also applies
  to a label in a short dock panel body.
  Trailing whitespace does not count toward fit, so it never cuts a
  value. Whitespace here is Unicode White_Space (25 code points: U+0009
  to U+000D, U+0020, U+0085, U+00A0, U+1680, U+2000 to U+200A, U+2028,
  U+2029, U+202F, U+205F and U+3000), tested on each last whole UTF-8
  character, so a tab, a CRLF line end and an ideographic space are all
  whitespace, and a multi-byte member is excluded whole. Every other character counts as text: a format
  character such as U+200B or U+FEFF, a byte that is not part of a whole
  character, and a character such as `à` (C3 A0) that merely ends in a
  member's last byte. Fitting text is drawn unchanged,
  including padding of spaces, except that a trailing whitespace run
  holding anything but spaces is not drawn when it would cross the box:
  the bitmap font draws one `?` per byte of non-space whitespace. With
  TrueType, the advance and ink depend on the font. For example, U+2028
  and U+2029 have zero advance in DejaVu Sans. A font missing either
  glyph draws its missing-glyph box inside the label when the run fits.
  Fit measurements still count leading and interior whitespace. Wrapping
  drops spaces before each line, including the first.
  Breaks fall between words, so a cut
  never shows a partial value as if it were whole; a word is cut only
  when no whole word fits beside the ellipsis, and it still ends in
  `...`, cut at a character boundary (never inside a multi-byte UTF-8
  sequence). Drawing is still clipped to the label's rect intersected with
  its ancestors', so an auto-sized label wider than its column crops at
  the column edge instead of drawing over the neighbouring chrome. To
  size deliberately rather than discover truncation in a screenshot,
  measure first with `text_width`.
- **One-line widget text ends in `...` when it does not fit (#1714).**
  A `button` or `toggle_button` label, a list, tree or table cell, a table
  header, a menu or dropdown entry, a closed `combobox`, a `spinbox` value,
  status-bar text, a `checkbox` label, a `section` title, `badge` text,
  `tabs` names, `menu_bar` titles, `radio_group` items, `grid` row labels,
  a `color_picker` readout, an `editable_label` not being edited, `chart`
  and `bar_chart` text, a `gauge` value and label, and `code_view` line
  numbers keep one line: text wider than the room it has inside its widget
  ends in an ellipsis under the same rule as a label's last line. Tabs,
  menu-bar titles and radio items past their widget's edge end in `...` or
  are not drawn, and so does text in a table column, a status-bar section or
  a `hex_view` column that runs past it (a table's sort mark and a
  `hex_view` ASCII cell, one glyph each, are drawn only where they fit).
  Text can have blank pixels at the end of its advance. At a widget's clip
  edge, a line whose advance crosses the edge can still be drawn whole if
  its visible ink fits. The check uses the active bitmap or TrueType font.
  A widget's own padding and the width reserved for adjacent content still
  limit the space available to the text.
  Centred text (a button label, a gauge, a bar's value and
  label) centres the string it draws, less the trailing spaces that draw
  no ink (under a TTF font, the no-break and other Unicode spaces too),
  but a trailing tab the string keeps is drawn (the bitmap font draws it
  as `?`), so it is centred with the rest. Where not even `...` fits, no text is drawn, so a narrow
  spinbox never shows `120` as `12`. Editable text (`text_input`, an
  `editable_label` being edited, an open `combobox`'s filter) and
  `code_view` lines are the exception: their caret and span colours are
  placed by character position, so they keep an unmarked cut at a UTF-8
  character boundary.
- **Measuring buttons and spinboxes.** `ui.button_min_width of text` gives
  the width that displays a button or toggle button's whole label, including
  the inset. `ui.spinbox_min_width of value` includes the displayed (floored)
  value, its padding and both step buttons. Both use the current font and
  theme scale. Pass `null` for the constructor's `w` to use this width once.
  After changing a label, value or theme, assign the newly measured width to
  `.w` if the control should resize.
- **Slider thumbs stay between the track's ends.** For finite bounds with
  `min_val < max_val`, a `slider` or `vslider` thumb travels the length of
  the track less its own 10px. On a shorter track it fills the track.
  A value outside the range draws at the nearer end. For every value except
  NaN the thumb draws whole, even when the range spans `-1e308` to `1e308`.
  On tracks longer than the thumb, presses and drags map over its travel.
  The first and last pixels of a whole-pixel track reach the exact bounds
  (bottom to top for a vertical slider). A track of 10px or less maps
  input over its whole length. Both constructors raise an error naming
  `min_val` or `max_val` when the supplied bound is infinite or NaN.
- **`grid.owns_cells`** (default true) decides who owns the pattern. Leave it
  true and the widget flips `cells[r][c]` itself, then calls `on_cell`. Set
  it false and mouse/keyboard report `(row, col)` without touching `cells` —
  for an app whose model is the source of truth (undo history, pattern
  switching, randomize), so both sides don't keep copies that drift.
  `row_label_w` (60) and `row_label_scale` (1) size the row-label gutter.
  A label has `row_label_w - 2` pixels, leaving a gap before the first cell.
  A longer label ends in `...`. If even `...` cannot fit, the grid omits
  the label. Inside a dock, fitting also respects the visible gutter. Increase `row_label_w` to show more text.
  The gutter is **inside** the widget rect (#859): set `row_labels` and
  the grid's `w` grows by `row_label_w` the next time it is laid out or
  drawn, cell
  (0, 0) starts at `x + row_label_w`, and nothing is ever drawn left of
  `x`. With `row_labels` unset the gutter is 0 and the geometry is the
  historical `cols * cell_w`. A click in the gutter is not a cell click.
  `grid_cell_origin of widget` returns the absolute `[x, y]` of cell
  (0, 0) — use it instead of assuming the cells start at the widget's
  `_ax` (they do not once row labels are set). Layout measures the gutter
  before placing the grid and drawing its containment clip.
- **`piano_keyboard` is a horizontal trigger strip**, not a piano-roll
  pitch sidebar: a click fires `on_note(w, note, 1)` and the release
  fires `on_note(w, note, 0)` — including when the pointer leaves the key
  or the widget first. For a vertical pitch ruler (one key per MIDI
  pitch, scrolled with a note grid), paint it on a `canvas`.
- **Hover/pressed feedback** is a translucent `hover_shade`/`pressed_shade`
  overlay from the theme, not a color swap — so it composes with a
  per-widget `bg` (`button`, via #566) instead of erasing it. `button`,
  `checkbox`, and `toggle` all draw it; a theme-colored `button` still
  swaps `btn_hover`/`btn_pressed` as before.

Custom-widget input seams (`canvas` is the reference consumer;
`examples/ui_canvas_events.eigs` exercises all three): a widget's
`on_mouse(w, ev)` receives mousedown, hover mousemove, and — after the
mousedown handler claims the pointer with `claim_drag of w` — every
drag mousemove plus the terminating mouseup (branch on `ev.type`;
`release_drag of null` abandons a capture early). Setting `on_wheel`
(`fn(w, ev)`, `ev.x`/`ev.y` are scroll deltas) on any widget consumes
wheel input under the cursor before the `scroll_panel` walk sees it.
Wheel events from `gfx_poll` also carry the pointer position as
`ev.mx`/`ev.my` (#822), so a widget can zoom about the cursor without
shadowing `mousemove`; `ui_dispatch` prefers them for its own hit test and
falls back to the last tracked position when a synthesized event omits
them.
Drag handling for the built-in draggable types goes through the widget
registry's `on_drag` entry, so a registered custom type can supply its
own.

Keyboard goes through the same door: `ui_dispatch of [root, ev]` routes a
`keydown`/`keyup` event dict to `handle_key of [root, ev]`, the toolkit's
public key handler that `app_loop` itself calls. It applies hotkeys >
escape-pops-modal > open combobox > focused text input > focus
navigation, and returns `true` when the toolkit consumed the key, `false` when it is
free for the app — so a headless test drives keys exactly like mouse
instead of reaching for the private handlers.

`request_quit of null` ends `app_loop` from any callback (a File→Exit
menu item, a button, a hotkey), so the loop's own `gfx_close` teardown
still runs; `app_loop` clears the flag on entry, so a stale request never
quits a later loop.

Mouse and wheel events from `gfx_poll` carry `shift`/`ctrl`/`alt`
(0/1) like key events; headless tests synthesize event dicts, where
absent keys read null.

The remaining public state helpers are `unregister_hotkey`,
`hex_set_cursor`, `hex_view_metrics`, and `hex_view_addr_at`; these remove a
registered shortcut and expose the hex viewer's cursor and coordinate
conversion seams, respectively.

### lib/invariant.eigs — Runtime Invariant Checks

Declare-and-check invariants inside programs; see the module header
for the assertion forms.

### lib/contract.eigs — Trajectory Contracts

Machine-checked convergence/stability properties — the observer-native
answer to "what replaces static types here." `require`/`ensure` are plain
predicates; the trajectory contracts drive a seed through a one-arg step
function and assert a property of the resulting trajectory.

| Function | Signature | Description |
|----------|-----------|-------------|
| `require` | `require of [cond, msg]` | Precondition; throws unless `cond` is truthy |
| `ensure` | `ensure of [cond, msg]` | Postcondition; throws unless `cond` is truthy |
| `expect_converging` | `expect_converging of [x0, step_fn, max_obs, msg]` | Throws unless the trajectory settles within `max_obs` (value channel) |
| `expect_monotone` | `expect_monotone of [x0, step_fn, max_obs, msg]` | Throws on a sign-flipping (oscillating) value trajectory |
| `invariant_stable` | `invariant_stable of [x0, step_fn, max_obs, msg]` | Throws if the value ever begins moving or oscillating |

Convergence uses the numeric 0.1% relative-step band over ten steps;
numeric bindings no longer maintain an entropy channel. Stability uses the
1% relative-step band, and D2 improvement uses a significant lower running best within ten steps.
These tests can overlap; report keeps its existing priority. Convergence is not correctness: pair with `ensure` on the final
residual. See docs/explanation/OBSERVER.md "Contracts" and
`examples/stem/contract_solver.eigs`.

### lib/utf8.eigs — UTF-8 Codepoints over Byte Strings

`str` is a byte string (docs/reference/SPEC.md "Text"); this module gives character
semantics when you need them, decoding UTF-8 over the byte primitives.

<!-- api:begin utf8 -->

| Name | Signature | Description |
|------|-----------|-------------|
| `utf8_at` | `utf8_at of [text, index]` | i-th codepoint (0-indexed), or -1 |
| `utf8_char_at` | `utf8_char_at of [text, index]` | i-th character as a (multi-byte) string, or "" |
| `utf8_codepoints` | `utf8_codepoints of s` | List of codepoint numbers |
| `utf8_encode` | `utf8_encode of cp` | Encode a Unicode scalar as UTF-8. Surrogates and out-of-range numbers raise `value`. |
| `utf8_from_codepoints` | `utf8_from_codepoints of cps` | Encode the list in order. An unencodable element raises the same error as `utf8_encode`. |
| `utf8_len` | `utf8_len of s` | Number of codepoints |
| `utf8_validate` | `utf8_validate of s` | `true` for well-formed RFC 3629 UTF-8. Truncated sequences, overlong encodings, surrogates and values above U+10FFFF give `false`. |

**`utf8_at`** · `[text, index]` → code point or -1

```eigenscript fragment
import utf8
print of utf8.utf8_at of ["café", 3]
```

**`utf8_char_at`** · `[text, index]` → character string

```eigenscript fragment
import utf8
print of utf8.utf8_char_at of ["café", 3]
```

**`utf8_codepoints`** · `s` → code points

```eigenscript fragment
import utf8
print of utf8.utf8_codepoints of "café"
```

**`utf8_encode`** · `cp` → UTF-8 string

```eigenscript fragment
import utf8
print of utf8.utf8_encode of 233
```

**`utf8_from_codepoints`** · `cps` → UTF-8 string

```eigenscript fragment
import utf8
cps is [65, 233]
print of utf8.utf8_from_codepoints of cps
```

**`utf8_len`** · `s` → code point count

```eigenscript fragment
import utf8
print of utf8.utf8_len of "café"
```

**`utf8_validate`** · `s` → boolean

```eigenscript fragment
import utf8
print of utf8.utf8_validate of "café"
```

<!-- api:end -->

### lib/pkg.eigs — Package Manager Runtime

<!-- api:begin pkg -->

| Name | Signature | Description |
|------|-----------|-------------|
| `check_leaves` | `check_leaves of [deps, lock]` | Check dependency and lock names for collisions |
| `check_shared` | `check_shared of [graph, name, parent, spec, pin]` | Check a shared dependency against earlier requests |
| `claim_leaf` | `claim_leaf of [leaves, name]` | Reserve a package leaf and reject a conflicting owner |
| `clone_args` | `clone_args of [git_url, target, tag]` | Build the Git argument list for a shallow clone |
| `cmd_add` | `cmd_add of arg_list` | Add a dependency to the project |
| `cmd_install` | `cmd_install of no_dev` | Install project dependencies |
| `cmd_list` | `cmd_list of null` | List declared dependencies |
| `cmd_update` | `cmd_update of arg_list` | Refresh requested dependency pins |
| `cmd_verify` | `cmd_verify of no_dev` | Verify project dependencies against their pins |
| `copy_directory_mode` | `copy_directory_mode of [reference, target]` | Apply directory permissions from a reference directory |
| `direct_deps` | `direct_deps of manifest` | Collect direct dependencies from a manifest |
| `fetch_dep` | `fetch_dep of [name, git_url, tag]` | Fetch a package revision and inspect its tree |
| `git_current_branch` | `git_current_branch of work_dir` | Read the checked-out branch |
| `git_head_commit` | `git_head_commit of work_dir` | Read HEAD from a checkout |
| `git_tree_hash` | `git_tree_hash of work_dir` | Identify the tree at HEAD |
| `git_worktree_clean` | `git_worktree_clean of work_dir` | Check a working tree for local edits |
| `is_valid_name_part` | `is_valid_name_part of part` | Check one component of a package name |
| `lock_entry` | `lock_entry of [spec, commit, tree, dev]` | Record a resolved package revision |
| `matches_ref` | `matches_ref of [entry, spec]` | Check whether a locked package satisfies a request |
| `pkg_leaf` | `pkg_leaf of name` | Extract the import name from a qualified package name |
| `print_usage` | `print_usage of null` | Print the package command synopsis |
| `read_lockfile` | `read_lockfile of path` | Read package pins from a lockfile |
| `read_manifest` | `read_manifest of path` | Decode the package manifest |
| `remember_ref` | `remember_ref of [entry, spec]` | Record a compatible reference on an entry |
| `requested_commit` | `requested_commit of [graph, name, spec, parent_lock]` | Look up the commit requested by a parent package |
| `requirements_met` | `requirements_met of [name, target]` | Check package requirements against the runtime |
| `resolve_packages` | `resolve_packages of [manifest, directory, verify, no_dev]` | Resolve the package graph for a project |
| `rmtree` | `rmtree of path` | Delete a directory tree |
| `run_git` | `run_git of arg_list` | Run Git with a list of arguments |
| `same_ref` | `same_ref of [entry, spec]` | Compare the recorded and requested Git references |
| `stage_package` | `stage_package of [name, target, spec, pin, dev]` | Prepare a package for installation |
| `validate_manifest_names` | `validate_manifest_names of names` | Check names in a dependency map |
| `validate_pkg_name` | `validate_pkg_name of name` | Validate a qualified package name |
| `verify_package` | `verify_package of [name, target, entry]` | Verify an installed package against a lock entry |
| `visit_deps` | `visit_deps of [graph, parent, deps, pins, dev]` | Traverse transitive dependency requests |
| `write_lockfile` | `write_lockfile of lock` | Persist package pins |
| `write_manifest` | `write_manifest of manifest` | Persist the project manifest |

**`check_leaves`** · `[deps, lock]` → no result

```eigenscript fragment
define example(pkg, deps, lock) as:
    return pkg.check_leaves of [deps, lock]
```

**`check_shared`** · `[graph, name, parent, spec, pin]` → no result

```eigenscript fragment
define example(pkg, graph, name, parent, spec, pin) as:
    return pkg.check_shared of [graph, name, parent, spec, pin]
```

**`claim_leaf`** · `[leaves, name]` → leaf name

```eigenscript fragment
define example(pkg, leaves, name) as:
    return pkg.claim_leaf of [leaves, name]
```

**`clone_args`** · `[git_url, target, tag]` → arguments

```eigenscript fragment
define example(pkg, git_url, target, tag) as:
    return pkg.clone_args of [git_url, target, tag]
```

**`cmd_add`** · `arg_list` → status code

```eigenscript fragment
define example(pkg, arg_list) as:
    return pkg.cmd_add of arg_list
```

**`cmd_install`** · `no_dev` → status code

```eigenscript fragment
define example(pkg, no_dev) as:
    return pkg.cmd_install of no_dev
```

**`cmd_list`** · No arguments → status code

```eigenscript fragment
define example(pkg) as:
    return pkg.cmd_list of null
```

**`cmd_update`** · `arg_list` → status code

```eigenscript fragment
define example(pkg, arg_list) as:
    return pkg.cmd_update of arg_list
```

**`cmd_verify`** · `no_dev` → status code

```eigenscript fragment
define example(pkg, no_dev) as:
    return pkg.cmd_verify of no_dev
```

**`copy_directory_mode`** · `[reference, target]` → success flag

```eigenscript fragment
define example(pkg, reference, target) as:
    return pkg.copy_directory_mode of [reference, target]
```

**`direct_deps`** · `manifest` → dependency map

```eigenscript fragment
define example(pkg, manifest) as:
    return pkg.direct_deps of manifest
```

**`fetch_dep`** · `[name, git_url, tag]` → revision metadata

```eigenscript fragment
define example(pkg, name, git_url, tag) as:
    return pkg.fetch_dep of [name, git_url, tag]
```

**`git_current_branch`** · `work_dir` → branch name

```eigenscript fragment
define example(pkg, work_dir) as:
    return pkg.git_current_branch of work_dir
```

**`git_head_commit`** · `work_dir` → commit ID

```eigenscript fragment
define example(pkg, work_dir) as:
    return pkg.git_head_commit of work_dir
```

**`git_tree_hash`** · `work_dir` → tree hash

```eigenscript fragment
define example(pkg, work_dir) as:
    return pkg.git_tree_hash of work_dir
```

**`git_worktree_clean`** · `work_dir` → clean flag

```eigenscript fragment
define example(pkg, work_dir) as:
    return pkg.git_worktree_clean of work_dir
```

**`is_valid_name_part`** · `part` → validity flag

```eigenscript fragment
define example(pkg, part) as:
    return pkg.is_valid_name_part of part
```

**`lock_entry`** · `[spec, commit, tree, dev]` → lock entry

```eigenscript fragment
define example(pkg, spec, commit, tree, dev) as:
    return pkg.lock_entry of [spec, commit, tree, dev]
```

**`matches_ref`** · `[entry, spec]` → match flag

```eigenscript fragment
define example(pkg, entry, spec) as:
    return pkg.matches_ref of [entry, spec]
```

**`pkg_leaf`** · `name` → leaf name

```eigenscript fragment
define example(pkg, name) as:
    return pkg.pkg_leaf of name
```

**`print_usage`** · No arguments → no result

```eigenscript fragment
define example(pkg) as:
    return pkg.print_usage of null
```

**`read_lockfile`** · `path` → lock data

```eigenscript fragment
define example(pkg, path) as:
    return pkg.read_lockfile of path
```

**`read_manifest`** · `path` → manifest

```eigenscript fragment
define example(pkg, path) as:
    return pkg.read_manifest of path
```

**`remember_ref`** · `[entry, spec]` → no result

```eigenscript fragment
define example(pkg, entry, spec) as:
    return pkg.remember_ref of [entry, spec]
```

**`requested_commit`** · `[graph, name, spec, parent_lock]` → commit ID or empty string

```eigenscript fragment
define example(pkg, graph, name, spec, parent_lock) as:
    return pkg.requested_commit of [graph, name, spec, parent_lock]
```

**`requirements_met`** · `[name, target]` → compatibility flag

```eigenscript fragment
define example(pkg, name, target) as:
    return pkg.requirements_met of [name, target]
```

**`resolve_packages`** · `[manifest, directory, verify, no_dev]` → dependency graph

```eigenscript fragment
define example(pkg, manifest, directory, verify, no_dev) as:
    return pkg.resolve_packages of [manifest, directory, verify, no_dev]
```

**`rmtree`** · `path` → no result

```eigenscript fragment
define example(pkg, path) as:
    return pkg.rmtree of path
```

**`run_git`** · `arg_list` → success flag

```eigenscript fragment
define example(pkg, arg_list) as:
    return pkg.run_git of arg_list
```

**`same_ref`** · `[entry, spec]` → match flag

```eigenscript fragment
define example(pkg, entry, spec) as:
    return pkg.same_ref of [entry, spec]
```

**`stage_package`** · `[name, target, spec, pin, dev]` → lock entry

```eigenscript fragment
define example(pkg, name, target, spec, pin, dev) as:
    return pkg.stage_package of [name, target, spec, pin, dev]
```

**`validate_manifest_names`** · `names` → no result

```eigenscript fragment
define example(pkg, names) as:
    return pkg.validate_manifest_names of names
```

**`validate_pkg_name`** · `name` → error text or empty string

```eigenscript fragment
define example(pkg, name) as:
    return pkg.validate_pkg_name of name
```

**`verify_package`** · `[name, target, entry]` → compatibility flag

```eigenscript fragment
define example(pkg, name, target, entry) as:
    return pkg.verify_package of [name, target, entry]
```

**`visit_deps`** · `[graph, parent, deps, pins, dev]` → no result

```eigenscript fragment
define example(pkg, graph, parent, deps, pins, dev) as:
    return pkg.visit_deps of [graph, parent, deps, pins, dev]
```

**`write_lockfile`** · `lock` → no result

```eigenscript fragment
define example(pkg, lock) as:
    return pkg.write_lockfile of lock
```

**`write_manifest`** · `manifest` → no result

```eigenscript fragment
define example(pkg, manifest) as:
    return pkg.write_manifest of manifest
```

<!-- api:end -->

The `--pkg` machinery's script half (eigs.json, SHA-pinned lockfiles);
used by the package tooling rather than imported directly.

### lib/test_runner.eigs — Suite Runner

<!-- api:begin test_runner -->

| Name | Signature | Description |
|------|-----------|-------------|
| `discover_in_dir` | `discover_in_dir of dir` | Find tests in a directory |
| `extract_count` | `extract_count of [output, label]` | Read the count following a summary label |
| `is_test_file` | `is_test_file of name` | Match a test file by prefix and extension |
| `json_str` | `json_str of s` | Quote a string for the JSON report |

**`discover_in_dir`** · `dir` → test paths

```eigenscript fragment
define example(test_runner, dir) as:
    return test_runner.discover_in_dir of dir
```

**`extract_count`** · `[output, label]` → count

```eigenscript fragment
define example(test_runner, output, label) as:
    return test_runner.extract_count of [output, label]
```

**`is_test_file`** · `name` → boolean

```eigenscript fragment
define example(test_runner, name) as:
    return test_runner.is_test_file of name
```

**`json_str`** · `s` → JSON string

```eigenscript fragment
define example(test_runner, s) as:
    return test_runner.json_str of s
```

<!-- api:end -->

Drives multi-file test suites (used with lib/test.eigs); prints
per-file and total tallies.

### lib/args.eigs — CLI Argument Parsing

<!-- api:begin args -->

| Name | Signature | Description |
|------|-----------|-------------|
| `get_flag` | `get_flag of [parsed, flag]` | `true` if flag present |
| `get_opt` | `get_opt of [parsed, key, default]` | Get option or default |
| `get_positional` | `get_positional of parsed` | List of positional args |
| `has_flag` | `has_flag of [parsed, flag]` | Alias for get_flag |
| `parse_args` | `parse_args of null` | Parse CLI args into map; repeated options keep the last value, `--` ends option parsing, and `-` is positional |
| `require_opt` | `require_opt of [parsed, key, usage]` | Get option or exit |

**`get_flag`** · `[parsed, flag]` → boolean

```eigenscript fragment
import args
print of args.get_flag of [[["--dry", "true"]], "--dry"]
```

**`get_opt`** · `[parsed, key, default]` → option or default

```eigenscript fragment
import args
print of args.get_opt of [[], "--output", "out.txt"]
```

**`get_positional`** · `parsed` → positional arguments

```eigenscript fragment
import args
print of args.get_positional of []
```

**`has_flag`** · `[parsed, flag]` → boolean

```eigenscript fragment
import args
print of args.has_flag of [[], "--verbose"]
```

**`parse_args`** · No arguments → parsed option pairs

```eigenscript fragment
import args
print of args.parse_args of null
```

**`require_opt`** · `[parsed, key, usage]` → option or exit

```eigenscript fragment
import args
print of args.require_opt of [[["--out", "a"]], "--out", "usage"]
```

<!-- api:end -->

```eigenscript
load_file of "lib/args.eigs"
# Equivalent to: eigenscript myscript.eigs --verbose --output=result.txt input.csv
parsed is [["positional", ["input.csv"]], ["--verbose", "true"], ["--output", "result.txt"]]
if get_flag of [parsed, "--verbose"]:
    print of "Verbose mode on"
outfile is get_opt of [parsed, "--output", "out.txt"]
files is get_positional of parsed
print of files
```
```output
Verbose mode on
["input.csv"]
```

### lib/config.eigs — Configuration File Loading

| Function | Signature | Description |
|----------|-----------|-------------|
| `load_env_file` | `load_env_file of ".env"` | Parse KEY=VALUE file |
| `load_ini` | `load_ini of "config.ini"` | Parse INI config; trims section names and raises on empty or unterminated headers |
| `config_get` | `config_get of [cfg, key, default]` | Get with default |
| `config_require` | `config_require of [cfg, key]` | Get or exit |
| `env_or` | `env_or of ["VAR", default]` | Env var with fallback |
| `config_keys` | `config_keys of cfg` | List all keys |
| `config_section` | `config_section of [cfg, "section"]` | Get section keys |

### lib/set.eigs — Set Operations

Sets are sorted lists with no duplicates.

| Function | Signature | Description |
|----------|-----------|-------------|
| `set_from` | `set_from of list` | Create set from list |
| `set_has` | `set_has of [set, value]` | `true` if member |
| `set_add` | `set_add of [set, value]` | Add element |
| `set_remove` | `set_remove of [set, value]` | Remove element |
| `set_size` | `set_size of set` | Element count |
| `union` | `union of [a, b]` | All from both |
| `intersect` | `intersect of [a, b]` | Common elements |
| `difference` | `difference of [a, b]` | In a, not in b |
| `symmetric_diff` | `symmetric_diff of [a, b]` | In one, not both |
| `is_subset` | `is_subset of [a, b]` | `true` if a ⊆ b |
| `is_superset` | `is_superset of [a, b]` | `true` if a ⊇ b |
| `set_equal` | `set_equal of [a, b]` | `true` if same elements |

### lib/log.eigs — Structured Logging

| Function | Signature | Description |
|----------|-----------|-------------|
| `log_level` | `log_level of "debug"` | Set minimum threshold; unknown names raise |
| `log_debug` | `log_debug of msg` | Debug message |
| `log_info` | `log_info of msg` | Info message |
| `log_warn` | `log_warn of msg` | Warning message |
| `log_error` | `log_error of msg` | Error message |
| `log_msg` | `log_msg of ["level", msg]` | Log with a named level; unknown names raise |

Message levels: debug < info < warn < error. The `silent` threshold suppresses every message, including a `log_msg` whose level is `"silent"`. Unknown level names raise. Default threshold: info.

### lib/validate.eigs — Input Validation

<!-- api:begin validate -->

| Name | Signature | Description |
|------|-----------|-------------|
| `in_range` | `in_range of [val, lo, hi]` | Within bounds |
| `is_alpha` | `is_alpha of value` | Letters only |
| `is_alphanumeric` | `is_alphanumeric of value` | Letters and digits |
| `is_email` | `is_email of value` | Basic email format |
| `is_integer` | `is_integer of value` | Whole number |
| `is_nonempty` | `is_nonempty of value` | Non-empty string/list |
| `is_number` | `is_number of value` | Number, or a decimal string with a digit |
| `is_one_of` | `is_one_of of [val, allowed]` | Value in allowed list |
| `is_url` | `is_url of value` | Basic URL format |
| `validate_all` | `validate_all of checks` | Run multiple checks |

**`in_range`** · `[val, lo, hi]` → boolean

```eigenscript fragment
import validate
print of validate.in_range of [3, 1, 5]
```

**`is_alpha`** · `value` → boolean

```eigenscript fragment
import validate
print of validate.is_alpha of "abc"
```

**`is_alphanumeric`** · `value` → boolean

```eigenscript fragment
import validate
print of validate.is_alphanumeric of "abc1"
```

**`is_email`** · `value` → boolean

```eigenscript fragment
import validate
print of validate.is_email of "me@example.org"
```

**`is_integer`** · `value` → boolean

```eigenscript fragment
import validate
print of validate.is_integer of "42"
```

**`is_nonempty`** · `value` → boolean

```eigenscript fragment
import validate
print of validate.is_nonempty of "hello"
```

**`is_number`** · `value` → boolean

```eigenscript fragment
import validate
print of validate.is_number of "3.5"
```

**`is_one_of`** · `[val, allowed]` → boolean

```eigenscript fragment
import validate
print of validate.is_one_of of ["a", ["a", "b"]]
```

**`is_url`** · `value` → boolean

```eigenscript fragment
import validate
print of validate.is_url of "https://example.org"
```

**`validate_all`** · `checks` → failed descriptions

```eigenscript fragment
import validate
checks is [["3", validate.is_number, "numeric"]]
print of validate.validate_all of checks
```

<!-- api:end -->

A decimal string is an optional leading `-`, at most one `.`, and at least one digit (`0`, `-1`, `.5`, `1.`). A dot with no digit (`.` and `-.`) is not a number, and `is_integer` does not treat it as zero.

### lib/base64.eigs — Base64

| Function | Signature | Description |
|----------|-----------|-------------|
| `b64encode` | `b64encode of data` | Encode with the RFC 4648 standard alphabet (`+` and `/`) |
| `b64decode` | `b64decode of text` | Decode the standard alphabet |
| `urlsafe_b64encode` | `urlsafe_b64encode of data` | Encode with the URL-safe alphabet (`-` and `_`) |
| `urlsafe_b64decode` | `urlsafe_b64decode of text` | Decode the URL-safe alphabet |

Encoders accept a string, buffer or list of integer bytes (0–255) and include
`=` padding when needed. Both decoders require that padding. They raise
`value` for whitespace, characters outside their own alphabet, misplaced
padding or data after padding. Unused low bits in the last digit are ignored.
For example, both `YQ==` and `YR==` decode to `a`.

### lib/url.eigs — URL components and form data

| Function | Signature | Description |
|----------|-----------|-------------|
| `quote` | `quote of [s, safe]` | Escape bytes, leaving `/` safe by default. A space becomes `%20` |
| `unquote` | `unquote of s` | Decode percent escapes and keep literal `+` |
| `quote_plus` | `quote_plus of [s, safe]` | Escape a form field. The default safe set is empty and a space becomes `+` |
| `unquote_plus` | `unquote_plus of s` | Read literal `+` as space and decode percent escapes |
| `urlencode` | `urlencode of pairs` | Join form-encoded name/value pairs with `&` |
| `parse_query` | `parse_query of qs` | Return an ordered list of decoded name/value pairs |

Both quoting functions accept a string, buffer or list of bytes. ASCII letters,
digits and `-._~` always pass through, as do ASCII characters in the optional `safe`
string. Other escaped bytes use uppercase hex. Pass `""` as the second argument
to `quote` to escape a slash inside a path segment. Decoding preserves bytes
without interpreting UTF-8. A malformed `%` escape raises `value` with its
byte offset.

Give `urlencode` a list of pairs to preserve duplicate keys, or a dictionary
to use its key order. Keys are strings. Values are strings or numbers, with
numbers formatted by `str`. Pass the query without its leading `?` to
`url.parse_query`. It skips empty fields, splits each field at its first
`=` before decoding and keeps blank names and values. A missing `=` gives
an empty value. For example, `x=a+b&x=%2B&flag` yields
`[["x", "a b"], ["x", "+"], ["flag", ""]]`.

Both modules encode and decode all byte values, including NUL.

### lib/http.eigs — HTTP Server Helpers

Build with `make server` for routing and serving. For outbound requests use
[`http_fetch`](BUILTINS.md#outbound-http), which returns the response status,
headers, body and final `url`. It follows redirects by default and records the entire call as one result for replay.

| Function | Signature | Description |
|----------|-----------|-------------|
| `route_get` | `route_get of [path, body]` | Register GET route with a literal body (not a callback — see `http_route`) |
| `route_post` | `route_post of [path, body]` | Register POST route with a literal body (not a callback — see `http_route`) |
| `json_response` | `json_response of data` | Build JSON response |
| `text_response` | `text_response of string` | Build text response |
| `error_response` | `error_response of [code, msg]` | Return a JSON body containing the code and message; sets no status or headers. In a code route it still answers 200 unless the route sets a status with `http_respond` |
| `start_server` | `start_server of port` | Bind and serve |

### lib/queue.eigs — Queue, Stack, and Priority Queue

All operations mutate the original structure. Enqueue and both pushes return
that structure. In each pop result, `rest` is the same object, so aliases see
the change. Empty pops and peeks give a null item. Use `queue_size`,
`stack_size`, `pq_size` and `queue_empty`, `stack_empty` and `pq_empty`.

The FIFO uses two stacks. Each item moves between stacks at most once,
giving amortised O(1) queue and stack ends. The binary min-heap sifts along
one path for O(log n) push and pop. Equal priorities come out in insertion
order, even when the items themselves cannot be compared.

| Function | Signature | Description |
|----------|-----------|-------------|
| `queue_new` | `queue_new of null` | New FIFO queue |
| `enqueue` | `enqueue of [q, item]` | Add to back |
| `dequeue` | `dequeue of q` | [item, rest] from front |
| `peek` | `peek of q` | Front item |
| `stack_new` | `stack_new of null` | New LIFO stack |
| `push` | `push of [s, item]` | Push to top |
| `pop` | `pop of s` | [item, rest] from top |
| `stack_peek` | `stack_peek of s` | Top item |
| `pq_new` | `pq_new of null` | New priority queue |
| `pq_push` | `pq_push of [pq, priority, item]` | Insert with priority |
| `pq_pop` | `pq_pop of pq` | [item, rest] (min first) |
| `pq_peek` | `pq_peek of pq` | Lowest-priority item |

### lib/state.eigs — Finite State Machine

| Function | Signature | Description |
|----------|-----------|-------------|
| `sm_new` | `sm_new of "initial"` | Create state machine |
| `sm_add_transition` | `sm_add_transition of [sm, from, event, to]` | Add rule |
| `sm_send` | `sm_send of [sm, event]` | Trigger transition |
| `sm_try_send` | `sm_try_send of [sm, event]` | Trigger or no-op |
| `sm_can_send` | `sm_can_send of [sm, event]` | `true` if valid |
| `sm_state` | `sm_state of sm` | Current state |
| `sm_history` | `sm_history of sm` | State history |
| `sm_is` | `sm_is of [sm, "state"]` | Check current state |
| `sm_reset` | `sm_reset of sm` | Reset to initial |
| `sm_available_events` | `sm_available_events of sm` | Valid events |
| `sm_transitions_from` | `sm_transitions_from of [sm, state]` | Transitions list |

```eigenscript
load_file of "lib/state.eigs"
sm is sm_new of "idle"
sm is sm_add_transition of [sm, "idle", "start", "running"]
sm is sm_add_transition of [sm, "running", "stop", "idle"]
sm is sm_add_transition of [sm, "running", "error", "failed"]
sm is sm_send of [sm, "start"]
print of (sm_state of sm)
print of (sm_can_send of [sm, "stop"])
```
```output
running
true
```

### lib/template.eigs — String Templating

{% raw %}
| Function | Signature | Description |
|----------|-----------|-------------|
| `render` | `render of [template, vars]` | Interpolate `{{key}}` |
| `render_file` | `render_file of [path, vars]` | Load and render |
| `render_lines` | `render_lines of [template, vars]` | Render to line list |
| `render_each` | `render_each of [template, items, key]` | Render per item |
| `render_block` | `render_block of [template, vars, cond]` | Conditional render |
| `template_fill` | `template_fill of [template, key, value]` | Single-variable shorthand |

```eigenscript
load_file of "lib/template.eigs"
vars is [["name", "World"], ["version", "0.5"]]
msg is render of ["{{name}} is running v{{version}}", vars]
print of msg
```
```output
World is running v0.5
```
{% endraw %}

### lib/eigen.eigs — Meta-Circular Interpreter

The meta-interpreter honours the `report` / `report_value` reservation
(#1102, mirrored here by #1111) at the same stage as the runtime — its
tokenizer lexes both words as a reserved token and its parser rejects every
binding position (assignment, `define` name, parameter, loop/comprehension/
catch/lambda variable, bare value use) and every non-identifier operand
(`report of 5`, `report_value of (x + 1)`) with a parse error carrying the
runtime's E005 text: `parse error line N: 'report' is a reserved observer
form; use it with 'of variable', never as a binding [E005]` (operands:
`... requires a variable name operand [E005]`). `report of x` /
`report_value of x` over a bound identifier (parentheses allowed) and dict
fields such as `d.report` work as in the runtime. The classification itself
is the meta-interpreter's value-only bridge, without the host's binding
trajectories: `equilibrium` for ordinary values and `opaque` for host
functions. `tests/test_meta_parity.eigs` pins that native and meta agree on
each of these probes. The meta-interpreter remains a separate, partial
implementation of the language.

`import NAME` inside meta-interpreted source resolves the module the way the
runtime's resolver does — `lib/NAME.eigs` and `NAME.eigs` relative to the
working directory, then the stdlib root beside the interpreter binary — and
**raises** `import: module 'NAME' not found` when nothing resolves. It used to
read `lib/NAME.eigs` with `read_text`, which is working-directory-relative and
formerly answered `""` for an absent path, so an import that did not resolve
produced a silently EMPTY namespace instead of an error. File I/O failures now
raise `io` with the path and OS reason, while an actually empty file still returns
`""`. The
namespace itself follows the runtime's rule (#1057): a public module binding is
readable and writable through it (`M.x`, `M.x is v`), and a `_`-prefixed module
binding is neither projected nor written. `tests/test_meta_parity.eigs` asserts
each of those on both evaluators, and pins one gap that remains: a module
FUNCTION cannot read a module global in the meta-interpreter, because a call
env is parented on the caller's env rather than on the definition env.

| Function | Signature | Description |
|----------|-----------|-------------|
| `eigen_tokenize` | `eigen_tokenize of source` | Tokenize source string into token list |
| `eigen_parse` | `eigen_parse of tokens` | Parse token list into AST |
| `eigen_eval` | `eigen_eval of [ast, env]` | Evaluate AST in environment, return value |
| `eigen_run` | `eigen_run of source` | Evaluate source string end-to-end |

```eigenscript fragment
load_file of "lib/eigen.eigs"
tokens is eigen_tokenize of "x is 2 + 3"
ast is eigen_parse of tokens
result is eigen_run of "x is 2 + 3"
```

## Writing Library Functions

Follow these conventions:

1. **Header**: Use the standard format with `# ====` borders, module name, and
   complete usage examples.

2. **API comments**. For retained modules, attach an
   [API entry](BUILTINS.md#writing-api-entries) to each public definition.
   Use the file stem as its section. Run `python3 tools/api_reference.py`
   to update the tables. The editor reads the same entries when it builds.
   Modules [marked for relocation or removal](../design/stdlib-dispositions.md)
   keep their existing signatures while in this tree.

3. **Names and arguments**. For both builtins and libraries, use
   `snake_case` (lint W027 on function definitions). Prefix global builtins
   by domain unless the name is standard in Python, Lua, Go or JavaScript,
   such as `split` or `join`. Library functions omit the module prefix.
   Put the subject first, then the pattern, key or index, then the payload.
   In-place copies and accumulations take the destination first. Mathematical
   functions follow conventional notation.

4. **Validation**. Raise when an operation cannot honor an argument.
   Absence is `null`. A probe may document a sentinel, such as `-1` for
   an `index_of` miss or `""` for `char_at` at end of input. Removal,
   insertion, slicing and parsing must report invalid input.

5. **No side effects**: Library functions should return values, not print.
   Exception: auth/sanitize modules that manage state.

Example:
```eigenscript fragment
# ---- my_func: description of what it does ----
# @api {"name":"my_func","section":"sample","signature":"my_func of [a, b]","summary":"Add two numbers","args":"Two numbers","returns":"Sum","example":"print of my_func of [2, 3]"}
define my_func as:
    a is n[0]
    b is n[1]
    result is a + b            # ... implementation ...
    return result
```

## STEM & Numeric Libraries

### lib/stats.eigs

Descriptive statistics over flat lists of numbers. Population and sample variants where they differ.

| Function | Signature | Description |
|---|---|---|
| `stats_sum` | `stats_sum of vals` | sum of all values |
| `count` | `count of vals` | number of values |
| `stats_mean` | `stats_mean of vals` | arithmetic mean |
| `median` | `median of vals` | middle value (sort + pick middle) |
| `mode` | `mode of vals` | most common value |
| `variance` | `variance of vals` | POPULATION variance (divides by N); use `variance_sample` for a sample |
| `variance_sample` | `variance_sample of vals` | sample variance with Bessel's correction (divides by N-1). |
| `std_dev` | `std_dev of vals` | population standard deviation (sqrt of population variance) |
| `std_dev_sample` | `std_dev_sample of vals` | sample standard deviation (sqrt of sample variance) |
| `range_of` | `range_of of vals` | max - min |
| `quantile` | `quantile of [vals, q]` | q-th quantile (0 to 1), linear interpolation |
| `percentile` | `percentile of [vals, p]` | p-th percentile (0 to 100) |
| `iqr` | `iqr of vals` | interquartile range (Q3 - Q1) |
| `histogram` | `histogram of [vals, bins]` | return list of {lo, hi, count} dicts |
| `normalize` | `normalize of vals` | scale values to 0-1 range |
| `z_scores` | `z_scores of vals` | standardize (subtract mean, divide by std_dev) |
| `covariance` | `covariance of [xs, ys]` | covariance of two lists |
| `correlation` | `correlation of [xs, ys]` | Pearson correlation coefficient |
| `describe` | `describe of vals` | return dict with count, mean, median, std_dev, min, max, q25, q75 |

`stats_sum` is exact int arithmetic and raises on int overflow. The real-valued
statistics (`stats_mean`, the even-length `median`, the variances and standard
deviations, `z_scores`, `covariance`, `correlation`, `describe`) add exactly
while no step can overflow and in floats from there, so their sums no longer
overflow on a list of large ints such as `[5e18, 5e18]` (#2497). A sum that fits
in int64 stays exact, so every result that did not raise before is unchanged.
Functions that subtract values (`quantile`, `percentile`, `iqr`,
`range_of`, `histogram`, `normalize`, and `describe`'s `q25`/`q75`) can still
raise integer overflow, e.g. on `[-5e18, 5e18]`.

`stats.stats_mean` and `stats.median` already exist — reach for them instead of
re-deriving a `_pr_mean`/`_pr_median`. This example is executed and checked
byte-for-byte by the suite (`tests/test_doc_examples.py`, section [89]):

```eigenscript
import stats
import data

scores is [88, 92, 79, 95, 73]
print of (stats.stats_mean of scores)
print of (stats.median of scores)

rows is data.df_from_rows of [["name", "score"], [["Ada", 90], ["Bo", 70]]]
print of (data.df_mean of [rows, "score"])
```
```output
85.4
88
80.0
```

### lib/data.eigs

DataFrame operations on lists of dicts (each dict is a row with the same keys).

| Function | Signature | Description |
|---|---|---|
| `df_from_csv` | `df_from_csv of path` | read an RFC 4180 CSV file (including quoted commas, doubled quotes, and embedded CR/LF); first row is headers, returns list of dicts. A cell becomes a number only when the whole cell is numeric (`validate.is_number`: optional `-`, digits, at most one `.`); text, empty cells and numeric-prefix text like `12abc` stay strings |
| `df_from_rows` | `df_from_rows of [headers, rows]` | headers is list of strings, rows is list of lists |
| `df_new` | `df_new of _headers` | empty dataframe (returns empty list) |
| `df_select` | `df_select of [df, columns]` | returns new df with only specified columns |
| `df_where` | `df_where of [df, pred]` | filter rows where pred(row) is truthy |
| `df_head` | `df_head of [df, n]` | first n rows |
| `df_tail` | `df_tail of [df, n]` | last n rows |
| `df_slice` | `df_slice of [df, start, cnt]` | rows from non-negative start index, count rows; raises when start is negative |
| `df_sort_by` | `df_sort_by of [df, column, asc]` | sort by column value. asc=1 ascending, asc=0 descending. |
| `df_map` | `df_map of [df, column, fn]` | apply fn to each value in column, return new df |
| `df_add_column` | `df_add_column of [df, name, fn]` | add computed column where fn(row) returns value |
| `df_rename` | `df_rename of [df, old_name, new_name]` | rename a column |
| `df_drop` | `df_drop of [df, columns]` | remove columns (opposite of select) |
| `df_group_by` | `df_group_by of [df, column, agg_column, agg_fn]` | group rows by column, apply agg_fn to agg_column. |
| `df_count` | `df_count of df` | number of rows |
| `df_sum` | `df_sum of [df, column]` | sum of column values |
| `df_mean` | `df_mean of [df, column]` | mean of column values |
| `df_min` | `df_min of [df, column]` | min value in column |
| `df_max` | `df_max of [df, column]` | max value in column |
| `df_unique` | `df_unique of [df, column]` | unique values in column |
| `df_join` | `df_join of [left, right, on]` | inner join on column name |
| `df_left_join` | `df_left_join of [left, right, on]` | left join, keep all left rows |
| `df_to_csv` | `df_to_csv of [df, path]` | write dataframe as RFC 4180 CSV, quoting commas, quotes, CR/LF, and boundary whitespace |
| `df_to_table` | `df_to_table of df` | format as aligned text table (returns string) |
| `df_column` | `df_column of [df, name]` | extract single column as flat list |
| `df_columns` | `df_columns of df` | return list of column names (keys of first row) |
| `df_describe` | `df_describe of [df, column]` | return dict with count, mean, min, max, sum for a numeric column |

### lib/probability.eigs

Combinatorics, distributions (binomial, Poisson, normal, exponential, uniform — pmf/pdf + cdf), Bayesian inference, expected value/variance, chi-squared statistic.

| Function | Signature | Description |
|---|---|---|
| `factorial` | `factorial of n` | n! for integral n; raises on a non-integer argument |
| `combinations` | `combinations of [n, k]` | C(n, k) = n! / (k! * (n-k)!) |
| `permutations` | `permutations of [n, k]` | P(n, k) = n! / (n-k)! |
| `binomial_pmf` | `binomial_pmf of [n, k, p]` | P(X=k) = C(n,k) * p^k * (1-p)^(n-k) |
| `binomial_cdf` | `binomial_cdf of [n, k, p]` | P(X <= k) = sum_{i=0}^{k} binomial_pmf(n, i, p) |
| `poisson_pmf` | `poisson_pmf of [k, lam]` | P(X=k) = lambda^k * e^(-lambda) / k!. A negative count `k` raises, and so does a fractional count where the direct formula is used (`poisson_pmf of [1.5, 2]`) |
| `poisson_cdf` | `poisson_cdf of [k, lam]` | P(X <= k) = sum_{i=0}^{k} poisson_pmf(i, lambda) |
| `normal_pdf` | `normal_pdf of [x, mu, sigma]` | phi(x) = (1 / (sigma * sqrt(2*pi))) * exp(-(x-mu)^2 / (2*sigma^2)) |
| `normal_cdf_approx` | `normal_cdf_approx of x` | Abramowitz & Stegun approximation for Phi(x) (standard normal CDF) |
| `exponential_pdf` | `exponential_pdf of [x, lam]` | f(x) = lambda * e^(-lambda * x) for x >= 0 |
| `exponential_cdf` | `exponential_cdf of [x, lam]` | F(x) = 1 - e^(-lambda * x) for x >= 0 |
| `uniform_pdf` | `uniform_pdf of [x, a, b]` | 1/(b-a) if a <= x <= b, else 0 |
| `uniform_cdf` | `uniform_cdf of [x, a, b]` | (x-a)/(b-a) clamped to [0,1] |
| `bayes` | `bayes of [prior, likelihood, evidence]` | P(A\|B) = P(B\|A) * P(A) / P(B) |
| `expected_value` | `expected_value of [values, probabilities]` | E[X] = sum xi * pi |
| `variance_discrete` | `variance_discrete of [values, probabilities]` | Var(X) = sum pi * (xi - E[X])^2 |
| `chi_squared_stat` | `chi_squared_stat of [observed, expected]` | chi^2 = sum (O - E)^2 / E |

### lib/linalg.eigs

Pure-EigenScript matrices (lists of lists) and vectors: transpose/multiply/determinant/inverse, dot/cross/norm/project, linear solve, least squares, 2×2 eigen-decomposition. For GPU-style element-wise tensor math see BUILTINS.md.

| Function | Signature | Description |
|---|---|---|
| `mat_new` | `mat_new of [rows, cols, fill]` | create rows x cols matrix filled with fill value |
| `mat_identity` | `mat_identity of n` | n x n identity matrix |
| `mat_shape` | `mat_shape of A` | returns [rows, cols] |
| `mat_row` | `mat_row of [A, i]` | extract row i |
| `mat_col` | `mat_col of [A, j]` | extract column j |
| `mat_trace` | `mat_trace of A` | sum of diagonal elements |
| `mat_transpose` | `mat_transpose of A` | transpose matrix |
| `mat_add` | `mat_add of [A, B]` | element-wise addition |
| `mat_sub` | `mat_sub of [A, B]` | element-wise subtraction |
| `mat_scale` | `mat_scale of [A, scalar]` | multiply all elements by scalar |
| `mat_mul` | `mat_mul of [A, B]` | matrix multiplication (nested loops, not tensor builtin) |
| `mat_det` | `mat_det of A` | determinant via cofactor expansion (2x2, 3x3) or LU for general; the LU path treats only an exactly zero pivot column as singular |
| `mat_inverse` | `mat_inverse of A` | Matrix inverse via Gauss-Jordan elimination |
| `vec_add` | `vec_add of [a, b]` | element-wise addition |
| `vec_sub` | `vec_sub of [a, b]` | element-wise subtraction |
| `vec_scale` | `vec_scale of [a, s]` | scalar multiplication |
| `vec_dot` | `vec_dot of [a, b]` | dot product |
| `vec_cross` | `vec_cross of [a, b]` | 3D cross product |
| `vec_norm` | `vec_norm of a` | Euclidean norm |
| `vec_normalize` | `vec_normalize of a` | unit vector |
| `vec_angle` | `vec_angle of [a, b]` | angle between vectors (radians) |
| `vec_project` | `vec_project of [a, b]` | project a onto b |
| `solve_linear` | `solve_linear of [A, b]` | Solve Ax = b via Gaussian elimination with partial pivoting. A singular system RAISES (`solve_linear: singular system -- pivot ... at column N`) rather than returning null (#1047); `mat_inverse` raises the same way |
| `least_squares` | `least_squares of [A, b]` | Solve overdetermined Ax ~ b via normal equations |
| `eigenvalues_2x2` | `eigenvalues_2x2 of A` | eigenvalues of 2x2 matrix via characteristic polynomial |
| `eigenvectors_2x2` | `eigenvectors_2x2 of A` | eigenvectors for each eigenvalue of 2x2 matrix |
| `charpoly` | `charpoly of A` | characteristic polynomial coefficients of any square A (Faddeev-LeVerrier); monic, leading 1 implied |
| `eigenvalues` | `eigenvalues of A` | all n eigenvalues of any square A as complex `[re, im]` pairs — handles conjugate pairs, which `eigenvalues_2x2` refuses |

### lib/complex.eigs

Complex numbers as two-element `[re, im]` lists — the shape
`engineering.dft` already returns.

| Function | Signature | Notes |
|---|---|---|
| `complex_add` / `sub` / `mul` | `mul of [a, b]` | complex arithmetic |
| `div` | `div of [a, b]` | scaled division; returns `null` only when both parts of b are zero |
| `neg` / `conj` | `conj of a` | negation flips both components, conjugation only the imaginary one |
| `scale` | `scale of [a, s]` | multiply by a REAL scalar |
| `mag` / `mag2` | `mag of a` | scaled, overflow-safe modulus; and its unscaled square without the `sqrt` |
| `arg` | `arg of a` | argument in radians, `(-pi, pi]`, via `atan2` |
| `to_polar` / `from_polar` | `to_polar of a` | `[re, im]` <-> `[modulus, argument]` |
| `eq_near` | `eq_near of [a, b, tol]` | compares BOTH components — not a modulus test |
| `poly_eval` | `poly_eval of [coeffs, z]` | Horner on the monic polynomial |
| `poly_roots` | `poly_roots of coeffs` | all n complex roots (Durand-Kerner) |
| `poly_roots_tuned` | `poly_roots_tuned of [coeffs, iters, tol]` | same, with the iteration cap and tolerance exposed |

Coefficient convention, shared with `linalg.charpoly`: `[c1 ... cn]` means
the monic polynomial `z^n + c1 z^(n-1) + ... + cn`, so `[3, 2]` is
`z^2 + 3z + 2`. The leading 1 is implied and never appears in the list.

### lib/calculus.eigs

Numerical differentiation, integration (trapezoidal/Simpson/Monte Carlo), root finding (bisection/Newton/secant), ODEs (Euler, RK4 scalar and system), Taylor series, interpolation.

| Function | Signature | Description |
|---|---|---|
| `derivative` | `derivative of [f, x, h]` | central difference f'(x) ~ (f(x+h) - f(x-h)) / (2h) |
| `second_derivative` | `second_derivative of [f, x, h]` | f''(x) ~ (f(x+h) - 2f(x) + f(x-h)) / h^2 |
| `partial_derivative` | `partial_derivative of [f, vars, index, h]` | partial derivative of f(vars) with respect to vars[index] |
| `gradient` | `gradient of [f, vars, h]` | gradient vector [df/dx1, df/dx2, ...] |
| `integrate_trapezoidal` | `integrate_trapezoidal of [f, a, b, n]` | trapezoidal rule with n intervals |
| `integrate_simpson` | `integrate_simpson of [f, a, b, n]` | Simpson's 1/3 rule (n must be even) |
| `integrate_midpoint` | `integrate_midpoint of [f, a, b, n]` | midpoint rule |
| `integrate_monte_carlo` | `integrate_monte_carlo of [f, a, b, n]` | Monte Carlo integration |
| `bisection` | `bisection of [f, a, b, tol]` | find x where f(x)=0 in [a,b] |
| `newton_raphson` | `newton_raphson of [f, df, x0, tol, max_iter]` | Newton's method x_{n+1} = x_n - f(x_n)/f'(x_n) |
| `secant_method` | `secant_method of [f, x0, x1, tol, max_iter]` | derivative-free root finding |
| `euler_method` | `euler_method of [f, y0, t0, t1, n]` | solve y' = f(t, y) from t0 to t1 with n steps |
| `rk4_method` | `rk4_method of [f, y0, t0, t1, n]` | 4th-order Runge-Kutta for scalar ODE y' = f(t, y) |
| `rk4_system` | `rk4_system of [f, y0, t0, t1, n]` | RK4 for systems y' = f(t, y) where y is a vector |
| `taylor_exp` | `taylor_exp of [x, terms]` | e^x = sum x^n / n! |
| `taylor_sin` | `taylor_sin of [x, terms]` | sin(x) = sum (-1)^n * x^(2n+1) / (2n+1)! |
| `taylor_cos` | `taylor_cos of [x, terms]` | cos(x) = sum (-1)^n * x^(2n) / (2n)! |
| `lagrange_interpolation` | `lagrange_interpolation of [xs, ys, x]` | Lagrange polynomial interpolation at point x |
| `linear_interpolation` | `linear_interpolation of [x0, y0, x1, y1, x]` | linear interpolation between (x0,y0) and (x1,y1) at x |

### lib/optimize.eigs

**Observer-aware.** Gradient descent with observer-adaptive learning rate, multi-variable optimization, simulated annealing, golden-section search, genetic algorithm. All use `report of loss` for automatic convergence detection.

| Function | Signature | Description |
|---|---|---|
| `gradient_descent` | `gradient_descent of [f, x0, lr, max_iter]` | 1D observer-adaptive gradient descent |
| `gradient_descent_multi` | `gradient_descent_multi of [f, x0, lr, max_iter]` | multi-variable observer-adaptive gradient descent |
| `simulated_annealing` | `simulated_annealing of [f, x0, T0, cooling, max_iter]` | observer-convergence-aware SA |
| `golden_section` | `golden_section of [f, a, b, max_iter]` | 1D minimization with observer convergence |
| `genetic_optimize` | `genetic_optimize of [fitness_fn, bounds, pop_size, generations]` | GA with observer convergence detection |

### lib/numerics.eigs

**Observer-aware.** Jacobi/Gauss-Seidel iterative solvers, power iteration for the dominant eigenvalue, fixed-point iteration. Observer detects residual convergence.

| Function | Signature | Description |
|---|---|---|
| `jacobi_solve` | `jacobi_solve of [A, b, max_iter]` | solve Ax = b via Jacobi iteration |
| `gauss_seidel_solve` | `gauss_seidel_solve of [A, b, max_iter]` | solve Ax = b via Gauss-Seidel (in-place updates) |
| `power_iteration` | `power_iteration of [A, max_iter]` | find dominant eigenvalue and eigenvector |
| `fixed_point` | `fixed_point of [g, x0, max_iter]` | find x where g(x) = x |

### lib/simulation.eigs

**Observer-aware.** Generic equilibrium detector, stability analyzer, spring-mass-damper, Lotka-Volterra predator-prey, 1D heat equation.

| Function | Signature | Description |
|---|---|---|
| `simulate_to_equilibrium` | `simulate_to_equilibrium of [step_fn, state, max_steps]` | run step_fn until observer detects equilibrium |
| `analyze_stability` | `analyze_stability of time_series` | classify behavior of a time series via observer |
| `spring_mass_damper` | `spring_mass_damper of [m, k, c, x0, v0, dt, duration]` | simulate damped harmonic oscillator |
| `lotka_volterra` | `lotka_volterra of [prey0, pred0, alpha, beta, gamma, delta, dt, duration]` | predator-prey simulation |
| `heat_equation_1d` | `heat_equation_1d of [initial, dx, dt, alpha, steps]` | 1D heat diffusion with observer equilibrium detection |

### lib/experiment.eigs

**Observer-aware.** Measurement stability tracking, routed-displacement
outlier detection, convergence-rate estimation, behavioural regime detection.
Compatibility record keys `entropy` and `dH` carry numeric value and
displacement for numeric measurements; non-numeric measurements retain
entropy/dH. Initial numeric displacements are null.

| Function | Signature | Description |
|---|---|---|
| `track_measurements` | `track_measurements of values` | annotate each measurement with observer state |
| `is_measurement_stable` | `is_measurement_stable of [values, min_stable_count]` | check if recent measurements are stable |
| `detect_entropy_spikes` | `detect_entropy_spikes of [values, threshold]` | find anomalies via routed displacement (numeric Δv; non-numeric dH) |
| `convergence_rate` | `convergence_rate of values` | estimate how fast a sequence converges |
| `detect_regimes` | `detect_regimes of values` | identify behavioral phase transitions |

### lib/geometry.eigs

Computational geometry: 2D/3D points and vectors, line/segment intersection, triangles, polygons (shoelace, point-in-polygon, convexity), convex hull (Andrew's monotone chain), circles, 2D transforms, Hausdorff distance, solid geometry.

| Function | Signature | Description |
|---|---|---|
| `point2` | `point2 of [x, y]` | 2D point [x, y] |
| `distance2d` | `distance2d of [a, b]` | Euclidean distance between two 2D points |
| `midpoint2d` | `midpoint2d of [a, b]` | Midpoint of two 2D points |
| `lerp2d` | `lerp2d of [a, b, t]` | Linear interpolation between two 2D points |
| `vec2_add` | `vec2_add of [a, b]` | Add two 2D vectors |
| `vec2_sub` | `vec2_sub of [a, b]` | Subtract two 2D vectors |
| `vec2_scale` | `vec2_scale of [a, s]` | Scale a 2D vector by a scalar |
| `vec2_dot` | `vec2_dot of [a, b]` | 2D dot product |
| `vec2_cross` | `vec2_cross of [a, b]` | 2D cross product (scalar): ax*by - ay*bx |
| `vec2_norm` | `vec2_norm of a` | Magnitude of a 2D vector |
| `vec2_normalize` | `vec2_normalize of a` | Unit vector of a 2D vector |
| `vec2_rotate` | `vec2_rotate of [v, angle]` | Rotate a 2D vector by angle (radians) |
| `vec2_perpendicular` | `vec2_perpendicular of v` | Perpendicular of a 2D vector |
| `vec2_angle` | `vec2_angle of [a, b]` | Angle between two 2D vectors (radians) |
| `point3` | `point3 of [x, y, z]` | 3D point [x, y, z] |
| `distance3d` | `distance3d of [a, b]` | Euclidean distance between two 3D points |
| `midpoint3d` | `midpoint3d of [a, b]` | Midpoint of two 3D points |
| `lerp3d` | `lerp3d of [a, b, t]` | Linear interpolation between two 3D points |
| `line_from_points` | `line_from_points of [p1, p2]` | Returns [a, b, c] coefficients for ax + by + c = 0 |
| `point_to_line_distance` | `point_to_line_distance of [point, line_p1, line_p2]` | Perpendicular distance from point to infinite line defined by two points |
| `point_to_segment_distance` | `point_to_segment_distance of [point, seg_p1, seg_p2]` | Distance from point to finite line segment |
| `closest_point_on_segment` | `closest_point_on_segment of [point, seg_p1, seg_p2]` | Project point onto segment, clamp to endpoints |
| `segment_length` | `segment_length of [p1, p2]` | Length of line segment |
| `orientation` | `orientation of [p, q, r]` | Returns 1 = counter-clockwise, -1 = clockwise, 0 = exactly collinear; the sign test is independent of coordinate scale |
| `collinear` | `collinear of [p, q, r]` | Are three points collinear? |
| `on_segment` | `on_segment of [p, q, r]` | Is q on segment pr? (assuming collinear) |
| `segments_intersect` | `segments_intersect of [a1, a2, b1, b2]` | Do two line segments intersect? |
| `line_intersection` | `line_intersection of [a1, a2, b1, b2]` | Returns point or null if parallel |
| `triangle_area` | `triangle_area of [a, b, c]` | Area via cross product: 0.5 * \|AB x AC\| |
| `triangle_centroid` | `triangle_centroid of [a, b, c]` | Average of vertices |
| `triangle_circumcenter` | `triangle_circumcenter of [a, b, c]` | Center of circumscribed circle |
| `triangle_incenter` | `triangle_incenter of [a, b, c]` | Center of inscribed circle |
| `point_in_triangle` | `point_in_triangle of [p, a, b, c]` | Is point inside a non-degenerate triangle? Edge and vertex points return true; degenerate triangles return false |
| `barycentric_coords` | `barycentric_coords of [p, a, b, c]` | Returns [u, v, w] barycentric coordinates |
| `triangle_circumradius` | `triangle_circumradius of [a, b, c]` | Radius of circumscribed circle |
| `triangle_inradius` | `triangle_inradius of [a, b, c]` | Radius of inscribed circle |
| `polygon_area` | `polygon_area of vertices` | Positive = counter-clockwise, negative = clockwise |
| `polygon_centroid` | `polygon_centroid of vertices` | Centroid of simple polygon |
| `polygon_perimeter` | `polygon_perimeter of vertices` | Sum of edge lengths |
| `point_in_polygon` | `point_in_polygon of [point, vertices]` | `true` when the point is inside (ray casting: an odd number of crossings) |
| `polygon_is_convex` | `polygon_is_convex of vertices` | Check if all cross products have same sign |
| `polygon_is_clockwise` | `polygon_is_clockwise of vertices` | Check winding order via signed area |
| `convex_hull` | `convex_hull of points` | Convex hull (Andrew's monotone chain) |
| `circle_from_three_points` | `circle_from_three_points of [a, b, c]` | Returns [center_x, center_y, radius] |
| `circles_intersect` | `circles_intersect of [c1x, c1y, c1r, c2x, c2y, c2r]` | Do two circles intersect? |
| `circle_intersection_points` | `circle_intersection_points of [c1x, c1y, c1r, c2x, c2y, c2r]` | Returns list of intersection points (0, 1, or 2 points) |
| `point_in_circle` | `point_in_circle of [px, py, cx, cy, r]` | Is point inside circle? |
| `circle_area` | `circle_area of r` | Area of a circle of radius r |
| `circle_circumference` | `circle_circumference of r` | Circumference of a circle of radius r |
| `translate2d` | `translate2d of [points, dx, dy]` | Translate all points by (dx, dy) |
| `rotate2d_around` | `rotate2d_around of [points, center, angle]` | Rotate all points around center by angle (radians) |
| `scale2d_from` | `scale2d_from of [points, center, sx, sy]` | Scale all points from center |
| `reflect2d` | `reflect2d of [points, line_p1, line_p2]` | Reflect points across a line defined by two points |
| `nearest_point` | `nearest_point of [query, points]` | Find nearest point in a set to the query point, returns index |
| `k_nearest` | `k_nearest of [query, points, k]` | Find k nearest points, returns list of indices |
| `bounding_box` | `bounding_box of points` | Returns [min_x, min_y, max_x, max_y] |
| `hausdorff_distance` | `hausdorff_distance of [set_a, set_b]` | Hausdorff distance: max of min distances between two point sets |
| `polygon_to_polygon_distance` | `polygon_to_polygon_distance of [poly_a, poly_b]` | Minimum distance between two polygons (vertex-to-edge) |
| `sphere_volume` | `sphere_volume of r` | Volume of a sphere |
| `sphere_surface_area` | `sphere_surface_area of r` | Surface area of a sphere |
| `cylinder_volume` | `cylinder_volume of [r, h]` | Volume of a cylinder |
| `cone_volume` | `cone_volume of [r, h]` | Volume of a cone |
| `ellipse_area` | `ellipse_area of [a, b]` | Area of an ellipse (semi-axes a, b) |

### lib/physics.eigs

14 CODATA constants + 80 functions: kinematics, projectile motion, forces, energy, waves, thermodynamics, EM, optics, special relativity, nuclear/quantum, fluid mechanics. SI units; angles in radians. Constants are bare globals (`SPEED_OF_LIGHT`, `PLANCK`, `GRAVITATIONAL`, ...).

| Function | Signature | Description |
|---|---|---|
| `displacement` | `displacement of [v0, a, t]` | displacement of [v0, a, t] -> metres |
| `final_velocity` | `final_velocity of [v0, a, t]` | final_velocity of [v0, a, t] -> m/s |
| `velocity_from_displacement` | `velocity_from_displacement of [v0, a, x]` | velocity_from_displacement of [v0, a, x] -> m/s (returns magnitude) |
| `time_of_flight` | `time_of_flight of [v0, a, x]` | time_of_flight of [v0, a, x] -> seconds |
| `projectile_range` | `projectile_range of [v0, angle]` | projectile_range of [v0, angle] -> metres |
| `projectile_max_height` | `projectile_max_height of [v0, angle]` | projectile_max_height of [v0, angle] -> metres |
| `projectile_time` | `projectile_time of [v0, angle]` | projectile_time of [v0, angle] -> seconds |
| `projectile_position` | `projectile_position of [v0, angle, t]` | projectile_position of [v0, angle, t] -> [x, y] |
| `gravitational_force` | `gravitational_force of [m1, m2, r]` | gravitational_force of [m1, m2, r] -> Newtons |
| `spring_force` | `spring_force of [k, x]` | spring_force of [k, x] -> Newtons |
| `friction_force` | `friction_force of [mu, normal]` | friction_force of [mu, normal] -> Newtons |
| `centripetal_force` | `centripetal_force of [m, v, r]` | centripetal_force of [m, v, r] -> Newtons |
| `centripetal_acceleration` | `centripetal_acceleration of [v, r]` | centripetal_acceleration of [v, r] -> m/s² |
| `momentum` | `momentum of [m, v]` | momentum of [m, v] -> kg·m/s |
| `impulse` | `impulse of [f, dt]` | impulse of [f, dt] -> N·s |
| `kinetic_energy` | `kinetic_energy of [m, v]` | kinetic_energy of [m, v] -> Joules |
| `potential_energy_gravity` | `potential_energy_gravity of [m, h]` | potential_energy_gravity of [m, h] -> Joules |
| `potential_energy_spring` | `potential_energy_spring of [k, x]` | potential_energy_spring of [k, x] -> Joules |
| `work` | `work of [f, d, angle]` | work of [f, d, angle] -> Joules |
| `power_from_work` | `power_from_work of [w, t]` | power_from_work of [w, t] -> Watts |
| `power_from_force` | `power_from_force of [f, v]` | power_from_force of [f, v] -> Watts |
| `wave_speed` | `wave_speed of [freq, wavelength]` | wave_speed of [freq, wavelength] -> m/s |
| `period` | `period of freq` | period of freq -> seconds |
| `frequency` | `frequency of per` | frequency of per -> Hz |
| `angular_frequency` | `angular_frequency of freq` | angular_frequency of freq -> rad/s |
| `wave_number` | `wave_number of wavelength` | wave_number of wavelength -> 1/m |
| `simple_harmonic_position` | `simple_harmonic_position of [amp, omega, t, phi]` | simple_harmonic_position of [amp, omega, t, phi] -> metres |
| `pendulum_period` | `pendulum_period of length` | pendulum_period of length -> seconds |
| `spring_period` | `spring_period of [m, k]` | spring_period of [m, k] -> seconds |
| `doppler_frequency` | `doppler_frequency of [f0, v_source, v_observer]` | doppler_frequency of [f0, v_source, v_observer] -> Hz |
| `standing_wave_harmonics` | `standing_wave_harmonics of [length, n, mode]` | standing_wave_harmonics of [length, n, mode] -> Hz |
| `ideal_gas_pressure` | `ideal_gas_pressure of [n, T, V]` | ideal_gas_pressure of [n, T, V] -> Pascals |
| `ideal_gas_volume` | `ideal_gas_volume of [n, T, P]` | ideal_gas_volume of [n, T, P] -> m³ |
| `ideal_gas_temperature` | `ideal_gas_temperature of [P, V, n]` | ideal_gas_temperature of [P, V, n] -> Kelvin |
| `heat_transfer` | `heat_transfer of [m, c, dT]` | heat_transfer of [m, c, dT] -> Joules |
| `thermal_expansion` | `thermal_expansion of [L0, alpha, dT]` | thermal_expansion of [L0, alpha, dT] -> metres |
| `carnot_efficiency` | `carnot_efficiency of [T_hot, T_cold]` | carnot_efficiency of [T_hot, T_cold] -> dimensionless (0 to 1) |
| `entropy_change` | `entropy_change of [Q, T]` | entropy_change of [Q, T] -> J/K |
| `stefan_boltzmann_power` | `stefan_boltzmann_power of [A, T]` | stefan_boltzmann_power of [A, T] -> Watts |
| `wien_peak_wavelength` | `wien_peak_wavelength of T` | wien_peak_wavelength of T -> metres |
| `coulomb_force` | `coulomb_force of [q1, q2, r]` | coulomb_force of [q1, q2, r] -> Newtons |
| `electric_field` | `electric_field of [q, r]` | electric_field of [q, r] -> N/C (V/m) |
| `electric_potential` | `electric_potential of [q, r]` | electric_potential of [q, r] -> Volts |
| `capacitance_parallel_plate` | `capacitance_parallel_plate of [A, d]` | capacitance_parallel_plate of [A, d] -> Farads |
| `capacitor_energy` | `capacitor_energy of [C, V]` | capacitor_energy of [C, V] -> Joules |
| `ohms_law_current` | `ohms_law_current of [V, R]` | ohms_law_current of [V, R] -> Amperes |
| `ohms_law_voltage` | `ohms_law_voltage of [I, R]` | ohms_law_voltage of [I, R] -> Volts |
| `resistor_power` | `resistor_power of [I, R]` | resistor_power of [I, R] -> Watts |
| `series_resistance` | `series_resistance of resistors` | series_resistance of [r1, r2, ...] -> Ohms |
| `parallel_resistance` | `parallel_resistance of resistors` | parallel_resistance of [r1, r2, ...] -> Ohms |
| `magnetic_force` | `magnetic_force of [q, v, B]` | magnetic_force of [q, v, B] -> Newtons |
| `solenoid_field` | `solenoid_field of [n, I]` | solenoid_field of [n, I] -> Tesla (n = turns per metre) |
| `induced_emf` | `induced_emf of [N, dflux, dt]` | induced_emf of [N, dflux, dt] -> Volts |
| `snells_law_angle` | `snells_law_angle of [n1, n2, theta1]` | snells_law_angle of [n1, n2, theta1] -> radians |
| `critical_angle` | `critical_angle of [n1, n2]` | critical_angle of [n1, n2] -> radians |
| `thin_lens` | `thin_lens of [f, do]` | thin_lens of [f, do] -> metres (image distance) |
| `magnification` | `magnification of [di, do]` | magnification of [di, do] -> dimensionless |
| `mirror_equation` | `mirror_equation of [f, do]` | mirror_equation of [f, do] -> metres |
| `photon_energy` | `photon_energy of freq` | photon_energy of freq -> Joules |
| `photon_wavelength` | `photon_wavelength of energy` | photon_wavelength of energy -> metres |
| `de_broglie_wavelength` | `de_broglie_wavelength of [m, v]` | de_broglie_wavelength of [m, v] -> metres |
| `lorentz_factor` | `lorentz_factor of v` | lorentz_factor of v -> dimensionless |
| `time_dilation` | `time_dilation of [t0, v]` | time_dilation of [t0, v] -> seconds |
| `length_contraction` | `length_contraction of [L0, v]` | length_contraction of [L0, v] -> metres |
| `relativistic_momentum` | `relativistic_momentum of [m, v]` | relativistic_momentum of [m, v] -> kg·m/s |
| `relativistic_energy` | `relativistic_energy of [m, v]` | relativistic_energy of [m, v] -> Joules |
| `rest_energy` | `rest_energy of m` | rest_energy of m -> Joules |
| `mass_energy_equivalence` | `mass_energy_equivalence of E` | mass_energy_equivalence of E -> kg |
| `half_life_remaining` | `half_life_remaining of [N0, t, half_life]` | half_life_remaining of [N0, t, half_life] -> amount remaining |
| `decay_constant` | `decay_constant of half_life` | decay_constant of half_life -> 1/s |
| `binding_energy_per_nucleon` | `binding_energy_per_nucleon of [BE, A]` | binding_energy_per_nucleon of [BE, A] -> MeV/nucleon |
| `bohr_radius_n` | `bohr_radius_n of n` | bohr_radius_n of n -> metres |
| `bohr_energy_n` | `bohr_energy_n of n` | bohr_energy_n of n -> eV |
| `hydrogen_wavelength` | `hydrogen_wavelength of [n1, n2]` | hydrogen_wavelength of [n1, n2] -> metres |
| `pressure_depth` | `pressure_depth of [rho, h]` | pressure_depth of [rho, h] -> Pascals |
| `buoyant_force` | `buoyant_force of [rho_fluid, V]` | buoyant_force of [rho_fluid, V] -> Newtons |
| `bernoulli_velocity` | `bernoulli_velocity of [P1, P2, rho]` | bernoulli_velocity of [P1, P2, rho] -> m/s |
| `flow_rate` | `flow_rate of [A, v]` | flow_rate of [A, v] -> m³/s |
| `reynolds_number` | `reynolds_number of [rho, v, L, mu]` | reynolds_number of [rho, v, L, mu] -> dimensionless |
| `viscous_drag` | `viscous_drag of [mu, r, v]` | viscous_drag of [mu, r, v] -> Newtons |

### lib/chemistry.eigs

Periodic table (36 elements H–Kr), molecular-weight parser, stoichiometry, gas laws, acids/bases (pH, Henderson-Hasselbalch), thermochemistry (Gibbs, Nernst), solution properties.

| Function | Signature | Description |
|---|---|---|
| `element` | `element of symbol` | element of symbol -> dict with name, Z, mass, en, group, period |
| `atomic_mass` | `atomic_mass of symbol` | atomic_mass of symbol -> molar mass in g/mol |
| `molecular_weight` | `molecular_weight of formula` | No parentheses support. |
| `moles_to_grams` | `moles_to_grams of [moles, molar_mass]` | moles_to_grams of [moles, molar_mass] -> grams |
| `grams_to_moles` | `grams_to_moles of [grams, molar_mass]` | grams_to_moles of [grams, molar_mass] -> moles |
| `moles_to_particles` | `moles_to_particles of moles` | moles_to_particles of moles -> number of particles |
| `molarity` | `molarity of [moles, liters]` | molarity of [moles, liters] -> mol/L |
| `dilution` | `dilution of [C1, V1, V2]` | dilution of [C1, V1, V2] -> C2  (C1*V1 = C2*V2) |
| `ideal_gas_pressure` | `ideal_gas_pressure of [n, T, V]` | ideal_gas_pressure of [n, T, V] -> Pascals |
| `boyles_law` | `boyles_law of [P1, V1, V2]` | boyles_law of [P1, V1, V2] -> P2  (P1V1 = P2V2) |
| `charles_law` | `charles_law of [V1, T1, T2]` | charles_law of [V1, T1, T2] -> V2  (V1/T1 = V2/T2) |
| `combined_gas_law` | `combined_gas_law of [P1, V1, T1, T2, V2]` | P1V1/T1 = P2V2/T2  =>  P2 = P1*V1*T2 / (T1*V2) |
| `daltons_partial_pressure` | `daltons_partial_pressure of pressures` | daltons_partial_pressure of pressures_list -> P_total = sum |
| `ph` | `ph of H_conc` | ph of H_concentration -> pH = -log10([H+]) |
| `poh` | `poh of OH_conc` | poh of OH_concentration -> pOH = -log10([OH-]) |
| `ph_to_concentration` | `ph_to_concentration of ph_val` | ph_to_concentration of ph_val -> [H+] = 10^(-pH) |
| `ph_from_poh` | `ph_from_poh of poh_val` | ph_from_poh of poh_val -> pH = 14 - pOH |
| `buffer_ph` | `buffer_ph of [pka, acid_conc, base_conc]` | pH = pKa + log10([A-]/[HA]) |
| `enthalpy_reaction` | `enthalpy_reaction of [products_H, reactants_H]` | ΔH = ΣH_products - ΣH_reactants |
| `gibbs_free_energy` | `gibbs_free_energy of [dH, T, dS]` | gibbs_free_energy of [dH, T, dS] -> ΔG = ΔH - T*ΔS |
| `equilibrium_constant_from_gibbs` | `equilibrium_constant_from_gibbs of [dG, T]` | equilibrium_constant_from_gibbs of [dG, T] -> K = e^(-ΔG/(RT)) |
| `nernst_equation` | `nernst_equation of [E0, n, Q, T]` | nernst_equation of [E0, n, Q, T] -> E = E0 - (RT/(nF))*ln(Q) |
| `mass_percent` | `mass_percent of [solute_mass, solution_mass]` | mass_percent of [solute_mass, solution_mass] -> percent |
| `ppm` | `ppm of [solute_mass, solution_mass]` | ppm of [solute_mass, solution_mass] -> parts per million |
| `osmotic_pressure` | `osmotic_pressure of [M, T, i]` | osmotic_pressure of [M, T, i] -> π = iMRT  (Pascals) |
| `boiling_point_elevation` | `boiling_point_elevation of [Kb, m, i]` | boiling_point_elevation of [Kb, m, i] -> ΔT = i*Kb*m |
| `freezing_point_depression` | `freezing_point_depression of [Kf, m, i]` | freezing_point_depression of [Kf, m, i] -> ΔT = i*Kf*m |

### lib/biology.eigs

Population dynamics, genetics (Hardy-Weinberg, Punnett squares), molecular biology (DNA complement, transcription, full 64-codon translation), enzyme kinetics (Michaelis-Menten), ecology (Shannon/Simpson diversity).

| Function | Signature | Description |
|---|---|---|
| `exponential_growth` | `exponential_growth of [N0, r, t]` | exponential_growth of [N0, r, t] -> N = N0 * e^(rt) |
| `logistic_growth` | `logistic_growth of [N0, K, r, t]` | logistic_growth of [N0, K, r, t] -> N = K / (1 + ((K-N0)/N0)*e^(-rt)) |
| `doubling_time` | `doubling_time of r` | doubling_time of r -> t = ln(2)/r |
| `carrying_capacity_estimate` | `carrying_capacity_estimate of [N, dN, r]` | carrying_capacity_estimate of [N, dN, r] -> K = N / (1 - (1/r)*(dN/N)) |
| `hardy_weinberg` | `hardy_weinberg of p` | Given allele frequency p, returns genotype frequencies |
| `punnett_square` | `punnett_square of [parent1, parent2]` | parent1 and parent2 are 2-character strings like "Aa", "Bb" |
| `complement` | `complement of dna` | complement of dna -> DNA complement (A<->T, G<->C) |
| `transcribe` | `transcribe of dna` | transcribe of dna -> RNA (T -> U) |
| `gc_content` | `gc_content of sequence` | gc_content of sequence -> fraction of G+C in sequence |
| `translate` | `translate of rna` | Starts at first AUG, stops at stop codon |
| `michaelis_menten` | `michaelis_menten of [Vmax, Km, S]` | michaelis_menten of [Vmax, Km, S] -> v = Vmax*[S]/(Km+[S]) |
| `lineweaver_burk` | `lineweaver_burk of [Vmax, Km, S]` | lineweaver_burk of [Vmax, Km, S] -> 1/v = (Km/Vmax)*(1/[S]) + 1/Vmax |
| `turnover_number` | `turnover_number of [Vmax, Et]` | turnover_number of [Vmax, Et] -> kcat = Vmax/[Et] |
| `catalytic_efficiency` | `catalytic_efficiency of [kcat, Km]` | catalytic_efficiency of [kcat, Km] -> kcat/Km |
| `shannon_diversity` | `shannon_diversity of proportions` | shannon_diversity of proportions -> H = -sum(pi * ln(pi)) |
| `simpson_diversity` | `simpson_diversity of proportions` | simpson_diversity of proportions -> D = 1 - sum(pi^2) |
| `species_richness` | `species_richness of species_list` | species_richness of species_list -> count of unique species |

### lib/engineering.eigs

Unit conversions, signal processing (DFT/IDFT, convolution, spectrum), control (PID), structural (beam deflection, Euler buckling), electrical (impedance, resonance, dividers).

| Function | Signature | Description |
|---|---|---|
| `celsius_to_fahrenheit` | `celsius_to_fahrenheit of c` | Convert Celsius to Fahrenheit |
| `fahrenheit_to_celsius` | `fahrenheit_to_celsius of f` | Convert Fahrenheit to Celsius |
| `celsius_to_kelvin` | `celsius_to_kelvin of c` | Convert Celsius to Kelvin |
| `kelvin_to_celsius` | `kelvin_to_celsius of k` | Convert Kelvin to Celsius |
| `meters_to_feet` | `meters_to_feet of m` | Convert metres to feet |
| `feet_to_meters` | `feet_to_meters of ft` | Convert feet to metres |
| `miles_to_km` | `miles_to_km of mi` | Convert miles to kilometres |
| `km_to_miles` | `km_to_miles of km` | Convert kilometres to miles |
| `kg_to_lbs` | `kg_to_lbs of kg` | Convert kilograms to pounds |
| `lbs_to_kg` | `lbs_to_kg of lbs` | Convert pounds to kilograms |
| `atm_to_pascal` | `atm_to_pascal of atm` | Convert atmospheres to pascals |
| `pascal_to_atm` | `pascal_to_atm of pa` | Convert pascals to atmospheres |
| `psi_to_pascal` | `psi_to_pascal of psi` | Convert psi to pascals |
| `joules_to_calories` | `joules_to_calories of j` | Convert joules to calories |
| `calories_to_joules` | `calories_to_joules of cal` | Convert calories to joules |
| `kwh_to_joules` | `kwh_to_joules of kwh` | Convert kilowatt-hours to joules |
| `ev_to_joules` | `ev_to_joules of ev` | Convert electronvolts to joules |
| `dft` | `dft of signal` | Returns list of [real, imaginary] pairs |
| `idft` | `idft of spectrum` | Inverse DFT |
| `magnitude_spectrum` | `magnitude_spectrum of dft_result` | \|X[k]\| = sqrt(re^2 + im^2) |
| `phase_spectrum` | `phase_spectrum of dft_result` | arg X[k] per bin, radians, via atan2 |
| `power_spectrum` | `power_spectrum of dft_result` | \|X[k]\|^2 |
| `convolve` | `convolve of [signal, kernel]` | Linear convolution |
| `moving_average` | `moving_average of [signal, window]` | Moving average filter |
| `db_from_amplitude` | `db_from_amplitude of amplitude` | Convert amplitude to decibels |
| `amplitude_from_db` | `amplitude_from_db of db` | Convert decibels to amplitude |
| `db_from_power` | `db_from_power of power` | Convert power to decibels |
| `pid_step` | `pid_step of [kp, ki, kd, error, integral, prev_error, dt]` | Returns [output, new_integral, new_prev_error] |
| `transfer_function_poles` | `transfer_function_poles of [a, b, c]` | Returns [[re1, im1], [re2, im2]] |
| `beam_deflection_center` | `beam_deflection_center of [F, L, E, I]` | delta = FL^3 / (48EI) |
| `beam_max_stress` | `beam_max_stress of [M, c, I]` | Bending stress: sigma = Mc/I |
| `moment_of_inertia_rect` | `moment_of_inertia_rect of [b, h]` | Rectangular cross-section: I = bh^3/12 |
| `moment_of_inertia_circle` | `moment_of_inertia_circle of r` | Circular cross-section: I = pi*r^4/4 |
| `youngs_modulus_stress_strain` | `youngs_modulus_stress_strain of [stress, strain]` | Young's modulus: E = stress/strain |
| `factor_of_safety` | `factor_of_safety of [ultimate, actual]` | Factor of safety: FOS = ultimate/actual |
| `buckling_load` | `buckling_load of [E, I, L]` | Euler buckling load: Pcr = pi^2 * EI / L^2 |
| `rc_time_constant` | `rc_time_constant of [R, C]` | RC time constant: tau = R*C |
| `rl_time_constant` | `rl_time_constant of [L, R]` | RL time constant: tau = L/R |
| `resonant_frequency` | `resonant_frequency of [L, C]` | LC resonant frequency: f = 1/(2*pi*sqrt(LC)) |
| `impedance_capacitor` | `impedance_capacitor of [C, freq]` | Capacitive impedance: Xc = 1/(2*pi*f*C) |
| `impedance_inductor` | `impedance_inductor of [L, freq]` | Inductive impedance: Xl = 2*pi*f*L |
| `voltage_divider` | `voltage_divider of [Vin, R1, R2]` | Voltage divider: Vout = Vin * R2/(R1+R2) |
| `current_divider` | `current_divider of [Itotal, R1, R2]` | Current divider: I1 = Itotal * R2/(R1+R2)  (current through R1) |
| `power_factor` | `power_factor of [real_power, apparent_power]` | Power factor: PF = real_power / apparent_power |
| `three_phase_power` | `three_phase_power of [V, I, pf]` | Three-phase power: P = sqrt(3) * V * I * pf |

### lib/earth_science.eigs

Atmospheric science, seismology (Richter), oceanography, astronomy (Kepler, escape velocity, Schwarzschild radius, stellar luminosity), climate (CO2 forcing).

| Function | Signature | Description |
|---|---|---|
| `barometric_pressure` | `barometric_pressure of h` | P = P0 * (1 - L*h/T0)^(g*M/(R*L)) |
| `temperature_at_altitude` | `temperature_at_altitude of h` | Troposphere lapse rate: T = T0 - L*h (Kelvin) |
| `dew_point` | `dew_point of [T, RH]` | Dew point via Magnus formula approximation (T in Celsius, RH in percent) |
| `wind_chill` | `wind_chill of [T, V]` | Wind chill index (T in Celsius, V in km/h) |
| `air_density` | `air_density of [P, T]` | Air density: rho = P/(R_specific * T), R_specific = 287.058 J/(kg*K) |
| `richter_energy` | `richter_energy of magnitude` | Richter energy: E = 10^(1.5*M + 4.8) joules |
| `richter_amplitude_ratio` | `richter_amplitude_ratio of [M1, M2]` | Amplitude ratio between two magnitudes |
| `p_wave_distance` | `p_wave_distance of [t_p, t_s]` | d ~ (t_s - t_p) * 8 |
| `ocean_depth_from_pressure` | `ocean_depth_from_pressure of P` | Depth from pressure: d = P/(rho*g), rho_seawater ~ 1025 kg/m^3 |
| `wave_speed_deep` | `wave_speed_deep of wavelength` | Deep water wave speed: v = sqrt(g*lambda/(2*pi)) |
| `wave_speed_shallow` | `wave_speed_shallow of depth` | Shallow water wave speed: v = sqrt(g*d) |
| `salinity_density` | `salinity_density of [S, T]` | S in PSU, T in Celsius |
| `orbital_period` | `orbital_period of [a, M]` | Kepler's third law: T = 2*pi*sqrt(a^3/(G*M)) |
| `orbital_velocity` | `orbital_velocity of [M, r]` | Orbital velocity: v = sqrt(G*M/r) |
| `escape_velocity` | `escape_velocity of [M, r]` | Escape velocity: v = sqrt(2*G*M/r) |
| `schwarzschild_radius` | `schwarzschild_radius of M` | Schwarzschild radius: rs = 2*G*M/c^2 |
| `apparent_magnitude` | `apparent_magnitude of [M, d]` | Apparent magnitude: m = M + 5*log10(d/10), d in parsecs |
| `luminosity_distance` | `luminosity_distance of [m, M]` | Luminosity distance: d = 10^((m-M+5)/5) parsecs |
| `stellar_luminosity` | `stellar_luminosity of [R, T]` | Stellar luminosity: L = 4*pi*R^2*sigma*T^4 (Stefan-Boltzmann for stars) |
| `hubble_distance` | `hubble_distance of [v, H0]` | Hubble distance: d = v/H0, H0 typically in km/s/Mpc |
| `redshift_velocity` | `redshift_velocity of z` | Redshift velocity (non-relativistic): v = c*z |
| `parallax_distance` | `parallax_distance of arcseconds` | Parallax distance: d = 1/p parsecs (p in arcseconds) |
| `co2_radiative_forcing` | `co2_radiative_forcing of [C, C0]` | C0 = pre-industrial CO2 (280 ppm typically) |
| `climate_sensitivity` | `climate_sensitivity of [dF, dT]` | Climate sensitivity: lambda = dT/dF (K per W/m^2) |
| `sea_level_thermal` | `sea_level_thermal of [dT, depth, alpha]` | Sea level rise from thermal expansion: dh = alpha * depth * dT |

### lib/lab.eigs

Experiment management composing EigenStore, observer semantics, stats, and the experiment library — record measurements with live observer feedback, detect stability, flag outliers, export to CSV.

| Function | Signature | Description |
|---|---|---|
| `new_experiment` | `new_experiment of name` | Create a new experiment record |
| `set_param` | `set_param of [exp, key, value]` | Set an experiment parameter |
| `set_unit` | `set_unit of [exp, variable, unit]` | Set the unit for a variable |
| `add_note` | `add_note of [exp, text]` | Attach a note to the experiment |
| `record` | `record of [exp, variable, value]` | Record one measurement (with live observer feedback) |
| `record_batch` | `record_batch of [exp, variable, vals]` | Record a list of measurements |
| `record_with_tag` | `record_with_tag of [exp, variable, value, tag]` | Record a measurement with a tag |
| `status` | `status of [exp, variable]` | Current observer status for a variable |
| `is_stable` | `is_stable of [exp, variable]` | `true` if the variable's measurements are stable |
| `wait_for_stable` | `wait_for_stable of [exp, variable, collect_fn, interval, timeout]` | Poll collect_fn until the variable stabilizes or times out |
| `measurements` | `measurements of [exp, variable]` | All measurement records for a variable |
| `lab_values` | `lab_values of [exp, variable]` | Flat list of a variable's values |
| `to_dataframe` | `to_dataframe of [exp, variable]` | Measurements as a data.eigs DataFrame |
| `to_csv` | `to_csv of [exp, variable, path]` | Export a variable's measurements to CSV |
| `summary` | `summary of [exp, variable]` | Descriptive-stats summary for a variable |
| `compare` | `compare of [exp, var1, var2]` | Compare two variables |
| `tagged_groups` | `tagged_groups of [exp, variable]` | Group measurements by tag |
| `close_experiment` | `close_experiment of exp` | Close the experiment and its store handle |
| `save` | `save of exp` | Persist the experiment |
| `load` | `load of name` | Load a saved experiment by name |
| `list_experiments` | `list_experiments of null` | List saved experiment names |
| `delete_experiment` | `delete_experiment of name` | Delete a saved experiment |
| `find_outliers` | `find_outliers of [exp, variable, threshold]` | Flag measurements beyond a routed-displacement threshold |
| `detect_phases` | `detect_phases of [exp, variable]` | Identify behavioural phase transitions |
| `convergence_info` | `convergence_info of [exp, variable]` | Convergence-rate info for a variable |

## Data, Concurrency & Media Libraries

### lib/store.eigs

| Function | Signature | Description |
|---|---|---|
| `open` | `open of path` | Open an EigenStore database file |
| `close` | `close of handle` | Close the store handle |
| `put` | `put of [handle, collection, record]` | Insert a record into a collection |
| `get` | `get of [handle, collection, key]` | Get a record by key |
| `delete` | `delete of [handle, collection, key]` | Delete a record by key |
| `query` | `query of [handle, collection]` | All records in a collection |
| `count` | `count of [handle, collection]` | Record count in a collection |
| `update` | `update of [handle, collection, key, record]` | Replace a record by key |
| `collections` | `collections of handle` | List collection names |
| `drop` | `drop of [handle, collection]` | Drop a collection |
| `find` | `find of [handle, collection, predicate]` | Records in a collection matching a predicate |
| `find_one` | `find_one of [handle, collection, predicate]` | First record matching a predicate (or null) |
| `upsert` | `upsert of [handle, collection, key, record]` | Insert or replace a record by key |
| `bulk_put` | `bulk_put of [handle, collection, records]` | Insert many records at once |
| `to_dataframe` | `to_dataframe of [handle, collection]` | A collection as a data.eigs DataFrame |

### lib/concurrent.eigs

High-level concurrency over OS threads (`spawn`). Futures, join-all, parallel map/each, and a channel-fed worker pool.

| Function | Signature | Description |
|---|---|---|
| `future` | `future of fn` | future(fn) — spawn and return handle |
| `future_get` | `future_get of handle` | future_get(handle) — block and get result |
| `await_all` | `await_all of handles` | await_all(handles) — join all, return results |
| `parallel_map` | `parallel_map of [items, fn]` | parallel_map(items, fn) — process items in parallel threads |
| `parallel_each` | `parallel_each of [items, fn]` | parallel_each(items, fn) — run fn on each item in parallel, no return |
| `worker_pool` | `worker_pool of [n, work_fn, ch]` | worker_pool(n, work_fn, ch) — spawn n workers reading from channel |

### lib/audio.eigs

Audio synthesis over the gfx/audio extension: note frequencies, ADSR notes, chords, and drum sounds. Requires a `gfx`/full build.

| Function | Signature | Description |
|---|---|---|
| `note_freq` | `note_freq of [name, octave]` | Frequency (Hz) of a note name + octave |
| `play_note` | `play_note of [freq, duration, volume]` | Play a single note with an ADSR envelope |
| `play_chord` | `play_chord of [notes, duration, volume]` | Play a chord (list of frequencies) |
| `play_kick` | `play_kick of volume` | Kick drum — sine sweep 150→40 Hz |
| `play_snare` | `play_snare of volume` | Snare — noise plus a short sine body |
| `play_hihat` | `play_hihat of volume` | Hi-hat — short noise burst |
| `audio_wait` | `audio_wait of null` | Block until queued playback drains |


### lib/sync.eigs

<!-- api:begin sync -->

| Name | Signature | Description |
|------|-----------|-------------|
| `lock_acquire` | `lock_acquire of lk` | Yield in a task until the lock is acquired |
| `lock_new` | `lock_new of null` | Create an unlocked cooperative task lock |
| `lock_release` | `lock_release of lk` | Release a cooperative task lock |
| `with_lock` | `with_lock of [lock, fn]` | Call a function under a lock and release it even on error |

**`lock_acquire`** · `lk` → null

```eigenscript fragment
import sync
define example(lk, fn) as:
    return sync.lock_acquire of lk
```

**`lock_new`** · No arguments → lock

```eigenscript fragment
import sync
sync.lock_new of null
```

**`lock_release`** · `lk` → null

```eigenscript fragment
import sync
define example(lk, fn) as:
    return sync.lock_release of lk
```

**`with_lock`** · `[lock, fn]` → callback result

```eigenscript fragment
import sync
define example(lk, fn) as:
    return sync.with_lock of [lk, fn]
```

<!-- api:end -->

Cooperative-task synchronization for the #408 task layer. A lock gives
mutual exclusion **across** `task_yield` points — while one task holds it,
another that tries to acquire cooperatively yields until it is released
(correct because there is no preemption between the acquire check passing
and the claim). `lock_new`, `lock_acquire`, `lock_release`, and
`with_lock of [lock, fn]` (runs `fn of null` under the lock, releasing even
if the body raises). Acquire only from within tasks — it spins with
`task_yield`, so it needs the scheduler active.

### lib/supervise.eigs

Observer-native supervision over the #408 task layer. Beyond BEAM-style
crash-restart, it also detects the silently **wedged** worker — alive, not
crashed, never timing out, but no longer making progress — by sampling each
worker's progress trajectory and seeing it go `stable` (the EigenOS
red-title pattern generalized). Workers publish raw progress with
`heartbeat of [slot, value]`; the supervisor turns it into a bounded
signature before classification. Numeric signatures use the value channel;
the old flat-entropy explanation is historical. `supervisor_new`,
`supervise of [sup, fn, slot]`, `supervise_step`, and `supervise_run of
[sup, max_ticks]` (drive to settled); wedged and crashed workers are
restarted from their spec under a per-worker restart-intensity cap. Eight
slots. See `examples/supervisor_tree.eigs`.

<!-- ui-surface-contracts:start -->

### UI function contracts

Internal names below are implementation contracts for maintainers, not a stable application API.

| Function | Contract |
|---|---|
| `_ease_linear(t)` | Internal linear easing returns the input fraction. |
| `_ease_in(t)` | Internal quadratic easing returns the squared input fraction. |
| `_ease_out(t)` | Internal quadratic deceleration returns one minus the squared remaining fraction. |
| `_ease_in_out(t)` | Internal symmetric quadratic acceleration and deceleration branches at one half. |
| `_point_in_rect(px, py, x, y, w, h)` | Internal containment includes left/top and excludes right/bottom edges. |
| `text_width(text, scale)` | Measures active-backend text; bitmap fallback advances six pixels per character per scale. |
| `text_height(scale)` | Measures active-backend font height; bitmap fallback is seven pixels per scale. |
| `_combo_matches(combo, ctrl, shift, alt, key)` | Internal hotkey match requires exact modifiers and key. |
| `_ev_flag(v)` | Internal: an event modifier as a bool; accepts a bool or the older 1/0 number, anything else is false. |
| `_ev_stop(r)` | Internal: whether an on_key answer stops the loop; false or the older 0 stops, anything else continues. |
| `_ui_require_bool(value, widget_type, field)` | Internal: return a boolean UI argument unchanged, or raise before widget construction or mutation. |
| `label(id, x, y, text)` | Creates a visible automatically measured text widget with theme color and scale. |
| `separator(id, x, y, length, vertical)` | Creates a one-pixel line whose requested length is its height when vertical. |
| `section(id, x, y, w, text)` | Creates a 20-pixel-high section caption with the requested width. |
| `color_dot(id, x, y, size, color)` | Creates a square indicator rendered as a centered circle. |
| `badge(id, x, y, text, color)` | Creates a colored badge padded around measured text. |
| `progress_bar(id, x, y, w, value)` | Creates a 12-pixel-high bar with fill width equal to the floored fraction times width. |
| `_label_measure(widget)` | Internal measurement hook updates width and height from current text and scale. |
| `_render_label(widget, ax, ay)` | Internal renderer. Draws at the absolute origin with the widget's color and scale. Text wider than the box wraps at spaces. If text remains after the last line, the label draws that line with an ellipsis when it fits and omits the text when the ellipsis cannot fit. A box shorter than one line draws it only if its ink fits vertically. Fit ignores trailing Unicode White_Space. `_text_fit_draw` removes a trailing run with non-space whitespace when it would cross the box (#1683). |
| `_render_separator(widget, ax, ay)` | Internal renderer emits the widget's line bounds and color. |
| `_render_section(widget, ax, ay)` | Internal renderer places a caption between decorative horizontal lines; a caption whose ink runs past the widget's edge (`_text_edge_room`) ends in an ellipsis, and the second line starts after the caption drawn (#1714). |
| `_render_color_dot(widget, ax, ay)` | Internal renderer centers a circle using half the widget dimensions. |
| `_render_badge(widget, ax, ay)` | Internal renderer paints a rounded background and padded white text; text set wider than the pill's 6px insets ends in an ellipsis, or is not drawn (#1714). |
| `_render_progress_bar(widget, ax, ay)` | Internal renderer paints the track and positive fractional fill with theme colors. |
| `_mousedown_button(hit, root, mx, my, ev)` | Internal handler sets pressed only for an enabled button. |
| `_clear_pressed_button(widget)` | Internal reset hook clears pressed state. |
| `_mousedown_toggle(hit, root, mx, my, ev)` | Internal enabled toggle handler flips value and invokes an installed change callback. |
| `_mousedown_checkbox(hit, root, mx, my, ev)` | Internal enabled checkbox handler flips value and invokes an installed change callback. |
| `_mousedown_toggle_button(hit, root, mx, my, ev)` | Internal enabled toggle-button handler flips value and invokes an installed click callback. |

## Input widgets and internal handlers

| Signature | Contract |
|---|---|
| `text_input(id, x, y, w, text, on_change)` | Create a 24px text input with cursor at text end, empty selection and disabled focus. |
| `editable_label(id, x, y, text, on_commit)` | Create a nonediting label sized from text metrics; retains commit callback and scale. |
| `_spinbox_value_text(value)` | Format the floored numeric value for measuring and drawing. |
| `spinbox_min_width(value)` | Measure the width that fits the displayed value and step buttons. |
| `spinbox(id, x, y, w, min_val, max_val, value, step, on_change)` | Create a 24px stepped numeric control carrying min/max/value and change callback. |
| `combobox(id, x, y, w, items, on_change)` | Create a closed, unselected filter control; filtered rows initially match supplied items. |
| `_render_text_input(widget, ax, ay)` | Internal: paint input frame, text cut without an ellipsis by `_draw_text_cut`, selection and focused blinking caret at supplied absolute origin. |
| `_render_editable_label(widget, ax, ay)` | Internal: paint plain supplied label colors, ending text whose ink runs past the box's edge (`_text_edge_room`) in an ellipsis (#1714), or editing frame/text/caret when editing. |
| `_render_spinbox(widget, ax, ay)` | Internal: paint numeric text and distinct minus/plus controls using hover state. |
| `_render_combobox(widget, ax, ay)` | Internal: cache absolute origin and paint box, current filter/selection and arrow; closed, the selection ends in an ellipsis when it does not fit, open, the edited filter keeps the unmarked cut (#1714); popup uses separate pass. |
| `_combobox_popup_rect(widget)` | Internal: return absolute popup rectangle below box with 24px rows capped at 200px height. |
| `_render_combobox_popup(widget)` | Internal: paint open cached-origin popup frame and filtered rows; closed/empty/unplaced popup emits nothing. |
| `_hit_test_combobox(widget, ax, ay, mx, my)` | Internal: return the widget only within its closed box; popup is excluded from in-tree hit bounds. |
| `_mousemove_spinbox(hit, root, mx, my)` | Internal: derive minus/plus hover button from absolute mouse x. |
| `_combobox_item_at(widget, my)` | Internal: map absolute mouse y to filtered row or -1 outside rows. |
| `_mousemove_combobox(hit, root, mx, my)` | Internal: update open-popup hover index from actual y. |
| `_mousedown_text_input(hit, root, mx, my, ev)` | Internal: enabled press clears root focus, focuses input and records it in UI state. |
| `_mousedown_editable_label(hit, root, mx, my, ev)` | Internal: single mouse press leaves editing unchanged; editing starts elsewhere. |
| `_mousedown_spinbox(hit, root, mx, my, ev)` | Internal: enabled minus/plus press applies step, clamps range and calls change callback. |
| `_mousedown_combobox(hit, root, mx, my, ev)` | Internal: enabled press opens/reset filter or selects actual clicked row, closes and invokes callback. |
| `_clear_hover_spinbox(widget)` | Internal: clear outer hover and minus/plus hover. |
| `_clear_hover_combobox(widget)` | Internal: clear outer hover and row hover. |
| `_handle_text_key(widget, ev)` | Internal: apply keyboard editing, selection and clipboard events. Left and right move by one UTF-8 code point, including during selection. Backspace and delete remove a selection or one adjacent code point. Cursor and selection positions are byte offsets. |
| `_insert_char(widget, ch)` | Internal: replace selection if present, insert character at caret and notify change callback. |
| `_get_selected_text(widget)` | Internal: return selected substring with normalized endpoints, or empty string when no valid selection. |
| `_delete_selection(widget)` | Internal: remove normalized selected interval and reset caret/selection. |
| `_clear_selection(widget)` | Internal: reset existing selection bounds to -1 without changing text. |
| `_start_editing(widget)` | Internal: commit other editable controls under edit root, focus this label and move caret to end. |
| `_commit_editing(widget)` | Internal: stop editing, resize from text/scale, clear UI focus and invoke commit callback. |
| `_unfocus_all_editable(widget)` | Internal: recursively commit editing labels in containers, tabs and splitter panels. |
| `_handle_combobox_key(widget, ev)` | Internal: handle row navigation/select/escape or update the text filter and reset the hovered result row. Backspace removes the last UTF-8 code point from the filter. |

| `dropdown(id, x, y, w, items, selected, on_change)` | Creates a 24px closed selectable list with enabled/visible defaults. |
| `menu(id, items, on_select)` | Creates a hidden popup with item rows and selection callback. |
| `_menu_content_w(items)` | Internal: Returns at least 120px and accommodates labels plus shortcuts. |
| `menu_bar(id, x, y, w, menus)` | Measures title widths and owns hidden pull-down menus. |
| `_radio_segment_width(label)` | Internal helper shared by layout, rendering and hit-testing. |
| `radio_group(id, x, y, items, selected, on_change)` | Creates a segmented single-selection control. Its initial width is the sum of the label widths at the active theme font scale plus 16px per segment. |
| `tabs(id, x, y, w, h, tab_names, on_tab)` | Creates an active-zero tab strip with optional panels. |
| `_render_dropdown(widget, ax, ay)` | Internal: Emits widget-specific primitive geometry and colors; popup renderers honor open/visible state. |
| `_dropdown_popup_rect(widget)` | Internal: Returns cached absolute popup bounds, below the 2px gap. |
| `_render_dropdown_popup(widget)` | Internal: Emits widget-specific primitive geometry and colors; popup renderers honor open/visible state. |
| `_render_menu(widget, ax, ay)` | Internal: Emits widget-specific primitive geometry and colors; popup renderers honor open/visible state. |
| `_menu_bar_title_at(widget, rel_x)` | Internal: Returns the title interval index or -1. |
| `_menu_bar_popup_pos(widget, idx)` | Internal: Places a pull-down below its title and clamps to window width. |
| `_render_menu_bar(widget, ax, ay)` | Internal: Emits widget-specific primitive geometry and colors; a title whose ink runs past the bar's edge (`_text_edge_room`) ends in an ellipsis or is not drawn (#1714). |
| `_render_menu_bar_popup(widget)` | Internal: Emits widget-specific primitive geometry and colors; popup renderers honor open/visible state. |
| `_hit_test_menu_bar(widget, ax, ay, mx, my)` | Internal: Returns this widget for its specified hit rectangle, otherwise null; overlays are handled separately where applicable. |
| `_mousedown_menu_bar(hit, root, mx, my, ev)` | Internal: Applies click selection/toggle state and invokes the configured callback for a valid choice. |
| `_mousemove_menu_bar(hit, root, mx, my)` | Internal: Updates the widget hover row/title/segment from actual absolute pointer coordinates. |
| `_clear_hover_menu_bar(widget)` | Internal: Clears the widget-specific hover fields to their inactive sentinel. |
| `_menu_bar_close(widget)` | Internal: Hides the owned open popup and resets open_index. |
| `_render_radio_group(widget, ax, ay)` | Internal: Emits widget-specific primitive geometry and colors; an item label whose ink runs past the group's edge (`_text_edge_room`) ends in an ellipsis or is not drawn (#1714). |
| `_render_tabs(widget, ax, ay)` | Internal: Emits widget-specific primitive geometry and colors; a tab name whose ink runs past the widget's edge (`_text_edge_room`) ends in an ellipsis or is not drawn (#1714). |
| `_hit_test_dropdown(widget, ax, ay, mx, my)` | Internal: Returns this widget for its specified hit rectangle, otherwise null; overlays are handled separately where applicable. |
| `_hit_test_tabs(widget, ax, ay, mx, my)` | Internal: Returns this widget for its specified hit rectangle, otherwise null; overlays are handled separately where applicable. |
| `_hit_test_menu(widget, ax, ay, mx, my)` | Internal: Returns this widget for its specified hit rectangle, otherwise null; overlays are handled separately where applicable. |
| `_dropdown_item_at(widget, my)` | Internal: Returns the 24px popup row from absolute y, or -1. |
| `_mousemove_dropdown(hit, root, mx, my)` | Internal: Updates the widget hover row/title/segment from actual absolute pointer coordinates. |
| `_mousemove_menu(hit, root, mx, my)` | Internal: Updates the widget hover row/title/segment from actual absolute pointer coordinates. |
| `_mousemove_radio_group(hit, root, mx, my)` | Internal: Updates the widget hover row/title/segment from actual absolute pointer coordinates. |
| `_mousemove_tabs(hit, root, mx, my)` | Internal: Updates the widget hover row/title/segment from actual absolute pointer coordinates. |
| `_mousedown_dropdown(hit, root, mx, my, ev)` | Internal: Applies click selection/toggle state and invokes the configured callback for a valid choice. |
| `_mousedown_menu(hit, root, mx, my, ev)` | Internal: Applies click selection/toggle state and invokes the configured callback for a valid choice. |
| `_mousedown_radio_group(hit, root, mx, my, ev)` | Internal: Applies click selection/toggle state and invokes the configured callback for a valid choice. |
| `_mousedown_tabs(hit, root, mx, my, ev)` | Internal: Applies click selection/toggle state and invokes the configured callback for a valid choice. |
| `_clear_hover_dropdown(widget)` | Internal: Clears the widget-specific hover fields to their inactive sentinel. |
| `_clear_hover_radio_group(widget)` | Internal: Clears the widget-specific hover fields to their inactive sentinel. |
| `_clear_hover_tabs(widget)` | Internal: Clears the widget-specific hover fields to their inactive sentinel. |
| `_update_tab_hover(widget, rel_x)` | Internal: Updates hover_tab from a bar-relative x coordinate. |
| `_tab_index_at(widget, rel_x)` | Internal: Returns the tab interval index or -1. |
| `_radio_index_at(widget, rel_x)` | Internal: Returns the radio segment index or -1. |
| `_close_dropdowns(widget)` | Internal: Recursively closes dropdown and combobox leaves. |
| `_close_dropdowns_except(widget, keep)` | Internal: Recursively closes lists except the matching target id. |
| `_close_menu_bars(widget, keep)` | Internal: Recursively closes bars except the matching target id. |
| `_find_open_popup_at(widget, mx, my)` | Internal: Returns the visible overlay widget under absolute pointer coordinates. |
| `_render_popups(widget)` | Internal: Emits widget-specific primitive geometry and colors; popup renderers honor open/visible state. |
| `_close_menus(widget)` | Internal: Recursively hides popup menu leaves. |

| `dialog(id, w, h, title, message, buttons, on_button)` | Creates a hidden modal container with title, message and button callbacks. A title, message or action label that exceeds its slot ends in `...` when the marker fits. |
| `_dialog_btn_rects(widget, ax, ay)` | Internal: Measures the right-aligned action strip. When the buttons exceed the panel width, smaller actions keep their natural width and larger ones share the remaining space. |
| `_dialog_btn_rect(widget, i, ax, ay)` | Internal: Returns right-aligned button bounds or null for an invalid index. |
| `_dialog_btn_at(widget, ax, ay, mx, my)` | Internal: Returns the button at an absolute point or -1. |
| `color_picker(id, x, y, on_change)` | Creates a red HSV picker with 180x150 geometry. |
| `property_editor(id, x, y, w, h, properties, on_change)` | Builds labeled typed property controls inside a scrolling container. |
| `_make_prop_cb(on_change, key)` | Internal: Returns a callback translating a control value into a key/value change record. |
| `_hsv_to_rgb(h, s, v)` | Internal: Converts finite HSV components to floored RGB channels. |
| `_render_dialog(widget, ax, ay)` | Internal: Draws modal dimming, chrome, children and button strip. |
| `_render_color_picker(widget, ax, ay)` | Internal: Draws SV/hue gradients, cursor marks and the actual RGB preview; an RGB readout whose ink runs past the widget's edge (`_text_edge_room`) ends in an ellipsis (#1714). |
| `_mousedown_color_picker(hit, root, mx, my, ev)` | Internal: Selects the SV or hue drag region and calls the change callback. |
| `_drag_color_picker(w, ev)` | Internal: Clamps dragged HSV coordinates, recomputes RGB and calls the callback. |
| `_hit_test_dialog(widget, ax, ay, mx, my)` | Internal: Hit-tests children topmost-first, then visible dialog chrome. |
| `_mousedown_dialog(hit, root, mx, my, ev)` | Internal: Hides a dialog after a valid button click and reports its index. |
| `_mousemove_dialog(hit, root, mx, my)` | Internal: Sets hovered button from the shared button geometry. |
| `_clear_hover_dialog(widget)` | Internal: Clears the hovered button sentinel. |
| `_fd_join(dir, name)` | Internal: Joins an entry path, with parent-navigation handling. |
| `_fd_parent(dir)` | Internal: Returns the parent directory with root and trailing-slash handling. |
| `file_dialog_refresh(fd)` | Reads actual directory entries, sorts directories before files and resets list state. |
| `_fd_is_dir(dir, name)` | Internal: Uses the actual filesystem directory predicate on a joined path. |
| `file_dialog(id, w, h, title, start_dir, on_ok)` | Builds a dialog with directory label, listing and editable chosen path. |

## Slider widgets and internal handlers

| Signature | Contract |
|---|---|
| `slider(id, x, y, w, min_val, max_val, value, on_change)` | Create a horizontal 16px slider with supplied range/value and initially inactive drag. |
| `vslider(id, x, y, h, min_val, max_val, value, on_change)` | Create a vertical 16px-wide slider; drag maps the top to the maximum. |
| `knob(id, x, y, size, min_val, max_val, value, on_change)` | Create a square rotary control with captured drag-origin fields initially zero. |
| `scrollbar(id, x, y, length, vertical, on_change)` | Create a horizontal or vertical 12px track with normalized value zero and 0.2 thumb proportion. |
| `_render_slider(widget, ax, ay)` | Internal: draw track, proportional horizontal fill and a thumb that travels the track less its own width; both are drawn from the fraction `_slider_draw_frac` returns (#1714). |
| `_slider_bound(value, widget_type, field)` | Internal: return a finite bound or raise an error naming the widget and field. |
| `_slider_draw_frac(value, lo, hi)` | Internal: compute the fraction for drawing, clipping out-of-range values to the track ends and preserving wide finite ranges. |
| `_slider_integer_origin(lo, hi)` | Internal: choose an exact integer origin when mixed arithmetic could round neighboring large integers together. |
| `_slider_value_at(frac, lo, hi)` | Internal: interpolate a press or drag between finite bounds, returning the exact endpoints for fractions at or beyond them. |
| `_slider_thumb_len(track_len)` | Internal: a slider thumb's length along its track: 10px, or the track's own length when shorter, and never negative (#1714). |
| `_render_vslider(widget, ax, ay)` | Internal: draw vertical track with proportional fill measured upward from the bottom and a thumb that travels the track less its own height; both are drawn from the fraction `_slider_draw_frac` returns (#1714). |
| `_render_knob(widget, ax, ay)` | Internal: draw knob disk and angle indicator derived from its normalized value. |
| `_render_scrollbar(widget, ax, ay)` | Internal: draw oriented track and minimum-sized proportional thumb, highlighting hover or drag. |
| `_mousedown_slider(hit, root, mx, my, ev)` | Internal: enabled press captures horizontal origin, starts dragging and applies mouse x. |
| `_mousedown_vslider(hit, root, mx, my, ev)` | Internal: enabled press captures vertical origin, starts dragging and applies reversed mouse y. |
| `_mousedown_knob(hit, root, mx, my, ev)` | Internal: enabled press captures starting y and value for subsequent relative drag. |
| `_mousedown_scrollbar(hit, root, mx, my, ev)` | Internal: enabled press captures both origins and positions the thumb on its oriented track. |
| `_update_drag(widget, mx)` | Internal: map the mouse x over the thumb's travel (the track less the thumb, as `_render_slider` draws it), or over the whole track when that is 10px or less, to the range, clamp it and notify an installed change callback. |
| `_update_vdrag(widget, my)` | Internal: map the mouse y over the thumb's travel, bottom to top, or over the whole track when that is 10px or less, to the range, clamp it and notify an installed change callback. |
| `_update_knob_drag(widget, my)` | Internal: map 200px relative drag to a full value range using the captured starting value, then clamp. |
| `_update_scrollbar_drag(widget, mx, my)` | Internal: normalize the thumb center on the usable oriented track and clamp to zero through one. |
| `_drag_slider(w, ev)` | Internal: delegate captured motion x to horizontal slider drag calculation. |
| `_drag_vslider(w, ev)` | Internal: delegate captured motion y to reversed vertical slider calculation. |
| `_drag_knob(w, ev)` | Internal: delegate captured motion y to relative knob calculation. |
| `_drag_scrollbar(w, ev)` | Internal: pass both motion coordinates to the orientation-aware scrollbar calculation. |

| `splitter(id, x, y, w, h, split_pos, on_resize)` | Creates a two-panel divider with explicit bar geometry. |
| `piano_keyboard(id, x, y, octaves, on_note)` | Creates a horizontal note-trigger strip with a final C key. |
| `_piano_note_at(widget, rel_x, rel_y)` | Internal: Checks black-key overlap before mapping white-key pitch. |
| `_render_splitter(widget, ax, ay)` | Internal: Renders clipped panes and the divider bar. |
| `_render_piano_kb(widget, ax, ay)` | Internal: Renders white keys, black overlays and octave labels. |
| `_hit_test_splitter(widget, ax, ay, mx, my)` | Internal: Returns divider or child hit, otherwise null. |
| `_mousemove_piano_kb(hit, root, mx, my)` | Internal: Updates hovered note using absolute pointer coordinates. |
| `_mousedown_splitter(hit, root, mx, my, ev)` | Internal: Starts divider drag and records its absolute origin. |
| `_drag_splitter(w, ev)` | Internal: Clamps split position and invokes resize callback. |
| `_mousedown_piano_kb(hit, root, mx, my, ev)` | Internal: Records pressed pitch and invokes note-on callback. |
| `_clear_hover_splitter(widget)` | Internal: Clears divider hover. |
| `_clear_hover_piano_kb(widget)` | Internal: Clears piano hover pitch. |
| `_clear_pressed_piano_kb(widget)` | Internal: Releases a held note and invokes note-off once. |

| `panel(id, x, y, w, h)` | Creates a visible framed child container. |
| `hbox(id, x, y, w, h)` | Creates a horizontal layout container with zero gap/padding defaults. |
| `vbox(id, x, y, w, h)` | Creates a vertical layout container with zero gap/padding defaults. |
| `toolbar(id, x, y, w)` | Creates a 40px toolbar with padding and gap. |
| `statusbar(id, x, y, w)` | Creates a 24px section strip. |
| `scroll_panel(id, x, y, w, h)` | Creates a framed scroll container with zero offsets. |
| `_render_panel(widget, ax, ay)` | Internal: Renders the panel frame then its children. |
| `_render_hbox(widget, ax, ay)` | Internal: Renders optional background then horizontal children. |
| `_render_vbox(widget, ax, ay)` | Internal: Renders optional background then vertical children. |
| `_render_toolbar(widget, ax, ay)` | Internal: Renders toolbar strip then children. |
| `_render_statusbar(widget, ax, ay)` | Internal: Renders fixed/flexible text sections and separators; section text whose ink runs past the bar's edge (`_text_edge_room`) ends in an ellipsis or is not drawn (#1714). |
| `_render_scroll_panel(widget, ax, ay)` | Internal: Clips scrolled children and draws proportional scroll thumbs. |
| `_hit_test_container(widget, ax, ay, mx, my)` | Internal: Hit-tests children in reverse paint order. |
| `_hit_test_scroll_panel(widget, ax, ay, mx, my)` | Internal: Returns scrollbar, scrolled child or container within bounds. |
| `_mousedown_scroll_panel(hit, root, mx, my, ev)` | Internal: Maps scrollbar click fraction to clamped scroll offset. |
| `_scroll_scroll_panel(widget, dx, dy)` | Internal: Adds deltas and clamps both offsets to content extents. |

| `dock(id, x, y, w, h)` | Creates a workspace with optional west/east/south regions and center. |
| `dock_panel(title, widget)` | Creates an expanded titled wrapper around a hosted widget. |
| `dock_add(dk, region, p)` | Mounts a region panel and registers its hosted child. |
| `dock_set_center(dk, widget)` | Sets and registers the center widget. |
| `dock_set_collapsed(dk, p, v)` | Sets collapse state silently; layout later updates visibility. |
| `_dock_title_h()` | Internal: Returns the theme label-scale title text height plus six pixels of padding (#1683). |
| `_dock_origin(dk)` | Internal: Uses cached absolute origin when available, otherwise local coordinates. |
| `dock_view(dk)` | Returns absolute region, title, body, handle and center geometry; a title bar that does not fit whole inside its region has a null rect and is neither drawn nor hit (#1683). |
| `_layout_dock(dk)` | Internal: Stamps panel-hosted bounds, final over the panel widget's own remeasure, and hides collapsed panel bodies. |
| `_render_dock(widget, ax, ay)` | Internal: Draws region chrome, theme-scale titles using `_text_ellipsize` for overflow (a bar with no room for the ellipsis beside the collapse marker shows the marker alone, and one narrower than the marker shows no title text; a bar with no room in its region is not drawn), clipped hosted content, handles and borders. |
| `_dock_in(r, mx, my)` | Internal: Checks a finite rectangle, returning false for null. |
| `_dock_in_handle(r, mx, my, horiz)` | Internal: Checks thin handle bounds with axis-specific three-pixel hit slop. |
| `_hit_test_dock(widget, ax, ay, mx, my)` | Internal: Routes handles/titles to the dock and bodies to hosted widgets; a title with a null rect is not hit. |
| `_mousedown_dock(hit, root, mx, my, ev)` | Internal: Claims a region drag or toggles a title, honoring interactive state. |
| `_drag_dock(w, ev)` | Internal: Resizes the held region with minimum-region and minimum-center constraints. |
| `_clear_pressed_dock(widget)` | Internal: Clears the active drag region. |

| `table(id, x, y, w, h, columns, on_select)` | Creates a selectable/sortable table with 24px header and 22px rows. |
| `tree(id, x, y, w, h, nodes, on_select)` | Creates an expandable node view with 22px items. |
| `item_list(id, x, y, w, h, items, on_select)` | Creates a selectable scrolling list with drag mode disabled. |
| `grid(id, x, y, cols, rows, cell_w, cell_h, on_cell)` | Allocates finite zero cells and defaults to widget-owned toggling. |
| `_flatten_tree(nodes, depth, out)` | Internal: Appends depth-tagged visible nodes, descending only expanded branches. |
| `_render_table(widget, ax, ay)` | Internal: Renders visible data rows/cells with measured geometry, palette and containment; header and cell text in a column whose ink runs past the right border (`_text_edge_room`) ends in an ellipsis or is not drawn, and a sort mark whose ink would cross the border is not drawn (#1714). |
| `_tree_arrow_column(scale)` | Internal: Reserves room for either expansion glyph and a gap before the node label. |
| `_render_tree(widget, ax, ay)` | Internal: Renders visible data rows/cells with measured geometry, palette and containment. |
| `_render_item_list(widget, ax, ay)` | Internal: Renders visible data rows/cells with measured geometry, palette and containment. |
| `_grid_gutter(widget)` | Internal: Returns zero without labels, otherwise configured gutter width. |
| `_grid_measure(widget)` | Internal: Restamps width from gutter plus cell columns. |
| `grid_cell_origin(widget)` | Returns cached absolute cell-zero origin including gutter. |
| `_render_grid(widget, ax, ay)` | Internal: Renders visible data rows/cells with measured geometry, palette and containment; a row label is fitted to its padded gutter and the grid's edge (`_text_edge_room`). |
| `_mousemove_table(hit, root, mx, my)` | Internal: Updates data-specific hover position from absolute pointer and scroll offsets. |
| `_mousemove_tree(hit, root, mx, my)` | Internal: Updates data-specific hover position from absolute pointer and scroll offsets. |
| `_mousemove_item_list(hit, root, mx, my)` | Internal: Updates data-specific hover position from absolute pointer and scroll offsets. |
| `_mousemove_grid(hit, root, mx, my)` | Internal: Updates data-specific hover position from absolute pointer and scroll offsets. |
| `_mousedown_table(hit, root, mx, my, ev)` | Internal: Selects or toggles a valid data target and reports its configured callback. |
| `_mousedown_tree(hit, root, mx, my, ev)` | Internal: Selects or toggles a valid data target and reports its configured callback. |
| `_mousedown_item_list(hit, root, mx, my, ev)` | Internal: Selects or toggles a valid data target and reports its configured callback. |
| `_mousedown_grid(hit, root, mx, my, ev)` | Internal: Selects or toggles a valid data target and reports its configured callback. |
| `_clear_hover_table(widget)` | Internal: Resets all data-specific hover sentinels. |
| `_clear_hover_tree(widget)` | Internal: Resets all data-specific hover sentinels. |
| `_clear_hover_item_list(widget)` | Internal: Resets all data-specific hover sentinels. |
| `_clear_hover_grid(widget)` | Internal: Resets all data-specific hover sentinels. |
| `_scroll_table(widget, dx, dy)` | Internal: Applies vertical delta and clamps to actual visible data extent. |
| `_scroll_tree(widget, dx, dy)` | Internal: Applies vertical delta and clamps to actual visible data extent. |
| `_scroll_item_list(widget, dx, dy)` | Internal: Applies vertical delta and clamps to actual visible data extent. |
| `hex_view(id, x, y, w, h, reader, size)` | Creates a reader-backed byte view without copying source data. |
| `hex_set_cursor(hv, addr)` | Sets absolute cursor silently, without user callback. |
| `hex_view_metrics(hv)` | Returns measured glyph, gutter, cell and row dimensions, and `ink_trail`: the blank columns that end each glyph's advance under the bitmap font's metrics (0 under any other font). |
| `hex_view_addr_at(hv, mx, my)` | Maps screen coordinates to byte address or -1 for a miss. |
| `_hex_style_color(st)` | Internal: Resolves a theme-key color or preserves literal RGB. |
| `_hex_contrast_text(fill)` | Internal: Returns black or white, whichever contrasts more with the RGB fill. |
| `_render_hex_view(widget, ax, ay)` | Internal renderer for visible data rows and cells. At the clip edge, addresses and hex bytes may end in an ellipsis. An ASCII cell draws its whole glyph if its ink fits. |
| `_mousemove_hex_view(hit, root, mx, my)` | Internal: Updates data-specific hover position from absolute pointer and scroll offsets. |
| `_mousedown_hex_view(hit, root, mx, my, ev)` | Internal: Selects or toggles a valid data target and reports its configured callback. |
| `_clear_hover_hex_view(widget)` | Internal: Resets all data-specific hover sentinels. |
| `_scroll_hex_view(widget, dx, dy)` | Internal: Applies vertical delta and clamps to actual visible data extent. |

| `chart(id, x, y, w, h)` | Creates an autoscaled chart with identity pan/zoom. |
| `chart_series(label, xs, ys, color)` | Creates a series with optional explicit x data and literal color. |
| `chart_add_series(ch, s)` | Appends a series and returns its index. |
| `chart_marker(kind, x, y, label, color)` | Creates a typed data-coordinate marker. |
| `chart_vline(x, label, color)` | Creates a vertical marker using only x. |
| `chart_hline(y, label, color)` | Creates a horizontal marker using only y. |
| `chart_add_marker(ch, m)` | Appends a marker and returns its index. |
| `add_point(ch, series_idx, value)` | Appends an index-x sample and extends cached bounds. |
| `add_xy(ch, series_idx, x, y)` | Appends an explicit x/y sample, materializing prior index coordinates if needed. |
| `chart_trim(ch, series_idx, max_n)` | Keeps the newest samples and invalidates bounds after trimming. |
| `_chart_extend(ch, si, vx, vy)` | Internal: Widens an initialized sample cache for an accounted append. |
| `chart_invalidate(ch)` | Invalidates per-chart and per-series bounds marks. |
| `_chart_scan(ch)` | Internal: Scans missing/replaced samples into the bounds cache. |
| `chart_bounds(ch)` | Resolves data range with autoscale padding and explicit overrides. |
| `_chart_plot_rect(ch, ax, ay)` | Internal: Returns plot bounds after chart padding with positive size floors. |
| `_chart_origin(ch)` | Internal: Resolves cached absolute chart origin or local coordinates. |
| `chart_view(ch)` | Returns visible transformed data bounds and plot geometry. |
| `_chart_map(v, dx, dy)` | Internal: Maps data coordinates to unrounded screen pixels. |
| `chart_to_pixel(ch, dx, dy)` | Maps data coordinates using the current visible chart transform. |
| `chart_from_pixel(ch, sx, sy)` | Maps screen pixels back to data coordinates. |
| `chart_reset_view(ch)` | Resets pan and zoom to identity. |
| `chart_pan_by(ch, dpx, dpy)` | Converts pixel drag deltas into data pan offsets. |
| `chart_zoom_at(ch, factor, sx, sy)` | Clamps zoom and preserves the data under an anchor pixel. |
| `_chart_nice_step(span, target)` | Internal: Chooses a round 1/2/5 power-of-ten tick step. |
| `chart_ticks(v0, v1, target)` | Produces bounded round ticks within an axis interval. |
| `_chart_fmt(v, step)` | Internal: Formats rounded tick values with precision derived from step. |
| `_clip_seg(x0, y0, x1, y1, rx, ry, rw, rh)` | Internal: Clips a segment against a finite rectangle or returns null. |
| `_chart_line(x0, y0, x1, y1, r, c)` | Internal: Emits a clipped, floored and clamped line primitive. |
| `_clampi(v, lo, hi)` | Internal: Clamps a scalar to a finite interval. |
| `_chart_dot(x, y, rad, r, c)` | Internal: Intersects a sample marker rectangle with plot bounds. |
| `_chart_text(x, y, txt, c, scale, r)` | Internal: Emits only vertically fitting text; text wider than the rect ends in an ellipsis, or is not drawn (#1714). |
| `_chart_series_color(ch, si)` | Internal: Returns literal series color or indexed theme palette. |
| `bar_chart(id, x, y, w, h, labels, values, on_click)` | Creates a labeled bar chart with callback and hover defaults. |
| `gauge(id, x, y, size, min_val, max_val, value, label)` | Creates a square range gauge. |
| `meter(id, x, y, w, h)` | Creates an empty level/peak meter. |
| `canvas(id, x, y, w, h, on_paint, on_mouse)` | Creates callback-driven custom paint and input surface. |
| `waveform_view(id, x, y, w, h)` | Creates an unselected waveform view with identity sample transform. |
| `code_view(id, x, y, w, h, text)` | Creates a code view with pixel offsets `scroll_x` and `scroll_y` initially zero and optional styled spans. |
| `_render_chart(widget, ax, ay)` | Internal: Emits the widget's primitive geometry and colors, with visible data and containment rules. |
| `_render_bar_chart(widget, ax, ay)` | Internal renderer for bars, values and labels. It centres text on the bar and uses `_text_centred_room` to decide when the clip requires an ellipsis. |
| `_render_gauge(widget, ax, ay)` | Internal: Emits the widget's primitive geometry and colors, with visible data and containment rules; the value and label wider than the widget end in an ellipsis, or are not drawn, centred (#1714). |
| `_render_meter(widget, ax, ay)` | Internal: Emits the widget's primitive geometry and colors, with visible data and containment rules. |
| `_render_canvas(widget, ax, ay)` | Internal: Emits the widget's primitive geometry and colors, with visible data and containment rules. |
| `_render_waveform_view(widget, ax, ay)` | Internal: Emits the widget's primitive geometry and colors, with visible data and containment rules. |
| `_code_view_layout(widget)` | Measures the lines, text area and horizontal scroll limit using the current font and gutter. |
| `_code_view_boundary(text, byte, forward)` | Rounds a byte offset within the text to the next or previous whole UTF-8 character boundary. |
| `_code_view_fit(text, width, from_end)` | Returns the byte offset ending the longest prefix or starting the longest suffix whose measured advance fits. |
| `_render_code_view(widget, ax, ay)` | Internal: Emits the widget's primitive geometry and colors, with visible data and containment rules; a line number whose ink runs past the inner edge (`_text_edge_room`) ends in an ellipsis, or is not drawn (#1714). |
| `_mousemove_chart(hit, root, mx, my)` | Internal: Computes observable nearest sample/bar/item hover from actual pointer coordinates. |
| `_mousedown_chart(hit, root, mx, my, ev)` | Internal: Applies the widget's pointer gesture and invokes its configured callback or claims drag. |
| `_drag_chart(w, ev)` | Internal: Updates the held pan, selection or scrub gesture from event coordinates. |
| `_wheel_chart(w, ev)` | Internal: Zooms about the actual event or toolkit pointer anchor. |
| `_mousemove_bar_chart(hit, root, mx, my)` | Internal: Computes observable nearest sample/bar/item hover from actual pointer coordinates. |
| `_mousedown_canvas(hit, root, mx, my, ev)` | Internal: Applies the widget's pointer gesture and invokes its configured callback or claims drag. |
| `_mousedown_waveform_view(hit, root, mx, my, ev)` | Internal: Applies the widget's pointer gesture and invokes its configured callback or claims drag. |
| `_drag_waveform_view(w, ev)` | Internal: Updates the held pan, selection or scrub gesture from event coordinates. |
| `_mousedown_bar_chart(hit, root, mx, my, ev)` | Internal: Applies the widget's pointer gesture and invokes its configured callback or claims drag. |
| `_clear_hover_chart(widget)` | Internal: Clears the widget's hover sentinel fields. |
| `_clear_hover_bar_chart(widget)` | Internal: Clears the widget's hover sentinel fields. |
| `_scroll_code_view(widget, dx, dy)` | Clamps both scroll axes using the measured width of the widest line, the text area, the line count and the row height. |
| `timeline(id, x, y, w, h)` | Creates a lane timeline with identity view and hidden cursor. |
| `timeline_lane(id, label)` | Creates an id/label lane record. |
| `timeline_add_lane(tl, lane)` | Appends a lane and returns its index. |
| `timeline_lane_index(tl, lane_id)` | Resolves lane id to index or -1. |
| `timeline_marker(t, lane, kind)` | Creates a time/lane/kind event record. |
| `timeline_span(t0, t1, lane, kind)` | Creates a time interval/lane/kind record. |
| `timeline_add_marker(tl, m)` | Appends a marker and incrementally widens accounted bounds. |
| `timeline_add_span(tl, s)` | Appends a span and incrementally widens accounted bounds. |
| `timeline_style(tl, kind, style)` | Associates an event kind with theme-key or literal RGB style. |
| `timeline_set_cursor(tl, t)` | Sets cursor silently without user scrub callback. |
| `_tl_widen(tl, ta, tb)` | Internal: Widens initialized cached time endpoints. |
| `timeline_invalidate(tl)` | Resets bounds and marker/span scan counters. |
| `_tl_scan(tl)` | Internal: Scans unaccounted marker/span endpoints into cached bounds. |
| `timeline_bounds(tl)` | Resolves data time endpoints with explicit overrides. |
| `_tl_origin(tl)` | Internal: Resolves cached absolute timeline origin or local coordinates. |
| `timeline_view(tl)` | Returns transformed time bounds and ruler/lane body geometry. |
| `timeline_to_pixel(tl, t)` | Maps time to absolute unrounded x. |
| `timeline_from_pixel(tl, sx)` | Maps absolute x to visible time. |
| `timeline_lane_at(tl, sy)` | Maps absolute y to lane index or -1. |
| `timeline_reset_view(tl)` | Resets time pan and zoom to identity. |
| `timeline_pan_by(tl, dpx)` | Converts pixel delta into time pan offset. |
| `timeline_zoom_at(tl, factor, sx)` | Clamps zoom while preserving time under anchor x. |
| `_tl_kind_color(tl, kind, explicit)` | Internal: Resolves item color, then kind style, then stable palette fallback. |
| `_render_timeline(widget, ax, ay)` | Internal: Emits the widget's primitive geometry and colors, with visible data and containment rules. |
| `_tl_scrub_to(tl, sx)` | Internal: Clamps pointer to body bounds, sets cursor and reports user scrub. |
| `_mousedown_timeline(hit, root, mx, my, ev)` | Internal: Applies the widget's pointer gesture and invokes its configured callback or claims drag. |
| `_drag_timeline(w, ev)` | Internal: Updates the held pan, selection or scrub gesture from event coordinates. |
| `_wheel_timeline(w, ev)` | Internal: Zooms about the actual event or toolkit pointer anchor. |
| `_mousemove_timeline(hit, root, mx, my)` | Internal: Computes observable nearest sample/bar/item hover from actual pointer coordinates. |
| `_clear_hover_timeline(widget)` | Internal: Clears the widget's hover sentinel fields. |

## Core UI, orchestration and button contracts

| Signature | Contract |
|---|---|
| `_build_focus_list(widget)` | Internal: append visible focusable widgets in tree order, including active nested controls. |
| `_clear_hover(widget)` | Internal: clear hover through registered handlers and recurse through container children. |
| `_clear_pressed(widget)` | Internal: release pressed state through registered handlers and nested children. |
| `_draw_arc(cx, cy, r, start_angle, end_angle, thickness, color)` | Internal: draw finite concentric point arcs using the requested angles, radius and color. |
| `_draw_box(x, y, w, h, bg, border)` | Internal: draw a rectangular fill with an optional border through the rounded-box primitive. |
| `_draw_disabled_overlay(x, y, w, h)` | Internal: paint the theme disabled color over the supplied bounds with alpha 140. |
| `_draw_focus_ring(x, y, w, h, rad)` | Internal: paint four two-pixel strips outside the focused widget bounds. |
| `_draw_hover_shade(widget, ax, ay, w, h, radius)` | Internal: overlay the enabled widget's pressed or hover theme shade without replacing its fill. |
| `_draw_rbox(x, y, w, h, rad, bg, border)` | Internal: draw an optional border and inset fill using the supplied corner radius. |
| `_text_clipped_display(text, w, scale)` | Internal: the string `_draw_text_clipped` draws for text in `w`: `_text_fit_draw`'s string when the text fits without its trailing whitespace, else `_text_ellipsize`'s, or null when that is empty because not even `...` fits (#1714). |
| `_draw_text_clipped(x, y, w, text, color, scale)` | Internal: emit one line of text in measured available width, the string `_text_clipped_display` returns: text that fits without its trailing whitespace is drawn through `_text_fit_draw`, wider text is drawn as `_text_ellipsize` returns it, cut at a UTF-8 character boundary before `...`, and nothing is drawn when the ellipsis itself does not fit (#1714). |
| `_text_centre_width(text, w, scale)` | Internal: the width text centred in `w` is placed by: the advance of the string `_text_clipped_display` returns, less its trailing characters that draw no ink (0 when it draws nothing). Under the bitmap font, which draws every other whitespace byte as `?`, that is trailing spaces; under any other font, the trailing run of `_blank_space` members. A tab draws ink under the bitmap font and every TTF font measured, and is counted (#2698 review). |
| `_blank_space` | Internal: the Unicode space separators (category Zs, less U+1680) that draw no ink under a TTF font, measured with `gfx_read`; `_text_centre_width` leaves a trailing run of them out under any font but the bitmap one (#2698 review). |
| `_draw_text_cut(x, y, w, text, color, scale)` | Internal: the unmarked cut kept for editable text placed by character position: fitting text is drawn as `_draw_text_clipped` draws it, wider text is cut to the longest prefix of whole UTF-8 characters that fits, with no ellipsis, and nothing is drawn when the first character is too wide (#1714). |
| `_text_fit_width(text, scale)` | Internal: measured width with trailing whitespace excluded: Unicode White_Space (25 code points), tested on each last whole UTF-8 character, so a member is excluded whole; every other character counts as text, including a byte that is not part of a whole character and a character that merely ends in a member's last byte. Leading and interior whitespace still count. Layout and alignment continue to use exact `text_width`. |
| `_text_fit_end(text)` | Internal: the byte offset where the trailing whitespace run that `_text_fit_width` excludes begins (the length of the text when it has none) (#1683). |
| `_text_next_offset(text, start)` | Internal: return the byte offset just after the UTF-8 character starting at `start`. An invalid byte advances by one, and the end of the string stays at the end. |
| `_text_last_char(text, end)` | Internal: the start offset and code point of the whole UTF-8 character that ends at byte offset `end`; `[end - 1, -1]` when those bytes are not one well-formed character (a lone or extra continuation byte, a truncated sequence, an overlong form) (#1683). |
| `_text_fit_draw(text, w, scale)` | Internal: the string to draw for text that fits `w` without its trailing whitespace: the text unchanged when it fits whole or its trailing whitespace run is spaces only (a space draws no ink, so padding is kept), else the text without that whole run, even a part inside `w`, since non-space whitespace can draw ink (one `?` per byte in the bitmap font, or a missing-glyph box in a TrueType font that lacks the glyph); a multi-byte member is dropped whole, never cut (#1683). |
| `_text_ellipsize(text, w, scale)` | Internal: judge fit without trailing whitespace and return fitting text unchanged (including padding), else its longest measured whole-word prefix plus `...`; a word is cut only when no whole word fits beside the ellipsis, and then after whole characters: only prefixes ending on a UTF-8 character boundary are measured and kept, never one inside a multi-byte sequence; nothing is returned when the ellipsis itself does not fit (#1683). |
| `_text_wrap(text, w, scale, max_lines)` | Internal: greedily wrap text into lines whose width without trailing whitespace fits w, breaking only at spaces; spaces before each line and at ordinary line ends are dropped; on the last allowed line, a fitting remainder keeps its padding and is ellipsized only when non-whitespace text remains; a too-wide word gets its own ellipsized line; when a line needs the ellipsis and `w` is narrower than `...`, it returns no lines, so no part of the text is drawn as the whole (#1683). |
| `_text_glyphs(scale)` | Internal: scan the printable ASCII glyphs at a scale once per font signature (the probe string's width plus the line height) and return the signature, the widest advance `cw`, the ink `trail` and the line height `line_h`; the trail is `scale` when every glyph is `6 * scale` wide and a line `7 * scale` tall (the bitmap font, whose advance ends in a blank column), else 0 (#1714). |
| `_text_ink(text, scale, x?, y?)` | Internal. Returns the ink bounds at the given drawing origin, which defaults to `(0, 0)`. Uses the host's width and line-height metrics to estimate the bounds when `gfx_text_ink` is unavailable. |
| `_text_ink_trail(scale)` | Internal. Returns the bitmap font's one-column gap in pixels when the font has bitmap metrics, or zero otherwise. |
| `_text_fractional_edge_room(x, own, edge, text, scale)` | Internal. Selects a width budget for a fractional bitmap scale by checking the ink of the text that would actually be drawn, including a possible ellipsis, against the clip edge. |
| `_text_edge_room(x, own, edge, text, scale)` | Internal. Returns the room for text drawn at `x`, using its ink to test the clip edge and its advance to respect the slot width `own` when supplied. |
| `_text_centred_room(cw, left, right, text, scale)` | Internal. Computes the room for text centred on a span of width `cw`, allowing the full string when its ink fits between the left and right clip edges at its drawing position. |
| `_find_scrollable_at(widget, ox, oy, mx, my)` | Internal: find the deepest visible registered scroll target containing the pointer. |
| `_find_visible_dialog(widget)` | Internal: recursively locate the first visible dialog in a widget tree. |
| `_focus_next(root, reverse)` | Internal: rebuild the visible focus order and move forward or backward with wraparound. |
| `_handle_focus_key(root, ev)` | Internal: consume supported focus navigation and activation keys, updating the selected control. |
| `_has_open_popup(widget)` | Internal: report whether a dropdown, combobox or menu bar currently exposes its popup. |
| `_hit_test(widget, ox, oy, mx, my)` | Internal: resolve the visible widget under a point through the widget registry. |
| `_is_container(t)` | Internal: read the authoritative registered container flag, including custom widget types. |
| `_is_focusable(widget)` | Internal: require a registered focusable type and an enabled, visible widget. |
| `_measure_widget(widget)` | Internal: measure the intrinsic size of an auto-sized label or grid. |
| `_layout(widget, ox, oy, placed, keep_size)` | Internal: stamp absolute positions and recursively lay out children. Containers pass `placed` to record the child’s origin and `keep_size` when its box is already assigned. |
| `_layout_box(widget, horizontal)` | Internal: arrange horizontal or vertical children using padding, gaps, alignment and flex. |
| `_layout_toolbar(widget)` | Internal: place toolbar children left to right and center them vertically. |
| `_match_hotkey(ev)` | Internal: invoke the first registered callback matching the event key and exact modifiers. |
| `_register_widget(type_name, opts)` | Internal: install a widget type's rendering, event and container options in the registry. |
| `_remove_tween(widget, field)` | Internal: remove an active tween for one widget id and field while retaining other fields. |
| `_render_button(widget, ax, ay)` | Internal: draw themed or custom fill, enabled feedback and the label through `_draw_button_label`. |
| `_draw_button_label(widget, ax, ay, tc)` | Internal: ellipsize the label to the button width less 4px and centre the string drawn, less its trailing spaces (`_text_centre_width`), not the whole label; a button too narrow for `...` draws no label (#1714). |
| `_render_checkbox(widget, ax, ay)` | Internal: draw selected check strokes or an empty box, label and hover feedback; a label whose ink runs past the widget's edge (`_text_edge_room`) ends in an ellipsis (#1714). |
| `_render_dnd()` | Internal: paint the active drag label beside the current pointer with translucent background. |
| `_render_toasts()` | Internal: paint active messages at the window's right edge, fading near expiry. |
| `_render_toggle(widget, ax, ay)` | Internal: paint the pill background and position its thumb according to the current value. |
| `_render_toggle_button(widget, ax, ay)` | Internal: draw the active or inactive button palette and the label through `_draw_button_label`. |
| `_render_tooltip()` | Internal: paint a delayed tooltip near its pointer, clamped to window bounds. |
| `_scroll_panels(widget, dx, dy)` | Internal: route scroll deltas to registered handlers or recurse through nested containers. |
| `_sync_focus_to(widget)` | Internal: set the focused widget and locate its index in the current focus list. |
| `_tween_get(widget, field)` | Internal: read one supported numeric widget field for animation interpolation. |
| `_tween_set(widget, field, val)` | Internal: write one supported numeric widget field during an animation update. |
| `_unfocus_all(widget)` | Internal: clear text-input focus recursively through the supported widget tree. |
| `_update_toasts()` | Internal: discard messages whose elapsed duration has reached their expiry. |
| `_update_tweens()` | Internal: interpolate pending fields at the current clock and complete expired animations. |
| `add_child(parent, child)` | Append the child widget to the parent's children and return the parent. |
| `app_loop(root, on_key, on_tick)` | Poll events, route input, update layout and animation, and render until quit or callback termination. |
| `button_min_width(text)` | Measure the width that fits a button or toggle button label. |
| `button(id, x, y, w, h, text, on_click)` | Create an enabled button with label, callback and initially clear hover and pressed state. |
| `cancel_tweens(widget)` | Cancel every active animation targeting the supplied widget id. |
| `checkbox(id, x, y, text, value, on_change)` | Create a checkbox whose width includes its measured label and whose value is supplied by the caller. |
| `claim_drag(widget)` | Capture subsequent pointer motion and release events for the specified widget. |
| `ui_dispatch(root, ev)` | Route keyboard, pointer, drag and wheel events through the active modal and widget registry. |
| `find_by_id(widget, id)` | Search the widget and supported descendants for the requested id, returning null when absent. |
| `handle_key(root, ev)` | Apply hotkey, modal, text-input and focus priorities and report whether a key was consumed. |
| `pop_modal()` | Hide and return the top dialog, remove it from the modal stack and rebuild focus. |
| `push_modal(dlg, parent_w, parent_h)` | Center and show a dialog, append it to the modal stack and scope focus to its children. |
| `register_hotkey(combo, callback)` | Append a key combination and callback to the ordered hotkey registry. |
| `release_drag()` | Clear the current pointer-capture owner. |
| `_draw_widget(widget, ox, oy)` | Internal: draw a widget and its laid-out descendants at the supplied paint origin. |
| `render(widget, ox, oy)` | Lay out the visible widget and its descendants, then draw at the supplied origin, preserving clipping and focus feedback. |
| `request_quit()` | Latch the quit request that ends the current application loop after its frame. |
| `set_theme(t)` | Select the theme palette used by subsequent toolkit rendering and construction. |
| `show_dialog(dlg, parent_w, parent_h)` | Show and center a dialog through the same modal-stack operation as push_modal. |
| `show_menu(menu_widget, x, y)` | Set the popup menu origin, show it and clear its hover selection. |
| `show_toast(text, duration)` | Append a timed message using the current graphics clock and optional default duration. |
| `stack_horizontal(widgets, x, y, gap)` | Position widgets left to right with the supplied origin and gap, returning the list. |
| `stack_vertical(widgets, x, y, gap)` | Position widgets top to bottom with the supplied origin and gap, returning the list. |
| `theme()` | Return the currently selected theme palette. |
| `theme_color(key, fallback)` | Return an active-theme value, or the caller-provided fallback when its key is absent. |
| `theme_dark()` | Return the built-in dark theme palette. |
| `theme_high_contrast()` | Return the built-in high-contrast theme palette. |
| `theme_light()` | Return the built-in light theme palette. |
| `toggle(id, x, y, value, on_change)` | Create a compact on/off pill with the supplied value and change callback. |
| `toggle_button(id, x, y, w, h, text, on_click)` | Create an initially inactive labeled toggle button with on/off theme colors. |
| `tween(widget, field, target, duration, easing)` | Replace a numeric widget field's prior animation and return its new timed interpolation record. Boolean checkbox/toggle values raise before queue changes; assign them directly. |
| `ui_clip_pop()` | Remove the top clip and restore its parent rectangle or clear the backend clip. |
| `ui_clip_push(x, y, w, h)` | Intersect a new rectangle with its parent and push the resulting backend clip. |
| `_ui_clip_push(x, y, w, h, fit_text)` | Internal. A dock enables label fitting inside the new clip. Nested clips inherit the setting, and a horizontal scroll viewport clears it. |
| `_dock_text_clip()` | Internal. Returns the current clip frame when dock text fitting is active, or null elsewhere. |
| `unregister_hotkey(combo)` | Remove registrations whose key combination exactly matches the supplied string. |

<!-- ui-surface-contracts:end -->

### lib/keys.eigs

US-layout keyboard-event conversion shared by text-entry consumers.

| Function | Signature | Description |
|---|---|---|
| `key_to_char` | `key_to_char of [key, shift]` | Return the printable character for a key name and shift flag, or an empty string for a non-character key. |

This example is executable (and is checked by the documentation example suite):

```eigenscript
import keys

print of (keys.key_to_char of ["[", 1])
print of (keys.key_to_char of ["a", 1])
```
```output
{
A
```
