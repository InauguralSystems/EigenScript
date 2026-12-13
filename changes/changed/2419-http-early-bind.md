- During `http_early_bind`, the same strict parser as `http_serve` must
  finish reading a request before a liveness 200 or normal startup 503.
  Invalid heads receive 400 and incomplete requests time out after one
  second with 408 (#2419). Capacity and handoff refusals remain 503.
