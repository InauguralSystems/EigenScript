# Float-to-integer measurements on target builds (#2644)

The Linux [census](float-int-census.md) covers a particular set of Clang
translation units. A conditional definition can change the type of an
expression on a line outside that conditional. Counting lines under
preprocessor directives cannot tell us which conversions another target sees.

## Measurement

Run the same three commands as the Pages build, from the repository root
with the workflow's Emscripten SDK on PATH. Use a clean checkout and a fresh
shell for each build so the compiler runs and the shell removes its trace.

```sh
(
    set -e
    . tools/float_int_capture.sh
    bash web/build.sh
    python3 -B tools/float_int_targets.py
)
```

For each invocation the recorder saves the working directory and individual
arguments in a temporary file. It restores the original PATH before calling
the compiler, including the CI compiler guard when present. The probe groups
the C inputs by compiler, working directory and flags. It ignores preprocess
and dependency scans, drops build outputs and link inputs and rejects
response files or incomplete records. AST replay uses a separate compiler
guard log so each job checks activity from the build alone. Its scope is the named compiler drivers resolved through
PATH by these recipes. It cannot see an absolute compiler path.

| Job | Build sampled | Evidence |
| --- | --- | --- |
| Pages | Playground with emcc | wasm32 units, JSON and time |
| Linux matrix | Hosted runtime | GCC inventory and Clang comparison |
| Freestanding | Symbol check and RV32 environment test | gcc and musl-gcc inventories, both RV32 CPU profiles and the hosted RV32 binary |
| macOS arm64 | Runtime and language server | Apple Clang, 45-minute job budget |
| Nightly macOS x86-64 | Runtime and language server | Apple Clang, 60-minute job budget |

Both macOS jobs build the language server before the sanitizer toolchain
changes PATH and before suite section [88] can build it. Each build logs
the Clang version. The probe asks the same compiler and flags for
`__SIZEOF_LONG__` and `__CHAR_BIT__` so it tests literal bounds using the
target width, including the 32-bit `long` on wasm32 and RV32.

The `inputs` lines show all recorded C units, including repeated builds with
different flags. The module reads each AST through the existing census and
uses its source boundary, so a wrapper outside `src/` counts as an input but
its own code does not count towards `outside`. A failed group counts in
`incomplete`. A nonzero `incomplete` means the timing covers only a partial
run. Compare the sum of the `probe` seconds for a job with that job's elapsed
time and timeout. The timer includes JSON generation and analysis. It
excludes the build and the cost of writing the trace during the build.

During measurement the build must pass and the trace must contain C inputs.
The conversion counts and compiler capabilities are observations. The first
target for enforcing the census after measurement is emcc on Pages.
Intel macOS remains in the nightly workflow.

## Compiler scope

GCC and musl-gcc are inventory only. GCC does not supply Clang's JSON AST.
Compiling their inputs again with Clang would change compiler-defined
macros and potentially select a different expression. We exclude GCC-only
conversions from the claim until there is an independently tested GCC-native
detector. The existing GCC builds and warning checks continue to run.

With Zig 0.17.0, passing the usual AST flags to `zig cc -c` produced JSON
but exited with a missing object on rename. The probe uses that driver's
`-###` frontend command for the same source, CPU and target. It replaces
object emission with the JSON dump and removes the object output argument.

For a calibration, use a scratch checkout and a C unit in `src/` containing
the following definition. Compile the unit once with Linux Clang and once
with emcc or RV32 Zig under the recorder. Linux Clang observes zero
conversions and each cross compiler observes one at the return statement.

```c
#if defined(__EMSCRIPTEN__) || defined(__riscv) || defined(__APPLE__)
# define NUMBER (v * 0.5)
#else
# define NUMBER 5
#endif
int integer(int v) { return NUMBER; }
```
