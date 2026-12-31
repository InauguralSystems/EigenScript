- `regex_match`, `regex_find` and `regex_replace` now raise `limit` when
  the regex library runs out of memory. A failed search no longer returns
  an empty or partial result (#3283).
