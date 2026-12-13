- `http_static` now returns 404 for parent segments and symlinks below
  the configured directory, including links to files inside it. Use regular
  files instead. Lookup no longer opens an outside target before refusal
  (#2438). Prefix validation now has exhaustive byte and position tests (#2426).
