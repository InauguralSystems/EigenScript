- Keep the integer-to-text format string in its own aligned array so unrelated
  binary layout changes cannot put libc's format scan on its slower page-edge
  path. This removes the instruction-count regression exposed by #2822's
  merge-queue run without changing the benchmark limits or number text.
