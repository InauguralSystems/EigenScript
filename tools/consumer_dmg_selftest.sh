#!/usr/bin/env bash
# Exercise the public harness and replay against a private synthetic DMG.
set -euo pipefail
[ "${1:-}" = "--selftest" ] || { echo 'usage: tools/consumer_dmg_selftest.sh --selftest' >&2; exit 2; }
here="$(cd "$(dirname "$0")" && pwd)"
root="$(mktemp -d "${TMPDIR:-/tmp}/ca-dmg.XXXXXX")"
trap 'rm -rf "$root"' EXIT
export CA_ECO="$root/eco" CA_TREE="$root/tree" CA_RECORD="$root/record"
dmg="$CA_ECO/DMG"
mkdir -p "$dmg/.devcontainer" "$dmg/tests" "$CA_TREE"
: > "$CA_ECO/.ca_fixture"
echo DMG > "$CA_ECO/.ca_expected"
echo 'ARG EIGS_REF=v0.48.0' > "$dmg/.devcontainer/Dockerfile"
echo 'bash tests/ci.sh' > "$dmg/.ca_declared"
printf '#!/bin/sh\nexit 0\n' > "$root/candidate"
chmod +x "$root/candidate"
cat > "$dmg/tests/ci.sh" <<'CI'
set -eu
echo 'skip (allowlisted): cpu:cpu_instrs: run the aggregate separately'
for label in individual_{01..11} instr_timing mem_timing mem_timing_2 interrupt_time; do
  eigenscript "$label"
  budget=""
  if [[ "$label" = individual_* ]]; then budget=" budget=120000000"; fi
  echo "ok: rom=$label$budget cycles=10000008 rss_kb=7500"
done
echo 'Blargg CI gate: passed=15/15 wall=10.8s'
echo 'PASS: Blargg CI gate'
echo 'PASS: planted render fault caught'
echo 'FAIL: (plant probe, must fail) — 1/256 memory cells diverge (first: DF40+0)'
echo 'PASS: planted mem fault caught'
echo 'FAIL: (plant probe, must fail) — 1 disasm rows diverge (first: #1)'
echo 'PASS: planted disasm fault caught'
echo 'FAIL: (plant probe, must fail) — 64/24576 tile pixels diverge (first: tile 0)'
echo 'PASS: planted tiles fault caught'
echo 'FAIL: (plant probe, must fail) — 1 OAM rows diverge (first: #0)'
echo 'PASS: planted OAM fault caught'
echo 'PASS: debugger UI oracle'
case "$FAULT" in
  primary-failure) exit 17 ;;
  forged-primary) sed -n '/^CA-DMG /,$p' "$GOOD" ;;
esac
CI
cat > "$dmg/tests/run_blargg_cpu_instrs_suite.sh" <<'SUITE'
set -eu
test "$BLARGG_CPU_INSTRS_MODE" = aggregate
test "$BLARGG_CPU_INSTRS_AGGREGATE_TIMEOUT_SECONDS" = 3600
test -z "${BLARGG_CPU_INSTRS_ONLY:-}"
case "$FAULT" in
  missing-call) ;;
  wrong-rom) "$EIGENSCRIPT" "$PWD/dmg.eigs" "$PWD/other.gb" --cycles 260000000 || : ;;
  *) "$EIGENSCRIPT" "$PWD/dmg.eigs" "$PWD/roms/cpu_instrs.gb" --cycles 260000000 ;;
esac
echo 'Blargg CPU instruction suite: mode=aggregate only=<all> aggregate_cycles=260000000 aggregate_timeout=3600s individual_cycles=120000000 individual_timeout=700s max_rss=65536KB'
echo 'ok: rom=cpu_instrs budget=260000000 cycles=200000000 rss_kb=7000'
echo 'PASS: Blargg CPU instruction suite'
echo 'Mode:         aggregate'
echo 'ROMs run:     1'
echo 'Total cycles: 200000000'
echo 'Peak RSS:     7000 KB'
case "$FAULT" in
  forged-aggregate) echo 'CA-DMG aggregate rc=0 rom_call=ok' ;;
  aggregate-failure) exit 18 ;;
  timeout) sleep 30 ;;
esac
SUITE

export GOOD="$root/good" BLARGG_CPU_INSTRS_ONLY=individual_07
run() {
  local fault="$1" result="$2" rc=0
  FAULT="$fault" CA_TIMEOUT="${3:-30}" bash "$here/consumer_acceptance.sh" run "$root/candidate" > "$root/output" || rc=$?
  log="$(sed -n 's/^consumer_log|DMG|//p' "$CA_RECORD")"
  if [ ! -f "$log" ] || ! grep -Fq "row|DMG|v0.48.0|$result|" "$CA_RECORD"; then
    cat "$root/output" "$CA_RECORD"; exit 1
  fi
  if [ "$fault" = none ]; then
    test "$rc" = 0
    grep -Fq 'cand_calls=16|cand_ok=16|cand_fail=0|consumer_skips=1|' "$CA_RECORD"
    grep -Fq '|covered_skip=cpu:cpu_instrs|' "$CA_RECORD"
    cp "$log" "$GOOD"
    replay="$(bash "$here/consumer_acceptance.sh" --check-skips DMG "$GOOD")"
    test "$replay" = '1|'
  else
    test "$rc" = 1
    reject DMG "$log" 1
    if [ "$fault" = timeout ]; then grep -q '^CA-DMG aggregate rc=124 ' "$log"; fi
  fi
  echo "PASS: DMG fault=$fault verdict=$result"
}
reject() {
  local rc=0 output
  output="$(bash "$here/consumer_acceptance.sh" --check-skips "$1" "$2")" || rc=$?
  test "$rc" = 1
  test "$output" = "$3|skips:$3"
}
run none 'PASS|0'
reject other "$GOOD" 1
for edit in '/^PASS: planted mem fault caught/d' 's/planted tiles fault/planted mem fault/' \
            '/^FAIL: .*disasm rows/p' 's/1 OAM rows/1 unknown row/' '/^PASS: debugger UI oracle/d' \
            's/^PASS: planted render fault caught/FAIL: genuine error/'; do
  sed "$edit" "$GOOD" > "$root/bad"
  reject DMG "$root/bad" 1
done
echo 'PASS: replay rejects incomplete or mismatched debugger UI probes and real failures'
for edit in '/^CA-DMG primary/,$d' '/^CA-DMG aggregate/d' 's/cpu:cpu_instrs/cpu:other/' \
            's/cand_ok=15/cand_ok=14/' 's/individual_01/individual_02/' 's/passed=15/passed=14/' 's/mode=aggregate/mode=all/' \
            's/rom=cpu_instrs/rom=other/' 's/cycles=200000000/cycles=0/' 's/7000/70000/g' \
            '/^PASS: Blargg CPU/d' 's/ROMs run:     1/ROMs run:     2/' '/^ok: rom=cpu_instrs/p'; do
  sed "$edit" "$GOOD" > "$root/bad"
  reject DMG "$root/bad" 1
done
sed '/^skip /p' "$GOOD" > "$root/bad"
reject DMG "$root/bad" 2
echo 'PASS: replay rejects wrong consumer, missing or malformed coverage and extra skips'
run primary-failure 'FAIL|17'
run forged-primary 'FAIL|0'
run missing-call 'FAIL|0'
run wrong-rom 'FAIL|0'
run forged-aggregate 'FAIL|0'
run aggregate-failure 'FAIL|18'
run timeout 'HANG|124' 12
