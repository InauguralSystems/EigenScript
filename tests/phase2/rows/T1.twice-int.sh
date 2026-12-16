# ROW: T1.twice-int
# ITEMS: T1
# EXPECT-RC: 0
# SHAPE: S
# WITNESS: none
# OPS: 
# TIERS: off default osr
set -eu
bin=$1
cat > p.eigs <<'EOF'
define sq(x) as:
    return x * x
x is 9007199254740993
y is sq of 94906267
print of [x, y]
EOF
"$bin" p.eigs > live.out
EIGS_TRACE=t1.tape "$bin" p.eigs > record.out
EIGS_TRACE=t2.tape "$bin" p.eigs > record2.out
# Only the private key may differ across independent recordings.
for capture in t1 t2; do
    sed -E '1s/^(V [0-9]+ [^ ]+) [0-9a-f]{32}$/\1/' "$capture.tape" > "$capture.compare"
done
cmp t1.compare t2.compare
cmp live.out record.out
cmp live.out record2.out
printf 'tapes identical except for the dictionary key\n'
EIGS_REPLAY=t1.tape EIGS_REPLAY_STRICT=1 "$bin" p.eigs > replay.out
cmp live.out replay.out
printf 'replay identical\n'
sed -n '/^A [0-9][0-9]* x=/p; /^A [0-9][0-9]* y=/p' t1.tape
