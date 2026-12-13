# ROW: O3.ocfg-no-hlow
# ITEMS: O3
# EXPECT-RC: 0
# SHAPE: S
# WITNESS: none
# OPS:
# TIERS: off default osr trace
set -eu
bin=$1
scratch=$(mktemp -d "${TMPDIR:-/tmp}/eigs-r32-cfg.XXXXXX")
trap 'rm -rf "$scratch"' EXIT
cd "$scratch"
ulimit -c 0
cat > flat.eigs <<'EOF'
x is 1.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
print of (report of x)
EOF
cat > slow.eigs <<'EOF'
x is 1.0
n is 0
loop while n < 30:
    n is n + 1
    x is 1.0 + 0.003 / n
print of (report of x)
EOF
for program in flat slow; do
    "$bin" --lint --json "$program.eigs" > "$program.lint"
    EIGS_TRACE="$program.tape" "$bin" "$program.eigs" > "$program.record"
done
install_case() {
    name=$1
    program=$2
    printf 's 400\np x\nq\n' > commands.in
    rc=0
    { "$bin" --step "$program.tape" "$program.eigs" < commands.in > step.out; } 2> step.err || rc=$?
    label=$(sed -n '/x = /s/.*\[\([^]]*\)\].*/[\1]/p' step.out)
    printf '%s rc=%s label=%s\n' "$name" "$rc" "${label:-<missing>}"
    first=$(head -1 step.err)
    printf '%s first-stderr=%s\n' "$name" "${first:-<empty>}"
}
install_case cfg-install-flat-none flat
install_case cfg-install-slow-none slow
# R32-2: the no-record fold starts from all four compiled defaults.
cat > tiny.eigs <<'EOF'
x is 1.0
n is 0
loop while n < 30:
    n is n + 1
    x is 0.0005 + 0.0001 / n
print of (report of x)
EOF
cat > p1.eigs <<'EOF'
x is 1.0
x is 1.005
print of (report of x)
EOF
cat > p2.eigs <<'EOF'
x is 0.0
x is 0.00005
print of (report of x)
EOF
for program in tiny p1 p2; do
    "$bin" --lint --json "$program.eigs" > "$program.lint"
    EIGS_TRACE="$program.tape" "$bin" "$program.eigs" > "$program.record"
done
install_case cfg-start-tiny tiny
install_case cfg-start-p1 p1
install_case cfg-start-p2 p2

# R32-2: live string entropy, on each side of the fixed 0.1 threshold.
cat > ec_low.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    local k is 0
    loop while k < 60:
        s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
cat > ec_high.eigs <<'EOF'
define run() as:
    local s is "ab"
    local k is 0
    loop while k < 60:
        s is "ab"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
cat > es_low.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    local k is 0
    loop while k < 14:
        s is s + "aaa"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
cat > es_high.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    local k is 0
    loop while k < 14:
        s is s + "a"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
live_case() {
    name=$1
    program=$2
    "$bin" --lint --json "$program.eigs" > "$program.lint"
    rc=0
    # A live run in every tier: no tape is spliced or stepped. The trace
    # tier records it (EIGS_TRACE is inherited), so that tier's leaf
    # differential covers the entropy readers as well.
    { "$bin" "$program.eigs" > live.out; } 2> live.err || rc=$?
    last=$(tail -1 live.out)
    printf '%s rc=%s last=%s\n' "$name" "$rc" "${last:-<missing>}"
    first=$(head -1 live.err)
    printf '%s first-stderr=%s\n' "$name" "${first:-<empty>}"
}
live_case cfg-entropy-ec-low ec_low
live_case cfg-entropy-ec-high ec_high
live_case cfg-entropy-es-low es_low
live_case cfg-entropy-es-high es_high

# The entropy constant, bracketed: a one-`b` string of 78 bytes has entropy
# 0.09896 and one of 77 bytes has 0.100001. Each reader lands on opposite
# sides of 0.1 for the two, so a constant outside (0.09896, 0.100001] is red.
cat > ec_below.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    local k is 0
    loop while k < 60:
        s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
cat > ec_above.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    local k is 0
    loop while k < 60:
        s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
cat > es_below.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    local k is 0
    loop while k < 14:
        s is s + "a"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
cat > es_above.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    local k is 0
    loop while k < 14:
        s is s + "a"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
# The third reader's partial-window tail (three steps, entropy above 0.1,
# each step between dh_zero and dh_small): the label is `stable`.
cat > rp_part.eigs <<'EOF'
define run() as:
    local s is "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab"
    s is s + "a"
    s is s + "a"
    s is s + "a"
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
live_case cfg-entropy-ec-below ec_below
live_case cfg-entropy-ec-above ec_above
live_case cfg-entropy-es-below es_below
live_case cfg-entropy-es-above es_above
live_case cfg-entropy-report-partial rp_part

# R32-3: bracket the fixed defaults using relative steps (#2429). The
# first two samples set the step, then nine assignments fill the window.
# A dh_zero probe returns to its start. A dh_small probe holds its endpoint
# because a strong reversal by itself rules out stable.
step_case() {
    tail_value=$2
    if [ "${4:-}" = hold ]; then tail_value=$3; fi
    {
        printf 'x is %s\n' "$2" "$3"
        for i in 1 2 3 4 5 6 7 8 9; do
            printf 'x is %s\n' "$tail_value"
        done
        printf 'print of (report of x)\n'
    } > "$1.eigs"
    "$bin" --lint --json "$1.eigs" > "$1.lint"
    EIGS_TRACE="$1.tape" "$bin" "$1.eigs" > "$1.record"
    install_case "$1" "$1"
}

# For a rise from 1 to y, r = (y - 1) / y, so y = 1 / (1 - r).
# Use r = threshold +/- 1e-8. Below the scale floor the bump is
# r * 0.001, here with the original tighter scale margin of 2e-11.
step_case cfg-start-dh-zero-in   1.0 1.001000990990981
step_case cfg-start-dh-zero-out  1.0 1.001001011011021
step_case cfg-start-dh-small-in  1.0 1.0101009998979807 hold
step_case cfg-start-dh-small-out 1.0 1.0101010203040508 hold
step_case cfg-start-scale-in     0.0 9.999999799999999e-07
step_case cfg-start-scale-out    0.0 1.00000002e-06

# Ten repeats do not fill the window, eleven do.
cat > w10.eigs <<'EOF'
x is 1.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
print of (report of x)
EOF
cat > w11.eigs <<'EOF'
x is 1.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
x is 2.0
print of (report of x)
EOF
for program in w10 w11; do
    "$bin" --lint --json "$program.eigs" > "$program.lint"
    EIGS_TRACE="$program.tape" "$bin" "$program.eigs" > "$program.record"
done
install_case cfg-start-window-short w10
install_case cfg-start-window-full w11

# The old dzx pair varied a tape override, retired in #2915. Vary the
# initial sample by one binary64 step either side of 499.5. At 499.5
# the relative step is precisely 1 / 1000, outside the strict deadband.
step_case cfg-install-exact-below 499.50000000000006 500.0
step_case cfg-install-exact-equal 499.5              500.0
step_case cfg-install-exact-none  499.49999999999994 500.0

# R32-4: the entropy constant to 1e-8 (relative). Two strings of five and
# six letters, 5267 and 5049 bytes: entropy 0.1 - 2.8e-10 and 0.1 + 6.6e-10
# (the counts are
# the search result recorded in briefs/out/r3-2/orch-sweep/progs/tight.json).
# A reader comparing against the float 0.1f (0.1 + 1.49e-9) is red on the
# second. The margins are 1e6 times libm's last bit; a string whose entropy
# is the double 0.1 exactly would not be a portable witness (RULING R32-4).
rep() { awk -v c="$1" -v n="$2" 'BEGIN { for (i = 0; i < n; i++) printf "%s", c }'; }
under="$(rep b 33)$(rep c 16)$(rep d 1)$(rep e 6)$(rep a 5211)"
over="$(rep b 34)$(rep c 1)$(rep d 9)$(rep e 7)$(rep f 2)$(rep a 4996)"
chunk=$(rep a 150)
near_const() {
    cat > "$1.eigs" <<EOF
define run() as:
    local s is "$2"
    local k is 0
    loop while k < 14:
        s is "$2"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
}
# The growing form reaches the same final string in 14 appends of 150 `a`s;
# every entropy step is between dh_zero and dh_small (0.0025 to 0.0064).
near_grow() {
    start=$(printf '%s' "$2" | cut -c1-$((${#2} - 2100)))
    cat > "$1.eigs" <<EOF
define run() as:
    local s is "$start"
    local k is 0
    loop while k < 14:
        s is s + "$chunk"
        k is k + 1
    return classify of [trajectory of s, "entropy"]
print of (run of null)
EOF
}
near_const ec_under "$under"
near_const ec_over "$over"
near_grow es_under "$under"
near_grow es_over "$over"
live_case cfg-entropy-ec-near-below ec_under
live_case cfg-entropy-ec-near-above ec_over
live_case cfg-entropy-es-near-below es_under
live_case cfg-entropy-es-near-above es_over

# R32-5: exact equality at the entropy readers, with no string and no libm.
# `classify of [t, "entropy"]` takes a trajectory snapshot dict whose
# `entropy`, `last_entropy` and `dH` fields go straight into the slot, and
# 1 / 10 is the double 0.1 on every IEEE machine. At 0.1 the strict `<` is
# false; at the next double below it is true. The other fields are set on
# the opposite side, so a reader of the wrong field is red.
cat > dict_ec_eq.eigs <<'EOF'
t is {"kind": "trajectory", "rel": [], "raw": [], "numeric": false, "dh": [0, 0, 0, 0, 0, 0, 0, 0, 0, 0], "entropy": 1 / 10, "last_entropy": 0.05}
print of (classify of [t, "entropy"])
EOF
cat > dict_ec_lt.eigs <<'EOF'
t is {"kind": "trajectory", "rel": [], "raw": [], "numeric": false, "dh": [0, 0, 0, 0, 0, 0, 0, 0, 0, 0], "entropy": 0.09999999999999999, "last_entropy": 0.5, "dH": 0.5}
print of (classify of [t, "entropy"])
EOF
cat > dict_es_eq.eigs <<'EOF'
t is {"kind": "trajectory", "rel": [], "raw": [], "numeric": false, "dh": [-0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005], "entropy": 1 / 10, "last_entropy": 0.05}
print of (classify of [t, "entropy"])
EOF
cat > dict_es_lt.eigs <<'EOF'
t is {"kind": "trajectory", "rel": [], "raw": [], "numeric": false, "dh": [-0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005, -0.005], "entropy": 0.09999999999999999, "last_entropy": 0.5, "dH": 0.5}
print of (classify of [t, "entropy"])
EOF
live_case cfg-entropy-dict-ec-equal dict_ec_eq
live_case cfg-entropy-dict-ec-below dict_ec_lt
live_case cfg-entropy-dict-es-equal dict_es_eq
live_case cfg-entropy-dict-es-below dict_es_lt
# The builtin still reports the three constants.
printf 'print of (get_observer_thresholds of null)\n' > thresholds.eigs
live_case cfg-thresholds-builtin thresholds

# R32-5: exercise strict equality as well as both sides (+/- 1e-8).
# Below scale the denominator is 0.001. For the large trajectories,
# hold the larger endpoint fixed at 1000 or 100 and vary the start.
step_case cfg-start-zero-scale-below  0.0 9.9999e-7
step_case cfg-start-zero-scale-equal  0.0 1e-6
step_case cfg-start-zero-scale-above  0.0 1.00001e-6
step_case cfg-start-small-scale-below 0.0 9.99999e-6 hold
step_case cfg-start-small-scale-equal 0.0 1e-5 hold
step_case cfg-start-small-scale-above 0.0 1.000001e-5 hold
step_case cfg-start-zero-1000-below   999.00001 1000.0
step_case cfg-start-zero-1000-equal   999.0     1000.0
step_case cfg-start-zero-1000-above   998.99999 1000.0
step_case cfg-start-small-100-below   99.000001 100.0 hold
step_case cfg-start-small-100-equal   99.0      100.0 hold
step_case cfg-start-small-100-above   98.999999 100.0 hold
