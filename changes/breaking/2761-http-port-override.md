- `http_early_bind` and `http_serve` now reject malformed `PORT` environment
  overrides with `value` before binding. A nonempty override must be one to five
  ASCII decimal digits in 1..65535; unset or empty keeps the script's port.
