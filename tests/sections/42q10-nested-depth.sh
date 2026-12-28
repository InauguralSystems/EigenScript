echo "[42q10] A tensor walk stops 200 levels down"
# On a 1 MiB C stack, which a spawned thread gets too: the bound has to hold on
# a small stack, not only on this machine's default one.
nested_depth_stack=$(ulimit -S -s)
ulimit -S -s 1024
check_eigs_suite "deep and self-holding lists raise value on every walk, main and spawned thread" test_nested_depth.eigs '^Tests: 133 | Pass: 133 | Fail: 0$'
ulimit -S -s "$nested_depth_stack"
echo ""
