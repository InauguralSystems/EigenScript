- `http_static` now raises `value` for a prefix containing a backslash, double
  quote, angle bracket, caret, backtick, brace or non-ASCII byte. Register the
  spelling the client sends, such as `/caf%C3%A9` for `/café`. The server
  still matches routes and static prefixes against the literal request path,
  including dot and empty segments (#2820, #2821).
