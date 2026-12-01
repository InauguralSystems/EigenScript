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

The positive producer is `numerical_grad`, so the witness remains the three
budget rows in `tests/test_sandbox_error_silence.eigs`.  Each row asserts the
observable result, not merely that an error occurred: the caught message must
be the **first** allocation refusal.  The suite section that runs the row is
`tests/sections/108a-sandbox-error-containment.sh`.

Clean control:

```text
Tests: 21 | Pass: 21 | Fail: 0
All tests passed.
```

Plant (delete `g_sandbox_error_latched = 1` from `rt_error` in
`src/eigenscript.c`) produces the specific violation:

```text
FAIL: throw after a pending refusal keeps the refusal as the caught value — expected dict, got null
(three budget rows; script summary: `Tests: 18 | Pass: 12 | Fail: 6`)
```

This falsifies the alternative explanation that the row merely observes the
sticky `sandbox_run.error` field: the assertion reads the independently caught
`result` value.
