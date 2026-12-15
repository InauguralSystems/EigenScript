- Keep a #1661-class fixture in the suite (section `[0fgd]`). `make
  underarity-hooks` builds a test-only CLI of a variant whose call entries skip
  the binds of unsent parameters (`-DEIGS_TEST_HOOK_UNDERARITY`); the section
  runs the `tests/test_underarity_1661_*` shapes against it on the `asan`,
  `asan-pool-off` and `jit-checked` builds and compares each cell with the
  committed table `tests/underarity_1661_table.txt`. Shipping builds are
  unchanged.
