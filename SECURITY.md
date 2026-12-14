# Security Policy

## Reporting a Vulnerability

If you discover a security vulnerability in EigenScript, please report it responsibly.

**Email**: contact@inauguralsystems.com
**Subject prefix**: `[SECURITY]`

Please do not file public GitHub issues for suspected vulnerabilities.
Security reports are triaged before general support mail.

Please include:
- Description of the vulnerability
- Steps to reproduce
- Potential impact

We will acknowledge receipt within 48 hours and aim to provide a fix or mitigation within 7 days for critical issues.

## Threat Model

EigenScript treats the **script author as trusted**. A `.eigs` file is
equivalent to running a shell script or a Python program: it can read and
write files, spawn subprocesses via `exec_capture`, open network sockets, and
access any data the host user can access. Running an untrusted `.eigs` file is
not a supported use case, and file-system or process access from a script is
not, on its own, a vulnerability.

The runtime is responsible for protecting the **host and remote callers** from
bugs in the interpreter itself and from malicious **external** input.

## Scope

In-scope security issues:
- Buffer overflows or memory corruption in the C runtime, triggerable by
  attacker-controlled input (malformed source, crafted HTTP requests, etc.).
- Command injection where untrusted data reaches a shell via a runtime
  builtin. (`exec_capture` uses `execvp` with an argv list and does not invoke
  a shell; injection there would be a bug.)
- HTTP server vulnerabilities in the extension build: request-parsing bugs,
  path traversal out of the configured `static_dir`, response splitting,
  unbounded resource consumption.
  The server reads every request through llhttp, the HTTP/1.1 parser of
  Node's `http`, at release v9.4.4, vendored unchanged under
  `src/vendor/llhttp/` (its MIT licence is `src/vendor/llhttp/LICENSE-MIT`)
  and compiled only into the builds with the HTTP extension. A fault in that
  parser is in scope here as well as upstream. To replace it with a later
  release, copy the release's `src/llhttp.c`, `src/api.c`, `src/http.c`,
  `include/llhttp.h` and `LICENSE-MIT` over the five files, put their sha256
  in `tools/vendor_llhttp_check.sh` (a `make precheck` row that fails when a
  vendored file is not the recorded release), and run the HTTP sections of the
  suite, `[45j]` above all, which judges the server against a reference built
  from the same parser.
- Deserialization flaws in `model_io` when loading untrusted weight files.
- SQL injection in the DB extension's own code paths. (Callers that
  concatenate untrusted data into SQL via the `db_query*` string argument are
  responsible for parameterising their own queries.)

Out of scope:
- Anything an EigenScript program can already do by virtue of running on the
  host (reading `~/.ssh/id_rsa`, deleting files, etc.). If the threat is
  "malicious script", the fix is "do not run malicious scripts".
- **The destination of an outbound request.** `http_fetch` and `http_post`
  accept only HTTP(S) URLs and refuse URL credentials. There is no
  loopback, link-local, or private-range blocklist. A script that builds a URL
  out of request data can therefore become an SSRF pivot. Both calls follow
  redirects by default, so even a trusted initial URL can let a peer choose
  a destination such as `127.0.0.1` or `169.254.169.254`. To pin the destination,
  use `http_fetch` with `"redirect": "manual"` and validate each destination
  yourself. A change of scheme, host or port strips `Authorization`,
  `Proxy-Authorization`, `Cookie` and a custom `Host`. Other headers such as
  `X-Api-Key` and a preserved request body can reach the new origin.
  The curl library
  interprets `127.1`, `0x7f.0.0.1` and `2130706433` as `127.0.0.1`, so a
  destination policy cannot rely on comparing the URL's text. The C
  library's `HOSTALIASES` can also send a name to another host. **If you
  write a route that forwards a client-supplied URL, you must validate the
  destination yourself.**

`SSLKEYLOGFILE` in a runtime's environment makes the curl/TLS library write
the secrets of that runtime's TLS connections to the file it names. Do not
start a server with `SSLKEYLOGFILE` set. The runtime leaves library and TLS
environment settings untouched; see [outbound HTTP](docs/reference/BUILTINS.md#outbound-http)
for certificate, configuration and diagnostic settings.

## Supported Versions

| Version | Supported |
|---------|-----------|
| 0.33.x  | Yes      |
| < 0.33  | No       |

## Contact Routing

All project contact uses `contact@inauguralsystems.com`. Use one of these
subject prefixes so reports can be triaged quickly:

- `[SECURITY]` Vulnerabilities or suspected security issues
- `[BUG]` Reproducible EigenScript bugs
- `[SUPPORT]` Installation, usage, or release questions
- `[PRESS]` Media, interviews, or public inquiries
- `[LEGAL]` Licensing or trademark questions
