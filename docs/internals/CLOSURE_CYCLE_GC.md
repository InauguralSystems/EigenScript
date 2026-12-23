# Closure-cycle reclamation

Status: **implemented.** The env↔fn cycle is reclaimed by a cycle
collector built on honest `Env` refcounts. This note records the
original investigation (kept below — it explains *why* the design looks
the way it does), the as-built design, and the invariants maintainers
must preserve.

## The leak (historical)

A closure captures its entire defining `Env`; that env, in turn, holds a
reference to the closure (the `define`/lambda binding lives *in* the env
the closure captures). The two kept each other's refcount above zero, so
neither was ever reclaimed:

```
define outer as:
    x is 5
    define inner as:   # inner captures outer's env E (uses x)
        return x
    return inner       # E binds `inner`; `inner`.closure == E  → cycle
f is outer of null
```

It **accumulated** — measured before the collector under
`ASAN_OPTIONS=detect_leaks=1`:

| program | leaked allocations (before) | now |
|---|---|---|
| 1 escaping closure | ~12 | 0 |
| 500 closures kept in a list | 5,553 | 0 |
| 500 closures created & discarded in a loop | 6,004 | 0 (collected mid-run) |

Beyond the leak itself, the unbounded growth cost time: a 100k-iteration
closure-churn loop ran ~40% faster after the collector (0.075s vs 0.12s)
with peak RSS dropping from ~124 MB to ~4 MB.

## Why the cheap fixes were wrong (still true)

The cycle is two owning edges: `E → fn` (the binding) and `fn → E` (the
closure's `env_refcount`). Breaking *either* edge unconditionally is
unsafe:

- **Weak self-binding** (make `E`'s binding to its own capturing fn
  non-owning): UAF in the **non-escaping** case. When the binding is the
  *only* reference to the fn (e.g. internal mutual recursion that never
  escapes), weakening it frees the fn while it is still bound and
  callable — the next recursive lookup dereferences freed memory.
- **Weaken the `fn → E` edge** (a self-bound fn doesn't hold
  `env_refcount`): UAF in the **escaping** case. A returned closure
  outlives its frame; with the edge weakened, `E` is freed while the
  live, returned fn still points into it.

Both directions are individually load-bearing, so the fix had to be a
real collector, not an edge-weakening patch.

## The as-built design

Two stages, exactly as the original investigation recommended.

### Stage 1 — honest `Env` refcounts

`env_refcount` is a true owner count. The owners:

1. **Creator** — the call frame (`owns_env`) or the C caller
   (`thread_entry`, `call_eigs_fn`, the `dispatch` builtin, ext_http
   handlers, `OP_IMPORT`'s module env). `env_new` returns with
   refcount 1; the creator's release is `env_decref`.
2. **Closures** — `make_fn` increfs; `free_value(VAL_FN)` decrefs.
3. **Child envs** — `Env::parent` is an owned edge: `env_new` increfs
   the parent, the destructor decrefs it. Loop envs
   (`OP_LOOP_ENV_FRESH`/`END`) move the frame's ref explicitly: FRESH
   transfers the frame's ref into the child's parent edge (and flips
   `owns_env` to 1 for borrowed base-frame envs); END re-takes a frame
   ref on the parent before releasing the child.
4. **Parked recycled call envs** — `chunk->env_cache` holds the single
   ref (transferred from the returning frame; `vm_park_call_env`
   requires `env_refcount == 1` exactly). The parked env keeps its owned
   parent ref, so the take-side `parent == closure` compare can never
   see a recycled pointer.

`env_free`'s conditional, captured-gated semantics are gone; every
release site is a plain `env_decref`. `env_destroy_final` remains only
as a force-destroy escape hatch (no current callers in main).

### Stage 2 — the collector (`gc_collect_cycles`, eigenscript.c)

- **Registry.** `OP_CLOSURE` calls `env_mark_captured`, which links the
  env into a per-state intrusive list (`gc_next`/`gc_prev`/
  `in_gc_list` on `Env`), lock-guarded by `state->gc_lock` while
  multithreaded. `g_global_env` is never registered. The env
  destructor and `env_destroy_final` unlink.
- **Trigger.** Registration checks the captured-env threshold without adding
  work to dispatch/call hot paths. After a collection it re-arms at
  `max(64, live captured envs + max(live captured envs, walked universe / 16))`
  (#1096). A large reachable heap therefore requires more captures before
  another full walk. Exit also flushes candidates and runs the global snapshot
  collection (below).
- **Universe.** Everything reachable from registered envs over **owned
  edges only**: env value slots, `env->parent`, `fn->closure`,
  `fn->chunk` (the OP_CLOSURE ref), `chunk->functions[]`,
  `chunk->env_cache`, list items, dict values, and a module namespace's
  backref to its module env (#1057 — `import M`'s dict is a live view of
  M's `Env` and holds an owning ref on it; the pointer lives in a side
  table keyed by the dict, so the `Value` does not grow). Three node kinds: values
  (LIST/DICT/FN — everything else is a leaf), envs, chunks. Chunks are
  on real cycles: `fn → chunk → env_cache → parent → E → fn` is exactly
  the shape a recycled call env creates. `g_global_env` is a stop node —
  it is permanently rooted by its creator ref, and traversing into it
  would drag the entire heap into every collection.
- **Roots without root enumeration.** For each node, count the
  references arriving from inside the universe. Any node whose refcount
  exceeds that count has an external holder — a VM stack slot, a frame's
  env ref, a C caller's ref, the trace tape, a route table — *every one
  of which is itself a counted ref*, so no VM-state walking is needed
  and a "missed root" is impossible by construction. If accounting ever
  finds more internal references than refcount (an uncounted edge got
  traversed — a bug), the whole collection aborts: the failure mode is a
  leak, never a free.
- **Sweep.** Mark from roots; unmarked nodes are cyclic garbage. Pin
  them (+1 each), clear their outgoing edges with ordinary decrefs, then
  unpin — each node frees through its normal destructor
  (`free_value`/`env_decref`/`chunk_decref`), so observer-alias
  clearing (`g_last_observer`) and freelist recycling behave as usual.
- **Local value cycles (#307).** A self-/mutually-referential list or
  dict built inside a function and dropped touches neither the captured-env
  registry nor the global snapshot, so before #307 it leaked for the life of
  the process. A Bacon-Rajan "possible root" hook closes this. In single-threaded mode, when
  `val_decref`/`slot_decref` drops a LIST/DICT ref *without* reaching zero
  (the object might now be the root of a garbage cycle), `gc_note_possible_root`
  parks it — with one pinning ref and a `gc_buffered` flag (dedup) — on the
  per-state value-candidate buffer (`gc_roots`). `gc_collect_cycles` feeds
  that buffer in as pinned seeds alongside the env registry, so the same
  mark-sweep + edge-accounting decides garbage (root iff
  `rc > internal + pinned`); afterward it clears the flags and drops the pins
  (the final pin drop frees the now-edge-cleared garbage; live candidates keep
  their other refs). The buffer drains on the env-registry threshold trigger,
  on its own adaptive admission threshold, and at exit. After a successful
  collection that threshold is `min(100000000, max(1024, surviving traversal work))`
  (#1096, #1442). Work is one unit per marked node plus one per owned child
  slot its walker tests, including leaf slots and duplicate references;
  the counts come from `GC_EDGE_TABLE`, without an additional edge walk.
  A dense surviving graph therefore buys a longer interval before the next
  scan than a sparse graph with the same node count. Garbage contributes no
  work to the successful re-arm, so garbage-heavy collections return to the
  floor. This amortises the surviving graph's scan; the cap bounds that
  admission budget. An accounting-aborted
  collection uses the entire discovery work because it has no trustworthy
  survivor classification. Registration stops while GC is disabled or a
  collection is in progress. During multithreaded execution the reference
  transfer described below replaces this post-decrement hook.
- **Pin-only retirement (#1623).** Each outer admission
  first publishes its new pin, then inspects at most one older candidate.
  If that candidate's refcount is exactly one, the buffer pin is its only
  counted reference: remove its entry and flag, then drop the pin through
  ordinary refcount destruction. Other candidates stay available to the
  full cycle collector. The cursor advances and swap-removal completes
  before destruction; no address into the candidate array survives across
  child decrefs, which may append candidates and reallocate that array.
  A separate cull-active flag defers nested culls and admission-triggered
  full scans, but **does not suppress child registration**. A dying parent
  may orphan a child cycle that needs its own candidate pin. Using `in_gc`
  for this partial retirement would lose that registration. Current
  destructors do not evaluate callbacks or enter collection except through
  candidate admission; adding such a path requires complete request deferral.

  A saturating per-state admission counter, not compacted buffer length,
  drives the unchanged full-scan threshold. Every new admission counts,
  including nested/deferred-MT admissions; dedup no-ops do not. Retirement
  never erases this progress, so continuing admitted churn still services
  retained cycles. Both full-drain modes reset the counter and cursor even
  when no seeds remain; MT/in-collection early returns leave them intact.
  Each thread keeps its own count while workers are active and contributes
  that count to the state when it flushes its buffer.

  One inspection and constant-size array edits do **not** bound destruction
  time or pending heap: a pin release may destroy a large ownership subtree
  (`free_value` bounds the C stack for nested containers), and a candidate
  can become pin-only after its cursor visit. Without new admissions,
  existing explicit/lifecycle/exit collection remains the reclamation
  endpoint. No per-Value index or new owning edge is added; the full
  collector's edge accounting is unchanged.
- **Exit.** `gc_collect_at_exit(global)` (main.c, both REPL and script
  paths): flush the value-candidate buffer first (`gc_collect_cycles`), then
  snapshot the global scope's container values with one pinning ref apiece,
  `env_clear(global)`, collect with the pins accounted
  (root iff `rc > internal + pinned`), release the pins, then
  `env_decref(global)` drops the creator ref. The snapshot is what
  reclaims pure value→value cycles bound at global scope (a list
  appended to itself) that are unreachable from the captured-env
  registry.
- **Threads.** While `g_vm_multithreaded` is set, mid-run collection is
  deferred but env registration continues under `state->gc_lock` (the
  candidate registry is per-state). For list/dict candidates each thread
  has a private buffer (#1862). With a sole reference `gc_decref_mt`
  frees the value. Otherwise an atomic exchange on `gc_buffered` elects
  one owner to transfer its reference directly into its buffer. Other
  owners decrement normally. This keeps a reference alive throughout the
  handoff and avoids a registry lock on every drop. Each outer admission
  inspects one older entry for retirement, using an atomic refcount read.
  At a sandbox boundary, the caller checks its private buffer for sole
  pins so discarded results can release their private interned keys (#964).
  This check does not traverse shared graphs.
  Each attachment flushes its pins into the state's buffer under `gc_lock`
  at detach, when the flag clears or at the exit drain. The next
  single-threaded collection or exit sweep can then reclaim unreachable
  cycles dropped on any thread. Section [101b] checks worker and main
  thread drops and two readers of a shared list.
  The flag clears when the last live worker is joined by the state's only
  attached thread (#1147, `spawn_mt_maybe_clear` in builtins.c), so
  collection resumes mid-run, not only at exit; an unjoined worker keeps it
  deferred until the exit drain. Section [101a]
  (`test_spawn_gc_resume.sh`) gates the mid-run resume by peak RSS.
  Cross-thread refcounts stay correct (atomic).

### Multithreaded and handle-table leaks

The runner's tolerated-leak tally (`rc_ok`, "NOTE: N test program(s)…") is
0. Every program that used to sit in it was a spawn/channel program, and
three mechanisms closed them:

1. **Handle-table resources.** Channel structs and ThreadHandles live in the
   process handle table keyed by id, not on a GC'd Value, so no refcount
   ever reaches them. `handle_table_drain` reclaims them deterministically
   once the program finishes (and clears `multithreaded`).
2. **Worker return value.** `thread_entry` no longer increfs the worker's
   return value a second time.
3. **Threaded cycle-GC.** The candidate registry is per-state under
   `gc_lock` (see "Threads" above), so env↔closure cycles created on any
   thread stay candidates and are reclaimed once the last worker is joined
   (mid-run, #1147) or by the exit sweep. Section [101] (`test_spawn_gc`, worker-created cycles) is
   leak-gated, and `test_concurrent` is clean.

Parallel shared-chunk execution is TSan-clean (#297): the multithreaded flag
is written once on the 0→1 transition, the JIT counters / OSR /
inline-cache writes / trace-line are gated off under MT, and name hashes are
precomputed at compile time. ThreadSanitizer here needs `setarch -R` to
disable ASLR.

Keep GUI virtual-memory limits scoped to GUI executions. Headless sanitizer
runs need address space for shadow memory; `tests/handles_full.eigs` also
retains 255 worker stack mappings until join. A 1,500,000 KiB address-space
limit makes that witness refuse spawns before the handle table fills, and
can create an observer differential even on the baseline runtime. Compare
the baseline under the same limits before attributing such a row to the GC.

### Cost of a weak read without a root witness

The operand stack, observer history, a C callback and a parked call
environment reachable only through a chunk can each hold the last
strong reference. If no searchable root reaches the target, a failed
search does **not** prove death. The read pays for these steps.

* Following an old witness takes at most its stored length in edge
  lookups. On a search attempt, add the root slots and the graph
  scanned by breadth-first search. After a miss the runtime skips
  1, 2, 4, …, up to 4,096 subsequent searches for that identity.
  Every skipped search still goes through the baseline check.
* With a clean baseline, no drops or a valid single-candidate count
  cost O(1). Otherwise the baseline walks the forward closure of
  the pending drops and pinned candidates. It does a bounded number
  of passes over each node and its slots, including duplicate edges
  and slots that contain scalars.
* If that proof fails or the baseline is dirty, add at most one
  full collection, seeded by the captured environments and candidate
  buffer. This can revisit the same graph. Releasing pins and
  destroying unreachable objects can add work of their own.

For a single read let N count distinct nodes across these walks and S
count root, seed and outgoing slots inspected. With constant-time
edge access and expected constant-time pointer-table probes, the
graph work is O(1 + witness length + N + S), with O(N + 1) temporary
graph storage. Linear probing can inspect O(N + 1) entries per lookup
under collisions, so a conservative graph-work bound replaces N + S
with (N + S)(N + 1). Charge any nonconstant side-table lookups and
destructor work separately. Even with ordinary hashing, one drop can
reach the whole heap. Backoff gives no constant per-read bound on
this fallback.

### Maintainer invariants (violations are UAF or silent leaks)

- **Every owning edge into an `Env` must go through
  `env_incref`/`env_decref`.** A new uncounted holder (a global Env
  pointer that outlives its creator, a cache that stashes an env) breaks
  the root derivation in the *free* direction. If you must hold an env,
  take a ref.
- **`GC_FOR_EACH_CHILD` and `gc_clear_node` move in lockstep** with the
  runtime's ownership model. A new owning edge out of Value/Env/Chunk
  (a new container type, a new chunk field that holds values or envs)
  must be added to both — or deliberately left untraversed, which is
  safe (the target counts as externally rooted and leaks) but should be
  a recorded decision.
- **Only traverse counted edges.** Adding a borrowed/uncounted pointer
  to the walker makes `internal > rc` possible; the sanity abort
  catches it at runtime, but that means collection silently stops
  working.
- **The frame's env ref follows `frame->env`.** LOOP_ENV_FRESH/END are
  a ref *move*, not a leak-fix opportunity; returning mid-loop relies on
  the child's parent chain cascading the release up to `fn_env`.
- **The value-candidate buffer holds a counted pin per entry** (#307).
  Single-threaded registration increments the refcount. MT registration
  transfers an existing reference. Both set `gc_buffered` and both clear it
  before retiring a pin. Full drains set `g_in_gc` so child drops cannot
  reallocate the array mid-walk. Early retirement uses the separate cull
  flag described above so children can still register.
- `tests/test_closure_cycles.eigs` (section [87]) and
  `tests/test_value_cycles.eigs` (section [106]) are both gated **strictly** by
  run_all_tests.sh: any LeakSanitizer exit there fails the suite (rc_ok's leak
  tolerance does not apply). [87] guards closure cycles; [106] guards local
  value cycles. Its cadence rows also guard the #1442 hot-list recovery and
  the dense cyclic graph's scan budget (4,000 rows × 32 references, then
  100,000 temporary task records). The latter caught a 41% instruction
  regression missed by the hot-list row: survivor node count alone did not
  budget the survivor edges. Keep both shapes; neither is a wall-time gate.

## What still leaks (known, tolerated)

- **An already running JIT frame at spawn.** Native code entered before
  `spawn` may drop a list/dict during multithreaded execution. Its emitted
  decrement runs before `gc_note_possible_root`, too late to transfer a
  reference safely. The hook therefore skips that drop. A cycle whose
  last external ref is dropped this way can still escape collection.
- A **parked recycled call env pins its parent** (the callee's closure
  env) until the chunk dies or the cycle through the chunk is collected
  — at most one retained env per chunk, released at chunk death.

The suite's tolerated-leak tally (the `NOTE:` line in run_all_tests.sh) is now
**0** — the collector reclaims closure cycles (env-registry), global-rooted
value cycles (exit snapshot), local value cycles (#307 possible-root buffer),
and worker-created closure cycles (#297 per-state registry). It started at 28
before the collector landed.
