- `relu` now returns an empty buffer for an empty buffer. Both `relu` and
  `leaky_relu` return empty lists for empty lists and preserve empty rows (#3344).
