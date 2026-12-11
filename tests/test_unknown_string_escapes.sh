#!/usr/bin/env bash
# Exercise the same source spelling through execution and the lint frontend.
set -u
tests_dir=$(cd "$(dirname "$0")" && pwd)
EIGS=${EIGS:-$tests_dir/../src/eigenscript}
. "$tests_dir/lsan_classify.sh"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
pass=0; fail=0

check_reject() {
    local literal=$1 column=$2 message=$3 mode out rc
    printf '# escape test\nprint of %s\n' "$literal" > "$T/case.eigs"
    for mode in run lint; do
        if [ "$mode" = lint ]; then
            out=$("$EIGS" --lint "$T/case.eigs" 2>&1); rc=$?
        else
            out=$("$EIGS" "$T/case.eigs" 2>&1); rc=$?
        fi
        if [ "$rc" -eq 1 ] && [ "$(lsan_classify_name "$out")" = none ] &&
           grep -Fxq "Syntax error line 2:$column: $message" <<< "$out"; then
            printf 'PASS: %s rejects %q at 2:%d\n' "$mode" "$literal" "$column"
            pass=$((pass + 1))
        else
            printf 'FAIL: %s %q expected %s at 2:%d (rc=%s)\n%s\n' \
                "$mode" "$literal" "$message" "$column" "$rc" "$out"
            fail=$((fail + 1))
        fi
    done
}

check_accept() {
    local expression=$1 expected=$2 out rc
    printf 'print of %s\n' "$expression" > "$T/case.eigs"
    out=$("$EIGS" "$T/case.eigs" 2>&1); rc=$?
    if [ "$rc" -eq 0 ] && [ "$out" = "$expected" ]; then
        echo "PASS: $expression"
        pass=$((pass + 1))
    else
        printf 'FAIL: %s expected %q (rc=%s)\n%s\n' "$expression" "$expected" "$rc" "$out"
        fail=$((fail + 1))
    fi
}

hex="expected two hex digits after '\\x'"
unicode="expected hex digits in '\\u{...}'"
scalar="expected a Unicode scalar value in '\\u{...}'"
nul='a string cannot hold a NUL byte yet'
for prefix in '' f; do
    # One literal byte precedes the tested escape; columns are one-based.
    column=$((12 + ${#prefix}))
    check_reject "$prefix"'"x\qy"' "$column" "unknown escape '\\q'"
    check_reject "$prefix"'"a\x4"' "$column" "$hex"
    check_reject "$prefix"'"a\xg0"' "$column" "$hex"
    check_reject "$prefix"'"a\u212ab"' "$column" "$unicode"
    check_reject "$prefix"'"a\u{}"' "$column" "$unicode"
    check_reject "$prefix"'"a\u{41"' "$column" "$unicode"
    check_reject "$prefix"'"a\u{D800}"' "$column" "$scalar"
    check_reject "$prefix"'"a\u{DFFF}"' "$column" "$scalar"
    check_reject "$prefix"'"a\u{110000}"' "$column" "$scalar"
    check_reject "$prefix"'"a\u{100000041}"' "$column" "$scalar"
    check_reject "$prefix"'"a\0b"' "$column" "$nul"
    check_reject "$prefix"'"a\x00b"' "$column" "$nul"
    check_reject "$prefix"'"a\u{0}b"' "$column" "$nul"

    check_accept "$prefix"'"a\nb\tc\rd\\e\"f"' $'a\nb\tc\rd\\e"f'
    check_accept "$prefix"'"\x41\x7eF"' 'A~F'
    check_accept "$prefix"'"\\xff"' '\xff'
    check_accept "($prefix"'"\xff" == (str_from_bytes of ([255])))' true
    check_accept "$prefix"'"\u{48}\u{20AC}"' 'H€'
    check_accept "($prefix"'"\u{80}\u{10fFff}" == (str_from_bytes of ([194, 128, 244, 143, 191, 191])))' true
done

check_accept 'f"{f"\u{7B}{1}\u{7D}"}"' '{1}'
check_reject 'f"outer {f"bad \u{41"}!"' 25 "$unicode"
check_reject $'"a\\\nb"' 12 "unknown escape '\\x0a'"
check_reject $'"a\\\rb"' 12 "unknown escape '\\x0d'"
# The previous release cannot parse these spellings. Check the current
# formatter's verbatim literal and its normalization of the surrounding code.
printf '%s\n' 'print of ("a"+f"\x41da paid \u{20AC}{2}")' > "$T/format.eigs"
out=$("$EIGS" --fmt "$T/format.eigs" 2>&1); rc=$?
if [ "$rc" -eq 0 ] && [ "$out" = 'print of ("a" + f"\x41da paid \u{20AC}{2}")' ]; then
    echo "PASS: formatter preserves byte and scalar escape spellings"
    pass=$((pass + 1))
else
    printf 'FAIL: formatting numeric escapes (rc=%s)\n%s\n' "$rc" "$out"
    fail=$((fail + 1))
fi
printf 'string escape checks: pass=%d fail=%d\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
