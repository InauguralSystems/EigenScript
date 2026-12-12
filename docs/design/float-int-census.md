# Float-to-integer conversion census

Run `python3 tools/float_int_census.py --check` to compile the census units
with Clang and report the detected conversions. The command fails on an empty
inventory or any detected conversion outside the helper bodies. The
migration of #1763 included `src/freestanding/mini_libm.c`, so the list of
standing exceptions is empty (`standing=[]`). The compiler supplies the
inventory. The tool reads no Markdown, and adding a table row cannot
authorize a conversion (#2650).

For a new conversion, choose the appropriate reader from `src/float_int.h`.

- `FLOAT_TO_INT_EXACT` requires an integral value in range.
- `FLOAT_TO_INT_ROUND_CLAMP` rounds and clamps to the requested bounds.
- `FLOAT_TO_INT_TRUNC_CHECKED` checks the range of the truncated result. Preserve
  any tighter checks on the input and handle a refused conversion.

Use the range forms where the destination has tighter limits.

## What the check covers

The hosted units come from the Makefile and `src/*.c`. The census also
includes every tracked `src/freestanding/*.c` file. Clang compiles those
with the flags read directly from the Makefile's `freestanding-libc-diff`
recipe (`-O2 -fno-builtin -ffp-contract=off -Wall -Wextra $(WERROR_FLAGS)`).
The gcc and musl-gcc host rows in `tools/freestanding_check.sh`
do not provide Clang ASTs and are outside this check.

A detected conversion belongs to a helper (**K**) only when its compiling
translation unit is `src/float_int.c`, both range endpoints are plain file
locations, and its range lies within one of the six named function bodies
in that unit's Clang AST. The tool prints each K conversion with its unit,
location, types and core name. The K count is derived from the source.
The integer wrappers in `float_int.h` have no floating-to-integer conversions
of their own.

The report counts the distinct detected conversions in `examined`. The
`outside` count covers all detected conversions outside K, with the file,
line, column, function and types printed for each. In particular, a
translation unit that includes `float_int.c` owns sites for its conversions.

The detector excludes representable integral literals using the compiler's
target width for `long`. It does not validate helper semantics or integer
narrowing or recognize intrinsics. The boundary test checks helper semantics.
The [target builds](float-int-targets.md) extend enforcement to emcc on
wasm32 and record the scope of the other compiler measurements (#2644).

## Calibration

`python3 tools/float_int_census.py --selftest` runs the real `--check` in a
scratch repository with clean hosted and freestanding controls. In each it
adds a raw cast and the matching row from the retired census format. Both
must fail and name the conversion. The freestanding control requires a flag
from the scratch Makefile's `freestanding-libc-diff` recipe. A failed Git
source listing must also stop the check.

The test also compiles the r1–r3 review corpus through `--check`, using the
frozen 4c26cfe4 detector's counts on the same inputs as its expected site
scores. Its location cases cover a direct include from another unit, macro
conversions with either or both endpoints expanded inside a core body, an
ordinary conversion outside the core bodies in the core unit, and a header
conversion whose byte offsets overlap a core body's range.
