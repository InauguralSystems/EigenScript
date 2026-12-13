# [70g1] has two closed populations. The fixed #2512 table follows.
# Operands P are the 50 in generic_ops_gen.py: every ordered pair times 17
# binary operators, plus 3 unary operators, for 42,650 cases.
# Program rows (4): P in module, function, and loop shape, strict unset/0/1,
# in four tiers (JIT off, default, hot, hot with forced OSR). Printed value,
# type, `str of`, or error kind, line, and message equal the recorded output
# from 9f2a3f20 (updated for the diagnostic float spellings in #2489).
# C rows (6): P through eigs_op_binary/eigs_op_unary against eigs_eval_string,
# strict unset/0/1, default and OSR. Value, kind and printed form, or error kind
# and the message after its first ": ", are equal.
# Section verdict: every fixed C row prints exactly examined=42650; any other count
# fails, as does a C test which does not build.
# Closed rows (claim; affected section rows): string + order, signed int %,
# list + hint, flooring int //, flooring float //, flooring float %, error line,
# exact int comparison, int/NaN !=, string ==, and bool == (program 4 each);
# VM small-int ~ (C 6); | (all 10); INT64_MIN unary -, int-zero // and %,
# VM-path integer overflow, and strict-1 NaN (program 4 each); export-path
# integer overflow (C 6); shared equality exact branch (all 10), float fallback
# (C 6), and values_equal_op bool tail (program 4); count and C-build plants
# (section FAIL); ordered string byte order (program 4), unordered ordered
# comparisons (all 10), leaf float + (program 4), and shared exact-number
# ordering (all 10). Inputs are respectively the applicable members or pairs
# of P. These are closed rows 1--24 (including 16a/b and 18a/b/c).
#
# Not claimed: values/sizes/nesting outside P (including negative distinct-int
# pairs with one double value); the VM small-int ~ arm (program rows do not
# reach it); non-make suite lanes; independence where C rows compare shared
# code with itself; NaN sign/payload; whether C "OSR" compiles; direct-export
# error line, math_flags, invalid op, or post-error value; leaf evaluation
# outside function-shape float +, - and * (row 23 plants + alone); and speed
# (the bench gate holds it).
#
# Seeded rows (#2531), interpreter only, strict unset, seeds 2531, 7 and
# 104729. Each compares 128 draws x 29 numeric cases with independent VM
# dispatch (source map and shared helpers in test_generic_ops.c). Integer %
# uses two SMIs and a nonzero divisor. Both paths share vm_int_mod. In addition
# it checks the export against an independent byte-vector model for == and !=
# on strings, lists, dicts and flat buffers, and + on strings. Eight draws per
# length 0..16, each equal and unequal, yield 2,448 modeled answers. These
# delegated routes do not contribute to examined. Both counts are pinned.
# These rows cover only those generated values, no other sizes or nesting.
echo "[70g1] Generic operator exports (#2512)"
. "$TESTS_DIR/suite_variant.sh"
variant=$(suite_binary_variant)
if [ -z "$variant" ]; then
    section_skip "generic operator exports: did not check C differential or program oracle because src/eigenscript is not a make-variant binary (covered by zlib and sanitizer lanes)"
else
    if ! make -s -C .. GENERIC_OPS_VARIANT="$variant" generic-ops-test; then
        TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
        echo "  FAIL: generic operator C differential: variant '$variant' cannot build the C test (program oracle still checked)"
    else
        # The C differential runs in the default tier and under forced OSR: its
        # eigs_eval_string side goes through the JIT, and the round-4 SIGSEGV
        # showed first under EIGS_JIT_OSR_THRESHOLD=1.
        for ctier in default osr; do
            case "$ctier" in default) ctier_env="" ;; osr) ctier_env="EIGS_JIT_OSR_THRESHOLD=1" ;; esac
            for strict in unset 0 1; do
                case "$strict" in unset) strict_env="-u EIGS_STRICT" ;; *) strict_env="EIGS_STRICT=$strict" ;; esac
                TOTAL=$((TOTAL + 1))
                out=$(env $strict_env $ctier_env ../build/$variant/test_generic_ops 2>&1); rc=$?
                expected="PASS: generic operator exports strict=$strict examined=42650"
                line=$(grep -x "$expected" <<< "$out")
                if rc_ok "$rc" "$out" && [ -n "$line" ]; then
                    PASS=$((PASS + 1)); echo "  PASS: tier=$ctier strict=$strict ${line#PASS: }"
                else
                    FAIL=$((FAIL + 1)); echo "  FAIL: tier=$ctier strict=$strict generic operator differential (rc=$rc)"; printf '    %s\n' "$out"
                fi
            done
        done
        # EIGS_JIT_OFF fixes dispatch to the independent routes documented
        # in test_generic_ops.c. The seed is part of every failure report.
        for seed in 2531 7 104729; do
            TOTAL=$((TOTAL + 1))
            out=$(env -u EIGS_STRICT EIGS_JIT_OFF=1 ../build/$variant/test_generic_ops "$seed" 2>&1); rc=$?
            expected="PASS: seeded operator exports seed=$seed examined=3712 modeled=2448"
            if rc_ok "$rc" "$out" && [ "$out" = "$expected" ]; then
                PASS=$((PASS + 1)); echo "  $out"
            else
                FAIL=$((FAIL + 1)); echo "  FAIL: seeded operator exports seed=$seed (rc=$rc)"
                printf '    %s\n' "$out"
            fi
        done
    fi
        for tier in interpreter default hot osr; do
            case "$tier" in
                interpreter) tier_env="EIGS_JIT_OFF=1" ;;
                default) tier_env="" ;;
                hot) tier_env="EIGS_JIT_HOT=1" ;;
                osr) tier_env="EIGS_JIT_HOT=1 EIGS_JIT_OSR_THRESHOLD=1" ;;
            esac
            TOTAL=$((TOTAL + 1))
            # Let the generator report its worker budget before the tier runs.
            # It classifies each child's combined output and exits nonzero on failure.
            out=$(env $tier_env python3 ../tests/generic_ops_gen.py --check "$EIGS"); rc=$?
            if [ "$rc" -eq 0 ] && rc_ok "$rc" "$out" && [ "$(grep -c '^PASS: generic operator cross-product' <<< "$out")" -eq 9 ]; then
                PASS=$((PASS + 1)); echo "  PASS: program tier=$tier $(printf '%s\n' "$out" | tail -1)"
            else
                FAIL=$((FAIL + 1)); echo "  FAIL: tier=$tier generic operator program oracle (rc=$rc)"; printf '    %s\n' "$out"
            fi
        done
fi
echo ""
