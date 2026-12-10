- HTTP numeric limit environment variables now require one to ten ASCII decimal
  digits in 1..2147483647 (zero remains valid for `EIGS_HTTP_MAX_CONN_PER_IP`
  and `EIGS_HTTP_HEADER_MIN_RATE`). Unset or empty uses the default; malformed
  values raise `value` instead of accepting a numeric prefix or silently using
  the default. Server limits are checked before binding, the shared-store limit
  at every `shared_*` call, and the fetch body limit at each outbound call.
  Outbound configuration errors are recorded and raised again during replay.
