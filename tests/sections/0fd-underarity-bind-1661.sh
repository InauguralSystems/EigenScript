echo "[0fd] Under-arity parameter binding (#1661)"
# Every call rejects missing required arguments before entry and binds
# defaulted slots by name. Before #1661 a defaults-free callee left it unbound: the JIT's
# unchecked GET_LOCAL read a stale freelist slot (heap-use-after-free, a
# malloc abort in release), and a closure resolved the name in an outer
# scope. Each program runs at the default tier, the interpreter tier and the
# forced-JIT tier (every chunk compiled on first entry).
for __u1661 in repro:"^ok$" repro_int:"^ok$" \
               depth:"underarity depth: all passed" \
               trycatch:"underarity try/catch: all passed" trycatch_int:"underarity try/catch: all passed" \
               bind:"underarity bind: all passed" \
               jitcall:"underarity jit call: all passed" \
               dispatch_eval:"underarity dispatch fallback: all passed"; do
    jit_fixture_path "test_underarity_1661_${__u1661%%:*}" || exit 1
    __u1661_f="$JIT_FIXTURE_PATH"
    case "${__u1661%%:*}" in
        repro|repro_int) __u1661_witness=required ;;
        trycatch|trycatch_int) __u1661_witness=g ;;
        *) __u1661_witness= ;;
    esac
    __u1661_m="${__u1661#*:}"
    check_eigs_suite "under-arity ${__u1661%%:*}: default tier" "$__u1661_f" "$__u1661_m"
    EIGS_JIT_OFF=1 check_eigs_suite "under-arity ${__u1661%%:*}: interpreter tier" "$__u1661_f" "$__u1661_m"
    EIGS_JIT_ENTRY_THRESHOLD=1 check_eigs_suite "under-arity ${__u1661%%:*}: forced-JIT tier" "$__u1661_f" "$__u1661_m" "$__u1661_witness"
done
unset __u1661 __u1661_f __u1661_m __u1661_witness
echo ""
