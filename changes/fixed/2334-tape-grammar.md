- Replay, stepping and DAP reject unknown and malformed tape records before
  execution, including obsolete observer settings, incomplete fields, invalid
  numeric metadata, NUL bytes and broken continuations. A failed embedded
  journal installation preserves the current replay source. C and Lean
  recordings keep UTF-8 characters intact across 64 KiB continuation
  boundaries (#2334, #1688).
