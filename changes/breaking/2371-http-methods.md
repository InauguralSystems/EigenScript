- HTTP routes reject methods outside llhttp’s HTTP vocabulary at registration.
  Exact routes precede static files, which serve only GET and HEAD. Unsupported
  methods on known paths return 405. Automatic OPTIONS returns 204 on known
  paths and 404 on unknown ones. Both 405 and preflight responses advertise
  the path’s methods in Allow (#2371).
