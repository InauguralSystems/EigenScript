# Source provenance

Run from a full clone with Python 3.12 and Git. The optional argument is a
revision. Both source and blame use the resolved commit, even with local edits.

```sh
python3 -m venv /tmp/eigs-provenance
. /tmp/eigs-provenance/bin/activate
python -m pip install tree-sitter==0.25.2 tree-sitter-c==0.24.1
python tools/provenance_test.py
rev=$(git rev-parse HEAD)
python tools/provenance.py "$rev" > /tmp/first.tsv
python tools/provenance.py "$rev" > /tmp/second.tsv
cmp /tmp/first.tsv /tmp/second.tsv
```

The population is every direct `src/*.c` and `src/*.h` line with Git blame
author time strictly before midnight UTC on 2026-07-02. Ranges are inclusive,
one-based and refer to the selected revision. Sum the `file` rows once.
The `function` rows partition the same lines. The suffix after @ is the
definition's starting line, distinguishing conditional implementations.
Tree-sitter reads both branches with directive lines masked. Declarations,
unrecognized syntax and text outside definitions share `<file-scope>`.
Macro expansion and build-specific reachability are outside this count.

## Review order

Each first-tier group is one design contract with a child issue. Function
rows locate the evidence to review. The whole implementation files are
included conservatively so helper calls, offsets and control flow survive
the filter. Other ranks can overlap them.

| Group | Selection | Contract |
| --- | --- | --- |
| 1-jit | jit.c | [Native reads and continuations](https://github.com/InauguralSystems/EigenScript/issues/3064) |
| 1-vm | vm.c and vm_jit.c | [Call entry and environment reuse](https://github.com/InauguralSystems/EigenScript/issues/3065) |
| 1-ownership | eigenscript.c and allocation, release or reference-count spellings elsewhere | [Value lifetime and reuse](https://github.com/InauguralSystems/EigenScript/issues/3067) |
| 2-claim | Comment lines containing safe because, always, never or cannot | Check the asserted invariant |
| 3-output | Output and comparison sites in source-tree smoke, concurrency and roads drivers | Check whether an independent expectation exists |
| 4-doc-number | Digits in source documentation comments | Trace a measurement or discard incidental numbers |

These are review candidates. Text matches can include diagnostic prints,
issue numbers and examples, and miss indirect ownership transfers. External
goldens and manuals lie outside the requested source population.

## Design origins and hypotheses

Hashes identify the first implementation in this repository. Where the
initial import already implements a design, its earlier origin is unknown.
Treat every row as a hypothesis unless a decision is explicitly linked.
A passing test establishes only the exercised property.

| Subsystem | Origin | Hypothesis and deciding evidence |
| --- | --- | --- |
| Lexer, parser, CLI, builtins and tensor operations | 3e8b7a34 | Compare parsed programs and builtin results with the language specification and independent arithmetic. |
| Bytecode and compiler | 9d448fe1, 141fac77 | Compare disassembled stack effects against each opcode contract. |
| VM calls and environments | d577dc78, nonrecursive frames 9a2b4a82, fresh binding 2d3ced9e, per-chunk reuse 8946baeb | Required arguments must be present and defaults bound. Compare cold and recycled frames under both tiers. [#1666](https://github.com/InauguralSystems/EigenScript/issues/1666) added the frame check in 791d4e29. |
| Hybrid allocator | arena 3e8b7a34, reference counts aafcd0e8, numeric reuse fca1b6fc, Env freelist c478bdd9 | [#1665](https://github.com/InauguralSystems/EigenScript/issues/1665) retired the Env freelist in fdea3d00 and arena in 9cce9db9. Compare allocations, peak bytes and instruction counts with each surviving pool disabled independently. |
| Native execution | cache cbf287e8, constant loads 1ed6ff27, local loads a4f389da | Check emitted reads against known operands and verify the instruction at which execution resumes. |
| Observer | entropy and default observation 3e8b7a34, binding slots ebbb111b | [#1667](https://github.com/InauguralSystems/EigenScript/issues/1667) recorded the decision in a50da66b. Distance scored 428/510 versus entropy 373/510. [#2755](https://github.com/InauguralSystems/EigenScript/issues/2755) compares instruction counts for observation on demand. |
| Temporal trace | 19673214 | Compare previous values and line queries against a hand-enumerated assignment sequence. |
| Slot representation | 4542f2c7 | The former numeric guard, Zeno clamping and the assumption that the guard made NaN boxing safe are moot. f685b613 (#1758, #1776) canonicalizes NaNs in src/value_slot.h. |
| Model extensions | 3e8b7a34 | Moot. 6ce48dad (#2178) removed model_* from this tree. |
| State, embedding and smoke driver | 04e0e98f, 3225b70c | Check retained values across evaluations and independent states. |
| HTTP and PostgreSQL | 3e8b7a34 | Compare protocol responses and query results with independent clients. |
| Graphics and store | 301182db, 9286475d | Compare rendered pixel samples with known coordinates and reopened records with the input sequence. |
| Hash and string buffers | 0c10b649, b72c1d5e | Compare published digest vectors and concatenation lengths across growth boundaries. |
| Formatter, lint and LSP | 7c3e4b71, 81b7c602 | Compare format round trips and diagnostic positions on the same inputs. |

## Re-deriving the first tier

Measured on Linux x86-64 at 4fc9d145. The file and function sums were
both 21,192. Replaying 98d15c5 gives 3,500 lines in jit.c.

```sh
make build jit-smoke embed-int-freelist-test
bin=build/release/eigenscript
build/release/test_embed_integer_freelist
EIGS_JIT_STATS=1 "$bin" tests/test_jit_paths.eigs
for case in underarity_1661_bind underarity_1661_trycatch underarity_1661_jitcall r16b_builtin_ownership
do
    EIGS_JIT_OFF=1 "$bin" "tests/test_$case.eigs"
    EIGS_JIT_HOT=1 EIGS_JIT_ENTRY_THRESHOLD=1 "$bin" "tests/test_$case.eigs"
done
```

* **JIT (2,846 lines).** For seed s the fused register loop adds
  80s + 1 + … + 80 and returns that sum plus s + 80. Twenty repetitions
  of seeds 0 through 3 therefore give 20 × (81 × 6 + 4 × 3320) = 275320.
  All 27 checks passed with 31 chunks compiled. Compilation alone cannot
  show which reads ran natively. The direct emitter smoke fixtures also
  passed 64 buffer cases, 10 reader continuations and 4 index continuations.
* **VM (1,900 lines).** After churn the two-argument call must return
  its second argument, 7. A one-argument call must instead transfer to
  the handler with a value error. Both tiers passed binding, catch and
  call tests. The hot report showed 50 executions of drive with JIT enabled.
* **Ownership (1,948 lines).** The embedding fixture constructs a boxed
  integer before evaluation and releases it after releasing the evaluation
  result. It passed. The builtin fixture uses 2^53 + 1, distinguishable
  from its rounded double, and checks exact copies, channel transfer and
  nine expected errors per iteration. Both tiers passed 873 assertions.
  These checks establish observable lifetime and value behavior on these
  paths. They cannot establish leak freedom or validate every allocation site.
