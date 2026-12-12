# Float-to-integer checks on target builds (#2644)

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
    python3 -B tools/float_int_targets.py --check-emcc
)
```

For each invocation the recorder saves the working directory and individual
arguments in a temporary file. It restores the original PATH before calling
the compiler, including the CI compiler guard when present. The probe groups
the C inputs by compiler, working directory and flags. It ignores preprocess
and dependency scans, drops build outputs and link inputs and rejects
response files or incomplete records. AST replay uses a separate compiler
guard log so each job checks activity from the build alone. The recorder
sees the named compiler drivers resolved through PATH by these recipes.
It cannot see an absolute compiler path.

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

## Hosted measurements

These measurements come from the hosted builds on December 12,
2026. Each job link includes the actual compiler flags and input paths.
Counts refer to compilations, so a file built with two profiles appears
twice. Job times include setup and testing. Probe times include the AST
work only. All measured groups completed with zero incomplete inputs.

| Job | Inputs | JSON units | Probe time | Whole job |
| --- | ---: | ---: | ---: | ---: |
| [Pages, emcc 3.1.74](https://github.com/InauguralSystems/EigenScript/actions/runs/48995735254/job/150700360566) | 31 | 31 | 19.74 s | 1m37s |
| [Linux Clang](https://github.com/InauguralSystems/EigenScript/actions/runs/48995735382/job/150700681776) | 36 | 36 | 21.79 s | 1m43s |
| [Linux GCC](https://github.com/InauguralSystems/EigenScript/actions/runs/48995735382/job/150700681784) | 36 | 0 | 0.00 s | 12m20s |
| [Freestanding and RV32](https://github.com/InauguralSystems/EigenScript/actions/runs/48995735382/job/150700681722) | 245 + 35 | 70 + 35 | 32.82 + 19.25 s | 8m36s |
| [Apple Clang 21, arm64 runtime and LSP](https://github.com/InauguralSystems/EigenScript/actions/runs/48996949192/job/150704405628) | 36 + 31 | 36 + 31 | 27.00 + 26.28 s | 18m56s |
| [Nightly Intel Mac runtime](https://github.com/InauguralSystems/EigenScript/actions/runs/48991651187/job/150687382757) | 36 | 36 | 56.02 s | 37m05s |

The freestanding inventory includes 140 GCC and 35 musl-gcc inputs.
Zig compiled 35 units for each of two RV32 profiles and another 35 for
the hosted environment-version test. On arm64 the probes took 53.28 s
out of a 45-minute limit. The Intel runtime probe took 56.02 s out of a
60-minute limit. That first Intel measurement preceded LSP capture.
Intel remains nightly.

## Pages enforcement

The measurement runs preceded the final helper migration in #1763.
For example, emcc found five sites outside the helper cores. After the
migration the Pages job runs `--check-emcc` on every playground build.
It checks the real emcc input list, including repetitions, against the
Makefile's `EMBED_SOURCES` plus `web/eigs_wasm.c`. Every input must yield
a JSON AST with 32-bit `long` and the complete scan must find helper
conversions and zero outside sites. The source boundary remains `src/`.
Other targets report measurements without enforcing the conversion count.

`bash tests/test_float_int_emcc.sh` runs the same command on a small
emcc build. It checks a clean control, an Emscripten-only conversion,
a failed compile during replay, an empty set of helpers, a missing unit
and a truncated argument record.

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
