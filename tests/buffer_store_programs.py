"""Programs shared by the #2528 buffer store and #2560 JIT tests."""
# 400 stores of 7.5 by a function; the store under test is call 401.
HOT = "define put(b, x) as:\n    b[{index}] is x\n    return 0\nb is buf_from_list of ([5.0, 6.0])\nfor k in range of 400:\n    put of [b, 7.5]\n"
# The store inside a loop, run with EIGS_JIT_OSR_THRESHOLD=1; the store under test
# is iteration 401.
LOOP = ("define fill(b, xs, n) as:\n    k is 0.0\n    loop while k < n:\n        b[{index}] is xs[k]\n        k is k + 1.0\n    return 0\n"
        "b is buf_from_list of ([5.0, 6.0])\nxs is []\nfor k in range of 400:\n    append of [xs, 7.5]\n")
OSR = {"EIGS_JIT_OSR_THRESHOLD": "1"}


def hot_store(index, value):
    return (HOT.format(index=index) + f"try:\n    put of [b, {value}]\n    print of \"stored\"\n"
            f"catch e:\n    print of [e.kind, e.message]\nprint of [b[0], b[1]]\n")


def loop_store(index, value):
    return (LOOP.format(index=index) + f"append of [xs, {value}]\ntry:\n    fill of [b, xs, 401.0]\n    print of \"stored\"\n"
            f"catch e:\n    print of [e.kind, e.message]\nprint of [b[0], b[1]]\n")
