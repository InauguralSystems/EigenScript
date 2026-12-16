# ROW: T1.twice-inf
# ITEMS: T1
# EXPECT-RC: 0
# SHAPE: S
# WITNESS: none
# OPS:
# TIERS: off default osr
set -eu
bin=$1
scratch=$(mktemp -d "${TMPDIR:-/tmp}/eigs-r25-tape.XXXXXX")
trap 'rm -rf "$scratch"' EXIT
cd "$scratch"
cat > p.eigs <<'EOF'
x is 1e308 * 10
y is -x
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
grep -Fx 'A 0 x=inf' t1.tape
grep -Fx 'A 0 y=-inf' t1.tape
