# Architecture

EigenScript is a bytecode-compiled language with a stack-based virtual machine,
written in C. The hosted release loads SDL2 on demand. Server profiles
add HTTP and TCP, with PostgreSQL available in server-db.

The runtime is **multi-state**: a single process can host multiple
interpreter instances concurrently. `EigsState` carries per-interpreter
config (global env, JIT cache, module cache, observer thresholds, handle
table); `EigsThread` carries per-OS-thread execution state (error state, VM, freelists, recursion-depth guards). Hot fields are reached via
`eigs_current->field` bridge macros so the common single-state path costs
exactly one TLS load. The public embedding API (`src/eigs_embed.h`) wraps
state/thread lifecycle, eval, error retrieval, globals access, value
handles, and FFI registration behind opaque types for C/C++ host
applications.

## Source Layout

## Pipeline

```
Source code (.eigs)
    │
    ▼
  Lexer          tokenize() → token array
    │
    ▼
  Parser         parse() → AST (`ASTType` in `src/eigenscript.h`)
    │
    ▼
  Compiler       compile_ast() → EigsChunk (bytecode + constant pool)
    │
    ▼
  VM             vm_execute() → computed-goto dispatch loop → values
    │            │
    │            ▼
    │          JIT (x86-64)   hot chunks/loops → native thunks
    ▼
  Observer       track numeric values / non-numeric entropy per binding
```

### Lexer

The lexer (`tokenize()` in `lexer.c`) converts source text into a flat
array of tokens. EigenScript uses indentation-significant syntax — the lexer
tracks indent depth and emits INDENT/DEDENT tokens.

### Parser

The recursive-descent parser (`parse()`) builds an AST whose node kinds are
defined by `ASTType` in `src/eigenscript.h`.
Each node has a type (assignment, if, for, while, define, return, etc.) and
child expressions. Expressions use a Pratt-style precedence parser.

### Compiler

The compiler (`compile_ast()` in `compiler.c`) walks the AST and emits a
flat bytecode array into an `EigsChunk`. The opcode set is defined by
`EIGS_OPCODES` in `src/vm.h`. Its rows generate `OpCode`, the
disassembly names and the observer and operand metadata. Each chunk has:

- **Bytecode array** — one opcode byte followed by zero to three little-endian 16-bit operands or one 32-bit line number
- **Constant pool** — deduplicated numbers and strings
- **Line number table** — for error messages
- **Nested function chunks** — compiled function bodies

The compiler tracks stack depth at compile time to validate that each
statement and branch path maintains correct stack balance. Function
parameters are assigned local slot indices for fast access via
`OP_GET_LOCAL`/`OP_SET_LOCAL` (direct env array index, no hash lookup).

### VM

The bytecode VM (`vm_execute()` / `vm_run()` in `vm.c`) uses a single
dispatch loop with GCC computed-goto (`&&label` / `goto *table[op]`)
for the hot path. Every supported compiler defines `__GNUC__`, so there
is no switch-dispatch fallback.

Key design decisions:

- **Non-recursive function calls.** `OP_CALL` pushes a new `CallFrame`
  and continues the dispatch loop. `OP_RETURN` pops the frame and
  resumes the caller. No C stack recursion — function call depth is
  limited only by `VM_FRAMES_MAX` (4096), not the C stack.

- **Env-based variable storage.** Variables are stored in `Env` hash
  tables (the same structure used pre-VM). Function parameters use
  `OP_GET_LOCAL`/`OP_SET_LOCAL` for direct slot access, bypassing
  hash lookup. Non-param variables use `OP_GET_NAME`/`OP_SET_NAME`
  with full scope-chain walk.

- **Re-entrant execution.** `vm_execute` can be called recursively
  from builtins (`load_file`, `eval`, `import`, `dispatch`). Each
  re-entrant call tracks its `base_frame` and returns to C when
  unwinding past it.

- **`fn_env` separation.** Each `CallFrame` has both `env` (current
  env, which changes during `OP_LOOP_ENV_FRESH` for-loop scoping)
  and `fn_env` (the function's original env, used by
  `OP_GET_LOCAL`/`OP_SET_LOCAL` to avoid slot collision with
  loop variables).

### JIT (x86-64)

A template JIT (`jit.c`) compiles hot bytecode into native thunks that
operate directly on the VM's thread-local state. It is an x86-64-only
tier — every other platform runs the computed-goto interpreter
unchanged, and `EIGS_JIT_OFF=1` disables it for bisection.

Generated code calls the runtime helpers in `src/vm_jit.c`. That unit
also supplies the emitter's VM layout through `eigs_jit_get_layout`.
The helpers share stack, slot and frame operations with interpreter
dispatch through `src/vm_internal.h`. A JIT return defers releasing its
chunk until execution leaves the generated thunk.

- **Gating.** Function chunks compile on entry once `exec_count` or
  `back_edge_count` crosses a threshold. Loops inside chunks that are
  never re-entered (one-shot module code) compile via on-stack
  replacement: the `OP_JUMP_BACK` handler hands execution to a thunk
  whose entry is the loop header. Each chunk has `jit_osr[4]` — one
  OSR slot per hot loop header, so a setup loop cannot pin the slot a
  hotter main loop needs.
- **Templates with helper fallback.** The emitter inlines fast paths
  (arithmetic and comparisons including tracked-num operands, EnvIC
  name get/set, dict-field get/set through a 2-way set-associative
  inline cache, buffer index writes) and guards each with checks that
  jump to an out-of-line C helper replicating the interpreter case
  verbatim. Anything unsupported ends the compiled prefix; the thunk
  writes a byte-advance back to the chunk so the interpreter resumes
  exactly where native execution stopped.
- **Native calls.** A compiled `VAL_FN` callee is invoked directly
  from the caller's thunk (`jit_helper_call` pushes the frame and runs
  the callee's thunk); a callee that bails mid-body hands the whole
  frame stack back to the interpreter via a `-2` advance sentinel with
  every frame's ip left consistent.
- **Diagnostics.** `EIGS_JIT_STOPS=1` (compile-stop histogram),
  `EIGS_JIT_STATS=1`, `EIGS_JIT_HOT=1`, `EIGS_JIT_DEBUG=1`
  (+`EIGS_JIT_DUMP_NATIVE=1` for hex dumps). History and design
  records live in CHANGELOG.md (Stages 4–5h) and
  `docs/internals/JIT_STAGE5_INLINE_IC.md`.
  Each `EIGS_JIT_HOT` row aggregates all OSR slots: `oslots`, `ocomp`, and
  `ofull` are respectively the attempted, compiled, and code-cache-rejected
  slot counts. `oshort` lists saturating counts in slot order (comma-separated,
  `-` for no slots). Each exit before the triggering JUMP_BACK, including a
  deep bailout, increments its slot. Returning or handing back at the jump
  completes the body. `obail` is the representative slot's common short-exit
  bytecode offset, or -1 for no short exits, mixed sites or deep bailouts.
  The legacy `osr`/`oadv`/`oent` fields describe the compiled
  slot with the widest native coverage (or one attempted slot when none
  compiled), preserving the native-byte estimate. Thus `cache_full_rejects`
  reconciles with entry rows whose `jit` state is `full` plus the sum of
  `ofull`; retained freed-chunk rows use the same snapshot semantics. The
  freed-chunk retention is bounded by `JIT_HOT_ROWS_MAX` in `src/jit.c`, and
  the dump reports dropped rows. Its `Hot chunks (top N of M)` header states
  how many hottest rows are printed; all-chunk totals use the complete
  retained population.

### Checked integer recurrences

Set `EIGS_RECURRENCE=1` to opt in for the entry script. The default is off.
With `EIGS_RECURRENCE_STATS=1` also set, the CLI writes one summary to stderr.
`plans` counts eligible definitions, `calls` counts completed substitutions
and `steps` counts the updates in those successful calls. A plan can have
zero calls. Neither flag changes the language syntax or the embedding API.

The compiler checks the entire definition after allocating local slots
(`src/recurrence.h`). It recognizes a single argument, two to four consecutive
literal seeds starting at zero, and an ordered sum of calls at lags 1 through
the seed count. Each term can have an integer weight. The sum can begin with
a literal bias plus a literal slope times the argument. Each literal must
be in the range −INT_MAX through INT_MAX. Accepted forms
include a `match` with a final wildcard, an `if`/`elif` chain with an
`else`, and identity seeds returned by an initial upper-bound test.
The checker accepts fresh locals used once in order and a single local
result initialized to zero. Extra branches, effects, defaults, unresolved
locals and reordered terms leave the original code in place.

Both the VM and native call helper use `vm_try_recurrence`. The recursive
name must still resolve to the same closure. The argument must be a
nonnegative immediate integer within the frame bound. Task handles and
other boxed values take the original call path. Observation,
tracing, replay, sandboxing, heap caps, task scheduling and multithreading
prevent substitution. The guard also checks the depth of the original
longest path and a conservative operand-stack bound. Checked arithmetic
preserves the order of the sum. On a miss, including overflow, the original
call runs with its stack intact so the source determines the diagnostic.

For order k and input n, a successful call performs max(0, n − k + 1)
updates using at most four 64-bit values. A fresh window per call avoids
keeping argument histories or cached results. The compiler retains only
integer coefficients, seeds and counters in the function chunk. No prefix
of runtime answers can authorize a substitution. The differential cases
in `tests/test_recurrence.py` include a function that changes rule at 13.

### Observer

The observer is keyed to a binding's environment slot. Numeric assignments
record the exact current value, raw and relative step rings, an exact flag
per step, and D2's running `best`/`since`. Numeric bindings do not compute
or store entropy. Non-numeric bindings retain entropy/dH plus bounded
comparison snapshots for converged/stable.

The numeric tests are v0.47.0's relative-step bands for converged (0.1%)
and stable (1%), kept by the Round 3 reveal (#2407), D2's Keras running
lower best with relative significant improvement and ten-step patience, and
the incumbent raw/relative tests for oscillating, diverging and equilibrium.
An all-exact int64 window uses zero raw noise floor. At a current NaN all
six are false and report is `undefined`; infinity follows the signed-window
rule in [PREDICATES.md](../reference/PREDICATES.md).

Numeric `where`/`why`/`how` return value, last displacement, and relative-step
settledness, with null why/how before a step. `observe`, `trajectory`,
`classify`, and temporal snapshots preserve that value state and D2 history.
The observer gate can skip work when the whole program has no reader.
With it open, assignments sample eagerly; `unobserved:` keeps numeric
records complete while eliding non-numeric entropy/comparison work. It does
not repoint the thread-local last-observed alias (`g_last_observer`).

The bare observer-loop stall check exits after 100 quiet iterations, using
`abs(r) < dh_zero` for numeric bindings and dH for the entropy route,
setting `__loop_exit__` and `__loop_iterations__`. Named-predicate loops
require their own cap.

Each `loop while` carries its own iteration count in a private counter slot
on the frame's operand stack (#1906): `OP_LOOP_ENTER_NAMED` pushes it and
publishes zero, `OP_LOOP_STALL_NAMED`/`OP_LOOP_CAP_NAMED` increment it per
iteration, and `OP_LOOP_EXIT_NAMED` publishes its final value to
`__loop_iterations__` and pops it.  Because the counter is stack-resident and
per-loop, a nested loop no longer clobbers its enclosing loop's count:
`__loop_iterations__` is the per-loop published count for normal, stalled,
and limited exits, and after a nested loop completes it describes that
innermost loop.  These four `*_NAMED` opcodes take a frame-relative slot
operand and are **compiler-only** — `chunk_verify` refuses them in assembled
(`sandbox_run` / `vm_run_bytecode`) bytecode (#1977), which uses the legacy
no-slot `OP_LOOP_ENTER`/`OP_LOOP_STALL_CHECK`/`OP_LOOP_CAP_CHECK` instead.
A separate sandbox counter remains cumulative across compiler-emitted loops in
one call frame.  As before #1906, calls scope that compiler-loop counter per
frame, while the back-edge counter is cumulative across the entire
`sandbox_run`; either counter can exhaust the same budget.

## Memory

EigenScript uses reference counting plus numeric and environment freelists.

**Reference counting.** Every heap-allocated `Value` has an atomic refcount
(`__ATOMIC_RELAXED` increment, `__ATOMIC_ACQ_REL` decrement). When the
refcount reaches zero, `free_value` tears down the value and its children.

**Numeric freelist.** Freed `VAL_FLOAT` values are placed in a per-thread
freelist (up to 4096 entries) and reused by `make_float`, avoiding
malloc/free churn in arithmetic-heavy loops. `VAL_INT` boxes are freed
directly; immediate floats and SMIs need no heap reference count.

**Environment freelist.** Freed `Env` structs are cached per-thread (up to
1024 entries) and reused by `env_new`, avoiding allocation in tight
function-call loops.

**Environment lifetime.** Every `Env` carries an honest reference count
(`env_refcount`, atomic once spawn() goes multithreaded). The owners are:
the creating frame or C caller, each closure capturing the env
(`make_fn`), each child env (the `parent` link is an owned reference),
and a chunk's parked recycled call env (`env_cache`). `env_decref`
destroys at zero — there is no special-cased teardown path.

**Cycle collector.** An env that binds a closure capturing it forms an
`env<->fn` reference cycle that plain counts cannot reclaim. Captured
envs register in a per-state list (lock-guarded via `state->gc_lock`);
when the registry crosses an
adaptive threshold (and once at exit), `gc_collect_cycles` walks the
subgraph reachable from registered envs over owned edges (env slots,
`parent`, `fn->closure`, list/dict elements, `fn->chunk->env_cache`),
counts in-subgraph references per node, and treats any node whose
refcount exceeds that count as externally rooted. Unmarked remainder is
cyclic garbage: pinned, edge-cleared, then released through the normal
destructors. Conservative by construction — any accounting mismatch
aborts the collection (leaking instead of freeing). While `spawn()` is
multithreaded, mid-run collection is deferred (not disabled): registration
continues under the lock, and worker-created env<->closure cycles are
reclaimed once the last worker is joined — mid-run when the joiner is the
only attached thread (#1147), else by the exit sweep (#297). See
`docs/internals/CLOSURE_CYCLE_GC.md`.

## Extensions

Compile-time flags such as `EIGENSCRIPT_EXT_HTTP` and `EIGENSCRIPT_EXT_GFX`
select which bindings the runtime registers. A reference to an omitted
extension reports the required profile unless a local binding shadows it.

The hosted release (`make build`) compiles graphics in while keeping SDL
lazy-loaded. `make server` adds HTTP and raw TCP; `make server-db` adds
PostgreSQL, and `make zlib` separately adds the libz-backed codecs.

## Standard Library

The modules in `lib/` are pure EigenScript — no C code. They are loaded at
runtime via `load_file of "lib/module.eigs"`. Both loaders use absolute paths
as-is; relative paths search the containing file's directory, the `eigs_modules`
walk, the nearest `eigs.json` project root, then the executable-relative and
HOME stdlib roots. Nested loads and deferred functions retain their own file's
directory. There is no process cwd or one-parent fallback; only the REPL
(including piped input) and embedding without a file path use their working
directory as the base. See [the ordered chain](../reference/SPEC.md#modules).

The meta-circular interpreter (`tests/eigen.eigs`) implements tokenization,
parsing, and evaluation of EigenScript source code in EigenScript itself.
