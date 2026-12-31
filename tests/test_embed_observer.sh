#!/usr/bin/env bash
# Hermetic C contract against the same runtime (including sanitizer) as the
# suite. Build only the auxiliary file target, which never relinks the CLI.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
variant=
for candidate in "$ROOT"/build/*/eigenscript; do
    if [[ "$ROOT/src/eigenscript" -ef "$candidate" ]]; then
        variant=$(basename "$(dirname "$candidate")")
        break
    fi
done
if [[ -z "$variant" ]]; then
    # No build/<variant>/eigenscript hard-links to src/eigenscript: this is the
    # build.sh layout (the linux/macos CI lanes), which compiles src/eigenscript
    # as a real file. The observer contract is variant-independent (no sanitizer
    # semantics), so build and test the release objects. On the sanitizer suite
    # the hard link above resolves to "asan" and is used instead. (#1038, mirrors
    # the embed_roads build-layout fix.)
    variant=release
    echo "observer contract: no matching CLI variant (build.sh layout); using release"
fi
make --no-print-directory -C "$ROOT" embed-observer-test "EMBED_OBSERVER_VARIANT=$variant"
unset EIGS_OBS_FORCE EIGS_TRACE EIGS_REPLAY
out=$(mktemp)
trap 'rm -f "$out"' EXIT
rc=0
EIGS_OBS_GATE_STATS=1 "$ROOT/build/$variant/test_embed_observer" > "$out" 2>&1 || rc=$?
cat "$out"
# Strict: reject sanitizer diagnostics even at rc=0. The shared classifier
# distinguishes leak/hard/none; this new harness tolerates neither kind.
source "$ROOT/tests/lsan_classify.sh"
classification=0
lsan_classify "$(cat "$out")" || classification=$?
if [[ "$rc" -ne 0 || "$classification" -ne 2 ]]; then
    exit 1
fi
grep -q '^embed observer: 51 passed, 0 failed$' "$out"
# R32-4: the entropy route's direct answer is exactly 1.
grep -q '^entropy host: DIRECT converged=1$' "$out"
grep -q '^raw host: obs_needed=1 improving=1$' "$out"
grep -q '^isolated host: DIRECT improving=1 obs_needed=1 gap=0$' "$out"
# #1114: after a closed unit the gap flag is already 1 at a DIRECT read. The
# improving answer is deliberately not pinned (documented as stale).
grep -q '^isolated gap: DIRECT improving=[01] obs_needed=0 gap=1$' "$out"
grep -q '^embed obs-gate: unobserved$' "$out"
grep -q '^obs-gate: unobserved ' "$out"
# #3416: state creation, a provider, a public arm from a worker, and a
# late callback can pin a gate without an observer word in its source.
grep -q '^obs-gate-cause: eigs_state_init_runtime, <host>$' "$out"
grep -q '^obs-gate-cause: provider source for joining_provider_module, <embed> line 1$' "$out"
grep -q '^obs-gate-cause: host callback host_reader, <host>$' "$out"
grep -q '^obs-gate-cause: concurrent execution at optional.eigs, <embed> line 2$' "$out"
grep -q '^obs-gate-cause: load depth limit (8) at optional.eigs, <embed> line 2$' "$out"
grep -q '^obs-gate-cause: shared embed evaluation, <embed>$' "$out"
# raw_compile_then_arm makes 10,000 requests on a single gate.
test "$(grep -c '^obs-gate-cause: eigs_obs_enable, ' "$out")" -eq 1
