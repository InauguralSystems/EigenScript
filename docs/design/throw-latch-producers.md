# Callback producers under a pending sandbox refusal (#2623)

## Derived population

This inventory means a synchronous builtin which accepts a callable and can
reach either the VM closure entry (`vm_execute_argc`) or the direct-builtin
entry (`eigs_call_builtin`).  `spawn` and `task_spawn` are included because
the callback is deferred through `thread_entry` and `task_start`, respectively.
The population was derived from the checkout at `b8538b1f` with:

```sh
git grep -n -E 'call_eigs_fn[(]|vm_execute_argc[(]|eigs_call_builtin[(]' -- \
  'src/builtins*.c' 'src/task.c'
git grep -n -E 'numerical_loss[(]|call_eigs_fn[(]|thread_entry|task_start|builtin_dispatch' -- \
  'src/builtins*.c' 'src/task.c'
```

Following only callers whose public entry is installed as a builtin gives:

| builtin | producer definition | route to callback entry |
|---|---|---|
| `spawn` | `src/builtins.c:4795` | `thread_entry` → `vm_execute_argc` / `eigs_call_builtin` (`src/builtins.c:4663`, `:4692`) |
| `task_spawn` | `src/builtins.c:5469` | `task_start` → VM resume / `eigs_call_builtin` (`src/task.c:630`) |
| `must_not_yield` | `src/builtins.c:5718` | `call_eigs_fn` (`src/builtins.c:5725`) |
| `sort_by` | `src/builtins.c:6413` | `call_eigs_fn` (`src/builtins.c:6428`) |
| `dispatch` | `src/builtins.c:6512` | `vm_execute_argc` / `eigs_call_builtin` (`src/builtins.c:6569`, `:6579`, `:6625`) |
| `numerical_grad` | `src/builtins_tensor.c:2062` | `numerical_loss` → `call_eigs_fn` (`src/builtins_tensor.c:1969`) |
| `numerical_grad_rows` | `src/builtins_tensor.c:2394` | `numerical_loss` → `call_eigs_fn` (`src/builtins_tensor.c:1969`) |
| `numerical_grad_cols` | `src/builtins_tensor.c:2616` | `numerical_loss` → `call_eigs_fn` (`src/builtins_tensor.c:1969`) |

Thus **examined = 8; population size = 8; 8 > 0**.  `eval`, `load_file`, and
`sandbox_run` execute supplied source rather than accepting a callback value,
so they are outside this population.

## Probe method and results

The probes use exactly the existing #2623 mechanism in
`tests/test_sandbox_error_silence.eigs`: a 20,000-element list is built inside
`sandbox_run` and the 160,088-byte gradient allocation is refused.  Each probe
has two callback forms: a user function whose first statement prints
`USER_CALLBACK_RAN`, and the builtin `throw` directly.  The latter's observable
side effect is its thrown payload: on the clean build the first-refusal latch
retains the sandbox diagnostic; with the latch assignment removed it returns
`null`, proving that `throw` ran.

A producer can only be tested *under* a pending refusal if its own synchronous
path creates a refusal and then continues to its callback.  A refusal before
the producer call is not a probe: the VM's next `CHECK_ERROR()` prevents the
producer itself from being entered.  The probes therefore also distinguish
"callback did not run" from "no pending-refusal callback edge exists".

| builtin | probe file | user callback ran | builtin callback (`throw`) ran | pasted output / finding |
|---|---|---:|---:|---|
| `spawn` | `tests/test_sandbox_error_silence.eigs` | no | no | `no synchronous pending-refusal edge (callback is on a new thread)` |
| `task_spawn` | `tests/test_sandbox_error_silence.eigs` | no | no | `no synchronous pending-refusal edge (callback starts after the builtin returns)` |
| `must_not_yield` | `tests/test_sandbox_error_silence.eigs` | no | no | `no charged allocation before call_eigs_fn` |
| `sort_by` | `tests/test_sandbox_error_silence.eigs` | no | no | `calloc pairs is not a sandbox charge; callback precedes any refusal` |
| `dispatch` | `tests/test_sandbox_error_silence.eigs` | no | no | `no charged allocation before either callback branch` |
| `numerical_grad` | `tests/test_sandbox_error_silence.eigs` | no | **yes** | clean: `sandbox memory budget exceeded (used 3145185 + 160088 > 3200000 bytes)`; plant: `null` |
| `numerical_grad_rows` | `tests/test_sandbox_error_silence.eigs` | no | no | list path checks `g_has_error` after building the gradient; buffer path did not refuse in the calibrated range |
| `numerical_grad_cols` | `tests/test_sandbox_error_silence.eigs` | no | no | list path checks `g_has_error` after building the gradient; buffer path did not refuse in the calibrated range |

For the user callback probe, stdout contained no `USER_CALLBACK_RAN`; the
printed result was:

```text
{"error": {"kind": "sandbox", "message": "sandbox memory budget exceeded (used 3145230 + 160088 > 3200000 bytes)", "line": 10, "file": "<sandbox>"}, "ok": false, "result": {"kind": "sandbox", "message": "sandbox memory budget exceeded (used 3145230 + 160088 > 3200000 bytes)", "line": 10, "file": "<sandbox>"}}
```

For direct `throw`, the clean output was:

```text
{"error": {"kind": "sandbox", "message": "sandbox memory budget exceeded (used 3145185 + 160088 > 3200000 bytes)", "line": 7, "file": "<sandbox>"}, "ok": false, "result": {"kind": "sandbox", "message": "sandbox memory budget exceeded (used 3145185 + 160088 > 3200000 bytes)", "line": 7, "file": "<sandbox>"}}
```

## Witness and plant

The positive producer is `numerical_grad`.  Section [108a] has two independent
rows at the same three budgets.  The `throw` row asserts that the caught value
is the first allocation refusal.  The byte-exact `print` row proves that
execution still reaches the loss callback after the gradient allocation is
refused: `print` receives the null loss argument and emits one `null` line per
budget.  This separates the latch behavior from callback reachability.

Clean control (after restoring both plants):

```text
[108a] sandbox_run Error Containment (#1426, #2613, #2614)
  PASS: structured sandbox errors returned with empty stderr; first C-call refusal retained
  PASS: builtin_throw latch retains its print callback witness
  PASS: host uncaught throw diagnostic remains byte-exact
  RESULTS: 4/4 passed, 0 failed, 0 skipped
```

With both issue plants (`if (0 && ...)` in `builtin_throw`, plus the early
return after `make_list(len)` in `numerical_grad`), the new row is red:

```text
[108a] sandbox_run Error Containment (#1426, #2613, #2614)
  PASS: structured sandbox errors returned with empty stderr; first C-call refusal retained
  FAIL: the builtin_throw latch row has lost its witness
  PASS: host uncaught throw diagnostic remains byte-exact
  RESULTS: 3/4 passed, 1 failed, 0 skipped
```

With only the `builtin_throw` latch disabled, the existing `throw` row is red
and the `print` witness remains green:

```text
[108a] sandbox_run Error Containment (#1426, #2613, #2614)
  FAIL: sandbox error containment (rc=1, stderr_bytes=296)
  FAIL: throw after a pending refusal keeps the refusal as the caught value — expected dict, got null
  FAIL: throw after a pending refusal keeps the refusal as the caught value — expected dict, got null
  FAIL: throw after a pending refusal keeps the refusal as the caught value — expected dict, got null
  PASS: builtin_throw latch retains its print callback witness
  PASS: host uncaught throw diagnostic remains byte-exact
  RESULTS: 3/4 passed, 1 failed, 0 skipped
```

With only the early return in `numerical_grad`, the `throw` row remains green
and the `print` witness is red:

```text
[108a] sandbox_run Error Containment (#1426, #2613, #2614)
  PASS: structured sandbox errors returned with empty stderr; first C-call refusal retained
  FAIL: the builtin_throw latch row has lost its witness
  PASS: host uncaught throw diagnostic remains byte-exact
  RESULTS: 3/4 passed, 1 failed, 0 skipped
```

The controls exclude two material alternative explanations.  The `throw` row
cannot prove callback reachability by itself because its latch plant is masked
by the early return, while the `print` row cannot prove latch behavior because
`print` does not replace the pending error.  Together they independently fail
on the two halves of the issue plant.
