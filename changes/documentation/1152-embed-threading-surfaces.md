- `docs/EMBEDDING.md`'s "Threading and re-entrancy" section has a body again (#1152). The #1414 removal had
  emptied it. It lists each process-wide surface that two states on two threads can reach: the trace tape, sink and
  replay state; observer history and the arming sets; `g_trace_current_line`; the source provider; the
  module-namespace table; the PRNG; the SIGPIPE disposition; and the abort flag. Each entry says whether the runtime
  locks it, keeps it per thread, or leaves the host to serialize it. It also states that a host callback may nest
  `eigs_eval_string` on its own attachment. Suite section [99zg] fails when the section is emptied, when an entry or
  its classification is missing, or when the first identifier of
  any code span in it, wrapped across lines or not, is not a word in `src/`.
  `docs/CONCURRENCY.md` now says that the `#607` lock never locks a list or dict the program shares. The TSan gate
  now runs close-while-blocked with a counted witness that two receivers are blocked in `recv`. Its emitted-JIT row
  now spawns from inside a JIT-compiled caller, and a control function of the same shape proves the native-return
  witness. No runtime behaviour changes; the witness is compiled only into the TSan builds
  (`make tsan` and the TSan HTTP server build).
