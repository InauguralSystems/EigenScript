- UTF-8 validation now rejects overlong encodings and surrogate code points.
  The UTF-8 scalar and list encoders raise `value` for unrepresentable input,
  including NUL. JSON encoding raises `value` for malformed UTF-8 in a
  string value or object key (#2741).
