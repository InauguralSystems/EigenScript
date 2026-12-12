# Shared by the suite and TSan. Construct the R5 integer variants from the
# float programs so the two versions use the same calls and branches.
# The caller owns the EXIT trap and calls jit_fixture_cleanup there.
jit_fixture_dir=
jit_fixture_cleanup() {
    if [ -n "$jit_fixture_dir" ]; then rm -rf "$jit_fixture_dir"; fi
}

jit_fixture_path() {
    local name="${1%.eigs}"
    JIT_FIXTURE_PATH="$TESTS_DIR/$name.eigs"
    case "$name" in *_int) ;; *) return 0 ;; esac
    if [ -z "$jit_fixture_dir" ]; then
        jit_fixture_dir=$(mktemp -d "${TMPDIR:-/tmp}/eigs-jit.XXXXXX") || return 1
    fi
    JIT_FIXTURE_PATH="$jit_fixture_dir/$name.eigs"
    # These six programs use plain double-quoted strings and only .0
    # decimals. Skip strings and comments. Reject other decimal fractions
    # or a conversion that would leave both programs identical.
    awk '
        {
            line = ""
            while (match($0, /"[^"]*"|#.*|[0-9]+[.][0-9]+/)) {
                token = substr($0, RSTART, RLENGTH)
                line = line substr($0, 1, RSTART-1)
                $0 = substr($0, RSTART + RLENGTH)
                if (token ~ /^[0-9]/) {
                    if (!sub(/[.]0$/, "", token) || $0 ~ /^[Ee]/) exit 1
                    converted++
                }
                line = line token
            }
            print line $0
        }
        END { if (!converted) exit 1 }
    ' "$TESTS_DIR/${name%_int}.eigs" > "$JIT_FIXTURE_PATH" || {
        echo "cannot construct integer twin $name" >&2
        return 1
    }
}

# A compiled-count check could come from an unrelated function or a loop.
# Read only the named function's row in EIGS_JIT_HOT (exec, jit, pct, adv).
jit_fixture_witness() {
    awk -v fn="$1" '
        $1 == fn && $2 ~ /^[1-9][0-9]*$/ && $3 == "yes" {
            # Null and boxed arguments can bail at the comparison. Require
            # progress in the entry thunk. The warm helper and hot loop
            # must get all the way through a native return.
            if (fn == "g" || fn == "required" || fn == "check")
                ok = ($5 == "RET" || $5 ~ /^[1-9][0-9]*$/)
            if (fn == "helper" || fn == "hot") ok = ($5 == "RET")
        }
        $1 == "<module>" && $9 == "yes" { module_osr = 1 }
        END { exit !(ok && (fn != "hot" || module_osr)) }
    ' || {
        echo "missing JIT witness for $1" >&2
        return 1
    }
}
