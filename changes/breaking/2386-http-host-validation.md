- The HTTP server rejects missing HTTP/1.1 `Host` fields (except `CONNECT`),
duplicate `Host` fields in any version, and malformed host values with `400`
and a `text/plain` reason before routes, authentication or static files run.
Field names ignore ASCII case. Empty values and HTTP/1.0 without `Host` stay
valid; the host byte set follows Go's `net/http`, without parsing host syntax.
