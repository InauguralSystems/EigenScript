# Stall contract mutation sweep

Run `python3 tools/stall_sweep.py` from the repository root for the 74 IDs
in #2434. Include IDs as arguments to reproduce a subset, for example
`python3 tools/stall_sweep.py t-x1.0006 CON-L111-657d42`. The sweep uses
the current working files and a disposable release build. It rebuilds
`vm.c` once per edit, so allow time for the full run. The registered
`--selftest` checks the inventory, source anchors and result handling
without compiling. Both the original hand edit `c-extent+1` and the
mechanical edit `CON-L127-d1a4c1` increase the nonfinite scan's cap by one.

The witness column of [the edit list](../../tools/stall_edits.tsv) names
a case that must fail in all four tiers while the alternating control
passes. A regular mismatch must still return a four-element result and
exit normally. Three guard deletions or changes have separate outcomes
on Linux with the default GCC build. The first sample can have no ring,
so computing its index with a zero capacity loops forever. The two
missing-slot edits dereference a null slot after a function returns.
Those cases require the recorded timeout or signal, respectively.
A compiler or platform with a different failure mode needs a fresh
review of that result. The unmodified build and every edit marked
`equivalent` must pass the entire contract.

## Why 29 edits from #2434 cannot change a loop exit

The IDs use the original issue's line numbers. Each argument concerns one
edit at a time and states reachable by EigenScript programs. The other 45
edits have named witnesses in the edit list.

The stall check reads a live binding. Only a detached snapshot passed to
`classify` can override the window. In `src/eigenscript.c`,
`observer_slot_v_grow` allocates a zeroed ring for W + 1 inputs, where
W = 10. `observer_slot_record_num` fills consecutive entries, saturates
the count at capacity and then wraps. The first finite number can instead
live in the slot alone. The second number allocates the ring and copies
the first. These invariants matter to both scans in `src/vm.c`.

| Original edits | Why no program can distinguish the result |
| --- | --- |
| `c-extent+1`, `c-nocap`, `CON-L127-d1a4c1`, `DEL-L128-734194`, `CON-L105-d1a4c1`, `DEL-L106-734194` | Neither scan's count exceeds W + 1. Raising the bound or dropping the clamp leaves the same extent. |
| `NEG-L128-93ff33`, `ROR-L128-12b193`, `ROR-L130-d6073c` | The nonfinite check skips an unallocated ring. On a partial ring the extra entries are finite zeros. On a full ring one extra iteration rereads the newest value. Neither changes whether a nonfinite value exists. |
| `g-q-not-div` | The two successive checks compute quiet OR diverging. Replacing the first with quiet AND NOT diverging preserves that disjunction. Both queries are pure. |
| `ROR-L88-49d358` | The only added negation is of integer zero, whose value stays zero. |
| `ROR-L93-847e2f`, `ROR-L96-173b36`, `ROR-L117-b00150` | These allow replacement on a magnitude tie. An equal peak, even one of a different numeric type, compares identically with every finite sample. The final comparison already accepts ties, so turning a tied comparison from zero to positive also preserves the answer. |
| `CON-L107-5275b2`, `CON-L107-58c4a0`, `CON-L107-7217bc`, `DEL-L107-734194`, `LOR-L107-b95707`, `ROR-L107-37a36e` | Amplitude runs only after finite numeric oscillation. Relative and raw oscillation need four direction changes, hence at least five steps. Bounded oscillation needs ten steps. Either way the ring exists and contains at least six inputs, so all variants skip the early return. |
| `CON-L109-d6fa58`, `CON-L109-e937b4` | A tag of two is still truthy. A tag of zero selects the zero-initialized double field. Integer and floating zero have the same magnitude in all three comparison paths. |
| `ROR-L111-d6073c` | The extra sample goes to the older half. On a partial ring it is zero. On a full ring it repeats the newest sample, whose magnitude cannot exceed the recent peak. Thus recent ≥ older has the same truth value after the extra comparison. |
| `CON-L115-a11de6`, `DEL-L115-c24c9a`, `NOT-L115-67346b` | The earlier nonfinite scan already returned for every nonfinite float in this same window. Integer samples also carry a finite double projection. Neither form of the guard can fire. |
| `CON-L145-482029`, `CON-L146-fa1d78`, `CON-L147-29f7e9` | The only caller of `obs_stall_quiet` tests for nonzero. Both 1 and 2 advance the counter once. |
