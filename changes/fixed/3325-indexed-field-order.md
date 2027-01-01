- `xs[0].a is value` and compound assignments now select the element before
  computing `value`, even when that computation replaces the element (#3325).
  Literal and variable indices report the same lookup and field errors
  (#3352). Writing a field on `null` raises `type_mismatch` instead of silently
  losing the write (#3338).
