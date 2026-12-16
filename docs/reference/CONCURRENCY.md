# Concurrency and the memory model

EigenScript has real OS-thread concurrency: `spawn` runs a closure on a new
thread, `channel`/`send`/`recv` pass messages between threads, and `thread_join`
waits for a worker and returns its result, or re-raises its error. This
document is the contract for what is shared, what is copied, and what that
costs — the questions a static type cannot answer for you.

`channel of N` creates a bounded FIFO with exactly `N` buffered slots. Capacity
`0` is a rendezvous: `send` blocks until a receiver accepts the value, and the
receiver blocks until a sender offers one. `channel of null` retains the
default capacity of 64. Other arguments must be non-negative integers (up to
the implementation limit of 1,000,000) and raise instead of being ignored.

**A user data race cannot corrupt the runtime.** Each list, dict, byte
buffer, numeric buffer and text builder belongs to its creating thread.
Reading or writing another thread's container raises a catchable `value`
error naming the kind and owner, even through a captured binding.
Numbers, booleans, null, strings, function code and resource handles
can cross threads. Shared module and captured bindings are atomic
references.

The check applies wherever a container reaches a thread, not only at a
binding read (#3109). A function from `vm_run_bytecode` keeps its constant
pool by reference, so a list in that pool is checked when the function
pushes it, in the interpreter and the JIT. A host function's result is
checked when it returns. A worker may still list a module's names:
`keys of M` and `len of M` work when `M` exports a container, while
`values of M` and `M.data` raise.

These are the paths by which a container can reach another thread, each
with its check:

| path | check |
|---|---|
| a captured, module or global binding (including `eigs_get_global`), an import, an observer query | the binding read |
| spawn arguments, channel messages, `thread_join` results, re-raised errors | deep copy |
| a constant pushed by `OP_CONST` (a `vm_run_bytecode` function) | the push, in both tiers |
| a host function's result (`eigs_register_function*`) | the return |
| the container accessors (`eigs_value_list_get`, `eigs_value_dict_set` and the rest) | the call |

The compiler's own literal pages are constants too. Any thread may read
one, because only the indexing code emitted after it reads it and nothing
writes it after compilation.

Host threads that attach with `eigs_thread_attach` all share owner 0 with
the main thread. Confinement separates spawn workers from each other and
from that group; it does not separate host threads, which must serialize
their own access (`docs/reference/EMBEDDING.md`). A racing read sees a complete value, though scheduling
determines which assignment wins. Use cooperative tasks for mutable
state shared on a single OS thread.

A receive returns `[true, value]` even for a sent null. A closed channel
drains before returning `[false, null]`. The same pair signals an empty
`try_recv` or expired `recv_timeout`. Query `channel_closed` for closure.

When draining jobs, loop on the `ok` returned by `recv`. Testing
`channel_closed` before receiving can skip buffered work, and testing
the payload can drop a `null` job. Both a worker pool and a manual
consumer can finish queued work after `close_channel`.

A captured resource handle gives each thread its own dictionary view
of the same resource. A worker rebuilds a captured channel, thread or
store handle from its immutable identity. Extra fields stay local to the
dictionary where they were written. A dot or bracket read of a missing
field on the rebuilt view raises `value` naming the handle kind and field.
The worker cannot safely inspect the owner's dictionary to distinguish
an extra field from one that never existed. Pass the extra data as a
spawn argument when the worker needs it.

Binding a module namespace and listing its names work even when an export
belongs to another thread. Observer snapshots represent foreign containers
as null. Reading the export itself still checks ownership.

The embedding API builds these local views on binding reads and host
callback returns. A raw pointer to another thread's channel or namespace
dictionary still refers to that thread's fields. Direct type queries,
recording and global publication therefore refuse it with the dict owner
error. Publishing a worker's own list keeps its owner, so main cannot
read that list even after joining the worker.

Within a runtime, `store_get`, `store_put` and
`store_close` run one operation at a time. A read followed by a write
is still two operations. Use a single worker to serialize a whole update.

The `report`/`report_value`, predicate, `observe`, `where`/`why`/`how`, and
`trajectory` queries of a shared binding are synchronized with its recorder.
A query sees the complete observer slot from either before or after one record,
never a mixture of the two. The hold also lasts while the query samples the
current binding for entropy and reads the slot's trajectory windows, so a
concurrent record cannot replace either input or free storage still held by the
reader. Private, unshared bindings take the same source path, but its lock
operation is a no-op.

## The one rule: VALUES copy, HANDLES share

**Spawn arguments, messages and thread results are copied**
(`value_copy_for_thread`), and so is a value a worker `throw`s when `thread_join`
re-raises it (#1745). Numbers, strings, lists, dicts, buffers, and text
builders are share-nothing: the receiver gets an independent deep copy, so
mutating the original after you send it cannot be observed by the other thread.

**A HANDLE is not a value and does NOT copy** — it points at state the copy
still points at. **Do not read a list of handle kinds out of this prose: read
the table the next section MEASURES.** An earlier revision of this page listed
"three things"; a blind reviewer immediately found a fourth by sending a
channel through a channel. A remembered list goes stale, so the enumeration
here is a program's output. Weak handles also retain their identity across transfer. A read after
workers join observes the original target if it still lives. Closures share
their captured environment, as the executable table below demonstrates.

```eigenscript
c is channel of 1
original is [1, 2, 3]
send of [c, original]
set_at of [original, 0, 999]   # mutate the original AFTER sending
[ok, received] is recv of c
print of received              # the copy — unaffected by the mutation
print of original
```
```output
[1, 2, 3]
[999, 2, 3]
```

### Which kinds copy and which share — MEASURED, not remembered (#1148)

`value_copy_for_thread` walks the value graph, and a handle's payload is not in
that graph. So the receiver of a handle sees the sender's LATER mutations — the
opposite of the rule above.

The program below sends one value of each kind, mutates the sender's copy
afterwards, and asks the receiver what it sees. **Its output IS the
enumeration**: each row is a verdict the program computed, not a claim anyone
typed, and the suite compares it byte-for-byte. A kind that changes sides moves
this table and fails the build.

```eigenscript
define verdict(pair) as:
    if pair[0] == pair[1]:
        return "copies"
    return "SHARES"

define row(three) as:
    print of (three[0] + (verdict of [three[1], three[2]]))

n is 1
cn is channel of 1
send of [cn, n]
n is 2
row of ["number         ", "1", str of (recv of cn)[1]]

s is "a"
cs is channel of 1
send of [cs, s]
s is "b"
row of ["string         ", "a", (recv of cs)[1]]

xs is [1, 2, 3]
cl is channel of 1
send of [cl, xs]
set_at of [xs, 0, 999]
row of ["list           ", "[1, 2, 3]", str of (recv of cl)[1]]

d is {"k": 1}
cd is channel of 1
send of [cd, d]
d["k"] is 999
row of ["dict           ", "1", str of ((recv of cd)[1]["k"])]

seen is [1]
define peek(ignored) as:
    return seen[0]
cf is channel of 1
send of [cf, peek]
set_at of [seen, 0, 42]
[ok, got_fn] is recv of cf
row of ["closure        ", "1", str of (got_fn of null)]

b is buffer of 2
buf_set of [b, 0, 1]
cb is channel of 1
send of [cb, b]
buf_set of [b, 0, 99]
# N6: compare buffer contents numerically; float text retains .0.
row of ["buffer         ", 1.0, buf_get of [(recv of cb)[1], 0]]

t is text_builder_new of null
text_builder_append of [t, "a"]
ct is channel of 1
send of [ct, t]
text_builder_append of [t, "B"]
row of ["text_builder   ", "a", text_builder_to_string of (recv of ct)[1]]

inner is channel of 1
cc is channel of 1
send of [cc, inner]
[ok, got_chan] is recv of cc
send of [inner, 73]
row of ["channel handle ", "empty", str of (recv of got_chan)[1]]

# Repeated references are cloned independently; identity is not preserved.
alias_leaf is [0]
alias_pair is [alias_leaf, alias_leaf]
ca is channel of 1
send of [ca, alias_pair]
[ok, got_alias] is recv of ca
set_at of [got_alias[0], 0, 7]
row of ["repeated alias ", "0", str of got_alias[1][0]]

# A transfer cannot leave a mutable tail shared between workers.
depth_leaf is [0]
deep is depth_leaf
di is 0
loop while di < 66:
    deep is [deep]
    di is di + 1
cdp is channel of 1
try:
    send of [cdp, deep]
catch err:
    print of err.kind
```
```output
number         copies
string         copies
list           copies
dict           copies
closure        SHARES
buffer         copies
text_builder   copies
channel handle SHARES
repeated alias copies
value
```

**The rows the table cannot construct in three lines, and why they behave the
way they do.** `chan_clone_rec` (src/eigenscript.c) switches on `ValType` with
no `default:`, so `-Werror=switch` forces every new type to choose a side; the
switch handles each type explicitly: `VAL_FLOAT`, `VAL_INT`, `VAL_NULL`, `VAL_STR`,
`VAL_LIST`, `VAL_DICT`, `VAL_BUFFER`, `VAL_BOOL`, and `VAL_TEXT_BUILDER` are rebuilt
(copy), while `VAL_FN` and `VAL_BUILTIN` take a refcount
(share). An int is a fresh exact copy, `make_int` of the same value
(src/eigenscript.c:2682), and like the other scalars it is copied at any depth
(src/eigenscript.c:2678).
A new `ValType` must choose a side in the switch for the compiler to accept it.
The copy is recursive but not an identity-preserving graph copy: two references
to one list or dict become two independent copies. An OS-thread transfer raises
`value` if a mutable object would cross the depth limit of 64, including
a cycle. This bounds stack use without sharing mutable storage.
Two kinds are not in the table: `null` and a builtin have no mutable state, so there is nothing to observe. A **store
handle** and a **thread handle** are ordinary `VAL_DICT` values containing an
id and its slot generation (`builtin_spawn` in `src/builtins.c` and
`builtin_store_open` in `src/ext_store.c` construct them). Sending one therefore
runs through the `VAL_DICT` arm of `chan_clone_rec` in `src/eigenscript.c`: the
receiver gets a newly rebuilt dict whose numeric id and generation fields still
name the same resource in the process handle table. The dict copies; the
resource identified by those fields remains shared, just as for the channel
handle row.

Here the worker is deliberately blocked so its copied `done` field is stable.
The received handle remains usable: `thread_join` resolves its copied
`_handle_id` and `_handle_gen` after the parent releases the worker.

```eigenscript
blocker is channel of 1
define worker() as:
    return recv of blocker
h is spawn of worker
transfer is channel of 1
send of [transfer, h]
[ok, received] is recv of transfer
print of [type of received, received]
send of [blocker, 7]
thread_join of received
```
```output
["dict", {"_handle_id": 2, "_handle_gen": 1, "done": 0}]
```

Buffers and text builders now snapshot automatically at the transfer boundary;
callers no longer need a manual `buf_copy of` workaround. A closure still captures
its environment by reference whether or not it crosses a channel (the next
section).

```eigenscript
c is channel of 1
b is buffer of 1
buf_set of [b, 0, 1.5]
send of [c, b]
buf_set of [b, 0, 99]
print of (buf_get of [(recv of c)[1], 0])
```
```output
1.5
```

A joined result is a copy the same way — a worker that returns a pure value
hands the parent an independent value:

```eigenscript
define square(n) as:
    return n * n
h is spawn of [square, 7]
print of (thread_join of h)
```
```output
49
```

**Closures capture bindings by reference.** A worker may call a captured
function, but it cannot use a captured container owned by the parent.
Pass it as an explicit argument to work on an independent copy.

### A key written by a worker outlives the worker (#1141)

A worker can add a key to its private copy and return the updated dict.

```eigenscript
d is {"pre": 1}
define worker(copy) as:
    copy.added_by_worker is 42
    return copy
h is spawn of [worker, d]
d is thread_join of h
print of (keys of d)
print of d.added_by_worker
```
```output
["pre", "added_by_worker"]
42
```

Nested dictionaries keep valid keys after the worker exits.
The embed API's other thread shape —
host threads attaching to one state without any `spawn` — keeps it by a
different mechanism for three kinds of name: dict keys, global bindings and
the builtins registered when the state is initialised. A dict holds a
reference on the intern table of each thread that added one of its keys, and
the global env one on the table of each thread that bound a name in it, so a
detaching host thread's table lives as long as those structures use its
names (#1162, #1463). `make embed-concurrent` checks each kind on its own: one
host thread writes names of only that kind (a key added to an existing dict,
a new global, or the init alone) and detaches, and an attachment on another
OS thread still reads them; a combined case also re-attaches on the same OS
thread. Names in module envs and function parameters are not covered by that
check.

## Thread handles: one join per handle (#1146)

`spawn` returns a **handle** — a dict carrying `_handle_id` and `_handle_gen`
— and `thread_join` consumes it. The contract is three rules, each of which
used to be a silent wrong answer or a hang.

**A handle is joined exactly once, by exactly one caller.** `thread_join`
*claims* the handle: under one hold of the handle-table mutex it resolves the
id AND detaches the slot, and only then calls `pthread_join` outside the lock.
So of any number of callers holding the same handle — sequentially, or on two
threads at once — exactly one gets the worker's result and every other one
gets a **catchable** error, `kind` `value`:

```eigenscript
define work(n) as:
    return n * 2
h is spawn of [work, 21]
print of (thread_join of h)
try:
    print of (thread_join of h)
catch e:
    print of f"{e.kind}: {e.message}"
```
```output
42
value: thread_join: thread handle 1 has already been joined
```

Before the claim step, two threads joining one handle both passed the lookup
and both called `pthread_join` on one thread id. That is undefined behaviour
under POSIX, and on glibc the second caller never wakes: the process **hung**,
7/7 runs across two reviewers and 3/3 on the maintainer box, with the loser
then reading the freed handle. A second SEQUENTIAL join returned `null`, which
is also what a worker that returned `null` gives you.

**A handle names a generation, not just a slot.** The table has 255 usable
slots handed out round-robin, so ids recycle. Each slot carries a counter that
is bumped every time the slot is handed out, and the handle carries the value
it was issued at, so a handle held across a full cycle of the table is
**detected** rather than silently aliased to whatever now owns the slot:

```
stale is spawn of [w, "STALE"]
thread_join of stale
... 254 more spawn/join cycles, so the table wraps ...
fresh is spawn of [w, "FRESH"]
thread_join of stale     # raises: stale thread handle (slot N no longer holds it)
thread_join of fresh     # "FRESH"
```

Before the generation, that program joined the STALE handle and got `"FRESH"`,
then joined the FRESH handle and got `null`, at exit status 0. Channel and
store handles carry the same generation (`_channel_gen`, `_store_gen`), while
socket handles and cooperative task handles pack it into their numeric id. A
task id kept past `task_detach` therefore raises a catchable `stale task
handle` error if its slot has been recycled, rather than letting `task_alive`,
`task_join`, or `task_kill` operate on the replacement task. A task that is
simply *joined* never releases its slot — 255 spawn/join cycles exhaust the
table and raise `task_spawn: too many live tasks` — so `task_detach` is the
path that makes task-slot recycling reachable.

**Which kinds can actually recycle.** Threads and stores release their slot
(`thread_join`, `store_close`), so a real ABA is reachable for both and both
are gated by a live test row. **Channels never release a slot**:
`close_channel` only flips a flag, and the table entry is reclaimed at the exit
drain, so a genuine channel recycle is unreachable from EigenScript today. The
generation and slot must match the private identity of the tagged channel.
Editing the visible fields cannot redirect it. A rebuilt dictionary raises
`type_mismatch` before lookup in every channel operation.

**A refusal says WHICH failure it is, in one vocabulary.** Every kind routes
through one formatter (`handle_raise_unresolved`), so the four answers read the
same whether the handle named a thread, a channel or a store:

| condition | message |
|---|---|
| the slot was released | `thread_join: thread handle 1 has already been joined` · `store_get: store handle 1 has already been closed` |
| the slot holds something else now | `store_get: stale store handle (slot 1 no longer holds the store this handle names)` |
| the slot holds another kind | `recv: handle 1 is not a channel handle` |
| not a handle at all | `send: invalid channel` |

The wording matters because the first three used to be one word. A stale
channel handle was refused with `send: invalid channel` — a refusal, which is
the bar, but indistinguishable from a handle that was never valid, and a user
debugging a recycled handle needs to be told it was recycled.

**Every store builtin refuses a handle it cannot resolve.** `store_get`,
`store_query`, `store_count`, `store_collections` readers included — not just
the writers. Round 1 added the generation check and `store_get` still turned
the failed resolve into a silent `null`, so the ABA moved from "returns the
wrong record" to "returns nothing", both at exit status 0. Both are the class
this section exists to remove.

**The table is finite and says so.** All handle kinds — threads, channels,
cooperative tasks, sockets, stores — share **255** slots. `spawn`, `channel`,
`task_spawn`, `store_open` and the socket builtins raise a catchable `limit`
error when the table is full; none of them returns `null` for it. Before,
`spawn` printed `Error: handle table full` to stderr — where no program can
see it — and returned `null`, so 300 unjoined spawns reported
`spawned=255 raises=0 silent=45` at exit status 0 and a caller that checked
nothing carried on with 45 workers it had never started.

Gated by `tests/test_handles_mt.sh` (suite [42l]), its rows in
`tests/test_tsan.sh`, and the mutation train in `tools/mutants.sh`
(run `bash tools/mutants.sh handles_mt`).

## Shared envs under MT are named, not inferred (#1161)

The `#607` lock that serializes structural mutation of a shared env asked
`multithreaded && parent == NULL`. Every sealed ROOT env satisfies that; no
imported module's namespace env does, because a namespace is
`env_new(g_global_env)` and has a parent. So the lock never engaged for the
envs that `M.field is v` writes, and two workers adding distinct new fields to
one imported module grew its `names[]`/`slots[]` concurrently — a `realloc`
under a reader. Measured on the pre-fix tree: two workers × 2,000 distinct new
fields crashed the release binary 5/5 (`double free or corruption`,
`realloc(): invalid next size`, SIGSEGV) and reported 61 ThreadSanitizer
findings — 77 of whose stack frames named `env_set_local_hashed` and 64
`dict_set_hashed_raw`, which is why locking only the env would not have been
enough.

The predicate is now a property the env carries (`Env::mt_shared`), set
at a root env's creation and when a module namespace is attached. Every
MT-only env guard reads that predicate, so a new kind of cross-thread env
is one call rather than a second definition of "shared".

A module namespace is **two** structures — the module env, which is the
authority, and the dict mirror that whole-dict readers (`keys of M`, `len of`,
printing, iteration) see. Each thread has its own dictionary view. Field projection pins the binding under the environment lock and checks ownership before updating that view. That is the runtime's own coupling, not a user data race: the program
wrote one binding assignment and the runtime chose to implement it as two
structures. Ordinary dictionaries are thread-confined.

The read path is unchanged in cost when nothing has spawned: the predicate
still tests the multithreaded flag first, so a single-threaded program pays one
predicted-false branch. Measured, 5,000,000 single-threaded `M.field is v`
writes, n=5 interleaved against f532c8d: 1.1865 s -> 1.1829 s median (-0.3%,
inside the run-to-run spread), `instructions:u` 5.048e9 -> 5.133e9 (+1.7%).

## Loading from workers (#1144)

`import` and `load_file` are ordinary statements, so they are legal inside a
`define` body and therefore inside a spawned worker. **They now work there**,
and this is the contract.

**What the runtime guarantees.** The loader's own machinery is safe under
concurrency:

- The **in-flight load stack** (the `#496` circular-dependency guard) is
  **per thread**. A cycle is re-entrancy on one C stack, so the thread is
  exactly the right scope: two workers loading the *same* module no longer
  accuse each other of a circular dependency, while a real cycle — `a` loads
  `b` loads `a`, on the main thread or inside a worker — is still reported as
  a catchable error. (Before, the stack was per *state*: the release binary
  exited 1 with `load_file: circular dependency — '...' is already being
  loaded` when no cycle existed, and the concurrent `realloc`/`memmove` was a
  use-after-free.)
- The **module cache** is guarded by a per-state mutex, so two workers
  importing at once cannot realloc it under each other, and **exactly one
  instance of a module survives**. Two threads importing the same path can
  both get past the cache probe and both build a private dict and env; the one
  that loses the race to store it then **drops its own instance and adopts the
  winner's**, so every importer — the loser included — reads and writes the
  same module. A write the loser makes *after* its `import` lands in the
  shared instance:

```eigenscript
define writer(n) as:
    import list
    list.shared_marker is 41
    return list.shared_marker
define reader(n) as:
    import list
    local k is 0
    loop while k < 200000:
        k is k + 1
    return list.shared_marker
h1 is spawn of [writer, 1]
h2 is spawn of [reader, 2]
a is thread_join of h1
b is thread_join of h2
import list
print of f"writer={a} reader={b} main={list.shared_marker}"
```
```output
writer=41 reader=41 main=41
```

  This example is checked byte-for-byte by the doc-examples gate; the suite
  row that *forces* the race (a module slow enough that both workers are
  inside the same import at once) is `loader_mt_same_import` in
  `tests/test_loader_mt.sh`. Before that fix the reader never saw the
  writer's value — six runs printed `writer=41 reader=7` with `main` split
  between 7 and 41 — because the loser kept its private instance.

  **What is NOT deduplicated is the module's top-level BODY.** Both threads
  are already executing it when the race is decided, so a module's top level
  can run more than once and its side effects repeat — a `print` at module
  scope printed twice in 2 of 3 runs of a two-worker import. Only the
  resulting bindings are single. Put side effects in a function the importer
  calls, not at module top level, if a worker may import concurrently.
- The **module-namespace table** — the process-global side table behind every
  `M.field` read — is published as an immutable-shape snapshot through one
  atomic pointer, entries are made visible with a release store, removals are
  tombstones rather than a rehash, and a replaced table is retired rather than
  freed while the process is multithreaded. The **read path takes no lock in
  either mode**; only attach/detach serialize. A module another thread is
  attaching *right now* may not be visible for that instant, in which case the
  read falls back to the namespace dict's own entry — the same answer an
  un-projected read gives.
- A **binding name** created by a worker's module-level code is re-homed into
  the process-global intern table at insertion, so it stays valid for the life
  of the env rather than dying with the worker's thread (the #1141 rule,
  applied to the loader's write path).

Loading modules into the same scope may rebind names in scheduling order.
Use distinct modules or load shared functions before spawning workers.

A `spawn`ed worker that imports stdlib modules its siblings do not import is
fine, and is gated (`tests/test_loader_mt.sh`, plus the loader rows in
`tests/test_tsan.sh`).

**Two threads writing one module-level binding no longer corrupt it
(#1171).** A shared-root slot used to be read by BORROWING the value and
taking the reference afterwards, so a concurrent overwrite could free what
the other thread was about to call: two workers that `load_file` a module
whose `define` rebinds one global dumped core. Now the read takes its counted
reference inside the lock under which the rebind releases the old value, the
assignment count is bumped inside the same lock, an inline cache filled
before the first `spawn` cannot read such a binding without it, and a call
keeps its callee until the new frame holds the callee's code. Which
definition a racing caller gets is still the program's race, which is why
the two patterns above remain the way to make it deterministic. Gated by
`tests/rebind_call_race.eigs` (suite [0fo], and a zero-report row in
`tests/test_tsan.sh`) and `tests/rebind_call_self.eigs` ([0fo]). Captured function bindings also take a counted reference under the shared lock.

**One shared slot the patterns above do NOT avoid: `__loop_iterations__`.**
The runtime publishes a loop's iteration count as an ordinary binding in the
loop's env (`loop_iter_store`, `src/vm.c`). For a MODULE-LEVEL loop that env
is the shared root env — so main's module-level loop and a worker's
module-level loop inside `load_file` write the same slot even when the two
threads load completely different modules. Publication into a shared env
under multithreading uses the existing locked environment setter, including
the assignment-count update, instead of the cached slot-write path. The
calculation counter remains thread-local and call-frame scoped; the shared
binding still holds the last published value, not a sum across threads.
The count resets to zero at every `loop while` entry.  After normal, stalled,
or sandbox-limit exit it is that loop's count.  If an inner loop completes
inside an outer loop, the inner loop is the most recently completed loop, so
its count remains visible until another loop starts or completes.  This
published value is separate from the sandbox's compiler-loop budget:
`sandbox_run` charges iterations cumulatively across loops in one call frame,
and a function boundary retains its pre-#1906 per-frame scope.  The separate
back-edge counter remains cumulative across calls for the whole sandbox run;
either counter can exhaust the same configured budget.
This narrow runtime-bookkeeping change came first; concurrent reads and
rebinds of module-level bindings were made safe by #1171 (above).

## Observer arming sets are process-global and locked (#1145)

The observer's two compile-time **arming sets** — the per-name history tier
(`prev of x`, `<kw> is x at L`) and the per-name occurrence tier
(`<kw> is x when <n>`) — record compile-time facts about the whole process, so
they are process-global. Every read and every write of them is taken under one
leaf mutex, **unconditionally**.

Unconditionally, because the two shapes that break them need different
predicates and one of them has no flag to read at all:

- **One state, `spawn`.** A worker compiling `what is q when 1` (through
  `eval`, `load_file` or `import`) grows the occurrence set while other
  workers' assignments walk it. `spawn` widens only the *history* tier to a
  wildcard (#827); the occurrence tier deliberately has none (#868 — a
  wildcard there would put a bounded ring on every name), so no spawn-time
  escape can cover it.
- **Two embed states, no `spawn`.** `multithreaded` is a *per-state* flag, so
  it is 0 on both threads and nothing widens anything. This is the shape
  `src/ext_http.c` runs (a fresh `EigsState` per connection, on its own
  thread), and the shape `tests/test_arming_two_states.c` gates.

Both shapes are covered. The cost is nil on any hot path: an assignment
consults an arming set once per name per *arming generation*, not once per
assignment, and the writers run at compile time.

## Cooperative tasks are per-thread

`task_spawn`/`task_yield` (#408) are a *different* model from `spawn`:
one OS thread, round-robin, deterministic by construction. The two
compose, and the scoping is what makes that safe — the scheduler, its
ready queue, and the suspend request that drives it all live on
`EigsThread`. A `task_yield` hands control to the next task **on the
calling thread only**; a `spawn`ed worker with no tasks of its own is
never suspended by someone else's yield.

That last part was a bug until #739: the suspend request was a plain
global polled by every `vm_run` at `CASE(CALL)`, so one thread's
`task_yield` sent an unrelated worker into the suspend path. Having no
scheduler, the victim saved no slice and its `vm_run` returned `null`
mid-evaluation — a worker silently produced `null` instead of its
result. `tests/test_tasks.eigs` now runs both models at once.

## When a task dies of an uncaught error (#1736)

A cooperative task that dies of an uncaught error prints its stack trace. The
print decision uses handlers in the dying task's own active frames. A `try` in
another suspended task cannot suppress it; in particular, main blocked inside
`try: task_join of worker` still gets the worker's trace before the join
re-raises the saved error into that handler. What happens next depends on
whether anything can still observe that error:

| Case | Behaviour | Exit status |
|---|---|---|
| A **detached** task dies of an uncaught error | **Fail fast**: its trace prints and the program stops at main's next scheduling point, or in the exit drain if main never yields | 1 |
| A task dies, **then** is detached | The program stops at that `task_detach` call: detaching would discard an error the runtime already holds | 1 |
| A **joinable** task dies and is not yet joined | Unchanged (#493): its OS thread continues, and a later `try`/`catch` around `task_join` recovers the error; if it is never joined, the run still fails at exit. This is identical on the main scheduler and a spawned worker's scheduler (#1810). | 1, or 0 if caught |
| An **OS thread** (`spawn`) dies and is **never joined** | Unchanged (#1112): main completes, and the run still fails at exit | 1 |
| An **OS thread** dies and is **joined** | **Raised at the join** (#1745): `thread_join` re-raises the worker's error in the joiner, with its kind and message, or as the value the worker threw. Catching it observes the failure, as catching a failed `task_join` does | 1, or 0 if caught |

In an HTTP `code` route, the request evaluation is the whole run. Therefore
all three cooperative-task endings above follow the same rule as program exit:
an unjoined task's uncaught error, an uncaught error re-raised by `task_join`,
and a detached task's uncaught error each answer the generic 500. A caught
`task_join` error is observed and may recover normally. The 500 discards every
status, header, or cookie set through `http_respond`, including settings made
by the failed task (#2366).
An explicit `exit` from the route has the same precedence it has at program
exit: a retained task error does not replace the exit response with a 500.
The route also drains every OS-thread worker created by `spawn` before sending
the response. A still-running worker therefore delays the response until it
ends. An unjoined worker's uncaught error answers the same generic 500 and
discards `http_respond` state; an error re-raised by `thread_join` and caught by
the route is observed, so the route may answer normally. Explicit `exit` keeps
its precedence over a retained worker error (#2622).

An uncaught main error stops scheduling immediately. The CLI exits 1 and
an embedding host receives the error. No remaining worker runs, even on
the next evaluation.

**Why the line is `detached`.** A saved task handle can still be
joined. Arithmetic loses the tag and every task operation rejects a plain
number with `type_mismatch`, including zero. Save main's `task_self` to
send to it. Until detach, the scheduler cannot rule out a later join.
It holds the error and lets main
carry on. `task_detach` is the one point where the runtime knows no join can
ever see the failure, so from there on an uncaught error has nowhere to go but
the end of the run. A task whose error a `task_join` already delivered — or one
ended by `task_kill`, which is a teardown, not an error — detaches normally.

**What "stops" means.** Nothing else runs: no other ready task, and not main.
Main's next scheduling point is the call where it hands control to the
scheduler — a `task_yield`, or a `task_join`, `task_recv` or `task_sleep` that
blocks — and main never returns from it. In the second row nothing after the
`task_detach` call executes, in main or in whichever task made the call. Every
stop is reported: the `task_detach` stop prints its own message naming the task
and the error it died of. A detached task's own uncaught-error trace has
already printed, independently of handlers open in other tasks (#1808).
Neither stop can be caught: a `try` around the `task_yield` or the
`task_detach` does not see it, because it is not an error delivered to the
program but the end of the run. In the REPL, or an embedder's eval, it ends
the current evaluation the way an uncaught error in main does.

`exit of N` is different from every error row above. From a joinable or
detached cooperative task it requests the same uncatchable whole-state stop
as it does in main or an OS worker: no later statement in main or another task
runs, and the status is `N`. The exiting task is not retained as a dead task,
and a join cannot later re-raise an error synthesized from stale diagnostic
state. The scheduler consumes its thread-local unwind request at the stop
boundary, so a long-lived REPL or embedder starts its next evaluation with
ordinary `try`/`catch` behaviour.

**Both stop points are deterministic.** Where the run stops is a pure function
of program order (and of the `task_sched_seed`, if one is installed), so a
recorded run and its replay stop at the same instruction. Suite section
[104b] pins both stops on the trace tape, with the moment of death chosen by a
taped `random_int`; the section is `tests/sections/104b-task-death-fail-fast-1736.sh`.

**Why OS threads get no fail-fast.** Thread scheduling is not on the trace tape
(#148, see "Replay boundary" below). Measured on #1736: across 8 identical
runs, a worker's failure surfaced anywhere from line 9 to line 42 of main's
output while main's own tape stream stayed byte-identical. A fail-fast stop
there would land at one point in a recording and at another in its replay.
Per-thread tape streams (#1566) do not close that: each stream records its own
thread's values, not the order in which the threads ran. A long-running main
that must stop when a worker fails should catch the error in the worker and
call `exit of 1`, which does stop the whole state.

**Why a join can raise.** A join is a point in main's own program order, not a
moment in the worker's schedule. `thread_join` waits for the worker to finish
and only then raises, so the error comes out at that call on every run,
whether the worker died before main got there or while main waited in it. Only
the raise is ordered: where the worker's own trace lands among main's output
still varies from run to run, which is why the death itself cannot stop main.
What crosses the join is copied, as a channel send is: the error's kind and
message, or the value the worker `throw`s. Catching the join counts as
observing the failure, so the run no longer fails at exit, exactly as catching
a failed `task_join` does (#493). A raise nobody catches stops main at the
join with the worker's error, and a worker nothing joins still fails the run
at exit. Suite sections [103b] and [104b] pin both thread rows
(`tests/thread_exit_*.eigs`, `tests/task_exit_thread_*.eigs`).

**The stop is per thread.** Cooperative tasks live on the thread that spawned
them, and so does the stop: a detached task that dies inside a `spawn`ed
worker ends that worker's evaluation, and main sees a thread death — the last
two rows.

**A detached task that must survive its own errors catches them.**
Fire-and-forget does not mean failure-and-forget:

```eigenscript
define serve(n) as:
    try:
        if n == 2:
            throw of "bad input"
        print of f"handled {n}"
    catch e:
        print of f"task {n} failed: {e}"

for n in [1, 2, 3]:
    task_detach of (task_spawn of [serve, n])
task_yield of null
print of "main finished"
```
```output
handled 1
task 2 failed: bad input
handled 3
main finished
```

## The multithreaded performance cliff

`spawn` flips the runtime into multithreaded mode (`g_vm_multithreaded`).
While it is set, the #297 safety gates turn **off** the JIT counters, OSR, and
inline-cache writes — parallel code runs interpreter-only, because those
single-threaded fast paths are not safe to mutate concurrently — and the cycle
collector does not run. So concurrency trades peak single-thread throughput for
parallelism: use threads for genuinely parallel work, not to speed up a tight
serial loop.

The mode ends when the last spawned worker is **joined** and the joining
thread is the state's only attached thread (#1147): the JIT, parked-env reuse
and plain refcounts come back, and the collector resumes mid-run, reclaiming
the cycles registered while workers ran. Each thread buffers list and
dictionary candidates as it drops references. The next single-threaded
collection or exit sweep reclaims those cycles, including worker-local ones.
A native frame already running at spawn can still miss a drop, as described
in [the collector notes](../internals/CLOSURE_CYCLE_GC.md#what-still-leaks-known-tolerated).
A worker that finished but was never
joined still counts as live, so an unjoined handle keeps the mode on until the
exit drain. Join workers when you are done with them. (Before #1147 the mode
lasted to exit: one spawn+join made a closure-cycle loop peak at 117x the RSS
of the same loop with no spawn.)

On main at `5a7a820d` (Linux x86-64 cloud VM, AMD EPYC 9V74, GCC release
build), the same serial loop took **101.2 ms alone and 202.9 ms with an
unjoined worker**. Reproduce from the repository root with:

```sh
make
src/eigenscript bench/concurrency/spawn_cliff.eigs
src/eigenscript bench/concurrency/spawn_cliff.eigs spawn
```

Both print `8999994`. These are median wall times over eight fresh processes
per arm, alternating which ran first in each pair. They include startup and
exit and, in the second arm, spawning an idle worker and draining its handle.
This measures the combined mode change described above, including the paused
collector. It does not isolate JIT cost or measure parallel speedup. Repeating
with `EIGS_JIT_STATS=1` showed one compilation alone and zero on both threads
with the worker ([samples and footers](https://github.com/InauguralSystems/EigenScript/issues/2722#issuecomment-7673751014)).
The separate consumer-fleet measurement is parked in #1178.

`EIGS_JIT_STATS=1` is a per-thread diagnostic: each attached thread prints
its own `[jit] scanned=...` footer when it detaches. A main thread plus two
workers therefore prints three footers; these are not a process-wide total.

## Replay boundary (#148)

Thread scheduling is nondeterministic, so it cannot be recorded onto the trace
tape. Under `EIGS_REPLAY` the receive family (`recv`, `try_recv`,
`recv_timeout`) **raises a catchable error** rather than diverge silently,
the same fail-loud contract the other non-replayable builtins use (see
docs/reference/TRACE.md, "Non-Replayable Builtins"). A nondeterministic builtin on a
`spawn`ed worker does replay: each thread's `N` records carry its own stream
id, and replay serves every caller from its own stream (#1566; docs/reference/TRACE.md,
"Threads and states"), where a caller bound to no stream raises rather than
mix taped and live values. Before #1142 a worker calling `random` tore the
replay reader (heap-use-after-free) or silently mixed taped and live values.
`spawn` and `thread_join` themselves are not blocked, and the joined result is
copied. What no stream records is the order in which the threads ran, so keep
replayable programs off `recv` and off any worker whose result depends on
thread ordering.

The refusal is a clean exit, never a signal, on the main thread and on a
worker alike: `spawn of [recv, ch]` under `EIGS_REPLAY` prints the diagnostic
and the process exits 1 (#1112 — it died by SIGSEGV before, because a worker
that runs a builtin directly has no VM and the uncaught-error printer read
it). The general rule behind that status: a `spawn`ed worker that dies of an
uncaught error fails the run if it is never joined, with the exit status an
unjoined cooperative task gets (#493), but it does not stop main the way a
detached task's death does (#1736, see "When a task dies of an uncaught error"
above). `thread_join` re-raises the dead worker's error at the join site, with
the same kind and message (or the same thrown value, copied across as a channel
send copies it, #1745); catching that join observes the failure, so the run can
exit successfully, just as catching a failed `task_join` does. An error caught
inside the worker recovers normally. A worker's
`exit of N` instead requests an uncatchable stop of the whole state. The first
request supplies the process status. VM threads observe it at loop back edges
and builtin returns; blocked `recv`, `recv_timeout`, `thread_join`, and
`usleep` calls wake promptly. Once main observes it, main unwinds instead of
continuing with later script statements (#1149). Interrupting `thread_join`
consumes the handle and leaves the target owned for teardown to reap. Arbitrary
native I/O and host callbacks are not asynchronously cancelled: teardown waits
for them before freeing worker resources. Embedded outer evals use separate
stop scopes; a worker and its nested spawns retain their original scope, so a
late exit cannot stop a newer eval (see `docs/reference/EMBEDDING.md`).

## The race gate

The claim that the spawn/channel machinery is data-race-free is not a comment —
it is regression-gated. `make tsan` builds a ThreadSanitizer interpreter and
`tests/test_tsan.sh` runs the concurrency test slice under it (`setarch -R`,
since ThreadSanitizer needs ASLR off here). The same gate runs a **deliberately
seeded C race** (compiled only into TSan Make variants) and asserts
ThreadSanitizer catches it, so the gate cannot rot into a vacuous pass. Its two
writes have no synchronization edge between them, making the control
independent of EigenScript runtime locking and scheduling. It runs as the
`tsan` job in CI.
