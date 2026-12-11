- String literals and f-strings accept `\xNN` for a nonzero byte and
  `\u{X...}` for a Unicode scalar encoded as UTF-8. Escapes for NUL now
  explain that strings cannot hold a NUL byte (#2739).
