# Run the actual build/<variant> path: the src/ hard link alone hides #2822.
echo "[18f2] Variant API/lint/import library roots (#2822)"
if [ "${EIGS_ACTIVE_VARIANT_RC:-unset}" = 1 ]; then
    section_skip "src/eigenscript is a build.sh binary; make-based lanes cover variant roots"
elif [ "${EIGS_ACTIVE_VARIANT_RC:-unset}" != 0 ] || [ -z "${EIGS_ACTIVE_VARIANT:-}" ]; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: active build variant unresolved (rc=${EIGS_ACTIVE_VARIANT_RC:-unset})"
elif ! command -v python3 >/dev/null 2>&1; then
    section_skip "python3 unavailable for API JSON comparison"
else
    LIB2822_ROOT=$(cd "$TESTS_DIR/.." && pwd)
    LIB2822_BIN="$LIB2822_ROOT/build/$EIGS_ACTIVE_VARIANT/eigenscript"
    LIB2822_ALIAS="$LIB2822_ROOT/src/eigenscript"
    # /tmp is deliberately outside the checkout even if TMPDIR is inside it.
    LIB2822_DIR=$(mktemp -d /tmp/eigs_lib_index_2822.XXXXXX)
    cat > "$LIB2822_DIR/shadow.eigs" <<'EIGS'
define parse_query(qs) as:
    return qs
EIGS
    cat > "$LIB2822_DIR/import.eigs" <<'EIGS'
import http
query is http.parse_query of "hello=world"
print of query[0][1]
EIGS
    LIB2822_BASE=$(cd "$LIB2822_DIR" && $EIGS_TMO "$LIB2822_ALIAS" --api --json 2>&1); LIB2822_BASE_RC=$?
    printf '%s\n' "$LIB2822_BASE" > "$LIB2822_DIR/base.json"
    TOTAL=$((TOTAL + 1))
    if rc_ok "$LIB2822_BASE_RC" "$LIB2822_BASE" && python3 - "$LIB2822_DIR/base.json" <<'PY'
import json, sys
catalog = json.load(open(sys.argv[1]))["lib"]
assert any(f["module"] == "http" and f["name"] == "parse_query" for f in catalog), catalog
print("  baseline library functions:", len(catalog))
PY
    then
        PASS=$((PASS + 1)); echo "  PASS: src alias indexes the runtime library from an external cwd"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: src alias library baseline (rc=$LIB2822_BASE_RC)"
        printf '%s\n' "$LIB2822_BASE"
    fi

    for LIB2822_CWD in "$LIB2822_DIR" "$TESTS_DIR/sections" "$LIB2822_ROOT/build/$EIGS_ACTIVE_VARIANT"; do
        LIB2822_API=$(cd "$LIB2822_CWD" && $EIGS_TMO "$LIB2822_BIN" --api --json 2>&1); LIB2822_API_RC=$?
        printf '%s\n' "$LIB2822_API" > "$LIB2822_DIR/variant.json"
        TOTAL=$((TOTAL + 1))
        if rc_ok "$LIB2822_API_RC" "$LIB2822_API" && python3 - "$LIB2822_DIR/base.json" "$LIB2822_DIR/variant.json" <<'PY'
import json, sys
base, variant = [json.load(open(p))["lib"] for p in sys.argv[1:]]
key = lambda f: (f["module"], f["name"], f["params"])
assert base and sorted(base, key=key) == sorted(variant, key=key), (len(base), len(variant))
PY
        then
            PASS=$((PASS + 1)); echo "  PASS: variant API matches src alias from $LIB2822_CWD"
        else
            FAIL=$((FAIL + 1)); echo "  FAIL: variant API from $LIB2822_CWD (rc=$LIB2822_API_RC)"
            printf '%s\n' "$LIB2822_API"
        fi
    done

    for LIB2822_EXE in "$LIB2822_ALIAS" "$LIB2822_BIN"; do
        LIB2822_LINT=$(cd "$LIB2822_DIR" && $EIGS_TMO "$LIB2822_EXE" --lint shadow.eigs 2>&1); LIB2822_LINT_RC=$?
        TOTAL=$((TOTAL + 1))
        if rc_ok "$LIB2822_LINT_RC" "$LIB2822_LINT" &&
           grep -qF "hint[W021]: define 'parse_query' shadows lib/http.eigs 'parse_query'" <<< "$LIB2822_LINT"; then
            PASS=$((PASS + 1)); echo "  PASS: $LIB2822_EXE emits W021 for an external file"
        else
            FAIL=$((FAIL + 1)); echo "  FAIL: external W021 from $LIB2822_EXE (rc=$LIB2822_LINT_RC)"
            printf '%s\n' "$LIB2822_LINT"
        fi
    done
    LIB2822_IMPORT=$(cd "$LIB2822_DIR" && $EIGS_TMO "$LIB2822_BIN" import.eigs 2>&1); LIB2822_IMPORT_RC=$?
    TOTAL=$((TOTAL + 1))
    if rc_ok "$LIB2822_IMPORT_RC" "$LIB2822_IMPORT" && [ "$LIB2822_IMPORT" = world ]; then
        PASS=$((PASS + 1)); echo "  PASS: variant imports the indexed http module from an external cwd"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: external import (rc=$LIB2822_IMPORT_RC)"
        printf '%s\n' "$LIB2822_IMPORT"
    fi

    # A nearest project root can be many parents above the source; unrelated
    # cwd modules must not hide it when linting or importing that source.
    mkdir -p "$LIB2822_DIR/project/lib" "$LIB2822_DIR/project/a/b" "$LIB2822_DIR/hostile/lib"
    printf '{}\n' > "$LIB2822_DIR/project/eigs.json"
    cat > "$LIB2822_DIR/project/lib/root_probe_2822.eigs" <<'EIGS'
define project_probe_2822(x) as:
    return x
EIGS
    cat > "$LIB2822_DIR/hostile/lib/root_probe_2822.eigs" <<'EIGS'
define hostile_probe_2822(x) as:
    return x
EIGS
    cp "$LIB2822_DIR/project/lib/root_probe_2822.eigs" "$LIB2822_DIR/project/a/b/shadow.eigs"
    cat > "$LIB2822_DIR/project/a/b/import.eigs" <<'EIGS'
import root_probe_2822
print of (root_probe_2822.project_probe_2822 of "project")
EIGS
    LIB2822_PROJECT_API=$(cd "$LIB2822_DIR/project/a/b" && $EIGS_TMO "$LIB2822_BIN" --api --json 2>&1); LIB2822_PROJECT_API_RC=$?
    printf '%s\n' "$LIB2822_PROJECT_API" > "$LIB2822_DIR/project.json"
    TOTAL=$((TOTAL + 1))
    if rc_ok "$LIB2822_PROJECT_API_RC" "$LIB2822_PROJECT_API" && python3 - "$LIB2822_DIR/project.json" <<'PY'
import json, sys
catalog = json.load(open(sys.argv[1]))["lib"]
names = [f["name"] for f in catalog if f["module"] == "root_probe_2822"]
assert names == ["project_probe_2822"], names
PY
    then
        PASS=$((PASS + 1)); echo "  PASS: API includes the nearest project root from a nested cwd"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: nested project API (rc=$LIB2822_PROJECT_API_RC)"
        printf '%s\n' "$LIB2822_PROJECT_API"
    fi
    LIB2822_PROJECT_LINT=$(cd "$LIB2822_DIR/hostile" && $EIGS_TMO "$LIB2822_BIN" --lint "$LIB2822_DIR/project/a/b/shadow.eigs" 2>&1); LIB2822_PROJECT_LINT_RC=$?
    TOTAL=$((TOTAL + 1))
    if rc_ok "$LIB2822_PROJECT_LINT_RC" "$LIB2822_PROJECT_LINT" &&
       grep -qF "hint[W021]: define 'project_probe_2822' shadows lib/root_probe_2822.eigs" <<< "$LIB2822_PROJECT_LINT"; then
        PASS=$((PASS + 1)); echo "  PASS: W021 follows the source project root despite a hostile cwd"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: project W021 (rc=$LIB2822_PROJECT_LINT_RC)"
        printf '%s\n' "$LIB2822_PROJECT_LINT"
    fi
    ln -s "$LIB2822_DIR/project/a/b/shadow.eigs" "$LIB2822_DIR/hostile/shadow-link.eigs"
    LIB2822_SYMLINK_LINT=$(cd "$LIB2822_DIR/hostile" && $EIGS_TMO "$LIB2822_BIN" --lint shadow-link.eigs 2>&1); LIB2822_SYMLINK_LINT_RC=$?
    TOTAL=$((TOTAL + 1))
    if rc_ok "$LIB2822_SYMLINK_LINT_RC" "$LIB2822_SYMLINK_LINT" &&
       grep -qF "hint[W021]: define 'project_probe_2822' shadows lib/root_probe_2822.eigs" <<< "$LIB2822_SYMLINK_LINT"; then
        PASS=$((PASS + 1)); echo "  PASS: W021 resolves a symlink to the source project root"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: symlink project W021 (rc=$LIB2822_SYMLINK_LINT_RC)"
        printf '%s\n' "$LIB2822_SYMLINK_LINT"
    fi
    LIB2822_PROJECT_IMPORT=$(cd "$LIB2822_DIR/hostile" && $EIGS_TMO "$LIB2822_BIN" "$LIB2822_DIR/project/a/b/import.eigs" 2>&1); LIB2822_PROJECT_IMPORT_RC=$?
    TOTAL=$((TOTAL + 1))
    if rc_ok "$LIB2822_PROJECT_IMPORT_RC" "$LIB2822_PROJECT_IMPORT" && [ "$LIB2822_PROJECT_IMPORT" = project ]; then
        PASS=$((PASS + 1)); echo "  PASS: import agrees with W021 on the source project root"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: project import (rc=$LIB2822_PROJECT_IMPORT_RC)"
        printf '%s\n' "$LIB2822_PROJECT_IMPORT"
    fi
    rm -rf "$LIB2822_DIR"
fi
echo ""
