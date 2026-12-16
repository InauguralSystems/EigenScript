# Freestanding dependency ledger

[EigenOS](https://github.com/InauguralSystems/EigenOS) runs the freestanding
EigenScript runtime. CI runs `make freestanding-check` to check which symbols
the runtime imports and, after linking its mini-libc and mini-libm, which
roots the kernel must provide.

This ledger records how the build handles each host dependency. It also tracks
what to leave out of the profile (DROP), what still needs hardening (HARDEN),
and which arithmetic helpers each target needs from its compiler (CRT).

The guiding idea: freestanding doesn't *add features*, it forces the runtime to
**own its substrate** (heap, math, the I/O seam) instead of inheriting it from
Linux. Most of the surface either gets built once, dropped, or evaporates under
the right build flags.

## How this was measured

The minimal build (`make` → `src/eigenscript`, **v0.26.0**) imports **136**
external symbols from `libc`/`libm`/`pthread`. Regenerate:

```bash
make
nm -D -u src/eigenscript | awk '{print $2}' | sed 's/@.*//' | sort -u
```

Shared libs: `libc.so.6`, `libm.so.6` (and the dynamic loader). No `libpthread`
split (glibc 2.34+ folds it into libc); no networking symbols in the minimal
build (those live in the optional HTTP extension).

## Disposition legend

| | meaning |
|---|---|
| **ROOT** | an *irreducible* primitive — touches hardware or the kernel seam (or is a libm kernel). The real per-platform substrate; implement once per platform. |
| **ORDINARY** | a *derived* form, pure portable composition over the roots — a write-once mini-libc/libm, the *same* code hosted or bare-metal. **Not** per-platform work. |
| **HAL** | the named seam the ROOT primitives are reached through (the kernel implements it). |
| **DROP** | compile out — not present in the freestanding profile |
| **ELIM** | disappears under freestanding build flags / our own `_start` |
| **HARDEN** | exists but is young; firm it up *before* it's load-bearing |
| **CRT** | compiler-emitted arithmetic/conversion helper; link the target's libgcc or compiler-rt builtins archive |

**The key distinction (and the correction to a flat reading of this ledger):**
the 136 symbols are *not* 136 things to build. They reduce to ~10 **ROOT**
families — the substrate that genuinely differs per platform — and a large body
of **ORDINARY** derived forms that are portable C written once. Below, each
subsystem names its root(s); the rest of its symbols are ordinary forms over
them.

## The roots (the real freestanding substrate)

| root | reached via | the ordinary forms it generates |
|---|---|---|
| `page_alloc` / `page_free` | HAL (physical pages) | `malloc` `calloc` `realloc` `free` (a heap over pages) |
| `console_write(bytes)` | HAL (VGA/serial) | the whole `printf`/`fputs`/`puts`/`putc`/`fwrite`/`write` family + `vsnprintf` formatter |
| `read_char` | HAL (PS/2) | `fgets` `fgetc` `read` |
| `clock_ns` | HAL (TSC/PIT) | `clock_gettime` `time` `usleep` |
| `spawn` / `yield` / `park`+`unpark` + atomic CAS | HAL (scheduler) | `pthread_mutex_*` `pthread_cond_*` `pthread_once` `pthread_self` |
| `map_exec` (RX pages) | HAL (deferrable) | `mmap` `mprotect` `munmap` |
| entropy (`RDRAND`/TSC) | HAL/hardware | `rand` `srand` `drand48` `lrand48` `srand48` `seed48`; the 16-byte hash key the host passes to `eigs_set_hash_key` before its first state (#3112) |
| `halt` / `panic` | HAL | `exit` `_exit` `abort` `atexit` |
| `memcpy` `memset` `memcmp` | compiler/hardware intrinsic (near-root) | the rest of `mem*`/`str*` byte ops |
| atomic libcalls wider than the ISA | HAL (interrupt mask) | `__atomic_*` operations the compiler cannot emit lock-free |
| libm kernels: `exp` `log` `sin`/`cos` core `atan` core | BUILD (~4 fns) | `pow`=exp(y·log x), `log2` and `log10` (share the double-word log₂ reduction with `pow`), `expm1`/`log1p` (own series near zero: \|x\|≤1 and \|x\|≤0.5; the exp/log cores beyond), `tan`, `atan2`, `sqrt`, `acos`/`asin` |

Everything not in this table — `strlen`/`strcmp`/`strstr`/…, `strtod`/`strtol`
(parsers), `qsort`, ctype tables, the printf family, the pthread sync types, the
PRNG, the non-kernel libm — is **ORDINARY**: portable, platform-agnostic, write
once.

## Ledger

### Memory — `BUILD` (the root expansion)
`malloc` `calloc` `realloc` `free`
The whole refcount + cycle-collector machinery bottoms out here. Bare
metal has no `malloc`: ship an allocator backed by physical pages the kernel
hands us. The general heap is
the new piece, and everything else allocates through it. **Highest priority —
nothing else runs without it.**

### Math (libm) — `BUILD` subset (load-bearing, not optional)
`log` `log2` `log10` `pow` `sqrt` `exp` `expm1` `log1p` `sin` `cos` `tan` `asin` `acos` `atan` `atan2`
`fmod` `round`
`log2` is called by the **non-numeric observer entropy path**: numeric
leaves inside a container still use `entropy_of_num`. Numeric binding
observations no longer compute entropy. Freestanding still needs libm. Minimum for the core: `log2`, `fabs`. The rest back the STEM stdlib;
vendor a small libm or implement on demand.

### String / mem — `BUILD` tiny
`memcpy` `memmove` `memset` `memcmp` `strlen` `strcmp` `strncmp` `strchr`
`strrchr` `strstr` `strdup` `strncpy` `strtod` `strtol` `strtoul` `strtok_r`
`strerror`
A freestanding `string.h` is ~100 lines (gcc may inline some). `strtod`/`strtol`
(number parsing) are the only non-trivial ones. `strdup` allocates → routes
through the new heap.

### I/O: stdio + filesystem — `HAL` (output) + `DROP` (most of fs)
`open` `read` `write` `close` `lseek` `fopen` `fdopen` `fclose` `fread` `fwrite`
`fgets` `fgetc` `fputs` `fputc` `fflush` `fseek` `ftell` `setvbuf` `putc`
`putchar` `puts` `snprintf` `stat` `opendir` `readdir` `closedir` `mkdir`
`mkstemp` `dup` `dup2` `pipe` `fcntl` `poll` `tcgetattr` `tcsetattr` `isatty`
The bulk of the surface, but mostly *not* reimplemented:
- **`HAL`**: `print`/console output → VGA + COM1 serial; `read_char` → PS/2
  keyboard. `snprintf` (string formatting) is `BUILD` (used internally).
- **`DROP`**: real filesystem ops, `pipe`/`dup`/`fcntl` (subprocess plumbing),
  `tcgetattr`/`poll` (terminal/multiplexing) — gone in the freestanding profile
  until there's a kernel FS to back them.

### Threading — `HAL` + `HARDEN`
`pthread_create` `pthread_join` `pthread_once` `pthread_self`
`pthread_mutex_*` `pthread_cond_*` `pthread_condattr_*`
`pthread_self` is thread IDENTITY, not scheduling: the #1142 replay tape
records which OS thread opened it, so a take from any other thread fails
loud instead of silently mixing taped and live values. On EigenOS it is a
constant, because every task runs on the one CPU thread (the replay check
keys the owning state separately). EigenOS checks before each kernel link
that it defines every root in `tools/freestanding_hal_roots.txt` (#1181).
Route onto the kernel's own scheduler + sync primitives via the HAL. **But
harden first**: the threading/channel layer is the youngest part of the runtime
(#293 cross-thread channel UAF; before #295/#297 the cycle collector was
disabled once multithreaded and spawn-thread programs leaked — the ASan floor,
now driven to 0). Freestanding
threading on a custom scheduler will lean hardest on exactly this code, so it
should be solid before EigenOS depends on it. (EigenGauntlet's `concurrent` lab
is the standing pressure here.)

### Time — `HAL`
`clock_gettime` `time` `usleep` `pthread_condattr_setclock`
`monotonic_*`, the observer dH timing, deterministic-replay timestamps, and
`usleep` → PIT/TSC/HPET via the HAL.

### Executable memory (JIT) — `HAL`, deferrable
`mmap` `mprotect` `munmap`
The copy-and-patch JIT emits machine code and needs executable pages (W^X). On
bare metal the kernel must map RX pages on request. **Deferrable**: run
interpreter-only first (the WASM build already compiles the JIT out), add
exec-page support later. (`mmap` may also back large allocations — fold into the
heap/HAL.)

### Randomness — `BUILD` tiny
`rand` `srand` `random` `drand48` `lrand48` `srand48` `seed48`
A small PRNG seeded from a hardware entropy source (`RDRAND`/`RDSEED` or TSC
jitter). Used by `random_int`/`randn`/stdlib.

### Process / signals — mostly `DROP`, a little `BUILD`
`fork` `vfork` `execvp` `waitpid` `kill` `signal` `getpid` `sysconf` `system`
`getenv` `exit` `_exit` `abort` `atexit`
- **`DROP`**: subprocess (`fork`/`execvp`/`waitpid`) and POSIX signals — no
  child processes on bare metal (yet).
- **`BUILD`/`ELIM`**: `exit`/`_exit`/`abort` → halt the CPU / panic; `getenv` →
  empty stub or a kernel config table; `atexit` → no-op.

### Regex — `DROP` → route to EigenRegex (the route now exists)
`regcomp` `regexec` `regfree`
The regex builtins use glibc ERE. Freestanding: drop the C builtins and load
**EigenRegex**'s `regex_compat.eigs` (ERE-parity as of its S8, 2026-07-01) —
builtin-shaped drop-ins for `regex_match`/`regex_find`/`regex_replace` over the
pure-EigenScript Pike VM, differential-tested against these builtins as the
oracle. Documented divergences: POSIX leftmost-longest vs Pike-VM
leftmost-first, and no `\b`. The ecosystem feeding its own substrate.

### ctype / sort — `BUILD` tiny
`__ctype_b_loc` `__ctype_tolower_loc` `__ctype_toupper_loc` (`isalpha`/`toupper`
table accessors) · `qsort`
A static ctype table and a ~20-line `qsort` are trivial freestanding additions.

### C-runtime glue — `ELIM` (build flags / our own `_start`)
`__libc_start_main` `__errno_location` `__stack_chk_fail` `__cxa_atexit`
`__cxa_finalize` `__gmon_start__` `_ITM_registerTMCloneTable`
`_ITM_deregisterTMCloneTable` `__fprintf_chk` `__printf_chk` `__snprintf_chk`
`__vsnprintf_chk` `__realpath_chk` `__memcpy_chk`
None of these are real work — they vanish in a freestanding build:
- `__libc_start_main` — we provide our own `_start` (EigenOS already does).
- `*_chk` (the `__*printf_chk`/`__memcpy_chk` fortify wrappers) — disappear with
  `-U_FORTIFY_SOURCE` (or `-D_FORTIFY_SOURCE=0`).
- `__stack_chk_fail` — `-fno-stack-protector` (or a 2-line stub + a `__stack_chk_guard`).
- `__errno_location` — a single thread-local `errno`.
- `__cxa_atexit`/`__cxa_finalize`/`__gmon_start__`/`_ITM_*` — toolchain/profiling
  glue, weak and eliminable.

### Compiler runtime and narrow-target atomics — `CRT` + `HAL`

A freestanding link includes the target compiler runtime: either libgcc or
compiler-rt's builtins archive. It supplies compiler-emitted 64-bit division,
modulus, and integer/double conversions; soft-float targets also take double
arithmetic and comparison helpers from that archive. These helpers are neither
libc nor kernel services.

Atomic libcalls are different. An operation that the ISA can implement
lock-free is emitted inline: RV32IMA's A extension therefore keeps the
runtime's 32-bit refcounts and gates lock-free. RV32 has no 64-bit LR/SC, so
the process-wide 64-bit environment birth counter still calls the `_8`
helpers. EigenOS supplies every imported `__atomic_*` helper as a **HAL root**
which masks interrupts around the operation on its single CPU thread. On an
RV32IMC core without A, the 1/4-byte helpers are kernel-owed as well. Such a
core is supported only with these interrupt-masking HAL roots; the mini-libc
deliberately does not provide racy plain-operation substitutes. This preserves
atomic semantics under preemption rather than silently assuming that the
target is non-preemptive.

## Critical path (what's actually new code)

The real per-platform work is the **~10 roots above**, not the 136 symbols. In
rough order:

1. **The HAL seam itself** — the architectural change. A thin interface
   (`page_alloc`, `console_write`, `read_char`, `clock_ns`, `spawn`/`yield`,
   `map_exec`, entropy, `halt`) that POSIX satisfies when hosted and the EigenOS
   kernel satisfies on bare metal. Today the runtime talks to POSIX directly;
   there is no seam. Cutting it is the load-bearing move — every other root
   plugs into it.
2. **Page + heap allocator** over the `page_alloc` root (gates all allocation;
   the general heap is the new piece).
3. **~4 libm kernels** (`exp`, `log`, `sin`/`cos`, `atan`); `log2`/`fabs` first
   — the observer needs them.
4. **The ordinary mini-libc/libm** over the roots — DONE 2026-07-02
   (`src/freestanding/`, see below): string ops, `strtod`, `qsort`, ctype,
   PRNG, the x86-64 floating-point environment trio (`fegetenv`, `fesetenv`,
   `feclearexcept`), the vsnprintf formatter, derived math —
   differential-tested against glibc. Still kernel-side: the printf-family
   wrappers over `console_write`
   and pthread sync over the scheduler roots (they ARE the HAL seam).
5. **Harden threading** (the scheduler roots) before it's load-bearing.
6. Defer: `map_exec`/the JIT (interpreter-only first), a filesystem, networking.

## Build profile (EXISTS since 2026-07-02)

The fourth profile beside `minimal` / `full` / `wasm`: **`freestanding`** —
compile with `-DEIGENSCRIPT_FREESTANDING=1`. It compiles out everything the
DROP rows above name: the filesystem builtins (incl. `load_file`/`import`,
which raise a profile-specific error), subprocess, terminal raw mode, libc
regex (route: EigenRegex's `regex_compat`), the page store, the trace-tape
file sinks, and the JIT (`EIGS_JIT_ENABLED` gates every arch check;
interpreter-only until the `map_exec` root exists). The host-only builtins
live in one whole-TU-gated file, `src/builtins_host.c` (#741, the
`ext_store.c` pattern — under the profile it compiles to a no-op registrar
plus the resolver stub), so the drop is a single gate rather than ~50
scattered `#ifdef` pairs, and a builtin that grows a host dependency
belongs there by construction. The entry point is
`eigs_embed.h` with **source strings** — `main.c` (the POSIX CLI) is not part
of the profile.

Three CI gates keep it honest:

- **`make freestanding-check`** (`tools/freestanding_check.sh`) — stage 1
  compiles the profile with `-ffreestanding -fno-stack-protector
  -U_FORTIFY_SOURCE`, links it relocatable, and fails if the undefined-symbol
  set contains anything outside `tools/freestanding_allowlist.txt` (~90
  symbols, all within). Stage 2 links the mini-libc/libm in and fails unless
  the residue is EXACTLY the kernel-owed HAL roots, including any
  target-emitted atomic fallback roots in `tools/freestanding_hal_roots.txt`.
  RV32IMA and RV32IMC rows link compiler-rt and check that same invariant.
- **`tools/freestanding_smoke.sh`** — builds a hosted binary of the profile
  behind an embed-API harness and proves the core language (functions, lists,
  dicts, f-strings, observer predicates) still runs while the carved surfaces
  fail loudly (undefined variable / profile-specific import error).
- **`tools/embed_stack_soak.sh`** — builds the same hosted binary behind the
  REPL-soak harness (`tools/embed_stack_soak_main.c`) and runs it under a
  clamped stack rlimit, where per-AST-level C stack cost stops being invisible.
  Two runs: the REPL soak at 64 KiB, and a depth-guard probe at 256 KiB. What
  those two numbers mean is the next section.

### Stack budget and the depth guards

The soak's 64 KiB rlimit is a **per-level regression budget, not a stack
size anyone ships on.** It is deliberately tighter than the real target: its
job is to make a jump in stack cost per AST level fail loudly (that is what
caught #361 — a by-value `Compiler` costing ~12.7 KiB of C stack per AST
level), and a budget with little slack detects that fastest. Read it as a
tripwire, not as a worst-case bound, and do not derive anything from it. It
used to be described as "the EigenOS boot-stack size"; per #758 the EigenOS
boot stack was raised (to 1 MiB) as part of the #361 fix, so that reading is
stale. EigenOS lives in its own repository, so that figure is #758's
measurement rather than one this repo's CI can check — which is exactly why
the soak budget should not be described in terms of it.

**The depth guards are sized for the roomy boot stack, and the constrained
profile relies on the stack canary, not on the guards.** `PARSE_MAX_DEPTH`
(256, `src/parser.c`) and `COMPILE_MAX_DEPTH` (128, `src/compiler.c`) bound
C recursion so that deeply nested source — `eval` of untrusted input, say —
is rejected instead of running off the stack. They are fixed counts, chosen
against a stack with room, and they are **not** reachable on an
arbitrarily small stack: measured on the soak harness, the 64 KiB run
SIGSEGVs on deeply nested source long before `PARSE_MAX_DEPTH` trips, and
the guard needs roughly 144 KiB to reject cleanly and reliably. So on a
genuinely tiny stack the guard is not the binding constraint — the stack
is, and an embedder there is protected by the platform's overflow detection,
not by a depth count: hosted, the guard page (an instant SIGSEGV); bare
metal, the boot stack's own canary word (#758). Note that is a canary the
*kernel* places, not a compiler-inserted one — the profile compiles with
`-fno-stack-protector`, as the gate above shows.

That is a deliberate choice, not an oversight. The alternative — deriving
the guards from the stack at runtime — is a behavioural change to shipped
guards on every profile, in exchange for a bound that is still only as good
as its estimate of per-level cost. Anyone lowering the soak budget, or
relying on a depth guard on a constrained target, needs to know which of the
two is actually holding.

Both halves are tested rather than assumed: run 2 of the soak feeds the
parser source nested past `PARSE_MAX_DEPTH` at a stack with the headroom to
reach it, and requires the guard's own diagnostic plus a still-usable state
afterwards — a SIGSEGV there fails the gate.

## Mini-libc/libm (EXISTS since 2026-07-02)

`src/freestanding/` — the write-once portable layer, ~45 of the allowlist's
symbols: `mini_libc.c` (mem/str, glibc-ABI ctype tables, strtol/strtoul,
STABLE mergesort qsort — deterministic tie order hosted and bare-metal,
POSIX-exact rand48, errno/getenv/atexit glue), `mini_strtod.c`
(correctly-rounded decimal→double: Clinger fast path + exact digit-array
slow path), `mini_fmt.c` (vsnprintf/snprintf whose float conversions ride an
exact big-decimal digit engine — correct rounding at any precision), and
`mini_libm.c` (4 kernels + derived forms, no borrowed coefficient tables).

The FP-environment glue supports x86-64 and RISC-V. On x86-64,
`fegetenv`/`fesetenv` round-trip the complete x87 and MXCSR images; on RISC-V
with F or D they round-trip the architectural `fcsr` image. Both also provide
`feclearexcept`, and `fesetenv(FE_DFL_ENV)` installs round-to-nearest-even with
no sticky flags. Other architectures deliberately fail to compile until they
provide the same contract.

On soft-float RISC-V (`__riscv_flen` undefined), the three calls report and
keep the default environment. This is preferable to rejecting the target:
there is no architectural FP state or rounding mode to observe, save, clear,
or restore, so the default environment is the only truthful environment the
profile can expose. It does not pretend to restore state that software FP may
keep elsewhere.

Every function is `eigs_`-prefixed with standard-name aliases under
`-DEIGS_MINI_STANDARD_NAMES=1`, so the same objects diff hosted against
glibc and link freestanding. **`make freestanding-libc-diff`** is the oracle
gate (`tests/freestanding_libc_diff.c`, CI-run): bit/byte-exact for
mem/str/ctype/strtol/strtod/qsort/rand48/snprintf and the exact libm subset
(fabs/floor/ceil/round/sqrt/fmod); measured ulp vs glibc for the rest —
exp 1, sin/cos 1, log 2, expm1 2, log1p 2, log2 1, log10 2, tan 3, pow 5, atan/asin/acos 5, atan2 6
(bounds pinned in the harness). Known limits, documented: trig reduction is
Cody-Waite 3-word (full accuracy to |x| ~1.6e6, degrading beyond —
Payne-Hanek later if anything needs it); strtod takes no hex floats; rand/
random are a different (SplitMix64) generator — rand48 is the reproducibility
surface.

What remains before it links on bare metal is exactly stage 2's residue. A
freestanding host must supply the imported symbols listed in the public
[HAL-root allowlist](https://github.com/InauguralSystems/EigenScript/blob/main/tools/freestanding_hal_roots.txt), with the C/POSIX
interfaces used by the runtime: heap allocation and release, console output
and its streams, clock reads and sleeping, thread identity and scheduling,
mutexes and condition variables, one-time initialization, and process halt.
It must also supply the atomic fallbacks imported by its target, with the
interrupt-masking contract described above. The stage-2 link check rejects
unresolved symbols outside that allowlist; a host's final link must resolve
the imported roots. EigenOS is one consumer of this contract, not a required
source of its specification. The checked architectures are x86-64, RV32IMA,
and RV32IMC; RISC-V's FP environment supports both hardware F/D and soft-float
as described above.

## Standout findings

- **Non-numeric observer entropy depends on libm.** Numeric leaves inside
  containers retain `entropy_of_num` → `log2`; numeric bindings use their
  value signal. Bare metal still exposes that core dependency.
- **No net in minimal** — confirms the HTTP/DB surface is cleanly optional; the
  freestanding profile starts from `minimal`, not `full`.
- **Threading is the soft spot**, not by symbol count but by maturity — and it's
  precisely what a custom scheduler will exercise first.
- **The portfolio can feed its own substrate** — EigenRegex for regex; the same
  pattern (the consumer projects forging the language) applied at the metal.
