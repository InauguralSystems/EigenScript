# Builtin returns and dictionary probes in the interpreter

## Scope and decision rules

These are two independent applicability tests on one EigenScript release VM.
The shared workload is useful because a mutating dictionary builtin returns
a borrowed child. Its return path provides a positive control for counting
retains even when the numeric benchmark has none.

Before profiling, limit each question to one local prototype and stop unless
both the pressure signal and the corresponding potential benefit are present.

* For ownership, require at least one plausibly removable retain/release pair
  per 100 builtin returns and a credible 3% end-to-end time saving.
* For indexing, require an ordinary-workload p99 over 32 inspected slots or
  index arrays at least 25% of peak process RSS, and a credible 5% time or
  10% RSS saving. A dense synthetic case alone cannot qualify.

These are screening thresholds for the cost of maintaining new invariants.
Any comparison would use the same inputs, unchanged outputs and release
configuration, with no production changes in the experiment.

## Reproduce the baseline

Start at `7b55ffa95cd2934600557f61f8e503af333f0544` on Linux x86-64
(AMD EPYC 9V74, GCC 14.2, default release -O2). From the repository root run

```sh
make -j4
export EIGS_JIT_OFF=1
for file in bench/fixtures/builtin_calls.eigs bench/dict_ops.eigs tests/test_dict_remove_scaling.eigs
do
    build/release/eigenscript "$file"
done
```

For each file warm once, then run nine fresh processes. Measure elapsed
time with CLOCK_MONOTONIC around fork/exec through wait4 in a small C
launcher, adding child user and system times for CPU and taking ru_maxrss
in KiB. These are whole-process measurements, including startup. The wall
range shows host variation. Use a separate untimed build for counts with
the same environment and compare stdout byte for byte against release.

| Workload | Median wall ms (range) | Median CPU ms | Median peak KiB |
| --- | ---: | ---: | ---: |
| builtin_calls | 21.15 (20.03–30.30) | 20.91 | 2,688 |
| dict_ops | 10.49 (9.85–12.10) | 10.41 | 4,160 |
| test_dict_remove_scaling | 5,972.61 (5,471–6,586) | 5,970.67 | 56,856 |

## Ownership at builtin return — defer

In `src/vm.c`, count entries to `vm_borrow_compensate`, identity
returns, calls to `vm_borrow_scan` and executions of its direct-child
`val_incref(result)`. Reset counters per process. The primary fixture
runs max, min, abs and len in a 50,000-iteration loop and prints 2500149998.

| Input | Entries | Identity | Scans | Child retains |
| --- | ---: | ---: | ---: | ---: |
| builtin_calls | 200,002 | 0 | 200,002 | 0 |
| dict_ops | 36,003 | 0 | 36,003 | 12,000 |
| test_dict_remove_scaling | 1,350,010 | 0 | 1,350,010 | 450,000 |

The primary boundary performed zero RC updates and zero allocations.
The latter follows directly from the executed scan path. The relaxed
refcount read guarding numeric views and slot comparisons still cost work.
Dispatch, boxing, argument-list creation in `vm_pop_builtin_args` and the
caller's 200,002 nonidentity argument drops are outside compensation.
Dropping the vector releases its contents. Counting every drop as half of
an avoidable pair would imply a matching retain that never happened here.
No percentage of process time is attributed to RC from these timings.

The dictionary controls do have one retain per mutation. Both dict_set
and dict_remove return a child whose owning argument list is about to be
released. That result escapes onto the stack. Even a binding that also
points at the dictionary does not give the stack an owned reference.
Removing the retain alone would leave an unmatched release. Stealing a
slot would need proof of a private disposable vector, including across
callbacks and aliases, and an exactly-once cleanup path. The generic
return boundary has no such proof. These are required retains under the
current contract, not measured redundant pairs.

An owned identity result already transfers its argument reference.
A borrowed callback argument still needs promotion on identity, and a
deeper borrow must be owned by the builtin before return. Keep unknown
escapes, re-entry and errors on the existing path, including cleanup before
error handling. No lifetime is extended or shortened, no possible-root
notification is suppressed and no new assumption is made about weak
observation or other threads. A cross-call ownership analysis and guards
for all callers have no demonstrated payoff here. This says nothing about
AOT, JIT or allocation savings elsewhere.

## Dictionary index — defer

In `src/eigenscript.c` count only dictionary calls to `env_hash_find`,
excluding environment lookups. For a reproducible histogram, after each
initialized lookup use its returned index and the unchanged table as follows.

```text
slot = h & mask
probes = 1
while generations[slot] == generation and indices[slot] != returned_index
    slot = (slot + 1) & mask
    probes += 1
histogram[hit if returned_index >= 0 else miss][probes] += 1
```

Record capacity as mask + 1 and live count at lookup. For deletion,
count through the matched slot in `env_hash_remove` before closing the
hole. Count occupied successors visited and entries moved separately.
Probe lengths include the terminating slot and exclude insert placement,
rebuilds and inline-cache hits. Use nearest-rank p99. The misses are
real absent-key checks before insertion. They do not model a workload
dominated by failed reads.

| Workload and search | Count | Mean slots | p99 | Max |
| --- | ---: | ---: | ---: | ---: |
| dict_ops miss | 12,000 | 4.345 | 25 | 68 |
| dict_ops hit | 12,000 | 1.645 | 7 | 14 |
| scaling miss | 450,000 | 3.010 | 18 | 90 |
| scaling successful removal | 450,000 | 1.000 | 1 | 1 |

Both start at 32 slots, grow above 70% and rebuild to powers of two.
The first lookups at peak capacity saw 11,469 and 367,002 live keys
respectively (about 35%). At the end of insertion the workloads reached

| Workload | Live / slots | Load | Array KiB | Share of peak RSS |
| --- | ---: | ---: | ---: | ---: |
| dict_ops | 12,000 / 32,768 | 36.6% | 384 | 9.2% |
| scaling | 450,000 / 1,048,576 | 42.9% | 12,288 | 21.6% |

Each slot costs 12 bytes for hash, payload index and generation on this
ABI. These are requested array bytes for the largest table divided by
process peak RSS, a scale estimate. RSS also covers ordered keys and
values, intern storage, allocator overhead and the rest of the VM.
The two peaks need not coincide. Denser indexing could save space on
the large case, but no memory limit was hit.

dict_ops prints 575928002000 and performs no deletes. Scaling deletes
all keys in insertion order, visiting 513,399 occupied successors and
shifting 323,188 entries. One probe to find each victim does not imply
free deletion. Keep backward shift and amortized order-array compaction.
Neither the observed tails nor the memory share passes the gate. Slot
counts describe search work, not nanosecond latency. The occasional
90-slot miss alone gives no evidence for a 5% CPU saving.

### What the hashing result would require

[Optimal Worst-Case Open Addressing, v1, Theorem 1.1](https://arxiv.org/pdf/2610.33229v1)
uses (1 + ε)n slots plus O(log n) machine words of metadata for
n^(-1/4) ≤ ε ≤ 1/2. For an oblivious polynomial-length insertion/deletion
sequence with at most n live keys, with high probability in n every
operation succeeds and each update takes worst-case O(log(1/ε)) time.
Queries take worst-case O(log(1/ε)) time. The analysis assumes fully
random hashing. The theorem counts slots, without pricing EigenScript
string hashing, equality, ordered payloads or replay state.

The baseline uses deterministic 32-bit FNV-1a with the low bit forced
on. For a possible experiment use domain-separated keyed SipHash-2-4
draws with a fixed recorded seed per run to drive the construction's
prescribed correlated bin choices. Charge seed, routing, slack and any
overflow storage to the index budget. A reproducible pseudorandom family
does not establish full randomness. Fixed traces can be oblivious but
arbitrary adaptive programs need not be. Neither the probability nor
worst-case guarantee transfers to either concrete hash policy.

Any future comparison should include simpler linear probing with adjusted
growth at equal byte budgets. Preserve string equality on collisions,
value ownership, iteration and reinsertion order, cached payload index
validation across holes and compaction, and identical replay regardless
of placement. Braided routing and failure handling would add code and
test obligations without a qualifying constraint on either workload.

## Controls

Release and counting builds produced identical stdout for all three
inputs and both dictionary controls. Scaling passed 1/1, order and reuse
11/11 and tombstone cache checks 13/13. With the clean release binary
and the same JIT setting run

```sh
bash tests/test_borrow_guard.sh
for file in tests/test_throw_unwind.eigs tests/test_dict_order_1697.eigs tests/test_dict_tombstone_cache_2146.eigs
do
    build/release/eigenscript "$file"
done
```

Six release borrow checks passed, including identity transfer, sort_by
callback and direct and indirect dispatch. The unwind test passed.
The two sanitizer-only checks skipped on release. Neither gate advanced
to a prototype, so there is no transformed build or differential speedup.
