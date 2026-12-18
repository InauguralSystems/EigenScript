echo "[0fpc] JIT local cache survives env growth mid-thunk (#3157)"
# A thunk caches fn_env->values in %r12. A name bound by name while it runs
# (a branch-first local since #3040, a loop counter binder, a callee) can
# grow the env and move values[]; the thunk must reload %r12 after each
# such helper. PLANT: make emit_reload_env_cache return without emitting
# and the default, forced-JIT and forced-OSR rows report bad calls or hang;
# the interpreter row stays green.
check_eigs_suite "jit env cache reload: default tier" test_jit_env_cache_reload_3157.eigs "All tests passed."
EIGS_JIT_OFF=1 check_eigs_suite "jit env cache reload: interpreter tier" test_jit_env_cache_reload_3157.eigs "All tests passed."
EIGS_JIT_ENTRY_THRESHOLD=1 check_eigs_suite "jit env cache reload: forced-JIT tier" test_jit_env_cache_reload_3157.eigs "All tests passed."
EIGS_JIT_OSR_THRESHOLD=1 check_eigs_suite "jit env cache reload: forced-OSR tier" test_jit_env_cache_reload_3157.eigs "All tests passed."
EIGS_JIT_ENTRY_THRESHOLD=1 EIGS_JIT_OSR_THRESHOLD=1 check_eigs_suite "jit env cache reload: forced entry and OSR" test_jit_env_cache_reload_3157.eigs "All tests passed."
echo ""
