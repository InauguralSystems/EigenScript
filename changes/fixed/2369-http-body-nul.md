- `http_request_body` now raises `value` when a request body contains a NUL
  byte. Previously it silently returned only the bytes before the NUL.
  `http_fetch` and `http_post` now report a NUL in a complete response body
  as `value` instead of `io` (#2369, #2762).
