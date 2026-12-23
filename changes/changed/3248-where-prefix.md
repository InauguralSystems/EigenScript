- Numeric bindings queried only with plain `where` in a closed module can now
  use smaller history buffers for two to four writes. The fifth write grows
  them to full capacity without discarding earlier samples (#3248).
