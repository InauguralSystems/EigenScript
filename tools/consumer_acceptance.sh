#!/usr/bin/env bash
# Run the acceptance command each pinned consumer uses in its own CI.
# A complete wave needs every recorded consumer, a command for each one,
# and at least one counted candidate call in every passing row.
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WERROR_FLAGS_FILE="$HERE/tools/werror_flags.txt"
. "$HERE/tools/read_werror_flags.sh" || exit 1
EXPECTED=(DeslanStudio DMG dynamics eddy eigen-edit EigenGauntlet EigenLua EigenMiniSat EigenRegex eigen-sheet liferaft ouroboros phugoid polymethod tidelog Tidepool)
# These repositories pin EigenScript but have no release acceptance command.
EXCLUDED=(EigenAttention EigenAttic iLambdaAi tmp legibility-experiment awesome-eigenscript eigs-package-template homebrew-eigenscript EigenOS)
# Declared commands, used only when a consumer's CI yields no runCmd (see
# accept_cmd_of). eigen-edit, eigen-sheet, EigenGauntlet and EigenMiniSat have
# no devcontainer runCmd in their CI, so these are their commands. EigenLua has
# none: its CI (tests.yml) yields its command, and a checkout whose CI yields
# none is UNRUNNABLE, as for any other consumer, so a failed extraction is loud.
declared_cmd() {
  case "$1" in
    eigen-edit|eigen-sheet) printf '%s' 'bash tests/test_smoke.sh' ;;
    EigenGauntlet) printf '%s' 'bash tests/run_smoke.sh' ;;
    EigenMiniSat) printf '%s' "python3 -m unittest discover -s benchmarks -p 'test_*.py' && bash tests/run_smoke.sh && bash tests/run_proof_check.sh && eigenscript minisat.eigs --proof-bench --size 1 && bash tests/run_regime_c_check.sh" ;;
    *) return 1 ;;
  esac
}
# Row budgets are release policy, not consumer input.  Keep every exception
# here so an unrecognised consumer always receives DEFAULT_ROW_BUDGET.  The
# EigenLua allowance is based on the 2026-10-28 pinned-checkout measurement:
# 1,800 s reached the warmup-pairs stage. The remaining stage caps put
# the conservative bound at 7,200 s; the 7,800 s allowance adds 10 minutes
# of release-box headroom.
declared_row_budget() {
  if [ -f "$ECO/.ca_fixture" ] && [ -f "$ECO/$1/.ca_budget" ]; then
    cat "$ECO/$1/.ca_budget"
    return 0
  fi
  case "$1" in
    EigenLua) printf '%s' 7800 ;;
    *) return 1 ;;
  esac
}
contains() { local wanted="$1" item; shift; for item in "$@"; do [ "$item" = "$wanted" ] && return 0; done; return 1; }
resolve_eco() {
  local requested="${CA_ECO:-}" common main
  if [ -z "$requested" ]; then
    common="$(git -C "$HERE" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)" || common=""
    if [ -n "$common" ] && [ "${common#/}" = "$common" ]; then common="$HERE/$common"; fi
    if [ "${common##*/}" = .git ]; then
      main="${common%/.git}"
      requested="${main%/*}"
    else
      requested="$HERE/.."
    fi
  fi
  ECO="$(cd "$requested" 2>/dev/null && pwd)" || { echo "CA_ECO is not a directory: $requested"; exit 2; }
}
pin_of() {
  local p="" f
  f="$ECO/$1/.devcontainer/Dockerfile"
  [ ! -f "$f" ] || p="$(sed -n 's/^ARG EIGS_REF=\([^ ]*\).*/\1/p' "$f" | head -1)"
  if [ -z "$p" ] && [ -d "$ECO/$1/.github/workflows" ]; then
    python3 "$HERE/tools/_consumer_workflow_pin.py" "$ECO/$1/.github/workflows"
    return $?
  fi
  printf '%s' "$p"
}
ACCEPT_CMD=""; ACCEPT_WF=""; ACCEPT_WHY=""
accept_cmd_of() {
  local r="$1" wfdir="$ECO/$1/.github/workflows" f b cmd
  local -a others=()
  ACCEPT_CMD=""; ACCEPT_WF=""; ACCEPT_WHY=""
  for b in ci.yml tests.yml test.yml; do
    f="$wfdir/$b"
    [ -f "$f" ] || continue
    if cmd="$(python3 "$HERE/tools/_extract_runcmd.py" "$f")"; then
      ACCEPT_CMD="$cmd"; ACCEPT_WF="$b"; return 0
    fi
  done
  for f in "$wfdir"/*.yml "$wfdir"/*.yaml; do
    [ -f "$f" ] || continue
    b="${f##*/}"
    case "$b" in ci.yml|tests.yml|test.yml) continue ;; esac
    if python3 "$HERE/tools/_extract_runcmd.py" "$f" >/dev/null 2>&1; then others+=("$f"); fi
  done
  if [ "${#others[@]}" -eq 1 ]; then
    ACCEPT_WF="${others[0]##*/}"
    ACCEPT_CMD="$(python3 "$HERE/tools/_extract_runcmd.py" "${others[0]}")" || return 1
    return 0
  fi
  if [ "${#others[@]}" -gt 1 ]; then ACCEPT_WHY=ambiguous-workflow; fi
  return 1
}
# Declared external tools and candidate capabilities required by real rows.
prereqs_of() {
  case "$1" in
    eddy) printf '%s' 'go java' ;;
    EigenMiniSat) printf '%s' 'drat-trim' ;;
    dynamics) printf '%s' gfx ;;
  esac
  if [ -f "$ECO/.ca_fixture" ] && [ -f "$ECO/$1/.ca_prereqs" ]; then
    printf ' '; tr '\n' ' ' < "$ECO/$1/.ca_prereqs"
  fi
}
probe_prereq() {
  local name="$1" cmd="$2" binary="$3" tools t part first api src probe_dir="" output rc
  tools="$(prereqs_of "$name")"
  # Only top-level command positions can declare these tool dependencies.
  while IFS= read -r part; do
    part="${part#"${part%%[![:space:]]*}"}"
    first="${part%%[[:space:]]*}"
    case "$first" in go|java|python3|python|make) tools="$tools $first" ;; esac
  done <<< "${cmd//&&/$'\n'}"
  for t in $tools; do
    if [ "$t" = gfx ]; then
      [ -n "${GFX:-}" ] && continue
      api="$(timeout 5 "$binary" --api --json 2>/dev/null)" || api=""
      case "$api" in *gfx_open*) ;; *) printf 'gfx-build'; return 0 ;; esac
      if [ -n "$WORK" ]; then src="$WORK/gfx_bind.eigs"
      else
        probe_dir="$(mktemp -d "${TMPDIR:-/tmp}/ca-gfx-probe.XXXXXX")" || { printf 'gfx-build'; return 0; }
        src="$probe_dir/gfx_bind.eigs"
      fi
      printf 'print of gfx_open\n' > "$src" || { [ -z "$probe_dir" ] || rm -rf "$probe_dir"; printf 'gfx-build'; return 0; }
      output="$(timeout 5 "$binary" "$src" 2>&1)" && rc=0 || rc=$?
      rm -f "$src"
      [ -z "$probe_dir" ] || rmdir "$probe_dir"
      case "$output" in *'<fn gfx_open>'*|*'<builtin>'*) [ "$rc" -eq 0 ] && continue ;; esac
      printf 'gfx-build (probe rc %s)' "$rc"; return 0
    fi
    if ! command -v "$t" >/dev/null 2>&1; then printf '%s' "$t"; return 0; fi
  done
  return 1
}

NAMES=(); PINS=(); CMDS=(); KINDS=(); WFS=(); SOURCE_COMMITS=(); SOURCE_DIRTY=(); SOURCE_INTENDED=(); SOURCE_SELECTORS=(); FLOOR_NAMES=(); GAPS=0; SCANNED=0; FLOOR=0
record_floor() {
  local f n name
  FLOOR=0; FLOOR_NAMES=()
  if [ ! -f "$ECO/.ca_fixture" ]; then
    for f in "$HERE"/reports/consumer_acceptance/*.record; do
      [ -f "$f" ] || continue
      [ -z "${FLOOR_RESET_REASON:-}" ] || [ "$f" != "$RECORD" ] || continue
      grep -q '^status=COMPLETE$' "$f" || continue
      n="$(sed -n 's/^inventory=\([0-9][0-9]*\).*$/\1/p' "$f" | tail -1)"
      [ -n "$n" ] && [ "$n" -gt "$FLOOR" ] && FLOOR="$n"
    done
  fi
  # CA_RECORD can live outside the standard reports directory.
  if [ -z "${FLOOR_RESET_REASON:-}" ] && [ -n "${RECORD:-}" ] && [ -f "$RECORD" ] && grep -q '^status=COMPLETE$' "$RECORD"; then
    n="$(sed -n 's/^inventory=\([0-9][0-9]*\).*$/\1/p' "$RECORD" | tail -1)"
    [ -n "$n" ] && [ "$n" -gt "$FLOOR" ] && FLOOR="$n"
    while IFS= read -r name; do
      [ -z "$name" ] || contains "$name" "${FLOOR_NAMES[@]}" || FLOOR_NAMES+=("$name")
    done < <(sed -n 's/^inventory_floor_name|//p' "$RECORD")
    # Compatibility with records written before named floor witnesses existed:
    # only a passing record establishes its scanned names as accepted inventory.
    if grep -q '^VERDICT: PASS$' "$RECORD"; then
      while IFS= read -r name; do
        [ -z "$name" ] || contains "$name" "${FLOOR_NAMES[@]}" || FLOOR_NAMES+=("$name")
      done < <(sed -n 's/^source|\([^|]*\)|.*$/\1/p' "$RECORD")
    fi
  fi
}
load_expected() {
  WANT=()
  if [ -f "$ECO/.ca_expected" ]; then
    local line
    while IFS= read -r line || [ -n "$line" ]; do [ -z "$line" ] || WANT+=("$line"); done < "$ECO/.ca_expected"
  elif [ ! -f "$ECO/.ca_fixture" ]; then WANT=("${EXPECTED[@]}"); fi
  for line in "${FLOOR_NAMES[@]}"; do contains "$line" "${WANT[@]}" || WANT+=("$line"); done
}
scan_inventory() {
  local d r pin cmd kind wf why e head dirty intended selector manifest="${CA_SOURCE_REFS:-}"
  NAMES=(); PINS=(); CMDS=(); KINDS=(); WFS=(); SOURCE_COMMITS=(); SOURCE_DIRTY=(); SOURCE_INTENDED=(); SOURCE_SELECTORS=(); GAPS=0; SCANNED=0
  load_expected
  for d in "$ECO"/*/; do
    [ -d "$d" ] || continue
    r="${d%/}"; r="${r##*/}"
    [ "$r" != EigenScript ] || continue
    if ! pin="$(pin_of "$r")"; then
      echo "inventory floor: workflow pin scan failed: $r"
      GAPS=$((GAPS+1))
      pin=""
    fi
    [ -n "$pin" ] || contains "$r" "${WANT[@]}" || continue
    if contains "$r" "${EXCLUDED[@]}"; then continue; fi
    kind=derived; wf=""; cmd=""; why=""; head=none; dirty=unknown; intended=none; selector=none
    if [ -f "$ECO/.ca_fixture" ] && ! git -C "$d" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
      selector="fixture:$r"; intended="$selector"; head="$selector"; dirty=not-applicable
    elif ! git -C "$d" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
      kind=UNRUNNABLE; why=source-not-git
    elif [ -z "$manifest" ] || [ ! -f "$manifest" ]; then
      head="$(git -C "$d" rev-parse HEAD 2>/dev/null || printf none)"
      [ -z "$(git -C "$d" status --porcelain --untracked-files=normal 2>/dev/null)" ] && dirty=false || dirty=true
      kind=UNRUNNABLE; why=source-selection-missing
    else
      selector="$(awk -F= -v n="$r" '$1 == n { sub(/^[^=]*=/, ""); print; exit }' "$manifest")"
      head="$(git -C "$d" rev-parse HEAD 2>/dev/null || printf none)"
      [ -z "$(git -C "$d" status --porcelain --untracked-files=normal 2>/dev/null)" ] && dirty=false || dirty=true
      if [ -z "$selector" ]; then kind=UNRUNNABLE; why=source-selection-missing
      elif ! intended="$(git -C "$d" rev-parse --verify "$selector^{commit}" 2>/dev/null)"; then kind=UNRUNNABLE; why=source-selection-invalid
      elif [ "$head" != "$intended" ]; then kind=UNRUNNABLE; why=source-mismatch
      fi
    fi
    if [ -z "$pin" ]; then
      echo "inventory floor: pin not read for declared consumer: $r"
      kind=UNRUNNABLE; why=pin-not-read; pin=unknown
    else
      SCANNED=$((SCANNED+1))
    fi
    if [ "$kind" != UNRUNNABLE ]; then
      if accept_cmd_of "$r"; then cmd="$ACCEPT_CMD"; wf="$ACCEPT_WF"
      elif [ -n "$ACCEPT_WHY" ]; then kind=UNRUNNABLE; why="$ACCEPT_WHY"
      elif [ -f "$ECO/.ca_fixture" ] && [ -f "$d/.ca_declared" ]; then
        cmd="$(cat "$d/.ca_declared")"; kind=declared
      elif cmd="$(declared_cmd "$r")"; then kind=declared
      else kind=UNRUNNABLE; why=no-acceptance-command
      fi
    fi
    if [ "$kind" = UNRUNNABLE ]; then GAPS=$((GAPS+1)); fi
    NAMES+=("$r"); PINS+=("$pin"); CMDS+=("$cmd"); KINDS+=("$kind${why:+:$why}"); WFS+=("$wf")
    SOURCE_COMMITS+=("$head"); SOURCE_DIRTY+=("$dirty"); SOURCE_INTENDED+=("$intended"); SOURCE_SELECTORS+=("$selector")
  done
  for e in "${WANT[@]}"; do
    if ! contains "$e" "${NAMES[@]}"; then
      NAMES+=("$e"); PINS+=(absent); CMDS+=(""); KINDS+=(missing-inventory); WFS+=("")
      SOURCE_COMMITS+=(absent); SOURCE_DIRTY+=(unknown); SOURCE_INTENDED+=(absent); SOURCE_SELECTORS+=(none)
      GAPS=$((GAPS+1)); echo "inventory floor: declared consumer absent: $e"
    fi
  done
  for e in "${NAMES[@]}"; do
    if [ "${#WANT[@]}" -gt 0 ] && ! contains "$e" "${WANT[@]}"; then
      GAPS=$((GAPS+1)); echo "inventory floor: undeclared consumer present: $e"
    fi
  done
  if [ "$SCANNED" -lt "$FLOOR" ]; then GAPS=$((GAPS+1)); echo "inventory floor: scanned=$SCANNED below record_floor=$FLOOR"; fi
  echo "inventory_floor expected=${#WANT[@]} scanned=$SCANNED record_floor=$FLOOR"
}
plan() {
  local name="${1:-}" i seen=0
  resolve_eco
  if [ "$#" -gt 2 ]; then echo 'usage: plan [--cmd consumer]' >&2; return 2; fi
  if [ -n "$name" ] && [ "$name" != --cmd ]; then echo 'usage: plan [--cmd consumer]' >&2; return 2; fi
  if [ "$name" = --cmd ]; then
    name="${2:-}"
    [ -n "$name" ] || { echo 'plan --cmd needs a consumer' >&2; return 2; }
    # Do not mix the inventory diagnostics with byte-exact command output.
    if [ -d "$ECO/$name" ] && { accept_cmd_of "$name" || [ -z "$ACCEPT_WHY" ]; }; then
      if [ -n "$ACCEPT_CMD" ]; then printf '%s\n' "$ACCEPT_CMD"; return 0; fi
      if [ -f "$ECO/.ca_fixture" ] && [ -f "$ECO/$name/.ca_declared" ]; then cat "$ECO/$name/.ca_declared"; return 0; fi
      if ACCEPT_CMD="$(declared_cmd "$name")"; then printf '%s\n' "$ACCEPT_CMD"; return 0; fi
    fi
    echo "UNRUNNABLE: $name" >&2; return 1
  fi
  echo 'consumer acceptance -- plan'; echo
  record_floor
  scan_inventory
  for ((i=0; i<${#NAMES[@]}; i++)); do
    if [ -z "${CMDS[i]}" ]; then echo "  UNRUNNABLE ${NAMES[i]} -- ${KINDS[i]}"
    else
      echo "  gate   ${NAMES[i]}  (${PINS[i]})"
      [ -z "${WFS[i]}" ] || echo "  workflow|${NAMES[i]}|${WFS[i]}"
    fi
    echo "  source|${NAMES[i]}|commit=${SOURCE_COMMITS[i]}|dirty=${SOURCE_DIRTY[i]}|intended=${SOURCE_INTENDED[i]}|selector=${SOURCE_SELECTORS[i]}"
    local p=""
    p="$(probe_prereq "${NAMES[i]}" "${CMDS[i]}" "$HERE/src/eigenscript")" || p=none
    echo "  prereq|${NAMES[i]}|${p:-none}"
    seen=$((seen+1))
  done
  echo "inventory=$SCANNED examined=$seen"
  if [ "$seen" -eq 0 ] || [ "$seen" -ne "${#NAMES[@]}" ] || [ "$GAPS" -ne 0 ]; then echo 'VERDICT: FAIL -- inventory or command gap'; return 1; fi
  echo "VERDICT: PASS -- $seen consumers, every one with a derived acceptance command"
}

WORK=""; RECORD=""; ACTIVE=""; SHIM=""; CALL_LOG=""; OVERLAY=""; LOG_ROOT=""; LOGS=""
RUNTIME_SLOTS=()
SELECTORS=""; SELECTOR_ENV=()
stop_row_group() {
  local pid="${ACTIVE:-}"
  [ -n "$pid" ] || return 0
  kill -TERM -- "-$pid" 2>/dev/null || kill -TERM "$pid" 2>/dev/null || true
  kill -KILL -- "-$pid" 2>/dev/null || kill -KILL "$pid" 2>/dev/null || true
  wait "$pid" 2>/dev/null || true
  ACTIVE=""
}
cleanup() { stop_row_group; [ -z "$WORK" ] || rm -rf "$WORK"; }
interrupted() {
  stop_row_group
  if [ -n "$RECORD" ]; then
    # The initial record already ends this way. Re-arm it if a write was
    # interrupted before the marker reached disk.
    if [ "$(tail -n 1 "$RECORD" 2>/dev/null)" != 'VERDICT: INCOMPLETE' ]; then
      { echo 'status=INCOMPLETE'; echo 'VERDICT: INCOMPLETE'; } >> "$RECORD" 2>/dev/null || true
    fi
  fi
  echo 'VERDICT: INCOMPLETE'
  exit 130
}
# The shim uses an absolute candidate and log path, so the consumer can change cwd.
make_shim() {
  local name="$1" target="$2" path="$SHIM/$1" qtarget qlog qname qdmg
  printf -v qtarget '%q' "$target"
  printf -v qlog '%q' "$CALL_LOG"
  printf -v qname '%q' "$name"
  printf -v qdmg '%q' "$ECO/DMG"
  cat > "$path" <<SHIM || return 1
#!/usr/bin/env bash
target=$qtarget
log=$qlog
name=$qname
# A consumer can lower RLIMIT_FSIZE below even one log line. Record each
# result in an empty file's name. Only the parent writes the combined log.
# On failure invalidate this command, without changing the child's streams.
record() {
  # Redirect the children directly. Saving the function's stderr can
  # exhaust the descriptor limit before its body even runs.
  # Use system utilities even when a consumer changes PATH. If the
  # directory no longer allows removal, flag the existing file instead.
  command -p mktemp "\$log.d/\$name|\$1|\$2.XXXXXXXX" >/dev/null 2>&1 ||
    command -p rm -f "\$log" >/dev/null 2>&1 ||
    command -p chmod u+x "\$log" >/dev/null 2>&1 || :
}
if [ "\$name" = dmg-eigenscript ]; then
  root=$qdmg
  [[ \$# == 4 && \$1 == "\$root/dmg.eigs" && \$2 == "\$root/roms/cpu_instrs.gb" &&
     \$3 == --cycles && \$4 == 260000000 ]] || { record 1 call; exit 1; }
fi
kind=probe
for arg in "\$@"; do case "\$arg" in -*) ;; *) kind=call ;; esac; done
if [ "\$target" = missing ]; then record 127 "\$kind"; exit 127; fi
rc=0
"\$target" "\$@" || rc=\$?
record "\$rc" "\$kind"
exit "\$rc"
SHIM
  chmod 755 "$path"
}
tree_of_candidate() {
  local d="$(dirname "$1")" parent fallback=""
  while :; do
    if [ -d "$d/src" ] && [ -z "$fallback" ]; then fallback="$d"; fi
    if [ -d "$d/src" ] && [ -d "$d/lib" ]; then TREE="$d"; return 0; fi
    [ "$d" != / ] || break
    parent="$(dirname "$d")"; [ "$parent" != "$d" ] || break; d="$parent"
  done
  # Minimal fixture trees can omit lib/, but the binary must still match.
  TREE="${fallback:-$(dirname "$1")}"; return 0
}
same_candidate_tree() {
  local f
  for f in "$TREE/src/eigenscript" "$TREE/build/release/eigenscript"; do
    [ -f "$f" ] || continue
    [ "$f" -ef "$candidate" ] && return 0
    [ "$(sha256sum "$f" | awk '{print $1}')" = "$CAND_SHA" ] && return 0
  done
  return 1
}
# Derive the environment variables which consumer shell entry points use as
# runtime selectors.  The spelling inventory belongs to the consumers, not to
# this harness: adding another *-BIN or *-GFX selector to a checked-out consumer
# automatically puts it under the shim boundary.  Directory variables are not
# selectors and therefore do not match the terminal role below.
derive_runtime_selectors() {
  local repo f vars=""
  for repo in "$ECO"/*/; do
    [ -d "$repo" ] || continue
    while IFS= read -r f; do
      vars="$vars
$(sed 's/#.*//' "$f" 2>/dev/null | grep -Eo '\<(EIGS|EIGENSCRIPT)(_(BIN|GFX))?\>' || true)"
    done < <(find "$repo" -path '*/.git' -prune -o -type f \( -name '*.sh' -o -name '*.bash' -o -name '*.zsh' -o -name Makefile -o -name makefile -o -name GNUmakefile \) -print)
  done
  SELECTORS="$(printf '%s\n' "$vars" | sed '/^$/d' | sort -u | paste -sd, -)"
  SELECTOR_ENV=()
  while IFS= read -r f; do
    [ -n "$f" ] || continue
    case "$f" in
      *_GFX) SELECTOR_ENV+=("$f=$SHIM/eigenscript-gfx") ;;
      *_BIN|EIGS|EIGENSCRIPT) SELECTOR_ENV+=("$f=$SHIM/eigenscript") ;;
    esac
  done < <(printf '%s\n' "$vars" | sed '/^$/d' | sort -u)
}
# A private, dereferenced copy lets consumer builds and writes stay in WORK.
# The runtime executable slots alone route to the counting shims.
overlay_runtime_slots() {
  local dir="$1" item base
  [ -d "$dir" ] || return 0
  for item in "$dir"/eigenscript*; do
    [ -e "$item" ] || [ -L "$item" ] || continue
    base="${item##*/}"
    case "$base" in
      *.*) continue ;;
      eigenscript|eigenscript-gfx|eigenscript-server|eigenscript-server-db) ;;
      eigenscript-*) [ -x "$item" ] || continue ;;
      *) continue ;;
    esac
    [ -e "$SHIM/$base" ] || make_shim "$base" missing || return 1
    rm -f "$item" || return 1
    cp "$SHIM/$base" "$item" || return 1
    RUNTIME_SLOTS+=("$item")
  done
}
build_overlay() {
  local item base name
  OVERLAY="$1"
  RUNTIME_SLOTS=()
  mkdir -p "$OVERLAY" || return 1
  if [ -d "$TREE/src" ]; then cp -rL "$TREE/src" "$OVERLAY/src" || return 1
  else mkdir -p "$OVERLAY/src" || return 1; fi
  if [ -d "$TREE/lib" ]; then cp -rL "$TREE/lib" "$OVERLAY/lib" || return 1
  else mkdir -p "$OVERLAY/lib" || return 1; fi
  # The Makefile reads support files while it is being parsed (not merely from
  # recipes), so an overlay that carries Makefile must carry tools with it.
  if [ -d "$TREE/tools" ]; then cp -rL "$TREE/tools" "$OVERLAY/tools" || return 1; fi
  for item in "$TREE"/* "$TREE"/.[!.]* "$TREE"/..?*; do
    [ -f "$item" ] || continue
    base="${item##*/}"
    cp -L "$item" "$OVERLAY/$base" || return 1
  done
  overlay_runtime_slots "$OVERLAY/src" || return 1
  overlay_runtime_slots "$OVERLAY" || return 1
  overlay_runtime_slots "$OVERLAY/lib" || return 1
  for name in eigenscript eigenscript-gfx eigenscript-server eigenscript-server-db; do
    if [ ! -e "$OVERLAY/src/$name" ]; then
      cp "$SHIM/$name" "$OVERLAY/src/$name" || return 1
      RUNTIME_SLOTS+=("$OVERLAY/src/$name")
    fi
  done
}
replaced_runtime_slot() {
  local slot base
  for slot in "${RUNTIME_SLOTS[@]}"; do
    base="${slot##*/}"
    if [ ! -f "$slot" ] || ! cmp -s "$SHIM/$base" "$slot"; then
      return 0
    fi
  done
  return 1
}
# The source scanner considers invocation sites, not prose or Dockerfile PATH lines.
unsupported_variant() {
  local repo="$1" cmd="$2" raw n f
  # stderr is not discarded: a deriver INSTRUMENT ERROR names the file and line.
  raw="$(python3 "$HERE/tools/_derive_variants.py" "$repo")" || { echo variant-derivation; return; }
  f="$WORK/command.sh"; printf '%s\n' "$cmd" > "$f"
  raw="$raw"$'\n'"$(python3 "$HERE/tools/_derive_variants.py" --shell "$f")" || { echo variant-derivation; return; }
  while IFS= read -r n; do
    case "$n" in variant\|*) n="${n#variant|}"; n="${n%%|*}" ;; *) continue ;; esac
    case "$n" in
      eigenscript) ;;
      eigenscript-gfx) [ -n "$GFX" ] || { echo "$n"; return; } ;;
      eigenscript-server) [ -n "$SERVER" ] || { echo "$n"; return; } ;;
      eigenscript-server-db) [ -n "$SERVER_DB" ] || { echo "$n"; return; } ;;
      eigenscript*) echo "$n"; return ;;
    esac
  done <<< "$raw"
}
# Shared by live rows and retained-log replay. Only status tokens at the start
# of a line count; prose such as "0 skipped" or "ok: halted-skip" does not.
consumer_skip_check() {
  local name="$1" log="$2"
  if [ ! -f "$log" ] || [ ! -r "$log" ]; then
    echo '0|skip-accounting:unreadable-log'; return 2
  fi
  if [ "$name" = DMG ]; then
    python3 "$HERE/tools/_consumer_dmg.py" "$log"
    return $?
  fi
  LC_ALL=C awk -v consumer="$name" '
    {
      line = tolower($0)
      if (line ~ /^[[:space:]]*skip([[:space:]:]|$)/) events++
    }
    END {
      count = events + 0
      reason = ""
      if (count > 0) reason = "skips:" count
      print count "|" reason
      exit (reason != "")
    }
  ' "$log"
}
# Run each command in its own bounded session. Counts accumulate in row(),
# but CALL_LOG describes only this command, including any failed calls.
run_row_command() {
  local v _rc _kind receipt
  rm -rf "$CALL_LOG.d" && mkdir "$CALL_LOG.d" && rm -f "$CALL_LOG" || { rc=1; return; }
  : > "$CALL_LOG" || { rc=1; return; }
  ( cd "$ECO/$name" && exec "${session[@]}" env PATH="$SHIM:$PATH" \
      "${SELECTOR_ENV[@]}" EIGS_DIR="$OVERLAY" EIGENSCRIPT_DIR="$OVERLAY" \
      timeout --kill-after=2s "$@" ) < /dev/null >> "$log" 2>&1 &
  ACTIVE=$!
  wait "$ACTIVE" && rc=0 || rc=$?
  stop_row_group
  if [ ! -f "$CALL_LOG" ] || [ -x "$CALL_LOG" ] || [ ! -d "$CALL_LOG.d" ]; then
    echo 'FAIL: candidate call accounting incomplete' >> "$log"
    rc=1; return
  fi
  for receipt in "$CALL_LOG.d"/*; do
    [ -f "$receipt" ] || continue
    v="${receipt##*/}"
    printf '%s\n' "${v%.*}" || { rc=1; return; }
  done > "$CALL_LOG" || { rc=1; return; }
  while IFS='|' read -r v _rc _kind; do
    if [ "$_rc" -eq 127 ]; then
      case "$v" in
        eigenscript-gfx) [ -n "$GFX" ] || missing_variant="$v" ;;
        eigenscript-server) [ -n "$SERVER" ] || missing_variant="$v" ;;
        eigenscript-server-db) [ -n "$SERVER_DB" ] || missing_variant="$v" ;;
        eigenscript*) missing_variant="$v" ;;
      esac
    fi
    [ "$_kind" = call ] || continue
    calls=$((calls+1))
    if [ "$_rc" -eq 0 ]; then ok=$((ok+1)); else fail=$((fail+1)); fi
  done < "$CALL_LOG"
}

dmg_inputs_match() {
  [ "$(sha256sum "$candidate" | awk '{print $1}')" = "$CAND_SHA" ] || return 1
  [ "$source_commit" != fixture:DMG ] || return 0
  [ "$(git -C "$ECO/DMG" rev-parse HEAD)" = "$source_commit" ] &&
    git -C "$ECO/DMG" diff --quiet "$source_commit" -- dmg.eigs roms/cpu_instrs.gb tests/run_blargg_cpu_instrs_suite.sh
}

# DMG tests/blargg_ci_skip.txt directs this separate run. Use the same
# counting shim, but require the exact aggregate ROM and cycle budget.
run_dmg_aggregate() {
  local remaining rom_call=invalid
  if ! make_shim dmg-eigenscript "$candidate" || ! dmg_inputs_match; then
    echo 'FAIL: DMG aggregate shim or input verification' >> "$log"; rc=1; return
  fi
  remaining=$((10#$row_budget - ($(date +%s) - start)))
  if [ "$remaining" -le 0 ]; then rc=124; return; fi
  run_row_command "$remaining" bash -eu -c '
    for var in "${!BLARGG_CPU_INSTRS_@}"; do unset "$var"; done
    export EIGENSCRIPT="$1" BLARGG_CPU_INSTRS_MODE=aggregate
    export BLARGG_CPU_INSTRS_AGGREGATE_TIMEOUT_SECONDS=3600
    exec bash tests/run_blargg_cpu_instrs_suite.sh
  ' _ "$SHIM/dmg-eigenscript"
  if [ "$(cat "$CALL_LOG")" = 'dmg-eigenscript|0|call' ] && dmg_inputs_match; then rom_call=ok; fi
  printf '\nCA-DMG aggregate rc=%s rom_call=%s\n' "$rc" "$rom_call" >> "$log" || rc=1
}

row() {
  local i="$1" name="${NAMES[i]}" pin="${PINS[i]}" cmd="${CMDS[i]}" kind="${KINDS[i]}" source_commit="${SOURCE_COMMITS[i]}" source_dirty="${SOURCE_DIRTY[i]}" source_intended="${SOURCE_INTENDED[i]}" source_selector="${SOURCE_SELECTORS[i]}"
  local verdict=PASS rc=- dur=0 calls=0 ok=0 fail=0 skips=0 prereq="" v log start end missing_variant="" actual mutated="" skip_result="" skip_problem="" skip_rc=0 failed_job=""
  local row_budget="$DEFAULT_ROW_BUDGET" budget_kind=default declared_budget=""
  if declared_budget="$(declared_row_budget "$name")"; then
    row_budget="$declared_budget"; budget_kind=declared
  fi
  local -a session=(setsid)
  if ! command -v setsid >/dev/null 2>&1; then
    session=(python3 -c 'import os,sys; os.setsid(); os.execvp(sys.argv[1],sys.argv[1:])')
  fi
  log="$WORK/$name.log"
  : > "$log"
  if [ "$kind" = missing-inventory ] || [ -z "$cmd" ]; then verdict=UNRUNNABLE; prereq="$kind"
  elif v="$(unsupported_variant "$ECO/$name" "$cmd")" && [ -n "$v" ]; then verdict=UNRUNNABLE; prereq="variant:$v"
  elif v="$(probe_prereq "$name" "$cmd" "$candidate")" && [ -n "$v" ]; then verdict=UNRUNNABLE; prereq="$v"
  elif ! build_overlay "$WORK/tree-$i"; then verdict=FAIL; prereq=overlay-build
  else
    start="$(date +%s)"
    run_row_command "$row_budget" bash -e -o pipefail -c "$cmd"
    if [ "$name" = DMG ]; then
      printf '\nCA-DMG primary rc=%s cand_ok=%s\n' "$rc" "$ok" >> "$log" || rc=1
      if [ "$rc" -eq 0 ] && [ -z "$missing_variant" ] && ! replaced_runtime_slot &&
          python3 "$HERE/tools/_consumer_dmg.py" "$log" --primary; then
        run_dmg_aggregate
      fi
    fi
    end="$(date +%s)"; dur=$((end-start))
    skip_result="$(consumer_skip_check "$name" "$log")" || skip_rc=$?
    [ "$skip_rc" -le 1 ] || skip_result='0|skip-accounting:reader-failed'
    IFS='|' read -r skips skip_problem <<< "${skip_result:-0|skip-accounting:reader-failed}"
    if replaced_runtime_slot; then verdict=FAIL; prereq=runtime-slot-replaced
    elif [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ]; then verdict=HANG
    elif [ -n "$missing_variant" ]; then verdict=UNRUNNABLE; prereq="variant:$missing_variant"
    elif [ "$rc" -ne 0 ]; then
      verdict=FAIL
      failed_job="$(sed -n 's/^CONSUMER_ACCEPTANCE_JOB_FAILED: //p' "$log" | tail -1)"
      [ -z "$failed_job" ] || prereq="job:$failed_job"
    elif [ "$calls" -eq 0 ]; then verdict=FAIL; prereq=UNEXERCISED
    elif [ "$ok" -eq 0 ]; then verdict=FAIL; prereq=SWALLOWED
    elif [ -n "$skip_problem" ]; then verdict=FAIL; prereq="$skip_problem"
    fi
  fi
  # Archive failure is a row result, not an early return: a COMPLETE record
  # must still contain one row for every examined consumer.
  if ! cp "$log" "$LOGS/$name.log"; then
    verdict=FAIL; prereq=log-archive
  fi
  # A consumer may write the original binary. Account for that row as a
  # failure even when its command and every counted call returned zero.
  actual="$(sha256sum "$candidate" 2>/dev/null | awk '{print $1}')" || actual=missing
  [ "$actual" = "$CAND_SHA" ] || mutated=eigenscript
  if [ -n "$GFX" ]; then
    actual="$(sha256sum "$GFX" 2>/dev/null | awk '{print $1}')" || actual=missing
    [ "$actual" = "$GFX_SHA" ] || mutated="${mutated:+$mutated,}eigenscript-gfx"
  fi
  if [ -n "$SERVER" ]; then
    actual="$(sha256sum "$SERVER" 2>/dev/null | awk '{print $1}')" || actual=missing
    [ "$actual" = "$SERVER_SHA" ] || mutated="${mutated:+$mutated,}eigenscript-server"
  fi
  if [ -n "$SERVER_DB" ]; then
    actual="$(sha256sum "$SERVER_DB" 2>/dev/null | awk '{print $1}')" || actual=missing
    [ "$actual" = "$SERVER_DB_SHA" ] || mutated="${mutated:+$mutated,}eigenscript-server-db"
  fi
  if [ -n "$mutated" ]; then verdict=FAIL; prereq="candidate-mutated:$mutated"; fi
  local line="row|$name|$pin|$verdict|$rc|$dur|cand_calls=$calls|cand_ok=$ok|cand_fail=$fail|consumer_skips=$skips|selectors_overridden=${SELECTORS:-none}"
  if [ "$name" = DMG ] && [ "$verdict" = PASS ] && [ "$skips" = 1 ]; then
    line="$line|covered_skip=cpu:cpu_instrs"
  fi
  [ -z "$prereq" ] || line="$line|prereq=$prereq"
  line="$line|source_commit=$source_commit|source_dirty=$source_dirty|source_intended=$source_intended|source_selector=$source_selector|row_budget_s=$row_budget|row_budget_kind=$budget_kind"
  echo "$line" | tee -a "$BODY"
  if [ -f "$LOGS/$name.log" ]; then
    printf 'consumer_log|%s|%s\n' "$name" "$LOGS/$name.log" >> "$BODY"
  else
    printf 'consumer_log|%s|MISSING\n' "$name" >> "$BODY"
  fi
  if [ "$verdict" != PASS ] && [ -s "$log" ]; then
    tail -n 20 "$log" | while IFS= read -r v; do printf 'log|%s|%s\n' "$name" "$v"; done >> "$BODY"
  fi
  [ "$verdict" = PASS ]
}
# Prove the supplied profile can execute its owned operations; --api also
# lists omitted names without promising callable availability.
profile_probe() {
  local binary="$1" profile="$2" src="$WORK/profile-$2.eigs" out="$WORK/profile-$2.out" rc
  cat > "$src" <<'PROBE'
r is http_route of ["GET", "/consumer-profile-probe", "probe"]
r is net_close of -1
PROBE
  if [ "$profile" = server-db ]; then printf '%s\n' 'r is db_connect of null' >> "$src"; fi
  printf '%s\n' 'print of "PROFILE_READY"' >> "$src"
  DATABASE_URL= timeout --kill-after=2s 5 "$binary" "$src" > "$out" 2>&1 && rc=0 || rc=$?
  if [ "$rc" -ne 0 ] || [ "$(cat "$out")" != PROFILE_READY ]; then
    echo "profile unavailable: $profile (probe rc=$rc): $binary"
    cat "$out"
    return 1
  fi
}
run() {
  local candidate="${1:-}" arg i examined=0 bad=0 rc version final_tmp gfx_checkout_lib gfx_prefix_lib gfx_user_lib
  GFX=""; SERVER=""; SERVER_DB=""; GFX_ROUTE=missing; FLOOR_RESET_REASON=""
  [ -n "$candidate" ] || { echo 'usage: run <tree-or-binary> [--server binary] [--server-db binary] [--gfx binary] [--reset-floor reason]'; return 2; }
  shift
  while [ "$#" -gt 0 ]; do
    case "$1" in
      --gfx) [ "$#" -ge 2 ] || return 2; GFX="$2"; GFX_ROUTE=explicit; shift 2 ;;
      --server) [ "$#" -ge 2 ] || return 2; SERVER="$2"; shift 2 ;;
      --server-db) [ "$#" -ge 2 ] || return 2; SERVER_DB="$2"; shift 2 ;;
      --reset-floor)
        [ "$#" -ge 2 ] && [ -n "$2" ] && [[ "$2" != *$'\n'* ]] || { echo '--reset-floor requires a non-empty, single-line reason'; return 2; }
        FLOOR_RESET_REASON="$2"; shift 2 ;;
      *) echo "unknown argument: $1"; return 2 ;;
    esac
  done
  resolve_eco
  if [ -d "$candidate" ]; then candidate="$candidate/src/eigenscript"; fi
  [ -f "$candidate" ] && [ -x "$candidate" ] || { echo "candidate not executable: $candidate"; return 2; }
  candidate="$(readlink -f "$candidate")" || { echo 'candidate resolution failed'; return 2; }
  for arg in "$GFX" "$SERVER" "$SERVER_DB"; do [ -z "$arg" ] || { [ -f "$arg" ] && [ -x "$arg" ]; } || { echo "variant not executable: $arg"; return 2; }; done
  [ -z "$GFX" ] || GFX="$(readlink -f "$GFX")"
  [ -z "$SERVER" ] || SERVER="$(readlink -f "$SERVER")"
  [ -z "$SERVER_DB" ] || SERVER_DB="$(readlink -f "$SERVER_DB")"
  if [ -n "$GFX" ]; then
    # Match the runtime's checkout and installed-stdlib probes. A parent lib
    # directory alone proves nothing; require the concrete math module.
    gfx_checkout_lib="$(dirname "$GFX")/../lib/math.eigs"
    gfx_prefix_lib="$(dirname "$GFX")/../lib/eigenscript/math.eigs"
    gfx_user_lib="${HOME:-}/.local/lib/eigenscript/math.eigs"
    if [ ! -f "$gfx_checkout_lib" ] && [ ! -f "$gfx_prefix_lib" ] && { [ -z "${HOME:-}" ] || [ ! -f "$gfx_user_lib" ]; }; then
      echo "gfx variant cannot resolve stdlib module: $gfx_checkout_lib or $gfx_prefix_lib or \$HOME/.local/lib/eigenscript/math.eigs"
      return 2
    fi
  fi
  DEFAULT_ROW_BUDGET="${CA_TIMEOUT:-1800}"
  case "$DEFAULT_ROW_BUDGET" in ''|*[!0-9]*|0) echo 'CA_TIMEOUT must be positive'; return 2 ;; esac
  command -v timeout >/dev/null || { echo 'timeout missing'; return 2; }
  # Output-path selection completes argument validation. Read the old floor,
  # invalidate that exact path, and install traps before any candidate hash.
  RECORD="${CA_RECORD:-$HERE/reports/consumer_acceptance/$(date -u +%F)-candidate.record}"
  LOG_ROOT="${CA_LOGS:-$RECORD.logs}"
  # CA_LOGS is a retention root. Each invocation owns a fresh child and never
  # removes or overwrites files retained there by another invocation.
  LOGS="$(mktemp -d "$LOG_ROOT/run.XXXXXX" 2>/dev/null)" || {
    mkdir -p "$LOG_ROOT" || { echo "cannot create consumer log root: $LOG_ROOT"; return 2; }
    LOGS="$(mktemp -d "$LOG_ROOT/run.XXXXXX")" || { echo "cannot create consumer log directory below: $LOG_ROOT"; return 2; }
  }
  export CA_LOG_RUN="$LOGS"
  record_floor
  {
    echo '# consumer_acceptance record'
    echo "run_id=$$"
    echo "eco_root=$ECO"
    echo "candidate_path=$candidate"
    echo 'candidate_tree=PENDING'
    echo 'candidate_tree_override=PENDING'
    echo 'candidate_version=PENDING'
    echo "candidate_gfx=${GFX:-none}"
    echo "gfx_route=$GFX_ROUTE"
    echo "candidate_server=${SERVER:-none}"
    echo "candidate_server_db=${SERVER_DB:-none}"
    echo 'candidate_sha256=PENDING'
    echo 'gfx_sha256=PENDING'
    echo 'server_sha256=PENDING'
    echo 'server_db_sha256=PENDING'
    echo "record_floor=$FLOOR"
    echo "floor_reset_reason=${FLOOR_RESET_REASON:-none}"
    echo "consumer_logs_root=$LOG_ROOT"
    echo "consumer_logs=$LOGS"
    echo 'consumer_logs_retention=run-owned; unrelated entries retained'
    echo 'inventory=PENDING'
    echo 'examined=0'
    echo 'status=INCOMPLETE'
    echo 'VERDICT: INCOMPLETE'
  } > "$RECORD" || { echo "cannot initialise record: $RECORD"; return 2; }
  trap 'interrupted' INT TERM HUP
  trap 'cleanup' EXIT
  # Resolve every intended source to an immutable commit before candidate probes
  # or consumer execution. This reads local refs only; it never fetches or moves a checkout.
  scan_inventory > "$LOGS/inventory.snapshot"
  {
    for ((i=0; i<${#NAMES[@]}; i++)); do
      echo "source|${NAMES[i]}|pin=${PINS[i]}|commit=${SOURCE_COMMITS[i]}|dirty=${SOURCE_DIRTY[i]}|intended=${SOURCE_INTENDED[i]}|selector=${SOURCE_SELECTORS[i]}"
    done
  } >> "$RECORD"
  CAND_SHA="$(sha256sum "$candidate" | awk '{print $1}')" || { echo 'cannot hash candidate'; return 2; }
  [ "${#CAND_SHA}" -eq 64 ] || { echo 'invalid candidate SHA256'; return 2; }
  if [ -n "${CA_TREE:-}" ]; then
    TREE="$(cd "$CA_TREE" && pwd)" || { echo "CA_TREE invalid: $CA_TREE"; return 2; }
    TREE_OVERRIDE=explicit
  else
    tree_of_candidate "$candidate" || { echo "candidate tree not found: $candidate"; return 2; }
    if [ -d "$TREE/src" ]; then
      same_candidate_tree || { echo "candidate tree mismatch: $TREE does not contain $candidate"; return 2; }
      TREE_OVERRIDE=none
    else TREE_OVERRIDE=standalone; fi
  fi
  GFX_SHA=none; SERVER_SHA=none; SERVER_DB_SHA=none
  if [ -n "$GFX" ]; then GFX_SHA="$(sha256sum "$GFX" | awk '{print $1}')" || { echo 'cannot hash gfx variant'; return 2; }; [ "${#GFX_SHA}" -eq 64 ] || { echo 'invalid gfx SHA256'; return 2; }; fi
  if [ -n "$SERVER" ]; then SERVER_SHA="$(sha256sum "$SERVER" | awk '{print $1}')" || { echo 'cannot hash server variant'; return 2; }; [ "${#SERVER_SHA}" -eq 64 ] || return 2; fi
  if [ -n "$SERVER_DB" ]; then SERVER_DB_SHA="$(sha256sum "$SERVER_DB" | awk '{print $1}')" || { echo 'cannot hash server-db variant'; return 2; }; [ "${#SERVER_DB_SHA}" -eq 64 ] || return 2; fi
  CAND_GIT_SHA="$(git -C "$TREE" rev-parse --short HEAD 2>/dev/null)" || CAND_GIT_SHA=none
  WORK="$(mktemp -d "${TMPDIR:-/tmp}/ca-run.XXXXXX")" || { echo 'cannot create scratch'; return 2; }
  version="$(timeout "$DEFAULT_ROW_BUDGET" "$candidate" --version 2>/dev/null)" || version=unknown
  version="${version%%$'\n'*}"
  [ -n "$version" ] || version=unknown
  # Route former gfx invocations to release only after its binding probe.
  # Preserve the explicit --gfx override for older candidates.
  if [ -z "$GFX" ] && ! probe_prereq dynamics '' "$candidate" > "$WORK/gfx-prereq"; then
    GFX="$candidate"; GFX_SHA="$CAND_SHA"; GFX_ROUTE=release
  fi
  [ -z "$SERVER" ] || profile_probe "$SERVER" server || return 2
  [ -z "$SERVER_DB" ] || profile_probe "$SERVER_DB" server-db || return 2
  SHIM="$WORK/bin"; mkdir -p "$SHIM"
  CALL_LOG="$WORK/calls"; : > "$CALL_LOG"
  make_shim eigenscript "$candidate"
  make_shim eigenscript-gfx "${GFX:-missing}"
  make_shim eigenscript-server "${SERVER:-missing}"
  make_shim eigenscript-server-db "${SERVER_DB:-missing}"
  derive_runtime_selectors
  BODY="$WORK/record-body"; : > "$BODY"
  cp "$LOGS/inventory.snapshot" "$WORK/inventory"
  cat "$WORK/inventory" | tee -a "$BODY"
  if [ "$SCANNED" -eq 0 ]; then
    echo 'consumer_acceptance: inventory examined ZERO consumers'
    return 2
  fi
  local inventory="${#NAMES[@]}"
  [ "$inventory" -ge "$FLOOR" ] || inventory="$FLOOR"
  echo "inventory=$inventory" >> "$BODY"
  if [ "$SCANNED" -eq 0 ] || [ "$GAPS" -ne 0 ]; then bad=1; fi
  for ((i=0; i<${#NAMES[@]}; i++)); do
    row "$i" || bad=1
    examined=$((examined+1))
  done
  [ "$examined" -gt 0 ] && [ "$examined" -eq "$inventory" ] || bad=1
  echo "inventory=$inventory examined=$examined" | tee -a "$BODY"
  final_tmp="$(mktemp "$RECORD.tmp.XXXXXX")" || { echo 'cannot create final record'; return 2; }
  {
    echo '# consumer_acceptance record'
    echo "run_id=$(date +%s).$$"
    echo "eco_root=$ECO"
    echo "candidate_path=$candidate"
    echo "candidate_tree=$TREE"
    echo "candidate_tree_override=$TREE_OVERRIDE"
    echo "candidate_git_sha=$CAND_GIT_SHA"
    echo "candidate_version=$version"
    echo "candidate_gfx=${GFX:-none}"
    echo "gfx_route=$GFX_ROUTE"
    echo "candidate_server=${SERVER:-none}"
    echo "candidate_server_db=${SERVER_DB:-none}"
    echo "candidate_sha256=$CAND_SHA"
    echo "gfx_sha256=$GFX_SHA"
    echo "server_sha256=$SERVER_SHA"
    echo "server_db_sha256=$SERVER_DB_SHA"
    echo "record_floor=$FLOOR"
    echo "floor_reset_reason=${FLOOR_RESET_REASON:-none}"
    echo "consumer_logs_root=$LOG_ROOT"
    echo "consumer_logs=$LOGS"
    echo 'consumer_logs_retention=run-owned; unrelated entries retained'
    echo "inventory=$inventory"
    echo "examined=$examined"
    echo 'status=COMPLETE'
    for ((i=0; i<${#WANT[@]}; i++)); do echo "inventory_floor_name|${WANT[i]}"; done
    for ((i=0; i<${#NAMES[@]}; i++)); do
      echo "source|${NAMES[i]}|pin=${PINS[i]}|commit=${SOURCE_COMMITS[i]}|dirty=${SOURCE_DIRTY[i]}|intended=${SOURCE_INTENDED[i]}|selector=${SOURCE_SELECTORS[i]}"
    done
    cat "$BODY"
    if [ "$bad" -eq 0 ]; then echo 'VERDICT: PASS'; else echo 'VERDICT: FAIL'; fi
  } > "$final_tmp" || { rm -f "$final_tmp"; echo 'cannot write final record'; return 2; }
  mv "$final_tmp" "$RECORD" || { rm -f "$final_tmp"; echo 'cannot publish final record'; return 2; }
  if [ "$bad" -eq 0 ]; then echo 'VERDICT: PASS'; rc=0
  else echo 'VERDICT: FAIL'; rc=1; fi
  return "$rc"
}

# One-time calibration against the public run mode. Every fixture is a pinned
# checkout under a private temp root; no real consumer checkout is touched.
selftest() {
  # The compiler name lives in an assignment, not in the synthetic command strings.
  ST_CC=cc
  export ST_CC
  local st_root st_eco st_record st_out st_candidate st_rc=0 st_bad=0 p tries
  st_root="$(mktemp -d "${TMPDIR:-/tmp}/ca-selftest.XXXXXX")" || return 2
  st_eco="$st_root/eco"; mkdir -p "$st_eco"
  st_candidate="$st_root/eigenscript"
  printf '#!/bin/sh\nexit 0\n' > "$st_candidate"; chmod +x "$st_candidate"
  st_record="$st_root/record"; st_out="$st_root/output"
  st_reset() {
    rm -rf "$st_eco"; mkdir -p "$st_eco"; : > "$st_eco/.ca_fixture"; rm -f "$st_record"
  }
  st_consumer() {
    local n="$1" cmd="${2:-}"
    mkdir -p "$st_eco/$n/.devcontainer"
    printf 'ARG EIGS_REF=v0.43.0\n' > "$st_eco/$n/.devcontainer/Dockerfile"
    [ -z "$cmd" ] || printf '%s\n' "$cmd" > "$st_eco/$n/.ca_declared"
  }
  st_workflow() {
    local n="$1"
    mkdir -p "$st_eco/$n/.github/workflows"
    cat > "$st_eco/$n/.github/workflows/tests.yml"
  }
  st_run() {
    : > "$st_out"; rm -f "$st_record"
    CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 \
      timeout 60 bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" > "$st_out" 2>&1
  }
  st_check() {
    local label="$1" guard="$2" pattern="$3" file="$4" line
    if [ "$st_rc" -ne 0 ] && grep -Fq "$pattern" "$file" && ! grep -Fqx 'VERDICT: PASS' "$st_record" 2>/dev/null; then
      line="$(grep -F "$pattern" "$file" | head -1)"
      printf 'plant %s check=%s RED %s\n' "$label" "$guard" "$line"
    else
      printf 'plant %s check=%s SILENT expected=%s\n' "$label" "$guard" "$pattern"
      st_bad=1
    fi
  }
  # (a) The recorded inventory names a checkout absent from disk.
  st_reset; st_consumer one 'eigenscript work.eigs'
  printf 'one\ntwo\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  st_check a inventory-floor 'declared consumer absent: two' "$st_record"
  # A workflow-only branch pin follows the repository operand of git clone.
  st_reset; st_consumer workflow_pin 'eigenscript work.eigs'
  rm "$st_eco/workflow_pin/.devcontainer/Dockerfile"
  printf 'workflow_pin\n' > "$st_eco/.ca_expected"
  st_workflow workflow_pin <<'YAML'
jobs:
  build:
    steps:
      - run: |
          git clone --branch v9.9.9 https://github.com/example/tool.git
          git clone --branch "$pin" https://github.com/InauguralSystems/EigenScript.git
          GIT_TERMINAL_PROMPT=0 git clone --single-branch --quiet --depth 1 https://github.com/InauguralSystems/EigenScript --branch phase2-consumers-3
YAML
  if CA_ECO="$st_eco" bash "$HERE/tools/consumer_acceptance.sh" plan > "$st_out" \
      && grep -Fxq '  gate   workflow_pin  (phase2-consumers-3)' "$st_out"; then
    echo 'plant a1 check=workflow-clone-pin GREEN workflow_pin=phase2-consumers-3'
  else echo 'plant a1 check=workflow-clone-pin SILENT'; st_bad=1; fi
  # The checkout still exists after its only literal EigenScript pin disappears.
  rm "$st_eco/workflow_pin/.github/workflows/tests.yml"
  st_rc=0; CA_ECO="$st_eco" bash "$HERE/tools/consumer_acceptance.sh" plan > "$st_out" || st_rc=$?
  if [ "$st_rc" -eq 1 ] && grep -Fqx 'inventory floor: pin not read for declared consumer: workflow_pin' "$st_out" \
      && ! grep -Fq 'declared consumer absent' "$st_out"; then
    echo 'plant a2 check=unread-pin RED workflow_pin=pin-not-read'
  else echo 'plant a2 check=unread-pin SILENT'; st_bad=1; fi
  # (b) A pinned checkout with no runCmd or declaration is UNRUNNABLE.
  st_reset; st_consumer no_command
  printf 'no_command\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  st_check b missing-command 'row|no_command|v0.43.0|UNRUNNABLE' "$st_record"
  # (b1) EigenLua has no declared command (#2602): a checkout whose CI carries
  # no extractable runCmd is UNRUNNABLE, so a failed extraction is never
  # replaced by a command that silently drops a gate of its CI.
  st_reset; st_consumer EigenLua
  st_rc=0; CA_ECO="$st_eco" bash "$HERE/tools/consumer_acceptance.sh" plan --cmd EigenLua > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 1 ] && [ "$(cat "$st_out")" = 'UNRUNNABLE: EigenLua' ]; then
    echo 'plant b1 check=eigenlua-no-declared-command RED UNRUNNABLE: EigenLua'
  else echo 'plant b1 check=eigenlua-no-declared-command SILENT'; st_bad=1; fi
  # (b2) Every workflow runCmd runs in order and in its own shell.
  st_reset; st_consumer multi
  st_workflow multi <<'YAML'
jobs:
  first:
    name: headless job
    steps:
      - with:
          runCmd: export CA_LEAK=bad; cd /; eigenscript first.eigs
  second:
    name: gfx job
    steps:
      - with:
          runCmd: test -z "${CA_LEAK:-}" && test "$PWD" = "$CA_EXPECT_PWD" && eigenscript second.eigs
YAML
  printf 'multi\n' > "$st_eco/.ca_expected"
  export CA_EXPECT_PWD="$st_eco/multi"
  st_rc=0; st_run || st_rc=$?
  unset CA_EXPECT_PWD
  if [ "$st_rc" -eq 0 ] && grep -Fq 'row|multi|v0.43.0|PASS|0|' "$st_record" && grep -Fq 'cand_calls=2|cand_ok=2' "$st_record"; then
    echo 'plant b2 check=multi-job-order-isolation GREEN jobs=2 calls=2'
  else echo 'plant b2 check=multi-job-order-isolation SILENT'; st_bad=1; fi
  # (b3) A failing second job turns the row red and is named in its record.
  st_reset; st_consumer multi_fail
  st_workflow multi_fail <<'YAML'
jobs:
  first:
    name: passing headless
    steps:
      - with:
          runCmd: eigenscript first.eigs
  second:
    name: failing gfx oracle
    steps:
      - with:
          runCmd: eigenscript second.eigs && false
YAML
  printf 'multi_fail\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -ne 0 ] && grep -Fq 'row|multi_fail|v0.43.0|FAIL|' "$st_record" && grep -Fq 'prereq=job:failing gfx oracle' "$st_record"; then
    echo 'plant b3 check=second-job-failure RED job=failing-gfx-oracle'
  else echo 'plant b3 check=second-job-failure SILENT'; st_bad=1; fi
  # (b4) Multiple non-standard workflow candidates remain ambiguous.
  st_reset; st_consumer ambiguous
  mkdir -p "$st_eco/ambiguous/.github/workflows"
  printf 'jobs:\n  a:\n    name: a\n    runCmd: true\n' > "$st_eco/ambiguous/.github/workflows/a.yml"
  printf 'jobs:\n  b:\n    name: b\n    runCmd: true\n' > "$st_eco/ambiguous/.github/workflows/b.yml"
  printf 'ambiguous\n' > "$st_eco/.ca_expected"
  st_rc=0; CA_ECO="$st_eco" bash "$HERE/tools/consumer_acceptance.sh" plan > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -ne 0 ] && grep -Fq 'UNRUNNABLE ambiguous -- UNRUNNABLE:ambiguous-workflow' "$st_out"; then
    echo 'plant b4 check=ambiguous-workflow RED candidates=2'
  else echo 'plant b4 check=ambiguous-workflow SILENT'; st_bad=1; fi
  # (c) Exiting zero without calling the candidate is UNEXERCISED.
  st_reset; st_consumer no_call true
  printf 'no_call\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  st_check c candidate-call-count 'cand_calls=0|cand_ok=0|cand_fail=0|consumer_skips=0|selectors_overridden=none|prereq=UNEXERCISED' "$st_record"
  # (d) timeout(1) terminates a hanging command and names HANG.
  st_reset; st_consumer hanging 'sleep 8'
  printf 'hanging\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  st_check d timeout-hang 'row|hanging|v0.43.0|HANG|124|' "$st_record"
  # (d1) A declared exception, and only that exception, gets its larger cap.
  st_reset; st_consumer EigenLua 'sleep 2; eigenscript pass.eigs'
  printf 'EigenLua\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Eq '^row\|EigenLua\|v0[.]43[.]0\|PASS\|0\|[23]\|.*\|row_budget_s=7800\|row_budget_kind=declared$' "$st_record"; then
    echo 'plant d1 check=declared-row-budget GREEN EigenLua=7800 default=1'
  else echo 'plant d1 check=declared-row-budget SILENT'; st_bad=1; fi
  # Do not wait for the real allowance to prove its edge: execute row() with a
  # self-test-only declaration while retaining the same selection path.
  st_reset; st_consumer EigenLua 'sleep 8; eigenscript late.eigs'
  printf '1\n' > "$st_eco/EigenLua/.ca_budget"
  printf 'EigenLua\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -ne 0 ] && grep -Eq '^row\|EigenLua\|v0[.]43[.]0\|HANG\|124\|.*\|row_budget_s=1\|row_budget_kind=declared$' "$st_record"; then
    echo 'plant d2 check=declared-budget-exceeded RED EigenLua=HANG'
  else echo 'plant d2 check=declared-budget-exceeded SILENT'; st_bad=1; fi
  # (e) A signal must stop the timeout and the consumer's own child.
  st_reset; st_consumer interrupted 'printf "%s\n" "$PPID" > "$CA_TIMEOUT_PID_FILE"; sleep 31 & child=$!; printf "%s\n" "$child" > "$CA_SLEEP_PID_FILE"; wait "$child"'
  printf 'interrupted\n' > "$st_eco/.ca_expected"
  local timeout_pid="" sleep_pid="" timeout_file="$st_root/timeout.pid" sleep_file="$st_root/sleep.pid" alive_timeout=0 alive_sleep=0
  st_alive() {
    local state
    case "$1" in ''|*[!0-9]*) return 1 ;; esac
    kill -0 "$1" 2>/dev/null || return 1
    state="$(ps -o stat= -p "$1" 2>/dev/null)" || return 1
    case "$state" in Z*|'') return 1 ;; *) return 0 ;; esac
  }
  rm -f "$st_record" "$timeout_file" "$sleep_file"; : > "$st_out"
  CA_TIMEOUT_PID_FILE="$timeout_file" CA_SLEEP_PID_FILE="$sleep_file" \
    CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=30 \
    bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" > "$st_out" 2>&1 &
  p=$!
  tries=0
  while { [ ! -s "$timeout_file" ] || [ ! -s "$sleep_file" ]; } && [ "$tries" -lt 200 ]; do sleep 0.02; tries=$((tries+1)); done
  [ ! -s "$timeout_file" ] || timeout_pid="$(cat "$timeout_file")"
  [ ! -s "$sleep_file" ] || sleep_pid="$(cat "$sleep_file")"
  kill -TERM "$p" 2>/dev/null || true
  tries=0
  while { st_alive "$p" || st_alive "$timeout_pid" || st_alive "$sleep_pid"; } && [ "$tries" -lt 100 ]; do sleep 0.05; tries=$((tries+1)); done
  st_alive "$timeout_pid" && alive_timeout=1
  st_alive "$sleep_pid" && alive_sleep=1
  if [ -n "$timeout_pid" ] && [ -n "$sleep_pid" ] && [ "$(tail -n 1 "$st_record" 2>/dev/null)" = 'VERDICT: INCOMPLETE' ] && [ "$alive_timeout" -eq 0 ] && [ "$alive_sleep" -eq 0 ]; then
    echo 'plant e check=interrupt-process-group RED record=INCOMPLETE timeout=dead sleep=dead'
  else echo "plant e check=interrupt-process-group SILENT timeout_alive=$alive_timeout sleep_alive=$alive_sleep"; st_bad=1; fi
  if st_alive "$p"; then kill -KILL "$p" 2>/dev/null || true; fi
  if [ "$alive_timeout" -eq 1 ] || [ "$alive_sleep" -eq 1 ]; then
    kill -TERM -- "-$timeout_pid" 2>/dev/null || true; kill -KILL -- "-$timeout_pid" 2>/dev/null || true
  fi
  wait "$p" 2>/dev/null || true
  # (f) An uncovered eigenscript* invocation is a named refusal.
  st_reset; st_consumer variant 'eigenscript-gfx work.eigs'
  printf 'variant\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  st_check f variant-set 'row|variant|v0.43.0|UNRUNNABLE|-|0|cand_calls=0|cand_ok=0|cand_fail=0|consumer_skips=0|selectors_overridden=none|prereq=variant:eigenscript-gfx' "$st_record"
  # (g) Two honest candidate calls across two pinned consumers pass.
  st_reset; st_consumer first 'eigenscript first.eigs'; st_consumer second 'eigenscript second.eigs'
  printf 'first\nsecond\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fqx 'inventory=2 examined=2' "$st_record" && grep -Fqx 'VERDICT: PASS' "$st_record" && [ "$(grep -c '^row|.*|PASS|' "$st_record")" -eq 2 ]; then
    echo 'plant g check=honest-control GREEN inventory=2 examined=2 VERDICT: PASS'
  else echo 'plant g check=honest-control SILENT'; st_bad=1; fi
  # (h) A tree-path launch is counted, and a stale tree variant is masked.
  local h_base=0 h_variant=0
  mkdir -p "$st_root/src" "$st_root/lib"
  printf '/* source */\n' > "$st_root/src/stub.c"
  printf '# library\n' > "$st_root/lib/stub.eigs"
  st_reset; st_consumer tree_base 'test -r "$EIGS_DIR/src/stub.c" && test -r "$EIGS_DIR/lib/stub.eigs" && "$EIGS_DIR/src/eigenscript" work.eigs'
  printf 'tree_base\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'row|tree_base|v0.43.0|PASS|0|' "$st_record" && grep -Fq 'cand_calls=1' "$st_record"; then h_base=1; fi
  printf '#!/bin/sh\necho stale > %q\nexit 0\n' "$st_root/stale-ran" > "$st_root/src/eigenscript-gfx"
  chmod +x "$st_root/src/eigenscript-gfx"
  st_reset; st_consumer tree_variant '"$EIGS_DIR/src/eigenscript-gfx" work.eigs'
  printf 'tree_variant\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -ne 0 ] && grep -Fq 'prereq=variant:eigenscript-gfx' "$st_record" && [ ! -e "$st_root/stale-ran" ]; then h_variant=1; fi
  if [ "$h_base" -eq 1 ] && [ "$h_variant" -eq 1 ]; then
    echo 'plant h check=tree-path-routing GREEN counted=1 missing-gfx=UNRUNNABLE stale=not-run'
  else echo "plant h check=tree-path-routing SILENT counted=$h_base missing-gfx=$h_variant"; st_bad=1; fi
  # (A) C source names beginning eigenscript stay source, in a private copy.
  printf 'int runtime_value(void);\n' > "$st_root/src/eigenscript.h"
  printf '#include "eigenscript.h"\nint runtime_value(void) { return 7; }\n' > "$st_root/src/eigenscript.c"
  st_reset; st_consumer sources '"$ST_CC" $WERROR_FLAGS -c "$EIGS_DIR/src/eigenscript.c" -o runtime.o && printf changed > "$EIGS_DIR/src/eigenscript.h" && eigenscript smoke.eigs'
  printf 'sources\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'row|sources|v0.43.0|PASS|0|' "$st_record" && grep -Fqx 'int runtime_value(void);' "$st_root/src/eigenscript.h"; then
    echo 'plant A check=private-source-copy GREEN cc=PASS source-unchanged=yes'
  else echo 'plant A check=private-source-copy SILENT'; st_bad=1; fi
  # (B) A consumer rebuild that replaces the tree-path shim is refused by name.
  printf '#!/bin/sh\ncase "$1" in regression.eigs) exit 42;; esac\nexit 0\n' > "$st_candidate"; chmod +x "$st_candidate"
  printf '#!/bin/sh\nexit 0\n' > "$st_root/rebuilt-runtime"; chmod +x "$st_root/rebuilt-runtime"
  printf 'build:\n\tcp rebuilt-runtime src/eigenscript\n' > "$st_root/Makefile"
  local before_sha after_sha
  before_sha="$(sha256sum "$st_candidate" | awk '{print $1}')"
  st_reset; st_consumer rebuild '"$EIGS_DIR/src/eigenscript" smoke.eigs && make -C "$EIGS_DIR" build && "$EIGS_DIR/src/eigenscript" regression.eigs'
  printf 'rebuild\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  after_sha="$(sha256sum "$st_candidate" | awk '{print $1}')"
  if [ "$st_rc" -ne 0 ] && grep -Fq 'row|rebuild|v0.43.0|FAIL|0|' "$st_record" && grep -Fq 'prereq=runtime-slot-replaced' "$st_record" && [ "$before_sha" = "$after_sha" ]; then
    echo 'plant B check=runtime-slot-replaced RED named-refusal=yes candidate-sha256=unchanged'
  else echo 'plant B check=private-overlay SILENT'; st_bad=1; fi
  # (C) A candidate adjacent to unrelated source cannot claim that tree.
  mkdir -p "$st_root/mismatch/src" "$st_root/mismatch/lib" "$st_root/mismatch/bin"
  cp "$st_candidate" "$st_root/mismatch/bin/candidate"
  printf '#!/bin/sh\nexit 0\n' > "$st_root/mismatch/src/eigenscript"; chmod +x "$st_root/mismatch/src/eigenscript"
  st_reset; st_consumer mismatch 'eigenscript smoke.eigs'
  st_rc=0
  CA_ECO="$st_eco" CA_RECORD="$st_record" timeout 8 bash "$HERE/tools/consumer_acceptance.sh" run "$st_root/mismatch/bin/candidate" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 2 ] && grep -Fq 'candidate tree mismatch:' "$st_out"; then
    echo 'plant C check=tree-correspondence RED candidate tree mismatch: unrelated src/eigenscript'
  else echo 'plant C check=tree-correspondence SILENT'; st_bad=1; fi
  # (D) A completed target record is a floor witness before replacement.
  st_reset; rm -f "$st_eco/.ca_fixture"
  st_consumer first 'eigenscript smoke.eigs'; st_consumer second 'eigenscript smoke.eigs'
  printf 'first\nsecond\n' > "$st_eco/.ca_expected"
  mkdir -p "$st_root/runner/tools" "$st_root/runner/reports/consumer_acceptance"
  cp "$HERE/tools/consumer_acceptance.sh" "$HERE/tools/read_werror_flags.sh" "$HERE/tools/werror_flags.txt" "$HERE/tools/_derive_variants.py" "$HERE/tools/_shell_tokens.py" "$HERE/tools/_shell_wrappers.py" "$HERE/tools/_python_execution.py" "$HERE/tools/_extract_runcmd.py" "$HERE/tools/_consumer_workflow_pin.py" "$st_root/runner/tools/"
  printf 'status=COMPLETE\ninventory=3\nexamined=3\nVERDICT: PASS\n' > "$st_record"
  st_rc=0
  CA_ECO="$st_eco" CA_TREE="$st_root" CA_RECORD="$st_record" CA_TIMEOUT=2 timeout 60 bash "$st_root/runner/tools/consumer_acceptance.sh" run "$st_candidate" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -ne 0 ] && grep -Fqx 'record_floor=3' "$st_record" && grep -Fqx 'VERDICT: FAIL' "$st_record"; then
    echo 'plant D check=record-floor-before-replacement RED record_floor=3 VERDICT: FAIL'
  else echo "plant D check=record-floor-before-replacement SILENT rc=$st_rc"; tail -8 "$st_out"; tail -8 "$st_record"; st_bad=1; fi
  # (D1) A same-path refusal must retain both the old floor and its names.
  printf 'source|a|pin=v0.43.0\nsource|b|pin=v0.43.0\nsource|c|pin=v0.43.0\ninventory=3\nstatus=COMPLETE\nVERDICT: PASS\n' > "$st_record"
  st_rc=0
  CA_ECO="$st_eco" CA_TREE="$st_root" CA_RECORD="$st_record" CA_TIMEOUT=2 timeout 60 bash "$st_root/runner/tools/consumer_acceptance.sh" run "$st_candidate" > "$st_out" 2>&1 || st_rc=$?
  local first_rc="$st_rc" first_floor first_c
  first_floor="$(sed -n 's/^inventory=\([0-9][0-9]*\).*$/\1/p' "$st_record" | tail -1)"
  first_c="$(grep -c '^inventory_floor_name|c$' "$st_record" 2>/dev/null || true)"
  st_rc=0
  CA_ECO="$st_eco" CA_TREE="$st_root" CA_RECORD="$st_record" CA_TIMEOUT=2 timeout 60 bash "$st_root/runner/tools/consumer_acceptance.sh" run "$st_candidate" > "$st_out" 2>&1 || st_rc=$?
  local second_rc="$st_rc" second_floor second_missing
  second_floor="$(sed -n 's/^inventory=\([0-9][0-9]*\).*$/\1/p' "$st_record" | tail -1)"
  second_missing=0; grep -Fq 'declared consumer absent: c' "$st_record" && second_missing=1
  : > "$st_eco/.ca_fixture"
  st_rc=0
  CA_ECO="$st_eco" CA_TREE="$st_root" CA_RECORD="$st_record" CA_TIMEOUT=2 timeout 60 bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --reset-floor 'inventory deliberately retired for self-test' > "$st_out" 2>&1 || st_rc=$?
  if [ "$first_rc" -ne 0 ] && [ "$second_rc" -ne 0 ] && [ "$st_rc" -eq 0 ] && [ "${first_floor:-0}" -ge 3 ] &&
     [ "${second_floor:-0}" -ge 3 ] && [ "$second_missing" -eq 1 ] && [ "$first_c" -gt 0 ] &&
     grep -Fqx 'floor_reset_reason=inventory deliberately retired for self-test' "$st_record"; then
    echo 'plant D1 check=same-path-floor-persistence RED runs=2 missing=c floor>=3 reset=GREEN(logged)'
  else echo "plant D1 check=same-path-floor-persistence SILENT first_rc=$first_rc second_rc=$second_rc reset_rc=$st_rc first_floor=${first_floor:-none}"; tail -12 "$st_out"; tail -12 "$st_record"; st_bad=1; fi
  # (E) A named missing capability is UNRUNNABLE before the command runs.
  st_reset; st_consumer dynamics 'eigenscript smoke.eigs'
  printf 'dynamics\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -ne 0 ] && grep -Fq 'row|dynamics|v0.43.0|UNRUNNABLE' "$st_record" && grep -Fq 'prereq=gfx-build' "$st_record"; then
    echo 'plant E check=named-prerequisite RED dynamics prereq=gfx-build'
  else echo 'plant E check=named-prerequisite SILENT'; st_bad=1; fi
  # (F) The executable location, not EIGS_DIR, resolves this candidate lib.
  printf 'CANDIDATE_MARKER\n' > "$st_root/lib/marker"
  printf '#!/bin/sh\ncase "$1" in --version) echo 0.43.0; exit 0;; esac\nbase=$(dirname "$(readlink -f "$0")")\ncat "$base/lib/marker"\n' > "$st_candidate"
  chmod +x "$st_candidate"
  st_reset; st_consumer original_path 'eigenscript smoke.eigs > actual.marker && grep -Fqx CANDIDATE_MARKER actual.marker'
  printf 'original_path\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'row|original_path|v0.43.0|PASS|0|' "$st_record"; then
    echo 'plant F check=original-executable-path GREEN candidate-lib=CANDIDATE_MARKER'
  else echo 'plant F check=original-executable-path SILENT'; st_bad=1; fi
  # (G) A consumer overwrite of the supplied binary must fail that row.
  printf '#!/bin/sh\nexit 0\n' > "$st_candidate"; chmod +x "$st_candidate"
  st_reset; st_consumer mutated 'eigenscript smoke.eigs && printf "#!/bin/sh\nexit 7\n" > "$CA_MUTATE_TARGET" && chmod +x "$CA_MUTATE_TARGET"'
  printf 'mutated\n' > "$st_eco/.ca_expected"
  export CA_MUTATE_TARGET="$st_candidate"
  st_rc=0; st_run || st_rc=$?
  unset CA_MUTATE_TARGET
  if [ "$st_rc" -ne 0 ] && grep -Fq 'row|mutated|v0.43.0|FAIL|0|' "$st_record" && grep -Fq 'prereq=candidate-mutated:eigenscript' "$st_record"; then
    echo "plant G check=candidate-mutation RED $(grep '^row|mutated|' "$st_record" | head -1)"
  else echo 'plant G check=candidate-mutation SILENT'; st_bad=1; fi
  # (H) The private overlay carries files read while parsing the Makefile.
  mkdir -p "$st_root/tools"
  printf '%s\n' '-Wall' > "$st_root/tools/werror_flags.txt"
  printf 'FLAGS := $(shell cat tools/werror_flags.txt)\nall:\n\t@test "$(FLAGS)" = "-Wall"\n' > "$st_root/Makefile"
  printf '#!/bin/sh\nexit 0\n' > "$st_candidate"; chmod +x "$st_candidate"
  st_reset; st_consumer ouroboros 'make -C "$EIGS_DIR" --no-print-directory && eigenscript smoke.eigs'
  printf 'ouroboros\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'row|ouroboros|v0.43.0|PASS|0|' "$st_record"; then
    echo 'plant H check=makefile-overlay GREEN tools/werror_flags.txt=read cand_calls=1'
  else echo "plant H check=makefile-overlay SILENT $(grep '^row|ouroboros|' "$st_record" | head -1)"; st_bad=1; fi
  # (I) Logs survive in the record's named run directory by default.
  local recorded_logs
  recorded_logs="$(sed -n 's/^consumer_logs=//p' "$st_record" | tail -1)"
  if [ -f "$recorded_logs/ouroboros.log" ]; then
    echo 'plant I check=default-consumer-logs GREEN recorded-run/ouroboros.log=present'
  else echo 'plant I check=default-consumer-logs SILENT'; st_bad=1; fi
  # (J) A gfx executable must resolve a real stdlib module, not just ../lib.
  mkdir -p "$st_root/build/gfx"
  cp "$st_candidate" "$st_root/build/gfx/eigenscript"
  mkdir -p "$st_root/build/lib"
  st_rc=0
  HOME="$st_root/home" CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --gfx "$st_root/build/gfx/eigenscript" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 2 ] && grep -Fq 'gfx variant cannot resolve stdlib module:' "$st_out"; then
    echo 'plant J check=gfx-runtime-lib RED empty=build/lib refused=yes'
  else echo 'plant J check=gfx-runtime-lib SILENT'; st_bad=1; fi
  # (K) The runtime also supports a stdlib installed below HOME.
  mkdir -p "$st_root/home/.local/lib/eigenscript"
  printf '# stdlib probe\n' > "$st_root/home/.local/lib/eigenscript/math.eigs"
  st_rc=0
  HOME="$st_root/home" CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --gfx "$st_root/build/gfx/eigenscript" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'VERDICT: PASS' "$st_record"; then
    echo 'plant K check=gfx-user-runtime-lib GREEN module=math.eigs'
  else echo 'plant K check=gfx-user-runtime-lib SILENT'; st_bad=1; fi
  # (L) Git's common directory finds the ecosystem from a nested worktree.
  local wt_main="$st_root/eco-root/EigenScript" wt="$st_root/eco-root/EigenScript/.worktrees/topic" wt_out="$st_root/worktree.out"
  mkdir -p "$wt_main/tools" "$st_root/eco-root/one/.devcontainer"
  cp "$HERE/tools/consumer_acceptance.sh" "$HERE/tools/read_werror_flags.sh" "$HERE/tools/werror_flags.txt" "$HERE/tools/_derive_variants.py" "$HERE/tools/_shell_tokens.py" "$HERE/tools/_shell_wrappers.py" "$HERE/tools/_python_execution.py" "$HERE/tools/_extract_runcmd.py" "$HERE/tools/_consumer_workflow_pin.py" "$wt_main/tools/"
  : > "$st_root/eco-root/.ca_fixture"
  printf 'ARG EIGS_REF=v0.43.0\n' > "$st_root/eco-root/one/.devcontainer/Dockerfile"
  printf 'eigenscript smoke.eigs\n' > "$st_root/eco-root/one/.ca_declared"
  git -C "$wt_main" init -q && git -C "$wt_main" add tools && git -C "$wt_main" -c user.name=test -c user.email=test@example.invalid commit -qm init
  git -C "$wt_main" worktree add -q -b topic "$wt"
  st_rc=0; bash "$wt/tools/consumer_acceptance.sh" plan > "$wt_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'inventory=1 examined=1' "$wt_out"; then
    echo 'plant L check=worktree-eco-root GREEN inventory=1 examined=1'
  else echo 'plant L check=worktree-eco-root SILENT'; st_bad=1; fi
  # (M) One row's tree-slot overwrite must not bypass the candidate in the next.
  printf '#!/bin/sh\ncase "$1" in bad.eigs) exit 42;; esac\nexit 0\n' > "$st_candidate"; chmod +x "$st_candidate"
  st_reset
  st_consumer overwrite_a 'eigenscript good.eigs && printf residue > "$EIGS_DIR/row-residue" && printf "#!/bin/sh\nexit 0\n" > "$EIGS_DIR/src/eigenscript" && chmod +x "$EIGS_DIR/src/eigenscript"'
  st_consumer overwrite_b 'eigenscript good.eigs && "$EIGS_DIR/src/eigenscript" bad.eigs'
  st_consumer overwrite_c 'test ! -e "$EIGS_DIR/row-residue" && eigenscript good.eigs && "$EIGS_DIR/src/eigenscript" good.eigs'
  printf 'overwrite_a\noverwrite_b\noverwrite_c\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -ne 0 ] \
     && grep -Eq '^row\|overwrite_a\|v0[.]43[.]0\|FAIL\|0\|.*\|prereq=runtime-slot-replaced\|source_commit=.*$' "$st_record" \
     && grep -Fq 'row|overwrite_b|v0.43.0|FAIL|42|' "$st_record" \
     && grep -Eq '^row\|overwrite_c\|v0[.]43[.]0\|PASS\|0\|[0-9]+\|cand_calls=2\|cand_ok=2\|cand_fail=0\|' "$st_record"; then
    echo 'plant M check=cross-row-overlay RED overwrite_a=FAIL(runtime-slot-replaced) overwrite_b=FAIL(rc=42) overwrite_c=PASS(calls=2,residue=absent)'
  else echo 'plant M check=cross-row-overlay SILENT overwrite reached later row'; st_bad=1; fi
  # (N) Without the overwrite, both rows use and count the supplied candidate.
  st_reset
  st_consumer clean_a 'eigenscript good.eigs'
  st_consumer clean_b 'eigenscript good.eigs && "$EIGS_DIR/src/eigenscript" good.eigs'
  printf 'clean_a\nclean_b\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && [ "$(grep -c '^row|clean_.*|PASS|' "$st_record")" -eq 2 ] && grep -Fq 'row|clean_a|v0.43.0|PASS|0|' "$st_record" && grep -Fq 'row|clean_b|v0.43.0|PASS|0|' "$st_record"; then
    echo 'plant N check=cross-row-control GREEN rows=2 candidate-calls=counted'
  else echo 'plant N check=cross-row-control SILENT'; st_bad=1; fi
  # (O) Every selector spelling found in consumer scripts is replaced by a
  # counting shim.  In particular, an inherited graphics selector must not
  # escape to a stale exit-zero runtime after a counted headless call.
  printf '#!/bin/sh\ncase "$1" in *bad.eigs) exit 42;; esac\nexit 0\n' > "$st_candidate"; chmod +x "$st_candidate"
  local selector stale_marker="$st_root/stale-ran" selector_ok=1
  printf '#!/bin/sh\necho stale-ran >> "$CA_STALE_MARKER"\nexit 0\n' > "$st_root/stale-runtime"; chmod +x "$st_root/stale-runtime"
  for selector in EIGENSCRIPT_GFX EIGENSCRIPT_BIN EIGS EIGENSCRIPT; do
    st_reset; st_consumer "selector_$selector" 'eigenscript good.eigs && bash run-selector.sh'
    printf '%s\n' '#!/bin/sh' '"${'"$selector"'}" bad.eigs' > "$st_eco/selector_$selector/run-selector.sh"
    chmod +x "$st_eco/selector_$selector/run-selector.sh"
    printf 'selector_%s\n' "$selector" > "$st_eco/.ca_expected"
    rm -f "$stale_marker"; st_rc=0
    CA_STALE_MARKER="$stale_marker" env "$selector=$st_root/stale-runtime" \
      CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 \
      timeout 60 bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" > "$st_out" 2>&1 || st_rc=$?
    if [ "$st_rc" -eq 0 ] || [ -e "$stale_marker" ] || ! grep -Fq "selectors_overridden=$selector" "$st_record"; then selector_ok=0; fi
  done
  if [ "$selector_ok" -eq 1 ]; then
    echo 'plant O check=stale-runtime-selectors RED selectors=EIGENSCRIPT,EIGENSCRIPT_BIN,EIGENSCRIPT_GFX,EIGS stale=not-run'
  else echo 'plant O check=stale-runtime-selectors SILENT'; st_bad=1; fi
  # (P) A supplied graphics variant remains usable and its call is counted.
  printf '# stdlib probe\n' > "$st_root/lib/math.eigs"
  printf '#!/bin/sh\nexit 0\n' > "$st_root/src/eigenscript-gfx"; chmod +x "$st_root/src/eigenscript-gfx"
  st_reset; st_consumer selector_gfx 'bash run-selector.sh'
  printf '%s\n' '#!/bin/sh' '"${EIGENSCRIPT_GFX}" good.eigs' > "$st_eco/selector_gfx/run-selector.sh"; chmod +x "$st_eco/selector_gfx/run-selector.sh"
  printf 'selector_gfx\n' > "$st_eco/.ca_expected"
  st_rc=0
  CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 timeout 60 \
    bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --gfx "$st_root/src/eigenscript-gfx" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'cand_calls=1|cand_ok=1' "$st_record" && grep -Fq 'selectors_overridden=EIGENSCRIPT_GFX' "$st_record"; then
    echo 'plant P check=supplied-graphics GREEN cand_calls=1 cand_ok=1'
  else echo 'plant P check=supplied-graphics SILENT'; st_bad=1; fi
  # (Q) A checkout binary resolves ../lib without any user installation.
  st_rc=0
  HOME="$st_root/empty-home" CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 \
    timeout 60 bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --gfx "$st_root/src/eigenscript-gfx" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'cand_calls=1|cand_ok=1' "$st_record"; then
    echo 'plant Q check=gfx-checkout-runtime-lib GREEN module=../lib/math.eigs home=absent'
  else echo 'plant Q check=gfx-checkout-runtime-lib SILENT'; st_bad=1; fi
  # (R) An installed prefix also resolves ../lib/eigenscript without HOME.
  mkdir -p "$st_root/prefix/bin" "$st_root/prefix/lib/eigenscript"
  printf '# stdlib probe\n' > "$st_root/prefix/lib/eigenscript/math.eigs"
  printf '#!/bin/sh\nexit 0\n' > "$st_root/prefix/bin/eigenscript-gfx"; chmod +x "$st_root/prefix/bin/eigenscript-gfx"
  st_rc=0
  HOME="$st_root/empty-home" CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 \
    timeout 60 bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --gfx "$st_root/prefix/bin/eigenscript-gfx" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'cand_calls=1|cand_ok=1' "$st_record"; then
    echo 'plant R check=gfx-prefix-runtime-lib GREEN module=../lib/eigenscript/math.eigs home=absent'
  else echo 'plant R check=gfx-prefix-runtime-lib SILENT'; st_bad=1; fi
  # (S) A hosted release routes all former gfx call forms through its shim.
  cat > "$st_candidate" <<'CANDIDATE'
#!/bin/sh
case "$1" in
  --api) echo gfx_open ;;
  *gfx_bind.eigs) echo '<builtin>' ;;
  --version) echo 0.43.0 ;;
  *) echo RELEASE ;;
esac
CANDIDATE
  chmod +x "$st_candidate"
  st_reset; st_consumer release_gfx 'test "$(eigenscript-gfx good.eigs)" = RELEASE && test "$("$EIGS_DIR/src/eigenscript-gfx" good.eigs)" = RELEASE && bash selector.sh'
  printf '%s\n' '#!/bin/sh' 'test "$("$EIGENSCRIPT_GFX" good.eigs)" = RELEASE' > "$st_eco/release_gfx/selector.sh"
  printf 'release_gfx\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fqx 'gfx_route=release' "$st_record" && grep -Fq 'cand_calls=3|cand_ok=3' "$st_record"; then
    echo 'plant S check=release-gfx-routing GREEN named=release tree=release selector=release calls=3'
  else echo 'plant S check=release-gfx-routing SILENT'; st_bad=1; fi
  # (T) Server and server-db inputs remain distinct through PATH and tree-relative invocation.
  local st_server="$st_root/server" st_server_db="$st_root/server-db"
  printf '#!/bin/sh\ncase "$1" in *profile-server.eigs) echo PROFILE_READY;; *) echo SERVER;; esac\n' > "$st_server"
  printf '#!/bin/sh\ncase "$1" in *profile-server-db.eigs) echo PROFILE_READY;; *) echo SERVER_DB;; esac\n' > "$st_server_db"
  chmod +x "$st_server" "$st_server_db"
  st_reset; st_consumer profiles 'test "$(eigenscript-server good.eigs)" = SERVER && test "$(eigenscript-server-db good.eigs)" = SERVER_DB && test "$("$EIGS_DIR/src/eigenscript-server-db" good.eigs)" = SERVER_DB'
  printf 'profiles\n' > "$st_eco/.ca_expected"
  st_rc=0
  CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 timeout 60 \
    bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --server "$st_server" --server-db "$st_server_db" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'cand_calls=3|cand_ok=3' "$st_record" && grep -Fqx "candidate_server=$st_server" "$st_record" && grep -Fqx "candidate_server_db=$st_server_db" "$st_record"; then
    echo 'plant T check=distinct-server-profiles GREEN server=SERVER db=SERVER_DB tree-db=SERVER_DB calls=3'
  else echo 'plant T check=distinct-server-profiles SILENT'; st_bad=1; fi
  # (U) A server-only input never satisfies a server-db invocation.
  st_reset; st_consumer needs_db 'eigenscript-server-db good.eigs'
  printf 'needs_db\n' > "$st_eco/.ca_expected"
  st_rc=0
  CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 timeout 60 \
    bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --server "$st_server" > "$st_out" 2>&1 || st_rc=$?
  st_check U server-db-required 'prereq=variant:eigenscript-server-db' "$st_record"
  # (V) A release passed as server fails before running any consumer.
  st_rc=0
  CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 timeout 60 \
    bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --server "$st_candidate" > "$st_out" 2>&1 || st_rc=$?
  if [ "$st_rc" -eq 2 ] && grep -Fq 'profile unavailable: server' "$st_out" && grep -Fqx 'VERDICT: INCOMPLETE' "$st_record"; then
    echo 'plant V check=profile-operation-probe RED release-as-server=refused record=INCOMPLETE'
  else echo 'plant V check=profile-operation-probe SILENT'; st_bad=1; fi
  # (W) Overwriting a server input is named and invalidates its counted row.
  st_reset; st_consumer profile_mutation 'eigenscript-server good.eigs && printf changed > "$CA_MUTATE_TARGET"'
  printf 'profile_mutation\n' > "$st_eco/.ca_expected"
  st_rc=0
  CA_MUTATE_TARGET="$st_server" CA_ECO="$st_eco" CA_RECORD="$st_record" CA_TREE="$st_root" CA_TIMEOUT=1 timeout 60 \
    bash "$HERE/tools/consumer_acceptance.sh" run "$st_candidate" --server "$st_server" > "$st_out" 2>&1 || st_rc=$?
  st_check W server-mutation 'prereq=candidate-mutated:eigenscript-server' "$st_record"
  # (X) An indented lowercase skip event is counted.
  st_reset; st_consumer skipper 'eigenscript good.eigs; printf "  skip: fixture omitted\n"'
  printf 'skipper\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  st_check X consumer-skips 'cand_calls=1|cand_ok=1|cand_fail=0|consumer_skips=1|selectors_overridden=none|prereq=skips:1' "$st_record"
  # (Y) Prose that mentions skips preserves an honest PASS.
  st_reset; st_consumer prose 'eigenscript good.eigs; printf "ok: fixture discusses skips\nSKIPPER is an identifier\n0 skipped\n"'
  printf 'prose\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Fq 'row|prose|v0.43.0|PASS|0|' "$st_record" && grep -Fq 'cand_calls=1|cand_ok=1|cand_fail=0|consumer_skips=0|' "$st_record" && grep -Fqx 'VERDICT: PASS' "$st_record"; then
    echo 'plant Y check=consumer-skip-clean GREEN consumer_skips=0 calls=1'
  else echo 'plant Y check=consumer-skip-clean SILENT'; st_bad=1; fi
  # (Z) Reusing CA_LOGS retains unrelated files while records name only their
  # own fresh run directories.
  local shared_logs="$st_root/shared-logs" first_logs second_logs
  mkdir -p "$shared_logs"; printf 'keep\n' > "$shared_logs/unrelated"
  st_reset; st_consumer retained 'eigenscript good.eigs'; printf 'retained\n' > "$st_eco/.ca_expected"
  st_rc=0; CA_LOGS="$shared_logs" st_run || st_rc=$?
  first_logs="$(sed -n 's/^consumer_logs=//p' "$st_record" | tail -1)"
  st_rc=0; CA_LOGS="$shared_logs" st_run || st_rc=$?
  second_logs="$(sed -n 's/^consumer_logs=//p' "$st_record" | tail -1)"
  if [ "$st_rc" -eq 0 ] && [ "$first_logs" != "$second_logs" ] && [ -f "$first_logs/retained.log" ] && [ -f "$second_logs/retained.log" ] && [ "$(cat "$shared_logs/unrelated")" = keep ]; then
    echo 'plant Z check=log-root-reuse GREEN runs=2 unrelated=retained records=exact'
  else echo 'plant Z check=log-root-reuse SILENT'; st_bad=1; fi
  # (AA) Destruction of the exported run directory deterministically makes
  # archival fail, but the completed record still carries the failed row.
  st_reset; st_consumer archive_fail 'eigenscript good.eigs; rm -rf "$CA_LOG_RUN"; : > "$CA_LOG_RUN"'
  printf 'archive_fail\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -ne 0 ] && grep -Fq 'row|archive_fail|v0.43.0|FAIL|0|' "$st_record" && grep -Fq 'prereq=log-archive' "$st_record" && grep -Fqx 'consumer_log|archive_fail|MISSING' "$st_record" && grep -Fqx 'status=COMPLETE' "$st_record"; then
    echo 'plant AA check=archive-failure RED row=FAIL log=MISSING record=COMPLETE'
  else echo 'plant AA check=archive-failure SILENT'; st_bad=1; fi
  # (AB) A checkout differing from its explicit selection is UNRUNNABLE.
  st_reset; st_consumer parked 'eigenscript work.eigs'
  printf 'parked\n' > "$st_eco/.ca_expected"
  ( cd "$st_eco/parked" && git init -q && git add -A && git -c user.name=t -c user.email=t@t commit -qm one &&
    git update-ref refs/remotes/origin/main HEAD && git symbolic-ref refs/remotes/origin/HEAD refs/remotes/origin/main &&
    git -c user.name=t -c user.email=t@t commit -q --allow-empty -m two ) >/dev/null 2>&1
  printf 'parked=refs/remotes/origin/main\n' > "$st_root/source-refs"
  st_rc=0; CA_SOURCE_REFS="$st_root/source-refs" st_run || st_rc=$?
  st_check AB source-mismatch 'row|parked|v0.43.0|UNRUNNABLE' "$st_record"
  if ! grep -Fq 'source-mismatch' "$st_record" 2>/dev/null; then echo 'plant AB check=source-mismatch SILENT reason'; st_bad=1; fi
  # (AC) Two commits of an ordinary git consumer produce distinct receipts.
  st_reset; st_consumer provenance 'eigenscript good.eigs'
  printf 'provenance\n' > "$st_eco/.ca_expected"
  ( cd "$st_eco/provenance" && git init -q && git add -A && git -c user.name=t -c user.email=t@t commit -qm one )
  local commit_one commit_two receipt_one receipt_two
  commit_one="$(git -C "$st_eco/provenance" rev-parse HEAD)"
  printf 'provenance=%s\n' "$commit_one" > "$st_root/source-refs"
  st_rc=0; CA_SOURCE_REFS="$st_root/source-refs" st_run || st_rc=$?
  receipt_one="$(grep '^source|provenance|' "$st_record" | head -1)"
  ( cd "$st_eco/provenance" && git -c user.name=t -c user.email=t@t commit -q --allow-empty -m two )
  commit_two="$(git -C "$st_eco/provenance" rev-parse HEAD)"
  printf 'provenance=%s\n' "$commit_two" > "$st_root/source-refs"
  st_rc=0; CA_SOURCE_REFS="$st_root/source-refs" st_run || st_rc=$?
  receipt_two="$(grep '^source|provenance|' "$st_record" | head -1)"
  if [ "$st_rc" -eq 0 ] && [ "$commit_one" != "$commit_two" ] && [ "$receipt_one" != "$receipt_two" ] && [[ "$receipt_one" == *"commit=$commit_one"* ]] && [[ "$receipt_two" == *"commit=$commit_two"* ]]; then
    echo 'plant AC check=consumer-commit-provenance GREEN commits=distinct receipts=distinct'
  else echo 'plant AC check=consumer-commit-provenance SILENT'; st_bad=1; fi
  # (AD) A consumer may limit output files and check diagnostics byte for
  # byte (EigenMiniSat, #3387). Prime the log before lowering the limits.
  # Use a native candidate so shell redirections in the test program cannot
  # consume the last descriptors. Inherited errexit must not lose failures.
  st_reset; st_consumer limited 'eigenscript prime.eigs; PATH="$PWD/local:$PATH" python3 limited.py'
  printf 'limited\n' > "$st_eco/.ca_expected"
  mkdir "$st_eco/limited/local"
  printf '#!/bin/sh\nexit 0\n' > "$st_eco/limited/local/mktemp"
  chmod +x "$st_eco/limited/local/mktemp"
  cat > "$st_eco/limited/limited.py" <<'PY'
import os
import resource
import signal
import subprocess

def limit():
    signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
    resource.setrlimit(resource.RLIMIT_FSIZE, (1, 1))
    resource.setrlimit(resource.RLIMIT_NOFILE, (5, 5))

for code in (0, 23):
    p = subprocess.run(["eigenscript", "limited.eigs", str(code)],
                       env={**os.environ, "SHELLOPTS": "errexit:pipefail"},
                       preexec_fn=limit, capture_output=True)
    if (p.returncode, p.stdout, p.stderr) != (code, b"out", b"err"):
        raise SystemExit(f"candidate result changed: {p}")
PY
  local -a st_flags
  read -r -a st_flags <<< "$WERROR_FLAGS"
  "$ST_CC" "${st_flags[@]}" -x c -o "$st_candidate" - <<'CANDIDATE' || st_bad=1
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    if (argc != 3) return 0;
    fputs("out", stdout);
    fputs("err", stderr);
    return atoi(argv[2]);
}
CANDIDATE
  st_rc=0; st_run || st_rc=$?
  if [ "$st_rc" -eq 0 ] && grep -Eq '^row\|limited\|v0[.]43[.]0\|PASS\|0\|[0-9]+\|cand_calls=3\|cand_ok=2\|cand_fail=1\|' "$st_record"; then
    echo 'plant AD check=file-size-limit GREEN exact outputs, statuses and counts'
  else echo 'plant AD check=file-size-limit SILENT'; st_bad=1; fi
  # (AE) A successful first call must not hide a later accounting failure.
  st_reset; st_consumer lost 'eigenscript prime.eigs
    receipts="$(dirname "$(command -v eigenscript)")/../calls.d"
    mv "$receipts" "$receipts.saved"
    eigenscript work.eigs 2>err
    mv "$receipts.saved" "$receipts"
    test ! -s err && touch completed'
  printf 'lost\n' > "$st_eco/.ca_expected"
  st_rc=0; st_run || st_rc=$?
  if [ -f "$st_eco/lost/completed" ]; then
    st_check AE incomplete-accounting 'row|lost|v0.43.0|FAIL|1|' "$st_record"
  else echo 'plant AE check=incomplete-accounting SILENT'; st_bad=1; fi
  rm -rf "$st_root"
  if [ "$st_bad" -eq 0 ]; then echo 'SELF-TEST: PASS'; return 0; fi
  echo 'SELF-TEST: FAIL'; return 1
}

case "${1:-plan}" in
  plan) shift 2>/dev/null || true; plan "$@" ;;
  run) shift; run "$@" ;;
  --self-test) selftest ;;
  --check-skips)
    [ "$#" -eq 3 ] || { echo 'usage: consumer_acceptance.sh --check-skips consumer logfile'; exit 2; }
    consumer_skip_check "$2" "$3" ;;
  *) echo 'usage: consumer_acceptance.sh [plan [--cmd consumer]|run candidate [--server binary] [--server-db binary] [--gfx binary] [--reset-floor reason]|--self-test|--check-skips consumer logfile]'; exit 2 ;;
esac
