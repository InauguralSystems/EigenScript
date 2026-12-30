- The parser and `--lint` now flag duplicate parameter names in `define`
  and lambda expressions. Previously a direct call could return the last
  argument while `spawn` returned `null` (#3328).
