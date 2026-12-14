- `http_fetch` and `http_post` follow up to 20 redirects by default. Use
  `http_fetch` with `"redirect": "manual"` to keep the first response or
  `"error"` to reject redirects. A peer can choose the next destination.
  `http_fetch` returns the final `url` alongside `status`, `headers` and
  `body`. Re-record tapes with three-field answers.
