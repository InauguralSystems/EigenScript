- `make install` builds again without `python3` (#3204). Since 0.49.0 the LSP library index generator is
  Python and the header was not committed, so a source build on a system with only a C compiler and `make`
  stopped at `src/lsp_stdlib_index.h`. The header is now committed and checked for freshness alongside
  `src/lsp_builtin_index.h`, and both generators keep the committed copy when `python3` is missing. A CI
  leg builds and installs in a container without Python.
