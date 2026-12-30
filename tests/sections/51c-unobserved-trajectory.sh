echo "[51c] Trajectories before the first observation (#3319)"
check_eigs_suite "fresh, reused and captured parameters" test_unobserved_trajectory.eigs "All tests passed."

# load_file would select all assignments. Compile these programs separately
# so only the bare predicate selects scratch before the first query.
traj_probe='define beside(p) as:
    local scratch is 5
    local first is trajectory of p
    local peer is scratch
    local second is trajectory of p
    return [first.since, first.entropy, (trajectory of peer).observed, second.observed, second.since, second.entropy, where is p]
print of [beside of "abc", beside of "abc"]'
traj_row='[null, 0.0, true, false, null, 0.0, 0.0]'
traj_out=$($EIGS_TMO ./eigenscript -e "$traj_probe" 2>&1); traj_rc=$?
check_program_status "parameter beside an observed local, named queries" "$traj_rc" "$traj_out" "[$traj_row, $traj_row]"
traj_out=$($EIGS_TMO ./eigenscript -e "$traj_probe
print of converged" 2>&1); traj_rc=$?
check_program_status "parameter beside an observed local, bare predicate" "$traj_rc" "$traj_out" "[$traj_row, $traj_row]"
unset traj_probe traj_row traj_out traj_rc
echo ""
