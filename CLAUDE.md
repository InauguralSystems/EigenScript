# CLAUDE.md — EigenScript working guide

EigenScript is a C-implemented language runtime: lexer → parser →
bytecode compiler → stack VM (computed-goto dispatch) with a
copy-and-patch x86-64 JIT, an observer system (entropy/dH tracking on
every assignment), and a reversibility layer (temporal interrogatives,
trace tape, deterministic replay).

**Design principles:** `docs/explanation/PRINCIPLES.md`. Every design decision is checked
against it; cite a principle by name in decision issues and reviews.

## When you hit a gap, file an issue — proactively, without being asked

Working here you WILL hit a missing feature, a rough edge, or a bug. The
standing rule for every agent and contributor: **surface the gap, don't work
around it silently.** Open a GitHub issue with a minimal repro and a
**"Done when" checklist** someone else could verify (`gh issue create`), or
fold the fix into your PR and reference it. If you cannot write the checklist,
the issue is several issues: file those instead, each with its own. A silent
workaround discards the one signal this project runs on — real use finding real
gaps. This is the forcing-function model (see Ecosystem) applied to your own
session: a gap you route upstream is a contribution; a gap you paper over is
lost data. Do this without being told, the way you'd run the tests without being
told.

## Before merging your own PR, clear ready contributor PRs first

External contributors work from **forks we cannot push to** — a fork branch is
theirs. If our merge makes their PR stale, the only remedies are asking them to
rebase (friction, delay) or the fetch-rebase-reland dance (see #657). Our OWN PRs
we rebase for free. So before merging one of ours: `gh pr list` and land any
**ready** contributor PR (green + reviewed, not authored by us) first, then rebase
ours onto the new main. Rebasing our own costs nothing; asking them does. (Only
*ready* PRs — never merge an unready contributor PR just to dodge a rebase.)
To put a PR in the merge queue (from a cloud session too), use the call in
[docs/internals/CI.md, "Landing a PR"](docs/internals/CI.md#landing-a-pr-adding-it-to-the-merge-queue); never bypass the queue.

## Build & test

```
make            # release -> build/release/eigenscript; gfx on, HTTP/NET/DB off
make test       # build + full suite (tests/run_all_tests.sh)
make test-changed  # only the sections your diff vs origin/main touches (#1347; CI runs the rest)
make asan       # ASan+UBSan -> build/asan/eigenscript; gfx on, HTTP/NET/DB off
make gfx        # compatibility alias for make (no build/gfx/ artifact)
make asan-gfx   # compatibility alias for make asan (no build/asan-gfx/ artifact)
make asan-http  # alias for make asan-server: ASan+UBSan *with* ext_http+net (CI gate; leaks still need RSS, see #731)
make tsan-http  # alias for make tsan-server: TSan *with* ext_http+net (CI gate: the sections listed once in the `tsan-http` job's step in ci.yml, #1139)
make http       # alias for make server (http+net) — run tests/test_http_server.sh
make zlib       # DEFLATE decompression (`inflate`) via system zlib (-lz)
make jit-smoke  # standalone emitter tests (jit_smoke.c stubs all helpers)
bash tools/jit_diff.sh  # JIT vs INTERPRETER differential over the corpus (CI job; a pair still unstable on a rerun is ledgered COULD_NOT_ADJUDICATE, never tape-replayed: #2122)
make freestanding-check  # 2-stage symbol gate for the EigenOS profile (docs/internals/FREESTANDING.md)
make freestanding-libc-diff  # mini-libc/libm vs glibc oracle (src/freestanding/)
make poison     # 0xAA uninit-read hunter build; run the suite with MALLOC_PERTURB_=170
bash tools/embed_stack_soak.sh  # embed REPL soak inside a 64 KiB stack rlimit (CI gate)
bash tools/consumer_acceptance.sh plan            # pinned consumers' CI commands or four explicit declarations; plan can print a full command
bash tools/consumer_acceptance.sh run src/eigenscript   # run them serially against a candidate; record -> reports/consumer_acceptance/
```

The Makefile's `SRC_V_*`, `FLAGS_*` and target prerequisites are the authority
for profile features and artifact locations. Graphics is compiled into the
hosted release and ASan profiles; SDL2 is loaded only when needed at runtime.
For the direct-output `build.sh` profiles and how they differ from Make,
see [Build from Source](README.md#build-from-source).

- The suite must pass **both** release and ASan with leaks on:
  `make asan && cd tests && ASAN_OPTIONS=detect_leaks=1 bash run_all_tests.sh`
  (CI enforces `detect_leaks=1`).
- Add a suite section as its own uniquely named `tests/sections/*.sh` file;
  never edit `tests/run_all_tests.sh` or an existing fragment merely to enrol
  it. Fragments are sourced in byte-sorted pathname order and are visible to
  the section-planning and mechanical gates.
- **Leak tally is the gate.** The env↔fn closure cycle is reclaimed by the
  cycle collector (docs/internals/CLOSURE_CYCLE_GC.md); section **[87]**
  (`test_closure_cycles.eigs`) is gated **strictly** leak-clean — a
  LeakSanitizer exit there is a collector regression. The runner's `rc_ok`
  tolerates LeakSanitizer exits elsewhere and tallies them ("NOTE: N test
  program(s)…"): **currently 0**. **A jump in the tally means a new
  leak.** Any other nonzero exit — crash, assert, UBSan — fails. Section
  [101] covers env↔closure cycles created on workers. Section [101b] strictly
  gates list/dict cycles dropped by workers and the main thread while MT is
  active. Native frames already running at spawn have a residual described
  in docs/internals/CLOSURE_CYCLE_GC.md. Channel/thread handles are reclaimed by
  `handle_table_drain`. Under MT
  the JIT counters / OSR / inline-cache writes / trace-line are gated off
  for TSan-cleanliness; ThreadSanitizer here needs `setarch -R` to disable
  ASLR.
- Variants build into per-variant `build/<variant>/` objdirs (#740) and
  coexist; `src/eigenscript` is a hard link to the last `make` target
  (hard, not symbolic — `/proc/self/exe`-relative stdlib resolution must
  keep seeing `src/`), so switching variants is an instant relink (`make`
  after `make asan` costs ~0.2s, not a rebuild). A suite holds the per-tree
  build lock for its whole run, so a concurrent `make` variant waits rather
  than re-pointing the alias; the stop gate's non-blocking lock attempt instead
  skips with its existing busy message. On systems without `flock` or
  `setsid` (notably stock macOS), builds remain unlocked as before.
- Benchmarks: `tests/bench_perf.eigs` (micro), `tests/bench_dmg_shape.eigs`
  (dispatch-table interpreter shape, the DMG/cpu_instrs stand-in),
  `tests/bench_idxset.eigs` (fn-local buffer/list write loop — one JIT thunk,
  zero bailouts).

## Hard-won rules (violations have bitten before)

Two sets load on demand instead of every session — same rules, scoped to
where they bite:

- **Editing `src/*.c`/`*.h`?** → `.claude/rules/c-runtime-memory.md`
  (refcount/adopting variants, chunk + Env ownership and the cycle
  collector's lockstep requirement, trace gating, the C-stack rule, the
  ext_http/ext_gfx compile-check split).
- **Editing `tests/`?** → `.claude/rules/test-suite.md` (`rc_ok` exit-code
  gating and `check_eigs_suite`, `test_temporal.eigs`'s line-number
  sensitivity, the SPEC/COMPARISON byte-for-byte rule, the benchmarks).

Always-on:

- **Brackets after `of` are an argument list; parentheses are one
  argument** (#405, closed #153): a bare literal list is an arg list at
  EVERY count — `f of []` zero args, `f of [x]` one arg (the element,
  not the list), `f of [a, b]` two. To pass a literal list whole,
  parenthesise (#355): `f of ([x])`. Lint W017 flags the 1-element bare
  form. **Arity-1 carve-out (#733)**:
  that rule describes the call site, not the binding — a 1-parameter
  callee re-collects a 2+-element arg list WHOLE (`one of [5, 6]` binds
  `a = [5, 6]`, not `a = 5`; this is what keeps `len of [1, 2]`
  working). Over-arity on 2+-param callees raises at runtime
  (`call passes 3 arguments but the callee takes 2`) — W022
  flags it for same-file callees. (More `.eigs`-writing gotchas:
  the `write-eigenscript` skill.)
- **A `src/` or `lib/` change adds a changelog fragment and never edits
  `CHANGELOG.md`** (#1268): `changes/<category>/<issue>-<slug>.md` holds the
  entry text (category `internal` when it needs none; `changes/README.md`).
  Every PR used to insert at the top of `[Unreleased]`, so concurrent PRs
  conflicted there. `tools/changelog_fragments.sh check` (a `make precheck`
  row) fails a change with no fragment and a direct `CHANGELOG.md` edit.
- **A semantics change must update `docs/reference/SPEC.md`, `docs/guide/COMPARISON.md`,
  `README.md` and `docs/llms.txt` in the same PR** — the last two are the
  front doors (a human's and an agent's), and they used to drift silently
  because nothing executed them. The mechanism is mechanical, not a promise:
  `tests/test_doc_examples.py` EXECUTES every `eigenscript` fence in all four
  (suite [89]/[90]) — opt-OUT, so an untagged fence with no `output` block is
  RED — and `tools/docs_claims_check.sh` (suite [99za]) checks repo paths,
  CLI flags, `make` targets and stdlib calls against the tree. **Do not write
  derived counts into front-door docs** (`docs_claims_check.sh` refuses an
  inventory count there); point readers to `eigenscript --api`,
  CHANGELOG.md or the relevant source instead. Historical measurements in
  CLAUDE.md's DMG incident, CHANGELOG.md and ROADMAP.md's Completed section
  describe their own past events rather than the current tree.

## Task-specific procedures (skills — invoked on demand, not always loaded)

Only `write-eigenscript` and `release` ship in this repository
(`.claude/skills/`). `eigenscript-jit`, `eigenscript-extend-vm` and
`aot-differential` are not in this repo or in `ouroboros`; a fresh clone does
not have them. Without them, read the source and docs/internals/ARCHITECTURE.md directly.

- **Touching the JIT** (`src/jit.c`/`jit.h`, OSR/thunks, JIT inline fast
  paths)? → the **`eigenscript-jit`** skill (emitter invariants, `last_imm`
  peephole, advance sentinels, the inline-vs-measure trap, platform split).
- **Adding an opcode / AST node / CallFrame field / JIT helper / nondet
  builtin**? → the **`eigenscript-extend-vm`** skill (the "update all N
  sites" checklists — silent capture/replay/ABI bugs).
- **Changing the AOT compiler** (separate `ouroboros` repo)? → the
  **`aot-differential`** skill (VM as byte-exact oracle).
- **Writing `.eigs` code**? → the **`write-eigenscript`** skill, and
  **`docs/llms.txt`** — the whole language in one file (call
  syntax, scope, observer, validation ladder); an agent primed with it
  has written correct programs from it alone (#734). Resolve "does
  function X exist" with `eigenscript --api` (or `--api --json`) — the
  full builtin/extension/lib surface index in one call.
- **Cutting a release** (tag/dispatch path, the changelog cut, the tap)? →
  the **`release`** skill.

## Current state & where the detail lives

- **Release history:** see **CHANGELOG.md** and `git tag` for published
  versions; work on `main` is the fragments in `changes/` (plus older entries
  still under `[Unreleased]`, which the next cut carries over unchanged). Roadmap: **ROADMAP.md**.
- **Design phase:** the VM tier is the deliberate correctness-first phase —
  its malleability keeps semantics cheap to change; the native path is the
  **AOT compiler in the sibling `ouroboros` repo** (the VM is its byte-exact
  oracle), not the JIT. Don't grind the JIT toward native perf; route
  perf-critical code through AOT.
- Embedding / multi-state (multiple `EigsState` per process): docs/reference/EMBEDDING.md.
  Observer predicates lattice: docs/reference/PREDICATES.md.

## Ecosystem (sibling repos under `InauguralSystems/`)

This runtime is the center of a portfolio; each consumer project stresses a
different axis and surfaces gaps as upstream PRs (the "forcing-function"
model — don't work around a gap, surface it).

- **ouroboros** — the **self-hosting compiler** (EigenScript→bytecode→C VM,
  written in EigenScript) **and the AOT native compiler** (`aot/`,
  transpile-to-C; the VM is its byte-exact oracle). This — not the JIT — is
  the native-perf path. Changing it → the **`aot-differential`** skill.
- **Consumer / forcing-function projects** (validate the language, drive
  primitives):
  - **Tidepool** — Spore-inspired cell-stage evolution game (AI/physics/gameplay)
  - **dynamics** — observer-rich dynamical-systems lab
  - **liferaft** — deterministic simulation tester (DST) for Raft (durable
    determinism); **tidelog** — serialization format + crash-recoverable store
  - **DMG** — Game Boy emulator; its `cpu_instrs` shape is the perf stand-in
  - **EigenMiniSat** (SAT solver + benchmark), **EigenRegex** (Pike-VM regex),
    **EigenGauntlet** (stress-app suite for constrained hardware)
- **Infra**: **eigen-site** (private; inauguralsystems.com landing + the self-owned HTTP
  attack target), **homebrew-eigenscript** (tap), **eigs-package-template**,
  **awesome-eigenscript** (curated index — a list, not a registry).

## This design is pre-v1 and mostly written by older models — question it

**90% or more of this code was designed by Claude sessions running models
many generations old.** Newer models keep arriving that are substantially
stronger, the project is **pre-v1**, and there are no external consumers to
break. So a decision you find in the tree carries **no authority from
seniority** — it is a hypothesis an earlier session committed, and it is
fair game.

The tell is writing, or thinking, *"X must be true because the design does
Y."* Stop there and ask whether Y is a **law** — language semantics, a
physical constant, an external contract — or a **decision**. If it is a
decision, price the alternative before designing around it.

Bought 2026-08-28 (ouroboros#127 / DMG). The AOT then compiled the main file
to C but emitted `load_file` as a runtime call, so loaded modules were parsed
and interpreted by the linked VM (since fixed, ouroboros#129 — the reasoning
is the lesson, not the state). A real bug lived in that seam and was found,
minimised, fixed and verified. It was also reported as "unlocking the AOT
multiplier for DMG" — until the design itself was questioned. Measured:
DMG is 3,288 lines, of which 818 are compiled and 2,470 interpreted,
including the 837-line, 128-function opcode dispatch. Every emulated
instruction dispatched into interpreted code, so the fix made DMG *run*
and could not make it meaningfully *faster*.

An entire investigation cycle had treated "loaded modules are interpreted"
as terrain, including rejecting the alternative as unbuildable. The
capability to do it the other way already existed elsewhere in the same
tree (`obs_gate_resolve_static_loads`, used by the #915 observer gate).
**When a design looks forced, check whether the alternative is already
implemented somewhere else for another purpose.**
